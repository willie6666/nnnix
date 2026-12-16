/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "check.h"
#include "../../lib/nnv.h"
#include "../../lib/sys.h"
#include <stdlib.h>
#include <string.h>

int cmd_play(int argc, char **argv);
int video_play_file(const char *path);
int video_browser(void) { return 42; }

static uint8_t nnv[NNV_HEADER + 2 * (NNV_RECORD + NNV_FRAME)] =
    {'N', 'N', 'V', '1', 128, 0, 64, 0, 1, 0, 0, 0, NNV_LOOP};
static unsigned end, offset, shown, input, alloc, lcd, file, delay, tty, fail_input, reads;
static unsigned allocations, claims, cap, needs_lcd, fail_lcd;
static unsigned lcd_at, phases, fast, reject_fast, sub_us;
static uint8_t phase_byte[3];
static intptr_t alloc_size[5];
static unsigned audio, knob_sent, gains, gain_values[2];
static int allow_audio;
static unsigned tone_count, tone_opens, tone_value[6], tone_time[6];

volatile uint32_t *host_reg(uint32_t addr)
{
    static uint32_t reg;
    reg = 0;
    if (addr == 0xe000e014u) reg = 999;
    if (addr == 0xe000e018u) {
        sub_us += 125;
        if (sub_us >= 1000) { sub_us -= 1000; ++delay; }
        reg = 999 - sub_us;
    }
    return &reg;
}

const char *errstr(int n) { (void)n; return "test error"; }

intptr_t host_syscall(int op, intptr_t a, intptr_t b, intptr_t c)
{
    switch (op) {
    case SYS_UPTIME: return delay;
    case SYS_SLEEP: delay += (unsigned)a; return 0;
    case SYS_ISATTY: return tty;
    case SYS_LSEEK:
        if (a == 4) { lcd_at = (unsigned)b; return b; }
        return SYS_EINVAL;   /* stdin may be a pipe */
    case SYS_LCDMODE:
        if (a == NN_LCD_FAST) { if (reject_fast) return SYS_EINVAL; ++fast; }
        if (a == NN_LCD_NORMAL) --fast;
        return 0;
    case SYS_ALLOC:
        CHECK(allocations < 5);
        if (allocations < 5) alloc_size[allocations] = a;
        ++allocations;
        if (a < NNV_FRAME && ((cap && (unsigned)a > cap) || (needs_lcd && !lcd))) return 0;
        ++alloc;
        return (intptr_t)malloc((size_t)a);
    case SYS_FREE: --alloc; free((void *)a); return 0;
    case SYS_AUDIOGAIN:
        CHECK_EQ_INT(a, 8);
        CHECK(gains < 2);
        if (gains < 2) gain_values[gains++] = (unsigned)b;
        return 0;
    case SYS_OPEN:
        if (!strcmp((const char *)a, "/dev/tone")) {
            if (!allow_audio) return SYS_EBUSY;
            ++audio;
            ++tone_opens;
            return 9;
        }
        if (!strcmp((const char *)a, "/dev/adpcm")) {
            if (!allow_audio) return SYS_EBUSY;
            ++audio;
            return 8;
        }
        if (!strcmp((const char *)a, "/pic.nnv")) { ++file; return 3; }
        if (!strcmp((const char *)a, "/dev/lcd")) {
            CHECK(!lcd);
            ++claims;
            if (fail_lcd) return SYS_EBUSY;
            ++lcd;
            return 4;
        }
        if (!strcmp((const char *)a, "/dev/input")) {
            CHECK(lcd);
            if (b & O_NONBLOCK) { CHECK(file && alloc && !shown); ++input; return 7; }
            CHECK(!file && !alloc && shown == 1);
            ++input;
            return fail_input ? SYS_ENOMEM : 5;
        }
        if (!strcmp((const char *)a, "/dev/tty")) return tty ? 6 : SYS_ENODEV;
        break;
    case SYS_READ:
        if (a == 7) {
            if (!audio || knob_sent >= 2) return SYS_EAGAIN;
            struct nn_input_event *e = (void *)b;
            *e = (struct nn_input_event){ .type = NN_INPUT_KNOB, .code = 7,
                .value = knob_sent ? 255 : 0, .ch = knob_sent ? 15 : 0 };
            ++knob_sent;
            return sizeof *e;
        }
        if (a == 5) {
            struct nn_input_event *e = (void *)b;
            *e = (struct nn_input_event){ .type = NN_INPUT_PAD, .code = 5, .value = (uint8_t)reads++ };
            return sizeof *e;
        }
        if (a == 6 || (a == 0 && tty)) { ++reads; return 0; }
        if (a == 0 || a == 3) {
            unsigned take = (unsigned)c < end - offset ? (unsigned)c : end - offset;
            memcpy((void *)b, nnv + offset, take);
            offset += take;
            return take;
        }
        break;
    case SYS_WRITE:
        if (a == 9) {
            const uint8_t *w = (const uint8_t *)b;
            CHECK_EQ_INT(c, 4);
            CHECK(tone_count < 6);
            if (tone_count < 6) {
                tone_time[tone_count] = delay;
                tone_value[tone_count++] = nnv_u16(w) | (uint32_t)nnv_u16(w + 2) << 16;
            }
            return c;
        }
        CHECK_EQ_INT(a, 4);
        if (c == 128) {
            if (!lcd_at && phases < 3) phase_byte[phases++] = *(const uint8_t *)b;
            lcd_at = (lcd_at + 128) % NNV_FRAME;
        } else {
            CHECK_EQ_INT(c, NNV_FRAME);
            ++shown;
        }
        return c;
    case SYS_CLOSE:
        if (a == 3) --file;
        if (a == 4) --lcd;
        if (a == 8 || a == 9) --audio;
        return 0;
    }
    CHECK(0);
    return SYS_EINVAL;
}

