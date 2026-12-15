/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "scrollback.h"

void scrollback_init(struct scrollback *s, char *buf, uint32_t size)
{
    *s = (struct scrollback){ .buf = buf, .size = buf ? size : 0 };
}

static uint32_t at(const struct scrollback *s, uint32_t i)
{
    return i < s->size ? i : i - s->size;
}

static void put(struct scrollback *s, char c)
{
    if (s->end - s->start == s->size) {              /* full: the oldest byte goes */
        char old = s->buf[s->start++];
        if (old == '\n') { s->newlines--; s->cut = 0; } else s->cut = 1;
    }
    s->buf[at(s, s->end++)] = c;
    /* Normalise before these ever overflow (sizes need not be powers of two). */
    if (s->start == s->size) { s->start = 0; s->end -= s->size; }
    if (c == '\n') s->newlines++;
}

void scrollback_push(struct scrollback *s, const char *row, int n)
{
    if (!s->size) return;
    while (n > 0 && row[n - 1] == ' ') --n;
    for (int i = 0; i < n; ++i) put(s, row[i]);
    put(s, '\n');
}

uint32_t scrollback_lines(const struct scrollback *s) { return s->newlines - (s->cut && s->newlines ? 1u : 0u); }

void scrollback_iter(const struct scrollback *s, struct scrollback_iter *it)
{
    *it = (struct scrollback_iter){ .end = s->end, .left = scrollback_lines(s) };
}

int scrollback_prev(const struct scrollback *s, struct scrollback_iter *it, char *row, int n)
{
    if (!it->left) return 0;
    uint32_t newline = it->end - 1, i = newline, index = at(s, i);
    while (i > s->start) {
        uint32_t prev = index ? index - 1 : s->size - 1;
        if (s->buf[prev] == '\n') break;
        --i;
        index = prev;
    }
    int k = 0;
    for (uint32_t j = i; j < newline && k < n; ++j) {
        row[k++] = s->buf[index++];
        if (index == s->size) index = 0;
    }
    while (k < n) row[k++] = ' ';
    it->end = i;
    --it->left;
    return 1;
}

int scrollback_line(const struct scrollback *s, uint32_t back, char *row, int n)
{
    struct scrollback_iter it;
    scrollback_iter(s, &it);
    if (back >= it.left) return 0;
    while (back--) scrollback_prev(s, &it, 0, 0);
    return scrollback_prev(s, &it, row, n);
}

int scrollback_pop(struct scrollback *s, char *row, int n)
{
    struct scrollback_iter it;
    scrollback_iter(s, &it);
    if (!scrollback_prev(s, &it, row, n)) return 0;
    s->end = it.end;
    s->newlines--;
    return 1;
}
