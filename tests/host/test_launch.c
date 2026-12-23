/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Exercise the real handoff state machine, including blocking-load races. */
#include "../../kernel/launch.h"
#include "../../kernel/exec.h"
#include "../../kernel/xip.h"
#include "../../kernel/task.h"
#include "../../lib/sys.h"
#include "check.h"
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <setjmp.h>

static struct task shell = { .pid = 17 }, child;
static int result = 23, starts, joins, reenter, tty_refs = 1;
static struct nn_exec req;
static int telnet_busy, http_busy, drain_error;
int httpd_quiesce(void)
{
    CHECK(launch_active());
    return drain_error;
}
int httpd_busy(void) { return http_busy; }
int telnetd_busy(void) { return telnet_busy; }

static struct task *current = &shell;
struct task *task_self(void) { return current; }
int task_tty_users(const struct tty *tty) { (void)tty; return tty_refs; }
void kprintf(const char *fmt, ...) { (void)fmt; }
int exec_prepare(const struct nn_exec *r, struct task **out)
{
    CHECK(r == &req);
    CHECK(launch_active());                 /* reserved before loader blocks */
    if (reenter) {
        CHECK_EQ_INT(launch_program(r), SYS_EBUSY);
        launch_poll();
        CHECK_EQ_INT(starts, 0);
    }
    if (result < 0) return result;
    child = (struct task){ .pid = (uint16_t)result, .state = TASK_SLEEPING, .prio = 2 };
    *out = &child;
    return result;
}
static struct task worker;
static jmp_buf worker_exit;
static int worker_spawns, worker_joins, queued;
static void (*worker_entry)(void *);
static void *worker_arg;

static int high_allocs;
void *kmalloc_high(size_t n) { ++high_allocs; return malloc(n); }
void kfree(void *p) { free(p); }
int vfs_abspath(const char *cwd, const char *path, char *out, uint32_t n)
{
    CHECK(!strcmp(cwd, "/work"));
    CHECK(strlen(path) < n);
    strcpy(out, path);
    return (int)strlen(out);
}
struct task *task_spawn(const char *name, void (*entry)(void *), void *arg,
                        uint32_t stack, uint8_t prio, int flags)
{
    (void)name; (void)stack; (void)prio; (void)flags;
    ++worker_spawns;
    worker_entry = entry;
    worker_arg = arg;
    worker.state = TASK_READY;
    return &worker;
}
void task_exit(int result)
{
    worker.exit_code = result;
    worker.state = TASK_ZOMBIE;
    longjmp(worker_exit, 1);
}
static struct loaded_image staged;
static int staged_live, stage_starts;
int exec_load(const char *path, struct exec_image *out)
{
    CHECK(!strcmp(path, req.path));
    CHECK(launch_active());
    CHECK_EQ_INT(launch_program(&req), SYS_EBUSY);
    if (result < 0) return result;
    out->block = &staged;
    staged_live = 1;
    return 0;
}
int exec_start(struct exec_image *image, const struct nn_exec *r, struct task **out)
{
    CHECK(staged_live && image->block == &staged);
    CHECK(!r || r == &req || (queued && !strcmp(r->path, req.path)));
    if (queued && r) CHECK(worker_joins && r->argc == 1 && !strcmp(r->argv[0], "game"));
    staged_live = 0;
    image->block = 0;
    if (!r) return SYS_EINVAL;
    ++stage_starts;
    if (result < 0) return result;
    child = (struct task){ .pid = (uint16_t)result, .state = TASK_SLEEPING, .prio = 2 };
    *out = &child;
    return result;
}
void task_start(struct task *t)
{
    CHECK(t == &child); CHECK_EQ_INT(t->state, TASK_SLEEPING);
    t->state = TASK_READY; ++starts;
}
int task_join(struct task *t, uint32_t *cpu_ms)
{
    if (t == &worker) { ++worker_joins; return worker.exit_code; }
    CHECK(t == &child); CHECK(!cpu_ms); CHECK_EQ_INT(t->state, TASK_ZOMBIE);
    ++joins; return 7;
}

