/* SPDX-License-Identifier: GPL-3.0-or-later */
/* vox's columns in flash (vox_store.h). */
#include "vox_store.h"
#ifdef VOX_MOB
/* Uses the shared scratch page: only refresh after consuming its contents.
 * Never call from the protocol parser or midway through a scratch read. */
void vox_refresh(void);
#else
#define vox_refresh() ((void)0)
#endif

#include "../lib/string.h"
#include "../lib/sys.h"

#ifdef VOX_DETAIL
#define DIR "/home/.vox-detail"
#define HEAD 3
/* Each 8-cell group has two packed coarse bytes, eight low detail bytes,
 * then one byte for bit 8 of each cell. A four-row strip is 88 bytes. */
#ifdef VOX_MOB
#define ENH_FORMAT 6u
#define ENH_GROUP 9u
#else
#define ENH_FORMAT 3u
#define ENH_GROUP 11u
#endif
#define ENH_STRIP (8u * ENH_GROUP)
#define ENH_LAYER (4u * ENH_STRIP)
#define ENH_SCRATCH (128u - ENH_STRIP)
_Static_assert(VD_DETAIL_END <= 512, "detail code exceeds its on-flash width");
/* The two low coordinate triplets are in the 8x8 slot index. Bits 0..4
 * of a live tag hold KEPT + its charged flash blocks; bit 5 marks stale
 * detail. Zero and GONE are complete sentinel values, never live tags. */
#define CHARGE_MASK 31u
#define BAD_DETAIL 32u
#define TAG_MASK (BAD_DETAIL | CHARGE_MASK)
#define COLUMN_CHARGE(n) ((n) + ((n) + 1u) / 4u)
/* 49 full coarse columns need roughly 980 KiB with 4 KiB blocks.
 * This leaves room for staging and metadata, but isn't a reservation. */
#define DETAIL_RESERVE (1120u * 1024u)
#define DETAIL_LIMIT 120u                  /* additional 4 KiB blocks: <= 480 KiB */
#else
#define DIR "/home/.vox-v2"
#define HEAD 2
#endif
/* 8 by 8: the server keeps 7 by 7 columns in view (view distance 3, the
 * least it allows) and sends each once, so any 7 by 7 must fit without
 * collisions, or a column still needed later would be lost for good. */
#define SLOTS 64u
#define KEPT 2u                          /* key[]: the slot's file is this column */
#define GONE 1u                          /* key[]: its file, if any, is to be removed */
#define LAYER 64
#define SECTION 1024
#ifdef VOX_MOB
#define COARSE_PREFIX "/.nnvoxc"
#define ARENA_MAX 128u
#define ARENA_RECORD (HEAD + SECTION)
static const char arena[] = "/.nnvoxa";
static const char rewrite[] = COARSE_PREFIX "-q";
#define REWRITE(i) rewrite
#else
static const char incoming[] = DIR "/rx";
static const char rewrite[] = DIR "/new";
#define INCOMING(i) incoming
#define REWRITE(i) rewrite
#endif
#ifdef VOX_MOB
#define DETAIL_DIR "/.nnvoxd"
static char detail_path[] = DETAIL_DIR "/d00";
static const char *detail_name(unsigned i)
{
    detail_path[sizeof DETAIL_DIR + 1] = (char)('0' + (i >> 3));
    detail_path[sizeof DETAIL_DIR + 1 + 1u] = (char)('0' + (i & 7u));
    return detail_path;
}
#endif

static struct {
    int fd;                              /* the column being written, or -1 */
    int32_t cx, cz;                      /* the column coming (active) */
    uint32_t left;                       /* its blocks still to come */
    uint8_t active, pending, lost, moved, off, n;
    uint8_t pending_delete;              /* skip the slot scan on ordinary network reads */
#ifdef VOX_DETAIL
    uint16_t acc;
    /* Hot accounting fields fit Thumb short-offset loads before the table. */
    uint8_t nacc, de_plan, de_stale, de_cursor, de_limit, de_hi;
    uint16_t de_used;
#else
    uint8_t acc, nacc;
#endif
    uint16_t dirty;                      /* the window's columns changed since loaded (its column mask) */
    uint32_t key[SLOTS];                 /* live identity/tag, GONE, or 0; this connection and dimension */
#ifdef VOX_DETAIL
#ifdef VOX_MOB
    uint8_t out[LAYER + 16u];
#else
    uint8_t out[LAYER + ENH_STRIP];
#endif        /* 64-byte flush threshold + 8 groups in a 128-byte receive */
    uint8_t de_acc[8];
#ifdef VOX_MOB
    uint16_t pull_mask;
    int8_t pull_fd;
    uint8_t pull_slot;
#endif
#ifdef VOX_MOB
    int detail_fd;
    uint8_t detail_buf[LAYER + 72u], detail_used, detail_ok, stage_i, stage_live;
    uint8_t arena_pos[SLOTS], arena_count, arena_disabled, arena_stage;
#endif
#else
    uint8_t out[LAYER + 16];
#endif             /* batch a layer, plus at most 16 bytes per feed */
} st;

#ifdef VOX_MOB
static int arena_seek(int fd, unsigned rec)
{
    int off = (int)((rec - 1u) * ARENA_RECORD);
    return sys_lseek(fd, off, SEEK_SET) == off;
}

