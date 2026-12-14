/* SPDX-License-Identifier: GPL-3.0-or-later */
/* vox's picture: one ray per pixel through the world window (vox_world.h).
 * The camera turns up and down (pitch) as far as straight up or down. Level,
 * a column of pixels shares its horizontal direction, so its divisions are
 * made once per column; pitched, once per pixel, by table. Render eight rows at a time
 * to match the LCD. Faces are shaded by
 * their direction and the block's class with a 4x4 ordered dither, and
 * block edges are drawn dark. */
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
/* Page 0..7, 128 bytes with bit 0 at the top. eye: Q12 world. */
void vr_page(uint8_t out[128], int page, const struct vw *w, const int32_t eye[3], unsigned yaw, int32_t pitch);

#endif
