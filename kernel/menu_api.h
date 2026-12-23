/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef NNNIX_MENU_API_H
#define NNNIX_MENU_API_H
#include "menu.h"
#include "kmem.h"
#include "modules.h"
#include "../drivers/uart.h"

/* NMU1 is private to this version of the launcher. Change the native
 * magic when changing the layout of either menu_api or the menu record. */
#define MENU_UI_PATH "/bin/menuui"
struct menu_api {
    const volatile uint32_t *clock;
    const struct modules_state *modules;
    const uint16_t *font3;
    const uint8_t (*font5)[5];
    const uint8_t *knob;
    int (*format)(char *, size_t, const char *, ...);
    int (*netcfg)(struct nn_netcfg *, int);
    void (*stats)(struct uart1_stats *);
    void (*mem)(struct kmem_stats *);
    uint32_t (*flash_size)(void);
    int (*module_int)(int);
    int (*font)(int);
    int (*history)(int);
    int (*hid_seen)(void);
    uint32_t (*bad_bytes)(void);
};
typedef size_t (*menu_overlay_entry)(const struct menu_api *, const struct menu *,
                                     uint8_t *, uint8_t *, char *, size_t);
#endif
