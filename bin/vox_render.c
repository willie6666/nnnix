/* SPDX-License-Identifier: GPL-3.0-or-later */
/* vox's renderer (vox_render.h). */
#include "vox_render.h"

#define TMAX (24 << 12)
#define TEX_FAR 7                       /* textures nearer than this many blocks; flat beyond */

static const uint16_t quarter[65] = {
    0, 101, 201, 301, 401, 501, 601, 700, 799, 897, 995, 1092, 1189, 1285, 1380, 1474, 1567, 1660, 1751,
    1842, 1931, 2019, 2106, 2191, 2276, 2359, 2440, 2520, 2598, 2675, 2751, 2824, 2896, 2967, 3035, 3102,
    3166, 3229, 3290, 3349, 3406, 3461, 3513, 3564, 3612, 3659, 3703, 3745, 3784, 3822, 3857, 3889, 3920,
    3948, 3973, 3996, 4017, 4036, 4052, 4065, 4076, 4085, 4091, 4095, 4096,
};

int32_t vr_sin(unsigned a)
{
    unsigned i = a >> 8 & 255, q = i & 63;
    int32_t v = quarter[i & 64 ? 64 - q : q];
    return i & 128 ? -v : v;
}

void vr_forward(unsigned yaw, int32_t *fx, int32_t *fz)
{
    *fx = -vr_sin(yaw);
    *fz = vr_sin(yaw + 16384u);
}

/* How dark a face is, out of 16: by class (dark, light, liquid) and by
 * axis (x sides, tops, z sides); undersides are darker. Beyond the
 * textures, about as dark as the textures nearer. */
static const uint8_t level[3][3] = { { 11, 11, 13 }, { 5, 5, 7 }, { 5, 5, 7 } };

static const uint8_t others[3][2] = { { 1, 2 }, { 2, 0 }, { 0, 1 } };

/* Textures, 8x8, 2 bits a texel (texel c of a row at bits 2c): the
 * level, 0 white to 3 black, as seen on a top or an x side; z sides are
 * half a level darker (a checkerboard with the next). Rows from the top of a side, or from -z
 * on a top. */
enum { T_STONE, T_GRASS, T_SIDE, T_PLANK, T_WATER };
static const uint16_t texture[5][8] = {
    { 0x9aba, 0xadaa, 0xaae9, 0xba6a, 0xaaae, 0xe9aa, 0xaaab, 0xab9a },   /* stone */
    { 0x5959, 0x5655, 0x6546, 0x5595, 0x4559, 0x9655, 0x5565, 0x5956 },   /* grass */
    { 0x5555, 0x9659, 0xaeaa, 0xaaae, 0xaeaa, 0xaaba, 0xbaaa, 0xabae },   /* side */
    { 0x5555, 0x1555, 0x5555, 0xaaaa, 0x5655, 0x5654, 0x5655, 0xaaaa },   /* plank */
    { 0x5555, 0x1569, 0x9596, 0x6a55, 0x5555, 0x6951, 0x9656, 0x55a9 },   /* water */
};

uint8_t vr_frame;
#ifdef VOX_DETAIL
uint8_t vr_atlas_ok;
static struct {
    uint8_t tile[VR_ATLAS_WARM + VR_ATLAS_COOL][VR_ATLAS_BYTES];
    uint8_t tag[VR_ATLAS_COOL], used, request;
} atlas;

void vr_atlas_reset(void)
{
    vr_atlas_ok = atlas.used = atlas.request = 0;
    for (unsigned i = 0; i < VR_ATLAS_COOL; ++i) atlas.tag[i] = 0;
}

unsigned vr_atlas_choose(unsigned *slot)
{
    unsigned used = atlas.used, request = atlas.request;
    atlas.used = atlas.request = 0;
    if (!request) return 0;
    /* Reuse a slot that the preceding frame didn't need. Do not shuffle
     * visible tiles every frame when more than four cold IDs are in view. */
    for (unsigned i = 0; i < VR_ATLAS_COOL; ++i, used >>= 1) {
        if (used & 1u) continue;
        *slot = VR_ATLAS_WARM + i;
        return request;
    }
    return 0;
}

