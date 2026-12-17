/* SPDX-License-Identifier: GPL-3.0-or-later */
/* vox's world window and ray caster (vox_world.h). */
#include "vox_world.h"

/* Block ids 0-255 of 1.8, 2 bits each. Air: air, plants, torches, rails,
 * signs, ladders, buttons, plates, redstone, snow layers, carpets, banners.
 * Liquid: water and lava. Light: grass, planks, sand, sponge, glass (and
 * stained), sandstone, wool, gold, iron, diamond, oak/spruce/birch/jungle/
 * acacia/dark oak stairs, ice, snow, clay, glowstone, panes, end stone,
 * quartz, slime, sea lantern, packed ice, red sandstone. Dark: the rest. */
static const uint8_t classes[64] = {
    0x64, 0x49, 0xff, 0x56, 0x95, 0x56, 0x16, 0x04, 0x94, 0x00, 0x68, 0x55, 0x05, 0x19, 0x19, 0x15,
    0x41, 0x40, 0x14, 0x80, 0x26, 0x55, 0x49, 0x81, 0x55, 0x65, 0x40, 0x15, 0x15, 0x15, 0x59, 0x55,
    0x15, 0xa4, 0x56, 0x00, 0x15, 0x40, 0x95, 0x52, 0x96, 0x5a, 0x19, 0x25, 0x90, 0x56, 0x55, 0x55,
    0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55,
};

unsigned vw_class(unsigned word)
{
    unsigned id = word >> 4;
    return id > 255 ? VW_DARK : classes[id >> 2] >> ((id & 3) * 2) & 3u;
}

#ifdef VOX_DETAIL
#include "vox_material.h"

/* Candidate stairs have a rise on the side encoded in the low two
 * bits and are upside down when bit 2 is set (Java 1.8). */
static unsigned block_shape(unsigned word)
{
    unsigned id = word >> 4;
    if (id == 44 || id == 126 || id == 182) return VD_SLAB + !!(word & 8);
    switch (id) {
    case 53: case 67: case 108: case 109: case 114: case 128: case 134:
    case 135: case 136: case 156: case 163: case 164: case 180: return VD_STAIR + (word & 7);
    }
    return 0;
}

unsigned vw_step_word(unsigned word)
{
    unsigned shape = block_shape(word), id = word >> 4;
    return shape == VD_SLAB || (shape >= VD_STAIR && shape < VD_STAIR + 4) ||
           id == 26 || id == 92 || id == 151 || id == 178;
}

static unsigned detail_index(int32_t x, int32_t y, int32_t z)
{
    return (unsigned)(x & 7) | (unsigned)(z & 7) << 3 | (unsigned)(y & 7) << 6;
}

static int in_detail(const struct vw *w, int32_t x, int32_t y, int32_t z)
{
    return (uint32_t)(x - w->dx) < 8 && (uint32_t)(y - w->dy) < 8 && (uint32_t)(z - w->dz) < 8;
}

static void detail_set(struct vw *w, int32_t x, int32_t y, int32_t z, unsigned code)
{
    w->detail[detail_index(x, y, z)] = (uint8_t)code;
}

unsigned vw_detail_at(const struct vw *w, int32_t x, int32_t y, int32_t z)
{
    return in_detail(w, x, y, z) ? w->detail[detail_index(x, y, z)] : 0;
}

unsigned vw_detail_code(unsigned word)
{
    unsigned id = word >> 4, shape = block_shape(word);
    if (shape) return shape;
    if (id == 85 || (id >= 188 && id <= 192)) return VD_FENCE_WOOD;
    if (id == 113) return VD_FENCE_NETHER;
    if (id == 107 || (id >= 183 && id <= 187)) return VD_GATE;
    /* Additional known full opaque cubes with no dedicated starter tile.
     * Keep transparent/partial blocks and gourds out of this group. */
    switch (id) {
    case 23: case 43: case 61: case 62: case 74: case 84: case 97: case 99:
    case 100: case 125: case 137: case 153: case 158: case 170: case 181:
        return VD_OPAQUE;
    }
    return vr_material_code(id);
}

void vw_detail_store(struct vw *w, int32_t x, int32_t y, int32_t z, unsigned code)
{
    if (in_detail(w, x, y, z)) detail_set(w, x, y, z, code <= VD_OPAQUE ? code : 0);
}

