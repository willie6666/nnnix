/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "../../bin/vox_world.h"
#include "../../bin/vox_render.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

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
    struct vw_ray r = { .tmax = 5 << 12, .top = VW_H };
    r.d[a] = sign * 4096;
    for (int i = 0; i < 3; ++i) r.inv[i] = vw_inv(r.d[i]);
    return vw_cast(&w, eye, &r, h);
}

static void test_thin_blocks(void)
{
    const int32_t eye[] = { 2048, 5 * 4096 + 1792, -2048 };
    const int32_t upper[] = { 2048, 6 * 4096 + 1792, -2048 };
    struct vw_hit h;
    struct vw_box b;
    unsigned state;

    reset();
    blocks(0, 5, 0, 64u << 4 | 1);
    blocks(0, 6, 0, 64u << 4 | 8);
    assert(cast(eye, 2, 1, &h) && h.b[1] == 5 && h.b[2] == 0);
    assert(cast(upper, 2, 1, &h) && h.b[1] == 6 && h.b[2] == 0);
    blocks(0, 5, 0, 64u << 4 | 5);         /* open door uses the upper hinge */
    assert(!cast(eye, 2, 1, &h) && !cast(upper, 2, 1, &h));
    state = vw_special_state(&w, 0, 5, 0, VD_DOOR + 5);
    assert(vw_special_box(state, 0, 1, &b) && b.lo[0] == 13 && b.hi[0] == 16);
    blocks(0, 6, 0, 64u << 4 | 9);         /* other hinge rotates to opposite X wall */
    state = vw_special_state(&w, 0, 5, 0, VD_DOOR + 5);
    assert(vw_special_box(state, 0, 1, &b) && b.lo[0] == 0 && b.hi[0] == 3);
    blocks(0, 6, 0, 0);                    /* without hinge, no spurious open passage */
    assert(cast(eye, 2, 1, &h));

    reset();
    blocks(0, 5, 0, 107u << 4);
    assert(cast(eye, 2, 1, &h) && h.b[2] == 0);
    assert(vw_special_box(VD_GATE, 0, 1, &b) && b.hi[1] == 24 && b.hi[0] == 16);
    blocks(0, 5, 0, 107u << 4 | 4);
    assert(!cast(eye, 2, 1, &h));          /* walk/aim through middle of open gate */
    assert(!vw_special_box(VD_GATE + 2, 0, 1, &b));

    reset();
    blocks(0, 5, 0, 102u << 4);
    const int32_t left[] = { 512, 5 * 4096 + 1792, -2048 };
    blocks(1, 5, 0, 1u << 4);              /* draw only the east arm */
    assert(vw_fence_links(&w, 0, 5, 0, VD_PANE) == 1);
    assert(!cast(left, 2, 1, &h));
    blocks(1, 5, 0, 0);
    blocks(-1, 5, 0, 95u << 4);
    assert(vw_fence_links(&w, 0, 5, 0, VD_PANE) == 2);
    assert(cast(left, 2, 1, &h) && h.t == 3840);
    state = vw_special_state(&w, 0, 5, 0, VD_PANE);
    assert(vw_special_box(state, 0, 1, &b) && b.lo[0] == 0 && b.hi[0] == 9);
    assert(b.lo[2] == 7 && b.hi[2] == 9);

    reset();
    const int32_t above[] = { 2048, 6 * 4096 + 1024, 2048 };
    blocks(0, 5, 0, 96u << 4);
    assert(cast(above, 1, -1, &h) && h.t == 4352);
    blocks(0, 5, 0, 96u << 4 | 8);
    assert(cast(above, 1, -1, &h) && h.t == 1024);
    blocks(0, 5, 0, 96u << 4 | 4);
    assert(!cast(above, 1, -1, &h));
    blocks(0, 5, 0, 171u << 4);             /* coarse air still exposes thin geometry */
    assert(cast(above, 1, -1, &h) && h.t == 4864);
    blocks(0, 5, 0, 78u << 4 | 2);
    assert(cast(above, 1, -1, &h) && h.t == 3584);
    assert(vw_special_box(VD_SNOW + 2, 0, 1, &b) && b.hi[1] == 4);
    assert(!vw_special_box(VD_RAIL, 0, 1, &b));
    static const struct {
        unsigned id, code, top, solid;
    } examples[] = {
        {26, VD_BED, 9, 1}, {54, VD_CHEST, 14, 1}, {59, VD_CROP, 13, 0},
        {65, VD_LADDER, 16, 0}, {81, VD_CACTUS, 16, 1}, {111, VD_LILY, 1, 1},
        {151, VD_SENSOR, 6, 1},
    };
    for (unsigned i = 0; i < sizeof examples / sizeof *examples; ++i) {
        unsigned meta = examples[i].id == 65 ? 2 : 0;
        unsigned d = vw_detail_code(examples[i].id << 4 | meta);
        assert(d == examples[i].code && vw_special_box(d, 0, 0, &b));
        assert(b.hi[1] == examples[i].top);
        assert((unsigned)vw_special_box(d, 0, 1, &b) == examples[i].solid);
    }
    assert(vw_special_box(vw_detail_code(92u << 4 | 3), 0, 1, &b));
    assert(b.lo[0] == 7 && b.hi[1] == 8);

}

