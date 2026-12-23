#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Drive Vox through protocol-47 chunks, updates and LCD input/output."""
import json
from concurrent.futures import ThreadPoolExecutor
import os
import tempfile
from pathlib import Path
from struct import pack, pack_into, unpack_from

from functools import partial

from test_vox_client import packet, position_word, run, string, varint
from mkvoxmodel import compile_models

run = partial(run, executable="sim_voxdetail")


ORIGIN = [(x, z) for x in range(-3, 4) for z in range(-3, 4) if (x, z) != (0, 0)]


def neighbours(cores=ORIGIN):
    wire = b''
    for at in range(0, len(cores), 10):
        packset = cores[at:at + 10]
        wire += packet(0x26, b'\1' + varint(len(packset))
                       + b''.join(pack('>iiH', x, z, 0) for x, z in packset)
                       + bytes(256 * len(packset)))
    return wire


def scene(cells, player_x=8.5, player_z=8.5, yaw=0, near=True):
    """Encodes full sections and an initial floor for the loopback world."""
    floor = bytearray(8192)
    floor[:2048] = b'\x30\0' * 1024  # Four layers of dirt; feet at y=4.
    sections = {0: floor}
    for x, y, z, state in cells:
        blockdata = sections.setdefault(y >> 4, bytearray(8192))
        pack_into('<H', blockdata, 2 * ((y & 15) * 256 + z * 16 + x), state)
    mask = sum(1 << sy for sy in sections)
    column = b''.join(sections[sy] for sy in sorted(sections)) + bytes(4096 * len(sections) + 256)
    return (packet(2, string('0' * 36) + string('vox'))
            + packet(1, pack('>iBbBB', 1, 0, 0, 1, 4) + string('flat') + b'\0')
            + packet(8, pack('>dddffb', player_x, 4.0, player_z, yaw, 0, 0))
            + packet(0x21, pack('>ii?H', 0, 0, True, mask) + string(column))
            + (neighbours() if near else b''))


def first_target(frames):
    return next((f[2:10] for f in frames if f[:2] == b'\x07\x01'), None)


def configured_endpoint(folder):
    def setup(port):
        (folder / 'vox.conf').write_text(f'127.0.0.1 {port} willow\n')
        return '650:esc', [], 'willow'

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


def outer_corner_target(folder):
    # The leading stair rises toward +z but the stair it joins at +z
    # rises toward +x. The west quarter above the tread is empty.
    corner = scene([(8, 5, 10, (53 << 4) | 2), (8, 5, 11, 53 << 4),
                    (8, 5, 12, 16)], player_x=8.25)
    frames = run(folder, corner, '850:+equal 1100:-equal 1250:esc')
    assert first_target(frames) == position_word(8, 5, 12), first_target(frames)


def fence_target_and_collision(folder):
    """Checks the rail gap, a connected rail, and the higher collision top."""
    fence = [(8, 5, 10, 85 << 4), (8, 5, 12, 16)]
    actions = '650:dy=16 850:+equal 1100:-equal 1250:esc'
    gap = scene(fence, player_x=8.125)
    assert first_target(run(folder, gap, actions)) == position_word(8, 5, 12)
    link = scene([*fence, (7, 5, 10, 16)], player_x=8.125)
    assert first_target(run(folder, link, actions)) == position_word(8, 5, 10)

    walk = scene([(8, 4, 10, 85 << 4)])
    frames = run(folder, walk,
                 '600:+w 760:+space 830:-space 1550:-w 1650:esc')
    path = [unpack_from('>ddd', f, 1) for f in frames if f[0] == 6]
    assert max(y for _, y, _ in path) > 5.0, path
    assert max(z for _, _, z in path) < 10.2, path


def cobble_wall(folder):
    """A mossy neighbor extends a cobblestone wall into the crosshair."""
    near, far = position_word(8, 5, 10), position_word(8, 5, 12)
    wall = [(8, 5, 10, 139 << 4), (8, 5, 12, 16)]
    actions = '650:dy=16 850:+equal 1100:-equal 1250:esc'
    for mixed in (False, True):
        cells = wall + ([(7, 5, 10, (139 << 4) | 1)] if mixed else [])
        frames = run(folder, scene(cells, player_x=8.125), actions)
        assert first_target(frames) == (near if mixed else far), (mixed, first_target(frames))


