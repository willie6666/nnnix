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

        # Click the legacy /usb source and its direct file (the first row,
        # with no parent or subfolder rows). Back from playback returns to
        # the folder; the next two Back actions leave folder and library.
        (folder / 'usb/nested').mkdir()
        (folder / 'usb/nested/unlisted.nnv').write_bytes(nnv([0], 0))
        run('180:dy=-56 280:mouse 420:dy=-56 520:mouse 680:shot '
            '800:mouse2 1000:enter 1180:shot 1250:mouse2 1450:mouse2 1650:mouse2')
        assert set(img(680)) == {'1' * 128}, 'the first row is not the direct USB video'
        assert set(img(1180)) == {'1' * 128}, 'Back from playback did not keep the folder open'
        assert not cfg.exists(), 'browsing alone changed defaults'

        # Add /home and its individual photo as separate sources.
        run('210:mouse 460:down 570:down 680:enter 830:enter 980:esc', launcher=False)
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

        # A fresh library prefers /usb/video, even when the USB root also has
        # playable files. Other extensions and nested video files stay out.
        cfg.unlink()
        (folder / 'usb/video').mkdir()
        (folder / 'usb/video/a-other.txt').touch()
        (folder / 'usb/video/a-dir').mkdir()
        (folder / 'usb/video/a-dir/a-movie.nnv').write_bytes(nnv([255], 0))
        (folder / 'usb/video/movie.NNV').write_bytes(nnv([0], 0))
        run('150:enter 300:enter 450:shot 600:mouse2 750:mouse2 900:mouse2')
        assert set(img(450)) == {'0' * 128}, 'fresh library did not select the direct /usb/video movie'
        assert not cfg.exists()

        # The chosen folder is a default only: existing links still win.
        cfg.write_text('/usb\n')
        run('150:enter 300:enter 430:shot 500:mouse2 680:mouse2 850:mouse2')
        assert set(img(430)) == {'1' * 128}, 'saved USB root link was overridden by default'


        # A gray still keeps scanning while waiting in the same UI, without
        # another decode; the mid-gray area actually changes phase.
        gray = folder / 'home/gray.nnv'
        gray.write_bytes(struct.pack('<4sHHHHBBH', b'NNV2', 128, 64, 1, 0, 0, 0, 0)
                         + struct.pack('<BH', 0, 2048) + bytes([255]) * 1024 + bytes(1024))
        cfg.write_text('/home/gray.nnv\n')
        run('150:enter 350:shot 361:shot 372:shot 390:shot 480:mouse2 620:mouse2')
        scan = [''.join(img(t)) for t in (350, 361, 372, 390)]
        assert all(1000 < phase.count('1') < 5000 for phase in scan), 'gray still left the playback screen'
        assert len(set(scan)) > 1, 'gray still stopped updating its display'
    print('test_video_browser: mouse playback/back, folder and file links, unlink without deletion passed')


if __name__ == '__main__':
    main()
