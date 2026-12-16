/* SPDX-License-Identifier: GPL-3.0-or-later */
/* File commands for nsh. They use only system calls. */
#include "cmds.h"
#include "../lib/stdio.h"
#include "../lib/string.h"
#include "../lib/sys.h"
#include "../lib/savefile.h"

#define CHUNK 128

#ifndef NNNIX_PROGRAM                  /* a program has them from sdk/crt0.c */
/* Scan packed error strings on the slow path, avoiding a switch of pointers. */
#define ERRORS(X) \
    X(ENOENT, "no such file or directory") \
    X(EIO, "I/O error") \
    X(EBADF, "bad file descriptor") \
    X(ENOMEM, "out of memory") \
    X(EEXIST, "file exists") \
    X(EXDEV, "different file systems") \
    X(ENODEV, "no device") \
    X(ENOTDIR, "not a directory") \
    X(EISDIR, "is a directory") \
    X(EINVAL, "invalid argument") \
    X(EMFILE, "too many open files") \
    X(ENOSPC, "no space left") \
    X(EROFS, "read-only file system") \
    X(ENAMETOOLONG, "name too long") \
    X(ENOSYS, "not supported") \
    X(ENOTEMPTY, "directory not empty") \
    X(EINTR, "interrupted") \
    X(EPIPE, "broken pipe") \
    X(EBUSY, "busy") \
    X(EAGAIN, "try again") \
    X(ESRCH, "no such process") \
    X(ENOEXEC, "not an executable (NXE) file") \
    X(ENOTSUP, "operation not supported") \
    X(ETIMEDOUT, "timed out")
#define ERR_RANGE(code, msg) _Static_assert(SYS_##code < 0 && -SYS_##code <= UINT8_MAX, "errno range");
ERRORS(ERR_RANGE)
#undef ERR_RANGE
#define ERR_CODE(code, msg) -SYS_##code,
#define ERR_TEXT(code, msg) msg "\0"
static const uint8_t errcode[] = { ERRORS(ERR_CODE) };
static const char errtext[] = ERRORS(ERR_TEXT);
#undef ERR_CODE
#undef ERR_TEXT
#undef ERRORS

const char *errstr(int e)
{
    unsigned code = 0u - (unsigned)e;
    const char *text = errtext;
    for (unsigned i = 0; i < sizeof errcode; ++i) {
        if (errcode[i] == code) return text;
        text += strlen(text) + 1;
    }
    return "error";
}

int nn_interrupted(void) { return sys_ttyintr() > 0; }
#endif

static int fail(const char *cmd, const char *what, int e)
{
    printf("%s: %s: %s\n", cmd, what, errstr(e));
    return 1;
}

/* The last component; a trailing slash stays with it ("a/b/" gives "b/"),
 * which path normalization drops later. */
static const char *base_name(const char *path)
{
    const char *s = path + strlen(path);
    while (s > path && s[-1] == '/') --s;
    while (s > path && s[-1] != '/') --s;
    return s;
}

static int is_dir(const char *path)
{
    struct nn_stat st;
    return !sys_stat(path, &st) && st.type == NN_TYPE_DIR;
}

/* DIGITS[k|K]: 0 and the number, or -1 for anything else or one that does
 * not fit in 32 bits. */
static int parse_size(const char *s, uint32_t *v)
{
    const char *start = s;
    for (*v = 0; *s >= '0' && *s <= '9'; ++s) {
        uint32_t d = (uint32_t)(*s - '0');
        if (*v > (0xffffffffu - d) / 10u) return -1;
        *v = *v * 10u + d;
    }
    if (s == start) return -1;
    if (*s == 'k' || *s == 'K') {
        if (*v > 0xffffffffu / 1024u) return -1;
        *v *= 1024u;
        ++s;
    }
    return *s ? -1 : 0;
}

int nn_copy_fd(int in, int out)
{
    char buf[CHUNK];
    int n;
    while ((n = sys_read(in, buf, sizeof buf)) > 0) {
        int w = nn_write_all(out, buf, (size_t)n);
        if (w < 0) return w;
        if (nn_interrupted()) return SYS_EINTR;
    }
    return n;
}

static void list_entry(const char *name, const struct nn_stat *st)
{
    if (st->type == NN_TYPE_DIR) printf("%s/\n", name);
    else if (st->type == NN_TYPE_DEV) printf("%s@\n", name);
    else printf("%-12s %8u\n", name, st->size);
}

