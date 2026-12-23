/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef NNNIX_TZ_H
#define NNNIX_TZ_H
#include "sys.h"

/* Local time offset in seconds from /etc/tz: "+8", "-5", "+05:30" or "+0530". */
static inline int32_t tz_offset(void)
{
    char b[16];
    int fd = sys_open("/etc/tz", O_RDONLY);
    if (fd < 0) return 0;
    int n = sys_read(fd, b, sizeof b - 1);
    sys_close(fd);
    if (n <= 0 || n >= (int)sizeof b - 1) return 0;
    b[n] = 0;
    const char *p = b;
    int sign = 1;
    if (*p == '+' || *p == '-') sign = *p++ == '-' ? -1 : 1;
    int32_t digits = 0, count = 0, minutes = 0;
    while (*p >= '0' && *p <= '9' && count < 4) { digits = digits * 10 + (*p++ - '0'); ++count; }
    if (*p == ':' && count <= 2) {
        ++p;
        if (p[0] < '0' || p[0] > '9' || p[1] < '0' || p[1] > '9') return 0;
        minutes = (p[0] - '0') * 10 + p[1] - '0';
        p += 2;
    } else if (count > 2) {
        minutes = digits % 100;
        digits /= 100;
    }
    if (*p == '\r') ++p;
    if (*p == '\n') ++p;
    if (p != b + n || !count || digits > 14 || minutes > 59 || (digits == 14 && minutes)) return 0;
    return sign * (digits * 3600 + minutes * 60);
}

#endif
