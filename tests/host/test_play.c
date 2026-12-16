/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "check.h"
#include "../../lib/nnv.h"
#include "../../lib/sys.h"
#include <stdlib.h>
#include <string.h>

int cmd_play(int argc, char **argv);
int video_browser(void) { return 42; }

static uint8_t nnv[NNV_HEADER + 2 * (NNV_RECORD + NNV_FRAME)] =
    {'N', 'N', 'V', '1', 128, 0, 64, 0, 1, 0, 0, 0, NNV_LOOP};
static unsigned end, offset, shown, input, alloc, lcd, file, delay, tty, fail_input, reads;

const char *errstr(int n) { (void)n; return "test error"; }

intptr_t host_syscall(int op, intptr_t a, intptr_t b, intptr_t c)
{
    switch (op) {
    case SYS_UPTIME: return delay;
    case SYS_SLEEP: delay += (unsigned)a; return 0;
    case SYS_ISATTY: return tty;
    case SYS_LSEEK: return SYS_EINVAL;   /* stdin may be a pipe */
    case SYS_ALLOC: ++alloc; return (intptr_t)malloc((size_t)a);
    case SYS_FREE: --alloc; free((void *)a); return 0;
    case SYS_OPEN:
        if (!strcmp((const char *)a, "/pic.nnv")) { ++file; return 3; }
        if (!strcmp((const char *)a, "/dev/lcd")) { ++lcd; return 4; }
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
        if (a == 7) return SYS_EAGAIN;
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
    case SYS_WRITE: CHECK_EQ_INT(a, 4); CHECK_EQ_INT(c, NNV_FRAME); ++shown; return c;
    case SYS_CLOSE:
        if (a == 3) --file;
        if (a == 4) --lcd;
        return 0;
    }
    CHECK(0);
    return SYS_EINVAL;
}

static void play(const char *name, const char *path, unsigned count, unsigned claim, unsigned waited)
{
    offset = shown = input = reads = delay = 0;
    nnv[8] = (uint8_t)count;
    nnv[12] = count == 1 && claim ? NNV_LOOP : 0;
    end = NNV_HEADER + count * (NNV_RECORD + NNV_FRAME);
    char *argv[] = {(char *)name, (char *)path, 0};
    CHECK_EQ_INT(cmd_play(2, argv), 0);
    CHECK_EQ_INT(shown, count);
    CHECK_EQ_INT(input, claim);
    CHECK_EQ_INT(reads, waited);
    CHECK_EQ_INT(alloc + lcd + file, 0);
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
    return check_summary("test_play");
}
