#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""A Minecraft Java Edition protocol 47 (1.8.x) probe, the reference for the
board's client (docs/MINECRAFT_PLAN.md, phase 1).

  mcprobe.py --status [HOST[:PORT]]          the server list ping
  mcprobe.py --join HOST[:PORT] [--name N] [--seconds S] [--capture FILE] [--events FILE]
                                             log in (offline mode), answer Keep Alive and
                                             teleports, decode the world for S seconds
  mcprobe.py --decode FILE [--events FILE]   decode a capture (all bytes the server sent)
  mcprobe.py --synth FILE [--events FILE]    write a made-up stream that covers the edge
                                             cases the board's reader must handle

Packets are VarInt length + VarInt id + fields, uncompressed: the test server
has network-compression-threshold=-1. The decoder writes one line per event,
the same lines bin/vox_proto.c's host test prints (tests/host/test_vox_proto.c):

  login NAME                    Login Success
  join EID MODE DIM             Join Game (0x01); DIM 0 has sky light
  respawn DIM MODE              Respawn (0x07)
  keepalive ID                  Keep Alive (0x00): answer with the same ID
  position X Y Z YAW PITCH FLAGS  Player Position And Look (0x08): X Y Z in
                                1/256 block, rounded down; YAW, PITCH in 1/65536
                                turn, rounded down (YAW modulo a turn)
  column CX CZ MASK GROUNDUP    a chunk column follows (0x21 or one of 0x26)
  section CX CZ SY CRC SOLID    its 16x16x16 section SY: CRC-32 of the 8192
                                block bytes as sent, SOLID the blocks not air
  unload CX CZ                  0x21 with ground-up and an empty mask
  bulk_skipped COUNT            0x26 with more than BULK_MAX columns (skipped)
  block X Y Z WORD              Block Change (0x23) or one of Multi Block Change
                                (0x22): WORD = id << 4 | meta
  chat LEN                      Chat (0x02): LEN bytes of JSON
  kick LEN                      Disconnect (login 0x00 / play 0x40)
