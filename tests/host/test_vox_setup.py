#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Run the setup form and actual shared textinput; check detached handoff."""
import subprocess
import tempfile
from pathlib import Path

from test_vox_client import ROOT


def main(folder):
    (folder / 'home').mkdir()
    (folder / 'home/.vox-server').write_text('172.31.252.1 25565')
    (folder / 'home/.vox-name').write_text('Alex')
    sim = [str(ROOT / 'build/host/sim_voxsetup'), '-o', str(folder)]

    def run(steps, *args):
        r = subprocess.run([*sim, *steps.split(), '--', *args], capture_output=True, timeout=5)
        assert r.returncode == 0, (r.stdout, r.stderr)
        return r.stderr

    # Enter edits the selected player field. The game simulator runs the
    # real textinput child while the form clients have released their FDs.
    out = run('90:down 180:down 270:enter 420:7 550:enter 700:down 810:enter')
    assert b'editor -t Player name 16' in out, out
    assert b'launch /bin/voxmob 172.31.252.1 25565 Alex7' in out, out
    assert (folder / 'home/.vox-name').read_text() == 'Alex7'
    # Cancelling an editor and then the form does not launch or write.
    out = run('95:enter 280:esc 500:esc')
    assert b'editor -i Server IPv4 15' in out and b'launch ' not in out, out
    assert (folder / 'home/.vox-name').read_text() == 'Alex7'
    assert b'launch /bin/voxmob 192.0.2.1 12345 Tell' in run('', '192.0.2.1', '12345', 'Tell')
    assert not any((folder / 'home').glob('*-tmp'))
    print('Vox setup: actual shared textinput, cancellation, save and detached launch passed')


if __name__ == '__main__':
    with tempfile.TemporaryDirectory(prefix='voxsetup-') as d:
        main(Path(d))
