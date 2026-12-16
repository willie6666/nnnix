/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "check.h"
#include <string.h>
#include "../../bin/vox_store.h"
#include "../../lib/sys.h"

#define DIR "/home/.vox-v2/"
static struct file { uint8_t bytes[1026]; unsigned size, at; int present; } files[18];
#define IN 16
#define OUT 17
static int fail_read, fail_rename, low_space;
static unsigned rename_calls;

static int path_id(const char *path)
{
    static const char hex[] = "0123456789abcdef";
    if (strncmp(path, DIR, sizeof DIR - 1)) return -1;
    path += sizeof DIR - 1;
    if (!strcmp(path, "rx")) return IN;
    if (!strcmp(path, "new")) return OUT;
    const char *slot = *path && !path[1] ? strchr(hex, *path) : 0;
    return slot ? (int)(slot - hex) : -1;
}

intptr_t host_syscall(int n, intptr_t a, intptr_t b, intptr_t c)
{
    struct file *f = a >= 3 && a < 21 ? &files[a - 3] : 0;
    switch (n) {
    case SYS_MKDIR: return 0;
    case SYS_STATFS:
        *(struct nn_statfs *)b = (struct nn_statfs){ 4096, 480, low_space ? 8 : 300 };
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
        f->at = c == SEEK_END ? f->size + (unsigned)b : (unsigned)b;
        return f->at;
    case SYS_READ: {
        if (fail_read && f->at > 0) return SYS_EIO;
        unsigned k = f->size - f->at;
        if (k > (unsigned)c) k = (unsigned)c;
        memcpy((void *)b, f->bytes + f->at, k);
        f->at += k;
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
    CHECK(old->present && files[IN].present);
    CHECK(!vs_load(&w, VW_ALL, buf, 0, 0));           /* refreshing a known column */
    vs_reset();                                     /* change dimension mid-flight */
    vs_flush(&w, buf);
    CHECK(!vs_load(&w, VW_ALL, buf, 0, 0));
    receive(&w, buf, 0, 0, 4096);
    CHECK(vs_load(&w, VW_ALL, buf, 0, 0));
    vs_unload(4, 0);                                 /* aliases slot 0, but not its identity */
    CHECK(vs_load(&w, VW_ALL, buf, 0, 0));
    receive(&w, buf, 4, 0, 4096);
    CHECK(!vs_load(&w, VW_ALL, buf, 0, 0));
    vw_reset(&w, 72, 6, 8);
    CHECK(vs_load(&w, VW_ALL, buf, 4, 0));
    vs_unload(4, 0);
    CHECK(!vs_load(&w, VW_ALL, buf, 4, 0));

    for (int i = 0; i < 20; ++i) receive(&w, buf, i, i >> 2, 4096);
    unsigned stored = 0;
    for (unsigned i = 0; i < IN; ++i) stored += files[i].present;
    CHECK_EQ_INT(stored, IN);
    CHECK(!files[IN].present && !files[OUT].present);
    low_space = 1;
    vs_init();
    unsigned before = rename_calls;
    receive(&w, buf, 4, 0, 4096);
    CHECK_EQ_INT(rename_calls, before);
    CHECK(!vs_load(&w, VW_ALL, buf, 4, 0));
    return check_summary("test_vox_store");
}