/* Glass panes, stained glass panes and bars link symmetrically, regardless
 * of which cell is resolved first. Do not add links to ordinary fences. */
static void test_pane_pairs(void)
{
    static const unsigned ids[] = { 102, 160, 101 };
    for (unsigned i = 0; i < 3; ++i)
        for (unsigned j = 0; j < 3; ++j) {
            reset();
            blocks(0, 5, 0, ids[i] << 4);
            blocks(1, 5, 0, ids[j] << 4);
            blocks(-1, 5, 0, 85u << 4);
            assert(vw_fence_links(&w, 0, 5, 0, vw_detail_at(&w, 0, 5, 0)) == 1);
            assert(vw_fence_links(&w, 1, 5, 0, vw_detail_at(&w, 1, 5, 0)) == 2);
        }
}

static void test_links_and_slopes(void)
{
    struct vw_box b;
    reset();
    blocks(0, 5, 0, 54u << 4 | 2);
    blocks(1, 5, 0, 54u << 4 | 2);
    unsigned chest = vw_detail_at(&w, 0, 5, 0);
    assert(vw_special_box(vw_special_state(&w, 0, 5, 0, chest), 0, 1, &b) && b.hi[0] == 16);
    assert(vw_special_box(vw_special_state(&w, 1, 5, 0, chest), 0, 1, &b) && b.lo[0] == 0);
    blocks(1, 5, 0, 146u << 4 | 2);              /* trapped doesn't join ordinary */
    assert(vw_special_box(vw_special_state(&w, 0, 5, 0, chest), 0, 1, &b) && b.hi[0] == 15);
    blocks(0, 5, 0, 146u << 4 | 4);
    blocks(0, 5, -1, 146u << 4 | 4);
    chest = vw_detail_at(&w, 0, 5, 0);
    assert(vw_special_box(vw_special_state(&w, 0, 5, 0, chest), 0, 0, &b) && b.lo[2] == 0);
    assert(vw_special_box(vw_special_state(&w, 0, 5, -1, chest), 0, 0, &b) && b.hi[2] == 16);
    assert(vw_detail_code(130u << 4 | 4) == VD_CHEST);
    struct vw_hit h;
    const int32_t above[] = { 1024, 6 * 4096 + 2048, 1024 };
    for (unsigned direction = 0; direction < 4; ++direction) {
        reset();
        unsigned rail = vw_detail_code(66u << 4 | (2 + direction));
        assert(rail == VD_SLOPE_RAIL + direction);
        assert(vw_detail_code(27u << 4 | (10 + direction)) == rail); /* powered metadata */
        blocks(0, 5, 0, 66u << 4 | (2 + direction));
        assert(cast(above, 1, -1, &h) && h.b[1] == 5 && h.axis == 1);
        assert(h.t == (direction == 1 || direction == 2 ? 2816 : 4864));
        assert(!vw_special_box(rail, 0, 1, &b));
    }
    assert(vw_detail_code(66u << 4 | 9) == VD_RAIL); /* curved ordinary rail, flat */
    assert(vw_is_ladder(vw_detail_code(65u << 4 | 2)) && !vw_is_ladder(VD_SLOPE_RAIL));
}

static void test_glass_cast(void)
{
    struct vw_hit h;
    struct vw_ray r = { .d = { 0, 0, 4096 }, .tmax = 5 * 4096, .top = VW_H };
    const int32_t eye[3] = { 2048, 5 * 4096 + 2048, -2048 };
    for (unsigned i = 0; i < 3; ++i) r.inv[i] = vw_inv(r.d[i]);
    reset();
    blocks(0, 5, 0, 20u << 4);              /* clear */
    blocks(0, 5, 1, 95u << 4 | 5);          /* stained */
    blocks(0, 5, 2, 1u << 4);
    assert(vw_cast(&w, eye, &r, &h) && h.b[2] == 0);
    assert(vw_cast_render(&w, eye, &r, &h, 1) && h.b[2] == 1);
    assert(vw_cast_render(&w, eye, &r, &h, 3) && h.b[2] == 2);
    blocks(0, 5, 0, 101u << 4);             /* iron bars never transparent */
    assert(vw_cast_render(&w, eye, &r, &h, 3) && h.b[2] == 0);
    blocks(0, 5, 0, 102u << 4);
    assert(vw_cast(&w, eye, &r, &h) && h.b[2] == 0);
    assert(vw_cast_render(&w, eye, &r, &h, 3) && h.b[2] == 2);
}

static void compact_reciprocals(void)
{
    for (int32_t d = -9000; d <= 9000; ++d) {
        double want = d > -5 && d < 5 ? 1 << 22 : 16777216.0 / (d < 0 ? -d : d);
        int32_t got = vr_inv(d);
        assert(got >= want * 0.9997 - 1 && got <= want * 1.0003 + 1);
    }
}

