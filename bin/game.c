/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The games' shared part (game.h). The picture is in /dev/lcd's layout: byte
 * x + 128 * (y / 8), bit y % 8; a set bit is dark. */
#include "game.h"
#include "../lib/fmt.h"
#include "../lib/nnlib.h"
#include "../lib/stdio.h"
#include "../lib/string.h"
#include "../lib/sys.h"
#include "../user/cmds.h"

extern const struct nn_lib *__nn_lib;    /* sdk/crt0.c: the fonts are the firmware's */

#define GAME_FB_SIZE (GAME_W * GAME_H / 8)
#if defined(SLIDE_FRAME_HEAP) || defined(SIM_VOX_EXTERNAL)
static uint8_t *fb;                    /* released while Slide waits for its picker */
#else
static uint8_t fb[GAME_FB_SIZE];
#endif
static int in = -1, lcd = -1;
static unsigned pressed;
/* The keys down, each its own: one action has several keys (arrows and
 * WASD), and letting one go must not end the action another holds (R56). */
static uint8_t keys_down[32];
static uint16_t pad_down;
static uint8_t mouse_buttons;
static int mouse_dx, mouse_dy;        /* motion since game_mouse_dx()/dy() were last called */
#if !defined(VOX_INPUT) && !defined(TEXTINPUT_EVENTS_ONLY)
static int menu_mouse, menu_wheel, menu_click;
#endif
static int any;                       /* some key or keypad key was pressed (game_over) */
#ifndef VOX_DETAIL_INPUT
static int typing;
#endif
static int knob = -1;
#ifdef VOX_INPUT
#ifndef VOX_DETAIL_INPUT
static uint8_t edit_pad;
#endif
static char typed[32];
#else
static char typed[8];
#endif
static unsigned typed_n;
static uint32_t seed;
#if !defined(VOX_INPUT) || defined(SIM_VOX_EXTERNAL)
static void (*watch)(const struct nn_input_event *, unsigned, uint32_t);
void game_watch(void (*fn)(const struct nn_input_event *, unsigned, uint32_t)) { watch = fn; }
#define WATCH(e, a) do { if (watch) watch((e), (a), sys_uptime()); } while (0)
#else
#define WATCH(e, a) ((void)0)
#endif


/* The generic picker uses NULL to keep diagnostics off its stdout pipe. */
#ifdef SLIDE_FRAME_HEAP
#define GAME_OPEN_REPORT(...) do { if (name) printf(__VA_ARGS__); } while (0)
#else
#define GAME_OPEN_REPORT printf
#endif
int game_open(const char *name)
{
    if (__nn_lib->version < 2) { GAME_OPEN_REPORT("%s: the firmware is too old (no fonts)\n", name); return 1; }
    in = sys_open("/dev/input", O_RDONLY | O_NONBLOCK);
    if (in < 0) { GAME_OPEN_REPORT("%s: /dev/input: %s\n", name, errstr(in)); return 1; }
    lcd = sys_open("/dev/lcd", O_WRONLY);
    if (lcd < 0) { GAME_OPEN_REPORT("%s: /dev/lcd: %s\n", name, errstr(lcd)); sys_close(in); return 1; }
#ifdef SLIDE_FRAME_HEAP
    if (!(fb = sys_alloc(GAME_FB_SIZE))) {
        GAME_OPEN_REPORT("%s: no memory for the display\n", name);
        sys_close(lcd);
        sys_close(in);
        return 1;
    }
#endif
#ifndef TEXTINPUT_EVENTS_ONLY
#ifndef VOX_INPUT
    seed = sys_uptime() * 2654435761u + 1u;
#endif
    pressed = 0;
    memset(keys_down, 0, sizeof keys_down);
    pad_down = 0;
    mouse_buttons = 0;
    mouse_dx = mouse_dy = 0;
    knob = -1;
#endif
    return 0;
}

#undef GAME_OPEN_REPORT

int game_lcd_fd(void) { return lcd; }
#ifdef SIM_VOX_EXTERNAL
/* Vox draws by page. Allocate the shared editor's full frame only while
 * editing an address, not during startup, connect or gameplay. */