void vw_detail_put(struct vw *w, int32_t x, int32_t y, int32_t z, unsigned word)
{
    if (in_detail(w, x, y, z)) detail_set(w, x, y, z, vw_detail_code(word));
}

int vw_detail_move(struct vw *w, int32_t x, int32_t y, int32_t z, int discard)
{
    /* Two-cell steps reuse old cells and leave time for backfill before
     * the next shift. Always retain two layers below the normal eye. */
    x = (x - 4) & ~1;
    y = (y - 2) & ~1;
    z = (z - 4) & ~1;
    int shift = x != w->dx || y != w->dy || z != w->dz;
    if (discard) {
        for (unsigned i = 0; i < sizeof w->detail; ++i) w->detail[i] = 0;
    } else if (shift) {
        for (int32_t k = y; k < y + 8; ++k)
            for (int32_t j = z; j < z + 8; ++j)
                for (int32_t i = x; i < x + 8; ++i)
                    if (!in_detail(w, i, k, j)) detail_set(w, i, k, j, 0);
    }
    w->dx = x;
    w->dy = y;
    w->dz = z;
    return shift || discard;
}

void vw_detail_clear(struct vw *w, int32_t cx, int32_t cz)
{
    for (int32_t z = w->dz; z < w->dz + 8; ++z)
        for (int32_t x = w->dx; x < w->dx + 8; ++x)
            if ((x >> 4) == cx && (z >> 4) == cz)
                for (int32_t y = w->dy; y < w->dy + 8; ++y) detail_set(w, x, y, z, 0);
}

static const uint8_t rise[4] = { 0xaa, 0x55, 0xcc, 0x33 };
static const int8_t step_x[4] = { 1, -1, 0, 0 }, step_z[4] = { 0, 0, 1, -1 };

unsigned vw_shape(unsigned d)
{
    if (d == VD_SLAB) return 15;
    if (d == VD_UPPER) return 240;
    if (d < VD_STAIR || d >= VD_STAIR + 8) return 255;
    d -= VD_STAIR;
    return (d & 4 ? 240u : 15u) | rise[d & 3];
}

static unsigned detail_along(const struct vw *w, int32_t x, int32_t y, int32_t z, unsigned dir)
{
    return vw_detail_at(w, x + step_x[dir], y, z + step_z[dir]);
}

unsigned vw_stair_shape_at(const struct vw *w, int32_t x, int32_t y, int32_t z, unsigned d)
{
    if (d < VD_STAIR || d >= VD_STAIR + 8) return vw_shape(d);
    unsigned m = d - VD_STAIR, f = m & 3, base = m & 4 ? 240u : 15u, upper = rise[f];
    /* In front, a perpendicular stair of the same half can carve away
     * one quadrant. Behind, it can fill one quadrant. Give outer joins
     * priority; a matching stair at the adjoining side suppresses the
     * join so a straight row of stairs doesn't get clipped. */
    for (unsigned behind = 0; behind <= 1; ++behind) {
        unsigned n = detail_along(w, x, y, z, f ^ behind) - VD_STAIR;
        if (n >= 8 || ((m ^ n) >> 1) != 1) continue;
        unsigned side = (n & 3) ^ !behind;
        if (detail_along(w, x, y, z, side) == d) continue;
        return base | (behind ? upper | rise[n & 3] : upper & rise[n & 3]);
    }
    return base | upper;
}

unsigned vw_fence_links(const struct vw *w, int32_t x, int32_t y, int32_t z, unsigned d)
{
    unsigned links = 0;
    for (unsigned side = 0; side < 4; ++side) {
        unsigned n = detail_along(w, x, y, z, side);
        if (n == d || n == VD_GATE || n == VD_OPAQUE)
            links |= 1u << side;
        else if (n && n <= VR_MATERIAL_COUNT) {
            /* The visual catalogue also includes a few translucent cubes
             * and pumpkins/melons. Vanilla fences don't connect to those. */
            unsigned id = vr_material_id(n);
            if (id != 46 && id != 86 && id != 89 && id != 103 && id != 169)
                links |= 1u << side;
        }
    }
    return links;
}