static void test_circuit_shapes(void)
{
    struct vw_box b;
    struct vw_hit h;
    reset();
    for (unsigned mount = 1; mount <= 5; ++mount) {
        assert(vw_detail_code(50u << 4 | mount) == VD_TORCH + mount - 1);
        assert(vw_detail_code(76u << 4 | mount) == VD_TORCH_RED + mount - 1);
        assert(vw_detail_code(75u << 4 | mount) == VD_TORCH_OFF + mount - 1);
    }
    blocks(0, 5, 0, 50u << 4 | 5);
    const int32_t eye[] = { 2048, 5 * 4096 + 2048, -2048 };
    const int32_t miss[] = { 512, 5 * 4096 + 2048, -2048 };
    assert(cast(eye, 2, 1, &h) && h.b[2] == 0 && h.t == 3840);
    assert(!cast(miss, 2, 1, &h));
    assert(!vw_special_box(VD_TORCH + 4, 0, 1, &b));

    assert(vw_detail_code(69u << 4 | 6) == VD_SWITCH + 5);
    assert(vw_detail_code(69u << 4 | 15) == VD_SWITCH_ON);
    unsigned mark = vw_detail_code(77u << 4 | 3);
    assert(mark == VD_SWITCH + 3 && vw_special_box(mark, 0, 0, &b) && b.hi[2] == 3);
    mark = vw_detail_code(143u << 4 | 11);
    assert(mark == VD_SWITCH_ON + 3 && vw_special_box(mark, 0, 0, &b) && b.hi[2] == 1);
    assert(!vw_special_box(mark, 0, 1, &b));

    reset();
    blocks(0, 5, 0, 55u << 4 | 8);
    blocks(1, 5, 0, 55u << 4);
    blocks(0, 5, -1, 75u << 4 | 5);
    blocks(-1, 5, 0, 50u << 4 | 5);  /* ordinary lamps are not circuit links */
    assert(vw_detail_at(&w, 0, 5, 0) == VD_WIRE_ON);
    unsigned wire = vw_special_state(&w, 0, 5, 0, VD_WIRE_ON);
    assert((wire >> 9) == 9);
    assert(vw_special_box(wire, 0, 0, &b) && b.lo[0] == 7 && b.hi[0] == 16);
    assert(vw_special_box(wire, 1, 0, &b) && b.lo[2] == 0 && b.hi[2] == 9 && b.hi[1] == 1);
    assert(!vw_special_box(wire, 0, 1, &b));
    assert(vw_detail_code(55u << 4) == VD_WIRE);
    const int32_t above[] = { 2048, 6 * 4096 + 2048, 2048 };
    assert(cast(above, 1, -1, &h) && h.b[1] == 5 && h.t == 5888);

    /* The compact trapdoor codec still holds all distinct geometries. */
    for (unsigned face = 0; face < 4; ++face) {
        assert(vw_detail_code(96u << 4 | face) == VD_TRAP);
        assert(vw_detail_code(96u << 4 | face | 8) == VD_TRAP + 1);
        assert(vw_detail_code(96u << 4 | face | 4) == VD_TRAP + 2 + face);
        assert(vw_detail_code(96u << 4 | face | 12) == VD_TRAP + 2 + face);
    }
}

static void render_down(uint8_t image[2][64])
{
    const int32_t eye[] = { 2048, 6 * 4096, 2048 };
    vr_page(image[0], image[1], 4, &w, eye, 0, -16384);
}

static unsigned tile_pixel(unsigned u, unsigned v)
{
    /* Look almost perpendicularly at the center of a particular texel. */
    uint8_t image[2][64];
    const int32_t eye[] = { (int32_t)u * 512 + 256, 5 * 4096 + 768, (int32_t)v * 512 + 256 };
    vr_page(image[0], image[1], 4, &w, eye, 0, -16384);
    return (image[0][32] & 1) | (image[1][32] & 1) << 1;
}

static void test_diode_texture_facing(void)
{
    static const uint8_t positions[][2] = {{3, 1}, {6, 3}, {4, 6}, {1, 4}};
    for (unsigned f = 0; f < 4; ++f) {
        reset();
        vr_atlas_reset();
        blocks(0, 5, 0, 149u << 4 | f);
        vr_atlas_ok = 2;
        (void)tile_pixel(3, 1);
        unsigned slot, key = vr_atlas_choose(&slot);
        assert(key && vr_atlas_shape_word(key) == (149u << 4));
        uint8_t tile[VR_ATLAS_BYTES] = {0};
        tile[2] = 0xc0; /* a single black marker at U=3, V=1 */
        vr_atlas_store(slot, key, tile);
        for (unsigned v = 0; v < 8; ++v)
            for (unsigned u = 0; u < 8; ++u)
                assert(tile_pixel(u, v) == (u == positions[f][0] && v == positions[f][1] ? 3u : 0u));
    }
    vr_atlas_reset();
}

