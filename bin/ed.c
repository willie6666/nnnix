/* SPDX-License-Identifier: GPL-3.0-or-later */
/* ed: the shell command around the editor core (edcore.c). */
#include "../user/cmds.h"
#include "ed.h"
#include "../lib/stdio.h"
#include "../lib/string.h"
#include "../lib/sys.h"
#include "../lib/savefile.h"

#define LINE 128

struct session {
    struct ed ed;
    char in[LINE], line[LINE];
    uint16_t pos, len;
};

void ed_out(const char *s, uint32_t n) { nn_write_all(1, s, n); }
void *ed_alloc(uint32_t n) { return sys_alloc(n); }
void ed_release(void *p) { if (p) sys_free(p); }
int ed_grow(void *p, uint32_t n) { return sys_grow(p, n); }
int ed_open(const char *path, int write) { return sys_open(path, write ? O_WRONLY | O_CREAT | O_TRUNC : O_RDONLY); }
int ed_read(int fd, void *buf, uint32_t n) { return sys_read(fd, buf, n); }
int ed_save(const char *path, const void *buf, uint32_t n)
{
    char temp[NN_PATH_MAX];
    int fd = nn_save_open(path, temp);
    if (fd < 0) return 1;
    int e = nn_write_all(fd, buf, n);
    return nn_save_finish(fd, path, temp, e < 0 ? e : 0);
}
int ed_close(int fd) { return sys_close(fd); }

enum { INPUT_END = -1, INPUT_INTR = -2, INPUT_BAD = -3, INPUT_ERROR = -4 };

/* Consume the complete record before executing anything. A final line
 * without a newline is valid, but neither a NUL nor a truncated prefix is. */
static int next_line(struct session *s)
{
    int n = 0, bad = 0;
    for (;;) {
        if (s->pos == s->len) {
            int r = sys_read(0, s->in, sizeof s->in);
            if (r == SYS_EINTR) return INPUT_INTR;
            if (r < 0) return INPUT_ERROR;
            if (!r) { if (!n && !bad) return INPUT_END; break; }
            s->pos = 0;
            s->len = (uint16_t)r;
        }
        char c = s->in[s->pos++];
        if (c == '\n') break;
        if (c == '\r') continue;
        if (!c || n == LINE - 1) bad = 1;
        else s->line[n++] = c;
    }
    s->line[n] = 0;
    return bad ? INPUT_BAD : n;
}

int cmd_ed(int argc, char **argv)
{
    int silent = 0, i = 1;
    if (i < argc && !strcmp(argv[i], "-s")) { silent = 1; ++i; }
    if (argc - i > 1 || (i < argc && strlen(argv[i]) >= ED_PATH)) {
        printf("usage: ed [-s] [FILE]\n");
        return 1;
    }
    struct session *s = sys_alloc(sizeof *s);
    if (!s) { printf("ed: %s\n", errstr(SYS_ENOMEM)); return 1; }
    memset(s, 0, sizeof *s);
    ed_init(&s->ed, silent);
    if (i < argc) {
        strcpy(s->ed.file, argv[i]);
        int n = ed_load(&s->ed, argv[i], 0);
        s->ed.dirty = 0;
        if (n == SYS_ENOENT) { if (!silent) printf("%s: new file\n", argv[i]); }
        else if (n < 0) {
            /* Never offer a writable empty buffer for an unreadable file. */
            printf("? %s: %s\n", argv[i], errstr(n));
            ed_free_buffer(&s->ed);
            sys_free(s);
            return 1;
        }
        else if (!silent) printf("%d\n", n);
    }
    int ended = 0, bad_input = 0;
    for (;;) {
        if (!silent && s->ed.input_at < 0) sys_write(1, "*", 1);
        int n = next_line(s);
        if (n == INPUT_INTR) { printf("?\n"); continue; }
        if (n == INPUT_BAD) { printf("? invalid input line\n"); bad_input = 1; continue; }
        if (n == INPUT_ERROR) { printf("? input read error\n"); bad_input = 1; break; }
        if (n == INPUT_END) {
            if (s->ed.input_at >= 0) { ed_line(&s->ed, "."); continue; }
            if (!silent) printf("\n");
            if (ended++ || ed_line(&s->ed, "q") == ED_QUIT) break;
            continue;
        }
        if (ed_line(&s->ed, s->line) == ED_QUIT) break;
    }
    int rc = s->ed.dirty || bad_input;
    ed_free_buffer(&s->ed);
    sys_free(s);
    return rc;
}
