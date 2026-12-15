/* SPDX-License-Identifier: GPL-3.0-or-later */
/* slide: play a melody on a slide instrument. Notes scroll in from the right;
 * hold the pitch cursor on each note while it crosses the line at the left,
 * and blow (hold Space, Enter, the left or right arrow, a mouse button or
 * keypad 4 or 5) for as long as the note lasts. Notes may glide from one
 * pitch to another. The mouse's up-down motion moves the pitch freely; Up/Down
 * (or W/S, keypad 2/8) step a semitone each press and repeat while held. Esc,
 * q or keypad 1 stop.
 *
 *   slide [OPTIONS]                the menu: the folders and songs in /etc/slide
 *   slide [OPTIONS] DIR            choose a song from the .nns files in DIR
 *   slide [OPTIONS] FILE.nns       play one
 *   -q  no sound      -v  volume 0-10 (0: silent); also - and =, keypad 3 and 9, the wheel
 *   -x  scroll speed 1-10 (4): 30 40 50 60 70 80 90 100 120 150% of the chart's;
 *       also keypad 7 (faster, round to 1) and [ ], on every screen
 *   -k  start with the knob on: the board's VR1 sets the pitch (keypad 6 or F2
 *       turn it on and off on every screen); -r turns it the other way
 *   -w  the sound: direct square pulse saw triangle sine soft (direct; the
 *       others are synthesized, and this buzzer plays them quietly unless loud)
 *   -s  mouse sensitivity, 1/64 semitone per count (4)
 *   -o  octaves the buzzer plays above the chart (1; 0-2)
 *
 * The menu (four-level gray, like the launcher): the folders and songs kept
 * in /etc/slide, a path a line (without it, /home as Internal and /usb as USB
 * drive). Up/Down (keypad 2/8, the mouse) choose; Enter (keypad 5) opens;
 * Left (keypad 4) asks to remove the row from the menu (5 removes it, any
 * other key keeps it; the files stay); the last row, Add, opens a folder
 * picker from / that adds a folder (This folder) or a .nns file. Esc leaves.
 *
 * The song list: Up/Down (keypad 2/8, the mouse) choose, and after a moment
 * the buzzer plays the song's melody; Left/Right (keypad 4) change the order
 * (title, difficulty, length, notes); Page Down a page; typing
 * searches titles and file names (Backspace, Esc clears); Tab the sound;
 * Enter, Space, a click or keypad 5 play; Esc or keypad 1 leave.
 *
 * Charts come from tools/mkslide.py, which documents the .nns format. The
 * buzzer plays the pitch you blow through /dev/tone, set when it changes. */
#include "game.h"
#include "../lib/fmt.h"
#include "../lib/stdio.h"
#include "../lib/string.h"
#include "../lib/sys.h"
#include "../user/cmds.h"
#include "nngray4.h"

#define FRAME_MS 25u
#define CURSOR_X 20                   /* the line notes are played at */
#define Y_MID 34                      /* middle C; 2 pixels per semitone */
#define Y_TOP 7                       /* rows above are the score's */
#define PITCH_MAX 256                 /* 1/16 semitone: 16 semitones each way */
#define TOLERANCE 12                  /* 3/4 semitone counts as on the note */
#define WINDOW 24                     /* notes held at once (tools/mkslide.py checks charts) */
#define LEAD_IN 2500                  /* ms before the chart's time 0 */
#define KEY_DELAY 180u                /* ms before Up/Down repeat */
#define KEY_REPEAT 40u                /* ms between repeats: 25 semitones a second */
#define HEADER_V1 48
#define HEADER_V2 80
#define NOTE_BYTES 12
#define BLOW (GAME_A | GAME_LEFT | GAME_RIGHT)
/* The screens that are not the song are kept out of cmd_slide: inlined, their
 * buffers would stay on the 1 KiB stack under play() (a reset with Bad Apple). */
#define SCREEN __attribute__((noinline))

struct note {
    uint32_t start;                   /* ms */
    uint16_t len, hit;                /* ms; ms blown on pitch */
    int16_t p0, p1;                   /* 1/16 semitone */
};

static struct {
    int fd;                           /* -1 when no chart is open */
    uint16_t count;
    uint32_t length;                  /* ms */
    uint32_t speed;                   /* pixels per 10 s, as played */
    int32_t ahead, behind;            /* window in ms, recomputed only if speed changes */
    uint32_t base_speed;              /* and as the chart says */
    uint8_t header, level;            /* header bytes; difficulty 1-10, 0 unknown */
    char title[32], artist[24];
} chart = { .fd = -1 };

/* Chart headers are read into this, not onto the 1 KiB stack. */
static uint8_t header[HEADER_V2];

static struct note win[WINDOW];
static uint32_t judged_slots;
_Static_assert(WINDOW <= 32, "one bit for each judged note");
static unsigned win_first, win_n;      /* a ring of the notes on screen, oldest first */
/* Each argument is below twice WINDOW, so only one wrap is needed. */
static unsigned ring(unsigned i) { return i < WINDOW ? i : i - WINDOW; }
static unsigned loaded;               /* notes read from the file */
static uint8_t stage[8 * NOTE_BYTES];
static unsigned stage_at, stage_n;
static int read_error;

static int snd = -1, sound = 1, no_audio, octave = 1;
static uint32_t sounding;             /* the frequency set, 1/100 Hz; 0 silent */
static int volume = 0, wave = NN_WAVE_DIRECT;       /* silent until turned up */
static const char *const wave_names[NN_WAVES] = { "direct", "square", "pulse", "saw", "triangle", "sine", "soft" };
/* Volume steps 0-10 as /dev/tone's 0-100: with the direct wave (on for
 * (v/100)^2 of half a period) the note's strength goes 0.02 0.06 0.12 0.2 0.31
 * 0.44 0.6 0.77 0.93 1, about equal steps to the ear. */
static const uint8_t loudness[11] = { 0, 12, 20, 28, 36, 45, 54, 64, 75, 87, 100 };

static int sens = 4;

/* The knob (VR1): its range past a little at each end is +-KNOB_SEMIS. */
#define KNOB_LO 40
#define KNOB_HI 4055
#define KNOB_SEMIS 14
#define KNOB_TAKEOVER 64                /* ADC counts from the last manual pitch edit */
static int knob_on, knob_reverse;

/* The cursor (1/64 semitone) for the knob's position. */
static int knob_pitch(int v)
{
    if (knob_reverse) v = 4095 - v;
    v = v < KNOB_LO ? KNOB_LO : v > KNOB_HI ? KNOB_HI : v;
    return (v - KNOB_LO) * (2 * KNOB_SEMIS * 64) / (KNOB_HI - KNOB_LO) - KNOB_SEMIS * 64;
}

/* Keypad 6 / F2: the knob on or off; 1 when it changed. */
static int knob_keys(unsigned pressed)
{
    if (!(pressed & GAME_KNOB)) return 0;
    knob_on = !knob_on;
    return 1;
}

/* Scroll speed: the LCD's crystal is slow (it smears from about 20 frames a
 * second), so notes that move fewer pixels a frame stay sharper, glides most. */
static int speed = 4;
static const uint8_t speed_percent[11] = { 0, 30, 40, 50, 60, 70, 80, 90, 100, 120, 150 };

static void apply_speed(void)
{
    uint32_t s = chart.base_speed * speed_percent[speed] / 100u;
    chart.speed = s < 15u ? 15u : s > 2000u ? 2000u : s;   /* keeps the arithmetic in range */
    chart.ahead = (int32_t)((GAME_W - CURSOR_X) * 10000u / chart.speed) + 40;
    chart.behind = (int32_t)((CURSOR_X + 4) * 10000u / chart.speed) + 40;
}

/* The speed keys: keypad 7 and ] faster (past 10 back to 1), [ slower; 1
 * when it changed. */
static int speed_keys(unsigned pressed)
{
    int v = speed;
    if (pressed & GAME_FASTER) v = v == 10 ? 1 : v + 1;
    if (pressed & GAME_SLOWER) v = v > 1 ? v - 1 : 1;
    if (v == speed) return 0;
    speed = v;
    apply_speed();
    return 1;
}

/* --- the chart file -------------------------------------------------------- */

static uint32_t le16(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8; }
static uint32_t le32(const uint8_t *p) { return le16(p) | le16(p + 2) << 16; }

static int clamp_pitch(int p) { return p > PITCH_MAX ? PITCH_MAX : p < -PITCH_MAX ? -PITCH_MAX : p; }

/* The header size of a chart's first n bytes (48 for version 1, 80 for 2),
 * or 0 if they are not a chart's. */
static unsigned header_size(const uint8_t *h, int n)
{
    if (n < HEADER_V1 || memcmp(h, "NNSL", 4) || le16(h + 14) == 0) return 0;
    if (h[4] == 1 && h[5] == HEADER_V1) return HEADER_V1;
    if (h[4] == 2 && h[5] == HEADER_V2 && n >= HEADER_V2 && h[72] <= 10) return HEADER_V2;
    return 0;
}

static void text_field(char *to, const uint8_t *from, unsigned size)
{
    memcpy(to, from, size - 1);
    to[size - 1] = 0;
}

