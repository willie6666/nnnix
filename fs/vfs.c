/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "vfs.h"
#include "../lib/fs_private.h"
#include "../kernel/klog.h"
#include "../kernel/kmem.h"
#include "../kernel/panic.h"
#include "../kernel/sync.h"
#include "../kernel/task.h"
#include "../lib/string.h"
#include "../arch/nuc140/arch.h"

#define FSD_STACK 1664u                 /* littlefs: peak 1268 B measured (soak test), still rising with use */

static struct mount mounts[] = {
    { "/usb", &usbfs_ops, 0, 1 },
    { "/dev", &devfs_ops, 0, 0 },
    { "/proc", &procfs_ops, 0, 0 },
    { "/", &lfs_ops, 0, 1 },         /* last: the fallback */
};
#define MOUNTS (sizeof mounts / sizeof mounts[0])

/* ---- paths ---- */
int vfs_abspath(const char *cwd, const char *path, char *out, uint32_t size)
{
    if (!path || !*path) return SYS_ENOENT;
    if (size < 2) return SYS_ENAMETOOLONG;
    uint32_t len = 0;
    const char *src[2] = { path[0] == '/' ? "" : (cwd ? cwd : "/"), path };
    out[0] = 0;
    for (int part = 0; part < 2; ++part) {
        const char *p = src[part];
        while (*p) {
            while (*p == '/') ++p;
            const char *start = p;
            while (*p && *p != '/') ++p;
            uint32_t n = (uint32_t)(p - start);
            if (!n || (n == 1 && start[0] == '.')) continue;
            if (n == 2 && start[0] == '.' && start[1] == '.') {
                while (len && out[len - 1] != '/') --len;
                if (len) --len;              /* drop the slash too */
                out[len] = 0;
                continue;
            }
            if (len + 1 + n + 1 > size) return SYS_ENAMETOOLONG;
            out[len++] = '/';
            memcpy(out + len, start, n);
            len += n;
            out[len] = 0;
        }
    }
    if (!len) { out[len++] = '/'; out[len] = 0; }
    return (int)len;
}

static struct mount *lookup(const char *abs, const char **rel)
{
    for (unsigned i = 0; i < MOUNTS; ++i) {
        size_t n = strlen(mounts[i].path);
        if (n == 1) { *rel = abs; return &mounts[i]; }
        if (!strncmp(abs, mounts[i].path, n) && (abs[n] == 0 || abs[n] == '/')) {
            *rel = abs[n] ? abs + n : "/";
            return &mounts[i];
        }
    }
    return 0;
}

/* ---- the fsd task: serialises littlefs and CH376S work on one stack ---- */
struct vreq {
    int (*fn)(struct vreq *r);
    struct vreq *next;
    struct sem done;
    int result;
    struct mount *m;
    struct file *f;
    const char *path, *path2;
    void *buf;
    uint32_t n;
    int32_t off;
    int arg;
    int (*call)(void *ctx);          /* vfs_in_fsd */
};

static struct vreq *queue_head, *queue_tail;
static struct sem queue_ready;

static void fsd_main(void *arg)
{
    (void)arg;
    rootfs_mount(&mounts[MOUNTS - 1]);
    for (;;) {
        sem_take(&queue_ready, SEM_FOREVER);
        for (;;) {
            uint32_t s = irq_save();
            struct vreq *r = queue_head;
            if (r) { queue_head = r->next; if (!queue_head) queue_tail = 0; }
            irq_restore(s);
            if (!r) break;
            r->result = r->fn(r);
            sem_give(&r->done);
        }
    }
}

static int run(struct vreq *r)
{
#ifdef NNNIX_VFS_SYNC_TEST
    return r->fn(r);                 /* one test thread stands in for fsd */
#endif
    if (!r->m->serialized) return r->fn(r);
    r->done = (struct sem){ 0 };
    r->next = 0;
    uint32_t s = irq_save();
    if (queue_tail) queue_tail->next = r; else queue_head = r;
    queue_tail = r;
    irq_restore(s);
    sem_give(&queue_ready);
    sem_take(&r->done, SEM_FOREVER);
    return r->result;
}

void vfs_init(void)
{
    if (!task_spawn("fsd", fsd_main, 0, FSD_STACK, 4, 1)) panic("cannot start fsd");
}

