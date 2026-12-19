#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Exercise the optional cow client via real protocol-47 packets and LCD pixels."""
import argparse
import os
from pathlib import Path
import re
from struct import pack
import tempfile
import zlib

import test_vox_client as harness
from test_vox_client import Buf, packet, position_word, string, varint
from test_vox_detail_sim import first_target, neighbours, scene


# Deliberately not a single-byte entity ID.
COW = 0x40a1
COW_Z = 11.90625  # just within reach of the default camera
W, H = 128, 64
TIMES = tuple(range(940, 1040, 8))
STEPS = ' '.join(f'{ms}:shot' for ms in TIMES) + ' 1100:esc'


def spawn(eid=COW, kind=92, x=8.5, y=5, z=COW_Z):
    # Spawn Mob (1.8): 1/32-block absolute coordinates, orientation, velocity,
    # and DataWatcher sentinel. Metadata is not needed for an adult.
    return packet(0x0f, varint(eid) + pack('>BiiiBBBhhhB', kind, int(x * 32),
                  int(y * 32), int(z * 32), 0, 0, 0, 0, 0, 0, 0x7f))


def relative(eid, dx, look=False):
    suffix = b'\0\0' if look else b''
    return packet(0x17 if look else 0x15, varint(eid) + pack('>bbb', dx, 0, 0)
                  + suffix + b'\x01')


def teleport(eid, x):
    return packet(0x18, varint(eid) + pack('>iiiBBB', int(x * 32), 5 * 32, int(COW_Z * 32), 0, 0, 1))


def destroy(*ids):
    return packet(0x13, varint(len(ids)) + b''.join(map(varint, ids)))


def read_frame(path):
    header, size, *rows = path.read_bytes().splitlines()
    assert (header, size, len(rows)) == (b'P1', b'128 64', H)
    assert all(len(row) == W and set(row) <= {48, 49} for row in rows)
    return b''.join(rows)


def label_matches(frame, label):
    table = (harness.ROOT / 'drivers/font3x5.c').read_text()
    glyphs = [int(x, 16) for x in re.findall(r'0x[0-9a-f]+', table.split('{', 1)[1])]
    assert len(glyphs) == 96
    # Glyphs are white on a temporally dithered dark-gray HUD. Recover this
    # frame's background at exactly the same x mod 8 from a blank HUD column.
    return all(frame[(y+1)*W + 1 + i*4 + x] == (
        48 if (glyphs[ord(c)-32] >> (5*x+y)) & 1 else
        frame[(y+1)*W + 32 + ((1+i*4+x) % 8)])
        for y in range(5) for i, c in enumerate(label) for x in range(4))


