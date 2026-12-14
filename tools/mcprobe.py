#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""A Minecraft Java Edition protocol 47 (1.8.x) probe, the reference for the
board's client (docs/MINECRAFT_PLAN.md, phase 1).

  mcprobe.py --status [HOST[:PORT]]     the server list ping: version, players, MOTD

Packets are framed as VarInt length + VarInt id + fields; the test server sends
them uncompressed (network-compression-threshold=-1).
"""
import argparse
import json
import socket
import struct
import time

PROTOCOL = 47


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
    b = s.encode()
    return varint(len(b)) + b


def packet(pid, body=b''):
    data = varint(pid) + body
    return varint(len(data)) + data


class Reader:
    def __init__(self, sock):
        self.sock = sock

    def exact(self, n):
        data = bytearray()
        while len(data) < n:
            chunk = self.sock.recv(n - len(data))
            if not chunk:
                raise ConnectionError('closed by the server')
            data += chunk
        return bytes(data)

    def varint(self):
        n = shift = 0
        while True:
            b = self.exact(1)[0]
            n |= (b & 0x7f) << shift
            if not b & 0x80:
                return n - (1 << 32) if n & 0x80000000 else n
            shift += 7
            if shift > 28:
                raise ValueError('VarInt too long')

    def packet(self):
        data = self.exact(self.varint())
        pid, used = from_varint(data)
        return pid, data[used:]


def from_varint(data, at=0):
    n = shift = 0
    while True:
        b = data[at]
        at += 1
        n |= (b & 0x7f) << shift
        if not b & 0x80:
            return n, at
        shift += 7


def address(text):
    host, _, port = text.partition(':')
    return host or '127.0.0.1', int(port or 25565)


def status(host, port):
    with socket.create_connection((host, port), timeout=5) as s:
        s.sendall(packet(0x00, varint(PROTOCOL) + string(host) + struct.pack('>H', port) + varint(1)))
        s.sendall(packet(0x00))
        r = Reader(s)
        pid, body = r.packet()
        if pid != 0x00:
            raise ValueError(f'status: packet 0x{pid:02x}')
        n, at = from_varint(body)
        info = json.loads(body[at:at + n])
        sent = time.monotonic()
        s.sendall(packet(0x01, struct.pack('>q', 12345)))
        pid, body = r.packet()
        ping = (time.monotonic() - sent) * 1000
    motd = info.get('description', '')
    if isinstance(motd, dict):
        motd = motd.get('text', '')
    v = info.get('version', {})
    p = info.get('players', {})
    print(f'{host}:{port}: {v.get("name")} (protocol {v.get("protocol")}), '
          f'{p.get("online")}/{p.get("max")} players, "{motd}", ping {ping:.1f} ms')
    return 0 if v.get('protocol') == PROTOCOL else 1


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument('--status', metavar='HOST[:PORT]', nargs='?', const='127.0.0.1')
    args = ap.parse_args()
    if args.status:
        return status(*address(args.status))
    ap.print_help()
    return 2


if __name__ == '__main__':
    raise SystemExit(main())
