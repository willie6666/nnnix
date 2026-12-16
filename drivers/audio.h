/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef NNNIX_AUDIO_H
#define NNNIX_AUDIO_H
#include <stdint.h>
#include "../lib/sys.h"

/* Sound through the onboard buzzer (PB11, low active): unsigned 8-bit mono
 * samples at AUDIO_RATE, 128 is silence. The buzzer is a magnetic one made for
 * a 2.4 kHz beep, so expect telephone-like sound, loudest around 2-3 kHz.
 *
 * PWM4 (group B channel 0) on PB11 runs at 98 kHz with 8-bit resolution; the
 * TIMER0 interrupt moves one sample from a ring buffer (drivers/audioring.h)
 * into its comparator AUDIO_RATE times a second. The ring (AUDIO_RING bytes,
 * or AUDIO_RING_MIN when memory is short; long enough to ride out a flash
 * erase in fsd that the player's reads wait behind) exists only while the
 * device is open. Opened for ADPCM (/dev/adpcm), it takes NNV sound records
 * (lib/nnv.h) and the interrupt decodes them: the ring then holds twice as
 * long, 512 ms (256 ms) less 3% for the records' headers. */
#define AUDIO_RATE 8000u
#define AUDIO_RING 2048u             /* 256 ms of samples */
#define AUDIO_RING_MIN 1024u         /* 128 ms */
#define AUDIO_WAKE_ADPCM 32u         /* a waiting ADPCM writer goes on once this much is free: 8 ms */

void audio_gain(unsigned gain);     /* PCM/ADPCM only; Q8, 0 off, 256 unchanged */
int  audio_open(int adpcm);          /* 0, SYS_EBUSY or SYS_ENOMEM */
/* Queue samples, or ADPCM sound records; blocks while the ring is full, and
 * while another task sharing the open file writes. Returns the number of bytes
 * taken: fewer than n only when the calling task is killed. SYS_EINVAL when
 * an ADPCM record is not a sound record: the stream starts over with the next
 * write, at a record header. */
int  audio_write(const uint8_t *p, uint32_t n);
/* Stop: drain what is queued first (at most one ring of samples) unless the
 * caller was killed, then silence the buzzer and free the ring. Logs the
 * samples played, the underruns (samples missing between the first write
 * and the close), the interrupt's latency and its longest run, and the
 * ring's size. */
void audio_close(void);

/* Tones (/dev/tone): a frequency in 1/100 Hz, TONE_MIN-TONE_MAX, or 0 for
 * silence; a new one starts with the next period, so glides have no clicks.
 * TONE_VOLUME(0-100) and TONE_WAVE(0 - TONE_WAVES-1) set those two. Wave 0
 * drives the buzzer straight at the frequency (PWM4 at it, on for
 * (volume / 100)^2 of half the period: 100 is loudest, no interrupts); waves 1-6 are
 * synthesized at 32 kHz through the 98 kHz PWM (square, 25% pulse, saw,
 * triangle, sine, a soft saw), the volume scaling the wave, with a 4 ms rise
 * and an 8 ms fall. Shares the buzzer with the samples above: one open at a
 * time; opening starts at wave 0, volume 100, silent. */
#define TONE_MIN 9600u               /* 96 Hz */
#define TONE_MAX 2000000u            /* 20 kHz */
#define TONE_WAVES NN_WAVES      /* lib/sys.h: NN_TONE_VOLUME, NN_TONE_WAVE, NN_WAVE_* */
#define TONE_VOLUME NN_TONE_VOLUME
#define TONE_WAVE NN_TONE_WAVE
int  tone_open(void);                /* 0 or SYS_EBUSY */
int  tone_set(uint32_t word);        /* 0 or SYS_EINVAL */
void tone_close(void);

#endif
