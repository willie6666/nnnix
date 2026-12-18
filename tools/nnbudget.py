#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Record or compare linked NUC140 firmware and NXE resource usage."""
import argparse
import json
from pathlib import Path
import subprocess

from mknxe import NATIVE_IMAGES, validate_nxe


def sections(elf, size):
    rows = subprocess.check_output([size, '-A', str(elf)], text=True)
    return {parts[0]: int(parts[1]) for row in rows.splitlines()
            if len(parts := row.split()) >= 3 and parts[0].startswith('.')}


def measure(build, size, nm):
    result = {}
    for profile, path in [('Standard', build / 'compact'), ('Diagnostic', build)]:
        flash = (path / 'nnnix.bin').stat().st_size
        elf = path / 'nnnix.elf'
        sec = sections(elf, size)
        symbols = subprocess.check_output(
            [nm, '--defined-only', str(elf)], text=True)
        bounds = {row.split()[-1]: int(row.split()[0], 16)
                  for row in symbols.splitlines() if row.endswith((' __heap_start', ' __heap_end'))}
        result.update({
            f'{profile} APROM': flash,
            f'{profile} .text': sec['.text'],
            f'{profile} static SRAM': sum(sec.get(s, 0) for s in ('.data', '.bss', '.noinit')),
            f'{profile} heap capacity': bounds['__heap_end'] - bounds['__heap_start'],
            f'{profile} XIP free': 131072 - ((flash + 511) & ~511),
        })
    result['LDROM image'] = (build / 'boot.bin').stat().st_size
    result.update(program_budgets(build))
    return result


def program_budgets(build):
    result = {}
    programs = sorted((build / 'bin').glob('*.nxe'))
    detail = build / 'experimental' / 'voxdetail.nxe'
    if detail.is_file():  # Optional build; older baselines do not have this target.
        programs.append(detail)
    for program in programs:
        name = program.stem
        if name == 'lcd':  # retired; see nnsize.py
            continue
        text, ram, stack = validate_nxe(program.read_bytes(), native=name if name in NATIVE_IMAGES else None)
        if program == detail:
            name = 'experimental/voxdetail'
            result[f'{name} text'] = text  # Page rounding can hide a near-full slot.
        result[f'{name} XIP slot'] = (text + 32 + 511) & ~511
        result[f'{name} static SRAM'] = ram
        result[f'{name} NXE stack field' if name in NATIVE_IMAGES else f'{name} stack reservation'] = stack
    return result


def report(current, base):
    rows = ['| Resource (bytes) | Current | Change |', '| --- | ---: | ---: |']
    for key, value in current.items():
        delta = 'new' if key not in base else f'{value - base[key]:+d}'
        rows.append(f'| {key} | {value:,} | {delta if base else "—"} |')
    for key in sorted(base.keys() - current.keys()):
        rows.append(f'| {key} | — | removed |')
    return '\n'.join(rows)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--build', type=Path, default=Path('build'))
    parser.add_argument('--size', default='llvm-size')
    parser.add_argument('--nm', default='llvm-nm')
    parser.add_argument('--write', type=Path)
    parser.add_argument('--base', type=Path)
    args = parser.parse_args()
    current = measure(args.build, args.size, args.nm)
    base = json.loads(args.base.read_text()) if args.base else {}
    if args.write:
        args.write.write_text(json.dumps(current, indent=2) + '\n')
    else:
        print(report(current, base))


if __name__ == '__main__':
    main()
