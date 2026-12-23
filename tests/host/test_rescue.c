/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "../../user/rescue.h"
#include "../../lib/sys.h"
#include "check.h"
#include <stdarg.h>
#include <string.h>

static int runner_result, program_status, boot, runs, calls, line, copy_error, closed;
static const char *const input[] = {
    "  cp\t/usb/NSH.NXE /bin/nsh\r\n", " dhcp\n",
    "rm a b c d e f g h\r\n", "quit\n", "exit\r\n"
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
    if (op == SYS_NETCFG) {
        CHECK_EQ_INT(b, NN_NET_DHCP);
        ++calls;
        return 0;
    }
    /* cp: SOURCE is 3; a staging file beside FILE is 4, and only a whole
     * copy is renamed over FILE. */
    if (op == SYS_OPEN && !strcmp((const char *)a, "/usb/NSH.NXE")) { CHECK_EQ_INT(b, O_RDONLY); return 3; }
    if (op == SYS_OPEN) {
        CHECK(!strncmp((const char *)a, "/bin/.nn", 8));
        CHECK(b & O_EXCL);
        return 4;
    }
    if (op == SYS_GETPID) return 7;
    if (op == SYS_CLOSE) { closed |= 1 << a; return 0; }
    if (op == SYS_RENAME) {
        CHECK_EQ_INT(copy_error, 0);
        CHECK_EQ_INT(closed, 1 << 4);
        CHECK(!strcmp((const char *)b, "/bin/nsh"));
        ++calls;
        return 0;
    }
    if (op == SYS_UNLINK) {
        CHECK(copy_error);
        CHECK(!strncmp((const char *)a, "/bin/.nn", 8));
        ++calls;
        return 0;
    }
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

int nn_copy_fd(int in, int out)
{
    CHECK_EQ_INT(in, 3);
    CHECK_EQ_INT(out, 4);
    return copy_error;
}

#define UNUSED_CMD(n) int cmd_##n(int argc, char **argv) \
    { (void)argc; (void)argv; CHECK(0); return 1; }
UNUSED_CMD(ls)
UNUSED_CMD(rm)
UNUSED_CMD(mkdir)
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
        calls = line = closed = 0;
        copy_error = i == 1 ? SYS_EIO : 0;
        shell_session();
        CHECK_EQ_INT(boot, 0);
        CHECK_EQ_INT(calls, 2);          /* one rename or unlink, one dhcp */
        CHECK_EQ_INT(closed, 1 << 3 | 1 << 4);
        CHECK_EQ_INT(line, 6);
    }
    CHECK_EQ_INT(runs, 6);
    return check_summary("test_rescue");
}
