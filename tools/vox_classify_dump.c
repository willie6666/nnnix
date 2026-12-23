/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Host-only reference/generation probe; little-endian regardless of host. */
#include <stdio.h>
#include "../bin/vox_world.h"

int main(void)
{
    for (unsigned i = 0; i <= 65536; ++i) {
        unsigned code = i == 65536 ? VD_DETAIL_END : vw_detail_code(i);
        putchar(code & 255);
        putchar(code >> 8);
    }
    return ferror(stdout) || fflush(stdout) != 0;
}
