# fatso implementation TODO

This is the development and validation checklist. For installation, start with [Getting started](README.md#getting-started). Checked entries record completed work; unchecked entries remain open.

Open work is concentrated in [real-device correctness](#real-device-and-media-correctness), [hardware transfer constraints](#hardware-transfer-constraints), [large-media coverage](#exfat--large-media-roadmap), and [release preparation](#documentation--release). Deferred features have separate [design notes](docs/development.md#future-designs).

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
- [x] Validate `fatso-format` on disposable FAT12/FAT16/FAT32/exFAT images followed by probe/list/`fatso-fstest`.
- [x] Add and validate `fatso-format <mountname:> ...` DOSDriver/mount-name resolution form.
- [x] Add initial handler-side `ACTION_FORMAT` support for AmigaDOS formatting tools.
- [x] Validate handler-side `ACTION_FORMAT` with CLI `Format DRIVE ... NAME ...` and `QUICK` on disposable images.
- [x] Add user-facing `fatso-format action <mount:> <fat|fat1216|fat32|exfat> <label> YES` selectors that call DOS `Format()` with private `dostype` values. Default standalone formatting to raw and require explicit `hybrid YES` before it repartitions a whole raw device.
- [x] Investigate and remove unsafe handler-side automatic hybrid conversion. The experiment triggered an AmigaOS Guru because constructing a self-contained RDB required DOS pathname I/O on `L:fatso` while servicing `ACTION_FORMAT`, which can reenter dos.library. Loaded `dn_SegList` bytes cannot safely replace the file because relocations are already applied. Keep `ACTION_FORMAT` volume-scoped and require standalone `hybrid YES` for topology changes.

### Compatibility packets/tests

- [x] Implement/test `ACTION_SAME_LOCK`.
- [x] Implement/test `ACTION_FH_FROM_LOCK` / `OpenFromLock()`.
- [x] Implement/test `ACTION_COPY_DIR_FH` / `DupLockFromFH()`.
- [x] Implement/test `ACTION_PARENT_FH` / `ParentOfFH()`.
- [x] Implement/test `ACTION_EXAMINE_FH` / `ExamineFH()`.
- [x] Test `NameFromLock()` and `NameFromFH()` behavior.
- [x] Add `fatso-fstest` automated write/encoding/metadata regression suite.
- [x] Validate the complete FAT12/FAT16/FAT32/exFAT `dostest` matrix on AmigaOS 2.05, 3.1, and 3.2.2.1.
- [x] Add persistence test mode:
  - [x] `fatso-fstest persist-create`
  - [x] `fatso-fstest persist-check`
- [x] Add negative/error semantics tests:
  - [x] missing file open/lock/delete
  - [x] protected file update/replace rejection
  - [x] directory-as-file rejection
  - [x] non-empty directory deletion rejection
  - [x] rename-over-existing rejection
  - [x] too-long path rejection

## Current high-priority TODO

### Partitioned media / MBR / RDB

- [x] Add read-only `fatso-inspect mbr` helper for raw FAT/exFAT VBR vs MBR detection.
- [x] Print suggested DOSDriver `LowCyl`/`HighCyl` geometry for primary MBR partitions.
- [x] Add EBR traversal for logical partitions in `fatso-inspect mbr`.
- [x] Add host-side mixed MBR image generator and DOSDriver examples.
- [x] Validate mounting primary/logical MBR FAT12/FAT16/FAT32/exFAT partitions via generated/manual DOSDriver geometry.
- [x] Add conservative handler-side automatic MBR selection for whole-disk mounts with exactly one supported FAT/exFAT partition.
- [x] Validate whole-disk DOSDriver auto-mount of single-partition MBR FAT32 media on AmigaOS 3.2.2.1 (`LowCyl=0`, partition at LBA 2048, identity and `dostest` passed).
- [x] Validate whole-disk DOSDriver auto-mount of single-partition MBR exFAT media on AmigaOS 3.2.2.1 (`LowCyl=0`, partition at LBA 2048, identity and `dostest` passed).
- [x] Add practical multi-partition MBR mounting through `fatso-mount scan mbr`, with `scan rdb` as the parallel strict RDB importer and `fatso-monitor mbr|rdb` for removable-media insertion.
- [x] Add standalone formatter support for creating single-partition hybrid MBR/RDB FAT32/exFAT disposable images.
- [x] Complete final FAT32 hybrid validation on AmigaOS 3.2.2.1: formatter, `mbrscan`, `rdbscan`, live partition mount, whole-disk DOSDriver selection, native RDB boot-time discovery from the embedded `FSHD`/`LSEG`, volume-name `List`, identity, and `dostest` passed.
- [x] Complete final exFAT hybrid validation on AmigaOS 3.2.2.1: formatter, `mbrscan`, `rdbscan`, live partition mount, whole-disk DOSDriver selection, native RDB boot-time discovery from the embedded `FSHD`/`LSEG`, volume-name `List`, identity, and `dostest` passed.
- [x] Add read-only RDB-family block scanner and mixed-image hybrid planning report.
- [x] Validate `fatso-inspect rdb` on MBR-only mixed, hybrid, and plain RDB control images in the emulator workflow.
- [x] Add non-destructive host-side hybrid image generator that writes RDB metadata to a copy while preserving MBR partition table/signature bytes.
- [x] Validate `misc/hybrid_mbr_rdb.hdf` in FS-UAE/AmigaOS: RDB-created fatso volumes appear and are listable by volume name after boot.
- [x] Embed canonical `build/fatso` in hybrid image via RDB `FSHD`/`LSEG` chain.
- [x] Keep `build/fatso` RDB-import friendly: one stripped hunk with `HUNK_CODE`, `HUNK_RELOC32`, `HUNK_END` and no `HUNK_SYMBOL`.
- [x] Validate RDB `FSHD`/`LSEG` automount behavior in FS-UAE/AmigaOS.
- [x] Move RDB automount tests to private `DosType` `FTSO` to avoid CrossDOS/FileSystem.resource conflicts.
- [x] Add PFS3AIO-style handler self-registration into `FileSystem.resource` when started from an RDB DeviceNode with `dn_SegList`.
- [x] Replace implicit global/`tc_UserData` handler state with explicit volume context and a shared-segment task registry at the fixed FatFs callback boundary.
- [x] Decode documented packet BPTR/BSTR/direct-pointer layouts without generic `TypeOfMem()` representation guessing; validate high-address startup and identity paths on AmigaOS 3.2.2.1.
- [x] Bind public locks and file handles to their owning volume and reject cross-volume rename with `ERROR_RENAME_ACROSS_DEVICES`.
- [x] Fix the embedded `FTSO` `FSHD` import/automount path and validate boot-time `FileSystem.resource`, DeviceNode, volume-list, Workbench visibility, and volume-name `List` behavior.
- [x] Add `fatso-mount` helper to register `L:fatso` in `FileSystem.resource` and patch existing RDB DeviceNodes in one step.
- [x] Compare fat95's documented/source-visible partition selection strategy; fat95 uses partition-selecting DosTypes/mountlists rather than depending solely on embedded RDB `FSHD` import.
- [x] Add `fatso-format mirror-rdb` converter to inspect compatible RDB FAT/exFAT disks and add PC MBR primary entries/signature when safe.
- [x] Make `fatso-format mirror-rdb` plan mode tolerate existing non-matching MBR bytes while keeping write mode conservative.
- [x] Infer FAT12/FAT16 MBR types from validated BPB cluster counts rather than optional boot-sector filesystem-label text.
- [x] Validate hybrid RDB structures through real `compactflash.device` 1.21: formatting, checksums, PART geometry, embedded 114-block LSEG reconstruction path, matching MBR/FAT32 partition, and static Fatso bootstrap mount all work. The driver does not scan/import RDB at boot or on first open.
- [x] Extend `fatso-mount` with a strict `rdb` scan/import path that creates FTSO PART DeviceNodes and validates, loads, and registers embedded FSHD/LSEG filesystems for raw drivers such as `compactflash.device` that do not participate in expansion.library RDB discovery.
- [x] Add a release `DOSDrivers/Examples/CF0` profile with no fixed card size or partition offset, plus an explicit `FTHY`-gated low-sector fallback for `compactflash.device` when `TD_GETGEOMETRY` is unusable.
- [x] Hardware-test all three discovery paths on the 3.9 GiB PCMCIA CF card: generic CF0 cold boot and full filesystem suite; dynamic MBR `scan` through explicit and `ALL` unit modes with `FAT0:` creation, unavailable-unit handling, duplicate suppression, handler checks, and full suite; clean-boot RDB LSEG import, resource publication, `FAT32:`/`CFRDB` mount, handler checks, write/read/delete, and repeat-run duplicate suppression.

### Real-device and media correctness

- [x] Validate write/flush behavior on real `trackdisk.device`: an 880 KiB physical DD floppy in A1200/68060 DF1 passed raw 1,760-sector FAT12 format/verification through `trackdisk.device` unit 1 and static FAT-view classification/forwarding through experimental `fatso.device` unit 1. `fatso-check` reported writable FAT12, the complete physical range, `ETD_READ`/`ETD_WRITE`, and zero fallbacks; the ordinary filesystem suite, 255-byte component and 511-character internal-path boundaries, disk-full short-write/recovery, flush, reboot/remount persistence, and physical FAT↔native A→B replacement all passed.
- [x] Validate the physical DD floppy write-protect tab through `fatso.device`/`trackdisk.device`: writable fixture creation, protected reboot/remount, `ID_WRITE_PROTECTED`, existing-file reads, update/create/delete/rename/`SetProtection`/`SetFileDate`/`ACTION_FORMAT` rejection with `ERROR_DISK_WRITE_PROTECTED`, unchanged fixtures, restored-writable cleanup, and final reboot all passed without requesters.
- [x] Validate physical A→empty→A reinsertion through `fatso.device`/`trackdisk.device`: asynchronous old-node retirement, distinct replacement epoch, stale file/lock rejection and safe release, replacement writes across stale cleanup, and final retired-node removal all passed. The test exposed a latched floppy motor after follow-up reads; a resettable three-second removable-media idle timer plus immediate sync/close motor-off now caches unsupported drivers after one probe and passed automatic LED shutdown after directory reads and complete epoch tests.
- [ ] Validate write/flush behavior on additional real hardfile devices/controllers.
- [x] Validate a physical DD floppy in A1200/68060 DF1 through `mfm.device` 45.4: full 720 KiB FAT12 format/verification, current-handler mount and status, the complete ordinary filesystem suite, 255-byte component and 511-character internal-path boundaries, disk-full short-write/recovery, sharing/mutation/root/metadata semantics, flush, and persistence across a full reboot/remount all passed. A fresh CrossDOS low-level reformat was remounted through Fatso with zero fallbacks; the physical protected-media suite passed `ID_WRITE_PROTECTED`, existing-file reads, rejection of update/create/delete/rename/protection/date/format mutations, unchanged fixtures, restored-writable remount, and cleanup.
- [ ] Revalidate `mfm.device` live removal with the conservative compatibility path. Physical isolation found hard reboots first from asynchronous change handling and then from repeated empty-drive fresh access. MFM now retains the `MD_SETPARMS` environment and configured empty channel, disables persistent change interrupts and Fatso motor commands, stabilizes repeated absent polls, and rejects fresh access while offline until explicit reidentification after insertion.
- [x] Validate a real 68060 A1200 PCMCIA CompactFlash card through `compactflash.device` 1.21: identify missing `TD_CHANGENUM`, add automatic classic-range legacy-removable compatibility with `FTLR`/`FTSTRICT` overrides, pass read/write/delete, the complete filesystem suite, clean dismount/remount persistence, asynchronous physical removal/reinsertion, stale-object rejection/release, replacement writes, retired-node cleanup, reboot automount, status diagnostics, and read-only request-size benchmarking.
- [ ] Test removable-media behavior on actual removable hardware:
  - [x] disk removed while mounted
  - [x] distinct A→B disk replacement while mounted
  - [x] stale locks/filehandles after a physical media epoch change
- [x] Add fail-stop media generation tracking with `TD_CHANGENUM`/`TD_CHANGESTATE`, `ETD_READ`/`ETD_WRITE`/`ETD_UPDATE` when available, precise no-disk/not-validated errors, and stale-object operation blocking.
- [x] Add explicit replacement-media volume epochs: retire the removed medium's DOS volume node while stale objects reference it, publish a fresh node for each inserted medium, reject stale media operations, permit stale close/unlock without touching the replacement, and clean up the retired node after its final reference.
- [x] Validate an A→empty→B epoch swap with Amiberry `trackdisk.device`, including repeated re-identification, distinct DOS volume nodes, replacement writes across stale close/unlock, and final retired-node removal.
- [x] Add lazy access-triggered media re-identification for fresh device/root operations, including A→empty→B and direct A→B emulator coverage without explicit disk-change packets.
- [x] Add persistent `TD_ADDCHANGEINT`/`TD_REMCHANGEINT` notification for `trackdisk.device`, including empty startup/insertion, A→empty→B, coalesced A→B, inhibit deferral, stale-object safety, and teardown coverage in Amiberry.
- [x] Add an explicit, reboot-scoped `fatso.device`/`exec.library Cause()` routing proof for Amiberry: suppress the learned ROM `DF0:` listener until FAT/native classification, omit it for FAT-only transitions, defer it for native transitions, and retain trace/status diagnostics outside `L:fatso`.
- [x] Expand the proxy core to four independently classified physical drives with FAT-facing units 0–3, native diagnostic units 4–7, lazy per-drive backing/change resources, and one shared asynchronous worker; validate all empty pairs plus simultaneous FAT media in drives 0 and 1 under the drive-0 hook.
- [x] Generalize physical and `Cause()` hook dispatch/activation to all four drive states, add experimental `FD0:`–`FD3:` DOSDrivers outside release packaging, and validate four simultaneous FAT volumes plus mixed FAT/native Workbench presentation with Amiberry screenshots.
- [x] Add writable FAT-view forwarding for classic/extended write and update commands plus physical protection status; validate classic/extended write-readback, stale and hidden-view rejection without media changes, protected update failure, independent writes on all four drives, and a full `dostest` on disposable 880 KiB FAT12 ADF media.
- [x] Complete capacity-aware floppy validation for 720 KiB and 1.44 MB (1,440 KiB) media. The experimental DOSDrivers request geometry per media epoch; `fatso.device` reports BPB-derived FAT/exFAT geometry bounded by physical `TD_GETGEOMETRY` and classic offsets, rejects logical tail I/O, fails oversized BPBs or unsupported geometry queries open to native handling, and retries other geometry-command errors without publishing the epoch. Amiberry validates writable 720 KiB (`80×2×9`) inside an 880 KiB physical ADF and writable 1,440 KiB (`80×2×18`) inside a 1.76 MB (1,760 KiB) physical ADF on a 3.5-inch HD drive, including classic/extended bounds, stale epochs, live 1,440→720→880→1,440 KiB replacement, density-specific physical geometry, and a 4,000-sector oversized-BPB HD fail-open control.
- [x] Replace the proof's running-unit `TDU_PublicUnit.tdu_Counter` reads with a documented `IOF_QUICK` `TD_CHANGENUM` software-interrupt gate. Add an event-bound provisional/monitor handshake so a late-installed hook can learn each ROM native listener on that drive's first transition without a manual arming cycle; validate direct first-transition FAT insertion, FAT→empty→native routing, independent learning on all four drives, writable FAT forwarding, stable two-pass attribution, and simultaneous-drive fail-open behavior in Amiberry.
- [x] Validate the provisional first-transition FAT path on real A1200 hardware: install the reboot-scoped drive-1 hook while empty, learn the ROM `DF1:` listener on first insertion, record the native candidate as provisional/gated/suppressed, classify FAT with no pending/failed state, keep native `DF1:` at `No disk present`, mount the writable FAT view, and stop the motor through the handler idle timer.
- [x] Complete A1200/KS 47.96 validation of the quick-counter gate and global `Cause()` hook: learned-listener `0x0b` second cycles, FAT→empty→native and native→empty→FAT routing, physical FAT↔OFS replacement, native Workbench publication, FAT suppression, motor shutdown, idempotent reinstall, and clean first-install rejection with media present all passed. An unreadable disk exposed indefinite dirty retries; bounded classification read failures now settle as native and passed `DF1:Unreadable` publication on the same hardware.
- [x] Implement dual-backend floppy routing and target-driven format transactions: exact PC FAT12 DD/HD media selects retained `mfm.device`, native/unknown/missing-MFM media fails open through trackdisk, `DFx:` full format stays native, `FDx:` full format requires all 160 MFM tracks before strict FAT12 commit, cross-encoding QUICK rejects before writes, and destructive aborts reclassify actual media with one logical epoch.
- [ ] Physically validate the dual-backend build on A1200/KS 47.96: missing-MFM fail-open, PC720 classification, MFM recursion allowlist/conflict diagnostics, native↔PC full conversion through stock `Format`, same-encoding QUICK, cross-encoding QUICK rejection, write protection, motor shutdown, reboot persistence, and removal during each format phase.
- [ ] Validate deliberate competing-hook/conflict paths and the remaining supported Kickstart matrix before packaging the global hook. Unknown, unstable, conflicting, or ambiguous events deliberately fail open and the hooks remain experimental.
- [ ] Extend asynchronous notification to other removable drivers after validating their command/barrier behavior, and improve unsolicited Workbench presentation where possible.
- [x] Add guarded `fatso-fstest diskfull` regression coverage for short-write `ERROR_DISK_FULL` reporting, committed data, cleanup, free-space recovery, and subsequent writes on a disposable small FAT12 image.
- [x] Validate read and mutation behavior on a write-protected hybrid image, including `Info()` state, open/create/delete/rename/metadata/format rejection, requester suppression, writable cleanup, and post-remount regression coverage.

### Hardware transfer constraints

- [x] Honor `Mask` with reusable always-bounced transfers, full-range validation, mask-derived alignment, and adaptive allocation down to one sector.
- [x] Honor explicit `BufMemType` for transfer buffers, use device geometry as the fallback when the environment omits it, and request `MEMF_24BITDMA` when needed/available.
- [ ] Validate `Mask`/`BufMemType` allocation and transfers on real devices; emulator read/write coverage is complete.
- [x] Improve `MaxTransfer` splitting.
- [x] Report configured/effective transfer settings through `fatso-check` status ABI v3, append media-tracking/legacy-removable fields in ABI v4, and complete RDB PART `DosEnvec` fields through `fatso-inspect rdb`.
- [x] Add read-only `fatso-devtest iobench` request-size benchmarking through the lesser of configured `MaxTransfer` and 256 KiB, with exact-length checks, cross-size checksums, and live Fatso-range selection.
- [x] Add optional legacy `TD_READ64`/`TD_WRITE64` and advertised `NSCMD_TD_*64`/`NSCMD_ETD_*64` support within the 512-byte MBR-LBA model.
- [ ] Add optional SCSI-direct support for devices without TD64/NSD64 only if target hardware requires it; see [`docs/scsi-direct-plan.md`](docs/scsi-direct-plan.md).

### Lock/mutation semantics hardening

- [x] Add basic conservative mutation conflict checks.
- [x] Review rename/delete behavior with multiple open locks in more detail.
- [x] Add tests for deleting/renaming open directories.
- [x] Add tests for deleting/renaming files open for read vs update.
- [x] Align active-object rename and sharing behavior with AmigaOS reference filesystems. AmigaOS 3.1 observations showed that FFS and PFS3AIO allow renaming files/directories with active locks or file handles, including a parent with locked/open descendants, while rejecting deletion with `ERROR_OBJECT_IN_USE`. Fatso now rebases active lock/file paths and cached FatFs directory-entry metadata after rename, and follows PFS3AIO's single-writer matrix: read/read, read/update, and update/read succeed; update/update fails. `fatso-fstest observe` records the non-asserting comparison matrix.

### Error semantics and edge cases

- [x] Add tests for invalid FAT/AmigaDOS name characters.
- [x] Add tests for path component length boundaries.
- [x] Add tests for root directory operations that should fail.
- [x] Add tests for `SetProtection()` edge masks and unsupported bits.
- [x] Add tests for date range clamping/rounding.

## exFAT / large media roadmap

- [x] Pin security-patched FatFs as a pristine submodule and apply Fatso's task-state/exFAT-format adaptations only to a generated build copy.
- [x] Route mounted FatFs sector I/O through its embedded `FatsoVolume` context, avoiding task-registry lookup on the normal read/write path while preserving the standard raw formatter ABI.
- [x] Revalidate the direct-context handler matrix on AmigaOS 2.05, 3.1, and 3.2.2.1, plus disposable FAT12/FAT16/FAT32/exFAT formatting on AmigaOS 3.1.
- [x] Enable FatFs exFAT (`FF_FS_EXFAT = 1`) for small-volume experiments.
- [x] Create and document a 64 MiB raw exFAT hardfile test recipe.
- [x] Validate small exFAT hardfile with `fatso-fstest fatfs`, manual CLI smoke test, Workbench smoke test, and `fatso-fstest EXFAT:FS_TEST`/equivalent mounted target.
- [x] Implement MBR-limited 64-bit block-device dispatch for 512-byte LBAs through `0xffffffff`: split high/low offsets without 64-bit multiplication, prefer advertised NSD64, retry a stale fixed-media NSD advertisement once through legacy TD64, reject unprotected removable high-offset access, and never truncate/fall back to classic commands above 4 GiB.
- [ ] Complete representative real-device 64-bit coverage beyond Amiberry. A sparse FAT16 partition beginning at LBA 8,388,609 mounted read/write and passed create/read/delete plus the complete `fatso-fstest`; `iostatus` proved successful legacy `TD_READ64`/`TD_WRITE64`. The test-only `fatso-test.device` proxy validates one-shot stale advertised-NSD64 read/write fallback, removable ETD64 read/write success with no legacy fallback, generation-mismatch rejection before backing I/O, and fail-closed removable access without ETD64. Portable policy tests additionally cover ambiguous errors and known legacy failure.
- [x] Define and validate the classic large-file policy: files through `0x7fffffff` bytes are accessible; larger host-created files remain visible with saturated metadata and support lock/examine/rename/delete, but all public data-handle opens and data/position operations are rejected with `ERROR_OBJECT_TOO_LARGE`. Replacement opens cannot silently truncate them.
- [x] Add initial clamps/rejections for file sizes, offsets, disk block counts, and classic 32-bit CMD_READ/CMD_WRITE byte-offset overflow.
- [x] Add native synthetic overflow regression coverage for the production DosEnvec geometry and classic transfer planner, including full-cylinder `+1` wrap, 32-bit add/multiply boundaries, first-block/media range overflow, the last legal classic byte offset, the first illegal sector, and `MaxTransfer` edge cases.
- [x] Add raw FAT12/FAT16/FAT32/exFAT test images and preconfigured DOSDriver entries.
- [x] Derive initial fallback volume name from the DOSDriver node name instead of hardcoded `FAT0`.
- [x] Split diagnostics by purpose and memory footprint into `fatso-diag`, `fatso-check`, `fatso-fstest`, `fatso-devtest`, `fatso-inspect`, and `fatso-wbtest`; keep production and diagnostic release archives separate.
- [x] Add deterministic, privilege-free scripted test-image regeneration through a host build of Fatso's patched FatFs core, including raw FAT12/FAT16/FAT32/exFAT images, mixed MBR and hybrid MBR/RDB composition, structural/payload/LSEG validation, SHA-256 manifests, and byte-for-byte reproducibility checks.
- [ ] Revisit character encoding policy for exFAT/LFN Unicode names after 0.1; see [`docs/unicode-policy.md`](docs/unicode-policy.md).

## Documentation / release

- [x] Organize probe, mount-management, media-tool, and FatFs adapter sources into focused subdirectories.
- [x] Update README with current implemented feature set.
- [x] Document `fatso-fstest` usage and coverage.
- [x] Add manual Workbench checklist.
- [x] Document known warnings from the vbcc build.
- [x] Update README and `fatso.guide` for self-contained hybrid MBR/RDB formatting, RDB automount, `fatso-format mirror-rdb`, and alpha-quality scope.
- [x] Bump package version to `0.1-alpha2`.
- [x] Build and inspect early combined release archives; current releases separate the production `fatso-<version>.lha` payload from `fatso-diag-<version>.lha` diagnostics.
- [x] Tag and publish `v0.1-alpha1` / `v0.1-alpha2` Forgejo releases with `.lha` assets.
- [x] Prepare `0.1-alpha3` packaging polish: release drawer icon, initial `Install-fatso` AmigaDOS copy script, release-first docs, source-build section with repository URL, and direct Makefile support for `VBCC`/`NDK32_INC`/`NDK32_LIB`.
- [x] Replace the copy script with separate production and diagnostic Commodore Installer projects, including safe defaults, opt-in DOSDriver/test-device installation, Pretend support, and targeted removal.
- [x] Fix both Installer action menus so choice 0 installs and choice 1 removes; the alpha11 scripts had these branches inverted.
- [x] Prepare `0.1-alpha11` production and diagnostic archives with focused diagnostic commands, expanded `fatso-check`, `fatso-format mirror-rdb`, native Installer compilation checks, complete 153-assertion regression passes on AmigaOS 2.05, 3.1, and 3.2.2.1, and rebuilt hybrid MBR/RDB validation on an explicitly configured Rev 6 68060 profile.
- [x] Tag and publish `v0.1-alpha11` with both `.lha` assets.
- [x] Add idempotent production-Installer choices for MBR/RDB `fatso-monitor` startup management, defaulting to no `S:User-Startup` change.
- [x] Add a combined distribution ADF with one Installer for production Fatso, diagnostics, optional test infrastructure, and version-aware opt-in installation of stable `compactflash.device` 1.44 from the maintained `pulchart/cfd` fork, with 68000 and 68020+ tiers; keep that third-party driver out of both normal LHA archives.
- [ ] For the final `0.1` release, switch versioned binaries from Installer `copyfiles` to `copylib`; keep configuration and DOSDriver examples on explicit `copyfiles` operations.
- [x] Tag and publish `v0.1-alpha3` Forgejo release with `.lha` asset.
- [x] Prepare `0.1-alpha4` bug-fix packaging for standard exFAT upcase generation, formatting/hybrid embedding, and Windows fixed-VHD test-image wrapping.
- [x] Document intended minimum AmigaOS version and tested emulator/hardfile OS matrix (2.05, 3.1, 3.2.2.1); real-device coverage remains tracked separately.
