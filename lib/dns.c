/* SPDX-License-Identifier: GPL-3.0-or-later */
/* A DNS stub resolver (RFC 1035): one A question, recursion desired, over UDP
 * to the configured server. Shared by built-in and loadable commands. */
#include "dns.h"
#include "string.h"
#include "sys.h"

#define DNS_PORT 53
#define MSG 512                              /* the most a UDP answer may be */
#define TYPE_A 1
#define TYPE_CNAME 5

int dns_parse_ip(const char *s, uint8_t ip[4])
{
    for (int i = 0; i < 4; ++i) {
        unsigned v = 0, digits = 0;
        while (*s >= '0' && *s <= '9' && digits < 4) { v = v * 10u + (unsigned)(*s++ - '0'); ++digits; }
        if (!digits || v > 255 || *s != (i < 3 ? '.' : 0)) return -1;
        ip[i] = (uint8_t)v;
        if (i < 3) ++s;
    }
    return 0;
}

/* The question: id, flags RD, one question of NAME, type A, class IN. */
static int question(uint8_t *m, uint16_t id, const char *name)
{
    static const uint8_t head[10] = { 0x01, 0x00, 0, 1, 0, 0, 0, 0, 0, 0 };
    m[0] = (uint8_t)(id >> 8);
    m[1] = (uint8_t)id;
    memcpy(m + 2, head, sizeof head);
    int n = 12;
    for (const char *p = name; *p;) {
        const char *dot = strchr(p, '.');
        int len = dot ? (int)(dot - p) : (int)strlen(p);
        if (len < 1 || len > 63 || n + len + 2 > 12 + 255) return -1;
        m[n++] = (uint8_t)len;
        memcpy(m + n, p, (size_t)len);
        n += len;
        p += len;
        if (*p) ++p;
    }
    m[n++] = 0;
    m[n++] = 0; m[n++] = TYPE_A;
    m[n++] = 0; m[n++] = 1;
    return n;
}

/* Cursor over a compressed name. end is the first byte after the
 * encoded name, not after its expanded labels. DNS names fit in 255 bytes. */
struct name_at { int at, end, budget; };

static struct name_at name_at(int at) { return (struct name_at){ at, 0, 255 }; }

static int label(const uint8_t *m, int len, struct name_at *s, const uint8_t **out)
{
    for (unsigned hops = 0; hops <= 16; ++hops) {
        if (s->at < 12 || s->at >= len) return -1;
        int n = m[s->at++];
        if ((n & 0xc0) == 0xc0) {
            if (s->at >= len) return -1;
            int p = (n & 0x3f) * 256 + m[s->at];
            if (p >= s->at - 1) return -1;   /* a pointer refers to a prior occurrence */
            if (!s->end) s->end = s->at + 1;
            s->at = p;
            continue;
        }
        if (n > 63 || n > len - s->at || (s->budget -= n + 1) < 0) return -1;
        *out = m + s->at;
        s->at += n;
        if (!n && !s->end) s->end = s->at;
        return n;
    }
    return -1;
}

static int lower(int c) { return c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : c; }

static int skip_name(const uint8_t *m, int len, int at)
{
    struct name_at s = name_at(at);
    const uint8_t *p;
    int n;
    do { n = label(m, len, &s, &p); } while (n > 0);
    return n < 0 ? -1 : s.end;
}

/* The echoed question must match the originally requested ASCII name,
 * allowing the wire's case insensitivity and an optional trailing dot. */
static int check_question(const uint8_t *m, int len, const char *q)
{
    struct name_at s = name_at(12);
    const uint8_t *p;
    int n;
    while ((n = label(m, len, &s, &p)) > 0) {
        for (int i = 0; i < n; ++i, ++q)
            if (!*q || *q == '.' || lower((uint8_t)*q) != lower(p[i])) return 0;
        if (*q == '.') ++q;
        else if (*q) return 0;
    }
    if (n < 0 || s.end > len - 4) return -1;
    if (*q || m[s.end] || m[s.end + 1] != TYPE_A || m[s.end + 2] || m[s.end + 3] != 1) return 0;
    return s.end + 4;
}

static int same_name(const uint8_t *m, int len, int a, int b)
{
    struct name_at x = name_at(a), y = name_at(b);
    for (;;) {
        const uint8_t *p, *q;
        int n = label(m, len, &x, &p), k = label(m, len, &y, &q);
        if (n < 0 || k < 0 || n != k) return 0;
        if (!n) return 1;
        for (int i = 0; i < n; ++i) if (lower(p[i]) != lower(q[i])) return 0;
    }
}

