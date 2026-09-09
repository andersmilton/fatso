# Documentation authoring

[Getting started](../README.md#getting-started) · [Development guide](../docs/development.md)

Fatso has Markdown documentation for repository readers and AmigaGuide manuals for use on the Amiga. Update both when a user workflow changes.

## Where to edit

| Content | Markdown | AmigaGuide source |
| --- | --- | --- |
| First installation and mounted volume | [README](../README.md#getting-started) | [fatso.guide.in](src/fatso.guide.in), `MAIN` and `QuickStart` |
| Mounting, formatting, compatibility, troubleshooting | [User guide](../docs/user-guide.md) | `Install`, `MountMBR`, `MountRaw`, `MountRDB`, `Monitor`, and reference nodes |
| First diagnostic check and test commands | [Testing and diagnostics](../docs/testing.md) | [fatso-diag.guide.in](src/fatso-diag.guide.in), plus `Probe` in the main guide |
| Shared Installer and tool descriptions | Relevant user/testing page | [Shared sections](src/shared) |
| Build instructions and architecture | [Development guide](../docs/development.md) | `BuildSource` |
| Detailed test history and release changes | [Validation](../docs/validation.md), [release notes](../docs/release-notes.md) | Summarize current limits in `Support` |

The `QuickStart` node name is retained for existing links, even though its visible title is “Getting started”. Keep node identifiers stable when possible.

## Keep the manuals readable

- Put installation, one known device, and the expected result before advanced options.
- Distinguish Amiga Shell commands from commands run on the build host.
- Explain device/unit placeholders and use the mount name reported by the tool.
- Separate read-only health checks from tests that write files or sectors.
- Keep experimental workarounds and historical validation out of the first-run path.
- Update the contents, index, and previous/next navigation when adding a node.
- Use short paragraphs and wrap AmigaGuide prose around 72–78 columns. Preserve command lines and link expressions.
- Keep AmigaGuide text encodable as Latin-1. Generated files are build outputs; edit `guide/src/` first.

## Generate and validate

Run from the repository root:

```sh
python3 tools/make_guides.py
make check-guides
```

This regenerates both checked-in manuals under `guide/generated/`. Release packaging copies them to **Fatso Manual** and **Fatso Diag. Manual**.

To validate without writing output:

```sh
python3 tools/make_guides.py --validate-only
```

To render elsewhere or render one manual:

```sh
python3 tools/make_guides.py --output-dir build/guides
python3 tools/make_guides.py --target fatso.guide
python3 tools/make_guides.py --target fatso-diag.guide
```

Review the generated changes as well as the source. On the Amiga, check the main page, getting-started steps, links, and previous/next navigation in an AmigaGuide viewer. Workbench 2.0 needs a compatible third-party viewer.

## Shared text and validation rules

A source line such as:

```text
{{include shared/example.guide.inc}}
```

expands a file relative to `guide/src/`. Includes must stay inside that directory; cycles are rejected.

The generator normalizes line endings to LF and emits Latin-1 without timestamps or host-specific state. It validates paired, unnested nodes, unique node names, a `MAIN` node, navigation directives, and recognizable internal links. Quoted unresolved targets and path/URL-like targets are treated as external; check those separately when editing links.
