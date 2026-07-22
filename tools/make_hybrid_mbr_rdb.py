#!/usr/bin/env python3
# fatso - AmigaOS FAT/exFAT filehandler.
# Copyright (c) 2026 Anders Milton/UHC.
# SPDX-License-Identifier: MIT
# Uses Elm-Chan FatFs for FAT/exFAT on-disk filesystem handling.

"""Create a disposable hybrid MBR/RDB image from misc/mbr_mixed.hdf.

This keeps the PC-style MBR partition table/signature in sector 0 and also
writes Amiga RDB metadata into blocks 0..4:

  block 0: MBR + RDSK hybrid sector
  block 1: first PART block
  block 2: FSHD for fatso
  block 3+: LSEG chain containing build/fatso
  later reserved blocks: remaining PART blocks

The FAT/exFAT partition payloads are not modified.
"""

from __future__ import annotations

import argparse
import struct
from dataclasses import dataclass
from pathlib import Path

SECTOR = 512
TOTAL_SECTORS = 311296
# RDB filesystem-selection DosType. Keep this private to avoid CrossDOS or
# another FileSystem.resource entry for ID_MSDOS_DISK winning over the embedded
# fatso FSHD during automount. The handler may still report ID_MSDOS_DISK once
# running.
DOS_TYPE = 0x4654534F  # 'FTSO'

ID_RDSK = 0x5244534B
ID_PART = 0x50415254
ID_FSHD = 0x46534844
ID_LSEG = 0x4C534547
NULL_BLOCK = 0xFFFFFFFF
FSHD_BLOCK = 2
LSEG_START = 3
LSEG_PAYLOAD = 123 * 4

# DosEnvec offsets
DE_TABLESIZE = 0
DE_SIZEBLOCK = 1
DE_SECORG = 2
DE_NUMHEADS = 3
DE_SECSPERBLK = 4
DE_BLKSPERTRACK = 5
DE_RESERVEDBLKS = 6
DE_PREFAC = 7
DE_INTERLEAVE = 8
DE_LOWCYL = 9
DE_UPPERCYL = 10
DE_NUMBUFFERS = 11
DE_BUFMEMTYPE = 12
DE_MAXTRANSFER = 13
DE_MASK = 14
DE_BOOTPRI = 15
DE_DOSTYPE = 16
DE_BAUD = 17
DE_CONTROL = 18
DE_BOOTBLOCKS = 19


@dataclass(frozen=True)
class PartitionSpec:
    name: str
    low_cyl: int
    high_cyl: int
    bootpri: int = -10


@dataclass(frozen=True)
class RdbPartition:
    name: str
    block: int
    next_block: int
    low_cyl: int
    high_cyl: int
    bootpri: int = -10


PARTITION_SPECS = [
    PartitionSpec("MBR12", 2048, 4927),
    PartitionSpec("MBR16", 8192, 40959),
    PartitionSpec("MBR32", 45057, 176128),
    PartitionSpec("MBREXF", 178177, 309248),
]

PLANNER_TEST_PARTITION_SPECS = [
    PartitionSpec("PLAN12", 2048, 4927),
    PartitionSpec("PLAN16", 8192, 40959),
    PartitionSpec("PLAN32", 45057, 176128),
    PartitionSpec("PLANEX", 178177, 309248),
]


def put_u32(buf: bytearray, offset: int, value: int) -> None:
    buf[offset : offset + 4] = struct.pack(">I", value & 0xFFFFFFFF)


def get_u32(buf: bytes | bytearray, offset: int) -> int:
    return struct.unpack(">I", bytes(buf[offset : offset + 4]))[0]


def checksum_sum(buf: bytes | bytearray, summed_longs: int) -> int:
    total = 0
    for i in range(summed_longs):
        total = (total + get_u32(buf, i * 4)) & 0xFFFFFFFF
    return total


def set_checksum(buf: bytearray, summed_longs: int) -> None:
    put_u32(buf, 8, 0)
    checksum = (-checksum_sum(buf, summed_longs)) & 0xFFFFFFFF
    put_u32(buf, 8, checksum)


def verify_checksum(buf: bytes | bytearray, summed_longs: int) -> bool:
    return checksum_sum(buf, summed_longs) == 0


def bstr(name: str, size: int) -> bytes:
    raw = name.encode("ascii")
    if len(raw) > size - 1:
        raise ValueError(f"{name!r} too long for BSTR field")
    return bytes([len(raw)]) + raw + bytes(size - 1 - len(raw))


