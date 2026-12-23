/* SPDX-License-Identifier: GPL-3.0-or-later */
/* vox's columns in flash: every column the server sends is kept in a file
 * of its own in a bounded /home/.vox-v2 cache, so the window can move up,
 * down and aside onto ground it was not over when the column came: the
 * server sends a column once while it is in view. Slots are keyed in RAM
 * and discarded at a connection or dimension boundary.
 *
 * A file: the section mask (2 bytes, little-endian), then each section the
 * mask has, lowest first, as 1024 bytes: 16 layers y of 64 bytes, laid out
 * as vw_layer's. Blocks changed in the window (by the player, or the
 * server's block changes) are written back when it moves; changes the
 * server sends for ground outside the window are not kept.
 *
 * The reader's callbacks only note what came (vs_column, vs_blocks,
 * vs_unload); vs_flush does the file work after vp_feed returns. Errors
 * (a full flash) only stop the keeping. */
#ifndef VOX_STORE_H
#define VOX_STORE_H
#include <stdint.h>
#include "vox_world.h"

void vs_init(void);                     /* clear fixed slots and check startup capacity */
#ifdef VOX_DETAIL
void vs_detail_drop(int32_t cx, int32_t cz);
void vs_detail_recenter(void);
void vs_detail_pull(struct vw *w, uint8_t *buf);
#endif
#ifdef VOX_DETAIL
int vs_cached(int32_t cx, int32_t cz);   /* complete, published column */
#endif
void vs_reset(void);                    /* new dimension, no file syscalls */
void vs_column(int32_t cx, int32_t cz, unsigned mask, int ground);
void vs_blocks(int32_t cx, int32_t cz, const uint8_t *le, unsigned count);
void vs_unload(int32_t cx, int32_t cz);
/* After each vp_feed. BUF (128 bytes) is free for it meanwhile. */
void vs_flush(struct vw *w, uint8_t *buf);

void vs_dirty(const struct vw *w, int32_t x, int32_t z);   /* a block changed in the window */
void vs_save(struct vw *w, uint8_t *buf);                   /* before it moves */
/* Load the player's column first, then service the display between the
 * remaining columns. The callback may reuse buf but must not run physics
 * or the parser. Return 1 only if the player's column was read. */
int vs_load(struct vw *w, unsigned columns, uint8_t *buf, int32_t want_x, int32_t want_z, void (*between)(void));
#endif
