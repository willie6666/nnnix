/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Real VFS mutation job, serialized synchronously; assert rejected operations
 * never reach a mutating mount method. USB controller behavior has its own test. */
#include "../../fs/vfs.h"
#include "../../lib/fs_private.h"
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
static int failed_write, swap_during_stat, replace_close_fail, replace_rename_fail;
static unsigned staging, stage_closed, stage_removed, replaced, replacement_size = 1;

int usbfs_epoch(uint32_t *out)
{
    if (expected && expected != epoch) return SYS_EBUSY;
    *out = epoch;
    return 0;
}
void usbfs_expect(uint32_t v) { expected = v; }

static int stat(struct mount *m, const char *p, struct nn_stat *st)
{
    if (!strcmp(p, "/replace")) { *st = (struct nn_stat){ .type = NN_TYPE_FILE, .size = replacement_size }; return 0; }
    if (!strcmp(p, "/home/.usbedit")) return journal ? 0 : SYS_ENOENT;
    if (!strcmp(m->path, "/usb")) {
        if (expected && expected != epoch) return SYS_EBUSY;
        ++usb_stat_count; /* after USBFS's epoch check; chip would be used now */
        if (swap_during_stat) { ++epoch; swap_during_stat = 0; }
    }
    if (!strcmp(p, "/exists")) { *st = (struct nn_stat){ .type = NN_TYPE_FILE, .size = 1 }; return 0; }
    if (!strcmp(p, "/new")) return SYS_ENOENT;
    *st = (struct nn_stat){ .type = !strcmp(p, "/") || !strcmp(p, "/d") ? NN_TYPE_DIR : type, .size = 1 };
    return 0;
}
static int remove_entry(struct mount *m, const char *p)
{
    if (!strcmp(m->path, "/") && !strncmp(p, "/.ne", 4)) { ++stage_removed; return 0; }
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
    if (!strcmp(m->path, "/")) {
        CHECK(!strncmp(a, "/.ne", 4));
        CHECK(!strcmp(b, "/replace"));
        CHECK_EQ_INT(stage_closed, staging);
        if (replace_rename_fail) return SYS_EIO;
        ++replaced;
        replacement_size = 3;
        return 0;
    }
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
    if (!strcmp(m->path, "/") && !strncmp(p, "/.ne", 4)) {
        CHECK_EQ_INT(flags, O_WRONLY | O_CREAT | O_EXCL);
        ++staging;
        f->priv = &staging;
        return 0;
    }
    if (flags & O_CREAT) {
        CHECK_EQ_INT(flags, O_WRONLY | O_CREAT | O_EXCL);
        CHECK_EQ_INT(expected, epoch);
        ++creates;
    }
    return 0;
}
static int close_entry(struct file *f)
{
    if (f->priv == &staging) { ++stage_closed; if (replace_close_fail) return SYS_EIO; }
    return 0;
}
static int write_entry(struct file *f, const void *p, uint32_t n)
{
    (void)p;
    if (failed_write) return SYS_EIO;
    if (f->priv == &staging && n > 1) return 1; /* exercise partial writes */
    return (int)n;
}

