/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef NNNIX_VOX_MATERIAL_H
#define NNNIX_VOX_MATERIAL_H

#include <stdint.h>

/* Visual full cubes by protocol-47 numeric ID. The first four are warm
 * atlas tiles. Non-full geometries use codes 160 and up, not this catalogue.
 * Cutout/translucent cubes use opaque monochrome textures on this LCD. */
#define VOX_MATERIAL_BASE(X) \
    X(  1,   1) X(  2,   3) X(  3,   5) X(  4,  17) X(  5,   2) X(  6,   4) \
    X(  7,   7) X(  8,  12) X(  9,  13) X( 10,  14) X( 11,  15) X( 12,  16) \
    X( 13,  19) X( 14,  21) X( 15,  22) X( 16,  24) X( 17,  35) X( 18,  41) \
    X( 19,  42) X( 20,  45) X( 21,  47) X( 22,  48) X( 23,  49) X( 24,  56) \
    X( 25,  57) X( 26,  73) X( 27, 172) X( 28,  80) X( 29,  82) X( 30,  86) \
    X( 31,  87) X( 32,  46) X( 33,  89) X( 34,  98) X( 35, 103) X( 36, 110) \
    X( 37, 112) X( 38, 121) X( 39, 129) X( 40, 133) X( 41, 152) X( 42, 155) \
    X( 43, 159) X( 44, 162) X( 45, 168) X( 46, 169) X( 47, 173) X( 48, 179) \
    X( 49,  18) X( 50,  20) X( 51,  23) X( 52,  25) X( 53,  43) X( 54,  58) \
    X( 55,  61) X( 56,  62) X( 57,  74) X( 58,  79) X( 59,  84) X( 60,  91) \
    X( 61,  95) X( 62,  97) X( 63,  99) X( 64, 100) X( 65, 123) X( 66, 124) \
    X( 67, 125) X( 68, 137) X( 69, 153) X( 70, 158) X( 71, 161) X( 72, 165) \
    X( 73, 170) X( 74, 174) X( 75, 181)

/* Variant codes form contiguous ranges: (first code, block ID, max meta). */
#define VOX_MATERIAL_VARIANTS(X) \
    X( 76,   1,   6) X( 82,   3,   2) X( 84,   5,   5) X( 89,  12,   1) \
    X( 90,  17,   3) X( 93,  19,   1) X( 94,  24,   2) X( 96,  35,  15) \
    X(111,  43,   7) X(118,  98,   3) X(121, 125,   5) X(126, 155,   2) \
    X(128, 159,  15) X(143, 162,   1) X(144, 168,   2) X(146, 179,   2)
#define VR_MATERIAL_BASE 75u
#define VR_MATERIAL_COUNT 150u
#define VR_LIQUID_WATER 149u
#define VR_LIQUID_LAVA 150u
#define VR_ATLAS_WARM 4u
#define VR_ATLAS_COOL 4u
#define VR_ATLAS_BYTES 16u

_Static_assert(VR_MATERIAL_COUNT < 160, "Vox material codes overlap geometry");

static const uint8_t vr_variants[][3] = {
#define MAP_RANGE(first, id, max) { first, id, max },
    VOX_MATERIAL_VARIANTS(MAP_RANGE)
#undef MAP_RANGE
};

static inline unsigned vr_material_code(unsigned id)
{
    static const uint8_t codes[] = {
#define MAP_CODE(code, id) [id] = code,
        VOX_MATERIAL_BASE(MAP_CODE)
#undef MAP_CODE
    };
    return id < sizeof codes ? codes[id] : 0;
}

static inline unsigned vr_material_state(unsigned word)
{
    unsigned id = word >> 4, meta = word & 15;
    if (!meta) return vr_material_code(id);
    /* Log-axis species states use the same bark on any axis. Quartz
     * pillar orientations share one pattern; seamless double slabs share
     * their non-seamless tile, as VXT has no separate edge-face tile. */
    if (id == 17) meta &= 3;
    else if (id == 162) meta &= 1;
    else if (id == 155 && meta <= 4 && meta > 2) meta = 2;
    else if (id == 43) meta &= 7;
    else if (id == 181 && meta == 8) return 148; /* smooth double red sandstone */
    /* Sorted by block ID. Nonzero metadata uses at most five table
     * probes; zero metadata takes only the base lookup above. */
    unsigned lo = 0, hi = sizeof vr_variants / sizeof vr_variants[0];
    while (lo < hi) {
        unsigned at = (lo + hi) >> 1, block = vr_variants[at][1];
        if (id < block) hi = at;
        else if (id > block) lo = at + 1;
        else {
            if (meta && meta <= vr_variants[at][2]) return vr_variants[at][0] + meta - 1;
            break;
        }
    }
    return vr_material_code(id);
}

static inline unsigned vr_material_word(unsigned code)
{
    static const uint8_t ids[VR_MATERIAL_BASE + 1] = {
#define MAP_ID(code, id) [code] = id,
        VOX_MATERIAL_BASE(MAP_ID)
#undef MAP_ID
    };
    if (code <= VR_MATERIAL_BASE) return (unsigned)ids[code] << 4;
    if (code == 148) return (181u << 4) | 8;
    if (code == VR_LIQUID_WATER) return 9u << 4;
    if (code == VR_LIQUID_LAVA) return 11u << 4;
    for (unsigned i = 0; i < sizeof vr_variants / sizeof vr_variants[0]; ++i) {
        unsigned meta = code - vr_variants[i][0];
        if (meta < vr_variants[i][2]) return ((unsigned)vr_variants[i][1] << 4) | (meta + 1);
    }
    return 0;
}

static inline unsigned vr_material_id(unsigned code) { return vr_material_word(code) >> 4; }

/* Transparent full cubes can have a tile without being opaque neighbors
 * for fences/panes. All metadata variants above are of opaque blocks. */
static inline int vr_material_fence_solid(unsigned code)
{
    _Static_assert(VR_MATERIAL_BASE < 96, "expand the fence-material bitset");
#define CONNECTS(id) ((id) != 18 && (id) != 20 && (id) != 46 && (id) != 79 && (id) != 86 && \
                      (id) != 89 && (id) != 91 && (id) != 95 && (id) != 103 && (id) != 161 && \
                      (id) != 165 && (id) != 169)
#define SOLID_BIT(code, id, word) | (CONNECTS(id) && ((code) >> 5) == (word) ? 1u << ((code) & 31) : 0)
#define SOLID0(code, id) SOLID_BIT(code, id, 0)
#define SOLID1(code, id) SOLID_BIT(code, id, 1)
#define SOLID2(code, id) SOLID_BIT(code, id, 2)
    static const uint32_t solid[] = {
        0 VOX_MATERIAL_BASE(SOLID0), 0 VOX_MATERIAL_BASE(SOLID1), 0 VOX_MATERIAL_BASE(SOLID2)
    };
#undef SOLID2
#undef SOLID1
#undef SOLID0
#undef SOLID_BIT
#undef CONNECTS
    if (code > VR_MATERIAL_BASE) return code < VR_LIQUID_WATER;
    return (solid[code >> 5] >> (code & 31)) & 1u;
}

#endif
