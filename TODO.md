# fatso implementation TODO

## Completed baseline

### FAT read/write and LFN

- [x] Confirm basic DOS filehandler startup/build model with vbcc.
- [x] Add public lock objects.
- [x] Implement Amiga path + BCPL string conversion.
- [x] Implement core directory and file packets:
  - [x] `ACTION_LOCATE_OBJECT`
  - [x] `ACTION_FREE_LOCK`
  - [x] `ACTION_COPY_DIR`
  - [x] `ACTION_PARENT`
  - [x] `ACTION_EXAMINE_OBJECT`
  - [x] `ACTION_EXAMINE_NEXT`
  - [x] `ACTION_FINDINPUT`
  - [x] `ACTION_FINDOUTPUT`
  - [x] `ACTION_FINDUPDATE`
  - [x] `ACTION_READ`
  - [x] `ACTION_WRITE`
  - [x] `ACTION_SEEK`
  - [x] `ACTION_END`
  - [x] `ACTION_CREATE_DIR`
  - [x] `ACTION_DELETE_OBJECT`
  - [x] `ACTION_RENAME_OBJECT`
  - [x] `ACTION_FLUSH`
- [x] Add `FILINFO` to `FileInfoBlock` conversion.
- [x] Switch FatFs to LFN.
- [x] Decide stack vs heap LFN buffers.
- [x] Add Amiga Latin-1-ish ↔ FatFs CP850 conversion policy.
- [x] Add FatFs filename encoding probe for Latin-1 vs CP850 byte behavior.
- [x] Convert path components and volume labels at the FatFs boundary.

### Workbench integration

- [x] Register a real `DLT_VOLUME` node.
- [x] Avoid Workbench freezes during volume registration.
- [x] Fix `ACTION_INFO` vs `ACTION_DISK_INFO` argument handling.
- [x] Use `ID_MSDOS_DISK` (`0x4d534400`) for Workbench/CrossDOS-compatible disk type.
- [x] Support `ACTIVATE = 1` without placeholder `FAT0:MSD\0` icon behavior.
- [x] Implement `ACTION_RENAME_DISK` for Workbench `Rename...`.
- [x] Persist Workbench volume rename to the FAT volume label.
- [x] Remove temporary `fatso-volhelper`.

### Write support, metadata, and formatting

- [x] Detect write-protect state where the device supports `TD_PROTSTATUS`.
- [x] Latch write-protect after failed writes.
- [x] Implement `CTRL_SYNC` with `CMD_UPDATE`/`CMD_FLUSH` fallback.
- [x] Add basic volume dirty/error-state tracking.
- [x] Add conservative mutation conflict checks.
- [x] Implement `ACTION_SET_FILE_SIZE`.
- [x] Implement `ACTION_SET_DATE`.
- [x] Implement `ACTION_SET_PROTECT`.
- [x] Enable FatFs `f_mkfs()` support.
- [x] Add standalone `fatso-format` raw/superfloppy formatter for automatic FAT12/FAT16/FAT32, constrained FAT12/FAT16, explicit FAT32, and explicit exFAT.
- [x] Validate `fatso-format` on disposable FAT12/FAT16/FAT32/exFAT images followed by probe/list/`fatso-dostest`.
- [x] Add and validate `fatso-format <mountname:> ...` DOSDriver/mount-name resolution form.
- [x] Add initial handler-side `ACTION_FORMAT` support for AmigaDOS formatting tools.
- [x] Validate handler-side `ACTION_FORMAT` with CLI `Format DRIVE ... NAME ...` and `QUICK` on disposable images.
- [ ] Decide whether `ACTION_FORMAT` needs a user-facing explicit exFAT selector beyond FAT12/FAT16/FAT32 auto-selection, preserving existing exFAT, and private `dostype` values.

### Compatibility packets/tests

- [x] Implement/test `ACTION_SAME_LOCK`.
- [x] Implement/test `ACTION_FH_FROM_LOCK` / `OpenFromLock()`.
- [x] Implement/test `ACTION_COPY_DIR_FH` / `DupLockFromFH()`.
- [x] Implement/test `ACTION_PARENT_FH` / `ParentOfFH()`.
- [x] Implement/test `ACTION_EXAMINE_FH` / `ExamineFH()`.
- [x] Test `NameFromLock()` and `NameFromFH()` behavior.
- [x] Add `fatso-dostest` automated write/encoding/metadata regression suite.
- [x] Add persistence test mode:
  - [x] `fatso-dostest persist-create`
  - [x] `fatso-dostest persist-check`