int cmd_ls(int argc, char **argv)
{
    int rc = 0;
    for (int i = argc > 1 ? 1 : 0; i < argc; ++i) {
        const char *path = argc > 1 ? argv[i] : ".";
        struct nn_stat st;
        int e = sys_stat(path, &st);
        if (e) { rc = fail("ls", path, e); continue; }
        if (st.type != NN_TYPE_DIR) { list_entry(path, &st); continue; }
        int fd = sys_open(path, O_RDONLY | O_DIRECTORY);
        if (fd < 0) { rc = fail("ls", path, fd); continue; }
        struct nn_dirent d;
        while ((e = sys_readdir(fd, &d)) > 0) {
            struct nn_stat est = { d.size, d.type };
            list_entry(d.name, &est);
        }
        if (e < 0) rc = fail("ls", path, e);
        sys_close(fd);
    }
    return rc;
}

int cmd_cat(int argc, char **argv)
{
    if (argc == 1) { int e = nn_copy_fd(0, 1); return e == SYS_EINTR ? 130 : e < 0; }
    int rc = 0;
    for (int i = 1; i < argc; ++i) {
        int fd = sys_open(argv[i], O_RDONLY);
        if (fd < 0) { rc = fail("cat", argv[i], fd); continue; }
        int e = nn_copy_fd(fd, 1);
        sys_close(fd);
        if (e == SYS_EINTR) return 130;
        if (e < 0) rc = fail("cat", argv[i], e);
    }
    return rc;
}

/* Both name one file: FAT on the USB drive ignores case. */
static int same_file(const char *a, const char *b)
{
    char x[NN_PATH_MAX], y[NN_PATH_MAX];
    if (nn_normalize(a, x) || nn_normalize(b, y)) return 0;
    if (!nn_under_usb(x) || !nn_under_usb(y)) return !strcmp(x, y);
    const char *p = x, *q = y;
    for (; *p && *q; ++p, ++q) {
        char c = *p >= 'a' && *p <= 'z' ? (char)(*p - 32) : *p, d = *q >= 'a' && *q <= 'z' ? (char)(*q - 32) : *q;
        if (c != d) return 0;
    }
    return *p == *q;
}

/* The destination file: dst itself, or src's name inside the directory dst. */
static const char *target_of(const char *src, const char *dst, char *buf)
{
    if (!is_dir(dst)) return dst;
    uint32_t n = (uint32_t)strlen(dst);
    if (n + 1 + strlen(base_name(src)) + 1 > NN_PATH_MAX) return 0;
    strcpy(buf, dst);
    if (n && buf[n - 1] != '/') buf[n++] = '/';
    strcpy(buf + n, base_name(src));
    return buf;
}

static int copy_file(const char *cmd, const char *src, const char *dst)
{
    char target[NN_PATH_MAX];
    const char *to = target_of(src, dst, target);
    if (!to) return fail(cmd, dst, SYS_ENAMETOOLONG);
    /* Opening the destination truncates it: it must not be the source. */
    if (same_file(src, to)) { printf("%s: %s and %s are the same file\n", cmd, src, to); return 1; }
    /* Only a plain file is copied, and that is known before the destination
     * is touched: directories open too (for readdir), and the error would
     * come only after the truncation (review R65). */
    struct nn_stat st;
    int e = sys_stat(src, &st);
    if (e) return fail(cmd, src, e);
    if (st.type == NN_TYPE_DIR) return fail(cmd, src, SYS_EISDIR);
    if (st.type != NN_TYPE_FILE) { printf("%s: %s: not a plain file\n", cmd, src); return 1; }
    int in = sys_open(src, O_RDONLY);
    if (in < 0) return fail(cmd, src, in);
    char temp[NN_PATH_MAX];
    int out = nn_save_open(to, temp);
    if (out < 0) { sys_close(in); return fail(cmd, to, out); }
    e = nn_copy_fd(in, out);
    sys_close(in);
    int c = nn_save_finish(out, to, temp, e);
    if (e == SYS_EINTR) return 130;
    if (e < 0) return fail(cmd, src, e);
    if (c < 0) return fail(cmd, to, c);
    return 0;
}

int cmd_cp(int argc, char **argv)
{
    if (argc != 3) { printf("usage: cp SOURCE DEST\n"); return 1; }
    return copy_file("cp", argv[1], argv[2]);
}

#if !defined(NNNIX_COMPACT) || defined(NNNIX_PROGRAM)
/* Compare the data we can read back, even on devices with short reads. */
static int read_exact(int fd, char *buf, unsigned n)
{
    while (n) {
        int r = sys_read(fd, buf, n);
        if (r <= 0 || (unsigned)r > n) return r < 0 ? r : SYS_EIO;
        n -= (unsigned)r;
        buf += r;
    }
    return 0;
}

