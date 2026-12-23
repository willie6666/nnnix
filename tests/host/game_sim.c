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
 *         MS:dx=N   move it N counts right (left when negative)
 *         MS:knob=N the knob (ADC7) at N, 0-4095
 *   KEY: up down left right space enter esc minus equal bs tab pgdn f2, a letter or digit (it
 *        types itself), pad1 ... pad9, mouse (the left button), mouse2 (the right)
 * ARGs go to the game after its name; it may open host files (4 at a time)
 * to read, write and create, a directory to read, make and remove and
 * rename files, and allocate memory. The board's /home is DIR/home, /etc/slide
 * DIR/slide.conf (or $NNNIX_SIM_SLIDE_CONF), and with $NNNIX_SIM_ROOT set,
 * the board's other paths are in that folder.
 * /dev/audio takes samples into DIR/audio.u8, each stamped with the clock:
 * DIR/audio.txt lists "MS BYTES" per write. /dev/tone's words go to
 * DIR/tone.txt as "MS CENTIHERTZ", "MS volume V", "MS wave W" and "MS close".
 * One TCP socket is real (vox: build/host/sim_vox ... -- IP PORT NAME): while
 * it is open the clock follows real time, since the other end does not wait,
 * and the bytes received are kept in DIR/net.bin.
 * From $NNNIX_SIM_BOARD ms on, vox reads (60 KB/s at most) and draws about
 * as slowly as on the board.
 * /dev/lcd takes lseek to a page, and lcdmode. SysTick moves on as it is read.
 * The game's output goes to stdout, then "sim: ended at MS ms". It must end
 * by the script's last step + 60 s (a script that does not end it fails). */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dirent.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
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
#define FD_FILE 20                    /* up to FILES open files: 20, 21, ... */
#define FILES 4
#define FD_TONE 14
#define FD_DIR 15
#define FD_SOCK 16
#define STEPS 512

static struct step { uint32_t at; uint8_t type, code, down, shot; int8_t dy; char ch; uint16_t knob; int8_t dx; } steps[STEPS];
static DIR *dirp;
static FILE *files[FILES], *audio, *audio_log, *tone;
#ifdef VOX_INPUT
#include "../../lib/gray4_masks.h"
static FILE *lcd_trace;
static struct nn_lcdscan *lcd_scan;
static uint32_t next_scan;
static unsigned lcd_phase;
static void scan_advance(uint32_t to);
static uint8_t column_file[FILES];
#endif
static int nsteps, next_step;
static uint32_t now, limit;
static int like_board(void)
{
    const char *from = getenv("NNNIX_SIM_BOARD");
    return from && now >= strtoul(from, 0, 10);
}
static uint8_t frame[1024];
static size_t lcd_pos;
static const char *dir = ".";
static int sock = -1;                 /* a real TCP connection; while open, time is real too */

#ifdef SIM_SLIDE_PARENT
extern int cmd_picker(int, char **);
#endif
#ifdef SIM_VOX_SETUP
extern int cmd_textinput(int, char **);
static int editor_status = -1;
#endif
#ifdef SIM_VIDEO_PARENT
static int video_status = -1, input_block;
#endif
static int lcd_open, input_open, edit_child;
static const char *edit_pipe_result;
static size_t edit_pipe_left;
#if defined(SIM_SLIDE_PARENT) || defined(SIM_VOX_SETUP)
static int picker_active, picker_argc, search_child;
static char *picker_argv[13];
static uint8_t result_pipe[128];
static unsigned pipe_used;
#endif

int nn_write_all(int fd, const void *buf, size_t n)
{
    const uint8_t *p = buf;
    for (size_t left = n; left;) {
        int w = sys_write(fd, p, left);
        if (w <= 0) return w < 0 ? w : SYS_EIO;
        p += w;
        left -= (size_t)w;
    }
    return (int)n;
}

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
#ifdef VOX_INPUT
    if (lcd_scan) scan_advance(now);
#endif
    while (next_step < nsteps && steps[next_step].shot && steps[next_step].at <= now) shot(steps[next_step++].at);
    if (now > limit) { printf("sim: still running at %u ms\n", (unsigned)now); exit(1); }
}

#ifdef VOX_INPUT
static void scan_advance(uint32_t to)
{
    while (next_scan <= to * 1000u) {
        unsigned mask = lcd_scan->pages;
        lcd_scan->phase = (uint8_t)lcd_phase;
        if (lcd_trace && mask) fprintf(lcd_trace, "%u irq\n", next_scan / 1000);
        for (unsigned p = 1; p < 7; ++p)
            if ((mask & (1u << p)) && lcd_scan->slot[p - 1] < 7)
                nn_gray4_scan_row(frame + p * 128u, lcd_scan->planes[lcd_scan->slot[p - 1]], lcd_phase, p);
        lcd_phase = (lcd_phase + 1) % NNGRAY4_PHASES;
        next_scan += NNGRAY4_US;
    }
}
#endif

static FILE *fopen_in_dir(const char *name)
{
    char path[512];
    snprintf(path, sizeof path, "%s/%s", dir, name);
    return fopen(path, "wb");
}

/* The board's /home is DIR/home (made when needed), so programs can keep
 * files without touching the Mac's own; other paths are the Mac's. */
