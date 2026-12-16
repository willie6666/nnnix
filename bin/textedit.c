/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "textedit.h"
#include "../lib/sys.h"
#include "../lib/string.h"
const char textedit_letters[8][5] = {"abc","def","ghi","jkl","mno","pqrs","tuv","wxyz"};
/* Phone keys 2-9: distinct groups of four, matching the screen labels. */
const char textedit_symbols[8][5] = {
    "./-_", "\\:@+", "'\"=`", "|&;#", "<>!%", "$*?^", "()[]", "{}~,"
};
void textedit_init(struct textedit *e, char *buf, unsigned cap, unsigned mode)
{
    *e = (struct textedit){ .buf = buf, .cap = cap, .mode = (uint8_t)mode };
    if (!cap) return;
    while (e->len < cap - 1 && buf[e->len]) ++e->len;
    buf[e->len] = 0;
    e->cursor = e->len;
}
static void insert(struct textedit *e, char c)
{
    if (e->len + 1 >= e->cap) return;
    memmove(e->buf + e->cursor + 1, e->buf + e->cursor, e->len - e->cursor + 1);
    e->buf[e->cursor++] = c;
    ++e->len;
}
static void erase(struct textedit *e, int backward)
{
    e->pending = 0;
    if (backward) {
        if (!e->cursor) return;
        --e->cursor;
    }
    if (e->cursor == e->len) return;
    memmove(e->buf + e->cursor, e->buf + e->cursor + 1, e->len - e->cursor);
    --e->len;
}

static int move(struct textedit *e, unsigned key)
{
    switch (key) {
    case NN_KEY_LEFT: if (e->cursor) --e->cursor; break;
    case NN_KEY_RIGHT: if (e->cursor < e->len) ++e->cursor; break;
    case NN_KEY_HOME: case NN_KEY_UP: e->cursor = 0; break;
    case NN_KEY_END: case NN_KEY_DOWN: e->cursor = e->len; break;
    default: return 0;
    }
    e->pending = 0;
    return 1;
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
            if (e->mode == TE_PORT && (digits > 5 || (v = v * 10 + d) > 65535)) return 0;
        } else if (e->mode == TE_IPV4 && e->buf[i] == '.' && digits) {
            ++parts; v = digits = 0;
        } else return 0;
    }
    return digits && (e->mode != TE_IPV4 || parts == 3) && (e->mode != TE_PORT || v);
}
int textedit_event(struct textedit *e, const struct nn_input_event *ev, uint32_t now)
{
    uint32_t at = now - (uint16_t)(now - ev->ms);
    unsigned k = ev->code;
    if ((uint32_t)(at - e->pending_ms) >= 750u) e->pending = 0;
    if (ev->type == NN_INPUT_KEY && ev->value) {
        if (k == NN_KEY_ESC) return TE_CANCEL;
        if (k == NN_KEY_ENTER) return valid(e) ? TE_CONFIRM : TE_EDIT;
        e->pending = 0;
        if (k == NN_KEY_BACKSPACE) erase(e, 1);
        else if (k == NN_KEY_DELETE) erase(e, 0);
        else if (!move(e, k) && textedit_accept(e->mode, ev->ch)) {
            e->screen = TE_TYPING;
            insert(e, ev->ch);
        }
        return TE_EDIT;
    }
    if (ev->type != NN_INPUT_PAD || k < 1 || k > 9) return TE_EDIT;
    if (ev->value) {
        if (e->down != k) { e->down = (uint8_t)k; e->down_ms = at; }
        return TE_EDIT;
    }
    if (e->down != k) return TE_EDIT;
    e->down = 0;
    int hold = textedit_pad_hold((uint16_t)(at - e->down_ms));
    if (hold && k == 1) {
        e->pending = 0;
        e->screen = e->screen == TE_MENU ? TE_TYPING : TE_MENU;
        return TE_EDIT;
    }
    if (e->screen == TE_MENU) {
        switch (k) {
        case 1: break;
        case 2: erase(e, 1); return TE_EDIT;  /* repeated deletes without leaving the menu */
        case 3: if (e->mode == TE_TEXT) e->layer = TE_LOWER; else return TE_EDIT; break;
        case 4: if (e->mode == TE_TEXT) e->layer = TE_SYMBOLS; else return TE_EDIT; break;
        case 5: return valid(e) ? TE_CONFIRM : TE_EDIT;
        case 6: if (e->mode == TE_TEXT) e->layer = TE_DIGITS; else return TE_EDIT; break;
        case 7: if (e->mode == TE_TEXT) e->layer = TE_UPPER; else return TE_EDIT; break;
        case 8: e->screen = TE_CURSOR; return TE_EDIT;
        case 9: return TE_CANCEL;
        }
        e->screen = TE_TYPING;
        return TE_EDIT;
    }
    if (e->screen == TE_CURSOR) {
        switch (k) {
        case 1: e->screen = TE_TYPING; break;
        case 2: move(e, NN_KEY_HOME); break;
        case 4: move(e, NN_KEY_LEFT); break;
        case 5: erase(e, 1); break;
        case 6: move(e, NN_KEY_RIGHT); break;
        case 7: erase(e, 0); break;
        case 8: move(e, NN_KEY_END); break;
        case 9: e->screen = TE_MENU; break;
        }
        return TE_EDIT;
    }
    if (e->mode != TE_TEXT || e->layer == TE_DIGITS) {
        insert(e, (char)textedit_pad_digit(k, hold, e->mode));
    } else if (k == 1) {
        if (!e->pending) insert(e, ' ');
        e->pending = 0;
    } else {
        const char *group = e->layer == TE_SYMBOLS ? textedit_symbols[k - 2] : textedit_letters[k - 2];
        int upper = e->layer == TE_UPPER;
        if (e->pending == k) {
            if (!group[++e->index]) e->index = 0;
            e->buf[e->cursor - 1] = (char)(group[e->index] - (upper ? 32 : 0));
        } else {
            unsigned old = e->len;
            insert(e, (char)(group[0] - (upper ? 32 : 0)));
            e->pending = old != e->len ? (uint8_t)k : 0;
            e->index = 0;
        }
        e->pending_ms = at;
    }
    return TE_EDIT;
}
