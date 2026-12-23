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

static unsigned few(unsigned i) { return i % 97 ? 1u << 4 : 60u << 4; }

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

    /* Two sections of detail need three blocks above the reserve of 280;
     * without, the file has the shapes only, or there is none. */
    start(110);
    column(&w, buf, 0, 0, 5, 8192, mixed);
    CHECK_EQ_INT(stored("/.nnvoxd/"), 0);
    CHECK(LOAD(0, 0));
    start(282);
    column(&w, buf, 0, 0, 5, 8192, few);
    detail = find("/.nnvoxd/d00");
    CHECK(detail && detail->bytes[2] == 7);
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
    detail = find("/.nnvoxd/d01");
    CHECK(detail && detail->bytes[2] == 7);
    CHECK(vs_cached(0, 1));

    /* A column written back keeps its detail, unless that is stale: then
     * its allowance is free again. */
    vs_dirty(&w, 8, 8);
    vs_save(&w, buf);
    CHECK(find("/.nnvoxd/d00") != 0);
    vs_detail_drop(0, 0);
    vs_dirty(&w, 8, 8);
    vs_save(&w, buf);
    CHECK(!find("/.nnvoxd/d00"));
    CHECK(LOAD(0, 0));
    receive(&w, buf, 0, 1);
    detail = find("/.nnvoxd/d01");
    CHECK(detail && detail->bytes[2] == 6);

    /* Three sections need four blocks: only the shapes fit. */
    start(283);
    CHECK_EQ_INT(stored("/"), 0);                   /* a new game starts empty */
    column(&w, buf, 0, 0, 7, 3 * 4096, few);
    detail = find("/.nnvoxd/d00");
    CHECK(detail && detail->bytes[2] == 7);
    coarse = find("/.nnvoxc00");
    CHECK(coarse && coarse->size == COARSE(3));
    CHECK(LOAD(0, 0));
}

/* Random ground with shapes, and random changes, in 3 by 3 columns the
 * player walks over: each near cell is what the column has there. A file of
 * shapes only may leave out other blocks. */
