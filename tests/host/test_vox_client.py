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


# The rest of the 7 by 7 view: the game starts when all of it has come.
ORIGIN = [(x, z) for x in range(-3, 4) for z in range(-3, 4) if (x, z) != (0, 0)]


def neighbours(cores=ORIGIN):
    wire = b''
    for at in range(0, len(cores), 10):
        packset = cores[at:at + 10]
        wire += packet(0x26, b'\1' + varint(len(packset))
                       + b''.join(pack('>iiH', x, z, 0) for x, z in packset)
                       + bytes(256 * len(packset)))
    return wire


def join(step=False, target=1):
    stream = packet(2, string('0' * 36) + string('vox'))
    stream += packet(1, pack('>iBbBB', 1, 0, 0, 1, 4) + string('flat') + b'\0')
    stream += packet(8, pack('>dddffb', 8.5, 4, 8.5, 0, 0, 0))
    blocks = bytearray(8192)
    blocks[:2048] = b'\x30\0' * 1024
    if step:
        blocks[2 * (4 * 256 + 10 * 16 + 8)] = 16  # a step at the feet, two free above
    else:
        blocks[2 * (5 * 256 + 10 * 16 + 8)] = target << 4  # at eye height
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
    return stream + neighbours()


def run(folder, data, steps, block=3 << 4, ack=False, setup=None, env=None, *, floor=None, late=0, expected_rc=0):
    with socket.socket() as server:
        server.bind(('127.0.0.1', 0))
        server.settimeout(5)
        server.listen(1)
        port = server.getsockname()[1]
        game_args = ['127.0.0.1', str(port), 'vox']
        if setup:
            steps, game_args, name = setup(port)
        args = [str(ROOT / 'build/host/sim_vox'), '-o', str(folder), *steps.split(), '--', *game_args]
        proc = subprocess.Popen(args, stdout=subprocess.PIPE, env=env)
        try:
            conn, _ = server.accept()
            with conn:
                conn.settimeout(6)
                assert conn.recv(1, socket.MSG_PEEK)  # wait for the handshake
                if isinstance(data, tuple):
                    conn.sendall(data[0])
                    for part in data[1:]:
                        time.sleep(0.55)
                        conn.sendall(part)
                else:
                    conn.sendall(data)
                wire = bytearray()
                done = 0
                while part := conn.recv(4096):
                    wire.extend(part)
                    # Answer a dig abort (0x07 status 1) as the server does:
                    # with the block there, BLOCK wherever it is (dirt: 0.75 s
                    # to mine by hand); None: it has none there.
                    while done < len(wire) and done + 1 + wire[done] <= len(wire):
                        frame = bytes(wire[done + 1:done + 1 + wire[done]])
                        done += 1 + wire[done]
                        # LATE: that many times, and only when it is mined.
                        if late and frame[:2] == b'\x07\x02':
                            conn.sendall(packet(0x23, frame[2:10] + varint(block)) * late)
                        if block is not None and not late and frame[:2] == b'\x07\x01':
                            conn.sendall(packet(0x23, frame[2:10] + varint(block)))
                        # FLOOR: who sinks below it is put back on it.
                        if floor is not None and frame[:1] == b'\x06':
                            x, y, z = unpack_from('>ddd', frame, 1)
                            if y < floor:
                                conn.sendall(packet(8, pack('>dddffb', x, floor, z, 0, 0, 0)))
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


def no_address(folder):
    """Without an address the form takes over; where it cannot, /etc/vox."""
    sim = [str(ROOT / 'build/host/sim_vox'), '-o', str(folder)]
    env = dict(os.environ, NNNIX_SIM_ROOT=str(folder))

    def play(*args, rc=0, **extra):
        got = subprocess.run([*sim, '--', *args], env=dict(env, **extra), capture_output=True, timeout=5)
        assert got.returncode == rc, (got.stdout, got.stderr)
        return got

    assert b'vox [-q] [IP [PORT [NAME]]]' in play(rc=2).stdout          # neither is there
    (folder / 'bin').mkdir()
    (folder / 'bin/voxsetup').touch()
    assert b'launch /bin/voxsetup' in play().stderr
    assert b'vox [-q]' in play(rc=2, NNNIX_SIM_NO_LAUNCH='1').stdout

    def configured(port):
        (folder / 'vox.conf').write_text(f'127.0.0.1\t{port} willow\r\n')
        return '650:esc', [], 'willow'

    assert run(folder, join(), '', setup=configured, env=dict(env, NNNIX_SIM_NO_LAUNCH='1'))
    for args in (('127.0.0.1', '0'), ('127.0.0.1', '65536'), ('127.0.0.1', '12xyz'), ('127.0.0.999', '25565'),
                 ('127.0.0.1', '25565', 'no-dash'), ('127.0.0.1', '25565', 'seventeen_letters'),
                 ('127.0.0.1', '25565', 'vox', 'more')):
        assert b'vox [-q]' in play(*args, rc=2).stdout, args