static void close_chart(void)
{
    if (chart.fd >= 0) sys_close(chart.fd);
    chart.fd = -1;
}

/* 0, or 1 having said why when quiet is 0. */
SCREEN static int open_chart(const char *path, int quiet)
{
    uint8_t *h = header;
    close_chart();
    chart.fd = sys_open(path, O_RDONLY);
    if (chart.fd < 0) {
        if (!quiet) printf("slide: %s: %s\n", path, errstr(chart.fd));
        chart.fd = -1;
        return 1;
    }
    int r = sys_read(chart.fd, h, HEADER_V2);
    unsigned size = header_size(h, r);
    if (!size) {
        if (!quiet) printf("slide: %s: not a chart (tools/mkslide.py makes them)\n", path);
        close_chart();
        return 1;
    }
    chart.header = (uint8_t)size;
    chart.count = (uint16_t)le16(h + 6);
    chart.length = le32(h + 8);
    chart.base_speed = le16(h + 14);
    apply_speed();
    text_field(chart.title, h + 16, sizeof chart.title);
    if (size == HEADER_V2) {
        text_field(chart.artist, h + 48, sizeof chart.artist);
        chart.level = h[72];
    } else {
        chart.artist[0] = 0;
        chart.level = 0;
    }
    return 0;
}

static void rewind_chart(void)
{
    win_first = win_n = loaded = stage_at = stage_n = 0;
    read_error = 0;
    if (sys_lseek(chart.fd, chart.header, SEEK_SET) < 0) read_error = 1;
}

/* The start of the next note in the file: 0 when there is none (or it
 * cannot be read), else 1. */
static int peek_start(int32_t *start)
{
    if (loaded == chart.count || read_error) return 0;
    if (stage_at == stage_n) {
        unsigned n = chart.count - loaded < 8u ? chart.count - loaded : 8u;
        int r = sys_read(chart.fd, stage, n * NOTE_BYTES);
        if (r != (int)(n * NOTE_BYTES)) { read_error = 1; return 0; }
        stage_at = 0;
        stage_n = n;
    }
    *start = (int32_t)le32(stage + stage_at * NOTE_BYTES);
    return 1;
}

/* The note peek_start found, into the window. */
static void load_note(void)
{
    const uint8_t *p = stage + stage_at++ * NOTE_BYTES;
    unsigned i = ring(win_first + win_n++);
    struct note *n = &win[i];
    n->start = le32(p);
    n->len = (uint16_t)le16(p + 4);
    if (!n->len) n->len = 1;          /* a damaged file: judge() divides by it */
    n->p0 = (int16_t)clamp_pitch((int16_t)le16(p + 6));
    n->p1 = (int16_t)clamp_pitch((int16_t)le16(p + 8));
    n->hit = 0;
    judged_slots &= ~(1u << i);
    ++loaded;
}

/* --- drawing -------------------------------------------------------------- */

static int ypix(int p)                 /* p in 1/16 semitone; floor(p / 8) */
{
    int y = Y_MID - ((p + 4096) >> 3) + 512;
    return y < Y_TOP ? Y_TOP : y > GAME_H - 1 ? GAME_H - 1 : y;
}

/* A note's pitch `into` ms after its start, gliding with an ease in and out. */
static int pitch_at(const struct note *n, int into)
{
    if (n->p0 == n->p1 || into <= 0) return n->p0;
    if (into >= n->len) return n->p1;
    int f = into * 256 / n->len;                               /* 0-255 */
    int e = f * f * (768 - 2 * f) >> 16;                        /* smoothstep, 0-256 */
    return n->p0 + (n->p1 - n->p0) * e / 256;
}

/* The screen x of song time `at` while the clock shows `t`. */
static int xpix(int32_t at, int32_t t)
{
    return CURSOR_X + (int)((at - t) * (int32_t)chart.speed / 10000);
}

static void vline(int x, int y0, int y1)
{
    if (y0 > y1) { int s = y0; y0 = y1; y1 = s; }
    for (int y = y0; y <= y1; ++y) game_pixel(x, y, 1);
}

static void invert(int x, int y, int w, int h)
{
    for (int j = y; j < y + h; ++j)
        for (int i = x; i < x + w; ++i) game_pixel(i, j, !game_get(i, j));
}

static void draw_note(const struct note *n, int32_t t)
{
    int x0 = xpix((int32_t)n->start, t), x1 = xpix((int32_t)(n->start + n->len), t);
    if (x1 < 0 || x0 >= GAME_W) return;
    int prev = -1;
    for (int x = x0 < 0 ? 0 : x0; x <= x1 && x < GAME_W; ++x) {
        int into = n->p0 != n->p1 && x1 > x0 ? (x - x0) * n->len / (x1 - x0) : 0;
        int y = ypix(pitch_at(n, into));
        if (x < CURSOR_X && (x & 1)) { prev = y; continue; }  /* played: dotted */
        if (prev >= 0 && (prev - y > 1 || y - prev > 1)) vline(x, prev, y);
        game_pixel(x, y, 1);
        game_pixel(x, y + 1, 1);
        prev = y;
    }
    if (x0 >= 0 && x0 >= CURSOR_X) vline(x0, ypix(n->p0) - 1, ypix(n->p0) + 2);   /* where it starts */
}

static void draw_cursor(int p, int blowing)
{
    int y = ypix(p >> 2);
    for (int yy = Y_TOP; yy < GAME_H; yy += 3) game_pixel(CURSOR_X, yy, 1);
    game_fill(CURSOR_X - 3, y - 2, 7, 6, 0);
    game_box(CURSOR_X - 3, y - 2, 7, 6);
    if (blowing) game_fill(CURSOR_X - 2, y - 1, 5, 4, 1);
}

/* --- sound ---------------------------------------------------------------- */

/* C4 ... C5 in 1/100 Hz. */
static const uint32_t c4_octave[13] = { 26163, 27718, 29366, 31113, 32963, 34923, 36999,
                                        39200, 41530, 44000, 46616, 49388, 52325 };

static uint32_t centihertz(int p16)
{
    int semis = (p16 + 384) >> 4, frac = (p16 + 384) & 15;      /* semitones from C2 */
    int oct = semis / 12 - 2 + octave, n = semis % 12;
    uint32_t f = c4_octave[n] + ((c4_octave[n + 1] - c4_octave[n]) * (uint32_t)frac >> 4);
    return oct >= 0 ? f << oct : f >> -oct;
}

static int put(uint32_t w)
{
    uint8_t b[4] = { (uint8_t)w, (uint8_t)(w >> 8), (uint8_t)(w >> 16), (uint8_t)(w >> 24) };
    return sys_write(snd, b, 4);
}

static void sound_start(void)
{
    if (!sound) return;
    snd = sys_open("/dev/tone", O_WRONLY);
    if (snd < 0) { sound = 0; no_audio = 1; return; }          /* told at the end */
    sounding = 0;
    put(NN_TONE_WAVE(wave));         /* an older firmware has neither: its square wave, loud */
    put(NN_TONE_VOLUME(loudness[volume]));
}

/* The pitch while blowing, else silence; written only when it changes. */
static void sound_set(int p16, int blowing)
{
    if (snd < 0) return;
    uint32_t f = blowing ? centihertz(p16) : 0;
    if (f == sounding) return;
    if (put(f) == 4) sounding = f;
}

/* The volume keys: one step each; 1 when it changed. */
static int volume_keys(unsigned pressed)
{
    int v = volume + ((pressed & GAME_LOUDER) != 0) - ((pressed & GAME_QUIETER) != 0);
    v = v < 0 ? 0 : v > 10 ? 10 : v;
    if (v == volume) return 0;
    volume = v;
    if (snd >= 0) put(NN_TONE_VOLUME(loudness[volume]));
    return 1;
}

static void next_wave(void)
{
    wave = (wave + 1) % NN_WAVES;
    if (snd >= 0) put(NN_TONE_WAVE(wave));
}

static void sound_stop(void)
{
    if (snd >= 0) sys_close(snd);
    snd = -1;
}

/* --- gray menus ------------------------------------------------------------ */

/* The menus (sources, folders, songs) in four shades, as the launcher draws
 * them and with sdk/include/nngray4.h's timing: the picture is drawn black
 * and white in game_fb(), and shade() lays gray over parts of it; each scan
 * of the panel shows one of three phases of it, so a gray is that phase's
 * dots. The songs themselves stay black and white at the usual scan. */
#define SHADES 14
enum { UNDER, AROUND, OVER, TINT };     /* gray under the drawing, around it (the drawn turns white), over it, or the drawn in gray */
static struct shade { uint8_t x0, x1, y0, y1, level, how; } shades[SHADES];
static unsigned shades_n;
static struct { uint32_t next; uint8_t phase, on, failed; } gray;
static uint8_t gray_out[GAME_W];        /* one page for the LCD */

static void shade(int x, int y, int w, int h, unsigned level, unsigned how)
{
    if (shades_n < SHADES) shades[shades_n++] = (struct shade){ (uint8_t)x, (uint8_t)(x + w), (uint8_t)y, (uint8_t)(y + h),
                                                              (uint8_t)level, (uint8_t)how };
}

static void menu_clear(void)
{
    game_clear();
    shades_n = 0;
}