static uint16_t land[3][3][3 * 4096];
static const uint16_t *land_from;
static unsigned land_word(unsigned i) { return land_from[i]; }
static uint32_t random_state, seen;
static unsigned random_to(unsigned n)
{
    random_state = random_state * 1664525u + 1013904223u;
    return (random_state >> 8) % n;
}
static void changing_shapes(unsigned blocks, unsigned format, uint32_t seed)
{
    static struct vw w;
    uint8_t buf[128];
    static const uint16_t types[] = { 0, 1 << 4, 3 << 4, 2 << 4, 31 << 4 | 1, 175 << 4 | 2, 85 << 4, 78 << 4 | 3, 50 << 4 | 5, 44 << 4, 139 << 4 | 1 };
    static const unsigned masks[] = { 7, 0x15, 0x86 };
    unsigned mask = masks[seed % 3], sections[3], n = 0, wrong = 0;
    for (unsigned sy = 0; sy < 16; ++sy) if (mask >> sy & 1) sections[n++] = sy;
    random_state = seed;
    scratch = buf;
    start(blocks);
    int32_t x = 24, z = 24, y = (int32_t)sections[1] * 16 + 6;
    vw_reset(&w, x, y, z);
    vw_detail_move(&w, x, y, z, 1);
    for (int cx = 0; cx < 3; ++cx)
        for (int cz = 0; cz < 3; ++cz) {
            unsigned dense = random_to(3);              /* bare, some, or a carpet of snow */
            for (unsigned i = 0; i < 3 * 4096; ++i)
                land[cx][cz][i] = types[dense == 2 && (i >> 8 & 15) == 6 ? 7 : random_to(dense ? 60 : 400) ? random_to(4) : 4 + random_to(7)];
            land_from = land[cx][cz];
            column(&w, buf, cx, cz, mask, 3 * 4096, land_word);
        }
    struct file *f = find("/.nnvoxd/d11");
    CHECK(f && f->bytes[2] == format);
    CHECK(LOAD(x >> 4, z >> 4));
    for (unsigned step = 0; step < 60; ++step) {
        for (unsigned k = random_to(8); k--;) {
            /* Half of them near, some in a section that has no blocks yet. */
            int32_t v[3] = { (int32_t)random_to(48), (int32_t)(sections[random_to(3)] * 16 + random_to(16)), (int32_t)random_to(48) };
            if (random_to(2)) { v[0] = w.dx + (int32_t)random_to(8); v[1] = w.dy + (int32_t)random_to(8); v[2] = w.dz + (int32_t)random_to(8); }
            if ((uint32_t)v[0] >= 48 || (uint32_t)v[2] >= 48) continue;
            unsigned word = types[random_to(11)], s = 0;
            while (s < 3 && sections[s] != (unsigned)v[1] >> 4) ++s;
            if (s == 3) continue;
            land[v[0] >> 4][v[2] >> 4][s * 4096 + (unsigned)(v[1] & 15) * 256 + (unsigned)(v[2] & 15) * 16 + (unsigned)(v[0] & 15)] = (uint16_t)word;
            vs_note(v[0], v[1], v[2], vw_detail_code(word));
            vw_detail_store(&w, v[0], v[1], v[2], vw_detail_code(word));
            vs_change(&w, v[0], v[1], v[2], vw_class(word));
            vw_set(&w, v[0], v[1], v[2], vw_class(word));
            vs_dirty(&w, v[0], v[2]);
        }
        vs_late(&w, buf);
        x += (int32_t)random_to(9) - 4; z += (int32_t)random_to(9) - 4; y += (int32_t)random_to(5) - 2;
        x = x < 4 ? 4 : x > 43 ? 43 : x; z = z < 4 ? 4 : z > 43 ? 43 : z;
        if (y < (int32_t)sections[0] * 16 + 4) y += 4;
        if (vw_detail_move(&w, x, y, z, 0)) vs_detail_recenter();
        int m = vw_moves(&w, x, y, z);
        if (m) {
            vs_save(&w, buf);
            if (m == 2) vw_reset(&w, x, y, z);
            vs_load(&w, m == 2 ? VW_ALL : vw_follow(&w, x, z), buf, x >> 4, z >> 4, between);
        }
        for (unsigned i = 0; i < 40; ++i) vs_detail_pull(&w, buf);
        for (int32_t j = w.dy; j < w.dy + 8; ++j)
            for (int32_t k = w.dz; k < w.dz + 8; ++k)
                for (int32_t i = w.dx; i < w.dx + 8; ++i) {
                    if ((uint32_t)i >= 48 || (uint32_t)k >= 48) continue;
                    unsigned s = 0, code = 0, at = vw_detail_at(&w, i, j, k);
                    while (s < 3 && (int32_t)sections[s] != j >> 4) ++s;
                    if (s < 3) code = vw_detail_code(land[i >> 4][k >> 4][s * 4096 + (unsigned)(j & 15) * 256 + (unsigned)(k & 15) * 16 + (unsigned)(i & 15)]);
                    wrong += at != code && (format == 6 || at || vw_is_shape(code));
                    seen += vw_is_shape(at);
                }
    }
    CHECK_EQ_INT(wrong, 0);
    CHECK_EQ_INT(stored("/.nnvoxd/"), 9);
}

/* Shapes everywhere do not fit two blocks: such a column has no detail. */
static void too_many_shapes(void)
{
    static struct vw w;
    uint8_t buf[128];
    scratch = buf;
    start(280);
    vw_reset(&w, 8, 6, 8);
    vw_detail_move(&w, 8, 6, 8, 1);
    column(&w, buf, 0, 0, 7, 3 * 4096, mixed);
    CHECK(vs_cached(0, 0));
    CHECK_EQ_INT(stored("/.nnvoxd/"), 0);
    column(&w, buf, 0, 0, 7, 3 * 4096, stone);
    CHECK_EQ_INT(stored("/.nnvoxd/"), 1);
    CHECK_EQ_INT(find("/.nnvoxd/d00")->size, HEAD);
    /* Changes over and over fill it at last: the detail goes, not the column. */
    for (unsigned i = 0; i < 2112; ++i) {
        vs_note(1, 2, 3, i & 1 ? vw_detail_code(85u << 4) : 0);
        if (i % 24 == 23) vs_late(&w, buf);
    }
    CHECK(find("/.nnvoxd/d00")->size <= 2 * 4064 + 24 * 4);
    near_blocks(&w, buf, 0);
    CHECK(vs_cached(0, 0));
}

