/* SPDX-License-Identifier: GPL-3.0-or-later */
/* "/": littlefs on the onboard SPI flash (power-loss safe, wear levelled). */
#include <stddef.h>
#include "vfs.h"
#include "../third_party/littlefs/lfs.h"
#include "../drivers/spiflash.h"
#include "../lib/fwupdate.h"
#include "../lib/fs_private.h"
#include "../kernel/klog.h"
#include "../kernel/kmem.h"
#include "../lib/string.h"

#define CACHE 64u

int lfs_port_read(const struct lfs_config *c, lfs_block_t block, lfs_off_t off, void *buffer, lfs_size_t size);
int lfs_port_prog(const struct lfs_config *c, lfs_block_t block, lfs_off_t off, const void *buffer, lfs_size_t size);
int lfs_port_erase(const struct lfs_config *c, lfs_block_t block);
int lfs_port_sync(const struct lfs_config *c);

static lfs_t lfs;
static uint8_t read_cache[CACHE], prog_cache[CACHE], lookahead[16];
static int mounted;
static int legacy;                   /* made before the update area existed: covers the whole flash */
static struct lfs_config cfg = {
    .read = lfs_port_read, .prog = lfs_port_prog, .erase = lfs_port_erase, .sync = lfs_port_sync,
    .read_size = 16, .prog_size = 16, .block_size = SPIFLASH_SECTOR,
    .cache_size = CACHE, .lookahead_size = sizeof lookahead, .block_cycles = 500,
    .read_buffer = read_cache, .prog_buffer = prog_cache, .lookahead_buffer = lookahead,
};

/* An open file or directory; the per-file cache follows the littlefs state.
 * A directory's block ends after `d` (rfs_open): only dir and d are used. */
struct lfile {
    uint8_t dir, writers, http_stage;
    union { lfs_file_t file; lfs_dir_t d; };
    struct lfs_file_config fcfg;
    uint8_t cache[CACHE];
    struct lfile *next;
    char path[];                    /* canonical VFS path, for writers only */
};

/* fsd serializes these operations. Only one littlefs cache may commit a
 * given file. Independent writer opens keep their own offsets in f->pos. */
static struct lfile *writers;

static int writing_under(const char *path)
{
    size_t n = strlen(path);
    for (struct lfile *w = writers; w; w = w->next)
        if (!strncmp(w->path, path, n) && (!w->path[n] || w->path[n] == '/')) return 1;
    return 0;
}

/* littlefs keeps its superblock pair in blocks 0 and 1: all 0xff there means
 * the flash was never formatted. */
static int flash_blank(void)
{
    uint8_t b[32];
    for (uint32_t addr = 0; addr < 2u * SPIFLASH_SECTOR; addr += sizeof b) {
        if (spiflash_read(addr, b, sizeof b)) return 0;   /* unreadable is not blank: never format it */
        for (unsigned i = 0; i < sizeof b; ++i) if (b[i] != 0xff) return 0;
    }
    return 1;
}

static void mounted_now(uint32_t size)
{
    /* Directories that the other mounts appear in, so "ls /" shows them. */
    static const char *const dirs[] = { "/usb", "/dev", "/proc", "/home", "/etc", "/bin" };
    for (unsigned i = 0; i < sizeof dirs / sizeof dirs[0]; ++i) lfs_mkdir(&lfs, dirs[i]);
    mounted = 1;
    /* Counting allocated blocks traverses littlefs; only df needs it. */
    kprintf("rootfs: littlefs, %u KiB\n", size / 1024u);
}

static int format(uint32_t size)
{
    int e = lfs_format(&lfs, &cfg);
    if (!e) e = lfs_mount(&lfs, &cfg);
    if (e) { kprintf("rootfs: format failed (%d)\n", e); return e; }
    mounted_now(size);
    return 0;
}

/* littlefs ends where the firmware update area starts (lib/fwupdate.h). */
static uint32_t fs_bytes(uint32_t size) { return size < FW_FS_END ? size : FW_FS_END; }

/* A blank flash is formatted; any other mount failure (a read error, damage, a
 * different format) leaves the data alone: "/" stays unavailable until
 * someone runs mkfs. A file system from before the update area (the whole
 * flash) is still mounted, but firmware updates wait for mkfs. */
