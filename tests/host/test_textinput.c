/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "../../bin/game.h"
#include "../../lib/sys.h"
#include "check.h"
#include <string.h>
int cmd_textinput(int argc, char **argv);
static struct nn_input_event events[48];
static unsigned n, pos, written;
static uint32_t now, event_clock;
static char out[128];
static int open_error, write_error;
static void (*watch)(const struct nn_input_event *, unsigned, uint32_t);
int game_open(const char *name) { CHECK(!name); return open_error; }
void game_close(void) {}
int nn_interrupted(void) { return 0; }
void game_watch(void (*fn)(const struct nn_input_event *, unsigned, uint32_t)) { watch = fn; }
void game_poll(void)
{
    if (pos < n) {
        struct nn_input_event *ev = &events[pos++];
        if (ev->type == NN_INPUT_PAD) event_clock += (uint16_t)(ev->ms - event_clock);
        else ev->ms = (uint16_t)event_clock;
        watch(ev, 0, event_clock);
    }
    else watch(&(struct nn_input_event){ .type = NN_INPUT_KEY, .code = NN_KEY_ESC, .value = 1 }, 0, now);
}
void game_clear(void) {}
int game_text(int x, int y, const char *s) { (void)x; (void)y; (void)s; return 0; }
int game_big(int x, int y, const char *s) { return game_text(x, y, s); }
void game_wait_until(uint32_t at) { now = at; }
void game_show_until(uint32_t at) { game_wait_until(at); }
intptr_t host_syscall(int op, intptr_t a, intptr_t b, intptr_t c)
{
    if (op == SYS_UPTIME) return now;
    if (op == SYS_WRITE) {
        CHECK_EQ_INT(a, 1);
        if (write_error) return -1;
        CHECK(written < sizeof out && c > 0);
        out[written++] = *(const char *)b;  /* simulate a partial write */
        return 1;
    }
    return 0;
}
static void pad(unsigned key, unsigned start, unsigned dt)
{
    events[n++] = (struct nn_input_event){ NN_INPUT_PAD, key, 1, 0, 0, 0, (uint16_t)start };
    events[n++] = (struct nn_input_event){ NN_INPUT_PAD, key, 0, 0, 0, 0, (uint16_t)(start + dt) };
}
static void key(unsigned code, char c)
{
    events[n++] = (struct nn_input_event){ .type = NN_INPUT_KEY, .code = code, .value = 1, .ch = c };
}
static void run(int argc, char **argv, int status, const char *want)
{
    CHECK_EQ_INT(cmd_textinput(argc, argv), status);
    CHECK_EQ_INT(written, want ? strlen(want) + 1 : 0);
    if (want) CHECK(!memcmp(out, want, strlen(want) + 1));
    CHECK(!watch);
    n = pos = written = event_clock = 0;
}
int main(void)
{
    char *text[] = {"textinput"};
    pad(2, 65520, 30); pad(2, 65580, 30); pad(1, 65700, 30);
    pad(2, 65800, 30); pad(1, 66900, 30); pad(1, 67400, 600); pad(5, 68100, 20);
    run(1, text, 0, "ba ");
    char *ip[] = {"textinput", "-i", "192.168.1"};
    pad(3, 10, 600); pad(2, 700, 600); key(NN_KEY_ENTER, 0);
    run(3, ip, 0, "192.168.1.0");
    char *num[] = {"textinput", "-n", "9"};
    key(NN_KEY_A, 'a'); key(NN_KEY_BACKSPACE, 0); pad(1, 80, 20);
    pad(2, 180, 600); key(NN_KEY_ENTER, 0);
    run(3, num, 0, "10");
    pad(1, 10, 600); pad(3, 650, 10); pad(2, 700, 10);
    pad(1, 800, 600); pad(3, 1450, 10); pad(2, 1500, 10); key(NN_KEY_ENTER, 0);
    run(1, text, 0, "A2");
    char *bad[] = {"textinput", "-n", "123a"};
    run(3, bad, 2, 0);
    key(NN_KEY_ESC, 0); run(1, text, 1, 0);
    open_error = 1; run(1, text, 2, 0); open_error = 0;
    write_error = 1; key(NN_KEY_ENTER, 0); run(1, text, 2, 0);
    return check_summary("test_textinput");
}
