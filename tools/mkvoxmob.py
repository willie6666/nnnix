#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Write the vanilla protocol-47 Vox mob lookup asset.

IDs and dimensions are from the Java 1.8.9 client object
3870888a6c3d349d3771a3e9d16c9bf5e076b908: EntityList registers the IDs;
the matching entity constructors specify width, height (Creeper and Blaze
inherit Entity's defaults; Giant scales them by six). Slime and Magma Cube
use size 1. This asset contains base/adult sizes, not metadata variants.
The Ender Dragon entry gives its parent box, not its moving child parts.
"""
from argparse import ArgumentParser
from decimal import Decimal, ROUND_HALF_UP
from pathlib import Path
import struct

# Internal protocol type: (name on the LCD, stock width, stock height).
# Values are decimal spellings of Java float literals, not texture dimensions.
MOBS = {
    50: ('Creeper', '.6', '1.8'),
    51: ('Skeleton', '.6', '1.95'),
    52: ('Spider', '1.4', '.9'),
    53: ('Giant', '3.6', '10.8'),
    54: ('Zombie', '.6', '1.95'),
    55: ('Slime', '.51000005', '.51000005'),
    56: ('Ghast', '4', '4'),
    57: ('Pigman', '.6', '1.95'),
    58: ('Enderman', '.6', '2.9'),
    59: ('Cave Spider', '.7', '.5'),
    60: ('Silverfish', '.4', '.3'),
    61: ('Blaze', '.6', '1.8'),
    62: ('Magma Cube', '.51000005', '.51000005'),
    63: ('Dragon', '16', '8'),
    64: ('Wither', '.9', '3.5'),
    65: ('Bat', '.5', '.9'),
    66: ('Witch', '.6', '1.95'),
    67: ('Endermite', '.4', '.3'),
    68: ('Guardian', '.85', '.85'),
    90: ('Pig', '.9', '.9'),
    91: ('Sheep', '.9', '1.3'),
    92: ('Cow', '.9', '1.3'),
    93: ('Chicken', '.4', '.7'),
    94: ('Squid', '.95', '.95'),
    95: ('Wolf', '.6', '.8'),
    96: ('Mooshroom', '.9', '1.3'),
    97: ('Snow Golem', '.7', '1.9'),
    98: ('Ocelot', '.6', '.7'),
    99: ('Iron Golem', '1.4', '2.9'),
    100: ('Horse', '1.4', '1.6'),
    101: ('Rabbit', '.6', '.7'),
    120: ('Villager', '.6', '1.8'),
}


def _quantize(value):
    return int((Decimal(value) * 256).to_integral_value(rounding=ROUND_HALF_UP))


def compile_mobs():
    """VMB1: 32 dense little-endian Q8 dimension and ASCII label records."""
    ids = (*range(50, 69), *range(90, 102), 120)
    if tuple(MOBS) != ids:
        raise ValueError('catalogue must contain exactly the stock mob IDs in order')
    records = []
    for label, width, height in MOBS.values():
        name = label.encode('ascii')
        w, h = _quantize(width), _quantize(height)
        if not 0 < len(name) <= 11 or not all(32 <= c <= 126 for c in name):
            raise ValueError(f'invalid LCD label: {label!r}')
        if not (0 < w <= 4096 and 0 < h <= 4096):
            raise ValueError(f'invalid base bounds: {label}')
        records.append(struct.pack('<HH16s', w, h, name))
    return b'VMB1' + b''.join(records)


def main():
    p = ArgumentParser(description=__doc__)
    p.add_argument('output', type=Path)
    p.parse_args().output.write_bytes(compile_mobs())


if __name__ == '__main__':
    main()