/* Page p of the picture for phase `phase`, in gray_out. */
static void compose(unsigned p, unsigned phase)
{
    const uint8_t (*m)[8] = nngray4_phase_masks[phase];
    memcpy(gray_out, game_fb() + p * GAME_W, GAME_W);
    for (unsigned i = 0; i < shades_n; ++i) {
        const struct shade *s = &shades[i];
        int top = (int)s->y0 - (int)p * 8, bottom = (int)s->y1 - (int)p * 8;
        if (bottom <= 0 || top >= 8) continue;
        unsigned rows = (0xffu << (top > 0 ? top : 0)) & (0xffu >> (bottom < 8 ? 8 - bottom : 0)) & 0xffu;
        for (unsigned x = s->x0; x < s->x1 && x < GAME_W; ++x) {
            unsigned d = rows & (s->level > 2 ? 0xffu : s->level ? m[s->level - 1][x & 7] : 0u), q = gray_out[x];
            gray_out[x] = (uint8_t)(s->how == UNDER ? q | d : s->how == AROUND ? (q & ~rows) | (d & ~q)
                                    : s->how == OVER ? (q & ~rows) | d : (q & ~rows) | (q & d));
        }
    }
}

static void gray_on(void)
{
    if (gray.on || gray.failed) return;
    if (sys_lcdmode(NN_LCD_FAST) < 0) { gray.failed = 1; return; }    /* an older firmware: dots, no flicker */
    nngray4_divider(NNGRAY4_DIV);
    gray.next = nngray4_micros() + 2u * NNGRAY4_US;
    gray.on = 1;
}

/* Back to the kernel's scan and SPI speed (the songs, and before leaving). */
static void gray_off(void)
{
    if (!gray.on) return;
    nngray4_divider(NNGRAY4_KERNEL_DIV);
    sys_lcdmode(NN_LCD_NORMAL);
    gray.on = 0;
}

/* Show the picture: one cycle of the three phases (31.6 ms), reading the
 * keys between them. Without gray, one phase's dots for 25 ms. */
__attribute__((noinline)) static void gray_show(void)
{
    gray_on();
    if (!gray.on) {
        for (unsigned p = 0; p < 8; ++p) { compose(p, 0); game_write_page((int)p, gray_out); }
        game_wait_until(sys_uptime() + FRAME_MS);
        return;
    }
    for (unsigned n = 0; n < NNGRAY4_PHASES; ++n) {
        if ((int32_t)(nngray4_micros() - gray.next) > (int32_t)NNGRAY4_LATE_US) gray.next = nngray4_micros() + 1000u;
        for (unsigned p = 0; p < 8; ++p) {
            compose(p, gray.phase);
            if (p < 2) nngray4_until(p ? gray.next : gray.next - NNGRAY4_LEAD_US);   /* page 0 just before */
            game_write_page((int)p, gray_out);
        }
        gray.next += NNGRAY4_US;
        gray.phase = gray.phase == NNGRAY4_PHASES - 1 ? 0 : gray.phase + 1;
        game_poll();
    }
}

/* The launcher's look: a title on a dark gray bar with a note at its right,
 * rows of 11 pixels (the chosen one black), hints on a light gray band. */
static void menu_bar(const char *title, const char *right)
{
    game_big(3, 2, title);
    if (right) game_text(126 - 4 * (int)strlen(right) + 1, 3, right);
    shade(0, 0, GAME_W, 11, 2, AROUND);
}

static void menu_footer(const char *hint)
{
    game_text(-1, 58, hint);
    shade(0, 56, GAME_W, 8, 1, UNDER);
}

/* 7x6 icons, a row a byte, bit 6 the left column. */
enum { ICON_FOLDER, ICON_SONG, ICON_ADD, ICON_UP, ICON_HERE, ICON_GONE };
static const uint8_t icons[][6] = {
    { 0x70, 0x7f, 0x41, 0x41, 0x41, 0x7f },
    { 0x18, 0x14, 0x12, 0x10, 0x70, 0x70 },
    { 0x00, 0x08, 0x08, 0x3e, 0x08, 0x08 },
    { 0x08, 0x1c, 0x2a, 0x08, 0x08, 0x08 },
    { 0x01, 0x02, 0x44, 0x28, 0x10, 0x00 },
    { 0x00, 0x22, 0x14, 0x08, 0x14, 0x22 },
};

/* Row i (0-3) of a menu: icon, name in the big font, value in dark gray. */
static void menu_row(int i, int chosen, unsigned icon, const char *name, const char *value)
{
    int y = 12 + 11 * i;
    for (int r = 0; r < 6; ++r)
        for (int c = 0; c < 7; ++c) if (icons[icon][r] >> (6 - c) & 1) game_pixel(3 + c, y + 3 + r, 1);
    game_big(13, y + 2, name);
    if (value) {
        int w = 4 * (int)strlen(value);
        game_text(GAME_W - 3 - w, y + 3, value);
        if (!chosen) shade(GAME_W - 3 - w, y + 3, w, 5, 2, TINT);
    }
    if (chosen) invert(0, y, GAME_W, 11);
}

/* More than four rows: a scroll bar at the right, the launcher's. */
static void menu_scroll(unsigned top, unsigned n)
{
    if (n <= 4) return;
    unsigned h = 44u * 4u / n, y = 12u + (44u - h) * top / (n - 4u);
    shade(126, 12, 2, 44, 1, OVER);
    shade(126, (int)y, 2, (int)h, 2, OVER);
}

/* s in at most n characters (n < 24): its end kept with ".." in front
 * (end), or its start with ".." after. */
static const char *fit(char out[24], const char *s, unsigned n, int end)
{
    size_t len = strlen(s);
    if (len <= n) return s;
    if (end) { out[0] = out[1] = '.'; strcpy(out + 2, s + len - (n - 2)); }
    else { memcpy(out, s, n - 2); strcpy(out + n - 2, ".."); }
    return out;
}

/* A system error as a note: "NO DEVICE". */
static void error_note(char *note, int e)
{
    nn_snprintf(note, 24, "%s", errstr(e));
    for (char *c = note; *c; ++c) if (*c >= 'a' && *c <= 'z') *c = (char)(*c - 32);
}

/* --- a song --------------------------------------------------------------- */

struct result { uint32_t score, percent_sum; unsigned hits, judged, combo, best_combo; int stopped; };

static const char *judge(struct note *n, struct result *r, unsigned *label_ms, uint32_t now)
{
    unsigned pct = n->hit * 100u / n->len;
    r->percent_sum += pct;
    r->judged++;
    if (pct >= 60) { r->hits++; r->combo++; } else r->combo = 0;
    if (r->combo > r->best_combo) r->best_combo = r->combo;
    r->score += pct * (10u + (r->combo < 20u ? r->combo : 20u)) / 10u;
    *label_ms = now + 500u;
    return pct >= 90 ? "PERFECT" : pct >= 75 ? "NICE" : pct >= 60 ? "OK" : "MISS";
}

/* Inputs are consumed between frames as well as at draw time. Credit the
 * state that was actually held in each interval, not the final sample for
 * the entire frame. */
static struct {
    struct result *result;
    const char *label;
    uint32_t epoch, label_until, repeat_at;
    int32_t t;
    int pitch, armed, blowing;
    int16_t knob_ref;                   /* -1 tracking VR1; -2 manual before first ADC sample */
    uint8_t buttons;
} live;

static void manual_pitch(int pitch)
{
    int knob = game_knob();
    live.knob_ref = (int16_t)(knob < 0 ? -2 : knob);
    live.pitch = pitch > PITCH_MAX * 4 ? PITCH_MAX * 4 : pitch < -PITCH_MAX * 4 ? -PITCH_MAX * 4 : pitch;
}

static void step_pitch(int step)
{
    manual_pitch(((live.pitch + 4096 + 32) & ~63) - 4096 + step);
}

SCREEN static void score_to(int32_t t)
{
    if (t <= live.t) return;
    for (unsigned i = 0; i < win_n; ++i) {
        unsigned j = ring(win_first + i), bit = 1u << j;
        struct note *n = &win[j];
        int32_t s = (int32_t)n->start, e = s + n->len;
        if ((judged_slots & bit) || s >= t) continue;
        int32_t a = live.t > s ? live.t : s, b = t < e ? t : e;
        if (b > a && live.blowing) {
            int d = (live.pitch >> 2) - pitch_at(n, (int)(a + (b - a) / 2 - s));
            if (d <= TOLERANCE && d >= -TOLERANCE) n->hit = (uint16_t)(n->hit + (b - a));
        }
        if (e <= t) {
            judged_slots |= bit;
            live.label = judge(n, live.result, &live.label_until, live.epoch + (uint32_t)t);
        }
    }
    live.t = t;
}

/* A full window is not necessarily full of active notes: a long note
 * can outlive shorter ones behind it. Discard the first judged note,
 * preserving the order of all remaining notes. */
