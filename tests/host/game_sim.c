/* SPDX-License-Identifier: GPL-3.0-or-later */
/* A game of bin/ on the host: its system calls answered here on a clock of
 * its own (sleeps take no real time), the keys pressed from a script, and the
 * LCD saved as PBM pictures when the script asks.
 *
 *   game_sim [-o DIR] STEP... [-- ARG...]   (built per game: build/host/sim_tetris ...)
 *   STEP: MS:KEY    press KEY at MS ms, release it 60 ms later
 *         MS:+KEY   press only        MS:-KEY  release
 *         MS:shot   save the screen as DIR/MS.pbm (DIR: the current one)
 *         MS:dy=N   move the mouse N counts down (up when negative, -127..127)
 *         MS:knob=N the knob (ADC7) at N, 0-4095
 *   KEY: up down left right space enter esc minus equal bs tab pgdn f2, a letter or digit (it
 *        types itself), pad1 ... pad9, mouse (the left button)
 * ARGs go to the game after its name; it may open host files (one at a time)
 * and directories to read them, and allocate memory (built -no-pie, so the
 * pointers fit the 32 bits sys_alloc passes them through).
 * /dev/audio takes samples into DIR/audio.u8, each stamped with the clock:
 * DIR/audio.txt lists "MS BYTES" per write. /dev/tone's words go to
 * DIR/tone.txt as "MS CENTIHERTZ", "MS volume V", "MS wave W" and "MS close".
 * The game's output goes to stdout, then "sim: ended at MS ms". It must end
 * by the script's last step + 60 s (a script that does not end it fails). */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
#include "../../lib/nnlib.h"
#include "../../lib/sys.h"
#include "../../drivers/font3x5.h"
#include "../../drivers/font5x7.h"

int GAME(int argc, char **argv);

static const struct nn_lib lib = { .magic = NN_LIB_MAGIC, .version = NN_LIB_VERSION, .size = sizeof lib,
                                   .font3x5 = font3x5, .font5x7 = font5x7 };
const struct nn_lib *__nn_lib = &lib;
const char *errstr(int e) { (void)e; return "error"; }

#define FD_INPUT 10
#define FD_LCD 11
#define FD_AUDIO 12
#define FD_FILE 13
#define FD_TONE 14
#define FD_DIR 15
#define STEPS 512

static struct step { uint32_t at; uint8_t type, code, down, shot; int8_t dy; char ch; uint16_t knob; } steps[STEPS];
static DIR *dirp;
static FILE *file, *audio, *audio_log, *tone;
static int nsteps, next_step;
static uint32_t now, limit;
static uint8_t frame[1024];
static const char *dir = ".";

static void shot(uint32_t at)
{
    char path[512];
    snprintf(path, sizeof path, "%s/%06u.pbm", dir, (unsigned)at);
    FILE *f = fopen(path, "wb");
    if (!f) { perror(path); exit(2); }
    fprintf(f, "P1\n128 64\n");
    for (int y = 0; y < 64; ++y) {
        for (int x = 0; x < 128; ++x) fputc('0' + (frame[x + 128 * (y / 8)] >> (y % 8) & 1), f);
        fputc('\n', f);
    }
    fclose(f);
}

/* Steps that are due: screenshots now (the picture last shown); key events
 * are taken by reads. */
static void advance(uint32_t ms)
{
    now += ms ? ms : 1u;
    while (next_step < nsteps && steps[next_step].shot && steps[next_step].at <= now) shot(steps[next_step++].at);
    if (now > limit) { printf("sim: still running at %u ms\n", (unsigned)now); exit(1); }
}

