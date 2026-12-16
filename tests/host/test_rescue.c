/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "../../user/rescue.h"
#include "../../lib/sys.h"
#include "check.h"
#include <stdarg.h>
#include <string.h>

static int runner_result, program_status, boot, runs, calls, line;
static const char *const input[] = {
    "  cp\t/usb/NSH.NXE /bin/nsh\r\n", " dhcp\n",
    "touch a b c d e f g h\r\n", "quit\n", "exit\r\n"
};

int exec_shell(int for_boot, int *status)
{
    ++runs;
    boot = for_boot;
    if (status && !runner_result) *status = program_status;
    return runner_result;
}

intptr_t host_syscall(int op, intptr_t a, intptr_t b, intptr_t c)
{
    CHECK_EQ_INT(op, SYS_READ);
    CHECK_EQ_INT(a, 0);
    CHECK((uint32_t)c & NN_READ_PROMPT);
    if (!line++) return SYS_EINTR;
    if ((unsigned)line > 1 + sizeof input / sizeof input[0]) return 0;
    const char *s = input[line - 2];
    memcpy((void *)b, s, strlen(s));
    return (intptr_t)strlen(s);
}

void kprintf(const char *fmt, ...) { (void)fmt; }
const char *errstr(int e) { (void)e; return "test failure"; }

int cmd_cp(int argc, char **argv)
{
    CHECK_EQ_INT(argc, 3);
    CHECK(!strcmp(argv[1], "/usb/NSH.NXE"));
    CHECK(!strcmp(argv[2], "/bin/nsh"));
    CHECK(!argv[3]);
    ++calls;
    return 0;
}
int cmd_dhcp(int argc, char **argv)
{
    CHECK_EQ_INT(argc, 1);
    CHECK(!strcmp(argv[0], "dhcp"));
    ++calls;
    return 0;
}

#define UNUSED_CMD(n) int cmd_##n(int argc, char **argv) \
    { (void)argc; (void)argv; CHECK(0); return 1; }
UNUSED_CMD(ls)
UNUSED_CMD(cat)
UNUSED_CMD(mv)
UNUSED_CMD(rm)
UNUSED_CMD(mkdir)
UNUSED_CMD(rmdir)
UNUSED_CMD(touch)
UNUSED_CMD(pwd)
UNUSED_CMD(cd)
UNUSED_CMD(df)
UNUSED_CMD(ifconfig)
UNUSED_CMD(service)

int main(void)
{
    CHECK_EQ_INT(shell_boot_done(), 0);
    runner_result = SYS_ENOENT;
    shell_boot(0);
    CHECK_EQ_INT(boot, 1);
    CHECK_EQ_INT(shell_boot_done(), 1);
    CHECK_EQ_INT(line, 0);

    runner_result = 0;
    shell_boot(0);
    CHECK_EQ_INT(boot, 1);
    CHECK_EQ_INT(shell_boot_done(), 1);
    program_status = -5; /* a negative application result does not invoke rescue */
    shell_session();
    CHECK_EQ_INT(boot, 0);
    CHECK_EQ_INT(line, 0);

    static const int errors[] = { SYS_ENOENT, SYS_ENOEXEC, SYS_ENOMEM };
    for (unsigned i = 0; i < sizeof errors / sizeof errors[0]; ++i) {
        runner_result = errors[i];
        calls = line = 0;
        shell_session();
        CHECK_EQ_INT(boot, 0);
        CHECK_EQ_INT(calls, 2);
        CHECK_EQ_INT(line, 6);
    }
    CHECK_EQ_INT(runs, 6);
    return check_summary("test_rescue");
}