void vr_atlas_store(unsigned slot, unsigned code, const uint8_t tile[VR_ATLAS_BYTES])
{
    for (unsigned i = 0; i < VR_ATLAS_BYTES; ++i) atlas.tile[slot][i] = tile[i];
    if (slot >= VR_ATLAS_WARM) atlas.tag[slot - VR_ATLAS_WARM] = (uint8_t)code;
}

/* State ranges use one representative tile per shape family. Keep the
 * cache key independent from the voxel's orientation/half/connection. */
#define SHAPE_TILES(X) \
    X(VD_SLAB, VD_STAIR, 44) \
    X(VD_STAIR, VD_FENCE_WOOD, 53) \
    X(VD_FENCE_WOOD, VD_FENCE_NETHER, 85) \
    X(VD_FENCE_NETHER, VD_PANE, 113) \
    X(VD_PANE, VD_TINT_PANE, 102) \
    X(VD_TINT_PANE, VD_BARS, 160) \
    X(VD_BARS, VD_GATE, 101) \
    X(VD_GATE, VD_DOOR, 107) \
    X(VD_DOOR, VD_TRAP, 64) \
    X(VD_TRAP, VD_SNOW, 96) \
    X(VD_SNOW, VD_CARPET, 78) \
    X(VD_CARPET, VD_RAIL, 171) \
    X(VD_RAIL, VD_PLATE, 66) \
    X(VD_PLATE, VD_LILY, 70) \
    X(VD_LILY, VD_CROP, 111) \
    X(VD_CROP, VD_BED, 59) \
    X(VD_BED, VD_SENSOR, 26) \
    X(VD_SENSOR, VD_CHEST, 151) \
    X(VD_CHEST, VD_CACTUS, 54) \
    X(VD_CACTUS, VD_CAKE, 81) \
    X(VD_CAKE, VD_LADDER, 92) \
    X(VD_LADDER, VD_SLOPE_RAIL, 65) \
    X(VD_TORCH, VD_TORCH_RED, 50) \
    X(VD_TORCH_RED, VD_TORCH_OFF, 76) \
    X(VD_TORCH_OFF, VD_SWITCH, 75) \
    X(VD_SWITCH, VD_SWITCH_ON, 69) \
    X(VD_SWITCH_ON, VD_WIRE, 69) \
    X(VD_WIRE, VD_WIRE_ON, 55) \
    X(VD_WIRE_ON, VD_LEGACY_END, 55)

enum {
    G_NONE = VR_ATLAS_SHAPES - 1,
#define G_KEY(lo, hi, id) G_##lo,
    SHAPE_TILES(G_KEY)
#undef G_KEY
    G_END
};
enum { G_WET = G_END + VD_EXTRA_STATE - VD_EXTRA - 1, G_MOSS };
_Static_assert(VR_MATERIAL_COUNT < VR_ATLAS_SHAPES && G_MOSS < 256, "Vox atlas key overlaps");

unsigned vr_atlas_shape_word(unsigned key)
{
    static const uint8_t ids[] = {
#define G_ID(lo, hi, id) id,
        SHAPE_TILES(G_ID)
#undef G_ID
    };
    /* Shared crop geometry uses mature wheat, not the seedling. */
    if (key == G_VD_CROP) return 59u << 4 | 7;
    if (key == G_WET) return 60u << 4 | 7;
    unsigned id = 0;
    if (key >= G_END && key < G_WET) id = vx_ids[key - G_END];
    else if (key == G_MOSS) id = 139;
    else if (key - VR_ATLAS_SHAPES < sizeof ids) id = ids[key - VR_ATLAS_SHAPES];
    /* Use the ordinary tallgrass state; 31:0 is dead bush. */
    unsigned meta = (id == 31 || key == G_MOSS) ? 1u :
                    key == G_VD_WIRE_ON ? 15u : key == G_VD_SWITCH_ON ? 8u : 0u;
    return (id << 4) | meta;
}

