/* SPDX-License-Identifier: GPL-3.0-or-later */
/* nngray4.h and grayshow: the 1-bit picture of each phase against the
 * Bayer-offset rule, each pixel's dark share over a cycle, the share of each
 * shade per phase, the show schedule on a simulated clock (page order, lead,
 * restart, mode and SPI divider), the drawing helpers, and the four screens.
 * Writes build/host/grayshow-N.pgm, the screens as the eye averages them. */
#define NNGRAY4_FAST_TICKS
#define main grayshow_main
#include "../../sdk/examples/grayshow.c"
#undef main
#include "../../drivers/font3x5.h"
#include "check.h"
#include <stdio.h>
#include <stdlib.h>

static const struct nn_lib library = {.font3x5 = font3x5};
const struct nn_lib *__nn_lib = &library;

/* SysTick at 50 MHz with a 1 ms tick, SPI3's control and divider. */
static uint64_t now_us;
static uint32_t cvr, rvr = 49999, spi_cntrl, spi_div = 7, other;
static unsigned oversleep;                 /* add this much to the next sleep */

volatile uint32_t *host_reg(uint32_t addr)
{
    if (addr == 0xe000e018u) { cvr = rvr - (uint32_t)(now_us % 1000u) * 50u; return &cvr; }
    if (addr == 0xe000e014u) return &rvr;
    if (addr == NNGRAY4_SPI3) return &spi_cntrl;
    if (addr == NNGRAY4_SPI3 + 4u) return &spi_div;
    return &other;
}

static uint8_t screen_mem[1024];
static unsigned pos, lcdmode = 99;
struct record { unsigned offset; uint64_t at; };
static struct record log_[64];
static unsigned nlog;

intptr_t host_syscall(int n, intptr_t a, intptr_t b, intptr_t c)
{
    switch (n) {
    case SYS_UPTIME: ++now_us; return (intptr_t)(now_us / 1000u);
    case SYS_SLEEP: now_us += (uint64_t)a * 1000u + oversleep; oversleep = 0; return 0;
    case SYS_LCDMODE: lcdmode = (unsigned)a; return 0;
    case SYS_LSEEK: CHECK_EQ_INT(a, 7); CHECK_EQ_INT(c, SEEK_SET); pos = (unsigned)b; return b;
    case SYS_WRITE:
        CHECK_EQ_INT(a, 7);
        CHECK(pos + (unsigned)c <= 1024);
        memcpy(screen_mem + pos, (const void *)b, (size_t)c);
        if (nlog < 64) log_[nlog++] = (struct record){pos, now_us};
        pos += (unsigned)c;
        now_us += 80;                      /* about a page at 12.5 MHz */
        return c;
    }
    CHECK(0);
    return -1;
}

static unsigned level_at(const uint8_t *planes, unsigned x, unsigned y)
{
    unsigned at = x + (y / 8) * 128, bit = y % 8;
    return (planes[at] >> bit & 1u) | (planes[NNGRAY_FRAME + at] >> bit & 1u) << 1;
}

static const uint8_t bayer_ref[8][8] = {
    { 0, 32,  8, 40,  2, 34, 10, 42}, {48, 16, 56, 24, 50, 18, 58, 26},
    {12, 44,  4, 36, 14, 46,  6, 38}, {60, 28, 52, 20, 62, 30, 54, 22},
    { 3, 35, 11, 43,  1, 33,  9, 41}, {51, 19, 59, 27, 49, 17, 57, 25},
    {15, 47,  7, 39, 13, 45,  5, 37}, {63, 31, 55, 23, 61, 29, 53, 21},
};

/* The rule written another way: the pixel's slot is (phase + its Bayer
 * value * 3 / 64) mod 3; it is dark while the slot is below its level. */
static int expect_dark(unsigned level, unsigned phase, unsigned x, unsigned y)
{
    return (phase + bayer_ref[y % 8][x % 8] * 3u / 64u) % 3u < level;
}

static void masks(void)
{
    CHECK_EQ_INT(memcmp(nngray4_bayer, bayer_ref, sizeof bayer_ref), 0);
    for (unsigned phase = 0; phase < NNGRAY4_PHASES; ++phase) {
        uint8_t dark1[8], dark2[8];
        nngray4_masks(phase, dark1, dark2);
        for (unsigned y = 0; y < 8; ++y)
            for (unsigned x = 0; x < 8; ++x) {
                CHECK_EQ_INT(dark1[x] >> y & 1u, expect_dark(1, phase, x, y));
                CHECK_EQ_INT(dark2[x] >> y & 1u, expect_dark(2, phase, x, y));
            }
        /* Both old output assignments happened for each column in order. */
        nngray4_masks(phase, dark1, dark1);
        CHECK_EQ_INT(memcmp(dark1, dark2, sizeof dark1), 0);
    }
}

static void phases(void)
{
    uint8_t *planes = malloc(NNGRAY_BYTES), out[128];
    for (unsigned y = 0; y < 64; ++y)
        for (unsigned x = 0; x < 128; ++x) nngray_put(planes, (int)x, (int)y, hash(x, y) % 4u);
    unsigned per_phase[3][4] = {{0}}, area[4] = {0};
    static unsigned total[64][128];
    memset(total, 0, sizeof total);
    for (unsigned phase = 0; phase < 3; ++phase)
        for (unsigned page = 0; page < 8; ++page) {
            nngray4_page(out, planes, page, phase);
            for (unsigned x = 0; x < 128; ++x)
                for (unsigned b = 0; b < 8; ++b) {
                    unsigned y = page * 8 + b, level = level_at(planes, x, y), d = out[x] >> b & 1u;
                    CHECK_EQ_INT(d, expect_dark(level, phase, x, y));
                    total[y][x] += d;
                    per_phase[phase][level] += d;
                    if (phase == 0) ++area[level];
                }
        }
    for (unsigned y = 0; y < 64; ++y)
        for (unsigned x = 0; x < 128; ++x) CHECK_EQ_INT(total[y][x], level_at(planes, x, y));
    /* Every phase carries close to level/3 of each shade's area: no phase
     * where a whole shade goes dark or light together. */
    for (unsigned level = 1; level < 3; ++level)
        for (unsigned phase = 0; phase < 3; ++phase) {
            int ideal = (int)(area[level] * level / 3u);
            CHECK(abs((int)per_phase[phase][level] - ideal) <= (int)area[level] / 12);
        }
    free(planes);
}