def make_env(low: int, high: int, bootpri: int, dos_type: int = DOS_TYPE) -> bytes:
    values = [0] * 20
    values[DE_TABLESIZE] = 16
    values[DE_SIZEBLOCK] = 128
    values[DE_SECORG] = 0
    values[DE_NUMHEADS] = 1
    values[DE_SECSPERBLK] = 1
    values[DE_BLKSPERTRACK] = 1
    values[DE_RESERVEDBLKS] = 2
    values[DE_PREFAC] = 0
    values[DE_INTERLEAVE] = 0
    values[DE_LOWCYL] = low
    values[DE_UPPERCYL] = high
    values[DE_NUMBUFFERS] = 30
    values[DE_BUFMEMTYPE] = 1
    values[DE_MAXTRANSFER] = 0x1FE00
    values[DE_MASK] = 0x7FFFFFFE
    values[DE_BOOTPRI] = bootpri
    values[DE_DOSTYPE] = dos_type
    values[DE_BAUD] = 0
    values[DE_CONTROL] = 0
    values[DE_BOOTBLOCKS] = 0
    return b"".join(struct.pack(">I", v & 0xFFFFFFFF) for v in values)


def make_rdb(
    base_sector: bytes | bytearray | None = None, high_rdsk_block: int = 4
) -> bytes:
    buf = bytearray(base_sector) if base_sector is not None else bytearray(SECTOR)
    # The RDB checksum covers only rdb_SummedLongs longwords. For the hybrid
    # sector-0 case, keep the MBR partition table and 0x55aa signature outside
    # that range intact, but clear the RDB-covered area before writing fields.
    buf[:256] = bytes(256)
    summed_longs = 64
    put_u32(buf, 0, ID_RDSK)
    put_u32(buf, 4, summed_longs)
    put_u32(buf, 12, 7)  # HostID; conventional nonzero value
    put_u32(buf, 16, SECTOR)
    put_u32(buf, 20, 0x00000007)  # RDBFF_LAST | RDBFF_LASTLUN | RDBFF_LASTTID
    put_u32(buf, 24, NULL_BLOCK)  # BadBlockList
    put_u32(buf, 28, 1)  # PartitionList
    put_u32(buf, 32, FSHD_BLOCK)  # FileSysHeaderList
    put_u32(buf, 36, NULL_BLOCK)  # DriveInit
    for off in range(40, 64, 4):
        put_u32(buf, off, NULL_BLOCK)

    put_u32(buf, 64, TOTAL_SECTORS)  # Cylinders; 1 block/cyl geometry
    put_u32(buf, 68, 1)  # Sectors
    put_u32(buf, 72, 1)  # Heads
    put_u32(buf, 76, 0)  # Interleave
    put_u32(buf, 80, TOTAL_SECTORS - 1)

    put_u32(buf, 128, 0)  # RDBBlocksLo
    put_u32(buf, 132, 2047)  # RDBBlocksHi
    put_u32(buf, 136, 2048)  # LoCylinder for partitionable area
    put_u32(buf, 140, TOTAL_SECTORS - 1)
    put_u32(buf, 144, 1)  # CylBlocks
    put_u32(buf, 148, 0)  # AutoParkSeconds
    put_u32(buf, 152, high_rdsk_block)  # HighRDSKBlock
    put_u32(buf, 156, 0)

    buf[160:168] = b"FATSO   "
    buf[168:184] = b"HYBRID-MBR-RDB  "[:16]
    buf[184:188] = b"0001"
    buf[188:196] = b"FATSO   "
    buf[196:212] = b"TOOLS           "[:16]
    buf[212:216] = b"0001"

    set_checksum(buf, summed_longs)
    assert verify_checksum(buf, summed_longs)
    return bytes(buf)


def default_filesystem_path(root: Path) -> Path:
    return root / "build" / "fatso"


def make_fshd(first_lseg: int, dos_type: int = DOS_TYPE) -> bytes:
    buf = bytearray(SECTOR)
    summed_longs = SECTOR // 4
    put_u32(buf, 0, ID_FSHD)
    put_u32(buf, 4, summed_longs)
    put_u32(buf, 12, 7)  # HostID
    put_u32(buf, 16, NULL_BLOCK)  # fhb_Next
    put_u32(buf, 20, 0)  # fhb_Flags
    put_u32(buf, 32, dos_type)  # fhb_DosType
    put_u32(buf, 36, 0x00010000)  # fhb_Version 1.0
    put_u32(
        buf, 40, 0x000001B0
    )  # StackSize + Priority + SegList + GlobalVec, matching the PFS3 FTSO test header
    put_u32(buf, 44, 0)  # fhb_Type
    put_u32(buf, 48, 0)  # fhb_Task
    put_u32(buf, 52, 0)  # fhb_Lock
    put_u32(buf, 56, 0)  # fhb_Handler
    put_u32(buf, 60, 16384)  # fhb_StackSize
    put_u32(buf, 64, 10)  # fhb_Priority
    put_u32(buf, 68, 0)  # fhb_Startup
    put_u32(buf, 72, first_lseg)  # fhb_SegListBlocks
    put_u32(buf, 76, 0xFFFFFFFF)  # fhb_GlobalVec
    # Leave fhb_FileSysName empty for embedded RDB payloads.  Known-working
    # PFS3AIO RDB headers do this; a non-empty name may make some importers try
    # to treat the header as path-backed rather than purely LSEG-backed.
    set_checksum(buf, summed_longs)
    assert verify_checksum(buf, summed_longs)
    return bytes(buf)


