/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Initialisation sequence from the board vendor's sample (bias, contrast,
 * mapping, display on). */
#include "lcd.h"
#include "../arch/nuc140/regs.h"
#ifdef NNNIX_HOST
volatile uint32_t *host_reg(uint32_t addr);
#undef REG
#define REG(a) (*host_reg(a))
#endif

#define SPI3_BASE 0x40134000u
#define DIVIDER   7u                 /* 50.19 MHz / 16 = 3.1 MHz */

static void cs(int active)
{
    if (active) GPIO_DOUT(PORTD) &= ~BIT(8);
    else GPIO_DOUT(PORTD) |= BIT(8);
}

/* A transfer the controller never finished cannot be reported to whoever
 * draws; it is counted for the kernel daemon's statistics line. */
static uint32_t timeouts;
static uint8_t mode_cache;           /* last successful NN_LCD_*; 0xff after an error */
uint32_t lcd_timeouts(void) { return timeouts; }

static void send9(uint32_t v)
{
    SPI_TX0(SPI3_BASE) = v;
    SPI_CNTRL(SPI3_BASE) = BIT(2) | (9u << 3) | 1u;
    uint32_t n = 0;
    while (SPI_CNTRL(SPI3_BASE) & 1u)
        if (++n == 10000u) { ++timeouts; return; }
}

static void command(uint8_t c) { send9(c); }
static void data(uint8_t d) { send9(0x100u | d); }

static void address(uint8_t page, uint8_t column)
{
    command((uint8_t)(0xb0u | page));
    command((uint8_t)(0x10u | (column >> 4)));
    command((uint8_t)(column & 0x0fu));
}

void lcd_init(void)
{
    regs_unlock();
    CLK_APBCLK |= BIT(15);                          /* SPI3 clock */
    CLK_CLKSEL1 |= BIT(7);                          /* from HCLK */
    regs_lock();
    GPIO_DOUT(PORTD) |= BIT(8);
    gpio_mode(PORTD, 8, GPIO_OUTPUT);               /* chip select as a plain GPIO */
    SYS_GPD_MFP |= BIT(9) | BIT(11);                /* SPI3 CLK, MOSI */
    SPI_CNTRL(SPI3_BASE) = BIT(2) | (9u << 3);      /* master, mode 0, 9-bit frames */
    SPI_DIVIDER(SPI3_BASE) = DIVIDER;
    SPI_SSR(SPI3_BASE) = 0;
    cs(1);
    command(0xeb);                                  /* bias */
    command(0x81);                                  /* contrast, followed by its value */
    command(0xa0);
    command(0xc0);                                  /* mapping */
    command(0xaf);                                  /* display on */
    cs(0);
    lcd_clear();
}

void lcd_fast_spi(void) { SPI_DIVIDER(SPI3_BASE) = 1u; }

void lcd_clear(void)
{
    SPI_DIVIDER(SPI3_BASE) = DIVIDER;               /* a gray program may have left it faster (nngray4.h) */
    cs(1);
    uint32_t before = timeouts;
    command(0xa4);                                  /* restore RAM pixels after an override */
    command(0xa6);                                  /* normal polarity */
    command(0xa0);                                  /* default controller scan rate */
    mode_cache = timeouts == before ? 0 : 0xff;
    for (uint8_t page = 0; page < 8; ++page) {
        address(page, 0);
        for (int i = 0; i < 132; ++i) data(0);
    }
    cs(0);
}

int lcd_set_mode(unsigned mode)
{
    if (mode > 7) return -1;
    if (mode == mode_cache) return 0;
    uint32_t before = timeouts;
    cs(1);
    /* Change scan rate only when requested. Re-sending A0/A1 at every PWM
     * edge could itself disturb the timing being investigated. */
    if (mode_cache == 0xff || ((mode ^ mode_cache) & 4u)) command((mode & 4u) ? 0xa1 : 0xa0);
    if (mode_cache == 0xff || ((mode ^ mode_cache) & 2u)) command((mode & 2u) ? 0xa7 : 0xa6);
    if (mode_cache == 0xff || ((mode ^ mode_cache) & 1u)) command((mode & 1u) ? 0xa5 : 0xa4);
    cs(0);
    mode_cache = timeouts == before ? (uint8_t)mode : 0xff;
    return timeouts == before ? 0 : -1;
}

/* Logical x is controller column 129 - x: a run from x_hi downwards goes out
 * in the controller's (rising) order. */
void lcd_run_begin(int page, int x_hi)
{
    cs(1);
    address((uint8_t)page, (uint8_t)(129 - x_hi));
}

void lcd_run_byte(uint8_t b) { data(b); }
void lcd_run_end(void) { cs(0); }

void lcd_bytes(uint32_t off, const uint8_t *p, uint32_t n)
{
    cs(1);
    while (n && off < LCD_FRAME) {
        uint32_t x = off % 128u, run = 128u - x;
        if (run > n) run = n;
        /* x..x+run-1 are controller columns 129-x down to 130-x-run: write
         * upwards from the lowest, so the bytes go out in reverse. */
        address((uint8_t)(off / 128u), (uint8_t)(130u - x - run));
        for (uint32_t i = run; i--;) data(p[i]);
        off += run;
        p += run;
        n -= run;
    }
    cs(0);
}
