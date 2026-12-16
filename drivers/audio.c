/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "audio.h"
#include "audioring.h"
#include "../arch/nuc140/arch.h"
#include "../arch/nuc140/regs.h"
#include "../kernel/klog.h"
#include "../kernel/kmem.h"
#include "../kernel/panic.h"
#include "../kernel/sync.h"
#include "../kernel/task.h"
#include "../lib/string.h"
#include "../lib/sys.h"
#ifdef NNNIX_HOST
volatile uint32_t *host_reg(uint32_t addr);
#undef REG
#define REG(a) (*host_reg(a))
/* The protected-register strobe itself is not part of the host model. */
#define regs_unlock() ((void)0)
#define regs_lock() ((void)0)
#endif

#define PWMB_BASE  0x40140000u
#define PWM_PPR    REG(PWMB_BASE + 0x00u)
#define PWM_CSR    REG(PWMB_BASE + 0x04u)
#define PWM_PCR    REG(PWMB_BASE + 0x08u)
#define PWM_CNR0   REG(PWMB_BASE + 0x0cu)
#define PWM_CMR0   REG(PWMB_BASE + 0x10u)
#define PWM_POE    REG(PWMB_BASE + 0x7cu)
#define TMR0_TCSR  REG(0x40010000u)
#define TMR0_TCMPR REG(0x40010004u)
#define TMR0_TISR  REG(0x40010008u)
#define TMR0_TDR   REG(0x4001000cu)
#define TIMER_RUN  BIT(30)
#define TIMER_CFG  (BIT(29) | BIT(27) | BIT(16))

#define PB11       BIT(11)
/* Edge-aligned PWM, CNR 255: the output is low (buzzer on) for CNR - CMR of
 * every 256 clocks, and high (off) all the time when CMR >= CNR. So a sample
 * s turns the buzzer on for s/256 of the time with CMR = 255 - s. */
#define CMR(s)     (255u - (s))

static struct audio_ring ring;
#if defined(NNNIX_COMPACT) && !defined(NNNIX_COMPACT_DIAG)
#define AUDIO_TRACE 0
#else
#define AUDIO_TRACE 1
#endif
static volatile uint32_t underruns, played;
static volatile uint32_t late_max;   /* the timer's count at the interrupt: its latency, in HCLK cycles */
static volatile uint32_t took_max;   /* and at its end: how long it ran */
static volatile uint8_t counting;    /* from the first sample until the close: gaps are underruns */
static volatile uint8_t waiting;     /* a writer waits for room: given space when wake bytes are free */
static uint32_t wake;
static struct sem space;
static volatile uint8_t busy;
/* Q8 gain for PCM/ADPCM only. Slew over at most 8 ms at 8 kHz. */
static volatile uint16_t sample_target;
static uint16_t sample_gain;

void audio_gain(unsigned gain) { sample_target = (uint16_t)gain; }

/* The tone synthesizer (/dev/tone with a waveform): the timer runs at
 * SYNTH_RATE and computes each level from a 64-step wave, a 32-bit phase and an
 * amplitude that glides to its target (no clicks). */
#define SYNTH_RATE 32000u
#define ATTACK 512                   /* amplitude steps a sample: full in 4 ms */
#define RELEASE 256                  /* and to silence in 8 ms */
static volatile uint8_t synth;
static volatile uint32_t syn_phase, syn_step;
static volatile int32_t syn_amp, syn_target;   /* 0-65500 */
static const uint8_t *volatile syn_wave;

