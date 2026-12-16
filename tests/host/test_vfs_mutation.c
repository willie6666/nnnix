/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Real VFS mutation job, serialized synchronously; assert rejected operations
 * never reach a mutating mount method. USB controller behavior has its own test. */
#include "../../fs/vfs.h"
#include "../../kernel/task.h"
#include "check.h"
#include <stdlib.h>
#include <string.h>

static struct task self = { .cwd = "/" };
struct task *task_self(void) { return &self; }
void *kmalloc(size_t n) { return malloc(n); }
void kfree(void *p) { free(p); }

static uint32_t epoch = 1, expected;
static unsigned journal, removes, renames, creates, mounts, usb_stat_count;
static uint8_t type = NN_TYPE_FILE;
static int failed_write, swap_during_stat;

int usbfs_epoch(uint32_t *out)
{
    if (expected && expected != epoch) return SYS_EBUSY;
    *out = epoch;
    return 0;
}
void usbfs_expect(uint32_t v) { expected = v; }

static int stat(struct mount *m, const char *p, struct nn_stat *st)
{
    if (!strcmp(p, "/home/.usbedit")) return journal ? 0 : SYS_ENOENT;
    if (!strcmp(m->path, "/usb")) {
        ++usb_stat_count;
        if (swap_during_stat) { ++epoch; swap_during_stat = 0; }
        if (expected && expected != epoch) return SYS_EBUSY;
    }
    if (!strcmp(p, "/exists")) { *st = (struct nn_stat){ .type = NN_TYPE_FILE, .size = 1 }; return 0; }
    if (!strcmp(p, "/new")) return SYS_ENOENT;
    *st = (struct nn_stat){ .type = !strcmp(p, "/") || !strcmp(p, "/d") ? NN_TYPE_DIR : type, .size = 1 };
    return 0;
}
static int remove_entry(struct mount *m, const char *p)
{
    (void)m; (void)p;
    ++removes;
    return 0;
}
int usbfs_remove_regular(struct mount *m, const char *p)
{
    CHECK_EQ_INT(expected, epoch);
    return remove_entry(m, p);
}
static int rename_entry(struct mount *m, const char *a, const char *b)
{
    (void)m; (void)a; (void)b;
    CHECK_EQ_INT(expected, epoch);
    ++renames;
    return 0;
}
static int mkdir_entry(struct mount *m, const char *p)
{
    (void)p;
    if (!strcmp(m->path, "/usb")) CHECK_EQ_INT(expected, epoch);
    ++mounts;
    return 0;
}
static int open_entry(struct mount *m, const char *p, int flags, struct file *f)
{
    (void)m; (void)p; (void)f;
    if (flags & O_CREAT) {
        CHECK_EQ_INT(flags, O_WRONLY | O_CREAT | O_EXCL);
        CHECK_EQ_INT(expected, epoch);
        ++creates;
    }
    return 0;
}
static int close_entry(struct file *f) { (void)f; return 0; }
static int write_entry(struct file *f, const void *p, uint32_t n)
{
    (void)f; (void)p;
    if (failed_write) return SYS_EIO;
    return (int)n;
}

const struct fs_ops usbfs_ops = {
    .stat = stat, .remove = remove_entry, .rename = rename_entry, .open = open_entry,
    .mkdir = mkdir_entry, .close = close_entry, .write = write_entry
};
const struct fs_ops lfs_ops = {
    .stat = stat, .remove = remove_entry, .mkdir = mkdir_entry,
    .open = open_entry, .close = close_entry, .write = write_entry
};
const struct fs_ops devfs_ops = { .open = open_entry, .close = close_entry, .write = write_entry };
const struct fs_ops procfs_ops = { 0 };

static int mutate(const char *desc, const char *to, const struct nn_fileguard *g, unsigned flags)
{
    struct nn_mutation r = { g, flags };
    int e = vfs_mutate(desc, to, &r);
    CHECK_EQ_INT(expected, 0);
    return e;
}