def orientation_targets(folder):
    """At a fixed camera, only the correctly oriented thin face is hittable."""
    near, far = position_word(8, 5, 10), position_word(8, 5, 12)
    actions = '780:+equal 1000:-equal 1150:esc'
    for block, facing, expected in ((106, 2, far), (106, 6, near),
                                    (63, 0, near), (63, 4, far)):
        data = scene([(8, 5, 10, block << 4 | facing), (8, 5, 12, 16)], player_x=8.25)
        actual = first_target(run(folder, data, actions))
        assert actual == expected, (block, facing, actual)


def cutout_backdrop(folder):
    """Change only the wall behind the thin model and sample its LCD interior."""
    asset = folder / 'usr/share/vox/terrain.vxt'
    asset.parent.mkdir(parents=True, exist_ok=True)
    env = {**os.environ, 'NNNIX_SIM_ROOT': str(folder)}
    times = range(910, 1011, 10)
    shots = ' '.join(f'{at}:shot' for at in times)
    actions = shots + ' 1060:+equal 1170:-equal 1240:esc'
    backdrop = [(x, y, 11, 16) for x in range(5, 12) for y in range(4, 9)]
    for word in ((106 << 4) | 4, (65 << 4) | 2, (68 << 4) | 2):
        cells = [(8, y, 10, word) for y in (4, 5, 6)]
        counts = []
        for shade in (0, 255):
            atlas = bytearray(b'VXT2' + bytes([255]) * 65536)
            atlas[4 + 16 * 16:4 + 17 * 16] = bytes([shade]) * 16
            asset.write_bytes(atlas)
            assert first_target(run(folder, scene(cells + backdrop), actions, env=env)) == position_word(8, 5, 10)
            counts.append(sum(row[59:70].count(b'1') for at in times
                              for row in (folder / f'{at:06}.pbm').read_bytes().splitlines()[2:][29:38]))
        if word >> 4 == 68:  # an opaque sign cannot reveal the changed wall
            assert counts[1] - counts[0] < 30, (word, counts)
        else:
            assert counts[1] > counts[0] + 32, (word, counts)


def hinges_and_panes(folder):
    """Checks door/gate state changes and both pane connection directions."""
    near, far = position_word(8, 5, 10), position_word(8, 5, 12)
    actions = '650:dy=16 850:+equal 1100:-equal 1250:esc'
    cases = (
        ([(8, 5, 10, 107 << 4)], 8.5, near),
        ([(8, 5, 10, (107 << 4) | 4)], 8.5, far),
        ([(8, 5, 10, (64 << 4) | 1), (8, 6, 10, (64 << 4) | 8)], 8.5, near),
        ([(8, 5, 10, (64 << 4) | 5), (8, 6, 10, (64 << 4) | 8)], 8.5, far),
        ([(8, 5, 10, 102 << 4), (7, 5, 10, 16)], 8.125, near),
        ([(8, 5, 10, 102 << 4), (9, 5, 10, 16)], 8.125, far),
        ([(8, 5, 10, 96 << 4)], 8.5, far),
        ([(8, 5, 10, (96 << 4) | 4)], 8.5, near),
    )
    for cells, x, expected in cases:
        data = scene([*cells, (8, 5, 12, 16)], player_x=x)
        target = first_target(run(folder, data, actions))
        assert target == expected, (cells, target, expected)


def gate_packets_and_walk(folder):
    """Checks the wire action, a server-side open update, and player collision."""
    gate, wall = position_word(8, 5, 10), position_word(8, 5, 12)
    block = 107 << 4
    closed = scene([(8, 5, 10, block), (8, 5, 12, 16)])
    change = packet(0x23, gate + varint(block | 4))
    actions = '260:dy=16 400:mouse2 900:+equal 1100:-equal 1250:esc'
    frames = run(folder, (closed, change), actions)
    click = next(f for f in frames if f.startswith(b'\x08' + gate))
    assert click[-3] == 8 and click[-2] in (6, 7) and click[-1] in (5, 6), click
    assert first_target(frames) == wall, first_target(frames)

    actions = '600:+w 1350:-w 1500:esc'
    for open_gate in (0, 4):
        data = scene([(8, 4, 10, block | open_gate)])
        frames = run(folder, data, actions)
        z = max(unpack_from('>ddd', f, 1)[2] for f in frames if f[0] == 6)
        assert (z > 11.0 if open_gate else z < 10.2), (open_gate, z)


