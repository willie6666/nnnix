/* SPDX-License-Identifier: GPL-3.0-or-later */
/* bin/vox_world.c and bin/vox_render.c: the window's addressing and moving,
 * the block classes, the ray caster, a captured join filling the window (when
 * given), and pictures of a made-up scene.
 *
 *   test_vox_world [-o DIR] [CAPTURE]     -o: write the pictures as PGM there
 */
#include "../../bin/vox_proto.h"
#include "../../bin/vox_render.h"
#include "../../bin/vox_world.h"
#include "check.h"
#include <stdlib.h>
#include <string.h>

static struct vw w;

/* Superflat from y 0 under the window: dark, dark, dark, light. */
static void flat(void)
{
    vw_reset(&w, 100, 4, -50);
    for (int32_t z = w.oz; z < w.oz + VW_W; ++z)
        for (int32_t x = w.ox; x < w.ox + VW_W; ++x)
            for (int32_t y = 0; y < 4; ++y) vw_set(&w, x, y, z, y == 3 ? VW_LIGHT : VW_DARK);
}

static void window(void)
{
    flat();
    CHECK_EQ_INT(w.yb, 0);
    CHECK_EQ_INT(w.ox, 88);                             /* 100 - 12, down to a multiple of 8 */
    CHECK_EQ_INT(w.oz, -64);
    CHECK_EQ_INT(vw_get(&w, 100, 3, -50), VW_LIGHT);
    CHECK_EQ_INT(vw_get(&w, 100, 4, -50), VW_AIR);
    CHECK_EQ_INT(vw_get(&w, 100, -1, -50), VW_DARK);    /* below the window */
    CHECK_EQ_INT(vw_get(&w, 87, 3, -50), VW_AIR);       /* beside it */
    vw_set(&w, 100, 5, -50, VW_DARK);
    vw_set(&w, 119, 11, -33, VW_LIQUID);                /* the far corner */
    CHECK_EQ_INT(vw_get(&w, 100, 5, -50), VW_DARK);
    CHECK_EQ_INT(vw_get(&w, 119, 11, -33), VW_LIQUID);
    CHECK_EQ_INT(vw_get(&w, 119, 10, -33), VW_AIR);
    CHECK_EQ_INT(vw_get(&w, 119, 12, -33), VW_AIR);                /* above */
    vw_set(&w, 120, 5, -50, VW_DARK);                   /* outside: nothing, and not wrapped onto x 88 */
    CHECK_EQ_INT(vw_get(&w, 88, 5, -50), VW_AIR);
    /* When it must move: feet 2 to 6 above its bottom (unless at y 0), 12 to
     * 20 from its sides. */
    CHECK_EQ_INT(vw_moves(&w, 100, 4, -50), 0);
    CHECK_EQ_INT(vw_moves(&w, 100, 1, -50), 0);         /* the bottom cannot go lower */
    CHECK_EQ_INT(vw_moves(&w, 100, 6, -50), 0);
    CHECK_EQ_INT(vw_moves(&w, 100, 7, -50), 2);
    CHECK_EQ_INT(vw_moves(&w, 107, 4, -50), 0);
    CHECK_EQ_INT(vw_moves(&w, 108, 4, -50), 1);
    CHECK_EQ_INT(vw_moves(&w, 100, 4, -45), 0);
    CHECK_EQ_INT(vw_moves(&w, 100, 4, -42), 1);
    CHECK_EQ_INT(vw_moves(&w, 140, 4, -50), 2);         /* a window or more away */
    /* Moving 8 east: x 88-95 leave, 120-127 come as air; the rest stays. The
     * columns to load: x 112-127 (the second), z -64 to -33 (the first two). */
    CHECK_EQ_INT(vw_follow(&w, 108, -50), 1u << 3 | 1u << 4);
    CHECK_EQ_INT(w.ox, 96);
    CHECK_EQ_INT(vw_get(&w, 100, 5, -50), VW_DARK);
    CHECK_EQ_INT(vw_get(&w, 100, 3, -50), VW_LIGHT);
    CHECK_EQ_INT(vw_get(&w, 120, 3, -50), VW_AIR);
    CHECK_EQ_INT(vw_get(&w, 119, 3, -50), VW_LIGHT);
    CHECK_EQ_INT(vw_get(&w, 92, 3, -50), VW_AIR);       /* gone */
    CHECK_EQ_INT(vw_follow(&w, 108, -62), 1u << 0 | 1u << 3);   /* 16 north: z -80 to -65, x 96-127 */
    CHECK_EQ_INT(w.oz, -80);
    CHECK_EQ_INT(vw_get(&w, 100, 5, -50), VW_DARK);
    CHECK_EQ_INT(vw_get(&w, 100, 3, -80), VW_AIR);
    CHECK_EQ_INT(vw_get(&w, 119, 11, -33), VW_AIR);     /* z -33 left the window */
    CHECK_EQ_INT(vw_follow(&w, 108, -62), 0);
    CHECK_EQ_INT(vw_follow(&w, 1000, 1000), VW_ALL);    /* far: all new */
    CHECK_EQ_INT(vw_get(&w, 1000, 3, 1000), VW_AIR);
    /* Layers out of the window and into it: x 88-95 of column 5 (80-95). */
    flat();
    vw_set(&w, 89, 4, -50, VW_LIQUID);
    vw_set(&w, 95, 4, -64, VW_LIGHT);
    uint8_t layer[64];
    memset(layer, 0xff, sizeof layer);
    vw_layer(&w, 5, -4, 4, layer, 1);                   /* z -64 to -49 */
    CHECK_EQ_INT(layer[(-50 & 15) * 4 + 2], VW_LIQUID << 2);    /* x 89: 88-91's second */
    CHECK_EQ_INT(layer[0 * 4 + 3], VW_LIGHT << 6);      /* x 95 at z -64 */
    CHECK_EQ_INT(layer[0], 0xff);                       /* x 80-87: outside, untouched */
    CHECK_EQ_INT(layer[(-50 & 15) * 4 + 1], 0xff);
    vw_layer(&w, 5, -4, 3, layer, 1);
    CHECK_EQ_INT(layer[2], 0xaa);                       /* y 3: light */
    vw_set(&w, 89, 4, -50, VW_AIR);
    vw_set(&w, 95, 4, -64, VW_AIR);
    vw_layer(&w, 5, -4, 4, layer, 1);
    CHECK_EQ_INT(layer[(-50 & 15) * 4 + 2], 0);
    layer[(-50 & 15) * 4 + 2] = VW_DARK << 2;
    vw_layer(&w, 5, -4, 4, layer, 0);
    CHECK_EQ_INT(vw_get(&w, 89, 4, -50), VW_DARK);
    CHECK_EQ_INT(vw_get(&w, 88, 4, -50), VW_AIR);
    vw_layer(&w, 5, -4, 20, layer, 0);                  /* above the window: nothing */
    CHECK_EQ_INT(vw_get(&w, 89, 14, -50), VW_AIR);
    /* Classes. */
    CHECK_EQ_INT(vw_class(0), VW_AIR);
    CHECK_EQ_INT(vw_class(1 << 4), VW_DARK);            /* stone */
    CHECK_EQ_INT(vw_class(2 << 4), VW_LIGHT);           /* grass */
    CHECK_EQ_INT(vw_class(9 << 4), VW_LIQUID);          /* water */
    CHECK_EQ_INT(vw_class(31 << 4 | 1), VW_AIR);        /* tall grass */
    CHECK_EQ_INT(vw_class(35 << 4 | 14), VW_LIGHT);     /* red wool */
    CHECK_EQ_INT(vw_class(50 << 4 | 5), VW_AIR);        /* torch */
    CHECK_EQ_INT(vw_class(197 << 4), VW_DARK);          /* dark oak door */
    CHECK_EQ_INT(vw_class(300 << 4), VW_DARK);
}

