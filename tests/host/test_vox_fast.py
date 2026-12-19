#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Real loopback packets and LCD pixels with the fast Vox renderer enabled."""
import tempfile
from pathlib import Path
from struct import unpack_from

import test_vox_client as wire
from test_vox_detail_sim import scene
from test_vox_mob_sim import COW, label_matches, read_frame, spawn


def main(root):
    def run(name, data, steps):
        d = root / name
        d.mkdir()

        def args(port):
            return steps + ' 1120:esc', ['-f', '127.0.0.1', str(port), 'vox'], 'vox'

        return d, wire.run(d, data, '', setup=args, executable='sim_voxmob')

    mob = spawn(z=11)
    d, frames = run('aimed', scene([]) + mob, '720:shot 810:+mouse 812:-mouse')
    assert label_matches(read_frame(d / '000720.pbm'), 'Cow')
    assert [f for f in frames if f[:1] == b'\x02'] == [b'\x02' + wire.varint(COW) + b'\x01']
    poses = [unpack_from('>d', f, 9)[0] for f in frames if f[:1] == b'\x06']
    assert poses and all(y == 4 for y in poses), poses  # click does not make the player jump
    _, frames = run('glass', scene([(8, 5, 10, 20 << 4)]) + mob, '810:+mouse 812:-mouse')
    assert not any(f[:1] == b'\x02' for f in frames), frames
    _, frames = run('short_tap', scene([]), '740:+w 741:-w')
    positions = [unpack_from('>d', f, 17)[0] for f in frames if f[:1] == b'\x06']
    assert positions and max(positions) > 8.5, positions


if __name__ == '__main__':
    with tempfile.TemporaryDirectory(prefix='vox-fast-') as d:
        main(Path(d))
    print('Fast Vox: mob HUD, exact attack/occlusion, click and short movement tap passed')
