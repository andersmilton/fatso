# Fatso Workbench icons

These are classic two-bitplane, four-pen Amiga Workbench icons with distinct
normal and selected images.

| File | Subject |
| --- | --- |
| `fatso.info` | Fatso filesystem driver: floppy/volume with a large F |
| `fatso-diag.info` | Diagnostic package: magnifier |
| `Install-fatso.info` | Production Installer Project using Fatso artwork |
| `Install-fatso-diag.info` | Diagnostic Installer Project using diagnostic artwork |
| `Install-fatso-complete.info` | Combined ADF Installer Project using Fatso artwork |

Regenerate the Installer Project icons from the repository root with:

```sh
python3 tools/make_installer_icons.py icons
```

The Installer Project icons retain Fatso-owned artwork and add `Installer` as
the Default Tool plus the standard `APPNAME`, `MINUSER`, and `DEFUSER` Tool
Types. They do not redistribute Commodore/ESCOM's separately licensed
Installer icon or executable. The native `fatso.info` and `fatso-diag.info`
artwork is maintained directly on the final bitplane grid.
