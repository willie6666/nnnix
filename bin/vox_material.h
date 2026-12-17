/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef NNNIX_VOX_MATERIAL_H
#define NNNIX_VOX_MATERIAL_H

#include <stdint.h>

/* Full opaque cube materials by Minecraft 1.8 ID. Keep the first four fixed
 * and common: their atlas tiles are warmed at startup. Codes 64 and above
 * are reserved for non-cubic geometry and other world-window information. */
#define VOX_MATERIALS(X) \
    X( 1,   1) X( 2,   3) X( 3,   5) X( 4,  17) X( 5,   2) X( 6,   4) \
    X( 7,   7) X( 8,  12) X( 9,  13) X(10,  14) X(11,  15) X(12,  16) \
    X(13,  19) X(14,  21) X(15,  22) X(16,  24) X(17,  35) X(18,  41) \
    X(19,  42) X(20,  45) X(21,  47) X(22,  48) X(23,  49) X(24,  56) \
    X(25,  57) X(26,  73) X(27, 172) X(28,  80) X(29,  82) X(30,  86) \
    X(31,  87) X(32,  46) X(33,  89) X(34,  98) X(35, 103) X(36, 110) \
    X(37, 112) X(38, 121) X(39, 129) X(40, 133) X(41, 152) X(42, 155) \
    X(43, 159) X(44, 162) X(45, 168) X(46, 169) X(47, 173) X(48, 179)

#define VR_MATERIAL_COUNT 48u
#define VR_ATLAS_WARM 4u
#define VR_ATLAS_COOL 4u
#define VR_ATLAS_BYTES 16u

static inline unsigned vr_material_code(unsigned id)
{
    static const uint8_t codes[256] = {
#define MAP_CODE(code, id) [id] = code,
        VOX_MATERIALS(MAP_CODE)
#undef MAP_CODE
    };
    return id < sizeof codes ? codes[id] : 0;
}

static inline unsigned vr_material_id(unsigned code)
{
    static const uint8_t ids[VR_MATERIAL_COUNT + 1] = {
#define MAP_ID(code, id) [code] = id,
        VOX_MATERIALS(MAP_ID)
#undef MAP_ID
    };
    return code <= VR_MATERIAL_COUNT ? ids[code] : 0;
}
#endif
