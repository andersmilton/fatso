# fatso

Experimental AmigaOS 2.04+ AmigaDOS filehandler for FAT12, FAT16, FAT32, and exFAT filesystems.

fatso presents FAT/exFAT media as normal AmigaDOS volumes, with long filename support, Workbench volume integration, Western filename/label conversion, formatting tools, MBR/RDB hybrid helpers, and Amiga-side regression tests.

## About and license

Copyright (c) 2026 Anders Milton/UHC for the original fatso code and documentation.
Copyright in later contributions remains with their respective authors.

fatso-owned source code and documentation are licensed under the MIT License; see `LICENSE`.

fatso uses Elm-Chan FatFs (ChaN) for most on-disk FAT/exFAT handling. FatFs is Copyright (C) ChaN and is redistributed under its own terms in the FatFs source files. The upstream FatFs copyright notices are kept in those source files. The optional combined ADF also redistributes LGPL `compactflash.device` 1.44 from Jaroslav Pulchart's maintained fork, based on work by Torsten Jager and Paul Carter, with its corresponding source snapshot. See `THIRD_PARTY_NOTICES` for details and the FatFs-attributed source notices in-place.

## Architecture

`fatso` is intended to be mounted by AmigaDOS as a filehandler in `L:`. It receives DOS packets and translates them to FatFs calls. FatFs reaches the media through `src/amiga_diskio.c`, which opens the underlying Exec block device described by the `FileSysStartupMsg` passed in `ACTION_STARTUP`.

Important NDK structures:

- `struct DosPacket` in `dos/dosextens.h`
- `struct FileSysStartupMsg` in `dos/filehandler.h`
- `struct DosEnvec` in `dos/filehandler.h`
- `struct IOStdReq` in `exec/io.h`

## Current status

fatso is still alpha-quality software: the core FAT/exFAT handler, hybrid RDB automount path, and tools work on the current emulator/hardfile setup, but real-hardware coverage and full Amiga-native filesystem semantics are still pending.

Implemented and tested on the current emulator/hardfile setup:

| AmigaOS | Validation |
| --- | --- |
| 2.05 | Hybrid RDB automount and Workbench icon behavior; full FAT12/FAT16/FAT32/exFAT `fatso-fstest` suites passed |
| 3.1 | Hybrid RDB automount and identity diagnostics; full FAT12/FAT16/FAT32/exFAT `dostest` suites passed |
| 3.2.2.1 | Hybrid RDB automount and high-address startup/packet identity diagnostics; full FAT12/FAT16/FAT32/exFAT `dostest` suites passed on 68030, and the rebuilt hybrid image plus the complete 153-assertion FAT16 suite passed on an explicitly configured Rev 6 68060 profile |

These results are emulator/hardfile validation, not a claim of equivalent real-hardware coverage. AmigaOS 2.04 remains the minimum intended API level, but the currently recorded 2.x validation is specifically AmigaOS 2.05.

- GCC/libnix handler startup that preserves the initial DOS `ACTION_STARTUP` packet while explicitly initializing `UtilityBase`; GCC LTO is enabled by default
- Explicit per-handler volume context for open files, locks, notifications, disk I/O, and FatFs mount state; mounted-volume sector I/O recovers the owner directly from the embedded `FATFS`, while task-keyed lookup remains only for FatFs's mount registry and raw formatter callback boundary
- The long-lived handler context occupies its explicitly configured 16 KiB process stack; command-line tools allocate theirs because the invoking shell's stack size is not controlled by Fatso
- Shared-segment task registry containing only a small task-to-context binding; it does not use `tc_UserData` and always installs a fresh head entry, preventing a recycled Exec task address from inheriting a stale handler instance
- Canonical AmigaDOS packet decoding for BPTR locks, BSTR names, and documented direct pointers instead of guessing argument representations with `TypeOfMem()`
- Per-volume lock/file ownership checks, including `ERROR_RENAME_ACROSS_DEVICES` for cross-handler renames
- Serialized synchronous device I/O across handler tasks for conservative safety on shared hardfile backends
- Handler process loop and `ACTION_STARTUP`, with task-local normal-return stack restoration and a non-returning fatal exit path
- FAT12/16/32 mounting through FatFs
- Small exFAT hardfile mounting through FatFs, tested with a 64 MiB raw exFAT image
- Long filename (LFN) support
- Amiga Latin-1-ish ↔ FatFs CP850 filename and volume label conversion
- Workbench volume integration:
  - real `DLT_VOLUME` node registration
  - disk icon appears as a normal volume icon
  - `ACTIVATE=1` startup behavior
  - Workbench `Rename...` updates and persists the FAT volume label
- File and directory operations:
  - `ACTION_LOCATE_OBJECT`, `ACTION_FREE_LOCK`
  - `ACTION_COPY_DIR`, `ACTION_PARENT`
  - `ACTION_EXAMINE_OBJECT`, `ACTION_EXAMINE_NEXT`
  - `ACTION_FINDINPUT`, `ACTION_FINDOUTPUT`, `ACTION_FINDUPDATE`
  - `ACTION_READ`, `ACTION_WRITE`, `ACTION_SEEK`, `ACTION_END`
  - `ACTION_CREATE_DIR`, `ACTION_DELETE_OBJECT`, `ACTION_RENAME_OBJECT`
  - `ACTION_FLUSH`, `ACTION_DIE`
- Metadata and compatibility packets:
  - `ACTION_INFO` / `ACTION_DISK_INFO`
  - `ACTION_SET_DATE`
  - `ACTION_SET_PROTECT`
  - `ACTION_SET_FILE_SIZE`
  - `ACTION_SAME_LOCK`
  - `ACTION_FH_FROM_LOCK`
  - `ACTION_COPY_DIR_FH`
  - `ACTION_PARENT_FH`
  - `ACTION_EXAMINE_FH`
- FatFs `disk_initialize`, `disk_status`, `disk_read`, `disk_write`, `disk_ioctl`
- Classic 32-bit `CMD_READ` / `CMD_WRITE` below 4 GiB, plus MBR-limited 64-bit block dispatch through advertised NSD64 commands or guarded legacy `TD_READ64`/`TD_WRITE64` on fixed media
- Partition offset calculation from `DosEnvec`
- `MaxTransfer` splitting
- Reusable bounce buffers for every block transfer, allocated with the device's `BufMemType` and checked across their full range against `Mask`; allocation adapts from at most 64 KiB down to one sector. Real `compactflash.device` testing on a 68060 A1200 validated `BufMemType=MEMF_PUBLIC`, `Mask=0xfffffffe`, and `MaxTransfer=0x1fe00` through the complete filesystem suite
- FatFs volume label get/set support
- Standalone raw-media formatter tool (`fatso-format`) using FatFs `f_mkfs()`
- Self-contained hybrid MBR/RDB formatting: the explicitly selected `fatso-format ... hybrid YES` mode embeds `L:fatso` into an RDB `FSHD`/`LSEG` chain for boot-time import/automount
- Hybrid/RDB converter tool (`fatso-format mirror-rdb`) for adding PC MBR entries to compatible existing RDB FAT/exFAT disks
- Experimental volume-scoped `ACTION_FORMAT` support for AmigaDOS `Format()` / `Format DRIVE ...`; `fatso-format action ...` provides explicit FAT12/FAT16/FAT32/exFAT selectors, while topology-changing hybrid formatting remains in the standalone formatter
- Split disk identity for compatibility: public volume nodes retain standard `ID_MSDOS_DISK` (`MSD\0`), while `InfoData` reports `ID_INTER_FFS_DISK` (`DOS\3`), following PFS3's established third-party compatibility behavior
- Basic write safety:
  - write-protect latch/probe where supported
  - dirty tracking
  - sync fallback using `CMD_UPDATE` / `CMD_FLUSH`
  - AmigaDOS-style active-object mutation semantics: deletion remains blocked by live locks/handles, while rename rebases active file/lock identity, including descendants
  - PFS3AIO-style single-writer sharing: read/read, read/update, and update/read are allowed; update/update is rejected
  - controlled concurrent FAT32/exFAT regression coverage on separate RDB partitions
  - explicit removable-media volume epochs: asynchronous `TD_ADDCHANGEINT` notification on `trackdisk.device`, `ACTION_DISK_CHANGE`, or a fresh device/root access after a confirmed media change retires the removed medium's DOS volume node while stale locks/files remain safely releasable, publishes a fresh node for the replacement medium, and prevents stale objects from accessing or conflicting with the new media

