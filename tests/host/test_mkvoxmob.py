#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Validate the compact stock mob catalogue produced for Vox."""
from pathlib import Path
from struct import iter_unpack
import subprocess
import sys
from tempfile import TemporaryDirectory

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / 'tools'))
from mkvoxmob import compile_mobs  # noqa: E402


def main():
    with TemporaryDirectory(prefix='vox-mob-catalogue-') as tmp:
        output = Path(tmp) / 'mobs.vmb'
        subprocess.run([sys.executable, str(ROOT / 'tools/mkvoxmob.py'), str(output)], check=True)
        image = output.read_bytes()
    assert image == compile_mobs()
    assert len(image) == 644 and image[:4] == b'VMB1'
    ids = (*range(50, 69), *range(90, 102), 120)
    mobs = {}
    for entity, (w, h, raw_name) in zip(ids, iter_unpack('<HH16s', image[4:])):
        ascii_name = raw_name.rstrip(b'\0')
        assert 0 < w <= 4096 and 0 < h <= 4096 and 1 <= len(ascii_name) <= 11
        assert all(32 <= c <= 126 for c in ascii_name)
        mobs[entity] = w, h, ascii_name.decode('ascii')
    assert set(mobs) == set(ids) and len({row[2] for row in mobs.values()}) == 32
    for entity, row in {
        50: (154, 461, 'Creeper'),
        53: (922, 2765, 'Giant'),
        55: (131, 131, 'Slime'),
        57: (154, 499, 'Pigman'),
        63: (4096, 2048, 'Dragon'),
        68: (218, 218, 'Guardian'),
        90: (230, 230, 'Pig'),
        92: (230, 333, 'Cow'),
        99: (358, 742, 'Iron Golem'),
        120: (154, 461, 'Villager'),
    }.items():
        assert mobs[entity] == row, (entity, mobs[entity], row)
    print('VMB1: CLI, 32 records, LCD labels and known hitboxes verified')


if __name__ == '__main__':
    main()
