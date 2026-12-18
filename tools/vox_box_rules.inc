/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Authoring rules for tools/mkvoxboxes.py. Never linked into the optimized image. */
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