/* Another player's changes, in columns the window is not over. */
/* The view walks far in every direction, new columns coming before the old
 * ones leave: none in view is lost, and none is taken for another. */
static void walking_far(void)
{
    static struct vw w;
    static const int way[][2] = { { 1, 0 }, { 0, 1 }, { 1, 1 }, { -1, 1 }, { -1, -1 }, { 0, -1 } };
    uint8_t buf[128];
    scratch = buf;
    int cx = -5, cz = 3;
    start(480);
    vw_reset(&w, 0, 6, 1 << 20);                    /* the window elsewhere */
    for (int z = -3; z <= 3; ++z)
        for (int x = -3; x <= 3; ++x) receive(&w, buf, cx + x, cz + z);
    for (unsigned n = 0; n < 6 * 20; ++n) {
        int px = cx, pz = cz;
        cx += way[n / 20][0];
        cz += way[n / 20][1];
        for (int pass = 0; pass < 2; ++pass)        /* the new, then the old */
            for (int z = -3; z <= 3; ++z)
                for (int x = -3; x <= 3; ++x) {
                    int ax = (pass ? px : cx) + x, az = (pass ? pz : cz) + z;
                    int dx = ax - (pass ? cx : px), dz = az - (pass ? cz : pz);
                    if (dx >= -3 && dx <= 3 && dz >= -3 && dz <= 3) continue;
                    if (pass) vs_unload(ax, az);
                    else receive(&w, buf, ax, az);
                }
        unsigned in = 0, out = 0;
        for (int z = -20; z <= 20; ++z)
            for (int x = -20; x <= 20; ++x)
                *(x >= -3 && x <= 3 && z >= -3 && z <= 3 ? &in : &out) += (unsigned)vs_cached(cx + x, cz + z);
        CHECK_EQ_INT(in, 49);
        CHECK_EQ_INT(out, 0);
    }
    /* A fifth area takes the place of the farthest. */
    start(480);
    static const int at[5][2] = { { 0, 0 }, { 9, 0 }, { 0, 10 }, { 400, 3 }, { 11, 12 } };
    for (unsigned k = 0; k < 5; ++k) receive(&w, buf, at[k][0], at[k][1]);
    for (unsigned k = 0; k < 5; ++k) CHECK_EQ_INT(vs_cached(at[k][0], at[k][1]), k != 3);
}

