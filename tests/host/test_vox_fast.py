#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Real loopback packets and LCD pixels with the fast Vox renderer enabled."""
import os
import tempfile
from pathlib import Path
from struct import pack, unpack_from

import test_vox_client as wire
from test_vox_detail_sim import ORIGIN, neighbours, scene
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


    walk = root / 'walking_flash'
    walk.mkdir()

    def args(port):
        return '780:+w 1960:-w 2240:esc', ['-f', '127.0.0.1', str(port), 'vox'], 'vox'

    # The first window shift at Z=12 brings in cached, non-empty column (0,1).
    blocks = b'\x30\0' * 1024 + bytes(8192 - 2048)
    column = wire.packet(0x21, pack('>ii?H', 0, 1, True, 1)
                         + wire.string(blocks + bytes(4096 + 256)))
    data = scene([], player_z=10.5, near=False) + column + neighbours([c for c in ORIGIN if c != (0, 1)])
    frames = wire.run(walk, data, '', setup=args, executable='sim_voxmob',
                      env={**os.environ, 'NNNIX_SIM_VOX_LCD_TRACE': '1'})
    positions = [unpack_from('>d', f, 17)[0] for f in frames if f[:1] == b'\x06']
    assert max(positions) > 13, positions
    events = [(int(t), action) for t, action in
              (row.split() for row in (walk / 'vox-lcd-trace').read_text().splitlines())]
    during = [(t, event) for t, event in events if 950 < t < 1900]
    reads_at = [t for t, event in during if event == 'read']
    assert len(reads_at) >= 7, during
    assert any(reads_at[0] < t < reads_at[-1] for t, event in during if event == 'lcd'), during
    # A full cached-column reload exceeds a gray phase. Its reads must be
    # interleaved with LCD output instead of freezing the previous phase.
    reads = longest = 0
    for _, event in during:
        reads = reads + 1 if event == 'read' else 0
        longest = max(longest, reads)
    assert longest < 10, f'{longest} successive Flash reads without an LCD refresh'

    timed = root / 'walking_timer'
    timed.mkdir()
    def irq_args(port):
        return '900:+w 2400:-w 2900:esc', ['-f', '127.0.0.1', str(port), 'vox'], 'vox'
    frames = wire.run(timed, data, '', setup=irq_args, executable='sim_voxmob',
                      env={**os.environ, 'NNNIX_SIM_VOX_LCD_TRACE': '1',
                           'NNNIX_SIM_VOX_LCD_IRQ': '1'})
    positions = [unpack_from('>d', f, 17)[0] for f in frames if f[:1] == b'\x06']
    assert max(positions) > 13, positions
    phase_times = []
    blocked = []
    begin = None
    for row in (timed / 'vox-lcd-trace').read_text().splitlines():
        t, event = row.split()
        t = int(t)
        if event == 'irq': phase_times.append(t)
        if t < 1020: continue
        if event == 'read': begin = t
        if event == 'read-done' and begin is not None:
            blocked.append((begin, t))
            begin = None
    assert len(blocked) >= 7, blocked
    assert all(10 <= b - a <= 11 for a, b in zip(phase_times, phase_times[1:])), phase_times
    assert all(sum(start < t <= end for t in phase_times) >= 3
               for start, end in blocked), (blocked, phase_times)


if __name__ == '__main__':
    with tempfile.TemporaryDirectory(prefix='vox-fast-') as d:
        main(Path(d))
    print('Fast Vox: mob HUD, exact attack/occlusion, click, short movement tap and gray output during flash reads passed')
