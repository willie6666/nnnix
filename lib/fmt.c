/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "fmt.h"
#include <stdint.h>
#include <limits.h>

struct out { void (*sink)(void *ctx, char c); void *ctx; size_t len; };

static void put(struct out *o, char c)
{
    o->sink(o->ctx, c);
    o->len++;
}

static void pad(struct out *o, char c, int n) { while (n-- > 0) put(o, c); }

enum { F_LEFT = 1, F_ZERO = 2, F_UPPER = 4, F_NEG = 8 };

static void number(struct out *o, uint32_t v, unsigned base, unsigned flags, int width)
{
    const char *digits = flags & F_UPPER ? "0123456789ABCDEF" : "0123456789abcdef";
    char tmp[11];
    int n = 0;
    do { tmp[n++] = digits[v % base]; v /= base; } while (v);
    int space = width - n - !!(flags & F_NEG);
    if (!(flags & (F_LEFT | F_ZERO))) pad(o, ' ', space);
    if (flags & F_NEG) put(o, '-');
    if ((flags & (F_LEFT | F_ZERO)) == F_ZERO) pad(o, '0', space);
    while (n) put(o, tmp[--n]);
    if (flags & F_LEFT) pad(o, ' ', space);
}

int nn_vformat(void (*sink)(void *ctx, char c), void *ctx, const char *fmt, va_list ap)
{
    struct out o = { sink, ctx, 0 };
    for (; *fmt; ++fmt) {
        if (*fmt != '%') { put(&o, *fmt); continue; }
        unsigned flags = 0;
        int width = 0;
        for (;; ++fmt) {
            if (fmt[1] == '-') flags |= F_LEFT;
            else if (fmt[1] == '0') flags |= F_ZERO;
            else break;
        }
        ++fmt;
        if (*fmt == '*') {
            width = va_arg(ap, int); ++fmt;
            if (width < 0) {
                if (width == INT_MIN) return -1;
                flags |= F_LEFT; width = -width;
            }
        } else while (*fmt >= '0' && *fmt <= '9') {
            int digit = *fmt++ - '0';
            if (width > INT_MAX / 10 || (width == INT_MAX / 10 && digit > INT_MAX % 10)) return -1;
            width = width * 10 + digit;
        }
        while (*fmt == 'l') ++fmt;
        switch (*fmt) {
        case 'd': case 'i': {
            int32_t v = va_arg(ap, int32_t);
            number(&o, v < 0 ? -(uint32_t)v : (uint32_t)v, 10, flags | (v < 0 ? F_NEG : 0), width);
            break;
        }
        case 'u': number(&o, va_arg(ap, uint32_t), 10, flags, width); break;
        case 'x': number(&o, va_arg(ap, uint32_t), 16, flags, width); break;
        case 'X': number(&o, va_arg(ap, uint32_t), 16, flags | F_UPPER, width); break;
        case 'p':
            put(&o, '0'); put(&o, 'x');
            number(&o, (uint32_t)(uintptr_t)va_arg(ap, void *), 16, F_ZERO, 8);
            break;
        case 'c': {
            if (!(flags & F_LEFT)) pad(&o, ' ', width - 1);
            put(&o, (char)va_arg(ap, int));
            if (flags & F_LEFT) pad(&o, ' ', width - 1);
            break;
        }
        case 's': {
            const char *s = va_arg(ap, const char *);
            if (!s) s = "(null)";
            int n = 0;
            while (s[n]) ++n;
            if (!(flags & F_LEFT)) pad(&o, ' ', width - n);
            while (*s) put(&o, *s++);
            if (flags & F_LEFT) pad(&o, ' ', width - n);
            break;
        }
        case '%': put(&o, '%'); break;
        case '\0': --fmt; break;
        default: put(&o, '%'); put(&o, *fmt); break;
        }
    }
    return (int)o.len;
}

struct bounded { char *buf; size_t size, len; };

static void to_buffer(void *ctx, char c)
{
    struct bounded *b = ctx;
    if (b->len + 1 < b->size) b->buf[b->len] = c;
    b->len++;
}

int nn_vsnprintf(char *buf, size_t size, const char *fmt, va_list ap)
{
    struct bounded b = { buf, size, 0 };
    int n = nn_vformat(to_buffer, &b, fmt, ap);
    if (size) buf[b.len < size ? b.len : size - 1] = '\0';
    return n;
}

int nn_snprintf(char *buf, size_t size, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int n = nn_vsnprintf(buf, size, fmt, ap);
    va_end(ap);
    return n;
}
