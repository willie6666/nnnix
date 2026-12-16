/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Small streaming tools: memory use does not grow with file size.
 *
 * A program's 1 KiB stack is also where the kernel runs its system calls: a
 * printf to a telnet terminal goes through vprintf, the tty and the W5500
 * driver on it, several hundred bytes. So the input and line buffers are
 * static, not locals: grep's 192-byte line on the stack once took a
 * "grep -v telnetd /proc/klog" (its error message) into the red zone and reset
 * the board. tests/host/test_textutil.py keeps the frames small. */
#include "../user/cmds.h"
#include "../lib/stdio.h"
#include "../lib/string.h"
#include "../lib/sys.h"

struct reader { int fd, pos, len; char buf[64]; };
static struct reader in;            /* one input at a time */
static char chunk[64];              /* head output, tail reads and low-memory ring */

static struct reader *reader(int fd)
{
    in.fd = fd; in.pos = in.len = 0;
    return &in;
}

static int get(struct reader *r)
{
    if (r->pos == r->len) {
        if (nn_interrupted()) return SYS_EINTR;
        int n = sys_read(r->fd, r->buf, sizeof r->buf);
        if (n <= 0) return n < 0 ? n : -1;
        r->pos = 0; r->len = n;
    }
    return (unsigned char)r->buf[r->pos++];
}

static int error(const char *cmd, const char *file, int e)
{
    fputs_fd(cmd, 2); fputs_fd(": ", 2);
    fputs_fd(file, 2); fputs_fd(": ", 2);
    fputs_fd(errstr(e), 2); fputs_fd("\n", 2);
    return 1;
}

static int write_all(const void *data, int n) { return nn_write_all(1, data, (size_t)n) < 0; }

static int space(int c) { return c == ' ' || (c >= '\t' && c <= '\r'); }

int cmd_wc(int argc, char **argv)
{
    int rc = 0;
    for (int i = argc > 1 ? 1 : 0; i < argc; ++i) {
        int fd = i ? sys_open(argv[i], O_RDONLY) : 0;
        if (fd < 0) { rc = error("wc", argv[i], fd); continue; }
        struct reader *r = reader(fd);
        uint32_t lines = 0, words = 0, bytes = 0;
        int c, word = 0;
        while ((c = get(r)) >= 0) {
            ++bytes;
            if (c == '\n') ++lines;
            if (!space(c) && !word) ++words;
            word = !space(c);
        }
        if (c < -1) rc = error("wc", i ? argv[i] : "stdin", c);
        else printf("%u %u %u%s%s\n", lines, words, bytes, i ? " " : "", i ? argv[i] : "");
        if (fd) sys_close(fd);
    }
    return rc;
}

static int count_arg(int argc, char **argv, uint32_t *count, int *first)
{
    *count = 10; *first = 1;
    if (argc <= 1 || strcmp(argv[1], "-n")) return 0;
    if (argc < 3 || !argv[2][0]) return 1;
    uint32_t n = 0;
    for (const char *p = argv[2]; *p; ++p) {
        if (*p < '0' || *p > '9' || n > (0xffffffffu - (uint32_t)(*p - '0')) / 10u) return 1;
        n = n * 10u + (uint32_t)(*p - '0');
    }
    *count = n; *first = 3;
    return 0;
}

static int head_fd(int fd, uint32_t lines)
{
    struct reader *r = reader(fd);
    char *out = chunk;
    int used = 0, c = -1;
    while (lines && (c = get(r)) >= 0) {
        out[used++] = (char)c;
        if (c == '\n') --lines;
        if (used == (int)sizeof chunk) { if (write_all(out, used)) return SYS_EIO; used = 0; }
    }
    if (write_all(out, used)) return SYS_EIO;
    return c < -1 ? c : 0;
}

/* The last lines of input that cannot seek (a pipe, the terminal): the
 * stream's last TAIL_RING bytes are kept (less if memory is tight),
 * starting at a whole line when the lines asked for do not all fit. */
