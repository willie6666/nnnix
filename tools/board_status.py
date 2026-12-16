#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Reset through Nu-Link and show the kernel log and network state without a UART."""
import argparse
import ipaddress
import struct
import tempfile
from pathlib import Path

import flash

BUILD = flash.REPO / 'build'
RAM = 0x20000000


def symbols(console):
    # Qualify native symbols by object. Standard may combine files with LTO,
    # in which case only use unique candidates of the expected symbol size.
    wanted = {'ring': ('klog', 512), 'ring_head': ('klog', 4),
              'jiffies': ('clock', 4), 'modules': ('modules', 3),
              'net_cfg': ('netcfg', 18)}
    if console:
        wanted.update((name, ('console', size)) for name, size in
                      (('head', 4), ('tail', 4), ('queue', 64),
                       ('shell_task', 4), ('vt', None)))
    found, lto = {}, {name: [] for name in wanted}
    obj = None
    for line in (BUILD / 'nnnix.map').read_text().splitlines():
        fields = line.split()
        if len(fields) != 5:
            continue
        addr, _, size, _, name = fields
        if '.o:(' in name:
            obj = Path(name.split(':')[0]).stem
        elif name in wanted:
            native, expected = wanted[name]
            start, n = int(addr, 16) - RAM, int(size, 16)
            if not (0 <= start < start + n <= 16384) or (expected is not None and n != expected):
                continue
            region = slice(start, start + n)
            if obj == native:
                found[name] = region
            elif obj and obj.endswith('.lto'):
                lto[name].append(region)
    for name, candidates in lto.items():
        if name not in found and len(candidates) == 1:
            found[name] = candidates[0]
    if len(found) != len(wanted):
        raise SystemExit('cannot locate unambiguous board state in build/nnnix.map')
    return found


def console_steps(fields, command):
    """Feed tty0 while halted. The console polls for input at least every 200 ms."""
    def address(name):
        return RAM + fields[name].start

    def read(name):
        return f'[lindex [read_memory {address(name)} 32 1] 0]'

    queue = fields['queue']
    data = command.encode() + b'\r'
    if queue.start % 4 or queue.stop - queue.start != 64 or len(data) > 64:
        raise SystemExit('need an aligned 64-byte console queue and a command of at most 63 bytes')
    steps = []
    for keys in (b'\r', data):
        # First Enter starts the default console=ask shell. Only replace an
        # empty queue and only send the command after a shell has started.
        if keys != b'\r':
            steps.append(f'if {{!{read("shell_task")}}} {{resume; error {{console unavailable}}}}')
        words = ' '.join(hex(x) for x in struct.unpack('<16I', keys.ljust(64, b'\0')))
        steps += [
            f'if {{{read("head")} != {read("tail")}}} {{resume; error {{console busy}}}}',
            f'write_memory {address("queue")} 32 {{{words}}}',
            f'mww {address("tail")} 0', f'mww {address("head")} {len(keys)}',
            'resume', 'sleep 1000', 'halt', 'wait_halt 1000']
    return steps


def snapshot(wait, command):
    fields = symbols(bool(command))
    length = (max(s.stop for s in fields.values()) + 3) & ~3
    image = BUILD / 'nnnix.bin'
    with tempfile.TemporaryDirectory() as tmp:
        dump = Path(tmp) / 'state.bin'
        # Verify before interpreting addresses. Always release the MCU, even
        # when APROM and the local build are different or the dump fails.
        steps = flash.APROM_ENTRY + [
            f'if {{[catch {{verify_image {{{image}}} 0 bin}}]}} {{reset run; error {{firmware mismatch; run make flash}}}}',
            'reset run', f'sleep {wait * 1000}', 'halt', 'wait_halt 1000']
        if command:
            steps += console_steps(fields, command)
        steps += [
            f'if {{[catch {{dump_image {{{dump}}} 0x{RAM:x} {length}}}]}} {{resume; error {{RAM read failed}}}}',
            'resume', 'shutdown']
        result = flash.run_openocd(steps, BUILD / 'status.log')
        if result.returncode or not dump.exists() or dump.stat().st_size != length:
            raise SystemExit(result.stdout[-1600:])
        data = dump.read_bytes()
    return {name: data[region] for name, region in fields.items()}


def main():
    global BUILD
    parser = argparse.ArgumentParser(description=__doc__)
    profile = parser.add_mutually_exclusive_group()
    profile.add_argument('--standard', '--compact', dest='compact', action='store_true',
                         help='use the Standard image and map (--compact is the legacy alias)')
    profile.add_argument('--diagnostic', dest='compact', action='store_false',
                         help='use the Diagnostic image and map (the default)')
    parser.set_defaults(compact=False)
    parser.add_argument('--wait', type=int, default=6, help='seconds after reset (default 6)')
    parser.add_argument('--command', help='type one command on the LCD console after boot and show its screen')
    args = parser.parse_args()
    if args.compact:
        BUILD = BUILD / 'compact'
    if not 1 <= args.wait <= 120:
        parser.error('--wait must be between 1 and 120 seconds')
    if args.command and not args.command.isprintable():
        parser.error('use a single printable line')
    wait = max(11, args.wait) if args.command else args.wait
    state = snapshot(wait, args.command)
    ring = state['ring']
    head = int.from_bytes(state['ring_head'], 'little')
    start = head % len(ring)
    log = ring[:head] if head <= len(ring) else ring[start:] + ring[:start]
    print(log.decode(errors='replace').rstrip())
    ticks = int.from_bytes(state['jiffies'], 'little')
    if ticks < 500 or not head:
        raise SystemExit('kernel did not reach a stable boot')
    if args.command:
        vt = state['vt']
        cols, rows = vt[320:322]  # kernel/vt.h: 10 rows of 32 characters
        if (cols, rows) not in ((21, 8), (32, 10)):
            raise SystemExit('unexpected console dimensions')
        print('--- LCD ---')
        for row in range(rows):
            print(vt[row * 32:row * 32 + cols].decode(errors='replace').rstrip())
        print('-----------')
    flags, ch376, link = state['modules']
    print(f'Uptime {ticks} ms | CH376S {"present" if ch376 else "not detected"}')
    if not flags & 2:
        print('W5500 not detected')
        return
    net = state['net_cfg']
    print(f'W5500 {net[:6].hex(":")} | link {"up" if link & 1 else "down"} | IP {ipaddress.IPv4Address(net[6:10])}')


if __name__ == '__main__':
    main()