int game_editor_frame(int on)
{
    if (on) return (fb = sys_alloc(GAME_FB_SIZE)) ? 0 : -1;
    sys_free(fb);
    fb = 0;
    return 0;
}
#endif


void game_close(void)
{
#ifdef SLIDE_FRAME_HEAP
    if (!fb) return;
    sys_free(fb);
    fb = 0;
#endif
    sys_close(lcd);
    sys_close(in);
}

#ifdef VOX_INPUT
/* Vox owns this translation unit and uses a fixed keypad layout. */
static const uint16_t pad[10] = { 0, GAME_QUIT, GAME_UP, GAME_LOUDER, GAME_LEFT, GAME_A,
                                  GAME_RIGHT, GAME_BAG, GAME_DOWN, GAME_NEXT };
#else
static uint16_t pad[10] = { 0, GAME_QUIT, GAME_UP, GAME_LOUDER, GAME_LEFT, GAME_A, GAME_RIGHT, GAME_FASTER,
                            GAME_DOWN, GAME_QUIETER };

void game_pad_map(unsigned key, unsigned action) { if (key >= 1 && key <= 9) pad[key] = (uint16_t)action; }
#endif

static unsigned pad_action(unsigned code) { return code < 10 ? pad[code] : 0; }

static unsigned key_action(unsigned code)
{
#ifdef VOX_DETAIL_INPUT
    /* Two USB usage codes per byte; zero is unbound, otherwise bit+1.
     * The endpoint editor is a separate program, so this map is fixed. */
#define KBIT(a) ((a) ? __builtin_ctz((unsigned)(a)) + 1u : 0u)
#define KEYS(even, a, b) [(even) / 2u] = KBIT(a) | (KBIT(b) << 4)
    static const uint8_t map[] = {
        KEYS(0x04, GAME_SLOWER, 0), KEYS(0x06, 0, GAME_FASTER), /* A D */
        KEYS(0x16, GAME_DOWN, 0), KEYS(0x1a, GAME_UP, 0),      /* S W */
        KEYS(0x2c, GAME_A, GAME_QUIETER),                      /* Space - */
        KEYS(0x2e, GAME_LOUDER, GAME_SLOWER),                  /* = [ */
        KEYS(0x30, GAME_FASTER, 0),                            /* ] */
        KEYS(0x3a, 0, GAME_KNOB), KEYS(0x3c, GAME_QUIETER, 0), /* F2 F3 */
        KEYS(0x4e, GAME_PAGE, GAME_RIGHT),                     /* PgDn, right */
        KEYS(0x50, GAME_LEFT, GAME_DOWN), KEYS(0x52, GAME_UP, 0),
        KEYS(0x56, GAME_QUIETER, GAME_LOUDER),                  /* keypad - + */
    };
#undef KEYS
#undef KBIT
    if (code >= 2u * sizeof map) return 0;
    unsigned bit = (map[code >> 1] >> ((code & 1u) * 4u)) & 15u;
    return (1u << bit) >> 1;
#else
    if (typing && code >= NN_KEY_A && code < NN_KEY_ENTER) return 0;      /* letters and digits are text */
    switch (code) {
    case NN_KEY_UP: case NN_KEY_A + 'w' - 'a': return GAME_UP;
    case NN_KEY_DOWN: case NN_KEY_A + 's' - 'a': return GAME_DOWN;
#ifdef VOX_INPUT
    case 0x3c: return GAME_QUIETER; /* USB HID F3: Vox quality */
    case NN_KEY_LEFT: return GAME_LEFT;
    case NN_KEY_RIGHT: return GAME_RIGHT;
    case NN_KEY_A: return GAME_SLOWER;              /* vox: A and D step aside, as [ and ] */
    case NN_KEY_A + 'd' - 'a': return GAME_FASTER;
#else
    case NN_KEY_LEFT: case NN_KEY_A: return GAME_LEFT;
    case NN_KEY_RIGHT: case NN_KEY_A + 'd' - 'a': return GAME_RIGHT;
#endif
#ifdef VOX_INPUT
    case NN_KEY_SPACE: return GAME_A;               /* vox: Enter sends chat, not a jump */
#else
    case NN_KEY_SPACE: case NN_KEY_ENTER: return GAME_A;
    case NN_KEY_ESC: case NN_KEY_A + 'q' - 'a': return GAME_QUIT;
    case 0x2d: case 0x56: return GAME_QUIETER;      /* - and the keypad's - */
    case NN_KEY_F1 + 1: return GAME_KNOB;            /* F2 */
#endif
    case 0x2e: case 0x57: return GAME_LOUDER;       /* = (+) and the keypad's + */
    case 0x4e: return GAME_PAGE;                     /* Page Down */
    case 0x30: return GAME_FASTER;                   /* ] */
    case 0x2f: return GAME_SLOWER;                   /* [ */
    default: return 0;
    }
#endif
}