void vw_fence_span(unsigned links, unsigned axis, unsigned *lo, unsigned *hi)
{
    unsigned dirs = links >> (2 * axis);
    *lo = dirs & 2 ? 0 : 6;
    *hi = dirs & 1 ? 16 : 10;
}

#endif

static unsigned index_of(int32_t x, int32_t wy, int32_t z)
{
    return (unsigned)wy << 10 | (unsigned)(z & 31) << 5 | (unsigned)(x & 31);
}

static void put(struct vw *w, unsigned i, unsigned cls)
{
    uint8_t *c = &w->cell[i >> 2];
    unsigned s = (i & 3) * 2;
    *c = (uint8_t)((*c & ~(3u << s)) | cls << s);
}

/* x and z in [x0, x1) and [z0, z1), every height, become air; the columns
 * they are in join MASK (x0 and x1 are multiples of 4). */
static unsigned clear(struct vw *w, int32_t x0, int32_t x1, int32_t z0, int32_t z1, unsigned mask)
{
    for (int32_t wy = 0; wy < VW_H; ++wy)
        for (int32_t z = z0; z < z1; ++z)
            for (int32_t x = x0; x < x1; x += 4) w->cell[index_of(x, wy, z) >> 2] = 0;
    for (int32_t cx = x0 >> 4; cx <= (x1 - 1) >> 4; ++cx)
        for (int32_t cz = z0 >> 4; cz <= (z1 - 1) >> 4; ++cz)
            mask |= 1u << ((cx - (w->ox >> 4)) * 3 + (cz - (w->oz >> 4)));
    return mask;
}

static int32_t bottom(int32_t y)
{
    y -= 4;
    return y < 0 ? 0 : y > 256 - VW_H ? 256 - VW_H : y;
}

void vw_reset(struct vw *w, int32_t x, int32_t y, int32_t z)
{
    w->yb = bottom(y);
    w->ox = (x - 12) & ~7;
    w->oz = (z - 12) & ~7;
    clear(w, w->ox, w->ox + VW_W, w->oz, w->oz + VW_W, 0);
}

int vw_moves(const struct vw *w, int32_t x, int32_t y, int32_t z)
{
    int32_t nx = (x - 12) & ~7, nz = (z - 12) & ~7, dx = nx - w->ox, dz = nz - w->oz;
    if ((y - w->yb < 2 || y - w->yb > 6) && bottom(y) != w->yb) return 2;
    if (dx >= VW_W || dx <= -VW_W || dz >= VW_W || dz <= -VW_W) return 2;
    return dx || dz;
}

unsigned vw_follow(struct vw *w, int32_t x, int32_t z)
{
    int32_t nx = (x - 12) & ~7, nz = (z - 12) & ~7, dx = nx - w->ox, dz = nz - w->oz;
    if (!dx && !dz) return 0;
    if (dx >= VW_W || dx <= -VW_W || dz >= VW_W || dz <= -VW_W) {
        w->ox = nx;
        w->oz = nz;
        return clear(w, nx, nx + VW_W, nz, nz + VW_W, 0);
    }
    int32_t ox = w->ox, oz = w->oz;
    w->ox = nx;
    w->oz = nz;
    /* The strips the window moved onto (their old cells held the far side). */
    unsigned mask = 0;
    if (dx > 0) mask = clear(w, ox + VW_W, nx + VW_W, nz, nz + VW_W, mask);
    if (dx < 0) mask = clear(w, nx, ox, nz, nz + VW_W, mask);
    if (dz > 0) mask = clear(w, nx, nx + VW_W, oz + VW_W, nz + VW_W, mask);
    if (dz < 0) mask = clear(w, nx, nx + VW_W, nz, oz, mask);
    return mask;
}

void vw_layer(struct vw *w, int32_t cx, int32_t cz, int32_t y, uint8_t layer[64], int out)
{
    int32_t wy = y - w->yb, x0 = cx * 16, z0 = cz * 16, x1 = x0 + 16, z1 = z0 + 16;
    if ((uint32_t)wy >= VW_H) return;
    if (x0 < w->ox) x0 = w->ox;
    if (z0 < w->oz) z0 = w->oz;
    if (x1 > w->ox + VW_W) x1 = w->ox + VW_W;
    if (z1 > w->oz + VW_W) z1 = w->oz + VW_W;
    for (int32_t z = z0; z < z1; ++z)
        for (int32_t x = x0; x < x1; x += 4) {
            uint8_t *c = &w->cell[index_of(x, wy, z) >> 2], *l = &layer[(z & 15) << 2 | (x & 15) >> 2];
            if (out) *l = *c;
            else *c = *l;
        }
}

