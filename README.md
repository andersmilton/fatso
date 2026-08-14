# fatso

Experimental AmigaOS 2.04+ AmigaDOS filehandler for FAT12, FAT16, FAT32, and exFAT filesystems.

fatso presents FAT/exFAT media as normal AmigaDOS volumes, with long filename support, Workbench volume integration, Western filename/label conversion, formatting tools, MBR/RDB hybrid helpers, and Amiga-side regression tests.

## About and license

Copyright (c) 2026 Anders Milton/UHC for the original fatso code and documentation.
Copyright in later contributions remains with their respective authors.

fatso-owned source code and documentation are licensed under the MIT License; see `LICENSE`.

fatso uses Elm-Chan FatFs (ChaN) for most on-disk FAT/exFAT handling. FatFs is Copyright (C) ChaN and is redistributed under its own terms in the FatFs source files. The upstream FatFs copyright notices are kept in those source files; see `THIRD_PARTY_NOTICES` for details and the FatFs-attributed source notices in-place.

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
| 2.05 | Hybrid RDB automount and Workbench icon behavior; full FAT12/FAT16/FAT32/exFAT `fatso-probe dostest` suites passed |
| 3.1 | Hybrid RDB automount and identity diagnostics; full FAT12/FAT16/FAT32/exFAT `dostest` suites passed |
| 3.2.2.1 | Hybrid RDB automount and high-address startup/packet identity diagnostics; full FAT12/FAT16/FAT32/exFAT `dostest` suites passed |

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
- Classic 32-bit `CMD_READ` / `CMD_WRITE` block-device path
- Partition offset calculation from `DosEnvec`
- `MaxTransfer` splitting
- Reusable bounce buffers for every block transfer, allocated with the device's `BufMemType` and checked across their full range against `Mask`; allocation adapts from at most 64 KiB down to one sector
- FatFs volume label get/set support
- Standalone raw-media formatter tool (`fatso-format`) using FatFs `f_mkfs()`
- Self-contained hybrid MBR/RDB formatting: `fatso-format ... hybrid YES` embeds `L:fatso` into an RDB `FSHD`/`LSEG` chain for boot-time import/automount
- Hybrid/RDB converter tool (`fatso-disco`) for adding PC MBR entries to compatible existing RDB FAT/exFAT disks
- Experimental handler-side `ACTION_FORMAT` support for AmigaDOS `Format()` / `Format DRIVE ...`, including whole-disk FAT32/exFAT hybrid promotion with embedded `L:fatso` in the RDB `FSHD`/`LSEG` chain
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

- Full validation on real Amiga block devices, removable media, and write-protected media
- Real-hardware validation of removable-media hot-swap/re-identification. The emulator path now polls `TD_CHANGENUM`/`TD_CHANGESTATE`, uses `ETD_*` generation guards when available, fails closed for devices identified as removable without atomic write/update guards, and separates each inserted medium into a new DOS volume epoch. `trackdisk.device` handlers also keep a persistent `TD_ADDCHANGEINT` listener so removal/insertion advances epochs without a DOS access; other removable drivers retain lazy fresh-access re-identification until their interrupt behavior is validated. Amiberry swaps have validated asynchronous A→empty→B and coalesced A→B replacement, inhibit deferral, listener teardown, stale I/O rejection, distinct volume nodes, stale close/unlock safety, and retired-node cleanup; physical drives/controllers still need testing.
- Real-device validation of the conservative always-bounced `Mask`/`BufMemType` transfer path; emulator read/write coverage is in place, but unusual non-contiguous masks may fail cleanly if Exec cannot return a suitable range
- Optional 64-bit block-device commands (`TD_READ64`/`TD_WRITE64`, NSD/SCSI direct)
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