static int free_slot(int32_t t)
{
    if (!judged_slots) {
        int32_t end = INT32_MAX;
        for (unsigned i = 0; i < WINDOW; ++i) {
            int32_t e = (int32_t)(win[i].start + win[i].len);
            if (e < end) end = e;
        }
        if (end > t) return 0;
        /* With more than WINDOW simultaneous notes the excess ones only
         * start scoring when a slot frees up. Never evict an active note. */
        score_to(end);
        if (!judged_slots) return 0;
    }
    unsigned slot = win_first;
    while (!(judged_slots >> slot & 1u)) slot = ring(slot + 1);
    judged_slots &= ~(1u << slot);
    while (slot != win_first) {
        unsigned prev = ring(slot + WINDOW - 1);
        win[slot] = win[prev];
        slot = prev;
    }
    win_first = ring(win_first + 1);
    --win_n;
    return 1;
}

/* Admit notes along the same timeline used for timestamped input and
 * drawing, without consuming held time before freeing an available slot. */
SCREEN static void score_until(int32_t t)
{
    int32_t next;
    while (peek_start(&next) && next <= t + chart.ahead) {
        if (win_n == WINDOW && (next > t + (int32_t)FRAME_MS || !free_slot(t))) break;
        load_note();
    }
    score_to(t);
}

static void slide_input(const struct nn_input_event *e, unsigned action, uint32_t now)
{
    int move = e->type == NN_INPUT_MOUSE ? e->dy : 0;
    int edge = (action & BLOW) || (e->type == NN_INPUT_MOUSE && e->code != live.buttons);
    int step = e->value ? (action & GAME_UP ? 64 : action & GAME_DOWN ? -64 : 0) : 0;
    int toggle = e->value && (action & GAME_KNOB);
    int knob = -1;
    if (e->type == NN_INPUT_KNOB && knob_on) {
        knob = game_knob();
        int ref = live.knob_ref;
        if (ref == -2) { live.knob_ref = (int16_t)knob; return; }
        if (ref >= 0 && knob - ref > -KNOB_TAKEOVER && knob - ref < KNOB_TAKEOVER) return;
    }
    if (!edge && !move && !step && !toggle && knob < 0) return;
    uint32_t at = now - (uint16_t)(now - e->ms);       /* latest matching 16-bit tick */
    score_until((int32_t)(at - live.epoch));
    if (e->type == NN_INPUT_MOUSE) live.buttons = e->code;
    if (move) manual_pitch(live.pitch - move * sens);
    if (step) { step_pitch(step); live.repeat_at = at + KEY_DELAY; }
    if (toggle && knob_keys(action) && knob_on) {
        live.knob_ref = -1;
        knob = game_knob();
    }
    if (knob >= 0) { live.knob_ref = -1; live.pitch = knob_pitch(knob); }
    if (edge) {
        unsigned held = game_held();
        if (!(held & BLOW)) live.armed = 1;
        live.blowing = live.armed && (held & BLOW) != 0;
    }
}

SCREEN static void play(struct result *r)
{
    memset(r, 0, sizeof *r);
    rewind_chart();
    char line[16];
    unsigned volume_until = 0, speed_until = 0, knob_until = 0;
    game_mouse_dy();
    game_pressed();
    uint32_t frame_at = sys_uptime();
    memset(&live, 0, sizeof live);
    live.result = r;
    live.epoch = frame_at + LEAD_IN;
    live.t = -LEAD_IN;
    live.armed = !(game_held() & BLOW);
    live.buttons = (uint8_t)game_mouse_buttons();
    live.knob_ref = -1;
    if (knob_on && game_knob() >= 0) live.pitch = knob_pitch(game_knob());
    game_watch(slide_input);
    for (;;) {
        unsigned pressed = game_pressed(), held = game_held();
        uint32_t now = sys_uptime();
        int32_t t = (int32_t)(now - live.epoch);
        if (pressed & GAME_QUIT) { r->stopped = 1; break; }
        if (volume_keys(pressed)) volume_until = now + 1000u;
        if (speed_keys(pressed)) speed_until = now + 1000u;
        if (pressed & GAME_KNOB) knob_until = now + 1000u;
        game_mouse_dy();               /* moves already applied by the watcher */

        score_until(t);
        int step = held & GAME_UP ? 64 : held & GAME_DOWN ? -64 : 0;
        if (step && (int32_t)(now - live.repeat_at) >= 0) live.repeat_at += KEY_REPEAT;
        else step = 0;
        if (step) step_pitch(step);
        sound_set(live.pitch >> 2, live.blowing);
        while (win_n && (judged_slots >> win_first & 1u) && (int32_t)(win[win_first].start + win[win_first].len) < t - chart.behind) {
            win_first = ring(win_first + 1);
            win_n--;
        }

        game_clear();
        for (int oct = -1; oct <= 1; ++oct)                      /* the Cs, dotted */
            for (int x = 0; x < GAME_W; x += 8) game_pixel(x, ypix(oct * 192), 1);
        for (unsigned i = 0; i < win_n; ++i) draw_note(&win[ring(win_first + i)], t);
        draw_cursor(live.pitch, live.blowing);
        game_fill(0, 0, GAME_W, Y_TOP - 1, 0);
        game_number(0, 0, r->score);
        if (r->combo >= 2) {
            nn_snprintf(line, sizeof line, "X%u", r->combo);
            game_text(GAME_W - 4 * (int)strlen(line), 0, line);
        }
        if ((int32_t)(volume_until - now) > 0) {
            nn_snprintf(line, sizeof line, "VOL %d", volume);
            game_text(-1, 0, line);
        } else if ((int32_t)(speed_until - now) > 0) {
            nn_snprintf(line, sizeof line, "SPEED %d", speed);
            game_text(-1, 0, line);
        } else if ((int32_t)(knob_until - now) > 0) {
            game_text(-1, 0, knob_on ? "KNOB ON" : "KNOB OFF");
        } else if (t < -500) game_text(-1, 0, "READY");
        else if (live.label && (int32_t)(live.label_until - now) > 0) game_text(-1, 0, live.label);
        if (t > (int32_t)chart.length + 1000 && (loaded == chart.count || read_error) && r->judged == loaded) break;
        if (read_error && !win_n) break;
        game_show_until(frame_at += FRAME_MS);
        if ((int32_t)(sys_uptime() - frame_at) > 200) frame_at = sys_uptime();    /* fell behind: no rush */
    }
    game_watch(0);
    sound_set(0, 0);
}

static const char *grade(const struct result *r)
{
    unsigned avg = chart.count ? r->percent_sum / chart.count : 0;
    return avg >= 90 ? "S" : avg >= 80 ? "A" : avg >= 70 ? "B" : avg >= 60 ? "C" : avg >= 50 ? "D" : "F";
}

/* 1 to play again, 0 to quit. A volume key plays the new volume. */
static uint8_t from_menu;            /* Esc goes back to the menu, not out */

SCREEN static int title_screen(void)
{
    char line[32];
    uint32_t beep_until = 0;
    gray_off();
    for (;;) {
        game_clear();
        if (strlen(chart.title) <= 21) game_big(-1, 3, chart.title);
        else game_text(-1, 4, chart.title);
        uint32_t s = chart.length / 1000u;
        nn_snprintf(line, sizeof line, "%u NOTES  %u:%02u", chart.count, s / 60u, s % 60u);
        game_text(-1, 14, line);
        game_text(-1, 24, "MOUSE, UP/DOWN: PITCH");
        game_text(-1, 31, "CLICK, SPACE: BLOW");
        nn_snprintf(line, sizeof line, "VOL %d  SPEED %d  KNOB %s", volume, speed, knob_on ? "ON" : "OFF");
        game_text(-1, 40, line);
        game_text(-1, 47, "SPACE OR CLICK: START");
        game_text(-1, 54, from_menu ? "ESC: BACK  -/=: VOLUME" : "ESC: QUIT  -/=: VOLUME");
        game_show_until(sys_uptime() + 40u);
        unsigned pr = game_pressed();
        if (pr & GAME_QUIT) { sound_set(0, 0); return 0; }
        if (pr & GAME_A) { sound_set(0, 0); return 1; }
        if (volume_keys(pr)) { sound_set(0, 1); beep_until = sys_uptime() + 150u; }     /* middle C */
        speed_keys(pr);                                    /* shown on the next frame */
        knob_keys(pr);
        if (beep_until && (int32_t)(sys_uptime() - beep_until) >= 0) { sound_set(0, 0); beep_until = 0; }
    }
}

/* 1 to play again, 0 to quit (or go back to the list). */
SCREEN static int results(const struct result *r, int from_list)
{
    char line[32];
    game_clear();
    game_text(-1, 1, chart.title);
    game_big(-1, 9, r->stopped ? "STOPPED" : grade(r));
    nn_snprintf(line, sizeof line, "SCORE %u", r->score);
    game_text(-1, 20, line);
    nn_snprintf(line, sizeof line, "HIT %u OF %u", r->hits, chart.count);
    game_text(-1, 27, line);
    nn_snprintf(line, sizeof line, "BEST COMBO %u", r->best_combo);
    game_text(-1, 34, line);
    game_text(-1, 46, "SPACE OR CLICK: AGAIN");
    game_text(-1, 53, from_list == 2 ? "ESC: BACK TO THE MENU" : from_list ? "ESC: BACK TO THE LIST" : "ESC: QUIT");
    game_show_until(sys_uptime() + 600u);                  /* a moment before a key counts */
    game_pressed();
    for (;;) {
        unsigned pr = game_pressed();
        if (pr & GAME_QUIT) return 0;
        if (pr & GAME_A) return 1;
        sys_sleep(20);
    }
}

