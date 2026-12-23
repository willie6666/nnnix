/* SPDX-License-Identifier: GPL-3.0-or-later */
/* "/usb": the FAT drive behind the CH376S, which can only have one file open.
 * Each open file remembers its 8.3 path and position; the chip is switched to
 * whichever file is being used (reopen + seek). Names are case-insensitive:
 * they are stored upper case and listed lower case. Runs in fsd. */
#include "vfs.h"
#include "../drivers/ch376.h"
#include "../kernel/klog.h"
#include "../kernel/kmem.h"
#include "../kernel/modules.h"
#include "../lib/string.h"

#define MAX_DEPTH 6

struct ufile {
    struct ufile *next;              /* all open handles, including inactive files/directories */
    uint32_t size;
    uint8_t gen;                     /* mount_gen when opened */
    uint8_t dir, dirty;
    int8_t error;                    /* a write-back that failed while switching files, for close */
    char path[];                     /* owned uppercase 8.3 path; one allocation per open */
};

static struct ufile *current;        /* file the chip has open */
static uint32_t current_pos;        /* UINT32_MAX after an uncertain transfer */
static struct ufile *listing;        /* directory the chip is listing (u_readdir) */
static uint32_t listing_pos, listing_mark;
/* 0, or modules.ch376 when the drive was mounted (review R61): files opened
 * under another mount fail rather than reach whatever is mounted now. */
static uint8_t mounted;
static uint32_t medium_epoch, expected_epoch; /* one serialized fsd request */
static struct ufile *opened;
static volatile uint8_t media_lost;  /* sticky until fsd invalidates all handles under the chip lock */

/* kd only records the event: it must not traverse fsd's handle list. Keeping
 * this set across reconnects also catches a complete 1-63 generation wrap. */
void usbfs_media_lost(void) { media_lost = 1; }

static int invalidate(void)
{
    int event = modules.ch376 && ch376_media_event();
    if (!media_lost && !event && !(mounted && mounted != modules.ch376)) return 0;
    media_lost = 0;
    for (struct ufile *u = opened; u; u = u->next) {
        u->gen = 0;                  /* never assigned to a new handle: cannot revive */
        if (u->dirty) u->error = SYS_EIO;
        u->dirty = 0;
    }
    current = listing = 0;           /* never write stale state back to a different medium */
    mounted = 0;
    return 1;
}