Known remaining gaps:

- Broader validation on real Amiga block devices, removable-media swaps, and write-protected media. A real 68060 A1200 PCMCIA CompactFlash card has passed read/write/delete, the complete filesystem suite, clean dismount/remount persistence, and read-only request-size benchmarking through `compactflash.device`
- Broader real-hardware validation of removable-media hot-swap/re-identification. A real `compactflash.device` 1.21 PCMCIA card without `TD_CHANGENUM` has validated asynchronous removal/insertion, distinct volume epochs, stale-object rejection and release, replacement writes, retired-node cleanup, and reboot persistence through automatic legacy-removable mode. The emulator path additionally covers generation-protected `ETD_*`, A→empty→B and coalesced A→B replacement, inhibit deferral, and listener teardown; other physical drivers/controllers still need testing.
- Broader real-device validation of the conservative always-bounced `Mask`/`BufMemType` transfer path; `compactflash.device` has passed with `Mask=0xfffffffe` and public memory, while unusual masks/controllers still need coverage and may fail cleanly if Exec cannot return a suitable range
- Broader 64-bit device validation: Amiberry validates fixed-hardfile legacy `TD_READ64`/`TD_WRITE64` beyond 4 GiB, one-shot fallback from stale advertised NSD64 through an actual test device, generation-protected removable ETD64 reads/writes, generation-mismatch rejection before backing I/O, and fail-closed removable access without ETD64. Coverage includes cycle-exact 68000/Kickstart 2.05 with 2 MiB, cycle-exact 68020/Kickstart 3.1, and a faster 68030/Kickstart 3.2.2.1 configuration. Representative real-device coverage remains pending. SCSI-direct and GPT are outside the current MBR-limited scope; any future SCSI-direct fallback is deferred and constrained by [`docs/scsi-direct-plan.md`](docs/scsi-direct-plan.md)
- exFAT hardening beyond the current small-volume 32-bit-limited FatFs enablement; newly formatted exFAT volumes use the standard Windows/macOS upcase table for better host automount compatibility
- Broader character set/Unicode policy beyond the current Western Latin-1-ish ↔ CP850 mapping
- Full Amiga-native metadata semantics such as file comments, all protection bits, owner/group, links, and record locking
- Boot/install validation for using fatso as a SYS: volume; current hybrid RDB automount support makes this plausible, but it is not yet a supported/released workflow
- Classic Workbench 3.1 treats `InfoData.id_DiskType = MSD\0` specially and creates redundant `<RDB device>:MSD` icons; unknown private `InfoData` types produce the same device presentation. Current builds report `DOS\3` through `InfoData`, matching PFS3's compatibility convention, while the public volume node remains accurately identified as `MSD\0`. This split identity, volume-pointer consistency, cross-volume rename rejection, and all four filesystem regression suites have been validated on AmigaOS 2.05, 3.1, and 3.2.2.1.

## Hardfile test images

The repository's development workspace uses raw, non-RDB hardfile images for filesystem regression testing. The image files are ignored build/test artifacts and can be regenerated locally:

```sh
AMIGA_GCC=16.1 amiga-gcc-env make test-images
```

This builds a native host formatter around the same patched FatFs core used by Fatso, creates deterministic empty FAT12/FAT16/FAT32/exFAT images under `build/test-images/`, composes `mbr_mixed.hdf` and `hybrid_mbr_rdb.hdf`, and writes `manifest.json` with sizes and SHA-256 hashes. It requires no disk attachment, root privileges, or host filesystem formatter. The generator remounts every raw filesystem through FatFs, verifies labels/types, checks that MBR/hybrid payloads are unchanged, validates RDB checksums and chains, and reconstructs the embedded LSEG payload to compare it with `build/fatso`.

Use `make test-images-repro` to run the complete process twice and compare every image byte-for-byte. The generated images remain in `build/test-images-a/` and `build/test-images-b/`; copy a validated set to `misc/` explicitly when updating emulator fixtures.


| Image | Filesystem | Size | Label | Sectors | `HighCyl` | DOSDriver |
| --- | --- | ---: | --- | ---: | ---: | --- |
| `misc/fat12_1440K.hdf` | FAT12 | 1.44 MiB | `FAT12TEST` | `2880` | `2879` | `misc/DOSDrivers/FAT12` |
| `misc/fat16_16M.hdf` | FAT16 | 16 MiB | `FAT16TEST` | `32768` | `32767` | `misc/DOSDrivers/FAT16` |
| `misc/fat32_64M.hdf` | FAT32 | 64 MiB | `FAT32TEST` | `131072` | `131071` | `misc/DOSDrivers/FAT32` |
| `misc/exfat64M.hdf` | exFAT | 64 MiB | `EXFAT95` | `131072` | `131071` | `misc/DOSDrivers/EXFAT` |

The DOSDriver entries assume the images are attached to an emulator as raw hardfiles on `uaehf.device` units 0 through 3 respectively. Adjust `Device` and `Unit` if your emulator assigns different units. In FS-UAE, beware that `uaehf.device` unit numbers may be compacted across occupied hardfile slots: leaving an earlier hardfile slot empty can shift later images down to lower unit numbers. If `fatso-fstest fatfs` reports `err=218` (`ERROR_DEVICE_NOT_MOUNTED`), first verify the actual `uaehf.device` unit with `fatso-devtest io`/`fatso-fstest fatfs` and update the DOSDriver `Unit` field. The handler derives its initial fallback volume name from the DOSDriver node name, so these can be mounted as `FAT12:`, `FAT16:`, `FAT32:`, and `EXFAT:` without requiring a `FAT0:` device. Install them by copying the desired files to `DEVS:DOSDrivers/`, for example:

```text
Copy misc/DOSDrivers/FAT12 DEVS:DOSDrivers/FAT12
Copy misc/DOSDrivers/FAT16 DEVS:DOSDrivers/FAT16
Copy misc/DOSDrivers/FAT32 DEVS:DOSDrivers/FAT32
Copy misc/DOSDrivers/EXFAT DEVS:DOSDrivers/EXFAT
Mount FAT12:
Mount FAT16:
Mount FAT32:
Mount EXFAT:
```

Then run targeted tests, for example:

```text
fatso-fstest fatfs uaehf.device 0 2880 0 encoding
fatso-fstest FAT12:FS_TEST
fatso-fstest fatfs uaehf.device 1 32768 0 encoding
fatso-fstest FAT16:FS_TEST
fatso-fstest fatfs uaehf.device 2 131072 0 encoding
fatso-fstest FAT32:FS_TEST
fatso-fstest fatfs uaehf.device 3 131072 0 encoding
fatso-fstest EXFAT:FS_TEST
```

`misc/fat10M.hdf` is the older raw 10MB FAT16 image. On macOS, a raw `.hdf` needs the raw disk image class when attaching:

```sh
hdiutil attach -nomount -imagekey diskimage-class=CRawDiskImage misc/fat10M.hdf
```

If it needs to be recreated/formatted:

```sh
python3 -c 'open("misc/fat10M.hdf", "wb").truncate(10240000)'
hdiutil attach -nomount -imagekey diskimage-class=CRawDiskImage misc/fat10M.hdf
# Suppose it prints /dev/disk4:
diskutil eraseVolume "MS-DOS FAT16" FAT10M /dev/disk4
hdiutil detach /dev/disk4
```

For emulator testing with the older image, add `misc/fat10M.hdf` as a raw hardfile and use `misc/DOSDrivers/Examples/fatso-hdf.mount.example` as the DOSDrivers entry. Adjust `Device`/`Unit` to match your emulator, e.g. `uaehf.device` unit 0.

