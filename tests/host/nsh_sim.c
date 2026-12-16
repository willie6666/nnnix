/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Run the actual shell/parser/control flow against host files and a virtual
 * clock. No MCU drivers or extra command tasks are needed for these tests. */
#define _POSIX_C_SOURCE 200809L
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "../../lib/sys.h"
#include "../../user/nsh.h"
#include "../../user/cmds.h"

static union { long double align; unsigned char bytes[2048]; } heap[64];
static unsigned char used[64];
static FILE *fds[8];
static DIR *dirs[8];
static const char *fs_root;
static uint32_t now, interrupt_at;
static int fail_seek, fail_rewind, fail_close, no_buffer, interrupt_read, fail_finish_move;
static int read_interrupted;
static const char *boot_path;
static const char *lcd_frames;
static FILE *lcd_file;
static int lcd_busy, lcd_fail_write, lcd_fail_seek, lcd_short_write;
static int launch_result = SYS_ENOSYS;
static int model_children, child_status, trace_exec, next_pid = 10;
static int fail_exec_at, exec_calls;
static int native_sum, sum_pid, sum_status;
static FILE *redirected;

static void drop(int fd)
{
    if (dirs[fd]) { closedir(dirs[fd]); dirs[fd] = NULL; return; }
    FILE *f = fds[fd];
    fds[fd] = 0;
    if (!f || f == stdin || f == stdout || f == stderr) return;
    for (int i = 0; i < 8; ++i) if (fds[i] == f) return;
    if (f == lcd_file) {
        if (lcd_frames) {
            unsigned char frame[1024] = { 0 };
            rewind(f);
            fread(frame, 1, sizeof frame, f);
            FILE *out = fopen(lcd_frames, "ab");
            if (!out || fwrite(frame, 1, sizeof frame, out) != sizeof frame) abort();
            fclose(out);
        }
        lcd_file = 0;
    }
    fclose(f);
}

/* Mount only the paths the tests model; never resolve a target program or
 * help topic out of the host's /bin or /usr. */
static const char *host_path(const char *path, char *mapped, size_t size)
{
    if (!strcmp(path, "/bin") || !strncmp(path, "/bin/", sizeof "/bin/" - 1) ||
        !strncmp(path, "/usr/share/help/", sizeof "/usr/share/help/" - 1)) {
        if (!fs_root || snprintf(mapped, size, "%s%s", fs_root, path) >= (int)size) return NULL;
        return mapped;
    }
    return path;
}