static const char *host_path(const char *p, char *buf, size_t size)
{
    if (!strcmp(p, "/etc/vox")) {
        snprintf(buf, size, "%s/vox.conf", dir); /* isolated simulator fixture */
        return buf;
    }
    if (!strcmp(p, "/etc/slide")) {             /* slide's menu: NNNIX_SIM_SLIDE_CONF, or DIR/slide.conf */
        const char *conf = getenv("NNNIX_SIM_SLIDE_CONF");
        if (conf) snprintf(buf, size, "%s", conf);
        else snprintf(buf, size, "%s/slide.conf", dir);
        return buf;
    }
    if (!strcmp(p, "/etc")) return dir;          /* made already */
    const char *root = getenv("NNNIX_SIM_ROOT");    /* the board's other paths in a folder */
    if (root && p[0] == '/' && strncmp(p, "/home/", 6) && strcmp(p, "/home")) {
        snprintf(buf, size, "%s%s", root, p);
        return buf;
    }
    if (!strcmp(p, "/.nnvoxa") || !strncmp(p, "/.nnvoxc", sizeof "/.nnvoxc" - 1) ||
        !strncmp(p, "/.nnvoxd", sizeof "/.nnvoxd" - 1)) {
        snprintf(buf, size, "%s%s", dir, p);
        return buf;
    }
    if (strncmp(p, "/home/", 6) && strcmp(p, "/home")) return p;
    snprintf(buf, size, "%s/home", dir);
    mkdir(buf, 0755);
    snprintf(buf, size, "%s%s", dir, p);
    return buf;
}

#ifdef VOX_INPUT
static FILE *model_file;
static unsigned model_opens, model_reads;
#endif

static FILE *file_of(intptr_t fd) { return fd >= FD_FILE && fd < FD_FILE + FILES ? files[fd - FD_FILE] : 0; }

/* While a connection is open, `now` keeps up with the real clock. */
static uint32_t real_base;
static uint64_t real_start;

static uint64_t real_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000u + (uint64_t)ts.tv_nsec / 1000u;
}

static uint32_t real_ms(void) { return real_base + (uint32_t)((real_us() - real_start) / 1000u); }

/* The registers a program reads directly: SysTick, which counts 1 ms down
 * at 50 MHz and moves 2 us on at each look (so a wait for it ends), and the
 * SPI's, which are never busy. While a connection is open SysTick follows
 * the real clock instead, so a busy wait (vox's gray) does not run the
 * simulated time ahead of the server's. */
static uint32_t sub_us;
#ifdef SIM_CLOCK
/* clock: the board's time starts at $NNNIX_SIM_TIME; ntpdate answers after
 * 300 ms and sets it to $NNNIX_SIM_NTP, or fails without one. */
static uint32_t clock_base, ntp_at;
static int clock_known;
static uint32_t sim_time(void)
{
    if (!clock_known) { const char *t = getenv("NNNIX_SIM_TIME"); clock_base = t ? (uint32_t)strtoul(t, 0, 10) : 0; clock_known = 1; }
    return clock_base + now / 1000u;
}
#endif
#if defined(VOX_INPUT) || defined(SIM_VOX_SETUP)
int nn_interrupted(void) { return 0; }
#endif
volatile uint32_t *host_reg(uint32_t addr);
volatile uint32_t *host_reg(uint32_t addr)
{
    static uint32_t reg;
    reg = 0;
    if (addr == 0xe000e014u) reg = 49999;
    if (addr == 0xe000e018u) {
        if (sock >= 0) {
            uint64_t us = (uint64_t)real_base * 1000u + (real_us() - real_start);
            if (us / 1000u > now) advance((uint32_t)(us / 1000u) - now);
            sub_us = us / 1000u < now ? 999u : (uint32_t)(us % 1000u);
        } else {
            sub_us += 2;
            if (sub_us >= 1000) { sub_us -= 1000; advance(1); }
        }
        reg = 49999 - sub_us * 50;
    }
    return &reg;
}

/* A host filesystem has no removable-media epoch. Model it separately so
 * the UI must pass the guard that preceded confirmation or text entry. */
static uint32_t sim_fs_rev = 1;
static uint32_t sim_media_epoch(const char *path)
{
    if (strncmp(path, "/usb", 4) || (path[4] && path[4] != '/')) return 0;
    const char *swap = getenv("NNNIX_SIM_USB_SWAP_MS");
    return swap && now >= strtoul(swap, 0, 10) ? 2 : 1;
}

static int sim_fileguard(const char *path, struct nn_fileguard *guard, int *dir_guard)
{
    struct stat st;
    char full[512];
    if (stat(host_path(path, full, sizeof full), &st)) return SYS_ENOENT;
    *dir_guard = S_ISDIR(st.st_mode);
    uint32_t tag = 2166136261u;
    for (const char *p = path; *p; ++p) tag = (tag ^ (unsigned char)*p) * 16777619u;
    *guard = (struct nn_fileguard){ .size = (uint32_t)st.st_size, .revision = sim_fs_rev,
                                  .media = sim_media_epoch(path), .path_tag = tag };
    return 0;
}