/* ---- operations, executed by run() ---- */
#define OPS(r) ((r)->m->ops)
/* fsd owns this clock, including potential partial mutations on failure. */
static int usb(const struct mount *m) { return m == &mounts[0]; }
static int is_usb(const struct vreq *r) { return usb(r->m); }
static uint32_t revisions[2];
static uint32_t revision(const struct vreq *r) { return revisions[is_usb(r)]; }
static void mutated(struct vreq *r) { if (r->m->serialized) ++revisions[is_usb(r)]; }
static int do_open(struct vreq *r) { if (r->arg & (O_CREAT | O_TRUNC)) mutated(r); return OPS(r)->open ? OPS(r)->open(r->m, r->path, r->arg, r->f) : SYS_ENOSYS; }
/* littlefs can flush buffered writes on a writable fd's read/seek/close. */
static void maybe_flush(struct vreq *r) { if ((r->f->flags & O_ACCMODE) != O_RDONLY) mutated(r); }
static int do_close(struct vreq *r) { maybe_flush(r); return OPS(r)->close ? OPS(r)->close(r->f) : 0; }
static int do_read(struct vreq *r) { maybe_flush(r); return OPS(r)->read ? OPS(r)->read(r->f, r->buf, r->n) : SYS_EINVAL; }
static int do_write(struct vreq *r) { mutated(r); return OPS(r)->write ? OPS(r)->write(r->f, r->buf, r->n) : SYS_EROFS; }
static int do_lseek(struct vreq *r) { maybe_flush(r); return OPS(r)->lseek ? OPS(r)->lseek(r->f, r->off, r->arg) : SYS_EINVAL; }
static int do_readdir(struct vreq *r) { return OPS(r)->readdir ? OPS(r)->readdir(r->f, r->buf) : SYS_ENOTDIR; }
static int do_stat(struct vreq *r) { return OPS(r)->stat ? OPS(r)->stat(r->m, r->path, r->buf) : SYS_ENOSYS; }
static int do_mkdir(struct vreq *r) { mutated(r); return OPS(r)->mkdir ? OPS(r)->mkdir(r->m, r->path) : SYS_EROFS; }
static int do_remove(struct vreq *r) { mutated(r); return OPS(r)->remove ? OPS(r)->remove(r->m, r->path) : SYS_EROFS; }
static int do_rename(struct vreq *r) { mutated(r); return OPS(r)->rename ? OPS(r)->rename(r->m, r->path, r->path2) : SYS_ENOSYS; }
static int do_statfs(struct vreq *r) { return OPS(r)->statfs ? OPS(r)->statfs(r->m, r->buf) : SYS_ENOSYS; }

/* Resolve a user path; returns the mount and fills r->path (inside abs). */
static int resolve(const char *path, char *abs, struct vreq *r)
{
    int n = vfs_abspath(task_self()->cwd, path, abs, NN_PATH_MAX);
    if (n < 0) return n;
    r->m = lookup(abs, &r->path);
    return r->m ? 0 : SYS_ENOENT;
}

static struct file *fd_file(int fd)
{
    struct task *t = task_self();
    return fd >= 0 && fd < TASK_FDS ? t->fds[fd] : 0;
}
struct file *vfs_get(int fd);

int vfs_fd_is_open(int fd) { return fd_file(fd) != 0; }

int vfs_install(struct file *f)
{
    struct task *t = task_self();
    for (int fd = 3; fd < TASK_FDS; ++fd)     /* 0-2 stay with the terminal unless dup2'd */
        if (!t->fds[fd]) { t->fds[fd] = f; return fd; }
    return SYS_EMFILE;
}

struct file *vfs_get(int fd) { return fd_file(fd); }

static int open_req(struct vreq *r, int flags)
{
    struct task *t = task_self();
    int fd = 3;                      /* 0-2 stay with the terminal unless dup2'd */
    while (fd < TASK_FDS && t->fds[fd]) ++fd;
    if (fd == TASK_FDS) return SYS_EMFILE;
    struct file *f = kmalloc(sizeof *f);
    if (!f) return SYS_ENOMEM;
    *f = (struct file){ .mnt = r->m, .flags = (uint16_t)flags, .refs = 1 };
    r->f = f;
    int e = run(r);
    if (e < 0) { kfree(f); return e; }
    t->fds[fd] = f;
    return fd;
}

int vfs_open(const char *path, int flags)
{
    char abs[NN_PATH_MAX];
    struct vreq r = { .fn = do_open, .arg = flags };
    int e = resolve(path, abs, &r);
    return e ? e : open_req(&r, flags);
}

