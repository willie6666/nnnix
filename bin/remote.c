/* SPDX-License-Identifier: GPL-3.0-or-later */
/* remote: the board as a small screen and keyboard for a computer.
 *   remote [-v] IP PORT | remote [-v] -i
 * Connects to the computer at IP:PORT, shows the NNV stream
 * that arrives on the LCD as it comes (tools/nnscreen.py: the computer's
 * screen), and sends the keyboard, mouse and keypad back on the same
 * connection (/dev/input events, 8 bytes each, for tools/nninput.py):
 *
 *   computer: python3 tools/nnremote.py 1234
 *
 * Frames show when they have come, whatever time per frame the header gives;
 * sound records are skipped. While it runs the keyboard types nothing into the
 * console; the board's SW_INT button ends it (Ctrl-C too, from a telnet
 * session), and it ends when the computer closes the connection. -v prints
 * the frames shown, the bytes received and the events sent at the end.
 *
 * One task: the socket is read and /dev/input polled in the same loop, and the
 * stream is decoded a piece at a time into the one frame (about 1.2 KiB of
 * RAM besides the stack). */
#include "../user/cmds.h"
#include "../lib/stdio.h"
#include "../lib/string.h"
#include "../lib/sys.h"
#include "../lib/nnv.h"

#define CONNECT_MS 10000u
#define BUF 128u                             /* one socket read */

enum { HEADER, RECORD, DATA };

struct remote {
    uint8_t frame[NNV_FRAME];
    uint8_t buf[BUF];
    uint8_t head[NNV_HEADER];                /* the stream's header, then each record's */
    uint8_t stage, kind;
    uint16_t got, pos;                       /* got: of head; pos: in a raw frame */
    uint32_t left;                           /* of the record's data */
    struct nnv_dec dec;
    int lcd;
    uint32_t frames, bytes, events;
};

enum { BAD_STREAM = -1, BAD_LCD = -2 };

/* The record has all its data: show the frame it made. 0, BAD_STREAM if
 * damaged, or BAD_LCD when the display took no frame. */
static int record_end(struct remote *r)
{
    r->stage = RECORD;
    if (r->kind == NNV_DELTA && nnv_end(&r->dec)) return BAD_STREAM;
    if (r->kind != NNV_RAW && r->kind != NNV_DELTA) return 0;
    if (sys_write(r->lcd, r->frame, NNV_FRAME) != (int)NNV_FRAME) return BAD_LCD;
    r->frames++;
    return 0;
}

/* n more bytes of the stream: 0, BAD_STREAM when it is not NNV or damaged,
 * or BAD_LCD. */
static int feed(struct remote *r, const uint8_t *p, uint32_t n)
{
    while (n) {
        if (r->stage != DATA) {
            uint32_t want = r->stage == HEADER ? NNV_HEADER : NNV_RECORD;
            uint32_t k = want - r->got < n ? want - r->got : n;
            memcpy(r->head + r->got, p, k);
            r->got = (uint16_t)(r->got + k);
            p += k;
            n -= k;
            if (r->got < want) continue;
            r->got = 0;
            if (r->stage == HEADER) {
                struct nnv_info info;
                if (nnv_header(r->head, &info)) return BAD_STREAM;
                r->stage = RECORD;
                continue;
            }
            r->kind = r->head[0];
            r->left = nnv_u16(r->head + 1);
            if (r->kind == NNV_RAW && r->left != NNV_FRAME) return BAD_STREAM;
            nnv_start(&r->dec);
            r->pos = 0;
            r->stage = DATA;
            int e = r->left ? 0 : record_end(r);
            if (e) return e;
            continue;
        }
        uint32_t k = r->left < n ? r->left : n;
        if (r->kind == NNV_RAW) {
            memcpy(r->frame + r->pos, p, k);
            r->pos = (uint16_t)(r->pos + k);
        } else if (r->kind == NNV_DELTA && nnv_feed(&r->dec, r->frame, p, k)) {
            return BAD_STREAM;
        }
        p += k;
        n -= k;
        r->left -= k;
        int e = r->left ? 0 : record_end(r);
        if (e) return e;
    }
    return 0;
}

/* The computer closed: fine between records, cut short anywhere else (R54). */
static int stream_end(struct remote *r)
{
    if (r->stage == RECORD && !r->got) return 0;
    printf("remote: the stream was cut short%s\n", r->stage == HEADER ? " (before its header)" : "");
    return 1;
}

