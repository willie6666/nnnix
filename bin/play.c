/* SPDX-License-Identifier: GPL-3.0-or-later */
/* play: show an NNV picture or video (lib/nnv.h) on the LCD.
 *   play [-l] [-w] [-s] [-v] [FILE]
 *   without FILE (or with -), standard input: a pipe or a redirection, such
 *       as `nc -l 1234 | play` with the file sent to port 1234
 *   -l  loop until Ctrl-C (also when the file has its loop flag; not for
 *       standard input, which cannot go back)
 *   -w  wait for Enter after the last frame (always for a picture)
 *   -s  sound: play the file's sound on the buzzer (/dev/adpcm, which decodes
 *       it as it plays). Off unless asked for: the buzzer gets the rhythm
 *       across but little of the pitch. A buzzer track (tools/nnvtone.py) goes
 *       up by whole octaves to where the buzzer sounds in tune, evened out
 *   -v  at the end, print the frame count, the time taken, late and skipped frames
 * A video whose header gives no time per frame is a live stream (tools/
 * nnscreen.py): each frame shows as soon as it has come.
 * The console text comes back when play ends. Make files with tools/mknnv.py.
 *
 * A program in /bin: its code runs from APROM, so playing takes about 2.3 KiB
 * of RAM, its task's stack and the state below, all in one block allocated
 * per run. */
#include "buzzer.h"
#include "../user/cmds.h"
#include "../lib/stdio.h"
#include "../lib/string.h"
#include "../lib/sys.h"
#include "../lib/nnv.h"
#include "nngray4.h"

#define AUDIO_RATE 8000u                 /* what /dev/adpcm plays */
#define DEVICE_IO (-3)
enum { SOUND_OFF, SOUND_ON, SOUND_AUTO };
#define SKIP_MAX 3                       /* frames in a row not drawn to catch up: the picture still moves */
#define CUT_SHORT (-2)                   /* fewer frames than the header says */

#define BUF_FILE 512u                    /* each fsd read, which waits its turn behind other jobs, brings more */
#define BUF_PIPE 128u                    /* a pipe never holds more (fs/pipe.c): RAM for the sound instead */

struct player {
    uint8_t *lo, *hi;                    /* hi is NULL for monochrome */
    uint32_t have, at, size;             /* size: of buf */
    int fd, snd;
    uint32_t pitch, last_pitch;          /* direct tone in centihertz, 0 rests */
    int tone;
    uint8_t octaves, volume, level;      /* the tones go up by octaves; the volume asked for and the one set */
    uint8_t buf[];
};

/* Make sure the read buffer holds something: 0, or -1 at the end of the file. */
static int fill(struct player *p)
{
    if (p->at < p->have) return 0;
    int r = sys_read(p->fd, p->buf, p->size);
    if (r <= 0) return -1;
    p->have = (uint32_t)r;
    p->at = 0;
    return 0;
}

/* Up to n bytes of the file; fewer only at its end. */
static int get(struct player *p, uint8_t *dst, uint32_t n)
{
    uint32_t got = 0;
    while (got < n) {
        if (p->at == p->have) {
            int r = sys_read(p->fd, p->buf, p->size);
            if (r <= 0) return got ? (int)got : r;
            p->have = (uint32_t)r;
            p->at = 0;
        }
        uint32_t k = p->have - p->at < n - got ? p->have - p->at : n - got;
        memcpy(dst + got, p->buf + p->at, k);
        p->at += k;
        got += k;
    }
    return (int)got;
}

/* Feed a delta record of len bytes straight from the read buffer. */
static int delta(struct player *p, uint32_t len)
{
    struct nnv_dec d;
    nnv_start(&d);
    while (len) {
        if (fill(p)) return -1;
        uint32_t k = p->have - p->at < len ? p->have - p->at : len;
        if (nnv_feed_planes(&d, p->lo, p->hi, p->buf + p->at, k)) return -1;
        p->at += k;
        len -= k;
    }
    return nnv_end(&d);
}

static int skip(struct player *p, uint32_t len)
{
    while (len) {
        if (fill(p)) return -1;
        uint32_t k = p->have - p->at < len ? p->have - p->at : len;
        p->at += k;
        len -= k;
    }
    return 0;
}

/* Hand a sound record to /dev/adpcm, which decodes it as it plays (or skip
 * it when there is no sound). */
