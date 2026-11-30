/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "../../lib/stdio.h"
#include "../../lib/sys.h"
#include "check.h"
#include <string.h>

static unsigned calls, bytes;
static int fail_at, zero_at;
intptr_t host_syscall(int n, intptr_t fd, intptr_t p, intptr_t count)
{
    (void)fd; (void)p;
    if (n != SYS_WRITE) return SYS_ENOSYS;
    ++calls;
    if ((int)calls == fail_at) return SYS_EPIPE;
    if ((int)calls == zero_at) return 0;
    if (count > 7) count = 7; /* exercise short successful writes */
    bytes += (unsigned)count;
    return count;
}
int main(void)
{
    char text[97]; memset(text, 'a', 96); text[96] = 0;
    CHECK_EQ_INT(printf("%s", text), 96); CHECK_EQ_INT(bytes, 96);
    calls = bytes = 0; fail_at = 2;
    CHECK_EQ_INT(printf("%s", text), SYS_EPIPE);
    CHECK_EQ_INT(calls, 2); CHECK_EQ_INT(bytes, 7);
    calls = bytes = 0; fail_at = 0; zero_at = 1;
    CHECK_EQ_INT(printf("%s", text), SYS_EIO);
    CHECK_EQ_INT(calls, 1); CHECK_EQ_INT(bytes, 0);
    /* check_summary uses the printf under test; reset its fault model first. */
    fail_at = zero_at = 0;
    int result = check_summary("test_stdio");
    fprintf(stderr, "test_stdio: %d checks, %d failed\n", check_count, check_failures);
    return result;
}
