/* SPDX-License-Identifier: GPL-3.0-or-later */
/* grayshow: four screens drawn in four shades with nngray4.h, the gray
 * method picked on the board with graysync (95 Hz scan, 10549 us phases,
 * SPI divider 1, 3-phase cycle, Bayer-offset phases).
 *
 *   1 SHADES  the four levels, a shaded ball, a 7-step ramp (in-between
 *             steps mix two levels in a checkerboard)
 *   2 BLOCKS  Minecraft-style blocks: top, left and right faces in three
 *             shades
 *   3 HILLS   a night scene scrolling in layers (redrawn every cycle)
 *   4 MENU    an inventory window with items and hearts
 *
 * Left/Right or Space, keyboard or keypad 1-4: screen. Enter/Esc: end.
 * -s N: start on screen N; -t SECS: end after SECS; -p US: phase period.
 * Uses 2048 bytes of heap for the two bitplanes.
 */
#include "nnnix.h"
#include "nngray4.h"

#define SCREENS 4u

static unsigned hash(unsigned x, unsigned y)
{
    unsigned h = x * 374761393u + y * 668265263u;
    h = (h ^ (h >> 13)) * 1274126177u;
    return h ^ (h >> 16);
}

/* Rows y0..y1-1 of column x at a level, a page byte at a time. */
static void vspan(uint8_t *planes, int x, int y0, int y1, unsigned level)
{
    if (x < 0 || x >= 128) return;
    if (y0 < 0) y0 = 0;
    if (y1 > 64) y1 = 64;
    while (y0 < y1) {
        unsigned page = (unsigned)y0 >> 3, top = (unsigned)y0 & 7u;
        unsigned end = (unsigned)y1 - page * 8u;
        if (end > 8) end = 8;
        uint8_t m = (uint8_t)(((1u << end) - 1u) & ~((1u << top) - 1u));
        uint8_t *lo = planes + page * 128u + (unsigned)x, *hi = lo + NNGRAY_FRAME;
        if (level & 1u) *lo |= m; else *lo &= (uint8_t)~m;
        if (level & 2u) *hi |= m; else *hi &= (uint8_t)~m;
        y0 = (int)(page * 8u + end);
    }
}

static void rect(uint8_t *planes, int x0, int y0, int x1, int y1, unsigned level)
{
    for (int x = x0; x < x1; ++x) vspan(planes, x, y0, y1, level);
}

static void frame(uint8_t *planes, int x0, int y0, int x1, int y1, unsigned level)
{
    rect(planes, x0, y0, x1, y0 + 1, level);
    rect(planes, x0, y1 - 1, x1, y1, level);
    rect(planes, x0, y0, x0 + 1, y1, level);
    rect(planes, x1 - 1, y0, x1, y1, level);
}

static void text(uint8_t *planes, int x, int y, const char *s, unsigned level)
{
    for (; *s; ++s, x += 4) {
        unsigned c = (unsigned char)*s;
        if (c < 32 || c > 127) c = '?';
        unsigned glyph = __nn_lib->font3x5[c - 32];
        for (int dx = 0; dx < 3; ++dx)
            for (int dy = 0; dy < 5; ++dy)
                if ((glyph >> (5 * dx + dy)) & 1u) nngray_put(planes, x + dx, y + dy, level);
    }
}

/* A sprite as rows of '0'-'3'; '.' leaves the pixel as it is. */
static void sprite(uint8_t *planes, int x, int y, const char *const *rows, unsigned n)
{
    for (unsigned r = 0; r < n; ++r)
        for (int c = 0; rows[r][c]; ++c)
            if (rows[r][c] != '.') nngray_put(planes, x + c, y + (int)r, (unsigned)(rows[r][c] - '0'));
}

