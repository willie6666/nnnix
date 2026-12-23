/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>

#include "../../bin/vox_world.h"

int main(void)
{
    /* Two legal endpoint coordinates can differ by > 524,288 blocks.
     * Reject before converting the Q5 delta to an int32_t Q12 offset. */
    const int32_t east[3] = { 16777216, 160, 352 };
    const int32_t west[3] = { -16777216, 160, 352 };
    const int32_t west_eye[3] = { -524000 * 4096, 23020, 34816 };
    const int32_t east_eye[3] = { 524000 * 4096, 23020, 34816 };
    vw_mob_frame(0, east, west_eye, 230, 333);
    vw_mob_frame(1, west, east_eye, 230, 333);
    assert(!vw_mob_active);

    /* Rejecting those slots must not prevent valid local boxes. Preserve
     * the fractional part of the camera position while casting +Z. */
    const int32_t eye[3] = { 34816, 23020, 34817 };
    const int32_t local[3] = { 272, 160, 352 };
    const struct vw_ray ray = { .d = {0, 0, 4096}, .inv = {0, 0, 4096},
                                .tmax = 3 * 4096 };
    vw_mob_frame(2, local, eye, 230, 333);
    assert(vw_mob_active == 4u);
    assert((vw_mob_cast(&ray, ray.tmax) >> 2) == 3u);
    assert(!vw_mob_cast(&ray, 2 * 4096));

    puts("vox mob bounds: extreme world deltas and fractional local ray passed");
    return 0;
}