The DOSDriver entries assume the images are attached to an emulator as raw hardfiles on `uaehf.device` units 0 through 3 respectively. Adjust `Device` and `Unit` if your emulator assigns different units. In FS-UAE, beware that `uaehf.device` unit numbers may be compacted across occupied hardfile slots: leaving an earlier hardfile slot empty can shift later images down to lower unit numbers. If `fatso-probe fatfs` reports `err=218` (`ERROR_DEVICE_NOT_MOUNTED`), first verify the actual `uaehf.device` unit with `fatso-probe io`/`fatso-probe fatfs` and update the DOSDriver `Unit` field. The handler derives its initial fallback volume name from the DOSDriver node name, so these can be mounted as `FAT12:`, `FAT16:`, `FAT32:`, and `EXFAT:` without requiring a `FAT0:` device. Install them by copying the desired files to `DEVS:DOSDrivers/`, for example:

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
fatso-probe fatfs uaehf.device 0 2880 0 encoding
fatso-probe dostest FAT12:FS_TEST
fatso-probe fatfs uaehf.device 1 32768 0 encoding
fatso-probe dostest FAT16:FS_TEST
fatso-probe fatfs uaehf.device 2 131072 0 encoding
fatso-probe dostest FAT32:FS_TEST
fatso-probe fatfs uaehf.device 3 131072 0 encoding
fatso-probe dostest EXFAT:FS_TEST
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
fatso-probe io uaehf.device 0
```

A valid FAT16 image should show boot-sector bytes beginning with `EB 3C 90 ...` and contain `FAT16` later in the first sector.

To inspect filename encoding behavior through FatFs, run the FatFs probe with the `encoding` mode. This creates a temporary `ENC_TEST` directory, writes representative Latin-1 byte names and CP850 byte names, lists the raw bytes FatFs returns, then removes the known probe files and directory:

```text
fatso-probe fatfs uaehf.device 3 20000 0 encoding
```

Adjust device, unit, sector count, and flags to match the emulator/device under test.

### Small exFAT hardfile test image

A 64 MiB raw exFAT hardfile has been tested successfully with `fatso-probe fatfs`, manual CLI create/read/delete, the manual Workbench checklist, and `fatso-probe dostest EXFAT:FS_TEST`.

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
fatso-probe fatfs uaehf.device 3 131072 0 encoding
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
fatso-probe dostest EXFAT:FS_TEST
```

## MBR partition scanning

`fatso-probe mbrscan` is a read-only helper for inspecting raw media. It opens a block device, reads sector 0, identifies raw FAT/exFAT superfloppy volumes or MBR partition entries, probes each in-bounds partition's first sector for FAT/exFAT, and prints suggested DOSDriver geometry for mounting a partition through the current `LowCyl`/`HighCyl` offset mechanism. Add `dosdrivers [prefix]` to emit MountList-style stanzas named with the selected prefix.

Syntax:

```text
fatso-probe mbrscan <mountname:> [dosdrivers [prefix]]
fatso-probe mbrscan <device> <unit> <sectors> [flags] [dosdrivers [prefix]]
```

Example:

```text
fatso-probe mbrscan FAT0:
fatso-probe mbrscan uaehf.device 0 8388608
fatso-probe mbrscan uaehf.device 0 8388608 0 dosdrivers FAT
```

For an MBR partition, it prints geometry like:

```text
Surfaces    = 1
SectorsPerTrack = 1
LowCyl      = <partition start LBA>
HighCyl     = <partition start LBA + partition sectors - 1>
```

The `<mountname:>` form resolves the existing DOSDriver/mount entry and scans exactly that configured geometry, including any `LowCyl` offset. Use the raw `<device> <unit> <sectors>` form when you want to inspect sector 0 of a whole disk for an MBR.

The handler also has conservative automatic single-partition MBR selection: if a DOSDriver points at a whole disk (`LowCyl=0`) and sector 0 contains exactly one supported FAT/exFAT MBR partition, `fatso` verifies that partition's first sector looks like a FAT/exFAT VBR and mounts it automatically. If `HighCyl` is omitted or left as zero with `LowCyl=0`, `fatso` asks the underlying block device for `TD_GETGEOMETRY` and uses the reported whole-device sector count.

This whole-disk DOSDriver path has been validated on AmigaOS 3.2.2.1 with disposable 64 MiB hybrid FAT32 and exFAT disks. In both cases the DOSDriver retained whole-disk geometry (`LowCyl=0`, `HighCyl=131071`), the filesystem partition began at LBA 2048, the on-disk label was visible through `List`, `fatso-probe wbtrace identity` reported matching volume pointers, and the complete `fatso-probe dostest` suite passed. This validates handler-side MBR selection. Native RDB boot-time discovery of both freshly formatted hybrids was also validated after full emulator-process restarts: AmigaOS received the RDB-created `FAT32:`/`EXFAT:` DeviceNodes from the embedded `FTSO` `FSHD`/`LSEG`, activated each handler, exposed the `FAT32HYB`/`EXFATHYB` volume labels, reported matching identity pointers, and passed both complete `dostest` suites.