Probe the hardfile device directly on the Amiga before mounting:

```text
fatso-devtest io uaehf.device 0
```

A valid FAT16 image should show boot-sector bytes beginning with `EB 3C 90 ...` and contain `FAT16` later in the first sector.

To inspect filename encoding behavior through FatFs, run the FatFs probe with the `encoding` mode. This creates a temporary `ENC_TEST` directory, writes representative Latin-1 byte names and CP850 byte names, lists the raw bytes FatFs returns, then removes the known probe files and directory:

```text
fatso-fstest fatfs uaehf.device 3 20000 0 encoding
```

Adjust device, unit, sector count, and flags to match the emulator/device under test.

### Small exFAT hardfile test image

A 64 MiB raw exFAT hardfile has been tested successfully with `fatso-fstest fatfs`, manual CLI create/read/delete, the manual Workbench checklist, and `fatso-fstest EXFAT:FS_TEST`.

Create and format the image on macOS:

```sh
cd /Users/kludge/dev/uhc/fatso
dd if=/dev/zero of=misc/exfat64M.hdf bs=1m count=64
hdiutil attach -nomount -imagekey diskimage-class=CRawDiskImage misc/exfat64M.hdf
# Suppose it prints /dev/disk7:
sudo newfs_exfat -v EXFATTEST /dev/disk7
hdiutil detach /dev/disk7
```

Add `misc/exfat64M.hdf` to the emulator as a raw, non-RDB hardfile. For a 512-byte-sector 64 MiB image, use:

```text
sectors = 131072
LowCyl  = 0
HighCyl = 131071
```

Example DOSDriver geometry:

```text
Device      = uaehf.device
Unit        = 3
Flags       = 0
Surfaces    = 1
SectorsPerTrack = 1
SectorSize  = 512
Reserved    = 0
Interleave  = 0
LowCyl      = 0
HighCyl     = 131071
Buffers     = 30
BufMemType  = 0
```

Probe before mounting through the handler:

```text
fatso-fstest fatfs uaehf.device 3 131072 0 encoding
```

A successful exFAT probe should report `f_mount result=0` and `FF_FS_EXFAT=1`. Then mount and run a cautious CLI smoke test before Workbench testing:

```text
Mount EXFAT:
List EXFAT:
MakeDir EXFAT:EXFAT_TEST
Echo "hello" >EXFAT:EXFAT_TEST/hello.txt
Type EXFAT:EXFAT_TEST/hello.txt
Delete EXFAT:EXFAT_TEST/hello.txt
Delete EXFAT:EXFAT_TEST
fatso-fstest EXFAT:FS_TEST
```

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

The handler also has conservative automatic single-partition MBR selection: if a DOSDriver points at a whole disk (`LowCyl=0`) and sector 0 contains exactly one supported FAT/exFAT MBR partition, `fatso` verifies that partition's first sector looks like a FAT/exFAT VBR and mounts it automatically. If `HighCyl` is omitted or left as zero with `LowCyl=0`, `fatso` first asks the underlying block device for `TD_GETGEOMETRY`. The release includes `DOSDrivers/Examples/CF0`, a generic `compactflash.device` unit-0 profile with no card size or partition offset. Its explicit `Control="FTHY"` permits a guarded low-sector probe when the driver returns unusable geometry; Fatso then derives the selected range from the one validated MBR partition instead of guessing a size. The same control permits MBR selection on a hybrid MBR/RDB card.

This whole-disk DOSDriver path has been validated on AmigaOS 3.2.2.1 with disposable 64 MiB hybrid FAT32 and exFAT disks. In both cases the DOSDriver retained whole-disk geometry (`LowCyl=0`, `HighCyl=131071`), the filesystem partition began at LBA 2048, the on-disk label was visible through `List`, `fatso-wbtest trace identity` reported matching volume pointers, and the complete `fatso-fstest` suite passed. This validates handler-side MBR selection. Native RDB boot-time discovery of both freshly formatted hybrids was also validated after full emulator-process restarts: AmigaOS received the RDB-created `FAT32:`/`EXFAT:` DeviceNodes from the embedded `FTSO` `FSHD`/`LSEG`, activated each handler, exposed the `FAT32HYB`/`EXFATHYB` volume labels, reported matching identity pointers, and passed both complete `dostest` suites.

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

This registers `L:fatso` in `FileSystem.resource`, scans primary and logical MBR partitions, verifies each candidate VBR as FAT/exFAT, adds device names such as `FAT0:`, `FAT1:`, etc., and asks `expansion.library` to start each added device immediately. Because invoking `scan` is an explicit read-only discovery request, it also enables the guarded low-sector fallback used by the generic CF0 profile when a raw removable driver cannot return usable geometry. This is intentionally similar in spirit to fat95's documented partition-selection approach: fat95 uses `DosType=0x46415401`, `0x46415402`, etc. with `LowCyl=0`/`HighCyl=1` to select FAT partitions from PC partition tables rather than relying on native RDB `FSHD` import.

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

This changes only test-image labels: FAT12 becomes `duplabel`, FAT16 becomes `DUPLABEL`, and FAT32 has no label. It also names the test RDB nodes `PLAN12:` through `PLANEX:`, making it obvious that the disposable HDF is attached. With the image's RDB partition order, planning should retain `duplabel`, choose `DUPLABEL-2` for the second duplicate, and use `PLAN32` for the blank label. The report's `volume=` field will also show `PLAN32` in this case, because the handler already uses the RDB device name as its live fallback for a blank label. To test an alias conflict without modifying the image, run `Assign FAT0: RAM:` before `fatso-mount icon-cleanup`; the proposed aliases must not include `FAT0:`.

### Mixed MBR test image

A disposable mixed-partition image can be generated from the existing formatted raw test images:

```sh
python3 tools/make_mbr_mixed.py --unit 2
```

This writes `misc/mbr_mixed.hdf` with this layout:

| Partition | MBR type | Role | Start LBA | Sectors | Source payload |
| --- | ---: | --- | ---: | ---: | --- |
| 1 | `0x01` | primary FAT12 | `2048` | `2880` | `misc/fat12_1440K.hdf` |
| 2 | `0x06` | primary FAT16 | `8192` | `32768` | `misc/fat16_16M.hdf` |
| 3 | `0x0f` | extended container | `45056` | `264193` | EBR chain |
| 5 | `0x0c` | logical FAT32 | `45057` | `131072` | `misc/fat32_64M.hdf` |
| 6 | `0x07` | logical exFAT | `178177` | `131072` | `misc/exfat64M.hdf` |

It also writes DOSDriver examples under `misc/DOSDrivers/MBR/`:

```text
MBR12
MBR16
MBR32
MBREXF
```

Attach `misc/mbr_mixed.hdf` as a raw hardfile, update the `Unit` fields if your emulator assigns a different `uaehf.device` unit, then scan the whole disk:

```text
fatso-inspect mbr uaehf.device <unit> 311296
```

The scanner should report both primary partitions and the logical partitions from the EBR chain. You can then use `fatso-mount scan mbr` for dynamic devices, or adapt generated/static DOSDrivers, mount them, and run targeted tests such as:

```text
Mount MBR12:
Mount MBR16:
Mount MBR32:
Mount MBREXF:
fatso-fstest MBR12:FS_TEST
fatso-fstest MBR16:FS_TEST
fatso-fstest MBR32:FS_TEST
fatso-fstest MBREXF:FS_TEST
```

## RDB / hybrid MBR-RDB scanning

`fatso-inspect rdb` is a read-only helper for inspecting Amiga RDB-family blocks before attempting hybrid MBR/RDB writes. It scans the first RDB location blocks for `RDSK`, `PART`, `FSHD`, `LSEG`, and `BADB` identifiers, verifies block checksums, and traverses the RDB partition list when present. Each `PART` report includes the complete available `DosEnvec` geometry and transfer configuration (`BufMemType`, `MaxTransfer`, `Mask`, buffers, boot priority, and DosType), with warnings for malformed ranges, overflow, zero geometry, and sector-incompatible transfer limits.

Syntax:

```text
fatso-inspect rdb <device> <unit> <sectors> [flags] [scan_blocks]
fatso-inspect rdb plan-mixed
```

Examples:

```text
fatso-inspect rdb uaehf.device 2 311296
fatso-inspect rdb uaehf.device 2 311296 0 64
fatso-inspect rdb plan-mixed
```

For the current MBR-only mixed image, the scan is expected to report no RDB-family blocks. `plan-mixed` prints the proposed non-destructive hybrid layout plan:

- keep the MBR partition table/signature in sector 0 for PC/Mac detection
- also place `RDSK` in the first 256 bytes of block 0
- place the first RDB `PART` at block 1, `FSHD` at block 2, `LSEG` chain from block 3, and remaining `PART` blocks after the `LSEG` chain
- keep FAT payload partitions at their existing LBA offsets
- use RDB geometry `Surfaces=1`, `SectorsPerTrack=1`, so RDB cylinders map directly to LBAs

This is still planning only. `fatso-inspect rdb` does not write any disk blocks.

A disposable hybrid image can be generated on the host:

```sh
python3 tools/make_hybrid_mbr_rdb.py
```

This copies `misc/mbr_mixed.hdf` to `misc/hybrid_mbr_rdb.hdf`, keeps the sector-0 MBR partition table/signature, and writes PFS3-style RDB metadata into the reserved area before the first FAT partition:

| Block | RDB block | Purpose |
| ---: | --- | --- |
| 0 | `RDSK` + MBR | RigidDiskBlock in first 256 bytes; MBR partition table/signature preserved |
| 1 | `PART` | first RDB partition, `MBR12`, FAT12 payload at `2048..4927` |
| 2 | `FSHD` | filesystem header for embedded `fatso` handler |
| 3+ | `LSEG` | LoadSeg chain containing `build/fatso` |
| after `LSEG` | `PART` | remaining RDB partitions: `MBR16`, `MBR32`, `MBREXF` |

The generated RDB uses valid big-endian RDB checksums, embeds the current `build/fatso` handler binary as an RDB `LSEG` chain, and leaves all FAT/exFAT payload blocks untouched. The raw `.hdf` can be attached directly by emulators and by macOS with `-imagekey diskimage-class=CRawDiskImage`. Windows' built-in image mounter expects VHD/VHDX containers rather than arbitrary raw HDF files; for Windows smoke tests, wrap the raw image in a fixed VHD footer:

```sh
python3 tools/make_fixed_vhd.py misc/hybrid_mbr_rdb.hdf misc/hybrid_mbr_rdb.vhd
```

The `.vhd` contains the same sector data plus a 512-byte fixed-VHD footer. Build the canonical handler first:

```sh
make build/fatso
python3 tools/make_hybrid_mbr_rdb.py
```

To isolate hybrid-sector behavior from ordinary RDB behavior, generate a plain RDB control image without preserving the sector-0 MBR table/signature:

```sh
python3 tools/make_hybrid_mbr_rdb.py --pure-rdb --output misc/rdb_only.hdf
```

`tools/make_hybrid_mbr_rdb.py` embeds `build/fatso` by default. The normal distributed handler is deliberately linked as a single stripped Amiga hunk so the same file can be installed as `L:fatso` or embedded in an RDB `LSEG` chain. This matters because some AmigaOS/expansion.library RDB filesystem import paths reject or mishandle multi-hunk images, and may be less tolerant of optional hunk records such as `HUNK_SYMBOL`, even though `LoadSeg()` can load them normally. The generated `LSEG` chain uses full 512-byte, 128-long checksummed blocks with zero padding at the end of the executable, matching conservative RDB filesystem payload practice. The embedded `FSHD` leaves `fhb_FileSysName` empty, like the known-working PFS3AIO header, so the import path should treat it as a purely LSEG-backed filesystem. When started from an RDB-loaded DeviceNode with a nonzero `dn_SegList`, `fatso` also self-registers that seglist in `FileSystem.resource`, mirroring the PFS3AIO pattern so later matching RDB partitions can reuse the loaded filesystem.

The generator defaults to fatso's private `FTSO` DosType (`0x4654534f`) for both the `FSHD` and generated partition environments. For an emulator diagnostic image where an existing filesystem registration already owns `FTSO`, use a temporary unique type such as `DBG0`:

```sh
python3 tools/make_hybrid_mbr_rdb.py \
  --dos-type 0x44424730 \
  --output misc/hybrid_mbr_rdb_dbg0.hdf
```

This does not change FAT/exFAT on-disk data; it only prevents a matching pre-existing `FileSystem.resource` entry from being selected during the test. Test it with both scanners:

```text
fatso-inspect mbr uaehf.device <unit> 311296
fatso-inspect rdb uaehf.device <unit> 311296
```

Caveat: the embedded filesystem header and RDB partitions use private `DosType = 0x4654534f` (`FTSO`) so AmigaOS should select the embedded `fatso` `FSHD` instead of an existing CrossDOS/FileSystem.resource entry for `ID_MSDOS_DISK`. The `RDSK` flags are set to the PFS3-style `RDBFF_LAST | RDBFF_LASTLUN | RDBFF_LASTTID` value, the `FSHD` uses a full 128-long checksum and `PatchFlags = 0x1b0` (`StackSize`, `Priority`, `SegList`, and `GlobalVec`), and the RDB `DosEnvec` table size is kept to 16. Once running, the handler retains `ID_MSDOS_DISK` on its public volume node while reporting `ID_INTER_FFS_DISK` (`DOS\3`) through `InfoData` for Workbench compatibility. This layout is intended for disposable emulator images first; validate automount behavior carefully before using it on real media.

If the generated hybrid image still creates RDB `PART` DeviceNodes without importing the embedded `FTSO` filesystem, repeat the same boot test with `misc/rdb_only.hdf`. If the pure-RDB image imports `FTSO` but the hybrid one does not, the blocker is the sector-0 MBR/RDB coexistence rather than the handler or FSHD payload. Capture the boot state before running any helper:

```text
fatso-inspect filesystems
fatso-inspect devicenode MBR32:
List MBR32:
```

Expected successful native RDB automount evidence is an `FTSO` entry in `FileSystem.resource` at boot and RDB-created DeviceNodes with the patched handler fields (`dn_StackSize`, `dn_SegList`, and `dn_GlobalVec`). The legacy default `fatso-mount` mode still registers `L:fatso` and patches matching DeviceNodes that already exist. For raw drivers that expose RDB sectors but do not perform discovery, use:

```text
fatso-mount scan rdb <device> [unit|ALL] [sectors] [flags] [prefix]
fatso-mount scan rdb compactflash.device 0
```

The RDB mode defaults to `unit=ALL`, `sectors=0`, `flags=0`, and fallback prefix `FAT`. It strictly validates checksums, bounds, cycles, PART environments and overlaps before changing the DOS list. It imports only Fatso's private `FTSO` FSHD/LSEG contract, selects the highest compatible filesystem version, preserves each PART environment and `pb_DevFlags`, prefers the RDB drive name, and starts the resulting DeviceNodes. Running it again detects the same physical device/unit/flags/range and skips the existing node. Do not run `fatso-mount scan rdb` while a static or generic DOSDriver already has the same writable partition mounted.

RDB checksums detect corruption, not hostile code. Importing an embedded LSEG executes code supplied by the media. RDB mode therefore deliberately refuses arbitrary third-party DosTypes and unsafe FSHD patch fields, but it does not authenticate the embedded Fatso binary.

Real `compactflash.device` 1.21 testing distinguishes raw RDB access from native RDB discovery. On a 68060 A1200, `fatso-format ... hybrid YES` successfully created a checksum-clean 3.9 GiB hybrid card with one `FTSO` PART, an embedded 114-block handler LSEG chain, and matching FAT32 MBR partition. Reboot and first `OpenDevice` did not import that RDB. The new helper successfully scanned it through the physical driver, reconstructed and loaded the embedded handler, published the `FTSO` resource, added `FAT32:`, mounted the `CFRDB` FAT32 volume, passed handler checks and write/read/delete, and skipped the partition as a duplicate on a second invocation.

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