static void test_powered_tile_miss(void)
{
    static const unsigned powered[] = { 55u << 4 | 15, 69u << 4 | 13 };
    uint8_t fallback[2][64], result[2][64], legacy[2][64], tile[VR_ATLAS_BYTES];
    memset(tile, 255, sizeof tile);
    for (unsigned i = 0; i < sizeof powered / sizeof *powered; ++i) {
        reset();
        vr_atlas_reset();
        blocks(0, 5, 0, powered[i]);
        render_down(fallback);
        vr_atlas_ok = 2;
        render_down(result);
        assert(!memcmp(result, fallback, sizeof result));
        unsigned slot, key = vr_atlas_choose(&slot);
        assert(key && vr_atlas_shape_word(key) == (i ? (69u << 4 | 8) : powered[i]));

        /* An identical hot tile should get legacy brightening for VXT1,
         * but its per-state VXT2 texels must be used unmodified. */
        vr_atlas_store(slot, key, tile);
        vr_atlas_ok = 1;
        render_down(legacy);
        vr_atlas_ok = 2;
        render_down(result);
        assert(memcmp(legacy, result, sizeof result));
    }
    vr_atlas_reset();
}

static void test_model_override(void)
{
    uint8_t saved[VW_MODEL_BYTES], model[VW_MODEL_BYTES] = { 0 };       /* all boxes one unit wide */
    struct vw_box b;
    assert(vw_models_validate(model));
    model[0] = 0x34;                           /* x high equals x low: reject */
    assert(!vw_models_validate(model));
    model[0] = 0xe4;                           /* x [4,15) */
    model[1] = 0x92;                           /* y [2,10) */
    model[2] = 0xaf;                           /* invalid reversed z */
    assert(!vw_models_validate(model));
    model[2] = 0xa6;                           /* z [6,11) */
    model[8 * 3 + 1] = 0x55;                   /* 1/16 cactus becomes no collision */
    assert(vw_models_validate(model));
    for (unsigned i = 0; i < VW_MODEL_BYTES; ++i) {
        saved[i] = vw_models[i];
        vw_models[i] = model[i];
    }
    assert(vw_special_box(VD_CARPET, 0, 0, &b));
    assert(b.lo[0] == 4 && b.hi[0] == 15 && b.lo[1] == 2 && b.hi[1] == 10 &&
           b.lo[2] == 6 && b.hi[2] == 11);
    assert(vw_special_box(VD_CARPET, 0, 1, &b) && b.hi[1] == 10);
    assert(vw_special_box(VD_CACTUS, 0, 0, &b) && b.lo[1] == 5 && b.hi[1] == 6);
    assert(!vw_special_box(VD_CACTUS, 0, 1, &b));
    for (unsigned i = 0; i < VW_MODEL_BYTES; ++i) vw_models[i] = saved[i];
    assert(vw_special_box(VD_CARPET, 0, 0, &b) && b.hi[0] == 16 && b.hi[1] == 1);
}