static int audio(struct player *p, const uint8_t rec[NNV_RECORD], uint32_t len)
{
    uint8_t h[NNV_RECORD + 3];                       /* the record's header and its decoder state */
    struct nnv_adpcm a;
    memcpy(h, rec, NNV_RECORD);
    if (len < 3 || get(p, h + NNV_RECORD, 3) != 3 || nnv_adpcm_start(&a, h + NNV_RECORD)) return -1;
    len -= 3;
    if (p->snd < 0) return skip(p, len);
    if (sys_write(p->snd, h, sizeof h) != (int)sizeof h) return DEVICE_IO;
    while (len) {
        if (fill(p)) return -1;
        uint32_t k = p->have - p->at < len ? p->have - p->at : len;
        if (sys_write(p->snd, p->buf + p->at, k) != (int)k) return DEVICE_IO;
        p->at += k;
        len -= k;
    }
    return 0;
}

/* The next frame into `frame`: 1, 0 at the end of the file, -1 if damaged. */
static int next_frame(struct player *p)
{
    for (;;) {
        uint8_t rec[NNV_RECORD];
        int r = get(p, rec, NNV_RECORD);
        if (r == 0) return 0;
        if (r != NNV_RECORD) return -1;
        uint32_t len = nnv_u16(rec + 1);
        if (rec[0] == NNV_RAW) {
            if (len != (p->hi ? NNV_GRAY_FRAME : NNV_FRAME) ||
                get(p, p->lo, NNV_FRAME) != NNV_FRAME ||
                (p->hi && get(p, p->hi, NNV_FRAME) != NNV_FRAME)) return -1;
            return 1;
        }
        if (rec[0] == NNV_DELTA) return delta(p, len) ? -1 : 1;
        if (rec[0] == NNV_TONE && p->tone) {
            uint8_t f[4];
            if (len != sizeof f || get(p, f, sizeof f) != sizeof f) return -1;
            p->pitch = nnv_u16(f) | (uint32_t)nnv_u16(f + 2) << 16;
            if (p->pitch && (p->pitch < 9600u || p->pitch > 2000000u)) return -1;
            continue;
        }
        r = rec[0] == NNV_AUDIO && !p->tone ? audio(p, rec, len) : skip(p, len);
        if (r) return r;
    }
}

/* Enter on the terminal: fd 0, or /dev/tty while fd 0 brings the file. */
static void wait_enter(int from_stdin)
{
    char line[32];                                   /* the terminal hands over whole lines */
    int fd = from_stdin ? sys_open("/dev/tty", O_RDONLY) : 0;
    if (fd >= 0 && (from_stdin || sys_isatty(fd) == 1)) (void)sys_read(fd, line, sizeof line);
    if (from_stdin && fd >= 0) sys_close(fd);
}

static int tone_write(int fd, uint32_t w)
{
    uint8_t b[4] = { (uint8_t)w, (uint8_t)(w >> 8), (uint8_t)(w >> 16), (uint8_t)(w >> 24) };
    return sys_write(fd, b, sizeof b) == sizeof b ? 0 : DEVICE_IO;
}

/* The frequency to sound for the file's: octaves up, but not past the top. */
static uint32_t buzzer_pitch(const struct player *p)
{
    uint32_t f = p->pitch << p->octaves;               /* at most 20 kHz * 8: fits */
    while (f > BUZZER_TOP && f > p->pitch) f >>= 1;
    return f;
}

static int set_level(struct player *p, uint32_t f)
{
    unsigned v = f ? buzzer_level(f, p->volume) : p->volume;
    if (v == p->level) return 0;
    p->level = (uint8_t)v;
    return tone_write(p->snd, NN_TONE_VOLUME(v));
}

/* Low notes seem out of tune on this buzzer (buzzer.h): the whole melody goes
 * up by as many octaves, 3 at most, as keep the highest note of the file's
 * first LOOK_AHEAD bytes below BUZZER_TOP. A pipe cannot be read twice: 1. */
