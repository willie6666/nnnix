/* SPDX-License-Identifier: GPL-3.0-or-later */
/* HTTP PUT worker against a stale temp file from an earlier session. */
#include "../../fs/vfs.h"
#include "../../kernel/task.h"
#include "../../net/http.h"
#include "../../net/net.h"
#include "check.h"
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

volatile uint32_t jiffies;
volatile uint8_t net_services = NN_SVC_HTTPD;
static struct task worker;
static void (*entry)(void *);
static void *arg;
static const char request[] = "PUT /home/result HTTP/1.0\r\nContent-Length: 2\r\n\r\nOK";
static char reserved[32];
static int fail_spawn, fast_close;
static int attempts, do_close, renamed, responded;
void *kmalloc(size_t n) { return malloc(n); }
void kfree(void *p) { free(p); }
int nn_snprintf(char *p, size_t n, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int r = vsnprintf(p, n, fmt, ap);
    va_end(ap);
    return r;
}
int listener_poll(struct listener *l, int enabled)
{
    CHECK_EQ_INT(l->sn, NET_SOCK_HTTP); return enabled;
}
struct task *task_spawn(const char *name, void (*fn)(void *), void *a,
                        uint32_t stack, uint8_t prio, int flags)
{
    (void)name; (void)stack; (void)prio; (void)flags;
    if (fail_spawn) return 0;
    entry = fn; arg = a; return &worker;
}
int task_join(struct task *t, uint32_t *ms) { (void)t; (void)ms; return 0; }
int net_recv(int sn, void *p, uint16_t n, uint32_t timeout)
{
    (void)sn; (void)n; (void)timeout;
    memcpy(p, request, sizeof request - 1);
    return sizeof request - 1;
}
int net_send(int sn, const void *p, uint32_t n)
{
    (void)sn;
    CHECK(n > 12 && !memcmp(p, "HTTP/1.0 201", 12));
    ++responded;
    return (int)n;
}
void net_close(int sn) { CHECK(!fail_spawn); CHECK_EQ_INT(sn, NET_SOCK_HTTP); }
void w5500_close(int sn) { CHECK_EQ_INT(sn, NET_SOCK_HTTP); ++fast_close; }
int w5500_tcp_listen(int sn, uint16_t port)
{
    CHECK_EQ_INT(sn, NET_SOCK_HTTP);
    CHECK_EQ_INT(port, 8080);
    return 0;
}
int vfs_stat(const char *path, struct nn_stat *st) { (void)path; (void)st; return SYS_ENOENT; }
int vfs_open(const char *path, int flags)
{
    CHECK_EQ_INT(flags, O_WRONLY | O_CREAT | O_EXCL);
    CHECK(!strncmp(path, "/home/.http-", 12));
    if (++attempts == 1) { strcpy(reserved, path); return SYS_EEXIST; }
    CHECK(strcmp(reserved, path));
    strcpy(reserved, path);
    return 4;
}
int vfs_lseek(int fd, int32_t off, int whence) { (void)fd; (void)off; (void)whence; CHECK(0); return SYS_EIO; }
int vfs_read(int fd, void *p, uint32_t n) { (void)fd; (void)p; (void)n; CHECK(0); return SYS_EIO; }
int vfs_write(int fd, const void *p, uint32_t n)
{
    CHECK_EQ_INT(fd, 4);
    CHECK(n == 2 && !memcmp(p, "OK", 2));
    return (int)n;
}
int vfs_close(int fd) { CHECK_EQ_INT(fd, 4); ++do_close; return 0; }
int vfs_unlink(const char *path) { (void)path; CHECK(0); return 0; }
int vfs_rename(const char *from, const char *to)
{
    CHECK(!strcmp(from, reserved));
    CHECK(!strcmp(to, "/home/result"));
    CHECK_EQ_INT(do_close, 1);
    ++renamed;
    return 0;
}
int main(void)
{
    fail_spawn = 1;
    httpd_poll();
    CHECK_EQ_INT(fast_close, 1);
    fail_spawn = 0;
    httpd_poll();
    CHECK(entry != 0);
    if (entry) entry(arg);
    CHECK_EQ_INT(attempts, 2);
    CHECK_EQ_INT(renamed, 1);
    CHECK_EQ_INT(responded, 1);
    return check_summary("test_httpd");
}