intptr_t host_syscall(int n, intptr_t a, intptr_t b, intptr_t c)
{
    switch (n) {
    case SYS_UPTIME: return (intptr_t)now;
    case SYS_SLEEP: advance((uint32_t)a); return 0;
    case SYS_OPEN: {
        char path[512];
        if (!strcmp((const char *)a, "/dev/input")) return FD_INPUT;
        if (!strcmp((const char *)a, "/dev/lcd")) return FD_LCD;
        if (!strcmp((const char *)a, "/dev/audio")) {
            if (audio) return SYS_EBUSY;
            snprintf(path, sizeof path, "%s/audio.u8", dir);
            audio = fopen(path, "ab");
            snprintf(path, sizeof path, "%s/audio.txt", dir);
            audio_log = fopen(path, "a");
            if (!audio || !audio_log) { perror(path); exit(2); }
            return FD_AUDIO;
        }
        if (!strcmp((const char *)a, "/dev/tone")) {
            if (tone) return SYS_EBUSY;
            snprintf(path, sizeof path, "%s/tone.txt", dir);
            tone = fopen(path, "a");
            if (!tone) { perror(path); exit(2); }
            return FD_TONE;
        }
        if (!strncmp((const char *)a, "/dev/", 5)) return SYS_ENOENT;
        struct stat st;
        if (!stat((const char *)a, &st) && S_ISDIR(st.st_mode)) {
            if (dirp) return SYS_EMFILE;
            dirp = opendir((const char *)a);
            return dirp ? FD_DIR : SYS_ENOENT;
        }
        if (b & O_DIRECTORY) return SYS_ENOTDIR;
        if (file) return SYS_EMFILE;
        file = fopen((const char *)a, "rb");
        return file ? FD_FILE : SYS_ENOENT;
    }
    case SYS_READDIR: {
        struct dirent *de;
        if (a != FD_DIR || !dirp) return SYS_EBADF;
        do de = readdir(dirp); while (de && (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")));
        if (!de) return 0;
        struct nn_dirent *d = (struct nn_dirent *)b;
        size_t len = strnlen(de->d_name, sizeof d->name - 1);
        memcpy(d->name, de->d_name, len);
        d->name[len] = 0;
        d->type = de->d_type == DT_DIR ? NN_TYPE_DIR : NN_TYPE_FILE;
        d->size = 0;
        return 1;
    }
    case SYS_STAT: {
        struct stat st;
        if (stat((const char *)a, &st)) return SYS_ENOENT;
        ((struct nn_stat *)b)->type = S_ISDIR(st.st_mode) ? NN_TYPE_DIR : NN_TYPE_FILE;
        ((struct nn_stat *)b)->size = (uint32_t)st.st_size;
        return 0;
    }
    case SYS_GETCWD:
        return getcwd((char *)a, (size_t)b) ? (intptr_t)strlen((char *)a) : SYS_EINVAL;
    case SYS_ALLOC: {
        void *p = malloc((size_t)a);
        if ((uintptr_t)p > 0xffffffffu) { printf("sim: an allocation above 4 GiB\n"); exit(2); }
        return (intptr_t)p;
    }
    case SYS_FREE: free((void *)a); return 0;
    case SYS_CLOSE:
        if (a == FD_FILE && file) { fclose(file); file = 0; }
        if (a == FD_DIR && dirp) { closedir(dirp); dirp = 0; }
        if (a == FD_AUDIO && audio) { fclose(audio); fclose(audio_log); audio = audio_log = 0; }
        if (a == FD_TONE && tone) { fprintf(tone, "%u close\n", (unsigned)now); fclose(tone); tone = 0; }
        return 0;
    case SYS_LSEEK:
        if (a != FD_FILE || !file || fseek(file, (long)b, (int)c)) return SYS_EINVAL;
        return (intptr_t)ftell(file);
    case SYS_WRITE:
        if (a == FD_LCD) { memcpy(frame, (const void *)b, c < 1024 ? (size_t)c : 1024u); return c; }
        if (a == FD_TONE && tone) {
            if (c % 4) return SYS_EINVAL;
            for (intptr_t i = 0; i < c; i += 4) {
                const uint8_t *w = (const uint8_t *)b + i;
                uint32_t f = w[0] | (uint32_t)w[1] << 8 | (uint32_t)w[2] << 16 | (uint32_t)w[3] << 24;
                if (f == NN_TONE_VOLUME(f & 0xffffu) && (f & 0xffffu) <= 100u) {
                    fprintf(tone, "%u volume %u\n", (unsigned)now, (unsigned)(f & 0xffffu));
                    continue;
                }
                if (f == NN_TONE_WAVE(f & 0xffffu) && (f & 0xffffu) < NN_WAVES) {
                    fprintf(tone, "%u wave %u\n", (unsigned)now, (unsigned)(f & 0xffffu));
                    continue;
                }
                if (f && (f < 9600u || f > 2000000u)) return SYS_EINVAL;
                fprintf(tone, "%u %u\n", (unsigned)now, (unsigned)f);
            }
            return c;
        }
        if (a == FD_AUDIO && audio) {
            fwrite((const void *)b, 1, (size_t)c, audio);
            fprintf(audio_log, "%u %d\n", (unsigned)now, (int)c);
            return c;
        }
        fwrite((const void *)b, 1, (size_t)c, stdout);
        return c;
    case SYS_READ: {
        if (a == FD_FILE && file) return (intptr_t)fread((void *)b, 1, (size_t)c, file);
        if (a != FD_INPUT) return 0;
        struct nn_input_event *e = (struct nn_input_event *)b;
        int got = 0;
        while (got < c / 8 && next_step < nsteps && steps[next_step].at <= now) {
            struct step *s = &steps[next_step++];
            if (s->shot) { shot(s->at); continue; }
            if (s->type == NN_INPUT_KNOB) {
                e[got++] = (struct nn_input_event){ NN_INPUT_KNOB, 7, (uint8_t)s->knob, (char)(s->knob >> 8), 0, 0,
                                                    (uint16_t)s->at };
                continue;
            }
            if (s->type == NN_INPUT_MOUSE) {
                static uint8_t buttons;
                if (s->code) buttons = s->down ? (uint8_t)(buttons | s->code) : (uint8_t)(buttons & ~s->code);
                e[got++] = (struct nn_input_event){ NN_INPUT_MOUSE, buttons, 0, 0, 0, s->dy, (uint16_t)s->at };
                continue;
            }
            e[got++] = (struct nn_input_event){ s->type, s->code, s->down, s->down ? s->ch : 0, 0, 0, (uint16_t)s->at };
        }
        return got ? got * 8 : SYS_EAGAIN;
    }
    default:
        printf("sim: system call %d not simulated\n", n);
        exit(2);
    }
}

static int add_dy(uint32_t at, int type, int code, int down, int is_shot, int dy)
{
    if (nsteps == STEPS) return -1;
    int i = nsteps++;
    while (i > 0 && steps[i - 1].at > at) { steps[i] = steps[i - 1]; --i; }   /* in time order, stable */
    char ch = 0;                     /* the character a letter or digit key types */
    if (type == NN_INPUT_KEY && code >= NN_KEY_A && code < NN_KEY_1) ch = (char)('a' + code - NN_KEY_A);
    if (type == NN_INPUT_KEY && code >= NN_KEY_1 && code < NN_KEY_ENTER) ch = code == NN_KEY_1 + 9 ? '0' : (char)('1' + code - NN_KEY_1);
    steps[i] = (struct step){ at, (uint8_t)type, (uint8_t)code, (uint8_t)down, (uint8_t)is_shot, (int8_t)dy, ch, 0 };
    return 0;
}

static int add(uint32_t at, int type, int code, int down, int is_shot) { return add_dy(at, type, code, down, is_shot, 0); }

static int key(const char *name, int *type, int *code)
{
    static const struct { const char *name; int code; } keys[] = {
        { "up", NN_KEY_UP }, { "down", NN_KEY_DOWN }, { "left", NN_KEY_LEFT }, { "right", NN_KEY_RIGHT },
        { "space", NN_KEY_SPACE }, { "enter", NN_KEY_ENTER }, { "esc", NN_KEY_ESC },
        { "minus", 0x2d }, { "equal", 0x2e }, { "bs", NN_KEY_BACKSPACE }, { "tab", NN_KEY_TAB }, { "pgdn", 0x4e },
        { "f2", NN_KEY_F1 + 1 },
    };
    if (name[0] && !name[1] && ((name[0] >= 'a' && name[0] <= 'z') || (name[0] >= '0' && name[0] <= '9'))) {
        *type = NN_INPUT_KEY;
        *code = name[0] >= 'a' ? NN_KEY_A + name[0] - 'a' : name[0] == '0' ? NN_KEY_1 + 9 : NN_KEY_1 + name[0] - '1';
        return 0;
    }
    if (!strcmp(name, "mouse")) { *type = NN_INPUT_MOUSE; *code = NN_MOUSE_LEFT; return 0; }
    if (!strncmp(name, "pad", 3) && name[3] >= '1' && name[3] <= '9' && !name[4]) {
        *type = NN_INPUT_PAD;
        *code = name[3] - '0';
        return 0;
    }
    for (size_t i = 0; i < sizeof keys / sizeof keys[0]; ++i)
        if (!strcmp(name, keys[i].name)) { *type = NN_INPUT_KEY; *code = keys[i].code; return 0; }
    return -1;
}

int main(int argc, char **argv)
{
    int i = 1, game_args = argc;
    if (argc > 2 && !strcmp(argv[1], "-o")) { dir = argv[2]; i = 3; }
    for (; i < argc; ++i) {
        if (!strcmp(argv[i], "--")) { game_args = i + 1; break; }
        char *colon = strchr(argv[i], ':'), *name = colon ? colon + 1 : 0;
        int type, code, ok = colon != 0;
        uint32_t at = (uint32_t)strtoul(argv[i], 0, 10);
        if (ok && !strcmp(name, "shot")) ok = !add(at, 0, 0, 0, 1);
        else if (ok && !strncmp(name, "knob=", 5)) {
            long v = strtol(name + 5, 0, 10);
            ok = v >= 0 && v <= 4095 && !add(at, NN_INPUT_KNOB, 0, 0, 0);
            if (ok) for (int j = nsteps - 1; j >= 0; --j)
                if (steps[j].at == at && steps[j].type == NN_INPUT_KNOB && !steps[j].knob) { steps[j].knob = (uint16_t)v; break; }
        }
        else if (ok && !strncmp(name, "dy=", 3)) {
            long dy = strtol(name + 3, 0, 10);
            ok = dy >= -127 && dy <= 127 && !add_dy(at, NN_INPUT_MOUSE, 0, 0, 0, (int)dy);
        }
        else if (ok && (*name == '+' || *name == '-')) ok = !key(name + 1, &type, &code) && !add(at, type, code, *name == '+', 0);
        else if (ok) ok = !key(name, &type, &code) && !add(at, type, code, 1, 0) && !add(at + 60, type, code, 0, 0);
        if (!ok) { fprintf(stderr, "game_sim: bad step %s\n", argv[i]); return 2; }
        if (at + 60000u > limit) limit = at + 60000u;
    }
    if (!limit) limit = 60000u;
    char *args[32] = { "game" };
    int n = 1;
    for (i = game_args; i < argc && n < 31; ++i) args[n++] = argv[i];
    args[n] = 0;
    int rc = GAME(n, args);
    printf("sim: ended at %u ms\n", (unsigned)now);
    return rc;
}