For multi-partition MBR disks, there are two practical options:

- Generate static MountList-style stanzas with `fatso-probe mbrscan ... dosdrivers [prefix]`, then adapt the desired entries for `DEVS:DOSDrivers/` or an old-style MountList.
- Use the boot-time helper to add live DeviceNodes for all detected FAT/exFAT MBR partitions:

```text
fatso-mount scan uaehf.device [unit|ALL] [sectors] [flags] [prefix]
```

The scan mode defaults to `unit=ALL`, `sectors=0` (use `TD_GETGEOMETRY`), `flags=0`, and `prefix=FAT`, so a typical startup command can scan all units exposed by the device:

```text
fatso-mount scan uaehf.device
```

If you know the exact unit, you can still scan only that one:

```text
fatso-mount scan uaehf.device 2 0 0 FAT
```

This registers `L:fatso` in `FileSystem.resource`, scans primary and logical MBR partitions, verifies each candidate VBR as FAT/exFAT, adds device names such as `FAT0:`, `FAT1:`, etc., and asks `expansion.library` to start each added device immediately. This is intentionally similar in spirit to fat95's documented partition-selection approach: fat95 uses `DosType=0x46415401`, `0x46415402`, etc. with `LowCyl=0`/`HighCyl=1` to select FAT partitions from PC partition tables rather than relying on native RDB `FSHD` import.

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
fatso-probe mbrscan uaehf.device <unit> 311296
```

The scanner should report both primary partitions and the logical partitions from the EBR chain. You can then use `fatso-mount scan` for dynamic devices, or adapt generated/static DOSDrivers, mount them, and run targeted tests such as:

```text
Mount MBR12:
Mount MBR16:
Mount MBR32:
Mount MBREXF:
fatso-probe dostest MBR12:FS_TEST
fatso-probe dostest MBR16:FS_TEST
fatso-probe dostest MBR32:FS_TEST
fatso-probe dostest MBREXF:FS_TEST
```

## RDB / hybrid MBR-RDB scanning

`fatso-probe rdbscan` is a read-only helper for inspecting Amiga RDB-family blocks before attempting hybrid MBR/RDB writes. It scans the first RDB location blocks for `RDSK`, `PART`, `FSHD`, `LSEG`, and `BADB` identifiers, verifies block checksums, and traverses the RDB partition list when present.

Syntax:

```text
fatso-probe rdbscan <device> <unit> <sectors> [flags] [scan_blocks]
fatso-probe rdbscan plan-mixed
```

Examples:

```text
fatso-probe rdbscan uaehf.device 2 311296
fatso-probe rdbscan uaehf.device 2 311296 0 64
fatso-probe rdbscan plan-mixed
```

For the current MBR-only mixed image, the scan is expected to report no RDB-family blocks. `plan-mixed` prints the proposed non-destructive hybrid layout plan:

- keep the MBR partition table/signature in sector 0 for PC/Mac detection
- also place `RDSK` in the first 256 bytes of block 0
- place the first RDB `PART` at block 1, `FSHD` at block 2, `LSEG` chain from block 3, and remaining `PART` blocks after the `LSEG` chain
- keep FAT payload partitions at their existing LBA offsets
- use RDB geometry `Surfaces=1`, `SectorsPerTrack=1`, so RDB cylinders map directly to LBAs

This is still planning only. `fatso-probe rdbscan` does not write any disk blocks.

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
fatso-probe mbrscan uaehf.device <unit> 311296
fatso-probe rdbscan uaehf.device <unit> 311296
```

Caveat: the embedded filesystem header and RDB partitions use private `DosType = 0x4654534f` (`FTSO`) so AmigaOS should select the embedded `fatso` `FSHD` instead of an existing CrossDOS/FileSystem.resource entry for `ID_MSDOS_DISK`. The `RDSK` flags are set to the PFS3-style `RDBFF_LAST | RDBFF_LASTLUN | RDBFF_LASTTID` value, the `FSHD` uses a full 128-long checksum and `PatchFlags = 0x1b0` (`StackSize`, `Priority`, `SegList`, and `GlobalVec`), and the RDB `DosEnvec` table size is kept to 16. Once running, the handler retains `ID_MSDOS_DISK` on its public volume node while reporting `ID_INTER_FFS_DISK` (`DOS\3`) through `InfoData` for Workbench compatibility. This layout is intended for disposable emulator images first; validate automount behavior carefully before using it on real media.