static const uint8_t *atlas_tile(unsigned code)
{
    static const uint8_t shape_key[] = {
#define G_MAP(lo, hi, id) [(lo)-VD_SLAB ... (hi)-VD_SLAB-1] = G_##lo,
        SHAPE_TILES(G_MAP)
        [VD_SLOPE_RAIL - VD_SLAB ... VD_DOUBLE_CHEST - VD_SLAB - 1] = G_VD_RAIL,
        [VD_DOUBLE_CHEST - VD_SLAB ... VD_TORCH - VD_SLAB - 1] = G_VD_CHEST,
#undef G_MAP
    };
    if (code > VD_EXTRA && code < VD_DETAIL_END) {
        if (code == VD_WET_FARMLAND) code = G_WET;
        else if (code == VD_MOSSY_WALL) code = G_MOSS;
        else code = G_END + vx_base(code) - VD_EXTRA - 1;
    } else if (code >= VD_SLAB && code < VD_LEGACY_END) code = shape_key[code - VD_SLAB];
    else if (!code || code > VR_MATERIAL_COUNT) return 0;
    if (code <= VR_ATLAS_WARM) return atlas.tile[code - 1];
    for (unsigned i = 0; i < VR_ATLAS_COOL; ++i) {
        if (atlas.tag[i] != code) continue;
        atlas.used |= (uint8_t)(1u << i);
        return atlas.tile[VR_ATLAS_WARM + i];
    }
    if (!atlas.request) atlas.request = (uint8_t)code;
    return 0;
}
#endif

/* The tone of a face where the ray hits it, 0 (white) to 6 (black). */
static unsigned shade(const struct vw *w, const int32_t eye[3], const struct vw_ray *r, const struct vw_hit *h
#ifdef VOX_MOB
                      , unsigned detail
#endif
                      )
{
    unsigned a = h->axis;
    int32_t t = h->t, lv = level[h->cls - 1][a], fr[2];
    int below = a == 1 && h->step > 0;
    if (below) lv += 4;                                 /* seen from below */
    if (t < (11 << 12)) {
        /* Near an edge of the face is dark. A line about a pixel wide: half a
         * pixel each side, more along the direction the face is seen aslant. */
        for (unsigned k = 0; k < 2; ++k) {
            unsigned o = others[a][k];
            /* Rays are a pixel apart down and two across; a line along y
             * stands upright on the screen, so it is drawn wider. */
            int32_t half = o == 1 ? t >> 7 : (t >> 7) + (t >> 8);
            int32_t f = (eye[o] + (t * r->d[o] >> 12)) & 4095, d = r->d[o] < 0 ? -r->d[o] : r->d[o];
            int32_t ew = half + ((((half * d) >> 12) * (r->inv[a] >> 10)) >> 2);
            if (ew > 600) ew = 600;
            if (f < ew || f > 4095 - ew) return 6;
            fr[k] = f;
        }
        if (t < (TEX_FAR << 12) && !below) {
            /* The texel: on a side, the row from y (others: y z, or x y);
             * on a top, from z. */
            unsigned row = (unsigned)(a == 2 ? fr[1] : fr[0]) >> 9, col = (unsigned)(a == 2 ? fr[0] : fr[1]) >> 9, k;
            if (a != 1) row = 7 - row;
#ifdef VOX_DETAIL
            unsigned tone;
#ifndef VOX_MOB
            unsigned detail = vw_detail_at(w, h->b[0], h->b[1], h->b[2]);
#endif
            unsigned n = detail - VD_EXTRA_STATE;
            if (a == 1 && n < 16) {                 /* inverse of the diode geometry rotation */
                if (n & 1) { unsigned r0 = row; row = 7 - col; col = r0; }
                if (n & 2) { row = 7 - row; col = 7 - col; }
            }
            if (vr_atlas_ok) {
                const uint8_t *tile = atlas_tile(detail);
                if (tile) {
                    if (h->cls == VW_LIQUID) col = (col + vr_frame) & 7;
                    tone = 2 * (tile[2 * row + (col >> 2)] >> (2 * (col & 3)) & 3) + (a == 2);
                    if (vr_atlas_ok == 2) return tone;  /* actual per-state tile */
                    goto powered_tone;
                }
            }
#endif
            if (h->cls == VW_DARK) k = T_STONE;
            else if (h->cls == VW_LIQUID) { k = T_WATER; col = (col + vr_frame) & 7; }
            else if (vw_get(w, h->b[0], h->b[1] + 1, h->b[2]) != VW_AIR) k = T_PLANK;
            else k = a == 1 ? T_GRASS : T_SIDE;
#ifdef VOX_DETAIL
            tone = 2 * (texture[k][row] >> (2 * col) & 3) + (a == 2);
powered_tone:
            /* Neither a legacy tile nor the built-in fallback on a cold
             * VXT2 miss has per-state texels. */
            if (detail == VD_WIRE_ON || (detail >= VD_SWITCH_ON && detail < VD_WIRE) ||
                detail == VD_ID_94 || detail == VD_ID_150 ||
                (n < 16 && (n & 4))) tone >>= 1;
            return tone;
#else
            return 2 * (texture[k][row] >> (2 * col) & 3) + (a == 2);
#endif
        }
    } else if (t > (14 << 12)) {
        lv -= (t - (14 << 12)) >> 13;                   /* fog: a level lighter every 2 blocks from 14 */
        if (lv < 0) lv = 0;
    }
    return (unsigned)(lv * 6 + 8) >> 4;
}

