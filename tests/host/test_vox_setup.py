#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Run the setup form and actual shared textinput; check what is saved and
the detached handoff to vox."""
import os
import subprocess
import tempfile
from pathlib import Path

from test_vox_client import ROOT


class Form:
    def __init__(self, folder):
        self.folder = folder
        self.home = folder / 'home'
        self.home.mkdir()

    def run(self, steps, *args, **env):
        sim = [str(ROOT / 'build/host/sim_voxsetup'), '-o', str(self.folder)]
        env = dict(os.environ, NNNIX_SIM_ROOT=str(self.folder), **env)
        r = subprocess.run([*sim, *steps.split(), '--', *args], env=env, capture_output=True, timeout=8)
        assert r.returncode == 0, (r.stdout, r.stderr)
        assert not any(self.home.glob('*-tmp')), 'staging file left'
        return r.stderr

    def saved(self):
        return [(self.home / name).read_text() if (self.home / name).exists() else None
                for name in ('.vox-server', '.vox-name')]

    def rows(self, when, first, last):
        return (self.folder / f'{when:06}.pbm').read_text().splitlines()[2 + first:2 + last]


def keys(at, values):
    return ' '.join(f'{at + 80*i}:{k}' for i, k in enumerate(values))


def editing(folder):
    form = Form(folder)
    (form.home / '.vox-server').write_text('172.31.252.1 25565')
    (form.home / '.vox-name').write_text('Alex')
    # Enter edits the selected player field. The game simulator runs the
    # real textinput child while the form clients have released their FDs.
    out = form.run('90:down 180:down 270:enter 420:7 550:enter 700:down 810:enter')
    assert b'editor -t Player name 16' in out, out
    assert b'launch /bin/vox 172.31.252.1 25565 Alex7' in out, out
    assert form.saved() == ['172.31.252.1 25565', 'Alex7']
    # Cancelling an editor and then the form does not launch or write.
    out = form.run('95:enter 280:esc 500:esc')
    assert b'editor -i Server IPv4 15' in out and b'launch ' not in out, out
    assert form.saved() == ['172.31.252.1 25565', 'Alex7']
    # The keypad selects, wraps from the first line to CONNECT, and confirms.
    out = form.run('100:pad2 300:pad5')
    assert b'launch /bin/vox 172.31.252.1 25565 Alex7' in out, out
    assert b'launch /bin/vox 192.0.2.1 12345 Tell' in form.run('', '192.0.2.1', '12345', 'Tell')


def defaults_and_validation(folder):
    form = Form(folder)
    # Nothing is set: CONNECT asks for the address first, and saves nothing.
    out = form.run('100:up 200:enter 400:shot 500:esc')
    assert b'launch ' not in out and form.saved() == [None, None], out
    # Type one. The port and the name have defaults.
    out = form.run(keys(100, ['enter', *'127', 'dot', '0', 'dot', '0', 'dot', '1', 'enter']) +
                   ' ' + keys(1200, ['up', 'enter']))
    assert b'launch /bin/vox 127.0.0.1 25565 nnnix' in out, out
    assert form.saved() == ['127.0.0.1 25565', 'nnnix']
    # /etc/vox only fills in what was never saved.
    conf = folder / 'vox.conf'
    conf.write_text('192.0.2.9 1234 willow\n')
    assert b'launch /bin/vox 127.0.0.1 25565 nnnix' in form.run('100:up 200:enter')
    (form.home / '.vox-server').unlink()
    (form.home / '.vox-name').unlink()
    assert b'launch /bin/vox 192.0.2.9 1234 willow' in form.run('100:up 200:enter')
    # Damaged settings fall back to it as well, one value at a time.
    (form.home / '.vox-server').write_bytes(b'127.0.')
    assert b'launch /bin/vox 192.0.2.9 1234 willow' in form.run('100:up 200:enter')
    (form.home / '.vox-server').write_bytes(b'127.0.0.1 65536')
    assert b'launch /bin/vox 127.0.0.1 1234 willow' in form.run('100:up 200:enter')
    assert conf.read_text() == '192.0.2.9 1234 willow\n'


def errors(folder):
    form = Form(folder)
    (form.home / '.vox-server').write_text('127.0.0.1 25565')
    # A failed save is shown, keeps the old settings and does not start vox.
    out = form.run('60:shot 100:up 200:enter 400:shot 500:esc', NNNIX_SIM_NO_VOX_RENAME='1')
    assert b'launch ' not in out and form.saved() == ['127.0.0.1 25565', None], out
    assert form.rows(60, 54, 62) != form.rows(400, 54, 62), 'no message'
    # Neither does an editor that cannot start.
    out = form.run('60:shot 100:enter 400:shot 500:esc', NNNIX_SIM_NO_TEXTINPUT='1')
    assert b'launch ' not in out and form.rows(60, 54, 62) != form.rows(400, 54, 62), out


def old_caches(folder):
    form = Form(folder)
    (form.home / '.vox-server').write_text('127.0.0.1 25565')
    for name in ('.vox-v2', '.vox-detail'):
        (form.home / name).mkdir()
        for file in [chr(c) for c in range(ord('0'), ord('o') + 1)] + ['rx', 'new']:
            (form.home / name / file).write_bytes(b'old')
    (form.home / '.vox-detail/mine').write_text('not a cache file')
    assert b'launch ' not in form.run('100:esc')             # only once a game starts
    assert (form.home / '.vox-v2/0').exists()
    assert b'launch /bin/vox' in form.run('100:up 200:enter')
    assert not (form.home / '.vox-v2').exists()
    assert [f.name for f in (form.home / '.vox-detail').iterdir()] == ['mine']
    assert form.saved() == ['127.0.0.1 25565', 'nnnix']


if __name__ == '__main__':
    for case in (editing, defaults_and_validation, errors, old_caches):
        with tempfile.TemporaryDirectory(prefix='voxsetup-') as d:
            case(Path(d))
    print('Vox setup: actual shared textinput, cancellation, defaults, validation, save errors, '
          'old caches and detached launch passed')