def connection_failures(folder):
    """Says what is wrong on the LCD, and ends."""
    sim = [str(ROOT / 'build/host/sim_vox'), '-o', str(folder)]

    def fail(text, steps, when, port='25565', **env):
        got = subprocess.run([*sim, *steps.split(), f'{when}:shot', '--', '127.0.0.1', port],
                             env=dict(os.environ, **env), capture_output=True, timeout=8)
        assert got.returncode == 1 and text.encode() in got.stdout, (got.stdout, got.stderr)
        expect_status(folder, when, text)

    # Bound without listening: a deterministic quick TCP failure on loopback.
    with socket.socket() as closed:
        closed.bind(('127.0.0.1', 0))
        port = str(closed.getsockname()[1])
        if sys.platform == 'darwin':   # a bound, non-listening port stalls on macOS
            closed.close()
        fail('Check server IP/port', '', 400, port)
        # The same port: the usual one may have a real server on this computer.
        fail('No Ethernet link', '', 400, port, NNNIX_SIM_LINK_DOWN='1')
    fail('TCP timed out', '', 5400, NNNIX_SIM_TCP_STALL='1')
    fail('Cancelled', '150:+pad1', 400, NNNIX_SIM_TCP_STALL='1')


def workspace_oom(folder):
    # The actual socket connects, but Vox must close it without sending a
    # handshake when allocation fails. Thus callbacks can never see NULL.
    with socket.socket() as server:
        server.bind(('127.0.0.1', 0))
        server.listen()
        server.settimeout(3)
        args = [str(ROOT / 'build/host/sim_vox'), '-o', str(folder), '900:shot', '--',
                '127.0.0.1', str(server.getsockname()[1])]
        with subprocess.Popen(args, env=dict(os.environ, NNNIX_SIM_NO_ALLOC='1'), stdout=subprocess.PIPE) as proc:
            try:
                conn, _ = server.accept()
                with conn:
                    conn.settimeout(3)
                    assert conn.recv(1) == b''
                out, _ = proc.communicate(timeout=5)
                assert proc.returncode == 1 and b'not enough RAM for the view' in out, out
                expect_status(folder, 900, 'not enough RAM for the view')
            finally:
                if proc.poll() is None:
                    proc.kill()


def flat(cx, cz):
    """A column of four layers of dirt."""
    return packet(0x21, pack('>ii?H', cx, cz, True, 1) + string(b'\x30\0' * 1024 + bytes(6144 + 4096 + 256)))


def hello(x=8.5, z=8.5, y=4):
    return (packet(2, string('0' * 36) + string('vox')) + packet(1, pack('>iBbBB', 1, 0, 0, 1, 4) + string('flat') + b'\0')
            + packet(8, pack('>dddffb', x, y, z, 0, 0, 0)))


def poses(frames):
    return [unpack_from('>ddd', f, 1) for f in frames if f[0] == 6]


def view_one_off(folder):
    """The server's 7 by 7 can be centred one column beside the player's."""
    run(folder, hello() + b''.join(flat(x, z) for x in range(-2, 5) for z in range(-3, 4)), '1500:esc')
    report = (folder / 'home/vox.log').read_text().splitlines()[-1]
    assert '49/49 chunks' in report and ' 0 frames' not in report, report


def missing_column(folder):
    """The next column is not there: stop at its edge, and go on when it comes."""
    start = hello() + b''.join(flat(x, z) for x in range(-3, 4) for z in range(-3, 4))
    gone = packet(0x21, pack('>ii?H', 0, 1, True, 0) + string(b''))
    got = poses(run(folder, (start, gone), '900:+w 3600:-w 3700:esc'))
    assert got and all(y == 4 for _, y, _ in got) and 15.5 < max(z for *_, z in got) < 16, got[-3:]
    got = poses(run(folder, (start, gone, b'', b'', b'', b'', flat(0, 1)), '900:+w 4600:-w 4700:esc'))
    assert got and all(y == 4 for _, y, _ in got) and max(z for *_, z in got) > 17, got[-3:]