/* Events waiting in /dev/input go to the computer: 0, an exit status, or -1
 * when the computer has closed the connection (the stream says how it ended).
 * Taken away from it (SW_INT ends this program), it is ended anyway. */
static int send_events(struct remote *r, int input, int fd)
{
    struct nn_input_event ev[4];
    int n = sys_read(input, ev, sizeof ev);
    if (n == SYS_EAGAIN) return 0;
    if (n == 0) return 130;
    if (n < 0) { printf("remote: /dev/input: %s\n", errstr(n)); return 1; }
    int w = sys_write(fd, ev, (size_t)n);
    if (w != n) {
        struct nn_sockinfo i;
        if (!sys_sockinfo(fd, &i) && i.state != NN_SS_ESTABLISHED) return -1;   /* closed: see the stream */
        printf("remote: sending the input failed: %s\n", errstr(w < 0 ? w : SYS_EIO));
        return 1;
    }
    r->events += (uint32_t)n / sizeof ev[0];
    return 0;
}

static int show(struct remote *r, int fd, int input)
{
    for (;;) {
        int rc = send_events(r, input, fd);
        if (rc > 0) return rc;
        if (rc < 0) return stream_end(r);
        struct nn_sockinfo i;
        if (sys_sockinfo(fd, &i)) return 1;
        if (i.rx) {
            int n = sys_read(fd, r->buf, sizeof r->buf);
            if (n < 0) { printf("remote: %s\n", errstr(n)); return 1; }
            if (n == 0) return stream_end(r);
            r->bytes += (uint32_t)n;
            int e = feed(r, r->buf, (uint32_t)n);
            if (e == BAD_LCD) { printf("remote: /dev/lcd took no frame\n"); return 1; }
            if (e) {
                printf("remote: %s\n", r->frames || r->stage != HEADER ? "damaged stream" : "not an NNV stream");
                return 1;
            }
            continue;
        }
        if (i.state != NN_SS_ESTABLISHED) return stream_end(r);   /* the computer closed */
        if (nn_interrupted()) return 130;
        sys_sleep(10);
    }
}

static int run(struct remote *r, const struct nn_sockaddr *addr, int verbose)
{
    int fd = sys_socket(NN_SOCK_TCP);
    if (fd < 0) { printf("remote: %s\n", errstr(fd)); return 1; }
    int rc = 1, e = sys_connect(fd, addr), input = -1;
    if (e) { printf("remote: connect: %s\n", errstr(e)); goto out; }
    printf("remote: connecting to %u.%u.%u.%u:%u\n",
           addr->ip[0], addr->ip[1], addr->ip[2], addr->ip[3], addr->port);
    struct nn_sockinfo i;
    for (uint32_t start = sys_uptime();;) {
        e = sys_sockinfo(fd, &i);
        if (e) { printf("remote: socket: %s\n", errstr(e)); goto out; }
        if (i.state == NN_SS_ESTABLISHED || i.state == NN_SS_CLOSE_WAIT) break;
        if (i.state == NN_SS_CLOSED || sys_uptime() - start >= CONNECT_MS) {
            printf("remote: connection refused or timed out\n");
            goto out;
        }
        if (nn_interrupted()) { rc = 130; goto out; }
        sys_sleep(20);
    }
    r->lcd = sys_open("/dev/lcd", O_WRONLY);
    if (r->lcd < 0) { printf("remote: /dev/lcd: %s\n", errstr(r->lcd)); goto out; }
    input = sys_open("/dev/input", O_RDONLY | O_NONBLOCK);
    if (input < 0) { printf("remote: /dev/input: %s\n", errstr(input)); goto out; }
    printf("remote: connected; SW_INT ends\n");
    uint32_t start = sys_uptime();
    rc = show(r, fd, input);
    uint32_t took = sys_uptime() - start;
    sys_close(input);
    input = -1;
    sys_close(r->lcd);                               /* the console text comes back */
    r->lcd = -1;
    if (verbose)
        printf("remote: %u frames, %u bytes in %u.%03u s, %u events sent\n", r->frames, r->bytes,
               took / 1000u, took % 1000u, r->events);
out:
    if (input >= 0) sys_close(input);
    if (r->lcd >= 0) sys_close(r->lcd);
    sys_close(fd);
    return rc;
}

