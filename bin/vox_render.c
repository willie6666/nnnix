/* SPDX-License-Identifier: GPL-3.0-or-later */
/* vox's renderer (vox_render.h). */
#include "vox_render.h"

#define TMAX (24 << 12)

static const uint16_t quarter[65] = {
    0, 101, 201, 301, 401, 501, 601, 700, 799, 897, 995, 1092, 1189, 1285, 1380, 1474, 1567, 1660, 1751,
    1842, 1931, 2019, 2106, 2191, 2276, 2359, 2440, 2520, 2598, 2675, 2751, 2824, 2896, 2967, 3035, 3102,
    3166, 3229, 3290, 3349, 3406, 3461, 3513, 3564, 3612, 3659, 3703, 3745, 3784, 3822, 3857, 3889, 3920,
    3948, 3973, 3996, 4017, 4036, 4052, 4065, 4076, 4085, 4091, 4095, 4096,
};

int32_t vr_sin(unsigned a)
{
    unsigned i = a >> 8 & 255, q = i & 63;
    switch (i >> 6) {
    case 0: return quarter[q];
    case 1: return quarter[64 - q];
    case 2: return -quarter[q];
    default: return -quarter[64 - q];
    }
}

void vr_forward(unsigned yaw, int32_t *fx, int32_t *fz)
{
    *fx = -vr_sin(yaw);
    *fz = vr_sin(yaw + 16384u);
}

/* Dark pixels out of 16 for a face: by class (dark, light, liquid) and by
 * axis (x sides, tops, z sides); undersides are darker. */
static const uint8_t level[3][3] = { { 11, 7, 13 }, { 5, 2, 7 }, { 4, 3, 5 } };
static const uint8_t bayer[16] = { 0, 8, 2, 10, 12, 4, 14, 6, 3, 11, 1, 9, 15, 7, 13, 5 };

static const uint8_t others[3][2] = { { 1, 2 }, { 2, 0 }, { 0, 1 } };

static unsigned shade(const int32_t eye[3], const struct vw_ray *r, const struct vw_hit *h)
{
    unsigned a = h->axis;
    int32_t t = h->t, lv = level[h->cls - 1][a];
    if (a == 1 && h->step > 0) lv += 4;                 /* seen from below */
    if (t < (11 << 12)) {
        /* Near an edge of the face is dark. A line about a pixel wide: half a
         * pixel each side, more along the direction the face is seen aslant. */
        int32_t half = t >> 7;
        for (unsigned k = 0; k < 2; ++k) {
            unsigned o = others[a][k];
            int32_t f = (eye[o] + (t * r->d[o] >> 12)) & 4095, d = r->d[o] < 0 ? -r->d[o] : r->d[o];
            int32_t ew = half + ((((half * d) >> 12) * (r->inv[a] >> 10)) >> 2);
            if (ew > 600) ew = 600;
            if (f < ew || f > 4095 - ew) return 16;
        }
    } else {
        lv -= (t - (14 << 12)) >> 13;                   /* fog: a level lighter every 2 blocks */
        if (lv < 0) lv = 0;
    }
    return (unsigned)lv;
}

void vr_page(uint8_t out[128], int page, const struct vw *w, const int32_t eye[3], unsigned yaw, int32_t shear)
{
    int32_t inv_row[8];
    shear += (63 - page * 16) * 32;             /* vertical slope of the page's first row */
    int32_t fx, fz;
    vr_forward(yaw, &fx, &fz);
    for (int y = 0; y < 8; ++y) inv_row[y] = vw_inv(shear - y * 64);   /* a division per pixel is slow */
    struct vw_ray r;
    struct vw_hit h;
    r.tmax = TMAX;
    for (int x = 0; x < 128; ++x) {
        int32_t u = 2 * x - 127;                        /* 90 degrees across */
        r.d[0] = fx - (u * fz >> 7);                    /* forward + u * right; right = (-fz, fx) */
        r.d[2] = fz + (u * fx >> 7);
        r.inv[0] = vw_inv(r.d[0]);
        r.inv[2] = vw_inv(r.d[2]);
        unsigned bits = 0;
        for (int y = 0; y < 8; ++y) {
            r.d[1] = shear - y * 64;
            r.inv[1] = inv_row[y];
            if (vw_cast(w, eye, &r, &h) && bayer[(y & 3) << 2 | (x & 3)] < shade(eye, &r, &h)) bits |= 1u << y;
        }
        out[x] = (uint8_t)bits;
    }
    /* Crosshair centred on (64,32) straddles two pages. */
    if (page == 3) out[64] ^= 0xc0;
    if (page == 4) {
        for (int i = 62; i <= 66; i++) out[i] ^= 1;
        out[64] ^= 6;
    }
}
