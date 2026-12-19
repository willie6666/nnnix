/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Exercise scheduler selection directly, including the 32-bit sequence wrap. */
#include <stdint.h>
void console_lcd_owner_exit(uint16_t pid) { (void)pid; }
#include "../../kernel/task.c"
#include "check.h"
#include <stdlib.h>
#include <setjmp.h>

volatile uint32_t jiffies;
static int pended;
static unsigned frees, owners, releases;
static uint16_t reaped, reassigned_from, reassigned_to;
static jmp_buf exited;
static int exit_test;
void kfree(void *p) { if (p) ++frees; }
int kmem_free_owned(uint16_t pid) { owners += pid; return 0; }
int kmem_reown(uint16_t from, uint16_t to) { reassigned_from = from; reassigned_to = to; return 0; }
void xip_release(struct loaded_image *p) { if (p) ++releases; }
void launch_task_reaped(uint16_t pid) { reaped = pid; }
void arch_pend_switch(void) { ++pended; if (exit_test) longjmp(exited, 1); }
int exec_is_program_code(uint32_t pc) { (void)pc; return 0; }
static int close_error;
int vfs_task_exit(void) { return close_error; }
int kmem_neighbours(const void *p, uint32_t out[5]) { (void)p; (void)out; return 0; }
void kprintf(const char *fmt, ...) { (void)fmt; }
void panic(const char *fmt, ...) { (void)fmt; abort(); }

static struct task a, b, c;
static uint32_t stacks[3][64];
static void setup(void)
{
    memset(tasks, 0, sizeof tasks);
    struct task *ts[] = { &a, &b, &c };
    for (int i = 0; i < 3; ++i) {
        for (unsigned k = 0; k < 64; ++k) stacks[i][k] = STACK_FILL;
        *ts[i] = (struct task){ .pid = (uint16_t)(i + 1), .prio = 5, .state = TASK_READY,
                                .stack = stacks[i], .stack_size = sizeof stacks[i], .sp = stacks[i] + 48,
                                .slice = SLICE_MS };
        tasks[i] = ts[i];
    }
    running = 1; sched_current = &a; switch_seq = 100; pended = 0;
}