If the generated hybrid image still creates RDB `PART` DeviceNodes without importing the embedded `FTSO` filesystem, repeat the same boot test with `misc/rdb_only.hdf`. If the pure-RDB image imports `FTSO` but the hybrid one does not, the blocker is the sector-0 MBR/RDB coexistence rather than the handler or FSHD payload. Capture the boot state before running any helper:

```text
fatso-probe fsrestrace
fatso-probe dntrace MBR32:
List MBR32:
```

Expected successful native RDB automount evidence is an `FTSO` entry in `FileSystem.resource` at boot and RDB-created DeviceNodes with the patched handler fields (`dn_StackSize`, `dn_SegList`, and `dn_GlobalVec`) before running `fatso-mount`. `fatso-mount` remains the manual workaround: it defaults to `L:fatso`, `DosType=0x4654534f`, and `ALL`, registers the handler in `FileSystem.resource`, and patches matching existing RDB-created DeviceNodes in one command.

### Converting an existing RDB disk to hybrid MBR/RDB

`fatso-disco` is a small Amiga-side disk converter. It inspects an existing RDB partition chain and, when safe, adds a PC-style MBR primary partition table plus the `0x55aa` boot signature to block 0. This can make an RDB-partitioned FAT/exFAT disk visible to PC-side tools without moving any partition payload data.

```text
fatso-disco <device> <unit> <sectors> [flags] [plan]
fatso-disco <device> <unit> <sectors> [flags] write YES
```

The default mode is a dry-run plan. The write mode requires the final `YES` argument because it modifies block 0.

The first implementation is deliberately conservative:

- It only writes when the `RDSK` block is block 0.
- It refuses layouts whose `RDSK` checksum area overlaps the MBR partition table at bytes `446..511`.
- It refuses to overwrite existing non-matching MBR bytes.
- It supports at most four RDB partitions, because a plain PC MBR has only four primary slots.
- It infers each MBR type from the partition boot sector and currently accepts only FAT12 (`0x01`), FAT16 (`0x06`), FAT32 LBA (`0x0c`), and exFAT/NTFS-style (`0x07`).

On a normal RDB disk, block 0 often has unused/reserved space after the checksummed RDB header. If `rdb_SummedLongs` is the common 64-long value, the checksum covers only bytes `0..255`, so the MBR table/signature area can coexist without changing the RDB checksum. `fatso-disco` checks this before writing.

## Formatting test media

`fatso-format` is a standalone Amiga-side formatter. It uses the same block I/O path as the handler and FatFs `f_mkfs()`. For initial destructive tests, prefer this tool over Workbench/AmigaDOS `Format` because it avoids formatting through a live mounted handler.

Layout is controlled independently from filesystem type. By default, whole-disk `fat32` and `exfat` formats create one hybrid MBR/RDB partition and format inside that partition; `fat` and `fat1216` default to raw/superfloppy layout. Add `raw` or `hybrid` before the final `YES` to override the default. In mount-name form, hybrid layout is only allowed when the resolved DOSDriver starts at `LowCyl=0` (a raw whole-disk/superfloppy mount). If the mount name already points at a partition (`LowCyl>0`), formatting defaults to partition-local raw layout.

Syntax:

```text
fatso-format <mountname:> <fat|fat1216|fat32|exfat> <label> [raw|hybrid] YES
fatso-format <device> <unit> <sectors> <fat|fat1216|fat32|exfat> <label> [flags] [raw|hybrid] YES
```

The final `YES` argument is required because formatting destroys existing data. In the mount-name form, `fatso-format` resolves the DOSDriver/mount entry and uses its `Device`, `Unit`, `Flags`, and geometry, so it can be used with names such as `FAT0:`, `FAT1:`, `PC0:`, or `PC1:` without manually counting emulator units. If a mount entry has `LowCyl=0` and omitted/zero `HighCyl`, `fatso-format` also uses `TD_GETGEOMETRY` to discover the whole-device size. This makes the common raw exFAT/FAT32 removable-media case simple: mount the card as `EXFAT:` or `FAT32:`, then run `fatso-format EXFAT: exfat LABEL YES` or `fatso-format FAT32: fat32 LABEL YES` to convert a raw whole-disk FAT volume into a hybrid MBR/RDB single-partition disk. To keep a raw/superfloppy layout instead, add `raw` before `YES`.