static void test_extra_models(void)
{
    struct vw_box b;
    struct vw_hit h;
    reset();
    /* Every catalogued family except the server's moving piston proxy
     * survives a round trip through the rolling 9-bit window. */
    for (unsigned i = 0; i < sizeof vx_ids; ++i) {
        unsigned id = vx_ids[i];
        if (i) assert(id > vx_ids[i - 1]);
        for (unsigned meta = 0; meta < 16; ++meta) {
            unsigned word = 16 * id + meta, d = vw_detail_code(word);
            blocks(-1, 5, 0, word);
            assert(vw_detail_at(&w, -1, 5, 0) == d);
            if (id == 36) { assert(!d); continue; }
            unsigned expected = id == 149 && (meta & 8) ? VD_ID_150 : VD_EXTRA + 1 + i;
            assert(d >= 256 && vw_is_shape(d) && vx_base(d) == expected);
            assert(vw_special_box(d, 0, 0, &b));
            if (!(id == 106 && !(meta & 1)))
                for (unsigned k = 0; k < 3; ++k) assert(b.lo[k] < b.hi[k] && b.hi[k] <= 16);
        }
    }
    blocks(-1, 5, 0, 16); /* Clear the high bit independently of the low byte. */
    assert(vw_detail_at(&w, -1, 5, 0) == VD_STONE);
    blocks(-4, 5, -4, 60 << 4);
    blocks(-2, 5, -2, 88 << 4);
    assert(vw_detail_move(&w, 2, 5, 2, 0));
    assert(vw_detail_at(&w, 4, 5, 4) == 0);
    assert(vw_detail_at(&w, -2, 5, -2) == VD_ID_88);
    vw_detail_clear(&w, -1, -1);
    assert(vw_detail_at(&w, -2, 5, -2) == 0);

    assert(vw_special_box(VD_ID_60, 0, 0, &b) && b.hi[1] == 15);
    assert(vw_special_box(vw_detail_code((60 << 4) | 7), 0, 1, &b) && b.hi[1] == 16);
    assert(vw_special_box(VD_ID_88, 0, 1, &b) && b.hi[1] == 14);
    assert(vw_special_box(VD_ID_93, 0, 1, &b) && b.hi[1] == 2);
    assert(!vw_special_box(VD_ID_93, 1, 1, &b));
    assert(!vw_special_box(VD_ID_93, 3, 0, &b));
    assert(vw_special_box(VD_ID_150, 3, 0, &b) && b.lo[0] == 10);
    assert(vw_special_box(VD_ID_93, 1, 0, &b) && b.lo[0] == 7 && b.lo[2] == 3);
    assert(vw_special_box(vw_detail_code((93 << 4) | 1), 1, 0, &b) && b.lo[0] == 11 && b.lo[2] == 7);
    assert(vw_special_box(vw_detail_code((68 << 4) | 2), 0, 0, &b) && b.lo[2] == 14);
    assert(vw_special_box(vw_detail_code((68 << 4) | 3), 0, 0, &b) && b.hi[2] == 2);
    assert(vw_special_box(vw_detail_code((68 << 4) | 4), 0, 0, &b) && b.lo[0] == 14);
    assert(vw_special_box(vw_detail_code((68 << 4) | 5), 0, 0, &b) && b.hi[0] == 2);

    reset();
    blocks(0, 5, 0, 139 << 4);
    blocks(-1, 5, 0, (139 << 4) | 1);
    unsigned st = vw_special_state(&w, 0, 5, 0, VD_ID_139);
    assert(vw_special_box(st, 1, 0, &b) && b.lo[0] == 0 && b.hi[1] == 13);
    assert(vw_special_box(st, 1, 1, &b) && b.hi[1] == 24);
    assert(vw_special_box(st, 2, 0, &b) && b.hi[0] == 0);
    unsigned moss = vw_detail_at(&w, -1, 5, 0);
    assert(vw_is_wall(moss) && vw_fence_links(&w, -1, 5, 0, moss) == 1);

    reset();
    blocks(0, 5, 0, 55 << 4);
    blocks(1, 5, 0, (94 << 4) | 1);
    blocks(0, 5, 1, (150 << 4) | 2);
    blocks(-1, 5, 0, (93 << 4) | 2); /* Not a connection on the side. */
    assert((vw_special_state(&w, 0, 5, 0, VD_WIRE) >> 9) == 5);

    reset();
    blocks(0, 5, 0, 166 << 4);
    blocks(0, 5, 1, 16);
    const int32_t eye[] = {2048, 5 * 4096 + 2048, -2048};
    struct vw_ray r = { .d = {0, 0, 4096}, .tmax = 5 << 12, .top = VW_H };
    for (unsigned k = 0; k < 3; ++k) r.inv[k] = vw_inv(r.d[k]);
    assert(vw_cast(&w, eye, &r, &h) && h.b[2] == 0);
    assert(vw_cast_render(&w, eye, &r, &h, 4) && h.b[2] == 1);
    assert(vw_special_box(VD_ID_166, 0, 1, &b) && b.hi[1] == 16);

    unsigned wet = 0, moss_tile = 0, powered = 0;
    for (unsigned k = VR_ATLAS_SHAPES; k < 256; ++k) {
        unsigned word = vr_atlas_shape_word(k);
        wet += word == (60 << 4 | 7);
        moss_tile += word == (139 << 4 | 1);
        powered += word == (150 << 4);
    }
    assert(wet == 1 && moss_tile == 1 && powered == 1);
}

static void test_container_collision(void)
{
    struct vw_box b;
    assert(vw_special_box(VD_ID_117, 0, 1, &b) && b.hi[1] == 2);
    assert(b.lo[0] == 0 && b.hi[0] == 16 && b.lo[2] == 0 && b.hi[2] == 16);
    assert(vw_special_box(VD_ID_117, 1, 1, &b) && b.hi[1] == 14);
    assert(b.lo[0] == 7 && b.hi[0] == 9 && b.lo[2] == 7 && b.hi[2] == 9);
    assert(!vw_special_box(VD_ID_117, 2, 1, &b));

    assert(vw_special_box(VD_ID_118, 0, 1, &b) && b.hi[1] == 5);
    for (unsigned i = 0; i < 4; ++i) {
        unsigned a = (i & 1) * 2;
        assert(vw_special_box(VD_ID_118, i + 1, 1, &b) && b.hi[1] == 16);
        assert(b.lo[a] == (i & 2 ? 14 : 0) && b.hi[a] == (i & 2 ? 16 : 2));
        assert(b.lo[2 - a] == 0 && b.hi[2 - a] == 16);
    }
    assert(!vw_special_box(VD_ID_118, 5, 1, &b));
}