def item_use_packets(folder):
    """Keeps eating in-air but sends a targeted placement for door items."""
    block = position_word(8, 5, 10)
    terrain = scene([(8, 5, 10, 16)])
    actions = '800:mouse2 1050:esc'
    for item, expected in ((324, block), (260, bytes([255]) * 8)):
        held_item = packet(0x2f, pack('>BhHBH', 0, 36, item, 1, 0) + b'\0')
        frames = run(folder, terrain + held_item, actions)
        click = next((f for f in frames if f[0] == 8), None)
        assert click is not None and click[1:9] == expected, (item, click)


def ladder_motion(folder):
    """Checks sustained climb and the effect of releasing forward."""
    wall = [(x, y, 11, 16) for x in range(7, 10) for y in range(4, 11)]
    ladder = [(8, y, 10, (65 << 4) | 2) for y in range(4, 10)]
    for want_climb in (False, True):
        frames = run(folder, scene(wall + (ladder if want_climb else [])),
                     '550:+w 1650:-w 2250:esc')
        heights = [unpack_from('>ddd', f, 1)[1] for f in frames if f[0] == 6]
        assert heights
        if want_climb:
            assert max(heights) > 4.6, heights
            assert heights[-1] < max(heights), heights
        else:
            assert max(heights) == 4.0, heights


def joined_chests(folder):
    """A join fills the inner gap only when both boxes are compatible."""
    lone = [(8, 5, 10, (54 << 4) | 2), (8, 5, 12, 16)]
    cases = (([], 12), ([(9, 5, 10, (54 << 4) | 2)], 10),
             ([(9, 5, 10, (146 << 4) | 2)], 12))
    for neighbor, z in cases:
        frames = run(folder, scene(lone + neighbor, player_x=8.96875),
                     '850:+equal 1100:-equal 1250:esc')
        assert first_target(frames) == position_word(8, 5, z), (neighbor, first_target(frames))


def rail_incline(folder):
    """A horizontal ray passes above a flat rail but hits the ascending one."""
    for meta, z in ((0, 12), (5, 10)):
        data = scene([(8, 5, 10, (66 << 4) | meta), (8, 5, 12, 16)])
        frames = run(folder, data, '850:+equal 1100:-equal 1250:esc')
        assert first_target(frames) == position_word(8, 5, z), (meta, first_target(frames))


def glass_shows_background(folder):
    """Glass reveals the wall behind it but the crosshair still hits glass."""
    asset = folder / 'usr/share/vox/terrain.vxt'
    asset.parent.mkdir(parents=True, exist_ok=True)
    env = {**os.environ, 'NNNIX_SIM_ROOT': str(folder)}
    glass = [(x, y, 10, 20 << 4) for x in range(4, 13) for y in range(4, 10)]
    wall = [(x, y, 11, 3 << 4) for x in range(4, 13) for y in range(4, 10)]
    data = scene(glass + wall)
    times = list(range(920, 1011, 10))
    actions = ' '.join(f'{at}:shot' for at in times) + ' 1080:+equal 1230:-equal 1300:esc'
    counts = []
    for tone in (0, 255):
        atlas = bytearray(4 + 256 * 16)
        atlas[:4] = b'VXT1'
        atlas[4 + 20 * 16:4 + 21 * 16] = bytes([255]) * 16
        atlas[4 + 3 * 16:4 + 4 * 16] = bytes([tone]) * 16
        asset.write_bytes(atlas)
        frames = run(folder, data, actions, block=20 << 4, env=env)
        assert first_target(frames) == position_word(8, 5, 10)
        count = 0
        for at in times:
            rows = (folder / f'{at:06}.pbm').read_bytes().splitlines()[2:]
            count += sum(row[47:81].count(b'1') for row in rows[21:40])
        counts.append(count)
    assert counts[0] > 50 and counts[1] > counts[0] + 100, counts
    for cells, blocked in ((glass, True), ([], False)):
        frames = run(folder, scene(cells), '550:+w 1280:-w 1400:esc')
        z = max(unpack_from('>ddd', f, 1)[2] for f in frames if f[0] == 6)
        assert (z < 9.71 if blocked else z > 10.5), (blocked, z)


