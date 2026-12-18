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
#ifdef VOX_DETAIL
    if (id == 166) return VW_AIR;       /* invisible, with near-window collision */
#endif
    return id > 255 ? VW_DARK : classes[id >> 2] >> ((id & 3) * 2) & 3u;
}

#ifdef VOX_DETAIL
#include "vox_material.h"

_Static_assert(VR_MATERIAL_COUNT < VD_SLAB && VD_LEGACY_END == 255 && VD_DETAIL_END <= 512, "Vox detail code space");

/* Candidate stairs have a rise on the side encoded in the low two
 * bits and are upside down when bit 2 is set (Java 1.8). */
static unsigned block_shape(unsigned word)
{
    unsigned id = word >> 4;
    if (id == 44 || id == 126 || id == 182) return VD_SLAB + !!(word & 8);
    /* One bit per legacy block ID; cheaper than the Thumb switch. */
#define BIT(id) (UINT32_C(1) << ((id) & 31))
    static const uint32_t stairs[] = {
        0, BIT(53), BIT(67), BIT(108) | BIT(109) | BIT(114),
        BIT(128) | BIT(134) | BIT(135) | BIT(136) | BIT(156),
        BIT(163) | BIT(164) | BIT(180),
    };
    if (id < 32 * (sizeof stairs / sizeof *stairs) && (stairs[id >> 5] & BIT(id)))
        return VD_STAIR + (word & 7);
#undef BIT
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
    unsigned i = detail_index(x, y, z), bit = 1u << (i & 7);
    w->detail[i] = (uint8_t)code;
    w->detail_high[i >> 3] = (uint8_t)((w->detail_high[i >> 3] & ~bit) | (code >= 256 ? bit : 0));
}

unsigned vw_detail_at(const struct vw *w, int32_t x, int32_t y, int32_t z)
{
    if (!in_detail(w, x, y, z)) return 0;
    unsigned i = detail_index(x, y, z);
    return w->detail[i] | ((w->detail_high[i >> 3] >> (i & 7)) & 1u) << 8;
}

/* Codes are ordered by group; the next group's start is this group's
 * limit. One catalogue decodes vanilla state and normalizes atlas keys. */
#define TURNS(X) \
    X(VD_VINE_FACES, 106, 15, 0) \
    X(VD_POST_SIGN, 63, 15, 0) X(VD_POST_BANNER, 176, 15, 0) \
    X(VD_PISTON_HEAD, 34, 7, 0) X(VD_PISTON_OUT, 33, 15, 8) X(VD_STICKY_OUT, 29, 15, 8) \
    X(VD_COCOA_FACE, 127, 3, 0) X(VD_HOOK_FACE, 131, 3, 0) \
    X(VD_SKULL_FACE, 144, 7, 2) X(VD_HOPPER_FACE, 154, 7, 2)
static const uint8_t turns[][4] = {
#define TURN(start, id, mask, offset) { start - VD_VINE_FACES, VD_ID_##id - VD_EXTRA, mask, offset },
    TURNS(TURN)
#undef TURN
    { VD_EXTRA_END - VD_VINE_FACES, 0, 0, 0 }
};

unsigned vx_base(unsigned d)
{
    static const uint8_t offset[] = {
#define F(id) VD_ID_##id - VD_EXTRA
        F(93), F(93), F(93), F(93), F(94), F(94), F(94), F(94),
        F(149), F(149), F(149), F(149), F(150), F(150), F(150), F(150),
        F(90), F(68), F(68), F(68), F(177), F(177), F(177), F(145), F(60), F(139)
#undef F
    };
    unsigned n = d - VD_EXTRA_STATE;
    if (n < sizeof offset) return VD_EXTRA + offset[n];
    if (d >= VD_VINE_FACES && d < VD_EXTRA_END) {
        unsigned i = 0;
        while (d - VD_VINE_FACES >= turns[i + 1][0]) ++i;
        return VD_EXTRA + turns[i][1];
    }
    return d;
}

const uint8_t vx_ids[] = {
#define EXTRA_ID(id, model) id,
    VOX_EXTRA(EXTRA_ID)
#undef EXTRA_ID
};

