/* SPDX-License-Identifier: GPL-3.0-or-later */
/* clock: the date and time on the LCD, kept right from the network.
 *   Left/right (keypad 4/6)  the time zone, an hour at a time, saved in /etc/tz
 *   Space (keypad 5)         set the time from the network now
 * It runs /bin/ntpdate when it starts and then every hour; without a network
 * or an answer it tries again soon. Other keys: bin/game.h. */
#include "game.h"
#include "../lib/fmt.h"
#include "../lib/savefile.h"
#include "../lib/stdio.h"
#include "../lib/sys.h"
#include "../lib/time.h"
#include "../lib/tz.h"

#define SERVER "pool.ntp.org"
#define HOUR 3600
#define SET_AFTER 1577836800u          /* 2020: before it, nobody has set the clock */
#define AGAIN_MS (3600u * 1000u)
#define RETRY_MS (60u * 1000u)
#define LINK_MS 3000u                  /* without an address: look again */
#define HELP_MS 5000u

enum { WAITING, SYNCING, SYNCED, FAILED, NO_NETWORK, NOT_SAVED };
static uint8_t state;
static int child;                      /* the running ntpdate, or 0 */
static uint32_t next_sync, synced_at;
static int32_t zone;                   /* seconds */

static void sync_start(void)
{
    struct nn_netcfg n;
    uint32_t now = sys_uptime();
    sys_netcfg(&n, NN_NET_GET);
    if (!(n.link & 1u) || !(n.ip[0] | n.ip[1] | n.ip[2] | n.ip[3])) {
        state = NO_NETWORK;
        next_sync = now + LINK_MS;
        return;
    }
    char *argv[] = { "ntpdate", SERVER, 0 };
    int null = sys_open("/dev/null", O_WRONLY);
    struct nn_exec e = { "/bin/ntpdate", argv, 2, -1, null };
    child = null < 0 ? null : sys_exec(&e);
    if (null >= 0) sys_close(null);
    state = SYNCING;
    if (child <= 0) { child = 0; state = FAILED; next_sync = now + RETRY_MS; }
}

static void sync_poll(void)
{
    if (child) {
        int status = 1, r = sys_wait(child, &status, 0);
        if (!r || r == SYS_EINTR) return;
        child = 0;
        state = r > 0 && !status ? SYNCED : FAILED;
        synced_at = sys_uptime();
        next_sync = synced_at + (state == SYNCED ? AGAIN_MS : RETRY_MS);
    } else if ((int32_t)(sys_uptime() - next_sync) >= 0) sync_start();
}

static void zone_text(char *s, unsigned size)
{
    unsigned a = (unsigned)(zone < 0 ? -zone : zone) / 60u;
    nn_snprintf(s, size, "%c%02u:%02u", zone < 0 ? '-' : '+', a / 60u, a % 60u);
}

static void zone_move(int hours)
{
    int32_t z = zone + hours * HOUR;
    if (z < -12 * HOUR || z > 14 * HOUR) return;
    zone = z;
    char text[8], temp[NN_PATH_MAX];
    zone_text(text, sizeof text);
    text[6] = '\n';
    int fd = nn_save_open("/etc/tz", temp);
    if (fd >= 0) fd = nn_save_finish(fd, "/etc/tz", temp, sys_write(fd, text, 7) == 7 ? 0 : SYS_EIO);
    if (fd < 0) state = NOT_SAVED;
}

/* A seven-segment digit; 10 is a dash. */
static void digit(int x, int y, int w, int h, int t, unsigned d)
{
    static const uint8_t segments[] = { 0x3f, 0x06, 0x5b, 0x4f, 0x66, 0x6d, 0x7d, 0x07, 0x7f, 0x6f, 0x40 };
    unsigned s = segments[d];
    int half = (h + t) / 2;
    if (s & 1) game_fill(x, y, w, t, 1);
    if (s & 2) game_fill(x + w - t, y, t, half, 1);
    if (s & 4) game_fill(x + w - t, y + h - half, t, half, 1);
    if (s & 8) game_fill(x, y + h - t, w, t, 1);
    if (s & 16) game_fill(x, y + h - half, t, half, 1);
    if (s & 32) game_fill(x, y, t, half, 1);
    if (s & 64) game_fill(x, y + (h - t) / 2, w, t, 1);
}

static void draw(uint32_t utc, int help)
{
    static const char days[] = "SUN\0MON\0TUE\0WED\0THU\0FRI\0SAT";
    static const char *const states[] = { "NOT SYNCED", "SYNCING...", 0, "SYNC FAILED", "NO NETWORK", "ZONE NOT SAVED" };
    char s[24], z[8];
    struct nn_tm t;
    int set = utc >= SET_AFTER;
    game_clear();
    nn_gmtime(utc + (uint32_t)zone, &t);
    if (set) {
        nn_snprintf(s, sizeof s, "%04u-%02u-%02u  %s", (unsigned)t.year, (unsigned)t.mon, (unsigned)t.mday, days + t.wday * 4);
        game_big(-1, 1, s);
    } else game_big(-1, 1, "TIME NOT SET");
    static const uint8_t left[] = { 1, 24, 55, 78 };
    unsigned v[] = { t.hour / 10u, t.hour % 10u, t.min / 10u, t.min % 10u };
    for (int i = 0; i < 4; ++i) digit(left[i], 13, 20, 35, 4, set ? v[i] : 10);
    game_fill(48, 22, 4, 4, 1);
    game_fill(48, 35, 4, 4, 1);
    digit(103, 31, 11, 17, 2, set ? t.sec / 10u : 10);
    digit(117, 31, 11, 17, 2, set ? t.sec % 10u : 10);
    if (set) game_fill(1, 51, 2 * t.sec + 2, 2, 1);          /* the minute fills up */
    if (help) { game_text(-1, 57, "4/6 ZONE   5 SYNC   1 EXIT"); return; }
    zone_text(z, sizeof z);
    nn_snprintf(s, sizeof s, "UTC%s", z);
    game_text(1, 57, s);
    const char *w = states[state];
    if (!w) {
        nn_snprintf(s, sizeof s, "SYNCED %uM AGO", (unsigned)((sys_uptime() - synced_at) / 60000u));
        w = s;
    }
    game_text(128 - 4 * (int)strlen(w), 57, w);
}

int cmd_clock(int argc, char **argv)
{
    (void)argc; (void)argv;
    if (game_open("clock")) return 1;
    zone = tz_offset();
    uint32_t start = sys_uptime(), shown = 0;
    int last = -1;
    next_sync = start;
    for (;;) {
        game_poll();
        unsigned k = game_pressed();
        if (k & GAME_QUIT) break;
        if (k & GAME_LEFT) zone_move(-1);
        if (k & GAME_RIGHT) zone_move(1);
        if (k & GAME_A) next_sync = sys_uptime();
        sync_poll();
        uint32_t utc = sys_time(), now = sys_uptime();
        int help = now - start < HELP_MS && !k;
        if (k) start = now - HELP_MS;                       /* the keys are known: show what they did */
        int look = state * 2 + help;
        if (k || utc != shown || look != last) {
            draw(utc, help);
            shown = utc;
            last = look;
            game_show_until(now + 50u);
        } else game_wait_until(now + 50u);
    }
    game_close();
    if (child) {
        sys_kill(child);
        while (sys_wait(child, 0, NN_FOREVER) == SYS_EINTR) { }
    }
    return 0;
}
