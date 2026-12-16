/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "check.h"
#include <string.h>
#include "../../bin/vox_store.h"
#include "../../lib/sys.h"

static struct file { uint8_t bytes[1026]; unsigned size, at; int present; } old, temp;
static int fail_read, fail_rename;
static unsigned far_removed;

intptr_t host_syscall(int n, intptr_t a, intptr_t b, intptr_t c)
{
    struct file *f = a == 3 ? &old : &temp;
    switch (n) {
    case SYS_OPEN: {
        const char *path = (const char *)a;
        if (!strcmp(path, "/home/.vox/0,0")) {
            if (!old.present) return SYS_ENOENT;
            old.at = 0;
            return 3;
        }
        if (strcmp(path, "/home/.vox/rx.tmp")) return SYS_ENOENT;
        temp.size = temp.at = 0;
        temp.present = 1;
        return 4;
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
        CHECK(f == &temp && f->present && f->at + (unsigned)c <= sizeof f->bytes);
        memcpy(f->bytes + f->at, (const void *)b, (size_t)c);
        f->at += (unsigned)c;
        f->size = f->at;
        return c;
    case SYS_CLOSE: return 0;
    case SYS_RENAME:
        CHECK(!strcmp((const char *)a, "/home/.vox/rx.tmp"));
        CHECK(!strcmp((const char *)b, "/home/.vox/0,0"));
        if (fail_rename) return SYS_EIO;
        old = temp;
        temp.present = 0;
        return 0;
    case SYS_UNLINK:
        if (!strcmp((const char *)a, "/home/.vox/40000,-40000")) { far_removed |= 1; return 0; }
        if (!strcmp((const char *)a, "/home/.vox/-40000,40000")) { far_removed |= 2; return 0; }
        CHECK(!strcmp((const char *)a, "/home/.vox/rx.tmp"));
        temp.present = 0;
        return 0;
    default:
        CHECK(0);
        return SYS_EINVAL;
    }
}

static void receive(struct vw *w, uint8_t *buf, unsigned count)
{
    uint8_t blocks[128] = {0};                  /* a valid all-air section */
    vs_column(0, 0, 1, 1);
    vs_flush(w, buf);
    for (unsigned i = 0; i < count; i += 64) {
        vs_blocks(0, 0, blocks, 64);
        vs_flush(w, buf);
    }
}

int main(void)
{
    struct vw w;
    uint8_t buf[128];
    vw_reset(&w, 8, 4, 8);
    old.bytes[0] = 1;
    memset(old.bytes + 2, 0x55, sizeof old.bytes - 2);
    old.size = sizeof old.bytes;
    old.present = 1;
    CHECK(vs_load(&w, VW_ALL, buf, 0, 0));
    CHECK_EQ_INT(vw_get(&w, 8, 4, 8), VW_DARK);
    old.size--;
    CHECK(!vs_load(&w, VW_ALL, buf, 0, 0));
    old.size++;
    fail_read = 1;
    CHECK(!vs_load(&w, VW_ALL, buf, 0, 0));
    fail_read = 0;
    receive(&w, buf, 64);
    CHECK(old.present && temp.present && old.bytes[2] == 0x55);
    fail_rename = 1;
    receive(&w, buf, 4096);
    CHECK(old.present && !temp.present && old.bytes[2] == 0x55);
    vs_unload(40000, -40000);
    vs_unload(-40000, 40000);
    vs_flush(&w, buf);
    CHECK_EQ_INT(far_removed, 3);
    return check_summary("test_vox_store");
}