/* --- the song list ---------------------------------------------------------- */

/* The list keeps 20 bytes a chart (a few KiB of RAM is all there is next to
 * two shells): its file name, the first letters of its title for sorting,
 * level, length and notes. Whole titles are read from the files for the rows
 * on screen (a small cache) and while searching. */
#define LIST_MAX 250
#define ROWS 6
#define ROW_Y 8                       /* the first row; a row every 7 pixels */
#define KEY 6                         /* title letters kept for sorting */
#define PREVIEW_DELAY 400u            /* ms on a song before its melody plays */
#define PREVIEW_MS 12000              /* how much of it, then again */
#define SEARCH_DELAY 250u             /* ms after the last key typed */
#define UPPER 0x80                    /* in level: the name ends in .NNS */
#define RESERVE 1024u                 /* bytes of heap the list leaves free */

struct entry {
    char base[9];                     /* the name without .nns: 8.3 names */
    char key[KEY];                    /* the title's first letters, lower case, not terminated */
    uint8_t level;                    /* 0-10 | UPPER */
    uint16_t secs, notes;
};

static char dir[NN_PATH_MAX], path[NN_PATH_MAX + 16];
static struct entry *list;
static uint8_t *order, *shown;        /* the list sorted; the sorted ones matching the search */
static uint8_t matches[LIST_MAX / 8 + 1];
static unsigned list_n, shown_n, skipped, left_out;
static int list_error;                /* why the last folder could not be listed */
static int sort_mode, sorted_mode = -1;
static const char *const sort_names[4] = { "TITLE", "LEVEL", "LENGTH", "NOTES" };
static char query[16];
static struct { int16_t entry; char title[21]; } titles[ROWS + 1];   /* the cache */
static unsigned titles_next;

static int lower(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }

static int contains(const char *hay, const char *needle)
{
    for (; *hay; ++hay) {
        unsigned i = 0;
        while (needle[i] && lower(hay[i]) == lower(needle[i])) ++i;
        if (!needle[i]) return 1;
    }
    return !*needle;
}

/* The base of a chart's name (NAME.nns, NAME up to 8 characters): its
 * length, or 0 if it is not one; *upper: the extension is in capitals. */
static unsigned chart_name(const char *name, int *upper)
{
    size_t n = strlen(name);
    if (n < 5 || n > 12 || name[n - 4] != '.' || lower(name[n - 3]) != 'n' || lower(name[n - 2]) != 'n'
        || lower(name[n - 1]) != 's')
        return 0;
    *upper = name[n - 3] == 'N';
    return (unsigned)(n - 4);
}

static const char *join(const struct entry *e)
{
    nn_snprintf(path, sizeof path, "%s%s%s%s", dir, dir[strlen(dir) - 1] == '/' ? "" : "/", e->base,
                e->level & UPPER ? ".NNS" : ".nns");
    return path;
}

/* A chart's header into h: its size, or 0. */
static unsigned read_header(const struct entry *e, uint8_t *h)
{
    int fd = sys_open(join(e), O_RDONLY), r = fd >= 0 ? sys_read(fd, h, HEADER_V2) : 0;
    if (fd >= 0) sys_close(fd);
    return header_size(h, r);
}

static const char *title_of(unsigned i)
{
    for (unsigned c = 0; c <= ROWS; ++c) if (titles[c].entry == (int)i) return titles[c].title;
    uint8_t *h = header;
    unsigned c = titles_next++ % (ROWS + 1);
    titles[c].entry = (int16_t)i;
    if (read_header(&list[i], h)) text_field(titles[c].title, h + 16, sizeof titles[c].title);
    else strcpy(titles[c].title, "?");
    return titles[c].title;
}

/* The charts in dir: their names first (a USB drive lists faster without
 * files opened in between), then each one's header. 0, or 1 having said why. */
SCREEN static int load_list(void)
{
    struct nn_dirent d;
    int upper;
    list = 0;
    skipped = left_out = 0;
    query[0] = 0;
    int fd = sys_open(dir, O_RDONLY | O_DIRECTORY);
    if (fd < 0) { printf("slide: %s: %s\n", dir, errstr(fd)); list_error = fd; return 1; }
    unsigned n = 0;
    while (sys_readdir(fd, &d) == 1) n += d.type == NN_TYPE_FILE && chart_name(d.name, &upper);
    sys_close(fd);
    if (n > LIST_MAX) n = LIST_MAX;
    /* One block: the entries, then the two orders. With too little memory,
     * as many as fit (said at the top of the list and at the end). */
    unsigned all = n;
    void *reserve = sys_alloc(RESERVE);                    /* left for the kernel: files, network */
    while (reserve && n && !(list = sys_alloc(n * (sizeof *list + 2)))) n = n * 3 / 4;
    if (reserve) sys_free(reserve);
    if (all && !list) { printf("slide: no memory for the list of %s\n", dir); list_error = SYS_ENOMEM; return 1; }
    left_out = all - n;
    order = (uint8_t *)(list + n);
    shown = order + n;
    fd = sys_open(dir, O_RDONLY | O_DIRECTORY);
    if (fd < 0) { printf("slide: %s: %s\n", dir, errstr(fd)); list_error = fd; return 1; }
    unsigned got = 0;
    while (got < n && sys_readdir(fd, &d) == 1) {
        unsigned len = d.type == NN_TYPE_FILE ? chart_name(d.name, &upper) : 0;
        if (!len) continue;
        memcpy(list[got].base, d.name, len);
        list[got].base[len] = 0;
        list[got++].level = upper ? UPPER : 0;
    }
    sys_close(fd);
    list_n = 0;
    for (unsigned i = 0; i < got; ++i) {
        uint8_t *h = header;
        struct entry e = list[i];
        unsigned size = read_header(&e, h);
        if (!size) { ++skipped; continue; }
        for (unsigned k = 0; k < KEY; ++k) e.key[k] = (char)lower(h[16 + k]);
        for (unsigned k = 0; k < KEY; ++k) if (!h[16 + k]) { memset(e.key + k, 0, KEY - k); break; }
        e.level = (uint8_t)((e.level & UPPER) | (size == HEADER_V2 ? h[72] : 0));
        e.secs = (uint16_t)(le32(h + 8) / 1000u);
        e.notes = (uint16_t)le16(h + 6);
        list[list_n++] = e;
    }
    for (unsigned c = 0; c <= ROWS; ++c) titles[c].entry = -1;
    sorted_mode = -1;
    memset(matches, 0xff, sizeof matches);
    return 0;
}

static int compare(const struct entry *a, const struct entry *b)
{
    int la = a->level & ~UPPER, lb = b->level & ~UPPER;
    int d = sort_mode == 1 ? la - lb : sort_mode == 2 ? a->secs - b->secs : sort_mode == 3 ? a->notes - b->notes : 0;
    if (!d) d = memcmp(a->key, b->key, KEY);
    return d ? d : strcmp(a->base, b->base);
}

/* Which charts match the search: the name, or the whole title from the file. */
SCREEN static void search(void)
{
    for (unsigned i = 0; i < list_n; ++i) {
        uint8_t *h = header;
        char title[32];
        int ok = !query[0] || contains(list[i].base, query);
        if (!ok && read_header(&list[i], h)) { text_field(title, h + 16, sizeof title); ok = contains(title, query); }
        if (ok) matches[i / 8] |= (uint8_t)(1u << (i % 8));
        else matches[i / 8] &= (uint8_t)~(1u << (i % 8));
    }
}

/* Sort and filter again; the selection stays on the same chart if it is
 * still shown. */
SCREEN static unsigned refresh(unsigned selected_entry)
{
    if (sorted_mode != sort_mode) {
        for (unsigned i = 0; i < list_n; ++i) {               /* insertion sort: a few hundred at most */
            unsigned j = i;
            while (j && compare(&list[order[j - 1]], &list[i]) > 0) { order[j] = order[j - 1]; --j; }
            order[j] = (uint8_t)i;
        }
        sorted_mode = sort_mode;
    }
    shown_n = 0;
    unsigned sel = 0;
    for (unsigned i = 0; i < list_n; ++i) {
        if (!(matches[order[i] / 8] >> (order[i] % 8) & 1)) continue;
        if (order[i] == selected_entry) sel = shown_n;
        shown[shown_n++] = order[i];
    }
    return sel;
}

