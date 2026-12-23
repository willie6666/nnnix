#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Report firmware and NXE XIP capacity (512-byte pages, 32-byte slot headers)."""
import argparse
from pathlib import Path

from mknxe import NATIVE_IMAGES, validate_nxe


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('image', nargs='?', type=Path, default=Path('build/nnnix.bin'))
    parser.add_argument('--programs', type=Path, default=Path('build/bin'))
    parser.add_argument('--group', action='append', default=[], help='comma-separated NXE names sharing XIP')
    parser.add_argument('--require-group', action='append', default=[], metavar='NAME,NAME',
                        help='fail if listed NXEs cannot share XIP')
    parser.add_argument('--require-edge', action='append', default=[], metavar='NAME,BYTES',
                        help='fail if a required edge-placed service exceeds its slot budget')
    parser.add_argument('--require', action='append', default=[], metavar='NAME',
                        help='fail if this NXE is missing or cannot fit in XIP')
    args = parser.parse_args()
    size = args.image.stat().st_size
    if not 0 < size <= 128 * 1024:
        parser.error('firmware must fit in 128 KiB APROM')
    base = (size + 511) // 512 * 512
    room = 128 * 1024 - base
    print(f'Firmware: {size} B ({size / 1024:.2f} KiB)')
    print(f'XIP: {room} B ({room / 1024:g} KiB), base 0x{base:05x}')
    slots = {}
    metrics = {}
    for path in sorted(args.programs.glob('*.nxe')):
        if path.stem == 'lcd':          # retired; an old build artifact may remain
            continue
        try:
            text, ram, stack = validate_nxe(path.read_bytes(), native=path.stem if path.stem in NATIVE_IMAGES else None)
        except (ValueError, OSError) as exc:
            parser.error(f'{path}: {exc}')
        metrics[path.stem] = text, ram, stack
        slots[path.stem] = (32 + text + 511) // 512 * 512
    if not slots:
        parser.error(f'no NXE programs in {args.programs}; build programs first')
    print('NXE slots (header and page alignment included):')
    for name, span in sorted(slots.items(), key=lambda item: (-item[1], item[0])):
        text, ram, stack = metrics[name]
        print(f'  {name:<10} {span:6} B {"fits" if span <= room else "exceeds XIP"}'
              f'  text {text:5}  data+bss {ram:4}  stack {stack:4}  XIP left {room-span:6} B')
    print(f'All {len(slots)} programs: {sum(slots.values())} B')
    for group in args.group + args.require_group:
        names = set(group.split(','))
        missing = names - slots.keys()
        if missing:
            parser.error('unknown NXE: ' + ', '.join(sorted(missing)))
        needed = sum(slots[name] for name in names)
        print(f'Group {group}: {needed} B, {"fits" if needed <= room else "exceeds XIP"}')
        if group in args.require_group and needed > room:
            parser.error(f'{group} needs {needed - room} more bytes of XIP')
    print('XIP capacity only; runtime RAM and device ownership also limit concurrency.')
    if NATIVE_IMAGES.keys() & slots.keys():
        print('Native service images show their NXE stack field, not the firmware worker stack.')
    for entry in args.require_edge:
        name, budget = entry.split(',')
        limit = room - 1024 - 4096 if budget == 'shell' else int(budget)
        if name not in slots or slots[name] > limit or slots[name] > room:
            parser.error(f'{name} is missing or exceeds its {limit} B service edge slot')
    for name in args.require:
        if name not in slots:
            parser.error(f'missing required NXE: {name}')
        if slots[name] > room:
            parser.error(f'{name} needs {slots[name] - room} more bytes of XIP')


if __name__ == '__main__':
    main()