static void arena_pause(void)
{
    if (st.fd >= 0) {
        if (sys_close(st.fd)) st.lost = 1;
        st.fd = -1;
    }
    if (st.detail_fd >= 0) {
        if (sys_close(st.detail_fd)) st.detail_ok = 0;
        st.detail_fd = -1;
    }
}

static void pull_close(void)
{
    if (st.pull_mask) {
        sys_close(st.pull_fd);
        st.pull_mask = 0;
    }
}
#endif

static unsigned slot(int32_t cx, int32_t cz) { return ((unsigned)cx & 7u) * 8u + ((unsigned)cz & 7u); }
#ifdef VOX_DETAIL
_Static_assert(KEPT + COLUMN_CHARGE(16u) <= CHARGE_MASK, "16 sections must fit in a cache tag");
static uint32_t key(int32_t cx, int32_t cz)
{
    /* Remaining 13+13 bits of the signed 16-bit protocol coordinates.
     * Together with slot(cx,cz), this is an exact identity, not a hash. */
    return (uint32_t)((uint16_t)cx >> 3) << 19 | (uint32_t)((uint16_t)cz >> 3) << 6;
}

static unsigned charged(unsigned i)
{
    unsigned n = st.key[i] & CHARGE_MASK;
    return n >= KEPT ? n - KEPT : 0;
}
#else
/* The coarse tag only needs the three redundant low bits of z. */
static uint32_t key(int32_t cx, int32_t cz) { return (uint32_t)cx << 16 | ((uint16_t)cz & ~7u) | KEPT; }
#endif

/* Slot i's file: one character, '0' to 'o', so the older 16 slots ('0' to
 * 'f') are among them. One buffer, good until the next call. */
#ifdef VOX_MOB
static char path[] = COARSE_PREFIX "00";
#else
static char path[] = DIR "/0";
#endif
__attribute__((noinline)) static const char *name(unsigned i)
{
#ifdef VOX_MOB
    path[sizeof COARSE_PREFIX - 1] = (char)('0' + (i >> 3));
    path[sizeof COARSE_PREFIX] = (char)('0' + (i & 7u));
#else
    path[sizeof DIR] = (char)('0' + i);
#endif
    return path;
}

static int cached_slot(int32_t cx, int32_t cz)
{
    unsigned i = slot(cx, cz);
#ifdef VOX_DETAIL
    uint32_t tag = st.key[i];
    return tag >= KEPT && (tag & ~TAG_MASK) == key(cx, cz) ? (int)i : -1;
#else
    return st.key[i] == key(cx, cz) ? (int)i : -1;
#endif
}

#ifdef VOX_DETAIL
int vs_cached(int32_t cx, int32_t cz) { return cached_slot(cx, cz) >= 0; }
#endif

void vs_reset(void)
{
    /* Called from a parser callback: do not use file syscalls on its stack. */
    st.active = st.pending = 0;
    st.dirty = 0;
    st.pending_delete = 1;
#ifdef VOX_DETAIL
    st.de_cursor = 0;
    st.de_used = 0;
#endif
    for (uint32_t *k = st.key; k < st.key + SLOTS; ++k) *k = GONE;
}

void vs_init(void)
{
    struct nn_statfs fs;
#ifdef VOX_MOB
    pull_close();
#endif
    memset(&st, 0, sizeof st);
    st.fd = -1;
#ifdef VOX_MOB
    st.detail_fd = -1;
#endif
#ifdef VOX_MOB
    sys_mkdir(DETAIL_DIR);
    int removed = sys_unlink(arena);
    if (removed && removed != SYS_ENOENT) st.arena_disabled = 1;
    sys_unlink(REWRITE(0));
#else
    sys_mkdir(DIR);
#endif
    vs_reset();                          /* marks every slot GONE, stored or not */
    vs_flush(0, 0);                      /* nothing active: it only removes them */
#ifndef VOX_MOB
    sys_unlink(incoming);
    sys_unlink(rewrite);
#endif
    /* Columns the server unloads are removed, so at most 7 by 7 are kept.
     * This is a cache admission check, not a space reservation. */
#ifdef VOX_MOB
    st.off = sys_statfs("/", &fs) ||
#else
    st.off = sys_statfs(DIR, &fs) ||
#endif
 fs.free_blocks * fs.block_size < 384u * 1024u;
#ifdef VOX_DETAIL
    if (!st.off && fs.free_blocks * fs.block_size > DETAIL_RESERVE) {
        uint32_t n = (fs.free_blocks * fs.block_size - DETAIL_RESERVE) >> 12;
        st.de_limit = (uint8_t)(n < DETAIL_LIMIT ? n : DETAIL_LIMIT);
    }
#endif
}

static unsigned stored_sections(unsigned mask)
{
    unsigned n = 0;
    for (; mask; mask &= mask - 1) ++n;
    return n;
}