int main(void)
{
    req = (struct nn_exec){ .path = "/bin/game", .fd_in = -1, .fd_out = -1 };
    CHECK(!launch_active()); launch_poll();
    CHECK_EQ_INT(launch_program(0), SYS_EINVAL);
    req.fd_in = 3; CHECK_EQ_INT(launch_program(&req), SYS_EINVAL); req.fd_in = -1;
    req.fd_out = 1; CHECK_EQ_INT(launch_program(&req), SYS_EINVAL); req.fd_out = -1;
    shell.user = 1; CHECK_EQ_INT(launch_program(&req), SYS_EINVAL); shell.user = 0;
    CHECK(!launch_active());

    telnet_busy = 1;
    CHECK_EQ_INT(launch_program(&req), SYS_EBUSY);
    CHECK_EQ_INT(launch_load(req.path), SYS_EBUSY);
    CHECK(!launch_active());
    telnet_busy = 0;
    http_busy = 1;
    CHECK_EQ_INT(launch_program(&req), SYS_EBUSY);
    CHECK_EQ_INT(launch_load(req.path), SYS_EBUSY);
    CHECK(!launch_active());
    http_busy = 0;
    drain_error = SYS_EBUSY;
    CHECK_EQ_INT(launch_program(&req), SYS_EBUSY);
    CHECK(!launch_active());
    drain_error = 0;

    CHECK_EQ_INT(launch_menu_request(), 0);
    CHECK(launch_active());
    CHECK_EQ_INT(launch_menu_request(), SYS_EBUSY);
    CHECK_EQ_INT(launch_program(&req), SYS_EBUSY);
    launch_menu_cancel();
    CHECK(!launch_active());
    CHECK_EQ_INT(launch_menu_request(), 0);
    result = SYS_ENOENT;
    CHECK_EQ_INT(launch_load(req.path), SYS_ENOENT); /* reservation transferred to worker and cleared on failure */
    CHECK(!launch_active());

    int errors[] = { SYS_ENOENT, SYS_ENOEXEC, SYS_ENOMEM, SYS_EMFILE };
    for (unsigned i = 0; i < sizeof errors / sizeof errors[0]; ++i) {
        result = errors[i]; reenter = 1;
        CHECK_EQ_INT(launch_program(&req), errors[i]);
        CHECK(!launch_active()); launch_poll(); CHECK_EQ_INT(starts, 0);
    }
    reenter = 0;
    for (int cycle = 0; cycle < 3; ++cycle) {
        result = 23 + cycle;
        CHECK_EQ_INT(launch_program(&req), result);
        CHECK(launch_active()); CHECK_EQ_INT(launch_program(&req), SYS_EBUSY);
        launch_poll(); CHECK_EQ_INT(starts, cycle);      /* shell still allocated */
        launch_task_reaped(99); launch_poll(); CHECK_EQ_INT(starts, cycle);
        child.tty = (struct tty *)&shell;
        launch_task_reaped(shell.pid);
        tty_refs = 2; launch_poll(); CHECK_EQ_INT(starts, cycle); /* old worker still owns tty */
        tty_refs = 1; launch_poll(); CHECK_EQ_INT(starts, cycle); /* release own tty first */
        CHECK(!child.tty);
        launch_poll(); CHECK_EQ_INT(starts, cycle + 1);
        CHECK(launch_active());
        child.state = TASK_SLEEPING; launch_poll(); CHECK_EQ_INT(starts, cycle + 1);
        CHECK_EQ_INT(joins, cycle);
        child.state = TASK_ZOMBIE; launch_poll();
        CHECK_EQ_INT(joins, cycle + 1); CHECK(launch_active());
        launch_poll(); CHECK(launch_active()); /* detached child still owns image/heap */
        CHECK_EQ_INT(launch_program(&req), SYS_EBUSY);
        tty_refs = 0; launch_poll(); CHECK(!launch_active());
        launch_poll(); CHECK_EQ_INT(joins, cycle + 1);
    }
    result = SYS_ENOMEM;
    CHECK_EQ_INT(launch_load(req.path), SYS_ENOMEM);
    CHECK(!launch_active() && !staged_live);
    for (int i = 0; i < 3; ++i) {
        result = 31;
        CHECK_EQ_INT(launch_load(req.path), 0);
        CHECK(launch_active() && staged_live);
        CHECK_EQ_INT(launch_finish(&req), SYS_EBUSY);
        CHECK_EQ_INT(launch_program(&req), SYS_EBUSY);
        launch_task_reaped(99);
        CHECK_EQ_INT(launch_finish(&req), SYS_EBUSY);
        CHECK(staged_live);
        /* The real reaper issues this only after child stack/cwd are freed. */
        launch_task_reaped(shell.pid);
        CHECK_EQ_INT(launch_program(&req), SYS_EBUSY); /* stage keeps reservation */
        if (i == 0) CHECK_EQ_INT(launch_finish(0), SYS_EINVAL); /* cancel */
        if (i == 1) {
            result = SYS_ENOMEM;
            CHECK_EQ_INT(launch_finish(&req), SYS_ENOMEM); /* spawn failure */
        }
        if (i == 2) {
            CHECK_EQ_INT(launch_finish(&req), 31);
            CHECK_EQ_INT(child.prio, 5);
            CHECK(launch_active() && !staged_live);
            tty_refs = 1;
            launch_poll(); launch_poll();
            CHECK_EQ_INT(starts, 4);
            child.state = TASK_ZOMBIE;
            launch_poll();
            tty_refs = 0;
            launch_poll();
        }
        CHECK(!launch_active() && !staged_live);
    }
    CHECK_EQ_INT(stage_starts, 2);
    queued = 1;
    char name[] = "game";
    char *args[] = { name, 0 };
    req.argv = args;
    req.argc = 1;
    shell.image = &staged;          /* trusted loaded shell, not a user-spawned child */
    shell.cwd = "/work";
    shell.prio = 5;
    shell.tty = (struct tty *)&shell;
    CHECK_EQ_INT(launch_program(&req), 0);
    strcpy(name, "bad");             /* queued request owns arguments */
    launch_poll(); CHECK_EQ_INT(worker_spawns, 0);
    launch_task_reaped(shell.pid);
    tty_refs = 1;
    launch_poll(); CHECK_EQ_INT(worker_spawns, 0);
    tty_refs = 0;
    launch_poll(); CHECK_EQ_INT(worker_spawns, 1);
    if (!setjmp(worker_exit)) worker_entry(worker_arg);
    CHECK_EQ_INT(worker_joins, 0);
    launch_poll(); CHECK_EQ_INT(worker_joins, 1);
    CHECK(child.cwd && !strcmp(child.cwd, "/work"));
    CHECK_EQ_INT(child.prio, shell.prio);
    free(child.cwd);
    child.cwd = 0;
    tty_refs = 1;
    launch_poll(); launch_poll();
    CHECK_EQ_INT(starts, 5);
    child.state = TASK_ZOMBIE;
    launch_poll();
    tty_refs = 0;
    launch_poll();
    CHECK(!launch_active());
    CHECK_EQ_INT(launch_take_error(1), 0);
    CHECK_EQ_INT(launch_program(&req), 0);
    launch_task_reaped(shell.pid);
    launch_poll();
    result = EXEC_XIP_BUSY;
    if (!setjmp(worker_exit)) worker_entry(worker_arg);
    launch_poll();
    CHECK(!launch_active());
    CHECK_EQ_INT(launch_take_error(0), EXEC_XIP_BUSY);
    CHECK_EQ_INT(launch_take_error(1), EXEC_XIP_BUSY);
    CHECK_EQ_INT(launch_take_error(1), 0);
    /* A foreground root can replace itself, but its children cannot.
     * The worker must not load the second image until the first root and
     * all of its detached user tasks have released their resources. */
    result = 31;
    CHECK_EQ_INT(launch_load(req.path), 0);
    launch_task_reaped(shell.pid);
    strcpy(name, "game");
    CHECK_EQ_INT(launch_finish(&req), 31);
    child.user = 1; child.cwd = "/work"; tty_refs = 1;
    launch_poll(); launch_poll();
    CHECK_EQ_INT(starts, 6);
    shell.user = 1;
    CHECK_EQ_INT(launch_program(&req), SYS_EINVAL);
    shell.user = 0;
    int before = worker_spawns;
    current = &child;
    int high_before = high_allocs;
    CHECK_EQ_INT(launch_program(&req), 0);
    CHECK_EQ_INT(high_allocs, high_before + 2);
    CHECK_EQ_INT(launch_program(&req), SYS_EBUSY);
    launch_poll();
    CHECK_EQ_INT(worker_spawns, before);
    current = &shell;
    child.state = TASK_ZOMBIE;
    launch_poll(); launch_poll();
    CHECK_EQ_INT(worker_spawns, before);  /* detached editor not reaped yet */
    tty_refs = 0;
    launch_poll();
    CHECK_EQ_INT(worker_spawns, before + 1);
    if (!setjmp(worker_exit)) worker_entry(worker_arg);
    launch_poll(); launch_poll(); launch_poll();
    CHECK_EQ_INT(starts, 7);
    free(child.cwd);
    child.cwd = 0;
    child.state = TASK_ZOMBIE;
    launch_poll(); launch_poll();
    CHECK(!launch_active());
    return check_summary("test_launch");
}
