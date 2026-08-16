#!/usr/bin/env python3
"""Generate Fatso's classic two-plane Amiga Workbench tool icons."""

from __future__ import annotations

import argparse
import struct
import zlib
from pathlib import Path


WIDTH = 64
HEIGHT = 32
DEPTH = 2
WORDS_PER_ROW = (WIDTH + 15) // 16
NO_ICON_POSITION = -2147483648

# Workbench's familiar four-colour palette: background, black, blue, white.
PALETTE = (
    (149, 149, 149),
    (0, 0, 0),
    (74, 105, 189),
    (255, 255, 255),
)


Canvas = list[list[int]]


def blank() -> Canvas:
    return [[0 for _ in range(WIDTH)] for _ in range(HEIGHT)]


def pixel(canvas: Canvas, x: int, y: int, colour: int) -> None:
    if 0 <= x < WIDTH and 0 <= y < HEIGHT:
        canvas[y][x] = colour


def hline(canvas: Canvas, x0: int, x1: int, y: int, colour: int) -> None:
    for x in range(min(x0, x1), max(x0, x1) + 1):
        pixel(canvas, x, y, colour)


def vline(canvas: Canvas, x: int, y0: int, y1: int, colour: int) -> None:
    for y in range(min(y0, y1), max(y0, y1) + 1):
        pixel(canvas, x, y, colour)


def fill_rect(
    canvas: Canvas, x0: int, y0: int, x1: int, y1: int, colour: int
) -> None:
    for y in range(y0, y1 + 1):
        hline(canvas, x0, x1, y, colour)


def line(
    canvas: Canvas, x0: int, y0: int, x1: int, y1: int, colour: int
) -> None:
    dx = abs(x1 - x0)
    sx = 1 if x0 < x1 else -1
    dy = -abs(y1 - y0)
    sy = 1 if y0 < y1 else -1
    error = dx + dy
    while True:
        pixel(canvas, x0, y0, colour)
        if x0 == x1 and y0 == y1:
            return
        twice = 2 * error
        if twice >= dy:
            error += dy
            x0 += sx
        if twice <= dx:
            error += dx
            y0 += sy


def fill_circle(canvas: Canvas, cx: int, cy: int, radius: int, colour: int) -> None:
    radius_squared = radius * radius
    for y in range(cy - radius, cy + radius + 1):
        for x in range(cx - radius, cx + radius + 1):
            if (x - cx) ** 2 + (y - cy) ** 2 <= radius_squared:
                pixel(canvas, x, y, colour)


def fill_ellipse(
    canvas: Canvas, cx: int, cy: int, radius_x: int, radius_y: int, colour: int
) -> None:
    """Draw a filled ellipse, compensating for Workbench's tall pixels."""
    limit = radius_x * radius_x * radius_y * radius_y
    for y in range(cy - radius_y, cy + radius_y + 1):
        for x in range(cx - radius_x, cx + radius_x + 1):
            distance = (
                (x - cx) ** 2 * radius_y * radius_y
                + (y - cy) ** 2 * radius_x * radius_x
            )
            if distance <= limit:
                pixel(canvas, x, y, colour)


def drive_chassis(canvas: Canvas, x0: int, x1: int) -> None:
    """Draw a small bevelled drive body between x0 and x1."""
    fill_rect(canvas, x0 + 2, 6, x1 - 2, 17, 2)
    fill_rect(canvas, x0 + 1, 7, x1 - 1, 16, 2)
    hline(canvas, x0 + 3, x1 - 3, 5, 1)
    hline(canvas, x0 + 2, x1 - 2, 6, 3)
    hline(canvas, x0 + 3, x1 - 3, 17, 1)
    hline(canvas, x0 + 4, x1 - 4, 18, 1)
    vline(canvas, x0 + 1, 7, 16, 3)
    vline(canvas, x0, 8, 15, 1)
    vline(canvas, x1 - 1, 7, 16, 1)
    vline(canvas, x1, 8, 15, 1)
    pixel(canvas, x0 + 2, 7, 3)
    pixel(canvas, x1 - 2, 7, 1)
    pixel(canvas, x0 + 2, 16, 1)
    pixel(canvas, x1 - 2, 16, 1)


