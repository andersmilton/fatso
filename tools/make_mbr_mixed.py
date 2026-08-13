#!/usr/bin/env python3
# fatso - AmigaOS FAT/exFAT filehandler.
# Copyright (c) 2026 Anders Milton/UHC.
# SPDX-License-Identifier: MIT
# Uses Elm-Chan FatFs for FAT/exFAT on-disk filesystem handling.

"""Create a disposable MBR-partitioned fatso test image.

The generated image intentionally mixes primary and extended/logical partitions:

  p1: primary FAT12  payload copied from misc/fat12_1440K.hdf
  p2: primary FAT16  payload copied from misc/fat16_16M.hdf
  p3: extended container
      l1: logical FAT32 payload copied from misc/fat32_64M.hdf
      l2: logical exFAT payload copied from misc/exfat64M.hdf

It does not require root privileges or host OS filesystem tools. It writes the MBR
and EBR sectors directly, then embeds the already formatted raw images as the
partition contents.
"""

from __future__ import annotations

import argparse
import struct
from dataclasses import dataclass
from pathlib import Path

SECTOR = 512


@dataclass(frozen=True)
class Payload:
    name: str
    path: Path
    sectors: int
    ptype: int


@dataclass(frozen=True)
class Partition:
    name: str
    start: int
    sectors: int
    ptype: int
    payload: Payload | None = None


def le16(value: int) -> bytes:
    return struct.pack("<H", value)


def le32(value: int) -> bytes:
    return struct.pack("<I", value)


def fake_chs() -> bytes:
    # CHS is ignored for LBA partition types by modern consumers. Use the
    # conventional maxed-out placeholder to avoid pretending geometry exists.
    return bytes([0xFE, 0xFF, 0xFF])


def part_entry(ptype: int, start: int, sectors: int, bootable: bool = False) -> bytes:
    if start < 0 or sectors < 0:
        raise ValueError("negative partition start/size")
    if start > 0xFFFFFFFF or sectors > 0xFFFFFFFF:
        raise ValueError("partition start/size exceeds MBR 32-bit fields")
    boot = 0x80 if bootable else 0x00
    return (
        bytes([boot])
        + fake_chs()
        + bytes([ptype])
        + fake_chs()
        + le32(start)
        + le32(sectors)
    )


def empty_sector() -> bytearray:
    return bytearray(SECTOR)


def write_sector(image: bytearray, lba: int, sector: bytes | bytearray) -> None:
    if len(sector) != SECTOR:
        raise ValueError("sector must be exactly 512 bytes")
    off = lba * SECTOR
    image[off : off + SECTOR] = sector


def write_payload(image: bytearray, part: Partition) -> None:
    assert part.payload is not None
    data = part.payload.path.read_bytes()
    expected = part.sectors * SECTOR
    if len(data) != expected:
        raise ValueError(
            f"{part.payload.path} is {len(data)} bytes, expected {expected} "
            f"for {part.sectors} sectors"
        )
    off = part.start * SECTOR
    image[off : off + len(data)] = data


def make_mbr(primary: list[Partition], extended: Partition) -> bytes:
    sec = empty_sector()
    entries = []
    for part in primary:
        entries.append(part_entry(part.ptype, part.start, part.sectors))
    entries.append(part_entry(extended.ptype, extended.start, extended.sectors))
    while len(entries) < 4:
        entries.append(bytes(16))
    sec[446 : 446 + 64] = b"".join(entries[:4])
    sec[510:512] = b"\x55\xaa"
    return bytes(sec)


def make_ebr(
    logical_data_start: int,
    logical_sectors: int,
    logical_type: int,
    extended_base: int,
    next_ebr: int | None,
) -> bytes:
    sec = empty_sector()
    # First EBR entry: logical partition start is relative to this EBR sector.
    first_rel_start = logical_data_start - (logical_data_start - 1)
    entries = [part_entry(logical_type, first_rel_start, logical_sectors)]
    if next_ebr is not None:
        # Second EBR entry: next EBR start is relative to the extended base.
        next_rel_start = next_ebr - extended_base
        entries.append(part_entry(0x0F, next_rel_start, 1))
    while len(entries) < 4:
        entries.append(bytes(16))
    sec[446 : 446 + 64] = b"".join(entries[:4])
    sec[510:512] = b"\x55\xaa"
    return bytes(sec)