static void late_changes(void)
{
    static struct vw w;
    uint8_t buf[128];
    scratch = buf;
    start(480);
    vw_reset(&w, 8, 6, 8);
    receive(&w, buf, 0, 0);
    receive(&w, buf, 2, 0);
    CHECK_EQ_INT(vw_get(&w, 40, 6, 8), VW_AIR);     /* not in the window */
    writes = 0;
    vs_change(&w, 40, 6, 8, VW_AIR);                /* mined */
    vs_change(&w, 41, 20, 8, VW_LIGHT);             /* built, in a section the file lacks */
    vs_change(&w, 42, 6, 8, VW_AIR);
    vs_change(&w, 42, 6, 8, VW_LIQUID);             /* the last one counts */
    vs_change(&w, 100, 6, 8, VW_LIGHT);             /* a column we do not have */
    vs_late(&w, buf);
    CHECK_EQ_INT(writes, 0);
    vw_reset(&w, 40, 6, 8);
    CHECK(LOAD(2, 0));
    CHECK_EQ_INT(vw_get(&w, 40, 6, 8), VW_AIR);
    CHECK_EQ_INT(vw_get(&w, 42, 6, 8), VW_LIQUID);
    CHECK_EQ_INT(vw_get(&w, 43, 6, 8), VW_DARK);
    vw_set(&w, 40, 6, 8, VW_LIGHT);                 /* changed again, now in the window */
    vs_change(&w, 40, 6, 8, VW_LIGHT);
    vs_dirty(&w, 40, 8);
    vs_save(&w, buf);
    vw_reset(&w, 40, 20, 8);                        /* up: the one built there */
    CHECK(LOAD(2, 0));
    CHECK_EQ_INT(vw_get(&w, 41, 20, 8), VW_LIGHT);
    vw_reset(&w, 40, 6, 8);
    CHECK(LOAD(2, 0));
    CHECK_EQ_INT(vw_get(&w, 40, 6, 8), VW_LIGHT);
    CHECK_EQ_INT(vw_get(&w, 42, 6, 8), VW_LIQUID);

    /* More than the list holds: the files are written, none is dropped. */
    vw_reset(&w, 300, 6, 300);
    for (int z = 0; z < 16; ++z)
        for (int x = 0; x < 16; ++x) {
            vs_change(&w, x, 9, z, VW_LIGHT);
            vs_change(&w, 32 + x, 9, z, VW_LIGHT);
            if (x % 4 == 3) {                       /* 8 to a feed: the room there always is */
                vs_late(&w, buf);
                CHECK(vs_room() >= 8 * 3 - 2);
            }
        }
    vw_reset(&w, 8, 6, 8);
    CHECK(LOAD(0, 0));
    int seen = 0;
    for (int i = 0; i < 256; ++i) seen += vw_get(&w, i & 15, 9, i >> 4) == VW_LIGHT;
    CHECK_EQ_INT(seen, 256);
    CHECK_EQ_INT(vw_get(&w, 8, 6, 8), VW_DARK);
    vw_reset(&w, 40, 6, 8);
    CHECK(LOAD(2, 0));
    seen = 0;
    for (int i = 0; i < 256; ++i) seen += vw_get(&w, 32 + (i & 15), 9, i >> 4) == VW_LIGHT;
    CHECK_EQ_INT(seen, 256);
    CHECK_EQ_INT(vw_get(&w, 40, 6, 8), VW_LIGHT);

    /* A column that comes again supersedes them; one without blocks is
     * known, and can be built in. */
    vw_reset(&w, 300, 6, 300);
    vs_change(&w, 8, 6, 8, VW_LIQUID);
    receive(&w, buf, 0, 0);
    vs_column(1, 0, 0, 1);
    vs_flush(&w, buf);
    CHECK(vs_cached(1, 0));
    vw_reset(&w, 8, 6, 8);
    CHECK(LOAD(0, 0));
    CHECK_EQ_INT(vw_get(&w, 8, 6, 8), VW_DARK);
    CHECK(LOAD(1, 0));
    vw_set(&w, 20, 6, 8, VW_LIGHT);
    vs_dirty(&w, 20, 8);
    vs_save(&w, buf);
    vw_reset(&w, 24, 6, 8);
    CHECK(LOAD(1, 0));
    CHECK_EQ_INT(vw_get(&w, 20, 6, 8), VW_LIGHT);
    vs_unload(1, 0);
    CHECK(!vs_cached(1, 0));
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
    loading = 0;
    too_many_shapes();
    for (uint32_t seed = 1; seed <= 60; ++seed) {
        changing_shapes(480, 6, seed);
        changing_shapes(280, 7, seed);
    }
    CHECK(seen > 50000);

    start(8);                                       /* a nearly full flash: keep nothing */
    writes = 0;
    vw_reset(&w, 72, 6, 8);
    receive(&w, buf, 4, 0);
    CHECK_EQ_INT(writes, 0);
    CHECK(!LOAD(4, 0));
    for (unsigned d = 0; d < 4; ++d) CHECK(!fds[d].f);
    late_changes();
    walking_far();
    return check_summary("test_vox_store");
}
