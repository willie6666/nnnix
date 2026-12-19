/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Initialisation sequence from the board vendor's sample (bias, contrast,
 * mapping, display on). */
#include "lcd.h"
#include "../arch/nuc140/regs.h"
#ifdef NNNIX_HOST
volatile uint32_t *host_reg(uint32_t addr);
#undef REG
#define REG(a) (*host_reg(a))
#define regs_unlock() ((void)0)
#define regs_lock() ((void)0)
#define gpio_mode(p, n, mode) ((void)0)
#endif

#define SPI3_BASE 0x40134000u
#define DIVIDER   7u                 /* 50.19 MHz / 16 = 3.1 MHz */

static void cs(int active)
{
    GPIO_BIT(PORTD, 8) = !active;
}

/* A timed-out transfer aborts the selected run. Do not issue more commands
 * with CS asserted, and force the next mode change to re-send all fields. */
static uint32_t timeouts;
static uint8_t setup_pending;
static uint8_t mode_cache;           /* last successful NN_LCD_*; 0xff after an error */
uint32_t lcd_timeouts(void) { return timeouts; }

static int send(uint32_t v, unsigned bits)
{
    SPI_TX0(SPI3_BASE) = v;
    SPI_CNTRL(SPI3_BASE) = BIT(2) | (bits << 3) | 1u;
    uint32_t n = 0;
    while (SPI_CNTRL(SPI3_BASE) & 1u)
        if (++n == 10000u) { ++timeouts; mode_cache = 0xff; cs(0); return -1; }
    return 0;
}

static inline int send9(uint32_t v) { return send(v, 9); }

static int address(uint8_t page, uint8_t column)
{
    return send9(0xb0u | page) || send9(0x10u | (column >> 4)) || send9(column & 0x0fu) ? -1 : 0;
}

/* A failed boot command (notably display-on) must be retried before
 * rendering. Calls after boot already hold the console LCD lock. */
static int ensure_panel(void)
{
    if (!setup_pending) return 0;
    cs(1);
    if (send9(0xeb) || send9(0x81) || send9(0xa0) || send9(0xc0) || send9(0xaf)) return -1;
    cs(0);
    mode_cache = 0xff;
    setup_pending = 0;
    return 0;
}

void lcd_init(void)
{
    regs_unlock();
    CLK_APBCLK |= BIT(15);                          /* SPI3 clock */
    CLK_CLKSEL1 |= BIT(7);                          /* from HCLK */
    regs_lock();
    cs(0);
    gpio_mode(PORTD, 8, GPIO_OUTPUT);               /* chip select as a plain GPIO */
    SYS_GPD_MFP |= BIT(9) | BIT(11);                /* SPI3 CLK, MOSI */
    SPI_CNTRL(SPI3_BASE) = BIT(2) | (9u << 3);      /* master, mode 0, 9-bit frames */
    SPI_DIVIDER(SPI3_BASE) = DIVIDER;
    SPI_SSR(SPI3_BASE) = 0;
    setup_pending = 1;
    lcd_clear();
}

void lcd_fast_spi(void) { SPI_DIVIDER(SPI3_BASE) = 1u; }

void lcd_clear(void)
{
    SPI_DIVIDER(SPI3_BASE) = DIVIDER;               /* a gray program may have left it faster (nngray4.h) */
    if (ensure_panel()) return;
    cs(1);
    if (send9(0xa4) || send9(0xa6) || send9(0xa0)) return;
    mode_cache = 0;
    for (uint8_t page = 0; page < 8; ++page) {
        if (address(page, 0)) return;
        for (int i = 0; i < 132; ++i) if (send9(0x100u)) return;
    }
    cs(0);
}

int lcd_set_mode(unsigned mode)
{
    if (mode > 7 || ensure_panel()) return -1;
    if (mode == mode_cache) return 0;
    cs(1);
    /* Do not resend the scan-rate command on every PWM edge. */
    unsigned change = mode_cache == 0xff ? 7u : mode ^ mode_cache;
    if (((change & 4u) && send9((mode & 4u) ? 0xa1 : 0xa0)) ||
        ((change & 2u) && send9((mode & 2u) ? 0xa7 : 0xa6)) ||
        ((change & 1u) && send9((mode & 1u) ? 0xa5 : 0xa4))) return -1;
    cs(0);
    mode_cache = (uint8_t)mode;
    return 0;
}

/* Logical x is controller column 129 - x: a run from x_hi downwards goes out
 * in the controller's (rising) order. */
int lcd_run_begin(int page, int x_hi)
{
    if (ensure_panel()) return -1;
    cs(1);
    return address((uint8_t)page, (uint8_t)(129 - x_hi));
}

int lcd_run_byte(uint8_t b) { return send9(0x100u | b); }
void lcd_run_end(void) { cs(0); }

int lcd_bytes(uint32_t off, const uint8_t *p, uint32_t n)
{
    if (ensure_panel()) return -1;
    cs(1);
    while (n && off < LCD_FRAME) {
        uint32_t x = off % 128u, run = 128u - x;
        if (run > n) run = n;
        /* x..x+run-1 are controller columns 129-x down to 130-x-run: write
         * upwards from the lowest, so the bytes go out in reverse. */
        if (address((uint8_t)(off / 128u), (uint8_t)(130u - x - run))) return -1;
        uint32_t i = run;
        if (SPI_DIVIDER(SPI3_BASE) == 1u) {
            /* The panel counts nine clocks per word while CS stays low.
             * This does not change the bits or their direction, only the
             * SPI controller's number of GO operations. */
            while (i >= 3u) {
                uint32_t triple = 0x04020100u | (uint32_t)p[i - 1u] << 18 |
                                  (uint32_t)p[i - 2u] << 9 | p[i - 3u];
                if (send(triple, 27)) return -1;
                i -= 3u;
            }
        }
        while (i--) if (send9(0x100u | p[i])) return -1;
        off += run;
        p += run;
        n -= run;
    }
    cs(0);
    return 0;
}