unsigned vw_detail_code(unsigned word)
{
    unsigned id = word >> 4, shape = block_shape(word);
    if (shape) return shape;
    if (id >= 8 && id <= 11) return id < 10 ? VR_LIQUID_WATER : VR_LIQUID_LAVA;
    if (id == 85 || (id >= 188 && id <= 192)) return VD_FENCE_WOOD;
    if (id == 113) return VD_FENCE_NETHER;
    unsigned meta = word & 15;
    if (id == 107 || (id >= 183 && id <= 187)) return VD_GATE + (meta & 1) + ((meta & 4) >> 1);
    if (id == 101) return VD_BARS;
    if (id == 102 || id == 160) return id == 102 ? VD_PANE : VD_TINT_PANE;
    if (id == 64 || id == 71 || (id >= 193 && id <= 197)) return VD_DOOR + (meta & 8 ? 8 + (meta & 1) : meta);
    if (id == 96 || id == 167) return VD_TRAP + (meta & 4 ? 2 + (meta & 3) : meta >> 3);
    if (id == 78) return VD_SNOW + (meta & 7);
    if (id == 171) return VD_CARPET;
    if (id == 27 || id == 28 || id == 66 || id == 157) {
        unsigned rail = id == 66 ? meta : meta & 7;
        return rail >= 2 && rail <= 5 ? VD_SLOPE_RAIL + rail - 2 : VD_RAIL;
    }
    if (id == 70 || id == 72 || id == 147 || id == 148) return VD_PLATE;
    switch (id) {
    case 50: case 75: case 76:
        return (id == 50 ? VD_TORCH : id == 76 ? VD_TORCH_RED : VD_TORCH_OFF) +
               (meta >= 1 && meta <= 5 ? meta - 1 : 4);
    case 55: return meta ? VD_WIRE_ON : VD_WIRE;
    case 69: case 77: case 143: {
        unsigned mount = meta & 7;
        /* Levers have a second floor/ceiling axis; this silhouette keeps
         * the attachment face but not the handle's perpendicular twist. */
        if (mount > 5) mount = mount == 7 ? 0 : 5;
        return (meta & 8 ? VD_SWITCH_ON : VD_SWITCH) + mount;
    }
    case 26: return VD_BED;
    case 54: case 146:
        return meta >= 2 && meta <= 5 ? VD_DOUBLE_CHEST + meta - 2 + (id == 146 ? 4 : 0) : VD_CHEST;
    case 130: return VD_CHEST;        /* Ender chest never joins */
    case 59: case 104: case 105: case 115: case 141: case 142: return VD_CROP;
    case 65: return meta >= 2 && meta <= 5 ? VD_LADDER + meta - 2 : 0;
    case 81: return VD_CACTUS;
    case 92: return VD_CAKE + (meta <= 6 ? meta : 6);
    case 111: return VD_LILY;
    case 151: case 178: return VD_SENSOR;
    }
    /* Full-cube variants use the original O(1) base lookup. Only
     * unmatched IDs consult the new sorted catalogue. */
    unsigned material = vr_material_state(word);
    if (material || id < 6 || id > 177 || id == 36) return material;
    unsigned lo = 0, hi = sizeof vx_ids;
    while (lo < hi) {
        unsigned mid = (lo + hi) >> 1;
        if (id > vx_ids[mid]) lo = mid + 1;
        else if (id < vx_ids[mid]) hi = mid;
        else {
            unsigned d = VD_EXTRA + 1 + mid;
            if (d == VD_ID_90 && (meta & 3) == 2) return VD_PORTAL_TURN;
            if ((d == VD_ID_68 || d == VD_ID_177) && meta >= 3 && meta <= 5)
                return (d == VD_ID_68 ? VD_SIGN_TURN : VD_BANNER_TURN) + meta - 3;
            if (d == VD_ID_145 && (meta & 1)) return VD_ANVIL_TURN;
            if (d == VD_ID_60 && meta) return VD_WET_FARMLAND;
            if (d == VD_ID_139 && (meta & 1)) return VD_MOSSY_WALL;
            if (d == VD_ID_149 && (meta & 8)) d = VD_ID_150;
            if ((d >= VD_ID_93 && d <= VD_ID_94) || (d >= VD_ID_149 && d <= VD_ID_150)) {
                unsigned a = meta & 3;
                if (a) return VD_EXTRA_STATE + 4 * (d >= VD_ID_149 ? d - VD_ID_149 + 2 : d - VD_ID_93) + a;
            }
            for (unsigned i = 0; i + 1 < sizeof turns / sizeof turns[0]; ++i) {
                if (turns[i][1] != d - VD_EXTRA) continue;
                unsigned m = (meta & turns[i][2]) - turns[i][3];
                if (i == 1 || i == 2) m = ((m + 1) >> 1) & 7;
                if (m < (unsigned)turns[i + 1][0] - turns[i][0])
                    return VD_VINE_FACES + turns[i][0] + m;
                break;
            }
            return d;
        }
    }
    return 0;
}

void vw_detail_store(struct vw *w, int32_t x, int32_t y, int32_t z, unsigned code)
{
    if (in_detail(w, x, y, z)) detail_set(w, x, y, z, code < VD_DETAIL_END && code != VD_EXTRA ? code : 0);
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
        for (unsigned i = 0; i < sizeof w->detail_high; ++i) w->detail_high[i] = 0;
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
    int pane = d >= VD_PANE && d <= VD_BARS;
    unsigned links = 0;
    for (unsigned side = 0; side < 4; ++side) {
        unsigned n = detail_along(w, x, y, z, side);
        if (n == d || vr_material_fence_solid(n) || (vw_is_wall(d) && vw_is_wall(n)) ||
            (pane ? (n >= VD_PANE && n <= VD_BARS) || n == vr_material_code(20) || n == vr_material_code(95) : vw_is_gate(n)))
            links |= 1u << side;
    }
    return links;
}

