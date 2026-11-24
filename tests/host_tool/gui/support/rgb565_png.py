#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Convert a packed little-endian RGB565 frame to an 8-bit RGB PNG."""

from __future__ import annotations

import argparse
import struct
import zlib
from functools import cache
from pathlib import Path


def expand(value: int, bits: int) -> int:
    """Widen a channel to eight bits by replicating its high bits."""
    return (value << (8 - bits)) | (value >> (2 * bits - 8))


def png_chunk(kind: bytes, payload: bytes) -> bytes:
    checksum = zlib.crc32(kind + payload) & 0xFFFFFFFF
    return struct.pack(">I", len(payload)) + kind + payload + struct.pack(">I", checksum)


@cache
def rgb_bytes(pixel: int) -> bytes:
    """Reuse RGB triples across the flat colours of a screen capture."""
    return bytes(
        (
            expand(pixel >> 11, 5),
            expand((pixel >> 5) & 0x3F, 6),
            expand(pixel & 0x1F, 5),
        )
    )


def convert(width: int, height: int, source: Path, destination: Path) -> None:
    frame = source.read_bytes()
    if len(frame) != width * height * 2:
        raise SystemExit(f"{source}: expected {width * height * 2} bytes, found {len(frame)}")
    rows = bytearray()
    stride = width * 2
    pixels = memoryview(frame)
    for start in range(0, len(frame), stride):
        rows.append(0)
        for (pixel,) in struct.iter_unpack("<H", pixels[start : start + stride]):
            rows += rgb_bytes(pixel)
    header = struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)
    destination.write_bytes(
        b"\x89PNG\r\n\x1a\n"
        + png_chunk(b"IHDR", header)
        + png_chunk(b"IDAT", zlib.compress(bytes(rows), 9))
        + png_chunk(b"IEND", b"")
    )


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("width", type=int)
    parser.add_argument("height", type=int)
    parser.add_argument("source", type=Path)
    parser.add_argument("destination", type=Path)
    parser.add_argument(
        "--suffix", help="convert a directory of frames, adding this output suffix"
    )
    arguments = parser.parse_args()
    if arguments.suffix is None:
        convert(arguments.width, arguments.height, arguments.source, arguments.destination)
        return
    frames = sorted(arguments.source.glob("*.rgb565"))
    if not frames:
        parser.error(f"{arguments.source}: no RGB565 frames")
    for frame in frames:
        output = arguments.destination / f"{frame.stem}{arguments.suffix}.png"
        convert(arguments.width, arguments.height, frame, output)


if __name__ == "__main__":
    main()
