/* SPDX-License-Identifier: GPL-3.0-or-later */
/* vox's world: the blocks around the player, 32x32 wide and 12 high, 2 bits
 * each (air, dark solid, light solid, liquid), filled from the chunk stream
 * (vox_proto.h) and from the columns kept in flash (vox_store.h). The window
 * keeps the player 12 to 20 blocks from its sides, moving in steps of 8, and
 * its feet 2 to 6 blocks above its bottom. Coordinates are world blocks;
 * positions in 1/4096 block (Q12). Addressing is modulo 32 across, so a
 * step aside costs no copying: only the strip it moves onto is new.
 *
 * The columns the window overlaps (2 or 3 each way) are numbered 0-8 from
 * its corner: bit (cx - ox / 16) * 3 + (cz - oz / 16) of a column mask. */
#ifndef NNNIX_VOX_WORLD_H
#define NNNIX_VOX_WORLD_H
#include <stdint.h>

#define VW_W 32                          /* x and z */
#define VW_H 12                          /* y: 4 below the feet, 8 from them up (15 before
                                            the gray view, whose planes took 768 B) */
/* Leave room for collision, eye offsets and ray traversal in signed Q12. */
#define VW_POS_LIMIT (524000 * 4096)
static inline int vw_pos_ok(int64_t q12) { return q12 >= -VW_POS_LIMIT && q12 <= VW_POS_LIMIT; }

static inline int vw_teleport_q12(int32_t base, int32_t fix8, int32_t *out)
{
    int64_t q12 = base + (int64_t)fix8 * 16;
    if (!vw_pos_ok(q12)) return 0;
    *out = (int32_t)q12;
    return 1;
}

enum { VW_AIR, VW_DARK, VW_LIGHT, VW_LIQUID };

struct vw {
    int32_t ox, oz, yb;                  /* the window's lowest x, z (multiples of 8) and y */
#ifdef VOX_DETAIL
    int32_t dx, dy, dz;                  /* hot bounds, stay in immediate load range */
#ifdef VOX_MOB
    uint16_t coarse_nonempty;           /* bit of packed coarse layer, conservative */
    uint8_t detail_shape_rows[8];        /* Y row -> bits of Z that may hold an air-class shape */
#endif
#endif
    uint8_t cell[VW_W * VW_W * VW_H / 4] __attribute__((aligned(4)));   /* vr_begin reads words */
#ifdef VOX_DETAIL
    uint8_t detail_high[64];             /* one high bit per near cell */
    uint8_t detail[512];                 /* rolling 8³ detail codes, zero = coarse fallback */
#ifdef VOX_MOB
    uint16_t filled[8];                  /* complete 2×2 footprints per physical Y */
#endif
#endif
};

/* A ray: direction (Q12, any length), inverse lengths (vw_inv of each), and
 * how far to go (t in units of the direction, Q12). top is the exclusive height
 * above yb that may contain blocks. Use VW_H for an untrimmed ray. */
struct vw_ray { int32_t d[3], inv[3], tmax, top; };
/* What it hit: the block, the t of the face, the axis crossed (0 x, 1 y,
 * 2 z), the step taken on it (+1 or -1), and the block's class. */
struct vw_hit { int32_t b[3], t; uint8_t axis, cls; int8_t step; };

unsigned vw_class(unsigned word);       /* a chunk block word (id << 4 | meta) */
#define VW_ALL 0x1ffu                    /* every column of the window */
void vw_reset(struct vw *w, int32_t x, int32_t y, int32_t z);   /* around the feet's block, all air */
/* Must the window move for feet at x, y, z? 0 no, 1 a step aside (vw_follow),
 * 2 up or down, or far (vw_reset). */
int vw_moves(const struct vw *w, int32_t x, int32_t y, int32_t z);
/* The step aside: the strips it moves onto become air; the columns they
 * are in (a column mask, of the window as it is now) are to be loaded. */
unsigned vw_follow(struct vw *w, int32_t x, int32_t z);
/* Layer y of column cx, cz as 64 bytes (16 rows z of 16 blocks x, 2 bits
 * each, block x at bits 2 * (x % 4) of byte x / 4): the part inside the window
 * copied from it (out) or into it. */
void vw_layer(struct vw *w, int32_t cx, int32_t cz, int32_t y, uint8_t layer[64], int out);
unsigned vw_get(const struct vw *w, int32_t x, int32_t y, int32_t z);   /* below: dark, outside: air */
void vw_set(struct vw *w, int32_t x, int32_t y, int32_t z, unsigned cls);
/* The chunk stream (vox_proto.h's events and blocks). */
void vw_column(struct vw *w, int32_t cx, int32_t cz, int ground);
void vw_blocks(struct vw *w, int32_t cx, int32_t cz, unsigned sy, unsigned index, const uint8_t *le, unsigned count);

