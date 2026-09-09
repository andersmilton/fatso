# Unicode and legacy filename policy

[Getting started](../README.md#getting-started) · [Development guide](development.md)

Current filename behavior and a deferred Unicode design. The frontend modes below are proposals, not available configuration options.

[Current behavior](#current-behavior) · [Limitations](#current-limitations) · [Proposed architecture](#preferred-architecture)

## Status

**Policy/design work only. Defer production encoding changes until after the final 0.1 release.**

The current Western 8-bit behavior is tested and should remain stable for 0.1. A Unicode transition affects pathname parsing, lock/file identity, directory enumeration, rename, notifications, volume labels, memory use, and every supported AmigaOS version.

## Current behavior

FatFs is configured with:

```text
FF_CODE_PAGE   = 850
FF_LFN_UNICODE = 0
FF_USE_LFN     = 2
FF_FS_EXFAT    = 1
```

FatFs therefore exposes CP850 byte strings even though FAT LFN and exFAT names are stored as UTF-16 on disk.

Fatso treats AmigaDOS and Workbench names as Western Latin-1-like 8-bit strings. `src/charset.c` is the conversion boundary:

```text
Amiga byte string -> CP850 -> FatFs
FatFs CP850       -> Latin-1-like Amiga byte string
```

The current policy works for the tested Western names, including `café`, `åäö`, and `über`.

## Current limitations

### Unrepresentable on-disk names

A Unicode name that CP850 cannot represent cannot be exposed faithfully through the current FatFs API mode.

For FAT, FatFs may expose the short 8.3 alias when the LFN cannot be converted. For exFAT there is no short-name fallback; conversion can produce `?`, making different names ambiguous or inaccessible.

Replacement or transliteration cannot be used as an addressing policy unless it is collision-safe. Two different on-disk names must never resolve to the same Amiga-visible name.

### Unmapped Amiga bytes

`fatso_latin1_to_cp850_byte()` currently preserves an unmapped byte unchanged. This helps retain some unusual byte names, but it is not semantically lossless: FatFs interprets the preserved value as CP850, not as Latin-1.

### Lengths are byte-oriented

Classic AmigaDOS interfaces expose byte strings and fixed-size fields. UTF-8 uses a variable number of bytes per character, so these limits must be re-audited:

- BSTR component length.
- `FileInfoBlock.fib_FileName`.
- `FATSO_MAX_PATH`, the full internal path limit used by per-lock/per-file storage; this is distinct from FatFs's per-component `FF_MAX_LFN` limit.
- Volume-label buffers.
- FatFs `FF_LFN_BUF` and `FILINFO` size.
- The handler's 16 KiB stack.

UTF-8 must never be truncated in the middle of a sequence.

## Goals

A future policy should:

1. Preserve every on-disk Unicode code point internally.
2. Keep the default classic Amiga experience compatible with Western 8-bit software.
3. Never merge distinct names through lossy conversion.
4. Give UTF-8-aware applications an explicit path to exact names.
5. Define deterministic behavior for names that the selected frontend cannot represent.
6. Avoid hidden normalization or case-folding changes.
7. Keep volume labels and filenames under one coherent conversion policy.

## Preferred architecture

Use a UTF-8 FatFs core while retaining a selectable Amiga-facing frontend.

```text
On-disk UTF-16
      |
      v
FatFs UTF-8 API (`FF_LFN_UNICODE=2`)
      |
      +-- default Western 8-bit frontend
      +-- explicit UTF-8 pass-through frontend
      +-- future legacy code-page frontends
```

UTF-8 is preferable to FatFs UTF-16 mode because `TCHAR` remains `char`, minimizing changes to the surrounding C path machinery.

## Frontend modes

### Western 8-bit compatibility mode

This should remain the default initially.

- Convert representable Unicode to the existing Amiga Western byte policy.
- Reject newly created names that cannot be represented exactly.
- Prefer a valid FAT short name when available.
- Do not expose ambiguous `?` replacements as addressable names.
- Define a collision-safe alias policy for exFAT only after the UTF-8 core is stable.

### UTF-8 pass-through mode

An explicit per-volume option could expose UTF-8 bytes directly to AmigaDOS clients.

Advantages:

- Exact round trips for arbitrary Unicode.
- Useful to modern shells, network tools, and UTF-8-aware applications.

Limitations:

- Classic Workbench and fonts may display mojibake.
- Legacy tools may compare or truncate bytes incorrectly.
- Classic case-insensitive behavior is not Unicode-aware.
- Fixed byte limits remain smaller than the corresponding Unicode name limits.

The mode must be opt-in and clearly visible in diagnostics.

### Synthetic aliases

A later compatibility layer could expose deterministic aliases for unrepresentable exFAT names.

An acceptable alias must be:

- Unique within the directory.
- Stable across remounts and enumeration order.
- Reversible to the real name.
- Valid under AmigaDOS and FAT restrictions.
- Bounded by classic component and path limits.
- Visibly synthetic so users do not confuse it with the stored name.

Simple transliteration, `?` replacement, or lossy truncation is not sufficient.

## Normalization policy

Do not silently normalize NFC/NFD during the first Unicode implementation.

- Preserve the exact on-disk sequence.
- Apply only the case behavior required by FatFs/filesystem lookup.
- Treat normalization-equivalent but byte-distinct names as distinct if the underlying filesystem does.
- Revisit normalization only with explicit collision and host-interoperability tests.

## Required implementation work

1. Set `FF_LFN_UNICODE=2` in an experimental configuration.
2. Replace CP850-facing pathname assumptions with UTF-8-aware conversion helpers.
3. Increase `FF_LFN_BUF`; 255 UTF-16 code units may require substantially more than 255 UTF-8 bytes.
4. Audit `FILINFO`, temporary directory buffers, lock/file path storage, and stack use.
5. Count code points or decoded units where the policy requires characters rather than bytes.
6. Implement strict conversion APIs that report unrepresentable input rather than silently replacing it.
7. Record the selected frontend mode in the volume context and status diagnostics.
8. Audit rename/rebase logic so active lock and file paths remain exact.
9. Audit volume-label length and forbidden-character handling under UTF-8.
10. Decide whether FatFs LFN buffers remain stack-backed (`FF_USE_LFN=2`) or move to heap allocation (`FF_USE_LFN=3`).

## Test vectors

Tests should cover at least:

- ASCII.
- Existing Western names.
- Greek and Cyrillic.
- CJK.
- Supplementary-plane characters/emoji.
- Composed and decomposed forms.
- Names differing only in unrepresentable characters.
- Names resembling synthetic aliases.
- Invalid UTF-8 from an Amiga client.
- Maximum BSTR, FIB, component, and path boundaries.
- Truncation at every UTF-8 sequence length.
- FAT LFN with valid short-name fallback.
- exFAT names with no legacy representation.
- Volume labels under every frontend mode.

Tests must assert that no two distinct on-disk names become the same addressable Amiga name.

## Proposed phases

### Phase 0: document and test the current bridge

- Keep production CP850 behavior.
- Add table-driven coverage for all byte mappings and known duplicate mappings.
- Document unmapped-byte behavior precisely.
- Create golden Unicode disk images for future testing.

### Phase 1: experimental UTF-8 FatFs core

- Build an alternate diagnostic handler with `FF_LFN_UNICODE=2`.
- Keep the Western frontend as the only exposed mode.
- Measure binary, heap, and stack growth.
- Run the complete existing filesystem matrix.

### Phase 2: explicit UTF-8 frontend

- Add a per-volume opt-in mode.
- Add diagnostics showing the active mode.
- Validate with UTF-8-aware CLI tools before claiming Workbench usability.

### Phase 3: classic-safe aliases

- Design and test collision-safe exFAT aliases.
- Keep the alias layer separate from the exact internal UTF-8 path.

## Open decisions

- Exact definition of the default Amiga Western character set.
- Whether frontend selection belongs in DosType, DosEnvec extension, tool type, or a separate configuration file.
- Whether invalid client UTF-8 is rejected or interpreted through the legacy frontend.
- Synthetic alias syntax and persistence rules.
- Whether any optional external codeset library is acceptable under the AmigaOS 2.04 baseline.

No production encoding setting should change until these decisions and collision tests are complete.
