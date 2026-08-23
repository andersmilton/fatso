#!/usr/bin/env python3
"""Generate positioned release-specific Workbench icons from authored assets."""

from __future__ import annotations

import argparse
import struct
from dataclasses import dataclass
from pathlib import Path


REPOSITORY_ROOT = Path(__file__).resolve().parents[1]
SOURCE_DIR = REPOSITORY_ROOT / "icons"
DISK_OBJECT_SIZE = 78
DRAWER_DATA_SIZE = 56

GADGET_RENDER_POINTER_OFFSET = 22
SELECT_RENDER_POINTER_OFFSET = 26
DISK_OBJECT_TYPE_OFFSET = 48
DEFAULT_TOOL_POINTER_OFFSET = 50
TOOL_TYPES_POINTER_OFFSET = 54
CURRENT_X_OFFSET = 58
CURRENT_Y_OFFSET = 62
DRAWER_DATA_POINTER_OFFSET = 66
TOOL_WINDOW_POINTER_OFFSET = 70

WBDISK = 1
WBDRAWER = 2
WBTOOL = 3
WBPROJECT = 4
NO_ICON_POSITION = -0x80000000

SOURCE_FILENAMES = {
    "Fatso.info",
    "Fatso Diagnostics.info",
    "Fatso Installer.info",
    "Fatso Diag. Installer.info",
    "FatsoToolBox.info",
    "FatsoToolBox Installer.info",
}
OUTPUT_FILENAMES = (
    "fatso-drawer.info",
    "fatso-diag-drawer.info",
    "fatso-mount.info",
    "fatso-diag.info",
    "Install-fatso.info",
    "Install-fatso-diag.info",
    "Install-fatso-complete.info",
    "fatso-manual.info",
    "fatso-diag-manual.info",
    "fatso-complete-manual.info",
    "fatso-complete-diag-manual.info",
    "Disk.info",
)
MOUNT_TOOL_TYPES = (
    "MODE=SCAN",
    "TYPE=MBR",
    "DEVICE=uaehf.device",
    "UNIT=ALL",
    "SECTORS=0",
    "FLAGS=0",
    "PREFIX=FAT",
    "HANDLER=L:fatso",
)
POSITIONED_ICON_SPECS = {
    "fatso-manual.info": ("docs/fatso.guide.info", (54, 61)),
    "fatso-diag-manual.info": ("docs/fatso-diag.guide.info", (58, 61)),
    "fatso-complete-manual.info": ("docs/fatso.guide.info", (53, 9)),
    "fatso-complete-diag-manual.info": ("docs/fatso-diag.guide.info", (293, 9)),
}


@dataclass(frozen=True)
class IconSpec:
    source: str
    icon_type: int
    default_tool: str | None = None
    tool_types: tuple[str, ...] = ()
    position: tuple[int, int] | None = None
    drawer_geometry: tuple[int, int, int, int] | None = None


def _u32(data: bytes | bytearray, offset: int) -> int:
    return struct.unpack_from(">I", data, offset)[0]


def _counted_string(value: str) -> bytes:
    encoded = value.encode("latin-1") + b"\0"
    return struct.pack(">I", len(encoded)) + encoded


def _read_counted_string(data: bytes, offset: int) -> tuple[str, int]:
    if offset + 4 > len(data):
        raise ValueError("truncated icon counted string")
    size = _u32(data, offset)
    end = offset + 4 + size
    if size < 1 or end > len(data) or data[end - 1] != 0:
        raise ValueError("invalid icon counted string")
    return data[offset + 4 : end - 1].decode("latin-1"), end