static void schedule(void)
{
    uint8_t *planes = malloc(NNGRAY_BYTES);
    for (unsigned y = 0; y < 64; ++y)
        for (unsigned x = 0; x < 128; ++x) nngray_put(planes, (int)x, (int)y, (x / 32u + y / 16u) % 4u);
    struct nngray4 g;
    now_us = 123456;
    CHECK_EQ_INT(nngray4_start(&g, 7), 0);
    CHECK_EQ_INT(lcdmode, NN_LCD_FAST);
    CHECK_EQ_INT(spi_div, NNGRAY4_DIV);
    CHECK_EQ_INT(g.period, NNGRAY4_US);
    for (unsigned k = 0; k < 6; ++k) {
        uint32_t due = g.next;
        nlog = 0;
        CHECK_EQ_INT(nngray4_show(&g, planes), (int)(k % 3u));
        CHECK_EQ_INT(nlog, 8);
        for (unsigned page = 0; page < 8; ++page) CHECK_EQ_INT(log_[page].offset, page * 128u);
        /* Page 0 goes out within the lead, pages 1-7 from the phase on. */
        CHECK((uint32_t)log_[0].at >= due - NNGRAY4_LEAD_US && (uint32_t)log_[0].at < due);
        CHECK((uint32_t)log_[1].at >= due && (uint32_t)log_[1].at < due + 1500u);
        CHECK_EQ_INT(g.next, due + NNGRAY4_US);
        uint8_t page[128];
        for (unsigned p = 0; p < 8; ++p) {
            nngray4_page(page, planes, p, k % 3u);
            CHECK_EQ_INT(memcmp(page, screen_mem + p * 128u, 128), 0);
        }
    }
    CHECK_EQ_INT(g.phases, 6);
    CHECK_EQ_INT(g.restarts, 0);
    /* A late wake-up past the margin restarts the schedule from then. */
    oversleep = 3000;
    CHECK_EQ_INT(nngray4_show(&g, planes), 0);
    CHECK_EQ_INT(g.restarts, 1);
    uint32_t before = g.next;
    CHECK_EQ_INT(nngray4_show(&g, planes), 1);
    CHECK_EQ_INT(g.next, before + NNGRAY4_US);
    CHECK_EQ_INT(g.restarts, 1);
    CHECK_EQ_INT(nngray4_stop(&g), 0);
    CHECK_EQ_INT(spi_div, NNGRAY4_KERNEL_DIV);
    CHECK_EQ_INT(lcdmode, NN_LCD_NORMAL);
    free(planes);
}

static void helpers(void)
{
    uint8_t *a = malloc(NNGRAY_BYTES), *b = malloc(NNGRAY_BYTES);
    for (unsigned k = 0; k < 3000; ++k) {
        int x = (int)(hash(k, 1) % 140u) - 6, y0 = (int)(hash(k, 2) % 80u) - 8, y1 = (int)(hash(k, 3) % 80u) - 8;
        unsigned level = hash(k, 4) % 4u;
        memset(a, 0x5a, NNGRAY_BYTES); memset(b, 0x5a, NNGRAY_BYTES);
        vspan(a, x, y0, y1, level);
        for (int y = y0; y < y1; ++y) nngray_put(b, x, y, level);
        CHECK_EQ_INT(memcmp(a, b, NNGRAY_BYTES), 0);
    }
    free(a); free(b);
}

static void screens(void)
{
    for (unsigned s = 0; s < SCREENS; ++s) {
        uint8_t *planes = malloc(NNGRAY_BYTES);         /* exact size: ASan catches overruns */
        memset(planes, 0, NNGRAY_BYTES);
        draw(planes, s, 40);
        unsigned seen[4] = {0};
        for (unsigned y = 0; y < 64; ++y)
            for (unsigned x = 0; x < 128; ++x) ++seen[level_at(planes, x, y)];
        for (unsigned level = 0; level < 4; ++level) CHECK(seen[level] > 40);
        char name[64];
        snprintf(name, sizeof name, "build/host/grayshow-%u.pgm", s + 1);
        FILE *f = fopen(name, "wb");
        if (f) {
            fprintf(f, "P5 128 64 255\n");
            static const uint8_t grey[4] = {255, 170, 85, 0};
            for (unsigned y = 0; y < 64; ++y)
                for (unsigned x = 0; x < 128; ++x) fputc(grey[level_at(planes, x, y)], f);
            fclose(f);
        }
        if (s == 2) {                                    /* the hills move */
            uint8_t *later = malloc(NNGRAY_BYTES);
            draw(later, s, 41);
            CHECK(memcmp(planes, later, NNGRAY_BYTES) != 0);
            free(later);
        }
        free(planes);
    }
}

int main(void)
{
    for (unsigned t = 0; t < 50192; ++t)
        CHECK_EQ_INT(nngray4_subtick(t, 50192), t * 1000u / 50192u);
    masks();
    phases();
    schedule();
    helpers();
    screens();
    return check_summary("test_grayshow");
}
