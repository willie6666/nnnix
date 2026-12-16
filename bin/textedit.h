/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef NNNIX_TEXTEDIT_H
#define NNNIX_TEXTEDIT_H
#include <stdint.h>
enum { TE_TEXT, TE_NUMBER, TE_IPV4, TE_PORT };
enum { TE_EDIT, TE_CONFIRM, TE_CANCEL };
enum { TE_LOWER, TE_UPPER, TE_DIGITS, TE_SYMBOLS };
enum { TE_TYPING, TE_MENU, TE_CURSOR };
struct nn_input_event;
struct textedit {
    char *buf;
    unsigned cap, len, cursor;
    uint32_t down_ms, pending_ms;
    uint8_t mode, layer, down, pending, index, screen;
};
static inline int textedit_accept(unsigned mode, int c)
{
    if (mode == TE_TEXT) return c >= ' ' && c <= '~';
    return (c >= '0' && c <= '9') || (mode == TE_IPV4 && c == '.');
}
static inline int textedit_pad_hold(uint16_t elapsed) { return elapsed >= 500; }
static inline int textedit_pad_digit(unsigned key, int hold, unsigned mode)
{
    if (hold && key == 2) return '0';
    if (hold && key == 3 && mode == TE_IPV4) return '.';
    return '0' + (int)key;
}
extern const char textedit_letters[8][5];
extern const char textedit_symbols[8][5];
void textedit_init(struct textedit *, char *, unsigned, unsigned);
int textedit_event(struct textedit *, const struct nn_input_event *, uint32_t);
#endif
