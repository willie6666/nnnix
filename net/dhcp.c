/* SPDX-License-Identifier: GPL-3.0-or-later */
/* DHCP client (RFC 2131) on W5500 socket 7, run by the kernel daemon.
 *
 * DISCOVER -> OFFER -> REQUEST -> ACK, sent 3 times (2, 4, 8 s apart); renewal at half
 * the lease (at most daily), retried every minute until the lease ends, then a
 * new DISCOVER. Packets are written to and parsed from the chip buffers in small
 * pieces, so the client needs no packet buffer. Requests ask for broadcast
 * replies: the chip only accepts unicast frames for its current address.
 * While a request runs and while renewals fail, the leased address stays until
 * the lease ends. When it ends, or a renewal is refused, the address is
 * removed (RFC 2131 4.4.5) and the client keeps asking for a new lease every
 * 30 s. An address that did not come from a lease (static) is never removed. */
#include "net.h"
#include "../arch/nuc140/arch.h"
#include "../kernel/kd.h"
#include "../kernel/klog.h"
#include "../kernel/modules.h"
#include "../lib/string.h"

#define SN NET_SOCK_DHCP
#define TRIES 3
#define MAX_LEASE (20u * 86400u)             /* jiffies comparisons stay within 2^31 ms */

enum { DISCOVER = 1, OFFER = 2, REQUEST = 3, ACK = 5, NAK = 6 };

static struct {
    volatile uint8_t state, start;
    uint8_t tries, open;
    uint8_t revoked;                 /* NAK or expiry: remove address before more requests */
    uint8_t lost;                    /* the leased address was removed: keep trying */
    uint32_t xid, next, bound_at, lease, generation;
    uint8_t server[4], offered[4];
} d;

enum { HAS_MASK = 1, HAS_ROUTER = 2, HAS_DNS = 4, HAS_LEASE = 8, HAS_SERVER = 16 };
struct reply { uint8_t type, seen, yiaddr[4], server[4], mask[4], router[4], dns[4]; uint32_t lease; };

__attribute__((noinline)) static int due(uint32_t at) { return (int32_t)(jiffies - at) >= 0; }
static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

static void close_socket(void);

static int put_zero(uint16_t n)
{
    static const uint8_t zero[16];
    while (n) {
        uint16_t k = n < sizeof zero ? n : (uint16_t)sizeof zero;
        if (w5500_write(SN, zero, k)) return -1;
        n = (uint16_t)(n - k);
    }
    return 0;
}

static int send_request(void)
{
    static const uint8_t bcast[4] = { 255, 255, 255, 255 };
    uint8_t type = d.state == NN_DHCP_SELECTING ? DISCOVER : REQUEST;
    uint8_t b[48];
    memset(b, 0, 28);
    b[0] = 1; b[1] = 1; b[2] = 6;                      /* BOOTREQUEST, Ethernet, 6-byte address */
    for (int i = 0; i < 4; ++i) b[4 + i] = (uint8_t)(d.xid >> (24 - 8 * i));
    b[10] = 0x80;                                      /* broadcast replies */
    if (d.state == NN_DHCP_RENEWING) memcpy(b + 12, net_cfg.ip, 4);    /* ciaddr */
    if (w5500_flush(SN, 500) || w5500_set_peer(SN, bcast, 67) ||
        w5500_write(SN, b, 28) || w5500_write(SN, net_cfg.mac, 6) ||
        put_zero(10 + 64 + 128)) return -1;            /* chaddr padding, sname, file */
    uint16_t n = 0;
    static const uint8_t head[] = { 99, 130, 83, 99, 53, 1 };
    memcpy(b, head, sizeof head);
    n = sizeof head;
    b[n++] = type;
    b[n++] = 61; b[n++] = 7; b[n++] = 1;               /* client id: hardware address */
    memcpy(b + n, net_cfg.mac, 6); n += 6;
    if (d.state == NN_DHCP_REQUESTING) {
        b[n++] = 50; b[n++] = 4; memcpy(b + n, d.offered, 4); n += 4;
        b[n++] = 54; b[n++] = 4; memcpy(b + n, d.server, 4); n += 4;
    }
    static const uint8_t tail[] = { 55, 4, 1, 3, 6, 51, 12, 5, 'n', 'n', 'n', 'i', 'x', 255 };
    memcpy(b + n, tail, sizeof tail);
    n += sizeof tail;
    if (w5500_write(SN, b, n) || put_zero((uint16_t)(300u - 236u - n))) return -1;  /* BOOTP minimum */
    return w5500_push(SN);
}

static void transmit(void)
{
    if (!d.open) d.open = !w5500_open(SN, W5500_MODE_UDP, 68);
    if (d.open && send_request()) close_socket();    /* discard any incomplete TX ring */

    d.next = jiffies + (2000u << (d.tries < 2 ? d.tries : 2));
    d.tries++;
}

