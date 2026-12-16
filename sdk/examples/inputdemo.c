/* SPDX-License-Identifier: GPL-3.0-or-later */
/* inputdemo: capture a decimal string from the board keypad. */
#include "nnnix.h"

int main(void)
{
    int fds[2], status = 2;
    if (sys_pipe(fds) < 0) return 2;
    char *args[] = { "textinput", "-n", "25565", 0 };
    struct nn_exec req = { "/bin/textinput", args, 3, -1, fds[1] };
    int pid = sys_exec(&req);
    sys_close(fds[1]);   /* only the child now owns the write end */
    char value[128];
    /* The result fits in the pipe, so it is safe to wait before reading. */
    int waited = pid < 0 ? pid : sys_wait(pid, &status, NN_FOREVER);
    int n = waited >= 0 && status == 0 ? sys_read(fds[0], value, sizeof value) : 0;
    sys_close(fds[0]);
    if (waited >= 0 && status == 1) return 1;
    if (n < 2 || value[n - 1] != 0) {
        puts("inputdemo: no valid number from textinput");
        return 2;
    }
    printf("Number: %s\n", value);
    return 0;
}