/* Directional components connect wire on their input/output axis only. */
__attribute__((noinline)) static int wire_neighbor(unsigned d, unsigned side)
{
    unsigned n = d - VD_EXTRA_STATE;
    if (n < 16) return (side >> 1) == (1u ^ (n & 1));
    if (d == VD_ID_93 || d == VD_ID_94 || d == VD_ID_149 || d == VD_ID_150) return side >= 2;
    return d >= VD_TORCH_RED && d < VD_LEGACY_END;
}

unsigned vw_special_state(const struct vw *w, int32_t x, int32_t y, int32_t z, unsigned d)
{
    if (d < VD_FENCE_WOOD) return d | vw_stair_shape_at(w, x, y, z, d) << 9;
    if (d < VD_GATE) return d | vw_fence_links(w, x, y, z, d) << 9;
    if (vw_is_wall(d)) return d | vw_fence_links(w, x, y, z, d) << 9;
    if (d >= VD_VINE_FACES && d < VD_POST_SIGN) {
        unsigned up = vw_detail_at(w, x, y + 1, z);
        /* Java 1.8 tests the block above for a solid material and full
         * cube, not whether fences connect to it. This includes leaves
         * and luminous cubes, but excludes either full glass tile. */
        unsigned roof = (up && up < VR_LIQUID_WATER && up != vr_material_code(20) &&
                         up != vr_material_code(95)) ||
                        up == VD_ID_52 || up == VD_ID_88 || up == VD_ID_120 || up == VD_ID_166;
        return d | roof << 9;
    }
    if (d >= VD_EXTRA) return d;
    if (d >= VD_WIRE) {
        unsigned links = 0;
        for (unsigned side = 0; side < 4; ++side)
            if (wire_neighbor(detail_along(w, x, y, z, side), side)) links |= 1u << side;
        return d | links << 9;
    }
    if (d >= VD_TORCH) return d;
    if (d >= VD_DOUBLE_CHEST) {
        unsigned side = (d - VD_DOUBLE_CHEST) & 2;
        unsigned join = detail_along(w, x, y, z, side) == d ? 1 :
                        detail_along(w, x, y, z, side + 1) == d ? 2 : 0;
        return d | join << 9;
    }
    if (d < VD_DOOR || d >= VD_TRAP) return d;
    unsigned m = d - VD_DOOR, lower = m, upper = m;
    if (m >= 8) lower = vw_detail_at(w, x, y - 1, z) - VD_DOOR;
    else upper = vw_detail_at(w, x, y + 1, z) - VD_DOOR;
    if (lower >= 8) lower = 0;
    /* Upper half is hinge/power only. If missing, hold the door closed
     * rather than incorrectly opening a whole-width passage. */
    unsigned side = lower & 3;
    if ((lower & 4) && upper >= 8 && upper < 10) side = (side + (upper & 1 ? 3 : 1)) & 3;
    return d | side << 9;
}

static const uint8_t wall_side[] = {3, 1, 2, 0}; /* facing 2–5: N, S, W, E */

__attribute__((noinline)) static void thin_wall(struct vw_box *b, unsigned side, unsigned width)
{
    unsigned a = (side & 1) * 2;
    if (side & 2) { b->lo[a] = 16 - width; b->hi[a] = 16; }
    else { b->lo[a] = 0; b->hi[a] = width; }
}

/* Generated defaults use the same axis-byte encoding as VXM1:
 * low nibble is the lower endpoint, high nibble is upper minus one. */
#include "vox_models.inc"

int vw_models_validate(const uint8_t *p)
{
    for (unsigned i = 0; i < VW_MODEL_BYTES; ++i)
        if ((p[i] & 15u) > (p[i] >> 4)) return 0;
    return 1;
}

/* Each fallback cuboid fits in three axis bytes. Flags keep decorative
 * geometry out of movement prediction. The VXT supplies surface detail. */