int rootfs_mount(struct mount *m)
{
    (void)m;
    uint32_t size = spiflash_probe_size();
    if (!size) { kprintf("rootfs: no SPI flash\n"); return SYS_ENODEV; }
    cfg.block_count = fs_bytes(size) / SPIFLASH_SECTOR;
    int e = lfs_mount(&lfs, &cfg);
    if (!e) { mounted_now(fs_bytes(size)); return 0; }
    cfg.block_count = 0;                             /* whatever the superblock says */
    if (!lfs_mount(&lfs, &cfg)) {
        if (lfs.block_count > fs_bytes(size) / SPIFLASH_SECTOR &&
            lfs.block_count <= size / SPIFLASH_SECTOR) {
            legacy = 1;
            kprintf("rootfs: OTA area in use; back up before mkfs /\n");
            mounted_now(lfs.block_count * SPIFLASH_SECTOR);
            return 0;
        }
        lfs_unmount(&lfs);
    }
    cfg.block_count = fs_bytes(size) / SPIFLASH_SECTOR;
    if (!flash_blank()) {
        kprintf("rootfs: mount %d; nonblank flash left intact\n", e);
        return e;
    }
    kprintf("rootfs: blank flash, formatting %u KiB\n", fs_bytes(size) / 1024u);
    return format(fs_bytes(size));
}

int rootfs_legacy(void) { return legacy; }

int rootfs_format(struct mount *m)
{
    (void)m;
    /* Only to recover a flash that did not mount, or to move an old file
     * system out of the update area while no file is open on it. */
    if (mounted && !(legacy && !lfs.mlist)) return SYS_EBUSY;
    uint32_t size = spiflash_probe_size();
    if (!size) return SYS_ENODEV;
    if (mounted) { lfs_unmount(&lfs); mounted = 0; legacy = 0; }
    cfg.block_count = fs_bytes(size) / SPIFLASH_SECTOR;
    kprintf("rootfs: formatting %u KiB on request\n", fs_bytes(size) / 1024u);
    return format(fs_bytes(size));
}

static int rfs_open(struct mount *m, const char *path, int flags, struct file *f)
{
    (void)m;
    if (!mounted) return SYS_ENODEV;
    /* A file first, without a separate lfs_stat: each littlefs lookup reads
     * the directories' metadata blocks (tens of ms), and files are what
     * players and copies open. A directory is opened when littlefs says so. */
    if (!(flags & O_DIRECTORY)) {
        int writable = (flags & O_ACCMODE) != O_RDONLY;
        if (writable) {
            for (struct lfile *w = writers; w; w = w->next) {
                if (strcmp(w->path, path)) continue;
                if (flags & O_EXCL) return SYS_EEXIST;
                if (w->http_stage || (flags & O_TRUNC)) return SYS_EBUSY;
                ++w->writers;
                f->priv = w;
                f->flags = (uint16_t)flags;
                f->pos = 0;
                return 0;
            }
        }
        struct lfile *lf = kmalloc(sizeof *lf + (writable ? strlen(path) + 1 : 0));
        if (!lf) return SYS_ENOMEM;
        memset(lf, 0, sizeof *lf);
        lf->fcfg.buffer = lf->cache;
        /* VFS checks individual permissions. Share an RDWR backing file
         * so later RDWR opens can also read it. Append is per descriptor. */
        int lflags = (writable ? LFS_O_RDWR : LFS_O_RDONLY) | (flags & (O_CREAT | O_EXCL));
        if (writable && (flags & O_TRUNC)) lflags |= LFS_O_TRUNC;
        int e = lfs_file_opencfg(&lfs, &lf->file, path, lflags, &lf->fcfg);   /* same flag bits */
        if (!e) {
            if (writable) {
                lf->writers = 1;
                strcpy(lf->path, path);
                lf->next = writers;
                writers = lf;
            }
            f->priv = lf;
            f->flags = (uint16_t)flags;
            f->pos = 0;
            return 0;
        }
        kfree(lf);
        if (e != LFS_ERR_ISDIR) return e;
    }
    if ((flags & O_ACCMODE) != O_RDONLY) return SYS_EISDIR;
    /* A directory needs only the flag and the littlefs directory state, not
     * the file state, its config and the 64-byte cache (56 B instead of 164). */
    size_t size = offsetof(struct lfile, d) + sizeof(lfs_dir_t);
    struct lfile *lf = kmalloc(size);
    if (!lf) return SYS_ENOMEM;
    memset(lf, 0, size);
    lf->dir = 1;
    int e = lfs_dir_open(&lfs, &lf->d, path);
    if (e) { kfree(lf); return e; }
    f->priv = lf;
    return 0;
}

