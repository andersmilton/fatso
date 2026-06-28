# fatso

Experimental AmigaOS 2.04+ AmigaDOS filehandler for FAT filesystems using Elm-Chan FatFs.

This is still experimental, but it now has a working FAT12/16/32 read/write baseline with long filename support, Workbench volume integration, Western filename/label conversion, and an Amiga-side regression test tool. exFAT support is enabled experimentally within current 32-bit AmigaDOS/block-I/O limits.

## Architecture

`fatso` is intended to be mounted by AmigaDOS as a filehandler in `L:`. It receives DOS packets and translates them to FatFs calls. FatFs reaches the media through `src/amiga_diskio.c`, which opens the underlying Exec block device described by the `FileSysStartupMsg` passed in `ACTION_STARTUP`.

Important NDK structures:

- `struct DosPacket` in `dos/dosextens.h`
- `struct FileSysStartupMsg` in `dos/filehandler.h`
- `struct DosEnvec` in `dos/filehandler.h`
- `struct IOStdReq` in `exec/io.h`

## Current status

Implemented and tested on the current emulator/hardfile setup:

- Handler process loop and `ACTION_STARTUP`
- FAT12/16/32 mounting through FatFs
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
- FatFs volume label get/set support
- Standard AmigaDOS MS-DOS disk type (`ID_MSDOS_DISK`, `0x4d534400`) for Workbench/CrossDOS compatibility
- Basic write safety:
  - write-protect latch/probe where supported
  - dirty tracking
  - sync fallback using `CMD_UPDATE` / `CMD_FLUSH`
  - conservative mutation conflict checks

Known remaining gaps:

- Full validation on real Amiga block devices, removable media, and write-protected media
- Disk-change handling beyond the current basic status/probe behavior
- Bounce buffers for `Mask`/memory constraints
- `BufMemType`-aware transfer allocation
- Optional 64-bit block-device commands (`TD_READ64`/`TD_WRITE64`, NSD/SCSI direct)
- exFAT hardening beyond the current experimental 32-bit-limited FatFs enablement
- Broader character set/Unicode policy beyond the current Western Latin-1-ish ↔ CP850 mapping

## Hardfile test image

`misc/fat10M.hdf` is a raw 10MB FAT16 image. On macOS, a raw `.hdf` needs the raw disk image class when attaching:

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

For emulator testing, add `misc/fat10M.hdf` as a raw hardfile and use `fatso-hdf.mount.example` as the DOSDrivers entry. Adjust `Device`/`Unit` to match your emulator, e.g. `uaehf.device` unit 0.

Probe the hardfile device directly on the Amiga before mounting:

```text
fatso-probe uaehf.device 0
```

A valid FAT16 image should show boot-sector bytes beginning with `EB 3C 90 ...` and contain `FAT16` later in the first sector.

To inspect filename encoding behavior through FatFs, run the FatFs probe with the `encoding` mode. This creates `ENC_TEST` and writes representative Latin-1 byte names and CP850 byte names, then lists the raw bytes FatFs returns:

```text
fatso-fatfs-probe uaehf.device 3 20000 0 encoding
```

Adjust device, unit, sector count, and flags to match the emulator/device under test.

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

`fatso.mount.example` is now a DOSDrivers-style single-device file. In this format, the device name comes from the filename, so install or rename it as the device name you want, for example:

```text
Copy fatso.mount.example DEVS:DOSDrivers/FAT0
Mount FAT0:
```

Do not include a leading `FAT0:` label in a DOSDrivers-style file. That label belongs only in an old multi-entry MountList used via `Mount FAT0: FROM some-mountlist`.

The examples use `DosType = 0x4d534400` (`ID_MSDOS_DISK`, `MSD\0`). If you already installed a DOSDriver from an older example, update its `DosType` too before retesting Workbench icon behavior.

## Build

The Makefile assumes vbcc is installed at `/opt/vbcc` and uses the `+aos68k` config:

```sh
make
```

For a clean rebuild of the handler and Amiga-side tools:

```sh
make clean all
```

`make debug` performs a safe clean rebuild of the same handler/tools without enabling handler-side DOS file logging. Do not enable DOS-file logging for normal Workbench testing: writing `SYS:fatso.log` from inside packet handling can reenter DOS and make Workbench rename/delete paths crash.

There is an explicit unsafe diagnostic target for narrow CLI/emulator experiments only:

```sh
make unsafe-log
```

You may need environment variables expected by `vbcc/config/aos68k`, for example:

```sh
export VBCC=/opt/vbcc
export NDK32_INC=/opt/vbcc/NDK/NDK3.2/include_h
export NDK32_LIB=/opt/vbcc/NDK/NDK3.2/lib
```

Expected current warnings:

- FatFs/NDK typedef redeclarations for `BYTE` and `WORD`
- one suspicious format warning in `src/probe.c`

## Amiga-side regression tests

`fatso-dostest` is an AmigaDOS regression test tool built into `build/fatso-dostest`.

Typical emulator workflow:

```text
Copy build/fatso L:fatso
Copy build/fatso-dostest C:fatso-dostest
Mount FAT0:
fatso-dostest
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

Persistence test mode:

```text
fatso-dostest persist-create
; reboot or remount the volume
fatso-dostest persist-check
```

`fatso` replies to `ACTION_SAME_LOCK` using the compatibility values needed for public `SameLock()` to match the documented `LOCK_SAME` / `LOCK_SAME_VOLUME` behavior on the tested AmigaOS 2.x Workbench path.

## Manual Workbench checklist

After installing the handler and DOSDriver:

1. Boot with `ACTIVATE = 1` and confirm the volume icon appears without first accessing `FAT0:` from Shell.
2. Open the disk icon from Workbench.
3. Create, rename, and delete a drawer/file from Workbench if desired.
4. Use Workbench `Rename...` on the disk icon and confirm:
   - the icon label updates immediately
   - the new label persists after reboot/remount
5. Confirm no placeholder `FAT0:MSD\0` icon appears.

## exFAT status and plan

FatFs exFAT support is enabled experimentally:

```c
#define FF_FS_EXFAT 1
#define FF_LBA64 0
```

This is intended first for small exFAT test images/devices that fit within the existing classic 32-bit Amiga block I/O path. Larger media will need a separate 64-bit I/O strategy, likely involving `TD_READ64`/`TD_WRITE64`, NSD, or SCSI-direct style commands depending on the device.

Classic AmigaDOS 2.x packet APIs still expose many file sizes, offsets, and disk block counts as 32-bit `LONG`, so large exFAT files/volumes need explicit overflow handling and documented limits. Initial exFAT validation should focus on mount/list/read/write/rename/delete on small images before enabling large-media behavior.