const struct fs_ops usbfs_ops = {
    .stat = stat, .remove = remove_entry, .rename = rename_entry, .open = open_entry,
    .mkdir = mkdir_entry, .close = close_entry, .write = write_entry
};
const struct fs_ops lfs_ops = {
    .stat = stat, .remove = remove_entry, .mkdir = mkdir_entry, .rename = rename_entry,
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

/* fsd adapter coverage; test_rootfs exercises these operations on littlefs. */
static int http_end_calls, reap_result;
static struct file *current_http;
int rootfs_stage_begin(struct file *f, const char *path)
{
    CHECK(!strcmp(path, NN_HTTP_STAGE_PREFIX "0.tmp"));
    CHECK_EQ_INT(f->flags, O_WRONLY | O_CREAT | O_EXCL);
    CHECK(f->mnt->ops == &lfs_ops);
    current_http = f;
    return 0;
}
int rootfs_stage_end(struct file *f, const char *to)
{
    CHECK(f == current_http && !strcmp(to, "/home/result"));
    ++http_end_calls;
    return SYS_EIO;
}
int rootfs_stage_reap(const char *path)
{
    CHECK(!strcmp(path, NN_HTTP_STAGE_PREFIX "0.tmp"));
    return reap_result;
}
static void http_job_test(void)
{
    const char *stage = NN_HTTP_STAGE_PREFIX "0.tmp";
    struct nn_fileguard before, after;
    CHECK_EQ_INT(vfs_fileguard("/replace", &before), 0);
    int fd = vfs_http_begin(stage);
    CHECK(fd >= 3 && vfs_fd_is_open(fd));
    CHECK_EQ_INT(vfs_fileguard("/replace", &after), 0);
    CHECK(before.revision != after.revision);
    CHECK_EQ_INT(vfs_http_end(fd, "/home/result"), SYS_EIO);
    CHECK(!vfs_fd_is_open(fd));
    CHECK_EQ_INT(vfs_http_end(fd, "/home/result"), SYS_EBADF);
    CHECK_EQ_INT(http_end_calls, 1);

    fd = vfs_http_begin(stage);
    CHECK_EQ_INT(vfs_dup2(fd, 1), 1);
    CHECK_EQ_INT(vfs_http_end(fd, "/home/result"), SYS_EBUSY);
    CHECK(!vfs_fd_is_open(fd) && vfs_fd_is_open(1));
    CHECK_EQ_INT(vfs_close(1), 0);
    CHECK_EQ_INT(http_end_calls, 1);

    CHECK_EQ_INT(vfs_fileguard("/replace", &before), 0);
    CHECK_EQ_INT(vfs_http_reap(stage), 0);
    CHECK_EQ_INT(vfs_fileguard("/replace", &after), 0);
    CHECK_EQ_INT(after.revision, before.revision);
    reap_result = 1;                /* a durable owned orphan got removed */
    CHECK_EQ_INT(vfs_http_reap(stage), 0);
    CHECK_EQ_INT(vfs_fileguard("/replace", &after), 0);
    CHECK(before.revision != after.revision);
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
    struct nn_moveguards mv;
    CHECK_EQ_INT(vfs_fileguard("/usb/a", &mv.from), 0);
    CHECK_EQ_INT(vfs_fileguard("/usb/A", &mv.to), 0);
    CHECK_EQ_INT(mv.from.path_tag, mv.to.path_tag);
    CHECK_EQ_INT(vfs_finish_move("/usb/a", "/usb/A", &mv), SYS_EINVAL);
    CHECK_EQ_INT(vfs_fileguard("/b", &mv.to), 0);
    CHECK_EQ_INT(vfs_mkdir("/other"), 0);
    CHECK_EQ_INT(vfs_finish_move("/usb/a", "/b", &mv), SYS_EBUSY);
    CHECK_EQ_INT(removes, 1); /* target volume revision invalidated */
    CHECK_EQ_INT(vfs_fileguard("/b", &mv.to), 0);
    journal = 1;
    CHECK_EQ_INT(vfs_finish_move("/usb/a", "/b", &mv), SYS_EBUSY);
    journal = 0;
    CHECK_EQ_INT(vfs_finish_move("/usb/a", "/b", &mv), 0);
    CHECK_EQ_INT(removes, 2);

    const struct nn_filedata bytes = { "abc", 3 };
    CHECK_EQ_INT(vfs_fileguard("/replace", &g), 0);
    uint32_t prior = g.revision;
    CHECK_EQ_INT(vfs_replacefile("/replace", &g, &bytes), 0);
    CHECK_EQ_INT(g.size, 3);
    CHECK(g.revision != prior);
    CHECK_EQ_INT(replaced, 1);
    CHECK_EQ_INT(vfs_mkdir("/unrelated"), 0);
    CHECK_EQ_INT(vfs_replacefile("/replace", &g, &bytes), SYS_EBUSY);
    CHECK_EQ_INT(staging, 1);
    CHECK_EQ_INT(vfs_fileguard("/replace", &g), 0);
    prior = g.revision;
    replace_close_fail = 1;
    CHECK_EQ_INT(vfs_replacefile("/replace", &g, &bytes), SYS_EIO);
    CHECK_EQ_INT(g.revision, prior);
    CHECK_EQ_INT(replaced, 1);
    CHECK_EQ_INT(stage_removed, 1);
    CHECK_EQ_INT(vfs_fileguard("/replace", &g), 0);
    replace_close_fail = 0;
    replace_rename_fail = 1;
    CHECK_EQ_INT(vfs_replacefile("/replace", &g, &bytes), SYS_EIO);
    CHECK_EQ_INT(replaced, 1);
    CHECK_EQ_INT(stage_removed, 2);
    CHECK_EQ_INT(vfs_fileguard("/usb/a", &g), 0);
    CHECK_EQ_INT(vfs_replacefile("/usb/a", &g, &bytes), SYS_EROFS);
    http_job_test();
    return check_summary("test_vfs_mutation");
}