/* The private HTTP callbacks run whole ownership transitions under fsd and
 * advance the same revision used by guarded editor mutations. Submission
 * uses only canonical names supplied by the HTTP parser and slot generator. */
static int do_http_begin(struct vreq *r)
{
    mutated(r);
    return rootfs_stage_begin(r->f, r->path);
}

int vfs_http_begin(const char *stage)
{
    struct vreq r = { .fn = do_http_begin, .m = &mounts[MOUNTS-1], .path = stage };
    return open_req(&r, O_WRONLY | O_CREAT | O_EXCL);
}

static int do_http_end(struct vreq *r)
{
    mutated(r);
    return rootfs_stage_end(r->f, r->path);
}

int vfs_http_end(int fd, const char *dest)
{
    struct file *f = fd_file(fd);
    if (!f || f->mnt != &mounts[MOUNTS-1]) return SYS_EBADF;
    /* The worker never spawns or dup's an upload fd. If that changes, drop
     * this reference but do not publish while the other reference is live. */
    if (f->refs != 1) { vfs_close(fd); return SYS_EBUSY; }
    task_self()->fds[fd] = 0;
    struct vreq r = { .fn = do_http_end, .m = f->mnt, .f = f, .path = dest };
    int e = run(&r);
    kfree(f);
    return e;
}

static int do_http_reap(struct vreq *r)
{
    int e = rootfs_stage_reap(r->path);
    if (e) mutated(r);  /* removed, or storage error with uncertain outcome */
    return e < 0 ? e : 0;
}

int vfs_http_reap(const char *stage)
{
    struct vreq r = { .fn = do_http_reap, .m = &mounts[MOUNTS-1], .path = stage };
    return run(&r);
}

/* Files are shared between tasks (spawn, dup2): reference counts change only
 * with interrupts off, and only the task that drops the last one closes. */
static int release(struct file *f)
{
    uint32_t s = irq_save();
    int last = --f->refs == 0;
    irq_restore(s);
    if (!last) return 0;
    struct vreq r = { .fn = do_close, .m = f->mnt, .f = f };
    int e = run(&r);
    kfree(f);
    return e;
}

int vfs_close(int fd)
{
    struct file *f = fd_file(fd);
    if (!f) return SYS_EBADF;
    task_self()->fds[fd] = 0;
    return release(f);
}

int vfs_task_exit(void)
{
    struct task *t = task_self();
    int error = 0;
    for (int fd = 0; fd < TASK_FDS; ++fd) {
        if (!t->fds[fd]) continue;
        int e = vfs_close(fd);
        if (e < 0 && !error) error = e;
    }
    return error;
}

int vfs_dup2(int fd, int target)
{
    struct task *t = task_self();
    if (target < 0 || target >= TASK_FDS) return SYS_EBADF;
    struct file *f = 0;
    if (fd >= 0) {
        f = fd_file(fd);
        if (!f) return SYS_EBADF;
        if (fd == target) return target;
        uint32_t s = irq_save();
        f->refs++;
        irq_restore(s);
    }
    struct file *old = t->fds[target];
    t->fds[target] = f;
    if (old) release(old);
    return target;
}

/* Keep the request setup and descriptor lookup in one shared routine.
 * Only read/write have access-mode rules, and an empty read is special
 * (it must not block or consume a queued datagram). */
__attribute__((noinline)) static int fd_request(int (*fn)(struct vreq *), int fd, void *buf, uint32_t n, int arg)
{
    struct file *f = fd_file(fd);
    if (!f) return SYS_EBADF;
    unsigned mode = f->flags & O_ACCMODE;
    if (fn == do_read) {
        if (mode == O_WRONLY) return SYS_EBADF;
        if (!n) return 0;
    } else if (fn == do_write && mode == O_RDONLY) return SYS_EBADF;
    struct vreq r = { .fn = fn, .m = f->mnt, .f = f, .buf = buf, .n = n, .off = (int32_t)n, .arg = arg };
    return run(&r);
}

int vfs_read(int fd, void *buf, uint32_t n) { return fd_request(do_read, fd, buf, n, 0); }

int vfs_write(int fd, const void *buf, uint32_t n) { return fd_request(do_write, fd, (void *)buf, n, 0); }

int vfs_lseek(int fd, int32_t off, int whence) { return fd_request(do_lseek, fd, 0, (uint32_t)off, whence); }

int vfs_readdir(int fd, struct nn_dirent *d) { return fd_request(do_readdir, fd, d, 0, 0); }

