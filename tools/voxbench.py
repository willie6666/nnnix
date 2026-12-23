#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Measure the installed vox with a local mcprobe join capture on a trusted LAN.
The capture needs all 49 columns of the view; the player then stands still.
Launch resets the board's heap low-water mark and replaces its temporary .vox cache.
The board sends its actions only to this short-lived replay socket.
"""
import argparse
from contextlib import closing
from ipaddress import IPv4Address
from pathlib import Path
import re
import socket
import time

from nnupdate import Direct, Telnet


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('board', type=IPv4Address)
    parser.add_argument('capture', type=Path)
    parser.add_argument('--seconds', type=int, default=24, help='time to play after the join (default 24)')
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
            shell.send(f'launch vox {host} {port}\r\n')
            if not shell.wait_closed(6) or 'releasing shell' not in shell.text:
                raise RuntimeError(f'launch failed: {shell.text}')
        conn, peer = listener.accept()
    with conn:
        if peer[0] != board:
            raise RuntimeError('unexpected replay peer')
        conn.settimeout(60)
        if not conn.recv(256):
            raise RuntimeError('no handshake')
        start = time.monotonic()
        conn.sendall(data)
        sent = time.monotonic()
        print(f'Sent {len(data)} bytes in {sent - start:.2f} s')
        while (left := sent + args.seconds - time.monotonic()) > 0:
            conn.settimeout(min(left, 1))
            try:
                if not conn.recv(4096):
                    raise RuntimeError('vox ended early')
            except TimeoutError:
                pass
        played = time.monotonic() - sent
        # End the stream and let the game hang up: closing outright could
        # reset the connection while it sends, which it reports differently.
        conn.shutdown(socket.SHUT_WR)
        conn.settimeout(10)
        while conn.recv(4096):
            pass
    # The game shows why it ended for 1.5 s, then writes its log line.
    time.sleep(4)
    with closing(Telnet(Direct(), host=board)) as shell:
        shell.read_until(shell.PROMPT)
        print(shell.cmd('free -l').strip())
        line = shell.cmd('tail /home/vox.log').splitlines()[-1]
        shell.send('exit\r\n')
        shell.wait_closed()
    print(line)
    log = re.fullmatch(r'vox: the server closed the connection; 49/49 chunks; (\d+) frames; gray late \d+', line)
    if not log:
        raise RuntimeError('incomplete replay: check that the capture has all 49 columns')
    print(f'{int(log[1]) / played:.2f} frames/s over {played:.1f} s')


if __name__ == '__main__':
    main()
