/* SPDX-License-Identifier: GPL-3.0-or-later */
/* vox's columns in flash (vox_store.h). */
#include "vox_store.h"
/* Uses the shared scratch page: only refresh after consuming its contents.
 * Never call from the protocol parser or midway through a scratch read. */
void vox_refresh(void);

#include "../lib/string.h"
#include "../lib/sys.h"
#include "vox_render.h"

#define HEAD 3
/* Each 8-cell group of a detail file has eight low code bytes, then one byte
 * for bit 8 of each cell. A four-row strip is 72 bytes. */
#define ENH_FORMAT 6u
#define ENH_GROUP 9u
#define ENH_STRIP (8u * ENH_GROUP)
#define ENH_LAYER (4u * ENH_STRIP)
/* Where the space for that lacks: runs of the groups with a shape in them.
 * A run is 2 bytes, groups - 1 (0 to 6) and from bit 3 its first group,
 * counted back from the column's last (0), then the groups. In either format
 * the blocks changed since follow, later ones over earlier ones, 4 bytes
 * each: 7 | the group y z x / 8 << 3, then x % 8 | code << 3. */
#define SPARSE_FORMAT 7u
#define CHANGED 7u
#define SPARSE_MAX (2 * 4064)            /* two flash blocks */
_Static_assert(VD_DETAIL_END <= 512, "detail code exceeds its on-flash width");
/* The two low coordinate triplets are in the 8x8 slot index, the others in
 * area[], whose index is in bits 6..7. Bits 0..4 of a live tag hold KEPT +
 * its charged flash blocks; bit 5 marks stale detail. Zero and GONE are
 * complete sentinel values, never live tags. */
#define CHARGE_MASK 31u
#define BAD_DETAIL 32u
#define TAG_MASK (BAD_DETAIL | CHARGE_MASK)
#define COLUMN_CHARGE(n) ((n) + ((n) + 1u) / 4u)
#define SPARSE (CHARGE_MASK - KEPT)      /* charge of a file in SPARSE_FORMAT; it counts as none */
/* 49 full coarse columns need roughly 980 KiB with 4 KiB blocks.
 * This leaves room for staging and metadata, but isn't a reservation. */
#define DETAIL_RESERVE (1120u * 1024u)
#define DETAIL_LIMIT 120u                  /* additional 4 KiB blocks: <= 480 KiB */
/* 8 by 8: the server keeps 7 by 7 columns in view (view distance 3, the
 * least it allows) and sends each once, so any 7 by 7 must fit without
 * collisions, or a column still needed later would be lost for good. */
#define SLOTS 64u
#define AREAS 4u                         /* any 7 by 7 columns are in at most so many 8 by 8 areas */
#define KEPT 2u                          /* key[]: the slot's file is this column */
#define GONE 1u                          /* key[]: its file, if any, is to be removed */
#define EMPTY (BAD_DETAIL | 1u)          /* key[]: this column, which has no blocks and no file */
#define LAYER 64
#define SECTION 1024
#define COARSE_PREFIX "/.nnvoxc"
/* Changes outside the window: slot << 18 | y << 10 | z << 6 | x << 2 | class.
 * Each takes at least 3 bytes on the wire (vs_room()). */
#define LATE_MAX 24u
#define LATE_FREE 8u                     /* at least so many free after vs_late() */
#define OUT_KEEP 48u                     /* coarse bytes kept for a larger write; a feed adds 16 */
#define ARENA_MAX 128u
#define ARENA_RECORD (HEAD + SECTION)
static const char arena[] = "/.nnvoxa";
static const char rewrite[] = COARSE_PREFIX "-q";
#define DETAIL_DIR "/.nnvoxd"
static char detail_path[] = DETAIL_DIR "/d00";
static const char *detail_name(unsigned i)
{
    detail_path[sizeof DETAIL_DIR + 1] = (char)('0' + (i >> 3));
    detail_path[sizeof DETAIL_DIR + 1 + 1u] = (char)('0' + (i & 7u));
    return detail_path;
}