/* ---- replies, read from the chip in pieces ---- */
static uint16_t left;                /* bytes of the current datagram not read yet */
static uint8_t rx_failed;            /* an SPI failure leaves the read pointer unknown */

static int get(void *p, uint16_t n)
{
    if (n > left) return -1;
    if (w5500_recv(SN, p, n) != n) { rx_failed = 1; return -1; }
    left = (uint16_t)(left - n);
    return 0;
}
static int skip(uint16_t n)
{
    if (n > left) return -1;
    if (w5500_skip(SN, n)) { rx_failed = 1; return -1; }
    left = (uint16_t)(left - n);
    return 0;
}

static int unicast(const uint8_t ip[4])
{
    return ip[0] && ip[0] != 127 && ip[0] < 224;
}

__attribute__((noinline)) static int parse(struct reply *r)
{
    uint8_t b[8];
    if (get(b, 8) || b[0] != 2 || b[1] != 1 || b[2] != 6 || be32(b + 4) != d.xid) return -1;
    if (skip(8)) return -1;                              /* secs flags ciaddr */
    if (get(r->yiaddr, 4)) return -1;
    if (skip(8)) return -1;                              /* siaddr giaddr */
    if (get(b, 6) || memcmp(b, net_cfg.mac, 6)) return -1;
    if (skip(10 + 192)) return -1;                       /* chaddr padding, sname, file */
    if (get(b, 4) || be32(b) != 0x63825363u) return -1;
    for (;;) {
        uint8_t code, len, v[4] = { 0 };
        if (get(&code, 1)) return -1;
        if (code == 255) return r->type && (r->seen & HAS_SERVER) ? 0 : -1;
        if (!code) continue;
        if (get(&len, 1) || len > left) return -1;
        if ((code == 53 && (len != 1 || r->type)) ||
            (code == 54 && len != 4) ||
            ((code == 1 || code == 51) && len != 4) ||
            ((code == 3 || code == 6) && (!len || len % 4))) return -1;
        uint8_t k = len < 4 ? len : 4;
        if (get(v, k) || skip((uint16_t)(len - k))) return -1;
        uint8_t flag = 0;
        switch (code) {
        case 53: r->type = v[0]; break;
        case 54:
            if (!unicast(v)) return -1;
            memcpy(r->server, v, 4); flag = HAS_SERVER; break;
        case 1:
            if (net_prefix(v) > 32) return -1;
            memcpy(r->mask, v, 4); flag = HAS_MASK; break;
        case 3:
            if (!unicast(v)) return -1;
            memcpy(r->router, v, 4); flag = HAS_ROUTER; break;
        case 6:
            if (!unicast(v)) return -1;
            memcpy(r->dns, v, 4); flag = HAS_DNS; break;
        case 51:
            r->lease = be32(v);
            if (!r->lease) return -1;
            flag = HAS_LEASE; break;
        }
        if (flag & r->seen) return -1; /* only one value/list for each option we use */
        r->seen |= flag;
    }
}

static void close_socket(void)
{
    if (d.open) w5500_close(SN);
    d.open = 0;
}

static void bind_lease(const struct reply *r)
{
    static const uint8_t class_c[4] = { 255, 255, 255, 0 };
    int renewing = d.state == NN_DHCP_RENEWING;
    const uint8_t *mask = r->seen & HAS_MASK ? r->mask : renewing ? net_cfg.mask : class_c;
    uint32_t host = be32(r->yiaddr) & ~be32(mask), hostmask = ~be32(mask);
    if (!unicast(r->yiaddr) || (hostmask > 1 && (!host || host == hostmask))) return;
    const uint8_t *gw = renewing && !(r->seen & HAS_ROUTER) ? net_cfg.gateway : r->router;
    const uint8_t *dns = renewing && !(r->seen & HAS_DNS) ? net_dns : r->dns;
    if (net_set_lease(r->yiaddr, mask, gw, dns)) return;    /* retry without declaring the lease bound */

    d.lease = r->lease ? (r->lease < MAX_LEASE ? r->lease : MAX_LEASE) : 3600u;
    d.bound_at = jiffies;
    uint32_t renew = d.lease < 2u * 86400u ? d.lease * 500u : 86400000u;
    d.next = jiffies + renew;
    d.lost = 0;
    close_socket();
    memcpy(d.server, r->server, 4);
    d.state = NN_DHCP_BOUND;
    kprintf("dhcp: lease %u s from %u.%u.%u.%u\n", d.lease, d.server[0], d.server[1], d.server[2], d.server[3]);
}