#ifdef VOX_DETAIL
/* Reciprocal curvature falls as k rises. Double the knot spacing at each
 * power of two, keeping the same accuracy bound with 256 fewer table bytes.
 * q represents normalized k in Q6; all three interpolants use Q8 weights. */
/* Read-only XIP lookup; no copy of the knots in scarce SRAM. */
static const uint16_t vr_detail_recip[97] = {
    32768, 31775, 30840, 29959, 29127, 28340, 27594, 26887, 26214, 25575, 24966,
    24385, 23831, 23302, 22795, 22310, 21845, 21400, 20972, 20560, 20165, 19784,
    19418, 19065, 18725, 18396, 18079, 17772, 17476, 17190, 16913, 16644, 16384,
    15888, 15420, 14980, 14564, 14170, 13797, 13443, 13107, 12788, 12483, 12193,
    11916, 11651, 11398, 11155, 10923, 10700, 10486, 10280, 10082, 9892, 9709,
    9533, 9362, 9198, 9039, 8886, 8738, 8595, 8456, 8322, 8192, 7944,
    7710, 7490, 7282, 7085, 6899, 6722, 6554, 6394, 6242, 6096, 5958,
    5825, 5699, 5578, 5461, 5350, 5243, 5140, 5041, 4946, 4855, 4766,
    4681, 4599, 4520, 4443, 4369, 4297, 4228, 4161, 4096,
};

/* The rare values outside the reciprocal table use exact division. */
static int32_t inv_edge(uint32_t a) { return a < 5 ? 1 << 22 : (int32_t)((1u << 24) / a); }
int32_t vr_inv(int32_t d)
{
    uint32_t a = d < 0 ? 0u - (uint32_t)d : (uint32_t)d;
    if (a - 16u >= 8176u) return inv_edge(a);
    /* Normalize with one shift, then undo it with the matching scale.
     * The final >> 1 also keeps the former +1 rounding at scale zero. */
    unsigned shift = a < 128 ? 6 : a < 1024 ? 3 : 0;
    unsigned q = a << (shift + 1), k, f;
    if (q < 4096) { k = (q >> 6) - 32; f = (q & 63) << 2; }
    else if (q < 8192) { k = q >> 7; f = (q & 127) << 1; }
    else { k = (q >> 8) + 32; f = q & 255; }
    unsigned v = vr_detail_recip[k];
    v -= ((v - vr_detail_recip[k + 1]) * f + 128) >> 8;
    return (int32_t)((v + (shift == 0)) << shift >> 1);
}
#else
/* 2^20 / k for k = 32..256 (tools: round(2**20 / k)). */
static const uint16_t recip[225] = {
    32768, 31775, 30840, 29959, 29127, 28340, 27594, 26887, 26214, 25575, 24966, 24385, 23831, 23302, 22795,
    22310, 21845, 21400, 20972, 20560, 20165, 19784, 19418, 19065, 18725, 18396, 18079, 17772, 17476, 17190,
    16913, 16644, 16384, 16132, 15888, 15650, 15420, 15197, 14980, 14769, 14564, 14364, 14170, 13981, 13797,
    13618, 13443, 13273, 13107, 12945, 12788, 12633, 12483, 12336, 12193, 12053, 11916, 11782, 11651, 11523,
    11398, 11275, 11155, 11038, 10923, 10810, 10700, 10592, 10486, 10382, 10280, 10180, 10082, 9986, 9892,
    9800, 9709, 9620, 9533, 9447, 9362, 9279, 9198, 9118, 9039, 8962, 8886, 8812, 8738, 8666,
    8595, 8525, 8456, 8389, 8322, 8257, 8192, 8128, 8066, 8004, 7944, 7884, 7825, 7767, 7710,
    7654, 7598, 7544, 7490, 7437, 7384, 7333, 7282, 7232, 7182, 7133, 7085, 7037, 6991, 6944,
    6899, 6853, 6809, 6765, 6722, 6679, 6637, 6595, 6554, 6513, 6473, 6433, 6394, 6355, 6317,
    6279, 6242, 6205, 6168, 6132, 6096, 6061, 6026, 5992, 5958, 5924, 5891, 5858, 5825, 5793,
    5761, 5730, 5699, 5668, 5638, 5607, 5578, 5548, 5519, 5490, 5461, 5433, 5405, 5377, 5350,
    5323, 5296, 5269, 5243, 5217, 5191, 5165, 5140, 5115, 5090, 5066, 5041, 5017, 4993, 4970,
    4946, 4923, 4900, 4877, 4855, 4832, 4810, 4788, 4766, 4745, 4723, 4702, 4681, 4660, 4640,
    4619, 4599, 4579, 4559, 4539, 4520, 4500, 4481, 4462, 4443, 4424, 4406, 4387, 4369, 4351,
    4333, 4315, 4297, 4280, 4263, 4245, 4228, 4211, 4194, 4178, 4161, 4145, 4128, 4112, 4096,
};

