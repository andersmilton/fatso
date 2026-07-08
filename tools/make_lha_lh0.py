#!/usr/bin/env python3
# fatso - AmigaOS FAT/exFAT filehandler.
# Copyright (c) 2026 Anders Milton/UHC.
# SPDX-License-Identifier: MIT
# Uses Elm-Chan FatFs for FAT/exFAT on-disk filesystem handling.

"""Create a simple uncompressed (-lh0-) LHA archive for fatso releases.

This intentionally implements only the classic level-0 header subset needed for
packaging the staged release tree. The resulting archive is larger than -lh5-
but avoids depending on an external LHA encoder on the host system.
"""

from __future__ import annotations

import os
import stat
import sys
import time
from pathlib import Path


def crc16_lha(data: bytes) -> int:
    crc = 0
    for byte in data:
        crc ^= byte
        for _ in range(8):
            if crc & 1:
                crc = (crc >> 1) ^ 0xA001
            else:
                crc >>= 1
            crc &= 0xFFFF
    return crc


def dos_time(timestamp: float) -> int:
    t = time.localtime(timestamp)
    year = max(1980, min(2107, t.tm_year)) - 1980
    return (
        (year << 25)
        | (t.tm_mon << 21)
        | (t.tm_mday << 16)
        | (t.tm_hour << 11)
        | (t.tm_min << 5)
        | (t.tm_sec // 2)
    )


def lha_name(path: Path) -> bytes:
    name = path.as_posix().encode("latin-1")
    if len(name) > 255:
        raise ValueError(f"LHA level-0 path is too long: {path}")
    return name


def file_header(name: bytes, data: bytes, timestamp: float) -> bytes:
    body = bytearray()
    body += b"-lh0-"
    body += len(data).to_bytes(4, "little")
    body += len(data).to_bytes(4, "little")
    body += dos_time(timestamp).to_bytes(4, "little")
    body += b"\x20"  # archive/file attribute
    body += b"\x00"  # header level 0
    body += bytes([len(name)])
    body += name
    body += crc16_lha(data).to_bytes(2, "little")

    if len(body) > 255:
        raise ValueError(f"LHA header is too large for {name!r}")

    header = bytearray()
    header.append(len(body))
    header.append(sum(body) & 0xFF)
    header += body
    return bytes(header)


def iter_files(root: Path):
    for dirpath, dirnames, filenames in os.walk(root):
        dirnames.sort()
        filenames.sort()
        for filename in filenames:
            path = Path(dirpath) / filename
            st = path.stat()
            if not stat.S_ISREG(st.st_mode):
                continue
            yield path, st


def make_archive(archive: Path, root: Path) -> None:
    root = root.resolve()
    base = root.parent
    root_info = root.with_name(root.name + ".info")

    with archive.open("wb") as out:
        if root_info.is_file():
            st = root_info.stat()
            rel = root_info.resolve().relative_to(base)
            data = root_info.read_bytes()
            out.write(file_header(lha_name(rel), data, st.st_mtime))
            out.write(data)
        for path, st in iter_files(root):
            rel = path.resolve().relative_to(base)
            data = path.read_bytes()
            out.write(file_header(lha_name(rel), data, st.st_mtime))
            out.write(data)
        out.write(b"\x00")


def main(argv: list[str]) -> int:
    if len(argv) != 3:
        print("usage: make_lha_lh0.py <archive.lha> <directory>", file=sys.stderr)
        return 2

    archive = Path(argv[1])
    root = Path(argv[2])
    if not root.is_dir():
        print(f"not a directory: {root}", file=sys.stderr)
        return 2

    archive.parent.mkdir(parents=True, exist_ok=True)
    make_archive(archive, root)
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv))
