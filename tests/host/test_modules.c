/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Exercise the real supervisor: every confirmed CH376/rail loss must reach
 * usbfs, including a complete generation wrap without any filesystem use. */
#include "../../kernel/modules.h"
#include "../../arch/nuc140/arch.h"
#include "../../drivers/ch376.h"
#include "../../net/net.h"
#include "check.h"

struct w5500_netcfg net_cfg;
const uint8_t net_buffers_kib[8] = { 0 };
static int rail = 1, chip = 1, ethernet = 1, busy, losses;
static int ch_irq, spi, ready, reset, w_irq, withdrawn, fail_config, ch_locked;
volatile uint32_t jiffies;
void usbfs_media_lost(void) { ++losses; }
void kprintf(const char *fmt, ...) { (void)fmt; }
int board_modules_powered(void) { return rail; }
void spi_module_pins(int on, int allow)
{
    if (!on) CHECK(ch_locked);                   /* cannot race an active CH376 operation */
    spi = on;
    ready = allow;
}
void board_w5500_reset(int on) { reset = on; }
void board_w5500_irq(int on) { w_irq = on; }
void board_ch376_irq(int on) { ch_irq = on; }
int ch376_trylock(void) { CHECK(!ch_locked); return busy ? 0 : (ch_locked = 1); }
void ch376_unlock(void) { CHECK(ch_locked); ch_locked = 0; }
static int media_event;
int ch376_media_event(void) { int e = media_event; media_event = 0; return e; }
int ch376_present(void) { return chip; }
uint8_t ch376_version(void) { return 0x43; }
int w5500_present(void) { CHECK(ready); return ethernet; }
uint8_t w5500_phy(void) { return 7; }
int net_hw_configure(void)
{
    CHECK(ready && !w_irq);
    if (fail_config) return -1;
    modules.w5500 = 1;
    return 0;
}
void w5500_offline(void) { CHECK(!w_irq); ++withdrawn; }
unsigned net_prefix(const uint8_t mask[4]) { (void)mask; return 30; }

static void power_up(void)
{
    modules_poll();
    CHECK_EQ_INT(modules_next_ms(), 200);
    CHECK(!spi && !modules.powered);
    jiffies += 199;
    modules_poll();
    CHECK(!spi && modules_next_ms() == 1);
    ++jiffies; modules_poll();
    CHECK(spi && !ready && reset && !modules.powered && modules_next_ms() == 2);
    jiffies += 2; modules_poll();
    CHECK(spi && !ready && !reset && !modules.powered && modules_next_ms() == 60);
    jiffies += 60; modules_poll();
    CHECK(ready && modules.powered && modules_next_ms() == UINT32_MAX);
}

int main(void)
{
    jiffies = UINT32_MAX - 100u;          /* a transition can cross uptime wrap */
    power_up();
    CHECK_EQ_INT(modules.ch376, 1);
    CHECK_EQ_INT(losses, 0);
    CHECK(ch_irq && spi && w_irq);
    busy = 1; ethernet = 0;
    modules_poll();
    CHECK(!w_irq && !modules.w5500 && modules.ch376);
    CHECK_EQ_INT(withdrawn, 1);
    busy = 0; ethernet = 1; fail_config = 1;
    modules_poll();
    CHECK(!w_irq && !modules.w5500 && !modules.link && modules.ch376);
    fail_config = 0;
    modules_poll();
    CHECK(w_irq && modules.w5500 && modules.ch376);
    rail = 0;                          /* two pending interrupts are not a rail loss */
    modules_poll();
    CHECK(modules.powered);
    CHECK_EQ_INT(losses, 0);
    rail = 1;
    for (int i = 0; i < 126; ++i) {
        chip = 0;
        modules_poll();
        CHECK_EQ_INT(modules.ch376, 0);
        CHECK_EQ_INT(losses, i + 1);
        modules_poll();                 /* repeated absence is one event */
        CHECK_EQ_INT(losses, i + 1);
        chip = 1;
        modules_poll();
    }
    CHECK_EQ_INT(modules.ch376, 1);      /* reused twice, with 126 distinct loss events */
    chip = ethernet = rail = 0;
    busy = 1;                          /* fsd owns the chip: defer the probe */
    modules_poll();
    CHECK(modules.powered && modules.ch376);
    CHECK_EQ_INT(losses, 126);
    busy = 0;
    modules_poll();                     /* confirmed whole-rail loss */
    CHECK_EQ_INT(losses, 127);
    CHECK(!modules.powered && !modules.ch376 && !ch_irq && !spi && !ready);
    CHECK_EQ_INT(withdrawn, 2);
    modules_poll();
    CHECK_EQ_INT(losses, 127);
    chip = ethernet = rail = 1;
    power_up();
    CHECK(modules.powered && modules.ch376 && ch_irq && spi);
    CHECK_EQ_INT(losses, 127);
    uint8_t generation = modules.ch376;
    media_event = 1; /* flash drive swapped without power cycling controller */
    modules_poll();
    CHECK_EQ_INT(losses, 128);
    CHECK_EQ_INT(modules.ch376, generation);
    modules_poll();
    CHECK_EQ_INT(losses, 128);
    return check_summary("test_modules");
}