def far_changes(folder):
    """Another player mines and builds 20 blocks away; we then walk there."""
    def change(x, y, z, word):
        return packet(0x23, position_word(x, y, z) + varint(word))
    start = hello() + b''.join(flat(x, z) for x in range(-3, 4) for z in range(-3, 4))
    built = b''.join(change(x, y, 32, 1 << 4) for x in range(6, 12) for y in (4, 5))
    walk = '900:+w 7400:-w 7500:esc'
    got = poses(run(folder, start + built, walk))
    assert 31 < max(z for *_, z in got) < 32, got[-3:]
    # The same wall, there from the start and mined by them.
    got = poses(run(folder, start + built + b''.join(
        change(x, y, 32, 0) for x in range(6, 12) for y in (4, 5)), walk))
    assert max(z for *_, z in got) > 33, got[-3:]


def no_such_block(folder):
    """A block the server does not have (it never answers) goes away."""
    got = poses(run(folder, join(target=3), '600:+equal 1500:-equal 1600:+w 2800:-w 2900:esc', block=None))
    assert max(z for *_, z in got) > 10, got[-3:]


def dead(folder):
    """On the death screen we are not silent either: the server would drop us."""
    got = poses(run(folder, join() + packet(6, pack('>fBf', 0, 7, 1)), '4000:esc'))
    assert 3 <= len(got) <= 6 and len(set(got)) == 1, got


def late_answer(folder):
    """What the block is comes once it is mined: it stays gone, unless the
    server then says that it is still there."""
    for refused in (False, True):
        frames = run(folder, join(target=3), '600:+equal 1500:-equal 1600:+w 2800:-w 2900:esc',
                     late=2 if refused else 1)
        assert [f[1] for f in frames if f[0] == 7][:3] == [1, 0, 2], frames
        far = max(z for *_, z in poses(frames))
        assert far < 10 if refused else far > 10, (refused, far)


def no_answer_yet(folder):
    """The answer is behind a lot of terrain: the LEDs and the end by our own estimate."""
    frames = run(folder, join(target=3), '600:+equal 3500:-equal 3600:esc', block=None)
    assert [f[1] for f in frames if f[0] == 7][:3] == [1, 0, 2], frames
    assert (folder / 'led.bin').read_bytes()[0] == 750 // 64 + 1


def sunk(folder):
    """A little inside the floor: onto it, not through it."""
    ground = b''.join(flat(x, z) for x in range(-3, 4) for z in range(-3, 4))
    got = poses(run(folder, hello(y=3.9375) + ground, '2500:esc', floor=3.9375))
    assert got[-1][1] == 4 and min(y for _, y, _ in got) == 3.9375, got


def in_a_wall(folder):
    """Partly inside a block: no way down through the ground, but one out."""
    start = join() + packet(8, pack('>dddffb', 8.5, 4, 9.9, 0, 0, 0))
    got = poses(run(folder, start, '2000:esc'))
    assert all(y == 4 for _, y, _ in got), got
    got = poses(run(folder, start, '900:+s 1500:-s 2000:esc'))
    assert all(y == 4 for _, y, _ in got) and got[-1][2] < 9, got


def hidden_floor(folder):
    """The server puts us back on something we do not see: stand there."""
    ground = b''.join(flat(x, z) for x in range(-3, 4) for z in range(-3, 4))
    got = poses(run(folder, hello(y=6) + ground, '4000:esc', floor=5))
    assert got[-1][1] == 5 and sum(y < 5 for _, y, _ in got) <= 4, got
    # Off it, we fall to the ground.
    got = poses(run(folder, hello(y=6) + ground, '1500:+w 2100:-w 4000:esc', floor=None))
    assert got[-1][1] == 4, got


def main():
    for case in (no_address, connection_failures, workspace_oom, view_one_off, missing_column, far_changes, no_such_block,
                 dead, late_answer, no_answer_yet, sunk, in_a_wall, hidden_floor):
        with tempfile.TemporaryDirectory() as path:
            case(Path(path))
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
        # The LEDs: as long as the stone in the terrain takes, then the dirt
        # the server says it is.
        assert (folder / 'led.bin').read_bytes()[:3] == bytes([7500 // 64 + 1, 750 // 64 + 1, 0])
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
        assert report[-1] == 'vox: ended; 49/49 chunks; 0 frames; gray late 0', report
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
        assert 4.5 in got and max(got) == 4.5, got   # a slab: walked onto it, no jump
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
    print('test_vox_client: no address, connection failures, workspace OOM, survival, display, swap, use, mining, chat, respawn, furnace and chest passed')


if __name__ == '__main__':
    main()
