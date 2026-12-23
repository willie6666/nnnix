/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Interface addresses and network services. The board boots with a static
 * address so that it is reachable before /etc/rc runs; rc (or a user) may then
 * set another one, ask DHCP for one, or stop services. */
#include "net.h"
#include "../arch/nuc140/arch.h"
#include "../kernel/klog.h"
#include "../kernel/modules.h"
#include "../kernel/sync.h"
#include "../lib/string.h"

/* The NanoPi test peer is 198.18.0.1/30. */
struct w5500_netcfg net_cfg = {
    .mac = { 0x02, 0x37, 0x65, 0x55, 0x00, 0x01 },     /* locally administered */
    .ip = { 198, 18, 0, 2 }, .mask = { 255, 255, 255, 252 }, .gateway = { 0, 0, 0, 0 },
};
uint8_t net_dns[4];
#if defined(NNNIX_COMPACT) && !defined(NNNIX_COMPACT_DIAG)
volatile uint32_t net_http_epoch;
volatile uint8_t net_services = NN_SVC_TELNETD;
#else
volatile uint8_t net_services = NN_SVC_TELNETD | NN_SVC_HTTPD;
#endif
/* 16 KiB per direction in total. */
const uint8_t net_buffers_kib[8] = { 4, 2, 2, 2, 2, 2, 1, 1 };

unsigned net_prefix(const uint8_t mask[4])
{
    uint32_t m = (uint32_t)mask[0] << 24 | (uint32_t)mask[1] << 16 | (uint32_t)mask[2] << 8 | mask[3];
    unsigned n = 0;
    while (m & 0x80000000u) { ++n; m <<= 1; }
    return m ? 33u : n;
}

int net_unicast(const uint8_t ip[4])
{
    return ip[0] && ip[0] != 127 && ip[0] < 224;
}

int net_valid_host(const uint8_t ip[4], const uint8_t mask[4])
{
    unsigned prefix = net_prefix(mask);
    if (prefix > 32 || !net_unicast(ip)) return 0;
    if (prefix >= 31) return 1;
    unsigned host = 0, inv = 0;
    for (int i = 0; i < 4; ++i) {
        host |= ip[i] & ~mask[i];
        inv |= (uint8_t)~(ip[i] | mask[i]);
    }
    return host && inv;
}

/* Successful configuration is published as a unit. If SPI failed part
 * way through a write, reinstall the last committed configuration before
 * treating the interface as configured again. */
static struct mutex config;
static uint8_t dirty;
static uint32_t retry_at;

int net_hw_configure(void)
{
    if (!mutex_trylock(&config)) return -1;
    int e = w5500_configure(&net_cfg, net_buffers_kib);
    if (!e) {
        dirty = 0;
        modules.w5500 = 1;
    }
    mutex_unlock(&config);
    return e;
}

void net_poll(void)
{
    if (!mutex_trylock(&config)) return;
    if (dirty && (int32_t)(jiffies - retry_at) >= 0) {
        dirty = w5500_set_addr(&net_cfg) != 0;
        retry_at = jiffies + 1000u;
    }
    if (!dirty) dhcp_poll();
    mutex_unlock(&config);
}

static int set_addr(const uint8_t ip[4], const uint8_t mask[4], const uint8_t gw[4], const uint8_t dns[4])
{
    struct w5500_netcfg cfg = net_cfg;
    memcpy(cfg.ip, ip, 4);
    memcpy(cfg.mask, mask, 4);
    memcpy(cfg.gateway, gw, 4);
    uint32_t generation = w5500_generation();
    if (modules.w5500 && (w5500_set_addr(&cfg) || generation != w5500_generation())) {
        retry_at = jiffies + 1000u;
        dirty = 1;
        return SYS_EIO;
    }
    uint32_t irq = irq_save();
    net_cfg = cfg;
    if (dns != net_dns) memcpy(net_dns, dns, 4);
    dirty = 0;
    irq_restore(irq);
    return 0;
}

int net_config(struct nn_netcfg *c, int op)
{
    switch (op) {
    case NN_NET_GET: {
        uint32_t irq = irq_save();
        memset(c, 0, sizeof *c);
        memcpy(c->mac, net_cfg.mac, 6);
        memcpy(c->ip, net_cfg.ip, 4);
        memcpy(c->mask, net_cfg.mask, 4);
        memcpy(c->gw, net_cfg.gateway, 4);
        memcpy(c->dns, net_dns, 4);
        c->services = net_services;
        c->link = dirty ? 0 : modules.link;
        dhcp_status(c);
        if (dirty && c->dhcp == NN_DHCP_BOUND) c->dhcp = NN_DHCP_FAILED;
        irq_restore(irq);
        return 0;
    }
    case NN_NET_SET:
    case NN_NET_DHCP: {
        int e = mutex_lock_killable(&config);
        if (e) return e;
        if (op == NN_NET_SET) {
            e = net_prefix(c->mask) > 32 ? SYS_EINVAL : set_addr(c->ip, c->mask, c->gw, c->dns);
            if (!e) {
                dhcp_stop();
                kprintf("net: static address set\n");
            }
        } else if (!modules.w5500) e = SYS_ENODEV;
        else dhcp_start();
        mutex_unlock(&config);
        return e;
    }
    case NN_NET_SERVICES: {
        uint8_t services = c->services;
        if (services & ~(NN_SVC_TELNETD | NN_SVC_HTTPD)) return SYS_EINVAL;
        uint32_t irq = irq_save();
        uint8_t changed = services ^ net_services;
#if defined(NNNIX_COMPACT) && !defined(NNNIX_COMPACT_DIAG)
        if (changed & NN_SVC_HTTPD) ++net_http_epoch;
#endif
        net_services = services;
        irq_restore(irq);
        if (changed)
            kprintf("net: telnetd %s, httpd %s\n", (services & NN_SVC_TELNETD) ? "on" : "off",
                    (services & NN_SVC_HTTPD) ? "on" : "off");
        return 0;
    }
    default:
        return SYS_EINVAL;
    }
}

/* The DHCP client runs under config, and must not publish an unapplied lease. */
int net_set_lease(const uint8_t ip[4], const uint8_t mask[4], const uint8_t gw[4], const uint8_t dns[4])
{
    if (!modules.w5500) return SYS_ENODEV;
    return set_addr(ip, mask, gw, dns);
}
