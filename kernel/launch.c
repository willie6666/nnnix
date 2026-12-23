/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "launch.h"
#include "exec.h"
#include "task.h"
#include "klog.h"
#include "kmem.h"
#include "../fs/vfs.h"
#include "../lib/string.h"
#include "../user/nsh.h"
#include "../net/telnetd.h"
#include "../net/http.h"
#include "../arch/nuc140/arch.h"

static struct task *program;
static uint16_t launcher;
static uint8_t started;
static struct exec_image pending;
struct deferred_launch {
    struct nn_exec req;
    struct tty *tty;
    char *cwd;
    uint8_t prio;
    char path[NN_PATH_MAX];
    char *argv[13];
    char args[];
};
static struct deferred_launch *deferred;
static struct task *loader;
static int notice;

int launch_take_error(int consume)
{
    int e = notice;
    if (consume) notice = 0;
    return e;
}


#if defined(NNNIX_HOST) || (defined(NNNIX_COMPACT) && !defined(NNNIX_COMPACT_DIAG))
static uint8_t menu_wait;
#else
#define menu_wait 0
#endif

int launch_active(void) { return menu_wait || launcher || program || started || pending.block || deferred; }

static int occupied(void)
{
    return launch_active() || telnetd_busy() || httpd_busy();
}

#if defined(NNNIX_HOST) || (defined(NNNIX_COMPACT) && !defined(NNNIX_COMPACT_DIAG))
/* kd reserves without ever waiting for kd. Once HTTP has been reaped the
 * menu can afford its load worker; that task then inherits the reservation. */
int launch_menu_request(void)
{
    uint32_t s = irq_save();
    int e = occupied() ? SYS_EBUSY : 0;
    if (!e) menu_wait = 1;
    irq_restore(s);
    return e;
}

void launch_menu_cancel(void) { menu_wait = 0; }
#endif

static int reserve(int menu)
{
    uint32_t s = irq_save();
#if defined(NNNIX_HOST) || (defined(NNNIX_COMPACT) && !defined(NNNIX_COMPACT_DIAG))
    if (menu && menu_wait) menu_wait = 0;
    else
#else
    (void)menu;
#endif
    if (occupied()) { irq_restore(s); return SYS_EBUSY; }
    launcher = task_self()->pid;           /* reserve before loading can block */
    irq_restore(s);
    int e = httpd_quiesce();
    if (e) launcher = 0;
    return e;
}

static int defer(const struct nn_exec *req, const struct task *self)
{
    if (!req->path || !req->argv || req->argc < 1 || req->argc > 12) return SYS_EINVAL;
    unsigned bytes = 0;
    for (int i = 0; i < req->argc; ++i) {
        if (!req->argv[i]) return SYS_EINVAL;
        unsigned n = strlen(req->argv[i]) + 1u;
        if (n > 512u - bytes) return SYS_EINVAL;
        bytes += n;
    }
    /* Arguments outlive the old task but not the new load. Keep them at
     * the high edge: a low first-fit can pin the middle of the region
     * reclaimed when a small foreground launcher exits. */
    struct deferred_launch *d = kmalloc_high(sizeof *d + bytes);
    if (!d) return SYS_ENOMEM;
    d->tty = self->tty;
    d->prio = self->prio;
    d->cwd = 0;
    int e = vfs_abspath(self->cwd ? self->cwd : "/", req->path, d->path, sizeof d->path);
    if (e > 0) e = 0;
    if (!e && self->cwd) {
        d->cwd = kmalloc_high(strlen(self->cwd) + 1);
        if (!d->cwd) e = SYS_ENOMEM;
        else strcpy(d->cwd, self->cwd);
    }
    if (e) { kfree(d); return e; }
    char *at = d->args;
    for (int i = 0; i < req->argc; ++i) {
        d->argv[i] = at;
        strcpy(at, req->argv[i]);
        at += strlen(at) + 1;
    }
    d->argv[req->argc] = 0;
    d->req = (struct nn_exec){ d->path, d->argv, req->argc, -1, -1 };
    deferred = d;
    return 0;
}