def write_dosdriver(path: Path, name: str, unit: int, low: int, high: int) -> None:
    path.write_text(
        f"/* DOSDrivers-style entry for {name} inside misc/mbr_mixed.hdf.\n"
        f"   Attach misc/mbr_mixed.hdf as a raw hardfile and update Unit if needed.\n"
        f" */\n\n"
        f"FileSystem  = L:fatso\n"
        f"Device      = uaehf.device\n"
        f"Unit        = {unit}\n"
        f"Flags       = 0\n"
        f"Surfaces    = 1\n"
        f"SectorsPerTrack = 1\n"
        f"SectorSize  = 512\n"
        f"Reserved    = 0\n"
        f"Interleave  = 0\n"
        f"LowCyl      = {low}\n"
        f"HighCyl     = {high}\n"
        f"Buffers     = 30\n"
        f"BufMemType  = 0\n"
        f"MaxTransfer = 0x1fe00\n"
        f"Mask        = 0x7ffffffe\n"
        f"StackSize   = 16384\n"
        f"Priority    = 10\n"
        f"GlobVec     = -1\n"
        f"DosType     = 0x4d534400\n"
        f"Activate    = 0\n"
    )


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument(
        "--root", type=Path, default=Path(__file__).resolve().parents[1]
    )
    parser.add_argument(
        "--unit",
        type=int,
        default=0,
        help="Unit value to place in generated DOSDriver examples",
    )
    parser.add_argument(
        "--input-dir",
        type=Path,
        default=None,
        help="directory containing the four raw filesystem payloads",
    )
    parser.add_argument("--output", type=Path, default=None)
    parser.add_argument(
        "--dosdrivers-dir",
        type=Path,
        default=None,
        help="output directory for generated DOSDriver examples",
    )
    parser.add_argument(
        "--no-dosdrivers",
        action="store_true",
        help="do not generate DOSDriver examples",
    )
    args = parser.parse_args()

    root = args.root
    misc = args.input_dir or root / "misc"
    out = args.output or root / "misc" / "mbr_mixed.hdf"
    dosdir = args.dosdrivers_dir or root / "misc" / "DOSDrivers" / "MBR"
    out.parent.mkdir(parents=True, exist_ok=True)
    if not args.no_dosdrivers:
        dosdir.mkdir(parents=True, exist_ok=True)

    fat12 = Payload("FAT12 primary", misc / "fat12_1440K.hdf", 2880, 0x01)
    fat16 = Payload("FAT16 primary", misc / "fat16_16M.hdf", 32768, 0x06)
    fat32 = Payload("FAT32 logical", misc / "fat32_64M.hdf", 131072, 0x0C)
    exfat = Payload("exFAT logical", misc / "exfat64M.hdf", 131072, 0x07)

    # Keep everything 2048-sector aligned except logical partition data, which
    # conventionally starts one sector after each EBR.
    p1 = Partition("MBR12", 2048, fat12.sectors, fat12.ptype, fat12)
    p2 = Partition("MBR16", 8192, fat16.sectors, fat16.ptype, fat16)
    ebr1 = 45056
    ext_start = ebr1
    l1 = Partition("MBR32", ebr1 + 1, fat32.sectors, fat32.ptype, fat32)
    ebr2 = 178176
    l2 = Partition("MBREXF", ebr2 + 1, exfat.sectors, exfat.ptype, exfat)
    ext_end = l2.start + l2.sectors - 1
    extended = Partition("extended", ext_start, ext_end - ext_start + 1, 0x0F)

    total_sectors = 311296  # 152 MiB, leaves padding after the final partition.
    image = bytearray(total_sectors * SECTOR)

    write_sector(image, 0, make_mbr([p1, p2], extended))
    write_sector(image, ebr1, make_ebr(l1.start, l1.sectors, l1.ptype, ext_start, ebr2))
    write_sector(image, ebr2, make_ebr(l2.start, l2.sectors, l2.ptype, ext_start, None))

    for part in (p1, p2, l1, l2):
        write_payload(image, part)

    out.write_bytes(image)

    if not args.no_dosdrivers:
        for part in (p1, p2, l1, l2):
            write_dosdriver(
                dosdir / part.name,
                part.name,
                args.unit,
                part.start,
                part.start + part.sectors - 1,
            )

    print(f"wrote {out} ({total_sectors} sectors, {len(image)} bytes)")
    print("layout:")
    print(f"  p1 primary FAT12: start={p1.start} sectors={p1.sectors}")
    print(f"  p2 primary FAT16: start={p2.start} sectors={p2.sectors}")
    print(f"  p3 extended:      start={extended.start} sectors={extended.sectors}")
    print(f"    ebr1:           start={ebr1}")
    print(f"    l1 FAT32:       start={l1.start} sectors={l1.sectors}")
    print(f"    ebr2:           start={ebr2}")
    print(f"    l2 exFAT:       start={l2.start} sectors={l2.sectors}")
    if not args.no_dosdrivers:
        print(f"wrote DOSDriver examples under {dosdir}")
    print("scan with:")
    print(f"  fatso-partscan uaehf.device <unit> {total_sectors}")


if __name__ == "__main__":
    main()
