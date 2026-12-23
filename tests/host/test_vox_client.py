#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Exercise the complete Vox UI and protocol over an isolated loopback socket."""
import os
import re
import socket
import subprocess
import sys
import tempfile
import time
from pathlib import Path
from struct import pack, unpack_from

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / 'tools'))
from mcprobe import Buf, packet, position_word, string, varint  # noqa: E402


def join(step=False):
    stream = packet(2, string('0' * 36) + string('vox'))
    stream += packet(1, pack('>iBbBB', 1, 0, 0, 1, 4) + string('flat') + b'\0')
    stream += packet(8, pack('>dddffb', 8.5, 4, 8.5, 0, 0, 0))
    blocks = bytearray(8192)
    blocks[:2048] = b'\x30\0' * 1024
    if step:
        blocks[2 * (4 * 256 + 10 * 16 + 8)] = 16  # a step at the feet, two free above
    else:
        blocks[2 * (5 * 256 + 10 * 16 + 8)] = 16  # target at eye height
    stream += packet(0x21, pack('>ii?H', 0, 0, True, 1) + string(bytes(blocks) + bytes(4352)))
    stream += packet(6, pack('>fBf', 8.25, 7, 1))
    slots = [b'\xff\xff'] * 45
    # Skip an NBT compound with a long name and a list of compounds before the apple.
    tag = b'\x0a\0\0\x08\0\x04Name' + pack('>H', 400) + b'a' * 400
    tag += b'\x09\0\x04ench\x0a\0\0\0\x01\x02\0\x02id\0\1\0\0'
    slots[5] = pack('>HBH', 298, 1, 0) + tag
    slots[9] = pack('>HBHB', 260, 5, 0, 0)
    slots[37] = pack('>HBHB', 5, 12, 0, 0)
    stream += packet(0x30, pack('>BH', 0, 45) + b''.join(slots))
    stream += packet(2, string('{"extra":[{"text":"Hello world"}],"text":""}') + b'\0')
    return stream


def run(folder, data, steps, block=3 << 4, ack=False, setup=None, env=None, executable="sim_vox",
        *, expected_rc=0):
    with socket.socket() as server:
        server.bind(('127.0.0.1', 0))
        server.settimeout(5)
        server.listen(1)
        port = server.getsockname()[1]
        game_args = ['127.0.0.1', str(port), 'vox']
        if setup:
            steps, game_args, name = setup(port)
        args = [str(ROOT / 'build/host' / executable), '-o', str(folder), *steps.split(), '--', *game_args]
        proc = subprocess.Popen(args, stdout=subprocess.PIPE, env=env)
        try:
            conn, _ = server.accept()
            with conn:
                conn.settimeout(6)
                assert conn.recv(1, socket.MSG_PEEK)  # wait for the handshake
                if isinstance(data, tuple):
                    conn.sendall(data[0])
                    time.sleep(0.55)
                    conn.sendall(data[1])
                else:
                    conn.sendall(data)
                wire = bytearray()
                done = 0
                while part := conn.recv(4096):
                    wire.extend(part)
                    # Answer a dig abort (0x07 status 1) as the server does:
                    # with the block there, BLOCK wherever it is (dirt: 0.75 s
                    # to mine by hand).
                    while done < len(wire) and done + 1 + wire[done] <= len(wire):
                        frame = bytes(wire[done + 1:done + 1 + wire[done]])
                        done += 1 + wire[done]
                        if frame[:2] == b'\x07\x01':
                            conn.sendall(packet(0x23, frame[2:10] + varint(block)))
                        # ACK: accept every click, as the server does.
                        if ack and frame[:1] == b'\x0e':
                            conn.sendall(packet(0x32, frame[1:2] + frame[5:7] + b'\x01'))
            output = proc.communicate(timeout=3)[0]
            assert proc.returncode == expected_rc, output
        finally:
            if proc.poll() is None:
                proc.kill()
                proc.wait()
    buf = Buf(wire)
    frames = []
    while buf.i < len(wire):
        frames.append(bytes(buf.take(buf.varint())))
    if setup:
        assert frames[:2] == [b'\0' + varint(47) + string('127.0.0.1') + pack('>HB', port, 2),
                              b'\0' + string(name)], frames[:2]
    return frames[2:]   # handshake and login