/* ---- 1: SHADES ---- */
static void shades(uint8_t *p)
{
    rect(p, 0, 0, 128, 64, 0);
    text(p, 1, 1, "4 SHADES", 3);
    for (unsigned level = 0; level < 4; ++level) {
        int x = 2 + (int)(level & 1u) * 30, y = 9 + (int)(level >> 1) * 20;
        rect(p, x, y, x + 27, y + 17, level);
        frame(p, x, y, x + 27, y + 17, 3);
        char label[2] = {(char)('0' + level), 0};
        text(p, x + 12, y + 6, label, level >= 2 ? 0 : 3);
    }
    /* A ball lit from the upper left: the shade follows the distance from
     * the highlight, the edge stays darkest. */
    const int cx = 95, cy = 25, r = 19, hx = cx - 7, hy = cy - 7;
    for (int y = cy - r; y <= cy + r; ++y)
        for (int x = cx - r; x <= cx + r; ++x) {
            int dx = x - cx, dy = y - cy;
            if (dx * dx + dy * dy > r * r) continue;
            int ex = x - hx, ey = y - hy, d = ex * ex + ey * ey;
            unsigned level = d < 20 ? 0 : d < 180 ? 1 : d < 520 ? 2 : 3;
            nngray_put(p, x, y, level);
        }
    /* Seven steps: even steps are pure levels, odd ones a checkerboard of
     * the two around them. */
    for (int x = 0; x < 128; ++x) {
        unsigned step = (unsigned)x * 7u / 128u, a = step / 2u, b = a + (step & 1u);
        for (int y = 51; y < 64; ++y) nngray_put(p, x, y, ((x ^ y) & 1) ? b : a);
    }
}

/* ---- 2: BLOCKS ---- */
enum { GRASS, STONE, LOG, LEAVES };

/* The level of one face pixel; u, v: across and down the face from its top. */
static unsigned texel(unsigned kind, unsigned face, int u, int v, unsigned h)
{
    switch (kind) {
    case GRASS:
        if (face == 0) return h % 5u == 0 ? 2 : 1;
        if (v < 3 + (int)(h % 2u)) return face == 1 ? 1 : 2;           /* the grass edge */
        if (face == 1) return h % 4u == 0 ? 3 : 2;
        return h % 4u == 0 ? 2 : 3;
    case STONE:
        if (face == 0) return h % 3u == 0 ? 2 : 1;
        if (face == 1) return h % 3u == 0 ? 1 : 2;
        return h % 3u == 0 ? 2 : 3;
    case LOG:
        if (face == 0) return (u + v) % 5 == 0 ? 2 : 1;                 /* rings */
        return (u % 3 == 0) ? 3 : face == 1 ? 2 : 3;
    default:                                                            /* leaves */
        if (face == 0) return h % 3u == 0 ? 2 : h % 5u == 0 ? 3 : 1;
        return h % 3u == 0 ? 1 : face == 1 ? 2 : 3;
    }
}

/* An isometric cube: top face a diamond centred (cx, cy), sides w deep. */
static void cube(uint8_t *p, int cx, int cy, int w, unsigned kind)
{
    for (int x = cx - w; x < cx + w; ++x) {
        int dx = x < cx ? cx - 1 - x : x - cx;            /* 0 at the middle */
        int half = (w - dx) / 2;                          /* the diamond's half height here */
        int top = cy - half, edge = cy + half;            /* top face rows, then the side */
        /* The top face's rim one shade darker, and the sides' outer and
         * bottom edges black, so neighbouring blocks stay apart. */
        for (int y = top; y < edge; ++y) {
            unsigned level = texel(kind, 0, x - cx + w, y - top, hash((unsigned)x, (unsigned)y));
            if ((y == top || y == edge - 1) && level < 3) ++level;
            nngray_put(p, x, y, level);
        }
        unsigned face = x < cx ? 1 : 2;
        int rim = x == cx - w || x == cx + w - 1;
        for (int y = edge; y < edge + w; ++y)
            nngray_put(p, x, y, rim || y == edge + w - 1 ? 3 : texel(kind, face, x - cx + w, y - edge, hash((unsigned)x, (unsigned)y + 977u)));
    }
}

static void blocks(uint8_t *p)
{
    rect(p, 0, 0, 128, 64, 0);
    /* Clouds in the lightest gray. */
    for (int x = 4; x < 40; ++x) vspan(p, x, 5 + (x < 12 || x > 32), 9 - (x > 36), 1);
    for (int x = 84; x < 112; ++x) vspan(p, x, 12 + (x < 90 || x > 106), 15, 1);
    text(p, 1, 58, "BLOCKS", 2);
    const int w = 10;
    struct { int i, j, z; unsigned kind; } stack[] = {
        {0, 0, 0, GRASS}, {1, 0, 0, GRASS}, {0, 1, 0, GRASS}, {2, 0, 0, GRASS}, {1, 1, 0, STONE},
        {0, 2, 0, GRASS}, {2, 1, 0, GRASS}, {1, 2, 0, GRASS}, {2, 2, 0, GRASS},
        {0, 0, 1, STONE}, {2, 0, 1, LOG}, {2, 0, 2, LOG}, {2, 0, 3, LEAVES},
        {1, 0, 3, LEAVES}, {2, 1, 3, LEAVES},
    };
    /* Back to front, then bottom to top. */
    for (int order = 0; order <= 4; ++order)
        for (int z = 0; z <= 3; ++z)
            for (unsigned k = 0; k < sizeof stack / sizeof stack[0]; ++k)
                if (stack[k].i + stack[k].j == order && stack[k].z == z)
                    cube(p, 64 + (stack[k].i - stack[k].j) * w, 28 + (stack[k].i + stack[k].j) * w / 2 - stack[k].z * w,
                         w, stack[k].kind);
}