#ifdef VOX_DETAIL
enum { VD_STONE = 1, VD_DIRT, VD_PLANK, VD_LOG };
enum {
    VD_SLAB = 151, VD_UPPER, VD_STAIR,
    VD_FENCE_WOOD = VD_STAIR + 8, VD_FENCE_NETHER, VD_PANE, VD_TINT_PANE, VD_BARS,
    VD_GATE,                              /* 4: axis, open */
    VD_DOOR = VD_GATE + 4,                /* 8 lower states, 2 upper hinges */
    VD_TRAP = VD_DOOR + 10,               /* closed low/high, then four open mounts */
    VD_SNOW = VD_TRAP + 6,               /* 8 layer counts */
    VD_CARPET = VD_SNOW + 8, VD_RAIL, VD_PLATE, VD_LILY, VD_CROP,
    VD_BED, VD_SENSOR, VD_CHEST, VD_CACTUS,
    VD_CAKE, VD_LADDER = VD_CAKE + 7,
    VD_SLOPE_RAIL = VD_LADDER + 4,        /* +X, -X, -Z, +Z */
    VD_DOUBLE_CHEST = VD_SLOPE_RAIL + 4,  /* N/S/W/E, then trapped N/S/W/E */
    VD_TORCH = VD_DOUBLE_CHEST + 8,       /* five mountings per torch family */
    VD_TORCH_RED = VD_TORCH + 5, VD_TORCH_OFF = VD_TORCH_RED + 5,
    VD_SWITCH = VD_TORCH_OFF + 5,         /* six normalized lever/button faces */
    VD_SWITCH_ON = VD_SWITCH + 6,
    VD_WIRE = VD_SWITCH_ON + 6, VD_WIRE_ON, VD_LEGACY_END
};
#include "vox_extra.h"
#define VD_DETAIL_END VD_EXTRA_END
static inline int vw_is_wall(unsigned d) { return d == VD_ID_139 || d == VD_MOSSY_WALL; }
static inline int vw_is_fence(unsigned d) { return d == VD_FENCE_WOOD || d == VD_FENCE_NETHER || vw_is_wall(d); }
static inline int vw_is_ladder(unsigned d) { return d >= VD_LADDER && d < VD_SLOPE_RAIL; }
static inline int vw_is_gate(unsigned d) { return d >= VD_GATE && d < VD_DOOR; }
static inline int vw_is_shape(unsigned d) { return d >= VD_SLAB && d < VD_DETAIL_END; }
unsigned vw_detail_at(const struct vw *w, int32_t x, int32_t y, int32_t z);
void vw_detail_put(struct vw *w, int32_t x, int32_t y, int32_t z, unsigned word);
unsigned vw_detail_code(unsigned word);
void vw_detail_store(struct vw *w, int32_t x, int32_t y, int32_t z, unsigned code);
int vw_detail_move(struct vw *w, int32_t x, int32_t y, int32_t z, int discard);
#ifdef VOX_MOB
static inline unsigned vw_detail_zrow(int32_t z) { return 15u << ((unsigned)(z & 6) * 2u); }
unsigned vw_detail_footprints(const struct vw *w, int32_t cx, int32_t cz);
void vw_detail_forget(struct vw *w, int32_t cx, int32_t cz);
#endif
void vw_detail_clear(struct vw *w, int32_t cx, int32_t cz);
unsigned vw_shape(unsigned detail);      /* unjoined 2×2×2 occupancy; bit = x + 2*z + 4*y */
unsigned vw_stair_shape_at(const struct vw *w, int32_t x, int32_t y, int32_t z, unsigned d);
unsigned vw_fence_links(const struct vw *w, int32_t x, int32_t y, int32_t z, unsigned d);
/* A near shape resolved from its cell and neighbours, then enumerated
 * as boxes in sixteenths. Collision boxes may reach Y=24. */
struct vw_box { uint8_t lo[3], hi[3]; };
#define VW_MODEL_BYTES 78u
extern uint8_t vw_models[VW_MODEL_BYTES];    /* defaults loaded with the NXE; optional compatible VXM1 */
int vw_models_validate(const uint8_t *p);
unsigned vw_special_state(const struct vw *w, int32_t x, int32_t y, int32_t z, unsigned d);
int vw_special_box(unsigned state, unsigned index, int collision, struct vw_box *box);
unsigned vw_step_word(unsigned word);
#endif

int32_t vw_inv(int32_t d);
int vw_cast(const struct vw *w, const int32_t eye[3], const struct vw_ray *r, struct vw_hit *h);
#ifdef VOX_DETAIL
/* Render flags: 1 skips clear glass, 2 skips stained glass, 4 skips barriers. Aiming uses vw_cast. */
#define VW_RENDER_CUTOUT 8u  /* skip empty vine/ladder pixels, not used for aiming */
int vw_cast_render(const struct vw *w, const int32_t eye[3], const struct vw_ray *r, struct vw_hit *h, unsigned glass_mask);
#endif

#ifdef VOX_MOB
/* Same hit as vw_cast_render; returns 0 for a miss, 1 + material code for a hit. */
int vw_cast_shaded(const struct vw *w, const int32_t eye[3], const struct vw_ray *r, struct vw_hit *h, unsigned glass_mask);
struct vw_render_ray { struct vw_ray ray; uint32_t crossings[3]; };
uint32_t vw_ray_first(const int32_t eye[3], const struct vw_ray *r, int a);
#define VW_RENDER_PRECAST 64u
#define VW_RENDER_SKIP_ORIGIN 32u  /* the eye cell is known not to contain a shape */
#define VW_MOB_MAX 4u
extern unsigned vw_mob_active;
/* Size is Q8, body coordinates Q5. Front-most hit is (slot+1)<<2 | shade. */
void vw_mob_frame(unsigned slot, const int32_t pos[3], const int32_t eye[3], unsigned width, unsigned height);
unsigned vw_mob_cast(const struct vw_ray *r, int32_t limit);
#endif

#endif