static struct {
    int32_t cx, cz;                      /* the column coming (active) */
    uint32_t left;                       /* its blocks still to come */
    uint8_t active, pending, lost, moved, off, n;
    int8_t fd, detail_fd;                /* the files of the column being written, or -1 */
    uint8_t pending_delete;              /* skip the slot scan on ordinary network reads */
    uint16_t acc;
    /* Hot accounting fields fit Thumb short-offset loads before the table. */
    uint8_t nacc, de_plan, de_stale, de_cursor, de_limit, de_hi;
    uint16_t de_used;
    uint16_t dirty;                      /* the window's columns changed since loaded (its column mask) */
    uint32_t area[AREAS];                /* area_id() of the columns in key[] */
    uint8_t key[SLOTS];                  /* live area/tag, GONE, or 0; this connection and dimension */
    uint8_t out[OUT_KEEP + 16u];
    uint8_t de_acc[8];
    uint16_t pull_mask;
    int8_t pull_fd;
    uint8_t pull_slot;
    uint8_t de_run, sparse_max, note_n;  /* detail_buf's open run + 1; coarse blocks of a column that may have a sparse file */
    uint8_t detail_used, detail_ok, stage_i, stage_live;
    uint8_t arena_pos[SLOTS], arena_count, arena_disabled, arena_stage, late_n;
    uint8_t late[LATE_MAX][3];           /* little-endian: Vox has no RAM to spare */
} st;

/* The codes of one feed, from vs_column and vs_blocks to vs_flush. No picture
 * is drawn in between, so the mobs' boxes lend their memory. */
#define DETAIL_BUF (HEAD + 73u)
#define detail_buf ((uint8_t *)vw_mob_bounds)
_Static_assert(DETAIL_BUF <= sizeof vw_mob_bounds, "detail_buf");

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

static unsigned slot(int32_t cx, int32_t cz) { return ((unsigned)cx & 7u) * 8u + ((unsigned)cz & 7u); }
_Static_assert(COLUMN_CHARGE(16u) < SPARSE, "16 sections must fit in a cache tag");
static uint32_t area_id(int32_t cx, int32_t cz)
{
    /* Remaining 13+13 bits of the signed 16-bit protocol coordinates.
     * Together with slot(cx,cz), this is an exact identity, not a hash. */
    return (uint32_t)((uint16_t)cx >> 3) << 13 | (uint32_t)((uint16_t)cz >> 3);
}

static unsigned charged(unsigned i)
{
    unsigned n = st.key[i] & CHARGE_MASK;
    return n >= KEPT ? n - KEPT : 0;
}
static unsigned cost(unsigned charge) { return charge == SPARSE ? 0 : charge; }

/* Slot i's file: its number in octal. One buffer, good until the next call. */
static char path[] = COARSE_PREFIX "00";
__attribute__((noinline)) static const char *name(unsigned i)
{
    path[sizeof COARSE_PREFIX - 1] = (char)('0' + (i >> 3));
    path[sizeof COARSE_PREFIX] = (char)('0' + (i & 7u));
    return path;
}

static int cached_slot(int32_t cx, int32_t cz)
{
    unsigned i = slot(cx, cz);
    unsigned tag = st.key[i];
    return tag >= KEPT && st.area[tag >> 6] == area_id(cx, cz) ? (int)i : -1;
}

int vs_cached(int32_t cx, int32_t cz) { return cached_slot(cx, cz) >= 0; }

static uint32_t late(unsigned k)
{
    const uint8_t *b = st.late[k];
    return b[0] | (uint32_t)b[1] << 8 | (uint32_t)b[2] << 16;
}

static void drop_late(unsigned k) { memmove(st.late[k], st.late[--st.late_n], sizeof st.late[k]); }

static void forget_late(unsigned i)
{
    for (unsigned k = st.late_n; k--;)
        if (late(k) >> 18 == i) drop_late(k);
}

unsigned vs_room(void)
{
    unsigned n = LATE_MAX - st.late_n;
    /* The first may lack only its last byte. */
    return (n < LATE_FREE ? LATE_FREE : n) * 3u - 2u;
}