SCREEN static void draw_list(unsigned sel, unsigned top, const char *note, int searching)
{
    char line[40];
    menu_clear();
    if (note) game_text(2, 1, note);
    else if (left_out) { nn_snprintf(line, sizeof line, "NO MEMORY: %u LEFT OUT", left_out); game_text(2, 1, line); }
    else if (query[0]) { nn_snprintf(line, sizeof line, "FIND: %s_", query); game_text(2, 1, line); }
    else { nn_snprintf(line, sizeof line, "BY %s", sort_names[sort_mode]); game_text(2, 1, line); }
    nn_snprintf(line, sizeof line, "%u/%u", shown_n ? sel + 1 : 0, shown_n);
    game_text(GAME_W - 4 * (int)strlen(line) - 1, 1, line);
    shade(0, 0, GAME_W, 7, 2, AROUND);                    /* white on a dark gray bar */
    if (searching) { game_text(-1, 24, "SEARCHING"); return; }
    if (!shown_n) {
        game_text(-1, 24, list_n ? "NO TITLE MATCHES" : "NO .NNS CHARTS HERE");
        return;
    }
    for (unsigned r = 0; r < ROWS && top + r < shown_n; ++r) {
        const struct entry *e = &list[shown[top + r]];
        int y = ROW_Y + 7 * (int)r;
        game_text(1, y, title_of(shown[top + r]));         /* 20 characters at most: 80 pixels */
        if (e->level & ~UPPER) {
            nn_snprintf(line, sizeof line, "%u", e->level & ~UPPER);
            int w = 4 * (int)strlen(line);
            game_fill(GAME_W - 10, y - 1, 10, 7, 0);
            game_text(GAME_W - w, y, line);
            if (top + r != sel) shade(GAME_W - w, y, w, 5, 2, TINT);   /* the level in dark gray */
        }
        if (top + r == sel) invert(0, y - 1, GAME_W, 7);
    }
    const struct entry *e = &list[shown[sel]];
    game_text(1, 52, chart.fd >= 0 && chart.artist[0] ? chart.artist : e->base);
    nn_snprintf(line, sizeof line, "LV %u  %u:%02u  %u NOTES", e->level & ~UPPER, e->secs / 60u, e->secs % 60u,
                e->notes);
    game_text(1, 58, line);
    shade(0, 50, GAME_W, 14, 1, UNDER);                   /* the chosen song's details on light gray */
}

/* The selected chart's melody, from its first note: what sounds at `now`. */
static uint32_t preview_t0;
static int32_t preview_from;

static void preview_start(uint32_t now)
{
    int32_t first;
    rewind_chart();
    preview_from = peek_start(&first) ? first : 0;
    preview_t0 = now;
}

static void preview_tick(uint32_t now)
{
    int32_t t = (int32_t)(now - preview_t0) + preview_from, next;
    if (t - preview_from > PREVIEW_MS || (!win_n && (loaded == chart.count || read_error))) {
        sound_set(0, 0);
        if ((int32_t)(now - preview_t0) > PREVIEW_MS + 800) preview_start(now);   /* a rest, then again */
        return;
    }
    while (win_n < WINDOW && peek_start(&next) && next <= t) load_note();
    while (win_n && (int32_t)(win[win_first].start + win[win_first].len) <= t) {
        win_first = ring(win_first + 1);
        win_n--;
    }
    for (unsigned i = 0; i < win_n; ++i) {
        const struct note *n = &win[ring(win_first + i)];
        if ((int32_t)n->start <= t) { sound_set(pitch_at(n, (int)(t - (int32_t)n->start)), 1); return; }
    }
    sound_set(0, 0);
}

/* The list until a chart is chosen (1, open in chart) or Esc (0). */
SCREEN static int choose(unsigned *selected_entry)
{
    unsigned sel = refresh(*selected_entry), top = 0;
    uint32_t repeat_at = 0, since = sys_uptime(), note_until = 0, typed_at = 0;
    int current = -1, mouse = 0, previewing = 0, searching = 0;
    char note[24];
    game_typing(1);
    game_pressed();
    game_mouse_dy();
    for (;;) {
        uint32_t now = sys_uptime();
        unsigned pressed = game_pressed(), held = game_held(), old = sel;
        char typed[8];
        int n = game_typed(typed, sizeof typed);
        for (int i = 0; i < n; ++i) {
            size_t q = strlen(query);
            if (typed[i] == '\t') {
                next_wave();
                nn_snprintf(note, sizeof note, "SOUND: %s", wave_names[wave]);
                note_until = now + 1200u;
                continue;
            }
            if (typed[i] == '\b') { if (q) query[q - 1] = 0; }
            else if (q < sizeof query - 1) { query[q] = (char)lower(typed[i]); query[q + 1] = 0; }
            searching = 1;
            typed_at = now;
        }
        if (pressed & GAME_QUIT) {
            if (!query[0]) break;
            query[0] = 0;                                  /* Esc clears the search first */
            searching = 1;
            typed_at = now - SEARCH_DELAY;
        }
        if (searching && (int32_t)(now - typed_at) >= (int32_t)SEARCH_DELAY) {
            sound_set(0, 0);
            close_chart();
            search();
            sel = refresh(shown_n ? shown[sel] : ~0u);
            searching = 0;
            old = ~0u;
        }
        if (volume_keys(pressed)) {
            nn_snprintf(note, sizeof note, "VOL %d", volume);
            note_until = now + 1000u;
        }
        if (speed_keys(pressed)) {
            nn_snprintf(note, sizeof note, "SPEED %d (%u%%)", speed, speed_percent[speed]);
            note_until = now + 1000u;
        }
        if (knob_keys(pressed)) {
            strcpy(note, knob_on ? "KNOB ON" : "KNOB OFF");
            note_until = now + 1000u;
        }
        if (pressed & (GAME_LEFT | GAME_RIGHT)) {
            sort_mode = (sort_mode + (pressed & GAME_RIGHT ? 1 : 3)) % 4;
            sel = refresh(shown_n ? shown[sel] : ~0u);
            old = ~0u;
        }
        /* Up/Down: one, then repeating while held; the mouse a row per 12 counts. */
        int step = (pressed | held) & GAME_UP ? -1 : (pressed | held) & GAME_DOWN ? 1 : 0;
        if (pressed & (GAME_UP | GAME_DOWN)) repeat_at = now + KEY_DELAY;
        else if (step && (int32_t)(now - repeat_at) >= 0) repeat_at = now + 70u;
        else step = 0;
        mouse += game_mouse_dy();
        while (mouse >= 12) { ++step; mouse -= 12; }
        while (mouse <= -12) { --step; mouse += 12; }
        if (pressed & GAME_PAGE) step += ROWS;
        if (shown_n && step && !searching) {
            int s = (int)sel + step;
            if (pressed & GAME_PAGE && s >= (int)shown_n) s = 0;          /* a page past the end: the top */
            sel = s < 0 ? 0 : s >= (int)shown_n ? shown_n - 1 : (unsigned)s;
        }
        if (!searching && (sel != old || (shown_n && (int)shown[sel] != current))) {
            sound_set(0, 0);
            close_chart();
            previewing = 0;
            current = shown_n ? shown[sel] : -1;
            since = now;
            if (current >= 0) open_chart(join(&list[current]), 1);
        }
        if (pressed & GAME_A && !searching && shown_n && chart.fd >= 0) {
            *selected_entry = shown[sel];
            game_typing(0);
            return 1;
        }
        if (chart.fd >= 0 && !previewing && !searching && (int32_t)(now - since) >= (int32_t)PREVIEW_DELAY) {
            preview_start(now);
            previewing = 1;
        }
        if (previewing) preview_tick(now);
        if (sel < top) top = sel;
        if (sel >= top + ROWS) top = sel - ROWS + 1;
        draw_list(sel, top, (int32_t)(note_until - now) > 0 ? note : 0, searching && query[0]);
        gray_show();
    }
    sound_set(0, 0);
    close_chart();
    game_typing(0);
    return 0;
}

/* --- the sources ------------------------------------------------------------ */

/* The menu's folders and songs, kept in /etc/slide: a path a line, added
 * and removed from the menu (the folder picker adds them). Without the file,
 * the board's own /home and the USB drive. */
#define CONF "/etc/slide"
#define SOURCES_MAX 16
static char conf[480];                /* the paths, each ended by '\n' */
static unsigned conf_len, source_sel;
static uint8_t kinds[SOURCES_MAX + 1];  /* 0 not there, NN_TYPE_FILE or NN_TYPE_DIR */
/* The menus' text, here and not on the 1 KiB stack: a note for the title
 * bar, and names cut to fit. */
static char note[24], cut[NN_NAME_MAX], cut2[24];
static uint32_t note_until;

static void say(const char *s, uint32_t ms)
{
    strcpy(note, s);
    note_until = sys_uptime() + ms;
}

static unsigned sources_n(void)
{
    unsigned n = 0;
    for (unsigned i = 0; i < conf_len; ++i) n += conf[i] == '\n';
    return n;
}

/* Source i: where it starts in conf; *len its length. */
static unsigned source_at(unsigned i, unsigned *len)
{
    unsigned at = 0;
    while (i--) at += (unsigned)(strchr(conf + at, '\n') - (conf + at)) + 1;
    *len = (unsigned)(strchr(conf + at, '\n') - (conf + at));
    return at;
}

/* Source i into out (NN_PATH_MAX). */
static char *source(unsigned i, char *out)
{
    unsigned len, at = source_at(i, &len);
    memcpy(out, conf + at, len);
    out[len] = 0;
    return out;
}

