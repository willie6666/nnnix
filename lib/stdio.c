/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <stdarg.h>
#include "stdio.h"
#include "fmt.h"
#include "string.h"
#include "sys.h"

struct chunk { char buf[32]; int len, error; };

int nn_write_all(int fd, const void *p, size_t n)
{
    const char *s = p;
    size_t done = 0;
    while (done < n) {
        int w = sys_write(fd, s + done, n - done);
        if (w < 0) return w;
        if (w == 0) return SYS_EIO;
        done += (size_t)w;
    }
    return (int)n;
}

static void flush(struct chunk *c)
{
    if (c->len && !c->error) {
        int r = nn_write_all(1, c->buf, (size_t)c->len);
        if (r < 0) c->error = r;
    }
    c->len = 0;
}

static void put(void *ctx, char ch)
{
    struct chunk *c = ctx;
    if (c->error) return;
    c->buf[c->len++] = ch;
    if (c->len == (int)sizeof c->buf) flush(c);
}

int vprintf(const char *fmt, va_list ap)
{
    struct chunk c = { .len = 0, .error = 0 };
    int n = nn_vformat(put, &c, fmt, ap);
    flush(&c);
    return c.error ? c.error : n;
}

int printf(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int n = vprintf(fmt, ap);
    va_end(ap);
    return n;
}

int fputs_fd(const char *s, int fd) { return nn_write_all(fd, s, strlen(s)); }
