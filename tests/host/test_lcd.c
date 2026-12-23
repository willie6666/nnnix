/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <stdint.h>
#include "../../drivers/lcd.h"
#include "../../arch/nuc140/regs.h"
#include "check.h"
#include "../../lib/sys.h"
#include "../../lib/gray4_masks.h"
#include "../../arch/nuc140/arch.h"
void TMR1_IRQHandler(void);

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
static const uint8_t nngray4_bayer[8][8] = {
    { 0, 32,  8, 40,  2, 34, 10, 42}, {48, 16, 56, 24, 50, 18, 58, 26},
    {12, 44,  4, 36, 14, 46,  6, 38}, {60, 28, 52, 20, 62, 30, 54, 22},
    { 3, 35, 11, 43,  1, 33,  9, 41}, {51, 19, 59, 27, 49, 17, 57, 25},
    {15, 47,  7, 39, 13, 45,  5, 37}, {63, 31, 55, 23, 61, 29, 53, 21},
};

static void test_scan(void)
{
    static uint8_t planes[7][2][64];
    struct nn_lcdscan scan = { .planes = (const uint8_t (*)[2][64])planes };
    CHECK_EQ_INT(lcd_scan(&scan), -1); /* not yet in fast scan mode */
    CHECK_EQ_INT(lcd_set_mode(4), 0);
    lcd_fast_spi();
    CHECK_EQ_INT(lcd_scan(&scan), 0);
    CHECK_EQ_INT(REG(0x40010024u), (int)(((uint64_t)HCLK_HZ * NNGRAY4_US + 500000) / 1000000));
    CHECK_EQ_INT(REG(0xe000e100u), 1u << 9);
    scan.pages = 0x18; /* crosshair spans pages 3 and 4 */
    scan.slot[2] = 2;
    scan.slot[3] = 3;
    for (unsigned j = 0; j < 64; ++j)
        for (unsigned i = 0; i < 7; ++i) {
            planes[i][0][j] = (uint8_t)(17 * j + 31 * i);
            planes[i][1][j] = (uint8_t)(91 * j + 69 * i);
        }
    for (unsigned tick = 0; tick < 18; ++tick) {
        /* The foreground can hold its old planes indefinitely (e.g. while
         * waiting for flash); the timer must still emit every gray phase. */
        if (tick == 5) scan.slot[2] = 6; /* publish a different completed pair */
        count = 0;
        TMR1_IRQHandler();
        CHECK_EQ_INT(count, 2 * 131);
        for (unsigned p = 3; p < 5; ++p) {
            unsigned base = (p - 3u) * 131u, bank = scan.slot[p - 1u];
            CHECK_EQ_INT(words[base], 0xb0 + (int)p);
            for (unsigned x = 0; x < 128; ++x) {
                unsigned l = planes[bank][0][x/2], h = planes[bank][1][x/2];
                unsigned expect = 0;
                for (unsigned y = 0; y < 8; ++y) {
                    unsigned bit = 1u << y, level = !!(l & bit) + 2u * !!(h & bit);
                    unsigned phase = (tick % 3 + nngray4_bayer[y][x & 7] * 3 / 64) % 3;
                    if (phase < level) expect |= bit;
                }
                unsigned cross = p == 3 && x == 64 ? 0xc0
                    : p == 4 && x >= 62 && x <= 66 ? (x == 64 ? 7 : 1) : 0;
                expect = (expect & ~cross) | (cross & ~h);
                CHECK_EQ_INT(words[base + 130u - x], 256 + expect);
            }
        }
    }
    scan.slot[2] = 255; /* malformed pairing cannot index outside the buffer */
    count = 0;
    TMR1_IRQHandler();
    CHECK_EQ_INT(count, 131);
    scan.pages = 0;
    count = 0;
    TMR1_IRQHandler();
    CHECK_EQ_INT(count, 0);
    scan.pages = 0x18;
    CHECK_EQ_INT(lcd_set_mode(0), 0); /* implies stopping the timer */
    CHECK_EQ_INT(REG(0x40010020u), 0);
    count = 0;
    TMR1_IRQHandler();
    CHECK_EQ_INT(count, 0);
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
    test_scan();
    return check_summary("test_lcd");
}
