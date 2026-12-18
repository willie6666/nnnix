#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Check the exact outgoing attack pose and behavior of a failed pose write."""
import os
from pathlib import Path
from struct import unpack_from
import tempfile

from test_vox_client import run, varint
from test_vox_detail_sim import scene
from test_vox_mob_sim import COW, spawn


def main(root):
    # The mouse turns and pitches in the same input batch as the click.
    # Player is stationary at fractional world coordinates to check all three
    # doubles as well as both floats. No ordinary move write between the
    # initial server teleport ACK and the attack's pose write (idle < 1 s).
    player = (8.25, 4.0, 8.625)
    stream = scene([], player_x=player[0], player_z=player[2]) + spawn(x=8, y=4, z=11)
    steps = '760:dx=16 760:dy=32 760:+mouse 761:-mouse 940:esc'
    attack = bytes([2]) + varint(COW) + bytes([1])

    def play(name, fault=False):
        folder = root / name
        folder.mkdir()
        env = {**os.environ, 'NNNIX_SIM_ROOT': str(folder)}
        if fault:
            env['NNNIX_SIM_VOX_FAIL_POSE_WRITE'] = '2'
        else:
            env.pop('NNNIX_SIM_VOX_FAIL_POSE_WRITE', None)
        return run(folder, stream, steps, executable='sim_voxmob', env=env,
                   expected_rc=1 if fault else 0)

    normal = play('current_pose')
    assert normal.count(attack) == 1, normal
    action = normal.index(attack)
    assert action > 1 and normal[action-1][0] == 6, normal
    pose = unpack_from('>dddffB', normal[action-1], 1)
    # 16 * 96 and 32 * 64 respectively, with 65536 units to a turn.
    assert pose == (*player, 8.4375, 11.25, 1), pose

    failed = play('failed_pose', fault=True)
    # Still receives the initial server teleport ACK, but it must not receive
    # an attack after the second pose write returned an error.
    assert failed == normal[:action-1], failed
    print('voxmob: exact current attack pose and failed pose write verified')


if __name__ == '__main__':
    with tempfile.TemporaryDirectory(prefix='voxmob-transport-') as tmp:
        main(Path(tmp))