int main(void)
{
    setup();
    a.last_run = 99; b.last_run = 98; c.last_run = 97;
    CHECK(pick() == &c);
    c.prio = 6; CHECK(pick() == &b);
    b.state = TASK_BLOCKED; CHECK(pick() == &a);
    b.state = TASK_READY; b.preempted = 1; CHECK(pick() == &b);
    a.prio = 4; CHECK(pick() == &a);   /* priority still comes first */

    setup(); switch_seq = 1;
    a.last_run = 1; b.last_run = UINT32_MAX; c.last_run = 0;
    CHECK(pick() == &b);              /* b waited across the wrap */
    a.slice = 0;
    sched_switch();
    CHECK(task_self() == &b);
    CHECK_EQ_INT(b.slice, SLICE_MS);
    CHECK_EQ_INT(b.last_run, 2);
    b.slice = 0; sched_switch(); CHECK(task_self() == &c);
    c.slice = 0; sched_switch(); CHECK(task_self() == &a);

    /* A complete slice rotates equal priorities, also through UINT32_MAX. */
    setup(); switch_seq = UINT32_MAX - 1;
    a.last_run = switch_seq; b.last_run = switch_seq - 2; c.last_run = switch_seq - 1;
    for (int round = 0; round < 4; ++round) {
        struct task *order[] = { &b, &c, &a };
        for (int i = 0; i < 3; ++i) {
            cur()->slice = 1; sched_tick();
            CHECK(cur()->slice == 0);
            sched_switch(); CHECK(cur() == order[i]);
        }
    }

    /* Timeout wake-up uses signed tick differences on either side of wrap. */
    setup(); b.state = TASK_SLEEPING; b.wake_at = 3; b.prio = 2;
    jiffies = UINT32_MAX; sched_tick(); CHECK_EQ_INT(b.state, TASK_SLEEPING);
    jiffies = 3; sched_tick(); CHECK_EQ_INT(b.state, TASK_READY);
    CHECK_EQ_INT(b.wait_result, -ETIMEDOUT);
    CHECK_EQ_INT(b.wake_at, 0); CHECK(pended > 0);
    /* Direct sleep/wait (not just semaphore) bounds large finite delays. */
    setup(); jiffies = 100;
    sched_block(0, (uint32_t)INT32_MAX + 1u, 0);
    CHECK_EQ_INT(a.wake_at, 100u + INT32_MAX);
    sched_tick(); CHECK_EQ_INT(a.state, TASK_SLEEPING);
    setup(); jiffies = (uint32_t)INT32_MAX + 2u;
    sched_block(0, INT32_MAX, 0);  /* exact mathematical deadline is zero */
    CHECK_EQ_INT(a.wake_at, UINT32_MAX);
    sched_tick(); CHECK_EQ_INT(a.state, TASK_SLEEPING);
    jiffies = UINT32_MAX; sched_tick(); CHECK_EQ_INT(a.state, TASK_READY);
    setup(); jiffies = UINT32_MAX;
    sched_block(0, 1, 0);
    CHECK_EQ_INT(a.wake_at, 1);
    /* Expire one waiter without disturbing the remaining wait queue. */
    setup();
    struct waitq timed = { 0 };
    b.state = c.state = TASK_BLOCKED;
    b.wake_at = 30; c.wake_at = 35;
    waitq_append(&timed, &b);
    waitq_append(&timed, &c);
    jiffies = 30;
    sched_tick();
    CHECK_EQ_INT(b.wait_result, -ETIMEDOUT);
    CHECK(!b.waitq);
    CHECK(timed.head == &c && timed.tail == &c && c.waitq == &timed);
    CHECK_EQ_INT(c.state, TASK_BLOCKED);
    sched_wake(&c, 0);
    jiffies = 35;
    sched_tick();
    CHECK_EQ_INT(c.wait_result, 0);
    CHECK(!timed.head && !timed.tail);
    /* Zombies retain terminal storage until their task allocations are reaped. */
    setup();
    a.tty = b.tty = (struct tty *)&a; c.tty = 0;
    b.user = 1; b.state = TASK_ZOMBIE;
    CHECK_EQ_INT(task_tty_users(a.tty), 2);
    CHECK_EQ_INT(task_tty_users(0), 0);
    c.user = 1; CHECK_EQ_INT(task_tty_users(0), 1);
    /* kd can reclaim detached zombies while a user remains continuously ready;
     * a live detached child and a zombie with a joiner must remain intact. */
    setup(); frees = owners = releases = 0; reaped = 0;
    b.state = TASK_ZOMBIE; b.detached = 1;
    c.state = TASK_ZOMBIE; c.detached = 0;
    struct loaded_image image = { .refs = 1 };
    b.image = &image;
    task_reap_detached();
    CHECK(tasks[0] == &a); CHECK(!tasks[1]); CHECK(tasks[2] == &c);
    CHECK(pick() == &a); CHECK_EQ_INT(frees, 1);
    CHECK_EQ_INT(owners, 2); CHECK_EQ_INT(reaped, 2); CHECK_EQ_INT(releases, 1);
    task_reap_detached(); CHECK_EQ_INT(frees, 1);
    c.state = TASK_READY; c.detached = 1;
    task_reap_detached(); CHECK(tasks[2] == &c);
    /* A reaping entry may still have a PID but cannot receive image heap. */
    setup();
    struct loaded_image shared = { .refs = 2 };
    b.image = c.image = &shared;
    sched_current = &c;
    CHECK(task_heap_owner(b.pid));
    CHECK(task_heap_owner(c.pid));
    CHECK(!task_heap_owner(a.pid) && !task_heap_owner(0));
    task_free(&b, 0);
    CHECK(!b.image && !task_heap_owner(b.pid));
    CHECK_EQ_INT(shared.refs, 1);
    CHECK_EQ_INT(reassigned_from, b.pid);
    CHECK_EQ_INT(reassigned_to, c.pid);
    task_free(&c, 0);
    CHECK_EQ_INT(shared.refs, 0);
    /* A failed final write-back defeats success but retains an earlier error. */
    close_error = SYS_EIO;
    setup(); a.user = 1; exit_test = 1;
    if (!setjmp(exited)) task_exit(0);
    CHECK_EQ_INT(a.exit_code, 1);
    setup(); a.user = 1;
    if (!setjmp(exited)) task_exit(7);
    CHECK_EQ_INT(a.exit_code, 7);
    /* A main() returning after an interrupted write still reports kill=130. */
    setup(); a.user = a.killed = 1; exit_test = 1;
    if (!setjmp(exited)) task_exit(0);
    exit_test = 0;
    CHECK_EQ_INT(a.state, TASK_ZOMBIE); CHECK_EQ_INT(a.exit_code, 130);
    return check_summary("test_task");
}
