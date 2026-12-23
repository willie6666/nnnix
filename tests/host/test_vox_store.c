/* SPDX-License-Identifier: GPL-3.0-or-later */
/* bin/vox_store.c over a small file system in memory: the shared file of
 * one-section columns, files of their own, the detail files and their space
 * budget, identities, and what is left after errors. */
#include "check.h"
#include <string.h>
#include "../../bin/vox_store.h"
#include "../../lib/sys.h"

#define ARENA "/.nnvoxa"
#define REWRITE "/.nnvoxc-q"
#define HEAD 3u
#define COARSE(n) (HEAD + (n) * 1024u)
#define DETAIL(n) (HEAD + (n) * 16u * 288u)

static struct file { char path[24]; uint8_t bytes[140 * 1027]; unsigned size; } files[140];
static struct { struct file *f; unsigned at; int append; } fds[4];
static int fail_read, fail_rename, keep_arena;
static unsigned free_blocks = 480, writes;
static uint8_t *scratch;

static struct file *find(const char *path)
{
    for (unsigned i = 0; i < sizeof files / sizeof *files; ++i)
        if (!strcmp(files[i].path, path)) return &files[i];
    return 0;
}

static unsigned stored(const char *prefix)
{
    unsigned n = 0;
    for (unsigned i = 0; i < sizeof files / sizeof *files; ++i)
        n += files[i].path[0] && !strncmp(files[i].path, prefix, strlen(prefix));
    return n;
}

intptr_t host_syscall(int n, intptr_t a, intptr_t b, intptr_t c)
{
    unsigned d = (unsigned)a - 3u;
    struct file *f = d < 4 ? fds[d].f : 0;
    switch (n) {
    case SYS_MKDIR: return 0;
    case SYS_STATFS:
        *(struct nn_statfs *)b = (struct nn_statfs){ 4096, 480, free_blocks };
        return 0;
    case SYS_OPEN: {
        const char *path = (const char *)a;
        CHECK(strlen(path) < sizeof f->path);
        f = find(path);
        if (!f) {
            if (!(b & O_CREAT)) return SYS_ENOENT;
            f = find("");
            CHECK(f != 0);
            if (!f) return SYS_ENOSPC;
            strcpy(f->path, path);
            f->size = 0;
        }
        if (b & O_TRUNC) f->size = 0;
        for (d = 0; d < 4; ++d)
            if (!fds[d].f) {
                fds[d].f = f;
                fds[d].at = 0;
                fds[d].append = (b & O_APPEND) != 0;
                return (intptr_t)d + 3;
            }
        CHECK(0);                                /* a leaked file */
        return SYS_EMFILE;
    }
    case SYS_LSEEK:
        if (!f) return SYS_EBADF;
        fds[d].at = c == SEEK_END ? f->size + (unsigned)b : (unsigned)b;
        return fds[d].at;
    case SYS_READ: {
        if (!f) return SYS_EBADF;
        if (fail_read && fds[d].at > 0) return SYS_EIO;
        unsigned k = fds[d].at < f->size ? f->size - fds[d].at : 0;
        if (k > (unsigned)c) k = (unsigned)c;
        memcpy((void *)b, f->bytes + fds[d].at, k);
        fds[d].at += k;
        return k;
    }
    case SYS_WRITE:
        if (!f) return SYS_EBADF;
        if (fds[d].append) fds[d].at = f->size;
        if (fds[d].at + (unsigned)c > sizeof f->bytes) return SYS_ENOSPC;
        memcpy(f->bytes + fds[d].at, (const void *)b, (size_t)c);
        fds[d].at += (unsigned)c;
        if (f->size < fds[d].at) f->size = fds[d].at;
        ++writes;
        return c;
    case SYS_CLOSE:
        CHECK(f != 0);
        if (f) fds[d].f = 0;
        return 0;
    case SYS_RENAME: {
        struct file *from = find((const char *)a), *to = find((const char *)b);
        if (fail_rename || !from) return SYS_EIO;
        if (to) to->path[0] = 0;
        strcpy(from->path, (const char *)b);
        return 0;
    }
    case SYS_UNLINK:
        f = find((const char *)a);
        if (!f) return SYS_ENOENT;
        if (keep_arena && !strcmp(f->path, ARENA)) return SYS_EIO;
        f->path[0] = 0;
        return 0;
    default:
        CHECK(0);
        return SYS_EINVAL;
    }
}