#ifdef VOX_MOB
static void retire(unsigned i);
#endif
void vs_column(int32_t cx, int32_t cz, unsigned mask, int ground)
{
    if (!ground || !mask) return;
    vs_unload(cx, cz);                    /* old data for this column is superseded */
    if (st.off) return;
#ifdef VOX_MOB
    /* A previous, different full coordinate may still use this slot.
     * Don't permit any reader once its private path will be overwritten. */
    unsigned i = slot(cx, cz);
    if (st.key[i] >= KEPT) retire(i);
#endif
    st.active = st.pending = 1;
    st.cx = cx;
    st.cz = cz;
    st.left = stored_sections(mask) * 4096u;
    st.lost = 0;
    st.moved = 0;
    st.out[0] = (uint8_t)mask;
    st.out[1] = (uint8_t)(mask >> 8);
    st.n = HEAD;
    st.acc = st.nacc = 0;
#ifdef VOX_DETAIL
    unsigned n = stored_sections(mask);
#ifdef VOX_MOB
    /* Independent companion's 4608*n+3 bytes, 4064 usable bytes per 4 KiB. */
    unsigned blocks = n + (n >> 3) + 1u + (n == 15u);
#else
    /* Charge whole additional flash blocks, not only the byte difference.
     * For 1–16 sections this bounds ceil((5632*n+3)/4064) -
     * ceil((1024*n+3)/4096), allowing 32 bytes/block for littlefs pointers. */
    unsigned blocks = COLUMN_CHARGE(n);
#endif
    /* vs_unload already refunded the old matching slot; vs_flush
     * unlinks it before opening the replacement. */
    st.de_plan = st.de_used + blocks <= st.de_limit ? (uint8_t)blocks : 0;
    st.de_stale = st.de_hi = 0;
    st.out[2] = st.de_plan ? ENH_FORMAT : 0;
#ifdef VOX_MOB
    st.detail_used = HEAD;
    st.detail_buf[0] = st.out[0];
    st.detail_buf[1] = st.out[1];
    st.detail_buf[2] = st.out[2];
    st.out[2] = 0;
#endif
#endif
}

void vs_blocks(int32_t cx, int32_t cz, const uint8_t *le, unsigned count)
{
    if (!st.active || cx != st.cx || cz != st.cz) return;
    for (; count && st.left; --count, le += 2, --st.left) {
        unsigned word = (unsigned)le[0] | (unsigned)le[1] << 8;
#ifdef VOX_DETAIL
        st.acc = (uint16_t)(st.acc | vw_class(word) << st.nacc * 2);
        if (st.de_plan) {
            unsigned code = vw_detail_code(word);
            st.de_acc[st.nacc] = (uint8_t)code;
            st.de_hi |= (uint8_t)((code >> 8) << st.nacc);
        }
        if (++st.nacc < (st.de_plan ? 8u : 4u)) continue;
        if ((unsigned)st.n + (st.de_plan ?
#ifdef VOX_MOB
             2u
#else
             ENH_GROUP
#endif
             : 1u) > sizeof st.out) st.lost = 1;
        else {
            st.out[st.n++] = (uint8_t)st.acc;
            if (st.de_plan) {
                st.out[st.n++] = (uint8_t)(st.acc >> 8);
#ifdef VOX_MOB
                /* A join packet can contain blocks before vs_flush opens
                 * this column's companion. The buffered header is live. */
                if (st.pending || st.detail_ok) {
                    if (st.detail_used > sizeof st.detail_buf - ENH_GROUP) st.detail_ok = 0;
                    else {
                        for (unsigned i = 0; i < 8; ++i) st.detail_buf[st.detail_used++] = st.de_acc[i];
                        st.detail_buf[st.detail_used++] = st.de_hi;
                    }
                }
#else
                for (unsigned i = 0; i < 8; ++i) st.out[st.n++] = st.de_acc[i];
                st.out[st.n++] = st.de_hi;
#endif
            }
        }
        st.de_hi = 0;
#else
        st.acc = (uint8_t)(st.acc | vw_class(word) << st.nacc * 2);
        if (++st.nacc < 4) continue;
        if (st.n < sizeof st.out) st.out[st.n++] = st.acc;
        else st.lost = 1;
#endif
        st.acc = st.nacc = 0;
    }
}

#ifdef VOX_DETAIL
__attribute__((noinline)) static void drop_detail(unsigned i)
{
    unsigned n = charged(i);
    st.de_used -= n;
    st.key[i] = (st.key[i] & ~TAG_MASK) | KEPT;
#ifdef VOX_MOB
    if (n) sys_unlink(detail_name(i));
#endif
}
#endif

static void retire(unsigned i)
{
#ifdef VOX_DETAIL
    st.de_used -= charged(i);
#endif
    st.key[i] = GONE;
    st.pending_delete = 1;
}

void vs_unload(int32_t cx, int32_t cz)
{
    int i = cached_slot(cx, cz);
    if (i >= 0) retire((unsigned)i);
    if (st.active && cx == st.cx && cz == st.cz) st.active = st.pending = 0;
}

#ifdef VOX_DETAIL
static unsigned layer_size(unsigned enhanced) { return enhanced ? ENH_LAYER : LAYER; }

__attribute__((noinline)) static unsigned read_column(int fd, uint8_t *buf)
{
    if (sys_read(fd, buf, HEAD) != HEAD) return 0;
    unsigned mask = (unsigned)buf[0] | (unsigned)buf[1] << 8, format = buf[2];
    if (!mask || (format && format != ENH_FORMAT)) return 0;
    int end = (int)(HEAD + stored_sections(mask) * layer_size(format) * 16);
    return sys_lseek(fd, 0, SEEK_END) == end ? mask | (format << 16) : 0;
}