int32_t vr_inv(int32_t d)
{
    uint32_t a = d < 0 ? 0u - (uint32_t)d : (uint32_t)d, k, f;
    if (a - 16u >= 8192u - 16u) return a < 5 ? 1 << 22 : (int32_t)((1u << 24) / a);
    if (a < 128) return (int32_t)recip[2 * a - 32] << 5;
    if (a < 1024) {
        k = (a >> 2) - 32; f = a & 3;
        return (int32_t)(recip[k] * (4 - f) + recip[k + 1] * f);
    }
    k = (a >> 5) - 32; f = a & 31;
    return (int32_t)((recip[k] * (32 - f) + recip[k + 1] * f + 32) >> 6);
}
#endif

/* For aiming, level views and vertical steps we need the exact floor.
 * Correct the table estimate with 32-bit products. The fallback in vr_inv
 * is already exact outside the table (including INT32_MIN). */
int32_t vw_inv(int32_t d)
{
    uint32_t a = d < 0 ? 0u - (uint32_t)d : (uint32_t)d;
    uint32_t q = (uint32_t)vr_inv(d);
    if (a - 16u >= 8192u - 16u) return (int32_t)q;
    while (q * a > (1u << 24)) --q;
    while ((q + 1) * a <= (1u << 24)) ++q;
    return (int32_t)q;
}

void vr_look(unsigned yaw, int32_t pitch, int32_t d[3])
{
    int32_t c = vr_sin((unsigned)pitch + 16384u);
    vr_forward(yaw, &d[0], &d[2]);
    d[0] = d[0] * c >> 12;
    d[1] = vr_sin((unsigned)pitch);
    d[2] = d[2] * c >> 12;
}

/* Frame and page data shared by the columns.
 * Kept here, not on the stack: vox writes the LCD between columns, and a
 * system call there on top of the renderer's frame would not fit its 1 KB
 * stack. */
static struct {
    const struct vw *w;
    const int32_t *eye;
    uint8_t *lo, *hi;
#ifdef VOX_MOB
    int32_t top, start, s, c, fx, fz;
    uint8_t skip_eye;
    int32_t dy[8], inv_row[8];
    int16_t row_x[8], row_z[8]; /* projected Q12, bounded by +/-6112 */
#else
    int32_t top, start, s, c, fx, fz, hy[8], dy[8], inv_row[8];
#endif
} pg;

#ifdef VOX_MOB
uint8_t vr_sample;
#endif

