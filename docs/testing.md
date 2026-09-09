# Testing and diagnostics

[Getting started](../README.md#getting-started) · [Documentation map](../README.md#documentation)

Start with the read-only checks below. Filesystem regression tests write files; raw write tests and formatting require disposable media. Examples using `uaehf.device` assume emulator hardfiles with the stated units and geometry.

## First check

After installing the separate diagnostic package, run these commands in an Amiga Shell. Replace `FAT0:` with your mounted device name:

```text
List FAT0:
fatso-check FAT0:
```

Expect a readable directory and a report identifying Fatso, the filesystem type, and the mounted media. Accessing the volume first also helps a low-memory system avoid loading the handler and checker at the same time. If it fails, see [Troubleshooting](user-guide.md#troubleshooting) before trying tests that write.

For a deliberate write test, use a new directory on disposable mounted media:

```text
fatso-fstest FAT0:FS_TEST
```

The expected result is `ALL TESTS PASSED`. This suite creates, changes, and deletes files. It is not a prerequisite for ordinary use.

## On this page

- [Diagnostic command reference](#amiga-side-diagnostics-and-regression-tests)
- [Generate hardfile fixtures](#hardfile-test-images)
- [Workbench tests](#manual-workbench-checklist)
- [RDB and hybrid fixtures](#rdb-and-hybrid-test-fixtures)
- [Mixed MBR fixture](#mixed-mbr-test-image)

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

`fatso-check <mountname:>` is the read-only first-line health check. It verifies Fatso handler identity, root lock/examine and volume information, and reports the handler release, volume label, FAT/exFAT type, validation/write-protection state, media class, block range, selected high-offset read/write paths, latest block command, fallback count, and—when status ABI v3 is available—the configured `MaxTransfer`, effective bounce-buffer size, `Mask`/alignment, configured and allocated memory types, block size, unit, and device flags. Status ABI v4 also reports `TD_CHANGENUM`/`TD_CHANGESTATE` support and whether legacy-removable mode is automatic, explicitly enabled, or disabled by `FTSTRICT`. Its private status packet is versioned and size-negotiated; ordinary root checks may cause normal filesystem reads, but the checker performs no writes or DOS file logging. On removable media above 4 GiB without ETD64 it explains the deliberate fail-closed result and points to `fatso-devtest`. The checker has been tested alongside one active handler on a stock 2 MiB A600; on a classic lazy MountList entry, access the volume once first so DOS does not need to load the handler and checker simultaneously. The test-only `make test-device` target also builds small standalone `fatso-devproxy` and `fatso-iostatus` tools for 2 MiB systems that cannot load a grouped diagnostic after the handler has mounted.

### Removable-media tests

For removable-media testing, `fatso-wbtest epoch FAT0: <eject-marker> <insert-marker>` opens a file and lock on the current medium, then waits for host-created marker files around an A→empty→B swap. It checks stale I/O rejection, repeated `ACTION_DISK_CHANGE`, distinct DOS volume nodes, stale lock rejection, replacement-media writes across stale close/unlock, and removal of the retired node after its final reference.

`fatso-wbtest epoch auto FAT0:` performs the same swap through ordinary root access with no explicit disk-change packets, while `auto-direct` tests direct A→B replacement without an empty-drive access. `fatso-wbtest epoch async FAT0:` verifies that the `trackdisk.device` interrupt listener retires A and publishes B in the DOS volume list before the probe accesses `FAT0:`.

The default markers are `Share:fatso/build/epoch-eject.go` and `Share:fatso/build/epoch-insert.go`; the waits yield and time out after roughly two minutes. One-shot `reidentify`, `inhibit`, and `die` modes exercise their corresponding packets.

### Filesystem test modes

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

### Filesystem regression coverage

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

## Hardfile test images

Run these commands on the build host, from the repository root, with the cross compiler configured as described in [Building from source](development.md#building-from-source).

The repository's development workspace uses raw, non-RDB hardfile images for filesystem regression testing. The image files are ignored build/test artifacts and can be regenerated locally:

```sh
make test-images
```

This builds a native host formatter around the same patched FatFs core used by Fatso, creates deterministic empty FAT12/FAT16/FAT32/exFAT images under `build/test-images/`, composes `mbr_mixed.hdf` and `hybrid_mbr_rdb.hdf`, and writes `manifest.json` with sizes and SHA-256 hashes. It requires no disk attachment, root privileges, or host filesystem formatter. The generator remounts every raw filesystem through FatFs, verifies labels/types, checks that MBR/hybrid payloads are unchanged, validates RDB checksums and chains, and reconstructs the embedded LSEG payload to compare it with `build/fatso`.

Use `make test-images-repro` to run the complete process twice and compare every image byte-for-byte. The generated images remain in `build/test-images-a/` and `build/test-images-b/`; copy a validated set to `misc/` explicitly when updating emulator fixtures.


| Image | Filesystem | Size | Label | Sectors | `HighCyl` | DOSDriver |
| --- | --- | ---: | --- | ---: | ---: | --- |
| `misc/fat12_1440K.hdf` | FAT12 | 1,440 KiB | `FAT12TEST` | `2880` | `2879` | `misc/DOSDrivers/FAT12` |
| `misc/fat16_16M.hdf` | FAT16 | 16 MiB | `FAT16TEST` | `32768` | `32767` | `misc/DOSDrivers/FAT16` |
| `misc/fat32_64M.hdf` | FAT32 | 64 MiB | `FAT32TEST` | `131072` | `131071` | `misc/DOSDrivers/FAT32` |
| `misc/exfat64M.hdf` | exFAT | 64 MiB | `EXFAT95` | `131072` | `131071` | `misc/DOSDrivers/EXFAT` |

The DOSDriver entries assume the images are attached to an emulator as raw hardfiles on `uaehf.device` units 0 through 3 respectively. Adjust `Device` and `Unit` if your emulator assigns different units. In FS-UAE, beware that `uaehf.device` unit numbers may be compacted across occupied hardfile slots: leaving an earlier hardfile slot empty can shift later images down to lower unit numbers.

If `fatso-fstest fatfs` reports `err=218` (`ERROR_DEVICE_NOT_MOUNTED`), first verify the actual `uaehf.device` unit with `fatso-devtest io`/`fatso-fstest fatfs` and update the DOSDriver `Unit` field. The handler derives its initial fallback volume name from the DOSDriver node name, so these can be mounted as `FAT12:`, `FAT16:`, `FAT32:`, and `EXFAT:` without requiring a `FAT0:` device. Install them by copying the desired files to `DEVS:DOSDrivers/`, for example:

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

For a manual macOS alternative, create and format a disposable image as follows. Prefer the deterministic `make test-images` workflow above when maintaining regression fixtures.

```sh
cd fatso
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


## RDB and hybrid test fixtures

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

Caveat: the embedded filesystem header and RDB partitions use private `DosType = 0x4654534f` (`FTSO`) so AmigaOS should select the embedded `fatso` `FSHD` instead of an existing CrossDOS/FileSystem.resource entry for `ID_MSDOS_DISK`.

The `RDSK` flags are set to the PFS3-style `RDBFF_LAST | RDBFF_LASTLUN | RDBFF_LASTTID` value, the `FSHD` uses a full 128-long checksum and `PatchFlags = 0x1b0` (`StackSize`, `Priority`, `SegList`, and `GlobalVec`), and the RDB `DosEnvec` table size is kept to 16. Once running, the handler retains `ID_MSDOS_DISK` on its public volume node while reporting `ID_INTER_FFS_DISK` (`DOS\3`) through `InfoData` for Workbench compatibility.

This layout is intended for disposable emulator images first; validate automount behavior carefully before using it on real media.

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

Real `compactflash.device` 1.21 testing distinguishes raw RDB access from native RDB discovery. On a 68060 A1200, `fatso-format ... hybrid YES` successfully created a checksum-clean 3.9 GiB hybrid card with one `FTSO` PART, an embedded 114-block handler LSEG chain, and matching FAT32 MBR partition. Reboot and first `OpenDevice` did not import that RDB.

The new helper successfully scanned it through the physical driver, reconstructed and loaded the embedded handler, published the `FTSO` resource, added `FAT32:`, mounted the `CFRDB` FAT32 volume, passed handler checks and write/read/delete, and skipped the partition as a duplicate on a second invocation.


## Mixed MBR test image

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