def torch_target_and_collision(folder):
    """The torch is targetable but does not stop a walking player."""
    wall = (8, 5, 12, 16)
    torch = (8, 5, 10, (50 << 4) | 5)
    data = scene([torch, wall])
    frames = run(folder, data, '650:dy=16 850:+equal 1100:-equal 1250:esc')
    assert first_target(frames) == position_word(8, 5, 10), first_target(frames)
    frames = run(folder, scene([(8, 4, 10, torch[3])]), '550:+w 1280:-w 1400:esc')
    z = max(unpack_from('>ddd', f, 1)[2] for f in frames if f[0] == 6)
    assert z > 11.0, z


def power_circuit_packets(folder):
    """Checks a real-use packet, a server toggle, and aiming at floor wire."""
    pos = position_word(8, 5, 10)
    lever = (69 << 4) | 3
    scene_data = scene([(8, 5, 10, lever), (8, 5, 12, 16)])
    change = packet(0x23, pos + varint(lever | 8))
    frames = run(folder, (scene_data, change),
                 '400:mouse2 900:+equal 1100:-equal 1250:esc', block=lever | 8)
    assert any(f.startswith(b'\x08' + pos) for f in frames), frames
    assert first_target(frames) == pos, first_target(frames)
    wire = scene([(8, 4, 10, 16), (8, 5, 10, (55 << 4) | 15)])
    frames = run(folder, wire, '650:dy=45 850:+equal 1100:-equal 1250:esc')
    assert first_target(frames) == pos, first_target(frames)


def powered_pixels(folder, base, update, resolved):
    """A server-driven state update selects the powered asset in the LCD."""
    atlas = folder / 'usr/share/vox/terrain.vxt'
    atlas.parent.mkdir(parents=True, exist_ok=True)
    env = {**os.environ, 'NNNIX_SIM_ROOT': str(folder)}
    coords = [(x, 4, z) for z in range(9, 12) for x in range(4, 12)]
    data = scene([(*xyz, base) for xyz in coords])
    powers = b''.join(packet(0x23, position_word(*xyz) + varint(update)) for xyz in coords)
    before = range(355, 476, 12)
    after = range(920, 1041, 12)
    actions = '165:dy=111 ' + ' '.join(f'{at}:shot' for at in (*before, *after)) + ' 1190:esc'

    def count(shots, times):
        return sum(row[47:81].count(b'1') for at in times
                   for row in (shots / f'{at:06}.pbm').read_bytes().splitlines()[2:][21:40])

    # In two identical sessions, vary only the resolved tile. A fallback or
    # an unrelated tile cannot pass, even if the block update makes it brighter.
    totals = []
    for shade in (255, 0):
        tiles = bytearray(b'VXT2' + bytes([255]) * 65536)
        off = 4 + resolved * 16
        tiles[off:off + 16] = bytes([shade]) * 16
        atlas.write_bytes(tiles)
        with tempfile.TemporaryDirectory(dir=folder) as temp:
            shots = Path(temp)
            run(shots, (data, powers), actions, env=env)
            totals.append((count(shots, before), count(shots, after)))
    dark, light = totals
    assert abs(dark[0] - light[0]) < 100 and dark[1] > light[1] + 100, totals


def model_resource(folder):
    """Loads one complete table at start and falls back atomically if invalid."""
    path = folder / 'usr/share/vox/models.vxm'
    path.parent.mkdir(parents=True, exist_ok=True)
    env = {**os.environ, 'NNNIX_SIM_ROOT': str(folder), 'NNNIX_SIM_MODEL_IO': '1'}
    near, behind = position_word(8, 5, 10), position_word(8, 5, 12)
    world = scene([(8, 5, 10, (50 << 4) | 5), (8, 5, 12, 16)])
    actions = '650:dy=16 850:+equal 1100:-equal 1250:esc'
    override = compile_models(json.dumps({'torch_5': [[0, 0, 7], [3, 10, 9]]}))

    def aim(blob):
        path.write_bytes(blob)
        frames = run(folder, world, actions, block=(50 << 4) | 5, env=env)
        assert (folder / "model-io.txt").read_text() == "1 1\n"
        return first_target(frames)

    assert aim(compile_models()) == near
    assert aim(override) == behind
    # Even with a valid torch entry later, a single invalid earlier cuboid
    # rejects the table as a whole. Oversized files are likewise ignored.
    assert aim(override[:4] + b'\x21' + override[5:]) == behind
    assert aim(override[:4] + b'\x01' + override[5:]) == near
    assert aim(override + b'\0') == near


