  fatso-check <mountname:>
      Start here.  Read-only report of handler identity, filesystem,
      media state, and I/O configuration.

  fatso-inspect <command> [...]
      Read-only inspection of MBR/RDB layouts, DOS device nodes,
      FileSystem.resource, and volume lists.

  fatso-fstest [mode] [volume:path]
      Filesystem regression tests.  Many modes create, change, and
      delete files; use disposable media and a new test directory.

  fatso-devtest <command> [...]
      Device diagnostics, request-size benchmarks, and controlled raw
      I/O tests.  Some commands write sectors or change test hooks.
      Run without arguments for command-specific usage.

  fatso-wbtest <command> [...]
      Media-change and Workbench integration tests.  The epoch and trace
      modes can write files or rename objects; use disposable media.

  fatso-diag
      Small command index.  Run it to find the focused tools.

The test-only build also provides fatso-devproxy and fatso-iostatus for
low-memory systems that cannot load a grouped diagnostic after mounting.
