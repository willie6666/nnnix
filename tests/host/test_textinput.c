/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "../../bin/game.h"
#include "../../lib/sys.h"
#include "check.h"
#include <string.h>
#include <stdlib.h>
#include "../../drivers/font3x5.c"
#include "../../drivers/font5x7.c"
int cmd_textinput(int argc, char **argv);
void textinput_phase_page(uint8_t *, const uint8_t *, unsigned, unsigned);
static struct nn_input_event events[96];
static unsigned n, pos, written;
static uint32_t now, event_clock;
static char out[128];
static int open_error, write_error;
static void (*watch)(const struct nn_input_event *, unsigned, uint32_t);
int game_open(const char *name) { CHECK(!name); return open_error; }
void game_close(void) {}
int nn_interrupted(void) { return 0; }
void game_watch(void (*fn)(const struct nn_input_event *, unsigned, uint32_t)) { watch = fn; }
void game_poll(void)
{
    if (pos < n) {
        struct nn_input_event *ev = &events[pos++];
        if (ev->type == NN_INPUT_PAD) event_clock += (uint16_t)(ev->ms - event_clock);
        else ev->ms = (uint16_t)event_clock;
        watch(ev, 0, event_clock);
    }
    else watch(&(struct nn_input_event){ .type = NN_INPUT_KEY, .code = NN_KEY_ESC, .value = 1 }, 0, now);
}
static unsigned screens, pale, dark;
static uint8_t pages[1024];
uint8_t *game_fb(void) { return pages; }
int game_lcd_fd(void) { return 4; }
volatile uint32_t *host_reg(uint32_t addr) { (void)addr; abort(); }
static int action_frame, invalid_seen;
void game_clear(void) { memset(pages, 0, sizeof pages); }
void game_pixel(int x, int y, int on)
{
    if (x < 0 || x >= 128 || y < 0 || y >= 64) return;
    unsigned bit = 1u << (y % 8);
    if (on) pages[(y / 8) * 128 + x] |= bit;
    else pages[(y / 8) * 128 + x] &= ~bit;
}
int game_get(int x, int y) { return (pages[(y / 8) * 128 + x] >> (y % 8)) & 1; }
void game_fill(int x, int y, int w, int h, int on)
{
    for (int j = 0; j < h; ++j)
        for (int i = 0; i < w; ++i) game_pixel(x + i, y + j, on);
}
void game_box(int x, int y, int w, int h)
{
    game_fill(x,y,w,1,1); game_fill(x,y+h-1,w,1,1);
    game_fill(x,y,1,h,1); game_fill(x+w-1,y,1,h,1);
}
static int draw(int x, int y, const char *s, int big)
{
    int stride = big ? 6 : 4;
    if (y == 56 && strstr(s, "CANCEL")) action_frame = 1;
    if (y == 56 && strstr(s, "VALID IPV4")) invalid_seen = 1;
    for (const unsigned char *p = (const unsigned char *)s; *p; ++p, x += stride) {
        unsigned c = *p - 32u;
        if (c >= 96) c = '?' - 32u;
        for (int i = 0; i < stride - 1; ++i)
            for (int j = 0; j < (big ? 7 : 5); ++j)
                game_pixel(x+i, y+j, (big ? font5x7[c][i] >> j : font3x5[c] >> (i * 5 + j)) & 1);
    }
    return (int)strlen(s) * stride - 1;
}
int game_text(int x, int y, const char *s) { return draw(x, y, s, 0); }
int game_big(int x, int y, const char *s) { return draw(x, y, s, 1); }
void game_wait_until(uint32_t at) { now = at; }
void game_show_until(uint32_t at)
{
    ++screens;
    CHECK(game_get(0, 7) && game_get(127, 21));  /* field corners */
    for (int k = 0; k < 9; ++k) CHECK(game_get(k % 3 * 43, 24 + k / 3 * 10));
    int shade = 0;
    for (int y = 26; y < 30; ++y)
        for (int x = 35; x < 39; ++x) shade += game_get(x, y);
    CHECK(shade == 0 || shade == 16); /* unselected tiles are clean white */
    if (shade == 0) ++pale;
    if (shade == 16) ++dark;
    uint8_t page[128];
    unsigned badge = 0, focus = 0;
    for (unsigned p = 0; p < 3; ++p) {
        textinput_phase_page(page, pages, 0, p);
        badge += !!(page[124] & 2);
        textinput_phase_page(page, pages, 3, p);
        focus += !!(page[37] & 4);
        CHECK_EQ_INT(page[42], pages[3 * 128 + 42]); /* gutter never shaded */
    }
    CHECK_EQ_INT(badge, 1);
    CHECK_EQ_INT(focus, shade == 16 ? 2 : 0);
    const char *file = getenv(action_frame ? "TEXTINPUT_ACTION_PBM" : shade == 16 ? "TEXTINPUT_PRESSED_PBM" : "TEXTINPUT_PBM");
    if (file) {
        FILE *f = fopen(file, "wb");
        CHECK(f);
        if (f) {
            fputs("P4\n128 64\n", f);
            for (unsigned y = 0; y < 64; ++y)
                for (unsigned x = 0; x < 128; x += 8) {
                    unsigned bits = 0;
                    for (unsigned col = 0; col < 8; ++col)
                        bits = bits * 2 + (unsigned)game_get(x + col, y);
                    fputc(bits, f);
                }
            fclose(f);
        }
    }
    action_frame = 0;
    game_wait_until(at);
}
intptr_t host_syscall(int op, intptr_t a, intptr_t b, intptr_t c)
{
    if (op == SYS_UPTIME) return now;
    if (op == SYS_WRITE) {
        CHECK_EQ_INT(a, 1);
        if (write_error) return -1;
        CHECK(written < sizeof out && c > 0);
        out[written++] = *(const char *)b;  /* simulate a partial write */
        return 1;
    }
    return 0;
}
static void pad(unsigned key, unsigned start, unsigned dt)
{
    events[n++] = (struct nn_input_event){ NN_INPUT_PAD, key, 1, 0, 0, 0, (uint16_t)start };
    events[n++] = (struct nn_input_event){ NN_INPUT_PAD, key, 0, 0, 0, 0, (uint16_t)(start + dt) };
}
static void key(unsigned code, char c)
{
    events[n++] = (struct nn_input_event){ .type = NN_INPUT_KEY, .code = code, .value = 1, .ch = c };
}
static void run(int argc, char **argv, int status, const char *want)
{
    CHECK_EQ_INT(cmd_textinput(argc, argv), status);
    CHECK_EQ_INT(written, want ? strlen(want) + 1 : 0);
    if (want) CHECK(!memcmp(out, want, strlen(want) + 1));
    CHECK(!watch);
    n = pos = written = event_clock = 0;
}
static void keypad_command(void)
{
    unsigned t = 0;
    /* 'l', 's', commit then space, symbols on, '/', symbols off,
     * 'h', 'o', commit before same-key 'm', then 'e'. */
    const char taps[] = "555" "7777" "11" "14" "22" "13" "44" "666" "1" "6" "33" "15";
    for (const char *p = taps; *p; ++p) {
        unsigned dt = (*p == '1' && (p[1] == '3' || p[1] == '4' || p[1] == '5')) ? 600 : 20;
        pad((unsigned)(*p - '0'), t, dt);
        t += dt + 25;
    }
    char *argv[] = {"textinput"};
    run(1, argv, 0, "ls /home");
}
static void mouse_click(int x, int y, int *px, int *py)
{
    events[n++] = (struct nn_input_event){ .type = NN_INPUT_MOUSE, .code = NN_MOUSE_LEFT,
        .dx = (int8_t)(x - *px), .dy = (int8_t)(y - *py) };
    events[n++] = (struct nn_input_event){ .type = NN_INPUT_MOUSE };
    *px = x; *py = y;
}

