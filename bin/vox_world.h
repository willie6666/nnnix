/* SPDX-License-Identifier: GPL-3.0-or-later */
/* vox's world: the blocks around the player, 32x32 wide and 15 high, 2 bits
 * each (air, dark solid, light solid, liquid), filled from the chunk stream
 * (vox_proto.h). The window keeps the player 12 to 20 blocks from its sides
 * and moves in steps of 8; the strips it moves onto are filled with the
 * column profile last seen (the server does not send a column twice), which
 * is exact on a superflat world. Coordinates are world blocks; positions in
 * 1/4096 block (Q12). Addressing is modulo 32, so moving costs no copying. */
#ifndef NNNIX_VOX_WORLD_H
#define NNNIX_VOX_WORLD_H
#include <stdint.h>

#define VW_W 32                          /* x and z */
#define VW_H 15                          /* y: 5 below the feet, 10 from them up */
enum { VW_AIR, VW_DARK, VW_LIGHT, VW_LIQUID };

struct vw {
    int32_t ox, oz, yb;                  /* the window's lowest x, z (multiples of 8) and y */
    uint8_t tmpl[VW_H];                  /* the profile strips are filled with */
    uint8_t cell[VW_W * VW_W * VW_H / 4];
};

/* A ray: direction (Q12, any length), inverse lengths (vw_inv of each), and
 * how far to go (t in units of the direction, Q12). */
struct vw_ray { int32_t d[3], inv[3], tmax; };
/* What it hit: the block, the t of the face, the axis crossed (0 x, 1 y,
 * 2 z), the step taken on it (+1 or -1), and the block's class. */
struct vw_hit { int32_t b[3], t; uint8_t axis, cls; int8_t step; };

unsigned vw_class(unsigned word);       /* a chunk block word (id << 4 | meta) */
void vw_reset(struct vw *w, int32_t x, int32_t y, int32_t z);   /* around the feet's block */
void vw_follow(struct vw *w, int32_t x, int32_t z);
unsigned vw_get(const struct vw *w, int32_t x, int32_t y, int32_t z);   /* below: dark, outside: air */
void vw_set(struct vw *w, int32_t x, int32_t y, int32_t z, unsigned cls);
/* The chunk stream (vox_proto.h's events and blocks). */
void vw_column(struct vw *w, int32_t cx, int32_t cz, int ground);
void vw_blocks(struct vw *w, int32_t cx, int32_t cz, unsigned sy, unsigned index, const uint8_t *le, unsigned count);

int32_t vw_inv(int32_t d);
int vw_cast(const struct vw *w, const int32_t eye[3], const struct vw_ray *r, struct vw_hit *h);

#endif
