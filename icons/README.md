# Fatso Workbench icon artwork

`icons/` contains the six authored, classic Amiga Workbench icon assets. Release-specific icon types, names, positions, drawer geometry, Default Tools, and Tool Types are generated under `build/generated/icons/`; generated derivatives are not kept in this directory.

| File | Use |
| --- | --- |
| `Fatso.info` | General Fatso artwork for the production drawer and `fatso-mount` |
| `Fatso Diagnostics.info` | Diagnostic drawer and command artwork |
| `Fatso Installer.info` | Production and complete Installer artwork; complete ADF disk artwork |
| `Fatso Diag. Installer.info` | Diagnostic Installer artwork |
| `FatsoToolBox.info` | Reserved for the future FatsoToolBox GUI partitioner/formatter |
| `FatsoToolBox Installer.info` | Reserved for the future FatsoToolBox Installer |

Generate and validate all release derivatives from the repository root with:

```sh
python3 tools/make_installer_icons.py build/generated/icons
python3 tools/make_installer_icons.py --validate-only
```

The generated Installer Project icons use `Installer` as their Default Tool and include `APPNAME`, `MINUSER`, and `DEFUSER` Tool Types. Package-specific manual sidecars preserve the distinct complete-ADF and LHA drawer layouts. The generated `fatso-mount.info` retains the supported Workbench launch settings for `MODE`, `TYPE`, `DEVICE`, `UNIT`, `SECTORS`, `FLAGS`, `PREFIX`, and `HANDLER`.

No Commodore/ESCOM icon or executable is redistributed.
