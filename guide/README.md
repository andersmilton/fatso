# Generated AmigaGuide manuals

The two manuals are rendered from `guide/src/fatso.guide.in` and
`guide/src/fatso-diag.guide.in`.  A source line of the form

```text
{{include shared/example.guide.inc}}
```

is replaced recursively from `guide/src/`.  Includes must remain inside that
directory and cycles are rejected.  Shared installation and diagnostics text
lives in `guide/src/shared/`.

Render both checked-in references:

```sh
python3 tools/make_guides.py
```

Render to another directory, either positionally or with an option:

```sh
python3 tools/make_guides.py build/guides
python3 tools/make_guides.py --output-dir build/guides
```

Render one exact output filename:

```sh
python3 tools/make_guides.py --target fatso.guide
python3 tools/make_guides.py --target fatso-diag.guide
```

Validate expanded sources without writing files:

```sh
python3 tools/make_guides.py --validate-only
```

Rendering uses normalized LF line endings, emits no timestamps or other host
state, and encodes output as Latin-1.  The validator checks paired, unnested
`@NODE`/`@ENDNODE` directives, case-insensitively unique node names, the required
`MAIN` node, local navigation directives, and statically recognizable internal
`LINK` targets.  Quoted unresolved targets and path/URL-like targets are treated
as external to avoid rejecting links into other guides.
