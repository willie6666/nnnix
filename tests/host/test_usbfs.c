/* SPDX-License-Identifier: GPL-3.0-or-later */
/* usbfs against a CH376S model: one open file at a time, relative opens walk
 * from the directory opened last, and a file's directory entry (its size)
 * changes only when it is closed with update_size. */
#include "../../fs/vfs.h"
#include "../../drivers/ch376.h"
#include "../../kernel/modules.h"
#include "check.h"
#include <stdlib.h>
#include <string.h>

struct mfile { char path[NN_PATH_MAX]; int used, dir; uint8_t data[256]; uint32_t size; };
static struct mfile disk[32];
static int cur = -1, fail_close, fail_open, fail_read;
static uint32_t commands, enum_steps, locates;   /* every chip command; listing steps */
static int enum_at = -1;                 /* disk index of the entry being listed */
uint32_t ch376_commands(void) { return commands; }
static char dir[NN_PATH_MAX];        /* directory opened last; "" is the root */
static uint32_t pos, live;           /* the open file's position and size as the chip knows them */

struct modules_state modules = { .ch376 = 1 };
static size_t open_allocation;
void *kmalloc(size_t n) { open_allocation = n; return malloc(n); }
void kfree(void *p) { free(p); }
void kprintf(const char *fmt, ...) { (void)fmt; }
void ch376_lock(void) { }
void ch376_unlock(void) { }
static int mock_media_event, drop_on_open;
int ch376_media_event(void) { int e = mock_media_event; mock_media_event = 0; return e; }
static int mounts, chip_mounted = 1;   /* the chip forgets its mount when its power goes */
static uint8_t enum_fail;              /* a status the listing gives instead (0: none) */
static int entry_length = 32;
int ch376_mount(void) { cur = -1; mounts++; chip_mounted = 1; return 0; }  /* RESET_ALL: the chip's open file is gone */

static int find(const char *path)
{
    for (int i = 0; i < 32; ++i) if (disk[i].used && !strcmp(disk[i].path, path)) return i;
    return -1;
}
static void full(const char *name, char *out)
{
    if (name[0] == '/') strcpy(out, name);
    else { strcpy(out, dir); strcat(out, "/"); strcat(out, name); }
}
static int add(const char *path, int is_dir)
{
    for (int i = 0; i < 32; ++i)
        if (!disk[i].used) { memset(&disk[i], 0, sizeof disk[i]); disk[i].used = 1; disk[i].dir = is_dir; strcpy(disk[i].path, path); return i; }
    return -1;
}

