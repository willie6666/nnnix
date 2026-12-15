/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef NNNIX_SLIDE_UI_H
#define NNNIX_SLIDE_UI_H
#include "game.h"
#include "../lib/fmt.h"
#include "../lib/string.h"
#include "../lib/sys.h"
#include "nngray4.h"

static void invert(int x, int y, int w, int h)
{
    for (int j = y; j < y + h; ++j)
        for (int i = x; i < x + w; ++i) game_pixel(i, j, !game_get(i, j));
}

/* --- gray menus ------------------------------------------------------------ */

/* The menus (sources, folders, songs) in four shades, as the launcher draws
 * them and with sdk/include/nngray4.h's timing: the picture is drawn black
 * and white in game_fb(), and shade() lays gray over parts of it; each scan
 * of the panel shows one of three phases of it, so a gray is that phase's
 * dots. The songs themselves stay black and white at the usual scan. */
#define SHADES 14
enum { UNDER, AROUND, OVER, TINT };     /* gray under the drawing, around it (the drawn turns white), over it, or the drawn in gray */
static struct shade { uint8_t x0, x1, y0, y1, level, how; } shades[SHADES];
static int mx, my, mouse_visible;      /* quarter-pixels, as in the launcher */

static int clamp(int n, int hi)
{
    return n < 0 ? 0 : n > hi ? hi : n;
}

static void menu_mouse_start(void)
{
    game_menu_mouse(1);
    game_pressed();
    game_mouse_dx();
    game_mouse_dy();
    game_menu_click();
    game_menu_wheel();
    mx = GAME_W * 2;
    my = GAME_H * 2;
    mouse_visible = 0;
}

static void menu_mouse_stop(void)
{
    game_menu_mouse(0);
    mouse_visible = 0;
}

#define MOUSE_MOTION 4
static int menu_input(void)
{
    int dx = game_mouse_dx(), dy = game_mouse_dy();
    int clicked = game_menu_click();
    mouse_visible |= dx || dy || clicked;
    mx = clamp(mx + dx, 4 * GAME_W - 1);
    my = clamp(my + dy, 4 * GAME_H - 1);
    return clicked | (dx || dy ? MOUSE_MOTION : 0);
}

static unsigned scroll_top(unsigned top, unsigned n, unsigned rows, int delta)
{
    return (unsigned)clamp((int)top + delta, n > rows ? (int)(n - rows) : 0);
}

static unsigned follow_row(unsigned top, unsigned sel, unsigned rows)
{
    return sel < top ? sel : sel >= top + rows ? sel - rows + 1 : top;
}

static int click_row(unsigned top, unsigned count, unsigned rows, int y, int height)
{
    int py = my >> 2;
    if (mx >= 126 * 4 || py < y || py >= y + (int)rows * height) return -1;
    unsigned i = top + (unsigned)(py - y) / (unsigned)height;
    return i < count ? (int)i : -1;
}

static unsigned shades_n;
static struct { uint32_t next; uint8_t phase, on, failed; } gray;
static uint8_t gray_out[GAME_W];        /* one page for the LCD */

static void shade(int x, int y, int w, int h, unsigned level, unsigned how)
{
    if (shades_n < SHADES) shades[shades_n++] = (struct shade){ (uint8_t)x, (uint8_t)(x + w), (uint8_t)y, (uint8_t)(y + h),
                                                              (uint8_t)level, (uint8_t)how };
}

static void menu_clear(void)
{
    game_clear();
    shades_n = 0;
}

/* Page p of the picture for phase `phase`, in gray_out. */
static void compose(unsigned p, unsigned phase)
{
    const uint8_t (*m)[8] = nngray4_phase_masks[phase];
    memcpy(gray_out, game_fb() + p * GAME_W, GAME_W);
    for (unsigned i = 0; i < shades_n; ++i) {
        const struct shade *s = &shades[i];
        int top = (int)s->y0 - (int)p * 8, bottom = (int)s->y1 - (int)p * 8;
        if (bottom <= 0 || top >= 8) continue;
        unsigned rows = (0xffu << (top > 0 ? top : 0)) & (0xffu >> (bottom < 8 ? 8 - bottom : 0)) & 0xffu;
        for (unsigned x = s->x0; x < s->x1 && x < GAME_W; ++x) {
            unsigned d = rows & (s->level > 2 ? 0xffu : s->level ? m[s->level - 1][x & 7] : 0u), q = gray_out[x];
            gray_out[x] = (uint8_t)(s->how == UNDER ? q | d : s->how == AROUND ? (q & ~rows) | (d & ~q)
                                    : s->how == OVER ? (q & ~rows) | d : (q & ~rows) | (q & d));
        }
    }
    if (mouse_visible) {
        /* Same black outline and white fill as the firmware launcher. */
        static const uint16_t edge[] = { 0x1ff, 0x102, 0x084, 0x048, 0x050, 0x060, 0x040 };
        static const uint8_t fill[] = { 0, 0xfc, 0x78, 0x30, 0x20, 0, 0 };
        unsigned px = (unsigned)mx >> 2, py = (unsigned)my >> 2, at = p * 8;
        if (py >= at + 8 || py + 8 < at) return;
        for (unsigned x = 0; x < sizeof fill && px + x < GAME_W; ++x) {
            unsigned black = (unsigned)edge[x] << (py & 7), white = (unsigned)fill[x] << (py & 7);
            unsigned shift = at - (py & ~7u);
            gray_out[px + x] = (uint8_t)((gray_out[px + x] & ~(white >> shift)) | (black >> shift));
        }
    }
}

