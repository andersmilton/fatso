# Support and validation

[Getting started](../README.md#getting-started) · [Documentation map](../README.md#documentation)

This is the recorded validation history and implementation detail. For practical limits, see the [user guide](user-guide.md#limits-and-compatibility). Passing a test on one device does not establish support for every controller.

## Recorded coverage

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
- Physical 720 KiB FAT12 DD floppy validation on A1200/68060 DF1 through `mfm.device` 45.4: full format/verification, mount/status, ordinary filesystem and path-boundary suites, disk-full recovery, mutation/metadata semantics, flush, and reboot/remount persistence passed. A fresh CrossDOS low-level format was remounted through Fatso with zero fallbacks; the physical protected-remount suite passed `ID_WRITE_PROTECTED`, existing-file reads, rejection of all tested mutations and `ACTION_FORMAT`, no partial changes, restored-writable remount, and fixture cleanup. Live removal testing exposed hard reboots in old-driver interactions: first during asynchronous notification, then during repeated fresh access while empty. The compatibility path now retains the `MD_SETPARMS` environment and configured empty channel, avoids MFM change interrupts and Fatso motor commands, keeps repeated absent polls stable, and fails fresh empty-media access without driver I/O; final physical revalidation remains pending
- Physical 880 KiB FAT12 DD floppy validation on the same A1200/68060 DF1 through experimental `fatso.device` backed by `trackdisk.device`: raw 1,760-sector format/verification, static FAT classification, `ETD_READ`/`ETD_WRITE` forwarding with zero fallbacks, the ordinary filesystem and path-boundary suites, disk-full recovery, flush, and persistence across a full reboot/remount passed. The physical write-protect tab also passed the complete writable-create → protected-remount → writable-cleanup workflow: `ID_WRITE_PROTECTED`, reads, rejection of update/create/delete/rename/protection/date/format mutations, unchanged fixtures, and restored writable deletion all passed. Physical A→empty→A reinsertion passed asynchronous volume retirement/publication, distinct epochs (`TRACKFAT` → `TRACKFAT-2`), stale file/lock rejection and release, replacement writes, and retired-node cleanup. This exposed a latched trackdisk motor after read-only follow-up I/O; removable handlers now use a resettable three-second idle timer and best-effort `ETD_MOTOR`/`TD_MOTOR`, validated by automatic LED shutdown after directory reads and complete media transitions. The reboot-scoped real-hardware `Cause()` hook learned the ROM `DF1:` listener on its provisional first transition, then passed learned `0x0b` second cycles, FAT→empty→native and native→empty→FAT routing, physical FAT↔OFS replacement, native Workbench presentation, FAT suppression, idempotent reinstall, and clean rejection of first install with media present. An unreadable native disk exposed repeated classification retries; failed bounded sector reads now settle as native instead of retaining dirty state, validated by normal `DF1:Unreadable` publication and motor shutdown on the same hardware
- Standalone raw-media formatter tool (`fatso-format`) using FatFs `f_mkfs()`
- Self-contained hybrid MBR/RDB formatting: the explicitly selected `fatso-format ... hybrid YES` mode embeds `L:fatso` into an RDB `FSHD`/`LSEG` chain for boot-time import/automount
- Hybrid/RDB converter tool (`fatso-format mirror-rdb`) for adding PC MBR entries to compatible existing RDB FAT/exFAT disks
- Experimental volume-scoped `ACTION_FORMAT` support for AmigaDOS `Format()` / `Format DRIVE ...`; `fatso-format action ...` provides explicit FAT12/FAT16/FAT32/exFAT selectors, while topology-changing hybrid formatting remains in the standalone formatter
- Split disk identity for compatibility: public volume nodes retain standard `ID_MSDOS_DISK` (`MSD\0`), while `InfoData` reports `ID_INTER_FFS_DISK` (`DOS\3`), following PFS3's established third-party compatibility behavior
- Basic write safety:
  - write-protect latch/probe where supported
  - dirty tracking
  - sync fallback using `CMD_UPDATE` / `CMD_FLUSH`
  - removable-media motor control: successful sync/close stops supported motors immediately, while a resettable three-second idle timer stops motors after read-only traffic; unsupported drivers are probed once and retain their previous behavior
  - AmigaDOS-style active-object mutation semantics: deletion remains blocked by live locks/handles, while rename rebases active file/lock identity, including descendants
  - PFS3AIO-style single-writer sharing: read/read, read/update, and update/read are allowed; update/update is rejected
  - controlled concurrent FAT32/exFAT regression coverage on separate RDB partitions
  - explicit removable-media volume epochs: asynchronous `TD_ADDCHANGEINT` notification on `trackdisk.device`, `ACTION_DISK_CHANGE`, or a fresh device/root access after a confirmed media change retires the removed medium's DOS volume node while stale locks/files remain safely releasable, publishes a fresh node for the replacement medium, and prevents stale objects from accessing or conflicting with the new media

Known remaining gaps:

- Broader validation on real Amiga block devices, removable-media swaps, and write-protected media. A real 68060 A1200 PCMCIA CompactFlash card has passed read/write/delete, the complete filesystem suite, clean dismount/remount persistence, and read-only request-size benchmarking through `compactflash.device`; a physical DD floppy has passed the complete write-protect workflow through `fatso.device`/`trackdisk.device`
- Broader real-hardware validation of removable-media hot-swap/re-identification. A real `compactflash.device` 1.21 PCMCIA card without `TD_CHANGENUM` has validated asynchronous removal/insertion, distinct volume epochs, stale-object rejection and release, replacement writes, retired-node cleanup, and reboot persistence through automatic legacy-removable mode. A physical `trackdisk.device` DD floppy has passed the same generation-protected lifecycle, including FAT↔native A→B replacement through the experimental hook. The emulator path additionally covers coalesced A→B replacement, inhibit deferral, and listener teardown; `mfm.device` live replacement and other drivers/controllers still need testing.
- Broader real-device validation of the conservative always-bounced `Mask`/`BufMemType` transfer path; `compactflash.device` has passed with `Mask=0xfffffffe` and public memory, while unusual masks/controllers still need coverage and may fail cleanly if Exec cannot return a suitable range
- Broader 64-bit device validation: Amiberry validates fixed-hardfile legacy `TD_READ64`/`TD_WRITE64` beyond 4 GiB, one-shot fallback from stale advertised NSD64 through an actual test device, generation-protected removable ETD64 reads/writes, generation-mismatch rejection before backing I/O, and fail-closed removable access without ETD64. Coverage includes cycle-exact 68000/Kickstart 2.05 with 2 MiB, cycle-exact 68020/Kickstart 3.1, and a faster 68030/Kickstart 3.2.2.1 configuration. Representative real-device coverage remains pending. SCSI-direct and GPT are outside the current MBR-limited scope; any future SCSI-direct fallback is deferred and constrained by [`docs/scsi-direct-plan.md`](scsi-direct-plan.md)
- exFAT hardening beyond the current small-volume 32-bit-limited FatFs enablement; newly formatted exFAT volumes use the standard Windows/macOS upcase table for better host automount compatibility
- Broader character set/Unicode policy beyond the current Western Latin-1-ish ↔ CP850 mapping
- Full Amiga-native metadata semantics such as file comments, all protection bits, owner/group, links, and record locking
- Boot/install validation for using fatso as a SYS: volume; current hybrid RDB automount support makes this plausible, but it is not yet a supported/released workflow
- Classic Workbench 3.1 treats `InfoData.id_DiskType = MSD\0` specially and creates redundant `<RDB device>:MSD` icons; unknown private `InfoData` types produce the same device presentation. Current builds report `DOS\3` through `InfoData`, matching PFS3's compatibility convention, while the public volume node remains accurately identified as `MSD\0`. This split identity, volume-pointer consistency, cross-volume rename rejection, and all four filesystem regression suites have been validated on AmigaOS 2.05, 3.1, and 3.2.2.1.

## exFAT and large-media validation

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

Disk capacity and individual-file capacity are separate. Classic AmigaDOS file sizes and positions are signed `LONG` values, so Fatso permits data access only for files through `0x7fffffff` bytes (2 GiB minus one).

Larger host-created FAT/exFAT files remain visible with a saturated reported size of `0x7fffffff` and may be locked, examined, renamed, or deleted, but input, update, replacement/truncating opens, reads, writes, seeks, and `SetFileSize()` are rejected with `ERROR_OBJECT_TOO_LARGE`. Ordinary writes and resizing are prevented from crossing the same limit; Fatso never exposes a misleading readable prefix of an oversized file.

A sparse Amiberry hardfile with a FAT16 partition beginning at LBA 8,388,609—512 bytes beyond the 4 GiB boundary—mounted read/write and passed a create/read/delete smoke test plus the complete `fatso-fstest`. The private `iostatus` query proved that Amiberry used successful legacy `TD_READ64`/`TD_WRITE64`.

The test-only `fatso-test.device` proxy then validated one-shot stale advertised-NSD64 read/write fallback, removable ETD64 read/write success without legacy fallback, generation-mismatch rejection before backing I/O, and fail-closed removable access when ETD64 is unavailable. Representative real-device validation remains pending.

Classic AmigaDOS 2.x packet APIs still expose many file sizes, offsets, and disk block counts as 32-bit `LONG`. `fatso` now clamps public metadata where possible and rejects file offsets/sizes or classic `CMD_READ`/`CMD_WRITE` byte offsets that would overflow current 32-bit assumptions. The 64-bit block path does not remove the 2 GiB file-access limit or establish broad real-device support for large volumes.

The production DosEnvec geometry and classic transfer calculations live in the portable `src/io_limits.c` module. Run `make check-overflow` to compile it natively with strict warnings and exercise synthetic boundary cases without allocating multi-gigabyte images. Coverage includes 32-bit add/multiply overflow, the full-cylinder `+1` wrap, first-block/count overflow, the last legal classic byte offset, the first illegal sector, media bounds, and aligned/unaligned/sub-sector `MaxTransfer` planning.


## Whole-disk MBR selection

This whole-disk DOSDriver path has been validated on AmigaOS 3.2.2.1 with disposable 64 MiB hybrid FAT32 and exFAT disks. In both cases the DOSDriver retained whole-disk geometry (`LowCyl=0`, `HighCyl=131071`), the filesystem partition began at LBA 2048, the on-disk label was visible through `List`, `fatso-wbtest trace identity` reported matching volume pointers, and the complete `fatso-fstest` suite passed. This validates handler-side MBR selection.

Native RDB boot-time discovery of both freshly formatted hybrids was also validated after full emulator-process restarts: AmigaOS received the RDB-created `FAT32:`/`EXFAT:` DeviceNodes from the embedded `FTSO` `FSHD`/`LSEG`, activated each handler, exposed the `FAT32HYB`/`EXFATHYB` volume labels, reported matching identity pointers, and passed both complete `dostest` suites.