def make_lseg_blocks(payload: bytes) -> dict[int, bytes]:
    blocks: dict[int, bytes] = {}
    padded = payload + bytes((-len(payload)) % 4)
    count = (len(padded) + LSEG_PAYLOAD - 1) // LSEG_PAYLOAD
    full_len = count * LSEG_PAYLOAD
    padded = padded.ljust(full_len, b"\0")
    for i in range(count):
        block_no = LSEG_START + i
        next_block = LSEG_START + i + 1 if i + 1 < count else NULL_BLOCK
        chunk = padded[i * LSEG_PAYLOAD : (i + 1) * LSEG_PAYLOAD]
        buf = bytearray(SECTOR)
        put_u32(buf, 0, ID_LSEG)
        put_u32(buf, 4, SECTOR // 4)
        put_u32(buf, 12, 7)  # HostID
        put_u32(buf, 16, next_block)
        buf[20 : 20 + len(chunk)] = chunk
        set_checksum(buf, SECTOR // 4)
        assert verify_checksum(buf, SECTOR // 4)
        blocks[block_no] = bytes(buf)
    return blocks


def set_fat_root_label(data: bytearray, start_sector: int, label: str) -> None:
    vbr = start_sector * SECTOR
    bytes_per_sector = struct.unpack_from("<H", data, vbr + 11)[0]
    sectors_per_cluster = data[vbr + 13]
    reserved_sectors = struct.unpack_from("<H", data, vbr + 14)[0]
    fat_count = data[vbr + 16]
    root_entries = struct.unpack_from("<H", data, vbr + 17)[0]
    fat_sectors = struct.unpack_from("<H", data, vbr + 22)[0]

    if bytes_per_sector != SECTOR:
        raise ValueError("planner label test currently requires 512-byte sectors")
    if root_entries != 0:
        root_sector = start_sector + reserved_sectors + fat_count * fat_sectors
        entry_count = root_entries
    else:
        fat_sectors = struct.unpack_from("<I", data, vbr + 36)[0]
        root_cluster = struct.unpack_from("<I", data, vbr + 44)[0]
        root_sector = (
            start_sector
            + reserved_sectors
            + fat_count * fat_sectors
            + (root_cluster - 2) * sectors_per_cluster
        )
        entry_count = sectors_per_cluster * SECTOR // 32

    raw = label.encode("ascii").ljust(11, b" ")
    free_entry = None
    for index in range(entry_count):
        entry = root_sector * SECTOR + index * 32
        first = data[entry]
        if first in (0, 0xE5) and free_entry is None:
            free_entry = entry
        if first != 0xE5 and (data[entry + 11] & 0x08) != 0:
            if label:
                data[entry : entry + 11] = raw
            else:
                data[entry] = 0xE5
            return

    if not label:
        return
    if free_entry is None:
        raise ValueError(f"root directory is full at sector {start_sector}")
    data[free_entry : free_entry + 32] = bytes(32)
    data[free_entry : free_entry + 11] = raw
    data[free_entry + 11] = 0x08  # AM_VOL




def set_fat_volume_label(
    data: bytearray, start_sector: int, label_offset: int, label: str
) -> None:
    raw = label.encode("ascii")
    if len(raw) > 11:
        raise ValueError(f"{label!r} is too long for a FAT volume label")
    offset = start_sector * SECTOR + label_offset
    data[offset : offset + 11] = raw.ljust(11, b" ")
    set_fat_root_label(data, start_sector, label)


def make_part(part: RdbPartition, dos_type: int = DOS_TYPE) -> bytes:
    buf = bytearray(SECTOR)
    summed_longs = 128
    put_u32(buf, 0, ID_PART)
    put_u32(buf, 4, summed_longs)
    put_u32(buf, 12, 7)  # HostID
    put_u32(buf, 16, part.next_block)
    # These are data partitions. Automount them through the RDB, but do not
    # advertise them as boot candidates to classic Workbench.
    put_u32(buf, 20, 0)  # pb_Flags
    put_u32(buf, 32, 0)  # pb_DevFlags
    buf[36:68] = bstr(part.name, 32)
    buf[128:208] = make_env(part.low_cyl, part.high_cyl, part.bootpri, dos_type)
    set_checksum(buf, summed_longs)
    assert verify_checksum(buf, summed_longs)
    return bytes(buf)


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument(
        "--root", type=Path, default=Path(__file__).resolve().parents[1]
    )
    parser.add_argument("--input", type=Path, default=None)
    parser.add_argument("--output", type=Path, default=None)
    parser.add_argument(
        "--filesystem",
        type=Path,
        default=None,
        help="handler binary to embed in RDB LSEG blocks",
    )
    parser.add_argument(
        "--dos-type",
        type=lambda value: int(value, 0),
        default=DOS_TYPE,
        help="filesystem DosType for both FSHD and partitions (default: FTSO)",
    )
    parser.add_argument(
        "--pure-rdb",
        action="store_true",
        help="write a plain RDB block 0 instead of preserving the sector-0 MBR",
    )
    parser.add_argument(
        "--planner-label-test",
        action="store_true",
        help=(
            "make FAT12 and FAT16 labels duplicate and blank the FAT32 label "
            "for clean Workbench planner testing"
        ),
    )
    args = parser.parse_args()

    root = args.root
    src = args.input or root / "misc" / "mbr_mixed.hdf"
    dst = args.output or root / "misc" / "hybrid_mbr_rdb.hdf"
    fs_path = args.filesystem or default_filesystem_path(root)

    data = bytearray(src.read_bytes())
    expected_size = TOTAL_SECTORS * SECTOR
    if len(data) != expected_size:
        raise ValueError(f"{src} is {len(data)} bytes; expected {expected_size}")
    if data[510:512] != b"\x55\xaa":
        raise ValueError(f"{src} does not look like it has an MBR signature")

    partition_specs = (
        PLANNER_TEST_PARTITION_SPECS if args.planner_label_test else PARTITION_SPECS
    )
    if args.planner_label_test:
        # FAT12/16 store the volume label at BPB+43; FAT32 uses BPB+71.
        # This intentionally gives the first two partitions the same label
        # (with different case) and leaves the FAT32 label empty.
        set_fat_volume_label(data, partition_specs[0].low_cyl, 43, "duplabel")
        set_fat_volume_label(data, partition_specs[1].low_cyl, 43, "DUPLABEL")
        set_fat_volume_label(data, partition_specs[2].low_cyl, 71, "")

    fs_payload = fs_path.read_bytes()
    lseg_blocks = make_lseg_blocks(fs_payload)
    lseg_end = LSEG_START + len(lseg_blocks) - 1
    remaining_part_start = lseg_end + 1
    partition_blocks = [1] + list(
        range(remaining_part_start, remaining_part_start + len(partition_specs) - 1)
    )
    if partition_blocks[-1] >= 2048:
        raise ValueError("RDB metadata would overlap first partition")
    partitions = []
    for index, spec in enumerate(partition_specs):
        block = partition_blocks[index]
        next_block = (
            partition_blocks[index + 1]
            if index + 1 < len(partition_blocks)
            else NULL_BLOCK
        )
        partitions.append(
            RdbPartition(
                spec.name, block, next_block, spec.low_cyl, spec.high_cyl, spec.bootpri
            )
        )

    rdb_base = None if args.pure_rdb else data[:SECTOR]
    blocks = {0: make_rdb(rdb_base, partition_blocks[-1])}
    for part in partitions:
        blocks[part.block] = make_part(part, args.dos_type)
    blocks[FSHD_BLOCK] = make_fshd(LSEG_START, args.dos_type)
    blocks.update(lseg_blocks)

    for block, sector in blocks.items():
        off = block * SECTOR
        data[off : off + SECTOR] = sector

    dst.write_bytes(data)
    print(f"wrote {dst} from {src}")
    print("wrote RDB blocks:")
    print("  block 0: RDSK" + ("" if args.pure_rdb else " + MBR"))
    for part in partitions:
        print(
            f"  block {part.block}: PART {part.name} "
            f"LowCyl={part.low_cyl} HighCyl={part.high_cyl} "
            f"BootPri={part.bootpri} next={part.next_block}"
        )
    print(
        f"  block {FSHD_BLOCK}: FSHD DosType=0x{args.dos_type:08x} first_lseg={LSEG_START}"
    )
    print(
        f"  blocks {LSEG_START}..{LSEG_START + len(lseg_blocks) - 1}: LSEG chain from {fs_path} ({len(fs_payload)} bytes)"
    )
    if args.pure_rdb:
        print(
            "FAT/exFAT payload partitions were left unchanged; sector-0 MBR was replaced by plain RDSK."
        )
    else:
        print(
            "MBR partition table/signature and FAT/exFAT payload partitions were left unchanged."
        )
    if args.planner_label_test:
        print(
            "planner-label-test: FAT12=duplabel, FAT16=DUPLABEL, FAT32=(empty)"
        )


if __name__ == "__main__":
    main()
