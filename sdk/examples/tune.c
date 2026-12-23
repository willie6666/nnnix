/* SPDX-License-Identifier: GPL-3.0-or-later */
/* tune [-v VOLUME] [-n]: a fixed set of tones to record and measure with
 * tools/tunecheck.py, about 30 seconds. The notes come from
 * the table slide uses, with its default wave (direct).
 *   -v  0-100 (64: slide's volume 7)
 *   -n  start at once, without the 3 seconds to start the recording
 * The sequence, which tools/tunecheck.py knows too:
 *   3 short beeps at 2000 Hz       where the rest is counted from
 *   A4 A5 A6, 2 s each             the clock, and whether a pitch holds
 *   C4 to C6 by semitones          25 notes of 400 ms
 *   A5 at slide's volumes 3 5 7 10 700 ms each
 *   C5 up to C6 and back           3 s each way, in slide's 1/16 semitones */
#include "nnnix.h"

/* C4 ... C5 in 1/100 Hz, and between them, as in bin/slide.c. */
static const uint32_t c4_octave[13] = { 26163, 27718, 29366, 31113, 32963, 34923, 36999,
                                        39200, 41530, 44000, 46616, 49388, 52325 };

/* P16: 1/16 semitones above C4, 0-384. */
static uint32_t centihertz(unsigned p16)
{
    unsigned n = (p16 >> 4) % 12u, oct = p16 / 192u;
    return (c4_octave[n] + ((c4_octave[n + 1] - c4_octave[n]) * (p16 & 15u) >> 4)) << oct;
}

static int fd;
static uint32_t at;                   /* when the next step is due: no drift between them */

static int put(uint32_t w)
{
    uint8_t b[4] = { (uint8_t)w, (uint8_t)(w >> 8), (uint8_t)(w >> 16), (uint8_t)(w >> 24) };
    return sys_write(fd, b, 4) == 4 ? 0 : 1;
}

static int step(uint32_t f, uint32_t ms)
{
    int e = put(f);
    at += ms;
    int32_t left = (int32_t)(at - sys_uptime());
    if (left > 0) sys_sleep((uint32_t)left);
    return e;
}

static int note(uint32_t f, uint32_t ms, uint32_t rest) { return step(f, ms) | step(0, rest); }

int main(int argc, char **argv)
{
    static const uint8_t levels[4] = { 28, 45, 64, 100 };
    uint32_t volume = 64;
    int wait = 1, bad = 0;
    for (int i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "-n")) wait = 0;
        else if (!strcmp(argv[i], "-v") && i + 1 < argc) {
            volume = 0;
            for (const char *p = argv[++i]; *p; ++p) {
                if (*p < '0' || *p > '9' || volume > 100u) { volume = 101; break; }
                volume = volume * 10u + (uint32_t)(*p - '0');
            }
            if (volume > 100u) bad = 1;
        } else bad = 1;
    }
    if (bad) { printf("usage: tune [-v 0-100] [-n]\n"); return 2; }
    fd = sys_open("/dev/tone", O_WRONLY);
    if (fd < 0) { printf("tune: /dev/tone: %s\n", errstr(fd)); return 1; }
    int e = put(NN_TONE_WAVE(NN_WAVE_DIRECT)) | put(NN_TONE_VOLUME(volume));
    if (wait) {
        printf("Start recording now, close to the buzzer.\n");
        for (int s = 3; s; --s) { printf("%d\n", s); sys_sleep(1000); }
    }
    at = sys_uptime();
    printf("beeps\n");
    for (int i = 0; i < 3; ++i) e |= note(200000, 100, 100);
    e |= step(0, 600);
    printf("A4 A5 A6\n");
    for (unsigned o = 0; o < 3; ++o) e |= note(centihertz(144 + 192 * o), 2000, 200);
    printf("C4 to C6\n");
    for (unsigned n = 0; n <= 24; ++n) e |= note(centihertz(16 * n), 400, 100);
    printf("volumes 3 5 7 10\n");
    for (unsigned i = 0; i < 4; ++i) {
        e |= put(NN_TONE_VOLUME(levels[i]));
        e |= note(centihertz(144 + 192), 700, 200);
    }
    e |= put(NN_TONE_VOLUME(volume));
    printf("slide up and down\n");
    for (unsigned i = 0; i <= 192; ++i) e |= step(centihertz(192 + i), 15);
    for (unsigned i = 192; i--;) e |= step(centihertz(192 + i), 15);
    put(0);
    sys_close(fd);
    if (e) { printf("tune: could not play every tone\n"); return 1; }
    printf("Done: stop the recording.\n");
    return 0;
}
