/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef NNNIX_MENU_H
#define NNNIX_MENU_H
#include <stddef.h>
#include <stdint.h>
#include "../lib/sys.h"

#if defined(NNNIX_COMPACT) && !defined(NNNIX_COMPACT_DIAG) && !defined(NNNIX_HOST)
#define MENU_EXTERNAL
#endif

enum { MENU_IDLE, MENU_SHELL, MENU_LOAD, MENU_FONT };
struct menu {
    struct task *worker;
    uint32_t refresh;
    uint8_t page, tile, row, field, busy, running, last_key;
    uint8_t first;                       /* first visible Games row (of five) */
    uint8_t pointer, buttons;            /* the mouse pointer is shown; its buttons held */
    uint16_t px, py;                     /* pointer position in quarter pixels */
    int error;
    union {
        struct nn_netcfg edit;
        struct { uint32_t elapsed, start; } timer;
    };
};

int menu_key(struct menu *m, int key);   /* kd, debounced press, returns MENU_* */
/* A mouse report: moves the pointer, selects what it is over, and returns the
 * key a click stands for (5 open, 1 back), or 0. Wheel only scrolls. */
int menu_mouse(struct menu *m, int buttons, int dx, int dy, int wheel);
int menu_finish_load(const struct menu *m); /* kd, after joining a successful load */
void menu_worker(void *arg);             /* short-lived NXE launcher */
/* Pictures in the LCD's layout, four shades in two planes: lo holds bit 0 of
 * each level, hi bit 1 (as nngray4.h). hi alone is a one-bit picture, dark
 * for the two darker shades. */
void menu_boot(uint8_t *lo, uint8_t *hi, unsigned ms);
/* Packed cursor position (x + 256*y), or x = 128 when hidden. */
static inline unsigned menu_cursor_pos(const struct menu *m)
{
    return m && m->pointer ? (m->px >> 2) | ((unsigned)(m->py >> 2) << 8) : 128u;
}
void menu_cursor(uint8_t *page, unsigned p, unsigned pos);
size_t menu_render(const struct menu *m, uint8_t *lo, uint8_t *hi, char *text, size_t size);
#ifdef MENU_EXTERNAL
int menu_ui_reap(void); /* -1 pending; 1 new renderer published; 0 otherwise */
int menu_ui_request(void); /* load it unless it is there or just failed; 1 while loading */
struct loaded_image *menu_ui_drop(void);
void menu_ui_hide(void);
#endif
#endif