int launch_program(const struct nn_exec *req)
{
    /* A shell or the active foreground root can hand off. Its descendants
     * cannot. No file references survive the handoff. */
    if (!req || req->fd_in != -1 || req->fd_out != -1) return SYS_EINVAL;
    struct task *self = task_self();
    if (self == program && started == 2)
        return deferred ? SYS_EBUSY : defer(req, self);
    if (self->user) return SYS_EINVAL;
    int e = reserve(0);
    if (e) return e;
    int pid = self->image ? defer(req, self) : exec_prepare(req, &program);
    if (pid < 0) launcher = 0;             /* caller retains its shell on failure */
    return pid;
}

int launch_load(const char *path)
{
    int e = reserve(1);
    if (e) return e;
    e = exec_load(path, &pending);
    if (e) launcher = 0;
    return e;
}

int launch_finish(const struct nn_exec *req)
{
    if (!pending.block) return SYS_EINVAL;
    if (launcher) return SYS_EBUSY;    /* worker's stack has not been freed yet */
    int pid = exec_start(&pending, req, &program);
    if (pid > 0) program->prio = 5;  /* menu worker priority, not kd priority */
    return pid;
}

void launch_task_reaped(uint16_t pid)
{
    if (launcher == pid) launcher = 0;
}

static void load_deferred(void *arg)
{
    struct deferred_launch *d = arg;
    task_exit(exec_load(d->path, &pending));
}

/* The deferred request owns its arguments and cwd even after the shell is gone. */
static void poll_deferred(void)
{
    struct deferred_launch *d = deferred;
    if (launcher || task_tty_users(d->tty)) return;
    if (!loader) {
        loader = task_spawn("open", load_deferred, d, NSH_STACK, 5, 0);
        if (loader) return;
    } else if (loader->state != TASK_ZOMBIE) return;

    int e = loader ? task_join(loader, 0) : SYS_ENOMEM;
    loader = 0;
    if (e > 0) e = SYS_EIO;
    if (pending.block) {
        int r = exec_start(&pending, e ? 0 : &d->req, &program);
        if (!e && r < 0) e = r;
    }
    if (program) {
        /* TASK_PAUSED has no run queue entry; publish the shell's normal
         * priority before launch_poll ever makes the game runnable. */
        program->prio = d->prio;
        kfree(program->cwd);
        program->cwd = d->cwd;
        d->cwd = 0;
    }
    if (e) notice = e;
    if (e == EXEC_XIP_BUSY) kprintf("launch %s: XIP busy\n", d->path);
    else if (e) kprintf("launch: %s failed (%d)\n", d->path, e);
    kfree(d->cwd);
    kfree(d);
    deferred = 0;
}

void launch_poll(void)
{
    if (deferred && !program) { poll_deferred(); return; }
    /* The root may exit before its cancelled descendants have released their
     * shared image and heap. Keep logins closed until kd has reaped them. */
    if (started == 3) {
        if (!task_tty_users(0)) started = 0;
        return;
    }
    if (!program || launcher) return;
    if (!started) {
        /* Old jobs may still be closing files, or waiting to be reaped by
         * kd. Keep their terminal alive until only this paused task holds
         * it, then let console/telnet cleanup finish before the next poll. */
        if (task_tty_users(program->tty) > 1) return;
        program->tty = 0;
        started = 1;
        return;
    }
    if (started == 1) {
        started = 2;
        kprintf("launch: start %u\n", program->pid);
        task_start(program);
    } else if (program->state == TASK_ZOMBIE) {
        int code = task_join(program, 0);
        program = 0;
        started = deferred ? 0 : 3;
        kprintf("launch: exit %d\n", code);
    }
}