intptr_t host_syscall(int n, intptr_t a, intptr_t b, intptr_t c)
{
    int create = getenv("NNNIX_SIM_CREATE") != 0;
    if (create || getenv("NNNIX_SIM_EDIT")) {
        if (n == SYS_GETPID) return 18;
        if (n == SYS_PIPE) {
            int *ends = (int *)a;
            ends[0] = 31; ends[1] = 32;
            edit_child = 0;
            edit_pipe_left = 0;
            return 0;
        }
        if (n == SYS_EXEC && (!create || !strcmp(((const struct nn_exec *)a)->path, "/bin/textinput"))) {
            const struct nn_exec *ex = (const struct nn_exec *)a;
            const char *initial = getenv("NNNIX_SIM_EDIT_INITIAL");
            if (lcd_open || input_open || tone) return SYS_EBUSY;
            if (strcmp(ex->path, "/bin/textinput") || ex->fd_out != 32 ||
                (create ? (ex->argc != 5 || strcmp(ex->argv[1], "-m") || strcmp(ex->argv[2], "31") ||
                           strcmp(ex->argv[3], "-l") || (strcmp(ex->argv[4], "New file name") &&
                           strcmp(ex->argv[4], "New folder name"))) :
                          (ex->argc != 7 || strcmp(ex->argv[5], "--") ||
                           (initial && strcmp(ex->argv[6], initial))))) return SYS_EINVAL;
            if (create && getenv("NNNIX_SIM_NO_TEXTINPUT")) return SYS_ENOENT;
            edit_pipe_result = getenv("NNNIX_SIM_EDIT_RESULT");
            if (edit_pipe_result) edit_pipe_left = strlen(edit_pipe_result) + 1;
            edit_child = 1;
            return 44;
        }
        if (n == SYS_WAIT && a == 44 && edit_child) { *(int *)b = !edit_pipe_result; return 44; }
        if (n == SYS_READ && a == 31 && edit_child) {
            size_t nread = (size_t)c < edit_pipe_left ? (size_t)c : edit_pipe_left;
            if (nread) { memcpy((void *)b, edit_pipe_result, nread); edit_pipe_result += nread; edit_pipe_left -= nread; }
            return (intptr_t)nread;
        }
        if (create && (n == SYS_MKDIR || (n == SYS_OPEN && (b & O_CREAT))) &&
            getenv("NNNIX_SIM_CREATE_RO")) return SYS_EROFS;
        if (n == SYS_RENAME && getenv("NNNIX_SIM_EDIT_FAIL_SAVE")) return SYS_EIO;
    }
    if (n == SYS_EXEC) {
        const struct nn_exec *ex = (const struct nn_exec *)a;
        if (getenv("NNNIX_SIM_RECOVERY_PENDING") && !strcmp(ex->path, "/bin/edit") &&
            ex->argc == 2 && !strcmp(ex->argv[1], "--recover")) return SYS_ENOENT;
        if (getenv("NNNIX_SIM_MEDIA") &&
            (!strcmp(ex->path, "/bin/play") || !strcmp(ex->path, "/bin/slide") || !strcmp(ex->path, "/bin/edit"))) {
            if (lcd_open || input_open || tone) return SYS_EBUSY;
            int slide = !strcmp(ex->path, "/bin/slide");
            if (ex->fd_in != -1 || ex->fd_out != -1 || ex->argc != (slide ? 5 : 2) ||
                strcmp(ex->argv[0], slide ? "slide" : ex->path[5] == 'e' ? "edit" : "play-lcd") || !ex->argv[1] || ex->argv[1][0] != '/') return SYS_EINVAL;
            fprintf(stderr, "media %s %s\n", ex->path, ex->argv[1]);
            return 43;
        }
    }
    if (n == SYS_WAIT && a == 43 && getenv("NNNIX_SIM_MEDIA")) { *(int *)b = 0; return 43; }
    switch (n) {
#ifdef SIM_VOX_SETUP
    case SYS_LAUNCH: {
        const struct nn_exec *r = (const struct nn_exec *)a;
        if (lcd_open || input_open || tone || strcmp(r->path, "/bin/vox") ||
            r->argc != 4 || r->fd_in != -1 || r->fd_out != -1) return SYS_EINVAL;
        fprintf(stderr, "launch %s %s %s %s\n", r->path, r->argv[1], r->argv[2], r->argv[3]);
        return 0;
    }
#endif
#ifdef VOX_INPUT
    case SYS_LAUNCH: {                   /* vox without an address: its form takes over */
        const struct nn_exec *r = (const struct nn_exec *)a;
        if (lcd_open || input_open || r->argc != 1 || strcmp(r->argv[0], "voxsetup") ||
            r->fd_in != -1 || r->fd_out != -1) return SYS_EINVAL;
        if (getenv("NNNIX_SIM_NO_LAUNCH")) return SYS_EINVAL;   /* as from a remote shell */
        fprintf(stderr, "launch %s\n", r->path);
        return 0;
    }
#endif
    case SYS_UPTIME:
        if (sock >= 0) {                     /* real time: the server does not wait */
            uint32_t real = real_ms();
            if (real > now) advance(real - now);
        }
        return (intptr_t)now;
    case SYS_SLEEP:
        if (sock >= 0) usleep((useconds_t)a * 1000u);
        advance((uint32_t)a);
        return 0;
    case SYS_SOCKET:
        if (a != NN_SOCK_TCP || sock >= 0) return SYS_EMFILE;
        sock = socket(AF_INET, SOCK_STREAM, 0);
        real_base = now;
        real_start = real_us();
        return sock < 0 ? SYS_EIO : FD_SOCK;
    case SYS_CONNECT: {
        if (getenv("NNNIX_SIM_TCP_STALL")) return 0;
        const struct nn_sockaddr *na = (const struct nn_sockaddr *)b;
        struct sockaddr_in sa = { .sin_family = AF_INET, .sin_port = htons(na->port) };
        memcpy(&sa.sin_addr, na->ip, 4);
        return a == FD_SOCK && !connect(sock, (struct sockaddr *)&sa, sizeof sa) ? 0 : SYS_EIO;
    }
    case SYS_SOCKINFO: {
        struct nn_sockinfo *i = (struct nn_sockinfo *)b;
        int avail = 0;
        char c;
        if (a != FD_SOCK) return SYS_EBADF;
        memset(i, 0, sizeof *i);
        if (getenv("NNNIX_SIM_TCP_STALL")) { i->state = NN_SS_SYNSENT; return 0; }
        ioctl(sock, FIONREAD, &avail);
        /* A byte can arrive between FIONREAD and MSG_PEEK. Only zero is EOF. */
        i->state = avail || recv(sock, &c, 1, MSG_PEEK | MSG_DONTWAIT) != 0 ? NN_SS_ESTABLISHED : NN_SS_CLOSE_WAIT;
        i->rx = (uint16_t)(avail > 2048 ? 2048 : avail);
        i->tx_free = 2048;
        return 0;
    }
    case SYS_NETCFG:
        if (b != NN_NET_GET) return SYS_EINVAL;
        memset((void *)a, 0, sizeof(struct nn_netcfg));
        ((struct nn_netcfg *)a)->link = getenv("NNNIX_SIM_LINK_DOWN") ? 0 : 1;
        ((struct nn_netcfg *)a)->ip[0] = 10;
        return 0;
    case SYS_DUP2: return b;
#ifdef SIM_CLOCK
    case SYS_TIME: return (intptr_t)sim_time();
    case SYS_GETPID: return 18;
    case SYS_KILL: return a == 45 && ntp_at ? 0 : SYS_ESRCH;
    case SYS_EXEC: {
        const struct nn_exec *ex = (const struct nn_exec *)a;
        if (ntp_at || strcmp(ex->path, "/bin/ntpdate") || ex->argc != 2 || ex->fd_out != 18) return SYS_EINVAL;
        fprintf(stderr, "ntpdate %s at %u\n", ex->argv[1], (unsigned)now);
        ntp_at = now + 300;
        return 45;
    }
    case SYS_WAIT: {
        if (a != 45 || !ntp_at) return SYS_ECHILD;
        if (now < ntp_at && (uint32_t)c != NN_FOREVER) return 0;
        const char *t = getenv("NNNIX_SIM_NTP");
        ntp_at = 0;
        if (t) { clock_base = (uint32_t)strtoul(t, 0, 10) - now / 1000u; clock_known = 1; }
        if (b) *(int *)b = !t;
        return 45;
    }
#endif
#ifdef SIM_VIDEO_PARENT
    case SYS_GETPID: return 18;
#endif
    case SYS_OPEN: {
        if (!strcmp((const char *)a, "/dev/seg")) return 17;
        char path[512];
        if (!strcmp((const char *)a, "/dev/input")) {
            if (input_open) return SYS_EBUSY;
            input_open = 1;
#ifdef SIM_VIDEO_PARENT
            input_block = !(b & O_NONBLOCK);
#endif
            return FD_INPUT;
        }
        if (!strcmp((const char *)a, "/dev/lcd")) {
            if (lcd_open) return SYS_EBUSY;
            lcd_open = 1;
            lcd_pos = 0; return FD_LCD;
        }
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
#ifdef SIM_CLOCK
        if (!strcmp((const char *)a, "/dev/null")) return 18;
#endif
        if (!strncmp((const char *)a, "/dev/", 5)) return SYS_ENOENT;
        const char *hp = host_path((const char *)a, path, sizeof path);
        struct stat st;
        int there = !stat(hp, &st);
        if (there && S_ISDIR(st.st_mode)) {
            if (dirp) return SYS_EMFILE;
            dirp = opendir(hp);
            return dirp ? FD_DIR : SYS_ENOENT;
        }
        if (b & O_DIRECTORY) return SYS_ENOTDIR;
        int slot = 0;
        while (slot < FILES && files[slot]) ++slot;
        if (slot == FILES) return SYS_EMFILE;
        if (!there && !(b & O_CREAT)) return SYS_ENOENT;
        if (there && (b & O_EXCL)) return SYS_EEXIST;
        const char *mode = (b & O_ACCMODE) == O_RDONLY ? "rb" : b & O_APPEND ? "ab"
                         : b & O_TRUNC || !there ? ((b & O_ACCMODE) == O_RDWR ? "w+b" : "wb") : "r+b";
        files[slot] = fopen(hp, mode);
#ifdef VOX_INPUT
        column_file[slot] = !strncmp((const char *)a, "/home/.vox-detail/", sizeof "/home/.vox-detail/" - 1) ||
            !strncmp((const char *)a, "/.nnvoxc", sizeof "/.nnvoxc" - 1) || !strcmp((const char *)a, "/.nnvoxa");
#endif
#ifdef VOX_INPUT
        if (files[slot] && !strcmp((const char *)a, "/usr/share/vox/models.vxm")) {
            model_file = files[slot];
            ++model_opens;
        }
#endif
        return files[slot] ? FD_FILE + slot : SYS_ENOENT;
    }
    case SYS_FILEGUARD: {
        if (getenv("NNNIX_SIM_OLD_FS")) return SYS_ENOSYS;
        int is_dir;
        return sim_fileguard((const char *)a, (struct nn_fileguard *)b, &is_dir);
    }
    case SYS_REPLACEFILE: {
        if (getenv("NNNIX_SIM_OLD_REPLACE")) return SYS_ENOSYS;
        const char *path = (const char *)a;
        struct nn_fileguard *want = (struct nn_fileguard *)b, now;
        const struct nn_filedata *data = (const struct nn_filedata *)c;
        int is_dir;
        char full[512];
        const char *hp = host_path(path, full, sizeof full);
        if (getenv("NNNIX_SIM_EDIT_CHANGED")) {
            FILE *other = fopen(hp, "wb");
            if (!other) return SYS_EIO;
            fputs("external version\n", other);
            fclose(other);
            ++sim_fs_rev;
        }
        int e = sim_fileguard(path, &now, &is_dir);
        if (e < 0) return e;
        if (is_dir || now.media || data->size > 1024) return SYS_EINVAL;
        if (want->size != now.size || want->revision != now.revision ||
            want->media != now.media || want->path_tag != now.path_tag) return SYS_EBUSY;
        if (getenv("NNNIX_SIM_EDIT_FAIL_SAVE")) return SYS_EIO;
        FILE *file = fopen(hp, "wb");
        if (!file) return SYS_EIO;
        size_t wrote = fwrite(data->data, 1, data->size, file);
        if (fclose(file) || wrote != data->size) return SYS_EIO;
        ++sim_fs_rev;
        return sim_fileguard(path, want, &is_dir);
    }
    case SYS_MUTATE: {
        if (getenv("NNNIX_SIM_OLD_FS")) return SYS_ENOSYS;
        const char *path = (const char *)a;
        const struct nn_mutation *req = (const struct nn_mutation *)c;
        struct nn_fileguard current;
        int is_dir, creating = req->flags & (NN_MUTATE_CREATE | NN_MUTATE_MKDIR);
        char parent[NN_PATH_MAX];
        const char *guarded = path;
        if (creating) {
            const char *slash = strrchr(path, '/');
            size_t len = slash == path ? 1 : slash ? (size_t)(slash - path) : 0;
            if (!len || len >= sizeof parent) return SYS_EINVAL;
            memcpy(parent, path, len);
            parent[len] = 0;
            guarded = parent;
        }
        int e = sim_fileguard(guarded, &current, &is_dir);
        if (e < 0) return e;
        if (current.size != req->guard->size || current.revision != req->guard->revision ||
            current.media != req->guard->media || current.path_tag != req->guard->path_tag)
            return SYS_EBUSY;
        if (!!creating != is_dir) return creating ? SYS_ENOTDIR : SYS_EISDIR;
        if ((req->flags & NN_MUTATE_NO_JOURNAL) && current.media) {
            struct stat journal;
            char full[512];
            if (!stat(host_path("/home/.usbedit", full, sizeof full), &journal)) return SYS_EBUSY;
        }
        intptr_t result;
        if (req->flags & NN_MUTATE_MKDIR) result = host_syscall(SYS_MKDIR, a, 0, 0);
        else if (req->flags & NN_MUTATE_CREATE) result = host_syscall(SYS_OPEN, a, O_WRONLY | O_CREAT | O_EXCL, 0);
        else if (b) result = host_syscall(SYS_RENAME, a, b, 0);
        else result = host_syscall(SYS_UNLINK, a, 0, 0);
        if (result >= 0) ++sim_fs_rev;
        return result;
    }
    case SYS_STATFS: {
        /* Model the board filesystem, not the test runner's real disk quota. */
        struct nn_statfs *st = (struct nn_statfs *)b;
        const char *few = getenv("NNNIX_SIM_SMALL_FLASH");   /* blocks free */
        *st = (struct nn_statfs){4096, 480, few ? (uint32_t)atoi(few) : 350};
        return 0;
    }
    case SYS_MKDIR: {
        char path[512];
        return mkdir(host_path((const char *)a, path, sizeof path), 0755) ? SYS_EEXIST : 0;
    }
    case SYS_UNLINK: {
        if (getenv("NNNIX_SIM_DELETE_RO")) return SYS_EROFS;
        char path[512];
        return remove(host_path((const char *)a, path, sizeof path)) ? SYS_ENOENT : 0;
    }
    case SYS_RENAME: {
#ifdef SIM_VIDEO_PARENT
        if (getenv("NNNIX_SIM_NO_VIDEO_RENAME") && !strcmp((const char *)b, "/etc/video")) return SYS_EIO;
#endif
        if (getenv("NNNIX_SIM_NO_VOX_RENAME") && !strcmp((const char *)b, "/home/.vox-server"))
            return SYS_EIO;
        char from[512], to[512];
        return rename(host_path((const char *)a, from, sizeof from), host_path((const char *)b, to, sizeof to)) ? SYS_ENOENT : 0;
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
        char path[512];
        if (stat(host_path((const char *)a, path, sizeof path), &st)) return SYS_ENOENT;
        ((struct nn_stat *)b)->type = S_ISDIR(st.st_mode) ? NN_TYPE_DIR : NN_TYPE_FILE;
        ((struct nn_stat *)b)->size = (uint32_t)st.st_size;
        return 0;
    }
    case SYS_GETCWD: {
        const char *cwd = getenv("NNNIX_SIM_CWD");
        if (!cwd) return getcwd((char *)a, (size_t)b) ? (intptr_t)strlen((char *)a) : SYS_EINVAL;
        if (strlen(cwd) + 1 > (size_t)b) return SYS_ENAMETOOLONG;
        strcpy((char *)a, cwd);
        return (intptr_t)strlen(cwd);
    }
#ifdef VOX_INPUT
    case SYS_LCDSCAN:
        if (!getenv("NNNIX_SIM_VOX_LCD_IRQ")) return SYS_ENOSYS;
        lcd_scan = (struct nn_lcdscan *)a;
        lcd_phase = 0;
        next_scan = now * 1000u + NNGRAY4_US;
        if (lcd_scan) lcd_scan->phase = 0xff;
        return 0;
#endif
    case SYS_LCDMODE: return 0;
    case SYS_ALLOC: {
        const char *limit = getenv("NNNIX_SIM_ALLOC_LIMIT");
        return getenv("NNNIX_SIM_NO_ALLOC") || (limit && a > atol(limit)) ? 0 : (intptr_t)malloc((size_t)a);
    }
    case SYS_FREE: free((void *)a); return 0;
#if defined(SIM_SLIDE_PARENT) || defined(SIM_VOX_SETUP)
    case SYS_PIPE: {
        int *p = (int *)a;
        p[0] = 31; p[1] = 32;
        pipe_used = 0;
        return 0;
    }
    case SYS_EXEC: {
        const struct nn_exec *ex = (const struct nn_exec *)a;
        search_child = !strcmp(ex->path, "/bin/textinput");
        if ((!search_child && strcmp(ex->path, "/bin/picker")) || ex->fd_out != 32) return SYS_ENOENT;
        if (getenv(search_child ? "NNNIX_SIM_NO_TEXTINPUT" : "NNNIX_SIM_NO_PICKER")) return SYS_ENOENT;
        if (lcd_open || input_open || tone) return SYS_EBUSY;
        if (ex->argc < 1 || ex->argc > 12) return SYS_EINVAL;
#ifdef SIM_VIDEO_PARENT
        video_status = -1;
#endif
#ifdef SIM_VOX_SETUP
        if (!search_child || ex->argc != 8 || strcmp(ex->argv[0], "textinput") ||
            strcmp(ex->argv[2], "-l") || strcmp(ex->argv[4], "-m") || strcmp(ex->argv[6], "--"))
            return SYS_EINVAL;
        fprintf(stderr, "editor %s %s %s\n", ex->argv[1], ex->argv[3], ex->argv[5]);
        editor_status = -1;
#endif
        picker_argc = ex->argc;
        for (int i = 0; i < picker_argc; ++i) picker_argv[i] = ex->argv[i];
        picker_argv[picker_argc] = 0;
        return 42;
    }
    case SYS_WAIT: {
        if (a != 42) return SYS_ECHILD;
#ifdef SIM_VIDEO_PARENT
        if (video_status < 0) return SYS_ECHILD;
        *(int *)b = video_status;
        return 42;
#elif defined(SIM_VOX_SETUP)
        if (editor_status < 0) return SYS_ECHILD;
        *(int *)b = editor_status;
        editor_status = -1;
        return 42;
#else
        if (search_child) {
            const char *result = getenv("NNNIX_SIM_FIND_RESULT");
            const char *initial = getenv("NNNIX_SIM_FIND_INITIAL");
            if (picker_argc != 8 || strcmp(picker_argv[0], "textinput") || strcmp(picker_argv[1], "-t") ||
                strcmp(picker_argv[2], "-l") || strcmp(picker_argv[3], "FIND SONG") ||
                strcmp(picker_argv[4], "-m") || strcmp(picker_argv[5], "15") ||
                strcmp(picker_argv[6], "--") || !initial || strcmp(picker_argv[7], initial)) abort();
            *(int *)b = result ? 0 : 1;
            if (result) {
                pipe_used = (unsigned)strlen(result) + 1;
                if (pipe_used > sizeof result_pipe) abort();
                memcpy(result_pipe, result, pipe_used);
                if (getenv("NNNIX_SIM_FIND_TRAILING")) result_pipe[pipe_used++] = 'x';
            }
            return 0;
        }
        picker_active = 1;
        *(int *)b = cmd_picker(picker_argc, picker_argv);
        picker_active = 0;
        return 0;
#endif
    }
#endif
    case SYS_CLOSE:
        if (a == FD_LCD) {
            lcd_open = 0;
#ifdef VOX_INPUT
            lcd_scan = 0;
#endif
        }
        if (a == FD_INPUT) input_open = 0;
        if (file_of(a)) {
#ifdef VOX_INPUT
            if (file_of(a) == model_file) model_file = 0;
#endif
            fclose(files[a - FD_FILE]); files[a - FD_FILE] = 0;
        }
        if (a == FD_DIR && dirp) { closedir(dirp); dirp = 0; }
        if (a == FD_AUDIO && audio) { fclose(audio); fclose(audio_log); audio = audio_log = 0; }
        if (a == FD_TONE && tone) { fprintf(tone, "%u close\n", (unsigned)now); fclose(tone); tone = 0; }
        if (a == FD_SOCK && sock >= 0) { close(sock); sock = -1; }
        return 0;
    case SYS_LSEEK:
        if (a == FD_LCD && c == SEEK_SET && b >= 0 && b < (intptr_t)sizeof frame) { lcd_pos = (size_t)b; return b; }
        if (!file_of(a) || fseek(file_of(a), (long)b, (int)c)) return SYS_EINVAL;
        return (intptr_t)ftell(file_of(a));
    case SYS_WRITE:
#if defined(SIM_SLIDE_PARENT) || defined(SIM_VOX_SETUP)
        if (a == 1 && picker_active) {
            if ((size_t)c > sizeof result_pipe - pipe_used) return SYS_EIO;
            memcpy(result_pipe + pipe_used, (void *)b, (size_t)c);
            pipe_used += (unsigned)c;
            return c;
        }
#endif
        if (a == 0 && c == 1) {
            char path[512];
            snprintf(path, sizeof path, "%s/led.bin", dir);
            FILE *f = fopen(path, "ab");
            if (f) { fwrite((const void *)b, 1, 1, f); fclose(f); }
            return c;
        }
        if (a == 0 && c == 4) {
            FILE *f = fopen_in_dir("seg.txt");
            if (f) { fwrite((const void *)b, 1, 4, f); fclose(f); }
            return c;
        }
        if (a == FD_LCD) {
#ifdef VOX_INPUT
            if (lcd_trace && !lcd_pos) fprintf(lcd_trace, "%u lcd\n", now);
#endif
            const uint8_t *src = (const uint8_t *)b;
            for (size_t left = (size_t)c; left;) {
                size_t n = sizeof frame - lcd_pos;
                if (n > left) n = left;
                memcpy(frame + lcd_pos, src, n);
                lcd_pos = (lcd_pos + n) % sizeof frame;
                left -= n;
                src += n;
            }
            return c;
        }
        if (a == FD_SOCK) {
#ifdef VOX_INPUT
            /* Fail the selected outgoing position+look write before it reaches
             * the socket. Later writes can succeed, like a transient failure. */
            const uint8_t *wire = (const uint8_t *)b;
            if (c == 35 && wire[0] == 34 && wire[1] == 6) {
                static unsigned poses;
                const char *fault = getenv("NNNIX_SIM_VOX_FAIL_POSE_WRITE");
                ++poses;
                if (fault && poses == strtoul(fault, NULL, 10))
                    return SYS_EIO;
            }
#endif
            return send(sock, (const void *)b, (size_t)c, 0) == c ? c : SYS_EIO;
        }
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
        if (file_of(a)) return (intptr_t)fwrite((const void *)b, 1, (size_t)c, file_of(a));
        if (a == FD_AUDIO && audio) {
            fwrite((const void *)b, 1, (size_t)c, audio);
            fprintf(audio_log, "%u %d\n", (unsigned)now, (int)c);
            return c;
        }
        fwrite((const void *)b, 1, (size_t)c, a == 2 ? stderr : stdout);
        return c;
    case SYS_READ: {
#if defined(SIM_SLIDE_PARENT) || defined(SIM_VOX_SETUP)
        if (a == 31) {
#ifdef SIM_VIDEO_PARENT
            if (video_status < 0) {
                picker_active = 1;
                video_status = cmd_picker(picker_argc, picker_argv);
                picker_active = 0;
            }
#elif defined(SIM_VOX_SETUP)
            /* The hardware child executes concurrently with this blocking
             * read. In the simulator run the real command synchronously. */
            if (editor_status < 0) {
                picker_active = 1;
                editor_status = cmd_textinput(picker_argc, picker_argv);
                picker_active = 0;
            }
#endif
            size_t n = (size_t)c < pipe_used ? (size_t)c : pipe_used;
            memcpy((void *)b, result_pipe, n);
            memmove(result_pipe, result_pipe + n, pipe_used - n);
            pipe_used -= (unsigned)n;
            return (intptr_t)n;
        }
#endif
        if (file_of(a)) {
#ifdef VOX_INPUT
            if (lcd_trace && column_file[a - FD_FILE]) {
                fprintf(lcd_trace, "%u read\n", now);
                if (lcd_scan) {
                    /* Pause the entire foreground path across three phase
                     * deadlines. Only the virtual hardware timer can paint. */
                    usleep(34000);
                    advance(34);
                    fprintf(lcd_trace, "%u read-done\n", now);
                } else usleep(4000);       /* prior cooperative-path check */
            }
#endif
#ifdef VOX_INPUT
            if (file_of(a) == model_file) ++model_reads;
#endif
            return (intptr_t)fread((void *)b, 1, (size_t)c, file_of(a));
        }
        if (a == FD_SOCK) {                  /* what came is kept in DIR/net.bin */
            static FILE *net;
            ssize_t got = recv(sock, (void *)b, (size_t)c, MSG_DONTWAIT);
            if (got > 0 && like_board()) usleep((useconds_t)got * 16u);
            if (got > 0 && (net || (net = fopen_in_dir("net.bin")))) { fwrite((void *)b, 1, (size_t)got, net); fflush(net); }
            return got;
        }
        if (a != FD_INPUT) return 0;
        struct nn_input_event *e = (struct nn_input_event *)b;
        int got = 0;
        if (sock >= 0 && like_board()) usleep(20000);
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
                e[got++] = (struct nn_input_event){ NN_INPUT_MOUSE, buttons, s->code ? 0 : s->down, 0, s->dx, s->dy, (uint16_t)s->at };
                continue;
            }
            e[got++] = (struct nn_input_event){ s->type, s->code, s->down, s->down ? s->ch : 0, 0, 0, (uint16_t)s->at };
        }
#ifdef SIM_VIDEO_PARENT
        if (!got && input_block && next_step < nsteps) {
            now = steps[next_step].at;
            return host_syscall(n, a, b, c);
        }
#endif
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
    if (type == NN_INPUT_KEY && code == NN_KEY_SPACE) ch = ' ';
    if (type == NN_INPUT_KEY && code == NN_KEY_ENTER) ch = '\n';
    if (type == NN_INPUT_KEY && code == NN_KEY_ESC) ch = 27;
    if (type == NN_INPUT_KEY && code == NN_KEY_BACKSPACE) ch = '\b';
    if (type == NN_INPUT_KEY && code == NN_KEY_TAB) ch = '\t';
    if (type == NN_INPUT_KEY && code == 0x37) ch = '.';
    steps[i] = (struct step){ at, (uint8_t)type, (uint8_t)code, (uint8_t)down, (uint8_t)is_shot, (int8_t)dy, ch, 0, 0 };
    return 0;
}

