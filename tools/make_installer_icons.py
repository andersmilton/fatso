#!/usr/bin/env python3
"""Create Fatso-owned Installer Project icons from Fatso Tool icon artwork."""

from __future__ import annotations

import argparse
import struct
from pathlib import Path


DISK_OBJECT_TYPE_OFFSET = 48
DEFAULT_TOOL_POINTER_OFFSET = 50
TOOL_TYPES_POINTER_OFFSET = 54
WBTOOL = 3
WBPROJECT = 4


def counted_string(value: str) -> bytes:
    encoded = value.encode("latin-1") + b"\0"
    return struct.pack(">I", len(encoded)) + encoded


def make_project_icon(source: Path, app_name: str) -> bytes:
    data = bytearray(source.read_bytes())
    if data[:4] != b"\xe3\x10\x00\x01":
        raise ValueError(f"{source} is not a version-1 Amiga icon")
    if data[DISK_OBJECT_TYPE_OFFSET] != WBTOOL:
        raise ValueError(f"{source} is not a Tool icon")
    if any(data[DEFAULT_TOOL_POINTER_OFFSET : TOOL_TYPES_POINTER_OFFSET + 4]):
        raise ValueError(f"{source} already has a default tool or tool types")

    data[DISK_OBJECT_TYPE_OFFSET] = WBPROJECT
    data[DEFAULT_TOOL_POINTER_OFFSET : DEFAULT_TOOL_POINTER_OFFSET + 4] = struct.pack(
        ">I", 1
    )
    data[TOOL_TYPES_POINTER_OFFSET : TOOL_TYPES_POINTER_OFFSET + 4] = struct.pack(
        ">I", 1
    )

    tool_types = (
        f"APPNAME={app_name}",
        "MINUSER=AVERAGE",
        "DEFUSER=AVERAGE",
    )
    data += counted_string("Installer")
    data += struct.pack(">I", 4 * (len(tool_types) + 1))
    for value in tool_types:
        data += counted_string(value)
    return bytes(data)


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("output_dir", nargs="?", type=Path, default=Path("icons"))
    parser.add_argument(
        "--target",
        choices=(
            "Install-fatso.info",
            "Install-fatso-diag.info",
            "Install-fatso-complete.info",
        ),
        help="generate only the named Installer Project icon",
    )
    args = parser.parse_args()

    version = Path("VERSION").read_text(encoding="ascii").strip()
    mappings = (
        ("fatso.info", "Install-fatso.info", f"Fatso {version}"),
        (
            "fatso-diag.info",
            "Install-fatso-diag.info",
            f"Fatso diagnostics {version}",
        ),
        (
            "fatso.info",
            "Install-fatso-complete.info",
            f"Fatso complete {version}",
        ),
    )
    args.output_dir.mkdir(parents=True, exist_ok=True)
    for source_name, destination_name, app_name in mappings:
        if args.target is not None and destination_name != args.target:
            continue
        source = args.output_dir / source_name
        destination = args.output_dir / destination_name
        destination.write_bytes(make_project_icon(source, app_name))


if __name__ == "__main__":
    main()