/* The actions of all the keys down now. */
static unsigned held_actions(void)
{
    unsigned h = 0;
    for (unsigned i = 0; i < sizeof keys_down; ++i)
        for (unsigned k = 0, bits = keys_down[i]; bits; ++k, bits >>= 1)
            if (bits & 1) h |= key_action(i * 8 + k);
    for (unsigned k = 1; k <= 9; ++k)
        if (pad_down >> k & 1) h |= pad_action(k);
#ifndef VOX_INPUT
    if (mouse_buttons) h |= GAME_A;
#endif
    return h;
}

void game_poll(void)
{
    struct nn_input_event ev[4];
    int n;
#ifdef TEXTINPUT_EVENTS_ONLY
    /* The editor owns all event interpretation in its raw watcher. */
    while ((n = sys_read(in, ev, sizeof ev)) > 0)
        for (int i = 0; i < n / (int)sizeof ev[0]; ++i) WATCH(&ev[i], 0);
#else
    while ((n = sys_read(in, ev, sizeof ev)) > 0)
        for (int i = 0; i < n / (int)sizeof ev[0]; ++i) {
            const struct nn_input_event *e = &ev[i];
            unsigned a;
            if (e->type == NN_INPUT_KEY) {
                a = key_action(e->code);
#ifdef VOX_INPUT
                if (e->value && typed_n < sizeof typed) {
                    char c = e->ch;
#ifndef VOX_DETAIL_INPUT
                    if (typing == GAME_TYPE_SERVER && e->code == NN_KEY_UP) c = '\v';
                    if (typing == GAME_TYPE_SERVER && e->code == NN_KEY_DOWN) c = '\t';
#endif
                    if (c) typed[typed_n++] = c;
                }
#else
                if (typing && e->value && typed_n < sizeof typed) {
                    char c = e->code == NN_KEY_BACKSPACE ? '\b' : e->code == NN_KEY_TAB ? '\t'
                           : e->code >= NN_KEY_A && e->code < NN_KEY_ENTER ? e->ch : 0;
                    if (c) typed[typed_n++] = c;
                }
#endif
                if (e->value) keys_down[e->code >> 3] |= (uint8_t)(1u << (e->code & 7));
                else keys_down[e->code >> 3] &= (uint8_t)~(1u << (e->code & 7));
            } else if (e->type == NN_INPUT_PAD && e->code <= 9) {
#if defined(VOX_INPUT) && !defined(VOX_DETAIL_INPUT)
                if (typing == GAME_TYPE_SERVER && e->code) {
                    unsigned k = e->code;
                    /* A pad release in the form navigates or opens the
                     * editor; it is never passed as a digit to the editor. */
                    if (!e->value && edit_pad == k && typed_n < sizeof typed) {
                        typed[typed_n++] = k == 1 || k == 9 ? 27 : k == 2 ? '\v' :
                                           k == 8 ? '\t' : k == 5 ? '\r' : '0';
                        edit_pad = 0;
                    } else if (e->value) edit_pad = (uint8_t)k;
                    continue;
                }
#endif
                a = pad_action(e->code);
                if (e->value) pad_down |= (uint16_t)(1u << e->code);
                else pad_down &= (uint16_t)~(1u << e->code);
            } else if (e->type == NN_INPUT_KNOB) {
                knob = (int)NN_KNOB_POSITION(e);
                WATCH(e, 0);
                continue;
            } else if (e->type == NN_INPUT_MOUSE) {
                /* Motion adds up; a button going down is the action key. */
                unsigned down = e->code & (unsigned)~mouse_buttons;
                mouse_dx += e->dx;
                mouse_dy += e->dy;
                mouse_buttons = e->code;
#ifdef VOX_INPUT
                /* Latch both edges even if the release is in this poll. */
                pressed |= (down & (NN_MOUSE_LEFT | NN_MOUSE_RIGHT)) * GAME_MOUSE_LEFT;
                if ((int8_t)e->value) pressed |= (int8_t)e->value > 0 ? GAME_PREV : GAME_NEXT;
#else
                if (menu_mouse) {
                    menu_wheel += (int8_t)e->value;
                    menu_click |= down & (NN_MOUSE_LEFT | NN_MOUSE_RIGHT);
                    continue;
                }
                if ((int8_t)e->value) pressed |= (int8_t)e->value > 0 ? GAME_LOUDER : GAME_QUIETER;   /* the wheel */
#endif
                if (down) { any = 1; pressed |= GAME_A; }
                WATCH(e, 0);
                continue;
            } else {
                continue;
            }
            if (e->value) { any = 1; pressed |= a; }
            WATCH(e, a);
        }
#endif
}