#define TAIL_RING 2048u
#define TAIL_TRUNCATED 1

static int tail_stream(int fd, uint32_t lines)
{
    uint32_t size = TAIL_RING;
    char *ring = sys_alloc(size);
    if (!ring) ring = sys_alloc(size = 512u);
    if (!ring) { ring = chunk; size = sizeof chunk; }
    uint32_t mask = size - 1, total = 0;
    int e;
    for (;;) {
        if (nn_interrupted()) { e = SYS_EINTR; break; }
        uint32_t at = (total & mask), room = size - at;
        e = sys_read(fd, ring + at, room < 64u ? room : 64u);
        if (e <= 0) break;
        total += (uint32_t)e;
    }
    if (e < 0) goto done;
    uint32_t have = total < size ? total : size, first = total - have, start = first, newline = 0;
    for (uint32_t i = total; i-- > first;) {                 /* back over the lines asked for */
        if (ring[i & mask] != '\n' || i == total - 1) continue;
        if (!newline) newline = i + 1;
        if (!--lines) { start = i + 1; break; }
    }
    int truncated = lines && total > size;
    if (truncated && newline) {                  /* not all kept: from a whole line */
        for (uint32_t i = first; i < total; ++i)
            if (ring[i & mask] == '\n') { start = i + 1; break; }
    }
    for (uint32_t i = start; i < total && !e;) {             /* in up to two pieces */
        uint32_t at = i & mask, n = total - i < size - at ? total - i : size - at;
        if (write_all(ring + at, (int)n)) e = SYS_EIO;
        i += n;
    }
    if (!e && truncated) e = TAIL_TRUNCATED;
done:
    if (ring != chunk) sys_free(ring);
    return e;
}

static int tail_fd(int fd, uint32_t lines)
{
    if (!lines) return 0;
    int end = sys_lseek(fd, 0, SEEK_END);
    if (end < 0) return tail_stream(fd, lines);
    int at = end, start = 0;
    char *buf = chunk;
    while (at > 0 && !start) {
        if (nn_interrupted()) return SYS_EINTR;
        int n = at < (int)sizeof chunk ? at : (int)sizeof chunk;
        at -= n;
        int e = sys_lseek(fd, at, SEEK_SET);
        if (e < 0) return e;
        int got = 0;
        while (got < n) {
            e = sys_read(fd, buf + got, (size_t)(n - got));
            if (e <= 0) return e < 0 ? e : SYS_EIO;
            got += e;
        }
        for (int i = n - 1; i >= 0; --i)
            if (buf[i] == '\n' && at + i != end - 1 && !--lines) { start = at + i + 1; break; }
    }
    int e = sys_lseek(fd, start, SEEK_SET);
    if (e < 0) return e;
    while ((e = sys_read(fd, buf, sizeof chunk)) > 0) {
        if (write_all(buf, e)) return SYS_EIO;
        if (nn_interrupted()) return SYS_EINTR;
    }
    return e;
}

static int ends(int argc, char **argv, int tail)
{
    uint32_t n;
    int first;
    if (count_arg(argc, argv, &n, &first)) { printf("usage: %s [-n COUNT] [FILE...]\n", argv[0]); return 1; }
    int rc = 0;
    for (int i = first < argc ? first : 0; i < argc; ++i) {
        int fd = i ? sys_open(argv[i], O_RDONLY) : 0;
        if (fd < 0) { rc = error(argv[0], argv[i], fd); continue; }
        int e = tail ? tail_fd(fd, n) : head_fd(fd, n);
        if (fd) sys_close(fd);
        if (e == SYS_EINTR) return 130;
        if (e == TAIL_TRUNCATED) { fputs_fd("tail: output incomplete (pipe buffer limit)\n", 2); rc = 1; }
        else if (e < 0) rc = error(argv[0], i ? argv[i] : "stdin", e);
        if (!i) break;
    }
    return rc;
}