def server_form(folder):
    conf = folder / 'vox.conf'
    sim = [str(ROOT / 'build/host/sim_vox'), '-o', str(folder)]

    def keys(at, values):
        return ' '.join(f'{at + 80*i}:{k}' for i, k in enumerate(values))

    def keyboard(port):
        # No config. Attempt an invalid IPv4, then fix the last octet.
        # Tab to the port, replace its default, and confirm.
        steps = keys(100, ['enter', '1', 'a', '2', '7', 'dot', '0', 'dot', '0', 'dot', '9', '9', '9', 'enter',
                           'bs', 'bs', 'bs', '1', 'enter', 'tab', 'enter', *(['bs'] * 5), 'dot', 'q', *str(port), 'enter', 'tab', 'enter'])
        return steps + ' 4000:esc', [], 'nnnix'

    assert run(folder, join(), '', setup=keyboard)
    (folder / 'home/.vox-server').unlink()       # exercise the config-only prefill below

    def keypad(at, commands):
        steps = []
        for cmd in commands:
            k = cmd[-1]
            if cmd.startswith('hold'):
                steps.extend((f'{at}:+pad{k}', f'{at + 550}:-pad{k}'))
                at += 670
            else:
                steps.append(f'{at}:pad{k}')
                at += 90
        return ' '.join(steps), at

    def pad(port):
        # No valid configured IP: type the entire address from the board pad,
        # select the port, deliberately correct its last digit and connect.
        p = str(port)
        conf.write_text(f'bad {p[:-1]}{(int(p[-1]) + 1) % 10} willow\n')
        commands = ['3', '1', '2', '7', 'hold3', 'hold2', 'hold3', 'hold2', 'hold3', '1',
                    'hold1', '5', '8', '5', 'hold1', '2', '1', p[-1] if p[-1] != '0' else 'hold2', 'hold1', '5', '8', '5']
        steps, end = keypad(100, commands)
        return steps + f' {end + 1000}:esc', [], 'willow'

    assert run(folder, join(), '', setup=pad)

    def automatic(port):
        conf.write_text(f'127.0.0.1\t{port} willow\r\n')
        return '', ['-a', '1'], 'willow'

    assert run(folder, join(), '', setup=automatic)

    def no_connect(steps, args, rc=0):
        result = subprocess.run([*sim, *steps.split(), '--', *args], capture_output=True, timeout=3)
        assert result.returncode == rc, (result.stdout, result.stderr)

    # A prefill never connects unless the user confirms. Invalid ports,
    # including an overlong number whose prefix is valid, stay in the form.
    with socket.socket() as server:
        server.bind(('127.0.0.1', 0))
        server.listen()
        server.setblocking(False)
        p = server.getsockname()[1]
        before = f'127.0.0.1 {p} willow\n'
        conf.write_text(before)
        cancel, _ = keypad(130, ['hold1', '9'])
        no_connect('100:shot ' + cancel, [])
        rest = keys(160, [*(['bs'] * len(str(p))), '0', 'enter', 'bs',
                          '6', '5', '5', '3', '6', 'enter', *(['bs'] * 5), '1', '2', '3', '4', '5', '6', 'enter'])
        no_connect('60:up 100:enter ' + rest + ' 2600:shot 2700:esc 2800:esc', [])
        try:
            server.accept()[0].close()
        except BlockingIOError:
            pass
        else:
            raise AssertionError('socket opened before a valid confirmation')
        assert conf.read_text() == before
        assert (folder / '000100.pbm').read_bytes() != (folder / '002600.pbm').read_bytes()

    # A digit opens the field editor without modifying it. Cancelling a
    # typed change restores exactly the original displayed IP and port.
    no_connect('100:shot 200:dy=-24 230:shot 280:+pad7 310:-pad7 410:shot 450:pad4 580:shot '
               '650:esc 740:shot 840:esc', [])
    rows = [(folder / f'{ms:06}.pbm').read_text().splitlines()[2:]
            for ms in (100, 230, 410, 580, 740)]
    assert rows[0][7].count('1') > 100, 'missing inverse title strip'
    assert rows[1][:8] != rows[2][:8], 'digit did not open another screen'
    assert rows[2][8:22] != rows[3][8:22], 'the draft did not change'
    assert rows[1][8:24] == rows[4][8:24], 'cancellation changed a field'
    no_connect('100:shot 200:dy=-24 260:mouse 410:shot 460:esc 600:esc', [])
    mouse = (folder / '000410.pbm').read_text().splitlines()[2:]
    assert mouse[8:22] == rows[2][8:22], 'opening with a number inserted it into the draft'

    no_connect('200:dy=-24 260:+mouse 261:-mouse 410:shot 460:esc 600:esc', [])
    tap = (folder / '000410.pbm').read_text().splitlines()[2:]
    assert tap[:22] == mouse[:22], 'batched mouse press/release lost the click'

    conf.unlink()
    no_connect('', ['-a', '1'], 2)
    for port in ('0', '65536', '12xyz'):
        no_connect('', ['127.0.0.1', port], 2)