#define EXTRA_MODELS(X) \
    X(CUBE,       0xf0, 0xf0, 0xf0, 1) \
    X(PLANT,      0xc3, 0xd0, 0x97, 0) \
    X(CROSS,      0xf0, 0xf0, 0x97, 0) \
    X(MUSHROOM,   0xb4, 0x50, 0xb4, 0) \
    X(PISTON,     0xf0, 0x30, 0xf0, 1) \
    X(FARM,       0xf0, 0xe0, 0xf0, 1) \
    X(SIGN,       0xe1, 0xf8, 0x97, 0) \
    X(WALL_SIGN,  0xf0, 0xc4, 0xfe, 0) \
    X(SOUL,       0xf0, 0xd0, 0xf0, 1) \
    X(PORTAL,     0xf0, 0xf0, 0x96, 0) \
    X(DIODE,      0xf0, 0x10, 0xf0, 1) \
    X(VINE,       0xf0, 0xf0, 0x00, 0) \
    X(TABLE,      0xf0, 0xb0, 0xf0, 1) \
    X(BREW,       0xd2, 0x10, 0xd2, 1) \
    X(CAULDRON,   0xf0, 0x40, 0xf0, 1) \
    X(FLAT,       0xf0, 0xb8, 0xf0, 0) \
    X(EGG,        0xc3, 0xf0, 0xc3, 1) \
    X(POD,        0xb4, 0x70, 0xb4, 0) \
    X(HOOK,       0xb4, 0xb5, 0x40, 0) \
    X(WIRE,       0xf0, 0x00, 0x87, 0) \
    X(WALL,       0xb4, 0xf0, 0xb4, 1) \
    X(POT,        0xa5, 0x50, 0xa5, 1) \
    X(ANVIL,      0xc3, 0xfb, 0xf0, 1) \
    X(HOPPER,     0xf0, 0xfa, 0xf0, 1) \
    X(BARRIER,    0xf0, 0xf0, 0xf0, 1) \
    X(BANNER,     0xd2, 0xf0, 0x87, 0) \
    X(WALL_BANNER,0xd2, 0xf0, 0xfe, 0)

enum {
#define MODEL_ENUM(name, x, y, z, collides) XM_##name,
    EXTRA_MODELS(MODEL_ENUM)
#undef MODEL_ENUM
};

__attribute__((noinline))
static void decode_box(const uint8_t *p, struct vw_box *b)
{
    for (unsigned a = 0; a < 3; ++a) {
        b->lo[a] = p[a] & 15;
        b->hi[a] = 1 + (p[a] >> 4);
    }
}

static void swap_axis(struct vw_box *b)
{
    unsigned lo = b->lo[0], hi = b->hi[0];
    b->lo[0] = b->lo[2]; b->hi[0] = b->hi[2];
    b->lo[2] = (uint8_t)lo; b->hi[2] = (uint8_t)hi;
}

/* Rotate a cuboid authored along Y toward legacy six-way facing:
 * 0 down, 1 up, 2 north, 3 south, 4 west, 5 east. */
static void face_box(struct vw_box *b, unsigned face)
{
    static const uint8_t axis[] = {1, 2, 0};
    unsigned a = axis[face >> 1], lo = b->lo[1], hi = b->hi[1];
    b->lo[1] = b->lo[a]; b->hi[1] = b->hi[a];
    b->lo[a] = face & 1 ? 16 - hi : lo;
    b->hi[a] = face & 1 ? 16 - lo : hi;
}