static int rfs_close(struct file *f)
{
    struct lfile *lf = f->priv;
    if (lf->writers) {
        if (--lf->writers) return lfs_file_sync(&lfs, &lf->file);
        struct lfile **link = &writers;
        while (*link != lf) link = &(*link)->next;
        *link = lf->next;
    }
    int e = lf->dir ? lfs_dir_close(&lfs, &lf->d) : lfs_file_close(&lfs, &lf->file);
    kfree(lf);
    return e;
}

static int rfs_read(struct file *f, void *buf, uint32_t n)
{
    struct lfile *lf = f->priv;
    if (lf->dir) return SYS_EISDIR;
    if (lf->writers) {
        int pos = lfs_file_seek(&lfs, &lf->file, (int32_t)f->pos, LFS_SEEK_SET);
        if (pos < 0) return pos;
    }
    int got = lfs_file_read(&lfs, &lf->file, buf, n);
    if (got > 0) f->pos += (uint32_t)got;
    return got;
}

static int rfs_write(struct file *f, const void *buf, uint32_t n)
{
    struct lfile *lf = f->priv;
    if (lf->dir) return SYS_EISDIR;
    int append = f->flags & O_APPEND;
    int pos = lfs_file_seek(&lfs, &lf->file, append ? 0 : (int32_t)f->pos, append ? LFS_SEEK_END : LFS_SEEK_SET);
    if (pos < 0) return pos;
    int wrote = lfs_file_write(&lfs, &lf->file, buf, n);
    if (wrote > 0) f->pos = (uint32_t)pos + (uint32_t)wrote;
    return wrote;
}

static int rfs_lseek(struct file *f, int32_t off, int whence)
{
    struct lfile *lf = f->priv;
    if (lf->dir) return SYS_EISDIR;
    lfs_soff_t end = lfs_file_size(&lfs, &lf->file);
    if (end < 0) return end;
    int32_t pos = vfs_seek_pos(f->pos, (uint32_t)end, off, whence);
    if (pos >= 0) pos = lfs_file_seek(&lfs, &lf->file, pos, LFS_SEEK_SET);
    if (pos >= 0) f->pos = (uint32_t)pos;
    return pos;
}

static int rfs_readdir(struct file *f, struct nn_dirent *d)
{
    struct lfile *lf = f->priv;
    struct lfs_info info;
    if (!lf->dir) return SYS_ENOTDIR;
    for (;;) {
        int e = lfs_dir_read(&lfs, &lf->d, &info);
        if (e <= 0) return e;
        if (!strcmp(info.name, ".") || !strcmp(info.name, "..")) continue;
        uint32_t n = (uint32_t)strlen(info.name);
        if (n > NN_NAME_MAX - 1) n = NN_NAME_MAX - 1;
        memcpy(d->name, info.name, n);
        d->name[n] = 0;
        d->size = info.size;
        d->type = info.type == LFS_TYPE_DIR ? NN_TYPE_DIR : NN_TYPE_FILE;
        return 1;
    }
}

static int rfs_stat(struct mount *m, const char *path, struct nn_stat *st)
{
    (void)m;
    struct lfs_info info;
    if (!mounted) return SYS_ENODEV;
    int e = lfs_stat(&lfs, path, &info);
    if (e) return e;
    st->size = info.size;
    st->type = info.type == LFS_TYPE_DIR ? NN_TYPE_DIR : NN_TYPE_FILE;
    return 0;
}

static int rfs_mkdir(struct mount *m, const char *path) { (void)m; return mounted ? lfs_mkdir(&lfs, path) : SYS_ENODEV; }
static int rfs_remove(struct mount *m, const char *path)
{
    (void)m;
    if (writing_under(path)) return SYS_EBUSY;
    return mounted ? lfs_remove(&lfs, path) : SYS_ENODEV;
}
static int rfs_rename(struct mount *m, const char *from, const char *to)
{
    (void)m;
    if (writing_under(from) || writing_under(to)) return SYS_EBUSY;
    return mounted ? lfs_rename(&lfs, from, to) : SYS_ENODEV;
}

/* A filename or even a valid slot by itself is not proof of ownership.
 * Only this kernel helper, holding an exclusive littlefs writer, creates
 * the opaque attribute. It neither accepts a legacy name nor scans files. */
