# Fatso Workbench icons

These are classic two-bitplane, four-pen Amiga Workbench Tool icons. Each
`.info` file contains a 48x24 normal image and a distinct selected image.

The native artwork compensates for the approximately 1:2 pixel aspect ratio
of the default Amiga Workbench resolutions. The PNG previews therefore double
each source row and show the normal and selected states side by side.

| File | Subject |
| --- | --- |
| `fatso.info` | Fatso filesystem driver: floppy/volume with a large F |
| `fatso-diag.info` | Diagnostic package: magnifier |
| `Install-fatso.info` | Production Installer Project using Fatso artwork |
| `Install-fatso-diag.info` | Diagnostic Installer Project using diagnostic artwork |
| `FatsoToolBox.info` | GUI partitioner: partition map and resize arrow |

Regenerate the native icons and previews from the repository root with:

```sh
python3 tools/make_icons.py icons
python3 tools/make_installer_icons.py icons
```

The Installer Project icons retain Fatso-owned artwork and add `Installer` as
the Default Tool plus the standard `APPNAME`, `MINUSER`, and `DEFUSER` Tool
Types. They do not redistribute Commodore/ESCOM's separately licensed
Installer icon or executable.

The larger images in `concepts/` are source concepts. The native icons are
hand-redrawn on the final bitplane grid for clarity and period accuracy.
