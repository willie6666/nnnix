/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef NNNIX_TEXTEDIT_H
#define NNNIX_TEXTEDIT_H
#include <stdint.h>
enum { TE_TEXT, TE_NUMBER, TE_IPV4 };
enum { TE_EDIT, TE_CONFIRM, TE_CANCEL };
struct nn_input_event;
struct textedit {
    char *buf;
    unsigned cap, len;
    uint32_t down_ms, pending_ms;
    uint8_t mode, layer, down, pending, index, actions;
};
static inline int textedit_accept(unsigned mode, int c)
{
    if (mode == TE_TEXT) return c >= ' ' && c <= '~';
    return (c >= '0' && c <= '9') || (mode == TE_IPV4 && c == '.');
}
void textedit_init(struct textedit *, char *, unsigned, unsigned);
int textedit_event(struct textedit *, const struct nn_input_event *, uint32_t);
const char *textedit_reference(const struct textedit *);
#endif
