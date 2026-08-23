  fatso-diag
      Small index that lists the focused diagnostic programs.

  fatso-check <mountname:>
      Recommended read-only first-line health check.  It verifies handler
      identity, root lock/examine, and volume information, then reports the
      handler release, volume label, FAT/exFAT type, validation and write-
      protection state, media class, block range, selected high-offset paths,
      latest I/O, capabilities, fallback count, MaxTransfer, effective transfer-
      buffer size, Mask/alignment, memory types, block size, unit, device flags,
      media-change support, and automatic/explicit/strict legacy-removable
      policy.  It performs no writes or handler-side file logging.  On a very
      low-memory classic MountList setup, start a lazy handler with one normal
      volume access before running fatso-check; loading both programs at once
      may exceed available memory.

  fatso-fstest [mode] [volume:path]
      AmigaDOS filesystem regression tests.  The explicit fatfs command opens
      a raw block device through Fatso's FatFs glue.  Optional encoding mode
      creates and removes an ENC_TEST directory with representative file names:

        fatso-fstest fatfs <device> <unit> <sectors> [flags] [encoding]

  fatso-devtest <command> [...]
      Low-level OpenDevice and block I/O tests.  Commands are io, iobench,
      devicequeue, devroute, devhook, and devproxy.  Run without arguments for
      details.  The media mode reports geometry, removable flags, TD_CHANGENUM,
      TD_CHANGESTATE, protection status, and drive type without writing:

        fatso-devtest io media <device> <unit> [flags]

      The read64 mode performs a read-only legacy TD_READ64 and prints the first
      16 bytes.  The explicit write64check mode reads one 512-byte sector with
      legacy TD_READ64, writes the exact same bytes back with TD_WRITE64, and
      rereads for comparison.  It requires final YES and must only be used on
      disposable, unmounted media.

      The read-only iobench resolves an existing mount's device and RDB or
      MountList limits, including MaxTransfer, Mask, and BufMemType.  It prefers
      a live Fatso-selected partition range, compares sector-aligned request
      sizes up to the lesser of MaxTransfer, the selected partition size, and
      256 KiB, and verifies that every size returns the same bytes:

        fatso-devtest iobench <mountname:>

      It measures performance only and cannot discover a controller's safe
      maximum transfer size.  Keep the mounted volume idle and do not remove or
      replace removable media while it runs.  The initial CMD_READ benchmark
      refuses selected ranges beginning at or above the classic 4 GiB byte-
      offset boundary and unclassified devices.  It also refuses removable
      devices unless a live status ABI v4 Fatso handler reports automatic or
      explicit legacy-removable mode.

  fatso-inspect <command> [...]
      Read-only structural inspection.  Commands are mbr, rdb, devicenode,
      filesystems, and volumes.  The mbr command scans raw/VBR/MBR media and can
      print MountList-style stanzas for static mounting.  The rdb command scans
      RDB/PART/FSHD/LSEG structures.  PART reports include complete available
      DosEnvec geometry, MaxTransfer, Mask, BufMemType, buffers, boot priority,
      DosType, and structural diagnostics for malformed, rounded, or incompatible
      values.  The devicenode command inspects an AmigaDOS DeviceNode;
      filesystems inspects FileSystem.resource; volumes inspects the DOS volume
      list.

  fatso-wbtest <command> [...]
      Media-change and Workbench integration tests.  Commands are epoch and
      trace; trace performs a Workbench-style lock and rename sequence.

The test-only build also produces the small standalone fatso-devproxy and
fatso-iostatus programs for 2 MiB and other low-memory systems that cannot load
a combined diagnostic after mounting a handler.
