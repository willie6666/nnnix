/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The real TCP send loop against stalled and progressing peers. */
#include "../../net/net.h"
#include "../../kernel/task.h"
#include "check.h"

volatile uint32_t jiffies;
static struct task me;
static unsigned waits, writes;
static int progress, reboot_on_wait;
static uint32_t generation;
uint32_t w5500_generation(void) { return generation; }
struct task *task_self(void) { return &me; }
uint16_t w5500_tx_room(int sn) { (void)sn; return progress ? 1 : 0; }
int w5500_can_send(int sn) { (void)sn; return 1; }
int w5500_wait(int sn, uint32_t ms)
{
    (void)sn; jiffies += ms;
    if (reboot_on_wait) { ++generation; progress = 1; }
    else if (++waits == 3) me.killed = 1;
    return 0;
}
int w5500_write(int sn, const void *p, uint16_t n)
{
    (void)sn; (void)p; (void)n;
    if (++writes == 3) me.killed = 1;
    return 0;
}
int w5500_push(int sn) { (void)sn; return 0; }

static uint8_t status = W5500_SOCK_CLOSE_WAIT;
static uint16_t rx;
static unsigned listen_calls;
uint8_t w5500_status(int sn) { (void)sn; return status; }
uint16_t w5500_rx_available(int sn) { (void)sn; return rx; }
int w5500_recv(int sn, void *p, uint16_t n) { (void)sn; (void)p; (void)n; return 0; }
void w5500_close(int sn) { (void)sn; status = W5500_SOCK_CLOSED; }
int w5500_tcp_listen(int sn, uint16_t port)
{
    (void)sn; (void)port; ++listen_calls; status = W5500_SOCK_LISTEN;
    return 0;
}
void kprintf(const char *fmt, ...) { (void)fmt; }

int main(void)
{
    char buf[16] = {0};
    /* A short wait is not rounded up to a 100 ms event poll, including
     * when the remaining deadline crosses tick rollover. */
    status = W5500_SOCK_ESTABLISHED;
    waits = 0;
    jiffies = UINT32_MAX - 20u;
    CHECK_EQ_INT(net_recv(5, buf, sizeof buf, 101), -ETIMEDOUT);
    CHECK_EQ_INT(jiffies, 80);
    CHECK_EQ_INT(waits, 2);
    CHECK_EQ_INT(net_recv(5, buf, sizeof buf, 1), -ETIMEDOUT);
    CHECK_EQ_INT(jiffies, 81);
    me.killed = 0;
    waits = 0;
    jiffies = 0;
    status = W5500_SOCK_CLOSE_WAIT;
    CHECK_EQ_INT(net_send(5, buf, sizeof buf), -EINTR_TASK);
    CHECK_EQ_INT(waits, 3);
    CHECK(jiffies < 100);
    me.killed = 0; progress = 1;
    CHECK_EQ_INT(net_send(5, buf, sizeof buf), -EINTR_TASK);
    CHECK_EQ_INT(writes, 3);
    me.killed = 0; writes = 0;
    CHECK_EQ_INT(net_send(5, buf, 2), 2);
    CHECK_EQ_INT(writes, 2);
    progress = 0; reboot_on_wait = 1;
    CHECK_EQ_INT(net_send(5, buf, sizeof buf), -EIO);
    CHECK_EQ_INT(writes, 2); /* no writes on the new generation */
    struct listener l = { .sn = 4, .port = 8080 };
    rx = 8;
    CHECK_EQ_INT(listener_poll(&l, 1), 1);   /* pending complete request, even after FIN */
    CHECK_EQ_INT(listen_calls, 0);
    rx = 0;
    CHECK_EQ_INT(listener_poll(&l, 1), 0);   /* empty FIN: restart without a waiting handshake */
    CHECK_EQ_INT(listen_calls, 1);
    return check_summary("test_net");
}
