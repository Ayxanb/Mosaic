#!/usr/bin/env python3
"""Compare two PNG images within a tolerance.

A pixel differs when any channel is off by more than --channel-tolerance; the images match when at
most --max-different-percent of the pixels differ. Reads 8-bit, non-interlaced RGB and RGBA PNG.
"""

import argparse
import struct
import sys
import zlib
from pathlib import Path
from typing import NamedTuple

sys.dont_write_bytecode = True

DEFAULT_CHANNEL_TOLERANCE = 8
DEFAULT_MAX_DIFFERENT_PERCENT = 0.5


class Image(NamedTuple):
    width: int
    height: int
    channels: int
    pixels: bytes


def _paeth(left: int, up: int, corner: int) -> int:
    estimate = left + up - corner
    return min((left, up, corner), key=lambda value: abs(estimate - value))


def read_png(path: Path) -> Image:
    data = path.read_bytes()
    if data[:8] != b"\x89PNG\r\n\x1a\n":
        raise ValueError(f"{path}: not a PNG file")
    offset, header, payload = 8, None, bytearray()
    while offset + 8 <= len(data):
        length, kind = struct.unpack_from(">I4s", data, offset)
        chunk = data[offset + 8 : offset + 8 + length]
        offset += 12 + length
        if kind == b"IHDR":
            header = struct.unpack(">IIBBBBB", chunk)
        elif kind == b"IDAT":
            payload += chunk
    if header is None:
        raise ValueError(f"{path}: no IHDR chunk")
    width, height, depth, color, _, _, interlace = header
    if depth != 8 or color not in (2, 6) or interlace:
        raise ValueError(f"{path}: only 8-bit non-interlaced RGB and RGBA are supported")
    channels = 3 if color == 2 else 4
    stride = width * channels
    raw = zlib.decompress(bytes(payload))
    if len(raw) != (stride + 1) * height:
        raise ValueError(f"{path}: truncated image data")
    pixels = bytearray()
    above = bytes(stride)
    for y in range(height):
        start = y * (stride + 1)
        method = raw[start]
        row = bytearray(raw[start + 1 : start + 1 + stride])
        if method > 4:
            raise ValueError(f"{path}: unknown row filter {method}")
        for i in range(stride):
            left = row[i - channels] if i >= channels else 0
            corner = above[i - channels] if i >= channels else 0
            if method == 1:
                row[i] = (row[i] + left) & 255
            elif method == 2:
                row[i] = (row[i] + above[i]) & 255
            elif method == 3:
                row[i] = (row[i] + (left + above[i]) // 2) & 255
            elif method == 4:
                row[i] = (row[i] + _paeth(left, above[i], corner)) & 255
        above = bytes(row)
        pixels += row
    return Image(width, height, channels, bytes(pixels))


def compare(
    reference: Path,
    actual: Path,
    channel_tolerance: int = DEFAULT_CHANNEL_TOLERANCE,
    max_different_percent: float = DEFAULT_MAX_DIFFERENT_PERCENT,
) -> str | None:
    """None when the images match, otherwise a sentence saying how they differ."""
    for path in (reference, actual):
        if not path.is_file():
            return f"missing image: {path}"
    try:
        a, b = read_png(reference), read_png(actual)
    except (ValueError, zlib.error) as error:
        return str(error)
    if a[:3] != b[:3]:
        return (
            f"{actual}: {b.width}x{b.height} with {b.channels} channels, but the reference is "
            f"{a.width}x{a.height} with {a.channels}"
        )
    different, worst, first = 0, 0, None
    for index in range(a.width * a.height):
        start = index * a.channels
        delta = max(
            abs(x - y)
            for x, y in zip(a.pixels[start : start + a.channels], b.pixels[start : start + a.channels])
        )
        worst = max(worst, delta)
        if delta > channel_tolerance:
            different += 1
            if first is None:
                first = (index % a.width, index // a.width)
    percent = 100.0 * different / (a.width * a.height)
    if percent <= max_different_percent:
        return None
    return (
        f"{actual}: {different} pixels ({percent:.2f}%) differ from {reference} by more than "
        f"{channel_tolerance}; at most {max_different_percent}% may. Largest channel difference "
        f"{worst}, first differing pixel at x={first[0]} y={first[1]}."
    )


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("reference", type=Path)
    parser.add_argument("actual", type=Path)
    parser.add_argument("--channel-tolerance", type=int, default=DEFAULT_CHANNEL_TOLERANCE)
    parser.add_argument(
        "--max-different-percent", type=float, default=DEFAULT_MAX_DIFFERENT_PERCENT
    )
    args = parser.parse_args()
    failure = compare(
        args.reference, args.actual, args.channel_tolerance, args.max_different_percent
    )
    print(f"FAIL: {failure}" if failure else "PASS", file=sys.stderr if failure else sys.stdout)
    return 1 if failure else 0


if __name__ == "__main__":
    sys.exit(main())
