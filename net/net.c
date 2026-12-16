/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "net.h"
#include "../kernel/klog.h"
#include "../kernel/task.h"
#include "../arch/nuc140/arch.h"
#include "../drivers/w5500.h"

int net_recv(int sn, void *buf, uint16_t n, uint32_t timeout_ms)
{
    uint32_t gen = w5500_generation(), start = jiffies;
    for (;;) {
        if (gen != w5500_generation()) return -EIO;
        int got = w5500_recv(sn, buf, n);
        if (got < 0) return -EIO;
        if (got) return got;
        if (w5500_status(sn) != W5500_SOCK_ESTABLISHED) return 0;   /* peer closed, or reset */
        uint32_t wait = 100;
        if (timeout_ms) {
            uint32_t elapsed = jiffies - start;
            if (elapsed >= timeout_ms) return -ETIMEDOUT;
            if (timeout_ms - elapsed < wait) wait = timeout_ms - elapsed;
        }
        if (task_self()->killed) return -EINTR_TASK;   /* a killed program leaves at once */
        w5500_wait(sn, wait);
    }
}

int net_send(int sn, const void *buf, uint32_t n)
{
    const uint8_t *p = buf;
    uint32_t gen = w5500_generation(), left = n, last = jiffies;
    while (left) {
        if (gen != w5500_generation()) return -EIO;
        if (task_self()->killed) return -EINTR_TASK;
        uint16_t room = w5500_tx_room(sn);
        if (!room) {
            /* Space comes back as the peer acknowledges; there is no event for that. */
            if (!w5500_can_send(sn) || jiffies - last > 10000u) return -1;
            w5500_wait(sn, 5);
            continue;
        }
        uint16_t chunk = left < room ? (uint16_t)left : room;
        if (w5500_write(sn, p, chunk) || gen != w5500_generation() || w5500_push(sn)) return -1;
        p += chunk;
        left -= chunk;
        last = jiffies;
    }
    return (int)n;
}

void net_close(int sn)
{
    if (task_self()->killed) { w5500_close(sn); return; }
    uint32_t gen = w5500_generation();
    w5500_flush(sn, 1000);
    if (gen == w5500_generation()) w5500_disconnect(sn, 1000);
}

void net_peer(int sn, uint8_t ip[4], uint16_t *port) { w5500_peer(sn, ip, port); }

static void relisten(struct listener *l)
{
    if (w5500_tcp_listen(l->sn, l->port) == 0) {
        if (!l->announced) kprintf("%s: listening on tcp port %u\n", l->name, l->port);
        l->announced = 1;
    } else {
        kprintf("%s: listen failed on socket %u\n", l->name, l->sn);
    }
}

int listener_poll(struct listener *l, int accept)
{
    uint8_t sr = w5500_status(l->sn);
    if (!accept) {
        if (sr != W5500_SOCK_CLOSED) w5500_close(l->sn);
        l->last_sr = W5500_SOCK_CLOSED;
        return 0;
    }
    if (sr != l->last_sr) { l->last_sr = sr; l->since = jiffies; }
    switch (sr) {
    case W5500_SOCK_ESTABLISHED:
        return 1;
    case W5500_SOCK_SYNRECV:
        /* A SYN that arrived while the peer's link was still coming up can sit
         * in SYN_RECV for ~32 s (measured after reboots). */
        if (jiffies - l->since > 2000u) {
            kprintf("%s: dropping stale half-open connection\n", l->name);
            relisten(l);
        }
        return 0;
    case W5500_SOCK_CLOSE_WAIT:
        /* The peer may have sent a complete request and then shutdown(SHUT_WR)
         * before kd's next poll. Hand buffered input to the server first. */
        if (w5500_rx_available(l->sn)) return 1;
        /* No accepted request or pending response. Drop the connection
         * instead of waiting for its FIN handshake in the kernel daemon. */
        relisten(l);   /* w5500_tcp_listen closes the socket first */
        return 0;
    case W5500_SOCK_CLOSED:
        relisten(l);
        return 0;
    default:
        return 0;
    }
}