static void cast(void)
{
    flat();
    vw_set(&w, 103, 4, -50, VW_DARK);
    struct vw_hit h;
    int32_t eye[3] = { 100 * 4096 + 2048, 5 * 4096 + 2548, -50 * 4096 + 2048 };
    struct vw_ray down = { { 0, -4096, 0 }, { 0, vw_inv(-4096), 0 }, 20 << 12, VW_H };
    down.inv[0] = down.inv[2] = 1 << 22;
    CHECK(vw_cast(&w, eye, &down, &h));
    CHECK_EQ_INT(h.b[1], 3);
    CHECK_EQ_INT(h.axis, 1);
    CHECK_EQ_INT(h.step, -1);
    CHECK_EQ_INT(h.cls, VW_LIGHT);
    CHECK(h.t > 4096 + 2548 - 16 && h.t <= 4096 + 2548);   /* from 5.62 to the top of y 3, at 4 (1/256 steps) */
    struct vw_ray east = { { 4096, 0, 0 }, { vw_inv(4096), 1 << 22, 1 << 22 }, 20 << 12, VW_H };
    east.d[1] = -1;                                     /* not exactly level */
    eye[1] = 4 * 4096 + 2048;
    CHECK(vw_cast(&w, eye, &east, &h));
    CHECK_EQ_INT(h.b[0], 103);
    CHECK_EQ_INT(h.axis, 0);
    CHECK_EQ_INT(h.step, 1);
    CHECK_EQ_INT(h.t, 2 * 4096 + 2048);
    struct vw_ray up = { { 0, 4096, 0 }, { 1 << 22, vw_inv(4096), 1 << 22 }, 20 << 12, VW_H };
    CHECK(!vw_cast(&w, eye, &up, &h));                  /* the sky */
    struct vw_ray west = { { -4096, 0, 0 }, { vw_inv(-4096), 1 << 22, 1 << 22 }, 40 << 12, VW_H };
    CHECK(!vw_cast(&w, eye, &west, &h));                /* off the window's side */
    for (int d = -8193; d <= 8193; ++d)
        CHECK_EQ_INT(vw_inv(d), abs(d) < 5 ? 1 << 22 : (1 << 24) / abs(d));
    CHECK_EQ_INT(vw_inv(INT32_MIN), 0);
    CHECK_EQ_INT(vw_inv(INT32_MAX), 0);
    CHECK_EQ_INT(vr_sin(0), 0);
    CHECK_EQ_INT(vr_sin(16384), 4096);
    CHECK_EQ_INT(vr_sin(32768), 0);
    CHECK_EQ_INT(vr_sin(49152), -4096);
    int32_t fx, fz;
    vr_forward(16384, &fx, &fz);                        /* yaw 90: west */
    CHECK_EQ_INT(fx, -4096);
    CHECK_EQ_INT(fz, 0);
}