static int add(uint32_t at, int type, int code, int down, int is_shot) { return add_dy(at, type, code, down, is_shot, 0); }

static int key(const char *name, int *type, int *code)
{
    static const struct { const char *name; int code; } keys[] = {
        { "up", NN_KEY_UP }, { "down", NN_KEY_DOWN }, { "left", NN_KEY_LEFT }, { "right", NN_KEY_RIGHT },
        { "space", NN_KEY_SPACE }, { "enter", NN_KEY_ENTER }, { "esc", NN_KEY_ESC },
        { "minus", 0x2d }, { "equal", 0x2e }, { "bs", NN_KEY_BACKSPACE }, { "tab", NN_KEY_TAB }, { "pgdn", 0x4e },
        { "f2", NN_KEY_F1 + 1 }, { "dot", 0x37 },
    };
    if (name[0] && !name[1] && ((name[0] >= 'a' && name[0] <= 'z') || (name[0] >= '0' && name[0] <= '9'))) {
        *type = NN_INPUT_KEY;
        *code = name[0] >= 'a' ? NN_KEY_A + name[0] - 'a' : name[0] == '0' ? NN_KEY_1 + 9 : NN_KEY_1 + name[0] - '1';
        return 0;
    }
    if (!strcmp(name, "mouse")) { *type = NN_INPUT_MOUSE; *code = NN_MOUSE_LEFT; return 0; }
    if (!strcmp(name, "mouse2")) { *type = NN_INPUT_MOUSE; *code = NN_MOUSE_RIGHT; return 0; }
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
        else if (ok && !strncmp(name, "wheel=", 6)) {
            long wheel = strtol(name + 6, 0, 10);
            ok = wheel >= -127 && wheel <= 127 && !add(at, NN_INPUT_MOUSE, 0, (int)wheel, 0);
        }
        else if (ok && !strncmp(name, "dx=", 3)) {
            long dx = strtol(name + 3, 0, 10);
            ok = dx >= -127 && dx <= 127 && !add_dy(at, NN_INPUT_MOUSE, 0, 0, 0, 0);
            if (ok) for (int j = nsteps - 1; j >= 0; --j)
                if (steps[j].at == at && steps[j].type == NN_INPUT_MOUSE && !steps[j].dy && !steps[j].dx) { steps[j].dx = (int8_t)dx; break; }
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
#ifdef SIM_VIDEO_PARENT
    if (getenv("NNNIX_SIM_VIDEO_LAUNCHER")) args[0] = "play-browser";
#endif
    int n = 1;
    for (i = game_args; i < argc && n < 31; ++i) args[n++] = argv[i];
    args[n] = 0;
#ifdef VOX_INPUT
    if (getenv("NNNIX_SIM_VOX_LCD_TRACE")) lcd_trace = fopen_in_dir("vox-lcd-trace");
#endif
    int rc = GAME(n, args);
#ifdef VOX_INPUT
    if (lcd_trace) fclose(lcd_trace);
#endif
#ifdef VOX_INPUT
    if (getenv("NNNIX_SIM_MODEL_IO")) {
        FILE *f = fopen_in_dir("model-io.txt");
        if (!f) return 2;
        fprintf(f, "%u %u\n", model_opens, model_reads);
        fclose(f);
    }
#endif
    if (!getenv("NNNIX_SIM_NO_TRAILER")) printf("sim: ended at %u ms\n", (unsigned)now);
    return rc;
}
