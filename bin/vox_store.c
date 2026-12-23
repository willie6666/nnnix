/* SPDX-License-Identifier: GPL-3.0-or-later */
/* vox's columns in flash (vox_store.h). */
#include "vox_store.h"
#include "../lib/string.h"
#include "../lib/sys.h"

#define DIR "/home/.vox-v2"
/* 8 by 8: the server keeps 7 by 7 columns in view (view distance 3, the
 * least it allows) and sends each once, so any 7 by 7 must fit without
 * collisions, or a column still needed later would be lost for good. */
#define SLOTS 64u
#define KEPT 0x8000u                     /* key[]: the slot's file is this column */
#define GONE 1u                          /* key[]: its file, if any, is to be removed */
#define LAYER 64
#define SECTION 1024
static const char incoming[] = DIR "/rx";
static const char rewrite[] = DIR "/new";

static struct {
    int fd;                              /* the column being written, or -1 */
    int32_t cx, cz;                      /* the column coming (active) */
    uint32_t left;                       /* its blocks still to come */
    uint8_t active, pending, lost, moved, off, n, acc, nacc;
    uint8_t pending_delete;              /* skip the slot scan on ordinary network reads */
    uint16_t dirty;                      /* the window's columns changed since loaded (its column mask) */
    uint16_t key[SLOTS];                 /* KEPT | coordinates, GONE set, or 0; this connection and dimension */
    uint8_t out[LAYER + 16];             /* batch a layer, plus at most 16 bytes per feed */
} st;

static unsigned slot(int32_t cx, int32_t cz) { return ((unsigned)cx & 7u) * 8u + ((unsigned)cz & 7u); }
/* Columns sharing a slot are a multiple of 8 apart: tell 128 of them apart per axis. */
static unsigned key(int32_t cx, int32_t cz) { return KEPT | ((unsigned)cx >> 3 & 127u) << 8 | ((unsigned)cz >> 3 & 127u) << 1; }

/* Slot i's file: one character, '0' to 'o', so the older 16 slots ('0' to
 * 'f') are among them. One buffer, good until the next call. */
static char path[] = DIR "/0";
static const char *name(unsigned i)
{
    path[sizeof DIR] = (char)('0' + i);
    return path;
}

static int cached_slot(int32_t cx, int32_t cz)
{
    unsigned i = slot(cx, cz);
    return st.key[i] == key(cx, cz) ? (int)i : -1;
}

void vs_reset(void)
{
    /* Called from a parser callback: do not use file syscalls on its stack. */
    st.active = st.pending = 0;
    st.dirty = 0;
    st.pending_delete = 1;
    for (uint16_t *k = st.key; k < st.key + SLOTS; ++k) *k |= GONE;
}

void vs_init(void)
{
    struct nn_statfs fs;
    memset(&st, 0, sizeof st);
    st.fd = -1;
    sys_mkdir(DIR);
    vs_reset();                          /* marks every slot GONE, stored or not */
    vs_flush(0, 0);                      /* nothing active: it only removes them */
    sys_unlink(incoming);
    sys_unlink(rewrite);
    /* Columns the server unloads are removed, so at most 7 by 7 are kept.
     * This is a cache admission check, not a space reservation. */
    st.off = sys_statfs(DIR, &fs) || fs.free_blocks * fs.block_size < 384u * 1024u;
}

static unsigned stored_sections(unsigned mask)
{
    unsigned n = 0;
    for (; mask; mask &= mask - 1) ++n;
    return n;
}

void vs_column(int32_t cx, int32_t cz, unsigned mask, int ground)
{
    if (!ground || !mask) return;
    vs_unload(cx, cz);                    /* old data for this column is superseded */
    if (st.off) return;
    st.active = st.pending = 1;
    st.cx = cx;
    st.cz = cz;
    st.left = stored_sections(mask) * 4096u;
    st.lost = 0;
    st.moved = 0;
    st.out[0] = (uint8_t)mask;
    st.out[1] = (uint8_t)(mask >> 8);
    st.n = 2;
    st.acc = st.nacc = 0;
}