/* ---- 3: HILLS ---- */
/* Value noise: a height 0..amp at world position x, steps every scale. */
static int noise(unsigned x, unsigned scale, unsigned amp, unsigned seed, int smooth)
{
    unsigned i = x / scale, f = x % scale;
    int a = (int)(hash(i, seed) % (amp + 1u)), b = (int)(hash(i + 1u, seed) % (amp + 1u));
    int t = (int)(f * 256u / scale);
    if (smooth) t = t * t * (768 - 2 * t) / 65536;       /* 3t^2 - 2t^3 */
    return a + (b - a) * t / 256;
}

static void hills(uint8_t *p, unsigned t)
{
    for (int x = 0; x < 128; ++x) vspan(p, x, 0, 64, 3);
    for (unsigned k = 0; k < 24; ++k) {                   /* stars, fixed */
        unsigned h = hash(k, 5);
        nngray_put(p, (int)(h % 128u), (int)(h / 128u % 30u), (h >> 12) & 1u ? 1 : 0);
    }
    for (int y = -7; y <= 7; ++y)                         /* the moon */
        for (int x = -7; x <= 7; ++x)
            if (x * x + y * y <= 49) nngray_put(p, 100 + x, 10 + y, (x + 2) * (x + 2) + (y - 1) * (y - 1) < 6 ? 1 : 0);
    for (int x = 0; x < 128; ++x) {
        unsigned far = (unsigned)x + t / 4u, mid = (unsigned)x + t / 2u, near = (unsigned)x + t;
        vspan(p, x, 22 + noise(far, 11, 14, 1, 0), 64, 2);
        vspan(p, x, 36 + noise(mid, 23, 10, 2, 1), 64, 1);
        int ground = 50 + noise(near, 31, 8, 3, 1);
        vspan(p, x, ground, 64, 3);
        unsigned tree = near / 13u;                       /* a pine every so often */
        if (hash(tree, 9) % 3u == 0) {
            int d = (int)(near % 13u) - 6;
            if (d < 0) d = -d;
            if (d < 5) vspan(p, x, ground - 12 + 2 * d, ground, 3);
        }
    }
    text(p, 1, 1, "HILLS", 1);
}

/* ---- 4: MENU ---- */
static const char *const pick[] = {
    ".2222...", "2...2...", ".....3..", "......3.", ".....3.3", "....3...", "...3....", "..3.....",
};
static const char *const apple[] = {
    "....3...", "...3....", ".33233..", "3311333.", "3313333.", "3333333.", ".33333..", "..3.3...",
};
static const char *const block[] = {
    "11111111", "12111211", "22222222", "23232232", "22322322", "32232223", "22322232", "33333333",
};
static const char *const sword[] = {
    "......22", ".....212", "....212.", ".3.212..", "..323...", "..33....", ".3..3...", "3.......",
};
static const char *const heart[] = {".33.33.", "3113333", "3133333", ".33333.", "..333..", "...3..."};
static const char *const half[] = {".33.22.", "3113222", "3133222", ".33222.", "..322..", "...2..."};
static const char *const empty[] = {".11.11.", "1....1.", "1.....1", ".1...1.", "..1.1..", "...1..."};

static void menu(uint8_t *p)
{
    for (int x = 0; x < 128; ++x)                         /* a soft background texture */
        for (int y = 0; y < 64; ++y) nngray_put(p, x, y, hash((unsigned)x / 2u, (unsigned)y / 2u) % 5u == 0 ? 2 : 1);
    rect(p, 13, 6, 117, 57, 2);                           /* shadow */
    rect(p, 10, 3, 114, 54, 0);
    frame(p, 10, 3, 114, 54, 3);
    rect(p, 10, 3, 114, 11, 3);
    text(p, 13, 5, "INVENTORY", 0);
    const char *const *items[] = {pick, sword, apple, block, block, apple};
    for (int k = 0; k < 6; ++k) {
        int x = 14 + k * 16, y = 15;
        rect(p, x, y, x + 14, y + 14, k == 1 ? 1 : 0);    /* slot 2 is selected */
        frame(p, x, y, x + 14, y + 14, k == 1 ? 3 : 2);
        sprite(p, x + 3, y + 3, items[k], 8);
    }
    text(p, 14, 32, "IRON SWORD", 3);
    text(p, 14, 39, "DAMAGE 6", 2);
    for (int k = 0; k < 10; ++k) {
        const char *const *h = k < 6 ? heart : k == 6 ? half : empty;
        sprite(p, 14 + k * 8, 46, h, 6);
    }
}

