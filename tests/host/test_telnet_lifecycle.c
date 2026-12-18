/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "check.h"
#include <stdlib.h>
#include "../../net/telnetd.c"

volatile uint32_t jiffies;
struct modules_state modules = { .w5500 = 1 };
volatile uint8_t net_services = NN_SVC_TELNETD;
static struct task shell;
static struct loaded_image image = { .slot = 0x18000 };
static int launch, ready, refs, loads, releases, shells, listens, closes, error, spawn_fail;
static int race_launch;
static void (*entry)(void *);
static void *arg;

void *kmalloc_high(size_t n) { return malloc(n); }
void kfree(void *p) { free(p); }
void kprintf(const char *fmt, ...) { (void)fmt; }
int launch_active(void) { return launch; }
unsigned shell_stack_size(void) { return 1536; }
struct task *task_self(void) { return &shell; }
int task_tty_users(const struct tty *t) { (void)t; return refs; }
void shell_session(void) { ++shells; CHECK(telnetd_busy() && shell.tty); }
void mutex_lock(struct mutex *m) { (void)m; }
void mutex_unlock(struct mutex *m) { (void)m; }
void tty_init(struct tty *t, const struct tty_ops *ops, void *ctx) { t->ops = ops; t->ctx = ctx; }
int task_join(struct task *t, uint32_t *ms) { (void)ms; CHECK(t == &shell && t->state == TASK_ZOMBIE); return 0; }
struct task *task_spawn(const char *name, void (*fn)(void *), void *ctx, uint32_t stack, uint8_t prio, int flags)
{
    (void)name; (void)prio; (void)flags;
    CHECK(telnetd_busy());   /* even before publishing the new session */
    CHECK_EQ_INT(stack, 1536);
    if (spawn_fail) return 0;
    shell = (struct task){ .state = TASK_READY, .pid = 17 };
    entry = fn;
    arg = ctx;
    return &shell;
}

static int greet(struct telnet_io *io) { CHECK_EQ_INT(io->sn, NET_SOCK_TELNET); return 0; }
static const struct telnet_io_ops ops = { .greet = greet };
static const struct telnet_io_ops *init(void) { return &ops; }
int exec_load_telnet(const char *path, struct exec_image *out)
{
    CHECK(!strcmp(path, TELNET_IO_PATH));
    CHECK(telnetd_busy());
    ++loads;
    if (error) return error;
    *out = (struct exec_image){ .block = &image, .entry = (int (*)(int, char **))(void *)init };
    return 0;
}
void xip_release(struct loaded_image *p) { if (p) { CHECK(p == &image); ++releases; } }
int net_recv(int sn, void *p, uint16_t n, uint32_t ms)
{ (void)sn; (void)p; (void)n; (void)ms; return 0; }
int net_send(int sn, const void *p, uint32_t n) { (void)sn; (void)p; return (int)n; }
uint16_t w5500_rx_available(int sn) { (void)sn; return 0; }
uint8_t w5500_status(int sn) { (void)sn; return W5500_SOCK_ESTABLISHED; }
int w5500_tcp_listen(int sn, uint16_t port) { (void)sn; CHECK_EQ_INT(port, 23); return 0; }
void w5500_close(int sn) { (void)sn; ++closes; }
void net_close(int sn) { w5500_close(sn); }
int listener_poll(struct listener *l, int allow)
{
    if (allow) ++listens;
    if (!ready || l->sn != NET_SOCK_TELNET || !allow) return 0;
    ready = 0;
    if (race_launch) launch = 1; /* local launch won while W5500 poll was blocked */
    return 1;
}

static void poll(void) { telnetd_poll(); }
static void exit_session(void) { entry(arg); shell.state = TASK_ZOMBIE; }

int main(void)
{
    telnetd_init();
    poll();
    CHECK_EQ_INT(listens, 3);
    CHECK_EQ_INT(loads, 0);    /* enabled and listening, but only the listener is resident */
    CHECK(!telnetd_busy());

    ready = race_launch = 1;
    poll();
    CHECK(launch && !telnetd_busy());
    CHECK_EQ_INT(loads, 0);
    CHECK_EQ_INT(closes, 1);
    int prev = listens;
    ready = 1;
    poll();
    CHECK_EQ_INT(listens, prev);  /* no admissions during launch */
    CHECK_EQ_INT(ready, 1);
    race_launch = launch = 0;
    poll();
    CHECK(telnetd_busy());
    exit_session();
    CHECK_EQ_INT(loads, 1);
    CHECK_EQ_INT(shells, 1);
    modules.w5500 = 0;       /* loss of the Ethernet module still permits reaping */
    net_services = 0;         /* off drains rather than killing a live session */
    refs = 1;
    prev = listens;
    poll();
    CHECK_EQ_INT(listens, prev);
    CHECK_EQ_INT(releases, 0); /* a child still has the callback context */
    CHECK(telnetd_busy());
    refs = 0;
    poll();
    CHECK_EQ_INT(releases, 1);
    CHECK(!telnetd_busy());

    modules.w5500 = 1;
    net_services = NN_SVC_TELNETD;
    ready = 1;
    error = SYS_ENOENT;
    poll();
    exit_session();
    poll();
    CHECK_EQ_INT(loads, 2);
    CHECK_EQ_INT(releases, 1);
    CHECK_EQ_INT(shells, 1);
    CHECK(!telnetd_busy());

    ready = spawn_fail = 1;
    poll();
    CHECK(!telnetd_busy());
    CHECK_EQ_INT(loads, 2);
    return check_summary("test_telnet_lifecycle");
}