static int read_layer(int fd, uint8_t *buf, unsigned enhanced)
{
    if (!enhanced) return sys_read(fd, buf, LAYER) == LAYER;
    uint8_t tail[8];
    for (unsigned j = 0; j < LAYER; j += 16) {
        if (j == 48) memcpy(tail, buf + ENH_SCRATCH, sizeof tail);
        if (sys_read(fd, buf + ENH_SCRATCH, ENH_STRIP) != ENH_STRIP) return 0;
        /* For the last strip only, [40,48) held live coarse bytes.
         * Within a strip forward compaction consumes sources before overlap. */
        for (unsigned i = 0; i < 8; ++i) {
            unsigned src = ENH_SCRATCH + ENH_GROUP * i;
            buf[j + 2 * i] = buf[src];
            buf[j + 2 * i + 1] = buf[src + 1];
        }
    }
    memcpy(buf + ENH_SCRATCH, tail, sizeof tail);
    return 1;
}

void vs_detail_drop(int32_t cx, int32_t cz)
{
    int i = cached_slot(cx, cz);
    if (i >= 0 && charged(i)) st.key[i] |= BAD_DETAIL;
    if (st.active && st.cx == cx && st.cz == cz) st.de_stale = 1;
}

void vs_detail_recenter(void) { st.de_cursor = 0; }

#ifdef VOX_MOB
/* Adjacent strips are contiguous on flash. Batch at most two so the
 * rootfs read stays bounded and leave the LCD pump outside this frame. */
__attribute__((noinline)) static int pull_strips(struct vw *w, int fd, int32_t x, int32_t y,
                                               int32_t z, unsigned strips)
{
    uint8_t data[2u * ENH_STRIP];
    unsigned n = strips * ENH_STRIP;
    if (sys_read(fd, data, n) != (int)n) return 0;
    for (unsigned j = 0; j < strips * 8u; ++j) {
        const uint8_t *p = data + ENH_GROUP * j;
        int32_t gx = x + (int32_t)((j & 1u) * 8u), gz = z + (int32_t)(j >> 1);
        for (unsigned k = 0; k < 8; ++k)
            vw_detail_store(w, gx + (int32_t)k, y, gz,
                            p[ENH_GROUP - 9u + k] | (p[ENH_GROUP - 1u] >> k & 1u) << 8);
    }
    return 1;
}
#endif

/* Backfill one vertical layer of one nearby cached column per call. Skip
 * missing columns/layers, and don't ever do this from a ray or parser. */
