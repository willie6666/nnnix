/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Exercise the real handoff state machine, including blocking-load races. */
#include "../../kernel/launch.h"
#include "../../kernel/exec.h"
#include "../../kernel/xip.h"
#include "../../kernel/task.h"
#include "../../lib/sys.h"
#include "check.h"
#include <stdarg.h>

static struct task shell = { .pid = 17 }, child;
static int result = 23, starts, joins, reenter, tty_refs = 1;
static struct nn_exec req;

struct task *task_self(void) { return &shell; }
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
    child = (struct task){ .pid = (uint16_t)result, .state = TASK_SLEEPING };
    *out = &child;
    return result;
}
static struct loaded_image staged;
static int staged_live, stage_starts;
int exec_load(const char *path, struct exec_image *out)
{
    CHECK(path == req.path);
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
    CHECK(!r || r == &req);
    staged_live = 0;
    image->block = 0;
    if (!r) return SYS_EINVAL;
    ++stage_starts;
    if (result < 0) return result;
    child = (struct task){ .pid = (uint16_t)result, .state = TASK_SLEEPING };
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
    return check_summary("test_launch");
}
