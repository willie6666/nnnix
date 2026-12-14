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
    y -= 5;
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
    if ((y - w->yb < 3 || y - w->yb > 8) && bottom(y) != w->yb) return 2;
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
        unsigned x = index & 15, z = index >> 4 & 15, cls = vw_class((unsigned)le[0] | (unsigned)le[1] << 8);
        if ((uint32_t)(wx0 + (int32_t)x) < VW_W && (uint32_t)(wz0 + (int32_t)z) < VW_W)
            put(w, index_of(cx * 16 + (int32_t)x, wy, cz * 16 + (int32_t)z), cls);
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

/* Keep each axis's next crossing in a register in the hot loop. Ties
 * still prefer Z, then Y, then X, including at block corners. */
int vw_cast(const struct vw *w, const int32_t eye[3], const struct vw_ray *r, struct vw_hit *h)
{
    uint32_t tx = first(eye, r, 0), ty = first(eye, r, 1), tz = first(eye, r, 2);
    int32_t x = eye[0] >> 12, y = (eye[1] >> 12) - w->yb, z = eye[2] >> 12;
    int sx = r->d[0] > 0 ? 1 : -1, sy = r->d[1] > 0 ? 1 : -1, sz = r->d[2] > 0 ? 1 : -1;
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
        return 1;
    }
}
