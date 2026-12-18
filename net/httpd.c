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
static uint8_t accepting, temp_scanned;
static struct listener listener = { .sn = HTTP_SOCKET, .port = 8080, .name = "httpd", .last_sr = 0xff };
#ifdef HTTP_OVERLAY
static const struct http_api api = {
    &jiffies, net_recv, net_send, nn_snprintf, vfs_stat, vfs_open, vfs_lseek,
    vfs_read, vfs_write, vfs_close, vfs_rename, vfs_fileguard, vfs_mutate,
    rootfs_http_tag, rootfs_http_owned, rootfs_http_untag
};
#endif

int httpd_busy(void) { return accepting || worker; }  /* caller holds IRQ lock */

static int listening(void)
{
    return (net_services & NN_SVC_HTTPD) && modules.w5500 && !launch_active();
}

static void serve(void *arg)
{
    (void)arg;
#ifdef HTTP_OVERLAY
    struct exec_image image;
    int e = exec_load_http(HTTP_TRANSFER_PATH, &image);
    if (e) {
        kprintf("httpd: %s failed (%d)\n", HTTP_TRANSFER_PATH, e);
        w5500_close(HTTP_SOCKET);
        return;
    }
    http_entry run = (http_entry)(void *)image.entry;
#else
    http_entry run = http_request_run;
#endif
    struct http_transfer *t = kmalloc(sizeof *t);
    if (t) {
        memset(t, 0, sizeof *t);
#ifdef HTTP_OVERLAY
        t->api = &api;
#endif
        t->temp_scanned = &temp_scanned;
        run(t);
        kfree(t);
    }
#ifdef HTTP_OVERLAY
    xip_release(image.block);
#endif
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
