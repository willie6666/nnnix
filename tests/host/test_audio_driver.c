/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The actual tone state machine against fake registers: silence parks the
 * timer only after the fade, a new tone restarts it, PCM still runs. */
#include <stdlib.h>
#include "../../drivers/audio.c"
#include "check.h"

static struct { uint32_t addr; volatile uint32_t v; } registers[32];
static struct task self;
volatile uint32_t jiffies;
static int timer_stalled;

volatile uint32_t *host_reg(uint32_t addr)
{
    for (unsigned i = 0; i < sizeof registers / sizeof registers[0]; ++i) {
        if (!registers[i].addr) registers[i].addr = addr;
        if (registers[i].addr == addr) return &registers[i].v;
    }
    abort();
}
void *kmalloc(size_t size) { return malloc(size); }
void kfree(void *p) { free(p); }
void panic(const char *fmt, ...) { (void)fmt; abort(); }
void kprintf(const char *fmt, ...) { (void)fmt; }
int mutex_lock_killable(struct mutex *m) { (void)m; return 0; }
void mutex_unlock(struct mutex *m) { (void)m; }
int sem_take(struct sem *s, uint32_t ms) { (void)s; (void)ms; return 0; }
void sem_give(struct sem *s) { (void)s; }
struct task *task_self(void) { return &self; }
void msleep(uint32_t ms)
{
    jiffies += ms;
    for (uint32_t i = 0; !timer_stalled && i < ms * AUDIO_RATE / 1000u; ++i)
        if (TMR0_TCSR & TIMER_RUN) TMR0_IRQHandler();
}

int main(void)
{
    CHECK_EQ_INT(tone_open(), 0);
    CHECK_EQ_INT(tone_set(TONE_WAVE(1)), 0);          /* synth selected in silence */
    CHECK(!(TMR0_TCSR & TIMER_RUN));
    CHECK_EQ_INT(tone_set(44000), 0);
    CHECK(TMR0_TCSR & TIMER_RUN);
    for (int i = 0; i < 5; ++i) TMR0_IRQHandler();  /* raise the attack envelope */
    CHECK(syn_amp > 0);
    CHECK_EQ_INT(tone_set(0), 0);
    CHECK(TMR0_TCSR & TIMER_RUN);                   /* do not hard cut the waveform */
    TMR0_IRQHandler();
    CHECK(syn_amp > 0 && (TMR0_TCSR & TIMER_RUN));
    for (int i = 0; i < 32 && (TMR0_TCSR & TIMER_RUN); ++i) TMR0_IRQHandler();
    CHECK_EQ_INT(syn_amp, 0);
    CHECK(!(TMR0_TCSR & TIMER_RUN));
    CHECK_EQ_INT(PWM_CMR0, CMR(0));
    CHECK_EQ_INT(tone_set(33000), 0);
    CHECK(TMR0_TCSR & TIMER_RUN);
    TMR0_IRQHandler();
    CHECK(syn_amp > 0);
    CHECK_EQ_INT(tone_set(TONE_VOLUME(0)), 0);
    for (int i = 0; i < 32 && (TMR0_TCSR & TIMER_RUN); ++i) TMR0_IRQHandler();
    CHECK(!(TMR0_TCSR & TIMER_RUN));
    CHECK_EQ_INT(tone_set(TONE_VOLUME(50)), 0);
    CHECK(TMR0_TCSR & TIMER_RUN);
    CHECK_EQ_INT(tone_set(TONE_WAVE(0)), 0);          /* direct PWM does not use TMR0 */
    CHECK(!(TMR0_TCSR & TIMER_RUN));
    tone_close();

    CHECK_EQ_INT(audio_open(0), 0);
    CHECK(TMR0_TCSR & TIMER_RUN);
    TMR0_IRQHandler();                            /* empty PCM does not park the timer */
    CHECK(TMR0_TCSR & TIMER_RUN);
    uint8_t pcm[128];
    memset(pcm, 192, sizeof pcm);
    CHECK_EQ_INT(audio_write(pcm, sizeof pcm), sizeof pcm);
    TMR0_IRQHandler();
    CHECK_EQ_INT(PWM_CMR0, CMR(192));             /* unity is bit-exact */
    audio_gain(128);
    TMR0_IRQHandler();
    CHECK_EQ_INT(PWM_CMR0, CMR(191));             /* volume moves gradually */
    for (int i = 0; i < 31; ++i) TMR0_IRQHandler();
    CHECK_EQ_INT(PWM_CMR0, CMR(160));             /* centered amplitude halves */
    audio_gain(0);
    for (int i = 0; i < 32; ++i) TMR0_IRQHandler();
    CHECK_EQ_INT(PWM_CMR0, CMR(0));               /* buzzer physically off */
    for (int i = 0; i < 64; ++i) TMR0_IRQHandler();
    CHECK_EQ_INT(audio_close(), 0);
    CHECK_EQ_INT(audio_open(0), 0);
    CHECK_EQ_INT(audio_write(pcm, 1), 1);
    TMR0_IRQHandler();
    CHECK_EQ_INT(PWM_CMR0, CMR(192));             /* independent next stream */
    CHECK_EQ_INT(audio_close(), 0);
    /* A full PCM buffer must drain across uptime wrap. A stopped Timer0
     * must not prevent device release; reopening then starts clean. */
    jiffies = UINT32_MAX - 5u;
    CHECK_EQ_INT(audio_open(0), 0);
    CHECK_EQ_INT(audio_write(pcm, sizeof pcm), sizeof pcm);
    uint32_t start = jiffies;
    CHECK_EQ_INT(audio_close(), 0);
    CHECK(played == sizeof pcm && jiffies - start < 100u);
    CHECK_EQ_INT(audio_open(0), 0);
    CHECK_EQ_INT(audio_write(pcm, sizeof pcm), sizeof pcm);
    timer_stalled = 1;
    start = jiffies;
    CHECK_EQ_INT(audio_close(), SYS_ETIMEDOUT);
    CHECK(jiffies - start >= 100u && jiffies - start < 160u);
    CHECK(!(TMR0_TCSR & TIMER_RUN) && !ring.buf && !busy);
    timer_stalled = 0;

    /* Simulate a producer closing after a short write, both in a header
     * and in the codes. Splitting a complete record is still supported. */
    uint8_t rec[] = { NNV_AUDIO, 5, 0, 0, 0, 0, 0, 0 };
    CHECK_EQ_INT(audio_open(1), 0);
    CHECK_EQ_INT(audio_write(rec, 3), 3);
    CHECK_EQ_INT(audio_close(), SYS_EINVAL);
    CHECK_EQ_INT(audio_open(1), 0);
    CHECK_EQ_INT(audio_write(rec, 7), 7);
    CHECK_EQ_INT(audio_close(), SYS_EINVAL);
    CHECK_EQ_INT(audio_open(1), 0);
    CHECK_EQ_INT(audio_write(rec, 7), 7);
    CHECK_EQ_INT(audio_write(rec + 7, 1), 1);
    CHECK_EQ_INT(audio_close(), 0);
    CHECK_EQ_INT(played, 4);
    return check_summary("test_audio_driver");
}