def expect_status(folder, when, text):
    # The menu status is centered on LCD page 3; verify its rendered glyphs.
    table = (ROOT / 'drivers/font3x5.c').read_text()
    glyphs = [int(x, 16) for x in re.findall(r'0x[0-9a-f]+', table.split('{', 1)[1])]
    assert len(glyphs) == 96
    rows = (folder / f'{when:06}.pbm').read_text().splitlines()[2:]
    left = (129 - 4*len(text)) // 2
    for y in range(5):
        line = ''.join(str(glyphs[ord(c)-32] >> (x*5+y) & 1) for c in text for x in range(4))
        assert rows[25+y] == '0'*left + line + '0'*(128-left-len(line)), (text, rows[25+y])


def remembered_endpoint(folder):
    conf = folder / 'vox.conf'
    saved = folder / 'home/.vox-server'
    staging = saved.with_name('.vox-tmp')
    sim = [str(ROOT / 'build/host/sim_vox'), '-o', str(folder)]

    def run_form(steps, args=(), env=None, rc=0):
        result = subprocess.run([*sim, *steps.split(), '--', *args], env=env,
                                capture_output=True, timeout=4)
        assert result.returncode == rc, (result.stdout, result.stderr)

    def enter_port(port, existing='25565'):
        keys = ['up', 'enter', *(['bs'] * len(existing)), *str(port), 'enter', 'down', 'enter']
        return ' '.join(f'{200 + i*80}:{key}' for i, key in enumerate(keys))

    def page(when):
        return (folder / f'{when:06}.pbm').read_text().splitlines()[10:26]

    with socket.socket() as closed, socket.socket() as other:
        closed.bind(('127.0.0.1', 0))
        other.bind(('127.0.0.1', 0))
        port, new = closed.getsockname()[1], other.getsockname()[1]
        if sys.platform == 'darwin':   # a bound, non-listening port stalls on macOS
            closed.close()
            other.close()
        conf.write_text('127.0.0.1 25565 willow\n')
        run_form(enter_port(port) + ' 1700:shot 1800:esc')
        expect_status(folder, 1700, 'Check server IP/port')
        value = f'127.0.0.1 {port}\n'.encode()
        assert saved.read_bytes() == value and not staging.exists()
        old = saved.stat()
        conf.write_text(f'127.0.0.2 {new} willow\n')       # defaults must not override saved endpoint
        run_form('100:shot 200:enter 400:shot 500:esc')
        expect_status(folder, 400, 'Check server IP/port')
        assert saved.stat().st_ino == old.st_ino and saved.stat().st_mtime_ns == old.st_mtime_ns
        assert page(100) == page(1700), 'next form did not prefill the last submitted endpoint'

        run_form('100:up 160:enter 200:bs 300:esc 450:esc')
        run_form('100:up 200:2 260:2 300:enter 500:esc 600:esc')
        run_form('', ['127.0.0.1', str(new)], rc=1)
        assert saved.read_bytes() == value and saved.stat().st_mtime_ns == old.st_mtime_ns

        env = dict(os.environ, NNNIX_SIM_NO_VOX_RENAME='1')
        run_form(enter_port(new, str(port)) + ' 1700:shot 1800:esc', env=env)
        expect_status(folder, 1700, 'Check server IP/port')  # storage error still allows dialing
        assert saved.read_bytes() == value and not staging.exists()

        remembered = page(100)
        saved.write_bytes(b'127.0.')   # incomplete state; display /etc/vox defaults
        run_form('600:shot 700:esc')
        assert page(600) != remembered and saved.read_bytes() == b'127.0.'


