/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "rescue.h"

#if (defined(NNNIX_COMPACT) && !defined(NNNIX_COMPACT_DIAG)) || defined(NNNIX_HOST)

/* An NXE shell calls firmware through veneers and may cold-load a child
 * from a nested syscall. That uses more stack than the built-in shell. */
unsigned shell_stack_size(void) { return NSH_NXE_STACK; }
#include "cmds.h"
#include "../kernel/exec.h"
#include "../kernel/klog.h"
#include "../lib/savefile.h"
#include "../lib/stdio.h"
#include "../lib/string.h"
#include "../lib/sys.h"

static volatile int boot_done;

int shell_boot_done(void) { return boot_done; }

void shell_boot(void *arg)
{
    (void)arg;
    int rc = 0, e = exec_shell(1, &rc);
    if (e < 0) kprintf("init: /bin/nsh unavailable (%d); skipping /etc/rc\n", e);
    else if (rc) kprintf("init: /etc/rc exit %d\n", rc);
    boot_done = 1;
}

/* Only asks: the kernel log (console) reports the address. Without /etc/rc the board
 * still has its built-in one, so HTTP recovery on a LAN needs this. */
static int rescue_dhcp(int argc, char **argv)
{
    (void)argc; (void)argv;
    struct nn_netcfg c;
    int e = sys_netcfg(&c, NN_NET_DHCP);
    if (e < 0) printf("dhcp: %s\n", errstr(e));
    return e < 0;
}

/* cp SOURCE FILE. Staged beside FILE and renamed over it, so a failed copy, a
 * directory on either side or SOURCE itself leaves what was there. */
static int rescue_cp(int argc, char **argv)
{
    if (argc != 3) { printf("usage: cp SOURCE FILE\n"); return 1; }
    char temp[NN_PATH_MAX];
    int in = sys_open(argv[1], O_RDONLY), e = in;
    if (in >= 0) {
        e = nn_save_open(argv[2], temp);
        if (e >= 0) e = nn_save_finish(e, argv[2], temp, nn_copy_fd(in, e));
        sys_close(in);
    }
    if (e < 0) printf("cp: %s\n", errstr(e));
    return e < 0;
}

/* What restoring /bin/nsh takes, no more: each command here is firmware the
 * NXE shell already has a copy of. */
static const struct {
    const char *name;
    int (*fn)(int, char **);
} commands[] = {
    { "ls", cmd_ls }, { "cp", rescue_cp }, { "rm", cmd_rm }, { "mkdir", cmd_mkdir },
    { "dhcp", rescue_dhcp }, { "service", cmd_service },
};

static void help(void)
{
    printf("Recovery commands: help exit");
    for (unsigned i = 0; i < sizeof commands / sizeof commands[0]; ++i)
        printf(" %s", commands[i].name);
    printf("\ncp /usb/NSH.NXE /bin/nsh, then log in again.\n");
}

static int space(char c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

static void rescue(void)
{
    char line[128], *argv[9];
    help();
    for (;;) {
        printf("rescue$ ");
        int n = sys_read(0, line, NN_READ_PROMPT | (sizeof line - 1));
        if (!n) return;
        if (n == SYS_EINTR) continue;
        if (n < 0) return;
        if (n >= (int)sizeof line - 1) { printf("rescue: line too long\n"); continue; }
        line[n] = 0;
        char *p = line;
        int argc = 0;
        while (*p) {
            while (space(*p)) ++p;
            if (!*p) break;
            if (argc == (int)(sizeof argv / sizeof argv[0]) - 1) break;
            argv[argc++] = p;
            while (*p && !space(*p)) ++p;
            if (*p) *p++ = 0;
        }
        if (*p) { printf("rescue: too many arguments\n"); continue; }
        if (!argc) continue;
        argv[argc] = 0;
        if (!strcmp(argv[0], "exit")) return;
        if (!strcmp(argv[0], "help")) { help(); continue; }
        unsigned i;
        for (i = 0; i < sizeof commands / sizeof commands[0]; ++i)
            if (!strcmp(argv[0], commands[i].name)) {
                commands[i].fn(argc, argv);
                break;
            }
        if (i == sizeof commands / sizeof commands[0]) printf("rescue: unknown command\n");
    }
}

void shell_session(void)
{
    int e = exec_shell(0, 0);
    if (e < 0) {
        printf("\n/bin/nsh unavailable: %s\n", errstr(e));
        rescue();
    }
}

#else
#include "nsh.h"

int shell_boot_done(void) { return nsh_boot_done(); }
void shell_boot(void *arg) { nsh_boot(arg); }
unsigned shell_stack_size(void) { return NSH_STACK; }
void shell_session(void) { nsh_main(); }
#endif