intptr_t host_syscall(int n, intptr_t a, intptr_t b, intptr_t c)
{
    switch (n) {
    /* Model descriptors and exit status, not execution of ARM machine code. */
    case SYS_PIPE: {
        if (!model_children) return SYS_ENOSYS;
        int *pipe = (int *)a, count = 0;
        for (int i = 3; i < 8 && count < 2; ++i) if (!fds[i] && !dirs[i]) pipe[count++] = i;
        if (count != 2) return SYS_EMFILE;
        fds[pipe[0]] = fds[pipe[1]] = tmpfile();
        if (!fds[pipe[0]]) abort();
        return 0;
    }
    case SYS_SPAWN:
        return model_children ? ++next_pid : SYS_ENOSYS;
    case SYS_EXEC: {
        if (!model_children) return SYS_ENOSYS;
        const struct nn_exec *req = (const struct nn_exec *)a;
        if (++exec_calls == fail_exec_at) return SYS_ENOMEM;
        int loader = (int)host_syscall(SYS_OPEN, (intptr_t)req->path, O_RDONLY, 0);
        if (loader < 0) return loader;
        drop(loader);
        if (trace_exec) {
            printf("exec: <%s>", req->path);
            for (int i = 0; i < req->argc; ++i) printf(" <%s>", req->argv[i]);
            printf("\n");
        }
        if (native_sum && !strcmp(req->path, "/bin/sum")) {
            /* Run the shared C body synchronously for its IO/interrupt
             * regression. No NXE loader, separate task, or fd inheritance. */
            if (req->fd_in != -1 || req->fd_out != -1) abort();
            sum_status = cmd_sum(req->argc, req->argv);
            return sum_pid = ++next_pid;
        }
        if (req->fd_out >= 0) {
            redirected = fds[req->fd_out];
            if (!redirected) abort();
            fputs("child", redirected);
        }
        return ++next_pid;
    }
    case SYS_WAIT:
        if (!model_children) return SYS_ENOSYS;
        if (fail_exec_at) printf("wait: %d\n", (int)a);
        *(int *)b = a == sum_pid ? sum_status : child_status;
        return a;
    case SYS_KILL:
        if (!model_children) return SYS_ENOSYS;
        if (fail_exec_at) printf("kill: %d\n", (int)a);
        return 0;
    case SYS_LAUNCH: {
        const struct nn_exec *req = (const struct nn_exec *)a;
        if (req->fd_in != -1 || req->fd_out != -1 || req->argc < 1) abort();
        printf("handoff:");
        for (int i = 0; i < req->argc; ++i) printf(" <%s>", req->argv[i]);
        printf("\n");
        return launch_result;
    }
    case SYS_ALLOC:
        if (no_buffer && a == 64) return 0;
        if (a > 2048) abort();
        for (unsigned i = 0; i < 64; ++i) if (!used[i]) { used[i] = 1; return (intptr_t)heap[i].bytes; }
        return 0;
    case SYS_FREE:
        if (!a) return 0;
        for (unsigned i = 0; i < 64; ++i) if ((intptr_t)heap[i].bytes == a && used[i]) { used[i] = 0; return 0; }
        abort();
    case SYS_GETPID: return getpid();
    case SYS_GETCWD: return getcwd((char *)a, (size_t)b) ? (intptr_t)strlen((const char *)a) : SYS_ENAMETOOLONG;
    case SYS_FILEGUARD: {
        struct nn_stat st;
        int e = (int)host_syscall(SYS_STAT, a, (intptr_t)&st, 0);
        if (e) return e;
        *(struct nn_fileguard *)b = (struct nn_fileguard){ .size = st.size };
        return 0;
    }
    case SYS_FINISH_MOVE: {
        const struct nn_moveguards *g = (const struct nn_moveguards *)c;
        struct nn_stat from, to;
        if (fail_finish_move ||
            host_syscall(SYS_STAT, a, (intptr_t)&from, 0) ||
            host_syscall(SYS_STAT, b, (intptr_t)&to, 0) ||
            from.size != g->from.size || to.size != g->to.size)
            return SYS_EBUSY;
        return host_syscall(SYS_UNLINK, a, 0, 0);
    }
    case SYS_MKDIR: return mkdir((const char *)a, 0700) ? SYS_EIO : 0;
    case SYS_UNLINK: return remove((const char *)a) ? SYS_EIO : 0;
    case SYS_RENAME: {
        const char *src = (const char *)a, *name = strrchr(src, '/');
        /* The simulation models direct mv as a cross-volume copy. Staging
         * commits use the local filesystem's actual atomic rename. */
        if (strncmp(name ? name + 1 : src, ".nn", 3)) return SYS_EXDEV;
        return rename(src, (const char *)b) ? SYS_EIO : 0;
    }
    case SYS_OPEN: {
        char mapped[1024];
        const char *path = host_path((const char *)a, mapped, sizeof mapped);
        if (!path) return SYS_ENOENT;
        a = (intptr_t)path;
        if (boot_path && !strcmp((const char *)a, "/etc/rc")) a = (intptr_t)boot_path;
        if (!strcmp((const char *)a, "/dev/lcd")) {
            if (lcd_busy || lcd_file) return SYS_EBUSY;
            for (int i = 3; i < 8; ++i) if (!fds[i] && !dirs[i]) {
                lcd_file = fds[i] = tmpfile();
                return lcd_file ? i : SYS_EIO;
            }
            return SYS_EMFILE;
        }
        for (int i = 3; i < 8; ++i) if (!fds[i] && !dirs[i]) {
            if (!strcmp((const char *)a, "/dev/tty")) { fds[i] = stdin; return i; }
            if (b & O_DIRECTORY) { dirs[i] = opendir((const char *)a); return dirs[i] ? i : SYS_ENOENT; }
            if (b & O_EXCL && access((const char *)a, F_OK) == 0) return SYS_EEXIST;
            fds[i] = fopen((const char *)a, (b & O_WRONLY) ? (b & O_APPEND ? "ab" : "wb") : "rb");
            return fds[i] ? i : SYS_ENOENT;
        }
        return SYS_EMFILE;
    }
    case SYS_CLOSE:
        if (a < 0 || a >= 8 || (!fds[a] && !dirs[a])) return SYS_EBADF;
        if (a < 3 && fds[a] == (a == 0 ? stdin : a == 1 ? stdout : stderr)) return SYS_EBADF;
        if (fds[a] == redirected) {
            redirected = 0;
            drop((int)a);
            return fail_close ? SYS_EIO : 0;
        }
        drop((int)a);
        if (a < 3) fds[a] = a == 0 ? stdin : a == 1 ? stdout : stderr;
        return a == 1 && fail_close ? SYS_EIO : 0;
    case SYS_DUP2:
        if (b < 0 || b > 2 || (a >= 0 && (a >= 8 || !fds[a]))) return SYS_EBADF;
        drop((int)b);
        fds[b] = a < 0 ? (b == 0 ? stdin : b == 1 ? stdout : stderr) : fds[a];
        return (int)b;
    case SYS_READ:
        c &= ~NN_READ_PROMPT;
        if (a < 0 || a >= 8 || !fds[a]) return SYS_EBADF;
        if (fds[a] == stdin) {
            if (!fgets((char *)b, (int)c + 1, stdin)) return 0;
            if (strchr((char *)b, 0x03)) return SYS_EINTR;
            if (strchr((char *)b, 0x04)) return 0;
            return (intptr_t)strlen((char *)b);
        }
        if (interrupt_read && !read_interrupted && ftell(fds[a]) >= 128 && c == 128) {
            read_interrupted = 1;
            interrupt_at = now ? now : 1;
            if (!now) now = 1;
        }
        size_t got = fread((void *)b, 1, (size_t)c, fds[a]);
        return got ? (intptr_t)got : ferror(fds[a]) ? SYS_EIO : 0;
    case SYS_WRITE:
        if (a < 0 || a >= 8 || !fds[a]) return SYS_EBADF;
        if (fds[a] == lcd_file) {
            if (lcd_fail_write) return SYS_EIO;
            if (lcd_short_write && c > 3) c = 3;
        }
        return (intptr_t)fwrite((const void *)b, 1, (size_t)c, fds[a]);
    case SYS_LSEEK:
        if (fail_seek && c == SEEK_SET) return SYS_EIO;
        if (fail_rewind && c == SEEK_CUR && b < 0) { --fail_rewind; return SYS_EIO; }
        if (fds[a] == lcd_file && lcd_fail_seek) return SYS_EIO;
        if (fseek(fds[a], (long)b, (int)c)) return SYS_EIO;
        return ftell(fds[a]);
    case SYS_STAT: {
        char mapped[1024];
        const char *path = host_path((const char *)a, mapped, sizeof mapped);
        struct stat st;
        if (!path || stat(path, &st)) return SYS_ENOENT;
        struct nn_stat *out = (struct nn_stat *)b;
        out->size = (uint32_t)st.st_size;
        out->type = S_ISDIR(st.st_mode) ? NN_TYPE_DIR : S_ISREG(st.st_mode) ? NN_TYPE_FILE : NN_TYPE_DEV;
        return 0;
    }
    case SYS_SLEEP: now += (uint32_t)a; return 0;
    case SYS_UPTIME: return now;
    case SYS_TTYINTR:
        if (interrupt_at && now >= interrupt_at) { interrupt_at = 0; return 1; }
        return 0;
    case SYS_UNAME: strcpy((char *)a, "nnnix host simulation"); return 0;
    case SYS_PS: return 0;
    case SYS_READDIR: {
        if (a < 0 || a >= 8 || !dirs[a]) return SYS_EBADF;
        struct dirent *entry;
        while ((entry = readdir(dirs[a]))) {
            struct stat st;
            size_t n = strlen(entry->d_name);
            if (n >= NN_NAME_MAX || fstatat(dirfd(dirs[a]), entry->d_name, &st, 0)) continue;
            struct nn_dirent *d = (struct nn_dirent *)b;
            memcpy(d->name, entry->d_name, n + 1);
            d->size = (uint32_t)st.st_size;
            d->type = S_ISREG(st.st_mode) ? NN_TYPE_FILE : NN_TYPE_DIR;
            return 1;
        }
        return 0;
    }
    default: return SYS_ENOSYS;
    }
}