void vs_blocks(int32_t cx, int32_t cz, const uint8_t *le, unsigned count)
{
    if (!st.active || cx != st.cx || cz != st.cz) return;
    for (; count && st.left; --count, le += 2, --st.left) {
        st.acc = (uint8_t)(st.acc | vw_class((unsigned)le[0] | (unsigned)le[1] << 8) << st.nacc * 2);
        if (++st.nacc < 4) continue;
        if (st.n < sizeof st.out) st.out[st.n++] = st.acc;
        else st.lost = 1;
        st.acc = st.nacc = 0;
    }
}

static void discard(unsigned i)
{
    st.key[i] = GONE;
    st.pending_delete = 1;
}

void vs_unload(int32_t cx, int32_t cz)
{
    int i = cached_slot(cx, cz);
    if (i >= 0) discard((unsigned)i);
    if (st.active && cx == st.cx && cz == st.cz) st.active = st.pending = 0;
}

/* What the window has of column cx, cz, from its file. */
__attribute__((noinline)) static int load(struct vw *w, int32_t cx, int32_t cz, uint8_t *buf)
{
    int i = cached_slot(cx, cz);
    if (i < 0) return 0;
    int fd = sys_open(name((unsigned)i), O_RDONLY);
    if (fd < 0) return 0;
    unsigned mask = 0, ok = sys_read(fd, buf, 2) == 2;
    if (ok) {
        mask = (unsigned)buf[0] | (unsigned)buf[1] << 8;
        ok = mask && sys_lseek(fd, 0, SEEK_END) == (int)(2 + stored_sections(mask) * SECTION);
    }
    /* VW_H fits in at most two adjacent sections. Trim absent ends and
     * read the whole intersection in one run, even across a section seam. */
    _Static_assert(VW_H <= 16, "at most two sections");
    int y = w->yb, end = y + VW_H, touched = 0;
    if (!(mask >> (y >> 4) & 1)) y = (y | 15) + 1;
    if (!(mask >> ((end - 1) >> 4) & 1)) end = (end - 1) & ~15;
    if (ok && y < end) {
        unsigned preceding = mask & ((1u << (y >> 4)) - 1);
        int off = 2 + stored_sections(preceding) * SECTION + (y & 15) * LAYER;
        ok = sys_lseek(fd, off, SEEK_SET) == off;
        for (; ok && y < end; y += 2) {
            int bytes = y + 1 < end ? 2 * LAYER : LAYER;
            ok = sys_read(fd, buf, bytes) == bytes;
            if (!ok) break;
            touched = 1;
            vw_layer(w, cx, cz, y, buf, 0);
            if (bytes == 2 * LAYER) vw_layer(w, cx, cz, y + 1, buf + LAYER, 0);
        }
    }
    if (sys_close(fd)) ok = 0;
    if (!ok && touched) vw_column(w, cx, cz, 1);     /* never leave half a terrain column */
    return ok;
}

static int publish(void)
{
    unsigned i = slot(st.cx, st.cz);
    if (sys_rename(incoming, name(i))) return -1;
    st.key[i] = (uint16_t)key(st.cx, st.cz);
    return 0;
}

void vs_flush(struct vw *w, uint8_t *buf)
{
    if (st.pending_delete) {
        st.pending_delete = 0;
        for (unsigned i = 0; i < SLOTS; ++i) {
            if (!(st.key[i] & GONE)) continue;
            sys_unlink(name(i));
            st.key[i] = 0;
        }
    }
    if (!st.active || st.pending) {
        if (st.fd >= 0 && sys_close(st.fd)) st.lost = 1;
        st.fd = -1;
        st.pending = 0;
        if (st.active) {
            st.fd = sys_open(incoming, O_WRONLY | O_CREAT | O_TRUNC);
            if (st.fd < 0) st.lost = 1;
        }
    }
    if (st.active && (st.n >= LAYER || !st.left)) {
        if (st.fd >= 0 && st.n && sys_write(st.fd, st.out, st.n) != st.n) st.lost = 1;
        st.n = 0;
    }
    if (st.active && !st.left) {
        st.active = 0;
        if (st.fd >= 0 && sys_close(st.fd)) st.lost = 1;
        st.fd = -1;
        if (!st.lost && publish()) st.lost = 1;
        if (st.lost) sys_unlink(incoming);
        else if (st.moved) load(w, st.cx, st.cz, buf);     /* window moved onto it meanwhile */
    }
}

