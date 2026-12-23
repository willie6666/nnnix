/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "telnet_io.h"
#include "net.h"

static int session_read(struct telnet_io *s, uint32_t timeout_ms, int poll)
{
    uint32_t start = *s->api->ticks;
    unsigned budget = sizeof s->rx;
    for (;;) {
        if (s->closing) return TTY_HANGUP;
        if (!poll && *s->interrupt_pending) return TTY_TIMEOUT;
        while (s->rpos < s->rlen && (!poll || budget)) {
            if (poll) --budget;
            int c = telnet_rx(&s->tn, s->rx[s->rpos++]);
            if (c >= 0) return c;
        }
        uint32_t wait = 0;
        if (poll) {
            if (!budget) return -1;        /* leave pending bytes for the next poll */
            if (!s->api->available(s->sn)) return s->hangup ? TTY_HANGUP : -1;
            wait = 1;
        } else if (timeout_ms) {
            uint32_t elapsed = *s->api->ticks - start;
            if (elapsed >= timeout_ms) return TTY_TIMEOUT;
            wait = timeout_ms - elapsed;
        }
        int n = s->api->recv(s->sn, s->rx, sizeof s->rx, wait);
        if (n == SYS_ETIMEDOUT) return poll ? -1 : TTY_TIMEOUT;
        if (n <= 0) return TTY_HANGUP;
        s->rlen = (uint8_t)n;
        s->rpos = 0;
    }
}

static int session_getc(void *ctx, uint32_t timeout_ms) { return session_read(ctx, timeout_ms, 0); }
static int session_poll(void *ctx) { return session_read(ctx, 0, 1); }

static void session_write(void *ctx, const char *p, size_t n)
{
    struct telnet_io *s = ctx;
    static const uint8_t escaped[] = { TELNET_IAC, TELNET_IAC };
    while (n && !s->closing) {
        size_t k = 0;
        while (k < n && (uint8_t)p[k] != TELNET_IAC) ++k;
        if (k && s->api->send(s->sn, p, (uint32_t)k) < 0) return;
        if (k == n) return;
        if (s->api->send(s->sn, escaped, sizeof escaped) < 0) return;
        n -= k + 1;
        p += k + 1;
    }
}

static int session_greet(struct telnet_io *s)
{
    return s->api->send(s->sn, telnet_greeting, sizeof telnet_greeting);
}

#ifdef NNNIX_TELNET_NXE
static
#endif
const struct telnet_io_ops telnet_stream_ops = {
    { session_getc, session_write, session_poll }, session_greet
};

#ifdef NNNIX_TELNET_NXE
/* Private loader ABI, not a shell command. No writable globals or r9
 * dependencies: the tty calls these routines from several tasks. */
const struct telnet_io_ops *_start(void) { return &telnet_stream_ops; }
#endif
