/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "../../bin/vox_world.h"
#include <assert.h>
#include <stdio.h>

static struct vw w;

static void reset(void)
{
    vw_reset(&w, 0, 5, 0);
    vw_detail_move(&w, 0, 5, 0, 1);
}

static void blocks(int32_t x, int32_t y, int32_t z, unsigned word)
{
    uint8_t le[] = { (uint8_t)word, (uint8_t)(word >> 8) };
    vw_blocks(&w, x >> 4, z >> 4, (unsigned)y >> 4,
              ((unsigned)y & 15) * 256 + ((unsigned)z & 15) * 16 + ((unsigned)x & 15), le, 1);
}

static int cast(const int32_t eye[3], int a, int sign, struct vw_hit *h)
{
    struct vw_ray r = { .tmax = 5 << 12 };
    r.d[a] = sign * 4096;
    for (int i = 0; i < 3; ++i) r.inv[i] = vw_inv(r.d[i]);
    return vw_cast(&w, eye, &r, h);
}

int main(void)
{
    struct vw_hit h;
    const unsigned faces[] = { 0xaa, 0x55, 0xcc, 0x33 };
    reset();
    for (unsigned meta = 0; meta < 8; ++meta) {
        /* All four orientations and both vertical variants. */
        blocks(-1, 5, -1, 53u << 4 | meta);
        unsigned detail = vw_detail_at(&w, -1, 5, -1);
        assert(detail == VD_STAIR + meta);
        assert(vw_shape(detail) == (faces[meta & 3] | (meta & 4 ? 240u : 15u)));
    }
    reset();
    blocks(0, 5, 0, 53u << 4 | 2);       /* rises toward south */
    blocks(0, 5, 1, 53u << 4 | 0);       /* perpendicular front -> outer corner */
    assert(vw_stair_shape_at(&w, 0, 5, 0, VD_STAIR + 2) == 0x8f);
    blocks(-1, 5, 0, 53u << 4 | 2);      /* matching side suppresses outer cut */
    assert(vw_stair_shape_at(&w, 0, 5, 0, VD_STAIR + 2) == 0xcf);
    blocks(-1, 5, 0, 0);
    blocks(0, 5, 1, 53u << 4 | 4);       /* reversed half does not join */
    blocks(0, 5, -1, 53u << 4 | 0);
    assert(vw_stair_shape_at(&w, 0, 5, 0, VD_STAIR + 2) == 0xef);
    blocks(1, 5, 0, 53u << 4 | 2);       /* matching side suppresses inner fill */
    assert(vw_stair_shape_at(&w, 0, 5, 0, VD_STAIR + 2) == 0xcf);
    blocks(1, 5, 0, 0);
    blocks(0, 5, 0, 53u << 4 | 6);       /* upside-down outer join */
    assert(vw_stair_shape_at(&w, 0, 5, 0, VD_STAIR + 6) == 0xf8);

    reset();
    blocks(0, 5, 0, 85u << 4);
    int32_t rail[] = { 512, 5 * 4096 + 1792, -2048 };
    assert(!cast(rail, 2, 1, &h));       /* misses isolated post */
    blocks(-1, 5, 0, 188u << 4);         /* oak connects to spruce */
    assert(vw_fence_links(&w, 0, 5, 0, VD_FENCE_WOOD) == 2);
    assert(cast(rail, 2, 1, &h) && h.b[0] == 0 && h.b[2] == 0 && h.t == 3840);
    rail[1] = 5 * 4096 + 2560;
    assert(!cast(rail, 2, 1, &h));       /* visible gap between rails */
    rail[1] = 5 * 4096 + 3328;
    assert(cast(rail, 2, 1, &h) && h.t == 3840);
    blocks(-1, 5, 0, 113u << 4);        /* wood and nether brick don't connect */
    assert(!cast(rail, 2, 1, &h));
    blocks(-1, 5, 0, 107u << 4);
    assert(vw_fence_links(&w, 0, 5, 0, VD_FENCE_WOOD) == 2);
    blocks(-1, 5, 0, 20u << 4);
    assert(vw_fence_links(&w, 0, 5, 0, VD_FENCE_WOOD) == 0);
    blocks(-1, 5, 0, 86u << 4);
    assert(vw_fence_links(&w, 0, 5, 0, VD_FENCE_WOOD) == 0);
    blocks(-1, 5, 0, 21u << 4);         /* another supported opaque catalogue material */
    assert(vw_fence_links(&w, 0, 5, 0, VD_FENCE_WOOD) == 2);
    blocks(-1, 5, 0, 62u << 4);         /* opaque block without a starter texture */
    assert(vw_fence_links(&w, 0, 5, 0, VD_FENCE_WOOD) == 2);
    reset();
    blocks(0, 5, 0, 44u << 4 | 8);
    int32_t lower_space[] = { 2048, 5 * 4096 + 1024, 2048 };
    /* Eye starts in the empty bottom octants of an upper slab. */
    assert(cast(lower_space, 1, 1, &h));
    assert(h.b[1] == 5 && h.axis == 1 && h.step == 1 && h.t == 1024);
    blocks(0, 5, 0, 44u << 4);
    int32_t upper_space[] = { 2048, 5 * 4096 + 3072, 2048 };
    assert(cast(upper_space, 1, -1, &h));
    assert(h.b[1] == 5 && h.axis == 1 && h.step == -1 && h.t == 1024);
    /* The ring retains the shared region across a signed X/Z tile seam,
     * but masks the same index when it refers to a newly entered cell. */
    blocks(-4, 5, -4, 17u << 4);
    blocks(-2, 5, -2, 3u << 4);
    assert(vw_detail_at(&w, -4, 5, -4) == VD_LOG);
    assert(vw_detail_move(&w, 2, 5, 2, 0));
    assert(vw_detail_at(&w, 4, 5, 4) == 0);
    assert(vw_detail_at(&w, -2, 5, -2) == VD_DIRT);
    assert(!vw_detail_move(&w, 3, 5, 3, 0));
    vw_detail_clear(&w, -1, -1);
    assert(vw_detail_at(&w, -2, 5, -2) == 0);
    vw_detail_store(&w, 0, 5, 0, 255);
    assert(vw_detail_at(&w, 0, 5, 0) == 0);
    vw_detail_move(&w, 2, 5, 2, 1);
    assert(vw_detail_at(&w, 0, 5, 0) == 0);
    puts("test_vox_detail: stair joins, fence rails, slab rays and rolling cache passed");
    return 0;
}
