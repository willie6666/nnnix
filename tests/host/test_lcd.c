/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <stdint.h>
#include "../../drivers/lcd.h"
#include "../../arch/nuc140/regs.h"
#include "check.h"

static struct { uint32_t addr; volatile uint32_t value; } regs[32];
static uint16_t words[1200];
static unsigned count;
static int stuck, stuck27;
static unsigned operations, burst27;
volatile uint32_t *host_reg(uint32_t addr);
#undef REG
#define REG(a) (*host_reg(a))
volatile uint32_t *host_reg(uint32_t addr)
{
    unsigned i = 0;
    while (i < 31 && regs[i].addr && regs[i].addr != addr) ++i;
    if (!regs[i].addr) regs[i].addr = addr;
    if (addr == 0x40134000u && (regs[i].value & 1u) && !stuck) {
        unsigned width = (regs[i].value >> 3) & 31u;
        if (stuck27 && width == 27) return &regs[i].value;
        regs[i].value &= ~1u;
        uint32_t value = *host_reg(0x40134020u);
        ++operations;
        burst27 += width == 27;
        for (unsigned j = width; j >= 9; j -= 9)
            if (count < 1200) words[count++] = (uint16_t)((value >> (j - 9)) & 0x1ffu);
    }
    return &regs[i].value;
}
int main(void)
{
    CHECK_EQ_INT(lcd_set_mode(1), 0); CHECK_EQ_INT(count, 1); CHECK_EQ_INT(words[0], 0xa5);
    CHECK(GPIO_BIT(PORTD, 8));
    CHECK_EQ_INT(lcd_set_mode(0), 0); CHECK_EQ_INT(count, 2); CHECK_EQ_INT(words[1], 0xa4);
    CHECK_EQ_INT(lcd_set_mode(4), 0); CHECK_EQ_INT(words[count-1], 0xa1);
    CHECK_EQ_INT(lcd_set_mode(5), 0); CHECK_EQ_INT(words[count-1], 0xa5);
    unsigned saved = count;
    CHECK_EQ_INT(lcd_set_mode(5), 0); CHECK_EQ_INT(count, saved);
    CHECK_EQ_INT(lcd_set_mode(6), 0); CHECK_EQ_INT(words[saved], 0xa7); CHECK_EQ_INT(words[saved+1], 0xa4);
    saved = count;
    CHECK_EQ_INT(lcd_set_mode(8), -1); CHECK_EQ_INT(count, saved);
    count = 0;
    lcd_clear();
    CHECK_EQ_INT(count, 3 + 8 * 135); CHECK_EQ_INT(words[0], 0xa4);
    CHECK_EQ_INT(words[1], 0xa6); CHECK_EQ_INT(words[2], 0xa0);
    for (unsigned page = 0; page < 8; ++page)
        for (unsigned x = 0; x < 132; ++x) CHECK_EQ_INT(words[3 + page * 135 + 3 + x], 0x100);
    CHECK(GPIO_BIT(PORTD, 8));
    stuck = 1;
    CHECK_EQ_INT(lcd_set_mode(1), -1); CHECK_EQ_INT(lcd_timeouts(), 1);
    CHECK(GPIO_BIT(PORTD, 8));
    stuck = 0;
    CHECK_EQ_INT(lcd_set_mode(0), 0); CHECK_EQ_INT(lcd_timeouts(), 1);
    CHECK_EQ_INT(words[count-3], 0xa0); CHECK_EQ_INT(words[count-2], 0xa6); CHECK_EQ_INT(words[count-1], 0xa4);
    uint8_t pixels[128] = { 0 };
    stuck = 1;
    CHECK_EQ_INT(lcd_bytes(0, pixels, sizeof pixels), -1);
    CHECK_EQ_INT(lcd_timeouts(), 2);       /* abort the run after one timeout */
    CHECK_EQ_INT(GPIO_BIT(PORTD, 8), 1);
    lcd_clear();
    CHECK_EQ_INT(lcd_timeouts(), 3);       /* also abort a full clear */
    CHECK_EQ_INT(GPIO_BIT(PORTD, 8), 1);
    stuck = 0;
    CHECK_EQ_INT(lcd_bytes(0, pixels, sizeof pixels), 0);
    CHECK_EQ_INT(GPIO_BIT(PORTD, 8), 1);
    count = 0;
    stuck = 1;
    lcd_init();
    CHECK_EQ_INT(lcd_timeouts(), 4);
    CHECK(GPIO_BIT(PORTD, 8));
    stuck = 0;
    CHECK_EQ_INT(lcd_bytes(0, pixels, 1), 0);
    /* A retry sends display-on before the first graphics byte. */
    CHECK(count >= 9);
    CHECK_EQ_INT(words[count - 5], 0xaf);
    CHECK_EQ_INT(words[count - 1], 0x100);

    /* The fast-bus path groups data, never addresses, without changing
     * the LCD's exact MSB-first logical nine-bit words or crossing pages. */
    for (unsigned i = 0; i < sizeof pixels; ++i) pixels[i] = (uint8_t)(17u * i + 3u);
    count = operations = burst27 = 0;
    CHECK_EQ_INT(lcd_bytes(124, pixels, 128), 0);
    CHECK_EQ_INT(count, 134);
    CHECK_EQ_INT(operations, 134);
    uint16_t expected[134];
    for (unsigned i = 0; i < count; ++i) expected[i] = words[i];
    lcd_fast_spi();
    count = operations = burst27 = 0;
    CHECK_EQ_INT(lcd_bytes(124, pixels, 128), 0);
    CHECK_EQ_INT(count, 134);
    CHECK_EQ_INT(burst27, 42);
    CHECK_EQ_INT(operations, 50);
    for (unsigned i = 0; i < count; ++i) CHECK_EQ_INT(words[i], expected[i]);

    stuck27 = 1;
    CHECK_EQ_INT(lcd_bytes(0, pixels, 4), -1);
    CHECK_EQ_INT(lcd_timeouts(), 5);
    CHECK(GPIO_BIT(PORTD, 8));
    stuck27 = 0;
    return check_summary("test_lcd");
}