void vs_change(const struct vw *w, int32_t x, int32_t y, int32_t z, unsigned cls)
{
    int32_t cx = x >> 4, cz = z >> 4;
    int coming = st.active && cx == st.cx && cz == st.cz;
    if ((uint32_t)y >= 256 || (!coming && !vs_cached(cx, cz))) return;
    uint32_t e = slot(cx, cz) << 18 | (uint32_t)y << 10 | ((uint32_t)z & 15u) << 6 | ((uint32_t)x & 15u) << 2 | cls;
    unsigned k = 0;
    while (k < st.late_n && (late(k) ^ e) >> 2) ++k;
    if (k == st.late_n) {
        /* The window itself keeps what is in it, unless the column's file
         * is still to be loaded over it. */
        if (k == LATE_MAX || (!coming && (uint32_t)(y - w->yb) < VW_H &&
            ((uint32_t)(x - w->ox) | (uint32_t)(z - w->oz)) < VW_W)) return;
        ++st.late_n;
    }
    for (unsigned b = 0; b < 3; ++b, e >>= 8) st.late[k][b] = (uint8_t)e;
}

void vs_reset(void)
{
    /* Called from a parser callback: do not use file syscalls on its stack. */
    st.active = st.pending = 0;
    st.dirty = 0;
    st.pending_delete = 1;
    st.de_cursor = 0;
    st.de_used = 0;
    st.late_n = st.note_n = 0;
    memset(st.key, GONE, sizeof st.key);
}

void vs_init(void)
{
    struct nn_statfs fs;
    pull_close();
    memset(&st, 0, sizeof st);
    st.fd = -1;
    st.detail_fd = -1;
    sys_mkdir(DETAIL_DIR);
    int removed = sys_unlink(arena);
    if (removed && removed != SYS_ENOENT) st.arena_disabled = 1;
    sys_unlink(rewrite);
    vs_reset();                          /* marks every slot GONE, stored or not */
    vs_flush(0, 0);                      /* nothing active: it only removes them */
    /* Columns the server unloads are removed, so at most 7 by 7 are kept.
     * This is a cache admission check, not a space reservation. */
    st.off = sys_statfs("/", &fs) || fs.free_blocks * fs.block_size < 384u * 1024u;
    if (!st.off && fs.free_blocks * fs.block_size > DETAIL_RESERVE) {
        uint32_t n = (fs.free_blocks * fs.block_size - DETAIL_RESERVE) >> 12;
        st.de_limit = (uint8_t)(n < DETAIL_LIMIT ? n : DETAIL_LIMIT);
    }
    /* A block for each of 49 columns besides what they and those take. */
    uint32_t each = st.off ? 0 : (fs.free_blocks * fs.block_size / 4096u - 16u - st.de_limit) / 49u;
    st.sparse_max = (uint8_t)(each > 6 ? 5 : each ? each - 1u : 0);
}

static unsigned stored_sections(unsigned mask)
{
    unsigned n = 0;
    for (; mask; mask &= mask - 1) ++n;
    return n;
}

static void retire(unsigned i);
/* The area of column cx, cz: its place in area[], shifted for key[]. A new
 * one takes the place of one without columns. The server's view never needs
 * a fifth; should it come, the farthest area's columns are dropped. */
__attribute__((noinline)) static unsigned area(int32_t cx, int32_t cz)
{
    uint32_t id = area_id(cx, cz);
    unsigned k, used = 0, best = 0, far = 0;
    for (k = 0; k < AREAS; ++k)
        if (st.area[k] == id) return k << 6;
    for (unsigned i = 0; i < SLOTS; ++i)
        if (st.key[i] >= KEPT) used |= 1u << (st.key[i] >> 6);
    for (k = 0; k < AREAS; ++k) {
        int dx = (int16_t)((st.area[k] >> 13) - (id >> 13)), dz = (int16_t)((st.area[k] & 8191u) - (id & 8191u));
        unsigned d = used >> k & 1u ? (unsigned)(dx * dx) + (unsigned)(dz * dz) : ~0u;
        if (d > far) { far = d; best = k; }
    }
    for (unsigned i = 0; i < SLOTS; ++i)
        if (st.key[i] >= KEPT && st.key[i] >> 6 == best) retire(i);
    st.area[best] = id;
    return best << 6;
}