static int valid_char(char c)
{
    return (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || strchr("_-~!#$%&'()@^{}", c);
}

/* "/dir/file.txt" -> "/DIR/FILE.TXT", checking every component is 8.3 and
 * that there are at most MAX_DEPTH of them (walk() has room for that many). */
static int to83(const char *in, char *out)
{
    uint32_t o = 0, depth = 0;
    while (*in) {
        while (*in == '/') ++in;
        if (!*in) break;
        uint32_t base = 0, ext = 0, dot = 0;
        if (o + 14 >= NN_PATH_MAX || ++depth > MAX_DEPTH) return SYS_ENAMETOOLONG;
        out[o++] = '/';
        for (; *in && *in != '/'; ++in) {
            char c = *in >= 'a' && *in <= 'z' ? (char)(*in - 32) : *in;
            if (c == '.') { if (dot || !base) return SYS_EINVAL; dot = 1; out[o++] = c; continue; }
            if (!valid_char(c)) return SYS_EINVAL;
            if (dot ? ++ext > 3 : ++base > 8) return SYS_ENAMETOOLONG;
            out[o++] = c;
        }
        if (dot && !ext) return SYS_EINVAL;
    }
    if (!o) out[o++] = '/';
    out[o] = 0;
    return 0;
}

/* Walk a validated 8.3 path, keeping only one component on the stack. */
static uint8_t walk(const char *path, int skip_last)
{
    char name[14];
    unsigned depth = 0;
    while (*path == '/') ++path;
    while (*path) {
        unsigned n = 0;
        if (++depth > MAX_DEPTH) return 0xf1;
        if (depth == 1) name[n++] = '/';
        while (*path && *path != '/') {
            if (n == sizeof name - 1) return 0xf1;
            name[n++] = *path++;
        }
        while (*path == '/') ++path;
        if (skip_last && !*path) break;
        name[n] = 0;
        uint8_t s = ch376_open(name);
        if (!*path) return s;
        if (s != CH376_OPEN_DIR) {
            if (s == CH376_OK) ch376_close(0);
            return s == CH376_OK ? 0xf0 : s;
        }
    }
    return depth > 1 ? CH376_OPEN_DIR : ch376_open("/");
}

static const char *last_name(const char *path) { const char *s = strchr(path, 0); while (s > path && s[-1] != '/') --s; return s; }

static int status_error(uint8_t s)
{
    switch (s) {
    case CH376_MISS_FILE: return SYS_ENOENT;
    case 0xf0: return SYS_ENOTDIR;
    case 0xf1: return SYS_ENAMETOOLONG;
    case 0x1e: case 0x1d: return SYS_EIO;
    default: return SYS_EIO;
    }
}

/* Close the chip's file; with dirty data this writes the new size to the
 * directory entry, so a failure is kept for that file's close(). */
static void deactivate(void)
{
    if (!current || invalidate()) return;
    uint8_t status = ch376_close(current->dirty);
    if (invalidate()) return;
    if (status != CH376_OK && current->dirty) current->error = SYS_EIO;
    current->dirty = 0;
    current = 0;
}

/* Before something else drives the CH376S directly (the diag benchmark resets
 * it): write back the chip's open file and forget the mount, so the next use
 * mounts again and reopens its file. In fsd, with the CH376S lock held. A
 * failed write-back is also kept for that file's close. */
int usbfs_release(void)
{
    struct ufile *u = current;
    invalidate();
    deactivate();
    int e = u ? u->error : 0;
    usbfs_media_lost();
    invalidate();
    return e;
}

static int ensure(void)
{
    invalidate();
    uint8_t gen = modules.ch376;
    if (expected_epoch && (!mounted || expected_epoch != medium_epoch)) return SYS_EBUSY;
    if (!gen) return SYS_ENODEV;
    if (mounted) return 0;
    current = 0;
    int e = ch376_mount();
    if (e) { kprintf("usbfs: mount failed (stage %d)\n", e); return SYS_ENODEV; }
    mounted = gen;
    if (!++medium_epoch) ++medium_epoch;
    kprintf("usbfs: drive mounted\n");
    return 0;
}

int usbfs_epoch(uint32_t *epoch)
{
    ch376_lock();
    int e = ensure();
    if (!e) *epoch = medium_epoch;
    ch376_unlock();
    return e;
}

void usbfs_expect(uint32_t epoch) { expected_epoch = epoch; }

/* CH376 handles use a name, not an inode; after remove/recreate they would
 * point to a different file. Refuse while any live handle owns the path. */
static int path_open(const char *path)
{
    for (struct ufile *u = opened; u; u = u->next)
        if (u->gen == mounted && !strcmp(u->path, path)) return 1;
    return 0;
}

static int activate(struct ufile *u)
{
    if (u->gen != mounted) return SYS_EIO;            /* opened before the chip lost its state */
    if (current == u) return 0;
    deactivate();
    if (invalidate() || !mounted) return SYS_EIO;
    uint8_t s = walk(u->path, 0);
    if (s != CH376_OK) { invalidate(); return status_error(s); }
    current = u;
    current_pos = UINT32_MAX;
    /* Another handle may have changed the file since; its data was written
     * back when it was deactivated, so the directory entry is current. */
    if (ch376_file_size(&u->size) != CH376_OK) { deactivate(); return SYS_EIO; }
    return 0;
}

/* A successful BYTE_READ/WRITE advances the chip cursor. An error may
 * have changed it by an unknown amount, so the next access must seek. */
static int locate(uint32_t offset)
{
    if (current_pos != UINT32_MAX && current_pos == offset) return 0;
    current_pos = UINT32_MAX;
    return ch376_byte_locate(offset) == CH376_OK ? 0 : SYS_EIO;
}

static int u_open(struct mount *m, const char *path, int flags, struct file *f)
{
    (void)m;
    /* to83 only removes separators or changes case, except that it can
     * prefix '/' (also for the empty root). Its output is always < NN_PATH_MAX. */
    size_t n = strlen(path) + (*path != '/');
    if (n >= NN_PATH_MAX) n = NN_PATH_MAX - 1u;
    struct ufile *u = kmalloc(sizeof *u + n + 1u);
    if (!u) return SYS_ENOMEM;
    memset(u, 0, sizeof *u);
    int e = to83(path, u->path);
    ch376_lock();
    if (!e) e = ensure();
    if (!e) {
        deactivate();
        uint8_t s = invalidate() || !mounted ? CH376_SPI_ERROR : walk(u->path, 0);
        int writable = (flags & O_ACCMODE) != O_RDONLY;
        if (s == CH376_OPEN_DIR) {
            u->dir = 1;
            if (writable) e = SYS_EISDIR;
        } else if (s == CH376_OK) {
            uint8_t got = ch376_file_size(&u->size);
            if (invalidate() || got != CH376_OK) e = SYS_EIO;
            else if ((flags & O_CREAT) && (flags & O_EXCL)) e = SYS_EEXIST;
            else if (flags & O_DIRECTORY) e = SYS_ENOTDIR;
            else if (writable && (flags & O_TRUNC) && path_open(u->path)) e = SYS_EBUSY;
            /* The chip does not offer atomic truncate. Do not erase the
             * existing file and hope subsequent creation succeeds. */
            else if (writable && (flags & O_TRUNC) && u->size) e = SYS_ENOTSUP;
            if (e) {
                if (mounted) ch376_close(0);
            } else {
                current = u;                        /* keep the first access from reopening it */
                current_pos = UINT32_MAX;            /* establish BYTE_LOCATE before the first transfer */
            }
        } else if (s != CH376_MISS_FILE) {
            e = status_error(s);
        } else if (!(flags & O_CREAT) || (flags & O_DIRECTORY)) {
            e = SYS_ENOENT;
        }
        if (!e && s == CH376_MISS_FILE) {          /* create */
            if (invalidate()) e = SYS_EIO;
            uint8_t p = e ? CH376_SPI_ERROR : walk(u->path, 1);
            if (invalidate()) e = SYS_EIO;
            else if (p != CH376_OPEN_DIR) e = p == CH376_MISS_FILE ? SYS_ENOENT : status_error(p);
            else {
                uint8_t s_new = ch376_create(last_name(u->path));
                if (invalidate() || s_new != CH376_OK) e = SYS_EIO;
                else {
                    uint8_t closed = ch376_close(0);
                    if (invalidate() || closed != CH376_OK) e = SYS_EIO;
                }
                if (!e) {
                    /* FILE_CREATE defaults to one byte; commit a true empty file. */
                    uint8_t reopened = walk(u->path, 0);
                    if (invalidate() || reopened != CH376_OK) e = SYS_EIO;
                    else {
                        uint8_t zero = ch376_zero_size(last_name(u->path));
                        if (invalidate()) e = SYS_EIO;
                        else if (ch376_close(0) != CH376_OK || zero != CH376_OK) e = SYS_EIO;
                    }
                }
                u->size = 0;
            }
        }
    }
    if (invalidate() && !e) e = SYS_EIO;
    if (!e) {
        u->gen = mounted;
        u->next = opened;
        opened = u;
    }
    ch376_unlock();
    if (e) { kfree(u); return e; }
    f->priv = u;
    f->pos = (flags & O_APPEND) ? u->size : 0;
    return 0;
}

static int u_close(struct file *f)
{
    struct ufile *u = f->priv;
    ch376_lock();
    invalidate();
    if (listing == u) listing = 0;
    if (current == u) deactivate();
    struct ufile **p = &opened;
    while (*p != u) p = &(*p)->next;
    *p = u->next;
    ch376_unlock();
    int e = u->error;
    kfree(u);
    return e;
}

static int u_read(struct file *f, void *buf, uint32_t n)
{
    struct ufile *u = f->priv;
    uint32_t got = 0;
    if (u->dir) return SYS_EISDIR;
    ch376_lock();
    int e = ensure();
    if (!e) e = activate(u);                        /* refreshes the size */
    if (!e && f->pos >= u->size) { ch376_unlock(); return 0; }
    if (!e && n > u->size - f->pos) n = u->size - f->pos;
    if (!e) e = locate(f->pos);
    if (!e && ch376_read(buf, n, &got) != CH376_OK) { current_pos = UINT32_MAX; e = SYS_EIO; }
    if (!e) current_pos = f->pos + got;
    ch376_unlock();
    if (e) return e;
    f->pos += got;
    return (int)got;
}

static int u_write(struct file *f, const void *buf, uint32_t n)
{
    struct ufile *u = f->priv;
    if (u->dir) return SYS_EISDIR;
    ch376_lock();
    int e = ensure();
    if (!e) e = activate(u);                        /* refreshes the size */
    if (!e && ((f->flags & O_APPEND) || f->pos > u->size)) f->pos = u->size;
    if (!e) e = locate(f->pos);
    if (!e && invalidate()) e = SYS_EIO;
    if (!e && ch376_write(buf, n) != CH376_OK) { current_pos = UINT32_MAX; e = SYS_EIO; }
    if (!e) { current_pos = f->pos + n; u->dirty = 1; }
    if (invalidate()) e = SYS_EIO;
    ch376_unlock();
    if (e) return e;
    f->pos += n;
    if (f->pos > u->size) u->size = f->pos;
    return (int)n;
}

static int u_lseek(struct file *f, int32_t off, int whence)
{
    struct ufile *u = f->priv;
    if (whence != SEEK_SET && whence != SEEK_CUR && whence != SEEK_END) return SYS_EINVAL;
    ch376_lock();
    int e = ensure();
    if (!e && u->gen != mounted) e = SYS_EIO;
    if (!e && !u->dir) e = activate(u);   /* every origin clamps to the current size */
    ch376_unlock();
    if (e) return e;
    int32_t pos = vfs_seek_pos(f->pos, u->size, off, whence);
    if (pos < 0) return pos;
    f->pos = (uint32_t)pos > u->size ? u->size : (uint32_t)pos;   /* no holes on FAT through the CH376 */
    return (int)f->pos;
}

/* Directory entries are listed by enumerating from the start and skipping the
 * ones already returned: no chip state survives between calls. */
/* The chip lists a directory one entry per command and forgets the listing at
 * any other command. When nothing else used it since this directory's last
 * entry (same command count), the next entry continues the listing; anything
 * else starts it again and skips the entries already returned. A directory of
 * N entries takes N steps instead of N(N+1)/2. */

static int readdir_locked(struct file *f, struct nn_dirent *d, const char *path)
{
    struct ufile *u = f->priv;
    uint8_t ent[32];
    if (!u->dir) return SYS_ENOTDIR;
    int e = 0, found = 0;
    if (!mounted || u->gen != mounted) return SYS_EIO;
    {
        uint8_t s = CH376_MISS_FILE;
        uint32_t index = 0;
        if (listing == u && listing_pos == f->pos && listing_mark == ch376_commands()) {
            s = ch376_enum_next();
            index = f->pos;
        } else {
            deactivate();
            if (!mounted || invalidate()) return SYS_EIO;
            s = walk(path, 0);
            if (invalidate()) return SYS_EIO;
            if (s != CH376_OPEN_DIR) e = s == CH376_OK ? SYS_ENOTDIR : status_error(s);   /* gone, or not listed */
            else s = ch376_enum_first(strcmp(path, "/") ? "*" : "/*");
        }
        listing = 0;
        while (s == CH376_ENTRY_READY) {
            if (ch376_read_entry(ent) != sizeof ent) { e = SYS_EIO; break; }
            int skip = ent[0] == 0xe5 || ent[0] == '.' || (ent[11] & 0x08) || ent[11] == 0x0f;
            if (!skip && index++ == f->pos) {
                uint32_t k = 0;
                for (int i = 0; i < 8 && ent[i] != ' '; ++i) d->name[k++] = (char)(ent[i] >= 'A' && ent[i] <= 'Z' ? ent[i] + 32 : ent[i]);
                if (ent[8] != ' ') {
                    d->name[k++] = '.';
                    for (int i = 8; i < 11 && ent[i] != ' '; ++i) d->name[k++] = (char)(ent[i] >= 'A' && ent[i] <= 'Z' ? ent[i] + 32 : ent[i]);
                }
                d->name[k] = 0;
                d->type = (ent[11] & 0x10) ? NN_TYPE_DIR : NN_TYPE_FILE;
                d->size = ent[28] | (uint32_t)ent[29] << 8 | (uint32_t)ent[30] << 16 | (uint32_t)ent[31] << 24;
                found = 1;
                f->pos++;
                listing = u;                 /* the chip is at this entry: the next call goes on from here */
                listing_pos = f->pos;
                listing_mark = ch376_commands();
                break;
            }
            s = ch376_enum_next();
        }
        /* Only "no more entries" ends the listing; a timeout or a failed
         * transfer is an error, not an empty directory (review R62). */
        if (!e && !found && s != CH376_MISS_FILE) e = SYS_EIO;
    }
    return invalidate() ? SYS_EIO : e ? e : found;
}

static int u_readdir(struct file *f, struct nn_dirent *d)
{
    ch376_lock();
    int e = ensure();
    if (!e) e = readdir_locked(f, d, ((struct ufile *)f->priv)->path);
    ch376_unlock();
    return e;
}

static int stat_locked(const char *p83, struct nn_stat *st)
{
    deactivate();
    if (!mounted || invalidate()) return SYS_EIO;
    uint8_t s = walk(p83, 0);
    if (invalidate()) return SYS_EIO;
    if (s == CH376_OPEN_DIR) { st->type = NN_TYPE_DIR; st->size = 0; return 0; }
    if (s != CH376_OK) return status_error(s);
    st->type = NN_TYPE_FILE;
    uint8_t size = ch376_file_size(&st->size);
    if (invalidate()) return SYS_EIO;
    uint8_t closed = ch376_close(0);
    if (invalidate() || size != CH376_OK || closed != CH376_OK) return SYS_EIO;
    return 0;
}

static int u_stat(struct mount *m, const char *path, struct nn_stat *st)
{
    (void)m;
    char p83[NN_PATH_MAX];
    int e = to83(path, p83);
    if (e) return e;
    ch376_lock();
    e = ensure();
    if (!e) e = stat_locked(p83, st);
    ch376_unlock();
    return e;
}

static int u_mkdir(struct mount *m, const char *path)
{
    (void)m;
    struct nn_stat st;
    char p83[NN_PATH_MAX];
    int e = to83(path, p83);
    if (e) return e;
    ch376_lock();
    e = ensure();
    if (!e) {
        e = stat_locked(p83, &st);
        if (!e) e = SYS_EEXIST;
        else if (e == SYS_ENOENT) {
            uint8_t s = walk(p83, 1);
            if (invalidate()) e = SYS_EIO;
            else if (s != CH376_OPEN_DIR) e = status_error(s);
            else {
                s = ch376_dir_create(last_name(p83));
                if (invalidate() || s != CH376_OK) e = SYS_EIO;
                else {
                    s = ch376_close(0);
                    e = invalidate() || s != CH376_OK ? SYS_EIO : 0;
                }
            }
        }
    }
    ch376_unlock();
    return e;
}

/* A checks-and-delete sequence never remounts in the middle. */
static int remove_path(struct mount *m, const char *path, int regular)
{
    (void)m;
    struct nn_stat st;
    char p83[NN_PATH_MAX];
    int e = to83(path, p83);
    if (e) return e;
    ch376_lock();
    e = ensure();
    if (!e && path_open(p83)) e = SYS_EBUSY;
    if (!e) e = stat_locked(p83, &st);
    if (!e && st.type == NN_TYPE_DIR) {
        if (regular) e = SYS_EISDIR;
        else {
            struct ufile dir = { .dir = 1, .gen = mounted };
            struct file f = { .priv = &dir };
            struct nn_dirent d;
            int r = readdir_locked(&f, &d, p83);
            if (listing == &dir) listing = 0;
            e = r > 0 ? SYS_ENOTEMPTY : r;
        }
    }
    if (!e) {
        uint8_t s = walk(p83, 0);
        if (invalidate()) e = SYS_EIO;
        else if (s == CH376_OPEN_DIR && st.type != NN_TYPE_DIR) e = SYS_EISDIR;
        else if (s == CH376_OK && st.type != NN_TYPE_FILE) e = SYS_ENOTDIR;
        else if (s != CH376_OK && s != CH376_OPEN_DIR) e = status_error(s);
        else {
            s = ch376_erase_open();
            if (invalidate() || s != CH376_OK) e = SYS_EIO;
        }
    }
    ch376_unlock();
    return e;
}

static int u_remove(struct mount *m, const char *p) { return remove_path(m, p, 0); }
int usbfs_remove_regular(struct mount *m, const char *p) { return remove_path(m, p, 1); }

/* A single FAT entry changes; don't copy, overwrite, or retarget handles.
 * USB directory moves and moves between parents are intentionally separate. */
static int u_rename(struct mount *m, const char *from, const char *to)
{
    (void)m;
    char src[NN_PATH_MAX], dst[NN_PATH_MAX];
    int e = to83(from, src);
    if (!e) e = to83(to, dst);
    if (e) return e;
    const char *a = last_name(src), *b = last_name(dst);
    if (!*a || !*b) return SYS_EISDIR;
    if (a - src != b - dst || memcmp(src, dst, (size_t)(a - src))) return SYS_EXDEV;
    int same = !strcmp(a, b);
    ch376_lock();
    e = ensure();
    if (e) goto done;
    if (!same && (path_open(src) || path_open(dst))) { e = SYS_EBUSY; goto done; }
    deactivate();
    if (!mounted || invalidate()) { e = SYS_EIO; goto done; }
    uint8_t s;
    if (!same) {
        s = walk(dst, 0);
        if (invalidate()) { e = SYS_EIO; goto done; }
        if (s == CH376_OK) {
            e = ch376_close(0) == CH376_OK ? SYS_EEXIST : SYS_EIO;
            goto done;
        }
        if (s != CH376_MISS_FILE) {
            e = s == CH376_OPEN_DIR ? SYS_EEXIST : status_error(s);
            goto done;
        }
    }
    s = walk(src, 0);
    if (invalidate()) { e = SYS_EIO; goto done; }
    if (s == CH376_OPEN_DIR) e = same ? 0 : SYS_EISDIR;
    else if (s != CH376_OK) e = status_error(s);
    else {
        uint32_t sector = 0;
        s = same ? CH376_OK : ch376_rename_open(a, b, &sector);
        if (invalidate()) { e = SYS_EIO; goto done; }
        uint8_t close = ch376_close(0);
        if (invalidate()) { e = SYS_EIO; goto done; }
        if (s == CH376_NEED_PARENT && close == CH376_OK) {
            s = walk(src, 1);
            if (invalidate()) { e = SYS_EIO; goto done; }
            if (s == CH376_OPEN_DIR) s = ch376_check_parent(sector);
            else if (s == CH376_OK) s = CH376_BAD_DATA;
            if (invalidate()) { e = SYS_EIO; goto done; }
            close = ch376_close(0);
            if (invalidate()) { e = SYS_EIO; goto done; }
            if (s == CH376_OK && close == CH376_OK) {
                s = walk(src, 0);
                if (invalidate()) { e = SYS_EIO; goto done; }
                if (s == CH376_OK) {
                    s = ch376_rename_open(a, b, &sector);
                    if (invalidate()) { e = SYS_EIO; goto done; }
                    close = ch376_close(0);
                    if (invalidate()) { e = SYS_EIO; goto done; }
                }
            }
        }
        if (s == CH376_UNSUPPORTED) e = SYS_ENOTSUP;
        else if (s == CH376_READONLY) e = SYS_EROFS;
        else if (s != CH376_OK || close != CH376_OK) e = SYS_EIO;
    }
done:
    ch376_unlock();
    return e;
}

static int u_statfs(struct mount *m, struct nn_statfs *s)
{
    (void)m;
    uint32_t total = 0, free = 0;
    ch376_lock();
    int e = ensure();
    if (!e) { deactivate(); if (ch376_disk_query(&total, &free) != CH376_OK) e = SYS_EIO; }
    ch376_unlock();
    if (e) return e;
    s->block_size = 512;
    s->blocks = total;
    s->free_blocks = free;
    return 0;
}

const struct fs_ops usbfs_ops = {
    .open = u_open, .close = u_close, .read = u_read, .write = u_write, .lseek = u_lseek,
    .readdir = u_readdir, .stat = u_stat, .mkdir = u_mkdir, .remove = u_remove, .rename = u_rename, .statfs = u_statfs,
};
