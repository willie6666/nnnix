/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "../../sdk/include/nnfont.h"
#include "../../lib/sys.h"
#include "check.h"
#include <limits.h>
#include <string.h>

static uint8_t file[80];
static unsigned length, pos, opens, closes;
static int read_error, fail_open;
static void u32(unsigned at, uint32_t n)
{
    for (unsigned i = 0; i < 4; ++i) file[at + i] = (uint8_t)(n >> (8 * i));
}
static void fixture(void)
{
    memset(file, 0, sizeof file);
    memcpy(file, "NNF1", 4); file[4] = 1; file[5] = 3; file[6] = 2;
    u32(8, 3); u32(12, '?');
    u32(24, '?'); u32(28, 'A'); u32(32, 0x4e2d);
    file[36] = file[38] = file[40] = 3;
    file[37] = 0xc8; file[39] = 0x5c; file[41] = 0xe8;
    length = 42; pos = 0; read_error = fail_open = 0;
}
intptr_t host_syscall(int n, intptr_t a, intptr_t b, intptr_t c)
{
    switch (n) {
    case SYS_OPEN: (void)a; ++opens; pos = 0; return fail_open ? SYS_ENOENT : 3;
    case SYS_CLOSE: ++closes; return 0;
    case SYS_LSEEK: {
        int32_t at = (int32_t)b;
        if (c == SEEK_END) at += (int32_t)length;
        if (at < 0) return SYS_EINVAL;
        pos = (unsigned)at; return at;
    }
    case SYS_READ: {
        if (read_error) return read_error;
        unsigned got = pos < length ? length - pos : 0;
        if (got > (unsigned)c) got = (unsigned)c;
        if (got > 2) got = 2; /* a valid short read must be completed */
        memcpy((void *)b, file + (pos < length ? pos : length), got);
        pos += got; return got;
    }
    default: return SYS_ENOSYS;
    }
}
static void bad_open(unsigned at, uint8_t value)
{
    fixture(); file[at] = value;
    struct nnfont f;
    unsigned before = closes;
    CHECK(nnfont_open(&f, "font") < 0); CHECK_EQ_INT(f.fd, -1);
    CHECK_EQ_INT(closes, before + 1);
}

