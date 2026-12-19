// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef NNNIX_GRAY4_MASKS_H
#define NNNIX_GRAY4_MASKS_H
#include <stdint.h>
#define NNGRAY4_US 10549u
#define NNGRAY4_PHASES 3u

/* Rows dark at levels 1 and 2, per phase and column x & 7. Values
 * follow (phase + Bayer[y][x] * 3 / 64) % 3 < level (see test_grayshow). */
static const uint8_t nngray4_phase_masks[NNGRAY4_PHASES][2][8] = {
    { { 0x55, 0x22, 0x55, 0x08, 0x55, 0x22, 0x55, 0x80 }, { 0x55, 0xbb, 0x55, 0xef, 0x55, 0xbb, 0x55, 0xff } },
    { { 0xaa, 0x44, 0xaa, 0x10, 0xaa, 0x44, 0xaa, 0x00 }, { 0xff, 0x66, 0xff, 0x18, 0xff, 0x66, 0xff, 0x80 } },
    { { 0x00, 0x99, 0x00, 0xe7, 0x00, 0x99, 0x00, 0x7f }, { 0xaa, 0xdd, 0xaa, 0xf7, 0xaa, 0xdd, 0xaa, 0x7f } },
};

/* Horizontally duplicated ray pixels plus the stable one-pixel crosshair. */
static inline void nn_gray4_scan_row(uint8_t row[128], const uint8_t pair[2][64],
                                    unsigned phase, unsigned p)
{
    const uint8_t (*m)[8] = nngray4_phase_masks[phase];
    const uint8_t *lo = pair[0], *hi = pair[1];
    for (unsigned x = 0; x < 128; x += 2) {
        unsigned l = lo[x >> 1], h = hi[x >> 1], both = l & h, k = x & 7;
        row[x] = (uint8_t)(both | (l & m[0][k]) | (h & m[1][k]));
        row[x + 1] = (uint8_t)(both | (l & m[0][k+1]) | (h & m[1][k+1]));
    }
    /* Same one-pixel crosshair as the foreground render path. */
    if (p == 3u) row[64] = (uint8_t)((row[64] & 0x3fu) | (0xc0u & ~hi[32]));
    if (p == 4u) for (unsigned x = 62; x <= 66; ++x) {
        unsigned bits = x == 64 ? 7u : 1u;
        row[x] = (uint8_t)((row[x] & ~bits) | (bits & ~hi[x >> 1]));
    }
}
#endif