def retry_connection(folder):
    conf = folder / 'vox.conf'
    sim = [str(ROOT / 'build/host/sim_vox'), '-o', str(folder)]
    # Bound without listening: a deterministic quick TCP failure on loopback.
    with socket.socket() as closed:
        closed.bind(('127.0.0.1', 0))
        bad_port = str(closed.getsockname()[1])
        if sys.platform == 'darwin':
            closed.close()
        conf.write_text(f'127.0.0.1 {bad_port} willow\n')

        def repair(port):
            edits = ['up', 'enter', *(['bs'] * len(bad_port)), *str(port), 'enter', 'down', 'enter']
            steps = '100:shot 200:enter 320:shot ' + ' '.join(f'{440 + 80*i}:{k}' for i, k in enumerate(edits))
            return steps + ' 2200:esc', [], 'willow'

        assert run(folder, join(), '', setup=repair)
        expect_status(folder, 320, 'Check server IP/port')
        original = (folder / '000100.pbm').read_text().splitlines()
        retried = (folder / '000320.pbm').read_text().splitlines()
        assert original[10:26] == retried[10:26]   # IP and port untouched

        def fail(env_key, steps):
            got = subprocess.run([*sim, *steps.split()], env=dict(os.environ, **{env_key: '1'}),
                                 capture_output=True, timeout=8)
            assert got.returncode == 0, (got.stdout, got.stderr)

        fail('NNNIX_SIM_LINK_DOWN', '200:enter 320:shot 400:+pad1 950:-pad1 1050:pad9')
        expect_status(folder, 320, 'No Ethernet link')
        fail('NNNIX_SIM_TCP_STALL', '200:enter 5400:shot 5550:esc')
        expect_status(folder, 5400, 'TCP timed out')
        fail('NNNIX_SIM_TCP_STALL', '200:enter 350:pad1 460:shot 550:esc')
        expect_status(folder, 460, 'Cancelled')


def workspace_oom(folder):
    sim = [str(ROOT / 'build/host/sim_vox'), '-o', str(folder)]
    env = dict(os.environ, NNNIX_SIM_NO_ALLOC='1')
    # The menu/form is available even when no workspace can be reserved.
    cancelled = subprocess.run([*sim, '100:shot', '200:esc'], env=env, capture_output=True, timeout=3)
    assert cancelled.returncode == 0 and (folder / '000100.pbm').exists(), cancelled.stdout
    # The actual socket connects, but Vox must close it without sending a
    # handshake when allocation fails. Thus callbacks can never see NULL.
    with socket.socket() as server:
        server.bind(('127.0.0.1', 0))
        server.listen()
        server.settimeout(3)
        args = [*sim, '--', '127.0.0.1', str(server.getsockname()[1])]
        with subprocess.Popen(args, env=env, stdout=subprocess.PIPE) as proc:
            try:
                conn, _ = server.accept()
                with conn:
                    conn.settimeout(3)
                    assert conn.recv(1) == b''
                out, _ = proc.communicate(timeout=3)
                assert proc.returncode == 1 and b'not enough RAM for the view' in out, out
            finally:
                if proc.poll() is None:
                    proc.kill()

        (folder / 'vox.conf').write_text(f'127.0.0.1 {server.getsockname()[1]}\n')
        with subprocess.Popen([*sim, '200:enter', '350:shot', '450:esc'], env=env, stdout=subprocess.PIPE) as proc:
            try:
                conn, _ = server.accept()
                with conn:
                    conn.settimeout(3)
                    assert conn.recv(1) == b''
                out, _ = proc.communicate(timeout=3)
                assert proc.returncode == 0, out
                expect_status(folder, 350, 'not enough RAM for the view')
            finally:
                if proc.poll() is None:
                    proc.kill()