void vs_column(int32_t cx, int32_t cz, unsigned mask, int ground)
{
    if (!ground) return;
    vs_unload(cx, cz);                    /* old data for this column is superseded */
    if (st.off && mask) return;
    /* A previous, different full coordinate may still use this slot.
     * Don't permit any reader once its private path will be overwritten. */
    unsigned i = slot(cx, cz);
    if (st.key[i] >= KEPT) retire(i);
    if (!mask) {
        st.key[i] = (uint8_t)(area(cx, cz) | EMPTY);
        st.arena_pos[i] = 0;
        return;
    }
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
    unsigned n = stored_sections(mask);
    /* Independent companion's 4608*n+3 bytes, 4064 usable bytes per 4 KiB. */
    unsigned blocks = n + (n >> 3) + 1u + (n == 15u);
    /* vs_unload already refunded the old matching slot; vs_flush
     * unlinks it before opening the replacement. */
    st.de_plan = st.de_used + blocks <= st.de_limit ? (uint8_t)blocks : n / 4u + 1u <= st.sparse_max ? SPARSE : 0;
    st.de_stale = st.de_hi = st.de_run = 0;
    st.detail_used = HEAD;
    detail_buf[0] = st.out[0];
    detail_buf[1] = st.out[1];
    detail_buf[2] = st.de_plan == SPARSE ? SPARSE_FORMAT : ENH_FORMAT;
    st.out[2] = 0;
}

/* The 8 codes gathered, into detail_buf. */
static void put_group(void)
{
    unsigned used = st.detail_used;
    if (st.de_plan == SPARSE) {
        unsigned i = 0;
        while (i < 8 && !vw_is_shape(st.de_acc[i] | (st.de_hi >> i & 1u) << 8)) ++i;
        if (i == 8) { st.de_run = 0; return; }
        unsigned more = st.de_run && (detail_buf[st.de_run - 1u] & 7u) < CHANGED - 1u;
        if (used + ENH_GROUP + (more ? 0 : 2u) > DETAIL_BUF) { st.de_run = 0; return; }   /* seen as whole blocks */
        if (more) ++detail_buf[st.de_run - 1u];
        else {
            unsigned h = ((st.left - 1u) >> 3) << 3;
            st.de_run = (uint8_t)(used + 1u);
            detail_buf[used++] = (uint8_t)h;
            detail_buf[used++] = (uint8_t)(h >> 8);
        }
    } else if (used > DETAIL_BUF - ENH_GROUP) { st.detail_ok = 0; return; }
    for (unsigned i = 0; i < 8; ++i) detail_buf[used++] = st.de_acc[i];
    detail_buf[used++] = st.de_hi;
    st.detail_used = (uint8_t)used;
}

void vs_blocks(int32_t cx, int32_t cz, const uint8_t *le, unsigned count)
{
    if (!st.active || cx != st.cx || cz != st.cz) return;
    unsigned last = ~0u, cls = 0, code = 0;             /* most blocks are as the one before */
    for (; count && st.left; --count, le += 2, --st.left) {
        unsigned word = (unsigned)le[0] | (unsigned)le[1] << 8;
        if (word != last) {
            last = word;
            cls = vw_class(word);
            if (st.de_plan) code = vw_detail_code(word);
        }
        st.acc = (uint16_t)(st.acc | cls << st.nacc * 2);
        if (st.de_plan) {
            st.de_acc[st.nacc] = (uint8_t)code;
            st.de_hi |= (uint8_t)((code >> 8) << st.nacc);
        }
        if (++st.nacc < (st.de_plan ? 8u : 4u)) continue;
        if ((unsigned)st.n + (st.de_plan ? 2u : 1u) > sizeof st.out) st.lost = 1;
        else {
            st.out[st.n++] = (uint8_t)st.acc;
            if (st.de_plan) {
                st.out[st.n++] = (uint8_t)(st.acc >> 8);
                /* A join packet can contain blocks before vs_flush opens
                 * this column's companion. The buffered header is live. */
                if (st.pending || st.detail_ok) put_group();
            }
        }
        st.de_hi = 0;
        st.acc = st.nacc = 0;
    }
}

__attribute__((noinline)) static void drop_detail(unsigned i)
{
    unsigned n = charged(i);
    st.de_used -= cost(n);
    st.key[i] = (uint8_t)((st.key[i] & ~TAG_MASK) | KEPT);
    if (n) sys_unlink(detail_name(i));
}

static void retire(unsigned i)
{
    st.de_used -= cost(charged(i));
    st.key[i] = GONE;
    st.pending_delete = 1;
    forget_late(i);
}

void vs_unload(int32_t cx, int32_t cz)
{
    int i = cached_slot(cx, cz);
    if (i >= 0) retire((unsigned)i);
    if (st.active && cx == st.cx && cz == st.cz) {
        st.active = st.pending = 0;
        forget_late(slot(cx, cz));
    }
}

