/* SPDX-License-Identifier: GPL-3.0-or-later */
/* fontdemo [-t SECONDS] [-o FRAME.raw] [FONT [TEXT...]]
 * Without a timeout, Enter/Escape or SW_INT ends the display. */
#include "nnnix.h"
#include "nnfont.h"

static int line(struct nnfont *font, struct nnfont_canvas *canvas, const char *text,
                int *x, int *y, unsigned *missing)
{
    uint8_t glyph[NNFONT_MAX_BITMAP];
    uint32_t cp;
    int decoded;
    while ((decoded = nnfont_utf8(&text, &cp))) {
        if (nn_interrupted()) return SYS_EINTR;
        if (decoded < 0) return decoded;
        if (cp == '\n') { *x = 0; *y += font->height + 1; continue; }
        int advance = nnfont_glyph(font, cp, glyph, sizeof glyph);
        if (advance == SYS_ENOENT) { ++*missing; advance = nnfont_glyph(font, font->fallback, glyph, sizeof glyph); }
        if (advance < 0) return advance;
        if (*x + (int)font->width > canvas->width) { *x = 0; *y += font->height + 1; }
        if (*y + (int)font->height > canvas->height) return 1;
        int e = nnfont_blit(font, glyph, canvas, *x, *y, 1, 0);
        if (e) return e;
        *x += advance;
    }
    return 0;
}

int main(int argc, char **argv)
{
    const char *path = "/usb/WQY12.NNF", *output = 0;
    uint32_t seconds = 0;
    int at = 1;
    while (at < argc && argv[at][0] == '-') {
        if ((!strcmp(argv[at], "-t") || !strcmp(argv[at], "-o")) && at + 1 < argc) {
            if (argv[at][1] == 'o') output = argv[++at];
            else {
                const char *p = argv[++at];
                seconds = 0;
                if (!*p) return 2;
                for (; *p; ++p) {
                    if (*p < '0' || *p > '9' || seconds > 3600u) return 2;
                    seconds = seconds * 10u + (unsigned)(*p - '0');
                }
                if (seconds > 3600u) return 2;
            }
            ++at;
        } else { printf("usage: fontdemo [-t SECONDS] [-o FRAME.raw] [FONT [TEXT...]]\n"); return 2; }
    }
    if (at < argc) path = argv[at++];
    struct nnfont font;
    int e = nnfont_open(&font, path);
    if (e) { printf("fontdemo: %s: %s\n", path, errstr(e)); return 1; }
    uint8_t *frame = malloc(1024);
    int input = -1, lcd = -1, status = 1;
    if (!frame) { e = SYS_ENOMEM; goto done; }
    memset(frame, 0, 1024);
    struct nnfont_canvas canvas = { frame, 1024, 128, 64 };
    int x = 0, y = 0;
    unsigned missing = 0;
    if (at == argc) e = line(&font, &canvas,
        
            /* the font's name, "Traditional Chinese test", "hello world 123",
             * "keyboard mouse network USB" (UTF-8; tools/prepare_wqy.py DEMO_TEXT) */
            "WenQuanYi 12x12\n"
            "\xe6\x96\x87\xe6\xb3\x89\xe9\xa9\x9b\xe9\xbb\x9e\xe9\x99\xa3\xe5\xae\x8b\xe9\xab\x94\n"
            "\xe7\xb9\x81\xe9\xab\x94\xe4\xb8\xad\xe6\x96\x87\xe6\xb8\xac\xe8\xa9\xa6\n"
            "\xe4\xbd\xa0\xe5\xa5\xbd \xe4\xb8\x96\xe7\x95\x8c 123\n"
            "\xe9\x8d\xb5\xe7\x9b\xa4\xe6\xbb\x91\xe9\xbc\xa0 \xe7\xb6\xb2\xe8\xb7\xafUSB", &x, &y, &missing);
    else for (; at < argc && !e; ++at) {
        if (at > 1 && x) e = line(&font, &canvas, " ", &x, &y, &missing);
        if (!e) e = line(&font, &canvas, argv[at], &x, &y, &missing);
    }
    if (e < 0) goto done;
    if (output) {
        int fd = sys_open(output, O_WRONLY | O_CREAT | O_TRUNC);
        e = fd < 0 ? fd : nn_write_all(fd, frame, 1024);
        if (fd >= 0) { int closed = sys_close(fd); if (e >= 0 && closed < 0) e = closed; }
        if (e < 0) goto done;
    }
    input = sys_open("/dev/input", O_RDONLY | O_NONBLOCK);
    if (input < 0) { e = input; goto done; }
    lcd = sys_open("/dev/lcd", O_WRONLY);
    if (lcd < 0) { e = lcd; goto done; }
    e = nn_write_all(lcd, frame, 1024);
    if (e != 1024) { if (e >= 0) e = SYS_EIO; goto done; }
    uint32_t hash = 2166136261u;
    for (unsigned i = 0; i < 1024; ++i) hash = (hash ^ frame[i]) * 16777619u;
    printf("fontdemo: %ux%u, %u glyphs, missing %u, frame %08x; Enter/Esc or SW_INT ends\n",
           font.width, font.height, font.count, missing, hash);
    uint32_t start = sys_uptime();
    status = 0; e = 0;
    for (;;) {
        struct nn_input_event events[4];
        int n = sys_read(input, events, sizeof events);
        if (n < 0 && n != SYS_EAGAIN) { e = n; break; }
        for (int i = 0; i < n / (int)sizeof events[0]; ++i)
            if (events[i].type == NN_INPUT_KEY && events[i].value &&
                (events[i].code == NN_KEY_ENTER || events[i].code == NN_KEY_ESC)) goto done;
        if (nn_interrupted()) { e = SYS_EINTR; break; }
        if (seconds && sys_uptime() - start >= seconds * 1000u) break;
        sys_sleep(20);
    }
done:
    if (lcd >= 0) sys_close(lcd);
    if (input >= 0) sys_close(input);
    free(frame);
    int closed = nnfont_close(&font);
    if (e >= 0 && closed < 0) e = closed;
    if (e < 0) { printf("fontdemo: %s\n", errstr(e)); return e == SYS_EINTR ? 130 : 1; }
    return status;
}