__attribute__((noinline)) static int path_request(int (*fn)(struct vreq *), const char *path, void *buf)
{
    char abs[NN_PATH_MAX];
    struct vreq r = { .fn = fn, .buf = buf };
    int e = resolve(path, abs, &r);
    if (e) return e;
    if (fn == do_remove && !strcmp(r.path, "/")) return SYS_EINVAL;
    return run(&r);
}

int vfs_stat(const char *path, struct nn_stat *st) { return path_request(do_stat, path, st); }

int vfs_mkdir(const char *path) { return path_request(do_mkdir, path, 0); }

int vfs_unlink(const char *path) { return path_request(do_remove, path, 0); }

int vfs_rename(const char *from, const char *to)
{
    char abs[NN_PATH_MAX], abs2[NN_PATH_MAX];
    /* Keep only one request on the caller's stack, even for two paths. */
    struct vreq r = { .fn = do_rename };
    int e = resolve(from, abs, &r);
    if (e) return e;
    e = vfs_abspath(task_self()->cwd, to, abs2, sizeof abs2);
    if (e < 0) return e;
    /* A directory moved under itself would leave littlefs a cycle that
     * nothing reaches: the whole tree would be lost. */
    uint32_t n = (uint32_t)strlen(abs);
    if (!strncmp(abs2, abs, n) && abs2[n] == '/') return SYS_EINVAL;
    if (lookup(abs2, &r.path2) != r.m) return SYS_EXDEV;
    return run(&r);
}

static uint32_t path_tag(const char *path, int fold)
{
    uint32_t hash = 2166136261u;
    for (; *path; ++path) {
        uint8_t c = (uint8_t)*path;
        if (fold && c >= 'a' && c <= 'z') c -= 'a' - 'A';
        hash = (hash ^ c) * 16777619u;
    }
    return hash;
}

static int snapshot(struct vreq *r, const char *path, struct nn_fileguard *guard, struct nn_stat *st)
{
    uint32_t before = 0, after = 0;
    int e = is_usb(r) ? usbfs_epoch(&before) : 0;
    if (!e) e = OPS(r)->stat(r->m, path, st);
    if (!e && is_usb(r)) e = usbfs_epoch(&after);
    if (!e && before != after) e = SYS_EBUSY;
    if (!e && st->type != NN_TYPE_FILE && st->type != NN_TYPE_DIR) e = SYS_EINVAL;
    if (!e) *guard = (struct nn_fileguard){ st->size, revision(r), before, path_tag(path, is_usb(r)) };
    return e;
}

static int do_fileguard(struct vreq *r)
{
    struct nn_stat st;
    return snapshot(r, r->path, r->buf, &st);
}

int vfs_fileguard(const char *path, struct nn_fileguard *g)
{
    if (!g) return SYS_EINVAL;
    char abs[NN_PATH_MAX];
    struct vreq r = { .fn = do_fileguard, .buf = g };
    int e = resolve(path, abs, &r);
    if (!e && !r.m->serialized) e = SYS_EROFS;
    return e ? e : run(&r);
}

/* Callers pin the requested USB epoch before attempting a mutation.
 * stat checks the pin during its USB commands; the final poll catches an
 * observed event between stat and use. */
static int match_guard(struct mount *m, const char *path, const struct nn_fileguard *want, unsigned type)
{
    int on_usb = usb(m);
    if (want->revision != revisions[on_usb] || want->path_tag != path_tag(path, on_usb) ||
        (!!want->media != on_usb)) return SYS_EBUSY;
    struct nn_stat st;
    int e = m->ops->stat(m, path, &st);
    if (!e && (want->size != st.size || st.type != type)) e = SYS_EBUSY;
    if (!e && on_usb) {
        uint32_t epoch;
        e = usbfs_epoch(&epoch);
        if (!e && epoch != want->media) e = SYS_EBUSY;
    }
    return e;
}

static int no_usb_journal(void)
{
    struct mount *root = &mounts[MOUNTS - 1];
    struct nn_stat st;
    int e = root->ops->stat(root, "/home/.usbedit", &st);
    return e == SYS_ENOENT ? 0 : e < 0 ? e : SYS_EBUSY;
}

