/* SPDX-License-Identifier: GPL-3.0-or-later */
/* lcdpwm [-t SECONDS] [-r PWM_HZ] [-d BLACK_PERCENT]
 * NUC140 experiment: one-command global pixel override, not LCD power cycling.
 * Holds /dev/lcd; all control commands use the kernel and are restored on kill.
 * SysTick is read for sub-ms timing; no timer/clock settings are changed.
 */
#include "nnnix.h"
#include "../../arch/nuc140/regs.h"

static const unsigned rates[] = {10,20,40,45,60,75,100,150,200,250,333,500,750,1000};

static uint32_t micros(void)
{
    uint32_t a, b, ticks;
    do { a = sys_uptime(); ticks = SYST_CVR; b = sys_uptime(); } while (a != b);
    uint32_t period = SYST_RVR + 1u;
    return a * 1000u + (period - 1u - ticks) * 1000u / period;
}

static uint32_t hold_until(uint32_t deadline)
{
    uint32_t now;
    for (;;) {
        now = micros();
        int32_t left = (int32_t)(deadline - now);
        if (left <= 0) return now;
        if (left > 1500) sys_sleep((unsigned)(left - 500) / 1000u);
    }
}

static void text(uint8_t *frame, int x, int y, const char *s)
{
    for (; *s; ++s, x += 4) {
        unsigned c = (unsigned char)*s;
        if (c < 32 || c > 127) c = '?';
        unsigned glyph = __nn_lib->font3x5[c - 32];
        for (unsigned dx = 0; dx < 3; ++dx)
            for (unsigned dy = 0; dy < 5; ++dy)
                if ((glyph >> (5 * dx + dy)) & 1u)
                    frame[x + dx + ((y + dy) / 8) * 128] |= 1u << ((y + dy) % 8);
    }
}

static int number(const char *s, unsigned max, unsigned *value)
{
    unsigned n = 0;
    if (!*s) return 0;
    for (; *s; ++s) {
        if (*s < '0' || *s > '9') return 0;
        n = n * 10 + (unsigned)(*s - '0');
        if (n > max) return 0;
    }
    *value = n; return 1;
}

static void report(uint32_t start, unsigned count, uint32_t black, uint32_t white)
{
    uint32_t elapsed = sys_uptime() - start, span = elapsed, cycles = count;
    while (cycles > UINT32_MAX / 10000u) { cycles >>= 1; span >>= 1; }
    unsigned tenths = span ? cycles * 10000u / span : 0;
    printf("lcdpwm: %u cycles / %u ms, %u.%u Hz; black %u us, white %u us\n",
           count, elapsed, tenths/10, tenths%10, black, white);
}

