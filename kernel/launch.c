/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "launch.h"
#include "exec.h"
#include "task.h"
#include "klog.h"
#include "../arch/nuc140/arch.h"

static struct task *program;
static uint16_t launcher;
static uint8_t started;
static struct exec_image pending;

int launch_active(void) { return launcher || program || started || pending.block; }

static int reserve(void)
{
    uint32_t s = irq_save();
    if (launch_active()) { irq_restore(s); return SYS_EBUSY; }
    launcher = task_self()->pid;           /* reserve before loading can block */
    irq_restore(s);
    return 0;
}

int launch_program(const struct nn_exec *req)
{
    /* Only shell tasks may hand off. No terminal/file references are kept:
     * stdout/stderr use the kernel log; input comes from /dev/input. */
    if (!req || req->fd_in != -1 || req->fd_out != -1 || task_self()->user) return SYS_EINVAL;
    int e = reserve();
    if (e) return e;
    int pid = exec_prepare(req, &program);
    if (pid < 0) launcher = 0;             /* caller retains its shell on failure */
    return pid;
}

int launch_load(const char *path)
{
    int e = reserve();
    if (e) return e;
    e = exec_load(path, &pending);
    if (e) launcher = 0;
    return e;
}

int launch_finish(const struct nn_exec *req)
{
    if (!pending.block) return SYS_EINVAL;
    if (launcher) return SYS_EBUSY;    /* worker's stack has not been freed yet */
    return exec_start(&pending, req, &program);
}

void launch_task_reaped(uint16_t pid)
{
    if (launcher == pid) launcher = 0;
}

void launch_poll(void)
{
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
        started = 3;
        kprintf("launch: exit %d\n", code);
    }
}