"""
import argparse
import binascii
import json
import math
import random
import socket
import struct
import sys
import time
from fractions import Fraction

PROTOCOL = 47
BULK_MAX = 10                       # bin/vox_proto.c keeps this many 0x26 column headers


# --- encoding ---------------------------------------------------------------

def varint(n):
    n &= 0xffffffff
    out = bytearray()
    while True:
        b = n & 0x7f
        n >>= 7
        out.append(b | (0x80 if n else 0))
        if not n:
            return bytes(out)


def string(s):
    b = s.encode() if isinstance(s, str) else s
    return varint(len(b)) + b


def packet(pid, body=b''):
    data = varint(pid) + body
    return varint(len(data)) + data


def position_word(x, y, z):
    return struct.pack('>Q', ((x & 0x3ffffff) << 38) | ((y & 0xfff) << 26) | (z & 0x3ffffff))


# --- decoding ---------------------------------------------------------------

class Buf:
    def __init__(self, data):
        self.d, self.i = data, 0

    def take(self, n):
        if self.i + n > len(self.d):
            raise ValueError('packet too short')
        b = self.d[self.i:self.i + n]
        self.i += n
        return b

    def varint(self):
        n = shift = 0
        while True:
            b = self.take(1)[0]
            n |= (b & 0x7f) << shift
            if not b & 0x80:
                return n - (1 << 32) if n & 0x80000000 else n
            shift += 7
            if shift > 28:
                raise ValueError('VarInt too long')

    def unpack(self, fmt):
        return struct.unpack('>' + fmt, self.take(struct.calcsize('>' + fmt)))

    def string(self):
        return self.take(self.varint())

    def rest(self):
        return self.take(len(self.d) - self.i)


def floor_fixed(value, scale):
    """floor(value * scale), exactly, for a float read from the wire."""
    return math.floor(Fraction(value) * scale)


def angle(deg):
    return floor_fixed(deg, Fraction(65536, 360))


def section_size(sky):
    return 8192 + 2048 + (2048 if sky else 0)


class Decoder:
    """Turns the server's byte stream into event lines; feed() takes any pieces."""

    def __init__(self, emit):
        self.emit = emit
        self.buf = bytearray()
        self.play = False
        self.sky = True
        self.columns = self.sections = 0
        self.ids = {}

    def feed(self, data):
        self.buf += data
        out = []
        while True:
            b = Buf(bytes(self.buf[:5]))
            try:
                length = b.varint()
            except ValueError:
                return out
            if len(self.buf) < b.i + length:
                return out
            body = Buf(bytes(self.buf[b.i:b.i + length]))
            del self.buf[:b.i + length]
            pid = body.varint()
            out.append((self.play, pid, self.packet(pid, body)))

    def packet(self, pid, b):
        e = self.emit
        if not self.play:
            if pid == 0x02:
                b.string()                              # the UUID, as text
                name = b.string().decode()
                e(f'login {name}')
                self.play = True
            elif pid == 0x00:
                e(f'kick {len(b.string())}')
            elif pid == 0x01:
                raise ValueError('the server wants encryption: set online-mode=false')
            elif pid == 0x03:
                raise ValueError('the server compresses: set network-compression-threshold=-1')
            return None
        self.ids[pid] = self.ids.get(pid, 0) + 1
        if pid == 0x00:
            kid = b.varint()
            e(f'keepalive {kid}')
            return kid
        if pid == 0x01:
            eid, mode, dim = b.unpack('iBb')
            self.sky = dim == 0
            e(f'join {eid} {mode} {dim}')
        elif pid == 0x07:
            dim, _, mode = b.unpack('iBB')
            self.sky = dim == 0
            e(f'respawn {dim} {mode}')
        elif pid == 0x08:
            x, y, z, yaw, pitch, flags = b.unpack('dddffb')
            e(f'position {floor_fixed(x, 256)} {floor_fixed(y, 256)} {floor_fixed(z, 256)} '
              f'{angle(yaw) & 0xffff} {angle(pitch)} {flags}')
            return (x, y, z, yaw, pitch, flags)
        elif pid == 0x21:
            cx, cz, ground, mask = b.unpack('ii?H')
            data = b.string()
            if ground and not mask:
                e(f'unload {cx} {cz}')
            else:
                n = bin(mask).count('1')
                want = n * section_size(self.sky) + (256 if ground else 0)
                if len(data) != want:
                    raise ValueError(f'chunk {cx},{cz}: {len(data)} bytes, expected {want}')
                self.column(cx, cz, mask, ground, Buf(data))
        elif pid == 0x26:
            sky, count = b.unpack('?')[0], b.varint()
            heads = [b.unpack('iiH') for _ in range(count)]
            if count > BULK_MAX:
                e(f'bulk_skipped {count}')
                b.rest()
                return None
            for cx, cz, mask in heads:
                self.column(cx, cz, mask, True, b, sky)
            if b.i != len(b.d):
                raise ValueError(f'bulk: {len(b.d) - b.i} bytes left over')
        elif pid == 0x22:
            cx, cz = b.unpack('ii')
            for _ in range(b.varint()):
                xz, y = b.unpack('BB')
                e(f'block {cx * 16 + (xz >> 4)} {y} {cz * 16 + (xz & 15)} {b.varint()}')
        elif pid == 0x23:
            (v,) = b.unpack('Q')
            x, y, z = v >> 38, (v >> 26) & 0xfff, v & 0x3ffffff
            x -= (x & 0x2000000) << 1
            y -= (y & 0x800) << 1
            z -= (z & 0x2000000) << 1
            e(f'block {x} {y} {z} {b.varint()}')
        elif pid == 0x02:
            e(f'chat {len(b.string())}')
            return None
        elif pid == 0x40:
            e(f'kick {len(b.string())}')
        return None

    def column(self, cx, cz, mask, ground, b, sky=None):
        sky = self.sky if sky is None else sky
        self.emit(f'column {cx} {cz} {mask} {int(ground)}')
        self.columns += 1
        for sy in range(16):
            if mask >> sy & 1:
                blocks = b.take(8192)
                words = struct.unpack('<4096H', blocks)
                solid = sum(1 for w in words if w >> 4)
                self.emit(f'section {cx} {cz} {sy} {binascii.crc32(blocks):08x} {solid}')
                self.sections += 1
        n = bin(mask).count('1')
        b.take(n * (2048 + (2048 if sky else 0)) + (256 if ground else 0))


# --- the live client --------------------------------------------------------

def address(text):
    host, _, port = text.partition(':')
    return host or '127.0.0.1', int(port or 25565)


def handshake(host, port, state):
    return packet(0x00, varint(PROTOCOL) + string(host) + struct.pack('>H', port) + varint(state))