static int verify_copy(int original, const char *target, unsigned size)
{
    int out = sys_open(target, O_RDONLY);
    if (out < 0) return out;
    int e = sys_lseek(original, 0, SEEK_SET);
    while (!e && size) {
        char a[48], b[48];
        unsigned n = size > sizeof a ? sizeof a : size;
        e = read_exact(original, a, n);
        if (!e) e = read_exact(out, b, n);
        if (!e && memcmp(a, b, n)) e = SYS_EBUSY;
        if (!e && nn_interrupted()) e = SYS_EINTR;
        size -= n;
    }
    char extra;
    if (!e && (sys_read(original, &extra, 1) != 0 || sys_read(out, &extra, 1) != 0)) e = SYS_EIO;
    int c = sys_close(out);
    return e ? e : c;
}

static int same_guard(const struct nn_fileguard *a, const struct nn_fileguard *b)
{
    return a->size == b->size && a->revision == b->revision && a->media == b->media &&
           a->path_tag == b->path_tag;
}

static int copy_move(const char *source, const char *target)
{
    struct nn_fileguard before;
    struct nn_moveguards verify;
    struct nn_stat st;
    int created = 0;                    /* a new USB file of ours, maybe partial */
    int e = sys_stat(source, &st);
    if (e) return e;
    if (st.type != NN_TYPE_FILE) return SYS_EISDIR;
    e = sys_fileguard(source, &before);
    if (e) return e;
    int in = sys_open(source, O_RDONLY);
    if (in < 0) return in;
    e = sys_fileguard(source, &verify.from);
    if (!e && !same_guard(&before, &verify.from)) e = SYS_EBUSY;
    uint32_t target_media = 0;
    if (!e) {
        char temp[NN_PATH_MAX];
        int out = SYS_ENAMETOOLONG;
        if (!nn_normalize(target, temp)) {
            if (nn_under_usb(temp)) {
                unsigned n = strlen(temp);
                while (n && temp[n] != '/') --n;
                temp[n ? n : 1] = 0;
                struct nn_fileguard parent;
                out = sys_fileguard(temp, &parent);
                if (!out) {
                    target_media = parent.media;
                    if (!target_media || (before.media && before.media != target_media))
                        out = SYS_EBUSY;
                    else out = sys_mutate(target, 0, &parent, NN_MUTATE_CREATE | NN_MUTATE_NO_JOURNAL);
                    created = out >= 0;
                }
                temp[0] = 0;
            } else out = nn_save_open(target, temp);
        }
        if (out < 0) e = out;
        else e = nn_save_finish(out, target, temp, nn_copy_fd(in, out));
    }
    if (!e) e = sys_fileguard(source, &verify.from);
    if (!e) e = sys_fileguard(target, &verify.to);
    if (!e && (before.size != verify.from.size || before.size != verify.to.size ||
               before.media != verify.from.media || target_media != verify.to.media)) e = SYS_EBUSY;
    /* Same USB: our copy advances its revision. Keeping the original fd
     * open prohibits unlink/rename/truncate; also compare the actual bytes. */
    if (!e && !(before.media && before.media == verify.to.media) &&
        !same_guard(&before, &verify.from)) e = SYS_EBUSY;
    if (!e) e = verify_copy(in, target, before.size);
    int closed = sys_close(in);
    if (!e) e = closed;
    if (e) {
        /* Do not leave a half copy that looks finished and blocks a retry. */
        if (created && !sys_fileguard(target, &verify.to))
            sys_mutate(target, 0, &verify.to, NN_MUTATE_NO_JOURNAL);
        return e;
    }
    return sys_finish_move(source, target, &verify);
}

#endif

int cmd_mv(int argc, char **argv)
{
    if (argc != 3) { printf("usage: mv SOURCE DEST\n"); return 1; }
    char target[NN_PATH_MAX];
    const char *to = target_of(argv[1], argv[2], target);   /* DEST, or SOURCE's name in DEST */
    if (!to) return fail("mv", argv[2], SYS_ENAMETOOLONG);
    if (same_file(argv[1], to)) return 0;           /* moving a file onto itself: nothing to do */
    int e = sys_rename(argv[1], to);
#if !defined(NNNIX_COMPACT) || defined(NNNIX_PROGRAM)
    if (e == SYS_EXDEV || e == SYS_ENOSYS) {
        e = copy_move(argv[1], to);
        if (e == SYS_EINTR) return 130;
    }
#endif
    return e ? fail("mv", argv[1], e) : 0;
}