static int answer(const uint8_t *m, int len, uint16_t id, const char *q, uint8_t ip[4])
{
    if (len < 12 || m[0] != (uint8_t)(id >> 8) || m[1] != (uint8_t)id ||
        !(m[2] & 0x80u)) return 1;                       /* not ours */
    if ((m[2] & 0x7au) || m[4] || m[5] != 1) return SYS_EIO; /* opcode/TC or question count */
    int first = check_question(m, len, q);
    if (first <= 0) return first ? SYS_EIO : 1;
    int rcode = m[3] & 0x0f;
    if (rcode == 3) return SYS_ENOENT;
    if (rcode) return SYS_EIO;
    int count = m[6] * 256 + m[7], owner = 12;
    /* Scan afresh for each alias to accept records in any order, without a
     * table on the embedded stack. Bound both alias length and loops. */
    for (unsigned depth = 0; depth <= 6; ++depth) {
        int at = first, next = 0, address = 0;
        for (int i = 0; i < count; ++i) {
            int name = at;
            at = skip_name(m, len, at);
            if (at < 0 || at > len - 10) return SYS_EIO;
            int type = m[at] * 256 + m[at + 1], cls = m[at + 2] * 256 + m[at + 3];
            int bytes = m[at + 8] * 256 + m[at + 9];
            at += 10;
            if (bytes > len - at) return SYS_EIO;
            if (cls == 1 && type == TYPE_CNAME &&
                (!bytes || skip_name(m, len, at) != at + bytes)) return SYS_EIO;
            if (cls == 1 && same_name(m, len, name, owner)) {
                if (type == TYPE_A) {
                    if (bytes != 4) return SYS_EIO;
                    if (!address) address = at;
                } else if (type == TYPE_CNAME) {
                    if (next && !same_name(m, len, next, at)) return SYS_EIO;
                    next = at;
                }
            }
            at += bytes;
        }
        if (address && next) return SYS_EIO;
        if (address) { memcpy(ip, m + address, 4); return 0; }
        if (!next) return SYS_ENOENT;
        owner = next;
    }
    return SYS_EIO;
}

int dns_resolve(const char *name, uint8_t ip[4])
{
    if (!dns_parse_ip(name, ip)) return 0;
    struct nn_netcfg c;
    sys_netcfg(&c, NN_NET_GET);
    if (!(c.dns[0] | c.dns[1] | c.dns[2] | c.dns[3])) return SYS_EINVAL;
    uint8_t *m = sys_alloc(MSG);
    if (!m) return SYS_ENOMEM;
    int fd = sys_socket(NN_SOCK_UDP), e = fd;
    struct nn_sockaddr a = { .port = DNS_PORT };
    memcpy(a.ip, c.dns, 4);
    uint16_t id = (uint16_t)(sys_uptime() * 2654435761u >> 16);
    int qlen = fd >= 0 ? question(m, id, name) : 0;
    if (fd >= 0) e = qlen < 0 ? SYS_EINVAL : sys_connect(fd, &a);
    if (!e) e = SYS_ETIMEDOUT;
    /* Three tries, 2 s each: only a try that timed out leads to the next (R59). */
    for (int attempt = 0; e == SYS_ETIMEDOUT && attempt < 3; ++attempt) {
        question(m, id, name);                         /* again: the buffer holds the last reply */
        int w = sys_write(fd, m, (size_t)qlen);
        if (w < 0) { e = w; break; }
        for (uint32_t start = sys_uptime(); sys_uptime() - start < 2000u;) {
            struct nn_sockinfo i;
            sys_sockinfo(fd, &i);
            if (!i.rx) {
                if (sys_ttyintr() > 0) { e = SYS_EINTR; goto out; }
                sys_sleep(20);
                continue;
            }
            int n = sys_read(fd, m, MSG);
            if (n == SYS_EAGAIN || n == SYS_EIO) continue;   /* not from the server, or lost: dropped */
            if (n < 0) { e = n; goto out; }
            if ((e = answer(m, n, id, name, ip)) <= 0) goto out;
            e = SYS_ETIMEDOUT;                     /* someone else's: keep waiting */
        }
    }
out:
    if (fd >= 0) sys_close(fd);
    sys_free(m);
    return e;
}

