/* SPDX-License-Identifier: GPL-3.0-or-later */
/* vox's picture: one ray per pixel through the world window (vox_world.h).
 * The camera turns up and down (pitch) as far as straight up or down. Level,
 * a column of pixels shares its horizontal direction, so its divisions are
 * made once per column; pitched, once per pixel, by table. Render eight rows at a time
 * to match the LCD. Faces are shaded by their direction and the block's
 * class in four levels of gray (docs/VOX_GRAY_PLAN.md), with a
 * checkerboard of two levels for the tones between, and block edges are
 * drawn black. Faces within 7 blocks carry an 8x8 texture by class and by
 * the block above: stone (dark), grass and its side (light under air),
 * planks (other light), water (liquid). A ray covers two screen columns. */
#ifndef NNNIX_VOX_RENDER_H
#define NNNIX_VOX_RENDER_H
#include <stdint.h>
#include "vox_world.h"

/* sin of an angle in 1/65536 turn, Q12. */
int32_t vr_sin(unsigned a);
/* The horizontal look direction for yaw (Minecraft's: 0 faces +z, 16384 -x), Q12. */
void vr_forward(unsigned yaw, int32_t *fx, int32_t *fz);
/* vw_inv by table: 2^24 / |d| to about 1/10000, for the rays of a pitched
 * view, which need two a pixel (a division takes too long for that). */
int32_t vr_inv(int32_t d);
/* The look direction for yaw and pitch (1/65536 turn, positive up), Q12. */
void vr_look(unsigned yaw, int32_t pitch, int32_t d[3]);
/* Page 0..7 of the screen as 64 columns, each two pixels wide: bit y of
 * lo[x] and hi[x] are the low and high bits of row y's level (0 white to 3
 * black). eye: Q12 world. */
void vr_page(uint8_t lo[64], uint8_t hi[64], int page, const struct vw *w, const int32_t eye[3], unsigned yaw,
             int32_t pitch);
/* The same a column at a time, so the caller can do other work between
 * columns: vr_start, then vr_column(x) for x 0..63. lo, hi, w and eye must
 * stay in place until the last column. */
void vr_start(uint8_t lo[64], uint8_t hi[64], int page, const struct vw *w, const int32_t eye[3], unsigned yaw,
              int32_t pitch);
void vr_column(int x);
/* Moves the water's texture across (a texel each step). */
extern uint8_t vr_frame;
#ifdef VOX_MOB
/* 0 = outside the draw window, 1 = nearby, 2 = actionable center hit. */
enum { VR_COW_AIM = 2 };
extern uint8_t vr_cow;
#endif
#ifdef VOX_DETAIL
#include "vox_material.h"
extern uint8_t vr_atlas_ok;            /* 0 = absent, otherwise VXT file version */
/* Atlas I/O is owned by Vox outside the renderer. Each frame requests at
 * most one new tile; a missing tile uses the ordinary renderer. */
#define VR_ATLAS_SHAPES 160u
unsigned vr_atlas_shape_word(unsigned key);
void vr_atlas_reset(void);
unsigned vr_atlas_choose(unsigned *slot);
void vr_atlas_store(unsigned slot, unsigned code, const uint8_t tile[VR_ATLAS_BYTES]);
#endif

#endif
