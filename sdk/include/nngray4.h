/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Four shades on the NUC140 LCD, the way the user picked on the board with
 * graysync (docs/GRAYSYNC.md, 2026-12-14):
 *
 * - the controller scans at 95 Hz (sys_lcdmode NN_LCD_FAST);
 * - one picture per scan, 10549 us apart (94.80 Hz on that panel);
 * - a 3-phase cycle: level 0 white, 1 dark in one phase of three, 2 in two,
 *   3 always dark;
 * - each pixel's phases start at an offset from an 8x8 Bayer cell, so every
 *   phase carries about a third of each shade (the MIX rows, which flicker
 *   far less than all pixels switching together);
 * - SPI3 at 12.5 MHz (divider 1) while gray runs, so each write is short.
 *
 * Nothing restarts the panel's scan, so about every 20 s, at uneven times,
 * a few lines sweep down showing wrong shades for a moment. Retune the
 * period (g.period) if a panel's own clock differs.
 *
 * Pixels go in two bitplanes, the layout of nngray.h (2048 bytes): plane 0
 * holds bit 0 of each level, plane 1 bit 1; use nngray_put(), or write the
 * bytes directly (page-major, 128 bytes a page, bit 0 the top row).
 *
 *   struct nngray4 g;
 *   nngray4_start(&g, lcd);                  // lcd: /dev/lcd, O_WRONLY
 *   for (;;) {
 *       int shown = nngray4_show(&g, planes);  // waits for its phase
 *       if (shown < 0) break;
 *       if (shown == NNGRAY4_PHASES - 1) draw(planes);  // between cycles
 *   }
 *   nngray4_stop(&g);                        // 76 Hz, the kernel's SPI speed
 *
 * nngray4_show() builds and writes one page at a time from a 128-byte
 * buffer in the struct, so no second frame is needed. Work between two calls
 * has to fit in a phase less the write (several ms); drawing only after the
 * last phase of a cycle keeps every cycle one consistent picture.
 */
#ifndef NNNIX_NNGRAY4_H
#define NNNIX_NNGRAY4_H
#include "nnnix.h"
#include "nngray.h"

#define NNGRAY4_PHASES  3u
#define NNGRAY4_US      10549u   /* 94.80 Hz: the user's panel at 95 Hz */
#define NNGRAY4_LEAD_US 600u     /* page 0 goes out this long before a phase */
#define NNGRAY4_LATE_US 500u     /* later than this: restart the schedule */
#define NNGRAY4_DIV     1u       /* SPI3: PCLK / (2 * (1 + 1)) = 12.5 MHz */
#define NNGRAY4_KERNEL_DIV 7u    /* drivers/lcd.c: 3.1 MHz */
#define NNGRAY4_SPI3    0x40134000u

#ifndef NNGRAY4_REG
#ifdef NNNIX_HOST
volatile uint32_t *host_reg(uint32_t addr);
#define NNGRAY4_REG(a) (*host_reg(a))
#else
#define NNGRAY4_REG(a) (*(volatile uint32_t *)(uintptr_t)(a))
#endif
#endif

struct nngray4 {
    int lcd;
    unsigned phase;              /* the phase the next show writes */
    uint32_t period, next;       /* us; when the next phase starts */
    uint32_t phases, restarts;   /* counts for a summary */
    uint8_t page[128];
};

/* Rows dark at levels 1 and 2, per phase and column x & 7. Values
 * follow (phase + Bayer[y][x] * 3 / 64) % 3 < level (see test_grayshow). */
static const uint8_t nngray4_phase_masks[NNGRAY4_PHASES][2][8] = {
    { { 0x55, 0x22, 0x55, 0x08, 0x55, 0x22, 0x55, 0x80 }, { 0x55, 0xbb, 0x55, 0xef, 0x55, 0xbb, 0x55, 0xff } },
    { { 0xaa, 0x44, 0xaa, 0x10, 0xaa, 0x44, 0xaa, 0x00 }, { 0xff, 0x66, 0xff, 0x18, 0xff, 0x66, 0xff, 0x80 } },
    { { 0x00, 0x99, 0x00, 0xe7, 0x00, 0x99, 0x00, 0x7f }, { 0xaa, 0xdd, 0xaa, 0xf7, 0xaa, 0xdd, 0xaa, 0x7f } },
};

/* Kept for SDK source compatibility with clients that use the Bayer cell.
 * The renderer uses the smaller precomputed phase table above. */
static const uint8_t nngray4_bayer[8][8] = {
    { 0, 32,  8, 40,  2, 34, 10, 42}, {48, 16, 56, 24, 50, 18, 58, 26},
    {12, 44,  4, 36, 14, 46,  6, 38}, {60, 28, 52, 20, 62, 30, 54, 22},
    { 3, 35, 11, 43,  1, 33,  9, 41}, {51, 19, 59, 27, 49, 17, 57, 25},
    {15, 47,  7, 39, 13, 45,  5, 37}, {63, 31, 55, 23, 61, 29, 53, 21},
};

/* For a phase and column x & 7: the rows (bits) dark at level 1 (dark1)
 * and at level 2 (dark2). Level 3 is always dark, level 0 never. */