unsigned game_pressed(void)
{
    game_poll();
    unsigned p = pressed;
    pressed = 0;
    return p;
}

unsigned game_held(void) { return held_actions(); }

void game_typing(int on)
{
#ifdef VOX_DETAIL_INPUT
    (void)on;   /* the separate launcher owns address/name editing */
#else
    typing = on;
#ifdef VOX_INPUT
    edit_pad = 0;
#endif
#endif
#ifdef VOX_INPUT
    pressed &= ~(GAME_MOUSE_LEFT | GAME_MOUSE_RIGHT);
#endif
    typed_n = 0;
}

int game_typed(char *out, int max)
{
    int n = (int)typed_n < max ? (int)typed_n : max;
    memcpy(out, typed, (size_t)n);
    typed_n = 0;
    return n;
}

int game_knob(void) { return knob; }

int game_mouse_dx(void)
{
    int dx = mouse_dx;
    mouse_dx = 0;
    return dx;
}

unsigned game_mouse_buttons(void) { return mouse_buttons; }

int game_mouse_dy(void)
{
    int dy = mouse_dy;
    mouse_dy = 0;
    return dy;
}

#if !defined(VOX_INPUT) && !defined(TEXTINPUT_EVENTS_ONLY)
void game_menu_mouse(int on)
{
    menu_mouse = on;
    menu_wheel = menu_click = 0;
}

int game_menu_wheel(void) { int n = menu_wheel; menu_wheel = 0; return n; }
int game_menu_click(void) { int n = menu_click; menu_click = 0; return n; }
#endif

int game_write_page(int i, const uint8_t page[GAME_W])
{
    if (i >= 0) {
        int pos = sys_lseek(lcd, i * GAME_W, SEEK_SET);
        if (pos < 0) return pos;
    }
    return sys_write(lcd, page, GAME_W);
}

/* Both fonts fit one LCD page. Leave the bottom row of a small HUD alone. */
void game_page_text(uint8_t page[GAME_W], int x, const char *s, int big)
{
    int step = big ? 6 : 4;
    if (x < 0) x = (GAME_W + 1 - (int)strlen(s) * step) / 2;
    for (; *s; ++s) {
        unsigned ch = (unsigned char)*s - 32u;
        if (ch >= 96) ch = '?' - 32;
        if (big) {
            const uint8_t *glyph = __nn_lib->font5x7[ch];
            for (int i = 0; i < 6; ++i, ++x)
                if ((unsigned)x < GAME_W) page[x] = i < 5 ? glyph[i] : 0;
        } else {
            unsigned glyph = __nn_lib->font3x5[ch];  /* 15 bits; the fourth column is space */
            for (int i = 0; i < 4; ++i, ++x, glyph >>= 5)
                if ((unsigned)x < GAME_W) page[x] = (page[x] & 0x80) | ((glyph & 31) << 1);
        }
    }
}

void game_show_until(uint32_t at)
{
    sys_write(lcd, fb, GAME_FB_SIZE);
    game_wait_until(at);
}

void game_wait_until(uint32_t at)
{
    for (;;) {
        game_poll();
        int32_t left = (int32_t)(at - sys_uptime());
        if (left <= 0) return;
        sys_sleep(left < 10 ? (uint32_t)left : 10u);
    }
}

