/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "kd.h"
#include "../drivers/lcd.h"
#include "../drivers/spiflash.h"
#include "console.h"
#include "diag.h"
#include "input.h"
#include "kernel.h"
#include "klog.h"
#include "modules.h"
#include "panic.h"
#include "sync.h"
#include "task.h"
#include "launch.h"
#include "../arch/nuc140/arch.h"
#include "../drivers/spi.h"
#include "../drivers/uart.h"
#include "../drivers/rtc.h"
#include "../drivers/w5500.h"
#include "../net/net.h"
#include "../net/telnetd.h"
#include "../net/http.h"
#include "../user/rescue.h"

#define POLL_MS 50u

static struct sem wake;

void kd_notify(void) { if (wake.count <= 0) sem_give(&wake); }

static int due(uint32_t at) { return (int32_t)(jiffies - at) >= 0; }

/* Logins start after /etc/rc, or after 10 s if it is still running, so a
 * script that never ends cannot lock everyone out. */
static int logins_open(void)
{
    static int forced;
    if (shell_boot_done()) return 1;
    if (!forced && jiffies >= 10000u) {
        forced = 1;
        kprintf("kd: /etc/rc still running after 10 s, starting logins\n");
    }
    return forced;
}

static uint32_t until(uint32_t at)
{
    int32_t left = (int32_t)(at - jiffies);
    return left > 0 ? (uint32_t)left : 0;
}

#if !defined(NNNIX_COMPACT) || defined(NNNIX_COMPACT_DIAG)
static void statistics(void)
{
    struct uart1_stats u;
    uart1_stats(&u);
    kprintf("stat: uart1 %u B err %u drop %u, ch9350 bad %u, mouse %u, spi timeouts %u (flash %u, lcd %u), "
            "w5500 missed send_ok %u, msp %u B\n",
            u.bytes, u.errors, u.drops, input_bad_bytes(), input_mouse_reports(), spi_timeouts(),
            spiflash_timeouts(), lcd_timeouts(), w5500_missed_send_ok(), stack_used());
}
#endif

static void kd_main(void *arg)
{
    (void)arg;
    uint32_t poll_at = jiffies, second_at = jiffies;
#if !defined(NNNIX_COMPACT) || defined(NNNIX_COMPACT_DIAG)
    uint32_t minute_at = jiffies + 60000u;
#endif
    for (;;) {
        uint32_t timeout = until(poll_at), repeat = input_next_ms(), module = modules_next_ms();
        if (until(second_at) < timeout) timeout = until(second_at);
        if (repeat < timeout) timeout = repeat;
        if (module < timeout) timeout = module;
        if (timeout) sem_take(&wake, timeout);

        input_poll();
        if (modules.w5500) w5500_collect();
        if (due(poll_at)) {
            poll_at = jiffies + POLL_MS;
            task_reap_detached();
            if (modules.w5500) {
                diag_poll();
                net_poll();
            }
            httpd_poll();    /* also reap an ended worker after Ethernet is unplugged */
            int logins = logins_open();
            if (logins) telnetd_poll();   /* reap remote ttys even if W5500 was unplugged */
            console_poll(logins);
            launch_poll();
        }
        int second = due(second_at);
        if (second || !modules_next_ms()) modules_poll();
        if (second) {
            second_at += 1000u;
            rtc_poll();
            task_report_leftovers();
            wdt_kick();
            board_led_toggle();
        }
#if !defined(NNNIX_COMPACT) || defined(NNNIX_COMPACT_DIAG)
        if (due(minute_at)) {
            minute_at += 60000u;
            statistics();
        }
#endif
    }
}

void kd_init(void)
{
    input_init();
    uart1_set_notify(kd_notify);
    w5500_set_notify(kd_notify);
    if (!task_spawn("kd", kd_main, 0, 1024, 2, 1)) panic("cannot start kd");
    wdt_set(26);                     /* kd restarts it every second */
}