void TMR0_IRQHandler(void)
{
    uint32_t late = AUDIO_TRACE ? TMR0_TDR : 0;  /* time interrupts were held off */
    if (AUDIO_TRACE && late > late_max) late_max = late;
    TMR0_TISR = 1u;
    if (synth) {
        int32_t a = syn_amp, t = syn_target;
        if (a < t) a = a + ATTACK < t ? a + ATTACK : t;
        else if (a > t) a = a - RELEASE > t ? a - RELEASE : t;
        syn_amp = a;
        if (!a && !t) {
            /* The fade is complete. Leave PWM at silence without taking
             * 32,000 interrupts/s; restart when tone_apply has a nonzero target. */
            PWM_CMR0 = CMR(0);
            TMR0_TCSR = TIMER_CFG;
            return;
        }
        syn_phase += syn_step;
        PWM_CMR0 = CMR((uint32_t)syn_wave[syn_phase >> 26] * (uint32_t)a >> 16);
        if (AUDIO_TRACE) {
            uint32_t took = TMR0_TDR - late;
            if (took > took_max) took_max = took;
        }
        return;
    }
    int s = ar_next(&ring);
    if (s >= 0) {
        int gain = sample_gain, target = sample_target;
        if (gain != target) {
            int delta = target - gain;
            gain += delta > 4 ? 4 : delta < -4 ? -4 : delta;
            sample_gain = (uint16_t)gain;
        }
        unsigned level = gain == 256 ? (unsigned)s :
                         gain ? (unsigned)(128 + ((s - 128) * gain >> 8)) : 0;
        PWM_CMR0 = CMR(level);
        if (AUDIO_TRACE) ++played;
    } else if (AUDIO_TRACE && counting) {
        ++underruns;                 /* keep the last level: no click */
    }
    if (waiting && ring.size - ar_used(&ring) >= wake) {
        waiting = 0;
        sem_give(&space);
    }
    if (AUDIO_TRACE) {
        uint32_t took = TMR0_TDR - late;
        if (took > took_max) took_max = took;
    }
}

enum { HW_OFF, HW_SAMPLES, HW_TONE, HW_SYNTH };

/* Samples: PWM4 at 98 kHz as an 8-bit DAC fed by TIMER0. Tones: PWM4 alone,
 * its period the tone's (TONE_CLK counts), half of it on. */
static void hardware(int mode)
{
    int on = mode != HW_OFF;
    uint32_t s = irq_save();
    regs_unlock();
    if (on) {
        CLK_APBCLK |= BIT(22) | (mode != HW_TONE ? BIT(2) : 0u);      /* PWM45, TIMER0 */
        CLK_CLKSEL2 = (CLK_CLKSEL2 & ~(BIT(10) | (3u << 4))) | (2u << 4);   /* PWM45 from HCLK */
        CLK_CLKSEL1 = (CLK_CLKSEL1 & ~(7u << 8)) | (2u << 8);              /* TIMER0 from HCLK */
    }
    regs_lock();
    irq_restore(s);
    if (on) {
        PWM_CSR = (PWM_CSR & ~7u) | 4u;                     /* divider 1 */
        /* prescaler 2: 25.1 MHz, or 8 for tones: 6.27 MHz (TONE_CLK) */
        PWM_PPR = (PWM_PPR & ~0xffu) | (mode == HW_TONE ? 7u : 1u);
        PWM_PCR = (PWM_PCR & ~0xfu) | BIT(3);               /* auto-reload, edge-aligned */
        PWM_CNR0 = mode == HW_TONE ? 0xffffu : 255u;        /* 98 kHz for samples */
        PWM_CMR0 = 0xffffu;                                 /* CMR >= CNR: off */
        PWM_POE |= 1u;
        PWM_PCR |= BIT(0);
        SYS_ALT_MFP |= BIT(4);                              /* PB11: PWM4 */
        SYS_GPB_MFP |= PB11;
    }
    if (mode == HW_SAMPLES || mode == HW_SYNTH) {
        uint32_t rate = mode == HW_SYNTH ? SYNTH_RATE : AUDIO_RATE;
        TMR0_TCSR = BIT(26);                                /* reset */
        TMR0_TCMPR = (HCLK_HZ + rate / 2u) / rate;
        TMR0_TISR = 1u;
        NVIC_IPR(IRQ_TMR0) &= ~(0xffu << (8 * (IRQ_TMR0 % 4)));   /* highest: steady sample times */
        NVIC_ISER = BIT(IRQ_TMR0);
        TMR0_TCSR = TIMER_CFG | (mode == HW_SAMPLES ? TIMER_RUN : 0);
    } else if (mode == HW_OFF) {
        TMR0_TCSR = 0;
        NVIC_ICER = BIT(IRQ_TMR0);
        GPIO_BIT(PORTB, 11) = 1;                           /* back to a GPIO, high: off */
        SYS_GPB_MFP &= ~PB11;
        SYS_ALT_MFP &= ~BIT(4);
        PWM_PCR &= ~BIT(0);
        PWM_POE &= ~1u;
        s = irq_save();
        regs_unlock();
        CLK_APBCLK &= ~(BIT(22) | BIT(2));
        regs_lock();
        irq_restore(s);
    }
}

