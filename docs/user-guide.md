# Fatso user guide

[Getting started](../README.md#getting-started) · [Documentation map](../README.md#documentation)

For your first mounted volume, follow [Getting started](../README.md#getting-started). This reference covers alternative layouts, configuration, formatting, and troubleshooting. Commands in `text` blocks run in an Amiga Shell; host-side examples are explicitly identified.

## Choose a mounting method

Use one method for each writable partition. Device names such as `FAT0:` identify AmigaDOS mounts; volume labels are the names stored on the media. Scan output tells you which device names were assigned.

| Media layout | Method |
| --- | --- |
| PC disk with an MBR partition table | [`fatso-mount scan mbr`](#mbr-partition-scanning) |
| Raw FAT/exFAT volume with no partition table | A [DOSDriver with matching geometry](#mount-example) |
| Fatso RDB/hybrid disk | Native RDB discovery, or [`fatso-mount scan rdb`](#rdb--hybrid-mbr-rdb-scanning) when the driver does not import it |
| Removable disk already tested with one-shot scanning | Optional [`fatso-monitor`](#monitoring-removable-devices) |

## On this page

- [Installation and removal](#installing-from-a-release-archive)
- [Static DOSDriver example](#mount-example)
- [MBR scanning](#mbr-partition-scanning)
- [RDB and hybrid disks](#rdb--hybrid-mbr-rdb-scanning)
- [Formatting](#formatting-test-media)
- [Filenames](#charset-policy)
- [Limits](#limits-and-compatibility)
- [Troubleshooting](#troubleshooting)

## Installing from a release archive

### Choose a package

| Package | Contents |
| --- | --- |
| `fatso-<version>.lha` | Core handler, mount/monitor/format tools, Installer, manual, and DOSDriver examples |
| `fatso-diag-<version>.lha` | Optional diagnostic commands, diagnostic manual, and test infrastructure |
| `fatso-complete-<version>.adf` | Both packages on an 880 KiB distribution disk, plus optional `compactflash.device` |

The ADF is not a boot disk. All Installer-based options require the standard Commodore `Installer` command, which Fatso does not redistribute.

### Install the core

Follow [Getting started](../README.md#getting-started) to extract the archive and open **Install Fatso**. From the extracted drawer, the Shell equivalent is:

```text
Installer "Install Fatso" "Fatso 0.1-alpha11" AVERAGE AVERAGE
```

The default installs `L:fatso` and the Fatso `C:` tools. Select the manual separately if wanted. Its suggested destination is `HELP:Fatso`, or `SYS:Documentation/Fatso` if `HELP:` is unavailable. Workbench 2.0 needs a compatible third-party AmigaGuide viewer.

For a manual core installation, run these commands from the extracted release drawer:

```text
Copy L/#? L:
Copy C/#? C:
```

### Optional DOSDrivers and startup mounting

Leave the DOSDriver examples unchecked until you have reviewed their device, unit, and geometry. Raw-volume examples install into `DEVS:DOSDrivers`; MBR examples install into `DEVS:DOSDrivers/MBR`, which the normal startup sequence does not scan. For most PC disks, start with `fatso-mount scan mbr` instead.

Average and Expert users can let Installer manage one `FATSO-MONITOR` block in `S:User-Startup`. Choose MBR or RDB monitoring for `compactflash.device` unit 0 only after testing that setup manually. The default leaves startup unchanged. Do not also enable a static `CF0` DOSDriver for the same writable partition.

### Optional CompactFlash driver on the combined ADF

The ADF includes `compactflash.device` 1.44 from Jaroslav Pulchart's maintained fork. Installer runs the bundled `HasPCMCIA` probe and selects the driver by default when `card.resource` is present. Average and Expert users can change this selection.

Choose the 68000 tier for an A600 or universal compatibility; use the 68020+ tier for a suitable A1200 or accelerated system. Novice mode uses the 68000 tier. A newer installed driver is preserved. On a detected PCMCIA system, selecting the driver also installs `HasPCMCIA`.

The ADF carries the driver's corresponding source snapshot, LGPL text, and README in `ThirdParty/cfd/`. Its separate automount components are not installed; use Fatso's monitor if wanted. Neither LHA archive contains this driver.

### Update or remove

Re-run the same Installer to update or remove Fatso. Removing a startup monitor entry affects the next boot; stop a running monitor with `Status` and `Break <process> C` before replacing or removing `fatso-monitor` or `fatso-mount`.

DOSDriver removal is a separate choice and removes only the known example filenames. The driver `compactflash.device` and `HasPCMCIA` are left installed because other software may use them. Replacing `L:fatso` does not replace an already running handler; reboot or otherwise stop the old instance before testing an update.

## Mount example

From the source tree, `misc/DOSDrivers/Examples/fatso.mount.example` is a DOSDrivers-style single-device file. In this format, the device name comes from the filename, so install or rename it as the device name you want, after checking its `Device`, `Unit`, and geometry:

```text
Copy misc/DOSDrivers/Examples/fatso.mount.example DEVS:DOSDrivers/FAT0
Mount FAT0:
```

Do not include a leading `FAT0:` label in a DOSDrivers-style file. That label belongs only in an old multi-entry MountList used via `Mount FAT0: FROM some-mountlist`.

This raw-volume example uses `DosType = 0x4d534400` (`ID_MSDOS_DISK`, `MSD\0`). RDB/hybrid profiles use the private `FTSO` type instead; keep the type appropriate to your chosen profile.

## MBR partition scanning

`fatso-inspect mbr` is a read-only helper for inspecting raw media. It opens a block device, reads sector 0, identifies raw FAT/exFAT superfloppy volumes or MBR partition entries, probes each in-bounds partition's first sector for FAT/exFAT, and prints suggested DOSDriver geometry for mounting a partition through the current `LowCyl`/`HighCyl` offset mechanism. Add `dosdrivers [prefix]` to emit MountList-style stanzas named with the selected prefix.

Syntax:

```text
fatso-inspect mbr <mountname:> [dosdrivers [prefix]]
fatso-inspect mbr <device> <unit> <sectors> [flags] [dosdrivers [prefix]]
```

Example:

```text
fatso-inspect mbr FAT0:
fatso-inspect mbr uaehf.device 0 8388608
fatso-inspect mbr uaehf.device 0 8388608 0 dosdrivers FAT
```

For an MBR partition, it prints geometry like:

```text
Surfaces    = 1
SectorsPerTrack = 1
LowCyl      = <partition start LBA>
HighCyl     = <partition start LBA + partition sectors - 1>
```

The `<mountname:>` form resolves the existing DOSDriver/mount entry and scans exactly that configured geometry, including any `LowCyl` offset. Use the raw `<device> <unit> <sectors>` form when you want to inspect sector 0 of a whole disk for an MBR.

The handler also has conservative automatic single-partition MBR selection: if a DOSDriver points at a whole disk (`LowCyl=0`) and sector 0 contains exactly one supported FAT/exFAT MBR partition, `fatso` verifies that partition's first sector looks like a FAT/exFAT VBR and mounts it automatically. If `HighCyl` is omitted or left as zero with `LowCyl=0`, `fatso` first asks the underlying block device for `TD_GETGEOMETRY`.

The release includes `DOSDrivers/Examples/CF0`, a generic `compactflash.device` unit-0 profile with no card size or partition offset. Its explicit `Control="FTHY"` permits a guarded low-sector probe when the driver returns unusable geometry; Fatso then derives the selected range from the one validated MBR partition instead of guessing a size. The same control permits MBR selection on a hybrid MBR/RDB card.

For multi-partition MBR disks, there are two practical options:

- Generate static MountList-style stanzas with `fatso-inspect mbr ... dosdrivers [prefix]`, then adapt the desired entries for `DEVS:DOSDrivers/` or an old-style MountList.
- Use the boot-time helper to add live DeviceNodes for all detected FAT/exFAT MBR partitions:

```text
fatso-mount scan mbr uaehf.device [unit|ALL] [sectors] [flags] [prefix]
```

The scan mode defaults to `unit=ALL`, `sectors=0` (use `TD_GETGEOMETRY`), `flags=0`, and `prefix=FAT`, so a typical startup command can scan all units exposed by the device:

```text
fatso-mount scan mbr uaehf.device
```

If you know the exact unit, you can still scan only that one:

```text
fatso-mount scan mbr uaehf.device 2 0 0 FAT
```

This registers `L:fatso` in `FileSystem.resource`, scans primary and logical MBR partitions, verifies each candidate VBR as FAT/exFAT, adds device names such as `FAT0:`, `FAT1:`, etc., and asks `expansion.library` to start each added device immediately. Because invoking `scan` is an explicit read-only discovery request, it also enables the guarded low-sector fallback used by the generic CF0 profile when a raw removable driver cannot return usable geometry.

This is intentionally similar in spirit to fat95's documented partition-selection approach: fat95 uses `DosType=0x46415401`, `0x46415402`, etc. with `LowCyl=0`/`HighCyl=1` to select FAT partitions from PC partition tables rather than relying on native RDB `FSHD` import.

Real `compactflash.device` 1.21 testing validated explicit-unit and default `ALL` scan modes, dynamic `FAT0:` creation, `CFRDB` mounting, repeat-run duplicate suppression, clean skipping of unavailable units 1–15, `fatso-check`, and the complete filesystem regression suite.

### Clean Workbench preference planner (experimental)

Older fatso builds that reported `MSD\0` through `InfoData` can make classic Workbench display cosmetic `<RDB device>:MSD` fallback icons for hybrid RDB partitions. Unknown private `InfoData` types also trigger a redundant device presentation. Current builds report `DOS\3`, following PFS3's established compatibility convention, while retaining `MSD\0` on the real public volume node. `fatso-mount icon-cleanup` remains an opt-in, machine-local fallback for older handlers or systems where redundant icons still occur:

```text
fatso-mount icon-cleanup
fatso-mount icon-cleanup FAT
fatso-mount icon-cleanup APPLY
fatso-mount icon-cleanup APPLY FAT
```

Without `APPLY`, the command is **planning-only**. The optional alias prefix defaults to `FAT`, so `fatso-mount icon-cleanup USB` plans `USB0:`, `USB1:`, and so on. `APPLY` is reserved as the explicit mutation gate and cannot be used as an alias prefix.

The command identifies live RDB-imported FATSO nodes, correlates them with their real mounted volumes, and reports intended in-memory presentation names and aliases. Names are compared case-insensitively across existing volume, device, and Assign names: a unique label is retained, an empty label falls back to the RDB device name, and conflicts are resolved deterministically as `NAME-2`, `NAME-3`, and so on.

Live mode creates `AssignLock` aliases, changes only the live volume presentation name, then asks the owning handler to detach its own temporary RDB DeviceNode. It never writes a label merely to resolve a collision; an explicit Workbench/DOS rename still persists through `ACTION_RENAME_DISK`. It should not normally be needed with the `DOS\3` `InfoData` compatibility response.

Run live mode from `S:User-Startup` **before `LoadWB`**. Classic Workbench retains fallback icons that it has already enumerated, so running it later does not remove already displayed `RDB-device:MSD` icons. The aliases and detached device nodes are machine-local runtime state and must be re-established on each boot.

To create a disposable collision-test image from `misc/mbr_mixed.hdf`:

```sh
python3 tools/make_hybrid_mbr_rdb.py \
  --planner-label-test \
  --output misc/hybrid_mbr_rdb-planner-labels.hdf
```

This changes only test-image labels: FAT12 becomes `duplabel`, FAT16 becomes `DUPLABEL`, and FAT32 has no label. It also names the test RDB nodes `PLAN12:` through `PLANEX:`, making it obvious that the disposable HDF is attached. With the image's RDB partition order, planning should retain `duplabel`, choose `DUPLABEL-2` for the second duplicate, and use `PLAN32` for the blank label.

The report's `volume=` field will also show `PLAN32` in this case, because the handler already uses the RDB device name as its live fallback for a blank label. To test an alias conflict without modifying the image, run `Assign FAT0: RAM:` before `fatso-mount icon-cleanup`; the proposed aliases must not include `FAT0:`.

For a disposable mixed-partition fixture, see [Mixed MBR test image](testing.md#mixed-mbr-test-image).

## RDB / hybrid MBR-RDB scanning

A Fatso hybrid disk contains both a PC MBR partition table and Amiga RDB metadata. It can carry an embedded Fatso handler, so a controller that supports native RDB discovery can mount its Fatso partitions at boot.

Use native discovery when it works. For a raw driver that exposes the RDB sectors but does not import them, use the explicit importer:

```text
fatso-mount scan rdb <device> [unit|ALL] [sectors] [flags] [prefix]
fatso-mount scan rdb compactflash.device 0
```

Change the device and unit to match your disk. RDB mode validates checksums, partition geometry, chain bounds, overlaps, and the Fatso filesystem contract. It loads the highest valid embedded Fatso handler, starts the partitions, and skips an already mounted matching range. It supports Fatso's private `FTSO` type, not arbitrary third-party filesystems.

Do not mount the same writable partition through RDB import and another DOSDriver or handler. Importing the embedded handler executes code supplied by the media; checksums establish structural integrity, not trust.

On Amiberry, use RDB geometry autodetection (`0,0,0`) for these hardfiles. After changing their layout, restart the emulator process so it reads the new RDB. An ordinary guest reboot alone may retain the previous hardfile configuration.

For image construction, fixed-VHD wrapping, embedded-handler details, and diagnostic recipes, see [RDB and hybrid test fixtures](testing.md#rdb-and-hybrid-test-fixtures).

### Monitoring removable devices

`fatso-monitor` is a small resident companion that watches one numeric device unit and invokes the corresponding one-shot scan when media is initially present or later inserted/changed:

```text
fatso-monitor mbr <device> <unit> [sectors] [flags] [prefix]
fatso-monitor rdb <device> <unit> [sectors] [flags] [prefix]
```

For startup use, launch it asynchronously so `S:User-Startup` can continue:

```text
Run >NIL: C:fatso-monitor rdb compactflash.device 0
```

It prefers `TD_ADDCHANGEINT`, verifies presence with `TD_CHANGESTATE`, and falls back to conservative polling when those commands are unavailable. It never dismounts on removal; an active Fatso handler owns removal and replacement-volume handling. `fatso-monitor` accepts a numeric unit only, while one-shot `fatso-mount scan` supports `ALL`. Stop a foreground monitor with Ctrl-C. For a background monitor, use `Status` to find its process number, then `Break <number> C`. Stop running monitors before replacing or removing either `fatso-monitor` or `fatso-mount`.

### Converting an existing RDB disk to hybrid MBR/RDB

`fatso-format mirror-rdb` is a small Amiga-side disk converter. It inspects an existing RDB partition chain and, when safe, adds a PC-style MBR primary partition table plus the `0x55aa` boot signature to block 0. This can make an RDB-partitioned FAT/exFAT disk visible to PC-side tools without moving any partition payload data.

```text
fatso-format mirror-rdb <device> <unit> <sectors> [flags] [plan]
fatso-format mirror-rdb <device> <unit> <sectors> [flags] write YES
```

The default mode is a dry-run plan. The write mode requires the final `YES` argument because it modifies block 0.

The first implementation is deliberately conservative:

- It only writes when the `RDSK` block is block 0.
- It refuses layouts whose `RDSK` checksum area overlaps the MBR partition table at bytes `446..511`.
- It refuses to overwrite existing non-matching MBR bytes.
- It supports at most four RDB partitions, because a plain PC MBR has only four primary slots.
- It infers each MBR type from the partition boot sector and currently accepts only FAT12 (`0x01`), FAT16 (`0x06`), FAT32 LBA (`0x0c`), and exFAT/NTFS-style (`0x07`).

On a normal RDB disk, block 0 often has unused/reserved space after the checksummed RDB header. If `rdb_SummedLongs` is the common 64-long value, the checksum covers only bytes `0..255`, so the MBR table/signature area can coexist without changing the RDB checksum. `fatso-format mirror-rdb` checks this before writing.

## Formatting test media

`fatso-format` is a standalone Amiga-side formatter. It uses the same block I/O path as the handler and FatFs `f_mkfs()`. For initial destructive tests, prefer this tool over Workbench/AmigaDOS `Format` because it avoids formatting through a live mounted handler.

Layout is controlled independently from filesystem type, and every filesystem mode defaults to raw/superfloppy formatting. Hybrid MBR/RDB layout must be requested explicitly as `hybrid` before final `YES`; only one layout option is accepted. In mount-name form, hybrid layout requires `LowCyl=0` and a sector span that is either dynamic/unknown (`HighCyl=0`) or exactly matches `TD_GETGEOMETRY`. Partition mounts are never widened implicitly.

Syntax:

```text
fatso-format action <mountname:> <fat|fat1216|fat32|exfat> <label> YES
fatso-format <mountname:> <fat|fat1216|fat32|exfat> <label> [raw|hybrid] YES
fatso-format <device> <unit> <sectors> <fat|fat1216|fat32|exfat> <label> [flags] [raw|hybrid] YES
```

The final `YES` argument is required because formatting destroys existing data. The `action` form first performs a private non-destructive handler query, then calls DOS `Format()` with a selector understood by fatso's handler and always formats only the mounted volume; non-fatso targets are refused before inhibition. This is the user-facing way to request exFAT on blank or non-exFAT media.

The standalone mount-name form resolves the DOSDriver entry and uses its `Device`, `Unit`, `Flags`, and geometry. Raw/superfloppy layout is the default. Hybrid MBR/RDB formatting repartitions an entire raw device, so it must be selected explicitly as `hybrid`; mount-name hybrid mode is accepted only when `LowCyl=0` and the configured sector span is dynamic/unknown or equals `TD_GETGEOMETRY`. Logical `fatso.device` views and `mfm.device` are refused by this mode.

For a partition-mounted volume, use the device/unit form only after separately quiescing every volume on that device.

Examples matching the checked-in test images:

```text
fatso-format action FAT0: exfat NEWEXFAT YES
fatso-format FAT0: fat NEWLABEL YES
fatso-format FAT32: fat32 FAT32TEST YES                   ; raw/SFD FAT32
fatso-format EXFAT: exfat EXFATTEST YES                   ; raw/SFD exFAT
fatso-format uaehf.device 0 2880 fat FAT12TEST YES
fatso-format uaehf.device 1 32768 fat FAT16TEST hybrid YES
fatso-format uaehf.device 2 131072 fat32 FAT32TEST hybrid YES
fatso-format uaehf.device 3 131072 exfat EXFATTEST hybrid YES
```

Mode behavior:

- `fat`: FAT with automatic FAT12/FAT16/FAT32 selection by FatFs from volume geometry and cluster count. This allows FAT32 when the media is too large for FAT16.
- `fat1216`: FAT constrained to FAT12/FAT16 auto-selection.
- `fat32`: explicit FAT32.
- `exfat`: explicit exFAT.

Layout options:

- default/no option: raw/superfloppy layout, with no MBR/RDB metadata.
- `raw`: explicitly request the default raw/superfloppy layout.
- `hybrid`: repartition the entire selected raw device with one MBR/RDB partition starting at LBA 2048, then format inside it. The final `YES` confirmation remains mandatory. For auto FAT modes, `fatso-format` refreshes the MBR partition type and RDB partition name after formatting once it knows whether FatFs created FAT12, FAT16, or FAT32.

For hybrid formatting, the MBR partition type is `0x01` for FAT12, `0x06` for FAT16, `0x0c` for FAT32, and `0x07` for exFAT. The RDB side writes an `RDSK`, one automountable non-bootable `PART` with `DosType=0x4654534f` (`FTSO`), and an embedded `FSHD`/`LSEG` chain containing `L:fatso`. This makes the disk self-contained for RDB boot-time import and automounting; it should not require `fatso-mount` after reboot.

Because the handler is embedded from `L:fatso`, hybrid formatting fails if that file is missing or unreadable, and users should make sure `L:fatso` is the current canonical `fatso` binary before formatting. After formatting, the tool mounts the new filesystem through FatFs, sets the label, syncs, remounts, refreshes hybrid metadata if needed, and prints the detected filesystem type.

When testing RDB automount in Amiberry, attach the hardfile using RDB geometry autodetection (`0,0,0` in the `.uae` hardfile geometry fields). An explicit geometry such as `32,1,2` makes Amiberry create one synthetic whole-hardfile DeviceNode (for example `DH2:` with `DosType=RDSK`) instead of enumerating the image's RDB `PART` entries. Reformatting a running hardfile also requires a full emulator-process restart before Amiberry rereads its RDB partition layout; an AmigaOS guest `reboot` alone is not sufficient.

Validated formatter results on the checked-in test image sizes:

| Command mode / geometry | Detected result |
| --- | --- |
| `fat` on 2880 sectors | FAT12 |
| `fat` on 32768 sectors | FAT16 |
| `fat32 raw` on 131072 sectors | FAT32 raw/SFD |
| `exfat raw` on 131072 sectors | exFAT raw/SFD |
| `fat32 hybrid` on 131072 sectors | FAT32 inside hybrid MBR/RDB partition |
| `exfat hybrid` on 131072 sectors | exFAT inside hybrid MBR/RDB partition |

Freshly formatted FAT12/FAT16/FAT32/exFAT images have passed `fatso-fstest fatfs`, `List`, and `fatso-fstest`. Both the raw device form and the mount-name form, such as `fatso-format FAT0: fat TESTVOL YES`, have been validated on disposable images.

### AmigaDOS `Format` / handler-side `ACTION_FORMAT`

The handler implements experimental volume-scoped `ACTION_FORMAT`, so AmigaDOS formatting tools can call `Format()` on a mounted fatso device. It never repartitions the containing device.

The physical-floppy proxy has target-driven formatting semantics:

- Full `Format DRIVE DF0:`–`DF3:` is intercepted through the reboot-scoped trackdisk hook and always uses the native Amiga track format, regardless of the disk's current encoding.
- Full `Format DRIVE FD0:`–`FD3:` always performs a complete PC DD/HD low-level format through `mfm.device`, then creates a conventional FAT12 superfloppy with two FATs and density-specific BPB geometry.
- `QUICK` never changes the low-level encoding. It succeeds only when the existing disk already matches the requested native or PC view; cross-encoding QUICK requests fail before any write.
- If `mfm.device` is missing or unusable, PC FAT12 formatting fails without falling back to trackdisk writes. Media classification itself continues to fail open to the native `DFx:` view.
- A full low-level transaction must cover all 160 tracks before the Fatso handler can adopt and commit it. Removal, generation changes, write protection, malformed ranges, backend loss, and abandoned incomplete format handles abort the transaction without retrying writes through another backend.

Other Fatso-mounted devices keep the existing volume-scoped selection rules:

- If the target already contains a readable exFAT filesystem, handler-side format preserves exFAT.
- FAT targets use FatFs automatic FAT12/FAT16/FAT32 selection from geometry, so FAT32 is selected when the media is too large for FAT16.
- Blank/unreadable media also use FAT12/FAT16/FAT32 auto-selection unless a custom caller passes one of fatso's private format `dostype` values.

Private volume-format `dostype` values are:

```c
FATSO_FORMAT_DOSTYPE_FAT     /* 'FAT '  - FAT12/FAT16/FAT32 auto */
FATSO_FORMAT_DOSTYPE_FAT1216 /* 'F126'  - FAT12/FAT16 only */
FATSO_FORMAT_DOSTYPE_FAT32   /* 'FA32'  - FAT32 */
FATSO_FORMAT_DOSTYPE_EXFAT   /* 'EXFA'  - exFAT */
```

The normal Amiga `Format` command does not expose arbitrary private `dostype` values. Use `fatso-format action <mountname:> <mode> <label> YES` to send an explicit selector through DOS `Format()`; for example, `fatso-format action FAT0: exfat NEWEXFAT YES`. The command requires dos.library V37+, verifies the target is a live fatso handler, inhibits it for the call, and treats an uninhibit failure as a command failure rather than reporting a false success. Every action selector remains scoped to the mounted volume.

Example CLI usage should be through the normal AmigaDOS syntax, such as:

```text
Format DRIVE DF1: NAME AMIGADISK
Format DRIVE FD1: NAME PCDISK
Format DRIVE FAT32: NAME FAT32TEST
Format DRIVE EXFAT: NAME EXFATTEST
```

Do not run `Install` on the disposable floppy unless a bootable disk is explicitly desired; Fatso formatting does not make either target bootable.

Important limitations:

- `ACTION_FORMAT` changes only the mounted volume. It does not widen explicit partitions, replace an MBR, or create RDB metadata.
- Automatic handler-side hybrid conversion was removed after it triggered an AmigaOS Guru: embedding the handler required DOS pathname I/O on `L:fatso` while servicing a filesystem packet, which can reenter dos.library. The original MBR remained unpublished during the failed experiment.
- Use standalone `fatso-format ... hybrid YES` for topology changes. It runs as an ordinary process, can safely read `L:fatso`, and publishes sector zero last.
- The target must not have open files/locks/Workbench windows; the handler returns `ERROR_OBJECT_IN_USE` if it sees active user objects.
- Standalone `hybrid` formatting remains the explicit path for repartitioning other whole raw devices. A mount-name target must already describe the whole disk; partition-mounted callers must use an explicitly identified device/unit only after quiescing every sibling volume.
- Start with disposable images and verify afterwards with `fatso-fstest fatfs`, `fatso-inspect mbr`, `fatso-inspect rdb`, `List`, and `fatso-fstest`.

CLI `Format DRIVE ... NAME ...`, `QUICK`, and explicit `fatso-format action ... exfat` formatting have been validated on disposable images. Confirmed standalone exFAT hybrid formatting produced checksum-clean MBR/RDB/FSHD/LSEG metadata, boot-time RDB import after an emulator-process restart, and a complete passing `dostest` suite.

## Charset policy

ASCII and the tested Western names work through an 8-bit conversion between Amiga display bytes and CP850. Arbitrary Unicode names may display incorrectly or be inaccessible, especially on exFAT, which has no 8.3 short-name fallback. Keep this limit in mind when exchanging disks with modern systems.

FatFs is currently configured with:

```c
#define FF_CODE_PAGE 850
#define FF_LFN_UNICODE 0
```

In this mode, FatFs exposes `TCHAR = char` API strings using CP850 bytes. Classic AmigaDOS/Workbench strings are treated by `fatso` as an 8-bit Latin-1-ish character set for the Western European characters commonly used on Amiga systems.

`src/charset.c` is the single conversion boundary:

- AmigaDOS/Workbench path components and volume labels are converted Latin-1 → CP850 before calling FatFs.
- FatFs directory names and volume labels are converted CP850 → Latin-1 before returning them to AmigaDOS/Workbench.
- ASCII bytes are unchanged.
- Bytes that cannot be mapped are currently preserved as a fallback so unusual existing names remain addressable, but their displayed character may not be semantically correct.

This is intentionally not full Unicode support. FAT LFN stores Unicode internally, but with `FF_LFN_UNICODE = 0`, FatFs converts through CP850 at the API boundary. Supporting arbitrary Unicode names would require switching FatFs to a Unicode API mode, such as UTF-8, and adding a broader Amiga-side conversion policy. The deferred post-0.1 design is recorded in [`docs/unicode-policy.md`](unicode-policy.md).

## Limits and compatibility

- **System:** AmigaOS 2.04 or newer is the intended API baseline. The recorded emulator matrix covers 2.05, 3.1, and 3.2.2.1. Kickstart 1.3 and using a Fatso volume as `SYS:` are unsupported workflows.
- **Files:** read/write access is limited to 2 GiB minus one byte. Larger host-created files may be listed, renamed, or deleted, but cannot be opened for data access; reported sizes saturate at the DOS limit.
- **Disks:** only 512-byte sectors and the 32-bit MBR LBA address model are supported (approximately 2 TiB). GPT is unsupported. Access beyond a 4 GiB device byte offset also requires suitable driver commands; an addressable range is not a claim of hardware qualification.
- **Names:** Western 8-bit names are converted between Amiga Latin-1-like bytes and CP850. This is not full Unicode support. See [filenames](#charset-policy) for ambiguous or unrepresentable names.
- **Amiga metadata:** comments, all protection bits, owner/group metadata, links, and record locking do not have full Amiga-native semantics.
- **Hardware:** real A1200 CompactFlash and floppy paths have passed substantial tests, but controller and hot-swap coverage varies. The legacy `mfm.device` removal fixes still need final physical revalidation. See the [validation record](validation.md).

## Troubleshooting

Start with `Info` and `Assign` in an Amiga Shell. If diagnostics are installed, use `fatso-check <mountname:>` on a mounted Fatso volume.

| Symptom | First thing to check |
| --- | --- |
| `Installer` cannot be found | Install the separately licensed Commodore Installer, or use the manual core copy instructions above. |
| `fatso-check` cannot be found | It belongs to the separate diagnostics package; the production tools are sufficient for normal use. |
| `List` says the device is not mounted | Confirm `L:fatso` exists, check the underlying device/unit, and use the name reported by the scan or your DOSDriver. |
| No partitions were found | Check the unit and disk layout. MBR scanning does not replace a raw-volume DOSDriver or RDB import. In FS-UAE, empty earlier hardfile slots can change unit numbers. |
| `err=218` / `ERROR_DEVICE_NOT_MOUNTED` in the raw probe | Check `Device`, `Unit`, and geometry before changing filesystem settings. |
| No Workbench volume icon | Access the mounted device from Shell. For a static DOSDriver, check `Activate = 1`. |
| Duplicate or fallback icons | First check that the current handler is running. Use the [experimental icon planner](#clean-workbench-preference-planner-experimental) only if fallback icons remain. |
| Format reports object in use | Close files, locks, Workbench windows, and Shell current directories on that volume. |
| Large files cannot be opened | Check the [2 GiB file limit](#limits-and-compatibility). |

For a mount that exists but behaves unexpectedly, the optional diagnostic commands can inspect its live configuration:

```text
fatso-inspect devicenode FAT0:
fatso-inspect filesystems
fatso-inspect volumes
```

Replace `FAT0:` with the actual device name. Do not change `Mask`, `MaxTransfer`, or geometry merely to suppress an error; these values describe the device's I/O requirements.

## Reading the AmigaGuide manuals

`guide/generated/fatso.guide` is the generated AmigaGuide manual covering installation, mounting, MBR scanning, formatting, diagnostics, DOSDriver fields, Workbench notes, and troubleshooting. Shared source sections live under `guide/src/` and are rendered with `tools/make_guides.py`. In the release archive it is copied to the archive root as `Fatso Manual`; on AmigaOS, open it with AmigaGuide or MultiView, for example:

```text
MultiView "Fatso Manual"
```

Workbench 2.0 does not include MultiView, so it requires a compatible third-party AmigaGuide viewer. The Fatso distributions include the manuals and their icons, but do not redistribute a viewer.

Workbench `.info` sidecar icons are included for both generated manuals and the mount examples. The authored icon artwork lives under `icons/`; release-specific Drawer, Tool, Project, and Disk icons are generated under `build/generated/icons/`. The production archive installs the Fatso Tool artwork as `C/fatso-mount.info`. Edit its Tool Types with Workbench `Information...` to configure `MODE=SCAN`, `TYPE=MBR|RDB`, `DEVICE`, `UNIT`, `SECTORS`, `FLAGS`, `PREFIX`, or `HANDLER` for Workbench-launched scans.