unsigned vw_get(const struct vw *w, int32_t x, int32_t y, int32_t z)
{
    int32_t wy = y - w->yb;
    if (wy < 0) return VW_DARK;
    if (wy >= VW_H || (uint32_t)(x - w->ox) >= VW_W || (uint32_t)(z - w->oz) >= VW_W) return VW_AIR;
    unsigned i = index_of(x, wy, z);
    return w->cell[i >> 2] >> ((i & 3) * 2) & 3u;
}

void vw_set(struct vw *w, int32_t x, int32_t y, int32_t z, unsigned cls)
{
    int32_t wy = y - w->yb;
    if ((uint32_t)wy < VW_H && (uint32_t)(x - w->ox) < VW_W && (uint32_t)(z - w->oz) < VW_W)
        put(w, index_of(x, wy, z), cls);
}

/* A whole column (ground-up): what the window has of it becomes air, then
 * its sections' blocks come. */
void vw_column(struct vw *w, int32_t cx, int32_t cz, int ground)
{
    if (!ground) return;
    int32_t x0 = cx * 16, z0 = cz * 16, x1 = x0 + 16, z1 = z0 + 16;
    if (x0 < w->ox) x0 = w->ox;
    if (z0 < w->oz) z0 = w->oz;
    if (x1 > w->ox + VW_W) x1 = w->ox + VW_W;
    if (z1 > w->oz + VW_W) z1 = w->oz + VW_W;
    if (x0 < x1 && z0 < z1) clear(w, x0, x1, z0, z1, 0);
}

void vw_blocks(struct vw *w, int32_t cx, int32_t cz, unsigned sy, unsigned index, const uint8_t *le, unsigned count)
{
    int32_t base = (int32_t)sy * 16 - w->yb;            /* the section's lowest y in the window */
    if (base <= -16 || base >= VW_H) return;
    int32_t wx0 = cx * 16 - w->ox, wz0 = cz * 16 - w->oz;
    if (wx0 <= -16 || wx0 >= VW_W || wz0 <= -16 || wz0 >= VW_W) return;
    for (; count; --count, ++index, le += 2) {
        int32_t wy = base + (int32_t)(index >> 8);
        if ((uint32_t)wy >= VW_H) continue;
#ifdef VOX_DETAIL
        int32_t x = cx * 16 + (int32_t)(index & 15), z = cz * 16 + (int32_t)(index >> 4 & 15);
        unsigned word = (unsigned)le[0] | (unsigned)le[1] << 8;
        if ((uint32_t)(x - w->ox) < VW_W && (uint32_t)(z - w->oz) < VW_W)
            put(w, index_of(x, wy, z), vw_class(word));
        vw_detail_put(w, x, wy + w->yb, z, word);
#else
        unsigned x = index & 15, z = index >> 4 & 15, cls = vw_class((unsigned)le[0] | (unsigned)le[1] << 8);
        if ((uint32_t)(wx0 + (int32_t)x) < VW_W && (uint32_t)(wz0 + (int32_t)z) < VW_W)
            put(w, index_of(cx * 16 + (int32_t)x, wy, cz * 16 + (int32_t)z), cls);
#endif
    }
}

/* t per block along a direction component: 2^24 / |d|, at most 2^22. */
int32_t vw_inv(int32_t d)
{
    uint32_t a = d < 0 ? 0u - (uint32_t)d : (uint32_t)d;
    if (a < 5) return 1 << 22;
    /* Long division with a fixed numerator. Start at the highest possible
     * quotient bit for the usual Q12 directions. M0 has no divide unit. */
    uint32_t bit = a >= 2048 ? 8192 : a >= 128 ? 131072 : 1u << 22;
    if (a > 8192) return (int32_t)((1u << 24) / a);
    uint32_t n = 1u << 24, q = 0;
    for (a *= bit; bit; bit >>= 1, a >>= 1) {
        if (n >= a) { n -= a; q |= bit; }
    }
    return (int32_t)q;
}