int main(int argc, char **argv)
{
    unsigned seconds = 0, hz = 250, duty = 50;
    for (int i = 1; i < argc; ++i) {
        unsigned *v, max;
        if (!strcmp(argv[i], "-r")) { v = &hz; max = 1000; }
        else if (!strcmp(argv[i], "-t")) { v = &seconds; max = 3600; }
        else if (!strcmp(argv[i], "-d")) { v = &duty; max = 100; }
        else goto usage;
        if (++i == argc || !number(argv[i], max, v)) goto usage;
    }
    if (hz < 10) goto usage;
    uint8_t *frame = malloc(1024);
    int input = -1, lcd = -1, e = SYS_ENOMEM;
    if (!frame) goto done;
    input = sys_open("/dev/input", O_RDONLY | O_NONBLOCK);
    if (input < 0) { e = input; goto done; }
    lcd = sys_open("/dev/lcd", O_WRONLY);
    if (lcd < 0) { e = lcd; goto done; }
    e = sys_lcdmode(NN_LCD_NORMAL);
    if (e < 0) goto done;
    uint32_t start = sys_uptime(), window = start, black = 0, white = 0;
    unsigned count = 0, fraction = 0, changed = 1;
    uint32_t next_cycle = 0, white_start = 0;
    int pending_white = 0;
    for (;;) {
        struct nn_input_event events[4];
        int n = sys_read(input, events, sizeof events);
        if (n < 0 && n != SYS_EAGAIN) { e = n; break; }
        for (int i = 0; i < n / (int)sizeof events[0]; ++i) {
            struct nn_input_event *ev = &events[i];
            if (ev->type != NN_INPUT_KEY || !ev->value) continue;
            unsigned key = ev->code;
            if (key == NN_KEY_ESC || key == NN_KEY_ENTER) goto finished;
            if (key == NN_KEY_UP) { duty = duty < 95 ? duty + 5 : 100; changed = 1; }
            if (key == NN_KEY_DOWN) { duty = duty > 5 ? duty - 5 : 0; changed = 1; }
            if (key >= NN_KEY_1 && key < NN_KEY_1 + 4) {
                static const unsigned presets[] = {0,44,56,100};
                duty = presets[key - NN_KEY_1]; changed = 1;
            }
            if (key == NN_KEY_RIGHT) for (unsigned j = 0; j < sizeof rates / sizeof rates[0]; ++j)
                if (rates[j] > hz) { hz = rates[j]; changed = 1; break; }
            if (key == NN_KEY_LEFT) for (unsigned j = sizeof rates / sizeof rates[0]; j--;)
                if (rates[j] < hz) { hz = rates[j]; changed = 1; break; }
        }
        if (nn_interrupted()) { e = SYS_EINTR; break; }
        if (seconds && sys_uptime() - start >= seconds * 1000u) break;
        if (changed) {
            if (pending_white) white += micros() - white_start;
            pending_white = 0;
            if (count) report(window, count, black, white);
            e = sys_lcdmode(NN_LCD_NORMAL);
            if (e < 0) break;
            memset(frame, 0, 1024);
            char title[33]; snprintf(title, sizeof title, "GLOBAL %uHZ BLACK %u%%", hz, duty);
            text(frame, 0, 0, title);
            text(frame, 0, 53, "1:WHITE 2:44% 3:56% 4:BLACK");
            text(frame, 0, 59, "<>:HZ UP/DOWN:DUTY ESC:EXIT");
            e = sys_write(lcd, frame, 1024);
            if (e != 1024) { if (e >= 0) e = SYS_EIO; break; }
            printf("lcdpwm: global %u Hz, black %u%%; arrows:Hz/duty, 1..4:levels, Esc:exit\n", hz, duty);
            window = sys_uptime(); count = fraction = 0; black = white = 0; changed = 0;
            next_cycle = micros();
        }
        if (!duty || duty == 100) {
            e = sys_lcdmode(duty ? NN_LCD_ALL_ON : NN_LCD_NORMAL);
            if (e < 0) break;
            sys_sleep(10);
            continue;
        }
        fraction += 1000000u;
        unsigned period = fraction / hz; fraction %= hz;
        unsigned on = period * duty / 100u;
        /* Input handling belongs inside the white interval, before waiting
         * for the next scheduled edge. Otherwise its cost silently extends
         * every white pulse and biases the requested black duty downward. */
        uint32_t at = hold_until(next_cycle);
        if (pending_white) white += at - white_start;
        pending_white = 0;
        if ((int32_t)(at - next_cycle) > 100) next_cycle = at;
        e = sys_lcdmode(NN_LCD_ALL_ON);
        if (e < 0) break;
        uint32_t end = hold_until(next_cycle + on);
        black += end - at;
        white_start = end;
        e = sys_lcdmode(NN_LCD_NORMAL);
        if (e < 0) break;
        pending_white = 1;
        next_cycle += period;
        ++count;
    }
finished:
    if (pending_white) white += micros() - white_start;
    report(window, count, black, white);
done:
    if (lcd >= 0) {
        int restored = sys_lcdmode(NN_LCD_NORMAL);
        if (e >= 0 && restored < 0) e = restored;
        sys_close(lcd);
    }
    if (input >= 0) sys_close(input);
    free(frame);
    if (e < 0) { printf("lcdpwm: %s\n", errstr(e)); return e == SYS_EINTR ? 130 : 1; }
    return 0;
usage:
    puts("usage: lcdpwm [-t 0..3600] [-r 10..1000] [-d 0..100]");
    return 2;
}