static void mouse_commands(void)
{
    int x = 112, y = 3;
#define CLICK(X, Y) mouse_click((X), (Y), &x, &y)
#define TILE(K) CLICK(3 + (K - 1) % 3 * 43, 27 + (K - 1) / 3 * 10)
    char *text[] = {"textinput"};
    events[n++] = (struct nn_input_event){ .type = NN_INPUT_MOUSE, .code = NN_MOUSE_RIGHT };
    events[n++] = (struct nn_input_event){ .type = NN_INPUT_MOUSE };
    TILE(7); TILE(2);   /* right click opens the menu, then choose uppercase A */
    CLICK(6, 58); TILE(6); TILE(1);   /* numeric 1 */
    CLICK(6, 58); TILE(4); TILE(2); TILE(2); /* symbol / */
    CLICK(6, 58); TILE(3); TILE(2);   /* lower a */
    TILE(1); TILE(2);                 /* a single space click commits 'a' and inserts a space */
    CLICK(88, 58);
    run(1, text, 0, "A1/a a");
    x = 112; y = 3;
    char *draft[] = {"textinput", "abc"};
    CLICK(112, 3); TILE(8); TILE(2); TILE(6); /* menu, EDIT, HOME, right */
    TILE(7);           /* forward delete b from a|bc */
    TILE(1); TILE(3);   /* type d at a|c */
    CLICK(88, 58);
    run(2, draft, 0, "adc");
    x = 112; y = 3;
    char *ip[] = {"textinput", "-i", "192.168.1"};
    CLICK(66, 58); CLICK(46, 58);     /* dot and zero */
    CLICK(88, 58);
    run(3, ip, 0, "192.168.1.0");
    x = 112; y = 3;
    char *num[] = {"textinput", "-n", "9"};
    CLICK(26, 58); TILE(2); CLICK(46, 58); CLICK(88, 58);
    run(3, num, 0, "20");
    x = 112; y = 3;
    CLICK(110, 58);
    run(1, text, 1, 0);
#undef TILE
#undef CLICK
}
int main(void)
{
    char *text[] = {"textinput"};
    pad(2, 65520, 30); pad(2, 65580, 30); pad(1, 65700, 30);
    pad(2, 65800, 30); pad(1, 66900, 30); pad(1, 67400, 600); pad(5, 68100, 20);
    run(1, text, 0, "ba ");
    char *ip[] = {"textinput", "-i", "192.168.1"};
    pad(3, 10, 600); pad(2, 700, 600); key(NN_KEY_ENTER, 0);
    run(3, ip, 0, "192.168.1.0");
    char *num[] = {"textinput", "-n", "9"};
    key(NN_KEY_A, 'a'); key(NN_KEY_BACKSPACE, 0); pad(1, 80, 20);
    pad(2, 180, 600); key(NN_KEY_ENTER, 0);
    run(3, num, 0, "10");
    pad(1, 10, 600); pad(7, 650, 10); pad(2, 700, 10);
    pad(1, 800, 600); pad(6, 1450, 10); pad(2, 1500, 10); key(NN_KEY_ENTER, 0);
    run(1, text, 0, "A2");
    pad(1, 10, 600); pad(7, 650, 10); pad(2, 700, 10);   /* A */
    pad(1, 800, 600); pad(6, 1450, 10);                  /* direct 123 */
    pad(1, 1500, 20); pad(2, 1600, 600);                 /* 10 */
    pad(1, 2250, 600); pad(7, 2900, 10); pad(2, 3000, 20); /* back to ABC */
    key(NN_KEY_ENTER, 0);
    run(1, text, 0, "A10A");
    pad(1, 10, 600); pad(3, 650, 10); pad(2, 700, 10); /* select abc even when already selected */
    key(NN_KEY_ENTER, 0);
    run(1, text, 0, "a");
    char *editline[] = {"textinput", "abcdxyz"};
    pad(1, 10, 600); pad(8, 650, 10); /* EDIT */
    pad(5, 700, 10); pad(5, 750, 10); /* repeated DEL -> abcdx */
    pad(2, 800, 10); pad(6, 850, 10); /* Home, Right */
    pad(7, 900, 10);                  /* delete b forward -> acdx at a|cdx */
    pad(1, 950, 10);                  /* TYPE again without relocating cursor */
    pad(3, 1000, 10); pad(3, 1050, 10); /* e at a|cdx, multitap edits insertion */
    pad(1, 1100, 600); pad(5, 1750, 10);
    run(2, editline, 0, "aecdx");
    char *kbd[] = {"textinput", "abcd"};
    key(NN_KEY_HOME, 0); key(NN_KEY_RIGHT, 0); key(NN_KEY_DELETE, 0);
    key(NN_KEY_END, 0); key(NN_KEY_BACKSPACE, 0); key(NN_KEY_ENTER, 0);
    run(2, kbd, 0, "ac");
    char *menudel[] = {"textinput", "abcd"};
    pad(1, 10, 600); pad(2, 650, 10); pad(2, 700, 10); pad(5, 750, 10);
    run(2, menudel, 0, "ab");
    char *bad[] = {"textinput", "-n", "123a"};
    run(3, bad, 2, 0);
    key(NN_KEY_ESC, 0); run(1, text, 1, 0);
    open_error = 1; run(1, text, 2, 0); open_error = 0;
    char *label[] = {"textinput", "-l", "Destination", "-i", "192.168.1.2"};
    pad(1, 10, 600); key(NN_KEY_ENTER, 0); run(5, label, 0, "192.168.1.2");
    char *long_label[] = {"textinput", "-l", "1234567890123456789012345"};
    run(3, long_label, 2, 0);
    char *limited[] = {"textinput", "-m", "15", "12345678901234"};
    key(NN_KEY_A, 'a'); key(NN_KEY_A, 'b'); key(NN_KEY_ENTER, 0);
    run(4, limited, 0, "12345678901234a");
    char *overlong[] = {"textinput", "-m", "15", "1234567890123456"};
    run(4, overlong, 2, 0);
    char *bad_limit[] = {"textinput", "-m", "128"};
    run(3, bad_limit, 2, 0);
    char *incomplete[] = {"textinput", "-i", "192.168"};
    key(NN_KEY_ENTER, 0); key(NN_KEY_ESC, 0); run(3, incomplete, 1, 0);
    CHECK(invalid_seen);
    char *goodport[] = {"textinput", "-p", "65535"};
    key(NN_KEY_ENTER, 0); run(3, goodport, 0, "65535");
    char *badport[] = {"textinput", "-p", "65536"};
    key(NN_KEY_ENTER, 0); key(NN_KEY_ESC, 0); run(3, badport, 1, 0);
    char *zeroport[] = {"textinput", "-p", "0"};
    key(NN_KEY_ENTER, 0); key(NN_KEY_ESC, 0); run(3, zeroport, 1, 0);
    CHECK(screens > 8 && pale && dark);
    write_error = 1; key(NN_KEY_ENTER, 0); run(1, text, 2, 0);
    write_error = 0;
    keypad_command();
    mouse_commands();
    return check_summary("test_textinput");
}