void vr_begin(const struct vw *w, const int32_t eye[3], unsigned yaw, int32_t pitch)
{
    vr_forward(yaw, &pg.fx, &pg.fz);
    pg.s = vr_sin((unsigned)pitch);
    pg.c = vr_sin((unsigned)pitch + 16384u);
    pg.w = w;
    pg.eye = eye;
#ifdef VOX_MOB
    /* The occupancy masks already say which layers can hold a block, and
     * which near rows hold a shape standing in air (a torch, a rail). */
    int32_t top = VW_H, near = w->dy + 8;
    while (top && !(w->coarse_nonempty >> (top - 1) & 1u)) --top;
    while (near > w->dy && !w->detail_shape_rows[(near - 1) & 7]) --near;
    near = near > w->dy ? near - w->yb : 0;
    pg.top = near > VW_H ? VW_H : near > top ? near : top;
#else
    /* Scan packed layers backwards. Recomputing from the cells also handles
     * removals, window shifts and flash reloads without update bookkeeping. */
    unsigned end = sizeof w->cell;
    while (end) {
        uint32_t word;
        __builtin_memcpy(&word, __builtin_assume_aligned(w->cell + end - sizeof word, 4), sizeof word);
        if (word) break;
        end -= sizeof word;
    }
    enum { LAYER_BYTES = VW_W * VW_W / 4 };
    pg.top = (end + LAYER_BYTES - 1) / LAYER_BYTES;
#ifdef VOX_DETAIL
    /* Near shapes such as torches may stand in air above the last coarse
     * layer. Keep every row the near cells can cover. */
    int32_t near = w->dy + 8 - w->yb;
    if (near > VW_H) near = VW_H;
    if (pg.top < near) pg.top = near;
#endif
#endif
#ifdef VOX_MOB
    pg.skip_eye = vw_is_shape(vw_detail_at(w, eye[0] >> 12, eye[1] >> 12, eye[2] >> 12))
                    ? 0 : VW_RENDER_SKIP_ORIGIN;
#endif
}

void vr_start(uint8_t lo[64], uint8_t hi[64], int page)
{
    /* A pixel's ray: forward + u * right + v * up, where forward = (fx c, s,
     * fz c), right = (-fz, 0, fx), up = (-fx s, c, -fz s) for the pitch's
     * cosine c and sine s. So row y has a horizontal length hy = c - v s and
     * a height c v + s; u is 90 degrees across, v about 53 down. */
    int32_t s = pg.s, c = pg.c;
#ifdef VOX_MOB
    int32_t fx = pg.fx, fz = pg.fz;
#endif
    pg.lo = lo;
    pg.hi = hi;
    pg.start = 0;
    for (int y = 0; y < 8; ++y) {
        int32_t v = (63 - (page * 8 + y) * 2) * 32;
#ifdef VOX_MOB
        if (vr_sample) { if (y & 1) continue; v -= 32; }
#endif
#ifdef VOX_MOB
        if (s) {
            int32_t hy = c - (v * s >> 12);
            pg.row_x[y] = (int16_t)(fx * hy >> 12);
            pg.row_z[y] = (int16_t)(fz * hy >> 12);
        }
#else
        pg.hy[y] = c - (v * s >> 12);
#endif
        pg.dy[y] = s + (v * c >> 12);
        /* Pitch stays within a quarter turn, so sky rows form a prefix. */
        if (pg.dy[y] >= 0 && (pg.eye[1] >> 12) - pg.w->yb >= pg.top
#ifdef VOX_MOB
            && !vw_mob_active           /* a mob may stand against the sky */
#endif
           ) pg.start = y + 1
#ifdef VOX_MOB
                        + vr_sample     /* stay on the sampled rows */
#endif
                        ;
        else pg.inv_row[y] = vw_inv(pg.dy[y]);
    }
}