void game_clear(void) { memset(fb, 0, GAME_FB_SIZE); }

uint8_t *game_fb(void) { return fb; }

void game_pixel(int x, int y, int on)
{
    if (x < 0 || x >= GAME_W || y < 0 || y >= GAME_H) return;
    uint8_t *b = &fb[x + GAME_W * (y >> 3)], bit = (uint8_t)(1u << (y & 7));
    *b = on ? (uint8_t)(*b | bit) : (uint8_t)(*b & ~bit);
}

int game_get(int x, int y)
{
    if (x < 0 || x >= GAME_W || y < 0 || y >= GAME_H) return 1;      /* outside counts as a wall */
    return fb[x + GAME_W * (y >> 3)] >> (y & 7) & 1;
}

void game_fill(int x, int y, int w, int h, int on)
{
    int x0 = x < 0 ? 0 : x, y0 = y < 0 ? 0 : y;
    int x1 = x + w > GAME_W ? GAME_W : x + w, y1 = y + h > GAME_H ? GAME_H : y + h;
    if (x0 >= x1 || y0 >= y1) return;
    /* The LCD packs 8 rows per byte: update a whole column slice at once. */
    for (int p = y0 >> 3; p <= (y1 - 1) >> 3; ++p) {
        int py = p * 8, lo = y0 > py ? y0 - py : 0, hi = y1 - py < 8 ? y1 - py : 8;
        unsigned m = ((1u << hi) - 1u) ^ ((1u << lo) - 1u);
        uint8_t *b = fb + p * GAME_W + x0;
        for (int xx = x0; xx < x1; ++xx, ++b) *b = (uint8_t)(on ? *b | m : *b & ~m);
    }
}

void game_box(int x, int y, int w, int h)
{
    game_fill(x, y, w, 1, 1);
    game_fill(x, y + h - 1, w, 1, 1);
    game_fill(x, y, 1, h, 1);
    game_fill(x + w - 1, y, 1, h, 1);
}

static int draw(int x, int y, const char *s, int big)
{
    int step = big ? 6 : 4, width = (int)strlen(s) * step - 1;
    if (x < 0) x = (GAME_W - width) / 2;
    for (; *s; ++s, x += step) {
        unsigned c = (unsigned char)*s < 0x20 || (unsigned char)*s > 0x7f ? '?' - 0x20 : (unsigned char)*s - 0x20u;
        for (int col = 0; col < step - 1; ++col)
            for (int row = 0; row < (big ? 7 : 5); ++row) {
                int on = big ? __nn_lib->font5x7[c][col] >> row & 1 : __nn_lib->font3x5[c] >> (col * 5 + row) & 1;
                game_pixel(x + col, y + row, on);
            }
    }
    return width;
}

int game_text(int x, int y, const char *s) { return draw(x, y, s, 0); }
int game_big(int x, int y, const char *s) { return draw(x, y, s, 1); }

int game_number(int x, int y, unsigned n)
{
    char digits[12];
    nn_snprintf(digits, sizeof digits, "%u", n);
    return game_text(x, y, digits);
}

uint32_t game_rand(void)
{
    seed ^= seed << 13;
    seed ^= seed >> 17;
    seed ^= seed << 5;
    return seed;
}

int game_over(unsigned score, unsigned *best)
{
    char line[24];
    if (score > *best) *best = score;
    game_fill(22, 10, 84, 44, 0);
    game_box(22, 10, 84, 44);
    game_big(-1, 14, "GAME OVER");
    nn_snprintf(line, sizeof line, "SCORE %u", score);
    game_text(-1, 25, line);
    nn_snprintf(line, sizeof line, "BEST %u", *best);
    game_text(-1, 32, line);
    game_text(-1, 40, "ANY KEY: AGAIN");
    game_text(-1, 46, "ESC OR Q: QUIT");
    game_show_until(sys_uptime() + 400u);            /* a moment before a key counts */
    game_pressed();
    any = 0;
    for (;;) {
        unsigned p = game_pressed();
        if (p & GAME_QUIT) return 0;
        if (any) return 1;
        sys_sleep(20);
    }
}