def read_packet(sock):
    """One status packet: (id, body)."""
    def exact(n):
        d = b''
        while len(d) < n:
            c = sock.recv(n - len(d))
            if not c:
                raise ConnectionError('closed by the server')
            d += c
        return d
    n = shift = 0
    while True:
        b = exact(1)[0]
        n |= (b & 0x7f) << shift
        if not b & 0x80:
            break
        shift += 7
    body = Buf(exact(n))
    return body.varint(), body


def status(host, port):
    with socket.create_connection((host, port), timeout=5) as s:
        s.sendall(handshake(host, port, 1) + packet(0x00))
        pid, body = read_packet(s)
        info = json.loads(body.string())
        sent = time.monotonic()
        s.sendall(packet(0x01, struct.pack('>q', 12345)))
        read_packet(s)
        ping = (time.monotonic() - sent) * 1000
    motd = info.get('description', '')
    if isinstance(motd, dict):
        motd = motd.get('text', '')
    v, p = info.get('version', {}), info.get('players', {})
    print(f'{host}:{port}: {v.get("name")} (protocol {v.get("protocol")}), '
          f'{p.get("online")}/{p.get("max")} players, "{motd}", ping {ping:.1f} ms')
    return 0 if v.get('protocol') == PROTOCOL else 1


def join(host, port, name, seconds, capture, events):
    lines = []
    dec = Decoder(lines.append)
    cap = open(capture, 'wb') if capture else None
    received = 0
    pos = None
    with socket.create_connection((host, port), timeout=5) as s:
        s.sendall(handshake(host, port, 2) + packet(0x00, string(name)))
        start = time.monotonic()
        next_move = start + 1
        s.settimeout(0.05)
        while time.monotonic() - start < seconds:
            try:
                data = s.recv(65536)
                if not data:
                    print('mcprobe: the server closed the connection')
                    break
            except socket.timeout:
                data = b''
            received += len(data)
            if cap:
                cap.write(data)
            for play, pid, value in dec.feed(data):
                if play and pid == 0x00:            # Keep Alive: the same ID back
                    s.sendall(packet(0x00, varint(value)))
                elif play and pid == 0x08:          # a teleport: confirm where we are
                    x, y, z, yaw, pitch, flags = value
                    if pos and flags:
                        old = pos
                        x, y, z = (o + v if flags & bit else v
                                   for o, v, bit in zip(old[:3], (x, y, z), (1, 2, 4)))
                        yaw = old[3] + yaw if flags & 8 else yaw
                        pitch = old[4] + pitch if flags & 16 else pitch
                    pos = (x, y, z, yaw, pitch)
                    s.sendall(packet(0x06, struct.pack('>dddff?', x, y, z, yaw, pitch, False)))
                elif play and pid == 0x02:
                    pass
            if pos and time.monotonic() >= next_move:
                next_move += 1
                s.sendall(packet(0x04, struct.pack('>ddd?', pos[0], pos[1], pos[2], True)))
            for line in lines:
                if line.startswith(('login', 'join', 'kick', 'position', 'keepalive', 'unload', 'block', 'respawn')):
                    print(line)
            events.extend(lines)
            lines.clear()
    if cap:
        cap.close()
    took = time.monotonic() - start
    print(f'mcprobe: {received} B in {took:.1f} s, {dec.columns} columns, {dec.sections} sections; '
          f'packets {", ".join(f"0x{k:02x}x{v}" for k, v in sorted(dec.ids.items()))}')
    return 0


def decode(path, events):
    dec = Decoder(events.append)
    data = open(path, 'rb').read()
    for _ in dec.feed(data):
        pass
    if dec.buf:
        events.append(f'# {len(dec.buf)} bytes of an unfinished packet at the end')
    return dec


# --- a made-up stream for the host test ---------------------------------------

