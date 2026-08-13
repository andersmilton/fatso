#!/usr/bin/env python3
# fatso - AmigaOS FAT/exFAT filehandler.
# Copyright (c) 2026 Anders Milton/UHC.
# SPDX-License-Identifier: MIT

"""Regenerate deterministic FAT/exFAT development images without privileges.

The four raw filesystems are created through a host build of Fatso's patched
FatFs core. The existing Python tools then compose the mixed MBR and hybrid
MBR/RDB images. Outputs are staged and validated before replacing output-dir.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import shutil
import struct
import subprocess
import sys
import tempfile
from dataclasses import dataclass
from pathlib import Path

SECTOR = 512
MIXED_SECTORS = 311296
NULL_BLOCK = 0xFFFFFFFF
ID_RDSK = 0x5244534B
ID_PART = 0x50415254
ID_FSHD = 0x46534844
ID_LSEG = 0x4C534547


@dataclass(frozen=True)
class ImageSpec:
    filename: str
    sectors: int
    mode: str
    label: str


BASE_IMAGES = (
    ImageSpec("fat12_1440K.hdf", 2880, "fat12", "FAT12TEST"),
    ImageSpec("fat16_16M.hdf", 32768, "fat16", "FAT16TEST"),
    ImageSpec("fat32_64M.hdf", 131072, "fat32", "FAT32TEST"),
    ImageSpec("exfat64M.hdf", 131072, "exfat", "EXFAT95"),
)

PAYLOADS = (
    ("fat12_1440K.hdf", 2048, 2880),
    ("fat16_16M.hdf", 8192, 32768),
    ("fat32_64M.hdf", 45057, 131072),
    ("exfat64M.hdf", 178177, 131072),
)


def sha256(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as source:
        for chunk in iter(lambda: source.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def run(*args: object) -> None:
    command = [str(arg) for arg in args]
    print("+", " ".join(command), flush=True)
    subprocess.run(command, check=True)


def be32(data: bytes, offset: int) -> int:
    return struct.unpack_from(">I", data, offset)[0]


def checksum_valid(block: bytes) -> bool:
    if len(block) != SECTOR:
        return False
    summed_longs = be32(block, 4)
    if summed_longs == 0 or summed_longs > SECTOR // 4:
        return False
    return (
        sum(be32(block, index * 4) for index in range(summed_longs))
        & 0xFFFFFFFF
    ) == 0


def validate_base(path: Path, spec: ImageSpec) -> None:
    expected_size = spec.sectors * SECTOR
    if path.stat().st_size != expected_size:
        raise ValueError(f"{path} has the wrong size")
    with path.open("rb") as source:
        boot = source.read(SECTOR)
    if len(boot) != SECTOR or boot[510:512] != b"\x55\xaa":
        raise ValueError(f"{path} has no FAT/exFAT boot signature")
    if spec.mode == "exfat":
        if boot[3:11] != b"EXFAT   ":
            raise ValueError(f"{path} is not exFAT")
        volume_sectors = struct.unpack_from("<Q", boot, 72)[0]
        if volume_sectors != spec.sectors:
            raise ValueError(f"{path} exFAT length is {volume_sectors}")
    else:
        bytes_per_sector = struct.unpack_from("<H", boot, 11)[0]
        if bytes_per_sector != SECTOR:
            raise ValueError(f"{path} uses {bytes_per_sector}-byte sectors")


def validate_payloads(image: Path, directory: Path) -> None:
    if image.stat().st_size != MIXED_SECTORS * SECTOR:
        raise ValueError(f"{image} has the wrong size")
    with image.open("rb") as combined:
        mbr = combined.read(SECTOR)
        if mbr[510:512] != b"\x55\xaa":
            raise ValueError(f"{image} has no MBR signature")
        for filename, start, sectors in PAYLOADS:
            expected_path = directory / filename
            expected_hash = sha256(expected_path)
            combined.seek(start * SECTOR)
            digest = hashlib.sha256()
            remaining = sectors * SECTOR
            while remaining:
                chunk = combined.read(min(1024 * 1024, remaining))
                if not chunk:
                    raise ValueError(f"{image} ends inside {filename}")
                digest.update(chunk)
                remaining -= len(chunk)
            if digest.hexdigest() != expected_hash:
                raise ValueError(f"{image} does not preserve {filename}")


def validate_hybrid(hybrid: Path, mixed: Path, filesystem: Path) -> None:
    validate_payloads(hybrid, mixed.parent)
    with mixed.open("rb") as source, hybrid.open("rb") as generated:
        mixed_mbr = source.read(SECTOR)
        rdb = generated.read(SECTOR)
        if rdb[446:512] != mixed_mbr[446:512]:
            raise ValueError("hybrid image changed the MBR table/signature")
        if be32(rdb, 0) != ID_RDSK or not checksum_valid(rdb):
            raise ValueError("invalid hybrid RDSK block")

        generated.seek(2 * SECTOR)
        fshd = generated.read(SECTOR)
        if be32(fshd, 0) != ID_FSHD or not checksum_valid(fshd):
            raise ValueError("invalid hybrid FSHD block")
        block = be32(fshd, 72)
        payload = bytearray()
        seen: set[int] = set()
        while block != NULL_BLOCK:
            if block in seen or block >= 2048:
                raise ValueError("invalid hybrid LSEG chain")
            seen.add(block)
            generated.seek(block * SECTOR)
            lseg = generated.read(SECTOR)
            if be32(lseg, 0) != ID_LSEG or not checksum_valid(lseg):
                raise ValueError(f"invalid LSEG block {block}")
            payload.extend(lseg[20:])
            block = be32(lseg, 16)

        expected = filesystem.read_bytes()
        if payload[: len(expected)] != expected or any(payload[len(expected) :]):
            raise ValueError("hybrid LSEG payload does not match the handler")

        part = be32(rdb, 28)
        part_count = 0
        seen.clear()
        while part != NULL_BLOCK:
            if part in seen or part >= 2048:
                raise ValueError("invalid hybrid PART chain")
            seen.add(part)
            generated.seek(part * SECTOR)
            part_block = generated.read(SECTOR)
            if be32(part_block, 0) != ID_PART or not checksum_valid(part_block):
                raise ValueError(f"invalid PART block {part}")
            part_count += 1
            part = be32(part_block, 16)
        if part_count != len(PAYLOADS):
            raise ValueError(f"hybrid has {part_count} PART blocks")


def write_manifest(directory: Path, filesystem: Path) -> None:
    images = sorted(directory.glob("*.hdf"))
    manifest = {
        "format": 1,
        "sector_size": SECTOR,
        "filesystem": {
            "bytes": filesystem.stat().st_size,
            "sha256": sha256(filesystem),
        },
        "images": {
            path.name: {
                "bytes": path.stat().st_size,
                "sectors": path.stat().st_size // SECTOR,
                "sha256": sha256(path),
            }
            for path in images
        },
    }
    (directory / "manifest.json").write_text(
        json.dumps(manifest, indent=2, sort_keys=True) + "\n"
    )


def regenerate(root: Path, output_dir: Path, formatter: Path, filesystem: Path) -> None:
    if not formatter.is_file():
        raise FileNotFoundError(f"host formatter not found: {formatter}")
    if not filesystem.is_file():
        raise FileNotFoundError(f"handler not found: {filesystem}")

    output_dir.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(
        prefix=f".{output_dir.name}-", dir=output_dir.parent
    ) as temporary:
        stage = Path(temporary)
        for spec in BASE_IMAGES:
            path = stage / spec.filename
            run(formatter, path, spec.sectors, spec.mode, spec.label)
            validate_base(path, spec)

        mixed = stage / "mbr_mixed.hdf"
        run(
            sys.executable,
            root / "tools" / "make_mbr_mixed.py",
            "--root",
            root,
            "--input-dir",
            stage,
            "--output",
            mixed,
            "--no-dosdrivers",
        )
        validate_payloads(mixed, stage)

        hybrid = stage / "hybrid_mbr_rdb.hdf"
        run(
            sys.executable,
            root / "tools" / "make_hybrid_mbr_rdb.py",
            "--root",
            root,
            "--input",
            mixed,
            "--output",
            hybrid,
            "--filesystem",
            filesystem,
        )
        validate_hybrid(hybrid, mixed, filesystem)
        write_manifest(stage, filesystem)

        if output_dir.exists():
            shutil.rmtree(output_dir)
        shutil.copytree(stage, output_dir)

    print(f"regenerated and verified {output_dir}")


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument(
        "--root", type=Path, default=Path(__file__).resolve().parents[1]
    )
    parser.add_argument("--output-dir", type=Path, default=None)
    parser.add_argument("--formatter", type=Path, default=None)
    parser.add_argument("--filesystem", type=Path, default=None)
    args = parser.parse_args()

    root = args.root.resolve()
    output_dir = args.output_dir or root / "build" / "test-images"
    formatter = args.formatter or root / "build" / "fatso-host-format"
    filesystem = args.filesystem or root / "build" / "fatso"
    regenerate(root, output_dir.resolve(), formatter.resolve(), filesystem.resolve())


if __name__ == "__main__":
    main()
