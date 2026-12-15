/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Register pairs may change between reads, but must not stall the daemon. */
#include "../../drivers/w5500.c"
#include "../../drivers/spi.h"
#include "check.h"

static uint16_t address;
static unsigned byte, reads, unstable;
static int fail_command_read, command_read;
static uint16_t value;
static struct task me;
static unsigned waits;
volatile uint32_t jiffies;
struct task *task_self(void) { return &me; }
int sched_running(void) { return 1; }
int sem_take(struct sem *s, uint32_t ms)
{
    (void)s; jiffies += ms;
    if (++waits == 3) me.killed = 1;
    return -ETIMEDOUT;
}
void spi_write(const void *p, size_t n) { (void)p; (void)n; }
void spi_select(int device) { (void)device; byte = 0; address = 0; command_read = 0; }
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
        *(uint8_t *)buf = address == Sn_SR ? W5500_SOCK_ESTABLISHED : 0;
        return;
    }
    CHECK_EQ_INT(n, 2);
    CHECK(address == 0x20 || address == 0x26);
    ++reads;
    uint16_t v = reads <= unstable ? (uint16_t)reads : value;
    ((uint8_t *)buf)[0] = (uint8_t)(v >> 8);
    ((uint8_t *)buf)[1] = (uint8_t)v;
}
int spi_end(void) { return command_read && fail_command_read ? -1 : 0; }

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
    /* Killing a sender must interrupt SEND_OK waits, not just TX-room waits. */
    reads = unstable = 0; value = 1;
    send_pending[5] = 1;
    CHECK_EQ_INT(wait_send_ok(5, 5000), -1);
    CHECK_EQ_INT(waits, 3); CHECK(jiffies < 100);
    CHECK_EQ_INT(send_pending[5], 1); /* retain until close; do not issue another SEND */
    return check_summary("test_w5500");
}
