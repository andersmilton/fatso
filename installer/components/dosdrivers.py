"""DOSDriver example copy/delete forms."""

from __future__ import annotations

from .forms import (
    FORCE_ASK,
    copyfiles,
    delete_if_exists,
    flag,
    join_forms,
    quoted,
    words,
)


RAW_NAMES = ("FAT12", "FAT16", "FAT32", "EXFAT")
MBR_NAMES = ("MBR12", "MBR16", "MBR32", "MBREXF")
REFERENCE_NAMES = ("fatso.mount.example", "fatso-hdf.mount.example", "CF0")


def install_raw() -> str:
    return copyfiles(
        prompt="Installing raw and superfloppy DOSDriver examples.",
        help=(
            "These entries are examples. Check Device, Unit, geometry, and other ",
            "settings before mounting them. They are installed with Activate=0.",
        ),
        source="DOSDrivers",
        dest="DEVS:DOSDrivers",
        clauses=(
            words("choices", *(quoted(name) for name in RAW_NAMES)),
            flag("files"),
            *FORCE_ASK,
        ),
    )


def install_mbr() -> str:
    return copyfiles(
        prompt="Installing fixed-offset MBR DOSDriver examples.",
        help=(
            "These example entries use fixed partition offsets and must be adapted ",
            "to the target disk. The MBR subdrawer prevents automatic mounting.",
        ),
        source="DOSDrivers/MBR",
        dest="DEVS:DOSDrivers/MBR",
        clauses=(
            flag("all"),
            flag("infos"),
            flag("noposition"),
            *FORCE_ASK,
        ),
    )


def install_references() -> str:
    return copyfiles(
        prompt="Installing reference DOSDriver configurations.",
        help=(
            "Includes CF0 and general mount examples in a non-auto-mounted ",
            "Examples subdrawer. Review Device and Unit before use.",
        ),
        source="DOSDrivers/Examples",
        dest="DEVS:DOSDrivers/Examples",
        clauses=(
            flag("all"),
            flag("infos"),
            flag("noposition"),
            *FORCE_ASK,
        ),
    )


def remove(*, include_references: bool) -> str:
    specs: list[tuple[str, str, bool]] = []
    specs.extend(
        (
            f"DEVS:DOSDrivers/{name}",
            f"Removing the {name} DOSDriver example.",
            False,
        )
        for name in RAW_NAMES
    )
    specs.extend(
        (
            f"DEVS:DOSDrivers/MBR/{name}",
            f"Removing the {name} DOSDriver example and its icon.",
            True,
        )
        for name in MBR_NAMES
    )
    if include_references:
        descriptions = (
            "Removing the fatso.mount reference example and its icon.",
            "Removing the fatso-hdf.mount reference example and its icon.",
            "Removing the CF0 reference example and its icon.",
        )
        specs.extend(
            (
                f"DEVS:DOSDrivers/Examples/{name}",
                prompt,
                True,
            )
            for name, prompt in zip(REFERENCE_NAMES, descriptions, strict=True)
        )
    return join_forms(
        delete_if_exists(
            path,
            prompt=prompt,
            help=(
                "Removes this installed example and, where applicable, its matching icon.",
            ),
            infos=infos,
        )
        for path, prompt, infos in specs
    )
