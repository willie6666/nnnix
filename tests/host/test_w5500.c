/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Register pairs may change between reads, but must not stall the daemon. */
#include "../../drivers/w5500.c"
#include "../../drivers/spi.h"
#include "check.h"

static uint16_t address;
static unsigned byte, reads, unstable;
static int fail_command_read, command_read, irq_write, fail_irq_write, write, fail_config, power_loss;
static uint8_t irq_bits, status = W5500_SOCK_ESTABLISHED;
static int fail_status;
static uint16_t value;
static struct task me;
static unsigned waits, transactions;
static int rotate_on_lock;
volatile uint32_t jiffies;
struct task *task_self(void) { return &me; }
int sched_running(void) { return 1; }
void mutex_lock(struct mutex *m)
{
    CHECK(m->owner == 0);
    if (rotate_on_lock) { rotate_on_lock = 0; generation += 2; }
    m->owner = &me;
}
void mutex_unlock(struct mutex *m) { CHECK(m->owner == &me); m->owner = 0; }
void sem_give(struct sem *s) { ++s->count; }
int sem_take(struct sem *s, uint32_t ms)
{
    (void)s; jiffies += ms;
    if (power_loss) {
        power_loss = 0;
        w5500_offline();                            /* preempt at the wait boundary */
        generation |= 1;                                 /* simulated reprobe before task resumed */
        send_pending[5] = 1;                       /* new SEND belongs to the new generation */
        return 0;
    }
    if (++waits == 3) me.killed = 1;
    return -ETIMEDOUT;
}
void spi_write(const void *p, size_t n)
{
    write = 1;
    if (address == Sn_IR && n == 1) {
        CHECK(event_lock.owner == &me);
        irq_write = 1;
        if (!fail_irq_write) irq_bits &= (uint8_t)~*(const uint8_t *)p;
    }
}
void spi_select(int device) { (void)device; ++transactions; byte = 0; address = 0; command_read = irq_write = write = 0; }
uint8_t spi_xfer8(uint8_t v)
{
    if (byte < 2) address = (uint16_t)((address << 8) | v);
    ++byte;
    return 0;
}
void spi_read(void *buf, size_t n)
{
    if (n == 1) {
        command_read = address == Sn_CR;
        if (address == Sn_IR) CHECK(event_lock.owner == &me);
        *(uint8_t *)buf = address == Sn_IR ? irq_bits :
                          address == Sn_SR ? status : address == SIR ? !!irq_bits : 0;
        return;
    }
    CHECK_EQ_INT(n, 2);
    CHECK(address == 0x20 || address == 0x26);
    ++reads;
    uint16_t v = reads <= unstable ? (uint16_t)reads : value;
    ((uint8_t *)buf)[0] = (uint8_t)(v >> 8);
    ((uint8_t *)buf)[1] = (uint8_t)v;
}
int spi_end(void)
{
    return (address == Sn_SR && !write && fail_status) || (command_read && fail_command_read) || (irq_write && fail_irq_write) ||
           (write && address == 1 && fail_config) ? -1 : 0;
}

int main(void)
{
    CHECK_EQ_INT(command(0, CR_CLOSE), 0);
    fail_command_read = 1;
    CHECK_EQ_INT(command(0, CR_CLOSE), -1);       /* zero from a failed read is not success */
    fail_command_read = 0;
    for (int tx = 0; tx < 2; ++tx) {
        reads = unstable = 0; value = 1234;
        CHECK_EQ_INT(tx ? w5500_tx_free(5) : w5500_rx_available(5), value);
        CHECK_EQ_INT(reads, 2);
        reads = 0; unstable = 2;
        CHECK_EQ_INT(tx ? w5500_tx_free(5) : w5500_rx_available(5), value);
        CHECK_EQ_INT(reads, 4);
        reads = 0; unstable = 256;
        CHECK_EQ_INT(tx ? w5500_tx_free(5) : w5500_rx_available(5), 0);
        CHECK(reads <= 17);
    }
    /* Datagram callers require either a complete discard or an error.
     * The header and length were checked, then the count becomes unstable. */
    reads = unstable = 0; value = 8;
    CHECK_EQ_INT(w5500_rx_available(5), 8);
    reads = 0; unstable = 256;
    CHECK(w5500_skip(5, 8) < 0);
    /* Configuration failure is never published as a usable controller. */
    struct w5500_netcfg cfg = {0};
    uint8_t buffers[8] = {1};
    fail_config = 1;
    CHECK_EQ_INT(w5500_configure(&cfg, buffers), -1);
    CHECK_EQ_INT(w5500_status(0), W5500_SOCK_CLOSED);
    fail_config = 0;
    CHECK_EQ_INT(w5500_configure(&cfg, buffers), 0);

    /* STOP requires positive evidence: a nonclosed status or failed read of
     * zero is not confirmation; the retry must check the physical chip. */
    CHECK_EQ_INT(w5500_close_checked(4), -1);
    status = W5500_SOCK_CLOSED;
    fail_status = 1;
    CHECK_EQ_INT(w5500_close_checked(4), -1);
    fail_status = 0;
    CHECK_EQ_INT(w5500_close_checked(4), 0);
    status = W5500_SOCK_ESTABLISHED;

    /* Both collectors share the read/clear/publish lock. A failed W1C
     * must not be consumed then erroneously reappear on another SEND. */
    send_pending[0] = 1;
    irq_bits = IR_SEND_OK;
    fail_irq_write = 1;
    w5500_collect();
    CHECK_EQ_INT(events[0], 0);
    CHECK_EQ_INT(wait_send_ok(0, 10), -1);
    CHECK_EQ_INT(send_pending[0], 1);
    fail_irq_write = 0;
    w5500_collect();
    CHECK_EQ_INT(irq_bits, 0);
    CHECK_EQ_INT(wait_send_ok(0, 10), 0);
    CHECK_EQ_INT(events[0], 0);
    irq_bits = IR_SEND_OK;
    w5500_collect();
    CHECK_EQ_INT(events[0], IR_SEND_OK);
    w5500_close(0);
    CHECK_EQ_INT(events[0], 0);

    /* A waiter that slept through a controller generation change cannot
     * use or consume a SEND belonging to the replacement device. */
    uint32_t before_gen = w5500_generation();
    power_loss = send_pending[5] = 1;
    CHECK_EQ_INT(wait_send_ok(5, 10), -1);
    CHECK_EQ_INT(w5500_generation(), before_gen + 2u);
    CHECK_EQ_INT(send_pending[5], 1);

    const unsigned ntransactions = transactions;
    const uint8_t ip[4] = {192, 0, 2, 1};
    uint8_t data[8] = {0};
    rotate_on_lock = 1;
    CHECK_EQ_INT(w5500_tcp_connect(5, ip, 5000, 10000), -1);
    rotate_on_lock = 1;
    CHECK_EQ_INT(w5500_write(5, data, sizeof data), -1);
    rotate_on_lock = 1;
    CHECK_EQ_INT(w5500_recv(5, data, sizeof data), 0);
    CHECK_EQ_INT(transactions, ntransactions); /* no stale work touched SPI */

    /* Killing a sender must interrupt SEND_OK waits, not just TX-room waits. */
    reads = unstable = 0; value = 1;
    send_pending[5] = 1;
    CHECK_EQ_INT(wait_send_ok(5, 5000), -1);
    CHECK_EQ_INT(waits, 3); CHECK(jiffies < 100);
    CHECK_EQ_INT(send_pending[5], 1); /* retain until close; do not issue another SEND */
    return check_summary("test_w5500");
}