- [x] Add negative/error semantics tests:
  - [x] missing file open/lock/delete
  - [x] protected file update/replace rejection
  - [x] directory-as-file rejection
  - [x] non-empty directory deletion rejection
  - [x] rename-over-existing rejection
  - [x] too-long path rejection

## Current high-priority TODO

### Partitioned media / MBR / RDB

- [x] Add read-only `fatso-partscan` helper for raw FAT/exFAT VBR vs MBR detection.
- [x] Print suggested DOSDriver `LowCyl`/`HighCyl` geometry for primary MBR partitions.
- [x] Add EBR traversal for logical partitions in `fatso-partscan`.
- [x] Add host-side mixed MBR image generator and DOSDriver examples.
- [ ] Validate mounting primary/logical MBR FAT12/FAT16/FAT32/exFAT partitions via generated/manual DOSDriver geometry.
- [ ] Decide handler configuration strategy for automatic MBR partition selection.
- [ ] Add optional handler-side MBR parsing/partition selection.
- [ ] Add standalone formatter support for creating MBR-partitioned FAT32/exFAT disposable images.
- [ ] Research/scan Amiga RDB layout before attempting hybrid MBR/RDB writes.
- [ ] Add planning-only hybrid MBR/RDB formatter mode before any destructive implementation.

### Real-device and media correctness

- [ ] Validate write/flush behavior on real trackdisk, mfm.device, and hardfile devices.
- [ ] Test removable-media behavior:
  - [ ] disk removed while mounted
  - [ ] disk changed while mounted
  - [ ] stale locks/filehandles after media change
- [ ] Improve disk-change/write-protect probing and user-visible error behavior.
- [ ] Add disk-full regression coverage with a small test image.
- [ ] Validate behavior on write-protected media/images.

### Hardware transfer constraints

- [ ] Honor `Mask` with bounce buffers.
- [ ] Honor `BufMemType` for transfer buffers.
- [x] Improve `MaxTransfer` splitting.
- [ ] Add optional `TD_READ64`/`TD_WRITE64` support.
- [ ] Add optional NSD/SCSI direct support.

### Lock/mutation semantics hardening

- [x] Add basic conservative mutation conflict checks.
- [ ] Review rename/delete behavior with multiple open locks in more detail.
- [ ] Add tests for deleting/renaming open directories.
- [ ] Add tests for deleting/renaming files open for read vs update.
- [ ] Decide whether more AmigaDOS-specific sharing semantics are needed beyond the current conservative policy.

### Error semantics and edge cases

- [ ] Add tests for invalid FAT/AmigaDOS name characters.
- [ ] Add tests for path component length boundaries.
- [ ] Add tests for root directory operations that should fail.
- [ ] Add tests for `SetProtection()` edge masks and unsupported bits.
- [ ] Add tests for date range clamping/rounding.

## exFAT / large media roadmap

- [x] Enable FatFs exFAT (`FF_FS_EXFAT = 1`) for small-volume experiments.
- [x] Create and document a 64 MiB raw exFAT hardfile test recipe.
- [x] Validate small exFAT hardfile with `fatso-fatfs-probe`, manual CLI smoke test, Workbench smoke test, and `fatso-dostest EXFAT:FS_TEST`/equivalent mounted target.
- [ ] Decide/implement 64-bit block I/O support strategy.
- [ ] Define behavior for >2GB files through AmigaDOS 2.x APIs.
- [x] Add initial clamps/rejections for file sizes, offsets, disk block counts, and classic 32-bit CMD_READ/CMD_WRITE byte-offset overflow.
- [ ] Expand overflow regression coverage with synthetic/large-image cases.
- [x] Add raw FAT12/FAT16/FAT32/exFAT test images and preconfigured DOSDriver entries.
- [x] Derive initial fallback volume name from the DOSDriver node name instead of hardcoded `FAT0`.
- [ ] Add scripted test-image regeneration and dedicated probe modes.
- [ ] Revisit character encoding policy for exFAT/LFN Unicode names.

## Documentation

- [x] Update README with current implemented feature set.
- [x] Document `fatso-dostest` usage and coverage.
- [x] Add manual Workbench checklist.
- [x] Document known warnings from the vbcc build.
- [ ] Document supported/unsupported AmigaOS versions and tested emulator/device combinations.
