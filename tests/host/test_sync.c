/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "../../kernel/sync.h"
#include "check.h"
#include "../../lib/sys.h"

volatile uint32_t jiffies;
static uint32_t left[4];
static unsigned calls;
static struct sem sm;
static int forever;
static struct mutex m;
static struct task owner, waiter, later;
static struct task *current;
static unsigned mutex_blocks, wakes;

int sched_running(void) { return current != 0; }
struct task *task_self(void) { return current; }

struct task *waitq_pop(struct waitq *q)
{
    struct task *t = q->head;
    if (t) {
        q->head = t->wait_next;
        if (!q->head) q->tail = 0;
        t->wait_next = 0;
    }
    return t;
}

void sched_wake(struct task *t, int result)
{
    CHECK(t == &waiter);
    CHECK(m.owner == 0);    /* wake is notification, not a handoff */
    CHECK_EQ_INT(result, 0);
    ++wakes;
}

int sched_block_interruptible(struct waitq *q, uint32_t ms, uint32_t primask)
{
    CHECK(q == &m.wq);
    CHECK_EQ_INT(ms, 0);
    CHECK_EQ_INT(primask, 0);
    CHECK(current == &waiter && m.owner == &owner && current->killed);
    return -EINTR_TASK;
}

static int model_mutex_block(void)
{
    CHECK(current == &waiter);
    CHECK(!m.wq.head && !m.wq.tail);
    m.wq.head = m.wq.tail = current;
    if (mutex_blocks++ == 0) {
        current = &owner;
        mutex_unlock(&m);
        current = &later;
        CHECK_EQ_INT(mutex_trylock(&m), 1);   /* run before woken waiter */
    } else {
        current = &later;
        mutex_unlock(&m);
    }
    current = &waiter;
    return 0;
}

static void test_mutex(void)
{
    /* Boot has no scheduler: it cannot assign an owner. */
    CHECK_EQ_INT(mutex_trylock(&m), 1);
    CHECK(m.owner == 0);
    current = &owner;
    mutex_lock(&m);
    CHECK(m.owner == &owner);
    current = &later;
    mutex_unlock(&m);
    CHECK(m.owner == &owner);
    CHECK_EQ_INT(mutex_trylock(&m), 0);

    current = &waiter;
    waiter.killed = 1;
    CHECK_EQ_INT(mutex_lock_killable(&m), SYS_EINTR);
    CHECK(m.owner == &owner && !m.wq.head);
    waiter.killed = 0;
    mutex_lock(&m);
    CHECK_EQ_INT(mutex_blocks, 2);
    CHECK_EQ_INT(wakes, 2);
    CHECK(m.owner == &waiter && !m.wq.head && !m.wq.tail);
    mutex_unlock(&m);
    CHECK(m.owner == 0);
}


int sched_block(struct waitq *q, uint32_t ms, uint32_t primask)
{
    (void)primask;
    if (q == &m.wq) { CHECK_EQ_INT(ms, 0); return model_mutex_block(); }
    CHECK(q == &sm.wq);
    CHECK(calls < sizeof left / sizeof left[0]);
    if (calls >= sizeof left / sizeof left[0]) return -ETIMEDOUT;
    left[calls++] = ms;
    if (forever) {
        if (calls == 2) sm.count = 1;
        return 0;
    }
    /* An ordinary wake leaves no token if another task already took it. */
    jiffies += calls == 1 ? 6u : 4u;
    return 0;
}

int main(void)
{
    sm.count = 1;
    CHECK_EQ_INT(sem_take(&sm, 10), 0);
    CHECK_EQ_INT(calls, 0);

    jiffies = UINT32_MAX - 3;
    CHECK_EQ_INT(sem_take(&sm, 10), -ETIMEDOUT);
    CHECK_EQ_INT(calls, 2);
    CHECK_EQ_INT(left[0], 10);
    CHECK_EQ_INT(left[1], 4);

    forever = 1;
    calls = 0;
    CHECK_EQ_INT(sem_take(&sm, SEM_FOREVER), 0);
    CHECK_EQ_INT(calls, 2);
    CHECK_EQ_INT(left[0], SEM_FOREVER);
    CHECK_EQ_INT(left[1], SEM_FOREVER);
    test_mutex();
    return check_summary("test_sync");
}
