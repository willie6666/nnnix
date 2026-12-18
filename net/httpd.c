/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Resident listener; Standard streams the request handler from littlefs. */
#include "http_transfer.h"
#include "net.h"
#include "../fs/vfs.h"
#include "../arch/nuc140/arch.h"
#include "../kernel/exec.h"
#include "../kernel/klog.h"
#include "../kernel/kmem.h"
#include "../kernel/launch.h"
#include "../kernel/modules.h"
#include "../kernel/task.h"
#include "../kernel/xip.h"
#include "../lib/fmt.h"
#include "../lib/fs_private.h"
#include "../lib/string.h"

#if defined(NNNIX_COMPACT) && !defined(NNNIX_COMPACT_DIAG)
#define HTTP_OVERLAY
#endif

static struct task *worker;

static int listening(void)
{
    return (net_services & NN_SVC_HTTPD) && modules.w5500 && !launch_active();
}

#ifdef HTTP_OVERLAY
static uint8_t active_request, close_pending, starting;
static uint16_t retry_delay;
static uint32_t failed_at, worker_epoch;

/* The service bit expresses policy; netstat socket 4 tells whether the chip
 * is actually listening. An off/on edge must end the old instance even if
 * the new policy is already on again when its blocking call returns. */
static int current(void) { return worker_epoch == net_http_epoch && listening(); }

static void close_listener(int sn)
{
    close_pending = w5500_close_checked(sn) != 0;
}

static void backoff(int error)
{
    failed_at = jiffies;
    retry_delay = (error == SYS_ENOENT || error == SYS_ENOEXEC) ? 30000 : 1000;
}

int httpd_busy(void) { return active_request; }  /* caller holds IRQ lock */

/* launch reserved the handoff first, so the daemon can't admit another
 * request. Wait for the socket, XIP reference and idle stack to be released. */
int httpd_quiesced(void) { return !starting && !worker && !(close_pending && modules.w5500); }

int httpd_quiesce(void)
{
    for (unsigned polls = 75; !httpd_quiesced(); --polls) {
        if (!polls) return SYS_EBUSY;
        task_sleep(10);
    }
    return 0;
}

static int admission(int action)
{
    if (!action) return current();
    uint32_t irq = irq_save();
    active_request = action > 0 && current();
    irq_restore(irq);
    return active_request;
}

static const struct http_daemon_api api = {
    { &jiffies, net_recv, net_send, nn_snprintf, vfs_stat, vfs_open, vfs_lseek,
      vfs_read, vfs_write, vfs_close, vfs_rename, vfs_fileguard, vfs_mutate,
      rootfs_http_tag, rootfs_http_owned, rootfs_http_untag },
    listener_poll, admission, net_close, close_listener, task_sleep, kmalloc, kfree
};

static void serve(void *arg)
{
    (void)arg;
    if (!current()) return;
    struct exec_image image;
    int e = exec_load_http(HTTP_TRANSFER_PATH, &image);
    if (e) {
        kprintf("httpd: module error %d\n", e);
        backoff(e);       /* kd retries; never retain a stack for a failed load */
        return;
    }
    ((http_daemon_entry)(void *)image.entry)(&api);
    xip_release(image.block);
}

void httpd_poll(void)
{
    if (worker && worker->state == TASK_ZOMBIE) { task_join(worker, 0); worker = 0; }
    if (worker) return;
    /* The overlay and stack may already have been unloaded. Keep retrying a
     * failed hardware close, even while disabled or an app is running. */
    if (close_pending) {
        if (!modules.w5500) return; /* configure closes all sockets on reprobe */
        close_listener(HTTP_SOCKET);
        if (close_pending) return;
    }
    /* Publish even the spawn-in-progress before launch can test quiesced.
     * Do not hold the IRQ lock across heap allocation or stack painting. */
    uint32_t irq = irq_save();
    uint32_t epoch = net_http_epoch;
    starting = listening() && (worker_epoch != epoch || jiffies - failed_at >= retry_delay);
    irq_restore(irq);
    if (starting) {
        worker_epoch = epoch;
        retry_delay = 0;
        worker = task_spawn("httpd", serve, 0, 1152, 5, 0);
        if (!worker) backoff(SYS_ENOMEM);
        starting = 0;
    }
}

#else
static uint8_t accepting, temp_scanned;
static struct listener listener = { .sn = HTTP_SOCKET, .port = 8080, .name = "httpd", .last_sr = 0xff };

int httpd_busy(void) { return accepting || worker; }
int httpd_quiesced(void) { return 1; }
int httpd_quiesce(void) { return 0; }

static void serve(void *arg)
{
    (void)arg;
    struct http_transfer *t = kmalloc(sizeof *t);
    if (t) {
        memset(t, 0, sizeof *t);
        t->temp_scanned = &temp_scanned;
        http_request_run(t);
        kfree(t);
    }
    net_close(HTTP_SOCKET);
    if (listening()) w5500_tcp_listen(HTTP_SOCKET, listener.port);
}

void httpd_poll(void)
{
    if (worker && worker->state == TASK_ZOMBIE) { task_join(worker, 0); worker = 0; }
    if (!worker && !(net_services & NN_SVC_HTTPD)) temp_scanned = 0;
    if (worker || !listener_poll(&listener, listening())) return;
    uint32_t irq = irq_save();
    accepting = (uint8_t)listening();   /* launch may win while listener_poll blocks */
    irq_restore(irq);
    if (accepting) {
        worker = task_spawn("httpd", serve, 0, 1152, 5, 0);
        accepting = 0;
    }
    if (!worker) w5500_close(HTTP_SOCKET);
}
#endif
