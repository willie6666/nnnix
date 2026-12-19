/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "check.h"
#include <string.h>
#include "../../bin/vox_store.h"
#include "../../lib/sys.h"

#ifdef VOX_DETAIL
#define DIR "/home/.vox-detail/"
#define TEST_FILE_SIZE (3u + 3u * 16u * 352u)
#else
#define DIR "/home/.vox-v2/"
#define TEST_FILE_SIZE 1026u
#endif
static struct file { uint8_t bytes[TEST_FILE_SIZE]; unsigned size, at; int present; } files[66];
#define IN 64
#define OUT 65
static int fail_read, fail_rename, low_space;
static unsigned rename_calls, reads, read_bytes, free_blocks = 300;

static int path_id(const char *path)
{
    if (strncmp(path, DIR, sizeof DIR - 1)) return -1;
    path += sizeof DIR - 1;
    if (!strcmp(path, "rx")) return IN;
    if (!strcmp(path, "new")) return OUT;
    if (path[0] < '0' || path[0] >= '0' + IN || path[1]) return -1;   /* '0' to 'o' */
    return path[0] - '0';
}

intptr_t host_syscall(int n, intptr_t a, intptr_t b, intptr_t c)
{
    struct file *f = a >= 3 && a < 3 + (intptr_t)(sizeof files / sizeof *files) ? &files[a - 3] : 0;
    switch (n) {
    case SYS_MKDIR: return 0;
    case SYS_STATFS:
        *(struct nn_statfs *)b = (struct nn_statfs){ 4096, 480, low_space ? 8 : free_blocks };
        return 0;
    case SYS_OPEN: {
        int i = path_id((const char *)a);
        if (i < 0) return SYS_ENOENT;
        f = &files[i];
        if ((b & O_ACCMODE) == O_WRONLY && b & O_CREAT) {
            f->size = 0;
            f->present = 1;
        }
        if (!f->present) return SYS_ENOENT;
        f->at = 0;
        return i + 3;
    }
    case SYS_LSEEK:
        f->at = (c == SEEK_END ? f->size : c == SEEK_CUR ? f->at : 0) + (unsigned)b;
        return f->at;
    case SYS_READ: {
        if (fail_read && f->at > 0 && !--fail_read) return SYS_EIO;
        unsigned k = f->size - f->at;
        if (k > (unsigned)c) k = (unsigned)c;
        memcpy((void *)b, f->bytes + f->at, k);
        f->at += k;
        ++reads;
        read_bytes += k;
        return k;
    }
    case SYS_WRITE:
        if (!f || !f->present || f->at + (unsigned)c > sizeof f->bytes) return SYS_EIO;
        memcpy(f->bytes + f->at, (const void *)b, (size_t)c);
        f->at += (unsigned)c;
        f->size = f->at;
        return c;
    case SYS_CLOSE: return 0;
    case SYS_RENAME: {
        int src = path_id((const char *)a), dst = path_id((const char *)b);
        if (src < IN || dst < 0 || dst >= IN) return SYS_EIO;
        ++rename_calls;
        if (fail_rename || !files[src].present) return SYS_EIO;
        files[dst] = files[src];
        files[src].present = 0;
        return 0;
    }
    case SYS_UNLINK: {
        int i = path_id((const char *)a);
        CHECK(i >= 0);
        if (i < 0 || !files[i].present) return SYS_ENOENT;
        files[i].present = 0;
        return 0;
    }
    default:
        CHECK(0);
        return SYS_EINVAL;
    }
}

static void receive(struct vw *w, uint8_t *buf, int cx, int cz, unsigned count)
{
    uint8_t blocks[128];                        /* one section of stone */
    for (unsigned i = 0; i < sizeof blocks; i += 2) { blocks[i] = 16; blocks[i + 1] = 0; }
    vs_column(cx, cz, 1, 1);
    vs_flush(w, buf);
    for (unsigned i = 0; i < count; i += 64) {
        vs_blocks(cx, cz, blocks, 64);
        vs_flush(w, buf);
    }
}

#ifdef VOX_DETAIL
static unsigned mixed_word(unsigned i)
{
    static const unsigned types[] = {60u << 4, 1u << 4, 8u << 4, 0};
    unsigned x = i & 15, z = i >> 4 & 15, y = i >> 8 & 15;
    return types[(x + x / 4 + 3 * z + y) & 3];
}