__attribute__((noinline))
void vs_detail_pull(struct vw *w, uint8_t *buf)
{
#ifdef VOX_MOB
    if (!st.de_used) { pull_close(); return; }
    if (st.fd >= 0 && st.detail_fd >= 0) return;
#else
    if (!st.de_used) return;
#endif
    while (st.de_cursor < 32) {
        unsigned q = st.de_cursor++;
#ifdef VOX_MOB
        unsigned c = q >> 1;
        int32_t cx = (w->dx >> 4) + (int32_t)(c & 1), cz = (w->dz >> 4) + (int32_t)(c >> 1 & 1);
        int32_t y = w->dy + (int32_t)(((q >> 3) * 2u + (q & 1u) + 1u) & 7u);
#else
        int32_t cx = (w->dx >> 4) + (int32_t)(q & 1), cz = (w->dz >> 4) + (int32_t)(q >> 1 & 1);
        int32_t y = w->dy + (int32_t)(((q >> 2) + 1) & 7u);
#endif
        if ((uint32_t)y >= 256 || cx * 16 >= w->dx + 8 || cz * 16 >= w->dz + 8) continue;
        int i = cached_slot(cx, cz);
        if (i < 0 || !charged(i) || (st.key[i] & BAD_DETAIL)) continue;
#ifdef VOX_MOB
        unsigned missing = vw_detail_footprints(w, cx, cz) & ~w->filled[y & 7];
        if (!missing) continue;
#endif
#ifdef VOX_MOB
        if (!st.pull_mask || st.pull_slot != (unsigned)i) {
            pull_close();
            int opened = sys_open(detail_name((unsigned)i), O_RDONLY);
            if (opened < 0) {
                if (opened != SYS_EMFILE && opened != SYS_ENOMEM) {
                    vs_detail_drop(cx, cz);
                    vw_detail_clear(w, cx, cz);
                }
                return;
            }
            unsigned h = read_column(opened, buf);
            if ((h >> 16) != ENH_FORMAT) {
                sys_close(opened);
                vs_detail_drop(cx, cz);
                vw_detail_clear(w, cx, cz);
                return;
            }
            st.pull_mask = (uint16_t)h;
            st.pull_slot = (uint8_t)i;
            st.pull_fd = (int8_t)opened;
        }
        int fd = st.pull_fd;
        unsigned mask = st.pull_mask, bit = 1u << (y >> 4);
#else
        int fd = sys_open(
#ifdef VOX_MOB
                          detail_name((unsigned)i),
#else
                          name((unsigned)i),
#endif
                          O_RDONLY);
        if (fd < 0) {
            if (fd != SYS_EMFILE && fd != SYS_ENOMEM) {
                vs_detail_drop(cx, cz);
                vw_detail_clear(w, cx, cz);
            }
            return;  /* avoid retrying a transient descriptor failure forever */
        }
        unsigned header = read_column(fd, buf), mask = header & 65535u, bit = 1u << (y >> 4);
#endif
        /* Invalidate the column's detail before rendering if the read fails. */
#ifdef VOX_MOB
        int ok = 1;
#else
        int ok = (header >> 16) == ENH_FORMAT;
#endif
        if (ok && (mask & bit)) {
            unsigned layer = 16u * stored_sections(mask & (bit - 1)) + (unsigned)(y & 15);
            int off = (int)(HEAD + layer * ENH_LAYER);
#ifdef VOX_MOB
            int32_t x = cx * 16, z = cz * 16, end = z + 16;
            if (z < w->dz) z = w->dz & ~3;
            if (end > w->dz + 8) end = w->dz + 8;
            while (ok && z < end) {
                unsigned rows = 255u << ((unsigned)(z & 4) * 2u);
                unsigned in_view = rows;
                if (z < w->dz) in_view &= vw_detail_zrow(z + 2);
                else if (end - z < 4) in_view &= vw_detail_zrow(z);
                if (!(missing & in_view)) { z += 4; continue; }
                unsigned n = end - z > 4 && (missing & (rows ^ 65535u)) ? 2u : 1u;
                int pos = off + (int)((z & 15) * (ENH_STRIP / 4u));
                ok = sys_lseek(fd, pos, SEEK_SET) == pos && pull_strips(w, fd, x, y, z, n);
                z += (int32_t)(4u * n);
                vox_refresh();
            }
#else
            /* Read only the four-row strips that overlap the active window. */
            for (unsigned b = 0; b < 16 && ok; b += 4) {
                int32_t z = cz * 16 + (int32_t)b;
                if (z + 4 <= w->dz || z >= w->dz + 8) continue;
                int pos = off + (int)(b * (ENH_STRIP / 4u));
                ok = sys_lseek(fd, pos, SEEK_SET) == pos && sys_read(fd, buf, ENH_STRIP) == ENH_STRIP;
                if (!ok) break;
                for (unsigned j = 0; j < 8; ++j) {
                    const uint8_t *p = buf + ENH_GROUP * j;
                    for (unsigned k = 0; k < 8; ++k)
                        vw_detail_store(w, cx * 16 + (int32_t)((j & 1) * 8 + k), y,
                                        z + (int32_t)(j >> 1), p[ENH_GROUP - 9u + k] | (p[ENH_GROUP - 1u] >> k & 1u) << 8);
                }
                vox_refresh();
            }
#endif
        }
#ifdef VOX_MOB
        if (!ok || st.de_cursor == 32) pull_close();
        if (ok) w->filled[y & 7] |= (uint16_t)missing;
#else
        if (sys_close(fd)) ok = 0;
#endif
        if (!ok) {
            vs_detail_drop(cx, cz);
            vw_detail_clear(w, cx, cz);
        }
        return;
    }
#ifdef VOX_MOB
    pull_close();
#endif
}
#endif

/* What the window has of column cx, cz, from its file. */
__attribute__((noinline)) static int load(struct vw *w, int32_t cx, int32_t cz, uint8_t *buf
#ifdef VOX_MOB
                                           , int *shared
#endif
                                           )
{
    int i = cached_slot(cx, cz);
    if (i < 0) return 0;
#ifdef VOX_MOB
    unsigned rec = st.arena_pos[i], first = HEAD;
    int fd;
    if (rec && shared) {
        if (*shared == -2) {
            int a = sys_open(arena, O_RDONLY);
            if (a >= 0 && sys_lseek(a, 0, SEEK_END) < (int)(st.arena_count * ARENA_RECORD)) {
                sys_close(a);
                a = -1;
            }
            *shared = a >= 0 ? a : -1;
        }
        fd = *shared;
    } else fd = sys_open(rec ? arena : name((unsigned)i), O_RDONLY);
    if (fd < 0) return 0;
    unsigned header;
    if (rec) {
        first += (rec - 1u) * ARENA_RECORD;
        header = arena_seek(fd, rec) && sys_read(fd, buf, HEAD) == HEAD
               ? (unsigned)buf[0] | (unsigned)buf[1] << 8 | (unsigned)buf[2] << 16 : 0;
        if (header & (header - 1u)) header = 0;
    } else header = read_column(fd, buf);
    unsigned mask = header & 65535u, enhanced = 0, bytes = LAYER;
    int ok = mask && !(header >> 16);
#else
    unsigned first = HEAD;
    int fd = sys_open(name((unsigned)i), O_RDONLY);
    if (fd < 0) return 0;
#ifdef VOX_DETAIL
    unsigned header = read_column(fd, buf), mask = header & 65535u;
    unsigned enhanced = header >> 16, bytes = layer_size(enhanced);
    int ok = header != 0;
#else
    unsigned mask = 0, ok = sys_read(fd, buf, HEAD) == HEAD;
    unsigned bytes = LAYER;
    if (ok) {
        mask = (unsigned)buf[0] | (unsigned)buf[1] << 8;
        ok = mask && sys_lseek(fd, 0, SEEK_END) == (int)(HEAD + stored_sections(mask) * bytes * 16);
    }
    unsigned enhanced = 0;
#endif
#endif
    /* VW_H fits in at most two adjacent sections. Trim absent ends and
     * read the whole intersection in one run, even across a section seam. */
    _Static_assert(VW_H <= 16, "at most two sections");
    int y = w->yb, end = y + VW_H, touched = 0;
    if (!(mask >> (y >> 4) & 1)) y = (y | 15) + 1;
    if (!(mask >> ((end - 1) >> 4) & 1)) end = (end - 1) & ~15;
    if (ok && y < end) {
        unsigned preceding = mask & ((1u << (y >> 4)) - 1);
        int off = (int)(first + (stored_sections(preceding) * 16 + (unsigned)(y & 15)) * bytes);
        ok = sys_lseek(fd, off, SEEK_SET) == off;
        while (ok && y < end) {
            int two = !enhanced && y + 1 < end, n = two ? 2 * LAYER : LAYER;
#if defined(VOX_DETAIL) && !defined(VOX_MOB)
            ok = enhanced ? read_layer(fd, buf, 1) : sys_read(fd, buf, n) == n;
#else
            ok = sys_read(fd, buf, n) == n;
#endif
            if (!ok) break;
            touched = 1;
            vw_layer(w, cx, cz, y, buf, 0);
            if (two) vw_layer(w, cx, cz, y + 1, buf + LAYER, 0);
            y += 1 + two;
            vox_refresh();
        }
    }
#ifdef VOX_MOB
    if (!(rec && shared))
#endif
    if (sys_close(fd)) ok = 0;
    if (!ok && touched) vw_column(w, cx, cz, 1);     /* never leave half a terrain column */
    return ok;
}

