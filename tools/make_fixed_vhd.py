#!/usr/bin/env python3
# fatso - AmigaOS FAT/exFAT filehandler.
# Copyright (c) 2026 Anders Milton/UHC.
# SPDX-License-Identifier: MIT

"""Wrap a raw disk image in a fixed-size Microsoft VHD footer.

The payload bytes are copied unchanged and a 512-byte fixed-VHD footer is
appended. This is useful for trying raw fatso hybrid MBR/RDB images with
Windows' built-in virtual disk mounting tools, which expect VHD/VHDX rather
than arbitrary raw .hdf/.img files.
"""

from __future__ import annotations

import argparse
import struct
import time
import uuid
from pathlib import Path

SECTOR = 512
VHD_EPOCH_DELTA = 946684800  # Unix 1970-01-01 to VHD 2000-01-01


def vhd_chs(total_sectors: int) -> tuple[int, int, int]:
    """Return the legacy CHS geometry stored in a VHD footer."""
    total = min(total_sectors, 65535 * 16 * 255)
    if total >= 65535 * 16 * 63:
        sectors = 255
        heads = 16
        cylinders = total // (heads * sectors)
        return cylinders, heads, sectors

    sectors = 17
    cylinders_times_heads = total // sectors
    heads = (cylinders_times_heads + 1023) // 1024
    if heads < 4:
        heads = 4
    if cylinders_times_heads >= heads * 1024 or heads > 16:
        sectors = 31
        heads = 16
        cylinders_times_heads = total // sectors
    if cylinders_times_heads >= heads * 1024:
        sectors = 63
        heads = 16
        cylinders_times_heads = total // sectors
    cylinders = cylinders_times_heads // heads
    return cylinders, heads, sectors


def make_footer(size: int, creator: bytes = b"FTSO") -> bytes:
    if len(creator) != 4:
        raise ValueError("creator must be exactly 4 bytes")
    if size % SECTOR != 0:
        raise ValueError("raw image size must be a multiple of 512 bytes")

    cylinders, heads, sectors = vhd_chs(size // SECTOR)
    footer = bytearray(SECTOR)
    footer[0:8] = b"conectix"
    struct.pack_into(">I", footer, 8, 0x00000002)  # no temporary file
    struct.pack_into(">I", footer, 12, 0x00010000)
    struct.pack_into(">Q", footer, 16, 0xFFFFFFFFFFFFFFFF)  # fixed VHD
    struct.pack_into(">I", footer, 24, int(time.time()) - VHD_EPOCH_DELTA)
    footer[28:32] = creator
    struct.pack_into(">I", footer, 32, 0x00010000)
    footer[36:40] = b"Mac "
    struct.pack_into(">Q", footer, 40, size)
    struct.pack_into(">Q", footer, 48, size)
    struct.pack_into(">HBB", footer, 56, cylinders, heads, sectors)
    struct.pack_into(">I", footer, 60, 2)  # fixed hard disk
    footer[68:84] = uuid.uuid4().bytes
    footer[84] = 0
    struct.pack_into(">I", footer, 64, (~sum(footer) & 0xFFFFFFFF))
    return bytes(footer)


def main() -> None:
    parser = argparse.ArgumentParser(
        description="append a fixed-VHD footer to a raw disk image"
    )
    parser.add_argument("input", type=Path, help="raw input image, e.g. .hdf")
    parser.add_argument(
        "output",
        type=Path,
        nargs="?",
        help="output .vhd path (default: input name with .vhd suffix)",
    )
    args = parser.parse_args()

    src = args.input
    dst = args.output or src.with_suffix(".vhd")
    raw = src.read_bytes()
    footer = make_footer(len(raw))
    dst.write_bytes(raw + footer)

    cylinders, heads, sectors = vhd_chs(len(raw) // SECTOR)
    checksum = struct.unpack_from(">I", footer, 64)[0]
    print(f"wrote {dst}")
    print(f"raw_size={len(raw)} sectors={len(raw) // SECTOR}")
    print(f"vhd_size={dst.stat().st_size} footer=512")
    print(f"geometry={cylinders}/{heads}/{sectors}")
    print(f"checksum=0x{checksum:08x}")


if __name__ == "__main__":
    main()
