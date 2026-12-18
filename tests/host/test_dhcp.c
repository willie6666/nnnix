/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Run the DHCP client against W5500 datagrams, including transport failures. */
#include "../../net/net.h"
#include "../../kernel/modules.h"
#include "../../kernel/sync.h"
#include "check.h"
#include <string.h>

volatile uint32_t jiffies;
struct modules_state modules = { .w5500 = 1, .link = 15 };
static struct w5500_netcfg applied;
static uint32_t generation;
static int fail_set, fail_peer, fail_write, fail_push, fail_flush, pushes;
int mutex_trylock(struct mutex *m) { (void)m; return 1; }
int mutex_lock_killable(struct mutex *m) { (void)m; return 0; }
void mutex_unlock(struct mutex *m) { (void)m; }
uint32_t w5500_generation(void) { return generation; }
static uint8_t rx[2048], tx[512], sent[512];
static unsigned rx_at, rx_len, tx_len;
static int opens, binds, fail_open, fail_recv, fail_skip, short_recv;
static const uint8_t server[4] = { 192, 168, 1, 1 };
static const uint8_t address[4] = { 192, 168, 1, 42 };

void kd_notify(void) { }
void kprintf(const char *fmt, ...) { (void)fmt; }
int w5500_open(int sn, uint8_t mode, uint16_t port)
{
    (void)sn; (void)mode; (void)port;
    ++opens; rx_at = rx_len = tx_len = 0;
    return fail_open;
}
void w5500_close(int sn) { (void)sn; rx_at = rx_len = 0; }
int w5500_set_peer(int sn, const uint8_t ip[4], uint16_t port) { (void)sn; (void)ip; (void)port; return fail_peer; }
int w5500_flush(int sn, uint32_t ms) { (void)sn; (void)ms; return fail_flush; }
int w5500_write(int sn, const void *p, uint16_t n)
{
    (void)sn;
    if ((fail_write && --fail_write == 0) || tx_len + n > sizeof tx) return -1;
    memcpy(tx + tx_len, p, n); tx_len += n;
    return 0;
}
int w5500_push(int sn)
{
    (void)sn; if (fail_push) return -1;
    ++pushes; memcpy(sent, tx, tx_len); tx_len = 0;
    return 0;
}
uint16_t w5500_rx_available(int sn) { (void)sn; return (uint16_t)(rx_len - rx_at); }
int w5500_recv(int sn, void *p, uint16_t n)
{
    (void)sn;
    if (fail_recv && --fail_recv == 0) return -1;
    if (short_recv) { n = (uint16_t)short_recv; short_recv = 0; }
    if (n > rx_len - rx_at) n = (uint16_t)(rx_len - rx_at);
    memcpy(p, rx + rx_at, n); rx_at += n;
    return n;
}
int w5500_skip(int sn, uint16_t n)
{
    (void)sn;
    if (fail_skip && --fail_skip == 0) return -1;
    if (n > rx_len - rx_at) return -1;
    rx_at += n;
    return 0;
}
int w5500_set_addr(const struct w5500_netcfg *cfg)
{
    if (fail_set) { memcpy(applied.gateway, cfg->gateway, 4); return -1; }
    applied = *cfg;
    ++binds;
    return 0;
}
int w5500_configure(const struct w5500_netcfg *cfg, const uint8_t buf[8])
{
    (void)buf; return w5500_set_addr(cfg);
}
static int state(void)
{
    struct nn_netcfg c = { 0 };
    dhcp_status(&c);
    return c.dhcp;
}
static void reset(void)
{
    dhcp_stop(); net_poll();
    fail_set = fail_peer = fail_write = fail_push = fail_flush = 0;
    binds = fail_recv = fail_skip = short_recv = 0;
    memset(net_cfg.ip, 0, 4);
    applied = net_cfg;
}
static void start(void)
{
    reset();
    dhcp_start(); net_poll();
}
static unsigned reply(uint8_t *p, int type)
{
    memset(p, 0, 512);
    p[0] = 2; p[1] = 1; p[2] = 6;
    memcpy(p + 4, sent + 4, 4);   /* the last request's transaction ID */
    memcpy(p + 16, address, 4);
    memcpy(p + 28, net_cfg.mac, 6);
    static const uint8_t options[] = {
        99, 130, 83, 99, 53, 1, 0, 54, 4, 192, 168, 1, 1,
        1, 4, 255, 255, 255, 0, 51, 4, 0, 0, 0, 60, 255
    };
    memcpy(p + 236, options, sizeof options);
    p[242] = (uint8_t)type;
    return 236 + sizeof options;
}
static void queue(const uint8_t *p, unsigned n, unsigned port)
{
    memcpy(rx, server, 4);
    rx[4] = (uint8_t)(port >> 8); rx[5] = (uint8_t)port;
    rx[6] = (uint8_t)(n >> 8); rx[7] = (uint8_t)n;
    memcpy(rx + 8, p, n); rx_at = 0; rx_len = n + 8;
}
static void offered(void)
{
    uint8_t p[512];
    start(); queue(p, reply(p, 2), 67); net_poll();
    CHECK_EQ_INT(state(), NN_DHCP_REQUESTING);
}