def slab_walk(folder):
    # Hold forward just long enough to step onto the lower slab, not off it.
    actions = '600:+w 1090:-w 1400:esc'
    block = 44 << 4
    data = scene([(8, 4, 10, block)])
    positions = [(unpack_from('>ddd', f, 1)) for f in run(folder, data, actions, block) if f[0] == 6]
    assert any(4.49 <= y <= 4.51 and z > 9.7 for _, y, z in positions), positions
    assert max(y for _, y, _ in positions) <= 4.51, positions


def shaped_steps(folder):
    """Stand exactly on the highest intersecting top, not a fixed half step."""
    def walk(cells, height, x=8.5, env=None, stop_before=None):
        frames = run(folder, scene(cells, player_x=x), '600:+w 1090:-w 1400:esc', env=env)
        path = [unpack_from('>ddd', f, 1) for f in frames if f[0] == 6]
        assert max(y for _, y, _ in path) == 4 + height / 16, path
        furthest = max(z for _, _, z in path)
        if stop_before is None:
            assert (furthest > 10) == (height != 0), path
        else:
            assert 10 < furthest < stop_before, path

    bed = (8, 4, 10, 26 << 4)
    walk([bed], 9)
    walk([(8, 4, 10, 171 << 4)], 1)                # no overshoot on a carpet
    walk([(7, 4, 10, 44 << 4), bed], 9, x=8)       # slab and bed across the same footprint
    walk([bed, (8, 6, 9, 16)], 0)                  # ceiling over the approach
    # Step onto its 2/16 platform, then stop before the central column.
    walk([(8, 4, 10, 117 << 4)], 2, stop_before=10.2)
    walk([(8, 4, 10, 118 << 4)], 0)                # cauldron rim isn't a step
    with tempfile.TemporaryDirectory(dir=folder) as tmp:
        model = Path(tmp) / 'usr/share/vox/models.vxm'
        model.parent.mkdir(parents=True)
        model.write_bytes(compile_models(json.dumps({'bed': [[0, 0, 0], [16, 10, 16]]})))
        walk([bed], 0, env={**os.environ, 'NNNIX_SIM_ROOT': tmp})  # 10/16 > 0.6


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


