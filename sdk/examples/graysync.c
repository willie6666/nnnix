/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Scan-synchronised four-shade experiment.
 *
 * The earlier gray tests (graydemo, graycal, grayfreq, lcdphase) wrote frames
 * on a free-running timer; the controller's own scan was never locked to
 * them, so the boundary between two pictures drifts across the panel. On the
 * Arduboy, ArduboyG gets flicker-free gray from an SSD1306 (also no VSYNC pin)
 * by forcing the controller's row counter to a known place with a command
 * and writing each picture just ahead of the scan. This program asks whether
 * one of the commands of the UC1601-like controller restarts its scan the
 * same way:
 *
 *   OFF  no command (control: the same schedule, free running)
 *   DEN  AE AF  display off and straight on again (sleep and wake)
 *   MUX  22 23  multiplex rate 49 and back to 65
 *   FRM  A1 A0  frame rate 95 Hz and back to 76 Hz (A0 A1 with -f)
 *
 * Each phase is one picture held for one scan (-p microseconds). A gray
 * cycle is 3 (or 5) phases; level 0..3 is dark in 0/1/2/3 (0/2/3/5) of them.
 * The top three pages switch every pixel of a level together (SAME: shows
 * tearing most clearly), the bottom three spread the phases with an 8x8
 * Bayer offset (MIX). Page 0 of the next picture is written 600 us before
 * the phase starts, when the scan should be past it; then the command; then
 * pages 1-7, which outrun a top-down scan (0.6 ms a page against ~1.6 ms).
 *
 * M only picks the method; S (or keypad 5) sends its commands once, at the
 * next phase start. With -n N (or the N key) they also go out every N gray
 * cycles; N=0, the default, never repeats them, because on the board DEN
 * repeated every 6 scans blanked the panel. With a 3-phase cycle use an even
 * N, so a polarity counter reset by the command still alternates. It is sent
 * directly on SPI3 with interrupts off for a few microseconds, while this
 * program holds /dev/lcd; every sequence ends in the state it started from.
 * Whether any of them really restarts the scan is what is being tested.
 *
 * -m off|den|mux|frm  -p US|-r HZ (phase)  -c 3|5  -n 0..8 CYCLES  -t SECS
 * Defaults: FRM, 95 Hz, 10549 us, -v 1, the best on the user's board.
 * -f: controller at 95 Hz, phase 10549 us; -l: 76 Hz, 13158 us; -b: level 1 at 1/2
 * -v 7|3|1: SPI clock divider, 3.1, 6.3 or 12.5 MHz; a faster write makes
 * the band where the scan meets the write thinner and quicker to pass
 */
#include "nnnix.h"
#include "../../arch/nuc140/regs.h"

#ifdef NNNIX_HOST
volatile uint32_t *host_reg(uint32_t addr);
#undef REG
#define REG(a) (*host_reg(a))
static uint32_t irq_off(void) { return 0; }
static void irq_restore(uint32_t m) { (void)m; }
#else
static uint32_t irq_off(void)
{
    uint32_t m;
    __asm volatile("mrs %0, primask\n\tcpsid i" : "=r"(m) : : "memory");
    return m;
}
static void irq_restore(uint32_t m) { __asm volatile("msr primask, %0" : : "r"(m) : "memory"); }
#endif

#define SPI3_BASE 0x40134000u
#define KERNEL_DIV 7u       /* drivers/lcd.c: 50.19 MHz / 16 = 3.1 MHz */
#define FAST_US 10549u      /* 94.80 Hz: the user's panel at A1, 2026-12-14 */
#define LEAD_US   600u                  /* page 0 goes out this long before a phase */
#define MIN_US    8000u                 /* 4.6 ms of writes, the lead and the input */
#define MAX_US    40000u

struct method { const char *name; uint8_t count, cmd[2]; };
static const struct method methods[] = {
    {"OFF", 0, {0, 0}}, {"DEN", 2, {0xae, 0xaf}}, {"MUX", 2, {0x22, 0x23}}, {"FRM", 2, {0xa1, 0xa0}},
};
#define METHODS (sizeof methods / sizeof methods[0])

