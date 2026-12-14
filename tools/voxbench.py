#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Run the installed vox against a local mcprobe join capture on a trusted LAN.
Launch resets the board's heap low-water mark and replaces its temporary .vox cache.
The board sends its actions only to this short-lived replay socket.
"""
import argparse
from contextlib import closing
from ipaddress import IPv4Address
from pathlib import Path
import socket
import time

from nnupdate import Direct, Telnet


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('board', type=IPv4Address)
    parser.add_argument('capture', type=Path)
    parser.add_argument('--seconds', type=int, default=24, help='autopilot duration (default 24)')
    args = parser.parse_args()
    if not 1 <= args.seconds <= 3600:
        parser.error('seconds must be between 1 and 3600')
    data = args.capture.read_bytes()
    if not data:
        parser.error('empty capture')
    board = str(args.board)
    with socket.socket() as listener:
        with closing(Telnet(Direct(), host=board)) as shell:
            shell.read_until(shell.PROMPT)
            listener.bind((shell.sock.getsockname()[0], 0))
            listener.listen(1)
            listener.settimeout(15)
            host, port = listener.getsockname()
            print(shell.cmd('free -r').strip())
            shell.send(f'launch vox -a {args.seconds} {host} {port}\r\n')
            if not shell.wait_closed(6) or 'releasing shell' not in shell.text:
                raise RuntimeError(f'launch failed: {shell.text}')
        conn, peer = listener.accept()
    with conn:
        if peer[0] != board:
            raise RuntimeError('unexpected replay peer')
        conn.settimeout(args.seconds + 30)
        if not conn.recv(256):
            raise RuntimeError('no handshake')
        start = time.monotonic()
        conn.sendall(data)
        print(f'Sent {len(data)} bytes in {time.monotonic() - start:.2f} s')
        deadline = start + args.seconds + 30
        while conn.recv(4096):
            if time.monotonic() >= deadline:
                raise TimeoutError('autopilot did not finish')
    # The game closes the socket just before writing its two log lines.
    time.sleep(0.6)
    with closing(Telnet(Direct(), host=board)) as shell:
        shell.read_until(shell.PROMPT)
        print(shell.cmd('free -l').strip())
        lines = shell.cmd('tail /home/vox.log').splitlines()[-2:]
        shell.send('exit\r\n')
        shell.wait_closed()
    print(*lines, sep='\n')
    if len(lines) != 2 or not lines[0].startswith(f'vox: autopilot done; {len(data) >> 10} KiB,'):
        raise RuntimeError('incomplete replay, check the capture or increase --seconds')


if __name__ == '__main__':
    main()