/* A join captured from the superflat server: the window around the spawn
 * fills with the flat profile. */
static struct vp vp;
static int placed;

static void on_event(void *ctx, const struct vp_event *e)
{
    (void)ctx;
    if (e->type == VP_POSITION && !placed) {
        vw_reset(&w, e->v[0] >> 8, e->v[1] >> 8, e->v[2] >> 8);
        placed = 1;
    }
    if (e->type == VP_COLUMN) vw_column(&w, e->v[0], e->v[1], e->v[3]);
    if (e->type == VP_BLOCK) vw_set(&w, e->v[0], e->v[1], e->v[2], vw_class((unsigned)e->v[3]));
}

static void on_blocks(void *ctx, int32_t cx, int32_t cz, unsigned sy, unsigned index, const uint8_t *le, unsigned count)
{
    (void)ctx;
    vw_blocks(&w, cx, cz, sy, index, le, count);
}

static void capture(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) { fprintf(stderr, "test_vox_world: no %s\n", path); exit(2); }
    static uint8_t buf[4096];
    struct vp_sink sink = { on_event, on_blocks, 0 };
    memset(&w, 0, sizeof w);
    memset(w.cell, 0x55, sizeof w.cell);               /* all dark: the columns must clear it */
    vp_init(&vp, &sink);
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) vp_feed(&vp, buf, (uint32_t)n);
    fclose(f);
    CHECK(placed);
    unsigned wrong = 0;
    for (int32_t y = w.yb; y < w.yb + VW_H; ++y)
        for (int32_t z = w.oz; z < w.oz + VW_W; ++z)
            for (int32_t x = w.ox; x < w.ox + VW_W; ++x) {
                unsigned want = y < 3 ? VW_DARK : y == 3 ? VW_LIGHT : VW_AIR;
                wrong += vw_get(&w, x, y, z) != want;
            }
    CHECK_EQ_INT(wrong, 0);
    printf("test_vox_world: %s: window at %d %d %d\n", path, (int)w.ox, (int)w.yb, (int)w.oz);
}