static inline int32_t first(const int32_t eye[3], const struct vw_ray *r, int a)
{
    int32_t f = (eye[a] & 4095) >> 4;
    return !r->d[a] ? INT32_MAX : (int32_t)((uint32_t)(r->d[a] > 0 ? 256 - f : f) * (uint32_t)r->inv[a] >> 8);
}

#ifdef VOX_DETAIL
/* The same approximate inverse as DDA. A plane farther from the
 * eye along one axis than 16 world blocks cannot be hit inside our
 * near LOD (<7 blocks of ray travel, direction at most 2 per axis). */
static int32_t plane_t(int32_t delta, int32_t d, int32_t inv)
{
    int32_t mag = delta < 0 ? -delta : delta;
    int32_t t = mag > 65536 ? INT32_MAX : ((mag >> 4) * (inv >> 4)) >> 4;
    return (delta < 0) != (d < 0) ? -t : t;
}

/* Cross the three internal half-planes in t order just like the outer DDA.
 * Each can be crossed at most once before the ray leaves the block. */
__attribute__((noinline))
static int cast_shape(const int32_t eye[3], const struct vw_ray *r, struct vw_hit *h,
                      unsigned mask, uint32_t end)
{
    static const uint8_t flip[3] = { 1, 4, 2 };
    int32_t cross[3], t = h->t;
    unsigned oct = 0;
    for (int a = 0; a < 3; ++a) {
        int32_t d = r->d[a], delta = h->b[a] * 4096 + 2048 - eye[a];
        int32_t middle = plane_t(delta, d, r->inv[a]);
        if ((!d && delta <= 0) || (d && ((middle <= t) == (d > 0)))) oct |= flip[a];
        cross[a] = d && middle > t ? middle : INT32_MAX;
    }
    while (!(mask >> oct & 1)) {
        unsigned a = cross[0] < cross[1] ? 0 : 1;
        if (cross[2] <= cross[a]) a = 2;
        if (cross[a] > r->tmax || (uint32_t)cross[a] >= end) return 0;
        h->t = cross[a];
        cross[a] = INT32_MAX;
        oct ^= flip[a];
        for (unsigned b = 0; b < 3; ++b)
            if (cross[b] == h->t) { cross[b] = INT32_MAX; oct ^= flip[b]; }
        h->axis = (uint8_t)a;
        h->step = r->d[a] > 0 ? 1 : -1;
    }
    return 1;
}
/* Intersect one thin fence box (in sixteenths), bounded by the current
 * DDA cell. Keep first actual surface; the outgoing cell face is exclusive. */
__attribute__((noinline))
static int cast_box(const int32_t eye[3], const struct vw_ray *r, struct vw_hit *h,
                    const uint8_t lo[3], const uint8_t hi[3], uint32_t end)
{
    int32_t t = h->t, out = (int32_t)end;
    unsigned axis = h->axis;
    int step = h->step;
    for (unsigned a = 0; a < 3; ++a) {
        int32_t local = eye[a] - h->b[a] * 4096, d = r->d[a];
        int32_t p = lo[a] * 256 - local, q = hi[a] * 256 - local;
        if (!d) {
            if (p > 0 || q <= 0) return 0;
            continue;
        }
        int32_t enter = plane_t(d > 0 ? p : q, d, r->inv[a]);
        int32_t leave = plane_t(d > 0 ? q : p, d, r->inv[a]);
        if (enter > t) { t = enter; axis = a; step = d > 0 ? 1 : -1; }
        if (leave < out) out = leave;
        if (t >= out || t > r->tmax) return 0;
    }
    h->t = t;
    h->axis = (uint8_t)axis;
    h->step = (int8_t)step;
    return 1;
}

