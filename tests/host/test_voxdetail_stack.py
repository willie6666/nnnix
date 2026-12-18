#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Check a lower bound on the ARM task stack; not a whole-program proof.

Build and run with `make test-voxdetail-stack` using the ARM LLVM toolchain.
The linked stack sizes cover the stair ray, not other routes or syscalls.
"""
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / 'tools'))
from mknxe import validate_nxe  # noqa: E402

# Source path for a ray hitting a stair in the near window. Keep this list
# aligned with the live calls; missing symbols require reviewing the path.
STAIR_RAY = (
    '_start', 'main', 'cmd_voxdetail', 'finish_session', 'vr_column',
    'vw_cast_render', 'cast_detail', 'cast_special', 'vw_special_state',
    'vw_stair_shape_at', 'detail_along', 'vw_detail_at', 'in_detail',
)

# The audited Standard build enters through spawn_entry (no frame), then
# arch_call_sb (two words). arch/nuc140/switch.c saves sixteen words on
# a task switch, plus a possible hardware alignment word.
ARCH_CALL_SB = 8
SAVED_CONTEXT = 64 + 4
SAFETY_MARGIN = 64  # extra room beyond the kernel's red zone for this path


def main(readelf, elf, nxe):
    output = subprocess.check_output([readelf, '--stack-sizes', elf], text=True)
    frames = {}
    for row in output.splitlines():
        match = re.fullmatch(r'\s*(\d+)\s+(.+)', row)
        if match:
            for name in match[2].split(', '):
                frames[name] = max(int(match[1]), frames.get(name, 0))

    missing = set(STAIR_RAY) - frames.keys()
    if missing:
        raise SystemExit('Recheck the compiled stair ray stack path; missing: ' + ', '.join(sorted(missing)))

    header = (ROOT / 'kernel/task.h').read_text()
    redzone = int(re.search(r'^#define TASK_REDZONE\s+(\d+)u', header, re.M)[1])
    depth = sum(frames[name] for name in STAIR_RAY)
    required = depth + ARCH_CALL_SB + SAVED_CONTEXT + redzone
    _text, _data, reserved = validate_nxe(Path(nxe).read_bytes())
    print(f'Vox detail ARM stair ray: {depth} B of frames, {required} B including context and red zone, '
          f'{reserved} B reserved', flush=True)
    if reserved < required + SAFETY_MARGIN:
        raise SystemExit(f'voxdetail stack needs at least {required + SAFETY_MARGIN} B for the stair ray and headroom')


if __name__ == '__main__':
    main(*sys.argv[1:])
