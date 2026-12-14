/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef NNNIX_MENU_H
#define NNNIX_MENU_H
#include <stddef.h>
#include <stdint.h>
#include "../lib/sys.h"

enum { MENU_IDLE, MENU_SHELL, MENU_LOAD, MENU_SCAN, MENU_FONT };
struct menu {
    struct task *worker;
    uint32_t refresh;
    uint8_t page, tile, row, field, busy, count, running, last_key;
    int error;
    union {
        struct nn_netcfg edit;
        struct { uint32_t elapsed, start; } timer;
        char video[4][NN_NAME_MAX];
    };
};

int menu_key(struct menu *m, int key);   /* kd, debounced press, returns MENU_* */
void menu_worker(void *arg);             /* short-lived file scan / NXE launcher */
void menu_boot(uint8_t *pixels, unsigned ms);
size_t menu_render(const struct menu *m, uint8_t *pixels, char *text, size_t size);
#endif