static void test_oriented_models(void)
{
    struct vw_box b;
    struct vw_hit h;
    static const unsigned axes[] = {2, 0, 2, 0};
    static const unsigned sides[] = {1, 0, 0, 1};
    reset();
    for (unsigned mask = 0; mask < 16; ++mask) {
        unsigned code = vw_detail_code(106 << 4 | mask);
        assert(code == VD_VINE_FACES + mask);
        for (unsigned i = 0; i < 4; ++i) {
            assert(vw_special_box(code, i, 0, &b));
            if (!(mask & 1u << i)) { assert(b.hi[0] == 0); continue; }
            unsigned a = axes[i];
            assert(b.lo[a] == sides[i] * 15 && b.hi[a] == b.lo[a] + 1);
        }
        assert(!vw_special_box(code, 0, 1, &b));
    }
    const int32_t eye[] = {2048, 5 * 4096 + 2048, -2048};
    blocks(0, 5, 0, (106 << 4) | 1);
    assert(cast(eye, 2, 1, &h) && h.t == 2048 + 15 * 256);
    blocks(0, 5, 0, (106 << 4) | 4);
    assert(cast(eye, 2, 1, &h) && h.t == 2048);
    blocks(0, 5, 0, 106 << 4);
    assert(!cast(eye, 2, 1, &h));
    const int32_t ceiling_eye[] = {2048, 5 * 4096 + 3968, -2048};
    static const unsigned roofs[] = {1, 18, 46, 52, 86, 88, 89, 103, 120, 166, 169};
    for (unsigned i = 0; i < sizeof roofs / sizeof *roofs; ++i) {
        blocks(0, 6, 0, roofs[i] << 4);
        unsigned hanging = vw_special_state(&w, 0, 5, 0, VD_VINE_FACES);
        assert(vw_special_box(hanging, 4, 0, &b) && b.hi[0] == 16 && b.lo[1] == 15);
        assert(cast(ceiling_eye, 2, 1, &h) && h.b[2] == 0);
    }
    static const unsigned not_roofs[] = {0, 20, 44, 95};
    for (unsigned i = 0; i < sizeof not_roofs / sizeof *not_roofs; ++i) {
        blocks(0, 6, 0, not_roofs[i] << 4);
        assert(!cast(ceiling_eye, 2, 1, &h));
    }

    for (unsigned facing = 2; facing <= 5; ++facing) {
        unsigned a = facing < 4 ? 2 : 0;
        for (unsigned j = 0; j < 4; ++j) {
            static const unsigned ids[] = {65, 68, 144, 177};
            unsigned code = vw_detail_code(ids[j] << 4 | facing);
            assert(vw_special_box(code, 0, 0, &b));
            assert((facing & 1) ? b.lo[a] == 0 : b.hi[a] == 16);
            assert(b.hi[a] - b.lo[a] == (j == 2 ? 8 : 2));
            if (j == 2) {
                assert(vw_special_box(code, 0, 1, &b));
                assert(b.lo[1] == 4 && b.hi[1] == 12);
                assert(b.lo[2 - a] == 4 && b.hi[2 - a] == 12);
            }
            if (j == 3) assert(b.lo[2 - a] == 2 && b.hi[2 - a] == 14);
        }
        unsigned hopper = vw_detail_code(154 << 4 | facing);
        assert(vw_special_box(hopper, 1, 0, &b) && b.lo[1] == 4);
        assert(vw_special_box(hopper, 2, 0, &b));
        assert((facing & 1) ? b.hi[a] == 16 : b.lo[a] == 0);
    }
    assert(vw_special_box(VD_ID_154, 1, 0, &b) && b.lo[1] == 0);
    assert(!vw_special_box(VD_ID_154, 2, 0, &b));
    for (unsigned rotation = 0; rotation < 8; ++rotation) {
        unsigned sign = vw_detail_code(63 << 4 | (rotation * 2));
        unsigned banner = vw_detail_code(176 << 4 | (rotation * 2));
        assert(sign == VD_POST_SIGN + rotation && banner == VD_POST_BANNER + rotation);
        assert(vw_special_box(sign, 0, 0, &b) && b.lo[1] == 8);
        assert(vw_special_box(sign, rotation & 1 ? 3 : 1, 0, &b) && b.hi[1] == 8);
        assert(!vw_special_box(sign, rotation & 1 ? 4 : 2, 0, &b));
        assert(!vw_special_box(banner, 0, 1, &b));
        if (rotation & 1) {
            unsigned near_x = b.lo[0];
            assert(vw_special_box(sign, 2, 0, &b) && b.lo[0] > near_x);
        }
    }
    assert(vw_special_box(vw_detail_code(144 << 4 | 1), 0, 1, &b));
    assert(b.lo[1] == 0 && b.hi[1] == 8); /* floor skull stays lower than wall skull */

    static const unsigned piston_axis[] = {1, 2, 0};
    for (unsigned f = 0; f < 6; ++f) {
        unsigned a = piston_axis[f / 2], head = vw_detail_code(34 << 4 | f);
        assert(vw_special_box(head, 0, 0, &b));
        assert(b.lo[a] == (f & 1 ? 12u : 0u) && b.hi[a] == b.lo[a] + 4);
        assert(vw_special_box(head, 1, 1, &b));
        assert(b.hi[a] - b.lo[a] == 12);
        unsigned base = vw_detail_code(33 << 4 | (f + 8));
        assert(vw_special_box(base, 0, 0, &b));
        assert(b.lo[a] == (f & 1 ? 0u : 4u) && b.hi[a] - b.lo[a] == 12);
        assert(vw_special_box(base, 0, 1, &b) && b.hi[a] == 16 && b.lo[a] == 0);
    }
    reset();
    blocks(0, 5, 0, 34 << 4 | 1); /* plate at top, shaft below */
    blocks(1, 5, 0, 1 << 4);
    const int32_t shaft_eye[] = {-2048, 5 * 4096 + 1536, 2048};
    const int32_t inside_eye[] = {512, 5 * 4096 + 1536, 2048};
    const int32_t plate_eye[] = {-2048, 5 * 4096 + 3584, 2048};
    struct vw_ray r = {.d = {4096, 0, 0}, .inv = {4096, vw_inv(0), vw_inv(0)}, .tmax = 5 << 12, .top = VW_H};
    assert(cast(shaft_eye, 0, 1, &h) && h.b[0] == 1);
    assert(cast(inside_eye, 0, 1, &h) && h.b[0] == 1);
    assert(cast(plate_eye, 0, 1, &h) && h.b[0] == 0);
    assert(vw_cast_render(&w, shaft_eye, &r, &h, 0) && h.b[0] == 0);
    assert(vw_cast_render(&w, inside_eye, &r, &h, VW_RENDER_CUTOUT) && h.b[0] == 0);
}