static inline void nngray4_masks(unsigned phase, uint8_t dark1[8], uint8_t dark2[8])
{
    for (unsigned x = 0; x < 8; ++x) {
        uint8_t a = 0, b = 0;
        for (unsigned y = 0; y < 8; ++y) {
            unsigned slot = phase + nngray4_bayer[y][x] * NNGRAY4_PHASES / 64u;
            if (slot >= NNGRAY4_PHASES) slot -= NNGRAY4_PHASES;
            if (slot < 1) a |= (uint8_t)(1u << y);
            if (slot < 2) b |= (uint8_t)(1u << y);
        }
        dark1[x] = a; dark2[x] = b;
    }
}

/* One page (128 bytes) of the 1-bit picture for a phase. */
static inline void nngray4_page(uint8_t *out, const uint8_t *planes, unsigned page, unsigned phase)
{
    const uint8_t (*m)[8] = nngray4_phase_masks[phase];
    const uint8_t *lo = planes + page * 128u, *hi = lo + NNGRAY_FRAME;
    for (unsigned x = 0; x < 128; ++x) {
        uint8_t l = lo[x], h = hi[x];
        out[x] = (uint8_t)((l & h) | (l & m[0][x & 7]) | (h & m[1][x & 7]));
    }
}

static inline uint32_t nngray4_subtick(uint32_t elapsed, uint32_t period)
{
#ifdef NNGRAY4_FAST_TICKS
    /* NUC140 at 50.192 MHz. floor(2^22 * 1000 / 50192) is 83565.
     * The product fits in 32 bits and the estimate is at most one low. */
    if (period == 50192u) {
        uint32_t us = (elapsed * 83565u) >> 22;
        return us + ((us + 1u) * 50192u <= elapsed * 1000u);
    }
#endif
    return elapsed * 1000u / period;
}

static inline uint32_t nngray4_micros(void)
{
    uint32_t a, b, ticks;
    do { a = sys_uptime(); ticks = NNGRAY4_REG(0xe000e018u); b = sys_uptime(); } while (a != b);
    uint32_t period = NNGRAY4_REG(0xe000e014u) + 1u;
    return a * 1000u + nngray4_subtick(period - 1u - ticks, period);
}

static inline uint32_t nngray4_until(uint32_t deadline)
{
    for (;;) {
        uint32_t now = nngray4_micros();
        int32_t left = (int32_t)(deadline - now);
        if (left <= 0) return now;
        if (left > 1500) sys_sleep((uint32_t)(left - 500) / 1000u);
    }
}

/* Between transfers only: the caller holds /dev/lcd. */
static inline void nngray4_divider(unsigned div)
{
    unsigned n = 0;
    while ((NNGRAY4_REG(NNGRAY4_SPI3) & 1u) && ++n < 10000u) {}
    NNGRAY4_REG(NNGRAY4_SPI3 + 4u) = div;
}

static inline int nngray4_start(struct nngray4 *g, int lcd)
{
    g->lcd = lcd;
    g->phase = 0;
    g->period = NNGRAY4_US;
    g->phases = g->restarts = 0;
    int e = sys_lcdmode(NN_LCD_FAST);
    if (e < 0) return e;
    nngray4_divider(NNGRAY4_DIV);
    g->next = nngray4_micros() + 2u * g->period;
    return 0;
}

static inline int nngray4_stop(struct nngray4 *g)
{
    nngray4_divider(NNGRAY4_KERNEL_DIV);
    return g->lcd >= 0 ? sys_lcdmode(NN_LCD_NORMAL) : 0;
}

static inline int nngray4__write(struct nngray4 *g, unsigned page)
{
    int e = sys_lseek(g->lcd, (int32_t)(page * 128u), SEEK_SET);
    if (e < 0) return e;
    int n = sys_write(g->lcd, g->page, 128);
    return n == 128 ? 0 : n < 0 ? n : SYS_EIO;
}

/* Wait for the next phase and show it: page 0 just before (the scan has
 * passed it), pages 1-7 at the start, ahead of the scan. Returns the phase
 * shown (0..2) or a negative error. */
/* A client can compose a single page instead of keeping a second plane. */
static inline int nngray4_show_pages(struct nngray4 *g,
                                    void (*compose)(uint8_t *, const uint8_t *, unsigned, unsigned),
                                    const uint8_t *frame)
{
    unsigned phase = g->phase;
    compose(g->page, frame, 0, phase);
    nngray4_until(g->next - NNGRAY4_LEAD_US);
    int e = nngray4__write(g, 0);
    if (e < 0) return e;
    uint32_t at = nngray4_until(g->next);
    if ((int32_t)(at - g->next) > (int32_t)NNGRAY4_LATE_US) { g->next = at; ++g->restarts; }
    for (unsigned page = 1; page < 8; ++page) {
        compose(g->page, frame, page, phase);
        e = nngray4__write(g, page);
        if (e < 0) return e;
    }
    g->next += g->period;
    g->phase = phase + 1 == NNGRAY4_PHASES ? 0 : phase + 1;
    ++g->phases;
    return (int)phase;
}

static inline int nngray4_show(struct nngray4 *g, const uint8_t *planes)
{
    return nngray4_show_pages(g, nngray4_page, planes);
}
#endif