/* fast: controller at 95 Hz (A1) instead of 76; boost: level 1 at 1/2. */
/* div: SPI3 clock divider, PCLK / (2 * (div + 1)); the kernel uses 7 (3.1 MHz). */
struct config { unsigned period, method, cycle, every, fast, boost, div; };
struct stats { uint32_t start, phases, late, worst, restarts, syncs, errors, txmax; };

/* 8x8 Bayer matrix, 0..63: neighbouring pixels get well separated phases. */
static const uint8_t bayer[8][8] = {
    { 0, 32,  8, 40,  2, 34, 10, 42}, {48, 16, 56, 24, 50, 18, 58, 26},
    {12, 44,  4, 36, 14, 46,  6, 38}, {60, 28, 52, 20, 62, 30, 54, 22},
    { 3, 35, 11, 43,  1, 33,  9, 41}, {51, 19, 59, 27, 49, 17, 57, 25},
    {15, 47,  7, 39, 13, 45,  5, 37}, {63, 31, 55, 23, 61, 29, 53, 21},
};

/* Dark phases per level for a 3- or 5-phase cycle: 0, 1/3, 2/3, 1 and
 * 0, 40%, 60%, 1 (close to graycal's 44%/56%). */
static unsigned dark_phases(unsigned cycle, unsigned level)
{
    static const uint8_t three[4] = {0, 1, 2, 3}, five[4] = {0, 2, 3, 5};
    return cycle == 5 ? five[level & 3] : three[level & 3];
}

/* Dark phases of one pixel. On the board level 1 (1/3) looked almost as
 * light as 0; boost makes every other pixel (a checkerboard) of level 1
 * one phase darker, 1/2 on average. */
static unsigned pixel_phases(unsigned cycle, unsigned level, int boost, unsigned x, unsigned y)
{
    unsigned n = dark_phases(cycle, level);
    return n + (boost && (level & 3) == 1 && ((x ^ y) & 1u));
}

/* Is a pixel of this level dark in this phase? mix=0: every pixel of the
 * level together; mix=1: phase offset by the Bayer cell. */
static int dark(unsigned cycle, unsigned level, unsigned phase, int mix, int boost, unsigned x, unsigned y)
{
    /* The checkerboard classes are Bayer values 0-31 and 32-63; a boosted
     * level 1 spreads each class over the phases on its own, so every phase
     * still carries about half the area dark (one Bayer spread: 33/21/42). */
    unsigned v = bayer[y & 7][x & 7];
    unsigned offset = !mix ? 0 : boost && (level & 3) == 1 ? (v & 31u) * cycle / 32u : v * cycle / 64u;
    unsigned slot = phase + offset;
    if (slot >= cycle) slot -= cycle;   /* phase and offset are both < cycle */
    return slot < pixel_phases(cycle, level, boost, x, y);
}

/* One picture: pages 0-1 text (dark in every phase), 2-4 SAME, 5-7 MIX;
 * level = x / 32 in both. The pattern repeats every 8 columns, so a table of
 * 8 bytes a level does a page. */
static void build(uint8_t *out, const uint8_t *ink, unsigned cycle, unsigned phase, int boost)
{
    uint8_t pattern[2][4][8];
    for (unsigned mix = 0; mix < 2; ++mix)
        for (unsigned level = 0; level < 4; ++level)
            for (unsigned x = 0; x < 8; ++x) {
                uint8_t b = 0;
                for (unsigned y = 0; y < 8; ++y)
                    if (dark(cycle, level, phase, (int)mix, boost, x, y)) b |= (uint8_t)(1u << y);
                pattern[mix][level][x] = b;
            }
    memcpy(out, ink, 256);
    for (unsigned page = 2; page < 8; ++page)
        for (unsigned x = 0; x < 128; ++x)
            out[page * 128 + x] = pattern[page >= 5][x / 32][x & 7];
}

static void text(uint8_t *ink, int x, int y, const char *s)
{
    for (; *s; ++s, x += 4) {
        unsigned c = (unsigned char)*s;
        if (c < 32 || c > 127) c = '?';
        unsigned glyph = __nn_lib->font3x5[c - 32];
        for (unsigned dx = 0; dx < 3; ++dx)
            for (unsigned dy = 0; dy < 5; ++dy)
                if ((glyph >> (5 * dx + dy)) & 1u) {
                    unsigned px = (unsigned)x + dx, py = (unsigned)y + dy;
                    if (px < 128 && py < 16) ink[px + (py / 8) * 128] |= (uint8_t)(1u << (py % 8));
                }
    }
}