/* Rays from all around at a plant: a hit is on one of the two planes, where
 * the tuft has a texel, and none nearer was missed. The eye is rounded to
 * 1/256 block, so rays along a plane or at a texel's edge are left out. */
static void test_plant(void)
{
    static const uint8_t tuft[8] = { 0x10, 0x52, 0x54, 0x35, 0xb6, 0x9c, 0x5a, 0x3c };
    unsigned hits = 0, misses = 0;
    uint32_t seed = 1;
#define RANDOM(n) ((int32_t)((seed = seed * 1103515245u + 12345u) >> 8) % (n))
    reset();
    blocks(0, 5, 0, (31 << 4) | 1);
    for (unsigned k = 0; k < 20000; ++k) {
        int32_t at[3] = { RANDOM(4096), 5 * 4096 + RANDOM(4096), RANDOM(4096) };    /* a point in its cell */
        int32_t eye[3] = { RANDOM(6 * 4096) - 10240, 5 * 4096 + RANDOM(4096), RANDOM(6 * 4096) - 10240 };
        struct vw_ray r = { .tmax = 8 << 12, .top = VW_H };
        for (unsigned a = 0; a < 3; ++a) {
            r.d[a] = (at[a] - eye[a]) / 2;
            r.inv[a] = vw_inv(r.d[a]);
        }
        double best = 1e9;
        int near_edge = 0;
        for (unsigned a = 0; a < 3; a += 2) {
            int32_t side = r.d[a] < 0 ? -r.d[a] : r.d[a];
            for (unsigned o = 0; o < 3; ++o)
                if (r.d[o] > side * 3 || r.d[o] < side * -3) near_edge = 1;
            if (near_edge) break;
            double t = (2048.0 - eye[a]) / r.d[a], u = eye[2 - a] + t * r.d[2 - a], v = eye[1] - 5 * 4096 + t * r.d[1];
            if (t < 0 || t > 7.9) continue;
            double fu = u / 512 - (int)(u / 512), fv = v / 512 - (int)(v / 512);
            if (u < -40 || v < -40 || u > 4136 || v > 4136) continue;
            if (fu < .1 || fu > .9 || fv < .1 || fv > .9) near_edge = 1;
            if (u < 0 || v < 0 || u >= 4096 || v >= 4096) continue;
            if ((tuft[7 - (int)v / 512] >> ((int)u / 512) & 1) && t < best) best = t;
        }
        if (near_edge) continue;
        struct vw_hit h;
        int hit = vw_cast_render(&w, eye, &r, &h, VW_RENDER_CUTOUT) && h.b[1] == 5;
        assert(hit == (best < 1e9));
        if (hit) {
            double off = (h.t / 4096.0 - best) * r.d[h.axis];
            assert(!h.b[0] && !h.b[2] && off < 32 && off > -32);
            ++hits;
        } else ++misses;
    }
#undef RANDOM
    assert(hits > 2000 && misses > 2000);
}

