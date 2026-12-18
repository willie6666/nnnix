#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Build a VXT1/VXT2 atlas with original 8x8 tiles and optional JSON overrides."""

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
    return tuple(''.join(str(int(pixel(x, y))) for x in range(8)) for y in range(8))


def noise(x, y):
    """Small deterministic speckle, independent of Python's RNG."""
    return ((x * 53 + y * 89) ^ (x * y * 13 + 27)) % 23


def wall(x, y, mossy=False):
    if y in (0, 3, 7) or (x + (y // 4) * 3) % 5 == 0:
        return 3
    return (2 if mossy else 1) + (noise(x, y) < 5)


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
    more.update({
        20: tile(lambda x, y: 2 if x in (0, 7) or y in (0, 7) else int(x + y in (5, 8))),
        23: tile(lambda x, y: 3 if 2 <= x <= 5 and 2 <= y <= 5 else 1 if y <= 1 or x == 0 else 2),
        25: tile(lambda x, y: 3 if not (x % 3 and y % 3) else 1 + (y % 2)),
        43: tile(lambda x, y: 1 if y in (0, 4) else 2 if y in (3, 7) else int(noise(x, y) < 10)),
        58: tile(lambda x, y: 1 if x in (0, 7) or y in (0, 7) else 3 if x % 3 == y % 3 == 0 else 2),
        61: tile(lambda x, y: 3 if (x in range(2, 6) and y in (2, 5, 6)) else 1 if noise(x, y) < 4 else 2),
        62: tile(lambda x, y: (y == 5 and x % 2) if (x in range(2, 6) and y in (2, 5, 6)) else 2),
        74: tile(lambda x, y: mineral(y + 1, x + 2, 0)),
        79: tile(lambda x, y: 1 if (x - y) % 7 == 0 or x + y == 4 else 0),
        84: tile(lambda x, y: 3 if 2 <= x <= 5 and y == 2 else 2 if x in (0, 7) else 1),
        91: tile(lambda x, y: 0 if 2 <= y <= 3 and x in (2, 5) or y == 5 and 2 <= x <= 5 else 2),
        95: tile(lambda x, y: 3 if x in (0, 7) or y in (0, 7) else 1 + int(x + y in (5, 8))),
        97: tile(lambda x, y: 0 if x == y and 2 <= x <= 5 else 1 if noise(x, y) < 15 else 2),
        99: tile(lambda x, y: 2 if x % 4 == 0 and y % 4 == 0 else 1),
        100: tile(lambda x, y: 0 if x % 4 in (0, 1) and y % 4 in (0, 1) else 3),
        123: tile(lambda x, y: 3 if (x in (0, 7) or y in (0, 7)) else 1 + (noise(x, y) < 12)),
        124: tile(lambda x, y: 1 if x in (0, 7) or y in (0, 7) else int(noise(x, y) < 6)),
        125: tile(lambda x, y: 3 if y in (0, 4) else 2 if (x + y // 2) % 7 == 0 else 1),
        137: tile(lambda x, y: 3 if x in (0, 7) or y in (0, 7) else 0 if x == y or x + y == 7 else 1),
        153: tile(lambda x, y: 0 if noise(x, y) < 9 else 3),
        158: tile(lambda x, y: 3 if x in (3, 4) and y in (2, 3) else 2 if y % 4 else 1),
        161: tile(lambda x, y: 3 if noise(y, x) < 9 else 2 if noise(x, y) < 12 else 1),
        165: tile(lambda x, y: 2 if x in (0, 7) or y in (0, 7) else int(noise(x, y) < 5)),
        170: tile(lambda x, y: 3 if y in (2, 5) else 1 if (x + (y & 1)) % 3 == 0 else 0),
        174: tile(lambda x, y: 2 if (x + y) % 6 == 0 else int(noise(x, y) < 12)),
        181: tile(lambda x, y: 2 if y in (0, 4) else 1 if y in (1, 5) else 0),
    })
    # Representative shapes have separate tiles, used across their
    # orientations/variants. Alpha and precise face models are not in VXT.
    more.update({
        9: tile(lambda x, y: 0 if (x + 2 * y) % 7 < 3 else 1 if y % 2 else 2),
        11: tile(lambda x, y: 3 if (x + y) % 5 < 2 else 1 + (noise(y, x) < 7)),
        26: tile(lambda x, y: 0 if x < 3 else 3 if y in (0, 7) else 2),
        44: tile(lambda x, y: 3 if y % 4 == 3 else 1 + (noise(x, y) < 14)),
        50: tile(lambda x, y: 0 if y < 3 else 1 if x % 2 else 2),
        53: tile(lambda x, y: 2 if y in (1, 4, 7) or (x + y // 2) % 8 == 0 else 1),
        55: tile(lambda x, y: 3 if x in (3, 4) or y in (3, 4) else 2),
        54: tile(lambda x, y: 0 if x in (3, 4) and y in (3, 4) else 3 if y in (0, 3, 7) else 1),
        59: tile(lambda x, y: 1 if (x + (7 - y) // 3) % 3 == 0 or y < 2 and x % 2 else 2),
        64: tile(lambda x, y: 0 if x == 6 and y == 4 else 3 if x in (0, 7) or y in (0, 4, 7) else 1),
        65: tile(lambda x, y: 3 if x in (1, 6) else 2 if y in (1, 5) else 1),
        66: tile(lambda x, y: 0 if x in (2, 5) else 3 if y % 3 == 0 else 2),
        69: tile(lambda x, y: 1 if x + y in (5, 6) else 2 if y >= 5 else 3),
        70: tile(lambda x, y: 2 if x in (0, 7) or y in (0, 7) else 1 + (noise(x, y) < 3)),
        75: tile(lambda x, y: 3 if y < 3 else 2 if x % 2 else 1),
        76: tile(lambda x, y: 0 if y < 3 and x % 2 else 1 if (x + y) % 3 else 2),
        77: tile(lambda x, y: 3 if x in (0, 7) or y in (0, 7) else 1 + (noise(x, y) < 4)),
        78: tile(lambda x, y: 1 if x in (0, 7) and y in (0, 7) else 0),
        81: tile(lambda x, y: 3 if x % 4 == 0 else 0 if (x + y) % 7 == 0 else 1),
        85: tile(lambda x, y: 3 if x in (0, 7) else 2 if y % 4 == 1 else 1),
        92: tile(lambda x, y: 3 if y < 2 and x % 3 == 1 else 0 if y < 4 else 1 + int(y == 7)),
        96: tile(lambda x, y: 3 if x in (0, 4, 7) or y in (0, 4, 7) else 1),
        101: tile(lambda x, y: 3 if x % 3 == 0 else 0 if x % 3 == 1 else 1),
        102: tile(lambda x, y: 2 if y in (0, 7) else int(x + y in (5, 8))),
        107: tile(lambda x, y: 3 if y in (1, 6) or x in (0, 7) else 0 if x == 4 and y == 4 else 1),
        111: tile(lambda x, y: 3 if x == y or x in (0, 7) or y in (0, 7) else 1),
        113: tile(lambda x, y: 2 if x in (1, 2) or y in (2, 6) else 3),
        151: tile(lambda x, y: (x + y) % 2 + int(x in (0, 7) or y in (0, 7))),
        160: tile(lambda x, y: 3 if y in (0, 7) else 1 + int(x + y in (5, 8))),
        171: tile(lambda x, y: 1 + ((x ^ y) & 1) + int(noise(x, y) == 0)),
    })
    # Add readable grayscale silhouettes without needing a Minecraft JAR.
    def plant(x, y, style):
        shift = 1 + style % 3
        if x in (3, 4) and y > shift:
            return 3
        branch = (x + y * (1 if x < 4 else -1) + style) % 6
        if branch < 2 and y > 1:
            return 2
        return int(y < 5 and noise(x + style, y) > 15)

    def diode(x, y, mode, powered):
        pins = (2, 5) if mode == 0 else (1, 6)
        if x in (3, 4) and y in pins or mode and y == 5 and x in (2, 5):
            return 0 if powered else 3
        return 1 if y in (0, 7) or x in (0, 7) else 2 if x in (3, 4) else 0

    for style, block in enumerate((6, 31, 32, 37, 38, 39, 40, 83, 106, 127, 175)):
        more[block] = tile(lambda x, y: plant(x, y, style))
    for block, mode, state in ((93, 0, 0), (94, 0, 1), (149, 1, 0), (150, 1, 1)):
        more[block] = tile(lambda x, y: diode(x, y, mode, state))
    more.update({
        29: tile(lambda x, y: 2 if x in (0, 7) or y in (0, 7) else noise(x, y) % 2),
        30: tile(lambda x, y: 3 if x == y or x + y == 7 or x == 3 or y == 4 else 0),
        33: tile(lambda x, y: 3 if x in (0, 7) or y in (0, 7) else 1 + (y % 3 == 0)),
        34: tile(lambda x, y: 3 if y in (0, 7) else int(x % 4 == 0)),
        51: tile(lambda x, y: 1 + int(y > 3) if (x + y // 2) % 3 else 0),
        52: tile(lambda x, y: 3 if x % 3 == 0 or y % 3 == 0 else 0),
        60: tile(lambda x, y: 3 if y in (0, 3, 6) else 1 + (noise(x, y) < 4)),
        63: tile(lambda x, y: 3 if x in (1, 2, 4, 6) and y in (2, 4) else 1 + (y % 3 == 0)),
        88: tile(lambda x, y: 3 if noise(x + y // 2, y) < 13 else 2 if (x ^ y) & 1 else 1),
        90: tile(lambda x, y: 0 if (2 * x + y) % 7 == 0 else 2 + (noise(x, y) > 12)),
        116: tile(lambda x, y: 0 if x in (3, 4) and y in (1, 2) else 3 if y in (0, 7) else 1),
        117: tile(lambda x, y: 0 if x in (3, 4) else 3 if y in (2, 5, 7) else 2),
        118: tile(lambda x, y: 1 if x in (0, 7) or y in (1, 6) else 3),
        119: tile(lambda x, y: 0 if noise(x, y) == 0 else 3),
        120: tile(lambda x, y: 3 if x in (0, 7) or y in (0, 7) else int(x + y < 8)),
        122: tile(lambda x, y: 1 if (x + 3 * y) % 9 == 0 else 3),
        131: tile(lambda x, y: 0 if x in (3, 4) and y in (1, 6) else 2 if y > 5 else 3),
        132: tile(lambda x, y: 3 if y in (3, 4) and (x + y) % 3 else 0),
        138: tile(lambda x, y: 2 if x in (0, 7) or y in (0, 7) else int(x == y or x + y == 7)),
        139: tile(wall),
        140: tile(lambda x, y: 3 if y in (1, 6) else 2 if x in (0, 7) else 1),
        144: tile(lambda x, y: 3 if x in (2, 5) and y == 3 or y == 6 and x in (3, 4) else 0),
        145: tile(lambda x, y: 1 if y in (0, 3) else 2 if noise(x, y) < 4 else 3),
        154: tile(lambda x, y: 1 if x in (0, 7) or y in (0, 7) else 2 if x in (1, 6) else 3),
        176: tile(lambda x, y: 3 if abs(x - 3) + abs(y - 3) <= 2 else 1),
    })
    more[68] = more[63]
    more[177] = more[176]
    for block_id, rows in more.items():
        tiles[block_id] = pack(rows)
    return tiles


def starter_variants():
    """Selected state families; the rest inherit their block's base tile."""
    variants = {}

    def series(block, count, pixel):
        for state in range(1, count + 1):
            variants[(block, state)] = pack(tile(lambda x, y: pixel(x, y, state)))

    def pigment(x, y, meta, clay=False):
        # Dye colors have similar luminance on this LCD. Within adjacent
        # shades, give each color a different sparse stitch/grain pattern.
        shade = (0, 1, 1, 1, 0, 1, 1, 3, 1, 2, 2, 2, 2, 2, 2, 3)[meta]
        n = noise(x + (meta & 3), y + (meta >> 2)) if clay else (x * (2 * meta + 1) + y * (3 * meta + 5)) % 19
        if n >= (5 if clay else 6):
            return shade
        return shade + 1 if shade < 3 else 2

    def wood(x, y, meta):
        seam = 2 + (meta & 1)
        return 3 if y % (4 - (meta == 3)) == seam or (x + (y // 3) * meta) % 8 == 0 else (
            0 if meta in (2, 3) else 2 if meta == 5 else 1)

    def brick(x, y, meta):
        if y % 4 == 0 or (x + 4 * (y // 4)) % 8 == 0:
            return 0
        return 1 + (noise(x + meta, y) < 6 + 3 * meta) + (meta == 2)

    series(1, 6, lambda x, y, m: (m >= 3) + (m < 5) +
           ((noise(x + m, y) < 3 * m) - (m in (3, 5))))
    series(3, 2, lambda x, y, m: 1 + ((x + (2 + m) * y) % 7 < m + 2) + (noise(x, y) < 4))
    series(5, 5, wood)
    series(12, 1, lambda x, y, m: 1 + (noise(x + 1, y) < 5))
    series(17, 3, lambda x, y, m: 3 if (x + (y == 4)) % (m + 2) == 0 else int(m != 2) + (m == 3))
    series(19, 1, lambda x, y, m: 3 if (x + 2 * y) % 4 == 0 else 1 + int(noise(x, y) > 9))
    series(24, 2, lambda x, y, m: 2 if x in (0, 7) and m == 1 else int(y in (0, 7) or m == 2 and x == y))
    series(35, 15, pigment)
    series(43, 7, lambda x, y, m: 3 if y % 4 == 0 else (m + x + 2 * y) % 3 if x == m else 1 + (noise(x + m, y) > 10))
    variants[(55, 15)] = pack(tile(lambda x, y: 0 if x in (3, 4) or y in (3, 4) else 1))
    variants[(69, 8)] = pack(tile(lambda x, y: 0 if x + y in (5, 6) else 1 if y >= 5 else 2))
    variants[(60, 7)] = pack(tile(lambda x, y: 3 if y in (0, 3, 6) or noise(x, y) < 6 else 2))
    variants[(139, 1)] = pack(tile(lambda x, y: wall(x, y, mossy=True)))
    series(98, 3, brick)
    series(125, 5, wood)
    series(155, 2, lambda x, y, m: int(x % 3 == 1) if m == 2 else 2 if x in (1, 6) or y in (1, 6) else 0)
    series(159, 15, lambda x, y, m: pigment(x, y, m, clay=True))
    series(162, 1, lambda x, y, m: 3 if x in (2, 6) else 2 - (x in (1, 4)))
    series(168, 2, lambda x, y, m: 3 if x % (6 - m) == 0 or y % 4 == 0 else 1 + (noise(x + m, y) < 8))
    series(179, 2, lambda x, y, m: 2 if x in (0, 7) or y % (m + 2) == 0 else 1)
    variants[(181, 8)] = pack(tile(lambda x, y: 1 + (noise(x, y) < 8)))
    return variants


def unique_object(pairs):
    obj = {}
    for key, value in pairs:
        if key in obj:
            raise ValueError(f'duplicate block id {key!r}')
        obj[key] = value
    return obj


def decimal(field, maximum):
    if not field.isascii() or not field.isdecimal() or len(field) > 3:
        raise ValueError(f'invalid decimal field {field!r}')
    value = int(field)
    if value > maximum or str(value) != field:
        raise ValueError(f'invalid decimal field {field!r}')
    return value


def build(overrides=None, version=1):
    if version not in (1, 2):
        raise ValueError('atlas version must be 1 or 2')
    tiles = starter()
    base_overrides, exact_overrides = {}, {}
    if overrides is not None:
        obj = json.loads(overrides, object_pairs_hook=unique_object)
        if not isinstance(obj, dict):
            raise ValueError('expected an object mapping block IDs to tiles')
        for key, rows in obj.items():
            try:
                first, separator, last = key.partition(':')
                block = decimal(first, 255)
                if separator:
                    if version != 2:
                        raise ValueError('metadata keys require --version 2')
                    exact_overrides[(block, decimal(last, 15))] = pack(rows)
                else:
                    base_overrides[block] = pack(rows)
            except ValueError as exc:
                raise ValueError(f'block {key!r}: {exc}') from exc
    if version == 1:
        return b'VXT1' + b''.join(base_overrides.get(block, value)
                                  for block, value in enumerate(tiles))

    states = starter_variants()
    return b'VXT2' + b''.join(exact_overrides.get(
        (block, meta), base_overrides.get(block, states.get((block, meta), value)))
        for block, value in enumerate(tiles) for meta in range(16))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('output', type=Path)
    parser.add_argument('--version', type=int, choices=(1, 2), default=1,
                        help='1: block ID (default), 2: ID and metadata')
    parser.add_argument('--overrides', type=Path,
                        help='JSON object mapping ID or VXT2 ID:meta keys to eight 0..3 rows')
    args = parser.parse_args()
    try:
        atlas = build(args.overrides.read_text(encoding='utf-8') if args.overrides else None,
                      args.version)
        args.output.write_bytes(atlas)
    except (OSError, ValueError) as exc:
        parser.exit(1, f'{parser.prog}: {exc}\n')


if __name__ == '__main__':
    main()
