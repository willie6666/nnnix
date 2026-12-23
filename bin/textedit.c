/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "textedit.h"
#include "../lib/sys.h"
static const char keys[8][5] = {"abc","def","ghi","jkl","mno","pqrs","tuv","wxyz"};
void textedit_init(struct textedit *e, char *buf, unsigned cap, unsigned mode)
{
    *e = (struct textedit){ .buf = buf, .cap = cap, .mode = (uint8_t)mode };
    if (!cap) return;
    while (e->len < cap - 1 && buf[e->len]) ++e->len;
    buf[e->len] = 0;
}
static void append(struct textedit *e, char c)
{
    if (e->len + 1 < e->cap) { e->buf[e->len++] = c; e->buf[e->len] = 0; }
}
static void erase(struct textedit *e)
{
    if (e->len) e->buf[--e->len] = 0;
    e->pending = 0;
}
static int valid(const struct textedit *e)
{
    if (e->mode == TE_TEXT) return 1;
    unsigned parts = 0, v = 0, digits = 0;
    for (unsigned i = 0; i < e->len; ++i) {
        unsigned d = (unsigned)(unsigned char)e->buf[i] - '0';
        if (d <= 9) {
            ++digits;
            if (e->mode == TE_IPV4 && (digits > 3 || (v = v * 10 + d) > 255)) return 0;
        } else if (e->mode == TE_IPV4 && e->buf[i] == '.' && digits) {
            ++parts; v = digits = 0;
        } else return 0;
    }
    return digits && (e->mode != TE_IPV4 || parts == 3);
}
int textedit_event(struct textedit *e, const struct nn_input_event *ev, uint32_t now)
{
    uint32_t at = now - (uint16_t)(now - ev->ms);
    unsigned k = ev->code;
    if ((uint32_t)(at - e->pending_ms) >= 750u) e->pending = 0;
    if (ev->type == NN_INPUT_KEY && ev->value) {
        if (k == NN_KEY_ESC) return TE_CANCEL;
        if (k == NN_KEY_ENTER) return valid(e) ? TE_CONFIRM : TE_EDIT;
        e->pending = e->actions = 0;
        if (k == NN_KEY_BACKSPACE) erase(e);
        else if (textedit_accept(e->mode, ev->ch)) append(e, ev->ch);
        return TE_EDIT;
    }
    if (ev->type != NN_INPUT_PAD || k < 1 || k > 9) return TE_EDIT;
    if (ev->value) {
        if (e->down != k) { e->down = (uint8_t)k; e->down_ms = at; }
        return TE_EDIT;
    }
    if (e->down != k) return TE_EDIT;
    e->down = 0;
    int hold = (uint32_t)(at - e->down_ms) >= 500u;
    if (hold && k == 1) { e->pending = 0; e->actions ^= 1; return TE_EDIT; }
    if (e->actions) {
        e->actions = 0;
        if (k == 2) erase(e);
        if (k == 3 && e->mode == TE_TEXT) e->layer = e->layer == 2 ? 0 : e->layer + 1;
        if (k == 5 && valid(e)) return TE_CONFIRM;
        if (k == 9) return TE_CANCEL;
        return TE_EDIT;
    }
    if (e->mode != TE_TEXT || e->layer == 2) {
        if (hold && k == 3 && e->mode == TE_IPV4) append(e, '.');
        else append(e, hold && k == 2 ? '0' : (char)('0' + k));
    } else if (k == 1) {
        if (!e->pending) append(e, ' ');
        e->pending = 0;
    } else {
        const char *group = keys[k - 2];
        if (e->pending == k) {
            if (!group[++e->index]) e->index = 0;
            e->buf[e->len - 1] = (char)(group[e->index] - (e->layer ? 32 : 0));
        } else {
            unsigned old = e->len;
            append(e, (char)(group[0] - (e->layer ? 32 : 0)));
            e->pending = old != e->len ? (uint8_t)k : 0;
            e->index = 0;
        }
        e->pending_ms = at;
    }
    return TE_EDIT;
}
const char *textedit_reference(const struct textedit *e)
{
    if (e->actions) return e->mode == TE_TEXT ? "2 DEL 3 MODE 5 OK 9 BACK" : "2 DEL 5 OK 9 BACK";
    if (e->mode == TE_IPV4) return "HOLD 1 MENU 2=0 3=.";
    if (e->mode == TE_NUMBER || e->layer == 2) return "1-9   HOLD 1 MENU 2=0";
    return e->layer ? "ABC 1 SPACE  HOLD 1 MENU" : "abc 1 SPACE  HOLD 1 MENU";
}
