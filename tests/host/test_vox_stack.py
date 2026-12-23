#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Check a lower bound on the ARM task stack; not a whole-program proof.

Build and run with `make test-vox-stack` using the ARM LLVM toolchain.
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
    '_start', 'main', 'cmd_vox', 'finish_session', 'vr_column',
    'vw_cast_shaded', 'cast_detail', 'cast_special', 'vw_special_state',
    'vw_stair_shape_at', 'detail_along', 'vw_detail_at', 'in_detail',
)

# The audited Standard build enters through spawn_entry (no frame), then
# arch_call_sb (two words). arch/nuc140/switch.c saves sixteen words on
# a task switch, plus a possible hardware alignment word.
ARCH_CALL_SB = 8
SAVED_CONTEXT = 64 + 4
SAFETY_MARGIN = 64  # extra room beyond the kernel's red zone for this path
# Data and BSS. With 5,956 bytes the board's heap has 120 bytes left while a
# column's two files are open. The second takes 224: with 6,208 it could not
# be opened, and no column kept its exact shapes.
STATIC_MAX = 6016


def main(readelf, elf, nxe):
    output = subprocess.check_output([readelf, '--stack-sizes', elf], text=True)
    frames = {}
    for row in output.splitlines():
        match = re.fullmatch(r'\s*(\d+)\s+(.+)', row)
        if match:
            for name in match[2].split(', '):
                frames[name] = max(int(match[1]), frames.get(name, 0))

    paths = {'stair ray': STAIR_RAY}
    # The same stair can be selected from use(), whose own stack
    # and vw_cast wrapper differ from the rendering path.
    paths['attack obstruction ray'] = (*STAIR_RAY[:4], 'use', 'vw_cast', *STAIR_RAY[5:])
    paths['attack mob ray'] = (*STAIR_RAY[:4], 'use', 'vw_mob_cast', 'cast_box', 'plane_t')
    paths['attack pose encoding'] = (*STAIR_RAY[:4], 'use', 'send_move', 'put_real', 'put_be', 'put')
    paths['attack send (user frames)'] = (*STAIR_RAY[:4], 'use', 'send_move', 'send')
    paths['mob ray'] = (*STAIR_RAY[:5], 'vw_mob_cast', 'cast_box', 'plane_t')
    # Cache maintenance may now refresh the display from nested file
    # loops. Account for the larger menu page rather than only terrain.
    show = ('vox_refresh', 'ui_page', 'panel')
    paths['gray during cache reload'] = (*STAIR_RAY[:4], 'follow', 'vs_load', 'load', *show)
    paths['gray during cache writeback'] = (*STAIR_RAY[:4], 'follow', 'vs_save', 'save', *show)
    # A valid entity packet performs bounded fixed reads, no event callback.
    # be32 / want are parallel leaves, not nested frames.
    paths['mob packet (position)'] = (*STAIR_RAY[:4], 'vp_feed', 'step', 'be32')
    paths['mob packet (eviction)'] = (*STAIR_RAY[:4], 'vp_feed', 'step', 'mob_distance')
    paths['mob asset (user frames)'] = (*STAIR_RAY[:4], 'mobs_frame', 'load_mob')
    paths['mob packet (read)'] = (*STAIR_RAY[:4], 'vp_feed', 'step', 'want')
    missing = set.union(*(set(path) for path in paths.values())) - frames.keys()
    if missing:
        raise SystemExit('Recheck the compiled stack paths; missing: ' + ', '.join(sorted(missing)))

    header = (ROOT / 'kernel/task.h').read_text()
    redzone = int(re.search(r'^#define TASK_REDZONE\s+(\d+)u', header, re.M)[1])
    _text, _data, reserved = validate_nxe(Path(nxe).read_bytes())
    sections = subprocess.check_output([readelf, '-S', '-W', elf], text=True)
    static = sum(int(size, 16) for size in re.findall(r'\s\.(?:data|bss)\s+\w+\s+\w+\s+\w+\s+(\w+)', sections))
    print(f'{Path(nxe).stem} static RAM: {static} B, at most {STATIC_MAX} B', flush=True)
    if not 0 < static <= STATIC_MAX:
        raise SystemExit('Vox leaves the board too little heap for its column files (docs/VOX.md)')
    for label, path in paths.items():
        depth = sum(frames[name] for name in path)
        required = depth + ARCH_CALL_SB + SAVED_CONTEXT + redzone
        print(f'{Path(nxe).stem} ARM {label}: {depth} B of frames, {required} B including context and red zone, '
              f'{reserved} B reserved', flush=True)
        if reserved < required + SAFETY_MARGIN:
            raise SystemExit(f'{label} needs at least {required + SAFETY_MARGIN} B including headroom')



if __name__ == '__main__':
    main(*sys.argv[1:])