static unsigned layer_size(unsigned enhanced) { return enhanced ? ENH_LAYER : LAYER; }

__attribute__((noinline)) static unsigned read_column(int fd, uint8_t *buf)
{
    if (sys_read(fd, buf, HEAD) != HEAD) return 0;
    unsigned mask = (unsigned)buf[0] | (unsigned)buf[1] << 8, format = buf[2];
    if (!mask || (format && format != ENH_FORMAT && format != SPARSE_FORMAT)) return 0;
    int end = (int)(HEAD + stored_sections(mask) * layer_size(format) * 16), size = sys_lseek(fd, 0, SEEK_END);
    return size == end || (format && size > end) || format == SPARSE_FORMAT ? mask | (format << 16) : 0;
}

void vs_detail_drop(int32_t cx, int32_t cz)
{
    int i = cached_slot(cx, cz);
    if (i >= 0 && charged(i)) st.key[i] |= BAD_DETAIL;
    if (st.active && st.cx == cx && st.cz == cz) st.de_stale = 1;
}

void vs_detail_recenter(void) { st.de_cursor = 0; }

void vs_note(int32_t x, int32_t y, int32_t z, unsigned code)
{
    int32_t cx = x >> 4, cz = z >> 4;
    int i = cached_slot(cx, cz);
    if (st.active && st.cx == cx && st.cz == cz) st.de_stale = 1;
    if (i < 0 || !charged(i) || (st.key[i] & BAD_DETAIL) || (uint32_t)y >= 256) return;
    if (st.note_n == VR_SPARE) { vs_detail_drop(cx, cz); return; }
    vr_spare()[st.note_n++] = (uint32_t)i << 25 | code << 16 | (uint32_t)y << 8 | ((uint32_t)z & 15u) << 4 | ((uint32_t)x & 15u);
}

/* The changes noted, at the end of their columns' detail files. */
__attribute__((noinline)) static void write_notes(void)
{
    uint32_t *q = vr_spare();
    pull_close();
    arena_pause();
    for (unsigned k = 0; k < st.note_n; ++k) {
        if (q[k] >> 31) continue;                        /* written with another */
        unsigned i = q[k] >> 25, n = charged(i);
        if (!n || (st.key[i] & BAD_DETAIL)) continue;
        int fd = sys_open(detail_name(i), O_WRONLY | O_APPEND), ok = fd >= 0;
        for (unsigned j = k; j < st.note_n; ++j) {
            uint32_t e = q[j];
            if (e >> 25 != i) continue;
            q[j] = ~0u;
            e = (e & 0xffffu) | CHANGED | (e & 7u) << 16 | (e >> 16 & 511u) << 19;
            ok = ok && sys_write(fd, &e, 4) == 4;
        }
        /* A block more than it was given, and no further. */
        if (ok && sys_lseek(fd, 0, SEEK_END) > (n == SPARSE ? SPARSE_MAX : (int)(n + 1u) * 4064)) ok = 0;
        if (fd >= 0 && sys_close(fd)) ok = 0;
        if (!ok) st.key[i] |= BAD_DETAIL;
    }
    st.note_n = 0;
}

/* The runs and the changed blocks of FD from OFF on, into the near window. */
__attribute__((noinline)) static int pull_records(struct vw *w, int fd, int32_t cx, int32_t cz, unsigned mask,
                                                  int off, uint8_t *buf)
{
    unsigned total = stored_sections(mask) * 512u;
    for (;;) {
        if (sys_lseek(fd, off, SEEK_SET) != off) return 0;
        int n = sys_read(fd, buf, 128), p = 0;
        if (n < 0) return 0;
        while (p + 2 <= n) {
            const uint8_t *r = buf + p;
            unsigned h = (unsigned)r[0] | (unsigned)r[1] << 8, k = h & 7u, g = h >> 3;
            int len = k == CHANGED ? 4 : (int)(2u + ENH_GROUP * (k + 1u));
            if (p + len > n) break;
            p += len;
            r += 2;
            if (k == CHANGED) {
                unsigned e = (unsigned)r[0] | (unsigned)r[1] << 8;
                vw_detail_store(w, cx * 16 + (int32_t)((g & 1u) * 8u + (e & 7u)), (int32_t)(g >> 5),
                                cz * 16 + (int32_t)(g >> 1 & 15u), e >> 3);
                continue;
            }
            if (g >= total || g < k) return 0;
            for (g = total - 1u - g;; ++g, r += ENH_GROUP) {
                unsigned m = mask;
                for (unsigned s = g >> 9; s; --s) m &= m - 1u;
                int32_t y = (int32_t)(stored_sections((m & -m) - 1u) * 16u + (g >> 5 & 15u));
                for (unsigned j = 0; j < 8; ++j)
                    vw_detail_store(w, cx * 16 + (int32_t)((g & 1u) * 8u + j), y, cz * 16 + (int32_t)(g >> 1 & 15u),
                                    r[j] | (r[8] >> j & 1u) << 8);
                if (!k--) break;
            }
        }
        if (n < 128) return p == n;
        off += p;
        vox_refresh();
    }
}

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