int main(void)
{
#ifdef NNNIX_COMPACT
    CHECK_EQ_INT(net_services, NN_SVC_TELNETD);
    uint32_t initial = net_http_epoch;
    struct nn_netcfg service = {.services = NN_SVC_HTTPD};
    CHECK_EQ_INT(net_config(&service, NN_NET_SERVICES), 0);
    CHECK_EQ_INT(net_http_epoch, initial + 1);
    service.services |= NN_SVC_TELNETD;
    CHECK_EQ_INT(net_config(&service, NN_NET_SERVICES), 0);
    CHECK_EQ_INT(net_http_epoch, initial + 1);    /* unrelated change */
    service.services &= ~NN_SVC_HTTPD;
    CHECK_EQ_INT(net_config(&service, NN_NET_SERVICES), 0);
    CHECK_EQ_INT(net_http_epoch, initial + 2);
#else
    CHECK_EQ_INT(net_services, NN_SVC_TELNETD | NN_SVC_HTTPD);
#endif
    uint8_t p[512];
    unsigned n;
    jiffies = 100;
    offered(); queue(p, reply(p, 5), 67); net_poll();
    CHECK_EQ_INT(state(), NN_DHCP_BOUND);
    CHECK_EQ_INT(binds, 1);
    CHECK(!memcmp(net_cfg.ip, address, 4));
    jiffies += 30000; net_poll();
    CHECK_EQ_INT(state(), NN_DHCP_RENEWING);
    queue(p, reply(p, 5), 67); net_poll();
    CHECK_EQ_INT(state(), NN_DHCP_BOUND);

    /* A second manual request times out while our lease expires. */
    dhcp_start(); net_poll();
    jiffies += 2000; net_poll();
    jiffies += 4000; net_poll();
    jiffies += 8000; net_poll();
    jiffies += 47000; net_poll();
    CHECK(!memcmp(net_cfg.ip, (uint8_t[4]){0}, 4));

    /* A failed socket open at renewal must not orphan the lease either. */
    offered(); queue(p, reply(p, 5), 67); net_poll();
    fail_open = 1;
    jiffies += 30000; net_poll();
    CHECK_EQ_INT(state(), NN_DHCP_FAILED);
    CHECK(!memcmp(net_cfg.ip, address, 4));
    jiffies += 30000; net_poll();
    CHECK(!memcmp(net_cfg.ip, (uint8_t[4]){0}, 4));
    fail_open = 0;
    jiffies += 30000; net_poll();
    CHECK_EQ_INT(state(), NN_DHCP_SELECTING);

    /* A static fallback is not a lease. */
    dhcp_stop();
    memcpy(net_cfg.ip, address, 4);
    dhcp_start(); net_poll();
    jiffies += 61000; net_poll();
    CHECK(!memcmp(net_cfg.ip, address, 4));

    /* Ignore a packet from a non-server port, even with the right xid. */
    start(); queue(p, reply(p, 2), 68); net_poll();
    CHECK_EQ_INT(state(), NN_DHCP_SELECTING);

    /* Wrong BOOTP identity, cookie, MAC or xid. */
    const unsigned fields[] = { 0, 1, 2, 4, 28, 236 };
    for (unsigned i = 0; i < sizeof fields / sizeof *fields; ++i) {
        start(); n = reply(p, 2); p[fields[i]] ^= 1;
        queue(p, n, 67); net_poll();
        CHECK_EQ_INT(state(), NN_DHCP_SELECTING);
    }

    /* Every possible truncation, including EOF in an option and no END. */
    for (unsigned cut = 0; cut < 262; ++cut) {
        start(); reply(p, 2); queue(p, cut, 67); net_poll();
        CHECK_EQ_INT(state(), NN_DHCP_SELECTING);
    }
    /* A declared datagram longer than what is in the hardware buffer. */
    start(); n = reply(p, 2); queue(p, n, 67); rx[7]++;
    int before = opens;
    net_poll();
    CHECK_EQ_INT(state(), NN_DHCP_SELECTING);
    CHECK_EQ_INT(opens, before + 1);

    for (int bytes = 1; bytes < 8; ++bytes) {
        start(); queue(p, reply(p, 2), 67); short_recv = bytes;
        before = opens; net_poll();
        CHECK_EQ_INT(state(), NN_DHCP_SELECTING);
        CHECK_EQ_INT(opens, before + 1);
    }

    /* Bad lengths for known options, and unknown options extending past EOF. */
    const unsigned lengths[] = { 241, 244, 250, 256 };
    for (unsigned i = 0; i < sizeof lengths / sizeof *lengths; ++i) {
        start(); n = reply(p, 2); p[lengths[i]] = 0;
        queue(p, n, 67); net_poll();
        CHECK_EQ_INT(state(), NN_DHCP_SELECTING);
    }
    start(); n = reply(p, 2); p[n - 1] = 200; p[n++] = 100;
    queue(p, n, 67); net_poll();
    CHECK_EQ_INT(state(), NN_DHCP_SELECTING);

    /* A reply from another server cannot complete the selected request. */
    offered(); n = reply(p, 5); p[248] = 2;
    queue(p, n, 67); net_poll();
    CHECK_EQ_INT(state(), NN_DHCP_REQUESTING);
    CHECK_EQ_INT(binds, 0);

    /* Negative/short reads and failed skips require resynchronisation. */
    for (int step = 1; step <= 7; ++step) {
        start(); n = reply(p, 2); queue(p, n, 67); fail_recv = step;
        before = opens; net_poll();
        CHECK_EQ_INT(state(), NN_DHCP_SELECTING);
        CHECK_EQ_INT(opens, before + 1);
    }
    start(); n = reply(p, 2); queue(p, n, 67); fail_skip = 1;
    before = opens; net_poll();
    CHECK_EQ_INT(state(), NN_DHCP_SELECTING);
    CHECK_EQ_INT(opens, before + 1);

    /* A malformed packet must not consume a following valid datagram. */
    start(); n = reply(p, 2); p[256] = 100; queue(p, n, 67);
    uint8_t first[512]; unsigned first_n = rx_len;
    memcpy(first, rx, first_n);
    queue(p, reply(p, 2), 67);
    memmove(rx + first_n, rx, rx_len); memcpy(rx, first, first_n); rx_len += first_n;
    net_poll();
    CHECK_EQ_INT(state(), NN_DHCP_REQUESTING);

    /* Leave work for the next daemon poll under a continuous packet stream. */
    start(); memset(rx, 0, 40); rx_at = 0; rx_len = 40;
    net_poll(); CHECK_EQ_INT(rx_len - rx_at, 8);
    net_poll(); CHECK_EQ_INT(rx_len - rx_at, 0);
    /* Stream a complete DISCOVER after reopening, not the remainder of a
     * short TX ring. Exercise first/last writes and peer/push/flush faults. */
    for (int fault = 0; fault < 6; ++fault) {
        reset();
        before = pushes;
        int opened = opens;
        if (fault == 0) fail_peer = -1;
        if (fault == 1) fail_write = 1;
        if (fault == 2) fail_write = 9;
        if (fault == 3) fail_write = 17;
        if (fault == 4) fail_push = -1;
        if (fault == 5) fail_flush = -1;
        dhcp_start(); net_poll();
        CHECK_EQ_INT(pushes, before);
        fail_peer = fail_write = fail_push = fail_flush = 0;
        jiffies += 2000; net_poll();
        CHECK_EQ_INT(opens, opened + 2);
        CHECK_EQ_INT(pushes, before + 1);
        CHECK_EQ_INT(sent[242], 1);
        queue(p, reply(p, 2), 67); net_poll();
        queue(p, reply(p, 5), 67); net_poll();
        CHECK_EQ_INT(state(), NN_DHCP_BOUND);
        CHECK(!memcmp(applied.ip, address, 4));
    }

    offered(); n = reply(p, 5); ++p[19];     /* not the offered address */
    queue(p, n, 67); net_poll();
    CHECK_EQ_INT(state(), NN_DHCP_REQUESTING);
    n = reply(p, 5); p[252] = 0x55;          /* mask must be contiguous */
    queue(p, n, 67); net_poll();
    CHECK_EQ_INT(state(), NN_DHCP_REQUESTING);
    n = reply(p, 5); p[260] = 0;             /* a present zero lease is not a default */
    queue(p, n, 67); net_poll();
    CHECK_EQ_INT(state(), NN_DHCP_REQUESTING);
    for (int opt = 0; opt < 4; ++opt) {
        static const uint8_t codes[] = { 1, 3, 6, 51 };
        n = reply(p, 5); --n;
        for (int i = 0; i < 2; ++i) {
            p[n++] = codes[opt]; p[n++] = 4;
            memset(p + n, 0xff, 4);
            if (opt == 1 || opt == 2) p[n] = 10;
            n += 4;
        }
        p[n++] = 255;
        queue(p, n, 67); net_poll();
        CHECK_EQ_INT(state(), NN_DHCP_REQUESTING);
    }

    struct nn_netcfg c = { .ip = {10,20,30,40}, .mask = {255,255,255,0}, .gw = {10,20,30,1} };
    fail_set = -1;                           /* ACK arrived, SPI wrote only part */
    queue(p, reply(p, 5), 67); net_poll();
    CHECK_EQ_INT(state(), NN_DHCP_REQUESTING);
    CHECK_EQ_INT(binds, 0);
    CHECK_EQ_INT(net_config(&c, NN_NET_SET), SYS_EIO);
    CHECK_EQ_INT(state(), NN_DHCP_REQUESTING);
    net_config(&c, NN_NET_GET);
    CHECK_EQ_INT(c.link, 0);
    CHECK_EQ_INT(c.ip[0], 0);
    CHECK_EQ_INT(applied.gateway[0], 10);
    fail_set = 0; jiffies += 1000; net_poll();       /* restore the last accepted config */
    net_config(&c, NN_NET_GET);
    CHECK_EQ_INT(c.link, 15);
    CHECK_EQ_INT(applied.gateway[0], c.gw[0]);
    queue(p, reply(p, 5), 67); net_poll();
    CHECK_EQ_INT(state(), NN_DHCP_BOUND);
    CHECK(!memcmp(applied.ip, address, 4));

    ++generation; net_poll();
    CHECK_EQ_INT(state(), NN_DHCP_SELECTING);
    CHECK(!memcmp(net_cfg.ip, address, 4));          /* prior lease still valid */

    offered(); n = reply(p, 5); p[260] = 1;
    queue(p, n, 67); net_poll();
    CHECK_EQ_INT(state(), NN_DHCP_BOUND);
    jiffies += 499; net_poll();
    CHECK_EQ_INT(state(), NN_DHCP_BOUND);
    jiffies += 1; net_poll();
    CHECK_EQ_INT(state(), NN_DHCP_RENEWING);
    fail_set = -1;                           /* the expired address could not be removed yet */
    jiffies += 500; net_poll();
    net_config(&c, NN_NET_GET);
    CHECK_EQ_INT(c.lease, 0);
    CHECK_EQ_INT(c.link, 0);
    before = pushes;
    jiffies += 999; net_poll();
    CHECK_EQ_INT(pushes, before);             /* do not request again with a revoked address */
    fail_set = 0; jiffies += 1; net_poll();
    CHECK_EQ_INT(state(), NN_DHCP_SELECTING);
    CHECK(!memcmp(applied.ip, (uint8_t[4]){0}, 4));
    CHECK_EQ_INT(pushes, before + 1);

    offered(); n = reply(p, 5);
    memset(p + 251, 0, 4);                    /* /0 is distinct from a missing mask */
    queue(p, n, 67); net_poll();
    CHECK_EQ_INT(state(), NN_DHCP_BOUND);
    CHECK_EQ_INT(net_prefix(applied.mask), 0);

#ifdef NNNIX_COMPACT
    return check_summary("test_dhcp_standard");
#else
    return check_summary("test_dhcp");
#endif
}
