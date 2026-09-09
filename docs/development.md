# Building and developing Fatso

[Getting started](../README.md#getting-started) · [Documentation map](../README.md#documentation)

Commands on this page run on the build host. Install a release on the Amiga if you only want to use Fatso.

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
make CROSS_COMPILE=/path/to/toolchain/bin/m68k-amigaos- clean all
```

`NDK32_ROOT` is only used by `make release` to copy stock Workbench icons; it is not used for compilation. Set it to an AmigaOS 3.2 NDK tree when producing a release archive. `make release-adf` creates the combined 880 KiB distribution disk with `xdftool`; it verifies the pinned `pulchart/cfd` v20260614 source snapshot and both `compactflash.device` 1.44 CPU-tier checksums before staging them. `make release-all` produces both LHA archives and the ADF.

The default build uses `-std=c99 -Os -flto=auto` for 68000 and links command-line tools against libnix. The handler uses a minimal GCC startup that does not consume the DOS startup packet as a Workbench message. A dedicated linker script merges its code, data, and BSS into one stripped load segment so `build/fatso` remains suitable for both `L:fatso` and RDB `LSEG` embedding.

The pristine FatFs sources live under `third_party/fatfs`. Fatso-owned configuration and integration files live under `config/fatfs`, `src/fatfs`, and `patches/fatfs`; the build copies upstream `ff.c` into `build/generated/fatfs` and applies a checked patch there. The patch provides task-local mount state for shared RDB handler segments, routes mounted-volume I/O through the owning context without repeated Exec task lookup, and generates the standard Windows/macOS-compatible exFAT upcase table without modifying the submodule. Raw `f_mkfs()`/`f_fdisk()` operations retain FatFs's standard physical-drive callback ABI and use the small task binding because those paths have no mounted `FATFS` object.

The FatFs configuration is size/memory oriented while keeping write, exFAT, LFN, label, protection/date, and formatting support enabled: LFN work buffers are allocated on the handler stack (`FF_USE_LFN=2`), and file data uses the shared FatFs sector window (`FF_FS_TINY=1`) instead of a private 512-byte buffer per open file.

## Architecture

`fatso` is intended to be mounted by AmigaDOS as a filehandler in `L:`. It receives DOS packets and translates them to FatFs calls. FatFs reaches the media through `src/amiga_diskio.c`, which opens the underlying Exec block device described by the `FileSysStartupMsg` passed in `ACTION_STARTUP`.

Important NDK structures:

- `struct DosPacket` in `dos/dosextens.h`
- `struct FileSysStartupMsg` in `dos/filehandler.h`
- `struct DosEnvec` in `dos/filehandler.h`
- `struct IOStdReq` in `exec/io.h`

## Development checks

```sh
make check-overflow check-host-style
make check-guides check-installers check-icons
```

The first line runs portable arithmetic and device-policy tests. The second validates generated manuals, Installer scripts, and icons. Amiga-side testing is described in [Testing and diagnostics](testing.md).

See [guide authoring](../guide/README.md) before changing a manual, [release notes](release-notes.md) for previous changes, and [TODO](../TODO.md) for outstanding work. The [support record](validation.md) retains the detailed implementation and hardware validation history.

## Release packaging

Release targets generate the three Installer scripts from shared modules under `installer/` and recreate their own `dist/` staging trees. Retained emulator images under `build/` are preserved. Run `make check-installers` when changing an Installer source.

Use `make release`, `make release-diag`, or `make release-adf` for one package, and `make release-all` for all three. See the Makefile for packaging prerequisites.

## Future designs

These are proposals, not features of the current release:

- [Unicode and legacy filename policy](unicode-policy.md)
- [Optional SCSI-direct backend](scsi-direct-plan.md)
- [Kickstart 1.3 compatibility](kickstart-1.3-compatibility.md)