int audio_open(int adpcm)
{
    uint32_t s = irq_save();
    int was = busy;
    busy = 1;
    irq_restore(s);
    if (was) return SYS_EBUSY;
    uint32_t size = AUDIO_RING;
    uint8_t *buf = kmalloc(size);
    if (!buf) buf = kmalloc(size = AUDIO_RING_MIN);
    if (!buf) { busy = 0; return SYS_ENOMEM; }
    ar_init(&ring, buf, size, adpcm);
    wake = adpcm ? AUDIO_WAKE_ADPCM : size / 2u;
    if (AUDIO_TRACE) underruns = played = late_max = took_max = counting = 0;
    waiting = 0;
    sample_gain = sample_target = 256;
    space = (struct sem){ 0 };
    hardware(HW_SAMPLES);
    return 0;
}

/* One writer at a time, also among tasks sharing the open file (a program
 * and the workers it spawns with it as their output): the ring has a single
 * producer. Waiting for another writer ends when this task is killed. */
static struct mutex writer;

int audio_write(const uint8_t *p, uint32_t n)
{
    if (mutex_lock_killable(&writer)) return 0;
    uint32_t done = 0;
    while (done < n && !ring.bad) {
        if (ar_used(&ring) > ring.size) panic("audio: ring holds %u of %u", ar_used(&ring), ring.size);
        uint32_t h = AUDIO_TRACE ? ring.head : 0;
        done += ar_put(&ring, p + done, n - done);
        if (AUDIO_TRACE && ring.head != h) counting = 1;
        if (done == n || ring.bad) break;
        if (task_self()->killed) break;
        waiting = 1;                 /* the interrupt gives space once wake bytes are free */
        sem_take(&space, 20);
    }
    int bad = ring.bad;
    ring.bad = 0;
    mutex_unlock(&writer);
    return bad ? SYS_EINVAL : (int)done;
}

int audio_close(void)
{
    if (AUDIO_TRACE) counting = 0;
    /* Each queued byte accounts for at most two 8 kHz samples, even for
     * ADPCM; account for the decoder's pending nibble and scheduling delay. */
    uint32_t start = jiffies, wait = 100u + (ar_used(&ring) + 4u) / 4u;
    int rc = ring.adpcm && (ring.got || ring.rec_left || ring.blk_left) ? SYS_EINVAL : 0;
    while (!ar_empty(&ring) && !task_self()->killed) {
        if (jiffies - start >= wait) { rc = SYS_ETIMEDOUT; break; }
        msleep(10);
    }
    hardware(HW_OFF);
    if (AUDIO_TRACE)
        kprintf("audio: %u samples played, %u short, latency up to %u us, interrupt up to %u cycles, %u B ring\n",
                played, underruns, late_max / (HCLK_HZ / 1000000u), took_max, ring.size);
    kfree(ring.buf);
    ring.buf = 0;
    busy = 0;
    return rc;
}

/* Tones (/dev/tone). Wave 0 drives the buzzer straight at the note's
 * frequency: a pulse whose share of on time sets the volume, (v / 100)^2 of
 * half the period, so 100 is a square wave and each step down sounds about as
 * much quieter (the fundamental grows with the share while it is small). The
 * buzzer only follows full on and off: the synthesizer's levels (the other
 * waves) are quiet until near full scale, so their volume barely works. */
#define TONE_CLK (HCLK_HZ / 8u)       /* 6.27 MHz: 100 * TONE_CLK still fits in 32 bits */

/* 64 levels a period, 0-255 (generated: square, 25% pulse, falling saw,
 * triangle, sine, and the first six harmonics of a saw). */