__attribute__((noinline))
static int extra_box(unsigned d, unsigned links, unsigned i, int collision, struct vw_box *b)
{
    static const uint8_t model[] = {
#define EXTRA_MODEL(id, m) XM_##m,
        VOX_EXTRA(EXTRA_MODEL)
#undef EXTRA_MODEL
    };
    static const uint8_t box[][3] = {
#define MODEL_BOX(name, x, y, z, collides) { x, y, z },
        EXTRA_MODELS(MODEL_BOX)
#undef MODEL_BOX
    };
#define COLLISION_BIT(name, x, y, z, collides) | (uint32_t)collides << XM_##name
    const uint32_t solid = 0 EXTRA_MODELS(COLLISION_BIT);
#undef COLLISION_BIT
    unsigned index = vx_base(d) - (VD_EXTRA + 1);
    if (index >= sizeof model) return 0;
    unsigned m = model[index];
    if (collision && !(solid >> m & 1) && m != XM_POD) return 0;
    decode_box(box[m], b);
    if (collision) {
        if (m == XM_FARM) b->hi[1] = 16; /* Java 1.8 collision, unlike its model */
        if (m == XM_BREW) {
            /* The 2/16 platform collides across the whole cell. The
             * centered 14/16 column is the second box. */
            b->lo[0] = b->lo[2] = 0; b->hi[0] = b->hi[2] = 16;
        }
    }
    if (m == XM_CAULDRON && i) {
        if (i > 4) return 0;
        b->hi[1] = 16;
        thin_wall(b, i - 1, 2);
        return 1;
    }
    if (m == XM_WALL) {
        if (i > 2) return 0;
        if (collision) b->hi[1] = 24;
        if (!i) {
            if (!collision && (links == 3 || links == 12)) b->hi[1] = 13;
            return 1;
        }
        unsigned a = (i - 1) * 2, ends = links >> a & 3;
        if (!ends) { b->hi[0] = 0; return 1; }
        if (!collision) b->hi[1] = 13;
        b->lo[a] = ends & 2 ? 0 : 4;
        b->hi[a] = ends & 1 ? 16 : 12;
        return 1;
    }
    if (d >= VD_VINE_FACES && d < VD_POST_SIGN) {
        if (i > 4) return 0;
        unsigned mask = (d - VD_VINE_FACES) | links << 4;
        if (!(mask >> i & 1)) { b->hi[0] = 0; return 1; }
        static const uint8_t vine_side[] = {3, 0, 1, 2}; /* +Z, -X, -Z, +X */
        b->hi[2] = 16;
        if (i == 4) b->lo[1] = 15;
        else thin_wall(b, vine_side[i], 1);
        return 1;
    }
    if (d >= VD_POST_SIGN && d < VD_PISTON_HEAD) {
        unsigned dir = (d - VD_POST_SIGN) & 3; /* back has the same blank board */
        if (!(dir & 1)) {
            if (!i) { if (dir) swap_axis(b); return 1; }
        } else if (i < 3) {
            /* Stair-step the 45° face with three touching strips. */
            unsigned p = 3 + 3 * i, q = dir == 1 ? p : 12 - p;
            b->lo[0] = p; b->hi[0] = p + 4; b->lo[2] = q; b->hi[2] = q + 4;
            return 1;
        }
        if (m == XM_BANNER || i != (dir & 1 ? 3u : 1u)) return 0;
        b->lo[0] = b->lo[2] = 7; b->hi[0] = b->hi[2] = 9;
        b->lo[1] = 0; b->hi[1] = 8;
        return 1;
    }
    if (d >= VD_PISTON_HEAD && d < VD_COCOA_FACE) {
        if (i > 1 || (i && m != XM_PISTON)) return 0;
        if (m != XM_PISTON) {
            if (collision) return 1; /* Java 1.8 keeps the base collision cube */
            b->lo[1] = 4;
        }
        else if (i) {
            b->lo[0] = b->lo[2] = 6; b->hi[0] = b->hi[2] = 10;
            b->lo[1] = 4; b->hi[1] = 16;
        }
        unsigned first = m == XM_PISTON ? VD_PISTON_HEAD : d < VD_STICKY_OUT ? VD_PISTON_OUT : VD_STICKY_OUT;
        face_box(b, d - first);
        return 1;
    }
    if (d >= VD_COCOA_FACE) {
        if (d < VD_HOPPER_FACE) {
            if (i) return 0;
            unsigned facing = d - VD_COCOA_FACE;
            /* Cocoa sticks to its facing side; hooks face away from the wall. */
            static const uint8_t sides[] = {3, 0, 1, 2, 1, 2, 3, 0, 3, 1, 2, 0};
            unsigned side = sides[facing];
            b->lo[0] = b->lo[2] = 4; b->hi[0] = b->hi[2] = 12;
            unsigned width = 6;
            if (d >= VD_SKULL_FACE) {
                width = 8; b->lo[1] = 4; b->hi[1] = 12;
            } else if (d < VD_HOOK_FACE) { b->lo[1] = 6; b->hi[1] = 13; }
            thin_wall(b, side, width);
            return 1;
        }
        if (i == 2) {
            /* Side spout under the hopper bowl. */
            b->lo[0] = b->lo[2] = 6; b->hi[0] = b->hi[2] = 10;
            b->lo[1] = 4; b->hi[1] = 8;
            thin_wall(b, wall_side[(d - VD_HOPPER_FACE) ^ 1], 7);
            return 1;
        }
    }
    unsigned n = d - VD_EXTRA_STATE;
    if (i) {
        static const uint8_t tail[][3] = {
            {0x87, 0x42, 0x43}, {0x87, 0x42, 0xcb}, /* diode pins */
            {0xb4, 0xa0, 0xb4},                     /* anvil/hopper base */
            {0x87, 0xd0, 0x87},                     /* brewing stand post */
        };
        if (i == 1 && (m == XM_PLANT || m == XM_CROSS)) { swap_axis(b); return 1; }
        if (m == XM_DIODE) {
            if (collision || i > 3) return 0;
            int comparator = index == VD_ID_149 - VD_EXTRA - 1 || index == VD_ID_150 - VD_EXTRA - 1;
            if (i == 3 && !comparator) return 0;
            decode_box(tail[i == 1 ? 0 : 1], b);
            if (comparator && i > 1) { b->lo[0] = i == 2 ? 4 : 10; b->hi[0] = b->lo[0] + 2; }
            if (n < 16) {
                if (n & 1) swap_axis(b);
                if ((n + 1) & 2) {
                    unsigned j = n & 1 ? 0 : 2, lo = b->lo[j];
                    b->lo[j] = 16 - b->hi[j]; b->hi[j] = 16 - lo;
                }
            }
            return 1;
        }
        if (i != 1) return 0;
        unsigned t = m == XM_BREW ? 3 : m == XM_ANVIL || m == XM_HOPPER ? 2 : 0;
        if (!t) return 0;
        decode_box(tail[t], b);
        if (d >= VD_HOPPER_FACE) b->lo[1] = 4; /* no bottom nozzle when facing sideways */
        return 1;
    }
    if (d == VD_PORTAL_TURN || d == VD_ANVIL_TURN) swap_axis(b);
    else if (d >= VD_SIGN_TURN && d < VD_ANVIL_TURN) {
        unsigned dir = d - (d >= VD_BANNER_TURN ? VD_BANNER_TURN : VD_SIGN_TURN);
        if (dir) swap_axis(b);
        thin_wall(b, wall_side[dir + 1], 2);
    }
    return 1;
}