uint8_t ch376_open(const char *name)
{
    ++commands;
    enum_at = -1;
    if (drop_on_open && --drop_on_open == 0) mock_media_event = 1;
    if (fail_open && --fail_open == 0) return CH376_TIMEOUT;
    if (!chip_mounted) return CH376_TIMEOUT;     /* no disk: nothing opens */
    char p[NN_PATH_MAX * 2];
    full(name, p);
    cur = -1;
    if (!strcmp(p, "/")) { dir[0] = 0; return CH376_OPEN_DIR; }
    int i = find(p);
    if (i < 0) return CH376_MISS_FILE;
    if (disk[i].dir) { strcpy(dir, p); return CH376_OPEN_DIR; }
    cur = i; pos = 0; live = disk[i].size;
    return CH376_OK;
}
uint8_t ch376_create(const char *name)
{
    char p[NN_PATH_MAX * 2];
    full(name, p);
    cur = add(p, 0); pos = 0; live = 1;
    if (cur >= 0) { disk[cur].size = 1; disk[cur].data[0] = 0xff; }
    return cur < 0 ? CH376_TIMEOUT : CH376_OK;
}
uint8_t ch376_dir_create(const char *name)
{
    char p[NN_PATH_MAX * 2];
    full(name, p);
    return add(p, 1) < 0 ? CH376_TIMEOUT : CH376_OK;
}
uint8_t ch376_close(int update_size)
{
    ++commands;
    enum_at = -1;
    if (fail_close) { cur = -1; return CH376_TIMEOUT; }
    if (update_size && cur >= 0) disk[cur].size = live;
    cur = -1;
    return CH376_OK;
}
uint8_t ch376_zero_size(const char *name) { (void)name; if (cur < 0) return CH376_TIMEOUT; live = disk[cur].size = 0; return CH376_OK; }
static unsigned rename_calls, need_parent, parent_seen, parent_drop;
static uint8_t rename_error, parent_status;
uint8_t ch376_check_parent(uint32_t sector)
{
    CHECK_EQ_INT(sector, 123);
    CHECK(cur < 0);
    ++parent_seen;
    if (parent_drop) mock_media_event = 1;
    return parent_status;
}
uint8_t ch376_rename_open(const char *from, const char *to, uint32_t *sector)
{
    ++rename_calls;
    if (need_parent && !*sector) { *sector = 123; return CH376_NEED_PARENT; }
    if (need_parent) { CHECK_EQ_INT(*sector, 123); CHECK(parent_seen); }
    if (rename_error) return rename_error;
    if (cur < 0 || strcmp(strrchr(disk[cur].path, '/') + 1, from)) return CH376_BAD_DATA;
    char new_path[NN_PATH_MAX];
    strcpy(new_path, disk[cur].path);
    strcpy(strrchr(new_path, '/') + 1, to);
    if (find(new_path) >= 0) return CH376_BAD_DATA;
    strcpy(disk[cur].path, new_path);
    return CH376_OK;
}
uint8_t ch376_file_size(uint32_t *size) { *size = live; return CH376_OK; }
uint8_t ch376_byte_locate(uint32_t offset) { ++locates; pos = offset > live ? live : offset; return CH376_OK; }
uint8_t ch376_write(const void *buf, uint32_t len)
{
    if (cur < 0 || pos + len > sizeof disk[cur].data) return CH376_TIMEOUT;
    memcpy(disk[cur].data + pos, buf, len);
    pos += len;
    if (pos > live) live = pos;
    return CH376_OK;
}
uint8_t ch376_read(void *buf, uint32_t len, uint32_t *got)
{
    *got = len < live - pos ? len : live - pos;
    memcpy(buf, disk[cur].data + pos, *got);
    pos += *got;
    if (fail_read) { --fail_read; return CH376_TIMEOUT; }
    return CH376_OK;
}
uint8_t ch376_erase_open(void) { if (cur >= 0) disk[cur].used = 0; cur = -1; return CH376_OK; }
/* Listing the directory opened last: the entries whose parent it is. */
static int in_dir(int i)
{
    const char *slash = strrchr(disk[i].path, '/');
    return disk[i].used && (size_t)(slash - disk[i].path) == strlen(dir) && !strncmp(disk[i].path, dir, strlen(dir));
}
static uint8_t enum_from(int i)
{
    ++enum_steps;
    while (i < 32 && !in_dir(i)) ++i;
    enum_at = i < 32 ? i : -1;
    return enum_at >= 0 ? CH376_ENTRY_READY : CH376_MISS_FILE;
}
uint8_t ch376_enum_first(const char *pattern) { (void)pattern; ++commands; return enum_fail ? enum_fail : enum_from(0); }
uint8_t ch376_enum_next(void)
{
    ++commands;
    if (enum_fail) return enum_fail;
    return enum_at < 0 ? CH376_MISS_FILE : enum_from(enum_at + 1);
}
int ch376_read_entry(uint8_t entry[32])
{
    ++commands;
    memset(entry, ' ', 11);
    memset(entry + 11, 0, 21);
    const char *n = strrchr(disk[enum_at].path, '/') + 1, *dot = strchr(n, '.');
    for (int i = 0; i < 8 && n[i] && n + i != dot; ++i) entry[i] = (uint8_t)n[i];
    if (dot) for (int i = 0; i < 3 && dot[1 + i]; ++i) entry[8 + i] = (uint8_t)dot[1 + i];
    entry[11] = disk[enum_at].dir ? 0x10 : 0x20;
    entry[28] = (uint8_t)disk[enum_at].size;
    return entry_length;
}
uint8_t ch376_disk_query(uint32_t *total, uint32_t *free_sectors) { *total = *free_sectors = 0; return CH376_OK; }

static struct mount usb = { "/usb", &usbfs_ops, 0, 1 };

static int open_file(const char *path, int flags, struct file *f)
{
    memset(f, 0, sizeof *f);
    f->mnt = &usb;
    f->flags = (uint16_t)flags;
    return usbfs_ops.open(&usb, path, flags, f);
}

/* Keep a short and a near-limit name alive across chip file switches. The
 * caller's path is scratch; the handle must own the normalized copy. */