static void play(const char *name, const char *path, unsigned count, unsigned claim, unsigned waited)
{
    offset = shown = input = reads = delay = allocations = claims = 0;
    nnv[8] = (uint8_t)count;
    nnv[12] = count == 1 && claim ? NNV_LOOP : 0;
    end = NNV_HEADER + count * (NNV_RECORD + NNV_FRAME);
    char *argv[] = {(char *)name, (char *)path, 0};
    CHECK_EQ_INT(cmd_play(2, argv), 0);
    CHECK_EQ_INT(shown, count);
    CHECK_EQ_INT(input, claim);
    CHECK_EQ_INT(reads, waited);
    CHECK_EQ_INT(alloc + lcd + file, 0);
    CHECK_EQ_INT(claims, 1);
}

static void check_gain(void)
{
    char *argv[] = {"play", "-s", "/pic.nnv", 0};
    nnv[8] = 2;
    nnv[12] = 0;
    nnv[14] = 0x40; nnv[15] = 0x1f;  /* 8 kHz */
    end = sizeof nnv;
    for (allow_audio = 0; allow_audio <= 1; ++allow_audio) {
        offset = shown = input = reads = delay = allocations = claims = knob_sent = gains = 0;
        CHECK_EQ_INT(cmd_play(3, argv), 0);
        CHECK_EQ_INT(input, allow_audio);    /* silent fallback leaves ordinary input ownership alone */
        CHECK_EQ_INT(gains, allow_audio * 2);
        CHECK_EQ_INT(audio, 0);
    }
    CHECK_EQ_INT(gain_values[0], 0);
    CHECK_EQ_INT(gain_values[1], 256);
    allow_audio = 1;
    offset = shown = input = reads = delay = allocations = claims = knob_sent = gains = 0;
    CHECK_EQ_INT(video_play_file("/pic.nnv"), 0);
    CHECK_EQ_INT(gains, 2);                 /* Apps video library */
    offset = shown = input = reads = delay = allocations = claims = knob_sent = gains = 0;
    char *local[] = {"play-lcd", "/pic.nnv", 0};
    CHECK_EQ_INT(cmd_play(2, local), 0);
    CHECK_EQ_INT(gains, 2);                 /* File Manager .nnv handler */
    offset = shown = input = reads = delay = allocations = claims = knob_sent = gains = 0;
    char *cli[] = {"play", "/pic.nnv", 0};
    CHECK_EQ_INT(cmd_play(2, cli), 0);
    CHECK_EQ_INT(gains, 0); CHECK_EQ_INT(input, 0);    /* default CLI stays silent */
    nnv[14] = nnv[15] = 0;
}
static void check_tone(void)
{
    uint8_t pattern[] = {
        NNV_TONE, 4, 0, 0xe0, 0xab, 0, 0, NNV_DELTA, 0, 0,
        NNV_TONE, 4, 0, 0, 0, 0, 0, NNV_DELTA, 0, 0
    };
    nnv[3] = '1'; nnv[8] = 2; nnv[10] = 50; nnv[12] = NNV_BUZZER;
    memcpy(nnv + NNV_HEADER, pattern, sizeof pattern);
    end = NNV_HEADER + sizeof pattern;
    allow_audio = 1;
    offset = shown = input = reads = delay = allocations = claims = knob_sent = gains = 0;
    tone_count = tone_opens = 0;
    CHECK_EQ_INT(video_play_file("/pic.nnv"), 0);
    CHECK_EQ_INT(tone_opens, 1);
    CHECK_EQ_INT(tone_count, 4);
    CHECK_EQ_INT(tone_value[0], NN_TONE_VOLUME(0));
    CHECK_EQ_INT(tone_value[1], NN_TONE_VOLUME(100));
    CHECK_EQ_INT(tone_value[2], 44000);
    CHECK_EQ_INT(tone_time[2], 0);
    CHECK_EQ_INT(tone_value[3], 0);
    CHECK_EQ_INT(tone_time[3], 50);
    CHECK_EQ_INT(audio + file + alloc + lcd + gains, 0);
}