__attribute__((noinline))
static int cast_fence(const struct vw *w, const int32_t eye[3], const struct vw_ray *r, struct vw_hit *h,
                      unsigned d, uint32_t end)
{
    unsigned links = vw_fence_links(w, h->b[0], h->b[1], h->b[2], d);
    struct vw_hit trial = *h, best;
    uint8_t lo[3] = { 6, 0, 6 }, hi[3] = { 10, 16, 10 };
    int found = cast_box(eye, r, &trial, lo, hi, end);
    if (found) { best = trial; end = (uint32_t)trial.t; }
    for (unsigned dir = 0; dir < 2; ++dir) {
        if (!(links >> (2 * dir) & 3)) continue;
        unsigned a = 2 * dir, b = 2 - a, l, u;
        vw_fence_span(links, dir, &l, &u);
        lo[a] = (uint8_t)l; hi[a] = (uint8_t)u;
        lo[b] = 7; hi[b] = 9;
        for (unsigned rail = 0; rail < 2; ++rail) {
            lo[1] = (uint8_t)(6 + 6 * rail); hi[1] = (uint8_t)(9 + 6 * rail);
            trial = *h;
            if (cast_box(eye, r, &trial, lo, hi, end)) {
                best = trial;
                end = (uint32_t)trial.t;
                found = 1;
            }
        }
    }
    if (found) *h = best;
    return found;
}

static int cast_detail(const struct vw *w, const int32_t eye[3], const struct vw_ray *r, struct vw_hit *h,
                       unsigned d, uint32_t end)
{
    if (vw_is_fence(d)) return cast_fence(w, eye, r, h, d, end);
    return cast_shape(eye, r, h, vw_stair_shape_at(w, h->b[0], h->b[1], h->b[2], d), end);
}

#endif

/* Keep each axis's next crossing in a register in the hot loop. Ties
 * still prefer Z, then Y, then X, including at block corners. */
int vw_cast(const struct vw *w, const int32_t eye[3], const struct vw_ray *r, struct vw_hit *h)
{
    uint32_t tx = first(eye, r, 0), ty = first(eye, r, 1), tz = first(eye, r, 2);
    int32_t x = eye[0] >> 12, y = (eye[1] >> 12) - w->yb, z = eye[2] >> 12;
    int sx = r->d[0] > 0 ? 1 : -1, sy = r->d[1] > 0 ? 1 : -1, sz = r->d[2] > 0 ? 1 : -1;
#ifdef VOX_DETAIL
    if ((uint32_t)y < VW_H && (uint32_t)(x - w->ox) < VW_W && (uint32_t)(z - w->oz) < VW_W) {
        unsigned detail = vw_detail_at(w, x, y + w->yb, z);
        unsigned cls = vw_get(w, x, y + w->yb, z);
        if (vw_is_shape(detail) && cls) {
            uint32_t end = tx < ty ? tx : ty;
            if (tz < end) end = tz;
            *h = (struct vw_hit){ { x, y + w->yb, z }, 0, 1, (uint8_t)cls, (int8_t)sy };
            if (cast_detail(w, eye, r, h, detail, end)) return 1;
        }
    }
#endif
    for (;;) {
        uint32_t t;
        int a, step;
        if (tx < ty && tx < tz) {
            t = tx; a = 0; step = sx; x += sx; tx += r->inv[0];
        } else if (ty < tz) {
            t = ty; a = 1; step = sy; y += sy; ty += r->inv[1];
        } else {
            t = tz; a = 2; step = sz; z += sz; tz += r->inv[2];
        }
        if (t > (uint32_t)r->tmax) return 0;
        if (y >= VW_H) {
            if (r->d[1] >= 0) return 0;
            continue;
        }
        if ((uint32_t)(x - w->ox) >= VW_W || (uint32_t)(z - w->oz) >= VW_W) return 0;
        unsigned cls = VW_DARK;
        if (y >= 0) {
            unsigned i = index_of(x, y, z);
            cls = w->cell[i >> 2] >> ((i & 3) * 2) & 3u;
        }
        if (!cls) continue;
        h->b[0] = x;
        h->b[1] = y + w->yb;
        h->b[2] = z;
        h->t = t;
        h->axis = (uint8_t)a;
        h->step = (int8_t)step;
        h->cls = (uint8_t)cls;
#ifdef VOX_DETAIL
        if (t < (7u << 12)) {
            unsigned shape = vw_detail_at(w, x, y + w->yb, z);
            if (vw_is_shape(shape)) {
                uint32_t end = tx < ty ? tx : ty;
                if (tz < end) end = tz;
                if (!cast_detail(w, eye, r, h, shape, end)) continue;
            }
        }
#endif
        return 1;
    }
}
