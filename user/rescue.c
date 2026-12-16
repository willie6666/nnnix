/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "rescue.h"

#if (defined(NNNIX_COMPACT) && !defined(NNNIX_COMPACT_DIAG)) || defined(NNNIX_HOST)

/* An NXE shell calls firmware through veneers and may cold-load a child
 * from a nested syscall. That uses more stack than the built-in shell. */
unsigned shell_stack_size(void) { return NSH_NXE_STACK; }
#include "cmds.h"
#include "../kernel/exec.h"
#include "../kernel/klog.h"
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

static const struct {
    const char *name;
    int (*fn)(int, char **);
} commands[] = {
    { "ls", cmd_ls }, { "cat", cmd_cat }, { "cp", cmd_cp }, { "mv", cmd_mv },
    { "rm", cmd_rm }, { "mkdir", cmd_mkdir }, { "rmdir", cmd_rmdir },
    { "touch", cmd_touch }, { "pwd", cmd_pwd }, { "cd", cmd_cd }, { "df", cmd_df },
    { "ifconfig", cmd_ifconfig }, { "dhcp", cmd_dhcp }, { "service", cmd_service },
};

static void help(void)
{
    printf("Recovery commands: help exit");
    for (unsigned i = 0; i < sizeof commands / sizeof commands[0]; ++i)
        printf(" %s", commands[i].name);
    printf("\nRestore /bin/nsh (e.g. cp /usb/NSH.NXE /bin/nsh), then log in again.\n");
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
