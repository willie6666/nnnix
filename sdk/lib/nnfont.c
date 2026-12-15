/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "nnfont.h"
#include "nnnix.h"
#include <limits.h>

#define HEADER 24u
static uint32_t le32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}
static int scalar(uint32_t cp) { return cp <= 0x10ffffu && (cp < 0xd800u || cp > 0xdfffu); }

static int read_all(int fd, void *data, uint32_t n)
{
    uint8_t *p = data;
    while (n) {
        int r = sys_read(fd, p, n);
        if (r < 0) return r;
        if (!r || (uint32_t)r > n) return SYS_EIO;
        p += r; n -= (uint32_t)r;
    }
    return 0;
}

static int read_at(int fd, uint32_t at, void *data, uint32_t n)
{
    int r = sys_lseek(fd, (int32_t)at, SEEK_SET);
    if (r < 0) return r;
    return (uint32_t)r == at ? read_all(fd, data, n) : SYS_EIO;
}

int nnfont_open(struct nnfont *f, const char *path)
{
    if (!f) return SYS_EINVAL;
    *f = (struct nnfont){ .fd = -1 };
    if (!path || !*path) return SYS_EINVAL;
    int fd = sys_open(path, O_RDONLY);
    if (fd < 0) return fd;
    uint8_t h[HEADER];
    int e = read_at(fd, 0, h, sizeof h);
    if (!e) {
        uint32_t count = le32(h + 8), fallback = le32(h + 12);
        uint32_t bytes = ((unsigned)h[5] * h[6] + 7u) / 8u;
        uint32_t stride = 4u + 1u + bytes;
        if (memcmp(h, "NNF1", 4) || h[4] != 1 || !h[5] || h[5] > 32 || !h[6] || h[6] > 32 ||
            h[7] || !count || count > 0x110000u || !scalar(fallback) || le32(h + 16) || le32(h + 20) ||
            count > (INT_MAX - HEADER) / stride) e = SYS_EINVAL;
        else {
            int32_t length = sys_lseek(fd, 0, SEEK_END);
            if (length < 0) e = length;
            else if ((uint32_t)length != HEADER + count * stride) e = SYS_EINVAL;
            else *f = (struct nnfont){ fd, count, fallback, h[5], h[6], (uint8_t)bytes };
        }
    }
    if (e) sys_close(fd);
    return e;
}

int nnfont_close(struct nnfont *f)
{
    if (!f) return SYS_EINVAL;
    int fd = f->fd;
    f->fd = -1;
    return fd < 0 ? 0 : sys_close(fd);
}

int nnfont_glyph(const struct nnfont *f, uint32_t cp, uint8_t *bitmap, size_t size)
{
    if (!f || f->fd < 0 || !scalar(cp) || !bitmap || size < f->glyph_bytes) return SYS_EINVAL;
    uint32_t low = 0, high = f->count;
    while (low < high) {
        uint32_t mid = low + (high - low) / 2u;
        uint8_t key[4];
        int e = read_at(f->fd, HEADER + mid * 4u, key, sizeof key);
        if (e) return e;
        uint32_t found = le32(key);
        if (found < cp) low = mid + 1u;
        else if (found > cp) high = mid;
        else {
            uint32_t at = HEADER + f->count * 4u + mid * (1u + f->glyph_bytes);
            uint8_t advance;
            e = read_at(f->fd, at, &advance, 1);
            if (e) return e;
            e = read_all(f->fd, bitmap, f->glyph_bytes);
            return e ? e : advance;
        }
    }
    return SYS_ENOENT;
}

int nnfont_pixel(const struct nnfont *f, const uint8_t *bitmap, unsigned x, unsigned y)
{
    if (!f || !bitmap || x >= f->width || y >= f->height) return 0;
    unsigned bit = y * f->width + x;
    return bitmap[bit / 8u] >> (7u - bit % 8u) & 1;
}

int nnfont_utf8(const char **text, uint32_t *out)
{
    if (!text || !*text || !out) return SYS_EINVAL;
    const uint8_t *p = (const uint8_t *)*text;
    uint32_t c = *p;
    if (!c) return 0;
    *text += 1;                    /* invalid sequences consume only their lead byte */
    if (c < 0x80u) { *out = c; return 1; }
    unsigned n;
    uint32_t min;
    if (c >= 0xc2u && c <= 0xdfu) { n = 2; min = 0x80; c &= 31u; }
    else if (c >= 0xe0u && c <= 0xefu) { n = 3; min = 0x800; c &= 15u; }
    else if (c >= 0xf0u && c <= 0xf4u) { n = 4; min = 0x10000; c &= 7u; }
    else return SYS_EINVAL;
    for (unsigned i = 1; i < n; ++i) {
        if ((p[i] & 0xc0u) != 0x80u) return SYS_EINVAL;
        c = c << 6 | (p[i] & 63u);
    }
    if (c < min || !scalar(c)) return SYS_EINVAL;
    *text += n - 1u; *out = c;
    return 1;
}

int nnfont_blit(const struct nnfont *f, const uint8_t *bitmap,
                const struct nnfont_canvas *c, int x, int y, int ink, int opaque)
{
    if (!f || !bitmap || !c || !c->pixels || !c->width || !c->height ||
        c->size < (uint32_t)c->width * ((c->height + 7u) / 8u)) return SYS_EINVAL;
    if (x < -(int)f->width || y < -(int)f->height || x >= c->width || y >= c->height) return 0;
    for (unsigned row = 0; row < f->height; ++row) {
        int dy = y + (int)row;
        if (dy < 0 || dy >= c->height) continue;
        for (unsigned col = 0; col < f->width; ++col) {
            int dx = x + (int)col, on = nnfont_pixel(f, bitmap, col, row);
            if (dx < 0 || dx >= c->width || (!on && !opaque)) continue;
            uint8_t *dst = c->pixels + (uint32_t)(dy / 8) * c->width + (unsigned)dx;
            uint8_t mask = (uint8_t)(1u << (dy % 8));
            if (on == !!ink) *dst |= mask; else *dst &= (uint8_t)~mask;
        }
    }
    return 0;
}