static void caption(uint8_t *ink, const struct config *c)
{
    char line[33];
    unsigned mhz = 1000000000u / c->period;
    memset(ink, 0, 256);
    snprintf(line, sizeof line, "%s %uUS %u.%02uHZ C%uN%u%s%s V%u", methods[c->method].name, c->period,
             mhz / 1000, mhz % 1000 / 10, c->cycle, c->every, c->fast ? "F" : "", c->boost ? "B" : "", c->div);
    text(ink, 0, 0, line);
    text(ink, 0, 6, "M:PICK S:SEND N:AUTO C:3/5");
    text(ink, 0, 11, "F:95HZ B:LV1 V:SPI Q/E A/D <>");
}

static int valid(const struct config *c)
{
    return c->period >= MIN_US && c->period <= MAX_US && c->method < METHODS &&
           (c->cycle == 3 || c->cycle == 5) && c->every <= 8 && c->fast <= 1 && c->boost <= 1 &&
           (c->div == 7 || c->div == 3 || c->div == 1);
}

/* The method's commands, chip select held, interrupts off so nothing can
 * stop the program between "off" and "on". 0, or SYS_EIO if SPI hung (the
 * chip select is released either way). */
static int send_commands(const struct method *m)
{
    int e = 0;
    if (!m->count) return 0;
    uint32_t saved = irq_off();
    GPIO_DOUT(PORTD) &= ~BIT(8);
    for (unsigned i = 0; i < m->count && !e; ++i) {
        SPI_TX0(SPI3_BASE) = m->cmd[i];
        SPI_CNTRL(SPI3_BASE) = BIT(2) | (9u << 3) | 1u;
        unsigned n = 0;
        while (SPI_CNTRL(SPI3_BASE) & 1u)
            if (++n == 10000u) { e = SYS_EIO; break; }
    }
    GPIO_DOUT(PORTD) |= BIT(8);
    irq_restore(saved);
    return e;
}

/* Change the SPI3 clock between transfers (this program holds /dev/lcd, so
 * the kernel is not mid-transfer); the kernel's own speed goes back at exit. */
static void set_divider(unsigned div)
{
    unsigned n = 0;
    while ((SPI_CNTRL(SPI3_BASE) & 1u) && ++n < 10000u) {}
    SPI_DIVIDER(SPI3_BASE) = div;
}

static int write_run(int lcd, const uint8_t *frame, unsigned offset, unsigned length)
{
    int e = sys_lseek(lcd, (int32_t)offset, SEEK_SET);
    if (e < 0) return e;
    int n = sys_write(lcd, frame + offset, length);
    return n == (int)length ? 0 : n < 0 ? n : SYS_EIO;
}

/* FRM switches to the other frame rate and back to the one in use. */
static const struct method *method_for(const struct config *c)
{
    static const struct method frm_fast = {"FRM", 2, {0xa0, 0xa1}};
    return c->method == 3 && c->fast ? &frm_fast : &methods[c->method];
}

/* Does this phase carry the command? The first phase of every n-th gray
 * cycle, or the next phase after S; never with OFF. */
static int sync_due(const struct config *c, uint32_t phases, int once)
{
    if (!c->method) return 0;
    return once || (c->every && phases % (c->cycle * c->every) == 0);
}

static uint32_t micros(void)
{
    uint32_t a, b, ticks;
    do { a = sys_uptime(); ticks = SYST_CVR; b = sys_uptime(); } while (a != b);
    uint32_t period = SYST_RVR + 1;
    return a * 1000u + (period - 1u - ticks) * 1000u / period;
}