enum path_action { REMOVE_FILE, REMOVE_DIR, MAKE_DIR, TOUCH };

static int change_paths(int argc, char **argv, enum path_action action)
{
    static const char *const names[] = { "rm", "rmdir", "mkdir", "touch" };
    int rc = 0;
    for (int i = 1; i < argc; ++i) {
        const char *path = argv[i];
        int e;
        if (action == TOUCH) {
            e = sys_open(path, O_WRONLY | O_CREAT);
            if (e >= 0) { sys_close(e); e = 0; }
        } else if (action == MAKE_DIR) e = sys_mkdir(path);
        else {
            int dirs = action == REMOVE_DIR;
            e = is_dir(path) != dirs ? (dirs ? SYS_ENOTDIR : SYS_EISDIR) : sys_unlink(path);
        }
        if (e) rc = fail(names[action], path, e);
    }
    return rc;
}

int cmd_rm(int argc, char **argv) { return change_paths(argc, argv, REMOVE_FILE); }
int cmd_rmdir(int argc, char **argv) { return change_paths(argc, argv, REMOVE_DIR); }
int cmd_mkdir(int argc, char **argv) { return change_paths(argc, argv, MAKE_DIR); }
int cmd_touch(int argc, char **argv) { return change_paths(argc, argv, TOUCH); }

int cmd_pwd(int argc, char **argv)
{
    char buf[NN_PATH_MAX];
    (void)argc; (void)argv;
    if (sys_getcwd(buf, sizeof buf) >= 0) printf("%s\n", buf);
    return 0;
}

int cmd_cd(int argc, char **argv)
{
    const char *path = argc > 1 ? argv[1] : "/";
    int e = sys_chdir(path);
    return e ? fail("cd", path, e) : 0;
}

int cmd_df(int argc, char **argv)
{
    static const char *const mounts[] = { "/", "/usb" };
    (void)argc; (void)argv;
    printf("FS      KiB   used   free\n");
    for (unsigned i = 0; i < 2; ++i) {
        struct nn_statfs s;
        if (sys_statfs(mounts[i], &s)) { printf("%-4s      -\n", mounts[i]); continue; }
        uint32_t kib = s.block_size / 256u;          /* quarter KiB units avoid overflow */
        uint32_t total = s.blocks / 4u * kib, avail = s.free_blocks / 4u * kib;
        printf("%-4s %7u %6u %6u\n", mounts[i], total, total - avail, avail);
    }
    return 0;
}

static uint8_t pattern(uint32_t i) { return (uint8_t)(((i * 0x9e3779b1u) >> 24) ^ i); }

/* mkfile NAME SIZE: write SIZE bytes of the test pattern (also a write benchmark). */
int cmd_mkfile(int argc, char **argv)
{
    uint32_t size, t0 = sys_uptime();
    if (argc != 3 || parse_size(argv[2], &size)) { printf("usage: mkfile NAME SIZE[k]\n"); return 1; }
    int fd = sys_open(argv[1], O_WRONLY | O_CREAT | O_TRUNC);
    if (fd < 0) return fail("mkfile", argv[1], fd);
    uint8_t buf[CHUNK];
    for (uint32_t pos = 0; pos < size;) {
        uint32_t n = size - pos < CHUNK ? size - pos : CHUNK;
        for (uint32_t k = 0; k < n; ++k) buf[k] = pattern(pos + k);
        int w = nn_write_all(fd, buf, n);
        if (w < 0) { sys_close(fd); return fail("mkfile", argv[1], w); }
        pos += n;
        if (nn_interrupted()) { sys_close(fd); return 130; }
    }
    int e = sys_close(fd);
    if (e) return fail("mkfile", argv[1], e);
    uint32_t ms = sys_uptime() - t0;
    printf("%u bytes in %u ms (%u B/s)\n", size, ms, ms ? size * 10u / ms * 100u : 0);
    return 0;
}