static void handle(const struct reply *r)
{
    if (d.state == NN_DHCP_SELECTING && r->type == OFFER && unicast(r->yiaddr)) {
        memcpy(d.offered, r->yiaddr, 4);
        memcpy(d.server, r->server, 4);
        d.state = NN_DHCP_REQUESTING;
        d.tries = 0;
        transmit();
    } else if (d.state == NN_DHCP_REQUESTING || d.state == NN_DHCP_RENEWING) {
        if (d.state == NN_DHCP_REQUESTING && memcmp(r->server, d.server, 4)) return;
        if (r->type == ACK) {
            if (!memcmp(r->yiaddr, d.state == NN_DHCP_REQUESTING ? d.offered : net_cfg.ip, 4))
                bind_lease(r);
        } else if (r->type == NAK) {
            if (d.state == NN_DHCP_RENEWING) { d.revoked = 1; d.next = jiffies; return; }
            kprintf("dhcp: refused, starting over\n");
            d.state = NN_DHCP_SELECTING;
            d.tries = 0;
            transmit();
        }
    }
}

static void receive(void)
{
    for (int budget = 4; budget && d.open && w5500_rx_available(SN) >= 8; --budget) {
        uint8_t h[8];
        int got = w5500_recv(SN, h, 8);                /* sender address, port, length */
        left = got == 8 ? (uint16_t)(h[6] << 8 | h[7]) : 0;
        rx_failed = got != 8 || left > w5500_rx_available(SN);
        static struct reply r;                         /* kd's stack is small */
        memset(&r, 0, sizeof r);
        int ok = !rx_failed && h[4] == 0 && h[5] == 67 && !parse(&r);
        if (rx_failed || skip(left)) {                /* the read pointer is unknown: start the socket again */
            left = 0;
            d.open = !w5500_open(SN, W5500_MODE_UDP, 68);
            return;
        }
        if (ok) handle(&r);
        if (d.revoked) return;
    }
}

static void begin(uint8_t state)
{
    if (w5500_open(SN, W5500_MODE_UDP, 68)) {
        kprintf("dhcp: cannot open socket\n");
        d.next = jiffies + 30000u;
        d.state = NN_DHCP_FAILED;
        return;
    }
    d.open = 1;
    d.xid = d.xid * 1103515245u + 12345u + jiffies + net_cfg.mac[5];
    d.state = state;
    d.tries = 0;
    transmit();
}

void dhcp_start(void)
{
    d.state = NN_DHCP_SELECTING;                       /* shown at once; kd sends */
    d.start = 1;
    kd_notify();
}

void dhcp_stop(void) { d.lease = 0; d.start = d.lost = d.revoked = 0; d.state = NN_DHCP_OFF; }

void dhcp_status(struct nn_netcfg *c)
{
    c->dhcp = d.state;
    memcpy(c->server, d.server, 4);
    if (d.lease && !d.revoked) {
        uint32_t used = (jiffies - d.bound_at) / 1000u;
        c->lease = used < d.lease ? d.lease - used : 0;
    }
}

static int lease_over(void) { return due(d.bound_at + d.lease * 1000u); }

void dhcp_poll(void)
{
    uint32_t generation = w5500_generation();
    if (d.generation != generation) {       /* rings from before a power loss are gone */
        d.generation = generation;
        d.open = 0;
        if (d.state != NN_DHCP_OFF) d.start = 1;
    }
    /* Lease ownership survives a failed hardware clear; don't turn that
     * failure into a reported valid lease or issue requests with it. */
    if (!d.revoked && d.lease && lease_over()) { d.revoked = 1; d.next = jiffies; }
    if (d.revoked) {
        static const uint8_t none[4];
        if (!due(d.next)) return;
        if (net_set_lease(none, none, none, none)) { d.next = jiffies + 1000u; return; }
        kprintf("dhcp: address removed\n");
        d.lease = 0;
        d.revoked = 0;
        d.lost = d.start = 1;
    }
    if (d.start) {
        d.start = 0;
        begin(NN_DHCP_SELECTING);
        return;
    }
    switch (d.state) {
    case NN_DHCP_SELECTING:
    case NN_DHCP_REQUESTING:
    case NN_DHCP_RENEWING:
        receive();
        if (d.revoked || d.state == NN_DHCP_BOUND || !due(d.next)) break;
        if (d.tries < TRIES) { transmit(); break; }
        close_socket();
        if (d.state == NN_DHCP_RENEWING) {             /* keep the address, try again later */
            d.state = NN_DHCP_BOUND;
            d.next = jiffies + 60000u;
            break;
        }
        if (!d.lost) kprintf("dhcp: no answer\n");
        d.state = NN_DHCP_FAILED;
        d.next = jiffies + 30000u;
        break;
    case NN_DHCP_BOUND:
        if (due(d.next)) begin(NN_DHCP_RENEWING);
        break;
    case NN_DHCP_FAILED:
        close_socket();
        if ((d.lost || d.lease) && due(d.next)) begin(d.lease ? NN_DHCP_RENEWING : NN_DHCP_SELECTING);
        break;
    default:                                           /* stopped: drop a half-done exchange */
        close_socket();
        break;
    }
}
