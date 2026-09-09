# Optional SCSI-direct block backend

[Getting started](../README.md#getting-started) · [Development guide](development.md)

Developer design proposal. SCSI-direct is not an available backend in the current release.

[Backend policy](#backend-policy) · [Probe sequence](#probe-sequence) · [Test plan](#test-plan-without-hardware)

## Status

**Design work only. Do not add SCSI-direct to the final 0.1 release unless real hardware demonstrates a device that needs it.**

Fatso already supports classic trackdisk commands below 4 GiB, advertised NSD 64-bit commands, and guarded legacy TD64 commands. SCSI-direct would add another controller-specific path, with different discovery, error, cache, and removable-media semantics. It should be justified by representative hardware rather than enabled speculatively.

This plan is limited to controllers that expose SCSI command pass-through through `HD_SCSICMD`. It is not a promise to support every device called "SCSI" by an Amiga driver.

## Motivation

The useful case is a fixed-media controller that:

- accepts `HD_SCSICMD` through its normal Exec device;
- does not provide usable advertised NSD64 commands;
- does not provide usable legacy TD64 commands; and
- needs access beyond the classic 32-bit byte-offset boundary.

SCSI-direct is not needed for ordinary media that work through the existing command paths. It should not replace a standard block-device interface merely because pass-through is available.

## Non-goals

The first implementation should not attempt:

- SCSI optical, tape, changer, or scanner support;
- ATAPI-specific behavior;
- arbitrary vendor commands;
- MODE SELECT or device reconfiguration;
- automatic discovery of a safe `MaxTransfer`;
- SCSI commands wider than required by Fatso's MBR-limited LBA model;
- retrying an ambiguous write through a different backend; or
- removable-media high-offset access without an atomic media-generation guard.

GPT and filesystem sizes beyond the current MBR/LBA policy remain separate projects.

## Backend policy

For fixed media, the preferred order should remain:

1. advertised NSD64;
2. guarded legacy TD64;
3. SCSI-direct, but only after a successful non-destructive probe;
4. classic commands for ranges below 4 GiB.

The exact ordering of classic commands for low offsets may remain a performance and compatibility choice. The important rule is that SCSI-direct must not silently take precedence over a working standard interface.

Backend selection should be established before filesystem writes begin and recorded in diagnostics. A failed read may be retried only when the failure is known to mean "command unsupported" and no media state is ambiguous.

### Write rule

Never retry an ambiguous failed write through another backend.

A timeout, transport error, reset, unit attention, or generic I/O error may occur after the device changed media. Fatso cannot assume the write was not performed. Retrying through NSD64, TD64, classic I/O, or SCSI-direct could duplicate or redirect a write.

Fallback after a write is permissible only when the selected command is rejected in a way that guarantees no data transfer occurred. If that guarantee is not available from the driver and sense data, fail the operation and latch an actionable error.

### Removable-media rule

Do not use SCSI-direct as a high-offset fallback for removable media in the first implementation.

Fatso's existing extended trackdisk path can bind I/O to a `TD_CHANGENUM` generation through `ETD_*`. Plain SCSI pass-through does not provide the same atomic guarantee between media identity and data transfer. Polling `TEST UNIT READY` or observing unit attention before a command is not equivalent: the medium can change after the check.

A future removable implementation would require a controller-specific atomic generation mechanism or another proof that replacement media cannot receive stale I/O. Without that, fail closed.

## Probe sequence

Probing must be non-destructive and performed once during backend setup, not repeatedly during ordinary I/O.

A candidate sequence is:

1. Verify that the Exec device accepts `HD_SCSICMD` with the expected `SCSICmd` request layout.
2. Issue `INQUIRY`, require a direct-access block device type, and require the SCSI removable-media (`RMB`) bit to be clear.
3. Require that the SCSI result and any existing `DGF_REMOVABLE`/handler classification consistently identify fixed media. Reject removable, contradictory, or unknown classification for high-offset SCSI-direct access.
4. Issue `TEST UNIT READY` if needed to distinguish transient not-ready state from unsupported pass-through.
5. Issue `READ CAPACITY(10)` and parse the returned last LBA and logical block size.
6. Require a logical block size compatible with Fatso's current sector model.
7. Issue a read-only `READ(10)` for a known in-range block into a `Mask`/`BufMemType`-compatible bounce buffer.
8. Compare capacity with device geometry and configured partition bounds where both are available. Refuse contradictory results rather than guessing.
9. Cache the successful capability result and expose the selected backend through status diagnostics.

An unsupported command, malformed response, impossible capacity, incompatible sector size, or inconsistent geometry should disable SCSI-direct cleanly.

`READ CAPACITY(10)` reports a 32-bit last LBA. That is sufficient for the current MBR-limited model. `READ CAPACITY(16)`, `READ(16)`, and `WRITE(16)` should be deferred until Fatso has an independently justified larger-media policy.

## Command set

The minimal command set is:

- `INQUIRY` for device type and basic identity;
- `TEST UNIT READY` for diagnostic state classification where useful;
- `READ CAPACITY(10)` for capacity and logical block size;
- `READ(10)` for data reads;
- `WRITE(10)` for data writes;
- `SYNCHRONIZE CACHE(10)` for explicit flush/update semantics.

Command descriptor blocks should be constructed by small pure functions that write each big-endian field explicitly. Do not rely on packed compiler bitfields or host structure layout.

Transfer planning must continue to honor:

- the configured `MaxTransfer` ceiling;
- `Mask` across the entire DMA range;
- `BufMemType`;
- the selected partition's first block and block count;
- logical-sector alignment;
- CDB transfer-length limits; and
- the controller's pass-through request-length limits, if known.

All device data should continue through Fatso's reusable bounce buffer. SCSI-direct is not a reason to expose arbitrary caller memory to DMA.

## Sense handling

When the driver returns valid sense data, classify at least these conditions:

- **Not ready:** no medium, becoming ready, or device unavailable. Map to the existing no-disk/not-validated behavior where possible.
- **Unit attention:** media change, reset, or changed parameters. Invalidate the selected backend/media state and do not replay an ambiguous write.
- **Data protect:** latch write-protection and return the corresponding AmigaDOS error.
- **Illegal request:** distinguish an unsupported opcode/field from an out-of-range request. Unsupported probe commands disable SCSI-direct; malformed production requests indicate a Fatso bug and must fail closed.
- **Medium error:** report a media I/O failure without backend fallback.
- **Hardware error:** report a device failure without unsafe replay.

Sense parsing must be bounded by the returned sense length and tolerate drivers that provide no useful sense data. Unknown or malformed sense must become a conservative generic failure, not success and not an automatic retry.

Diagnostics should retain the last SCSI status, sense key, additional sense code, and additional sense qualifier when status ABI space permits.

## Flush behavior

`SYNCHRONIZE CACHE(10)` should be used only after the SCSI-direct backend has been selected and its behavior is understood on target hardware.

Success means the command completed successfully, not merely that the Exec request was accepted. Unsupported flush semantics must be surfaced explicitly. Fatso should not claim durable flush behavior based on a no-op or an unverified fallback.

As with writes, an ambiguous flush failure must not trigger a replay through a different backend.

## Implementation structure

Keep SCSI-direct isolated from the filesystem layer:

- pure CDB encoding and response-decoding helpers;
- a probe/capability state in the block-device context;
- one bounded pass-through submission function;
- integration at the existing transfer-backend selection boundary;
- no SCSI knowledge in FatFs callbacks beyond the selected backend result.

The state should distinguish at least:

- not probed;
- supported and selected;
- known unsupported;
- temporarily unavailable/not ready; and
- invalidated after reset, unit attention, or media-state uncertainty.

Do not probe on every read/write. If a reset invalidates capabilities, require a controlled re-identification path before further writes.

## Test plan without hardware

Useful pre-hardware work includes:

1. Pure-C table tests for every CDB encoder:
   - LBA byte order;
   - transfer-block count;
   - zero/maximum legal values;
   - request splitting at command and `MaxTransfer` boundaries.
2. Response parser tests for:
   - `INQUIRY` device types;
   - `READ CAPACITY(10)` maximum LBA and block size;
   - fixed- and descriptor-format sense data;
   - truncated and malformed responses.
3. Policy tests proving:
   - standard 64-bit backends remain preferred;
   - SCSI-direct is never selected without a successful probe;
   - ambiguous reads do not cause unsafe backend switching;
   - ambiguous writes are never replayed;
   - removable high-offset I/O fails closed;
   - capacity and partition arithmetic cannot overflow.
4. Extend `fatso-test.device` with an opt-in SCSI-only mode and fault injection for:
   - unsupported `HD_SCSICMD`;
   - unsupported opcode;
   - short transfer;
   - unit attention;
   - data protect;
   - medium/hardware error;
   - timeout or transport failure;
   - contradictory capacity/geometry;
   - flush success and failure.

The simulated device should record command counts and CDB bytes so tests can prove that an ambiguous write was submitted exactly once.

## Real-hardware qualification

Before enabling or packaging the backend, record for each controller/device combination:

- Amiga model, CPU, Kickstart/Workbench version;
- controller and ROM/driver version;
- Exec device name, unit, and flags;
- fixed/removable classification;
- `Mask`, `MaxTransfer`, and `BufMemType`;
- standard NSD64/TD64 probe results;
- SCSI inquiry identity and capacity;
- read/write behavior below and above 4 GiB;
- exact-length and checksum verification;
- write-protect behavior;
- flush and power-cycle persistence;
- reset and error behavior; and
- whether sense data are complete and trustworthy.

Initial writes must use disposable media and known payloads. Performance alone is not qualification.

## Open decisions

- Which real controllers actually require this backend?
- Do their drivers implement `HD_SCSICMD` consistently enough for a shared path?
- What pass-through structure and sense-buffer constraints vary by driver version?
- Can any removable controller provide an atomic generation guarantee equivalent to `ETD_*`?
- Should low-offset traffic stay on classic commands after SCSI-direct is selected for high offsets?
- How should SCSI details be appended to the status ABI without increasing handler memory unnecessarily?
- Is `SYNCHRONIZE CACHE(10)` reliable on the target controllers, or must unsupported durability be documented per device?

Until hardware answers these questions, the existing NSD64/TD64 implementation remains the production large-media path.
