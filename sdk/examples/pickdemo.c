/* SPDX-License-Identifier: GPL-3.0-or-later */
/* pickdemo [DIR]: use /bin/picker to select any file, then print its path. */
#include "nnnix.h"

int main(int argc, char **argv)
{
    if (argc > 2) {
        puts("usage: pickdemo [DIR]");
        return 2;
    }
    int fds[2];
    int e = sys_pipe(fds);
    if (e < 0) {
        printf("pickdemo: pipe: %s\n", errstr(e));
        return 2;
    }
    char *args[] = { "picker", "-0", "-f", argc == 2 ? argv[1] : 0, 0 };
    struct nn_exec req = { "/bin/picker", args, argc + 2, -1, fds[1] };
    int pid = sys_exec(&req);
    sys_close(fds[1]);                     /* the child holds the write end */
    int status = 2, n = 0;
    char path[NN_PATH_MAX];
    e = pid < 0 ? pid : sys_wait(pid, &status, NN_FOREVER);
    if (e >= 0 && status == 0) n = sys_read(fds[0], path, sizeof path);
    sys_close(fds[0]);
    if (e >= 0 && status == 1) return 1;   /* cancellation is not an error */
    if (e < 0) printf("pickdemo: %s\n", errstr(e));
    else if (status || n < 2 || path[0] != '/' || path[n - 1] != '\0')
        puts("pickdemo: no valid path from picker");
    else {
        printf("Selected: %s\n", path);
        return 0;
    }
    return 2;
}