/* The display runs here, and draws in the file buffer. */
void vox_refresh(void) { if (scratch) memset(scratch, 0xff, 128); }

static void column(struct vw *w, uint8_t *buf, int cx, int cz, unsigned mask, unsigned count,
                   unsigned (*word)(unsigned i))
{
    uint8_t le[128];
    vs_column(cx, cz, mask, 1);
    vs_flush(w, buf);
    /* The first pieces leave a part of a group and nearly a full buffer. */
    for (unsigned i = 0; i < count;) {
        unsigned n = i == 0 ? 47 : i == 111 ? 1 : 64;
        if (n > count - i) n = count - i;
        for (unsigned j = 0; j < n; ++j) {
            unsigned v = word(i + j);
            le[2 * j] = (uint8_t)v;
            le[2 * j + 1] = (uint8_t)(v >> 8);
        }
        vs_blocks(cx, cz, le, n);
        vs_flush(w, buf);
        i += n;
    }
}

static unsigned stone(unsigned i) { (void)i; return 1u << 4; }
static unsigned stone_then_grass(unsigned i) { return i < 4096 ? 1u << 4 : 2u << 4; }
static unsigned grass(unsigned i) { (void)i; return 2u << 4; }
static unsigned mixed(unsigned i)
{
    static const unsigned types[] = { 60u << 4, 1u << 4, 8u << 4, 0 };
    unsigned x = i & 15, z = i >> 4 & 15, y = i >> 8 & 15;
    return types[(x + x / 4 + 3 * z + y) & 3];
}

static void receive(struct vw *w, uint8_t *buf, int cx, int cz) { column(w, buf, cx, cz, 1, 4096, stone); }

static unsigned slices;
static struct vw *loading;
static void between(void)
{
    if (loading) {
        CHECK_EQ_INT(vw_get(loading, 8, 6, 8), VW_DARK);
        vox_refresh();
    }
    ++slices;
}
#define LOAD(x, z) vs_load(&w, VW_ALL, buf, (x), (z), between)

static void start(unsigned blocks)
{
    free_blocks = blocks;
    vs_init();
}

static void near_blocks(struct vw *w, uint8_t *buf, int good)
{
    vs_detail_recenter();
    for (unsigned i = 0; i < 40; ++i) vs_detail_pull(w, buf);
    unsigned wrong = 0;
    for (int32_t y = w->dy; y < w->dy + 8; ++y)
        for (int32_t z = w->dz; z < w->dz + 8; ++z)
            for (int32_t x = w->dx; x < w->dx + 8; ++x)
                wrong += vw_detail_at(w, x, y, z) !=
                         (good ? vw_detail_code(mixed((unsigned)((y & 15) * 256 + z * 16 + x))) : 0u);
    CHECK_EQ_INT(wrong, 0);
}