/* Backfill one vertical layer of one nearby cached column per call. Skip
 * missing columns/layers, and don't ever do this from a ray or parser. */
__attribute__((noinline))
void vs_detail_pull(struct vw *w, uint8_t *buf)
{
    if (st.fd >= 0 && st.detail_fd >= 0) return;
    while (st.de_cursor < 32) {
        unsigned q = st.de_cursor++;
        unsigned c = q >> 1;
        int32_t cx = (w->dx >> 4) + (int32_t)(c & 1), cz = (w->dz >> 4) + (int32_t)(c >> 1 & 1);
        int32_t y = w->dy + (int32_t)(((q >> 3) * 2u + (q & 1u) + 1u) & 7u);
        if ((uint32_t)y >= 256 || cx * 16 >= w->dx + 8 || cz * 16 >= w->dz + 8) continue;
        int i = cached_slot(cx, cz);
        if (i < 0 || !charged(i) || (st.key[i] & BAD_DETAIL)) continue;
        unsigned missing = vw_detail_footprints(w, cx, cz) & ~w->filled[y & 7];
        if (!missing) continue;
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
            if ((h >> 16) != (charged((unsigned)i) == SPARSE ? SPARSE_FORMAT : ENH_FORMAT)) {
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
        /* Invalidate the column's detail before rendering if the read fails. */
        int ok = 1, sparse = charged((unsigned)i) == SPARSE;
        if (!sparse && (mask & bit)) {
            unsigned layer = 16u * stored_sections(mask & (bit - 1)) + (unsigned)(y & 15);
            int off = (int)(HEAD + layer * ENH_LAYER);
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
        }
        ok = ok && pull_records(w, fd, cx, cz, mask, (int)(HEAD + (sparse ? 0 : stored_sections(mask) * 16u * ENH_LAYER)), buf);
        if (!ok || st.de_cursor == 32) pull_close();
        if (ok) w->filled[y & 7] |= (uint16_t)missing;
        if (ok && sparse)                                /* all its layers at once */
            for (unsigned k = 0; k < 8; ++k) w->filled[k] |= (uint16_t)vw_detail_footprints(w, cx, cz);
        if (!ok) {
            vs_detail_drop(cx, cz);
            vw_detail_clear(w, cx, cz);
        }
        return;
    }
    pull_close();
}

/* The late changes the window now covers move into it (and, being dirty,
 * into the file when it moves on). */
__attribute__((noinline)) static void apply_late(struct vw *w, int32_t cx, int32_t cz, unsigned i)
{
    for (unsigned k = st.late_n; k--;) {
        uint32_t e = late(k);
        int32_t x = cx * 16 + (int32_t)(e >> 2 & 15), y = (int32_t)(e >> 10 & 255), z = cz * 16 + (int32_t)(e >> 6 & 15);
        if (e >> 18 != i || (uint32_t)(y - w->yb) >= VW_H ||
            ((uint32_t)(x - w->ox) | (uint32_t)(z - w->oz)) >= VW_W) continue;
        vw_set(w, x, y, z, e & 3u);
        vs_dirty(w, x, z);
        drop_late(k);
    }
}

/* What the window has of column cx, cz, from its file. */
__attribute__((noinline)) static int load(struct vw *w, int32_t cx, int32_t cz, uint8_t *buf, int *shared)
{
    int i = cached_slot(cx, cz);
    if (i < 0) return 0;
    if ((st.key[i] & TAG_MASK) == EMPTY) { apply_late(w, cx, cz, (unsigned)i); return 1; }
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
    unsigned mask = header & 65535u;
    int ok = mask && !(header >> 16);
    /* VW_H fits in at most two adjacent sections. Trim absent ends and
     * read the whole intersection in one run, even across a section seam. */
    _Static_assert(VW_H <= 16, "at most two sections");
    int y = w->yb, end = y + VW_H, touched = 0;
    if (!(mask >> (y >> 4) & 1)) y = (y | 15) + 1;
    if (!(mask >> ((end - 1) >> 4) & 1)) end = (end - 1) & ~15;
    if (ok && y < end) {
        unsigned preceding = mask & ((1u << (y >> 4)) - 1);
        int off = (int)(first + (stored_sections(preceding) * 16 + (unsigned)(y & 15)) * LAYER);
        ok = sys_lseek(fd, off, SEEK_SET) == off;
        while (ok && y < end) {
            int two = y + 1 < end, n = two ? 2 * LAYER : LAYER;
            ok = sys_read(fd, buf, n) == n;
            if (!ok) break;
            touched = 1;
            vw_layer(w, cx, cz, y, buf, 0);
            if (two) vw_layer(w, cx, cz, y + 1, buf + LAYER, 0);
            y += 1 + two;
            vox_refresh();
        }
    }
    if (!(rec && shared) && sys_close(fd)) ok = 0;
    if (!ok && touched) vw_column(w, cx, cz, 1);     /* never leave half a terrain column */
    if (ok) apply_late(w, cx, cz, (unsigned)i);
    return ok;
}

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
            st.fd = (int8_t)sys_open(arena, O_WRONLY | O_CREAT | (st.arena_count ? O_APPEND : O_TRUNC));
            if (st.fd < 0) { st.arena_stage = 0; st.arena_disabled = 1; }
        }
        if (!st.arena_stage) st.fd = (int8_t)sys_open(name(st.stage_i), O_WRONLY | O_CREAT | O_TRUNC);
        if (st.fd < 0) st.lost = 1;
        st.detail_fd = (int8_t)(!st.lost && st.de_plan
            ? sys_open(detail_name(st.stage_i), O_WRONLY | O_CREAT | O_TRUNC) : -1);
        st.detail_ok = st.detail_fd >= 0;
    }
    if (st.n >= OUT_KEEP || !st.left) {
        if (st.n && st.fd < 0 && !st.lost) {
            pull_close();
            st.fd = (int8_t)sys_open(st.arena_stage ? arena : name(st.stage_i), O_WRONLY | O_APPEND);
            if (st.fd < 0) st.lost = 1;
        }
        if (st.fd >= 0 && st.n && sys_write(st.fd, st.out, st.n) != st.n) st.lost = 1;
        st.n = 0;
    }
    if (st.detail_ok && st.detail_used) {   /* a full feed makes 72 bytes: nothing to gather */
        if (st.detail_fd < 0) {
            pull_close();
            st.detail_fd = (int8_t)sys_open(detail_name(st.stage_i), O_WRONLY | O_APPEND);
        }
        if (st.detail_fd < 0 || sys_write(st.detail_fd, detail_buf, st.detail_used) != st.detail_used ||
            (st.de_plan == SPARSE && sys_lseek(st.detail_fd, 0, SEEK_END) > SPARSE_MAX))
            st.detail_ok = 0;
        st.detail_used = st.de_run = 0;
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
    st.key[i] = (uint8_t)(area(st.cx, st.cz) | (KEPT + st.de_plan) |
                          (st.de_plan && st.de_stale ? BAD_DETAIL : 0));
    st.de_used += cost(st.de_plan);
    if (st.moved) load(w, st.cx, st.cz, buf, NULL);
    if (st.de_plan && !st.de_stale && w && st.cx >= (w->dx >> 4) &&
        st.cx <= ((w->dx + 7) >> 4) && st.cz >= (w->dz >> 4) &&
        st.cz <= ((w->dz + 7) >> 4)) { vw_detail_forget(w, st.cx, st.cz); vs_detail_recenter(); }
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
 * anyway), and the late changes. Sections either has blocks in are added if
 * the file lacks them. */
