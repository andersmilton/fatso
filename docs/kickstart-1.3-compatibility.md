# Kickstart 1.3 compatibility plan

[Getting started](../README.md#getting-started) · [Development guide](development.md)

Developer design proposal. The current handler requires AmigaOS 2.04 or newer; there is no released Kickstart 1.3 compatibility module.

[Current incompatibilities](#current-incompatibilities) · [Proposed design](#preferred-rdb-selector-architecture) · [Limitations](#important-limitations)

## Status

**Deferred until after the final 0.1 release.**

This document records a possible compatibility design so that it is not lost. It is not part of the current release scope and does not commit the project to supporting Kickstart 1.3.

Fatso currently targets AmigaOS 2.04 or newer. The existing handler and tools should remain stable while 0.1 is completed and released.

## Motivation

Fatso filesystems may be distributed on media whose RDB contains an `FTSO` `FSHD` and embedded handler `LSEG` chain. Maintaining separate modern and Kickstart 1.3 RDB images would allow different embedded handlers to circulate and make media provenance and support harder to reason about.

The preferred compatibility model is therefore:

- Keep one canonical modern handler embedded in RDB media.
- Let that embedded handler detect an unsupported Kickstart version before entering its modern runtime.
- On Kickstart 1.3, load a locally installed `L:fatso-ks13` compatibility handler.
- Run the compatibility handler in the process and message port already created for the RDB handler.
- Keep the on-disk FAT/exFAT format, RDB partition geometry, and `FTSO` DosType unchanged.

This would make secondary Fatso RDB media readable on a Kickstart 1.3 system that has the compatibility module installed, without embedding two alternative handlers in the media.

## Current incompatibilities

The current handler cannot start on Kickstart 1.3:

- `src/handler.c` opens `dos.library` V37; Kickstart 1.3 provides V34.
- `src/handler_startup.S` opens `utility.library`, which is not present on 1.3. The current `nix20` runtime also uses it for arithmetic helpers.
- Handler code uses V36 APIs such as `ReplyPkt()`, `AllocVec()`, `FreeVec()`, `CreateMsgPort()`, `CreateIORequest()`, and the managed DOS-list functions.
- Volume publication depends on V36 `MakeDosEntry()`, `AddDosEntry()`, `RemDosEntry()`, `LockDosList()`, `AttemptLockDosList()`, and related calls.
- Notifications, `ExAll`, several file-handle packet variants, and some Workbench integration are post-1.3 features.
- Current installation and mounting documentation assumes the OS 2.x `DEVS:DOSDrivers` workflow rather than a 1.3 `DEVS:MountList`.

FatFs and the core FAT read/write logic are not inherently dependent on AmigaOS 2.x.

## Preferred RDB selector architecture

The embedded handler would begin with a small startup selector that is safe on V34:

```text
RDB imports the embedded FTSO LSEG
                |
                v
      V34-safe startup selector
                |
        +-------+-------+
        |               |
 dos.library >= 37   dos.library == 34
        |               |
        v               v
 modern embedded     LoadSeg("L:fatso-ks13")
 handler entry       and call module entry
```

### Same-process handoff

The selector should not create another handler process and should not proxy packets between ports.

The intended sequence is:

1. DOS creates the normal handler process from the embedded RDB segment.
2. The `ACTION_STARTUP` packet remains unread on that process's message port.
3. The selector opens `dos.library` V34 and checks its library version.
4. On V37 or newer, it enters the normal embedded handler.
5. On V34, it loads `L:fatso-ks13` with `LoadSeg()`.
6. It calls a documented compatibility-module entrypoint in the loaded segment.
7. The compatibility module uses the current process and message port, consumes the original startup packet, and runs the packet loop.
8. On `ACTION_DIE`, the module returns to the selector, which calls `UnLoadSeg()` and exits cleanly.

From DOS's perspective, the DeviceNode continues to refer to the same process and port throughout the handoff.

### Module ABI

The selector must not jump blindly into a normal executable `_start`. The compatibility binary needs an explicit callable module ABI, while optionally retaining normal `FileSystem=L:fatso-ks13` startup support.

A possible interface is:

```c
#define FATSO_KS13_MODULE_MAGIC 0x46543133UL /* 'FT13' */
#define FATSO_KS13_MODULE_ABI   1

struct FatsoKs13ModuleContext {
    ULONG magic;
    ULONG abi_version;
    struct ExecBase *sys_base;
    struct DosLibrary *dos_base;
    struct Process *process;
};

LONG fatso_ks13_module_entry(struct FatsoKs13ModuleContext *context);
```

The final ABI must specify:

- Register and stack calling convention.
- Ownership of the loaded segment.
- Which component replies to startup failure.
- Return behavior after `ACTION_DIE`.
- How fatal initialization errors are reported without calling `RemTask()` behind the selector.
- A magic and ABI version handshake so an unrelated or incompatible file is never entered.

### Selector restrictions

Everything executed before the OS-version branch must be safe on Kickstart 1.3:

- Use only V34 Exec and DOS calls.
- Open `dos.library` V34.
- Do not open `utility.library` until the modern path has been selected.
- Do not use `AllocVec()`, modern port/request constructors, notifications, or managed DOS-list calls.
- Do not consume the startup packet before the selected handler is ready.
- Provide a local packet-reply routine for clean startup failure.

If loading or validating the compatibility module fails, the selector should reply to `ACTION_STARTUP` with a useful error and leave no half-mounted DeviceNode task behind.

## Compatibility-handler scope

The first useful `fatso-ks13` should be deliberately narrower than the modern handler.

### Retain

- FAT12, FAT16, and FAT32.
- exFAT if memory and performance testing are acceptable.
- Classic lock and directory packets.
- Open, create, read, write, seek, close, delete, and rename.
- Classic `Examine()` and `ExNext()` behavior.
- Volume labels and public volume-node identity.
- `FileSysStartupMsg` and explicit `DosEnvec` geometry.
- RDB-provided partition geometry and `FTSO` DosType.
- `ACTION_TRUNCATE`/packet 1022 if its 1.3 behavior validates correctly.
- 68000 compatibility and the existing 16 KiB handler stack requirement.

### Initially omit or reduce

- DOS notifications.
- `ExAll` and newer file-handle packet variants.
- `SameLock()` compatibility extensions.
- Handler-side `ACTION_FORMAT`.
- Private status and Workbench presentation packets.
- Workbench 3.x icon-cleanup behavior.
- Dynamic `fatso-mount` partition discovery and DeviceNode creation.
- Live removable-media A-to-B volume-epoch parity; require dismount/remount initially.
- Optionally NSD64/TD64 and handler-side MBR auto-selection if the first profile is restricted to explicitly described fixed partitions below 4 GiB.

Features omitted from the 1.3 module must remain available in the normal embedded handler on supported OS versions.

## Required Kickstart 1.3 compatibility layer

The compatibility module is expected to require:

1. An `-mcrt=nix13` or equivalent software-runtime build profile.
2. V34-safe memory allocation wrappers using `AllocMem()` and `FreeMem()`.
3. V34-safe message-port and I/O-request construction.
4. A local equivalent of `ReplyPkt()`.
5. Manual V34 DOS-list traversal, volume-node allocation, publication, collision checking, and removal.
6. A V34 startup path that uses the packet's `FileSysStartupMsg`, `DosEnvec`, and DeviceNode without managed DOS-list APIs.
7. Conditional compilation for notifications, `ExAll`, newer FH packets, modern error codes, and private actions.
8. A Workbench 1.3-specific `InfoData.id_DiskType` policy established by testing rather than inheriting the Workbench 3.1 workaround.
9. A 1.3 `DEVS:MountList` fallback for explicitly mounting `L:fatso-ks13` without RDB handoff.

The DOS-list compatibility implementation is the highest-risk part. It must preserve valid `fl_Volume` pointers and public volume identity without calling beyond the V34 DOS library vector table.

## Important limitations

### Not a self-boot solution

`L:fatso-ks13` must reside on a filesystem that is already accessible.

Supported scenario:

```text
SYS: is FFS or another Kickstart 1.3-readable filesystem
SYS:L/fatso-ks13 is installed
A secondary Fatso RDB disk is attached
The embedded selector loads the local compatibility module
```

Unsupported bootstrap scenario:

```text
SYS: itself is a Fatso partition
fatso-ks13 exists only on that inaccessible Fatso partition
```

Making a Fatso partition directly bootable under Kickstart 1.3 would require the embedded handler itself to implement the V34 path rather than loading it from `L:`.

### `LoadSeg()` during handler startup

Calling `LoadSeg()` while the original `ACTION_STARTUP` packet is pending may re-enter DOS. It must be tested for:

- DOS startup serialization and list locking.
- Loading through another filesystem handler.
- `L:` assign resolution.
- Recursive resolution if `L:` points at the Fatso volume being started.
- Failure while the boot filesystem is inhibited or unavailable.

A fixed path such as `SYS:L/fatso-ks13` may be safer than relying only on the `L:` assign, but that also needs compatibility testing.

### Memory overhead

On a 1.3 system, both the embedded modern segment and the loaded compatibility segment would remain resident. Combined code, the 16 KiB stack, FatFs state, and I/O buffers may be too expensive for a 512 KiB machine.

Initial targets should be 1 MiB and 2 MiB systems. Unloading the embedded segment while execution originated from it is unsafe and should not be attempted in the first implementation.

### Physical PC-format floppies

Stock Kickstart 1.3 `trackdisk.device` does not by itself provide IBM-format FAT sectors through the block interface Fatso expects. Physical PC floppy support would require a compatible third-party `mfm.device`-style driver or a separate low-level implementation. Hard disks and hardfiles are the initial target.

## Alternatives considered

### Explicit `FileSystem=L:fatso-ks13` MountList

This is a useful fallback and should probably be supported. It can bypass the embedded RDB handler when exact partition geometry is known.

Disadvantages:

- It is not automatic.
- Geometry must be copied from the RDB into a MountList entry or generated by a separate tool.
- RDB-created nodes using the embedded handler may still exist under their original names.
- It cannot solve booting from a Fatso partition.

### Two alternative handlers embedded in RDB media

Rejected as the default plan. Multiple embedded variants would complicate versioning, selection, reproducibility, and support, and standard RDB selection does not provide a clean OS-version dispatch mechanism between two handlers sharing one DosType.

### One fully universal handler

A single handler compiled against a V34-safe runtime with runtime branches for modern APIs would avoid `LoadSeg()` and double residency. It may ultimately be cleaner, but it puts the V34 compatibility layer directly into the primary handler and expands the regression surface for supported 2.x/3.x systems.

The selector/module design should be prototyped first. If startup re-entry or memory overhead is unacceptable, a universal shared-core handler should be reconsidered.

## Proposed implementation phases

### Phase 0: defer

- Finish and release stable 0.1.
- Make no Kickstart 1.3 changes to the release handler before 0.1.

### Phase 1: selector proof of concept

- Split the current startup into a V34-safe selector and modern entrypoint.
- Confirm the modern path remains byte- and behavior-stable where practical.
- Load a small test module from `L:` on Kickstart 1.3.
- Prove that the module can receive and reply to the original startup packet using the same process port.
- Test missing, invalid, and wrong-ABI fallback files.

### Phase 2: minimal compatibility module

- Add the nix13/runtime compatibility layer.
- Implement packet reply, memory, port, request, and DOS-list adapters.
- Support a fixed FAT16 RDB partition with explicit geometry.
- Pass create/read/write/seek/rename/delete and classic directory tests.

### Phase 3: filesystem matrix

- Validate FAT12, FAT16, and FAT32.
- Evaluate exFAT memory and performance before enabling it by default.
- Validate volume naming, Workbench presentation, stale locks, inhibit, flush, and clean unmount.
- Add constrained removable-media behavior only after fixed media is stable.

### Phase 4: packaging

- Ship `fatso-ks13` separately from the normal archive or as an explicitly optional compatibility component.
- Provide a 1.3 MountList example and manual installation instructions.
- Document that the fallback must be installed on an already-readable system volume.
- Add a small version/ABI inspection utility only if necessary.

## Validation matrix

At minimum:

- Kickstart/Workbench 1.3 on 68000.
- 1 MiB and 2 MiB configurations; 512 KiB as an exploratory limit only.
- Boot from FFS, then attach a Fatso hybrid/RDB hardfile.
- FAT12, FAT16, and FAT32 partitions; exFAT separately.
- Embedded modern handler with no fallback installed: clean startup failure.
- Missing, corrupt, and wrong-ABI `fatso-ks13`: clean startup failure.
- Correct fallback installed: automatic same-process handoff.
- Supported OS with fallback present: embedded modern handler must still be selected.
- `ACTION_DIE`, dismount, warm reset, and repeated remount without leaked tasks or segments.
- Low-memory allocation failures at each startup stage.
- Regression runs on AmigaOS 2.05, 3.1, and 3.2.2.1 after selector integration.

## Acceptance criteria

A first compatibility release is successful when:

1. Every RDB image continues to contain one canonical modern Fatso handler.
2. Supported 2.x/3.x systems use that embedded handler with no behavioral regression.
3. Kickstart 1.3 can mount secondary Fatso RDB media when a matching `L:fatso-ks13` is installed on the system disk.
4. Missing or invalid fallback modules fail cleanly without hanging DOS or leaving an active handler task.
5. FAT12/FAT16/FAT32 basic filesystem regression tests pass on a 68000 Kickstart 1.3 profile.
6. The memory requirement and unsupported modern features are documented explicitly.

## Rough effort

These estimates should be revisited after the selector proof of concept:

| Milestone | Estimate |
| --- | ---: |
| Selector/module handoff prototype | 3–5 days |
| Useful fixed-media Kickstart 1.3 module | 1–2 additional weeks |
| RDB, Workbench, failure, and low-memory hardening | 1 additional week |
| Constrained removable-media support | 3–7 additional days |
| Full parity with current hot-swap and modern integration | several additional weeks |
| Physical PC floppy support without an external driver | separate 2–6 week project |

The selector approach is worthwhile only if it preserves the reliability of the modern embedded handler and provides a clear, testable failure mode on unsupported systems.