int main(void)
{
    fixture(); struct nnfont f; uint8_t glyph[1];
    CHECK_EQ_INT(nnfont_open(&f, "font"), 0);
    CHECK_EQ_INT(f.width, 3); CHECK_EQ_INT(f.height, 2); CHECK_EQ_INT(f.glyph_bytes, 1);
    CHECK_EQ_INT(nnfont_glyph(&f, 'A', glyph, sizeof glyph), 3); CHECK_EQ_INT(glyph[0], 0x5c);
    CHECK(!nnfont_pixel(&f, glyph, 0, 0)); CHECK(nnfont_pixel(&f, glyph, 1, 0));
    CHECK(nnfont_pixel(&f, glyph, 2, 1)); CHECK(!nnfont_pixel(&f, glyph, 3, 0));
    CHECK_EQ_INT(nnfont_glyph(&f, 0x4e2d, glyph, sizeof glyph), 3); CHECK_EQ_INT(glyph[0], 0xe8);
    CHECK_EQ_INT(nnfont_glyph(&f, 'B', glyph, sizeof glyph), SYS_ENOENT);
    CHECK_EQ_INT(nnfont_glyph(&f, 0xd800, glyph, sizeof glyph), SYS_EINVAL);
    CHECK_EQ_INT(nnfont_glyph(&f, 'A', glyph, 0), SYS_EINVAL);
    read_error = SYS_EINTR; CHECK_EQ_INT(nnfont_glyph(&f, 'A', glyph, 1), SYS_EINTR); read_error = 0;
    file[38] = 13; CHECK_EQ_INT(nnfont_glyph(&f, 'A', glyph, 1), 13); file[38] = 3;
    length = 40; CHECK_EQ_INT(nnfont_glyph(&f, 0x4e2d, glyph, 1), SYS_EIO); length = 42;
    CHECK_EQ_INT(nnfont_close(&f), 0); CHECK_EQ_INT(f.fd, -1);
    unsigned before = closes; CHECK_EQ_INT(nnfont_close(&f), 0); CHECK_EQ_INT(closes, before);
    CHECK_EQ_INT(nnfont_glyph(&f, 'A', glyph, 1), SYS_EINVAL);

    bad_open(0, 'X'); bad_open(4, 2); bad_open(5, 0); bad_open(5, 33);
    bad_open(6, 0); bad_open(6, 33); bad_open(7, 1); bad_open(8, 0);
    bad_open(16, 1); bad_open(20, 1);
    fixture(); u32(12, 0xd800); CHECK_EQ_INT(nnfont_open(&f, "font"), SYS_EINVAL);
    fixture(); u32(8, UINT32_MAX); CHECK_EQ_INT(nnfont_open(&f, "font"), SYS_EINVAL);
    fixture(); --length; CHECK_EQ_INT(nnfont_open(&f, "font"), SYS_EINVAL);
    fixture(); length = 10; CHECK_EQ_INT(nnfont_open(&f, "font"), SYS_EIO);
    fixture(); fail_open = 1; before = closes;
    CHECK_EQ_INT(nnfont_open(&f, "font"), SYS_ENOENT); CHECK_EQ_INT(closes, before);
    CHECK_EQ_INT(nnfont_open(&f, 0), SYS_EINVAL); CHECK_EQ_INT(nnfont_open(0, "font"), SYS_EINVAL);

    const char *text = "A\xe4\xb8\xad\xf0\x9f\x8e\xae"; uint32_t cp;
    CHECK_EQ_INT(nnfont_utf8(&text, &cp), 1); CHECK_EQ_INT(cp, 'A');
    CHECK_EQ_INT(nnfont_utf8(&text, &cp), 1); CHECK_EQ_INT(cp, 0x4e2d);
    CHECK_EQ_INT(nnfont_utf8(&text, &cp), 1); CHECK_EQ_INT(cp, 0x1f3ae);
    CHECK_EQ_INT(nnfont_utf8(&text, &cp), 0); CHECK(!*text);
    const char *bad[] = { "\x80", "\xc0\x80", "\xe0\x80\x80", "\xed\xa0\x80", "\xf4\x90\x80\x80", "\xf5", "\xe1", "\xe1\x80", "\xf0\x90\x80" };
    for (unsigned i = 0; i < sizeof bad / sizeof bad[0]; ++i) {
        text = bad[i]; CHECK_EQ_INT(nnfont_utf8(&text, &cp), SYS_EINVAL); CHECK(text == bad[i] + 1);
    }
    const char *edges[] = { "\xc2\x80", "\xdf\xbf", "\xe0\xa0\x80", "\xed\x9f\xbf", "\xee\x80\x80", "\xef\xbf\xbf", "\xf0\x90\x80\x80", "\xf4\x8f\xbf\xbf" };
    const uint32_t codes[] = { 0x80, 0x7ff, 0x800, 0xd7ff, 0xe000, 0xffff, 0x10000, 0x10ffff };
    for (unsigned i = 0; i < sizeof codes / sizeof codes[0]; ++i) {
        text = edges[i]; CHECK_EQ_INT(nnfont_utf8(&text, &cp), 1);
        CHECK_EQ_INT(cp, codes[i]); CHECK(!*text);
    }
    fixture(); CHECK_EQ_INT(nnfont_open(&f, "font"), 0);
    CHECK_EQ_INT(nnfont_glyph(&f, 'A', glyph, 1), 3);
    uint8_t pixels[3] = {0}; struct nnfont_canvas c = { pixels, 3, 3, 2 };
    CHECK_EQ_INT(nnfont_blit(&f, glyph, &c, 0, 0, 1, 0), 0);
    CHECK_EQ_INT(pixels[0], 2); CHECK_EQ_INT(pixels[1], 3); CHECK_EQ_INT(pixels[2], 2);
    memset(pixels, 0xff, 3); CHECK_EQ_INT(nnfont_blit(&f, glyph, &c, 0, 0, 0, 0), 0);
    CHECK_EQ_INT(pixels[0], 0xfd); CHECK_EQ_INT(pixels[1], 0xfc); CHECK_EQ_INT(pixels[2], 0xfd);
    memset(pixels, 0, 3); nnfont_blit(&f, glyph, &c, -1, -1, 1, 1);
    CHECK_EQ_INT(pixels[0], 1); CHECK_EQ_INT(pixels[1], 1); CHECK_EQ_INT(pixels[2], 0);
    uint8_t saved[3]; memcpy(saved, pixels, 3);
    CHECK_EQ_INT(nnfont_blit(&f, glyph, &c, INT_MAX, INT_MIN, 1, 1), 0);
    CHECK(!memcmp(saved, pixels, 3));
    c.size = 2; CHECK_EQ_INT(nnfont_blit(&f, glyph, &c, 0, 0, 1, 1), SYS_EINVAL);
    uint8_t pages[6] = {0}; c = (struct nnfont_canvas){ pages, 6, 3, 10 };
    CHECK_EQ_INT(nnfont_blit(&f, glyph, &c, 0, 7, 1, 0), 0);
    const uint8_t want[6] = {0, 128, 0, 1, 1, 1};
    CHECK(!memcmp(pages, want, sizeof pages));
    nnfont_close(&f);
    return check_summary("test_nnfont");
}