int main(void)
{
    struct nn_fileguard g, next;
    CHECK_EQ_INT(vfs_fileguard("/usb/a", &g), 0);
    CHECK_EQ_INT(g.media, 1);
    CHECK_EQ_INT(g.size, 1);
    CHECK_EQ_INT(mutate("/usb/b", 0, &g, 0), SYS_EBUSY); /* token bound to one path */
    unsigned old = usb_stat_count;
    ++epoch;
    CHECK_EQ_INT(mutate("/usb/a", 0, &g, 0), SYS_EBUSY);
    CHECK_EQ_INT(usb_stat_count, old);
    CHECK_EQ_INT(removes, 0);
    CHECK_EQ_INT(vfs_fileguard("/usb/a", &g), 0);
    type = NN_TYPE_DIR;
    CHECK_EQ_INT(mutate("/usb/a", 0, &g, 0), SYS_EBUSY); /* same size, changed type */
    type = NN_TYPE_FILE;
    journal = 1;
    CHECK_EQ_INT(mutate("/usb/a", 0, &g, NN_MUTATE_NO_JOURNAL), SYS_EBUSY);
    journal = 0;
    CHECK_EQ_INT(mutate("/usb/a", "/usb/exists", &g, 0), SYS_EEXIST);
    CHECK_EQ_INT(mutate("/usb/a", "/new", &g, 0), SYS_EXDEV);
    CHECK_EQ_INT(renames, 0);
    CHECK_EQ_INT(mutate("/usb/a", "/usb/new", &g, 0), 0);
    CHECK_EQ_INT(renames, 1);
    CHECK_EQ_INT(mutate("/usb/a", 0, &g, 0), SYS_EBUSY); /* previous mutation advanced rev */
    CHECK_EQ_INT(vfs_fileguard("/usb/a", &g), 0);
    CHECK_EQ_INT(vfs_mkdir("/unrelated"), 0);
    CHECK_EQ_INT(vfs_fileguard("/usb/a", &next), 0);
    CHECK_EQ_INT(g.revision, next.revision); /* other mount unchanged */
    CHECK_EQ_INT(vfs_fileguard("/usb/a", &g), 0);
    swap_during_stat = 1;
    CHECK_EQ_INT(mutate("/usb/a", 0, &g, 0), SYS_EBUSY);
    CHECK_EQ_INT(removes, 0);

    CHECK_EQ_INT(vfs_fileguard("/usb/d", &g), 0);
    CHECK_EQ_INT(vfs_fileguard("/usb", &next), 0);
    CHECK_EQ_INT(g.media, next.media);
    CHECK_EQ_INT(mutate("/usb/new", 0, &g, NN_MUTATE_CREATE), SYS_EBUSY); /* wrong parent */
    int fd = mutate("/usb/d/new", 0, &g, NN_MUTATE_CREATE);
    CHECK_EQ_INT(fd, 3);
    CHECK_EQ_INT(creates, 1);
    CHECK_EQ_INT(vfs_fileguard("/usb/a", &g), 0);
    failed_write = 1;
    CHECK_EQ_INT(vfs_write(fd, "x", 1), SYS_EIO);
    CHECK_EQ_INT(mutate("/usb/a", 0, &g, 0), SYS_EBUSY); /* partial failure may change data */
    CHECK_EQ_INT(vfs_fileguard("/usb/a", &g), 0);
    CHECK_EQ_INT(vfs_close(fd), 0);
    CHECK_EQ_INT(mutate("/usb/a", 0, &g, 0), SYS_EBUSY); /* close may flush */
    CHECK_EQ_INT(vfs_fileguard("/usb/a", &g), 0);
    failed_write = 0;
    fd = vfs_open("/dev/lcd", O_WRONLY);
    CHECK_EQ_INT(vfs_write(fd, "x", 1), 1);
    CHECK_EQ_INT(vfs_close(fd), 0);
    CHECK_EQ_INT(mutate("/usb/a", 0, &g, 0), 0); /* screen use does not change revision */
    CHECK_EQ_INT(removes, 1);
    CHECK_EQ_INT(vfs_fileguard("/usb", &next), 0);
    CHECK_EQ_INT(mutate("/usb/new", 0, &next, NN_MUTATE_MKDIR), 0);
    CHECK_EQ_INT(mounts, 2);
    return check_summary("test_vfs_mutation");
}
