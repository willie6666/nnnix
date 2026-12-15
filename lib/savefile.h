/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef NNNIX_SAVEFILE_H
#define NNNIX_SAVEFILE_H
#include "sys.h"
#include "string.h"

/* Absolute path with "." and ".." resolved into out (NN_PATH_MAX); 0, or -1
 * if too long. Built in place: the shell's stack is small. */
static inline int nn_normalize(const char *path, char *out)
{
    uint32_t o = 0;
    if (path[0] != '/') {
        if (sys_getcwd(out, NN_PATH_MAX) < 0) return -1;   /* already normalized */
        o = (uint32_t)strlen(out);
        if (o == 1) o = 0;                                   /* "/" */
    }
    for (const char *p = path; *p;) {
        while (*p == '/') ++p;
        const char *c = p;
        while (*p && *p != '/') ++p;
        uint32_t len = (uint32_t)(p - c);
        if (!len || (len == 1 && c[0] == '.')) continue;
        if (len == 2 && c[0] == '.' && c[1] == '.') { while (o && out[--o] != '/') { } continue; }
        if (o + 1 + len + 1 > NN_PATH_MAX) return -1;
        out[o++] = '/';
        memcpy(out + o, c, len);
        o += len;
    }
    if (!o) out[o++] = '/';
    out[o] = 0;
    return 0;
}

static inline int nn_under_usb(const char *p) { return !strncmp(p, "/usb", 4) && (!p[4] || p[4] == '/'); }

/* Start a replacement in the destination directory on littlefs. USB FAT has
 * no rename operation; retain its direct-write semantics. A staging failure
 * must never silently fall back to truncation on littlefs. */
static inline int nn_save_open(const char *path, char temp[NN_PATH_MAX])
{
    temp[0] = 0;
    if (nn_normalize(path, temp)) return SYS_ENAMETOOLONG;
    int direct = nn_under_usb(temp) || !strncmp(temp, "/dev/", 5) || !strncmp(temp, "/proc/", 6);
    temp[0] = 0;
    if (direct) return sys_open(path, O_WRONLY | O_CREAT | O_TRUNC);
    unsigned dir = 0;
    for (unsigned i = 0; path[i]; ++i) if (path[i] == '/') dir = i + 1;
    static const char hex[] = "0123456789abcdef";
    if (dir + sizeof ".nn000000" > NN_PATH_MAX) {
        /* A deep existing path can fit even when the temporary suffix does
         * not. The littlefs root is on the same volume. */
        temp[0] = '/'; dir = 1;
    } else memcpy(temp, path, dir);
    memcpy(temp + dir, ".nn", 3);
    unsigned pid = (unsigned)sys_getpid();
    for (unsigned i = 0; i < 4; ++i) temp[dir + 3 + i] = hex[(pid >> (12 - 4*i)) & 15];
    temp[dir + 9] = 0;
    for (unsigned i = 0; i < 16; ++i) {
        temp[dir + 7] = '0'; temp[dir + 8] = hex[i];
        int fd = sys_open(temp, O_WRONLY | O_CREAT | O_EXCL);
        if (fd != SYS_EEXIST) return fd;
    }
    return SYS_EEXIST;
}

static inline int nn_save_finish(int fd, const char *path, const char *temp, int error)
{
    int c = sys_close(fd);
    if (!error) error = c;
    if (*temp) {
        if (!error) error = sys_rename(temp, path);
        if (error) sys_unlink(temp);
    }
    return error;
}
#endif