Examples matching the checked-in test images:

```text
fatso-format FAT0: fat NEWLABEL YES
fatso-format FAT32: fat32 FAT32TEST YES          ; default hybrid on whole-disk FAT32
fatso-format EXFAT: exfat EXFATTEST YES          ; default hybrid on whole-disk exFAT
fatso-format FAT32: fat32 FAT32TEST raw YES      ; explicit raw/SFD FAT32
fatso-format uaehf.device 0 2880 fat FAT12TEST YES
fatso-format uaehf.device 1 32768 fat FAT16TEST hybrid YES ; hybrid FAT12/FAT16 auto
fatso-format uaehf.device 2 131072 fat32 FAT32TEST YES     ; default hybrid MBR/RDB
fatso-format uaehf.device 3 131072 exfat EXFATTEST YES     ; default hybrid MBR/RDB
fatso-format uaehf.device 2 131072 fat32 FAT32TEST raw YES ; explicit raw/SFD FAT32
fatso-format uaehf.device 3 131072 exfat EXFATTEST raw YES ; explicit raw/SFD exFAT
```

Mode behavior:

- `fat`: FAT with automatic FAT12/FAT16/FAT32 selection by FatFs from volume geometry and cluster count. This allows FAT32 when the media is too large for FAT16.
- `fat1216`: FAT constrained to FAT12/FAT16 auto-selection.
- `fat32`: explicit FAT32.
- `exfat`: explicit exFAT.

Layout options:

- default/no option: raw for `fat`/`fat1216`; hybrid for whole-disk `fat32`/`exfat`; partition-local raw when formatting an existing partition mount.
- `raw`: raw/superfloppy layout, with no MBR/RDB metadata.
- `hybrid`: create one MBR/RDB partition starting at LBA 2048, then format inside it. For auto FAT modes, `fatso-format` refreshes the MBR partition type and RDB partition name after formatting once it knows whether FatFs created FAT12, FAT16, or FAT32.

For hybrid formatting, the MBR partition type is `0x01` for FAT12, `0x06` for FAT16, `0x0c` for FAT32, and `0x07` for exFAT. The RDB side writes an `RDSK`, one automountable non-bootable `PART` with `DosType=0x4654534f` (`FTSO`), and an embedded `FSHD`/`LSEG` chain containing `L:fatso`. This makes the disk self-contained for RDB boot-time import and automounting; it should not require `fatso-mount` after reboot. Because the handler is embedded from `L:fatso`, hybrid formatting fails if that file is missing or unreadable, and users should make sure `L:fatso` is the current canonical `fatso` binary before formatting. After formatting, the tool mounts the new filesystem through FatFs, sets the label, syncs, remounts, refreshes hybrid metadata if needed, and prints the detected filesystem type.

When testing RDB automount in Amiberry, attach the hardfile using RDB geometry autodetection (`0,0,0` in the `.uae` hardfile geometry fields). An explicit geometry such as `32,1,2` makes Amiberry create one synthetic whole-hardfile DeviceNode (for example `DH2:` with `DosType=RDSK`) instead of enumerating the image's RDB `PART` entries. Reformatting a running hardfile also requires a full emulator-process restart before Amiberry rereads its RDB partition layout; an AmigaOS guest `reboot` alone is not sufficient.

Validated formatter results on the checked-in test image sizes:

| Command mode / geometry | Detected result |
| --- | --- |
| `fat` on 2880 sectors | FAT12 |
| `fat` on 32768 sectors | FAT16 |
| `fat32 raw` on 131072 sectors | FAT32 raw/SFD |
| `exfat raw` on 131072 sectors | exFAT raw/SFD |
| `fat32` on 131072 sectors, device/unit form | FAT32 inside hybrid MBR/RDB partition |
| `exfat` on 131072 sectors, device/unit form | exFAT inside hybrid MBR/RDB partition |