def teleport_column_identity(folder):
    """A long move cannot reuse an unrelated column occupying the same slot."""
    dx = 16384
    section = bytearray(8192)
    section[:2048] = b'\x30\0' * 1024
    pack_into('<H', section, 2 * (5 * 256 + 11 * 16 + 8), 16)
    destination = packet(0x21, pack('>ii?H', dx // 16, 0, True, 1)
                         + string(section + bytes(4096 + 256)))
    unload_old = packet(0x21, pack('>ii?H', 0, 0, True, 0) + string(b''))
    teleport = packet(8, pack('>dddffb', dx + 8.5, 4.0, 8.5, 0, 0, 0))
    initial = scene([(8, 5, 10, 16)])
    for executable in ('sim_vox', 'sim_voxdetail'):
        for terrain, expected in ((b'', None),
                                  (destination + unload_old, position_word(dx + 8, 5, 11))):
            # The old and new wall positions differ. The old column can also
            # unload after the new one arrives without evicting the destination.
            frames = run(folder, (initial, teleport + terrain),
                         '1200:+equal 1500:-equal 1630:esc', executable=executable)
            assert first_target(frames) == expected, (executable, first_target(frames), expected)


def reload_higher_section(folder):
    """Verifies coarse terrain and detail reload across two cached sections."""
    block = 44 << 4
    cells = [(x, 20, z, 16) for x in range(6, 11) for z in range(6, 13)]
    data = scene([*cells, (8, 22, 10, block), (8, 22, 11, 16)])
    jump = packet(8, pack('>dddffb', 8.5, 21.0, 8.5, 0, 0, 0))
    frames = run(folder, (data, jump), '1250:+equal 1550:-equal 1700:esc')
    assert first_target(frames) == position_word(8, 22, 11), first_target(frames)
    heights = [unpack_from('>d', f, 9)[0] for f in frames if f[0] == 6]
    assert 21.0 in heights and heights[-1] == 21.0, heights


def unload_drops_near_terrain(folder):
    """Checks that an unloaded overlapping server column is not still hittable."""
    data = scene([(8, 5, 10, 16)])
    unload = packet(0x21, pack('>ii?H', 0, 0, True, 0) + string(b''))
    frames = run(folder, (data, unload), '850:+equal 1100:-equal 1250:esc')
    assert first_target(frames) is None, frames


def atlas_pixels(folder, block_id=3, meta=None):
    """Checks that the LCD displays the selected atlas tile, not a fallback."""
    asset = folder / 'usr/share/vox/terrain.vxt'
    asset.parent.mkdir(parents=True, exist_ok=True)
    env = {**os.environ, 'NNNIX_SIM_ROOT': str(folder)}
    word = (block_id << 4) | (meta or 0)
    view = scene([(x, y, 11, word) for x in range(4, 13) for y in range(4, 10)])
    times = list(range(920, 1011, 10))
    actions = ' '.join(f'{at}:shot' for at in times) + ' 1140:esc'

    def dark_pixels(value):
        atlas = bytearray(4 + 16 * (256 if meta is None else 4096))
        atlas[:4] = b'VXT1' if meta is None else b'VXT2'
        index = block_id if meta is None else word
        atlas[4 + index * 16:4 + (index + 1) * 16] = bytes((value,)) * 16
        asset.write_bytes(atlas)
        run(folder, view, actions, env=env)
        count = 0
        for at in times:
            rows = (folder / f'{at:06}.pbm').read_bytes().splitlines()[2:]
            count += sum(row[47:81].count(b'1') for row in rows[21:40])
        return count

    # With geometry, packets and input identical, only the selected block texels
    # change. Sample multiple LCD phases, not one timing-sensitive PBM.
    dark = dark_pixels(255)
    light = dark_pixels(0)
    assert dark > light + 100, (dark, light)
    asset.write_bytes(b'VXT1' if meta is None else b'VXT2')  # Truncated file falls back without a crash.
    run(folder, view, '800:shot 900:esc', env=env)
    assert (folder / '000800.pbm').stat().st_size > 8192


if __name__ == '__main__':
    # Every case has its own folder, server and simulator, and mostly waits
    # for the simulated clock: run a few side by side.
    CASES = [
        (configured_endpoint,),
        (slab_targets,),
        (stairs_targets,),
        (outer_corner_target,),
        (fence_target_and_collision,),
        (cobble_wall,),
        (orientation_targets,),
        (cutout_backdrop,),
        (hinges_and_panes,),
        (gate_packets_and_walk,),
        (item_use_packets,),
        (ladder_motion,),
        (rail_incline,),
        (joined_chests,),
        (glass_shows_background,),
        (torch_target_and_collision,),
        (power_circuit_packets,),
        (powered_pixels, 55 << 4, (55 << 4) | 15, (55 << 4) | 15),
        (powered_pixels, 149 << 4, (149 << 4) | 8, 150 << 4),
        (model_resource,),
        (slab_walk,),
        (shaped_steps,),
        (reload_from_flash,),
        (teleport_column_identity,),
        (reload_higher_section,),
        (unload_drops_near_terrain,),
        (atlas_pixels,),
        (atlas_pixels, 45),  # bricks: demand-loaded, not a warm tile
        (atlas_pixels, 85),  # canonical texture for non-full fence geometry
        (atlas_pixels, 11),  # independent lava texture rather than water
        (atlas_pixels, 31, 1),  # ordinary tallgrass, not dead bush (31:0)
        (atlas_pixels, 59, 7),  # the shared crop uses mature wheat
        (atlas_pixels, 60, 7),  # wet farmland resolves to the canonical VXT2 state
        (atlas_pixels, 35, 11),  # VXT2 blue wool, not the base block tile
    ]

    def check(numbered):
        number, (case, *args) = numbered
        folder = Path(tmp) / f'{number:02}'
        folder.mkdir()
        case(folder, *args)

    with tempfile.TemporaryDirectory(prefix='vox-detail-') as tmp:
        with ThreadPoolExecutor(max_workers=4) as pool:
            list(pool.map(check, enumerate(CASES)))
    print('test_vox_detail_sim: slabs, straight/outer-corner stairs, fences, hinges, panes, ladder, rail slopes, chest joins, glass, redstone, Flash reload and atlas passed')