/* Numeric IPv4 only, as for nc; reject incomplete addresses and overflow. */
static int parse_ip(const char *s, uint8_t ip[4])
{
    for (int i = 0; i < 4; ++i) {
        unsigned v = 0, digits = 0;
        while (*s >= '0' && *s <= '9' && digits < 3) {
            v = v * 10u + (unsigned)(*s++ - '0');
            ++digits;
        }
        if (!digits || v > 255 || *s != (i < 3 ? '.' : 0)) return -1;
        ip[i] = (uint8_t)v;
        if (i < 3) ++s;
    }
    return 0;
}

static unsigned parse_port(const char *s)
{
    unsigned port = 0;
    for (; *s >= '0' && *s <= '9' && port < 65536u; ++s)
        port = port * 10u + (unsigned)(*s - '0');
    return *s || port > 65535u ? 0 : port;
}

/* Textinput writes a single NUL-terminated result and uses exit 1 for cancel.
 * Do not hold any remote resources while the chooser owns the display. */
static int prompt(char *mode, char *label, char *buf, unsigned cap)
{
    int fds[2], status = 0;
    int e = sys_pipe(fds);
    if (e < 0) return e;
    char *argv[] = { "textinput", mode, "-l", label, 0 };
    struct nn_exec req = { "/bin/textinput", argv, 4, -1, fds[1] };
    int pid = sys_exec(&req);
    sys_close(fds[1]);
    if (pid < 0) { sys_close(fds[0]); return pid; }
    unsigned got = 0;
    while (got < cap) {
        e = sys_read(fds[0], buf + got, cap - got);
        if (e <= 0) break;
        got += (unsigned)e;
    }
    if (got == cap) {
        char extra;
        e = sys_read(fds[0], &extra, 1);
        if (e > 0) e = SYS_EINVAL;
    }
    sys_close(fds[0]);
    int waited = sys_wait(pid, &status, NN_FOREVER);
    if (waited < 0) return waited;
    if (e < 0) return e;
    if (status == 1 || status == 130) return 0;
    return !status && got && buf[got - 1] == 0 && strlen(buf) == got - 1 ? 1 : SYS_EIO;
}

static int interactive_addr(struct nn_sockaddr *addr)
{
    char value[16];
    int e = prompt("-i", "Remote IPv4", value, sizeof value);
    if (e <= 0) return e;
    if (parse_ip(value, addr->ip)) return SYS_EINVAL;
    e = prompt("-n", "Remote port", value, sizeof value);
    if (e <= 0) return e;
    addr->port = (uint16_t)parse_port(value);
    return addr->port ? 1 : SYS_EINVAL;
}

int cmd_remote(int argc, char **argv)
{
    int verbose = 0, interactive = 0, count = 0, bad = 0;
    const char *args[2];
    struct nn_sockaddr addr = { .port = 0 };
    for (int i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "-v")) { verbose = 1; continue; }
        if (!strcmp(argv[i], "-i")) { interactive = 1; continue; }
        if (count == 2) { bad = 1; break; }
        args[count++] = argv[i];
    }
    if (interactive && !count && !bad) {
        int e = interactive_addr(&addr);
        if (!e) return 130;
        if (e < 0) {
            if (e == SYS_EINVAL) printf("remote: use a valid IPv4 address and a port from 1 to 65535\n");
            else printf("remote: text input: %s (requires /bin/textinput)\n", errstr(e));
            return 1;
        }
    } else {
        if (count == 2) {
            bad |= parse_ip(args[0], addr.ip) != 0;
            addr.port = (uint16_t)parse_port(args[1]);
        }
        if (bad || interactive || count != 2 || !addr.port) {
            printf("usage: remote [-v] IP PORT | remote [-v] -i   (computer: python3 tools/nnremote.py PORT)\n");
            return 2;
        }
    }
    struct remote *r = sys_alloc(sizeof *r);
    if (!r) { printf("remote: %s\n", errstr(SYS_ENOMEM)); return 1; }
    memset(r, 0, sizeof *r);
    r->lcd = -1;
    (void)nn_interrupted();
    int rc = run(r, &addr, verbose);
    sys_free(r);
    return rc;
}