def phase_balanced_gray(frames):
    # Blank dark-gray HUD columns encode the phase. Sample each phase
    # equally, rather than letting host timing bias two identical views
    # differently. A per-phase majority rejects a page caught mid-refresh.
    header = (harness.ROOT / 'sdk/include/nngray4.h').read_text()
    section = header.split('nngray4_phase_masks[', 1)[1].split('};', 1)[0]
    masks = [int(x, 16) for x in re.findall(r'0x[0-9a-f]+', section)]
    assert len(masks) == 48
    offsets = [y*W+x for y in range(7) for x in range(32, 40)]
    groups = {
        bytes(48 + ((masks[p*16+8+(i % W & 7)] >> (i//W)) & 1) for i in offsets): []
        for p in range(3)
    }
    for frame in frames:
        groups[bytes(frame[i] for i in offsets)].append(frame)
    assert all(groups.values()), 'missing grayscale phase'
    voted = [bytes(sum(v == 49 for v in px) * 2 > len(group) for px in zip(*group))
             for group in groups.values()]
    return bytes(255 - 85*sum(px) for px in zip(*voted))


def png(path, gray):
    def chunk(tag, data):
        return pack('>I', len(data)) + tag + data + pack('>I', zlib.crc32(tag + data))
    rows = b''.join(b'\0' + gray[y*W:(y+1)*W] for y in range(H))
    path.write_bytes(b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', pack('>IIBBBBB', W, H, 8, 0, 0, 0, 0))
                     + chunk(b'IDAT', zlib.compress(rows)) + chunk(b'IEND', b''))


def attack_tests(root):
    # Metal/stone target behind the cow proves that a held attack cannot
    # accidentally start mining through it. Player's eyes are at y=5.62.
    back = (8, 5, 12, 16)
    land = scene([back])
    close = spawn(z=11)
    attack = b'\x02' + varint(COW) + b'\x01'
    tap = '760:+mouse 761:-mouse'
    hold = '760:+mouse 1100:-mouse'
    front = position_word(8, 5, 10)
    far = position_word(*back[:3])

    def case(name, data, steps, hits=(), dig=None, focused=None):
        folder = root / name
        folder.mkdir()
        if focused is not None: steps = '720:shot ' + steps
        frames = harness.run(folder, data, steps + ' 1600:esc', executable='sim_voxmob',
                             env={**os.environ, 'NNNIX_SIM_ROOT': str(folder)})
        assert [f for f in frames if f[:1] == b'\x02'] == list(hits), (name, frames)
        assert first_target(frames) == dig, (name, frames)
        if focused is not None:
            assert label_matches(read_frame(folder / '000720.pbm'), 'Cow' if focused else 'Empty'), name
        for i, frame in enumerate(frames):
            if frame[:1] == b'\x02':
                assert frames[i-1][:1] == b'\x06', (name, 'attack without current pose')
        return frames

    case('attack_tap', land + close, tap, (attack,), focused=True)
    # The previous LCD sample pointed slightly away from the exact center.
    # On opposite edges it mislabelled both a miss (dig) and an actual hit.
    case('attack_edge_miss', land + spawn(x=8.03125, z=11), tap, dig=far, focused=False)
    case('attack_edge_hit', land + spawn(x=8.9375, z=11), tap, (attack,), focused=True)
    case('attack_hold', land + close, hold, (attack,))
    case('attack_twice', land + close, hold + ' 1300:mouse', (attack, attack))
    case('attack_key', land + close, '760:+equal 1100:-equal', (attack,))
    case('attack_pad', land + close, '760:+pad3 1100:-pad3', (attack,))
    case('attack_miss', land + spawn(x=10.5, z=11), hold, dig=far)
    case('attack_too_far', scene([(8, 5, 13, 16)]) + spawn(z=12), hold,
         dig=position_word(8, 5, 13), focused=False)
    case('attack_wall', scene([back, (8, 5, 10, 16)]) + close, hold, dig=front)
    case('attack_glass', scene([back, (8, 5, 10, 20 << 4)]) + close, hold, dig=front, focused=False)
    case('attack_destroyed', (land + close, destroy(COW)), hold, dig=far)
    case('attack_moved', (land + close, relative(COW, 64)), hold, dig=far)
    new_id = COW + 123
    case('attack_slot_reused', (land + close, destroy(COW) + spawn(eid=new_id, z=11)), tap,
         (b'\x02' + varint(new_id) + b'\x01',))
    # Attack must use the current input's direction, not the previous HUD.
    case('attack_turn_away', land + close, '760:dx=90 761:+mouse 762:-mouse')
    case('attack_aim_down', scene([]) + spawn(y=4, z=11), '760:dy=32 761:+mouse 762:-mouse',
         (attack,))
    case('attack_chat_no_leak', land + close, '600:t ' + tap + ' 1000:esc')
    frames = case('attack_right_click', land + close, '760:mouse2')
    assert any(f.startswith(b'\x08' + far) for f in frames), frames
    print('voxmob: 18 attack cases verified over protocol-47 loopback')


def join_ui_tests(root):
    land = scene([], near=False) + spawn()
    for name, data, end in (
        ('lagged_chunks', (land, neighbours()), 950),
        ('partial_server', land, 1530),
    ):
        folder = root / name
        folder.mkdir()
        harness.run(folder, data, f'250:shot {end}:shot {end + 100}:esc',
                    executable='sim_voxmob')
        waiting = read_frame(folder / '000250.pbm')
        # During the wait the only content below the title is the progress
        # bar. The early mob packet must not leak into the frame.
        assert set(waiting[41*W:]) == {48}, name
        assert not label_matches(waiting, 'Cow'), name
        assert label_matches(read_frame(folder / f'{end:06}.pbm'), 'Cow'), name

    folder = root / 'player_name'
    folder.mkdir()
    (folder / 'home').mkdir()
    (folder / 'vox.conf').write_text('192.0.2.1 12345 ab\n')
    saved = folder / 'home/.vox-server'

    def setup(port):
        # Old saved endpoints have only two words. Backspace b, then use the
        # keypad to select b, append it, and type 7 on USB.
        saved.write_text(f'127.0.0.1 {port}\n')
        return ('100:bs 150:+pad6 180:-pad6 220:+pad5 250:-pad5 '
                '290:7 340:enter 850:esc', [], 'ab7')

    harness.run(folder, scene([]), '', setup=setup, executable='sim_voxmob')
    assert len(saved.read_text().split()) == 2
    assert (saved.parent / '.vox-name').read_text() == 'ab7'
    assert not (saved.parent / '.vox-name-tmp').exists()


def main(root, gallery=None):
    # A cow one block above the player's feet puts its body in the level
    # crosshair. Identical camera (yaw=0, z+) and pedestal across captures.
    base = [(8, 4, 12, 16), (10, 4, 12, 16)]
    wall = [(x, y, 10, 16) for x in range(6, 12) for y in range(4, 9)]
    if gallery:
        gallery.mkdir(parents=True, exist_ok=True)

    def take(name, data, expected, before_shots=''):
        folder = root / name
        folder.mkdir()
        frames = harness.run(folder, data, before_shots + STEPS, executable='sim_voxmob',
                             env={**os.environ, 'NNNIX_SIM_ROOT': str(folder)})
        assert any(f and f[0] in (4, 6) for f in frames), (name, 'not in world')
        phases = [read_frame(folder / f'{ms:06}.pbm') for ms in TIMES]
        label = 'Cow' if expected else 'Empty'
        assert all(label_matches(f, label) for f in phases), (name, 'incorrect HUD', label,
               [ms for ms, f in zip(TIMES, phases) if not label_matches(f, label)])
        gray = phase_balanced_gray(phases)
        if gallery:
            png(gallery / (name + '.png'), gray)
        return gray

    def different(a, b, box):
        x0, x1, y0, y1 = box
        return sum(abs(a[y*W+x] - b[y*W+x]) > 64
                   for y in range(y0, y1) for x in range(x0, x1))

    land, blocked = scene(base), scene(base + wall)
    empty = take('empty', land, False)
    cow = take('aimed', land + spawn(), True)
    low = packet(6, pack('>fBf', 5, 3, 0))
    low_vitals = take('low_vitals', land + spawn() + low, True)
    # The former meters leave only the same dark gray as the blank HUD,
    # even after a real health packet updates the four seven-segment digits.
    for y in range(7):
        assert low_vitals[y*W+47:y*W+101] == bytes([low_vitals[y*W+40]]) * 54
    assert (root / 'low_vitals' / 'seg.txt').read_bytes().endswith(b'0503')
    side = take('off_axis', land + spawn(x=10.5), False)
    # Verify the rendered body, not just the top line. Ignore HUD, reticle
    # and noisy grass/horizon: use the projected sides of the same body.
    center_roi = (56, 72, 24, 40)
    side_roi = (13, 40, 21, 43)  # +X is screen-left when looking toward +Z
    assert different(empty, cow, center_roi) >= 160, 'centered body missing'
    assert different(empty, side, side_roi) >= 250, 'off-center body missing'
    assert different(empty, side, center_roi) <= 8, 'off-center body appeared in center'
    wall_only = take('wall_only', blocked, False)
    hidden = take('occluded', blocked + spawn(), False)
    assert different(wall_only, hidden, center_roi) <= 5, 'cow visible through opaque wall'

    def late(name, update, expected=True):
        # Deliver the update separately, after the initial body was spawned.
        return take(name, (land + spawn(), update), expected)

    # Signed relative moves, relative move+look and absolute teleport all
    # change focus. An unrelated teleport/despawn does not erase our cow.
    moved = late('relative', relative(COW, 64), False)
    assert different(moved, side, side_roi) <= 25
    assert different(moved, cow, center_roi) >= 160
    late('move_look_return', relative(COW, 64) + relative(COW, -64, True))
    outside = late('teleport_out', teleport(COW, 10.5), False)
    assert different(outside, side, side_roi) <= 25
    late('teleport_back', relative(COW, 64) + teleport(COW, 8.5))
    late('unrelated_updates', teleport(COW+1, 10.5) + destroy(1, COW+1))
    removed = late('destroyed', destroy(99, 300, COW, 1234), False)
    assert different(removed, empty, center_roi) <= 5
    take('unknown_type', land + spawn(kind=254), False)
    late('slot_full', spawn(COW+1, x=10.5))
    far = late('outside_range', teleport(COW, 32), False)
    assert different(far, empty, center_roi) <= 8
    take('slot_reused', land + spawn() + destroy(COW) + spawn(COW+1), True)
    # In an ordinary flat world, the player's eyes sit above an adult cow.
    # A real mouse move should acquire the same HUD label, with feet at y=4.
    ground_scene = scene([(6, y, 14, 16) for y in (4, 5, 6)] +
                         [(11, 4, 13, 17 << 4), (11, 5, 13, 18 << 4)])
    take('ground_level', ground_scene + spawn(y=4, z=11.5), False)
    take('ground_aimed', ground_scene + spawn(y=4, z=11.5), True, '600:dy=24 ')
    respawn = packet(7, pack('>iBB', 0, 0, 0) + string('flat'))
    # Re-send the server's authoritative player position/chunk after Respawn,
    # but NOT Join Game, so only the respawn handler can clear the stale cow.
    stream = Buf(land)
    for _ in range(2):
        stream.take(stream.varint())
    late('respawn', respawn + land[stream.i:], False)
    attack_tests(root)
    join_ui_tests(root)
    print('voxmob: verified HUD glyphs, visible/off-axis/occluded body, movement, '
          'teleport, destroy, respawn and slot reuse over protocol-47 loopback')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--gallery', type=Path, help='write 128x64 grayscale PNGs of the captured LCD')
    parser.add_argument('--checkout', type=Path, help='use the simulator built in another checkout')
    args = parser.parse_args()
    if args.checkout:
        harness.ROOT = args.checkout.resolve()
    with tempfile.TemporaryDirectory(prefix='voxmob-') as tmp:
        main(Path(tmp), args.gallery)