#ifdef VOX_MOB
/* Private cache only: from initial create until successful close the slot's
 * exact identity is invisible. Startup always sweeps these names. */
static void discard_stage(void)
{
    if (st.fd >= 0) sys_close(st.fd);
    if (st.detail_fd >= 0) sys_close(st.detail_fd);
    st.fd = st.detail_fd = -1;
    if (st.arena_stage) st.arena_disabled = 1;
    else sys_unlink(name(st.stage_i));
    st.arena_stage = 0;
    sys_unlink(detail_name(st.stage_i));
    st.stage_live = 0;
}

void vs_flush(struct vw *w, uint8_t *buf)
{
    if ((!st.active || st.pending) && st.stage_live) discard_stage();
    if (st.pending_delete) {
        st.pending_delete = 0;
        for (unsigned i = 0; i < SLOTS; ++i) {
            if (st.key[i] != GONE) continue;
            if (st.pull_slot == i) pull_close();
            if (!st.arena_pos[i]) sys_unlink(name(i));
            st.arena_pos[i] = 0;
            sys_unlink(detail_name(i));
            st.key[i] = 0;
        }
    }
    if (!st.active) return;
    if (st.pending) {
        pull_close();
        st.pending = 0;
        st.stage_i = (uint8_t)slot(st.cx, st.cz);
        st.stage_live = 1;
        st.arena_stage = !st.arena_disabled && st.arena_count < ARENA_MAX &&
            stored_sections((unsigned)st.out[0] | (unsigned)st.out[1] << 8) == 1;
        if (st.arena_stage) {
            st.fd = sys_open(arena, O_WRONLY | O_CREAT | (st.arena_count ? O_APPEND : O_TRUNC));
            if (st.fd < 0) { st.arena_stage = 0; st.arena_disabled = 1; }
        }
        if (!st.arena_stage) st.fd = sys_open(name(st.stage_i), O_WRONLY | O_CREAT | O_TRUNC);
        if (st.fd < 0) st.lost = 1;
        st.detail_fd = !st.lost && st.de_plan
            ? sys_open(detail_name(st.stage_i), O_WRONLY | O_CREAT | O_TRUNC) : -1;
        st.detail_ok = st.detail_fd >= 0;
    }
    if (st.n >= LAYER || !st.left) {
        if (st.n && st.fd < 0 && !st.lost) {
            pull_close();
            st.fd = sys_open(st.arena_stage ? arena : name(st.stage_i), O_WRONLY | O_APPEND);
            if (st.fd < 0) st.lost = 1;
        }
        if (st.fd >= 0 && st.n && sys_write(st.fd, st.out, st.n) != st.n) st.lost = 1;
        st.n = 0;
    }
    if (st.detail_ok && (st.detail_used >= LAYER || !st.left)) {
        if (st.detail_used && st.detail_fd < 0) {
            pull_close();
            st.detail_fd = sys_open(detail_name(st.stage_i), O_WRONLY | O_APPEND);
        }
        if (st.detail_used && (st.detail_fd < 0 || sys_write(st.detail_fd, st.detail_buf, st.detail_used) != st.detail_used))
            st.detail_ok = 0;
        st.detail_used = 0;
    }
    if (st.left) return;
    st.active = 0;
    if (st.fd >= 0 && sys_close(st.fd)) st.lost = 1;
    if (st.detail_fd >= 0 && sys_close(st.detail_fd)) st.detail_ok = 0;
    st.fd = st.detail_fd = -1;
    if (st.lost) { discard_stage(); return; }
    st.stage_live = 0;
    unsigned i = st.stage_i;
    st.arena_pos[i] = st.arena_stage ? ++st.arena_count : 0;
    st.arena_stage = 0;
    if (!st.detail_ok && st.de_plan) {
        st.de_plan = 0;
        sys_unlink(detail_name(i));
    }
    st.key[i] = key(st.cx, st.cz) | (KEPT + st.de_plan) |
                (st.de_plan && st.de_stale ? BAD_DETAIL : 0);
    st.de_used += st.de_plan;
    if (st.moved) load(w, st.cx, st.cz, buf, NULL);
    if (st.de_plan && !st.de_stale && w && st.cx >= (w->dx >> 4) &&
        st.cx <= ((w->dx + 7) >> 4) && st.cz >= (w->dz >> 4) &&
        st.cz <= ((w->dz + 7) >> 4)) { vw_detail_forget(w, st.cx, st.cz); vs_detail_recenter(); }
}
#else
static int publish(void)
{
    unsigned i = slot(st.cx, st.cz);
#ifdef VOX_MOB
    if (st.pull_slot == i) pull_close();
#endif
    if (sys_rename(INCOMING(i), name(i))) return -1;
#ifdef VOX_MOB
    if (!st.detail_ok || sys_rename(detail_tmp, detail_name(i))) {
        if (charged(i)) sys_unlink(detail_name(i));
        if (st.de_plan) sys_unlink(detail_tmp);
        st.de_plan = 0;
    }
#endif
#ifdef VOX_DETAIL
    st.de_used -= charged(i);
    st.key[i] = key(st.cx, st.cz) | (KEPT + st.de_plan) |
                (st.de_plan && st.de_stale ? BAD_DETAIL : 0);
    st.de_used += st.de_plan;
#else
    st.key[i] = key(st.cx, st.cz);
#endif
    return 0;
}