Freshly formatted FAT12/FAT16/FAT32/exFAT images have passed `fatso-probe fatfs`, `List`, and `fatso-probe dostest`. Both the raw device form and the mount-name form, such as `fatso-format FAT0: fat TESTVOL YES`, have been validated on disposable images.

### AmigaDOS `Format` / handler-side `ACTION_FORMAT`

The handler also implements experimental `ACTION_FORMAT`, so AmigaDOS formatting tools can call `Format()` on a mounted fatso device. If the mounted handler covers a raw whole disk (`LowCyl=0`) and the selected/preserved format is FAT32 or exFAT, handler-side formatting promotes the media to a single hybrid MBR/RDB partition before formatting. Existing partition mounts remain partition-local. For whole-disk FAT32/exFAT promotion, the handler now reads `L:fatso` and embeds it into an RDB `FSHD`/`LSEG` chain, matching standalone `fatso-format ... hybrid YES` so the resulting disk is self-contained for RDB boot-time import/automount. Because the live handler reads `L:fatso`, make sure `L:fatso` is installed and current before using AmigaDOS `Format` to create hybrid media. The filesystem type selection is intentionally not based on the public device name (`FAT0:`, `PC0:`, etc.):

- If the target already contains a readable exFAT filesystem, handler-side format preserves exFAT.
- FAT targets use FatFs automatic FAT12/FAT16/FAT32 selection from geometry, so FAT32 is selected when the media is too large for FAT16.
- Blank/unreadable media also use FAT12/FAT16/FAT32 auto-selection unless a custom caller passes one of fatso's private format `dostype` values.

Private `dostype` values for custom callers are:

```c
FATSO_FORMAT_DOSTYPE_FAT   /* 'FAT ' */
FATSO_FORMAT_DOSTYPE_FAT32 /* 'FA32' */
FATSO_FORMAT_DOSTYPE_EXFAT /* 'EXFA' */
```

The normal Amiga `Format` command may not expose arbitrary `dostype` selection for these private values, so `fatso-format` remains the explicit tool for choosing exFAT on blank media. FAT32 can be selected automatically for large FAT media or explicitly with `fatso-format`.

Example CLI usage should be through the normal AmigaDOS syntax, such as:

```text
Format DRIVE FAT32: NAME FAT32TEST
Format DRIVE EXFAT: NAME EXFATTEST
```

Important limitations:

- FAT32/exFAT whole-disk targets are promoted to single-partition hybrid MBR/RDB media with an embedded `L:fatso` handler; existing partition mounts stay partition-local.
- The target must not have open files/locks/Workbench windows; the handler returns `ERROR_OBJECT_IN_USE` if it sees active user objects.
- Start with disposable images and verify afterwards with `fatso-probe fatfs`, `fatso-probe mbrscan`, `fatso-probe rdbscan`, `List`, and `fatso-probe dostest`.

CLI `Format DRIVE ... NAME ...` and `QUICK` formatting have been validated on disposable images, including a whole-disk FAT32 hybrid promotion whose RDB `FSHD`/`LSEG` chain was checksum-clean and mounted on both AmigaOS and Windows/macOS as an MBR disk.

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

This is intentionally not full Unicode support. FAT LFN stores Unicode internally, but with `FF_LFN_UNICODE = 0`, FatFs converts through CP850 at the API boundary. Supporting arbitrary Unicode names would require switching FatFs to a Unicode API mode, such as UTF-8, and adding a broader Amiga-side conversion policy.

## Mount example

`misc/DOSDrivers/Examples/fatso.mount.example` is a DOSDrivers-style single-device file. In this format, the device name comes from the filename, so install or rename it as the device name you want, for example:

```text
Copy misc/DOSDrivers/Examples/fatso.mount.example DEVS:DOSDrivers/FAT0
Mount FAT0:
```

Do not include a leading `FAT0:` label in a DOSDrivers-style file. That label belongs only in an old multi-entry MountList used via `Mount FAT0: FROM some-mountlist`.

The examples use `DosType = 0x4d534400` (`ID_MSDOS_DISK`, `MSD\0`). If you already installed a DOSDriver from an older example, update its `DosType` too before retesting Workbench icon behavior.

## Documentation

`docs/fatso.guide` is an AmigaGuide manual covering installation, mounting, MBR scanning, formatting, diagnostics, DOSDriver fields, Workbench notes, and troubleshooting. In the release archive it is copied to the archive root as `fatso.guide`; on AmigaOS, open it with AmigaGuide or MultiView, for example:

```text
MultiView fatso.guide
```

Workbench `.info` sidecar icons are included for `docs/fatso.guide` and the mount examples. The source tree keeps the `fatso-mount.info` Tool icon in `icons/`; the release archive installs it as `C/fatso-mount.info`. Edit its Tool Types with Workbench `Information...` to configure `MODE`, `DEVICE`, `UNIT`, `SECTORS`, `FLAGS`, `PREFIX`, or `HANDLER` for Workbench-launched scans.

## Installing from a release archive

The Amiga release archive is `dist/fatso-<version>.lha`. It contains `fatso.guide`, `Install-fatso`, `L/fatso`, `C/fatso-format`, `C/fatso-probe`, `C/fatso-mount`, `C/fatso-disco`, Workbench icons, and example `DOSDrivers/` entries. The archive also includes a drawer icon for the extracted `fatso-<version>` folder.

On AmigaOS, extract the archive and enter the drawer:

```text
lha x fatso-0.1-alpha10.lha RAM:
CD RAM:fatso-0.1-alpha10
```

The included AmigaDOS script installs the core handler and tools:

```text
Execute Install-fatso
```

By default it copies only `L/fatso` and the `C:` tools. DOSDrivers are site-specific and may auto-mount devices on the next boot, so they are optional. For most MBR disks you can skip static DOSDrivers and use `fatso-mount scan` instead:

```text
Execute Install-fatso DOSDRIVERS      ; also copy raw/superfloppy DOSDrivers
Execute Install-fatso DOSDRIVERS MBR  ; also copy MBR DOSDrivers
```

Manual core install is simply:

```text
Copy L/#? L:
Copy C/#? C:
```

Then copy only the DOSDrivers you actually want to `DEVS:DOSDrivers/` or keep them in `Storage/DOSDrivers/` and mount manually.

## Versioning and release archive

### 0.1-alpha10

- Reduced per-handler heap use by keeping the long-lived volume context on the configured 16 KiB handler stack; command-line tools still allocate their context because the invoking shell stack is uncontrolled
- Routed mounted FatFs sector I/O directly through the owning embedded `FATFS` context, avoiding task-registry lookup on normal read/write paths and reducing formatter/probe state allocation
- Corrected formatter-created hybrid RDB data partitions to be automountable but non-bootable, matching the canonical hybrid image generator
- Validated conservative whole-disk single-partition MBR selection for FAT32 and exFAT on AmigaOS 3.2.2.1
- Validated complete FAT32 and exFAT hybrid formatting, MBR/RDB metadata, embedded-handler boot discovery, volume identity, and `fatso-probe dostest` after full Amiberry restarts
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
- Stabilized volume identity across lazy remounts and added `fatso-probe wbtrace identity` diagnostics to compare all public volume-pointer paths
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

`NDK32_ROOT` is only used by `make release` to copy stock Workbench icons; it is not used for compilation. Set it to an AmigaOS 3.2 NDK tree when producing a release archive.

The default build uses `-std=c99 -Os -flto=auto` for 68000 and links command-line tools against libnix. The handler uses a minimal GCC startup that does not consume the DOS startup packet as a Workbench message. A dedicated linker script merges its code, data, and BSS into one stripped load segment so `build/fatso` remains suitable for both `L:fatso` and RDB `LSEG` embedding.

The pristine FatFs sources live under `third_party/fatfs`. Fatso-owned configuration and integration files live under `config/fatfs`, `src/fatfs`, and `patches/fatfs`; the build copies upstream `ff.c` into `build/generated/fatfs` and applies a checked patch there. The patch provides task-local mount state for shared RDB handler segments, routes mounted-volume I/O through the owning context without repeated Exec task lookup, and generates the standard Windows/macOS-compatible exFAT upcase table without modifying the submodule. Raw `f_mkfs()`/`f_fdisk()` operations retain FatFs's standard physical-drive callback ABI and use the small task binding because those paths have no mounted `FATFS` object.

The FatFs configuration is size/memory oriented while keeping write, exFAT, LFN, label, protection/date, and formatting support enabled: LFN work buffers are allocated on the handler stack (`FF_USE_LFN=2`), and file data uses the shared FatFs sector window (`FF_FS_TINY=1`) instead of a private 512-byte buffer per open file.