/* The window's column bit of column cx, cz, if it overlaps. */
static unsigned bit(const struct vw *w, int32_t cx, int32_t cz)
{
    int32_t i = cx - (w->ox >> 4), j = cz - (w->oz >> 4);
    if (i < 0 || i > 2 || j < 0 || j > 2 || cx * 16 >= w->ox + VW_W || cz * 16 >= w->oz + VW_W) return 0;
    return 1u << (i * 3 + j);
}

void vs_dirty(const struct vw *w, int32_t x, int32_t z)
{
    if ((uint32_t)(x - w->ox) < VW_W && (uint32_t)(z - w->oz) < VW_W) st.dirty |= (uint16_t)bit(w, x >> 4, z >> 4);
}

/* Column cx, cz's file again, with what the window has of it: a copy, then
 * renamed over it (littlefs writes in the middle of a file by copying it
 * anyway). Sections the window overlaps are added if the file lacks them. */
__attribute__((noinline)) static int save(struct vw *w, int32_t cx, int32_t cz, uint8_t *buf, unsigned i)
{
    const char *from = name(i);
    int in = sys_open(from, O_RDONLY);
    if (in < 0) return 0;
    int out = -1, ok = sys_read(in, buf, 2) == 2;
    unsigned mask = (unsigned)buf[0] | (unsigned)buf[1] << 8, now = mask;
    for (int32_t y = w->yb; y < w->yb + VW_H; y += 16 - (y & 15)) now |= 1u << (y >> 4);
    if (ok) out = sys_open(rewrite, O_WRONLY | O_CREAT | O_TRUNC);
    buf[0] = (uint8_t)now;
    buf[1] = (uint8_t)(now >> 8);
    ok = out >= 0 && sys_write(out, buf, 2) == 2;
    for (unsigned sy = 0; ok && sy < 16; ++sy) {
        if (!(now >> sy & 1)) continue;
        for (int32_t y = (int32_t)sy * 16; ok && y < (int32_t)sy * 16 + 16; y += 2) {
            if (mask >> sy & 1) ok = sys_read(in, buf, 2 * LAYER) == 2 * LAYER;
            else memset(buf, 0, 2 * LAYER);
            vw_layer(w, cx, cz, y, buf, 1);
            vw_layer(w, cx, cz, y + 1, buf + LAYER, 1);
            ok = ok && sys_write(out, buf, 2 * LAYER) == 2 * LAYER;
        }
    }
    if (sys_close(in)) ok = 0;
    if (out >= 0 && sys_close(out)) ok = 0;
    if (ok) ok = !sys_rename(rewrite, from);
    if (!ok && out >= 0) sys_unlink(rewrite);
    return ok;
}

void vs_save(struct vw *w, uint8_t *buf)
{
    for (unsigned b = 0; b < 9; ++b) {
        if (!(st.dirty >> b & 1)) continue;
        int32_t cx = (w->ox >> 4) + (int32_t)(b / 3), cz = (w->oz >> 4) + (int32_t)(b % 3);
        /* The window is about to move: refuse to reload known-stale data if
         * the latest blocks cannot be saved. Do not cancel a replacement in flight. */
        int i = cached_slot(cx, cz);
        if (i >= 0 && !save(w, cx, cz, buf, (unsigned)i)) discard((unsigned)i);
    }
    st.dirty = 0;
}

int vs_load(struct vw *w, unsigned columns, uint8_t *buf, int32_t want_x, int32_t want_z, void (*between)(void))
{
    if (st.active) st.moved = 1;
    unsigned feet = bit(w, want_x, want_z);
    int known = (columns & feet) && load(w, want_x, want_z, buf);
    columns &= ~feet;
    for (unsigned b = 0; columns; ++b, columns >>= 1) {
        if (!(columns & 1)) continue;
        int32_t cx = (w->ox >> 4) + (int32_t)(b / 3), cz = (w->oz >> 4) + (int32_t)(b % 3);
        if (bit(w, cx, cz)) {
            between();
            load(w, cx, cz, buf);
        }
    }
    return known;
}