int vw_special_box(unsigned state, unsigned i, int collision, struct vw_box *b)
{
    unsigned d = state & 511, aux = state >> 9;
    if (d >= VD_EXTRA) return extra_box(d, aux, i, collision, b);
    if (d >= VD_CARPET && d < VD_CAKE) {
        if (i || (collision && (d == VD_RAIL || d == VD_PLATE || d == VD_CROP))) return 0;
        decode_box(vw_models + 3 * (d - VD_CARPET), b);
        if (collision && d == VD_CACTUS && --b->hi[1] <= b->lo[1]) return 0;
        return 1;
    }
    if (d >= VD_TORCH && d < VD_WIRE) {
        if (i || collision) return 0;
        unsigned n = d >= VD_SWITCH ? 14 + d - VD_SWITCH :
                     9 + d - (d >= VD_TORCH_OFF ? VD_TORCH_OFF :
                              d >= VD_TORCH_RED ? VD_TORCH_RED : VD_TORCH);
        decode_box(vw_models + 3 * n, b);
        return 1;
    }
    *b = (struct vw_box){ { 0, 0, 0 }, { 16, 16, 16 } };
    if (d < VD_FENCE_WOOD) {
        /* A solid half plus up to two row spans in the opposite half.
         * Stairs' neighbour-selected inside/outside corners share this
         * box representation with feet collision and ray tracing. */
        unsigned upper = (aux & 240u) == 240u;
        b->lo[1] = i ? (upper ? 0 : 8) : (upper ? 8 : 0);
        b->hi[1] = b->lo[1] + 8;
        if (!i) return 1;
        unsigned m = upper ? aux & 15u : aux >> 4;
        if (!m || i > 2) return 0;
        if ((m & 3) != (m >> 2)) {
            b->lo[2] = i == 1 ? 0 : 8;
            b->hi[2] = b->lo[2] + 8;
            if (i == 2) m >>= 2;
        } else if (i == 2) return 0;
        b->lo[0] = m & 1 ? 0 : 8;
        b->hi[0] = m & 2 ? 16 : m & 1 ? 8 : 0;
        return 1;
    }
    unsigned wire = d >= VD_WIRE;
    if (d < VD_GATE || wire) {
        unsigned pane = d >= VD_PANE;
        if (wire && collision) return 0;
        if (!collision && !pane && i == 0) {
            b->lo[0] = b->lo[2] = 6; b->hi[0] = b->hi[2] = 10; /* fence post */
            return 1;
        }
        if (pane && !aux && !wire) aux = 15; /* disconnected vanilla pane: a cross */
        if (!collision && !pane) --i;
        unsigned axis = pane || collision ? i : i >> 1;
        if (axis >= 2) return 0;
        unsigned m = (aux >> (2 * axis)) & 3, a = 2 * axis;
        unsigned w = pane ? 7 : 6;
        b->lo[a] = m & 2 ? 0 : w;
        b->hi[a] = m & 1 ? 16 : 16 - w;
        unsigned rail = !collision && !pane;
        if (!m && (pane || rail) && !wire) { b->hi[0] = 0; return 1; }
        b->lo[2 - a] = w + rail; b->hi[2 - a] = 16 - w - rail;
        if (wire) b->hi[1] = 1;
        if (collision && !pane) b->hi[1] = 24;
        if (rail) { b->lo[1] = 6 + (i & 1) * 6; b->hi[1] = b->lo[1] + 3; }
        return 1;
    }
    if (vw_is_gate(d)) {
        unsigned a = 2 * ((d - VD_GATE) & 1), open = (d - VD_GATE) & 2;
        b->lo[2 - a] = 6; b->hi[2 - a] = 10;
        if (collision) {
            if (open || i) return 0;
            b->hi[1] = 24;
        } else if (i < 2) {
            b->lo[a] = i ? 13 : 0; b->hi[a] = i ? 16 : 3;
        } else {
            if (open || i >= 4) return 0;
            b->lo[1] = i == 2 ? 6 : 12; b->hi[1] = b->lo[1] + 3;
        }
        return 1;
    }
    if (d >= VD_SLOPE_RAIL && d < VD_DOUBLE_CHEST) return 0; /* continuous visual slope, no collision */
    if (i) return 0;
    if (d >= VD_DOUBLE_CHEST) {
        unsigned a = (d - VD_DOUBLE_CHEST) & 2;
        b->lo[0] = b->lo[2] = 1;
        b->hi[0] = b->hi[2] = 15; b->hi[1] = 14;
        if (aux == 1) b->hi[a] = 16;
        if (aux == 2) b->lo[a] = 0;
    } else if (d < VD_TRAP) thin_wall(b, aux, 3);
    else if (d < VD_SNOW) {
        unsigned m = d - VD_TRAP;
        if (m >= 2) thin_wall(b, wall_side[m - 2], 3);
        else if (m) b->lo[1] = 13;
        else b->hi[1] = 3;
    } else if (d < VD_CARPET) {
        b->hi[1] = 2 * (d - VD_SNOW + !collision);
        if (!b->hi[1]) return 0;
    } else if (d < VD_LADDER) {
        unsigned bites = d - VD_CAKE;
        b->lo[0] = 1 + 2 * bites; b->hi[0] = 15;
        b->lo[2] = 1; b->hi[2] = 15; b->hi[1] = 8;
    } else {
        if (collision) return 0;            /* visual ladder; no climbing simulation */
        thin_wall(b, wall_side[d - VD_LADDER], 2);
    }
    return 1;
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

/* Intersect a model box (in sixteenths), bounded by the current
 * DDA cell. Keep first actual surface; the outgoing cell face is exclusive. */
__attribute__((noinline))
static int cast_box(const int32_t eye[3], const struct vw_ray *r, struct vw_hit *h,
                    const uint8_t lo[3], const uint8_t hi[3], uint32_t end)
{
    /* An eye inside the box already hit it, even when a nearby exit
     * rounds down to t=0 in fixed-point. */
    if (!h->t) {
        unsigned a;
        for (a = 0; a < 3; ++a) {
            int32_t v = eye[a] - h->b[a] * 4096;
            if (v < lo[a] * 256 || v >= hi[a] * 256) break;
        }
        if (a == 3) return 1;
    }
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

/* These binary stencils don't depend on which grayscale tile is cached.
 * Ladder rails are columns 1 and 6, with two full rungs. Vines have a
 * leaf cluster and trailing stems. Low bit is the first texture column. */
#define VD_RAY_CUTOUT 512u
#define VD_RAY_SELECT 1024u /* only targeting skips a piston head's shaft */
#define VD_SELECT_FLAG (VD_RAY_SELECT >> 6)
_Static_assert((VW_RENDER_CUTOUT << 6) == VD_RAY_CUTOUT, "render flag layout");
static const uint8_t ladder_cut[8] = { 0x42, 0xff, 0x42, 0x42, 0x42, 0xff, 0x42, 0x42 };
static const uint8_t vine_cut[8] = { 0x7c, 0xfe, 0xbf, 0x7d, 0x35, 0x6d, 0x29, 0x18 };

/* Sample the same plane from either side. Using the first face of the
 * thin aim box makes a shallow ray see different texels on reversal. */
static int cast_cutout(const uint8_t *mask, const struct vw_box *box, const int32_t eye[3],
                       const struct vw_ray *r, struct vw_hit *h, uint32_t end)
{
    unsigned a = box->lo[1] ? 1 : box->hi[0] - box->lo[0] == 16 ? 2 : 0;
    int32_t d = r->d[a];
    if (!d) return 0;
    int32_t delta = h->b[a] * 4096 + (box->lo[a] + box->hi[a]) * 128 - eye[a];
    int32_t t = plane_t(delta, d, r->inv[a]);
    if (t < h->t || t > r->tmax || (uint32_t)t >= end) return 0;
    unsigned x = a == 0 ? 2 : 0, y = a == 1 ? 2 : 1;
    int32_t u = eye[x] - h->b[x] * 4096 + (t * r->d[x] >> 12);
    int32_t v = eye[y] - h->b[y] * 4096 + (t * r->d[y] >> 12);
    if ((uint32_t)(u | v) >= 4096 || !(mask[(v >> 9) ^ (y == 1 ? 7 : 0)] >> (u >> 9) & 1))
        return 0;
    h->t = t;
    h->axis = (uint8_t)a;
    h->step = d > 0 ? 1 : -1;
    return 1;
}

__attribute__((noinline))
static int cast_special(const struct vw *w, const int32_t eye[3], const struct vw_ray *r, struct vw_hit *h,
                        unsigned d, uint32_t end)
{
    const uint8_t *mask = 0;
    unsigned flags = d;
    d &= VD_RAY_CUTOUT - 1;
    if (flags & VD_RAY_CUTOUT) {
        mask = vw_is_ladder(d) ? ladder_cut : d - VD_VINE_FACES < VD_POST_SIGN - VD_VINE_FACES ? vine_cut : 0;
    }
    unsigned state = vw_special_state(w, h->b[0], h->b[1], h->b[2], d);
    struct vw_hit trial = *h, best;
    struct vw_box box;
    int found = 0;
    unsigned box_limit = (flags & VD_RAY_SELECT) && d - VD_PISTON_HEAD < VD_PISTON_OUT - VD_PISTON_HEAD
                             ? 1u : UINT32_MAX;
    for (unsigned i = 0; i < box_limit && vw_special_box(state, i, 0, &box); ++i) {
        if (box.hi[0] <= box.lo[0]) continue;
        trial = *h;
        if (mask ? cast_cutout(mask, &box, eye, r, &trial, end) : cast_box(eye, r, &trial, box.lo, box.hi, end)) {
            if (trial.t == h->t) { *h = trial; return 1; }
            best = trial;
            end = (uint32_t)trial.t;
            found = 1;
        }
    }
    if (found) *h = best;
    return found;
}

/* Subtract the incline from y, then intersect the 1/16-thick
 * rail in that transformed axis. The outer DDA clips it to this cell. */
static int cast_slope(const int32_t eye[3], const struct vw_ray *r, struct vw_hit *h,
                      unsigned slope, uint32_t end)
{
    unsigned a = slope & 2;
    int32_t u = eye[a] - h->b[a] * 4096, du = r->d[a];
    if (slope == 1 || slope == 2) { u = 4096 - u; du = -du; }
    int32_t y = eye[1] - h->b[1] * 4096 - u, d = r->d[1] - du;
    if (!d) return (uint32_t)y < 256;
    int32_t inv = vw_inv(d), lo = -y, hi = 256 - y;
    int32_t enter = plane_t(d > 0 ? lo : hi, d, inv), leave = plane_t(d > 0 ? hi : lo, d, inv);
    if (enter > h->t) {
        h->t = enter;
        h->axis = 1;
        h->step = d > 0 ? 1 : -1;
    }
    return h->t <= r->tmax && (uint32_t)h->t < end && h->t < leave;
}

static int cast_detail(const struct vw *w, const int32_t eye[3], const struct vw_ray *r, struct vw_hit *h,
                       unsigned d, uint32_t end)
{
    unsigned code = d & (VD_RAY_CUTOUT - 1);
    if (code >= VD_SLOPE_RAIL && code < VD_DOUBLE_CHEST)
        return cast_slope(eye, r, h, code - VD_SLOPE_RAIL, end);
    return cast_special(w, eye, r, h, d, end);
}

#endif

#ifdef VOX_DETAIL
static unsigned glass_code(unsigned d)
{
    if (d == VD_ID_166) return 4;
    if (d == VD_PANE || d == vr_material_code(20)) return 1;
    return d == VD_TINT_PANE || d == vr_material_code(95) ? 2 : 0;
}
#endif

/* Keep each axis's next crossing in a register in the hot loop. Ties
 * still prefer Z, then Y, then X, including at block corners. */
#ifdef VOX_DETAIL
int vw_cast_render(const struct vw *w, const int32_t eye[3], const struct vw_ray *r, struct vw_hit *h, unsigned glass_mask)
#else
int vw_cast(const struct vw *w, const int32_t eye[3], const struct vw_ray *r, struct vw_hit *h)
#endif
{
    uint32_t tx = first(eye, r, 0), ty = first(eye, r, 1), tz = first(eye, r, 2);
    int32_t x = eye[0] >> 12, y = (eye[1] >> 12) - w->yb, z = eye[2] >> 12;
    int sx = r->d[0] > 0 ? 1 : -1, sy = r->d[1] > 0 ? 1 : -1, sz = r->d[2] > 0 ? 1 : -1;
#ifdef VOX_DETAIL
    unsigned flags = (glass_mask & (VD_SELECT_FLAG | VW_RENDER_CUTOUT)) << 6;
    if ((uint32_t)y < VW_H && (uint32_t)(x - w->ox) < VW_W && (uint32_t)(z - w->oz) < VW_W) {
        unsigned detail = vw_detail_at(w, x, y + w->yb, z);
        unsigned cls = vw_get(w, x, y + w->yb, z);
        if (vw_is_shape(detail) && !(glass_mask & glass_code(detail))) {
            uint32_t end = tx < ty ? tx : ty;
            if (tz < end) end = tz;
            *h = (struct vw_hit){ { x, y + w->yb, z }, 0, 1, (uint8_t)(cls ? cls : VW_LIGHT), (int8_t)sy };
            if (cast_detail(w, eye, r, h, detail | flags, end)) return 1;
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
#ifdef VOX_DETAIL
        unsigned shape = t < (7u << 12) && y >= 0 ? vw_detail_at(w, x, y + w->yb, z) : 0;
        if (!cls && !vw_is_shape(shape)) continue;
        if (glass_mask & glass_code(shape)) continue;
        if (!cls) cls = VW_LIGHT;
#else
        if (!cls) continue;
#endif
        h->b[0] = x;
        h->b[1] = y + w->yb;
        h->b[2] = z;
        h->t = t;
        h->axis = (uint8_t)a;
        h->step = (int8_t)step;
        h->cls = (uint8_t)cls;
#ifdef VOX_DETAIL
        if (vw_is_shape(shape)) {
            uint32_t end = tx < ty ? tx : ty;
            if (tz < end) end = tz;
            if (!cast_detail(w, eye, r, h, shape | flags, end)) continue;
        }
#endif
        return 1;
    }
}

#ifdef VOX_DETAIL
int vw_cast(const struct vw *w, const int32_t eye[3], const struct vw_ray *r, struct vw_hit *h)
{
    return vw_cast_render(w, eye, r, h, VD_SELECT_FLAG);
}
#endif
