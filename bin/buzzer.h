/* SPDX-License-Identifier: GPL-3.0-or-later */
/* What the board's buzzer does to a melody on /dev/tone's direct wave, for
 * slide and play. Measured with a microphone (tools/tunecheck.py's tones and a
 * chromatic scale at five volumes):
 *  - below about 1400 Hz it hardly sounds a note's own frequency, mostly the
 *    3rd, 5th, 6th and 7th harmonics, so a low melody seems out of tune;
 *  - at one volume its notes differ by up to 17 dB: it resonates at 2.8-3.1
 *    kHz and is weak above 4 kHz. */
#ifndef BUZZER_H
#define BUZZER_H
#include <stdint.h>

#define BUZZER_TOP 540000u            /* 1/100 Hz: melodies stay below, E8 */

/* C4 ... C5 in 1/100 Hz. */
static const uint32_t buzzer_c4[13] = { 26163, 27718, 29366, 31113, 32963, 34923, 36999,
                                        39200, 41530, 44000, 46616, 49388, 52325 };

/* The volume (/dev/tone's 0-100) at which each semitone from C5 to E8 sounds
 * as loud as the others do at 28, 64 and 100. */
static const uint8_t buzzer_volume[3][41] = {
    { 20, 21, 21, 21, 22, 23, 23, 23, 24, 25, 25, 25, 24, 25, 26, 27, 27, 27, 27, 27, 28,
      30, 30, 31, 32, 32, 32, 32, 32, 33, 33, 32, 32, 33, 35, 40, 48, 56, 59, 58, 56 },
    { 35, 35, 35, 37, 47, 48, 36, 37, 57, 70, 66, 39, 38, 42, 61, 70, 45, 41, 38, 40, 47,
      56, 63, 62, 51, 49, 48, 47, 46, 45, 43, 44, 50, 52, 53, 57, 100, 100, 100, 99, 87 },
    { 72, 72, 73, 74, 76, 74, 68, 69, 78, 83, 81, 67, 57, 74, 86, 98, 100, 61, 51, 55, 88,
      100, 100, 64, 64, 64, 64, 64, 63, 55, 53, 57, 66, 71, 64, 64, 100, 100, 100, 100, 100 }
};

/* The volume to set for a note of f (1/100 Hz) to be heard at v, 0-100. */
static unsigned buzzer_level(uint32_t f, unsigned v)
{
    static const uint8_t ref[4] = { 0, 28, 64, 100 };
    unsigned n = 0, frac = 0, k = v <= 28u ? 0 : v <= 64u ? 1 : 2;
    while (f >= 2u * buzzer_c4[12] && n < 36u) { f >>= 1; n += 12; }
    f >>= 1;                                            /* C4 to C5, or below */
    if (f >= buzzer_c4[0]) {
        unsigned i = 0;
        while (i < 11u && f >= buzzer_c4[i + 1]) ++i;
        n += i;
        frac = (f - buzzer_c4[i]) * 16u / (buzzer_c4[i + 1] - buzzer_c4[i]);
        if (frac > 15u) frac = 15;
    }
    if (n >= 40u) { n = 39; frac = 16; }
    unsigned at[2];
    for (unsigned j = 0; j < 2; ++j) {                  /* at the volumes around v */
        const uint8_t *t = k + j ? buzzer_volume[k + j - 1u] : 0;
        at[j] = t ? t[n] * (16u - frac) + t[n + 1u] * frac : 0;
    }
    unsigned span = ref[k + 1u] - ref[k], up = v - ref[k];
    unsigned level = (at[0] * (span - up) + at[1] * up + 8u * span) / (16u * span);
    return v && !level ? 1u : level;
}

#endif