int main(void)
{
    nnv[NNV_HEADER + 2] = nnv[NNV_HEADER + NNV_RECORD + NNV_FRAME + 2] = 4;
    play("play-lcd", "/pic.nnv", 1, 1, 2);  /* release doesn't confirm */
    fail_input = 1;
    play("play-lcd", "/pic.nnv", 1, 1, 0);
    CHECK_EQ_INT(delay, 2500);
    play("play-lcd", "/pic.nnv", 2, 1, 0);  /* videos return on EOF */
    play("play", "-", 1, 0, 0);            /* pipe without TTY still doesn't wait */
    tty = 1;
    play("play", "/pic.nnv", 1, 0, 1);      /* preserve shell Enter behavior */
    CHECK_EQ_INT(allocations, 2);           /* big buffer plus one NNV1 plane */
    cap = 400;
    play("play", "/pic.nnv", 2, 0, 0);
    CHECK_EQ_INT(allocations, 3);
    CHECK_EQ_INT(alloc_size[0] - alloc_size[1], 384);
    needs_lcd = 1;                        /* simulated pinned console gray pages */
    play("play", "/pic.nnv", 2, 0, 0);
    CHECK_EQ_INT(allocations, 4);
    CHECK_EQ_INT(alloc_size[1], alloc_size[2]);
    fail_input = 0;
    play("play-lcd", "/pic.nnv", 1, 1, 2); /* keep the preclaimed display for stills */
    CHECK_EQ_INT(allocations, 4);

    /* Malformed media and exhausted RAM close the preclaimed display. */
    char *args[] = {"play", "/pic.nnv", 0};
    nnv[0] = 'X';
    offset = allocations = claims = shown = 0;
    CHECK_EQ_INT(cmd_play(2, args), 1);
    CHECK_EQ_INT(alloc + lcd + file + shown, 0);
    CHECK_EQ_INT(claims, 1);
    nnv[0] = 'N';
    cap = 1;
    allocations = claims = 0;
    CHECK_EQ_INT(cmd_play(2, args), 1);
    CHECK_EQ_INT(allocations, 3);
    CHECK_EQ_INT(claims, 1);
    CHECK_EQ_INT(alloc + lcd + file, 0);
    fail_lcd = 1;
    allocations = claims = 0;
    CHECK_EQ_INT(cmd_play(2, args), 1);
    CHECK_EQ_INT(allocations, 2);
    CHECK_EQ_INT(claims, 1);
    CHECK_EQ_INT(alloc + lcd + file, 0);
    cap = needs_lcd = fail_lcd = tty = 0;
    check_gain();
    tty = 1;
    /* NNV2 still over a TTY: all three actual temporal phases, then a
     * stable spatial phase while the terminal waits for Enter. */
    needs_lcd = cap = fail_lcd = 0;
    allocations = claims = alloc = lcd = file = offset = reads = phases = 0;
    nnv[3] = '2'; nnv[8] = 1; nnv[12] = 0; nnv[NNV_HEADER + 2] = 8;
    end = NNV_HEADER + NNV_RECORD + NNV_GRAY_FRAME;
    memset(nnv + NNV_HEADER + NNV_RECORD, 0xaa, NNV_FRAME);
    memset(nnv + NNV_HEADER + NNV_RECORD + NNV_FRAME, 0xcc, NNV_FRAME);
    CHECK_EQ_INT(cmd_play(2, args), 0);
    CHECK_EQ_INT(phases, 3);
    CHECK_EQ_INT(fast + alloc + lcd + file, 0);
    for (unsigned y = 0; y < 4; ++y)
        CHECK_EQ_INT(((phase_byte[0] >> y) & 1) + ((phase_byte[1] >> y) & 1) +
                     ((phase_byte[2] >> y) & 1), y);
    CHECK_EQ_INT(reads, 1);
    reject_fast = 1;
    allocations = claims = offset = reads = phases = 0;
    CHECK_EQ_INT(cmd_play(2, args), 0);
    CHECK_EQ_INT(phases, 1);   /* one spatial phase, no fast mode */
    CHECK_EQ_INT(fast + alloc + lcd + file, 0);

    /* Audio-enabled NNV2 must still poll the knob during gray refresh. */
    reject_fast = 0;
    offset = shown = reads = phases = allocations = claims = knob_sent = gains = 0;
    nnv[14] = 0x40; nnv[15] = 0x1f;
    char *gray_audio[] = {"play", "-s", "/pic.nnv", 0};
    CHECK_EQ_INT(cmd_play(3, gray_audio), 0);
    CHECK_EQ_INT(gains, 2);
    CHECK_EQ_INT(gain_values[0], 0);
    CHECK_EQ_INT(gain_values[1], 256);
    CHECK_EQ_INT(audio + fast + alloc + lcd + file, 0);
    check_tone();
    return check_summary("test_play");
}