static void check_detail(void)
{
    static struct vw w;
    uint8_t buf[128];
    scratch = buf;
    start(480);
    vw_reset(&w, 8, 38, 8);                         /* section 2, after a gap in the mask */
    vw_detail_move(&w, 8, 38, 8, 1);
    column(&w, buf, 0, 0, 5, 8192, mixed);
    struct file *coarse = find("/.nnvoxc00"), *detail = find("/.nnvoxd/d00");
    CHECK(coarse && detail);
    if (!coarse || !detail) return;
    CHECK_EQ_INT(coarse->size, COARSE(2));
    CHECK_EQ_INT(coarse->bytes[2], 0);
    CHECK_EQ_INT(detail->size, DETAIL(2));
    CHECK_EQ_INT(detail->bytes[2], 6);
    CHECK(LOAD(0, 0));
    for (unsigned z = 0; z < 16; ++z)
        for (unsigned x = 0; x < 16; ++x)
            CHECK_EQ_INT(vw_get(&w, x, 38, z), vw_class(mixed(6 * 256 + 16 * z + x)));
    CHECK(vw_detail_code(60u << 4) > 255);          /* farmland: the ninth bit is kept too */
    near_blocks(&w, buf, 1);

    /* A damaged detail file gives no shapes; the coarse column still loads. */
    detail->bytes[2] = 5;
    vw_detail_move(&w, 8, 38, 8, 1);
    near_blocks(&w, buf, 0);
    CHECK(LOAD(0, 0));
    detail->bytes[2] = 6;
    near_blocks(&w, buf, 0);                        /* and is not trusted again */

    /* Two sections of detail need three blocks above the reserve of 280. */
    start(282);
    column(&w, buf, 0, 0, 5, 8192, mixed);
    CHECK_EQ_INT(stored("/.nnvoxd/"), 0);
    CHECK(LOAD(0, 0));
    start(283);
    column(&w, buf, 0, 0, 5, 8192, mixed);
    CHECK_EQ_INT(stored("/.nnvoxd/"), 1);
    /* The same column again uses its own allowance, here or far away. */
    vw_reset(&w, 300, 38, 300);
    column(&w, buf, 0, 0, 5, 8192, mixed);
    CHECK_EQ_INT(stored("/.nnvoxd/"), 1);
    vw_reset(&w, 8, 38, 8);
    vw_detail_move(&w, 8, 38, 8, 1);
    CHECK(LOAD(0, 0));
    near_blocks(&w, buf, 1);
    receive(&w, buf, 0, 1);                         /* nothing left for this one */
    CHECK_EQ_INT(stored("/.nnvoxd/"), 1);
    CHECK(vs_cached(0, 1));

    /* A column written back has no detail; its allowance is free again,
     * even if the detail was marked stale before. */
    vs_detail_drop(0, 0);
    vs_dirty(&w, 8, 8);
    vs_save(&w, buf);
    CHECK_EQ_INT(stored("/.nnvoxd/"), 0);
    CHECK(LOAD(0, 0));
    receive(&w, buf, 0, 1);
    CHECK(find("/.nnvoxd/d01") != 0);

    /* Three sections need four blocks: only the coarse column fits. */
    start(283);
    CHECK_EQ_INT(stored("/"), 0);                   /* a new game starts empty */
    column(&w, buf, 0, 0, 7, 3 * 4096, mixed);
    CHECK_EQ_INT(stored("/.nnvoxd/"), 0);
    coarse = find("/.nnvoxc00");
    CHECK(coarse && coarse->size == COARSE(3));
    CHECK(LOAD(0, 0));
}

