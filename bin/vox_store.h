/* SPDX-License-Identifier: GPL-3.0-or-later */
/* vox's columns in flash: every column the server sends is kept in a bounded
 * cache, so the window can move up, down and aside onto ground it was not over when the column came: the
 * server sends a column once while it is in view. Slots are keyed in RAM
 * and discarded at a connection or dimension boundary.
 *
 * A column: the section mask (2 bytes, little-endian), the format (0), then
 * each section the mask has, lowest first, as 1024 bytes: 16 layers y of 64
 * bytes, laid out as vw_layer's. A column of one section is a record of the
 * shared /.nnvoxa, which only grows; the others, and those written back, are
 * files /.nnvoxc00 to 77. Where space allows, /.nnvoxd/d00 to d77 hold the
 * exact shapes for the blocks near the player: 9 bytes for 8 blocks, or only
 * the groups of 8 with a shape in them. Block changes are added at their end
 * (docs/VOX.md). Blocks changed in the window (by the player, or the
 * server's block changes) are written back when it moves. Changes outside
 * it (another player's) wait in RAM until the window covers them or the
 * list fills, which writes a column. Not kept outside the window: sections
 * sent again whole, as the server does for 64 changes or more in a tick.
 *
 * The reader's callbacks only note what came (vs_column, vs_blocks,
 * vs_unload); vs_flush does the file work after vp_feed returns. Errors
 * (a full flash) only stop the keeping. */
#ifndef VOX_STORE_H
#define VOX_STORE_H
#include <stdint.h>
#include "vox_world.h"

void vs_init(void);                     /* clear fixed slots and check startup capacity */
void vs_detail_drop(int32_t cx, int32_t cz);
void vs_detail_recenter(void);
/* The block at x, y, z now has this detail code: for its column's detail
 * file, which vs_late writes. No file syscalls. */
void vs_note(int32_t x, int32_t y, int32_t z, unsigned code);
void vs_detail_pull(struct vw *w, uint8_t *buf);
int vs_cached(int32_t cx, int32_t cz);   /* complete, published column, or one without blocks */
void vs_reset(void);                    /* new dimension, no file syscalls */
void vs_column(int32_t cx, int32_t cz, unsigned mask, int ground);
void vs_blocks(int32_t cx, int32_t cz, const uint8_t *le, unsigned count);
void vs_unload(int32_t cx, int32_t cz);
/* After each vp_feed. BUF (128 bytes) is free for it meanwhile. */
void vs_flush(struct vw *w, uint8_t *buf);

void vs_dirty(const struct vw *w, int32_t x, int32_t z);   /* a block changed in the window */
/* A block the server changed, before the window has it. No file syscalls. */
void vs_change(const struct vw *w, int32_t x, int32_t y, int32_t z, unsigned cls);
void vs_late(struct vw *w, uint8_t *buf);                  /* after each vp_feed too */
unsigned vs_room(void);                 /* bytes of block changes one vp_feed may bring */
void vs_save(struct vw *w, uint8_t *buf);                   /* before it moves */
/* Load the player's column first, then service the display between the
 * remaining columns. The callback may reuse buf but must not run physics
 * or the parser. Return 1 only if the player's column was read. */
int vs_load(struct vw *w, unsigned columns, uint8_t *buf, int32_t want_x, int32_t want_z, void (*between)(void));
#endif
