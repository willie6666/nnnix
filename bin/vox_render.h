/* SPDX-License-Identifier: GPL-3.0-or-later */
/* vox's picture: one ray per pixel through the world window (vox_world.h).
 * Looking up and down shears the picture instead of turning the camera, so
 * a column of pixels shares its horizontal direction and a row its vertical
 * one. Render eight rows at a time to match the LCD. Faces are shaded by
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
/* Page 0..7, 128 bytes with bit 0 at the top. eye: Q12 world. shear: the look's
 * vertical slope, Q12 (positive up). */
void vr_page(uint8_t out[128], int page, const struct vw *w, const int32_t eye[3], unsigned yaw, int32_t shear);

#endif
