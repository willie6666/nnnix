#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Capture actual simulator LCD frames of representative block orientations."""

import argparse
import os
from pathlib import Path

from test_vox_detail_sim import run, scene
from mkvoxt import build


def capture(output):
    """Keep identical camera and input within each row so turns are comparable."""
    output.mkdir(parents=True, exist_ok=True)
    asset = output / 'usr/share/vox/terrain.vxt'
    asset.parent.mkdir(parents=True, exist_ok=True)
    asset.write_bytes(build(version=2))
    env = {**os.environ, 'NNNIX_SIM_ROOT': str(output)}
    oblique = {'player_x': 10.2, 'player_z': 8.6, 'yaw': 42}
    cases = (
        ('vine-south', [(8, 5, 10, (106 << 4) | 1)], oblique),
        ('vine-east', [(8, 5, 10, (106 << 4) | 8)], oblique),
        ('vine-corner', [(8, 5, 10, (106 << 4) | 9)], oblique),
        ('sign-horizontal', [(8, 5, 10, 63 << 4)], {}),
        ('sign-diagonal', [(8, 5, 10, (63 << 4) | 2)], {}),
        ('sign-side', [(8, 5, 10, (63 << 4) | 4)], {}),
        ('ladder-south-wall', [(8, y, 10, (65 << 4) | 2) for y in (4, 5, 6)], oblique),
        ('ladder-east-wall', [(8, y, 10, (65 << 4) | 4) for y in (4, 5, 6)], oblique),
        ('wall-sign-east', [(8, 5, 10, (68 << 4) | 4)], oblique),
        ('piston-up', [(8, 5, 10, (34 << 4) | 1)], oblique),
        ('piston-north', [(8, 5, 10, (34 << 4) | 2)], oblique),
        ('piston-east', [(8, 5, 10, (34 << 4) | 5)], oblique),
        ('hopper-down', [(8, 5, 10, 154 << 4)], oblique),
        ('hopper-south', [(8, 5, 10, (154 << 4) | 3)], oblique),
        ('hopper-east', [(8, 5, 10, (154 << 4) | 5)], oblique),
    )
    for name, cells, view in cases:
        folder = output / name
        folder.mkdir(exist_ok=True)
        run(folder, scene(cells, **view), '913:shot 924:shot 935:shot 1000:esc', env=env)
        for at in (913, 924, 935):
            # P1 files are the simulated LCD output, not regenerated models.
            data = (folder / f'{at:06}.pbm').read_bytes()
            assert data.startswith(b'P1\n128 64\n'), name
    return cases


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('output', type=Path)
    args = parser.parse_args()
    print(f'Captured {3 * len(capture(args.output))} LCD frames in {args.output}')