def _image_end(data: bytes, offset: int) -> int:
    if offset + 20 > len(data):
        raise ValueError("truncated icon image")
    _, _, width, height, depth, image_data, _, _, next_image = struct.unpack_from(
        ">hhHHHIBBI", data, offset
    )
    if next_image != 0:
        raise ValueError("chained icon images are not supported")
    end = offset + 20
    if image_data != 0:
        end += ((width + 15) // 16) * 2 * height * depth
    if end > len(data):
        raise ValueError("truncated icon image data")
    return end


def _artwork_and_tail(source: Path) -> tuple[bytearray, bytes]:
    data = source.read_bytes()
    if len(data) < DISK_OBJECT_SIZE or data[:4] != b"\xe3\x10\x00\x01":
        raise ValueError(f"{source} is not a version-1 Amiga icon")
    if data[DISK_OBJECT_TYPE_OFFSET] != WBTOOL:
        raise ValueError(f"{source} must be an authored Tool icon")
    if _u32(data, TOOL_WINDOW_POINTER_OFFSET) != 0:
        raise ValueError(f"{source} has an unsupported ToolWindow string")

    offset = DISK_OBJECT_SIZE
    if _u32(data, DRAWER_DATA_POINTER_OFFSET) != 0:
        offset += DRAWER_DATA_SIZE
    if _u32(data, GADGET_RENDER_POINTER_OFFSET) != 0:
        offset = _image_end(data, offset)
    if _u32(data, SELECT_RENDER_POINTER_OFFSET) != 0:
        offset = _image_end(data, offset)
    artwork_end = offset

    default_tool = None
    if _u32(data, DEFAULT_TOOL_POINTER_OFFSET) != 0:
        default_tool, offset = _read_counted_string(data, offset)
    tool_types: list[str] = []
    if _u32(data, TOOL_TYPES_POINTER_OFFSET) != 0:
        if offset + 4 > len(data):
            raise ValueError(f"{source} has a truncated ToolTypes array")
        array_size = _u32(data, offset)
        offset += 4
        if array_size < 4 or array_size % 4 != 0:
            raise ValueError(f"{source} has an invalid ToolTypes array")
        for _ in range(array_size // 4 - 1):
            value, offset = _read_counted_string(data, offset)
            tool_types.append(value)
    if default_tool not in (None, "") or tool_types:
        raise ValueError(f"{source} must not define a Default Tool or Tool Types")

    return bytearray(data[:artwork_end]), data[offset:]


def _render(spec: IconSpec) -> bytes:
    artwork, tail = _artwork_and_tail(SOURCE_DIR / spec.source)
    artwork[DISK_OBJECT_TYPE_OFFSET] = spec.icon_type
    artwork[DEFAULT_TOOL_POINTER_OFFSET : DEFAULT_TOOL_POINTER_OFFSET + 4] = (
        struct.pack(">I", 1 if spec.default_tool is not None else 0)
    )
    artwork[TOOL_TYPES_POINTER_OFFSET : TOOL_TYPES_POINTER_OFFSET + 4] = struct.pack(
        ">I", 1 if spec.tool_types else 0
    )
    current_x, current_y = spec.position or (NO_ICON_POSITION, NO_ICON_POSITION)
    artwork[CURRENT_X_OFFSET : CURRENT_X_OFFSET + 4] = struct.pack(">i", current_x)
    artwork[CURRENT_Y_OFFSET : CURRENT_Y_OFFSET + 4] = struct.pack(">i", current_y)

    if spec.drawer_geometry is not None:
        if _u32(artwork, DRAWER_DATA_POINTER_OFFSET) == 0:
            raise ValueError(f"{spec.source} does not contain DrawerData")
        struct.pack_into(">hhhh", artwork, DISK_OBJECT_SIZE, *spec.drawer_geometry)
        struct.pack_into(
            ">hhHHHii",
            artwork,
            DISK_OBJECT_SIZE + 38,
            92,
            63,
            0xFFFF,
            0xFFFF,
            1,
            0,
            0,
        )

    result = artwork
    if spec.default_tool is not None:
        result += _counted_string(spec.default_tool)
    if spec.tool_types:
        result += struct.pack(">I", 4 * (len(spec.tool_types) + 1))
        for value in spec.tool_types:
            result += _counted_string(value)
    result += tail
    return bytes(result)


def _positioned_icon(source: str, position: tuple[int, int]) -> bytes:
    path = REPOSITORY_ROOT / source
    source_data = path.read_bytes()
    if len(source_data) < DISK_OBJECT_SIZE or source_data[:4] != b"\xe3\x10\x00\x01":
        raise ValueError(f"{path} is not a version-1 Amiga icon")
    data = bytearray(source_data)
    struct.pack_into(">ii", data, CURRENT_X_OFFSET, *position)
    return bytes(data)


def _specs(version: str) -> dict[str, IconSpec]:
    return {
        "fatso-drawer.info": IconSpec(
            "Fatso.info", WBDRAWER, drawer_geometry=(31, 88, 193, 124)
        ),
        "fatso-diag-drawer.info": IconSpec(
            "Fatso Diagnostics.info",
            WBDRAWER,
            drawer_geometry=(173, 57, 202, 127),
        ),
        "fatso-mount.info": IconSpec(
            "Fatso.info", WBTOOL, tool_types=MOUNT_TOOL_TYPES
        ),
        "fatso-diag.info": IconSpec("Fatso Diagnostics.info", WBTOOL),
        "Install-fatso.info": IconSpec(
            "Fatso Installer.info",
            WBPROJECT,
            default_tool="Installer",
            tool_types=(f"APPNAME=Fatso {version}", "MINUSER=NOVICE", "DEFUSER=NOVICE"),
            position=(55, 3),
        ),
        "Install-fatso-diag.info": IconSpec(
            "Fatso Diag. Installer.info",
            WBPROJECT,
            default_tool="Installer",
            tool_types=(
                f"APPNAME=Fatso diagnostics {version}",
                "MINUSER=NOVICE",
                "DEFUSER=NOVICE",
            ),
            position=(59, 3),
        ),
        "Install-fatso-complete.info": IconSpec(
            "Fatso Installer.info",
            WBPROJECT,
            default_tool="Installer",
            tool_types=(
                f"APPNAME=Fatso complete {version}",
                "MINUSER=NOVICE",
                "DEFUSER=NOVICE",
            ),
            position=(173, 9),
        ),
        "Disk.info": IconSpec(
            "Fatso Installer.info",
            WBDISK,
            position=(23, 80),
            drawer_geometry=(0, 0, 453, 87),
        ),
    }


def _validate_source_set() -> None:
    actual = {path.name for path in SOURCE_DIR.glob("*.info")}
    if actual != SOURCE_FILENAMES:
        raise ValueError(
            f"icons/ must contain exactly {sorted(SOURCE_FILENAMES)!r}, got {sorted(actual)!r}"
        )


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "output_dir",
        nargs="?",
        type=Path,
        default=Path("build/generated/icons"),
    )
    parser.add_argument("--target", choices=OUTPUT_FILENAMES)
    parser.add_argument("--validate-only", action="store_true")
    args = parser.parse_args()

    _validate_source_set()
    version = (REPOSITORY_ROOT / "VERSION").read_text(encoding="ascii").strip()
    specs = _specs(version)
    rendered = {name: _render(spec) for name, spec in specs.items()}
    rendered.update(
        {
            name: _positioned_icon(source, position)
            for name, (source, position) in POSITIONED_ICON_SPECS.items()
        }
    )
    rerendered = {name: _render(spec) for name, spec in specs.items()}
    rerendered.update(
        {
            name: _positioned_icon(source, position)
            for name, (source, position) in POSITIONED_ICON_SPECS.items()
        }
    )
    if rendered != rerendered:
        raise AssertionError("icon generation is not byte-stable")

    selected = (
        ((args.target, rendered[args.target]),)
        if args.target is not None
        else tuple(rendered.items())
    )
    if args.validate_only:
        print(f"validated {len(selected)} generated icon(s)")
        return 0

    args.output_dir.mkdir(parents=True, exist_ok=True)
    for name, data in selected:
        destination = args.output_dir / name
        if not destination.exists() or destination.read_bytes() != data:
            destination.write_bytes(data)
        print(destination)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