static void test_cutout_plane(void)
{
    /* The first and last surfaces of each thick model intersect different
     * texels. The rendered sheet must show the same pixel from both sides. */
    const unsigned words[] = {(65 << 4) | 3, (106 << 4) | 4};
    for (unsigned b = 0; b < 2; ++b) {
        reset();
        blocks(0, 5, 0, words[b]);
        for (unsigned covered = 0; covered < 2; ++covered) {
            int32_t x = (b ? 1440 : 448) - (covered ? 0 : 512);
            int32_t eye[] = {x, 5 * 4096 + (b ? 768 : 2304), 0};
            struct vw_ray r = {.d = {4096, 0, 4096}, .tmax = 5120, .top = VW_H};
            for (unsigned k = 0; k < 3; ++k) r.inv[k] = vw_inv(r.d[k]);
            struct vw_hit h;
            assert(vw_cast_render(&w, eye, &r, &h, VW_RENDER_CUTOUT) == (int)covered);
            if (covered) assert(h.b[0] == 0 && h.b[2] == 0 && h.axis == 2);
            eye[0] += 5120; eye[2] += 5120;
            r.d[0] = r.d[2] = -4096;
            assert(vw_cast_render(&w, eye, &r, &h, VW_RENDER_CUTOUT) == (int)covered);
            if (covered) assert(h.b[0] == 0 && h.b[2] == 0 && h.axis == 2);
        }
    }
}

static void test_cutout(void)
{
    struct vw_ray r = { .d = {0, 0, 4096}, .tmax = 5 << 12, .top = VW_H };
    struct vw_hit h;
    for (unsigned k = 0; k < 3; ++k) r.inv[k] = vw_inv(r.d[k]);
    /* Every texel samples the model at a different world-space ray. */
    static const unsigned rows[][8] = {
        {0x42, 0xff, 0x42, 0x42, 0x42, 0xff, 0x42, 0x42},
        {0x7c, 0xfe, 0xbf, 0x7d, 0x35, 0x6d, 0x29, 0x18},
    };
    for (unsigned b = 0; b < 2; ++b) {
        reset();
        blocks(0, 5, 0, b ? (106 << 4) | 4 : (65 << 4) | 2);
        blocks(0, 5, 1, 16);
        for (unsigned y = 0; y < 8; ++y)
            for (unsigned x = 0; x < 8; ++x) {
                const int32_t eye[] = {(int32_t)x * 512 + 256,
                    5 * 4096 + (7 - (int32_t)y) * 512 + 256, -2048};
                assert(vw_cast(&w, eye, &r, &h) && h.b[2] == 0); /* aiming ignores the cutout */
                assert(vw_cast_render(&w, eye, &r, &h, VW_RENDER_CUTOUT));
                assert(h.b[2] == !(rows[b][y] & (1u << x)));
            }
    }
    /* A hole on the first face must not hide a farther, solid vine face
     * in the same voxel. */
    reset();
    blocks(0, 5, 0, (106 << 4) | 6);
    const int32_t eye[] = {2144, 5 * 4096 + 768, -2048};
    r.d[0] = -2048;
    r.inv[0] = vw_inv(r.d[0]);
    assert(vw_cast(&w, eye, &r, &h) && h.axis == 2);
    assert(vw_cast_render(&w, eye, &r, &h, VW_RENDER_CUTOUT) && h.axis == 0 && h.b[2] == 0);

    /* Ceiling leaves project onto the X/Z grid, not the vertical grid. */
    reset();
    blocks(0, 5, 0, 106 << 4);
    blocks(0, 6, 0, 16);
    int32_t upward[] = {256, 4 * 4096 + 2048, 256};
    r.d[0] = r.d[2] = 0;
    r.d[1] = 4096;
    for (unsigned k = 0; k < 3; ++k) r.inv[k] = vw_inv(r.d[k]);
    assert(vw_cast_render(&w, upward, &r, &h, VW_RENDER_CUTOUT) && h.b[1] == 6);
    upward[0] = 1280;
    assert(vw_cast_render(&w, upward, &r, &h, VW_RENDER_CUTOUT) && h.b[1] == 5);

    /* A wall sign still occludes its background at the same coordinates. */
    reset();
    blocks(0, 5, 0, (68 << 4) | 2);
    blocks(0, 5, 1, 16);
    const int32_t straight[] = {256, 5 * 4096 + 1792, -2048};
    r.d[1] = 0; r.d[2] = 4096;
    for (unsigned k = 0; k < 3; ++k) r.inv[k] = vw_inv(r.d[k]);
    assert(vw_cast_render(&w, straight, &r, &h, VW_RENDER_CUTOUT) && h.b[2] == 0);
}

int main(void)
{
    compact_reciprocals();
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
    int32_t buried[] = { 2, 5 * 4096 + 1024, 2048 };
    assert(cast(buried, 0, -1, &h) && h.b[0] == 0 && h.t == 0);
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
    test_thin_blocks();
    test_pane_pairs();
    test_links_and_slopes();
    test_glass_cast();
    test_circuit_shapes();
    test_diode_texture_facing();
    test_powered_tile_miss();
    test_model_override();
    test_extra_models();
    test_container_collision();
    test_oriented_models();
    test_plant();
    test_cutout_plane();
    test_cutout();
    puts("test_vox_detail: connected models, rail slopes, glass and circuit components passed");
    return 0;
}