static void handle_paths(void)
{
    static const char *const parts[] =
        { "/AAAA0001.ABC", "/AAAA0002.AB", "/AAAA0003.AB", "/AAAA0004.AB", "/LEAF0005.ABC" };
    int ids[5];
    char path[NN_PATH_MAX] = "";
    for (unsigned i = 0; i < 5; ++i) {
        strcat(path, parts[i]);
        ids[i] = add(path, i != 4);
        CHECK(ids[i] >= 0);
        if (ids[i] < 0) return;
    }
    strcpy((char *)disk[ids[4]].data, "z");
    disk[ids[4]].size = 1;
    struct file leaf, root;
    CHECK_EQ_INT(open_file("", O_RDONLY, &root), 0);       /* canonical "/" */
    size_t small = open_allocation;
    CHECK_EQ_INT(usbfs_ops.close(&root), 0);
    CHECK_EQ_INT(strlen(path), NN_PATH_MAX - 2);
    CHECK_EQ_INT(open_file(path + 1, O_RDONLY, &leaf), 0); /* to83 adds the leading slash */
    CHECK(open_allocation > small && open_allocation <= small + NN_PATH_MAX);
    path[1] = 'X';
    CHECK_EQ_INT(open_file("///", O_RDONLY, &root), 0);
    char c = 0;
    CHECK_EQ_INT(usbfs_ops.read(&leaf, &c, 1), 1);
    CHECK_EQ_INT(c, 'z');
    CHECK_EQ_INT(usbfs_ops.close(&leaf), 0);
    CHECK_EQ_INT(usbfs_ops.close(&root), 0);

    char slashes[NN_PATH_MAX * 3];
    memset(slashes, '/', sizeof slashes - 1);
    slashes[sizeof slashes - 1] = 0;
    CHECK_EQ_INT(open_file(slashes, O_RDONLY, &root), 0);
    CHECK(open_allocation <= small + NN_PATH_MAX);         /* request is bounded */
    CHECK_EQ_INT(usbfs_ops.close(&root), 0);
    for (unsigned i = 0; i < 5; ++i) disk[ids[i]].used = 0;
}