static void gray_on(void)
{
    if (gray.on || gray.failed) return;
    if (sys_lcdmode(NN_LCD_FAST) < 0) { gray.failed = 1; return; }    /* an older firmware: dots, no flicker */
    nngray4_divider(NNGRAY4_DIV);
    gray.next = nngray4_micros() + 2u * NNGRAY4_US;
    gray.on = 1;
}

/* Back to the kernel's scan and SPI speed (the songs, and before leaving). */
static void gray_off(void)
{
    if (!gray.on) return;
    nngray4_divider(NNGRAY4_KERNEL_DIV);
    sys_lcdmode(NN_LCD_NORMAL);
    gray.on = 0;
}

/* Show the picture: one cycle of the three phases (31.6 ms), reading the
 * keys between them. Without gray, one phase's dots for 25 ms. */
__attribute__((noinline)) static void gray_show(void)
{
    gray_on();
    if (!gray.on) {
        for (unsigned p = 0; p < 8; ++p) { compose(p, 0); game_write_page((int)p, gray_out); }
        game_wait_until(sys_uptime() + 25u);
        return;
    }
    for (unsigned n = 0; n < NNGRAY4_PHASES; ++n) {
        if ((int32_t)(nngray4_micros() - gray.next) > (int32_t)NNGRAY4_LATE_US) gray.next = nngray4_micros() + 1000u;
        for (unsigned p = 0; p < 8; ++p) {
            compose(p, gray.phase);
            if (p < 2) nngray4_until(p ? gray.next : gray.next - NNGRAY4_LEAD_US);   /* page 0 just before */
            game_write_page((int)p, gray_out);
        }
        gray.next += NNGRAY4_US;
        gray.phase = gray.phase == NNGRAY4_PHASES - 1 ? 0 : gray.phase + 1;
        game_poll();
    }
}

/* The launcher's look: a title on a dark gray bar with a note at its right,
 * rows of 11 pixels (the chosen one black), hints on a light gray band. */
static void menu_bar(const char *title, const char *right)
{
    game_big(3, 2, title);
    if (right) game_text(126 - 4 * (int)strlen(right) + 1, 3, right);
    shade(0, 0, GAME_W, 11, 2, AROUND);
}

static void menu_footer(const char *hint)
{
    game_text(-1, 58, hint);
    shade(0, 56, GAME_W, 8, 1, UNDER);
}

/* 7x6 icons, a row a byte, bit 6 the left column. */
enum { ICON_FOLDER, ICON_SONG, ICON_ADD, ICON_UP, ICON_HERE, ICON_GONE };
static const uint8_t icons[][6] = {
    { 0x70, 0x7f, 0x41, 0x41, 0x41, 0x7f },
    { 0x18, 0x14, 0x12, 0x10, 0x70, 0x70 },
    { 0x00, 0x08, 0x08, 0x3e, 0x08, 0x08 },
    { 0x08, 0x1c, 0x2a, 0x08, 0x08, 0x08 },
    { 0x01, 0x02, 0x44, 0x28, 0x10, 0x00 },
    { 0x00, 0x22, 0x14, 0x08, 0x14, 0x22 },
};

/* Row i (0-3) of a menu: icon, name in the big font, value in dark gray. */
static void menu_row(int i, int chosen, unsigned icon, const char *name, const char *value)
{
    int y = 12 + 11 * i;
    for (int r = 0; r < 6; ++r)
        for (int c = 0; c < 7; ++c) if (icons[icon][r] >> (6 - c) & 1) game_pixel(3 + c, y + 3 + r, 1);
    game_big(13, y + 2, name);
    if (value) {
        int w = 4 * (int)strlen(value);
        game_text(GAME_W - 3 - w, y + 3, value);
        if (!chosen) shade(GAME_W - 3 - w, y + 3, w, 5, 2, TINT);
    }
    if (chosen) invert(0, y, GAME_W, 11);
}

/* More than four rows: a scroll bar at the right, the launcher's. */
static void menu_scroll(unsigned top, unsigned n, unsigned rows, unsigned first, unsigned span)
{
    if (n <= rows) return;
    unsigned h = span * rows / n;
    if (h < 2) h = 2;
    unsigned y = first + (span - h) * top / (n - rows);
    shade(126, (int)first, 2, (int)span, 1, OVER);
    shade(126, (int)y, 2, (int)h, 2, OVER);
}

/* s in at most n characters (n < 24): its end kept with ".." in front
 * (end), or its start with ".." after. */
static const char *fit(char out[24], const char *s, unsigned n, int end)
{
    size_t len = strlen(s);
    if (len <= n) return s;
    if (end) { out[0] = out[1] = '.'; strcpy(out + 2, s + len - (n - 2)); }
    else { memcpy(out, s, n - 2); strcpy(out + n - 2, ".."); }
    return out;
}

/* A system error as a note: "NO DEVICE". */
static void error_note(char *note, int e)
{
    nn_snprintf(note, 24, "%s", errstr(e));
    for (char *c = note; *c; ++c) if (*c >= 'a' && *c <= 'z') *c = (char)(*c - 32);
}

#endif
