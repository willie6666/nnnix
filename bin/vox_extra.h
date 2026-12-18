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
    VD_EXTRA_STATE,                        /* four facing slots per diode ID */
    VD_PORTAL_TURN = VD_EXTRA_STATE + 16,
    VD_SIGN_TURN, VD_BANNER_TURN = VD_SIGN_TURN + 3, /* meta 3..5 */
    VD_ANVIL_TURN = VD_BANNER_TURN + 3,
    VD_WET_FARMLAND, VD_MOSSY_WALL,
    VD_VINE_FACES,                       /* vanilla S/W/N/E attachment mask */
    VD_POST_SIGN = VD_VINE_FACES + 16,
    VD_POST_BANNER = VD_POST_SIGN + 8,
    VD_PISTON_HEAD = VD_POST_BANNER + 8,
    VD_PISTON_OUT = VD_PISTON_HEAD + 6,
    VD_STICKY_OUT = VD_PISTON_OUT + 6,
    VD_COCOA_FACE = VD_STICKY_OUT + 6,
    VD_HOOK_FACE = VD_COCOA_FACE + 4,
    VD_SKULL_FACE = VD_HOOK_FACE + 4,
    VD_HOPPER_FACE = VD_SKULL_FACE + 4,
    VD_EXTRA_END = VD_HOPPER_FACE + 4
};

/* State codes normalize to their base family for the atlas. */
extern const uint8_t vx_ids[VD_EXTRA_STATE - VD_EXTRA - 1];
unsigned vx_base(unsigned d);

#endif