## Amiga-side diagnostics and regression tests

`fatso-probe` contains the Amiga-side diagnostic and regression helpers:

```text
fatso-probe io          ; low-level OpenDevice/CMD_READ probe
fatso-probe fatfs       ; FatFs mount/encoding probe
fatso-probe mbrscan     ; raw/VBR/MBR scanner
fatso-probe rdbscan     ; RDB/PART/FSHD/LSEG scanner
fatso-probe dntrace     ; inspect a DOS DeviceNode
fatso-probe fsrestrace  ; inspect FileSystem.resource
fatso-probe dostest     ; AmigaDOS filesystem regression tests
fatso-probe epoch       ; hold stale objects across a controlled media swap
fatso-probe wbtrace     ; Workbench-style lock/rename trace
fatso-probe voltrace    ; inspect DOS volume list
```

For removable-media testing, `fatso-probe epoch FAT0: <eject-marker> <insert-marker>` opens a file and lock on the current medium, then waits for host-created marker files around an A→empty→B swap. It checks stale I/O rejection, repeated `ACTION_DISK_CHANGE`, distinct DOS volume nodes, stale lock rejection, replacement-media writes across stale close/unlock, and removal of the retired node after its final reference. `fatso-probe epoch auto FAT0:` performs the same swap through ordinary root access with no explicit disk-change packets, while `auto-direct` tests direct A→B replacement without an empty-drive access. `fatso-probe epoch async FAT0:` verifies that the `trackdisk.device` interrupt listener retires A and publishes B in the DOS volume list before the probe accesses `FAT0:`. The default markers are `Share:fatso/build/epoch-eject.go` and `Share:fatso/build/epoch-insert.go`; the waits yield and time out after roughly two minutes. One-shot `reidentify`, `inhibit`, and `die` modes exercise their corresponding packets.

`fatso-probe dostest` is an AmigaDOS regression test subcommand built into `build/fatso-probe`. It accepts the following modes (the mode and target may be given in either order):

```text
fatso-probe dostest [volume:path]
fatso-probe dostest sharing [volume:path]
fatso-probe dostest names [volume:path]
fatso-probe dostest root [volume:path]
fatso-probe dostest metadata [volume:path]
fatso-probe dostest semantics [volume:path]
fatso-probe dostest observe [volume:path]
fatso-probe dostest diskfull [volume:path]
fatso-probe dostest writeprotect-create [volume:path]
fatso-probe dostest writeprotect-check [volume:path]
fatso-probe dostest writeprotect-cleanup [volume:path]
fatso-probe dostest persist-create [volume:path]
fatso-probe dostest persist-check [volume:path]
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
Copy build/fatso-probe C:fatso-probe
Mount FAT0:
fatso-probe dostest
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
fatso-probe dostest persist-create
; reboot or remount the volume
fatso-probe dostest persist-check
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

- `fatso-probe fatfs uaehf.device 3 131072 0 encoding`
- manual CLI create/read/delete
- the same manual Workbench create/rename/delete behavior observed on FAT12/16/32
- `fatso-probe dostest EXFAT:FS_TEST` passing with `ALL TESTS PASSED`

This support is intentionally limited to exFAT images/devices that fit within the existing classic 32-bit Amiga block I/O path. Larger media will need a separate 64-bit I/O strategy, likely involving `TD_READ64`/`TD_WRITE64`, NSD, or SCSI-direct style commands depending on the device.

Classic AmigaDOS 2.x packet APIs still expose many file sizes, offsets, and disk block counts as 32-bit `LONG`. `fatso` now clamps public metadata where possible and rejects file offsets/sizes or classic `CMD_READ`/`CMD_WRITE` byte offsets that would overflow current 32-bit assumptions, but large exFAT files/volumes still need fuller policy and 64-bit I/O before large-media behavior should be considered supported.

The production DosEnvec geometry and classic transfer calculations live in the portable `src/io_limits.c` module. Run `make check-overflow` to compile it natively with strict warnings and exercise synthetic boundary cases without allocating multi-gigabyte images. Coverage includes 32-bit add/multiply overflow, the full-cylinder `+1` wrap, first-block/count overflow, the last legal classic byte offset, the first illegal sector, media bounds, and aligned/unaligned/sub-sector `MaxTransfer` planning.