static int do_mutate(struct vreq *r)
{
    const struct nn_fileguard *want = r->buf;
    unsigned create = r->n & (NN_MUTATE_CREATE | NN_MUTATE_MKDIR);
    const char *path = r->path;
    char parent[NN_PATH_MAX];
    if (create) {
        const char *slash = path;
        for (const char *c = path; *c; ++c) if (*c == '/') slash = c;
        unsigned n = slash == path ? 1u : (unsigned)(slash - path);
        memcpy(parent, path, n);
        parent[n] = 0;
        path = parent;
    }
    struct nn_stat st;
    if (is_usb(r)) usbfs_expect(want->media);
    int e = match_guard(r->m, path, want, create ? NN_TYPE_DIR : NN_TYPE_FILE);
    if (!e && is_usb(r) && (r->n & NN_MUTATE_NO_JOURNAL)) e = no_usb_journal();
    if (!e && r->path2) {
        e = OPS(r)->stat(r->m, r->path2, &st);
        e = e == SYS_ENOENT ? 0 : e < 0 ? e : SYS_EEXIST;
    }
    if (!e) {
        if (create == NN_MUTATE_CREATE) e = do_open(r);
        else if (create == NN_MUTATE_MKDIR) e = do_mkdir(r);
        else if (r->path2) e = do_rename(r);
        else if (is_usb(r)) { mutated(r); e = usbfs_remove_regular(r->m, r->path); }
        else e = do_remove(r);
    }
    if (is_usb(r)) usbfs_expect(0);
    return e;
}

int vfs_mutate(const char *path, const char *to, const struct nn_mutation *req)
{
    if (!req || !req->guard) return SYS_EINVAL;
    unsigned flags = req->flags, create = flags & (NN_MUTATE_CREATE | NN_MUTATE_MKDIR);
    if (flags & ~(NN_MUTATE_NO_JOURNAL | NN_MUTATE_CREATE | NN_MUTATE_MKDIR) ||
        (create && (to || create == (NN_MUTATE_CREATE | NN_MUTATE_MKDIR)))) return SYS_EINVAL;
    struct nn_fileguard guard = *req->guard;
    char abs[NN_PATH_MAX], abs2[NN_PATH_MAX];
    struct vreq r = { .fn = do_mutate, .buf = &guard, .n = flags, .arg = O_WRONLY | O_CREAT | O_EXCL };
    int e = resolve(path, abs, &r);
    if (e) return e;
    if (!r.m->serialized) return SYS_EROFS;
    if (!strcmp(r.path, "/")) return SYS_EINVAL;
    if (to) {
        e = vfs_abspath(task_self()->cwd, to, abs2, sizeof abs2);
        if (e < 0) return e;
        if (lookup(abs2, &r.path2) != r.m) return SYS_EXDEV;
        if (!strcmp(r.path2, "/")) return SYS_EINVAL;
    }
    return create == NN_MUTATE_CREATE ? open_req(&r, r.arg) : run(&r);
}

struct finish_move { struct nn_moveguards g; struct mount *target; };

/* A single fsd job covers verification of both paths and the final remove. */
static int do_finish_move(struct vreq *r)
{
    const struct finish_move *x = r->buf;
    uint32_t media = x->g.from.media ? x->g.from.media : x->g.to.media;
    if (x->g.from.media && x->g.to.media && x->g.from.media != x->g.to.media)
        return SYS_EBUSY;
    if (x->g.from.size != x->g.to.size ||
        (x->target == r->m && x->g.from.path_tag == x->g.to.path_tag)) return SYS_EINVAL;
    if (media) usbfs_expect(media);
    int e = match_guard(r->m, r->path, &x->g.from, NN_TYPE_FILE);
    if (!e) e = match_guard(x->target, r->path2, &x->g.to, NN_TYPE_FILE);
    if (!e && media) {
        e = no_usb_journal();
        if (!e) {
            uint32_t observed;
            e = usbfs_epoch(&observed);
            if (!e && observed != media) e = SYS_EBUSY;
        }
    }
    if (!e) {
        if (is_usb(r)) { mutated(r); e = usbfs_remove_regular(r->m, r->path); }
        else e = do_remove(r);
    }
    if (media) usbfs_expect(0);
    return e;
}

int vfs_finish_move(const char *from, const char *to, const struct nn_moveguards *g)
{
    if (!g) return SYS_EINVAL;
    char abs[NN_PATH_MAX], abs2[NN_PATH_MAX];
    struct finish_move x = { .g = *g };
    struct vreq r = { .fn = do_finish_move, .buf = &x };
    int e = resolve(from, abs, &r);
    if (e) return e;
    e = vfs_abspath(task_self()->cwd, to, abs2, sizeof abs2);
    if (e < 0) return e;
    x.target = lookup(abs2, &r.path2);
    if (!r.m->serialized || !x.target->serialized) return SYS_EROFS;
    if (!strcmp(r.path, "/") || !strcmp(r.path2, "/")) return SYS_EINVAL;
    return run(&r);
}