int cmd_head(int argc, char **argv)
{
    const char *name = argv[0];
    for (const char *p = name; *p; ++p) if (*p == '/') name = p + 1;
    return ends(argc, argv, !strcmp(name, "tail"));
}

static int contains(const char *line, int n, const char *pattern)
{
    int m = (int)strlen(pattern);
    for (int i = 0; i + m <= n; ++i) if (!memcmp(line + i, pattern, (size_t)m)) return 1;
    return 0;
}

/* A line and where it came from, printed as "[NAME:][NUMBER:]LINE". */
static int grep_print(const char *name, int numbered, uint32_t number, const char *line, int n)
{
    if (name) printf("%s:", name);
    if (numbered) printf("%u:", number);
    return write_all(line, n);
}

static char grep_line[192];         /* the longest line, with its newline */

static int grep_fd(int fd, const char *pattern, const char *name, int numbered, int invert, int *matched)
{
    struct reader *r = reader(fd);
    char *line = grep_line;
    uint32_t number = 1;
    int n = 0, c;
    for (;;) {
        c = get(r);
        if (c >= 0) {
            if (n == (int)sizeof grep_line) return SYS_ENAMETOOLONG;
            line[n++] = (char)c;
            if (c != '\n') continue;
        } else if (c < -1) return c;
        else if (!n) return 0;
        int text = c == '\n' ? n - 1 : n;
        if (contains(line, text, pattern) != invert) {
            *matched = 1;
            if (grep_print(name, numbered, number, line, n) || (c < 0 && write_all("\n", 1))) return SYS_EIO;
        }
        if (c < 0) return 0;
        ++number; n = 0;
    }
}

int cmd_grep(int argc, char **argv)
{
    int first = 1, numbered = 0, invert = 0, matched = 0, rc = 0;
    for (; first < argc && argv[first][0] == '-' && argv[first][1]; ++first) {
        if (!strcmp(argv[first], "--")) { ++first; break; }
        for (const char *o = argv[first] + 1; *o; ++o) {
            if (*o == 'n') numbered = 1;
            else if (*o == 'v') invert = 1;
            else first = argc;                    /* an unknown option: the usage */
        }
    }
    if (first >= argc) { printf("usage: grep [-nv] [--] TEXT [FILE...]\n"); return 2; }
    const char *pattern = argv[first++];
    for (int i = first < argc ? first : 0; i < argc; ++i) {
        int fd = i ? sys_open(argv[i], O_RDONLY) : 0;
        if (fd < 0) { error("grep", argv[i], fd); rc = 2; continue; }
        int e = grep_fd(fd, pattern, argc - first > 1 ? argv[i] : 0, numbered, invert, &matched);
        if (e < 0) { error("grep", i ? argv[i] : "stdin", e); rc = 2; }
        if (fd) sys_close(fd);
        if (!i) break;
    }
    return rc ? rc : !matched;
}

int cmd_hexdump(int argc, char **argv)
{
    if (argc > 2) { printf("usage: hexdump [FILE]\n"); return 1; }
    int fd = argc == 2 ? sys_open(argv[1], O_RDONLY) : 0;
    if (fd < 0) return error("hexdump", argv[1], fd);
    struct reader *r = reader(fd);
    uint32_t offset = 0;
    unsigned char bytes[16];
    int n = 0, c;
    do {
        c = get(r);
        if (c >= 0) bytes[n++] = (unsigned char)c;
        if (n && (n == 16 || c < 0)) {
            printf("%08x  ", offset);
            for (int i = 0; i < 16; ++i) {
                if (i < n) printf("%02x ", bytes[i]); else printf("   ");
            }
            printf(" |");
            for (int i = 0; i < n; ++i) printf("%c", bytes[i] >= 32 && bytes[i] < 127 ? bytes[i] : '.');
            printf("|\n");
            offset += (uint32_t)n; n = 0;
        }
    } while (c >= 0);
    if (fd) sys_close(fd);
    return c < -1 ? error("hexdump", argc == 2 ? argv[1] : "stdin", c) : 0;
}