static void draw(uint8_t *planes, unsigned screen, unsigned t)
{
    switch (screen) {
    case 0: shades(planes); break;
    case 1: blocks(planes); break;
    case 2: hills(planes, t); break;
    default: menu(planes); break;
    }
}

static int number(const char *s, unsigned max, unsigned *value)
{
    unsigned n = 0;
    if (!*s) return 0;
    for (; *s; ++s) {
        if (*s < '0' || *s > '9') return 0;
        n = n * 10u + (unsigned)(*s - '0');
        if (n > max) return 0;
    }
    *value = n;
    return 1;
}

int main(int argc, char **argv)
{
    unsigned screen = 1, seconds = 0, period = NNGRAY4_US;
    for (int i = 1; i < argc; ++i) {
        unsigned *v, min = 0, max;
        if (!strcmp(argv[i], "-s")) { v = &screen; min = 1; max = SCREENS; }
        else if (!strcmp(argv[i], "-t")) { v = &seconds; max = 3600; }
        else if (!strcmp(argv[i], "-p")) { v = &period; min = 8000; max = 40000; }
        else goto usage;
        if (++i == argc || !number(argv[i], max, v) || *v < min) goto usage;
    }
    --screen;

    uint8_t *planes = malloc(NNGRAY_BYTES);
    int lcd = -1, input = -1, e = SYS_ENOMEM;
    struct nngray4 g = {.lcd = -1};
    if (!planes) goto done;
    input = sys_open("/dev/input", O_RDONLY | O_NONBLOCK);
    if (input < 0) { e = input; goto done; }
    lcd = sys_open("/dev/lcd", O_WRONLY);
    if (lcd < 0) { e = lcd; goto done; }
    draw(planes, screen, 0);
    e = nngray4_start(&g, lcd);
    if (e < 0) goto done;
    g.period = period;

    uint32_t start = sys_uptime();
    unsigned t = 0;
    for (;;) {
        int shown = nngray4_show(&g, planes);
        if (shown < 0) { e = shown; break; }
        if (shown != (int)NNGRAY4_PHASES - 1) continue;  /* change pictures between cycles */
        unsigned want = screen;
        struct nn_input_event events[4] = {0};
        int n = sys_read(input, events, sizeof events);
        if (n < 0 && n != SYS_EAGAIN) { e = n; break; }
        for (int i = 0; i < n / (int)sizeof events[0]; ++i) {
            struct nn_input_event *ev = &events[i];
            if (!ev->value) continue;
            unsigned key = ev->code;
            if (ev->type == NN_INPUT_PAD && key >= 1 && key <= SCREENS) want = key - 1;
            if (ev->type != NN_INPUT_KEY) continue;
            if (key == NN_KEY_ENTER || key == NN_KEY_ESC) goto finished;
            if (key >= NN_KEY_1 && key < NN_KEY_1 + SCREENS) want = key - NN_KEY_1;
            if (key == NN_KEY_RIGHT || key == NN_KEY_SPACE) want = (want + 1) % SCREENS;
            if (key == NN_KEY_LEFT) want = (want + SCREENS - 1) % SCREENS;
        }
        if (nn_interrupted()) { e = SYS_EINTR; break; }
        if (seconds && sys_uptime() - start >= seconds * 1000u) break;
        ++t;
        if (want != screen) { screen = want; draw(planes, screen, t); }
        else if (screen == 2) draw(planes, screen, t);
    }
finished:
    printf("grayshow: %u phases, %u restarts\n", (unsigned)g.phases, (unsigned)g.restarts);
done:
    if (g.lcd >= 0) { int r = nngray4_stop(&g); if (e >= 0 && r < 0) e = r; }
    if (lcd >= 0) sys_close(lcd);
    if (input >= 0) sys_close(input);
    free(planes);
    if (e < 0) { printf("grayshow: %s\n", errstr(e)); return e == SYS_EINTR ? 130 : 1; }
    return 0;
usage:
    puts("usage: grayshow [-s 1-4] [-t SECS] [-p US]");
    return 2;
}