struct replace {
    struct nn_fileguard *out;
    struct nn_fileguard want;
    struct nn_filedata payload;
};

/* No fsd task or USB operation can interleave between proving the original
 * and publishing the verified littlefs close via atomic rename. */
static int do_replace(struct vreq *r)
{
    struct replace *x = r->buf;
    int e = match_guard(r->m, r->path, &x->want, NN_TYPE_FILE);
    if (e) return e;

    const int flags = O_WRONLY | O_CREAT | O_EXCL;
    struct file f = { .mnt = r->m, .flags = (uint16_t)flags, .refs = 1 };
    char stage[] = "/.ne000000";
    static const char hex[] = "0123456789abcdef";
    for (unsigned i = 0; i < 16; ++i) {
        uint32_t tag = revision(r);
        for (int j = 9; j >= 4; --j, tag >>= 4) stage[j] = hex[tag & 15u];
        mutated(r);
        e = OPS(r)->open(r->m, stage, flags, &f);
        if (e != SYS_EEXIST) break;
    }
    if (e) return e;
    const uint8_t *data = x->payload.data;
    for (uint32_t left = x->payload.size; left;) {
        int n = OPS(r)->write(&f, data, left);
        if (n <= 0 || (uint32_t)n > left) { e = n < 0 ? n : SYS_EIO; break; }
        data += n;
        left -= (uint32_t)n;
    }
    int closed = OPS(r)->close(&f);
    if (!e) e = closed;
    if (!e) e = OPS(r)->rename(r->m, stage, r->path);
    if (e) OPS(r)->remove(r->m, stage);
    else *x->out = (struct nn_fileguard){ x->payload.size, revision(r), 0, x->want.path_tag };
    return e;
}

int vfs_replacefile(const char *path, struct nn_fileguard *g, const struct nn_filedata *req)
{
    if (!g || !req || (!req->data && req->size) || req->size > 1024) return SYS_EINVAL;
    char abs[NN_PATH_MAX];
    struct replace x = { g, *g, *req };
    struct vreq r = { .fn = do_replace, .buf = &x };
    int e = resolve(path, abs, &r);
    if (!e && r.m != &mounts[MOUNTS - 1]) e = SYS_EROFS;
    return e ? e : run(&r);
}

static int do_mkfs(struct vreq *r) { mutated(r); return rootfs_format(r->m); }
static int do_call(struct vreq *r) { return r->call(r->buf); }

int vfs_in_fsd(int (*fn)(void *ctx), void *ctx)
{
    struct vreq r = { .fn = do_call, .m = &mounts[MOUNTS - 1], .call = fn, .buf = ctx };
    return run(&r);
}

int vfs_mkfs(const char *path)
{
    char abs[NN_PATH_MAX];
    struct vreq r = { .fn = do_mkfs };
    int e = resolve(path, abs, &r);
    if (e) return e;
    if (r.m != &mounts[MOUNTS - 1] || strcmp(abs, "/")) return SYS_EINVAL;
    return run(&r);
}

int vfs_statfs(const char *path, struct nn_statfs *s) { return path_request(do_statfs, path, s); }

int vfs_chdir(const char *path)
{
    char abs[NN_PATH_MAX];
    struct nn_stat st;
    int n = vfs_abspath(task_self()->cwd, path, abs, sizeof abs);
    if (n < 0) return n;
    int e = vfs_stat(abs, &st);
    if (e) return e;
    if (st.type != NN_TYPE_DIR) return SYS_ENOTDIR;
    char *copy = 0;
    if (strcmp(abs, "/")) {
        copy = kmalloc_high((uint32_t)n + 1);        /* lives as long as the task, usually a shell */
        if (!copy) return SYS_ENOMEM;
        strcpy(copy, abs);
    }
    struct task *t = task_self();
    kfree(t->cwd);
    t->cwd = copy;
    return 0;
}

int vfs_getcwd(char *buf, uint32_t n)
{
    const char *cwd = task_self()->cwd ? task_self()->cwd : "/";
    uint32_t len = (uint32_t)strlen(cwd);
    if (len + 1 > n) return SYS_ENAMETOOLONG;
    strcpy(buf, cwd);
    return (int)len;
}