/* Read /etc/slide, keeping the lines that are paths (from /, not too long). */
SCREEN static void conf_load(void)
{
    int fd = sys_open(CONF, O_RDONLY), r = fd >= 0 ? sys_read(fd, conf, sizeof conf - 2) : -1;
    if (fd >= 0) sys_close(fd);
    if (r < 0) { strcpy(conf, "/home\n/usb\n"); conf_len = 11; return; }
    conf[r] = '\n';
    unsigned out = 0, n = 0;
    for (unsigned at = 0, len; at < (unsigned)r; at += len + 1) {
        len = (unsigned)(strchr(conf + at, '\n') - (conf + at));
        unsigned keep = len;
        while (keep > 1 && (conf[at + keep - 1] == '\r' || conf[at + keep - 1] == ' ' || conf[at + keep - 1] == '/')) --keep;
        if (conf[at] != '/' || keep >= NN_PATH_MAX || n == SOURCES_MAX) continue;
        memmove(conf + out, conf + at, keep);
        out += keep;
        conf[out++] = '\n';
        ++n;
    }
    conf_len = out;
    conf[out] = 0;
}

/* Write /etc/slide (making /etc): 0 or an error. */
static int conf_save(void)
{
    sys_mkdir("/etc");
    int fd = sys_open(CONF, O_WRONLY | O_CREAT | O_TRUNC);
    if (fd < 0) return fd;
    int r = conf_len ? sys_write(fd, conf, conf_len) : 0;
    sys_close(fd);
    return r < 0 ? r : r != (int)conf_len ? SYS_EIO : 0;
}

/* Add p (its row if it is there already): its row, or -1 when full. */
static int conf_add(const char *p)
{
    unsigned n = sources_n(), len = (unsigned)strlen(p);
    for (unsigned i = 0; i < n; ++i) if (!strcmp(source(i, path), p)) return (int)i;
    if (n == SOURCES_MAX || conf_len + len + 2 > sizeof conf) return -1;
    memcpy(conf + conf_len, p, len);
    conf_len += len;
    conf[conf_len++] = '\n';
    conf[conf_len] = 0;
    return (int)n;
}

static void conf_remove(unsigned i)
{
    unsigned len, at = source_at(i, &len);
    memmove(conf + at, conf + at + len + 1, conf_len - at - len);   /* the 0 after it too */
    conf_len -= len + 1;
}

/* What each source is now (a USB drive comes and goes). */
static void sources_stat(void)
{
    struct nn_stat st;
    for (unsigned i = 0, n = sources_n(); i < n; ++i)
        kinds[i] = (uint8_t)(sys_stat(source(i, path), &st) ? 0 : st.type);
}

/* A source's name on the menu: the board's two by what they are, others by
 * their last part (a song without .nns). */
static const char *source_name(char *p, unsigned kind)
{
    if (!strcmp(p, "/home")) return "Internal";
    if (!strcmp(p, "/usb")) return "USB drive";
    char *base = p;
    for (char *c = p; *c; ++c) if (*c == '/' && c[1]) base = c + 1;
    int upper;
    if (kind == NN_TYPE_FILE && chart_name(base, &upper)) base[strlen(base) - 4] = 0;
    return base;
}

/* --- the folder picker ------------------------------------------------------- */

/* The folders and .nns files in dir, folders first, each a type byte and its
 * name in one block from sys_alloc; pick_at holds where each starts. */
static char *picks;
static uint16_t *pick_at;
static unsigned picks_n;
static int picks_error;

static int wanted(const struct nn_dirent *d)
{
    int upper;
    if (d->name[0] == '.') return 0;
    if (d->type == NN_TYPE_DIR) return dir[1] || (strcmp(d->name, "dev") && strcmp(d->name, "proc"));
    return d->type == NN_TYPE_FILE && chart_name(d->name, &upper);
}

static int pick_less(unsigned a, unsigned b)
{
    const char *x = picks + pick_at[a], *y = picks + pick_at[b];
    if (*x != *y) return *x == NN_TYPE_DIR;
    for (++x, ++y; *x && lower(*x) == lower(*y); ++x, ++y) {}
    return lower(*x) < lower(*y);
}

static void picks_free(void)
{
    if (pick_at) sys_free(pick_at);
    pick_at = 0;
    picks = 0;
    picks_n = 0;
}

/* List dir; at the top, the USB drive even when littlefs does not show it. */
SCREEN static void picks_load(void)
{
    struct nn_dirent d;
    picks_free();
    picks_error = 0;
    int usb = !dir[1], fd = sys_open(dir, O_RDONLY | O_DIRECTORY);
    if (fd < 0) { picks_error = fd; return; }
    unsigned n = usb, bytes = usb ? 5 : 0;
    while (sys_readdir(fd, &d) == 1) {
        if (!wanted(&d)) continue;
        if (usb && !strcmp(d.name, "usb")) usb = 0, --n, bytes -= 5;
        if (n == 200) break;
        ++n;
        bytes += (unsigned)strlen(d.name) + 2;
    }
    sys_close(fd);
    void *block = n ? sys_alloc(n * 2u + bytes) : 0;
    if (n && !block) { picks_error = SYS_ENOMEM; return; }
    pick_at = block;
    picks = (char *)(pick_at + n);
    unsigned used = 0;
    if (usb) { memcpy(picks, "\x02usb", 5); pick_at[picks_n++] = 0; used = 5; }
    fd = sys_open(dir, O_RDONLY | O_DIRECTORY);
    while (fd >= 0 && picks_n < n && sys_readdir(fd, &d) == 1) {
        unsigned len = (unsigned)strlen(d.name) + 2;
        if (!wanted(&d) || used + len > bytes) continue;
        picks[used] = (char)d.type;
        strcpy(picks + used + 1, d.name);
        unsigned j = picks_n++;
        pick_at[j] = (uint16_t)used;
        used += len;
        while (j && pick_less(j, j - 1)) {                   /* insertion: a few hundred at most */
            uint16_t t = pick_at[j]; pick_at[j] = pick_at[j - 1]; pick_at[j - 1] = t;
            --j;
        }
    }
    if (fd >= 0) sys_close(fd);
}

/* dir one folder up. */
static void dir_up(void)
{
    char *slash = dir;
    for (char *c = dir; *c; ++c) if (*c == '/') slash = c;
    slash[slash == dir] = 0;
}

/* Choose a folder or song to add, from /. Its row in the menu, or -1. Rows:
 * "This folder", ".." below /, then the folders and songs. */
SCREEN static int picker(void)
{
    unsigned sel = 0, top = 0;
    int mouse = 0, result = -2;
    strcpy(dir, "/");
    note_until = sys_uptime();                              /* the path, not the menu's note */
    picks_load();
    game_pressed();
    game_mouse_dy();
    while (result == -2) {
        unsigned extra = dir[1] ? 2u : 1u, n = extra + picks_n;
        unsigned pressed = game_pressed(), go = 0;
        int step = pressed & GAME_UP ? -1 : pressed & GAME_DOWN ? 1 : 0;
        mouse += game_mouse_dy();
        while (mouse >= 12) { ++step; mouse -= 12; }
        while (mouse <= -12) { --step; mouse += 12; }
        if (pressed & GAME_PAGE) step += 4;
        int s = (int)sel + step;
        sel = s < 0 ? 0 : s >= (int)n ? n - 1 : (unsigned)s;
        if (pressed & GAME_QUIT) break;
        if (pressed & GAME_LEFT && dir[1]) go = 1;               /* up */
        if (pressed & GAME_A) {
            if (sel == 0) {                                     /* this folder */
                result = conf_add(dir);
                if (result < 0) { say("THE LIST IS FULL", 1500u); result = -2; }
            } else if (sel == 1 && extra == 2) go = 1;
            else {
                const char *e = picks + pick_at[sel - extra];
                if (strlen(dir) + strlen(e + 1) + 2 > NN_PATH_MAX) say("THE PATH IS TOO LONG", 1500u);
                else {
                    size_t l = strlen(dir);
                    if (dir[1]) dir[l++] = '/';
                    strcpy(dir + l, e + 1);
                    if (*e == NN_TYPE_DIR) go = 2;
                    else {
                        result = conf_add(dir);
                        dir_up();
                        if (result < 0) { say("THE LIST IS FULL", 1500u); result = -2; }
                    }
                }
            }
        }
        if (go) {
            const char *was = "";
            if (go == 1) {
                for (const char *c = dir; *c; ++c) if (*c == '/') was = c + 1;
                strcpy(cut, was);                                  /* the folder left: at most 31 */
                was = cut;
                dir_up();
            }
            picks_load();
            sel = top = 0;
            for (unsigned i = 0; i < picks_n && *was; ++i)       /* back on the folder left */
                if (!strcmp(picks + pick_at[i] + 1, was)) sel = (dir[1] ? 2 : 1) + i;
            continue;
        }
        if (sel < top) top = sel;
        if (sel >= top + 4) top = sel - 3;
        menu_clear();
        menu_bar("Add", (int32_t)(note_until - sys_uptime()) > 0 ? note : fit(cut, dir, 19, 1));
        for (unsigned r = 0; r < 4 && top + r < n; ++r) {
            unsigned i = top + r;
            if (i == 0) menu_row(0, sel == 0, ICON_HERE, "This folder", "Add");
            else if (i == 1 && extra == 2) menu_row((int)r, sel == 1, ICON_UP, "..", "Up");
            else {
                const char *e = picks + pick_at[i - extra];
                menu_row((int)r, sel == i, *e == NN_TYPE_DIR ? ICON_FOLDER : ICON_SONG, fit(cut2, e + 1, 14, 0),
                         *e == NN_TYPE_DIR ? ">" : "Add");
            }
        }
        if (picks_error) {
            error_note(cut2, picks_error);
            game_text(13, 12 + 11 * (int)(extra - top) + 3, cut2);
        } else if (!picks_n) game_text(13, 12 + 11 * (int)(extra - top) + 3, "NO FOLDERS OR .NNS");
        menu_scroll(top, n);
        menu_footer(sel < extra ? (sel ? "5 GO UP        1 CANCEL" : dir[1] ? "5 ADD THIS   4 UP   1 CANCEL" : "5 ADD THIS      1 CANCEL")
                    : picks[pick_at[sel - extra]] == NN_TYPE_DIR ? "5 OPEN   4 UP   1 CANCEL" : "5 ADD    4 UP   1 CANCEL");
        gray_show();
    }
    picks_free();
    return result < 0 ? -1 : result;
}

