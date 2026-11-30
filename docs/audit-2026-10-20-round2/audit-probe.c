/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "nnnix.h"
#include "../../kernel/kmem.h"
#include "../../kernel/task.h"

static volatile int ready;
static int socket_fd;

static int grandchild(int argc, char **argv)
{
    (void)argc; (void)argv;
    for (;;) sys_sleep(100);
    return 0;
}

static int parent(int argc, char **argv)
{
    (void)argc; (void)argv;
    char *args[] = { "audit-gc", 0 };
    struct nn_spawn child = { grandchild, args, 1, -1, -1, 512 };
    return sys_spawn(&child) < 0 ? 1 : 0;
}

static int sender(int argc, char **argv)
{
    (void)argv;
    char block[256] = {0};
    ready = 1;
    for (;;) if (sys_write(argc ? 1 : socket_fd, block, sizeof block) < 0) break;
    return 0;
}

int main(int argc, char **argv)
{
    if (argc > 1 && argv[1][0] == 's') {
        /* SW_INT targets the task owning the game input or display. */
        if (sys_open("/dev/input", O_RDONLY | O_NONBLOCK) < 0) return 5;
        socket_fd = sys_socket(NN_SOCK_TCP);
        struct nn_sockaddr peer = { {198,18,0,1}, 24463 };
        if (socket_fd < 0 || sys_connect(socket_fd, &peer)) return 1;
        struct nn_sockinfo info;
        uint32_t start = sys_uptime();
        do {
            sys_sockinfo(socket_fd, &info);
            if (sys_uptime() - start > 3000) return 2;
            sys_sleep(5);
        } while (info.state != NN_SS_ESTABLISHED);
        if (argc > 2) {
            char *args[] = { "audit-send", 0 };
            struct nn_spawn child = { sender, args, 1, -1, socket_fd, 1536 };
            if (sys_spawn(&child) < 0) return 3;
            while (!ready) sys_sleep(5);
            sys_sleep(600);
            printf("audit: root leaving child\n");
            return 0;
        }
        printf("audit: sending\n");
        return sender(0, 0);
    }

    int ok = sys_chdir(0) == SYS_ENOENT && sys_chdir("") == SYS_ENOENT;
    ok &= sys_spawn(0) == SYS_EINVAL;
    struct nn_spawn bad = { grandchild, 0, 1, -1, -1, 512 };
    ok &= sys_spawn(&bad) == SYS_EINVAL;
    char *nil[] = {0}; bad.argv = nil;
    ok &= sys_spawn(&bad) == SYS_EINVAL;
    const char *paths[] = { "/dev/lcd", "/dev/input", "/dev/null", "/proc/version", "/proc/meminfo" };
    for (unsigned i = 0; i < sizeof paths / sizeof paths[0]; ++i)
        ok &= sys_open(paths[i], O_RDONLY | O_DIRECTORY) == SYS_ENOTDIR;
    ok &= sys_open("/dev/lcd", O_WRONLY | O_DIRECTORY) == SYS_ENOTDIR;
    int fd = sys_open("/dev/lcd", O_WRONLY);
    ok &= fd >= 0;
    if (fd >= 0) sys_close(fd);
    printf("audit: arguments=%s\n", ok ? "OK" : "FAIL");

    struct kmem_stats before, after;
    sys_meminfo(&before);
    char *args[] = { "audit-parent", 0 };
    struct nn_spawn child = { parent, args, 1, -1, -1, 768 };
    int pid = sys_spawn(&child);
    if (pid < 0) return 4;
    uint32_t start = sys_uptime();
    while (sys_uptime() - start < 1200) __asm volatile("");
    int descendants = 0;
    struct task_info ti[2];
    for (int skip = 0, n; (n = sys_ps(ti, 2, skip)) > 0; skip += n)
        for (int i = 0; i < n; ++i) if (!strcmp(ti[i].name, "audit-gc")) ++descendants;
    int code = -1;
    ok &= sys_wait(pid, &code, NN_FOREVER) == pid && code == 0;
    sys_meminfo(&after);
    ok &= descendants == 0 && after.free == before.free;
    printf("audit: busy reaping=%s descendants=%d heap=%u/%u\n", ok ? "OK" : "FAIL", descendants, before.free, after.free);
    return ok ? 0 : 1;
}
