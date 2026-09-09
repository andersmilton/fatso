# Release notes

[Getting started](../README.md#getting-started) · [Documentation map](../README.md#documentation)

These notes describe earlier releases. They are historical records; consult [current support and validation](validation.md) for later hardware results.

## 0.1-alpha11

- Split the former all-in-one probe into focused `fatso-diag`, `fatso-check`, `fatso-fstest`, `fatso-devtest`, `fatso-inspect`, and `fatso-wbtest` commands with no legacy compatibility aliases
- Separated production and diagnostic LHA packages, keeping test-only device infrastructure out of the normal release
- Expanded the read-only `fatso-check` report with handler identity, filesystem and mount state, media class, 64-bit block range, selected I/O paths, latest command/error details, fallback count, and actionable fail-closed guidance
- Hardened NSD64/ETD64 fallback and removable-media generation handling, backed by the test-only `fatso-test.device` proxy and validated on 68000, 68020, and 68030 profiles
- Integrated RDB-to-MBR mirroring as `fatso-format mirror-rdb`, removed the separate `fatso-disco` command, and made FAT12/FAT16 inference use validated BPB cluster counts rather than optional filesystem-label text
- Added separate production and diagnostic Commodore Installer projects with safe defaults, Pretend support, targeted removal, and explicitly optional DOSDriver/test-device installation
- Validated `fatso-check` and the complete 153-assertion filesystem regression suite on AmigaOS 2.05, 3.1, and 3.2.2.1, including a cycle-exact 68000 A600 with 2 MiB RAM and the rebuilt hybrid MBR/RDB image on an explicitly configured Rev 6 68060 profile

## 0.1-alpha10

- Reduced per-handler heap use by keeping the long-lived volume context on the configured 16 KiB handler stack; command-line tools still allocate their context because the invoking shell stack is uncontrolled
- Routed mounted FatFs sector I/O directly through the owning embedded `FATFS` context, avoiding task-registry lookup on normal read/write paths and reducing formatter/probe state allocation
- Corrected formatter-created hybrid RDB data partitions to be automountable but non-bootable, matching the canonical hybrid image generator
- Validated conservative whole-disk single-partition MBR selection for FAT32 and exFAT on AmigaOS 3.2.2.1
- Validated complete FAT32 and exFAT hybrid formatting, MBR/RDB metadata, embedded-handler boot discovery, volume identity, and `fatso-fstest` after full Amiberry restarts
- Documented that Amiberry hybrid/RDB hardfiles require geometry autodetection (`0,0,0`) rather than an explicit synthetic whole-disk geometry

## 0.1-alpha9

- Made handler and tool volume ownership explicit, isolating per-task state for independently running handlers that share an RDB-loaded segment
- Confirmed that `DOS\3` reporting also prevents open Workbench drawers from closing after volume rename and `Show All Files` changes
- Updated the FatFs core to R0.16 patch 2 with fixes for CVE-2026-6682, CVE-2026-6687, and CVE-2026-6683
- Replaced the modified vendored FatFs copy with a pinned, pristine Git submodule plus a small checked Fatso integration patch
- Preserved per-handler FatFs state for shared RDB segments and Windows/macOS-compatible exFAT upcase-table generation
- Reorganized diagnostics, mounting utilities, standalone tools, and Fatso-specific FatFs integration into focused source directories
- Validated FAT12, FAT16, FAT32, and exFAT regression suites and Workbench volume identity on AmigaOS 2.05, 3.1, and 3.2.2.1

## 0.1-alpha8

- Eliminated redundant hybrid-RDB `MBR*:MSD` Workbench icons by reporting the established `DOS\3` compatibility type through `InfoData`, while preserving accurate `MSD\0` public volume identity and private `FTSO` RDB identity
- Stabilized volume identity across lazy remounts and added `fatso-wbtest trace identity` diagnostics to compare all public volume-pointer paths
- Hardened destructive formatting: mounted devices are inhibited around raw access, partition offsets and geometry are honored, numeric/range inputs are validated strictly, and FAT/exFAT labels are rejected before writes when invalid
- Enforced partition bounds and complete block transfers, and made `ACTION_FLUSH` sync open writable files before flushing the device
- Corrected canonical `ACTION_SET_PROTECT` packet decoding and tightened hidden leading-dot name fallback
- Validated emulator/hardfile behavior on AmigaOS 2.05, 3.1, and 3.2.2.1; real-hardware validation remains pending

## 0.1-alpha7

- Added opt-in `fatso-mount icon-cleanup [APPLY] [alias-prefix]` for hybrid-RDB Workbench fallback icons, with lock-backed aliases and handler-owned RDB-node detachment
- Added case-insensitive label collision handling and non-persistent `NAME-2` presentation fallbacks, including AmigaOS 3.2 startup handling
- Added a disposable duplicate/blank-label hybrid-RDB test-image mode
- Validated icon cleanup on AmigaOS 2.0, 3.1, and 3.2

## 0.1-alpha6

- Fixed an AmigaOS 2.0/68000 handler-startup address error: odd packet values can no longer be misidentified as direct `DeviceNode` or `FileSysStartupMsg` pointers after `TypeOfMem()` accepts their containing allocation

## 0.1-alpha5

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
