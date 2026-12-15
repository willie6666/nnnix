#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Exercise the complete Vox UI and protocol over an isolated loopback socket."""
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


def run(folder, data, steps, block=3 << 4, ack=False):
    with socket.socket() as server:
        server.bind(('127.0.0.1', 0))
        server.settimeout(5)
        server.listen(1)
        args = [str(ROOT / 'build/host/sim_vox'), '-o', str(folder), *steps.split(),
                '--', '127.0.0.1', str(server.getsockname()[1]), 'vox']
        proc = subprocess.Popen(args, stdout=subprocess.PIPE)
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
            assert proc.returncode == 0, output
        finally:
            if proc.poll() is None:
                proc.kill()
                proc.wait()
    buf = Buf(wire)
    frames = []
    while buf.i < len(wire):
        frames.append(bytes(buf.take(buf.varint())))
    return frames[2:]   # handshake and login


def main():
    with tempfile.TemporaryDirectory() as path:
        folder = Path(path)
        # Acknowledge the hotbar swap before the player closes the pack.
        ack = packet(0x32, pack('>BhB', 0, 1, 1))
        frames = run(folder, (join(), ack),
                     '180:2 270:pad7 370:shot 430:pad1 610:pad7 670:pad1 '
                     '710:t 780:q 820:space 870:w 920:bs 980:a 1060:shot '
                     '1140:enter 1240:shot 1320:+equal 2350:-equal 2500:esc')
        assert (folder / 'seg.txt').read_bytes() == b'0907'
        assert b'\x09\x00\x01' in frames
        assert b'\x0e' + pack('>BhBhBh', 0, 9, 1, 1, 2, -1) in frames
        assert b'\1' + string('q a') in frames
        assert any(f.startswith(b'\x08' + b'\xff'*9 + pack('>HBHB', 260, 5, 0, 0)) for f in frames)
        assert not any(f.startswith(b'\x10') for f in frames)
        # Abort (asks what the block is), start, done once dirt is mined.
        assert [f[1] for f in frames if f[0] == 7][:3] == [1, 0, 2]
        assert (folder / 'led.bin').read_bytes()[:2] == bytes([750 // 64 + 1, 0])
        assert len({p.read_bytes() for p in folder.glob('*.pbm')}) == 3
        death = packet(6, pack('>fBf', 0, 4, 0))
        reject = packet(0x32, pack('>BhB', 0, 42, 0))
        frames = run(folder, join() + reject + death, '200:space 410:esc')
        assert (folder / 'seg.txt').read_bytes() == b'0004'
        assert b'\x16\0' in frames and b'\x0f\0\0\x2a\1' in frames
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
    print('test_vox_client: survival, display, swap, use, mining, chat, respawn, furnace and chest passed')


if __name__ == '__main__':
    main()