static void mixed_column(struct vw *w, uint8_t buf[128], unsigned mask)
{
    uint8_t words[128];
    unsigned cells = (mask == 5 ? 2 : 3) * 4096u;
    vs_column(0, 0, mask, 1);
    vs_flush(w, buf);
    /* Split detail groups, then let 63 bytes accumulate before a full
     * 64-cell feed straddles a layer. It adds 72 detail + 64 coarse bytes. */
    for (unsigned i = 0; i < cells;) {
        unsigned count = i == 0 ? 47 : i == 175 ? 56 : 64;
        if (count > cells - i) count = cells - i;
        for (unsigned j = 0; j < count; ++j) {
            unsigned word = mixed_word(i + j);
            words[2 * j] = (uint8_t)word;
            words[2 * j + 1] = (uint8_t)(word >> 8);
        }
        vs_blocks(0, 0, words, count);
        vs_flush(w, buf);
        i += count;
    }
}

static void check_detail_format(void)
{
    struct vw w = {0};
    uint8_t buf[128];
    vw_reset(&w, 8, 38, 8);                 /* section 2, after a gap in the mask */
    vw_detail_move(&w, 8, 38, 8, 1);
    vs_init();
    mixed_column(&w, buf, 5);
    CHECK(files[0].present);
    CHECK_EQ_INT(files[0].size, 3 + 2 * 16 * 352);
    CHECK_EQ_INT(files[0].bytes[2], 4);
    reads = read_bytes = 0;
    CHECK(vs_load(&w, VW_ALL, buf, 0, 0));
    CHECK_EQ_INT(reads, 1 + VW_H);          /* one header and one coarse slice per layer */
    CHECK_EQ_INT(read_bytes, 3 + VW_H * 64);
    for (unsigned z = 0; z < 16; ++z)
        for (unsigned x = 0; x < 16; ++x)
            CHECK_EQ_INT(vw_get(&w, x, 38, z), vw_class(mixed_word(6 * 256 + 16 * z + x)));
    CHECK(vw_get(&w, 8, w.yb, 8) != VW_AIR);
    fail_read = 2;                         /* second coarse layer read fails */
    CHECK(!vs_load(&w, VW_ALL, buf, 0, 0));
    CHECK_EQ_INT(vw_get(&w, 8, w.yb, 8), VW_AIR);
    CHECK(vs_load(&w, VW_ALL, buf, 0, 0));
    unsigned farmland = vw_detail_code(60u << 4);
    CHECK(farmland > 255);
    vs_detail_recenter();
    for (unsigned i = 0; i < 32; ++i) vs_detail_pull(&w, buf);
    for (int32_t y = w.dy; y < w.dy + 8; ++y)
        for (int32_t z = w.dz; z < w.dz + 8; ++z)
            for (int32_t x = w.dx; x < w.dx + 8; ++x)
                CHECK_EQ_INT(vw_detail_at(&w, x, y, z),
                             vw_detail_code(mixed_word((unsigned)((y & 15) * 256 + z * 16 + x))));

    /* A retired format or damaged detail read cannot resurrect a tile. */
    files[0].bytes[2] = 3;
    CHECK(!vs_load(&w, VW_ALL, buf, 0, 0));
    vs_detail_recenter();
    vs_detail_pull(&w, buf);
    for (int32_t y = w.dy; y < w.dy + 8; ++y)
        for (int32_t z = w.dz; z < w.dz + 8; ++z)
            for (int32_t x = w.dx; x < w.dx + 8; ++x)
                CHECK_EQ_INT(vw_detail_at(&w, x, y, z), 0);

    /* Refreshing the same column at the limit can reuse its allocation.
     * Repeat the refresh while not looking at the column, then move back. */
    free_blocks = 290;                       /* reserve 288 + two extra blocks */
    vs_init();
    mixed_column(&w, buf, 5);
    CHECK_EQ_INT(files[0].bytes[2], 4);
    vw_reset(&w, 300, 38, 300);
    mixed_column(&w, buf, 5);
    CHECK_EQ_INT(files[0].size, 3 + 2 * 16 * 352);
    CHECK_EQ_INT(files[0].bytes[2], 4);
    vw_reset(&w, 8, 38, 8);
    CHECK(vs_load(&w, VW_ALL, buf, 0, 0));
    vw_detail_move(&w, 8, 38, 8, 1);
    vs_detail_recenter();
    for (unsigned i = 0; i < 32; ++i) vs_detail_pull(&w, buf);
    CHECK_EQ_INT(vw_detail_at(&w, 8, 38, 8), vw_detail_code(60u << 4));
    receive(&w, buf, 0, 1, 4096);
    CHECK_EQ_INT(files[1].size, 3 + 16 * 64);
    CHECK_EQ_INT(files[1].bytes[2], 0);

    /* A successful dirty save downgrades the enhanced entry to coarse.
     * Its old charge must be available even if it was marked stale. */
    vs_detail_drop(0, 0);
    vw_set(&w, 8, 38, 8, VW_LIGHT);
    vs_dirty(&w, 8, 8);
    reads = read_bytes = 0;
    vs_save(&w, buf);
    CHECK_EQ_INT(reads, 1 + 2 * 16);
    CHECK_EQ_INT(read_bytes, 3 + 2 * 16 * 64);
    CHECK_EQ_INT(files[0].bytes[2], 0);
    CHECK_EQ_INT(files[0].size, 3 + 2 * 16 * 64);
    vw_reset(&w, 8, 38, 8);
    CHECK(vs_load(&w, VW_ALL, buf, 0, 0));
    CHECK_EQ_INT(vw_get(&w, 8, 38, 8), VW_LIGHT);
    vw_reset(&w, 8, 6, 8);                /* the unmodified section survives writeback */
    CHECK(vs_load(&w, VW_ALL, buf, 0, 0));
    for (unsigned z = 0; z < 16; ++z)
        for (unsigned x = 0; x < 16; ++x)
            CHECK_EQ_INT(vw_get(&w, x, 6, z), vw_class(mixed_word(6 * 256 + 16 * z + x)));
    vw_reset(&w, 8, 38, 8);
    receive(&w, buf, 0, 1, 4096);
    CHECK_EQ_INT(files[1].bytes[2], 4);

    /* Three enhanced sections need four extra physical blocks, not three.
     * Below that budget, the same column still feeds the complete coarse cache. */
    free_blocks = 291;                       /* reserve 288 + three free blocks */
    vs_init();
    mixed_column(&w, buf, 7);
    CHECK(files[0].present);
    CHECK_EQ_INT(files[0].size, 3 + 3 * 16 * 64);
    CHECK_EQ_INT(files[0].bytes[2], 0);
    CHECK(vs_load(&w, VW_ALL, buf, 0, 0));
}
#endif

