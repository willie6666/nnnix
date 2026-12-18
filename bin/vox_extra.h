/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef NNNIX_VOX_EXTRA_H
#define NNNIX_VOX_EXTRA_H

/* id, model. Existing byte codes and atlas keys stay stable. */
#define VOX_EXTRA(X) \
    X(6, PLANT) X(29, CUBE) X(30, CROSS) X(31, PLANT) X(32, PLANT) \
    X(33, CUBE) X(34, PISTON) X(36, CUBE) X(37, PLANT) X(38, PLANT) \
    X(39, MUSHROOM) X(40, MUSHROOM) X(51, CROSS) X(52, CUBE) X(60, FARM) \
    X(63, SIGN) X(68, WALL_SIGN) X(83, PLANT) X(88, SOUL) X(90, PORTAL) \
    X(93, DIODE) X(94, DIODE) X(106, VINE) X(116, TABLE) X(117, BREW) \
    X(118, CAULDRON) X(119, FLAT) X(120, TABLE) X(122, EGG) X(127, POD) \
    X(131, HOOK) X(132, WIRE) X(138, CUBE) X(139, WALL) X(140, POT) \
    X(144, POD) X(145, ANVIL) X(149, DIODE) X(150, DIODE) X(154, HOPPER) \
    X(166, BARRIER) X(175, CROSS) X(176, BANNER) X(177, WALL_BANNER)

enum {
    VD_EXTRA = 255,
#define VX_ENUM(id, model) VD_ID_##id,
    VOX_EXTRA(VX_ENUM)
#undef VX_ENUM
    VD_EXTRA_STATE, /* 3 extra orientations for each diode; then axis of thin models */
    VD_EXTRA_END = VD_EXTRA_STATE + 16 + 10
};

/* State codes normalize to their base family for the atlas. */
extern const uint8_t vx_ids[VD_EXTRA_STATE - VD_EXTRA - 1];
unsigned vx_base(unsigned d);

#ifdef VOX_EXTRA_IMPL
unsigned vx_base(unsigned d)
{
    unsigned n = d - VD_EXTRA_STATE;
    if (n < 16) {
        n >>= 2;
        return n < 2 ? VD_ID_93 + n : VD_ID_149 + n - 2;
    }
    if (n < 26) {
        /* The family value is a relative code, not a block ID. */
        static const uint8_t offset[] = {
            VD_ID_90-VD_EXTRA, VD_ID_68-VD_EXTRA, VD_ID_68-VD_EXTRA, VD_ID_68-VD_EXTRA,
            VD_ID_177-VD_EXTRA, VD_ID_177-VD_EXTRA, VD_ID_177-VD_EXTRA, VD_ID_145-VD_EXTRA,
            VD_ID_60-VD_EXTRA, VD_ID_139-VD_EXTRA
        };
        return VD_EXTRA + offset[n - 16];
    }
    return d;
}

#endif /* VOX_EXTRA_IMPL */
#endif