def main():
    with tempfile.TemporaryDirectory() as path:
        remembered_endpoint(Path(path))
    with tempfile.TemporaryDirectory() as path:
        retry_connection(Path(path))
    with tempfile.TemporaryDirectory() as path:
        workspace_oom(Path(path))
    with tempfile.TemporaryDirectory() as path:
        server_form(Path(path))
    with tempfile.TemporaryDirectory() as path:
        folder = Path(path)
        # ACK the actual click, instead of guessing its time from wall clock.
        frames = run(folder, join(),
                     '180:2 270:pad7 370:shot 430:pad1 610:pad7 670:pad1 '
                     '710:t 780:q 820:space 870:w 920:bs 980:a 1060:shot '
                     '1140:enter 1240:shot 1320:+equal 2350:-equal 2500:esc', ack=True)
        assert (folder / 'seg.txt').read_bytes() == b'0907'
        assert b'\x09\x00\x01' in frames
        assert b'\x0e' + pack('>BhBhBh', 0, 9, 1, 1, 2, -1) in frames
        assert b'\1' + string('q a') in frames, frames
        assert any(f.startswith(b'\x08' + b'\xff'*9 + pack('>HBHB', 260, 5, 0, 0)) for f in frames)
        assert not any(f.startswith(b'\x10') for f in frames)
        # Abort (asks what the block is), start, done once dirt is mined.
        assert [f[1] for f in frames if f[0] == 7][:3] == [1, 0, 2]
        assert (folder / 'led.bin').read_bytes()[:2] == bytes([750 // 64 + 1, 0])
        assert len({p.read_bytes() for p in folder.glob('*.pbm')}) == 3
        # A server update must refresh the cached belt even without input.
        # The selected slot is black in every gray phase, with a white icon.
        stone = packet(0x2f, pack('>BhHBHB', 0, 36, 1, 3, 0, 0))
        run(folder, (join(), stone), '250:shot 850:shot 950:esc')
        for t, icon in [(250, [0] * 5), (850, [126, 66, 74, 66, 126])]:
            rows = (folder / f'{t:06}.pbm').read_text().splitlines()[2:]
            assert [sum((rows[56+y][x] == '0') << y for y in range(7))
                    for x in range(1, 6)] == icon
        # Down and up can both arrive between frames. Each tap must reach
        # the correct action once, including right-click splits in the pack.
        frames = run(folder, join(), '250:+mouse 250:-mouse 410:+mouse2 410:-mouse2 '
                     '540:pad7 660:+mouse2 660:-mouse2 800:q', ack=True)
        assert sum(f[:2] == b'\x07\x00' for f in frames) == 1
        assert sum(f[0] == 8 for f in frames) == 1
        assert [f[4] for f in frames if f[0] == 0x0e] == [1]
        death = packet(6, pack('>fBf', 0, 4, 0))
        reject = packet(0x32, pack('>BhB', 0, 42, 0))
        frames = run(folder, join() + reject + death, '200:space 410:esc')
        assert (folder / 'seg.txt').read_bytes() == b'0004'
        assert b'\x16\0' in frames and b'\x0f\0\0\x2a\1' in frames
        # A death screen alone contributes no 3D frames.
        run(folder, join() + death, '330:esc')
        report = (folder / 'home/vox.log').read_text().splitlines()
        assert '0 frames,' in report[-2] and '0.0 FPS' in report[-2], report
        assert 'ms avg 0 max 0 draw 0' in report[-1], report
        # The column header precedes the blocks by several simulation ticks.
        # During this gap gravity must not carry the player through missing ground.
        data = join()
        frames = run(folder, (data[:200], data[200:]), '1000:esc')
        heights = [unpack_from('>d', f, 9)[0] for f in frames if f[0] == 6]
        assert heights and all(y == 4 for y in heights), heights
        # No jumping by itself: not into a block at head height, nor onto a
        # step a block high, which takes a jump. A bottom slab vox walks onto
        # (the server says what the block is). A and D step aside.
        def heights(*args):
            return [unpack_from('>d', f, 9)[0] for f in run(folder, *args) if f[0] == 6]
        got = heights(join(), '600:+w 1600:-w 1700:esc')
        assert got and max(got) == 4, got
        got = heights(join(True), '600:+w 1800:-w 1900:esc')
        assert got and max(got) == 4, got
        got = heights(join(True), '600:+w 650:+space 1800:-w 1850:-space 1900:esc')
        assert 5.0 in got, got                   # jumped onto it (and walked off its far side)
        got = heights(join(True), '600:+w 1800:-w 1900:esc', 44 << 4)
        assert 5.0 in got and max(got) == 5, got     # a slab: walked onto it, no jump
        frames = run(folder, join(), '600:+d 900:-d 1000:esc')
        xs = [unpack_from('>d', f, 1)[0] for f in frames if f[0] == 6]
        assert xs[0] == 8.5 and min(xs) < 8, xs   # facing +z, right is -x
        # A furnace: the coal from its fuel slot to the pack's first row,
        # window slots 1 and 5 (its own 3, then the pack).
        def item(i, n):
            return pack('>HBHB', i, n, 0, 0)
        empty = b'\xff\xff'
        oven = packet(0x2d, b'\x03' + string('minecraft:furnace') + string('{"text":"Furnace"}') + b'\x03')
        oven += packet(0x30, pack('>BH', 3, 39) + item(15, 1) + item(263, 4) + empty * 37)
        for k, v in enumerate((800, 1600, 100, 200)):
            oven += packet(0x31, pack('>Bhh', 3, k, v))
        frames = run(folder, join() + oven, '300:shot 311:shot 322:shot 400:down 450:space 520:down 570:space '
                     '700:esc 800:esc', ack=True)
        clicks = [f for f in frames if f[0] == 0x0e]
        assert [unpack_from('>BhBhB', f, 1) for f in clicks] == [(3, 1, 0, 1, 0), (3, 5, 0, 2, 0)], clicks
        assert clicks[0][8:13] == pack('>HBH', 263, 4, 0) and clicks[1][8:10] == b'\xff\xff'   # what was in the slot
        assert b'\x0d\x03' in frames
        # A big chest: its 54 slots, then the pack (slot 54 on); the rows
        # scroll to the belt. An apple from its first slot to the belt's.
        box = packet(0x2d, b'\x02' + string('minecraft:chest') + string('{"text":"Large chest"}') + b'\x36')
        box += packet(0x30, pack('>BH', 2, 90) + item(260, 5) + empty * 53 + empty * 27 + empty + item(5, 12) + empty * 7)
        frames = run(folder, join() + box, '300:space 400:up 450:space 500:shot 511:shot 522:shot 700:esc 800:esc', ack=True)
        clicks = [f for f in frames if f[0] == 0x0e]
        assert [unpack_from('>BhBhB', f, 1) for f in clicks] == [(2, 0, 0, 1, 0), (2, 81, 0, 2, 0)], clicks
        assert b'\x0d\x02' in frames
    print('test_vox_client: saved endpoint, connection failures and retry, workspace OOM, server form, survival, display, swap, use, mining, chat, respawn, furnace and chest passed')


if __name__ == '__main__':
    main()
