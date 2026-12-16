/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "modules.h"
#include "klog.h"
#include "task.h"
#include "../arch/nuc140/arch.h"
#include "../drivers/ch376.h"
#include "../drivers/w5500.h"
#include "../drivers/spi.h"
#include "../net/net.h"
#include "../fs/vfs.h"

int net_hw_configure(void);

struct modules_state modules;

/* Both INT lines low is also what two pending interrupts look like (they are
 * active low, review R64): while the modules count as powered, it means
 * "off" only when neither answers either. A module in the middle of a file
 * operation counts as answering. */
static int still_answering(void)
{
    if (modules.w5500 && w5500_present()) return 1;
    if (!modules.ch376) return 0;
    if (!ch376_trylock()) return 1;
    int ch = ch376_present();
    ch376_unlock();
    return ch;
}

enum { STABLE, POWER_SETTLE, RESET_LOW, RESET_SETTLE };
static uint8_t transition;
static uint32_t deadline;

uint32_t modules_next_ms(void)
{
    if (!transition) return UINT32_MAX;
    int32_t left = (int32_t)(deadline - jiffies);
    return left > 0 ? (uint32_t)left : 0;
}

void modules_poll(void)
{
    if (transition) {
        if (modules_next_ms()) return;
        if (transition == POWER_SETTLE) {
            if (!board_modules_powered()) { transition = STABLE; return; }
            kprintf("modules: power on\n");
            spi_module_pins(1, 0);
            board_w5500_reset(1);
            deadline = jiffies + 2u;
            transition = RESET_LOW;
            return;
        }
        if (transition == RESET_LOW) {
            board_w5500_reset(0);
            deadline = jiffies + 60u;
            transition = RESET_SETTLE;
            return;
        }
        transition = STABLE;
        spi_module_pins(1, 1);
        modules.powered = 1;              /* peripherals are accessible now */
    } else if (!modules.powered) {
        if (board_modules_powered()) {
            deadline = jiffies + 200u;
            transition = POWER_SETTLE;
        }
        return;
    } else if (!board_modules_powered() && !still_answering() && ch376_trylock()) {
        if (modules.ch376) usbfs_media_lost();
        board_w5500_irq(0);
        if (modules.w5500) w5500_offline();
        board_ch376_irq(0);
        modules = (struct modules_state){ .last_ch376 = modules.last_ch376 };
        kprintf("modules: power off, SPI pins released\n");
        spi_module_pins(0, 0);
        ch376_unlock();
        return;
    }

    if (ch376_trylock()) {               /* defer just this probe while fsd owns it */
        if (modules.ch376 && ch376_media_event()) usbfs_media_lost();
        int ch = ch376_present();
        uint8_t version = ch && !modules.ch376 ? ch376_version() : 0;
        ch376_unlock();
        if (ch != !!modules.ch376) {
            if (!ch) usbfs_media_lost();
            if (ch) modules.last_ch376 = (uint8_t)(modules.last_ch376 % 63u + 1u);   /* 1-63 */
            modules.ch376 = ch ? (uint8_t)modules.last_ch376 : 0;
            board_ch376_irq(ch);
            if (ch) kprintf("ch376: present, version 0x%02x\n", version);
            else kprintf("ch376: not responding\n");
        }
    }
    int w = w5500_present();
    if (w && !modules.w5500) {
        if (!net_hw_configure()) {                  /* publish only after complete programming */
            board_w5500_irq(1);
            kprintf("w5500: present, ip %u.%u.%u.%u/%u\n", net_cfg.ip[0], net_cfg.ip[1], net_cfg.ip[2], net_cfg.ip[3],
                    net_prefix(net_cfg.mask));
        }
    } else if (!w && modules.w5500) {
        board_w5500_irq(0);
        w5500_offline();
        modules.w5500 = 0;
        kprintf("w5500: not responding\n");
    }
    uint8_t link = modules.w5500 ? (uint8_t)((w5500_phy() & 7u) | 8u) : 0;
    if (link != modules.link) {
        modules.link = link;
        if (w) kprintf("w5500: link %s%s\n", (link & 1u) ? "up " : "down",
                       (link & 1u) ? ((link & 2u) ? ((link & 4u) ? "100M full" : "100M half")
                                                  : ((link & 4u) ? "10M full" : "10M half")) : "");
    }
}