#define LOOK_AHEAD 65536u
static int choose_octaves(struct player *p)
{
    uint32_t top = 0, seen = 0;
    p->octaves = 1;
    if (sys_lseek(p->fd, NNV_HEADER, SEEK_SET) < 0) return 0;
    p->have = p->at = 0;
    while (seen < LOOK_AHEAD) {
        uint8_t rec[NNV_RECORD], f[4];
        if (get(p, rec, NNV_RECORD) != NNV_RECORD) break;
        uint32_t len = nnv_u16(rec + 1);
        seen += NNV_RECORD + len;
        if (rec[0] == NNV_TONE && len == sizeof f) {
            if (get(p, f, sizeof f) != sizeof f) break;
            uint32_t v = nnv_u16(f) | (uint32_t)nnv_u16(f + 2) << 16;
            if (v > top && v <= 2000000u) top = v;
        } else if (skip(p, len)) break;
    }
    if (top) for (p->octaves = 0; p->octaves < 3 && top << (p->octaves + 1) <= BUZZER_TOP; ) ++p->octaves;
    p->have = p->at = 0;
    return sys_lseek(p->fd, NNV_HEADER, SEEK_SET) < 0 ? -1 : 0;
}

static int update_tone(struct player *p)
{
    if (!p->tone || p->snd < 0 || p->pitch == p->last_pitch) return 0;
    uint32_t f = buzzer_pitch(p);
    int r = f ? set_level(p, f) : 0;
    if (!r) r = tone_write(p->snd, f);
    if (!r) p->last_pitch = p->pitch;
    return r;
}

static void close_sound(struct player *p)
{
    if (p->snd >= 0) sys_close(p->snd);
    p->snd = -1;
}

static void volume_knob(struct player *p, const struct nn_input_event *ev)
{
    if (p && ev->type == NN_INPUT_KNOB && p->snd >= 0) {
        if (p->tone) {
            p->volume = (uint8_t)((NN_KNOB_POSITION(ev) * 100u + 2047u) / 4095u);
            (void)set_level(p, p->last_pitch ? buzzer_pitch(p) : 0);
            return;
        }
        /* Round ADC 0..4095 to Q8. Both endpoints are reachable. */
        unsigned gain = (NN_KNOB_POSITION(ev) + 8u) >> 4;
        sys_audiogain(p->snd, gain);   /* older kernels leave normal full volume */
    }
}

static int still_done(int fd, struct player *p)
{
    struct nn_input_event ev;
    while (sys_read(fd, &ev, sizeof ev) == sizeof ev) {
        volume_knob(p, &ev);
        if ((ev.type == NN_INPUT_MOUSE && (ev.code & (NN_MOUSE_LEFT | NN_MOUSE_RIGHT))) ||
            (ev.value && ((ev.type == NN_INPUT_PAD && (ev.code == 5 || ev.code == 1)) ||
                          (ev.type == NN_INPUT_KEY && (ev.code == NN_KEY_ENTER || ev.code == NN_KEY_ESC ||
                                                      ev.code == NN_KEY_SPACE))))) return 1;
    }
    return 0;
}

/* The launcher has no TTY. Keep the LCD claimed while waiting for a
 * fresh keypad/USB press, after releasing the movie and audio buffers. */
static void wait_local(void)
{
    int fd = sys_open("/dev/input", O_RDONLY);
    if (fd < 0) { sys_sleep(2500); return; }     /* still readable on low RAM */
    (void)still_done(fd, 0);
    sys_close(fd);
}

static int local_back(int fd, struct player *p, int back)
{
    struct nn_input_event ev;
    while (sys_read(fd, &ev, sizeof ev) == sizeof ev) {
        volume_knob(p, &ev);
        if (back && ((ev.type == NN_INPUT_MOUSE && (ev.code & NN_MOUSE_RIGHT)) ||
            (ev.value && ((ev.type == NN_INPUT_PAD && ev.code == 1) ||
                          (ev.type == NN_INPUT_KEY && ev.code == NN_KEY_ESC))))) return 1;
    }
    return 0;
}

/* Poll Back while a local frame is on screen, including the last frame.
 * The shell/piped player still sleeps straight to its deadline. */
static int wait_frame(uint32_t due, int input, struct player *p, int back)
{
    for (;;) {
        if (input >= 0 && local_back(input, p, back)) return 1;
        int32_t early = (int32_t)(due - sys_uptime());
        if (early <= 0) return 0;
        sys_sleep(input >= 0 && early > 20 ? 20u : (uint32_t)early);
    }
}

/* The display helper takes an opaque frame pointer; the decoded planes
 * need not share one allocation. */