The final `YES` argument is required because formatting destroys existing data. The `action` form first performs a private non-destructive handler query, then calls DOS `Format()` with a selector understood by fatso's handler and always formats only the mounted volume; non-fatso targets are refused before inhibition. This is the user-facing way to request exFAT on blank or non-exFAT media. The standalone mount-name form resolves the DOSDriver entry and uses its `Device`, `Unit`, `Flags`, and geometry. Raw/superfloppy layout is the default. Hybrid MBR/RDB formatting repartitions an entire raw device, so it must be selected explicitly as `hybrid`; mount-name hybrid mode is accepted only when `LowCyl=0` and the configured sector span is dynamic/unknown or equals `TD_GETGEOMETRY`. Logical `fatso.device` views and `mfm.device` are refused by this mode. For a partition-mounted volume, use the device/unit form only after separately quiescing every volume on that device.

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

For hybrid formatting, the MBR partition type is `0x01` for FAT12, `0x06` for FAT16, `0x0c` for FAT32, and `0x07` for exFAT. The RDB side writes an `RDSK`, one automountable non-bootable `PART` with `DosType=0x4654534f` (`FTSO`), and an embedded `FSHD`/`LSEG` chain containing `L:fatso`. This makes the disk self-contained for RDB boot-time import and automounting; it should not require `fatso-mount` after reboot. Because the handler is embedded from `L:fatso`, hybrid formatting fails if that file is missing or unreadable, and users should make sure `L:fatso` is the current canonical `fatso` binary before formatting. After formatting, the tool mounts the new filesystem through FatFs, sets the label, syncs, remounts, refreshes hybrid metadata if needed, and prints the detected filesystem type.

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

