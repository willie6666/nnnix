#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Build a VXT1 atlas with original 8x8 tiles and optional JSON overrides."""

import argparse
import json
from pathlib import Path
import struct


def pack(rows):
    """A row is an 8-character string from white (0) to black (3)."""
    if (not isinstance(rows, (list, tuple)) or len(rows) != 8 or
            any(not isinstance(row, str) or len(row) != 8 or
                any(pixel not in '0123' for pixel in row) for row in rows)):
        raise ValueError('expected eight 8-character rows of ASCII digits 0..3')
    return struct.pack('<8H', *(sum(int(p) << (2 * x) for x, p in enumerate(row))
                               for row in rows))


def tile(pixel):
    return tuple(''.join(str(pixel(x, y)) for x in range(8)) for y in range(8))


def noise(x, y):
    """Small deterministic speckle, independent of Python's RNG."""
    return ((x * 53 + y * 89) ^ (x * y * 13 + 27)) % 23


def starter():
    # Original pixel patterns, designed for contrast rather than copied assets.
    solid = pack(tile(lambda x, y: 1 if noise(x, y) > 18 else 2))
    stone = pack(tile(lambda x, y: 3 if noise(x, y) < 4 else
                     1 if noise(x, y) > 17 else 2))
    dirt = pack(tile(lambda x, y: 3 if (x + 2 * y) % 5 < 2 else
                    1 if noise(x, y) < 6 else 2))
    log = pack(tile(lambda x, y: 3 if (x + (y == 4)) % 4 == 0 else
                   1 if (x - (y == 4)) % 4 == 1 else 2))
    planks = pack(tile(lambda x, y: 2 if y % 4 == 3 or (x + (y // 4) * 4) % 8 == 0
                      else 0 if y % 4 == 0 else 1))
    grass = pack(tile(lambda x, y: int(noise(x, y) > 4)))
    liquid = pack(tile(lambda x, y: int((x - (y % 3 == 1)) % 8 >= 3)))
    sand = pack(tile(lambda x, y: 1 if noise(x, y) < 4 else 0))
    leaves = pack(tile(lambda x, y: 3 if noise(x, y) < 12 else
                      2 if noise(x, y) < 19 else 1))
    brick = pack(tile(lambda x, y: 1 if y % 4 == 3 or (x + (y // 4) * 4) % 8 == 0
                     else 2 if noise(x, y) > 8 else 3))
    tiles = [solid] * 256
    for texture, ids in (
        (bytes(16), (0,)),
        (stone, (1, 4, 7, 14, 15, 16, 21, 48, 56, 73, 97, 129, 139)),
        (dirt, (3, 60, 82, 110)),
        (log, (17, 162)),
        (planks, (5, 47, 53, 54, 58, 125, 126, 134, 135, 136, 146, 163, 164)),
        (grass, (2,)),
        (liquid, (8, 9, 10, 11)),
        (sand, (12, 24, 128, 179, 180)),
        (leaves, (18, 161)),
        (brick, (45, 98, 108, 109, 112, 114)),
    ):
        for block_id in ids:
            tiles[block_id] = texture
    def mineral(x, y, tone):
        n = noise(x, y)
        return tone if n < 8 else 2 if n < 21 else 3

    # Separate texture silhouettes survive downsampling on the 128x64 LCD.
    more = {
        4: tile(lambda x, y: 3 if (x + 2 * (y // 4)) % 4 == 0 or y % 4 == 0 else 1 + (noise(x, y) > 16)),
        7: tile(lambda x, y: 3 if noise(x, y) < 16 else 2),
        13: tile(lambda x, y: 1 + noise(x, y) % 3),
        14: tile(lambda x, y: mineral(x, y, 0)),
        15: tile(lambda x, y: mineral(x, y, 1)),
        16: tile(lambda x, y: mineral(x, y, 3)),
        19: tile(lambda x, y: 2 if (x + 2 * y) % 4 == 0 else int(noise(x, y) > 9)),
        21: tile(lambda x, y: mineral(y, x, 0)),
        22: tile(lambda x, y: 2 if noise(x, y) < 8 else 3),
        24: tile(lambda x, y: 0 if y % 4 else 1),
        35: tile(lambda x, y: 1 if noise(x, y) < 11 else 0),
        41: tile(lambda x, y: 0 if x == 1 or y == 1 else 2 if x == 7 or y == 7 else 1),
        42: tile(lambda x, y: 2 if x in (0, 7) and y in (0, 7) else int(x < y)),
        46: tile(lambda x, y: 0 if 2 <= y <= 4 else 3 if x in (0, 7) else 2),
        47: tile(lambda x, y: 2 if y % 4 == 0 else (x + (x // 3)) % 3),
        48: tile(lambda x, y: 3 if y % 4 == 0 else 1 + (noise(x, y) > 10)),
        49: tile(lambda x, y: 2 if (x - y) % 4 == 0 else 3),
        56: tile(lambda x, y: mineral((x + 1) & 7, (y + 1) & 7, 0)),
        57: tile(lambda x, y: 0 if x in (1, 2) or y in (1, 2) else 1),
        73: tile(lambda x, y: mineral(y, (x + 2) & 7, 3)),
        80: tile(lambda x, y: int(y == 7)),
        82: tile(lambda x, y: 1 if noise(x, y) < 7 else 2),
        86: tile(lambda x, y: 2 if x % 3 == 0 else 1),
        87: tile(lambda x, y: 1 + (noise(x, y) > 4) + (noise(x, y) > 17)),
        89: tile(lambda x, y: 0 if (x + y) % 4 < 2 else int(noise(x, y) < 16)),
        98: tile(lambda x, y: 0 if (x + 4 * (y // 4)) % 8 == 0 or y % 4 == 0 else 2),
        103: tile(lambda x, y: 2 if x % 4 in (0, 3) else int(noise(x, y) < 16)),
        110: tile(lambda x, y: 1 + (noise(x, y) % 5 != 0)),
        112: tile(lambda x, y: 2 if (x + 2 * (y // 2)) % 4 == 0 or y % 2 == 0 else 3),
        121: tile(lambda x, y: 2 if noise(x, y) == 0 else int(noise(x, y) < 6)),
        129: tile(lambda x, y: mineral((x + y) & 7, y, 0)),
        133: tile(lambda x, y: 2 if x in (0, 7) or y in (0, 7) else int((x + y) % 4 > 1)),
        152: tile(lambda x, y: 1 if x == 1 or y == 1 else 3 if x == 7 or y == 7 else 2),
        155: tile(lambda x, y: int(x in (0, 7)) + int(y in (0, 7))),
        159: tile(lambda x, y: 1 if noise(x, y) < 4 else 2),
        162: tile(lambda x, y: 3 if (x - (y >= 4)) % 3 == 0 else 1),
        168: tile(lambda x, y: 3 if (x - y) % 4 == 0 else int(noise(x, y) > 7)),
        169: tile(lambda x, y: int(x in (0, 7) or y in (0, 7))),
        172: tile(lambda x, y: 1 if noise(x, y) < 2 else 2),
        173: tile(lambda x, y: 2 if noise(x, y) < 3 else 3),
        179: tile(lambda x, y: 1 if y % 4 == 0 else 2 if x % 4 == 0 and y % 4 == 2 else 0),
    }
    for block_id, rows in more.items():
        tiles[block_id] = pack(rows)
    return tiles


def unique_object(pairs):
    obj = {}
    for key, value in pairs:
        if key in obj:
            raise ValueError(f'duplicate block id {key!r}')
        obj[key] = value
    return obj


def build(overrides=None):
    tiles = starter()
    if overrides is not None:
        obj = json.loads(overrides, object_pairs_hook=unique_object)
        if not isinstance(obj, dict):
            raise ValueError('expected an object mapping block IDs to tiles')
        for key, rows in obj.items():
            if not key.isascii() or not key.isdecimal() or len(key) > 3:
                raise ValueError(f'invalid block ID {key!r}')
            block_id = int(key)
            if not 0 <= block_id <= 255 or str(block_id) != key:
                raise ValueError(f'invalid block ID {key!r}')
            try:
                tiles[block_id] = pack(rows)
            except ValueError as exc:
                raise ValueError(f'block {block_id}: {exc}') from exc
    return b'VXT1' + b''.join(tiles)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('output', type=Path)
    parser.add_argument('--overrides', type=Path,
                        help='JSON object mapping decimal block IDs to eight 0..3 rows')
    args = parser.parse_args()
    try:
        atlas = build(args.overrides.read_text(encoding='utf-8') if args.overrides else None)
        args.output.write_bytes(atlas)
    except (OSError, ValueError) as exc:
        parser.exit(1, f'{parser.prog}: {exc}\n')


if __name__ == '__main__':
    main()