#define HTTP_ATTR 0x91
static uint32_t stage_proof(const char *stage)
{
    const unsigned n = sizeof NN_HTTP_STAGE_PREFIX - 1u;
    if (strncmp(stage, NN_HTTP_STAGE_PREFIX, n) || stage[n] < '0' ||
        (unsigned)(stage[n] - '0') >= NN_HTTP_STAGE_SLOTS || strcmp(stage + n + 1, ".tmp")) return 0;
    return 0x31505448u + ((uint32_t)(stage[n] - '0') << 24);
}

/* All three entry points run as one fsd request apiece. Ordinary writers
 * cannot share a live HTTP writer; rename/unlink already refuse its path
 * and ancestor directories while it is open. */
int rootfs_stage_begin(struct file *f, const char *stage)
{
    uint32_t proof = stage_proof(stage);
    if (!proof) return SYS_EINVAL;
    int e = rfs_open(f->mnt, stage, O_WRONLY | O_CREAT | O_EXCL, f);
    if (e) return e;
    ((struct lfile *)f->priv)->http_stage = 1;
    e = lfs_setattr(&lfs, stage, HTTP_ATTR, &proof, sizeof proof);
    if (e) {
        /* Still in the exclusive create request. This is our empty file
         * even when the tag write failed. Never reclaim an untagged name
         * later, when ownership is no longer certain. */
        rfs_close(f);
        int cleanup = lfs_remove(&lfs, stage);
        if (cleanup < 0 && cleanup != LFS_ERR_NOENT) return cleanup;
    }
    return e;
}

static int owner_matches(const char *path, uint32_t proof)
{
    uint32_t stored;
    if (!mounted) return SYS_ENODEV;
    int e = lfs_getattr(&lfs, path, HTTP_ATTR, &stored, sizeof stored);
    if (e == LFS_ERR_NOATTR || e == LFS_ERR_NOENT) return 0;
    return e < 0 ? e : e == (int)sizeof stored && stored == proof;
}

int rootfs_stage_end(struct file *f, const char *dest)
{
    struct lfile *lf = f->priv;
    if (!lf->http_stage || lf->writers != 1) { rfs_close(f); return SYS_EINVAL; }
    char stage[sizeof NN_HTTP_STAGE_PREFIX "0.tmp"];
    strcpy(stage, lf->path);     /* begin accepts only a literal slot */
    uint32_t proof = stage_proof(stage);
    int owned = owner_matches(stage, proof);
    int e = rfs_close(f);       /* commit data and release pin, still in fsd */
    if (owned != 1) return owned < 0 ? owned : SYS_EBUSY;
    /* An older httpd2 can still invoke this callback. Protect native menu
     * code here as well as in the current daemon's early parser check. */
    if (!e && dest && !strcmp(dest, "/bin/menuui")) e = SYS_EROFS;
    if (!e && dest) {
        /* Published user files must never carry a reaper credential. A
         * reset between untag and rename can leave a closed, unowned slot;
         * preserve it rather than risk deleting a user's file after reboot. */
        e = lfs_removeattr(&lfs, stage, HTTP_ATTR);
        if (!e) e = rfs_rename(f->mnt, stage, dest);
        if (!e) return 0;
    }
    int cleanup = lfs_remove(&lfs, stage);
    return e ? e : cleanup;
}

int rootfs_stage_reap(const char *stage)
{
    uint32_t proof = stage_proof(stage);
    if (!proof) return SYS_EINVAL;
    int owned = owner_matches(stage, proof);
    if (owned != 1) return owned;
    int e = rfs_remove(0, stage);
    return e ? e : 1;
}

static int rfs_statfs(struct mount *m, struct nn_statfs *s)
{
    (void)m;
    if (!mounted) return SYS_ENODEV;
    lfs_ssize_t used = lfs_fs_size(&lfs);
    if (used < 0) return (int)used;
    s->block_size = cfg.block_size;
    s->blocks = lfs.block_count;                     /* cfg.block_count is 0 for a legacy layout */
    s->free_blocks = lfs.block_count - (uint32_t)used;
    return 0;
}

const struct fs_ops lfs_ops = {
    .open = rfs_open, .close = rfs_close, .read = rfs_read, .write = rfs_write, .lseek = rfs_lseek,
    .readdir = rfs_readdir, .stat = rfs_stat, .mkdir = rfs_mkdir, .remove = rfs_remove,
    .rename = rfs_rename, .statfs = rfs_statfs,
};