The handler implements experimental volume-scoped `ACTION_FORMAT`, so AmigaDOS formatting tools can call `Format()` on a mounted fatso device. It never repartitions the containing device. The filesystem type selection is intentionally not based on the public device name (`FAT0:`, `PC0:`, etc.):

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
Format DRIVE FAT32: NAME FAT32TEST
Format DRIVE EXFAT: NAME EXFATTEST
```

Important limitations:

- `ACTION_FORMAT` changes only the mounted volume. It does not widen explicit partitions, replace an MBR, or create RDB metadata.
- Automatic handler-side hybrid conversion was removed after it triggered an AmigaOS Guru: embedding the handler required DOS pathname I/O on `L:fatso` while servicing a filesystem packet, which can reenter dos.library. The original MBR remained unpublished during the failed experiment.
- Use standalone `fatso-format ... hybrid YES` for topology changes. It runs as an ordinary process, can safely read `L:fatso`, and publishes sector zero last.
- The target must not have open files/locks/Workbench windows; the handler returns `ERROR_OBJECT_IN_USE` if it sees active user objects.
- Standalone `hybrid` formatting remains the explicit path for repartitioning other whole raw devices. A mount-name target must already describe the whole disk; partition-mounted callers must use an explicitly identified device/unit only after quiescing every sibling volume.
- Start with disposable images and verify afterwards with `fatso-fstest fatfs`, `fatso-inspect mbr`, `fatso-inspect rdb`, `List`, and `fatso-fstest`.

CLI `Format DRIVE ... NAME ...`, `QUICK`, and explicit `fatso-format action ... exfat` formatting have been validated on disposable images. Confirmed standalone exFAT hybrid formatting produced checksum-clean MBR/RDB/FSHD/LSEG metadata, boot-time RDB import after an emulator-process restart, and a complete passing `dostest` suite.

## Charset policy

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

This is intentionally not full Unicode support. FAT LFN stores Unicode internally, but with `FF_LFN_UNICODE = 0`, FatFs converts through CP850 at the API boundary. Supporting arbitrary Unicode names would require switching FatFs to a Unicode API mode, such as UTF-8, and adding a broader Amiga-side conversion policy. The deferred post-0.1 design is recorded in [`docs/unicode-policy.md`](docs/unicode-policy.md).

## Mount example

`misc/DOSDrivers/Examples/fatso.mount.example` is a DOSDrivers-style single-device file. In this format, the device name comes from the filename, so install or rename it as the device name you want, for example:

```text
Copy misc/DOSDrivers/Examples/fatso.mount.example DEVS:DOSDrivers/FAT0
Mount FAT0:
```

Do not include a leading `FAT0:` label in a DOSDrivers-style file. That label belongs only in an old multi-entry MountList used via `Mount FAT0: FROM some-mountlist`.

The examples use `DosType = 0x4d534400` (`ID_MSDOS_DISK`, `MSD\0`). If you already installed a DOSDriver from an older example, update its `DosType` too before retesting Workbench icon behavior.

## Documentation

`guide/generated/fatso.guide` is the generated AmigaGuide manual covering installation, mounting, MBR scanning, formatting, diagnostics, DOSDriver fields, Workbench notes, and troubleshooting. Shared source sections live under `guide/src/` and are rendered with `tools/make_guides.py`. In the release archive it is copied to the archive root as `Fatso Manual`; on AmigaOS, open it with AmigaGuide or MultiView, for example:

```text
MultiView "Fatso Manual"
```

Workbench 2.0 does not include MultiView, so it requires a compatible third-party AmigaGuide viewer. The Fatso distributions include the manuals and their icons, but do not redistribute a viewer.

Workbench `.info` sidecar icons are included for both generated manuals and the mount examples. The authored icon artwork lives under `icons/`; release-specific Drawer, Tool, Project, and Disk icons are generated under `build/generated/icons/`. The production archive installs the Fatso Tool artwork as `C/fatso-mount.info`. Edit its Tool Types with Workbench `Information...` to configure `MODE=SCAN`, `TYPE=MBR|RDB`, `DEVICE`, `UNIT`, `SECTORS`, `FLAGS`, `PREFIX`, or `HANDLER` for Workbench-launched scans.

## Installing from a release archive

The production archive is `dist/fatso-<version>.lha`. It contains `Fatso Manual`, the `Install Fatso` Commodore Installer script and Project icon, `L/fatso`, `C/fatso-format`, `C/fatso-mount`, `C/fatso-monitor`, Workbench icons, and example `DOSDrivers/` entries. Diagnostics are released separately as `dist/fatso-diag-<version>.lha`, containing its own `Install Fatso Diag.` Installer entry point, the diagnostic command suite, test-only `fatso-test.device`, experimental `NSDTEST` entry, and `Fatso Diag. Manual` with its Workbench icon.

A convenience distribution disk is available as `dist/fatso-complete-<version>.adf`. Its single `Install Fatso` project can install production Fatso, diagnostics, optional test infrastructure, and stable `compactflash.device` 1.44 from the maintained `pulchart/cfd` fork. The Installer runs `HasPCMCIA QUIET` from the disk and selects the version-aware driver option by default when AmigaOS exposes `card.resource`; it remains unchecked on machines without that interface, diagnostics remain optional in both cases, and Average or Expert users can override the selections. When the driver is selected, its configuration page uses radio buttons for the compatible 68000 tier or optimized 68020+ tier. On a detected PCMCIA system, `HasPCMCIA` is installed automatically with the driver; Novice mode uses the compatible 68000 build. A newer installed version is preserved, and removal deliberately leaves the driver and helper in place because they may be used independently. The ADF carries the tagged corresponding-source snapshot, LGPL text, and upstream README in `ThirdParty/cfd/`. It does not install the fork's separate experimental automount stack, so removable-media discovery remains under the explicitly selected `fatso-monitor` mode. Neither normal LHA archive contains `compactflash.device`. The ADF is a distribution disk, not a boot disk, and still requires the standard Commodore Installer command on the target system.

Release targets generate the three final Installer scripts from shared modules under `installer/`, recreate only their own `dist/` staging trees, and preserve emulator images and other retained artifacts under `build/`. Run `make check-installers` to regenerate and structurally validate the scripts.

On AmigaOS, extract the archive and enter the drawer:

```text
lha x fatso-0.1-alpha11.lha RAM:
CD RAM:fatso-0.1-alpha11
```

From Workbench, double-click the `Install Fatso` Project icon. It uses the standard Commodore Installer and supports both installation/update and removal. The `Installer` command must be available on the Amiga; Fatso does not redistribute the separately licensed Installer executable. For Shell-based testing, the equivalent invocation is:

```text
Installer "Install Fatso" "Fatso 0.1-alpha11" AVERAGE AVERAGE
```

The safe production default copies only `L:fatso` and the Fatso `C:` tools. AmigaGuide documentation is a separate unchecked option. When selected, Installer asks for a drawer, preferring `HELP:Fatso` when the `HELP:` assign exists and otherwise suggesting `SYS:Documentation/Fatso`. Raw/superfloppy and MBR DOSDriver examples are separate unchecked options because their device names, units, and geometry are site-specific. The MBR examples are installed in `DEVS:DOSDrivers/MBR`, where they are not automatically mounted. For most MBR disks, leave both options off and use `fatso-mount scan mbr` instead.

Average and Expert users can also ask Installer to manage one stable `FATSO-MONITOR` block in `S:User-Startup`. The default does not change startup; the MBR and RDB choices add an asynchronous `fatso-monitor` command for `compactflash.device` unit 0. The remove choice deletes the complete managed section from `S:User-Startup`. Do not configure both this monitor and a static `CF0` DOSDriver for the same writable partition.

The same Installer script can remove the handler and tools. It offers to remove the managed monitor section for the next boot, but a monitor already running must still be stopped with `Status` and `Break <process> C`. Removing DOSDriver examples requires another explicit choice and deletes only Fatso's known example filenames; it does not remove unrelated files or the containing drawers.

Manual core install is simply:

```text
Copy L/#? L:
Copy C/#? C:
```

Then copy only the DOSDrivers you actually want to `DEVS:DOSDrivers/` or keep them in `Storage/DOSDrivers/` and mount manually.

## Versioning and release archive

### 0.1-alpha11

- Split the former all-in-one probe into focused `fatso-diag`, `fatso-check`, `fatso-fstest`, `fatso-devtest`, `fatso-inspect`, and `fatso-wbtest` commands with no legacy compatibility aliases
- Separated production and diagnostic LHA packages, keeping test-only device infrastructure out of the normal release
- Expanded the read-only `fatso-check` report with handler identity, filesystem and mount state, media class, 64-bit block range, selected I/O paths, latest command/error details, fallback count, and actionable fail-closed guidance
- Hardened NSD64/ETD64 fallback and removable-media generation handling, backed by the test-only `fatso-test.device` proxy and validated on 68000, 68020, and 68030 profiles
- Integrated RDB-to-MBR mirroring as `fatso-format mirror-rdb`, removed the separate `fatso-disco` command, and made FAT12/FAT16 inference use validated BPB cluster counts rather than optional filesystem-label text
- Added separate production and diagnostic Commodore Installer projects with safe defaults, Pretend support, targeted removal, and explicitly optional DOSDriver/test-device installation
- Validated `fatso-check` and the complete 153-assertion filesystem regression suite on AmigaOS 2.05, 3.1, and 3.2.2.1, including a cycle-exact 68000 A600 with 2 MiB RAM and the rebuilt hybrid MBR/RDB image on an explicitly configured Rev 6 68060 profile

### 0.1-alpha10

- Reduced per-handler heap use by keeping the long-lived volume context on the configured 16 KiB handler stack; command-line tools still allocate their context because the invoking shell stack is uncontrolled
- Routed mounted FatFs sector I/O directly through the owning embedded `FATFS` context, avoiding task-registry lookup on normal read/write paths and reducing formatter/probe state allocation
- Corrected formatter-created hybrid RDB data partitions to be automountable but non-bootable, matching the canonical hybrid image generator
- Validated conservative whole-disk single-partition MBR selection for FAT32 and exFAT on AmigaOS 3.2.2.1
- Validated complete FAT32 and exFAT hybrid formatting, MBR/RDB metadata, embedded-handler boot discovery, volume identity, and `fatso-fstest` after full Amiberry restarts
- Documented that Amiberry hybrid/RDB hardfiles require geometry autodetection (`0,0,0`) rather than an explicit synthetic whole-disk geometry

### 0.1-alpha9

- Made handler and tool volume ownership explicit, isolating per-task state for independently running handlers that share an RDB-loaded segment
- Confirmed that `DOS\3` reporting also prevents open Workbench drawers from closing after volume rename and `Show All Files` changes
- Updated the FatFs core to R0.16 patch 2 with fixes for CVE-2026-6682, CVE-2026-6687, and CVE-2026-6683
- Replaced the modified vendored FatFs copy with a pinned, pristine Git submodule plus a small checked Fatso integration patch
- Preserved per-handler FatFs state for shared RDB segments and Windows/macOS-compatible exFAT upcase-table generation
- Reorganized diagnostics, mounting utilities, standalone tools, and Fatso-specific FatFs integration into focused source directories
- Validated FAT12, FAT16, FAT32, and exFAT regression suites and Workbench volume identity on AmigaOS 2.05, 3.1, and 3.2.2.1

### 0.1-alpha8

- Eliminated redundant hybrid-RDB `MBR*:MSD` Workbench icons by reporting the established `DOS\3` compatibility type through `InfoData`, while preserving accurate `MSD\0` public volume identity and private `FTSO` RDB identity
- Stabilized volume identity across lazy remounts and added `fatso-wbtest trace identity` diagnostics to compare all public volume-pointer paths
- Hardened destructive formatting: mounted devices are inhibited around raw access, partition offsets and geometry are honored, numeric/range inputs are validated strictly, and FAT/exFAT labels are rejected before writes when invalid
- Enforced partition bounds and complete block transfers, and made `ACTION_FLUSH` sync open writable files before flushing the device
- Corrected canonical `ACTION_SET_PROTECT` packet decoding and tightened hidden leading-dot name fallback
- Validated emulator/hardfile behavior on AmigaOS 2.05, 3.1, and 3.2.2.1; real-hardware validation remains pending

### 0.1-alpha7

- Added opt-in `fatso-mount icon-cleanup [APPLY] [alias-prefix]` for hybrid-RDB Workbench fallback icons, with lock-backed aliases and handler-owned RDB-node detachment
- Added case-insensitive label collision handling and non-persistent `NAME-2` presentation fallbacks, including AmigaOS 3.2 startup handling
- Added a disposable duplicate/blank-label hybrid-RDB test-image mode
- Validated icon cleanup on AmigaOS 2.0, 3.1, and 3.2

### 0.1-alpha6

- Fixed an AmigaOS 2.0/68000 handler-startup address error: odd packet values can no longer be misidentified as direct `DeviceNode` or `FileSysStartupMsg` pointers after `TypeOfMem()` accepts their containing allocation

### 0.1-alpha5

- GCC/libnix migration and custom handler startup, contributed through Stefan's GCC-support PR [#1](https://git.uhc.fyi/UHC/fatso/pulls/1)
- LTO enabled by default, with explicit `utility.library` initialization for GCC arithmetic helpers
- Per-handler object and FatFs state isolation plus serialized device I/O for safe concurrent RDB handler tasks
- Hybrid generator marks FAT/exFAT data partitions non-bootable
- Documented classic Workbench 3.1's cosmetic hybrid-RDB device icons; they are not duplicate mounted volumes

The package version is kept in `VERSION` and is embedded into the handler/tools at build time. The command-line tools accept `version` or `--version`.

Maintainers can build an Amiga release archive with:

```sh
make release
```

## Building from source

End users should normally install from a release archive. The source tree is useful for development, rebuilding tools, and generating test images.

The source repository is:

```sh
git clone --recurse-submodules https://git.uhc.fyi/UHC/fatso.git
cd fatso
```

FatFs is pinned as a Git submodule. If the repository was cloned without `--recurse-submodules`, initialize it before building:

```sh
git submodule update --init --recursive
```

The Makefile uses the `m68k-amigaos-gcc` cross compiler and the libnix `nix20` runtime. Put the GCC cross tools in `PATH`, then run a clean rebuild of the handler and Amiga-side tools:

```sh
make clean all
```

`make debug` performs a safe clean rebuild of the same handler/tools without enabling handler-side DOS file logging. Do not enable DOS-file logging for normal Workbench testing: writing `SYS:fatso.log` from inside packet handling can reenter DOS and make Workbench rename/delete paths crash.

There is an explicit unsafe diagnostic target for narrow CLI/emulator experiments only:

```sh
make unsafe-log
```

The default tool prefix is `m68k-amigaos-`. `CROSS_COMPILE`, `CC`, `CPUFLAGS`, `CRTFLAGS`, `LTOFLAGS`, `CPPFLAGS`, `CFLAGS`, and `LDFLAGS` can be overridden from the command line. For example, to use a toolchain outside `PATH`:

```sh
make CROSS_COMPILE=/opt/amiga/bin/m68k-amigaos- clean all
```

`NDK32_ROOT` is only used by `make release` to copy stock Workbench icons; it is not used for compilation. Set it to an AmigaOS 3.2 NDK tree when producing a release archive. `make release-adf` creates the combined 880 KiB distribution disk with `xdftool`; it verifies the pinned `pulchart/cfd` v20260614 source snapshot and both `compactflash.device` 1.44 CPU-tier checksums before staging them. `make release-all` produces both LHA archives and the ADF.

The default build uses `-std=c99 -Os -flto=auto` for 68000 and links command-line tools against libnix. The handler uses a minimal GCC startup that does not consume the DOS startup packet as a Workbench message. A dedicated linker script merges its code, data, and BSS into one stripped load segment so `build/fatso` remains suitable for both `L:fatso` and RDB `LSEG` embedding.

The pristine FatFs sources live under `third_party/fatfs`. Fatso-owned configuration and integration files live under `config/fatfs`, `src/fatfs`, and `patches/fatfs`; the build copies upstream `ff.c` into `build/generated/fatfs` and applies a checked patch there. The patch provides task-local mount state for shared RDB handler segments, routes mounted-volume I/O through the owning context without repeated Exec task lookup, and generates the standard Windows/macOS-compatible exFAT upcase table without modifying the submodule. Raw `f_mkfs()`/`f_fdisk()` operations retain FatFs's standard physical-drive callback ABI and use the small task binding because those paths have no mounted `FATFS` object.

The FatFs configuration is size/memory oriented while keeping write, exFAT, LFN, label, protection/date, and formatting support enabled: LFN work buffers are allocated on the handler stack (`FF_USE_LFN=2`), and file data uses the shared FatFs sector window (`FF_FS_TINY=1`) instead of a private 512-byte buffer per open file.

## Amiga-side diagnostics and regression tests

Diagnostics are distributed separately in `fatso-diag-<version>.lha`. Its `Install Fatso Diag.` Project installs only the six `C:` commands by default. The test-only `fatso-test.device` and `NSDTEST` entry require explicit selection, and `NSDTEST` is placed in `DEVS:DOSDrivers/Experimental` so it is not mounted by the normal startup scan. `fatso-diag` is a small index that points to focused commands:

```text
fatso-check <mountname:>     ; read-only handler/media/I/O-path status
fatso-fstest [mode] [path]   ; AmigaDOS filesystem regression tests
fatso-fstest fatfs ...       ; direct FatFs mount/encoding probe
fatso-devtest io ...         ; raw OpenDevice and opt-in TD64 tests
fatso-devtest iobench VOL:   ; read-only request-size benchmark
fatso-devtest devproxy ...   ; test-only NSD64/ETD64 proxy control
fatso-inspect mbr ...        ; raw/VBR/MBR scanner
fatso-inspect rdb ...        ; RDB/PART/FSHD/LSEG scanner
fatso-inspect devicenode ... ; inspect a DOS DeviceNode
fatso-inspect filesystems    ; inspect FileSystem.resource
fatso-inspect volumes        ; inspect the DOS volume list
fatso-wbtest epoch ...       ; removable-media epoch tests
fatso-wbtest trace ...       ; Workbench-style lock/rename traces
```

`fatso-devtest io media <device> <unit> [flags]` reports `TD_GETGEOMETRY`, removable classification, `TD_CHANGENUM`, `TD_CHANGESTATE`, write-protection, and drive-type results without writing. `fatso-devtest io read64 <device> <unit> <offset-high> <offset-low> [flags]` performs a read-only legacy `TD_READ64` and prints the first 16 bytes. `fatso-devtest io write64check <device> <unit> <offset-high> <offset-low> [flags] YES` performs a destructive-in-principle diagnostic outside the filesystem handler: it reads one 512-byte sector with legacy `TD_READ64`, writes the exact same bytes back with `TD_WRITE64`, then rereads and compares. Use `write64check` only on disposable, unmounted media; although the payload is unchanged, the physical write is real.

`fatso-devtest iobench <mountname:>` resolves the mounted DeviceNode's device, unit, partition range, `MaxTransfer`, `Mask`, and `BufMemType`, preferring Fatso's live selected range over whole-disk `DosEnvec` geometry. It repeatedly reads the same small range with sector-aligned maximum request sizes up to the lesser of the configured limit, selected partition size, and a 256 KiB benchmark ceiling, reports throughput and command counts, and verifies that every size produces the same checksum. It never writes and does not discover a controller's maximum safe transfer size; keep the volume idle while it runs, and treat it only as a performance comparison within already trusted RDB/MountList limits. The initial benchmark uses plain classic 32-bit `CMD_READ`, so it refuses partitions whose selected byte range starts at or above 4 GiB, unclassified devices, and removable mounts that do not explicitly expose automatic or explicit legacy-removable mode through live Fatso status ABI v4. Even a strict generation-protected mount is refused because the benchmark itself does not issue `ETD_READ`. In legacy mode it warns against removal during the benchmark and permits the same classic read policy as the handler.

`fatso-check <mountname:>` is the read-only first-line health check. It verifies Fatso handler identity, root lock/examine and volume information, and reports the handler release, volume label, FAT/exFAT type, validation/write-protection state, media class, block range, selected high-offset read/write paths, latest block command, fallback count, and—when status ABI v3 is available—the configured `MaxTransfer`, effective bounce-buffer size, `Mask`/alignment, configured and allocated memory types, block size, unit, and device flags. Status ABI v4 also reports `TD_CHANGENUM`/`TD_CHANGESTATE` support and whether legacy-removable mode is automatic, explicitly enabled, or disabled by `FTSTRICT`. Its private status packet is versioned and size-negotiated; ordinary root checks may cause normal filesystem reads, but the checker performs no writes or DOS file logging. On removable media above 4 GiB without ETD64 it explains the deliberate fail-closed result and points to `fatso-devtest`. The 15.9 KiB checker runs alongside one active handler on a stock 2 MiB A600; on a classic lazy MountList entry, access the volume once first so DOS does not need to load the handler and checker simultaneously. The test-only `make test-device` target also builds small standalone `fatso-devproxy` and `fatso-iostatus` tools for 2 MiB systems that cannot load a grouped diagnostic after the handler has mounted.

For removable-media testing, `fatso-wbtest epoch FAT0: <eject-marker> <insert-marker>` opens a file and lock on the current medium, then waits for host-created marker files around an A→empty→B swap. It checks stale I/O rejection, repeated `ACTION_DISK_CHANGE`, distinct DOS volume nodes, stale lock rejection, replacement-media writes across stale close/unlock, and removal of the retired node after its final reference. `fatso-wbtest epoch auto FAT0:` performs the same swap through ordinary root access with no explicit disk-change packets, while `auto-direct` tests direct A→B replacement without an empty-drive access. `fatso-wbtest epoch async FAT0:` verifies that the `trackdisk.device` interrupt listener retires A and publishes B in the DOS volume list before the probe accesses `FAT0:`. The default markers are `Share:fatso/build/epoch-eject.go` and `Share:fatso/build/epoch-insert.go`; the waits yield and time out after roughly two minutes. One-shot `reidentify`, `inhibit`, and `die` modes exercise their corresponding packets.

`fatso-fstest` is the AmigaDOS regression-test executable. It accepts the following modes (the mode and target may be given in either order):

```text
fatso-fstest [volume:path]
fatso-fstest sharing [volume:path]
fatso-fstest names [volume:path]
fatso-fstest root [volume:path]
fatso-fstest metadata [volume:path]
fatso-fstest semantics [volume:path]
fatso-fstest observe [volume:path]
fatso-fstest diskfull [volume:path]
fatso-fstest writeprotect-create [volume:path]
fatso-fstest writeprotect-check [volume:path]
fatso-fstest writeprotect-cleanup [volume:path]
fatso-fstest persist-create [volume:path]
fatso-fstest persist-check [volume:path]
```

`semantics` combines the `sharing`, `names`, `root`, and `metadata` suites. Lines beginning with `OBSERVE` record platform behavior whose policy is not yet asserted; they do not affect the pass/fail result.

`observe` is a non-asserting reference-filesystem comparison suite for Fatso, FFS, PFS3AIO, and similar handlers. It records lock/open sharing, rename/delete, descendant-lock, and root-operation results with their `IoErr()` values. Setup or cleanup failures still fail the run, so `OBSERVATION SUITE COMPLETED` means that the measurements are usable, not that any particular filesystem policy was expected.

`diskfull` is a destructive capacity/recovery test intended only for a disposable small image. It refuses to run when the target reports more than 8 MiB free. The suite fills one fixture file, verifies short-write `ERROR_DISK_FULL` reporting and committed data, deletes the filler, confirms free-space recovery, and verifies that ordinary writes work afterward.

Write-protected-media coverage is a three-phase workflow. Run `writeprotect-create` while writable, remount/restart with the image write-protected and run `writeprotect-check`, then restore writable mode and run `writeprotect-cleanup`. The check verifies `ID_WRITE_PROTECTED`, read access, and rejection of update/create/delete/rename/metadata/`ACTION_FORMAT` operations with `ERROR_DISK_WRITE_PROTECTED`. It suppresses expected DOS requesters during the negative checks.

Typical emulator workflow:

```text
Copy build/fatso L:fatso
Copy build/fatso-format C:fatso-format
Copy build/fatso-mount C:fatso-mount
Copy build/fatso-monitor C:fatso-monitor
Mount FAT0:
fatso-fstest
```

The default test suite covers:

- create/read/delete with ASCII and accented filenames
- LFN display and lookup
- accented rename
- directory create/rename/delete, including nested files
- replace with shorter content
- seek overwrite and append
- large chunked binary write/read
- `MODE_READWRITE` create/update
- `SetFileSize()` truncate/extend behavior
- `SetFileDate()`
- `SetProtection()`
- `Flush()`
- compatibility helpers/packets:
  - `SameLock()` plus direct `ACTION_SAME_LOCK`
  - `ExamineFH()`
  - `DupLockFromFH()`
  - `ParentOfFH()`
  - `OpenFromLock()`
  - `NameFromLock()`
  - `NameFromFH()`
- negative/error cases:
  - missing file open/lock/delete
  - protected file update/replace rejection
  - directory-as-file rejection
  - non-empty directory deletion rejection
  - rename-over-existing rejection
  - too-long path rejection

The focused semantic suites add coverage for multiple locks and open-object mutation, locked directories and descendants, invalid and legal FAT long-name characters, 254/255/256-byte component boundaries, the internal 511/512-character path boundary, forbidden root mutations, protection-mask mapping, and FAT timestamp rounding and clamping.

Persistence test mode:

```text
fatso-fstest persist-create
; reboot or remount the volume
fatso-fstest persist-check
```

`fatso` replies to `ACTION_SAME_LOCK` using the compatibility values needed for public `SameLock()` to match the documented `LOCK_SAME` / `LOCK_SAME_VOLUME` behavior on the tested AmigaOS 2.x Workbench path.

## Manual Workbench checklist

After installing the handler and DOSDriver:

1. Boot with `ACTIVATE = 1` and confirm the volume icon appears without first accessing `FAT0:` from Shell.
2. Open the disk icon from Workbench.
3. Create, rename, and delete a drawer/file from Workbench if desired.
4. With the volume window open, use Workbench `Rename...` on the disk icon and confirm:
   - the icon label updates
   - the open window remains open and retitles normally
   - the new label persists after reboot/remount
5. Toggle `Show All Files` for the open volume window and confirm the setting changes without closing the window.
6. Confirm no placeholder `FAT0:MSD\0` or redundant `<RDB device>:MSD` icon appears.

In current `DOS\3` testing, Workbench volume windows remain open both when the disk is renamed and when `Show All Files` is changed. The earlier window-closing behavior was observed with the old `InfoData` identity and is no longer considered a current known caveat.

## exFAT status and plan

FatFs exFAT support is enabled for small-volume experiments. fatso's formatter uses the standard compressed exFAT upcase table (`5836` bytes, checksum `0xe619d30d`) because macOS and Windows are stricter about this during automount than FatFs' default generated table.

FatFs configuration:

```c
#define FF_FS_EXFAT 1
#define FF_LBA64 0
```

Current validation covers a 64 MiB raw exFAT hardfile on `uaehf.device` with:

- `fatso-fstest fatfs uaehf.device 3 131072 0 encoding`
- manual CLI create/read/delete
- the same manual Workbench create/rename/delete behavior observed on FAT12/16/32
- `fatso-fstest EXFAT:FS_TEST` passing with `ALL TESTS PASSED`

Fatso now plans and dispatches block I/O across the classic 4 GiB byte-offset boundary. It prefers NSD-advertised 64-bit commands and uses legacy `TD_READ64`/`TD_WRITE64` conservatively on fixed media; removable high-offset access requires generation-protected NSD ETD64 commands. The supported address model is deliberately limited to 512-byte MBR LBAs through `0xffffffff` (approximately 2 TiB). GPT and larger address spaces are unsupported.

Disk capacity and individual-file capacity are separate. Classic AmigaDOS file sizes and positions are signed `LONG` values, so Fatso permits data access only for files through `0x7fffffff` bytes (2 GiB minus one). Larger host-created FAT/exFAT files remain visible with a saturated reported size of `0x7fffffff` and may be locked, examined, renamed, or deleted, but input, update, replacement/truncating opens, reads, writes, seeks, and `SetFileSize()` are rejected with `ERROR_OBJECT_TOO_LARGE`. Ordinary writes and resizing are prevented from crossing the same limit; Fatso never exposes a misleading readable prefix of an oversized file. A sparse Amiberry hardfile with a FAT16 partition beginning at LBA 8,388,609—512 bytes beyond the 4 GiB boundary—mounted read/write and passed a create/read/delete smoke test plus the complete `fatso-fstest`. The private `iostatus` query proved that Amiberry used successful legacy `TD_READ64`/`TD_WRITE64`. The test-only `fatso-test.device` proxy then validated one-shot stale advertised-NSD64 read/write fallback, removable ETD64 read/write success without legacy fallback, generation-mismatch rejection before backing I/O, and fail-closed removable access when ETD64 is unavailable. Representative real-device validation remains pending.

Classic AmigaDOS 2.x packet APIs still expose many file sizes, offsets, and disk block counts as 32-bit `LONG`. `fatso` now clamps public metadata where possible and rejects file offsets/sizes or classic `CMD_READ`/`CMD_WRITE` byte offsets that would overflow current 32-bit assumptions, but large exFAT files/volumes still need fuller policy and 64-bit I/O before large-media behavior should be considered supported.

The production DosEnvec geometry and classic transfer calculations live in the portable `src/io_limits.c` module. Run `make check-overflow` to compile it natively with strict warnings and exercise synthetic boundary cases without allocating multi-gigabyte images. Coverage includes 32-bit add/multiply overflow, the full-cylinder `+1` wrap, first-block/count overflow, the last legal classic byte offset, the first illegal sector, media bounds, and aligned/unaligned/sub-sector `MaxTransfer` planning.
