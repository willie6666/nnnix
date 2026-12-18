/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Probe for mkvoxboxes.py. Outputs little byte records, not native integers. */
#include <stdio.h>
#include "../bin/vox_world.h"

int main(int argc, char **argv)
{
    (void)argv;
    if (argc == 1) {
        for (unsigned mode = 0; mode < 2; ++mode)
            for (unsigned d = VD_EXTRA; d < VD_DETAIL_END; ++d) {
                struct vw_box b;
                int dynamic = vw_is_wall(d) || (d >= VD_VINE_FACES && d < VD_POST_SIGN);
                for (unsigned i = 0; !dynamic && vw_special_box(d, i, mode, &b); ++i) {
                    if (i >= 127) return 1;
                    putchar(1);
                    fwrite(b.lo, 1, 3, stdout); fwrite(b.hi, 1, 3, stdout);
                }
                putchar(0);
            }
    } else {
        /* Include invalid 9-bit codes, all reachable neighbour masks, empty
         * boxes and the first positions beyond each list's end. */
        for (unsigned d = VD_EXTRA; d <= 511; ++d)
            for (unsigned links = 0; links < 256; ++links)
                for (int mode = 0; mode < 2; ++mode)
                    for (unsigned i = 0; i < 8; ++i) {
                        struct vw_box b;
                        int hit = vw_special_box(d | links << 9, i, mode, &b);
                        putchar(hit);
                        if (hit) { fwrite(b.lo, 1, 3, stdout); fwrite(b.hi, 1, 3, stdout); }
                    }
    }
    return ferror(stdout) != 0;
}