void vs_flush(struct vw *w, uint8_t *buf)
{
    if (st.pending_delete) {
        st.pending_delete = 0;
        for (unsigned i = 0; i < SLOTS; ++i) {
            if (st.key[i] != GONE) continue;  /* a live tag may set bit zero */
            sys_unlink(name(i));
            st.key[i] = 0;
        }
    }
    if (!st.active || st.pending) {
#ifdef VOX_MOB
        if (st.pending) pull_close();
        if (st.fd >= 0) {
            if (sys_close(st.fd)) st.lost = 1;
            sys_unlink(INCOMING(st.stage_i));
        }
#else
        if (st.fd >= 0 && sys_close(st.fd)) st.lost = 1;
#endif
        st.fd = -1;
#ifdef VOX_MOB
        if (st.detail_fd >= 0) { sys_close(st.detail_fd); sys_unlink(detail_tmp); }
        st.detail_fd = -1;
        st.detail_ok = 0;
#endif
        st.pending = 0;
        if (st.active) {
#ifdef VOX_MOB
            st.stage_i = (uint8_t)slot(st.cx, st.cz);
#endif
            st.fd = sys_open(INCOMING(st.stage_i), O_WRONLY | O_CREAT | O_TRUNC);
            if (st.fd < 0) st.lost = 1;
#ifdef VOX_MOB
            if (!st.lost && st.de_plan)
                st.detail_fd = sys_open(detail_tmp, O_WRONLY | O_CREAT | O_TRUNC);
            st.detail_ok = st.detail_fd >= 0;
#endif
        }
    }
    if (st.active && (st.n >= LAYER || !st.left)) {
        if (st.fd >= 0 && st.n && sys_write(st.fd, st.out, st.n) != st.n) st.lost = 1;
        st.n = 0;
    }
#ifdef VOX_MOB
    if (st.active && st.detail_ok && (st.detail_used >= LAYER || !st.left)) {
        if (sys_write(st.detail_fd, st.detail_buf, st.detail_used) != st.detail_used) st.detail_ok = 0;
        st.detail_used = 0;
    }
#endif
    if (st.active && !st.left) {
        st.active = 0;
        if (st.fd >= 0 && sys_close(st.fd)) st.lost = 1;
        st.fd = -1;
#ifdef VOX_MOB
        if (st.detail_fd >= 0 && sys_close(st.detail_fd)) st.detail_ok = 0;
        st.detail_fd = -1;
#endif
        if (!st.lost && publish()) st.lost = 1;
#ifdef VOX_MOB
        if (st.lost && st.de_plan) sys_unlink(detail_tmp);
#endif
        if (st.lost) sys_unlink(INCOMING(st.stage_i));
        else {
            if (st.moved) load(w, st.cx, st.cz, buf);     /* window moved onto it meanwhile */
#ifdef VOX_DETAIL
            if (st.de_plan && !st.de_stale && w && st.cx >= (w->dx >> 4) &&
                st.cx <= ((w->dx + 7) >> 4) && st.cz >= (w->dz >> 4) && st.cz <= ((w->dz + 7) >> 4))
                vs_detail_recenter();                   /* a stationary eye can now use it too */
#endif
        }
    }
}