/* The menu of sources until one is chosen: 1 a folder (in dir), 2 a song
 * (opened), 0 Esc. Left (keypad 4) takes one off the menu, asking first. */
SCREEN static int sources(void)
{
    unsigned top = 0;
    int mouse = 0, confirm = 0;
    char *name = path;
    sources_stat();
    if (list_error) { error_note(note, list_error); note_until = sys_uptime() + 2000u; list_error = 0; }
    game_pressed();
    game_mouse_dy();
    for (;;) {
        unsigned n = sources_n(), sel = source_sel > n ? n : source_sel;
        unsigned pressed = game_pressed();
        uint32_t now = sys_uptime();
        if (volume_keys(pressed)) { nn_snprintf(note, sizeof note, "VOL %d", volume); note_until = now + 1000u; }
        if (speed_keys(pressed)) { nn_snprintf(note, sizeof note, "SPEED %d", speed); note_until = now + 1000u; }
        if (knob_keys(pressed)) say(knob_on ? "KNOB ON" : "KNOB OFF", 1000u);
        if (confirm) {
            if (pressed & GAME_A) {
                conf_remove(sel);
                int e = conf_save();
                say("REMOVED", 1500u);
                if (e) error_note(note, e);
                sources_stat();
                if (sel && sel >= sources_n()) --sel;
            }
            if (pressed) confirm = 0;
        } else {
            if (pressed & GAME_QUIT) return 0;
            int step = pressed & GAME_UP ? -1 : pressed & GAME_DOWN ? 1 : 0;
            mouse += game_mouse_dy();
            while (mouse >= 12) { ++step; mouse -= 12; }
            while (mouse <= -12) { --step; mouse += 12; }
            int s = (int)sel + step;
            sel = s < 0 ? 0 : s > (int)n ? n : (unsigned)s;
            if (pressed & GAME_LEFT && sel < n) confirm = 1;
            else if (pressed & GAME_A && sel == n) {
                int added = picker();
                if (added >= 0) {
                    sel = (unsigned)added;
                    int e = conf_save();
                    say("ADDED", 1500u);
                    if (e) error_note(note, e);
                }
                sources_stat();
                game_pressed();
            } else if (pressed & GAME_A) {
                struct nn_stat st;
                int e = sys_stat(source(sel, dir), &st);
                if (!e && st.type == NN_TYPE_DIR) { source_sel = sel; return 1; }
                if (!e && !open_chart(dir, 1)) { source_sel = sel; return 2; }
                say("NOT A CHART", 1500u);
                if (e) error_note(note, e);
            }
        }
        n = sources_n();                                    /* one may have come or gone */
        if (sel > n) sel = n;
        source_sel = sel;
        if (sel < top) top = sel;
        if (sel >= top + 4) top = sel - 3;
        if (top && top + 4 > n + 1) top = n + 1 - 4;          /* no gap at the end after a removal */
        menu_clear();
        const char *right = confirm ? "REMOVE? FILES STAY" : (int32_t)(note_until - now) > 0 ? note
                          : sel < n ? fit(cut, source(sel, name), 19, 1) : "ADD TO THE MENU";
        menu_bar("Slide", right);
        for (unsigned r = 0; r < 4 && top + r <= n; ++r) {
            unsigned i = top + r;
            if (i == n) { menu_row((int)r, sel == n, ICON_ADD, "Add folder/song", 0); continue; }
            unsigned k = kinds[i];
            const char *label = source_name(source(i, name), k);
            menu_row((int)r, sel == i, k == NN_TYPE_DIR ? ICON_FOLDER : k ? ICON_SONG : ICON_GONE, fit(cut, label, 14, 0),
                     confirm && sel == i ? "Remove?" : k == NN_TYPE_DIR ? "Folder" : k ? "Song" : "Not here");
        }
        menu_scroll(top, n + 1);
        menu_footer(confirm ? "5 REMOVE    ANY OTHER KEY KEEPS" : sel == n ? "2/8 MOVE    5 ADD    1 EXIT"
                    : "2/8 MOVE  5 OPEN  4 DEL  1 EXIT");
        gray_show();
    }
}

/* --- the command ---------------------------------------------------------- */

/* A whole decimal number lo-hi: 0, or 1. */
static int number(const char *s, int lo, int hi, int *out)
{
    int v = 0;
    if (!*s) return 1;
    for (; *s; ++s) {
        if (*s < '0' || *s > '9') return 1;
        v = v * 10 + (*s - '0');
        if (v > hi) return 1;
    }
    if (v < lo) return 1;
    *out = v;
    return 0;
}

SCREEN static void report(const struct result *r)
{
    printf("slide: %s: score %u, %s, %u of %u notes, best combo %u, volume %d, speed %d\n", chart.title, r->score,
           r->stopped ? "stopped" : grade(r), r->hits, chart.count, r->best_combo, volume, speed);
}

SCREEN static void play_chart(struct result *r, int from_list)
{
    gray_off();
    do {
        play(r);
        report(r);
        if (read_error) { printf("slide: the chart could not be read to its end\n"); break; }
    } while (results(r, from_list));
}

int cmd_slide(int argc, char **argv)
{
    const char *arg = 0;
    int bad = 0;
    for (int i = 1; i < argc && !bad; ++i) {
        const char *opt = argv[i];
        if (opt[0] != '-' && !arg) { arg = opt; continue; }
        if (opt[0] != '-' || !opt[1] || opt[2]) { bad = 1; break; }
        switch (opt[1]) {
        case 'q': sound = 0; continue;
        case 'k': knob_on = 1; continue;
        case 'r': knob_reverse = 1; continue;
        }
        if (++i == argc) { bad = 1; break; }
        switch (opt[1]) {
        case 's': bad = number(argv[i], 1, 64, &sens); break;
        case 'o': bad = number(argv[i], 0, 2, &octave); break;
        case 'v': bad = number(argv[i], 0, 10, &volume); break;
        case 'x': bad = number(argv[i], 1, 10, &speed); break;
        case 'w':
            bad = number(argv[i], 0, NN_WAVES - 1, &wave);
            for (int w = 0; w < NN_WAVES && bad; ++w) if (!strcmp(argv[i], wave_names[w])) { wave = w; bad = 0; }
            break;
        default: bad = 1; break;
        }
    }
    if (bad) {
        printf("usage: slide [-q] [-k] [-r] [-v VOLUME 0-10] [-x SPEED 1-10]\n"
               "             [-w direct|square|pulse|saw|triangle|sine|soft] [-s SENS 1-64] [-o OCTAVES 0-2]\n"
               "             [FILE.nns | DIR]\n");
        return 2;
    }
    /* No argument: the menu of folders and songs (/etc/slide). */
    struct nn_stat st;
    int menu = !arg, is_dir = !menu && sys_stat(arg, &st) == 0 && st.type == NN_TYPE_DIR;
    struct result r;
    if (is_dir) nn_snprintf(dir, sizeof dir, "%s", arg);
    else if (!menu && open_chart(arg, 0)) return 1;
    if (game_open("slide")) { close_chart(); return 1; }
    game_pad_map(6, GAME_KNOB);
    sound_start();
    if (menu) conf_load();
    from_menu = (uint8_t)menu;
    int status = 0;
    for (int kind = menu ? sources() : 2 - is_dir; kind; kind = menu ? sources() : 0) {
        if (kind == 2) {                                 /* a song */
            if (title_screen()) play_chart(&r, 2 * menu);
            close_chart();
            continue;
        }
        if (load_list()) {
            if (!menu) status = 1;
        } else {
            unsigned selected = ~0u;                     /* none yet: the top of the list */
            while (choose(&selected)) {
                play_chart(&r, 1);
                close_chart();
            }
            if (skipped) printf("slide: %u files in %s were not charts\n", skipped, dir);
            if (left_out) printf("slide: %u charts left out of the list for want of memory (try launch slide)\n", left_out);
        }
        if (list) sys_free(list);
        list = 0;
    }
    gray_off();
    sound_stop();
    game_close();
    close_chart();
    if (no_audio) printf("slide: no sound (/dev/tone could not be opened)\n");
    return status;
}