void vr_column(int x)
{
#ifdef VOX_MOB
    struct vw_render_ray prepared;
#define r prepared.ray
#define CROSS(a) prepared.crossings[a] = vw_ray_first(pg.eye, &r, a)
#else
    struct vw_ray r;
#endif
    struct vw_hit h;
    int32_t u = (4 * x - 126) * 32, fx = pg.fx, fz = pg.fz;   /* the middle of screen columns 2x and 2x + 1 */
    unsigned l = 0, m = 0;
    r.tmax = TMAX;
    r.top = pg.top;
#ifdef VOX_MOB
    unsigned y_step = vr_sample ? 2u : 1u;
    if (!pg.s) {
        r.d[0] = fx - (u * fz >> 12);
        r.d[2] = fz + (u * fx >> 12);
        r.inv[0] = vw_inv(r.d[0]);
        r.inv[2] = vw_inv(r.d[2]);
        CROSS(0); CROSS(2);
    }
    unsigned y0 = (unsigned)pg.start;
    /* World/collision casts use their own rays. Here one ray shades a pair. */
    for (unsigned y = y0; y < 8; y += y_step) {
#else
    for (int y = pg.start; y < 8; ++y) {
#endif
#ifdef VOX_MOB
        /* Horizontal offsets depend on the column; vr_start prepared the
         * forward contribution once per row, not once per ray. */
        if (pg.s) {
            r.d[0] = pg.row_x[y] - (u * fz >> 12);
            r.d[2] = pg.row_z[y] + (u * fx >> 12);
            r.inv[0] = vr_inv(r.d[0]);
            r.inv[2] = vr_inv(r.d[2]);
            CROSS(0); CROSS(2);
        }
#else
        if (pg.s) {                                     /* pitched: every pixel */
            r.d[0] = (fx * pg.hy[y] >> 12) - (u * fz >> 12);
            r.d[2] = (fz * pg.hy[y] >> 12) + (u * fx >> 12);
            r.inv[0] = vr_inv(r.d[0]);
            r.inv[2] = vr_inv(r.d[2]);
        } else if (y == pg.start) {                      /* level: hy is c, the same in a column */
            r.d[0] = fx - (u * fz >> 12);
            r.d[2] = fz + (u * fx >> 12);
            r.inv[0] = vw_inv(r.d[0]);
            r.inv[2] = vw_inv(r.d[2]);
        }
#endif
        r.d[1] = pg.dy[y];
        r.inv[1] = pg.inv_row[y];
#ifdef VOX_DETAIL
#ifdef VOX_MOB
        unsigned gx = (unsigned)x;
        unsigned checker = (gx ^ (y >> (y_step == 2))) & 1u;
#else
        unsigned gx = (unsigned)x, checker = (x ^ y) & 1u;
#endif
        /* Spatial stipple, independent of the LCD's grayscale phases.
         * In each 2x2 ray group, keep one ray on clear glass and two on
         * tinted glass. The other rays continue to the background. */
        unsigned glass_mask = VW_RENDER_CUTOUT | 4u | (checker ? 3u : gx & 1u);
#ifdef VOX_MOB
        CROSS(1);
        int terrain = vw_cast_shaded(pg.w, pg.eye, &r, &h, glass_mask | pg.skip_eye | VW_RENDER_PRECAST);
#undef CROSS
        unsigned mob = vw_mob_active ? vw_mob_cast(&r, terrain ? h.t : r.tmax) & 3u : 0;
        if (!terrain && !mob) continue;
#else
        if (!vw_cast_render(pg.w, pg.eye, &r, &h, glass_mask)) continue;
#endif
#else
        if (!vw_cast(pg.w, pg.eye, &r, &h)) continue;
#endif
        /* Seven tones: the four levels and, between two of them, a
         * checkerboard of both. */
        unsigned v =
#ifdef VOX_MOB
            mob ? mob :
#endif
            (shade(pg.w, pg.eye, &r, &h
#ifdef VOX_MOB
                   , (unsigned)terrain - 1
#endif
                   ) +
#ifdef VOX_DETAIL
             checker
#else
             ((x ^ y) & 1)
#endif
             ) >> 1;
        if (v > 3) v = 3;                               /* tone 7: a black texel on a z side, or past 6 by fog */
        l |= (v & 1u) << y;
        m |= (v >> 1) << y;
    }
#ifdef VOX_MOB
    if (vr_sample) { l |= l << 1; m |= m << 1; }
#endif
    pg.lo[x] = (uint8_t)l;
    pg.hi[x] = (uint8_t)m;
}

#ifdef VOX_MOB
#undef r
#endif
void vr_page(uint8_t lo[64], uint8_t hi[64], int page, const struct vw *w, const int32_t eye[3], unsigned yaw,
             int32_t pitch)
{
    vr_begin(w, eye, yaw, pitch);
    vr_start(lo, hi, page);
    for (int x = 0; x < 64; ++x) vr_column(x);
}
