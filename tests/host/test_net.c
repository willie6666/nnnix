/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The real TCP send loop against stalled and progressing peers. */
#include "../../net/net.h"
#include "../../kernel/task.h"
#include "check.h"

volatile uint32_t jiffies;
static struct task me;
static unsigned waits, writes;
static int progress;
struct task *task_self(void) { return &me; }
uint16_t w5500_tx_room(int sn) { (void)sn; return progress ? 1 : 0; }
int w5500_can_send(int sn) { (void)sn; return 1; }
int w5500_wait(int sn, uint32_t ms)
{
    (void)sn; jiffies += ms;
    if (++waits == 3) me.killed = 1;
    return 0;
}
int w5500_write(int sn, const void *p, uint16_t n)
{
    (void)sn; (void)p; (void)n;
    if (++writes == 3) me.killed = 1;
    return 0;
}
int w5500_push(int sn) { (void)sn; return 0; }

int main(void)
{
    char buf[16] = {0};
    CHECK_EQ_INT(net_send(5, buf, sizeof buf), -EINTR_TASK);
    CHECK_EQ_INT(waits, 3);
    CHECK(jiffies < 100);
    me.killed = 0; progress = 1;
    CHECK_EQ_INT(net_send(5, buf, sizeof buf), -EINTR_TASK);
    CHECK_EQ_INT(writes, 3);
    me.killed = 0; writes = 0;
    CHECK_EQ_INT(net_send(5, buf, 2), 2);
    CHECK_EQ_INT(writes, 2);
    return check_summary("test_net");
}