int main(void)
{
    static struct vw w;
    uint8_t buf[128];
    scratch = buf;
    vw_reset(&w, 8, 6, 8);
    start(480);
    receive(&w, buf, 0, 0);
    struct file *arena = find(ARENA);
    CHECK(arena && arena->size == COARSE(1));       /* one section: in the shared file */
    CHECK_EQ_INT(stored("/.nnvoxc"), 0);
    if (!arena) return check_summary("test_vox_store");
    loading = &w;
    CHECK(LOAD(0, 0));
    CHECK_EQ_INT(slices, 8);
    loading = 0;
    CHECK_EQ_INT(vw_get(&w, 8, 6, 8), VW_DARK);

    /* The window starts on an odd layer, straddling y=16. Exercise
     * either section missing, both present, and neither in the window. */
    for (unsigned mask = 1; mask <= 4; ++mask) {
        vw_reset(&w, 8, 15, 8);
        column(&w, buf, 0, 0, mask, mask == 3 ? 8192 : 4096, mask == 3 ? stone_then_grass : mask == 2 ? grass : stone);
        CHECK_EQ_INT(find("/.nnvoxc00") != 0, mask == 3);
        vw_reset(&w, 8, 15, 8);
        CHECK(LOAD(0, 0));
        for (int y = 11; y < 23; ++y)
            CHECK_EQ_INT(vw_get(&w, 8, y, 8), y < 16 ? (mask & 1 ? VW_DARK : VW_AIR) : mask & 2 ? VW_LIGHT : VW_AIR);
    }

    vw_reset(&w, 8, 6, 8);
    receive(&w, buf, 0, 0);
    arena = find(ARENA);
    arena->size--;                                  /* a short shared file */
    CHECK(!LOAD(0, 0));
    arena->size++;
    fail_read = 1;
    CHECK(!LOAD(0, 0));
    CHECK_EQ_INT(vw_get(&w, 8, 6, 8), VW_AIR);      /* never half a column */
    fail_read = 0;

    /* A changed column leaves the shared file for one of its own. */
    CHECK(LOAD(0, 0));
    vw_set(&w, 8, 6, 8, VW_AIR);
    vs_dirty(&w, 8, 8);
    vs_save(&w, buf);
    CHECK(find("/.nnvoxc00") != 0);
    vw_set(&w, 8, 6, 8, VW_LIQUID);
    CHECK(LOAD(0, 0));
    CHECK_EQ_INT(vw_get(&w, 8, 6, 8), VW_AIR);
    CHECK_EQ_INT(vw_get(&w, 9, 6, 8), VW_DARK);

    vw_set(&w, 8, 6, 8, VW_LIGHT);
    vs_dirty(&w, 8, 8);
    fail_rename = 1;
    vs_save(&w, buf);
    CHECK(!find(REWRITE));
    CHECK(!LOAD(0, 0));                             /* never resurrect stale blocks */
    CHECK_EQ_INT(vw_get(&w, 8, 6, 8), VW_LIGHT);
    vs_flush(&w, buf);
    CHECK(!find("/.nnvoxc00"));                     /* failed writeback scheduled deletion */
    fail_rename = 0;

    receive(&w, buf, 0, 0);
    CHECK(LOAD(0, 0));
    column(&w, buf, 0, 0, 1, 64, stone);            /* only begun */
    CHECK(!LOAD(0, 0));                             /* refreshing a known column */
    vs_reset();                                     /* change dimension mid-flight */
    vs_flush(&w, buf);
    CHECK(!LOAD(0, 0));
    receive(&w, buf, 0, 0);
    CHECK(LOAD(0, 0));
    vs_unload(8, 0);                                /* aliases slot 0, but not its identity */
    CHECK(LOAD(0, 0));
    receive(&w, buf, 4, 0);                         /* 4 apart: not the same slot */
    CHECK(LOAD(0, 0));
    receive(&w, buf, 8, 0);
    CHECK(!LOAD(0, 0));
    vw_reset(&w, 136, 6, 8);
    CHECK(LOAD(8, 0));
    /* After a long teleport the old column may still be cached. A
     * matching slot is not evidence that the destination is ready. */
    int far = 8 + 1024;
    vw_reset(&w, far * 16 + 8, 6, 8);
    CHECK(!LOAD(far, 0));
    CHECK_EQ_INT(vw_get(&w, far * 16 + 8, 6, 8), VW_AIR);
    vw_reset(&w, 136, 6, -1024 * 16 + 8);
    CHECK(!LOAD(8, -1024));
    /* A late leave notification from either view must not evict the other. */
    vs_unload(far, 0);
    vw_reset(&w, 136, 6, 8);
    CHECK(LOAD(8, 0));
    receive(&w, buf, far, 0);
    vs_unload(8, 0);
    vw_reset(&w, far * 16 + 8, 6, 8);
    CHECK(LOAD(far, 0));
    vs_unload(far, 0);
    CHECK(!LOAD(far, 0));
    vs_flush(&w, buf);

    /* These signed 16-bit extremes have the same two low triplets.
     * A late unload for *either* coordinate must not remove the other. */
    const int edge[][2] = { { -32768, 32767 }, { 32760, -1 }, { -8, -32761 }, { 0, 7 } };
    for (unsigned k = 0; k < sizeof edge / sizeof *edge; ++k) {
        int x = edge[k][0], z = edge[k][1];
        vw_reset(&w, x * 16 + 8, 6, z * 16 + 8);
        receive(&w, buf, x, z);
        for (unsigned j = 0; j < sizeof edge / sizeof *edge; ++j) {
            if (j == k) continue;
            vw_reset(&w, edge[j][0] * 16 + 8, 6, edge[j][1] * 16 + 8);
            CHECK(!LOAD(edge[j][0], edge[j][1]));
            vs_unload(edge[j][0], edge[j][1]);
        }
        vw_reset(&w, x * 16 + 8, 6, z * 16 + 8);
        CHECK(LOAD(x, z));
    }
    /* Last published (0,7) remains live. Toggle each of the thirteen
     * stored coordinate bits on one axis at a time, preserving the slot.
     * A missing bit would make that late unload discard our column. */
    for (unsigned b = 3; b < 16; ++b) {
        int delta = b == 15 ? -32768 : 1 << b;
        vs_unload(delta, 7);
        vs_unload(0, 7 + delta);
        CHECK(LOAD(0, 7));
    }

    /* The server's 7 by 7 view, nearest first or not: every column stays.
     * Three times over, the shared file is full: files of their own follow. */
    start(480);
    for (int round = 0; round < 3; ++round) {
        for (int z = 3; z >= -3; --z)
            for (int x = -3; x <= 3; ++x) receive(&w, buf, x, z);
        unsigned cached = 0;
        for (int z = -3; z <= 3; ++z)
            for (int x = -3; x <= 3; ++x) cached += (unsigned)vs_cached(x, z);
        CHECK_EQ_INT(cached, 49);
        CHECK_EQ_INT(stored("/.nnvoxc"), round < 2 ? 0 : 3 * 49 - 128);
    }
    CHECK_EQ_INT(find(ARENA)->size, 128 * COARSE(1));
    for (int z = -3; z <= 3; ++z)
        for (int x = -3; x <= 3; ++x) {
            vw_reset(&w, x * 16 + 8, 6, z * 16 + 8);
            CHECK(LOAD(x, z));
            CHECK_EQ_INT(vw_get(&w, x * 16 + 8, 6, z * 16 + 8), VW_DARK);
        }
    vs_unload(3, -3);                               /* out of view: its file goes */
    vs_flush(&w, buf);
    CHECK(!find("/.nnvoxc35"));
    CHECK(!vs_cached(3, -3));
    vs_reset();                                     /* a new dimension removes the rest */
    vs_flush(&w, buf);
    CHECK_EQ_INT(stored("/.nnvoxc") + stored("/.nnvoxd/"), 0);

    /* An old shared file that cannot be removed is not used. */
    keep_arena = 1;
    start(480);
    unsigned size = find(ARENA)->size;
    vw_reset(&w, 8, 6, 8);
    receive(&w, buf, 0, 0);
    CHECK(LOAD(0, 0));
    CHECK(find("/.nnvoxc00") != 0);
    CHECK_EQ_INT(find(ARENA)->size, size);
    keep_arena = 0;

    check_detail();

    start(8);                                       /* a nearly full flash: keep nothing */
    writes = 0;
    vw_reset(&w, 72, 6, 8);
    receive(&w, buf, 4, 0);
    CHECK_EQ_INT(writes, 0);
    CHECK(!LOAD(4, 0));
    for (unsigned d = 0; d < 4; ++d) CHECK(!fds[d].f);
    return check_summary("test_vox_store");
}