static void video_page(uint8_t *out, const uint8_t *frame, unsigned page, unsigned phase)
{
    const struct player *p = (const struct player *)(const void *)frame;
    const uint8_t (*m)[8] = nngray4_phase_masks[phase];
    const uint8_t *lo = p->lo + page * 128u, *hi = p->hi + page * 128u;
    for (unsigned x = 0; x < 128; ++x) {
        uint8_t l = lo[x], h = hi[x];
        out[x] = (uint8_t)((l & h) | (l & m[0][x & 7]) | (h & m[1][x & 7]));
    }
}

/* Spatial fallback on a display that cannot run the fast scan. Use a
 * single mixed phase, not a threshold, so both mids remain distinguishable. */
__attribute__((noinline)) static int spatial_frame(int lcd, const struct player *frame)
{
    uint8_t row[128];
    if (sys_lseek(lcd, 0, SEEK_SET) < 0) return DEVICE_IO;
    for (unsigned p = 0; p < 8; ++p) {
        video_page(row, (const uint8_t *)frame, p, 0);
        if (sys_write(lcd, row, sizeof row) != (int)sizeof row) return DEVICE_IO;
    }
    return 0;
}

/* A frame always gets all three phases. Do not write another cycle if its
 * midpoint would miss the next video deadline: deadlines stay cumulative. */
__attribute__((noinline)) static int gray_frame(struct nngray4 *g, struct player *frame,
                                                 uint32_t due, int input, int still, int back)
{
    do {
        if (input >= 0 && (still ? still_done(input, frame) : local_back(input, frame, back))) return 1;
        /* The tone follows the first scan of the new frame. Update just
         * before page 0's lead time without delaying the phase schedule. */
        if (!still && frame->tone && frame->snd >= 0 && frame->pitch != frame->last_pitch) {
            nngray4_until(g->next - NNGRAY4_LEAD_US - 500u);
            if (update_tone(frame)) return DEVICE_IO;
        }
        for (unsigned phase = 0; phase < NNGRAY4_PHASES; ++phase)
            if (nngray4_show_pages(g, video_page, (const uint8_t *)frame) < 0) return DEVICE_IO;
    } while ((int32_t)(due - sys_uptime()) > (int32_t)(NNGRAY4_PHASES * NNGRAY4_US / 2000u));
    return 0;
}

static int open_lcd(void)
{
    int fd = sys_open("/dev/lcd", O_WRONLY);
    if (fd < 0) printf("play: /dev/lcd: %s\n", errstr(fd));
    return fd;
}