def synth():
    """Every case the C reader must get right, in one stream."""
    rnd = random.Random(47)
    out = bytearray()
    out += packet(0x02, string('00000000-0000-3000-8000-000000000000') + string('nnnix'))
    out += packet(0x01, struct.pack('>iBbBB', 1234, 1, 0, 0, 4) + string('flat') + b'\0')
    for kid in (0, 1, 300, 0x7fffffff, -1, -123456):
        out += packet(0x00, varint(kid))
    for x, y, z, yaw, pitch in ((0.5, 4.0, 0.5, 0.0, 0.0), (-0.5, 4.0, -1e-9, -90.0, 90.0),
                                (-1234.71875, 63.0625, 98765.4321, 720.25, -45.5),
                                (1e-300, -0.0, -3.0, -0.001, 0.001), (8388607.99, 255.999, -8388608.0, 359.99, -89.99)):
        out += packet(0x08, struct.pack('>dddffb', x, y, z, yaw, pitch, 0))
    out += packet(0x03, struct.pack('>qq', 1000, 6000))            # Update Time: skipped
    out += packet(0x38, varint(0) + varint(1) + bytes(16) + string('nnnix') + varint(0) + varint(1)
                  + varint(0) + b'\0')                               # Player List Item: skipped

    def section(fill):
        return struct.pack('<4096H', *(fill(i) for i in range(4096)))

    def column(mask, ground, sky, fill):
        n = bin(mask).count('1')
        data = b''.join(section(lambda i, s=sy: fill(s, i)) for sy in range(16) if mask >> sy & 1)
        data += bytes(n * 2048) + (bytes(n * 2048) if sky else b'') + (bytes(256) if ground else b'')
        return data

    flat = lambda sy, i: (7 << 4, 3 << 4, 3 << 4, 2 << 4)[i >> 8] if i < 1024 else 0
    noise = lambda sy, i: rnd.choice((0, 0, 1 << 4, (17 << 4) | 2, (4095 << 4) | 15, 0xffff))
    out += packet(0x21, struct.pack('>ii?H', 0, 0, True, 1) + string(column(1, True, True, flat)))
    out += packet(0x21, struct.pack('>ii?H', -1, 2, True, 0xa005) + string(column(0xa005, True, True, noise)))
    out += packet(0x21, struct.pack('>ii?H', 3, -4, False, 0x0010) + string(column(0x0010, False, True, noise)))
    out += packet(0x21, struct.pack('>ii?H', -7, -7, True, 0) + string(b''))
    heads, data = b'', b''
    # A supported bulk frame over 64 KiB, including the coordinate edges.
    cols = [(10, 10, 1), (-10, 11, 7), (12, -32768, 0x8000), (32767, 0, 1)]
    for cx, cz, mask in cols:
        heads += struct.pack('>iiH', cx, cz, mask)
        data += column(mask, True, True, noise)
    out += packet(0x26, b'\1' + varint(len(cols)) + heads + data)
    heads, data = b'', b''
    for i in range(BULK_MAX + 1):
        heads += struct.pack('>iiH', 100 + i, 0, 1)
        data += column(1, True, True, flat)
    out += packet(0x26, b'\1' + varint(BULK_MAX + 1) + heads + data)
    out += packet(0x23, position_word(-33554432, 0, 33554431) + varint(1 << 4))
    out += packet(0x23, position_word(5, 255, -6) + varint(0))
    out += packet(0x22, struct.pack('>ii', -2, 3) + varint(3)
                  + b'\x0f\x04' + varint(0) + b'\xf0\x05' + varint(35 << 4 | 14) + b'\x00\xff' + varint(1 << 4))
    out += packet(0x02, string('{"text":"hello"}') + b'\0')
    out += packet(0x07, struct.pack('>iBB', -1, 0, 1) + string('flat'))
    out += packet(0x21, struct.pack('>ii?H', 1, 1, True, 3) + string(column(3, True, False, noise)))
    out += packet(0x40, string('{"text":"bye"}'))
    return bytes(out)


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument('--status', metavar='HOST[:PORT]', nargs='?', const='127.0.0.1')
    ap.add_argument('--join', metavar='HOST[:PORT]')
    ap.add_argument('--decode', metavar='FILE')
    ap.add_argument('--synth', metavar='FILE')
    ap.add_argument('--name', default='nnnix')
    ap.add_argument('--seconds', type=float, default=10)
    ap.add_argument('--capture', metavar='FILE')
    ap.add_argument('--events', metavar='FILE')
    args = ap.parse_args()
    events = []
    if args.status:
        return status(*address(args.status))
    if args.join:
        rc = join(*address(args.join), args.name, args.seconds, args.capture, events)
    elif args.decode:
        dec = decode(args.decode, events)
        print(f'mcprobe: {dec.columns} columns, {dec.sections} sections, {len(events)} events', file=sys.stderr)
        rc = 0
    elif args.synth:
        data = synth()
        open(args.synth, 'wb').write(data)
        decode(args.synth, events)
        rc = 0
    else:
        ap.print_help()
        return 2
    if args.events:
        open(args.events, 'w').write(''.join(line + '\n' for line in events))
    return rc


if __name__ == '__main__':
    raise SystemExit(main())