static const char *out_dir;

static unsigned picture(const char *name, int32_t ex, int32_t ey, int32_t ez, unsigned yaw, int32_t pitch, uint32_t expected)
{
    static uint8_t lo[512], hi[512];
    int32_t eye[3] = { ex, ey, ez };
    vr_begin(&w, eye, yaw, pitch);
    for (int i = 0; i < 8; i++) {
        vr_start(lo + 64*i, hi + 64*i, i);
        for (int x = 0; x < 64; ++x) vr_column(x);
    }
    unsigned dark = 0;
    /* FNV-1a of the two planes, low then high, a page at a time. */
    uint32_t hash = 2166136261u;
    for (int i = 0; i < 512; ++i) {
        dark += (unsigned)__builtin_popcount(lo[i]) + 2u * (unsigned)__builtin_popcount(hi[i]);
        hash = (hash ^ lo[i]) * 16777619u;
        hash = (hash ^ hi[i]) * 16777619u;
    }
    if (hash != expected) printf("test_vox_world: %s: 0x%08xu\n", name, (unsigned)hash);
    CHECK_EQ_INT(hash, expected);
    if (out_dir) {
        char path[512];
        snprintf(path, sizeof path, "%s/%s.pgm", out_dir, name);
        FILE *f = fopen(path, "w");
        fprintf(f, "P2\n128 64\n3\n");
        for (int y = 0; y < 64; ++y) {
            for (int x = 0; x < 128; ++x) {
                unsigned i = (unsigned)(x / 2 + 64 * (y / 8)), v = (lo[i] >> (y % 8) & 1u) | (hi[i] >> (y % 8) & 1u) << 1;
                fprintf(f, "%u ", 3 - v);
            }
            fputc('\n', f);
        }
        fclose(f);
    }
    return dark;
}

/* The table reciprocal against the division it stands for. */
static void reciprocals(void)
{
    unsigned worse = 0;
    for (int32_t d = -9000; d <= 9000; ++d) {
        double want = d > -5 && d < 5 ? 1 << 22 : 16777216.0 / (d < 0 ? -d : d), got = vr_inv(d);
        if (got < want * 0.9997 - 1 || got > want * 1.0003 + 1) ++worse;
    }
    CHECK_EQ_INT(worse, 0);
}