#define STUB(name) int cmd_##name(int argc, char **argv) { (void)argc; (void)argv; return 1; }
STUB(date) STUB(ifconfig)
STUB(dhcp) STUB(service) STUB(netstat) STUB(nc) STUB(ntpdate) STUB(sysctl)

int cmd_nsh(int argc, char **argv);

int main(int argc, char **argv)
{
    int nxe = 0, status = 0;
    for (int i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "--nxe")) nxe = 1;
        else if (!strcmp(argv[i], "--children")) model_children = 1;
        else if (!strcmp(argv[i], "--trace-exec")) trace_exec = 1;
        else if (!strcmp(argv[i], "--oom-second-exec")) fail_exec_at = 2;
        else if (!strcmp(argv[i], "--native-sum")) native_sum = 1;
        else if (!strcmp(argv[i], "--child-error")) child_status = 1;
        else if (!strcmp(argv[i], "--launch-ok")) launch_result = 23;
        else if (!strcmp(argv[i], "--launch-queued")) launch_result = 0;
        else if (!strcmp(argv[i], "--launch-oom")) launch_result = SYS_ENOMEM;
        else if (!strcmp(argv[i], "--launch-busy")) launch_result = SYS_EBUSY;
        else if (!strcmp(argv[i], "--boot") && i + 1 < argc) boot_path = argv[++i];
        else if (!strcmp(argv[i], "--fs-root") && i + 1 < argc) fs_root = argv[++i];
        else if (!strcmp(argv[i], "--fail-seek")) fail_seek = 1;
        else if (!strcmp(argv[i], "--fail-rewind")) fail_rewind = 1;
        else if (!strcmp(argv[i], "--fail-close")) fail_close = 1;
        else if (!strcmp(argv[i], "--fail-finish-move")) fail_finish_move = 1;
        else if (!strcmp(argv[i], "--no-buffer")) no_buffer = 1;
        else if (!strcmp(argv[i], "--interrupt-read")) interrupt_read = 1;
        else if (!strcmp(argv[i], "--lcd-frames") && i + 1 < argc) lcd_frames = argv[++i];
        else if (!strcmp(argv[i], "--lcd-busy")) lcd_busy = 1;
        else if (!strcmp(argv[i], "--lcd-fail-write")) lcd_fail_write = 1;
        else if (!strcmp(argv[i], "--lcd-fail-seek")) lcd_fail_seek = 1;
        else if (!strcmp(argv[i], "--lcd-short-write")) lcd_short_write = 1;
        else interrupt_at = (uint32_t)strtoul(argv[i], 0, 10);
    }
    fds[0] = stdin; fds[1] = stdout; fds[2] = stderr;
    if (nxe) {
        char *args[] = { "nsh", "--boot", 0 };
        status = cmd_nsh(boot_path ? 2 : 1, args);
    } else if (boot_path) {
        nsh_boot(0);
        if (!nsh_boot_done()) return 1;
    } else nsh_main();
    for (unsigned i = 0; i < 64; ++i) if (used[i]) { fprintf(stderr, "allocation leaked\n"); return 1; }
    for (int i = 3; i < 8; ++i) if (fds[i] || dirs[i]) { fprintf(stderr, "file descriptor leaked\n"); return 1; }
    return status;
}
