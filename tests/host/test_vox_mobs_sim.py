#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Validate the multi-mob client from protocol-47 packets to LCD and wire."""
import argparse
from concurrent.futures import ThreadPoolExecutor
import os
from pathlib import Path
import re
from struct import pack
import tempfile

import test_vox_client as harness
from test_vox_client import packet, position_word, varint
from test_vox_detail_sim import first_target, scene
from test_vox_mob_sim import (TIMES, W, destroy, phase_balanced_gray, read_frame, relative, spawn)
from mkvoxmob import MOBS, compile_mobs


TYPES = (*range(50, 69), *range(90, 102), 120)
FOCUS_MS = 720
STEPS = f'{FOCUS_MS}:shot 760:+mouse 761:-mouse 1100:esc'
NO_ASSET = None


def hud_matches(frame, label):
    """Read the left 11 glyphs without a blank-column phase assumption."""
    font = (harness.ROOT / 'drivers/font3x5.c').read_text()
    glyphs = [int(x, 16) for x in re.findall(r'0x[0-9a-f]+', font.split('{', 1)[1])]
    header = (harness.ROOT / 'lib/gray4_masks.h').read_text()
    section = header.split('nngray4_phase_masks[', 1)[1].split('};', 1)[0]
    phase = [int(x, 16) for x in re.findall(r'0x[0-9a-f]+', section)]
    assert len(glyphs) == 96 and len(phase) == 48
    codes = [glyphs[ord(ch)-32] for ch in label[:11].ljust(11)]
    return any(all(frame[y*W+x] == (
        48 if glyph >> ((x-1)%4*5 + y-1) & 1
        else 48 + (phase[p*16+8+x%8] >> y & 1))
        for y in range(1, 6) for x in range(1, 45)
        for glyph in (codes[(x-1)//4],)) for p in range(3))


def teleport(eid, x, y, z):
    return packet(0x18, varint(eid) + pack('>iiiBBB',
                  int(x*32), int(y*32), int(z*32), 0, 0, 1))


def main(root, workers=2):
    asset = compile_mobs()
    assert tuple(MOBS) == TYPES and len(asset) == 644

    def case(name, data, label='Empty', hits=(), dig=None, *, catalogue=asset,
             steps=STEPS):
        folder = root / name
        folder.mkdir()
        if catalogue is not NO_ASSET:
            target = folder / 'usr/share/vox/mobs.vmb'
            target.parent.mkdir(parents=True)
            target.write_bytes(catalogue)
        env = {**os.environ, 'NNNIX_SIM_ROOT': str(folder)}
        env.pop('NNNIX_SIM_VOX_FAIL_POSE_WRITE', None)
        frames = harness.run(folder, data, steps, env=env, executable='sim_voxmob')
        assert any(f[:1] == b'\x06' for f in frames), (name, 'no initial pose')
        assert [f for f in frames if f[:1] == b'\x02'] == [
            b'\x02' + varint(eid) + b'\x01' for eid in hits], (name, frames)
        assert first_target(frames) == dig, (name, frames)
        assert hud_matches(read_frame(folder / f'{FOCUS_MS:06}.pbm'), label), (name, label)
        return folder

    terrain = scene([])

    def stock(kind):
        # Position the feet just below the exact aiming ray (y=5.62), so
        # even the shortest species (0.3 blocks) spans the aimed point.
        # IDs take at least two VarInt bytes and differ from their type.
        eid = 0x41a0 + kind
        # The dragon's 16-block parent box reaches melee range from
        # farther away; don't start the camera inside that placeholder.
        z = 18.5 if kind == 63 else 11
        case(f'type_{kind}', terrain + spawn(eid, kind, y=5.5, z=z),
             MOBS[kind][0], (eid,))

    with ThreadPoolExecutor(max_workers=workers) as pool:
        list(pool.map(stock, TYPES))

    near = spawn(0x6543, 90, z=10.5)
    far = spawn(0x7456, 54, z=11.5)
    case('nearest_far_first', terrain + far + near, 'Pig', (0x6543,))
    case('nearest_near_first', terrain + near + far, 'Pig', (0x6543,))

    # Ghast center is farther away but its 4x4 front surface is nearer.
    case('nearest_surface', terrain + spawn(0x8281, 56, z=12.5) +
         spawn(0x8282, 90, z=11.125), 'Ghast', (0x8281,))

    before = terrain + far + near
    # TCP delivery of the update is delayed by the existing loopback harness.
    case('destroy_only_near', (before, destroy(5, 0x6543, 0x7fff)), 'Zombie', (0x7456,))
    case('move_only_near', (before, relative(0x6543, 64)), 'Zombie', (0x7456,))
    case('teleport_near_back',
         (before, relative(0x6543, 64) + teleport(0x6543, 8.5, 5, 10.5)), 'Pig', (0x6543,))

    # A silverfish and a zombie at the same feet height should not share a
    # cow-sized body. The eye passes completely above the short silverfish.
    case('short_box', terrain + spawn(0x8181, 60, y=5, z=10.5), 'Empty')
    case('tall_box', terrain + spawn(0x8181, 54, y=5, z=10.5), 'Zombie', (0x8181,))

    for block in (1, 20):   # Stone and glass both block melee, not just rendering.
        blocked = scene([(8, 5, 10, block << 4)])
        case(f'wall_{block}', blocked + far, 'Empty', dig=position_word(8, 5, 10))
    case('not_a_living_type', terrain + spawn(0x8181, 254, y=5.5, z=11))

    # Fill all four slots with far mobs before a nearby newcomer. A full
    # list must not suppress a better candidate, and a subsequent far
    # newcomer must not displace the correctly retained near target.
    fillers = b''.join(spawn(0x8300 + i, 65, x=10+i, y=5, z=14)
                       for i in range(4))
    case('full_then_near', terrain + fillers + near +
         spawn(0x8400, 54, x=15, z=14), 'Pig', (0x6543,))

    # Optional external data must fail closed to safe generic dimensions
    # and labels without breaking the tracked ID or the rest of the file.
    case('missing_catalogue', terrain + near, 'Mob', (0x6543,), catalogue=NO_ASSET)
    case('bad_catalogue_magic', terrain + near, 'Mob', (0x6543,),
         catalogue=b'NOPE' + asset[4:])
    case('truncated_catalogue', terrain + near, 'Mob', (0x6543,), catalogue=asset[:-1])
    corrupt = bytearray(asset)
    pig_width = 4 + TYPES.index(90)*20
    corrupt[pig_width:pig_width+2] = b'\0\0'
    case('bad_width_record', terrain + near, 'Mob', (0x6543,), catalogue=corrupt)
    case('bad_width_other_record', terrain + far, 'Zombie', (0x7456,), catalogue=corrupt)

    # Off-center boxes should BOTH render, independent of action/selection.
    # Neither is in the crosshair, so phase reference columns remain blank.
    shots = f'{FOCUS_MS}:shot ' + ' '.join(f'{t}:shot' for t in TIMES) + f' {max(TIMES) + 20}:esc'
    empty = case('no_visible_mobs', terrain, steps=shots)
    pair = case('both_visible', terrain + spawn(0x8441, 90, x=6.5) +
                spawn(0x8442, 91, x=10.5), steps=shots)

    def gray(folder):
        return phase_balanced_gray([read_frame(folder / f'{t:06}.pbm') for t in TIMES])

    a, b = gray(empty), gray(pair)
    for x0, x1 in ((8, 42), (86, 120)):
        changed = sum(abs(a[y*W+x] - b[y*W+x]) >= 85
                      for y in range(20, 48) for x in range(x0, x1))
        assert changed >= 100, (x0, x1, changed)

    print(f'voxmob: {len(TYPES)} stock mob types, 12 targeting, 5 catalogue fallback and simultaneous rendering cases passed')


if __name__ == '__main__':
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--checkout', type=Path, help='use the simulator built in another checkout')
    p.add_argument('--workers', type=int, default=2)
    args = p.parse_args()
    if args.checkout:
        harness.ROOT = args.checkout.resolve()
    with tempfile.TemporaryDirectory(prefix='vox-mobs-') as tmp:
        main(Path(tmp), args.workers)