static void pictures(void)
{
    flat();
    for (int y = 4; y < 7; ++y) vw_set(&w, 104, y, -46, VW_DARK);         /* a pillar */
    for (int x = 98; x < 103; ++x) vw_set(&w, x, 4, -44, VW_LIGHT);       /* a wall */
    for (int x = 98; x < 103; ++x) vw_set(&w, x, 5, -44, VW_LIGHT);
    vw_set(&w, 96, 4, -47, VW_LIQUID);
    int32_t ex = 100 * 4096 + 2048, ey = 4 * 4096 + 6636, ez = -50 * 4096 + 2048;
    unsigned level = picture("level", ex, ey, ez, 0, 0, 0x9269ef9bu);
    unsigned down = picture("down", ex, ey, ez, 0, -6600, 0x24442289u);         /* 36 degrees */
    unsigned up = picture("up", ex, ey, ez, 0, 8000, 0x907a7e15u);              /* 44 degrees */
    picture("turned", ex, ey, ez, 0xe000, -3000, 0x9e6dc8edu);
    picture("diagonal", ex, ey, ez, 0x2000, -1500, 0x083b98a5u);
    unsigned floor = picture("floor", ex, ey, ez, 0x1000, -16128, 0x2bef45e4u);           /* straight down */
    unsigned sky = picture("sky", ex, ey, ez, 0x1000, 16128, 0x1f116dc5u);                /* straight up */
    CHECK(level > 500 && level < 6000);
    CHECK(down > level);
    CHECK(up < level);
    CHECK(floor > 200);                                 /* the ground under the feet */
    CHECK(sky < 50);
    /* Textures: the water's moves with vr_frame; near stone has texels of
     * more than one level, far stone does not. */
    static uint8_t a[2][64], b[2][64];
    int32_t above[3] = { 96 * 4096 + 2048, 6 * 4096, -47 * 4096 + 2048 };
    vr_page(a[0], a[1], 4, &w, above, 0, -16128);
    vr_frame = 1;
    vr_page(b[0], b[1], 4, &w, above, 0, -16128);
    vr_frame = 0;
    CHECK(memcmp(a, b, sizeof a) != 0);
    int32_t near[3] = { 104 * 4096 + 2048, 5 * 4096, -48 * 4096 }, far[3] = { 104 * 4096 + 2048, 5 * 4096, -56 * 4096 };
    unsigned levels[2] = { 0, 0 };
    for (int i = 0; i < 2; ++i) {
        vr_page(a[0], a[1], 3, &w, i ? far : near, 0, 0);
        for (int x = 28; x < 36; ++x)
            for (int y = 0; y < 8; ++y) levels[i] |= 1u << ((a[0][x] >> y & 1) | (a[1][x] >> y & 1) << 1);
    }
    CHECK(levels[0] & 2u);                              /* the stone's light specks */
    CHECK(!(levels[0] & 1u));                           /* no white: its darkest texels stay dark on a z side */
    CHECK(!(levels[1] & 2u) && levels[1] & 4u);
    /* Golden frames from the untrimmed caster. Include a page with sky
     * and ground, a completely white frame and a changing top layer. */
    flat();
    picture("flat", ex, ey, ez, 0, 0, 0x53592d87u);
    picture("mixed", ex, ey, ez, 0, 2304, 0x4eb242e5u);
    picture("above", ex, ey, ez, 8192, 5400, 0x1f116dc5u);
    vw_set(&w, 100, 6, -48, VW_DARK);
    picture("high", ex, ey, ez, 0, 2304, 0x467f5271u);
    vw_set(&w, 100, 6, -48, VW_AIR);
    picture("removed", ex, ey, ez, 0, 2304, 0x4eb242e5u);
}

int main(int argc, char **argv)
{
    int32_t q12 = 0;
    CHECK(vw_teleport_q12(0, VW_POS_LIMIT / 16, &q12));
    CHECK_EQ_INT(q12, VW_POS_LIMIT);
    CHECK(!vw_teleport_q12(q12, 1, &q12));
    CHECK_EQ_INT(q12, VW_POS_LIMIT);
    CHECK(vw_teleport_q12(0, -VW_POS_LIMIT / 16, &q12));
    CHECK_EQ_INT(q12, -VW_POS_LIMIT);
    CHECK(!vw_teleport_q12(q12, -1, &q12));
    CHECK_EQ_INT(q12, -VW_POS_LIMIT);
    CHECK(vw_teleport_q12(q12, 1, &q12));
    CHECK_EQ_INT(q12, -VW_POS_LIMIT + 16);

    int i = 1;
    if (argc > 2 && !strcmp(argv[1], "-o")) { out_dir = argv[2]; i = 3; }
    window();
    cast();
    reciprocals();
    pictures();
    if (i < argc) capture(argv[i]);
    return check_summary("test_vox_world");
}
