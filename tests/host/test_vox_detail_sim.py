#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Drive Vox through protocol-47 chunks, updates and LCD input/output."""
import os
import tempfile
from pathlib import Path
from struct import pack, pack_into, unpack_from

from functools import partial

from test_vox_client import packet, position_word, run, string, varint

run = partial(run, executable="sim_voxdetail")


def scene(cells, player_x=8.5):
    blocks = bytearray(8192)
    blocks[:2048] = b'\x30\0' * 1024  # Four layers of dirt; feet at y=4.
    for x, y, z, state in cells:
        pack_into('<H', blocks, 2 * (y * 256 + z * 16 + x), state)
    return (packet(2, string('0' * 36) + string('vox'))
            + packet(1, pack('>iBbBB', 1, 0, 0, 1, 4) + string('flat') + b'\0')
            + packet(8, pack('>dddffb', player_x, 4.0, 8.5, 0, 0, 0))
            + packet(0x21, pack('>ii?H', 0, 0, True, 1) + string(bytes(blocks) + bytes(4352))))


def first_target(frames):
    return next((f[2:10] for f in frames if f[:2] == b'\x07\x01'), None)


def saved_endpoint(folder):
    def setup(port):
        (folder / 'home').mkdir(exist_ok=True)
        (folder / 'home/.vox-server').write_text(f'127.0.0.1 {port}\n')
        (folder / 'vox.conf').write_text('192.0.2.1 1234 willow\n')
        return '500:esc', [], 'willow'

    run(folder, scene([]), '', setup=setup)


def slab_targets(folder):
    near = position_word(8, 5, 10)
    far = position_word(8, 5, 11)
    background = [(8, 5, 11, 16)]
    bottom = scene([(8, 5, 10, 44 << 4), *background])
    top = scene([(8, 5, 10, (44 << 4) | 8), *background])
    actions = '800:+equal 1100:-equal 1300:esc'
    # The horizontal crosshair is at y=5.62: it misses a lower slab but
    # strikes an upper slab in the same block. Check on-wire coordinates.
    assert first_target(run(folder, bottom, actions)) == far
    assert first_target(run(folder, top, actions)) == near
    change = packet(0x23, near + varint((44 << 4) | 8))
    assert first_target(run(folder, (bottom, change), actions)) == near


def stairs_targets(folder):
    near = position_word(8, 5, 10)
    far = position_word(8, 5, 11)
    background = [(8, 5, 11, 16)]
    actions = '750:+equal 1000:-equal 1150:esc'
    for meta in (0, 1, 4):
        data = scene([(8, 5, 10, (53 << 4) | meta), *background], player_x=8.25)
        assert first_target(run(folder, data, actions)) == (far if meta == 0 else near)


def slab_walk(folder):
    # Hold forward just long enough to step onto the lower slab, not off it.
    actions = '600:+w 1090:-w 1400:esc'
    block = 44 << 4
    data = scene([(8, 4, 10, block)])
    positions = [(unpack_from('>ddd', f, 1)) for f in run(folder, data, actions, block) if f[0] == 6]
    assert any(4.49 <= y <= 4.51 and z > 9.7 for _, y, z in positions), positions
    assert max(y for _, y, _ in positions) <= 4.51, positions


def reload_from_flash(folder):
    # The first viewport's z range is [4, 12). The destination's slab
    # arrives in the original column, but is never sent again after the
    # server corrects the player to z=12.5. A fresh detailed cache has to
    # recover the shape before the ray can reach the block behind it.
    data = scene([(8, 5, 14, 44 << 4), (8, 5, 15, 16)])
    jump = packet(8, pack('>dddffb', 8.5, 4.0, 12.5, 0, 0, 0))
    actions = '1250:+equal 1550:-equal 1700:esc'
    frames = run(folder, (data, jump), actions)
    assert first_target(frames) == position_word(8, 5, 15), first_target(frames)
    # Leave enough space for coarse data only. The same ray still works,
    # but treats the unrecoverable slab as a whole block.
    env = {**os.environ, 'NNNIX_SIM_SMALL_FLASH': '1'}
    frames = run(folder, (data, jump), actions, env=env)
    assert first_target(frames) == position_word(8, 5, 14), first_target(frames)


def atlas_pixels(folder):
    asset = folder / 'usr/share/vox/terrain.vxt'
    asset.parent.mkdir(parents=True)
    env = {**os.environ, 'NNNIX_SIM_ROOT': str(folder)}
    view = scene([(x, y, 11, 3 << 4) for x in range(4, 13) for y in range(4, 10)])
    times = list(range(920, 1011, 10))
    actions = ' '.join(f'{at}:shot' for at in times) + ' 1140:esc'

    def dark_pixels(value):
        atlas = bytearray(4 + 256 * 16)
        atlas[:4] = b'VXT1'
        atlas[4 + 3 * 16:4 + 4 * 16] = bytes((value,)) * 16
        asset.write_bytes(atlas)
        run(folder, view, actions, env=env)
        count = 0
        for at in times:
            rows = (folder / f'{at:06}.pbm').read_bytes().splitlines()[2:]
            count += sum(row[47:81].count(b'1') for row in rows[21:40])
        return count

    # With geometry, packets and input identical, only the dirt texels
    # change. Sample multiple LCD phases, not one timing-sensitive PBM.
    dark = dark_pixels(255)
    light = dark_pixels(0)
    assert dark > light + 100, (dark, light)
    asset.write_bytes(b'VXT1')  # Truncated file falls back without a crash.
    run(folder, view, '800:shot 900:esc', env=env)
    assert (folder / '000800.pbm').stat().st_size > 8192


if __name__ == '__main__':
    with tempfile.TemporaryDirectory(prefix='vox-detail-') as tmp:
        folder = Path(tmp)
        saved_endpoint(folder)
        slab_targets(folder)
        stairs_targets(folder)
        slab_walk(folder)
        reload_from_flash(folder)
        atlas_pixels(folder)
    print('test_vox_detail_sim: lower/upper slab, stairs, half-step collision, live update, Flash reload and atlas passed')
