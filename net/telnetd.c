/* SPDX-License-Identifier: GPL-3.0-or-later */
/* telnet server: three listening sockets on port 23, one nsh task per connection.
 * Polled by the kernel daemon. */
#include "net.h"
#include "telnet_io.h"
#include "telnetd.h"
#include "../kernel/klog.h"
#include "../kernel/exec.h"
#include "../kernel/xip.h"
#include "../kernel/kmem.h"
#include "../kernel/task.h"
#include "../kernel/launch.h"
#include "../kernel/modules.h"
#include "../kernel/tty.h"
#include "../arch/nuc140/arch.h"
#include "../drivers/w5500.h"
#include "../lib/string.h"
#include "../user/rescue.h"

#if defined(NNNIX_COMPACT) && !defined(NNNIX_COMPACT_DIAG)
#define TELNET_OVERLAY
#endif

#define PORT 23
#define SESSION_PRIO 5

struct session {
    struct tty tty;
    struct telnet_io io;
    struct task *task;
#ifdef TELNET_OVERLAY
    struct loaded_image *image;
#endif
    volatile uint8_t closed;
};

static struct session *sessions[NET_TELNET_SOCKS];
static volatile uint8_t max_sessions = NET_TELNET_SOCKS;   /* sysctl telnet_max */
static struct listener listeners[NET_TELNET_SOCKS];
static uint8_t accepting;  /* reserved before an accepted connection can block */
static const struct telnet_io_api stream_api = { &jiffies, net_recv, net_send, w5500_rx_available };

int telnetd_busy(void)
{
    /* launch calls this under the same IRQ lock used to reserve an accept. */
    return accepting || sessions[0] || sessions[1] || sessions[2];
}

#ifdef TELNET_OVERLAY
static const struct telnet_io_ops *load_stream(struct session *s)
{
    struct exec_image image;
    int e = exec_load_telnet(TELNET_IO_PATH, &image);
    if (!e) {
        const struct telnet_io_ops *(*entry)(void) = (const struct telnet_io_ops *(*)(void))(void *)image.entry;
        s->image = image.block;    /* keep until the last tty user is gone */
        return entry();
    }
    kprintf("telnetd: %s failed (%d)\n", TELNET_IO_PATH, e);
    return 0;
}
#endif

static void session_main(void *arg)
{
    struct session *s = arg;
#ifdef TELNET_OVERLAY
    const struct telnet_io_ops *ops = load_stream(s);
    if (!ops) return;        /* kd closes the socket after reaping this task */
#else
    const struct telnet_io_ops *ops = &telnet_stream_ops;
#endif
    tty_init(&s->tty, &ops->tty, &s->io);
    task_self()->tty = &s->tty;
    if (ops->greet(&s->io) >= 0) shell_session();
    /* Mark the terminal as hung up before closing; dependent tasks can
     * unwind while this session, not kd, waits for the TCP handshake. */
    s->io.closing = 1;
    mutex_lock(&s->tty.wlock);        /* finish any output that was already in flight */
    net_close(s->io.sn);
    mutex_unlock(&s->tty.wlock);
    s->closed = 1;
}

static void start(int i)
{
    uint8_t sn = (uint8_t)(NET_SOCK_TELNET + i);
    struct session *s = kmalloc_high(sizeof *s);
    if (s) {
        memset(s, 0, sizeof *s);
        s->io.sn = sn;
        s->io.api = &stream_api;
        s->io.interrupt_pending = &s->tty.interrupt_pending;
        s->task = task_spawn("nsh", session_main, s, shell_stack_size(), SESSION_PRIO, TASK_LONG_LIVED);
    }
    if (!s || !s->task) {
        /* No session task to do the graceful close; do not wait in kd. */
        w5500_close(sn);
        kfree(s);
        kprintf("telnetd: out of memory\n");
        return;
    }
    sessions[i] = s;
    kprintf("telnetd: session %u\n", s->task->pid);
}

/* Reap the shell after its connection close, then free the session once
 * no task uses its terminal any more. */
static int listening(void)
{
    return (net_services & NN_SVC_TELNETD) && modules.w5500 && !launch_active();
}

static void finish(int i)
{
    struct session *s = sessions[i];
    if (s->task) {
        task_join(s->task, 0);       /* already a zombie: returns at once */
        s->task = 0;
        if (!s->closed) w5500_close(s->io.sn);   /* unexpected exit: abort rather than wait in kd */
    }
    if (task_tty_users(&s->tty)) return;
#ifdef TELNET_OVERLAY
    xip_release(s->image);
#endif
    kfree(s);
    sessions[i] = 0;
    /* Listen again at once (see diag.c: a reconnect in the gap waits 3 s);
     * telnetd_poll closes it again if the service is off or full. */
    if (listening()) w5500_tcp_listen(NET_SOCK_TELNET + i, PORT);
}

void telnetd_poll(void)
{
    int active = 0;
    for (int i = 0; i < NET_TELNET_SOCKS; ++i) active += sessions[i] != 0;
    for (int i = 0; i < NET_TELNET_SOCKS; ++i) {
        struct session *s = sessions[i];
        if (s) {
            if (!s->task || s->task->state == TASK_ZOMBIE) finish(i);
            /* Check once per daemon poll, not on every foreground tty poll.
             * Buffered input is still drained before session_poll returns EOF. */
            else if (w5500_status(s->io.sn) != W5500_SOCK_ESTABLISHED) s->io.hangup = 1;
        }
        else if (listener_poll(&listeners[i], listening() && active < max_sessions)) {
            uint32_t irq = irq_save();
            int allowed = listening();
            accepting = (uint8_t)allowed;
            irq_restore(irq);
            if (allowed) {
                start(i);
                accepting = 0;
                active++;
            } else w5500_close(NET_SOCK_TELNET + i);
        }
    }
}

int telnetd_max_sessions(int n)
{
    if (n > NET_TELNET_SOCKS) return -1;
    if (n >= 0) max_sessions = (uint8_t)n;
    return max_sessions;
}

void telnetd_init(void)
{
    for (int i = 0; i < NET_TELNET_SOCKS; ++i)
        listeners[i] = (struct listener){ .sn = (uint8_t)(NET_SOCK_TELNET + i), .port = PORT, .name = "telnetd",
                                          .last_sr = 0xff, .announced = (uint8_t)(i != 0) };
}