#endif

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
#ifdef VOX_MOB
    if (st.pull_slot == i) pull_close();
#endif
    const char *from = name(i);
#ifdef VOX_MOB
    unsigned rec = st.arena_pos[i];
    int in = sys_open(rec ? arena : from, O_RDONLY);
    if (in < 0) return 0;
    if (rec && !arena_seek(in, rec)) { sys_close(in); return 0; }
#else
    int in = sys_open(from, O_RDONLY);
    if (in < 0) return 0;
#endif
    int out = -1, ok = sys_read(in, buf, HEAD) == HEAD;
#ifdef VOX_DETAIL
#ifdef VOX_MOB
    unsigned enhanced = 0;
    ok = ok && !buf[2];
#else
    unsigned enhanced = ok ? buf[2] : 0;
    ok = ok && (!enhanced || enhanced == ENH_FORMAT);
#endif
    buf[2] = 0;       /* a dirty column is rewritten as coarse, never stale detail */
#endif
    unsigned mask = (unsigned)buf[0] | (unsigned)buf[1] << 8, now = mask;
#ifdef VOX_MOB
    if (rec && (!mask || (mask & (mask - 1u)))) ok = 0;
#endif
    for (int32_t y = w->yb; y < w->yb + VW_H; y += 16 - (y & 15)) now |= 1u << (y >> 4);
    if (ok) out = sys_open(REWRITE(i), O_WRONLY | O_CREAT | O_TRUNC);
    buf[0] = (uint8_t)now;
    buf[1] = (uint8_t)(now >> 8);
    ok = out >= 0 && sys_write(out, buf, HEAD) == HEAD;
    for (unsigned sy = 0; ok && sy < 16; ++sy) {
        if (!(now >> sy & 1)) continue;
#ifdef VOX_DETAIL
        int batch = enhanced ? 1 : 2, n = batch * LAYER;
        for (int32_t y = (int32_t)sy * 16; ok && y < (int32_t)sy * 16 + 16; y += batch) {
            if (mask >> sy & 1) ok = enhanced ? read_layer(in, buf, 1) : sys_read(in, buf, n) == n;
            else memset(buf, 0, (unsigned)n);
            vw_layer(w, cx, cz, y, buf, 1);
            if (batch == 2) vw_layer(w, cx, cz, y + 1, buf + LAYER, 1);
            ok = ok && sys_write(out, buf, n) == n;
            vox_refresh();
        }
#else
        for (int32_t y = (int32_t)sy * 16; ok && y < (int32_t)sy * 16 + 16; y += 2) {
            if (mask >> sy & 1) ok = sys_read(in, buf, 2 * LAYER) == 2 * LAYER;
            else memset(buf, 0, 2 * LAYER);
            vw_layer(w, cx, cz, y, buf, 1);
            vw_layer(w, cx, cz, y + 1, buf + LAYER, 1);
            ok = ok && sys_write(out, buf, 2 * LAYER) == 2 * LAYER;
        }
#endif
    }
    if (sys_close(in)) ok = 0;
    if (out >= 0 && sys_close(out)) ok = 0;
    if (ok) ok = !sys_rename(REWRITE(i), from);
#ifdef VOX_MOB
    if (ok) st.arena_pos[i] = 0;
#endif
#ifdef VOX_DETAIL
    if (ok) drop_detail(i);
#endif
    if (!ok && out >= 0) sys_unlink(REWRITE(i));
    return ok;
}

void vs_save(struct vw *w, uint8_t *buf)
{
#ifdef VOX_MOB
    if (st.dirty) { pull_close(); arena_pause(); }
#endif
    for (unsigned b = 0; b < 9; ++b) {
        if (!(st.dirty >> b & 1)) continue;
        int32_t cx = (w->ox >> 4) + (int32_t)(b / 3), cz = (w->oz >> 4) + (int32_t)(b % 3);
        /* The window is about to move: refuse to reload known-stale data if
         * the latest blocks cannot be saved. Do not cancel a replacement in flight. */
        int i = cached_slot(cx, cz);
        if (i >= 0 && !save(w, cx, cz, buf, (unsigned)i)) retire((unsigned)i);
    }
    st.dirty = 0;
}

int vs_load(struct vw *w, unsigned columns, uint8_t *buf, int32_t want_x, int32_t want_z, void (*between)(void))
{
#ifdef VOX_MOB
    int shared = -2;
#define LOAD(x, z) load(w, (x), (z), buf, &shared)
    pull_close();
#else
#define LOAD(x, z) load(w, (x), (z), buf)
#endif
    if (st.active) {
        st.moved = 1;
#ifdef VOX_MOB
        arena_pause();
#endif
    }
    unsigned feet = bit(w, want_x, want_z);
    int known = (columns & feet) && LOAD(want_x, want_z);
    columns &= ~feet;
    for (unsigned b = 0; columns; ++b, columns >>= 1) {
        if (!(columns & 1)) continue;
        int32_t cx = (w->ox >> 4) + (int32_t)(b / 3), cz = (w->oz >> 4) + (int32_t)(b % 3);
        if (bit(w, cx, cz)) {
            between();
            LOAD(cx, cz);
        }
    }
#ifdef VOX_MOB
    if (shared >= 0) sys_close(shared);
#endif
    return known;
}
