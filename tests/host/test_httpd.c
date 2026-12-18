/* SPDX-License-Identifier: GPL-3.0-or-later */
/* HTTP PUT worker against a stale temp file from an earlier session. */
#include "../../fs/vfs.h"
#include "../../kernel/task.h"
#include "../../kernel/modules.h"
#include "../../kernel/exec.h"
#include "../../kernel/xip.h"
#include "../../net/http_transfer.h"
#include "../../net/http.h"
#include "../../net/net.h"
#include "../../lib/fs_private.h"
#include "check.h"
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

volatile uint32_t jiffies;
struct modules_state modules = { .w5500 = 1 };
static int launching, race_launch;
int launch_active(void) { return launching; }
volatile uint8_t net_services = NN_SVC_HTTPD;
static struct task worker;
static void (*entry)(void *);
static void *arg;
static const char request[] = "PUT /home/result HTTP/1.0\r\nContent-Length: 2\r\n\r\nOK";
static char reserved[32];
static int attempts, do_close, renamed, responded, reaped, tagged, untagged;
static int fail_spawn, fast_close;
#ifdef NNNIX_COMPACT
static struct loaded_image image;
static int load_error, load_count, releases, polls, idle_wait, drain_wait, stop_during_request;
int exec_load_http(const char *path, struct exec_image *out)
{
    CHECK(!strcmp(path, HTTP_TRANSFER_PATH));
    CHECK(!httpd_busy());
    ++load_count;
    if (load_error) return load_error;
    *out = (struct exec_image){ &image, (int (*)(int, char **))(void *)http_daemon_run, 1152 };
    return 0;
}
void xip_release(struct loaded_image *p)
{
    CHECK(p == &image && !httpd_busy());
    ++releases;
}
void kprintf(const char *fmt, ...) { (void)fmt; }
void task_sleep(uint32_t n)
{
    if (n == 100) {
        ++idle_wait;
        net_services = 0;            /* stop after missing-image status */
    } else if (n == 50) {
        ++idle_wait;
        launching = 1;               /* idle daemon yields to local launch */
    } else {
        CHECK_EQ_INT(n, 10);
        if (++drain_wait == 2) {
            worker.state = TASK_ZOMBIE;
            httpd_poll();            /* simulate kd reclaiming the task stack */
        }
    }
}
#endif

static const char foreign[] = NN_HTTP_STAGE_PREFIX "0.tmp";
static const char orphan[] = NN_HTTP_STAGE_PREFIX "1.tmp";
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
    CHECK_EQ_INT(l->sn, NET_SOCK_HTTP);
    if (race_launch) launching = 1;
#ifdef NNNIX_COMPACT
    ++polls;
    if (idle_wait == 0) return 0;    /* no connection: module waits, pins XIP */
#endif
    return enabled;
}
struct task *task_spawn(const char *name, void (*fn)(void *), void *a,
                        uint32_t stack, uint8_t prio, int flags)
{
    (void)name; (void)stack; (void)prio; (void)flags;
    if (fail_spawn) return 0;
    entry = fn; arg = a; worker.state = TASK_READY; return &worker;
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
#ifdef NNNIX_COMPACT
    CHECK(httpd_busy());              /* racing launch must not cut the PUT */
    if (stop_during_request) net_services = 0;
#endif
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
    CHECK(!strcmp(path, attempts ? orphan : foreign));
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
    CHECK_EQ_INT(tagged, 1);
    return (int)n;
}
int vfs_close(int fd) { CHECK_EQ_INT(fd, 4); ++do_close; return 0; }
int vfs_fileguard(const char *path, struct nn_fileguard *g)
{
    if (strcmp(path, foreign) && strcmp(path, orphan)) return SYS_ENOENT;
    *g = (struct nn_fileguard){.size = 2, .revision = 7, .path_tag = 3};
    return 0;
}
int vfs_mutate(const char *path, const char *to, const struct nn_mutation *req)
{
    CHECK(!strcmp(path, orphan));
    CHECK(!to && !req->flags);
    CHECK_EQ_INT(req->guard->revision, 7);
    ++reaped;
    return 0;
}
int rootfs_http_owned(const char *stage) { return !strcmp(stage, orphan); }
int rootfs_http_tag(int fd) { CHECK_EQ_INT(fd, 4); ++tagged; return 0; }
void rootfs_http_untag(const char *path, const char *stage)
{
    CHECK(!strcmp(path, "/home/result") && !strcmp(stage, orphan));
    CHECK_EQ_INT(renamed, 1);
    ++untagged;
}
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
    launching = 1;
    httpd_poll();
    CHECK(!entry && !httpd_busy());
    launching = 0;
#ifdef NNNIX_COMPACT
    net_services = 0;
    httpd_poll();
    CHECK(!entry);
    net_services = NN_SVC_HTTPD;

    load_error = SYS_ENOENT;
    httpd_poll();
    CHECK(entry && !httpd_busy());
    entry(arg);
    CHECK_EQ_INT(fast_close, 0);
    CHECK_EQ_INT(load_count, 1);
    CHECK_EQ_INT(releases, 0);
    CHECK_EQ_INT(polls, 0);
    CHECK_EQ_INT(idle_wait, 1);
    worker.state = TASK_ZOMBIE;
    httpd_poll();

    load_error = 0;
    net_services = NN_SVC_HTTPD;
    idle_wait = 0;
    httpd_poll();
    entry(arg);
    CHECK(launching && !httpd_busy());
    CHECK_EQ_INT(polls, 1);
    CHECK_EQ_INT(responded, 0);
    CHECK_EQ_INT(releases, 1);
    CHECK_EQ_INT(fast_close, 1);
    CHECK_EQ_INT(httpd_quiesce(), 0);
    CHECK_EQ_INT(drain_wait, 2);

    launching = 0;
    race_launch = 1;
    httpd_poll();
    entry(arg);
    CHECK(launching && !httpd_busy());
    CHECK_EQ_INT(responded, 0);       /* no admission after polling raced launch */
    CHECK_EQ_INT(releases, 2);
    CHECK_EQ_INT(fast_close, 2);
    worker.state = TASK_ZOMBIE;
    httpd_poll();
    race_launch = launching = 0;

    stop_during_request = 1;         /* stop shuts the listener after finishing PUT */
    httpd_poll();
    CHECK(entry && !httpd_busy());
    entry(arg);
    CHECK(!httpd_busy() && !net_services);
    CHECK_EQ_INT(load_count, 4);
    CHECK_EQ_INT(releases, 3);
    CHECK_EQ_INT(fast_close, 3);
#else
    race_launch = 1;
    httpd_poll();
    CHECK(!entry && !httpd_busy());
    CHECK_EQ_INT(fast_close, 1);
    race_launch = launching = 0;
    fail_spawn = 1;
    httpd_poll();
    CHECK_EQ_INT(fast_close, 2);
    fail_spawn = 0;
    httpd_poll();
    CHECK(entry != 0 && httpd_busy());
    if (entry) entry(arg);
#endif
    CHECK_EQ_INT(attempts, 2);
    CHECK_EQ_INT(renamed, 1);
    CHECK_EQ_INT(responded, 1);
    CHECK_EQ_INT(reaped, 1);
    CHECK_EQ_INT(tagged, 1);
    CHECK_EQ_INT(untagged, 1);
    worker.state = TASK_ZOMBIE;
    modules.w5500 = 0;
    httpd_poll();
    CHECK(!httpd_busy());
#ifdef NNNIX_COMPACT
    return check_summary("test_httpd_overlay");
#else
    return check_summary("test_httpd");
#endif
}