int main(void)
{
    handle_paths();
    struct file a, b;
    char buf[64];

    /* R7: at most six path components; never a longer copy into walk()'s name. */
    const char *dirs[] = { "/A", "/A/B", "/A/B/C", "/A/B/C/D", "/A/B/C/D/E", "/A/B/C/D/E/F" };
    for (int i = 0; i < 6; ++i) CHECK_EQ_INT(usbfs_ops.mkdir(&usb, dirs[i]), 0);
    CHECK_EQ_INT(usbfs_ops.mkdir(&usb, "/A/B/C/D/E/F/G"), SYS_ENAMETOOLONG);
    CHECK_EQ_INT(open_file("/A/B/C/D/E/F/12345678.ABC", O_RDONLY, &a), SYS_ENAMETOOLONG);
    CHECK_EQ_INT(open_file("/a/b/c/d/e/f/x.txt", O_WRONLY | O_CREAT, &a), SYS_ENAMETOOLONG);
    struct nn_stat st;
    CHECK_EQ_INT(usbfs_ops.stat(&usb, "/A/B/C/D/E/F/G/H/I/J.TXT", &st), SYS_ENAMETOOLONG);
    CHECK_EQ_INT(open_file("/A/B/C/D/E/X.TXT", O_WRONLY | O_CREAT, &a), 0);
    CHECK_EQ_INT(usbfs_ops.close(&a), 0);

    /* FILE_CREATE initially makes a one-byte dir entry; no writes are
     * needed to create an empty file, and EXCL must not delete that entry. */
    CHECK_EQ_INT(usbfs_ops.stat(&usb, "/A/B/C/D/E/X.TXT", &st), 0);
    CHECK_EQ_INT(st.size, 0);
    CHECK_EQ_INT(open_file("/a/b/c/d/e/x.txt", O_RDONLY, &a), 0);
    CHECK_EQ_INT(usbfs_ops.read(&a, buf, sizeof buf), 0);
    CHECK_EQ_INT(usbfs_ops.close(&a), 0);
    CHECK_EQ_INT(open_file("/a/b/c/d/e/x.txt", O_WRONLY | O_CREAT | O_EXCL, &a), SYS_EEXIST);

    /* R11: two appending handles see each other's data. */
    CHECK_EQ_INT(open_file("/LOG.TXT", O_WRONLY | O_CREAT | O_APPEND, &a), 0);
    CHECK_EQ_INT(open_file("/LOG.TXT", O_WRONLY | O_APPEND, &b), 0);
    CHECK_EQ_INT(usbfs_ops.write(&a, "A", 1), 1);
    CHECK_EQ_INT(usbfs_ops.write(&b, "B", 1), 1);
    CHECK_EQ_INT(usbfs_ops.write(&a, "C", 1), 1);
    CHECK_EQ_INT(usbfs_ops.lseek(&b, 0, SEEK_END), 3);
    CHECK_EQ_INT(usbfs_ops.close(&a), 0);
    CHECK_EQ_INT(usbfs_ops.close(&b), 0);
    CHECK_EQ_INT(open_file("/LOG.TXT", O_RDONLY, &a), 0);
    uint32_t initial_commands = commands, initial_locates = locates;
    CHECK_EQ_INT(usbfs_ops.read(&a, buf, 1), 1);
    CHECK_EQ_INT(usbfs_ops.read(&a, buf + 1, 1), 1);
    CHECK_EQ_INT(usbfs_ops.read(&a, buf + 2, 1), 1);
    CHECK(!memcmp(buf, "ABC", 3));
    CHECK_EQ_INT(commands, initial_commands);          /* no reopen after open */
    CHECK_EQ_INT(locates, initial_locates + 1);         /* one seek for three sequential reads */
    CHECK_EQ_INT(usbfs_ops.lseek(&a, 1, SEEK_SET), 1);
    CHECK_EQ_INT(usbfs_ops.read(&a, buf, 1), 1);
    CHECK_EQ_INT(buf[0], 'B');
    CHECK_EQ_INT(locates, initial_locates + 2);
    fail_read = 1;                                      /* chip advances but transfer reports an error */
    CHECK_EQ_INT(usbfs_ops.read(&a, buf, 1), SYS_EIO);
    CHECK_EQ_INT(usbfs_ops.read(&a, buf, 1), 1);
    CHECK_EQ_INT(buf[0], 'C');
    CHECK_EQ_INT(locates, initial_locates + 3);
    CHECK_EQ_INT(usbfs_ops.close(&a), 0);

    /* A second handle grows the file, then the first seeks to the new end. */
    CHECK_EQ_INT(open_file("/LOG.TXT", O_RDONLY, &a), 0);
    CHECK_EQ_INT(open_file("/LOG.TXT", O_WRONLY | O_APPEND, &b), 0);
    CHECK_EQ_INT(usbfs_ops.write(&b, "D", 1), 1);
    CHECK_EQ_INT(usbfs_ops.close(&b), 0);
    CHECK_EQ_INT(usbfs_ops.lseek(&a, 4, SEEK_SET), 4);
    CHECK_EQ_INT(usbfs_ops.close(&a), 0);
    int old_log = find("/LOG.TXT");
    CHECK_EQ_INT(disk[old_log].size, 4);
    CHECK_EQ_INT(open_file("/LOG.TXT", O_WRONLY | O_TRUNC, &a), SYS_ENOTSUP);
    CHECK_EQ_INT(find("/LOG.TXT"), old_log);
    CHECK_EQ_INT(disk[old_log].size, 4);
    CHECK_EQ_INT(usbfs_ops.remove(&usb, "/LOG.TXT"), 0);
    CHECK_EQ_INT(open_file("/LOG.TXT", O_WRONLY | O_TRUNC | O_CREAT, &a), 0);
    CHECK_EQ_INT(usbfs_ops.write(&a, "ABC", 3), 3);
    CHECK_EQ_INT(usbfs_ops.close(&a), 0);

    /* R9: a failed write-back is reported by close, also when it happened
     * while switching to another file. */
    CHECK_EQ_INT(open_file("/X.TXT", O_WRONLY | O_CREAT, &a), 0);
    CHECK_EQ_INT(usbfs_ops.write(&a, "data", 4), 4);
    fail_close = 1;
    CHECK_EQ_INT(usbfs_ops.close(&a), SYS_EIO);
    fail_close = 0;
    CHECK_EQ_INT(open_file("/Y.TXT", O_WRONLY | O_CREAT, &a), 0);
    CHECK_EQ_INT(open_file("/LOG.TXT", O_RDONLY, &b), 0);
    CHECK_EQ_INT(usbfs_ops.write(&a, "data", 4), 4);
    fail_close = 1;
    CHECK_EQ_INT(usbfs_ops.read(&b, buf, sizeof buf), 3);  /* switches files: a's write-back fails */
    fail_close = 0;
    CHECK_EQ_INT(usbfs_ops.close(&b), 0);
    CHECK_EQ_INT(usbfs_ops.close(&a), SYS_EIO);
    CHECK_EQ_INT(open_file("/Y.TXT", O_RDONLY, &a), 0);  /* a clean file closes cleanly */
    CHECK_EQ_INT(usbfs_ops.close(&a), 0);

    /* R35: before the diag bench resets the chip, the open file is written
     * back; old handles are not allowed to assume continuity across reset. */
    CHECK_EQ_INT(open_file("/D.TXT", O_WRONLY | O_CREAT, &a), 0);
    CHECK_EQ_INT(open_file("/LOG.TXT", O_RDONLY, &b), 0);
    CHECK_EQ_INT(usbfs_ops.write(&a, "dirty", 5), 5);
    CHECK_EQ_INT(usbfs_release(), 0);
    ch376_mount();                                    /* the bench */
    CHECK_EQ_INT(disk[find("/D.TXT")].size, 5);
    CHECK_EQ_INT(usbfs_ops.read(&b, buf, sizeof buf), SYS_EIO);
    CHECK_EQ_INT(usbfs_ops.write(&a, "!", 1), SYS_EIO);
    CHECK_EQ_INT(usbfs_ops.close(&a), 0);
    CHECK_EQ_INT(usbfs_ops.close(&b), 0);
    CHECK_EQ_INT(disk[find("/D.TXT")].size, 5);
    /* A failed write-back stops the bench and is reported by close too. */
    CHECK_EQ_INT(open_file("/E.TXT", O_WRONLY | O_CREAT, &a), 0);
    CHECK_EQ_INT(usbfs_ops.write(&a, "data", 4), 4);
    fail_close = 1;
    CHECK_EQ_INT(usbfs_release(), SYS_EIO);
    fail_close = 0;
    CHECK_EQ_INT(usbfs_ops.close(&a), SYS_EIO);
    CHECK_EQ_INT(usbfs_release(), 0);                 /* nothing open: nothing to write back */

    /* O9: a listing goes on where it stopped (N steps for N entries) while
     * nothing else uses the chip, and starts again correctly when something does. */
    CHECK_EQ_INT(usbfs_ops.mkdir(&usb, "/L"), 0);
    for (int i = 0; i < 10; ++i) {
        char name[16];
        snprintf(name, sizeof name, "/L/F%d.TXT", i);
        CHECK_EQ_INT(open_file(name, O_WRONLY | O_CREAT, &a), 0);
        CHECK_EQ_INT(usbfs_ops.close(&a), 0);
    }
    struct nn_dirent de;
    char seen[200] = "";
    CHECK_EQ_INT(open_file("/L", O_RDONLY, &a), 0);
    enum_steps = 0;
    while (usbfs_ops.readdir(&a, &de) == 1) { strcat(seen, de.name); strcat(seen, " "); }
    CHECK(!strcmp(seen, "f0.txt f1.txt f2.txt f3.txt f4.txt f5.txt f6.txt f7.txt f8.txt f9.txt "));
    CHECK_EQ_INT(enum_steps, 11);                     /* ten entries and the end */
    CHECK_EQ_INT(usbfs_ops.close(&a), 0);
    CHECK_EQ_INT(open_file("/L", O_RDONLY, &a), 0);
    CHECK_EQ_INT(open_file("/LOG.TXT", O_RDONLY, &b), 0);
    seen[0] = 0;
    for (int i = 0; usbfs_ops.readdir(&a, &de) == 1; ++i) {
        strcat(seen, de.name); strcat(seen, " ");
        if (i == 3) CHECK_EQ_INT(usbfs_ops.read(&b, buf, sizeof buf), 3);   /* the chip is used meanwhile */
    }
    CHECK(!strcmp(seen, "f0.txt f1.txt f2.txt f3.txt f4.txt f5.txt f6.txt f7.txt f8.txt f9.txt "));
    CHECK_EQ_INT(usbfs_ops.close(&b), 0);
    CHECK_EQ_INT(usbfs_ops.close(&a), 0);

    /* R62: a listing that fails is an error, not the end of the directory;
     * and rmdir does not take it for an empty directory. */
    CHECK_EQ_INT(open_file("/L", O_RDONLY, &a), 0);
    enum_fail = CH376_TIMEOUT;
    CHECK_EQ_INT(usbfs_ops.readdir(&a, &de), SYS_EIO);
    CHECK_EQ_INT(usbfs_ops.remove(&usb, "/L"), SYS_EBUSY);
    enum_fail = 0;
    CHECK_EQ_INT(usbfs_ops.readdir(&a, &de), 1);
    CHECK_EQ_INT(usbfs_ops.close(&a), 0);
    CHECK_EQ_INT(usbfs_ops.remove(&usb, "/L"), SYS_ENOTEMPTY);

    /* A short/oversized FAT entry must not be interpreted or advance the handle. */
    CHECK_EQ_INT(open_file("/L", O_RDONLY, &a), 0);
    for (int n = 0; n <= 33; ++n) {
        if (n == 32) continue;
        entry_length = n;
        CHECK_EQ_INT(usbfs_ops.readdir(&a, &de), SYS_EIO);
        CHECK_EQ_INT(a.pos, 0);
    }
    entry_length = 32;
    CHECK_EQ_INT(usbfs_ops.readdir(&a, &de), 1);
    CHECK(!strcmp(de.name, "f0.txt"));
    CHECK_EQ_INT(usbfs_ops.close(&a), 0);

    /* A failed directory lookup must not be followed by a create. */
    fail_open = 1;
    CHECK_EQ_INT(usbfs_ops.mkdir(&usb, "/BROKEN"), SYS_EIO);
    CHECK_EQ_INT(find("/BROKEN"), -1);

    CHECK_EQ_INT(open_file("/NEW.DIR", O_RDONLY | O_CREAT | O_DIRECTORY, &a), SYS_ENOENT);
    CHECK_EQ_INT(find("/NEW.DIR"), -1);
    fail_close = 1;
    CHECK_EQ_INT(open_file("/FAIL.TXT", O_WRONLY | O_CREAT, &a), SYS_EIO);
    fail_close = 0;

    /* R63: seeks are checked without signed overflow; unknown whence refused. */
    CHECK_EQ_INT(open_file("/LOG.TXT", O_RDONLY, &a), 0);
    CHECK_EQ_INT(usbfs_ops.lseek(&a, 2, SEEK_SET), 2);
    CHECK_EQ_INT(usbfs_ops.lseek(&a, INT32_MAX, SEEK_CUR), SYS_EINVAL);
    CHECK_EQ_INT(usbfs_ops.lseek(&a, INT32_MIN, SEEK_CUR), SYS_EINVAL);
    CHECK_EQ_INT(usbfs_ops.lseek(&a, INT32_MAX, SEEK_END), SYS_EINVAL);
    CHECK_EQ_INT(usbfs_ops.lseek(&a, -1, SEEK_SET), SYS_EINVAL);
    CHECK_EQ_INT(usbfs_ops.lseek(&a, 0, 3), SYS_EINVAL);
    CHECK_EQ_INT(usbfs_ops.lseek(&a, 0, -1), SYS_EINVAL);
    CHECK_EQ_INT(usbfs_ops.lseek(&a, 100, SEEK_SET), 3);       /* no holes: the end */
    CHECK_EQ_INT(usbfs_ops.lseek(&a, -1, SEEK_END), 2);
    CHECK_EQ_INT(vfs_seek_pos(0, 0, INT32_MAX, SEEK_SET), INT32_MAX);
    CHECK_EQ_INT(vfs_seek_pos(UINT32_MAX, 0, INT32_MIN, SEEK_CUR), INT32_MAX);
    CHECK_EQ_INT(vfs_seek_pos(UINT32_MAX, 0, -1, SEEK_CUR), SYS_EINVAL);           /* above INT32_MAX */
    CHECK_EQ_INT(usbfs_ops.close(&a), 0);

    /* R61: the module loses its power with files closed, and with one open
     * and written: the next use mounts again; the old handle fails, its
     * close reports the data that may be lost; new opens work. */
    CHECK_EQ_INT(open_file("/OLD.TXT", O_WRONLY | O_CREAT, &b), 0);
    CHECK_EQ_INT(usbfs_ops.write(&b, "xy", 2), 2);
    int before = mounts;
    modules.ch376 = 0; chip_mounted = 0; cur = -1;                         /* power off */
    CHECK_EQ_INT(open_file("/LOG.TXT", O_RDONLY, &a), SYS_ENODEV);
    modules.ch376 = 2;                                                       /* power on: a new number */
    CHECK_EQ_INT(open_file("/LOG.TXT", O_RDONLY, &a), 0);
    CHECK_EQ_INT(mounts, before + 1);
    CHECK_EQ_INT(usbfs_ops.read(&a, buf, sizeof buf), 3);
    CHECK_EQ_INT(usbfs_ops.close(&a), 0);
    CHECK_EQ_INT(usbfs_ops.write(&b, "z", 1), SYS_EIO);           /* opened before: fails */
    CHECK_EQ_INT(usbfs_ops.close(&b), SYS_EIO);                   /* its data may be lost */
    modules.ch376 = 3; chip_mounted = 0; cur = -1;                /* off and on between two uses */
    CHECK_EQ_INT(open_file("/LOG.TXT", O_RDONLY, &a), 0);
    CHECK_EQ_INT(mounts, before + 2);
    CHECK_EQ_INT(usbfs_ops.close(&a), 0);

    /* R68: no filesystem call between 63 disconnect/reconnect pairs. The
     * module's number is reused, but every old handle must stay invalid. */
    struct file old_read, old_write, old_dir;
    CHECK_EQ_INT(open_file("/LOG.TXT", O_RDONLY, &old_read), 0);
    CHECK_EQ_INT(open_file("/L", O_RDONLY, &old_dir), 0);
    CHECK_EQ_INT(usbfs_ops.readdir(&old_dir, &de), 1);
    CHECK_EQ_INT(open_file("/WRAP.TXT", O_WRONLY | O_CREAT, &old_write), 0);
    CHECK_EQ_INT(usbfs_ops.write(&old_write, "lost", 4), 4);
    uint8_t original = modules.ch376;
    for (int round = 0; round < 2; ++round) {
        for (int i = 0; i < 63; ++i) {
            uint8_t previous = modules.ch376;
            usbfs_media_lost();       /* modules_poll, including a rail loss */
            modules.ch376 = 0; chip_mounted = 0; cur = -1;
            modules.ch376 = (uint8_t)(previous % 63u + 1u);
        }
        CHECK_EQ_INT(modules.ch376, original);
        before = mounts;
        CHECK_EQ_INT(open_file("/LOG.TXT", O_RDONLY, &a), 0);
        CHECK_EQ_INT(mounts, before + 1);
        CHECK_EQ_INT(usbfs_ops.read(&a, buf, sizeof buf), 3);
        CHECK(!memcmp(buf, "ABC", 3));
        CHECK_EQ_INT(usbfs_ops.read(&old_read, buf, sizeof buf), SYS_EIO);
        CHECK_EQ_INT(usbfs_ops.write(&old_write, "bad", 3), SYS_EIO);
        CHECK_EQ_INT(usbfs_ops.readdir(&old_dir, &de), SYS_EIO);
        CHECK_EQ_INT(usbfs_ops.lseek(&old_read, 0, SEEK_SET), SYS_EIO);
        CHECK_EQ_INT(usbfs_ops.lseek(&old_read, 0, SEEK_CUR), SYS_EIO);
        CHECK_EQ_INT(usbfs_ops.lseek(&old_read, 0, SEEK_END), SYS_EIO);
        CHECK_EQ_INT(usbfs_ops.lseek(&old_dir, 0, SEEK_SET), SYS_EIO);
        CHECK_EQ_INT(usbfs_ops.lseek(&old_dir, 0, SEEK_END), SYS_EIO);
        CHECK_EQ_INT(usbfs_ops.close(&a), 0);
    }
    CHECK_EQ_INT(usbfs_ops.close(&old_read), 0);
    CHECK_EQ_INT(usbfs_ops.close(&old_dir), 0);
    CHECK_EQ_INT(usbfs_ops.close(&old_write), SYS_EIO);
    CHECK_EQ_INT(disk[find("/WRAP.TXT")].size, 0);  /* stale dirty data was never written back */

    /* Close/release can be the first operation after loss too. Neither may
     * issue a write-back to the replacement medium. */
    for (int release = 0; release < 2; ++release) {
        CHECK_EQ_INT(open_file("/WRAP.TXT", O_WRONLY, &a), 0);
        CHECK_EQ_INT(usbfs_ops.write(&a, "lost", 4), 4);
        usbfs_media_lost();
        chip_mounted = 0; cur = -1;
        uint32_t before_commands = commands;
        if (release) CHECK_EQ_INT(usbfs_release(), SYS_EIO);
        CHECK_EQ_INT(usbfs_ops.close(&a), SYS_EIO);
        CHECK_EQ_INT(commands, before_commands);
        CHECK_EQ_INT(disk[find("/WRAP.TXT")].size, 0);
    }
    /* Mount operation reached by vfs_rename(): same-parent only, and
     * suffix/letter case is normalized without replacing anything. */
    int id = add("/REN.TXT", 0);
    CHECK(id >= 0);
    memcpy(disk[id].data, "abc", 3);
    disk[id].size = 3;
    CHECK_EQ_INT(usbfs_ops.rename(&usb, "/ren.txt", "/REN.TXT"), 0);
    CHECK_EQ_INT(rename_calls, 0);
    CHECK_EQ_INT(usbfs_ops.rename(&usb, "/none.txt", "/NONE.TXT"), SYS_ENOENT);
    CHECK_EQ_INT(usbfs_ops.rename(&usb, "/ren.txt", "/L/NEW.TXT"), SYS_EXDEV);
    CHECK_EQ_INT(usbfs_ops.rename(&usb, "/ren.txt", "/L"), SYS_EEXIST);
    CHECK_EQ_INT(usbfs_ops.rename(&usb, "/L", "/NEW"), SYS_EISDIR);
    CHECK_EQ_INT(usbfs_ops.rename(&usb, "/ren.txt", "/TOOLONGNAME.TXT"), SYS_ENAMETOOLONG);
    CHECK_EQ_INT(open_file("/ren.txt", O_RDONLY, &a), 0);
    CHECK_EQ_INT(usbfs_ops.rename(&usb, "/ren.txt", "/NEW.TXT"), SYS_EBUSY);
    CHECK_EQ_INT(usbfs_ops.close(&a), 0);
    CHECK_EQ_INT(rename_calls, 0);
    rename_error = CH376_UNSUPPORTED;
    CHECK_EQ_INT(usbfs_ops.rename(&usb, "/ren.txt", "/NEW.TXT"), SYS_ENOTSUP);
    rename_error = CH376_READONLY;
    CHECK_EQ_INT(usbfs_ops.rename(&usb, "/ren.txt", "/NEW.TXT"), SYS_EROFS);
    rename_error = CH376_TIMEOUT;
    CHECK_EQ_INT(usbfs_ops.rename(&usb, "/ren.txt", "/NEW.TXT"), SYS_EIO);
    CHECK_EQ_INT(find("/REN.TXT"), id);
    CHECK_EQ_INT(find("/NEW.TXT"), -1);
    rename_error = 0;
    CHECK_EQ_INT(usbfs_ops.rename(&usb, "/ren.txt", "/NEW.TXT"), 0);
    CHECK_EQ_INT(find("/REN.TXT"), -1);
    CHECK_EQ_INT(find("/NEW.TXT"), id);
    CHECK_EQ_INT(open_file("/NEW.TXT", O_RDONLY, &a), 0);
    CHECK_EQ_INT(usbfs_ops.read(&a, buf, 3), 3);
    CHECK(!memcmp(buf, "abc", 3));
    CHECK_EQ_INT(usbfs_ops.close(&a), 0);

    /* A sector-boundary rename needs a parent check and reopening the exact
     * source. Remount or refused predecessor must not issue second rename. */
    need_parent = 1; parent_seen = 0; parent_status = CH376_UNSUPPORTED;
    unsigned calls = rename_calls;
    CHECK_EQ_INT(usbfs_ops.rename(&usb, "/NEW.TXT", "/REN.TXT"), SYS_ENOTSUP);
    CHECK_EQ_INT(rename_calls, calls + 1);
    CHECK_EQ_INT(parent_seen, 1);
    CHECK_EQ_INT(find("/NEW.TXT"), id);
    parent_drop = 1; parent_status = CH376_OK;
    uint32_t epoch, fresh;
    CHECK_EQ_INT(usbfs_epoch(&epoch), 0);
    usbfs_expect(epoch);
    CHECK_EQ_INT(usbfs_ops.rename(&usb, "/NEW.TXT", "/REN.TXT"), SYS_EIO);
    CHECK_EQ_INT(rename_calls, calls + 2);
    CHECK_EQ_INT(usbfs_epoch(&fresh), SYS_EBUSY);    /* cannot reuse a guarded op after disconnect */
    CHECK_EQ_INT(find("/NEW.TXT"), id);
    usbfs_expect(0);
    CHECK_EQ_INT(usbfs_epoch(&fresh), 0);
    CHECK(fresh != epoch);
    parent_drop = 0;
    CHECK_EQ_INT(usbfs_ops.rename(&usb, "/NEW.TXT", "/REN.TXT"), 0);
    CHECK_EQ_INT(rename_calls, calls + 4);
    CHECK_EQ_INT(find("/REN.TXT"), id);

    CHECK_EQ_INT(open_file("/REN.TXT", O_RDONLY, &a), 0);
    CHECK_EQ_INT(usbfs_ops.remove(&usb, "/REN.TXT"), SYS_EBUSY);
    CHECK_EQ_INT(open_file("/REN.TXT", O_WRONLY | O_TRUNC, &b), SYS_EBUSY);
    CHECK_EQ_INT(find("/REN.TXT"), id);
    CHECK_EQ_INT(usbfs_ops.close(&a), 0);
    CHECK_EQ_INT(usbfs_remove_regular(&usb, "/L"), SYS_EISDIR);
    CHECK_EQ_INT(usbfs_remove_regular(&usb, "/REN.TXT"), 0);
    CHECK_EQ_INT(find("/REN.TXT"), -1);
    CHECK_EQ_INT(usbfs_ops.mkdir(&usb, "/EMPTY"), 0);
    CHECK_EQ_INT(open_file("/EMPTY.Z", O_WRONLY | O_CREAT, &a), 0);
    CHECK_EQ_INT(usbfs_ops.close(&a), 0);
    CHECK_EQ_INT(open_file("/EMPTY.Z", O_WRONLY | O_TRUNC, &a), 0);
    CHECK_EQ_INT(usbfs_ops.close(&a), 0);
    drop_on_open = 2; /* reopen after type check */
    int old_mounts = mounts;
    CHECK_EQ_INT(usbfs_ops.remove(&usb, "/EMPTY.Z"), SYS_EIO);
    CHECK(find("/EMPTY.Z") >= 0);
    CHECK_EQ_INT(mounts, old_mounts);
    drop_on_open = 3; /* after type and emptiness checks */
    CHECK_EQ_INT(usbfs_ops.remove(&usb, "/EMPTY"), SYS_EIO);
    CHECK(find("/EMPTY") >= 0);
    CHECK_EQ_INT(mounts, old_mounts + 1);
    drop_on_open = 2; /* parent lookup after existence check */
    CHECK_EQ_INT(usbfs_ops.mkdir(&usb, "/NOSWAP"), SYS_EIO);
    CHECK_EQ_INT(find("/NOSWAP"), -1);
    CHECK_EQ_INT(mounts, old_mounts + 2);
    drop_on_open = 2;
    CHECK_EQ_INT(open_file("/NOSWAP.TXT", O_WRONLY | O_CREAT, &a), SYS_EIO);
    CHECK_EQ_INT(find("/NOSWAP.TXT"), -1);
    CHECK_EQ_INT(mounts, old_mounts + 3);
    return check_summary("test_usbfs");
}