static const uint8_t waves[TONE_WAVES - 1][64] = {
    { 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255,
      255, 255, 255, 255, 255, 255, 255, 255, 255, 255 },
    { 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255 },
    { 255, 251, 247, 243, 239, 235, 231, 227, 223, 219, 215, 211, 207, 203, 199, 195, 191, 187, 183, 179, 175, 171,
      167, 163, 159, 155, 151, 147, 143, 139, 135, 131, 128, 124, 120, 116, 112, 108, 104, 100, 96, 92, 88, 84, 80,
      76, 72, 68, 64, 60, 56, 52, 48, 44, 40, 36, 32, 28, 24, 20, 16, 12, 8, 4 },
    { 0, 8, 16, 24, 32, 40, 48, 56, 64, 72, 80, 88, 96, 104, 112, 120, 128, 135, 143, 151, 159, 167, 175, 183, 191,
      199, 207, 215, 223, 231, 239, 247, 255, 247, 239, 231, 223, 215, 207, 199, 191, 183, 175, 167, 159, 151, 143,
      135, 128, 120, 112, 104, 96, 88, 80, 72, 64, 56, 48, 40, 32, 24, 16, 8 },
    { 128, 140, 152, 165, 176, 188, 198, 208, 218, 226, 234, 240, 245, 250, 253, 254, 255, 254, 253, 250, 245, 240,
      234, 226, 218, 208, 198, 188, 176, 165, 152, 140, 128, 115, 103, 90, 79, 67, 57, 47, 37, 29, 21, 15, 10, 5, 2,
      1, 0, 1, 2, 5, 10, 15, 21, 29, 37, 47, 57, 67, 79, 90, 103, 115 },
    { 128, 173, 212, 240, 254, 255, 246, 232, 217, 206, 201, 200, 202, 205, 205, 203, 196, 188, 179, 171, 167, 165,
      165, 166, 165, 161, 155, 147, 140, 133, 129, 128, 128, 127, 126, 122, 115, 108, 100, 94, 90, 89, 90, 90, 88, 84,
      76, 67, 59, 52, 50, 50, 53, 55, 54, 49, 38, 23, 9, 0, 1, 15, 43, 82 },
};

static uint32_t tone_freq, tone_volume, tone_wave;

/* The hardware for the current frequency and volume. */
static void tone_apply(void)
{
    if (tone_wave) {
        /* step = f * 2^32 / SYNTH_RATE = centihertz * 1342.177; 1342 + 181/1024 */
        uint32_t step = tone_freq * 1342u + (tone_freq * 181u >> 10);
        uint32_t s = irq_save();
        if (step) syn_step = step;
        syn_target = tone_freq ? (int32_t)(tone_volume * 655u) : 0;
        if (syn_target && !(TMR0_TCSR & TIMER_RUN)) {
            TMR0_TISR = 1u;
            TMR0_TCSR = TIMER_CFG | TIMER_RUN;
        }
        irq_restore(s);
        return;
    }
    if (!tone_freq || !tone_volume) { PWM_CMR0 = 0xffffu; return; }
    uint32_t counts = (TONE_CLK * 100u + tone_freq / 2u) / tone_freq;   /* 96-65536 */
    uint32_t on = counts * tone_volume * tone_volume / 20000u;         /* 100: half; < 2^30 */
    PWM_CNR0 = counts - 1u;          /* both take effect at the end of the period */
    PWM_CMR0 = counts - 1u - (on ? on : 1u);   /* low (on) for CNR - CMR counts */
}

int tone_open(void)
{
    uint32_t s = irq_save();
    int was = busy;
    busy = 1;
    irq_restore(s);
    if (was) return SYS_EBUSY;
    tone_freq = 0;
    tone_volume = 100;
    tone_wave = 0;
    if (AUDIO_TRACE) late_max = took_max = 0;
    hardware(HW_TONE);
    return 0;
}

int tone_set(uint32_t word)
{
    uint32_t v = word & 0xffffu;
    if (word == TONE_VOLUME(v)) {
        if (v > 100u) return SYS_EINVAL;
        tone_volume = v;
    } else if (word == TONE_WAVE(v)) {
        if (v >= TONE_WAVES) return SYS_EINVAL;
        if (!v != !tone_wave) {      /* between straight and synthesized: other hardware */
            hardware(HW_OFF);
            synth = 0;
            if (v) {
                syn_amp = syn_target = 0;
                syn_wave = waves[v - 1u];
                synth = 1;
            }
            hardware(v ? HW_SYNTH : HW_TONE);
        }
        if (v) syn_wave = waves[v - 1u];
        tone_wave = v;
    } else if (!word || (word >= TONE_MIN && word <= TONE_MAX)) {
        tone_freq = word;
    } else {
        return SYS_EINVAL;
    }
    tone_apply();
    return 0;
}

void tone_close(void)
{
    if (tone_wave) {
        syn_target = 0;              /* fade out, as for silence: no click */
        msleep(10);
        if (AUDIO_TRACE)
            kprintf("tone: interrupt latency up to %u us, up to %u cycles\n", late_max / (HCLK_HZ / 1000000u), took_max);
    }
    hardware(HW_OFF);
    synth = 0;
    busy = 0;
}
