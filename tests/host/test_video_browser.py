# SPDX-License-Identifier: GPL-3.0-or-later
"""Exercise the launcher Video Player, real generic picker and NNV decoder."""
import os
import struct
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SIM = ROOT / 'build/host/sim_play'


def nnv(frames, frame_ms):
    return (struct.pack('<4sHHHHBBH', b'NNV1', 128, 64, len(frames), frame_ms, 0, 0, 0) +
            b''.join(struct.pack('<BH', 0, 1024) + bytes([v]) * 1024 for v in frames))


def main():
    with tempfile.TemporaryDirectory() as work:
        folder = Path(work)
        for name in ('etc', 'home', 'usb'):
            (folder / name).mkdir()
        cfg = folder / 'etc/video'
        film = folder / 'usb/clip.nnv'
        film.write_bytes(nnv([255, 0, 255], 500))
        photo = folder / 'home/photo.NNV'
        photo.write_bytes(nnv([255], 0))

        def run(steps, launcher=True, **extra):
            args = [SIM, '-o', folder, *steps.split(), '--']
            env = dict(os.environ, NNNIX_SIM_ROOT=work, **extra)
            if launcher:
                env['NNNIX_SIM_VIDEO_LAUNCHER'] = '1'
            else:
                args += ['--library']
            p = subprocess.run(args, env=env, capture_output=True, timeout=6)
            assert p.returncode == 0, (args, p.stdout, p.stderr)

        def img(at):
            return (folder / f'{at:06d}.pbm').read_text().splitlines()[2:]

        # Click /usb, then its file, then right-click before the second frame.
        # The screenshot returns to the source menu; a second right-click exits.
        run('180:dy=-56 280:mouse 420:dy=-16 520:mouse 680:shot 800:mouse2 980:shot 1150:mouse2')
        assert set(img(680)) == {'1' * 128}, 'USB NNV was not decoded after mouse open'
        assert set(img(980)) != {'1' * 128}, 'mouse Back did not return to the library'
        assert not cfg.exists(), 'browsing alone changed defaults'

        # Add /home and its individual photo as separate sources.
        run('180:down 300:enter 460:down 570:down 680:enter 830:enter 980:esc', launcher=False)
        assert cfg.read_text() == '/usb\n/home\n'
        run('180:down 280:down 400:enter 570:down 680:down 800:enter '
            '960:down 1080:down 1200:enter 1380:esc')
        assert cfg.read_text() == '/usb\n/home\n/home/photo.NNV\n'

        # Mouse opens a saved still, cancels it, then removes the link using
        # the row's DEL strip. The photo remains byte-for-byte unchanged.
        run('150:dy=16 260:mouse 440:shot 550:mouse2 700:dx=120 780:dx=100 '
            '840:dy=16 900:mouse 1060:mouse 1220:mouse2')
        assert set(img(440)) == {'1' * 128}, 'saved still did not open with mouse'
        assert cfg.read_text() == '/usb\n/home\n', cfg.read_bytes()
        assert photo.read_bytes() == nnv([255], 0)
        assert film.read_bytes() == nnv([255, 0, 255], 500)
        # A failed atomic save preserves the on-disk library and media.
        run('150:down 260:left 400:enter 560:esc', NNNIX_SIM_NO_VIDEO_RENAME='1')
        assert cfg.read_text() == '/usb\n/home\n'
        assert list(cfg.parent.iterdir()) == [cfg]
    print('test_video_browser: mouse playback/back, folder and file links, unlink without deletion passed')


if __name__ == '__main__':
    main()