int main(void)
{
    struct vw w;
    uint8_t buf[128];
    vw_reset(&w, 8, 6, 8);
    vs_init();
    receive(&w, buf, 0, 0, 4096);
    CHECK(vs_load(&w, VW_ALL, buf, 0, 0));
    CHECK_EQ_INT(vw_get(&w, 8, 6, 8), VW_DARK);
    struct file *old = files;
    old->size--;
    CHECK(!vs_load(&w, VW_ALL, buf, 0, 0));
    old->size++;
    fail_read = 1;
    CHECK(!vs_load(&w, VW_ALL, buf, 0, 0));
    fail_read = 0;

    vw_set(&w, 8, 6, 8, VW_AIR);
    vs_dirty(&w, 8, 8);
    vs_save(&w, buf);
    CHECK(vs_load(&w, VW_ALL, buf, 0, 0));
    CHECK_EQ_INT(vw_get(&w, 8, 6, 8), VW_AIR);

    vw_set(&w, 8, 6, 8, VW_LIGHT);
    vs_dirty(&w, 8, 8);
    fail_rename = 1;
    vs_save(&w, buf);
    CHECK(old->present && !files[OUT].present);
    CHECK(!vs_load(&w, VW_ALL, buf, 0, 0));           /* never resurrect stale blocks */
    CHECK_EQ_INT(vw_get(&w, 8, 6, 8), VW_LIGHT);

    fail_rename = 0;
    receive(&w, buf, 0, 0, 4096);
    CHECK(vs_load(&w, VW_ALL, buf, 0, 0));
    receive(&w, buf, 0, 0, 64);
    CHECK(!old->present && files[IN].present);      /* the superseded file goes */
    CHECK(!vs_load(&w, VW_ALL, buf, 0, 0));           /* refreshing a known column */
    vs_reset();                                     /* change dimension mid-flight */
    vs_flush(&w, buf);
    CHECK(!vs_load(&w, VW_ALL, buf, 0, 0));
    receive(&w, buf, 0, 0, 4096);
    CHECK(vs_load(&w, VW_ALL, buf, 0, 0));
    vs_unload(8, 0);                                 /* aliases slot 0, but not its identity */
    CHECK(vs_load(&w, VW_ALL, buf, 0, 0));
    receive(&w, buf, 4, 0, 4096);                    /* 4 apart: no longer the same slot */
    CHECK(vs_load(&w, VW_ALL, buf, 0, 0));
    receive(&w, buf, 8, 0, 4096);
    CHECK(!vs_load(&w, VW_ALL, buf, 0, 0));
    vw_reset(&w, 136, 6, 8);
    CHECK(vs_load(&w, VW_ALL, buf, 8, 0));
    /* After a long teleport the old column may still be cached. A
     * matching slot is not evidence that the destination is ready. */
    int far = 8 + 1024;
    vw_reset(&w, far * 16 + 8, 6, 8);
    CHECK(!vs_load(&w, VW_ALL, buf, far, 0));
    CHECK_EQ_INT(vw_get(&w, far * 16 + 8, 6, 8), VW_AIR);
    vw_reset(&w, 136, 6, -1024 * 16 + 8);
    CHECK(!vs_load(&w, VW_ALL, buf, 8, -1024));
    /* A late leave notification from either view must not evict the other. */
    vs_unload(far, 0);
    vw_reset(&w, 136, 6, 8);
    CHECK(vs_load(&w, VW_ALL, buf, 8, 0));
    receive(&w, buf, far, 0, 4096);
    vs_unload(8, 0);
    vw_reset(&w, far * 16 + 8, 6, 8);
    CHECK(vs_load(&w, VW_ALL, buf, far, 0));
    vs_unload(far, 0);
    CHECK(!vs_load(&w, VW_ALL, buf, far, 0));
    vs_flush(&w, buf);
    CHECK(!files[0].present);

    /* These signed 16-bit extremes have the same two low triplets.
     * A late unload for *either* coordinate must not remove the other. */
    const int edge[][2] = { { -32768, 32767 }, { 32760, -1 }, { -8, -32761 }, { 0, 7 } };
    for (unsigned k = 0; k < sizeof edge / sizeof *edge; ++k) {
        int x = edge[k][0], z = edge[k][1];
        vw_reset(&w, x * 16 + 8, 6, z * 16 + 8);
        receive(&w, buf, x, z, 4096);
        for (unsigned j = 0; j < sizeof edge / sizeof *edge; ++j) {
            if (j == k) continue;
            vw_reset(&w, edge[j][0] * 16 + 8, 6, edge[j][1] * 16 + 8);
            CHECK(!vs_load(&w, VW_ALL, buf, edge[j][0], edge[j][1]));
            vs_unload(edge[j][0], edge[j][1]);
        }
        vw_reset(&w, x * 16 + 8, 6, z * 16 + 8);
        CHECK(vs_load(&w, VW_ALL, buf, x, z));
    }

    /* Last published (0,7) remains live. Toggle each of the thirteen
     * stored coordinate bits on one axis at a time, preserving the slot.
     * A missing bit would make that late unload discard our column. */
    for (unsigned b = 3; b < 16; ++b) {
        int delta = b == 15 ? -32768 : 1 << b;
        vs_unload(delta, 7);
        vs_unload(0, 7 + delta);
        CHECK(vs_load(&w, VW_ALL, buf, 0, 7));
    }

    /* The server's 7 by 7 view, nearest first or not: every column stays. */
    vs_reset();
    vs_flush(&w, buf);
    for (int z = 3; z >= -3; --z)
        for (int x = -3; x <= 3; ++x) receive(&w, buf, x, z, 4096);
    unsigned stored = 0;
    for (unsigned i = 0; i < IN; ++i) stored += files[i].present;
    CHECK_EQ_INT(stored, 49);
    CHECK(!files[IN].present && !files[OUT].present);
    for (int z = -1; z <= 1; ++z)
        for (int x = -1; x <= 1; ++x) {
            vw_reset(&w, x * 16 + 8, 6, z * 16 + 8);
            CHECK(vs_load(&w, VW_ALL, buf, x, z));
        }
    vw_reset(&w, 3 * 16 + 8, 6, -3 * 16 + 8);
    CHECK(vs_load(&w, VW_ALL, buf, 3, -3));
    vs_unload(3, -3);                                /* out of view: its file goes */
    vs_flush(&w, buf);
    CHECK(!files[3 * 8 + 5].present);
    CHECK(!vs_load(&w, VW_ALL, buf, 3, -3));
    vs_reset();                                     /* a new dimension removes the rest */
    vs_flush(&w, buf);
    stored = 0;
    for (unsigned i = 0; i < IN; ++i) stored += files[i].present;
    CHECK_EQ_INT(stored, 0);
#ifdef VOX_DETAIL
    check_detail_format();
#endif
    low_space = 1;
    vs_init();
    unsigned before = rename_calls;
    receive(&w, buf, 4, 0, 4096);
    CHECK_EQ_INT(rename_calls, before);
    CHECK(!vs_load(&w, VW_ALL, buf, 4, 0));
#ifdef VOX_DETAIL
    return check_summary("test_vox_detail_store");
#else
    return check_summary("test_vox_store");
#endif
}