/* sum FILE: CRC-32 (as zlib computes it) and size; also a read benchmark. */
int cmd_sum(int argc, char **argv)
{
    static const uint32_t table[16] = {
        0x00000000, 0x1db71064, 0x3b6e20c8, 0x26d930ac, 0x76dc4190, 0x6b6b51f4, 0x4db26158, 0x5005713c,
        0xedb88320, 0xf00f9344, 0xd6d6a3e8, 0xcb61b38c, 0x9b64c2b0, 0x86d3d2d4, 0xa00ae278, 0xbdbdf21c,
    };
    int rc = 0;
    for (int i = 1; i < argc; ++i) {
        uint32_t t0 = sys_uptime(), crc = 0xffffffffu, size = 0;
        int fd = sys_open(argv[i], O_RDONLY), n;
        if (fd < 0) { rc = fail("sum", argv[i], fd); continue; }
        uint8_t buf[CHUNK];
        while ((n = sys_read(fd, buf, sizeof buf)) > 0) {
            for (int k = 0; k < n; ++k) {
                crc = (crc >> 4) ^ table[(crc ^ buf[k]) & 0xf];
                crc = (crc >> 4) ^ table[(crc ^ (buf[k] >> 4)) & 0xf];
            }
            size += (uint32_t)n;
            if (nn_interrupted()) { n = SYS_EINTR; break; }
        }
        sys_close(fd);
        if (n == SYS_EINTR) return 130;
        if (n < 0) { rc = fail("sum", argv[i], n); continue; }
        uint32_t ms = sys_uptime() - t0;
        printf("%08x %u %s %u ms\n", ~crc, size, argv[i], ms);
    }
    return rc;
}

/* mkfs /: format the onboard flash. Only allowed while "/" is not mounted,
 * i.e. after the boot refused to format a flash that held something else. */
int cmd_mkfs(int argc, char **argv)
{
    if (argc != 2 || strcmp(argv[1], "/")) { printf("usage: mkfs /\n"); return 1; }
    int e = sys_mkfs("/");
    if (e == SYS_EBUSY) { printf("mkfs: / is mounted; it is only formatted when it could not be mounted\n"); return 1; }
    return e ? fail("mkfs", "/", e) : 0;
}

/* fwupdate [-n] FILE: install a firmware image through the LDROM bootloader
 * (-n: at the next boot that goes through it instead of now).
 * fwupdate -c: cancel a staged image. fwupdate: show the update area, the
 * bootloader and CONFIG0. */
int cmd_fwupdate(int argc, char **argv)
{
    static const char *const states[] = { "empty", "staged (installs at the next boot)", "installed" };
    if (argc == 1) {
        struct nn_fwinfo i;
        int e = sys_fwupdate(0, 0, &i);
        if (e) return fail("fwupdate", "status", e);
        printf("update area: %s", states[i.state < 3 ? i.state : 0]);
        if (i.state) printf(", %u bytes, crc %08x", i.size, i.crc);
        printf("\nbootloader: %s\npower-on boot: %s\n", i.bootloader ? "in LDROM" : "none",
               i.boot_ldrom ? "LDROM (bootloader)" : "APROM (CONFIG0)");
        if (i.legacy_fs) printf("/ covers the update area: back up files, then mkfs /\n");
        return 0;
    }
    if (argc == 2 && !strcmp(argv[1], "-c")) {
        int e = sys_fwupdate(0, NN_FW_CANCEL, 0);
        if (e == SYS_EBUSY) { printf("fwupdate: another update operation is running\n"); return 1; }
        if (e == SYS_ENOSPC) { printf("fwupdate: / covers the update area: nothing to cancel\n"); return 1; }
        if (e) return fail("fwupdate", "cancel", e);
        printf("nothing staged\n");
        return 0;
    }
    int reboot = 1, i = 1;
    if (!strcmp(argv[i], "-n")) { reboot = 0; ++i; }
    if (i + 1 != argc) { printf("usage: fwupdate [-n] FILE | fwupdate -c\n"); return 1; }
    struct nn_fwinfo info;
    sys_fwupdate(0, 0, &info);
    if (reboot && !info.bootloader) { printf("fwupdate: no bootloader in LDROM\n"); return 1; }
    printf("staging %s\n", argv[i]);
    int e = sys_fwupdate(argv[i], reboot ? NN_FW_REBOOT : 0, 0);      /* with -n: stage only */
    if (e == SYS_ENOSPC) { printf("fwupdate: / covers the update area: back up files, then mkfs /\n"); return 1; }
    if (e == SYS_EBUSY) { printf("fwupdate: another update operation is running\n"); return 1; }
    if (e == SYS_ENODEV) { printf("fwupdate: no bootloader in LDROM\n"); return 1; }
    if (e == SYS_ENOEXEC) { printf("fwupdate: %s is not an APROM image\n", argv[i]); return 1; }
    if (e) return fail("fwupdate", argv[i], e);
    printf("staged; it is installed at the next boot through the bootloader\n");
    return 0;
}