__attribute__((noinline)) static int save(struct vw *w, int32_t cx, int32_t cz, uint8_t *buf, unsigned i)
{
    if (st.pull_slot == i) pull_close();
    const char *from = name(i);
    unsigned rec = st.arena_pos[i];
    int in = -1, out = -1, ok = 1;
    if ((st.key[i] & TAG_MASK) == EMPTY) memset(buf, 0, HEAD);
    else {
        in = sys_open(rec ? arena : from, O_RDONLY);
        if (in < 0) return 0;
        if (rec && !arena_seek(in, rec)) { sys_close(in); return 0; }
        ok = sys_read(in, buf, HEAD) == HEAD;
        ok = ok && !buf[2];
    }
    buf[2] = 0;       /* a dirty column is rewritten as coarse, never stale detail */
    unsigned mask = (unsigned)buf[0] | (unsigned)buf[1] << 8, now = mask;
    if (rec && (!mask || (mask & (mask - 1u)))) ok = 0;
    if (bit(w, cx, cz))
        for (int32_t y = w->yb; y < w->yb + VW_H; y += 16 - (y & 15)) now |= 1u << (y >> 4);
    for (unsigned k = 0; k < st.late_n; ++k)
        if (late(k) >> 18 == i && (late(k) & 3u)) now |= 1u << (late(k) >> 14 & 15u);
    if (ok) out = sys_open(rewrite, O_WRONLY | O_CREAT | O_TRUNC);
    buf[0] = (uint8_t)now;
    buf[1] = (uint8_t)(now >> 8);
    ok = out >= 0 && sys_write(out, buf, HEAD) == HEAD;
    for (unsigned sy = 0; ok && sy < 16; ++sy) {
        if (!(now >> sy & 1)) continue;
        int n = 2 * LAYER;
        for (int32_t y = (int32_t)sy * 16; ok && y < (int32_t)sy * 16 + 16; y += 2) {
            if (mask >> sy & 1) ok = sys_read(in, buf, n) == n;
            else memset(buf, 0, (unsigned)n);
            vw_layer(w, cx, cz, y, buf, 1);
            vw_layer(w, cx, cz, y + 1, buf + LAYER, 1);
            for (unsigned k = 0; k < st.late_n; ++k) {
                uint32_t e = late(k);
                if (e >> 18 != i || (e >> 11 & 127u) != (uint32_t)y >> 1) continue;
                uint8_t *c = buf + (e >> 4 & 127u);
                unsigned s = (e >> 2 & 3u) * 2u;
                *c = (uint8_t)((*c & ~(3u << s)) | (e & 3u) << s);
            }
            ok = ok && sys_write(out, buf, n) == n;
            vox_refresh();
        }
    }
    if (in >= 0 && sys_close(in)) ok = 0;
    if (out >= 0 && sys_close(out)) ok = 0;
    if (ok) ok = !sys_rename(rewrite, from);
    if (ok) st.arena_pos[i] = 0;
    if (ok) {
        if (st.key[i] & BAD_DETAIL) drop_detail(i);     /* an EMPTY one becomes KEPT too */
        forget_late(i);
    }
    if (!ok && out >= 0) sys_unlink(rewrite);
    return ok;
}

