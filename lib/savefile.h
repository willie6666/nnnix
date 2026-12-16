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

static inline int nn_under_mount(const char *path, const char *mount, unsigned len)
{
    return !strncmp(path, mount, len) && (!path[len] || path[len] == '/');
}

static inline int nn_under_usb(const char *p) { return nn_under_mount(p, "/usb", 4); }

/* Stage and atomically replace on littlefs. USB FAT can rename to an unused
 * short name but cannot atomically replace an existing file. Keep legacy
 * direct writes here; the USB GUI editor uses its own recovery journal.
 * A staging failure must never silently fall back to truncation on littlefs. */
static inline int nn_save_open(const char *path, char temp[NN_PATH_MAX])
{
    temp[0] = 0;
    if (!*path) return SYS_ENOENT;
    if (nn_normalize(path, temp)) return SYS_ENAMETOOLONG;
    int direct = nn_under_usb(temp) || nn_under_mount(temp, "/dev", 4) || nn_under_mount(temp, "/proc", 5);
    if (direct) {
        temp[0] = 0;
        return sys_open(path, O_WRONLY | O_CREAT | O_TRUNC);
    }
    unsigned dir = 0;
    for (unsigned i = 0; temp[i]; ++i) if (temp[i] == '/') dir = i + 1;
    static const char hex[] = "0123456789abcdef";
    char name[] = ".nn000000";
    unsigned pid = (unsigned)sys_getpid();
    for (unsigned i = 7; i > 3; pid >>= 4) name[--i] = hex[pid & 15];
    int skip = -1;
    if (dir + sizeof name > NN_PATH_MAX) {
        /* The littlefs root is on the same volume, and the destination is
         * necessarily in a different directory. */
        temp[0] = '/'; dir = 1;
    } else {
        const char *dest = temp + dir;
        /* A destination that does not exist yet must not be staged in place. */
        if (!strncmp(dest, name, 8) && dest[8] && !dest[9]) skip = (unsigned char)dest[8];
    }
    memcpy(temp + dir, name, sizeof name);
    for (unsigned i = 0; i < 16; ++i) {
        if (hex[i] == skip) continue;
        temp[dir + 8] = hex[i];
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