static uint32_t until(uint32_t deadline)
{
    for (;;) {
        uint32_t now = micros();
        int32_t left = (int32_t)(deadline - now);
        if (left <= 0) return now;
        if (left > 1500) sys_sleep((unsigned)(left - 500) / 1000u);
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

static int method_index(const char *s)
{
    static const char *names[] = {"off", "den", "mux", "frm"};
    for (unsigned i = 0; i < METHODS; ++i)
        if (!strcmp(s, names[i])) return (int)i;
    return -1;
}

static void report(const struct stats *s)
{
    uint32_t ms = sys_uptime() - s->start, span = ms, count = s->phases;
    while (count > UINT32_MAX / 100000u) { count >>= 1; span >>= 1; }
    unsigned centi = span ? count * 100000u / span : 0;
    printf("graysync: %u phases/%u ms %u.%02u Hz, syncs %u errors %u, late>100us %u max %u us, restart %u, txmax %u us\n",
           s->phases, ms, centi / 100, centi % 100, s->syncs, s->errors, s->late, s->worst, s->restarts, s->txmax);
}

int main(int argc, char **argv)
{
    /* The user's pick on the board, 2026-12-14: V1 (12.5 MHz) with FRM, at
     * 95 Hz and 10549 us. FRM only sends anything on S or with -n. */
    struct config c = {FAST_US, 3, 3, 0, 1, 0, 1};
    unsigned seconds = 0;
    int period_given = 0;
    for (int i = 1; i < argc; ++i) {
        unsigned *v, max, rate = 0;
        if (!strcmp(argv[i], "-m") && i + 1 < argc) {
            int m = method_index(argv[++i]);
            if (m < 0) goto usage;
            c.method = (unsigned)m;
            continue;
        }
        if (!strcmp(argv[i], "-f")) { c.fast = 1; if (!period_given) c.period = FAST_US; continue; }
        if (!strcmp(argv[i], "-l")) { c.fast = 0; if (!period_given) c.period = 13158; continue; }
        if (!strcmp(argv[i], "-b")) { c.boost = 1; continue; }
        if (!strcmp(argv[i], "-p")) { v = &c.period; max = MAX_US; period_given = 1; }
        else if (!strcmp(argv[i], "-r")) { v = &rate; max = 125; }
        else if (!strcmp(argv[i], "-c")) { v = &c.cycle; max = 5; }
        else if (!strcmp(argv[i], "-n")) { v = &c.every; max = 8; }
        else if (!strcmp(argv[i], "-t")) { v = &seconds; max = 3600; }
        else if (!strcmp(argv[i], "-v")) { v = &c.div; max = 7; }
        else goto usage;
        if (++i == argc || !number(argv[i], max, v)) goto usage;
        if (v == &rate) { if (rate < 25) goto usage; c.period = 1000000u / rate; period_given = 1; }
    }
    if (!valid(&c)) goto usage;

    uint8_t *ink = malloc(256 + 1024), *out = ink + 256;
    int lcd = -1, input = -1, e = SYS_ENOMEM;
    if (!ink) goto done;
    input = sys_open("/dev/input", O_RDONLY | O_NONBLOCK);
    if (input < 0) { e = input; goto done; }
    lcd = sys_open("/dev/lcd", O_WRONLY);
    if (lcd < 0) { e = lcd; goto done; }

    struct stats s = {0};
    uint32_t start = sys_uptime(), next = 0;
    unsigned phase = 0;
    int changed = 1, once = 0;
    for (;;) {
        struct config proposal = c;
        struct nn_input_event events[4] = {0};
        int n = sys_read(input, events, sizeof events);
        if (n < 0 && n != SYS_EAGAIN) { e = n; break; }
        for (int i = 0; i < n / (int)sizeof events[0]; ++i) {
            struct nn_input_event *ev = &events[i];
            if (!ev->value) continue;
            unsigned key = ev->code;
            if (ev->type == NN_INPUT_PAD && key >= 1 && key <= METHODS) proposal.method = key - 1;
            if (ev->type == NN_INPUT_PAD && key == 5) once = 1;
            if (ev->type != NN_INPUT_KEY) continue;
            if (key == NN_KEY_ENTER || key == NN_KEY_ESC) goto finished;
            if (key == NN_KEY_A + 12) proposal.method = (proposal.method + 1) % METHODS;   /* M */
            if (key >= NN_KEY_1 && key < NN_KEY_1 + METHODS) proposal.method = key - NN_KEY_1;
            if (key == NN_KEY_A + 2) proposal.cycle = proposal.cycle == 3 ? 5 : 3;          /* C */
            if (key == NN_KEY_A + 13)                                                        /* N */
                proposal.every = proposal.every >= 8 ? 0 : proposal.every >= 4 ? 8 : proposal.every >= 2 ? 4 : proposal.every + 1;
            if (key == NN_KEY_A + 18) once = 1;                                              /* S */
            if (key == NN_KEY_A + 5) {                                                       /* F */
                proposal.fast ^= 1;
                proposal.period = proposal.fast ? FAST_US : 13158;   /* one picture per scan */
            }
            if (key == NN_KEY_A + 1) proposal.boost ^= 1;                                    /* B */
            if (key == NN_KEY_A + 21) proposal.div = proposal.div == 7 ? 3 : proposal.div == 3 ? 1 : 7; /* V */
            if (key == NN_KEY_LEFT) proposal.period += 200;
            if (key == NN_KEY_RIGHT) proposal.period -= 200;
            if (key == NN_KEY_A) proposal.period += 50;
            if (key == NN_KEY_A + 3) proposal.period -= 50;                                  /* D */
            if (key == NN_KEY_A + 16) ++proposal.period;                                     /* Q */
            if (key == NN_KEY_A + 4) --proposal.period;                                      /* E */
        }
        if (memcmp(&proposal, &c, sizeof c)) {
            if (valid(&proposal)) { c = proposal; changed = 1; }
            else printf("graysync: rejected; phase must be %u-%u us\n", MIN_US, MAX_US);
        }
        if (nn_interrupted()) { e = SYS_EINTR; break; }
        if (seconds && sys_uptime() - start >= seconds * 1000u) break;
        if (changed) {
            if (s.phases) report(&s);
            set_divider(c.div);
            e = sys_lcdmode(c.fast ? NN_LCD_FAST : NN_LCD_NORMAL);
            if (e < 0) break;
            caption(ink, &c);
            unsigned mhz = 1000000000u / c.period;
            printf("graysync: %s, repeat every %u cycles (0: only on S), phase %u us (%u.%03u Hz), %u-phase cycle, %s Hz scan, level 1 %s, SPI divider %u\n",
                   methods[c.method].name, c.every, c.period, mhz / 1000, mhz % 1000, c.cycle,
                   c.fast ? "95" : "76", c.boost ? "1/2" : "1/3", c.div);
            memset(&s, 0, sizeof s);
            s.start = sys_uptime();
            phase = 0;
            changed = 0;
            next = micros() + 2 * c.period;
        }
        build(out, ink, c.cycle, phase, (int)c.boost);
        until(next - LEAD_US);
        e = write_run(lcd, out, 0, 128);          /* page 0: the scan is past it */
        if (e < 0) break;
        uint32_t at = until(next);
        int32_t late = (int32_t)(at - next);
        if (late > 100) ++s.late;
        if (late > 0 && (uint32_t)late > s.worst) s.worst = (uint32_t)late;
        if (late > 500) { next = at; ++s.restarts; }
        if (sync_due(&c, s.phases, once)) {
            if (send_commands(method_for(&c)) < 0) ++s.errors;
            else ++s.syncs;
        }
        if (once) printf("graysync: %s sent once\n", c.method ? methods[c.method].name : "OFF: nothing");
        once = 0;
        e = write_run(lcd, out, 128, 896);       /* pages 1-7, ahead of the scan */
        if (e < 0) break;
        unsigned tx = micros() - at;
        if (tx > s.txmax) s.txmax = tx;
        next += c.period;
        ++s.phases;
        phase = (phase + 1) % c.cycle;
    }
finished:
    report(&s);
done:
    set_divider(KERNEL_DIV);
    if (lcd >= 0) { int r = sys_lcdmode(NN_LCD_NORMAL); if (e >= 0 && r < 0) e = r; sys_close(lcd); }
    if (input >= 0) sys_close(input);
    free(ink);
    if (e < 0) { printf("graysync: %s\n", errstr(e)); return e == SYS_EINTR ? 130 : 1; }
    return 0;
usage:
    puts("usage: graysync [-m off|den|mux|frm] [-f|-l] [-b] [-p US|-r HZ] [-c 3|5] [-n 0..8] [-v 7|3|1] [-t SECS]");
    return 2;
}