void vs_save(struct vw *w, uint8_t *buf)
{
    if (st.dirty) { pull_close(); arena_pause(); }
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

/* Write the changes noted, and make room for LATE_FREE more late ones. */
void vs_late(struct vw *w, uint8_t *buf)
{
    if (st.note_n) write_notes();
    for (unsigned k = 0; k < st.late_n && st.late_n > LATE_MAX - LATE_FREE;) {
        unsigned i = late(k) >> 18;
        if (st.key[i] < KEPT) { ++k; continue; }               /* still coming */
        pull_close();
        arena_pause();
        uint32_t id = st.area[st.key[i] >> 6];
        int32_t cx = (int16_t)((id >> 13) << 3 | i >> 3), cz = (int16_t)((id & 8191u) << 3 | (i & 7u));
        if (!save(w, cx, cz, buf, i)) forget_late(i);    /* an old block, rather than no column */
        k = 0;
    }
}

int vs_load(struct vw *w, unsigned columns, uint8_t *buf, int32_t want_x, int32_t want_z, void (*between)(void))
{
    int shared = -2;
#define LOAD(x, z) load(w, (x), (z), buf, &shared)
    pull_close();
    if (st.active) {
        st.moved = 1;
        arena_pause();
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
    if (shared >= 0) sys_close(shared);
    return known;
}
