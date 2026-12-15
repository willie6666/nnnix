/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "../../kernel/sync.h"
#include "check.h"

volatile uint32_t jiffies;
static uint32_t left[4];
static unsigned calls;
static struct sem sm;
static int forever;

int sched_block(struct waitq *q, uint32_t ms, uint32_t primask)
{
    (void)primask;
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
    return check_summary("test_sync");
}
