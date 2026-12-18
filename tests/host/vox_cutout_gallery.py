#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Capture real LCD frames of cutout blocks in front of a high-contrast wall."""

import argparse
import json
import os
from pathlib import Path

import test_vox_client as harness
from test_vox_detail_sim import run, scene
from mkvoxt import build

CASES = {'vine': (106 << 4) | 4, 'ladder': (65 << 4) | 2, 'sign': (68 << 4) | 2}
TIMES = tuple(range(910, 1010, 8))


def capture(root):
    asset = root / 'usr/share/vox/terrain.vxt'
    asset.parent.mkdir(parents=True, exist_ok=True)
    # Same diagnostic palette for both builds: bright striped wall, dark object.
    tiles = {'1': ['00110011'] * 8, '65': ['33333333'] * 8,
             '68': ['22222222'] * 8, '106': ['33333333'] * 8}
    asset.write_bytes(build(json.dumps(tiles), version=2))
    wall = [(x, y, 11, 16) for x in range(4, 13) for y in range(4, 10)]
    actions = ' '.join(f'{at}:shot' for at in TIMES) + ' 1060:esc'
    for name, word in CASES.items():
        out = root / name
        out.mkdir(exist_ok=True)
        cells = [(8, y, 10, word) for y in (4, 5, 6)]
        run(out, scene(cells + wall), actions, env={**os.environ, 'NNNIX_SIM_ROOT': str(root)})
        for at in TIMES:
            assert (out / f'{at:06}.pbm').read_bytes().startswith(b'P1\n128 64\n')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('output', type=Path)
    parser.add_argument('--checkout', type=Path, help='use the simulator built in another checkout')
    args = parser.parse_args()
    if args.checkout:
        harness.ROOT = args.checkout.resolve()
    capture(args.output.resolve())