def driver_art() -> Canvas:
    """A deliberately simple FAT-labelled floppy/volume."""
    art = blank()

    # Strong, nearly square floppy silhouette after vertical stretching.
    fill_rect(art, 6, 4, 38, 19, 1)
    fill_rect(art, 7, 5, 37, 18, 2)
    pixel(art, 6, 4, 0)
    pixel(art, 38, 4, 0)
    pixel(art, 6, 19, 0)
    pixel(art, 38, 19, 0)
    hline(art, 8, 36, 5, 3)
    vline(art, 7, 6, 17, 3)
    hline(art, 8, 36, 18, 1)

    # Familiar shutter/window at the top.
    fill_rect(art, 12, 5, 33, 11, 1)
    fill_rect(art, 13, 6, 32, 10, 3)
    fill_rect(art, 27, 6, 31, 10, 2)

    # One oversized "F" survives where a three-letter label becomes noise.
    fill_rect(art, 11, 12, 34, 18, 1)
    fill_rect(art, 16, 13, 18, 17, 3)
    hline(art, 16, 28, 13, 3)
    hline(art, 16, 25, 15, 3)
    return art


def diagnostics_art() -> Canvas:
    """One large magnifier containing a stepped diagnostic trace."""
    art = blank()

    # Handle first, so the clean lens rim remains visually dominant.
    for offset in range(-2, 3):
        line(art, 27 + offset, 13, 41 + offset, 21, 1)
    for offset in range(-1, 2):
        line(art, 27 + offset, 13, 41 + offset, 21, 2)
    line(art, 26, 12, 40, 20, 3)

    # Broad concentric rim; each ellipse displays as approximately circular.
    fill_ellipse(art, 18, 10, 14, 7, 1)
    fill_ellipse(art, 18, 10, 12, 6, 2)
    fill_ellipse(art, 18, 10, 9, 4, 3)
    pixel(art, 10, 7, 3)
    pixel(art, 11, 6, 3)

    return art


def toolbox_art() -> Canvas:
    """Three vertical disk partitions with an explicit resize arrow."""
    art = blank()

    # A single disk map split unmistakably into three vertical partitions.
    fill_rect(art, 3, 9, 44, 19, 1)
    fill_rect(art, 4, 10, 43, 18, 3)
    fill_rect(art, 5, 11, 15, 17, 2)
    fill_rect(art, 17, 11, 29, 17, 3)
    fill_rect(art, 31, 11, 42, 17, 2)
    vline(art, 16, 10, 18, 1)
    vline(art, 30, 10, 18, 1)
    hline(art, 5, 42, 10, 3)
    hline(art, 4, 43, 18, 1)

    # Double-headed arrow calls out movable partition boundaries.
    hline(art, 14, 33, 3, 1)
    hline(art, 13, 34, 4, 1)
    hline(art, 12, 35, 5, 1)
    hline(art, 13, 34, 6, 1)
    hline(art, 14, 33, 7, 1)
    fill_rect(art, 15, 4, 32, 6, 2)
    hline(art, 14, 33, 5, 2)
    return art


def planar_data(canvas: Canvas) -> bytes:
    output = bytearray()
    for plane in range(DEPTH):
        for row in canvas:
            for word_index in range(WORDS_PER_ROW):
                word = 0
                for bit in range(16):
                    x = word_index * 16 + bit
                    if x < WIDTH and (row[x] >> plane) & 1:
                        word |= 1 << (15 - bit)
                output += struct.pack(">H", word)
    return bytes(output)


def selected_art(normal: Canvas) -> Canvas:
    # Workbench-style selected state, preserving colour 0 as the backdrop.
    mapping = (0, 3, 1, 2)
    return [[mapping[value] for value in row] for row in normal]