static int run(struct player *p, const char *path, int loop, int wait, int verbose, int sound,
               int *display, int *hold)
{
    int from_stdin = !strcmp(path, "-");
    p->fd = from_stdin ? 0 : sys_open(path, O_RDONLY);
    if (p->fd < 0) { printf("play: %s: %s\n", path, errstr(p->fd)); return 1; }
    if (from_stdin) path = "standard input";
    uint8_t h[NNV_HEADER];
    struct nnv_info info;
    if (get(p, h, NNV_HEADER) != NNV_HEADER || nnv_parse_header(h, &info)) {
        printf("play: %s: not an NNV file\n", path);
        return 1;
    }
    if (info.flags & NNV_LOOP && !from_stdin) loop = 1;
    int local_still = hold && info.frames == 1 && !from_stdin;
    if (local_still) loop = 0;
    if (info.frames == 1) wait = !local_still;
    int lcd = *display;
    if (lcd < 0) {
        lcd = open_lcd();
        if (lcd < 0) return 1;
        *display = lcd;
    }
    p->lo = sys_alloc(NNV_FRAME);
    if (!p->lo || (info.planes == 2 && !(p->hi = sys_alloc(NNV_FRAME)))) {
        printf("play: not enough memory for the video frame\n");
        return 1;
    }
    memset(p->lo, 0, NNV_FRAME);
    if (p->hi) memset(p->hi, 0, NNV_FRAME);
    struct nngray4 *gray = 0;
    if (info.planes == 2) {
        gray = sys_alloc(sizeof *gray);
        if (gray && nngray4_start(gray, lcd) < 0) { sys_free(gray); gray = 0; }
        if (!gray) printf("play: using spatial grayscale\n");
    }
    p->tone = !!(info.flags & NNV_BUZZER);
    if (sound && p->tone) {
        p->snd = sys_open("/dev/tone", O_WRONLY);
        if (p->snd < 0) printf("play: /dev/tone: %s; playing without sound\n", errstr(p->snd));
        p->volume = p->level = 100;                      /* as /dev/tone opens */
        if (choose_octaves(p)) { printf("play: %s: cannot rewind\n", path); return 1; }
    } else if (sound && info.audio_rate == AUDIO_RATE) {
        p->snd = sys_open("/dev/adpcm", O_WRONLY);
        if (p->snd < 0) printf("play: /dev/adpcm: %s; playing without sound\n", errstr(p->snd));
    } else if (sound == SOUND_ON) {
        if (!info.audio_rate) printf("play: %s has no sound\n", path);
        else printf("play: sound at %u Hz, /dev/adpcm plays %u Hz; playing without sound\n",
                    info.audio_rate, AUDIO_RATE);
    }

    /* Each frame is decoded first (queueing the sound that comes before it),
     * then shown at its time: sound written while waiting keeps playing. */
    int skipped = 0, row = 0;                         /* row: skipped since the last one drawn */
    int shown = 0, late = 0, pass = 0, r;             /* pass: frames since the start or a rewind */
    int live = !info.frame_ms && !info.frame_frac;   /* no time per frame: show each at once */
    int back = hold && !local_still;
    int input = back || p->snd >= 0 ? sys_open("/dev/input", O_RDONLY | O_NONBLOCK) : -1;
    int stopped = 0;
    uint32_t start = sys_uptime(), due = start, frac = 0;
    for (;;) {
        if (input >= 0 && local_back(input, p, back)) { r = 0; stopped = 1; break; }
        r = next_frame(p);
        if (r == 0 && info.frames && pass != info.frames) r = CUT_SHORT;   /* the header knows how many */
        if (r == 0 && loop && shown) {               /* rewind: the first frame starts from blank */
            if (sys_lseek(p->fd, NNV_HEADER, SEEK_SET) < 0) { r = -1; break; }
            p->have = p->at = 0;
            pass = 0;
            p->pitch = 0;
            memset(p->lo, 0, NNV_FRAME);
            if (p->hi) memset(p->hi, 0, NNV_FRAME);
            continue;
        }
        if (r <= 0) break;
        int32_t early = (int32_t)(due - sys_uptime());
        if (!gray && early > 0 && wait_frame(due, input, p, back)) {
            r = 0; stopped = 1; break;
        }
        if (!gray && (r = update_tone(p))) break;
        if (early < 0 && shown && !live) {
            ++late;
            if (early < -500) { due = sys_uptime(); early = 0; }   /* far behind (slow drive): don't race to catch up */
        }
        /* Nearer the next frame's time than its own: only its sound is still of
         * use. Four grays need 32 ms to scan, so a frame drawn late makes the
         * next one later, and the melody with it. The last frame stays up. */
        int behind = shown && !live && early * 2 < -(int32_t)info.frame_ms &&
                     row < SKIP_MAX && (uint32_t)pass + 1 != info.frames;
        frac += info.frame_frac;
        due += info.frame_ms + (frac >> 8);
        frac &= 0xffu;
        if (behind) {
            if ((r = update_tone(p))) break;
            ++skipped;
        } else if (gray) {
            r = gray_frame(gray, p, due, input, 0, back);
            if (r) { if (r > 0) { r = 0; stopped = 1; } break; }
        } else if (info.planes == 2) {
            r = spatial_frame(lcd, p);
            if (r) break;
        } else if (sys_write(lcd, p->lo, NNV_FRAME) != (int)NNV_FRAME) { r = DEVICE_IO; break; }
        row = behind ? row + 1 : 0;
        ++shown;
        ++pass;
    }
    if (r == 0 && !stopped && local_still && gray) {
        /* A tone is latched, not queued like ADPCM. Silence it at the
         * end of the clip, not when the user eventually dismisses it. */
        if (p->tone && p->snd >= 0) {
            /* Leave queued clicks/Enter for still_done(), which does
             * not share the main playback loop's Back-only predicate. */
            (void)wait_frame(due, -1, p, 0);
            close_sound(p);
        }
        int keys = input >= 0 ? input : sys_open("/dev/input", O_RDONLY | O_NONBLOCK);
        uint32_t end = sys_uptime() + 2500u;
        do {
            r = gray_frame(gray, p, sys_uptime(), keys, 1, 0);
        } while (!r && (keys >= 0 || (int32_t)(end - sys_uptime()) > 0));
        if (r > 0) r = 0;
        if (keys >= 0 && keys != input) sys_close(keys);
    }
    int held_gray = local_still && gray;
    if (gray) {
        nngray4_stop(gray);
        sys_free(gray);
        /* The TTY Enter read blocks, so leave a stable spatial picture. */
        if (r == 0 && !stopped && wait) r = spatial_frame(lcd, p);
    }
    int finished = r == 0 && !stopped && !wait_frame(due, input, p, back);
    if (input >= 0) sys_close(input);
    if (p->tone) close_sound(p);
    if (finished && wait) wait_enter(from_stdin);
    uint32_t took = sys_uptime() - start;
    /* The sound first: it plays out what is queued (little by now), before the
     * LCD's text redraw could leave the device running dry. */
    close_sound(p);
    if (r == 0 && local_still && !held_gray) *hold = 1;
    if (verbose) printf("play: %d frames in %u.%03u s, %d late, %d skipped\n", shown, took / 1000u, took % 1000u, late, skipped);
    if (r == CUT_SHORT) { printf("play: %s: cut short: %d of %u frames\n", path, pass, info.frames); return 1; }
    if (r == DEVICE_IO) { printf("play: %s: display or audio write failed\n", path); return 1; }
    if (r < 0) { printf("play: %s: damaged after %d frames\n", path, shown); return 1; }
    return 0;
}

