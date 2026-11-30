/* SPDX-License-Identifier: GPL-3.0-or-later */
/* tone [-w WAVE] [-v VOLUME] HZ MS [HZ MS ...]: plays each frequency (96-20000
 * Hz, 0 a rest) for MS milliseconds through /dev/tone. The numbers may also
 * come in one quoted argument, separated by spaces or commas (the shell takes
 * 11 arguments).
 *   WAVE: direct (the buzzer switched at the note itself, loudest), square,
 *         pulse, saw, triangle, sine, soft (0-6); VOLUME 0-100 (100)
 *   tone 523 300 659 300 784 300 1047 600      C5 E5 G5 C6
 *   tone -w soft -v 40 523 300 659 300 */
#include "nnnix.h"

static const char *const wave_names[NN_WAVES] = { "direct", "square", "pulse", "saw", "triangle", "sine", "soft" };

static int number(const char *s, uint32_t *out)
{
    uint32_t v = 0;
    if (!s || !*s) return 1;
    for (; *s; ++s) {
        if (*s < '0' || *s > '9' || v > 100000u) return 1;
        v = v * 10u + (uint32_t)(*s - '0');
    }
    *out = v;
    return 0;
}

static int put(int fd, uint32_t w)
{
    uint8_t b[4] = { (uint8_t)w, (uint8_t)(w >> 8), (uint8_t)(w >> 16), (uint8_t)(w >> 24) };
    return sys_write(fd, b, 4);
}

int main(int argc, char **argv)
{
    uint32_t wave = NN_WAVE_DIRECT, volume = 100;
    int i = 1;
    for (; i + 1 < argc && argv[i][0] == '-'; i += 2) {
        if (!strcmp(argv[i], "-v")) {
            if (number(argv[i + 1], &volume) || volume > 100u) { printf("tone: volume 0-100\n"); return 2; }
        } else if (!strcmp(argv[i], "-w")) {
            int found = !number(argv[i + 1], &wave) && wave < NN_WAVES;
            for (uint32_t w = 0; w < NN_WAVES && !found; ++w)
                if (!strcmp(argv[i + 1], wave_names[w])) { wave = w; found = 1; }
            if (!found) { printf("tone: waves: direct square pulse saw triangle sine soft\n"); return 2; }
        } else {
            break;
        }
    }
    if (i >= argc) {
        printf("usage: tone [-w WAVE] [-v 0-100] HZ MS [HZ MS ...]\n");
        return 2;
    }
    int fd = sys_open("/dev/tone", O_WRONLY);
    if (fd < 0) { printf("tone: /dev/tone: %s\n", errstr(fd)); return 1; }
    int rc = 0;
    if (put(fd, NN_TONE_WAVE(wave)) < 0 || put(fd, NN_TONE_VOLUME(volume)) < 0) {
        printf("tone: the firmware has no waves or volume\n");
        rc = 1;
    }
    /* The numbers of all the arguments in turn: a frequency, then its time. */
    uint32_t hz = 0, have = 0;
    for (; !rc && i < argc; ++i)
        for (const char *p = argv[i]; !rc && *p;) {
            char word[8];
            unsigned n = 0;
            while (*p == ' ' || *p == ',') ++p;
            while (*p && *p != ' ' && *p != ',' && n < sizeof word - 1) word[n++] = *p++;
            word[n] = 0;
            if (!n) break;
            if (*p && *p != ' ' && *p != ',') { printf("tone: number too long\n"); rc = 2; break; }
            uint32_t v;
            if (number(word, &v)) { printf("tone: not a number: %s\n", word); rc = 2; break; }
            if (!have) { hz = v; have = 1; continue; }
            have = 0;
            int e = put(fd, hz * 100u);
            if (e < 0) { printf("tone: %u Hz: %s\n", (unsigned)hz, errstr(e)); rc = 1; break; }
            sys_sleep(v);
        }
    if (!rc && have) { printf("tone: %u Hz without a time\n", (unsigned)hz); rc = 2; }
    sys_close(fd);
    return rc;
}
