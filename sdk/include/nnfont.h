/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef NNNIX_NNFONT_H
#define NNNIX_NNFONT_H
#include <stddef.h>
#include <stdint.h>

/* NNF1: a fixed cell, Unicode index and densely packed monochrome glyphs.
 * No heap allocation: one open file and 16 bytes of state on ARM. A handle
 * must not be used concurrently; give each task its own handle. */
struct nnfont {
    int fd;
    uint32_t count, fallback;
    uint8_t width, height, glyph_bytes;
};
#define NNFONT_MAX_BITMAP 128u       /* maximum cell: 32x32, one bit per pixel */

int nnfont_open(struct nnfont *font, const char *path);
int nnfont_close(struct nnfont *font);
/* Exact lookup: advance in pixels (including 0), or negative SYS_E*.
 * Missing characters return SYS_ENOENT; font->fallback is the suggested code.
 * bitmap needs font->glyph_bytes bytes (18 for 12x12). */
int nnfont_glyph(const struct nnfont *font, uint32_t codepoint, uint8_t *bitmap, size_t size);
/* Row-major, MSB first, with no padding between rows. Outside the cell: 0. */
int nnfont_pixel(const struct nnfont *font, const uint8_t *bitmap, unsigned x, unsigned y);
/* Strict UTF-8: 1 = codepoint, 0 = end, SYS_EINVAL = bad byte (consume one).
 * Both valid and invalid input make progress; the NUL byte is never consumed. */
int nnfont_utf8(const char **text, uint32_t *codepoint);

/* Page layout, like /dev/lcd: byte x + width*(y/8), bit y%8, 1 = dark.
 * A 128x64 LCD canvas needs 1024 bytes. Drawing clips at all four edges.
 * ink=1 draws dark, ink=0 light; opaque also draws the inverse background. */
struct nnfont_canvas {
    uint8_t *pixels;
    uint32_t size;
    uint16_t width, height;
};
int nnfont_blit(const struct nnfont *font, const uint8_t *bitmap,
                const struct nnfont_canvas *canvas, int x, int y, int ink, int opaque);
#endif