static int play_path(const char *path, int loop, int wait, int verbose, int sound, int local)
{
    int pipe = !strcmp(path, "-") && sys_lseek(0, 0, SEEK_CUR) < 0;   /* not a file redirected in */
    uint32_t size = pipe ? BUF_PIPE : BUF_FILE;
    struct player *p = sys_alloc(sizeof *p + size);
    if (!p && size > BUF_PIPE) {
        size = BUF_PIPE;
        p = sys_alloc(sizeof *p + size);
    }
    int lcd = -1, hold = 0;
    if (!p) {
        /* An idle console can hold gray planes. Claim the LCD first only
         * under memory pressure; the claim waits for those planes to free. */
        lcd = open_lcd();
        if (lcd < 0) return 1;
        p = sys_alloc(sizeof *p + size);
        if (!p) {
            sys_close(lcd);
            printf("play: %s\n", errstr(SYS_ENOMEM));
            return 1;
        }
    }
    memset(p, 0, sizeof *p);
    p->size = size;
    p->fd = p->snd = -1;
    int rc = run(p, path, loop, wait, verbose, sound, &lcd, local ? &hold : 0);
    int e = p->snd >= 0 ? sys_close(p->snd) : 0;
    if (e < 0 && !rc) { printf("play: audio close: %s\n", errstr(e)); rc = 1; }
    if (p->fd > 0) sys_close(p->fd);                 /* not standard input */
    if (p->hi) sys_free(p->hi);
    if (p->lo) sys_free(p->lo);
    sys_free(p);
    if (hold) wait_local();
    if (lcd >= 0) sys_close(lcd);
    return rc;
}

int video_play_file(const char *path) { return play_path(path, 0, 0, 0, SOUND_AUTO, 1); }

int video_browser(void);
int cmd_play(int argc, char **argv)
{
    if (!strcmp(argv[0], "play-browser") || (argc == 2 && !strcmp(argv[1], "--library")))
        return video_browser();
    int local = !strcmp(argv[0], "play-lcd");
    int loop = 0, wait = 0, verbose = 0, sound = local ? SOUND_AUTO : SOUND_OFF;
    const char *path = 0;
    for (int i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "-l")) loop = 1;
        else if (!strcmp(argv[i], "-w")) wait = 1;
        else if (!strcmp(argv[i], "-v")) verbose = 1;
        else if (!strcmp(argv[i], "-s")) sound = SOUND_ON;
        else if ((argv[i][0] != '-' || !strcmp(argv[i], "-")) && !path) path = argv[i];
        else path = 0, argc = 0;
    }
    if (!path && argc && sys_isatty(0) != 1) path = "-";          /* a pipe or a redirection */
    if (!path || (loop && !strcmp(path, "-"))) {
        printf("usage: play [-l] [-w] [-s] [-v] [FILE]   (-l only with a FILE; without one, standard input)\n");
        return 2;
    }
    return play_path(path, loop, wait, verbose, sound, local);
}