def harddrive_platter_art() -> Canvas:
    """A compact classic-Workbench hard-drive glyph."""
    art = blank()

    # Thin clipped backing plate, closer to an old Workbench glyph than a
    # literal chassis rendering.
    fill_rect(art, 4, 3, 60, 28, 1)
    fill_rect(art, 5, 4, 59, 27, 0)
    for x, y in (
        (4, 3), (5, 3), (4, 4),
        (59, 3), (60, 3), (60, 4),
        (4, 27), (4, 28), (5, 28),
        (59, 28), (60, 27), (60, 28),
    ):
        pixel(art, x, y, 0)
    for x, y in ((5, 4), (59, 4), (5, 27), (59, 27)):
        pixel(art, x, y, 1)
    hline(art, 7, 57, 4, 3)
    vline(art, 5, 6, 25, 3)
    hline(art, 7, 57, 27, 1)
    vline(art, 59, 6, 25, 1)

    # Large platter on the left. Its 1:2 raw ellipse displays approximately
    # round at the default Amiga pixel aspect ratio.
    fill_ellipse(art, 25, 15, 19, 9, 1)
    hline(art, 19, 31, 6, 1)
    hline(art, 19, 31, 24, 1)
    fill_ellipse(art, 25, 15, 17, 8, 3)
    hline(art, 20, 30, 7, 3)
    hline(art, 20, 30, 23, 3)

    # Two broad, simple reflected sectors in the style of the references.
    blue_spans = (
        (6, 20, 28),
        (7, 15, 29),
        (8, 12, 29),
        (9, 10, 28),
        (10, 8, 28),
        (11, 7, 27),
        (12, 7, 26),
        (13, 8, 25),
        (16, 27, 42),
        (17, 27, 43),
        (18, 28, 43),
        (19, 29, 42),
        (20, 31, 40),
        (21, 34, 38),
    )
    for y, x0, x1 in blue_spans:
        for x in range(x0, x1 + 1):
            if art[y][x] == 3:
                pixel(art, x, y, 2)

    # A single gray sector adds the second reflective tone without detail.
    gray_spans = (
        (8, 30, 33),
        (9, 29, 36),
        (10, 29, 38),
        (11, 28, 40),
        (12, 27, 41),
        (13, 26, 42),
    )
    for y, x0, x1 in gray_spans:
        for x in range(x0, x1 + 1):
            if art[y][x] == 3:
                pixel(art, x, y, 0)

    # Compact spindle.
    fill_ellipse(art, 25, 15, 5, 3, 1)
    hline(art, 23, 27, 12, 1)
    hline(art, 23, 27, 18, 1)
    fill_ellipse(art, 25, 15, 3, 2, 0)
    return art


def image_header() -> bytes:
    # A non-zero ImageData field tells icon.library to read serialized data.
    return struct.pack(">hhhhhIBBI", 0, 0, WIDTH, HEIGHT, DEPTH, 1, 3, 0, 0)


def disk_object_header() -> bytes:
    # Both render fields are non-zero, so both Image structures are loaded.
    gadget = struct.pack(
        ">IhhhhHHHIIIiIHI",
        0, 0, 0, WIDTH, HEIGHT,
        0x0006,  # GFLG_GADGHIMAGE | GFLG_GADGIMAGE
        0x0001,
        0x0001,
        1,  # GadgetRender
        1,  # SelectRender
        0, 0, 0, 0, 0,
    )
    assert len(gadget) == 44
    tail = struct.pack(
        ">BBIIiiIII",
        3,  # WBTOOL
        0,
        0,  # DefaultTool
        0,  # ToolTypes
        NO_ICON_POSITION,
        NO_ICON_POSITION,
        0,  # DrawerData
        0,  # ToolWindow
        8192,  # StackSize
    )
    return struct.pack(">HH", 0xE310, 1) + gadget + tail


def make_info(normal: Canvas) -> bytes:
    selected = selected_art(normal)
    return (
        disk_object_header()
        + image_header()
        + planar_data(normal)
        + image_header()
        + planar_data(selected)
    )


def png_chunk(kind: bytes, data: bytes) -> bytes:
    return (
        struct.pack(">I", len(data))
        + kind
        + data
        + struct.pack(">I", zlib.crc32(kind + data) & 0xFFFFFFFF)
    )


def write_preview(path: Path, normal: Canvas, scale: int = 8) -> None:
    """Preview both states with default Workbench's 1:2 pixel aspect ratio."""
    selected = selected_art(normal)
    gap = 2
    pixel_width = WIDTH * 2 + gap
    rows: list[bytes] = []
    for y in range(HEIGHT):
        logical_row = normal[y] + [0] * gap + selected[y]
        expanded = b"".join(bytes(PALETTE[value]) * scale for value in logical_row)
        for _ in range(scale * 2):
            rows.append(b"\x00" + expanded)

    width = pixel_width * scale
    height = HEIGHT * scale * 2
    data = b"".join(rows)
    png = (
        b"\x89PNG\r\n\x1a\n"
        + png_chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0))
        + png_chunk(b"IDAT", zlib.compress(data, 9))
        + png_chunk(b"IEND", b"")
    )
    path.write_bytes(png)


ICONS = {
    "harddrive-platter": harddrive_platter_art,
}


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("output_dir", nargs="?", type=Path, default=Path("icons"))
    args = parser.parse_args()
    args.output_dir.mkdir(parents=True, exist_ok=True)

    for name, maker in ICONS.items():
        normal = maker()
        (args.output_dir / f"{name}.info").write_bytes(make_info(normal))
        write_preview(args.output_dir / f"{name}-preview.png", normal)


if __name__ == "__main__":
    main()
