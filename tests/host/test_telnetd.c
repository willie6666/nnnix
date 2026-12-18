/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "check.h"
#include <string.h>
#include "../../net/telnet_io.c"

volatile uint32_t jiffies;
static uint8_t wire[96], sent[32];
static unsigned pos, len, elapsed_per_recv, receives, sent_n;
static uint32_t waits[8];

int net_recv(int sn, void *buf, uint16_t n, uint32_t wait)
{
    (void)sn;
    CHECK(receives < sizeof waits / sizeof waits[0]);
    if (receives < sizeof waits / sizeof waits[0]) waits[receives] = wait;
    ++receives;
    if (wait && elapsed_per_recv >= wait) { jiffies += wait; return SYS_ETIMEDOUT; }
    jiffies += elapsed_per_recv;
    unsigned take = len - pos < n ? len - pos : n;
    memcpy(buf, wire + pos, take);
    pos += take;
    return (int)take;
}

int net_send(int sn, const void *buf, uint32_t n)
{
    (void)sn;
    CHECK(n <= sizeof sent - sent_n);
    if (n > sizeof sent - sent_n) return -1;
    memcpy(sent + sent_n, buf, n);
    sent_n += n;
    return (int)n;
}

uint16_t w5500_rx_available(int sn) { (void)sn; return (uint16_t)(len - pos); }

static const struct telnet_io_api api = { &jiffies, net_recv, net_send, w5500_rx_available };
static volatile uint8_t interrupted;

static void setup(struct telnet_io *s)
{
    memset(s, 0, sizeof *s);
    s->api = &api;
    s->interrupt_pending = &interrupted;
    interrupted = 0;
    pos = len = elapsed_per_recv = receives = sent_n = 0;
    /* These are ordinary Telnet WILL/option sequences, followed by input. */
    for (unsigned i = 0; i < 22; ++i) {
        wire[len++] = TELNET_IAC;
        wire[len++] = TELNET_WILL;
        wire[len++] = TELNET_OPT_SGA;
    }
    wire[len++] = 'a';
    wire[len++] = 'b';
}

int main(void)
{
    struct telnet_io s;
    setup(&s);
    jiffies = UINT32_MAX - 3u;
    elapsed_per_recv = 4;
    CHECK_EQ_INT(session_getc(&s, 10), TTY_TIMEOUT);
    CHECK_EQ_INT(receives, 3);
    CHECK_EQ_INT(waits[0], 10);
    CHECK_EQ_INT(waits[1], 6);
    CHECK_EQ_INT(waits[2], 2);
    CHECK_EQ_INT(session_getc(&s, 10), 'a');
    CHECK_EQ_INT(session_getc(&s, 10), 'b');
    CHECK_EQ_INT(receives, 4);

    setup(&s);
    CHECK_EQ_INT(session_poll(&s), -1);
    CHECK_EQ_INT(receives, 1);
    CHECK_EQ_INT(session_poll(&s), -1);
    CHECK_EQ_INT(receives, 2);
    s.hangup = 1;
    CHECK_EQ_INT(session_poll(&s), 'a');
    CHECK_EQ_INT(session_poll(&s), 'b');
    CHECK_EQ_INT(session_poll(&s), TTY_HANGUP);

    setup(&s);
    interrupted = 1;
    CHECK_EQ_INT(session_getc(&s, 0), TTY_TIMEOUT);
    CHECK_EQ_INT(receives, 0);
    interrupted = 0;
    CHECK_EQ_INT(session_getc(&s, 0), 'a');
    CHECK_EQ_INT(waits[0], 0);

    static const uint8_t data[] = { 'x', 255, 255, 0, 255 };
    static const uint8_t expect[] = { 'x', 255, 255, 255, 255, 0, 255, 255 };
    session_write(&s, (const char *)data, sizeof data);
    CHECK_EQ_INT(sent_n, sizeof expect);
    CHECK(!memcmp(sent, expect, sizeof expect));
    s.closing = 1;
    session_write(&s, "ignored", 7);
    CHECK_EQ_INT(sent_n, sizeof expect);
    return check_summary("test_telnetd");
}
