/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Run bin/textutil.c's commands (wc head tail grep hexdump) against host
 * files: "sim_textutil grep -n TEXT FILE" runs cmd_grep with the rest. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../lib/sys.h"

int cmd_wc(int argc, char **argv);
int cmd_head(int argc, char **argv);
int cmd_grep(int argc, char **argv);
int cmd_hexdump(int argc, char **argv);

static FILE *fds[8];
static union { long double align; unsigned char bytes[2048]; } heap;
static int heap_used, interrupt;
static int heap_limit = sizeof heap.bytes;

const char *errstr(int e)
{
    switch (e) {
    case SYS_ENOENT: return "no such file or directory";
    case SYS_ENAMETOOLONG: return "too long";
    case SYS_EIO: return "i/o error";
    default: return "error";
    }
}

int nn_interrupted(void) { return interrupt; }

intptr_t host_syscall(int n, intptr_t a, intptr_t b, intptr_t c)
{
    switch (n) {
    case SYS_OPEN:
        for (int i = 3; i < 8; ++i) if (!fds[i]) {
            fds[i] = fopen((const char *)a, "rb");
            return fds[i] ? i : SYS_ENOENT;
        }
        return SYS_EMFILE;
    case SYS_CLOSE:
        if (a < 3 || a >= 8 || !fds[a]) return SYS_EBADF;
        fclose(fds[a]);
        fds[a] = 0;
        return 0;
    case SYS_READ:
        if (a < 0 || a >= 8 || !fds[a]) return SYS_EBADF;
        return (intptr_t)fread((void *)b, 1, (size_t)c, fds[a]);
    case SYS_WRITE:
        if (a < 0 || a >= 8 || !fds[a]) return SYS_EBADF;
        return (intptr_t)fwrite((const void *)b, 1, (size_t)c, fds[a]);
    case SYS_LSEEK:
        if (a < 0 || a >= 8 || !fds[a]) return SYS_EBADF;
        if (fds[a] == stdin || fseek(fds[a], (long)b, (int)c)) return SYS_EINVAL;
        return ftell(fds[a]);
    case SYS_ALLOC:
        if (heap_used || a > heap_limit) return 0;
        heap_used = 1;
        return (intptr_t)heap.bytes;
    case SYS_FREE:
        if (a && (a != (intptr_t)heap.bytes || !heap_used)) abort();
        heap_used = 0;
        return 0;
    default: return SYS_ENOSYS;
    }
}

int main(int argc, char **argv)
{
    static const struct { const char *name; int (*run)(int, char **); } cmds[] = {
        { "wc", cmd_wc }, { "head", cmd_head }, { "tail", cmd_head }, { "grep", cmd_grep }, { "hexdump", cmd_hexdump },
    };
    fds[0] = stdin; fds[1] = stdout; fds[2] = stderr;
    interrupt = getenv("NN_TEST_INTERRUPT") != NULL;
    const char *limit = getenv("NN_TEST_ALLOC_LIMIT");
    if (limit) {
        long n = strtol(limit, NULL, 10);
        if (n < 0 || n > heap_limit) return 125;
        heap_limit = (int)n;
    }
    if (argc < 2) return 125;
    for (unsigned i = 0; i < sizeof cmds / sizeof cmds[0]; ++i) {
        const char *name = strrchr(argv[1], '/');
        if (strcmp(name ? name + 1 : argv[1], cmds[i].name)) continue;
        int rc = cmds[i].run(argc - 1, argv + 1);
        fflush(stdout);
        for (int fd = 3; fd < 8; ++fd) if (fds[fd]) { fprintf(stderr, "file descriptor leaked\n"); return 124; }
        if (heap_used) { fprintf(stderr, "allocation leaked\n"); return 124; }
        return rc;
    }
    return 125;
}
