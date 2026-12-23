/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Small launcher: the shared editor runs while this form owns no LCD buffer.
 * After accepting the settings, hand off and release this image before the
 * full-size client enters XIP. */
#include "game.h"
#include "nngray4.h"
#include "../lib/fmt.h"
#include "../lib/stdio.h"
#include "../lib/string.h"
#include "../lib/sys.h"

static const char *const label[] = { "IPv4", "PORT", "NAME" };
static const char *const mode[] = { "-i", "-p", "-t" };
static const char *const limit[] = { "15", "5", "16" };
static const char *const title[] = { "Server IPv4", "Server port", "Player name" };
static const uint8_t cap[] = { 16, 6, 17 };
static char value[3][17] = { "", "25565", "nnnix" };
static struct nngray4 *gray;
static unsigned field;
static int x = 121, y = 60, cursor;

static unsigned valid(unsigned i, const char *s)
{
    unsigned n = strlen(s);
    if (!n || n >= cap[i]) return 0;
    if (i == 2) {
        for (; *s; ++s)
            if ((unsigned)((*s | 32) - 'a') > 25 && (unsigned)(*s - '0') > 9 && *s != '_') return 0;
        return 1;
    }
    unsigned v = 0, digits = 0, dots = 0;
    for (; *s; ++s) {
        if (*s == '.' && !i && digits && v <= 255 && ++dots <= 3) { v = digits = 0; continue; }
        if ((unsigned)(*s - '0') > 9 || ++digits > (i ? 5u : 3u)) return 0;
        v = v * 10u + (unsigned)(*s - '0');
    }
    return digits && (i ? v && v <= 65535 : dots == 3 && v <= 255);
}

static void read_settings(const char *path, int only_name)
{
    char line[64];
    int fd = sys_open(path, O_RDONLY);
    if (fd < 0) return;
    int n = sys_read(fd, line, sizeof line - 1);
    sys_close(fd);
    if (n <= 0 || n == sizeof line - 1) return;
    line[n] = 0;
    char *p = line;
    for (unsigned i = only_name ? 2u : 0; i < 3; ++i) {
        while (*p == ' ' || *p == '\t') ++p;
        char *s = p;
        while (*p && *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n') ++p;
        char sep = *p;
        *p = 0;
        if (valid(i, s)) strcpy(value[i], s);
        if (!sep || sep == '\r' || sep == '\n') break;
        ++p;
    }
}

static int save(const char *path, const char *tmp, const char *s)
{
    int fd = sys_open(tmp, O_WRONLY | O_CREAT | O_TRUNC);
    if (fd < 0) return fd;
    int len = (int)strlen(s);
    int n = sys_write(fd, s, (unsigned)len), close = sys_close(fd);
    if (n == len && !close && !sys_rename(tmp, path)) return 0;
    sys_unlink(tmp);
    return SYS_EIO;
}

static void phase_page(uint8_t *out, const uint8_t *base, unsigned p, unsigned phase)
{
    memcpy(out, base + 128u * p, 128);
    if (p == field + 2)
        for (unsigned k = 3; k < 125; ++k)
            out[k] |= nngray4_phase_masks[phase][0][k & 7u] & 0x7eu;
    int cy = y - (int)(8u * p);
    if (cursor && cy >= -2 && cy < 10) {
        for (int i = -2; i <= 2; ++i)
            if ((unsigned)(cy+i) < 8u) out[x] ^= 1u << (cy+i);
        if ((unsigned)cy < 8u)
            for (int i = -2; i <= 2; ++i)
                if (i && (unsigned)(x+i) < 128u) out[x+i] ^= 1u << cy;
    }
}

static void draw(const char *error)
{
    game_clear();
    game_big(4, 2, "VOX");
    game_text(70, 3, "MULTIPLAYER");
    game_fill(3, 12, 122, 1, 1);
    for (unsigned i = 0; i < 3; ++i) {
        int top = 17 + 8*(int)i;
        game_text(7, top, label[i]);
        game_text(38, top, value[i][0] ? value[i] : "(not set)");
    }
    game_text(-1, 41, "CONNECT");
    game_fill(3, 50, 122, 1, 1);
    game_text(-1, 55, error ? error : "2/8 SELECT   5 OPEN");
    if (!gray) {
        game_fill(2, 16 + 8*(int)field, 3, 8, 1);
        if (cursor) {
            game_pixel(x, y, !game_get(x, y));
            if (x > 0) game_pixel(x-1, y, !game_get(x-1, y));
            if (x < 127) game_pixel(x+1, y, !game_get(x+1, y));
        }
    }
}

static int open_form(void)
{
    if (game_open("vox")) return 1;
    game_menu_mouse(1);
    gray = sys_alloc(sizeof *gray);
    if (gray && nngray4_start(gray, game_lcd_fd()) < 0) { sys_free(gray); gray = 0; }
    return 0;
}

static void close_form(void)
{
    if (gray) { nngray4_stop(gray); sys_free(gray); gray = 0; }
    game_menu_mouse(0);
    game_close();
}

static const char *edit(unsigned i)
{
    int p[2], code = sys_pipe(p);
    if (code < 0) return "NO INPUT PIPE";
    char *a[] = { "textinput", (char *)mode[i], "-l", (char *)title[i],
                  "-m", (char *)limit[i], "--", value[i], 0 };
    struct nn_exec r = { "/bin/textinput", a, 8, -1, p[1] };
    int pid = sys_exec(&r);
    sys_close(p[1]);
    char draft[17], extra;
    unsigned got = 0;
    if (pid > 0) {
        while (got < cap[i] && (code = sys_read(p[0], draft + got, cap[i] - got)) > 0)
            got += (unsigned)code;
        if (got == cap[i] && sys_read(p[0], &extra, 1) != 0) code = SYS_EIO;
    }
    sys_close(p[0]);
    if (pid == SYS_ENOENT) return "INSTALL TEXTINPUT";
    if (pid < 0) return "CANNOT OPEN INPUT";
    if (code == SYS_EINTR) sys_kill(pid);
    int status = 0, waited;
    while ((waited = sys_wait(pid, &status, NN_FOREVER)) == SYS_EINTR) sys_kill(pid);
    if (waited < 0 || code < 0) return "INPUT FAILED";
    if (status == 1 || status == 130) return 0;
    if (status || got < 2 || draft[got - 1] || strlen(draft) != got - 1 || !valid(i, draft))
        return i == 2 ? "USE A-Z 0-9 OR _" : "INVALID VALUE";
    strcpy(value[i], draft);
    return 0;
}

/* Earlier versions of vox kept their columns in these folders: files "0" to
 * "o", and two being written. Nothing reads them now, and they take room
 * from the new cache: remove them, once. */
static void drop_old_cache(void)
{
    static const char *const dirs[] = { "/home/.vox-v2", "/home/.vox-detail" };
    char path[32];
    struct nn_stat st;
    for (unsigned d = 0; d < 2; ++d) {
        if (sys_stat(dirs[d], &st)) continue;
        for (int c = '0' - 2; c <= 'o'; ++c) {
            char one[2] = { (char)c, 0 };
            nn_snprintf(path, sizeof path, "%s/%s", dirs[d], c >= '0' ? one : c & 1 ? "rx" : "new");
            sys_unlink(path);
        }
        sys_unlink(dirs[d]);             /* refused if anything else is there */
    }
}

static int start(int argc, char **argv)
{
    struct nn_exec req = { "/bin/vox", argv, argc, -1, -1 };
    int rc = sys_launch(&req);
    if (rc < 0) printf("vox: could not start /bin/vox (%d)\n", rc);
    return rc < 0;
}

/* Keep these data pointers in the runtime stack, not in a text literal. */
__attribute__((noinline)) int voxsetup_connect(char form[][17])
{
    char *a[] = { "vox", form[0], form[1], form[2], 0 };
    return start(4, a);
}

int cmd_voxsetup(int argc, char **argv)
{
    if (argc > 1) return start(argc, argv);
    read_settings("/etc/vox", 0);
    read_settings("/home/.vox-server", 0);
    read_settings("/home/.vox-name", 1);
    const char *error = 0;
    if (open_form()) return 1;
    for (;;) {
        unsigned p = game_pressed();
        int dx = game_mouse_dx(), dy = game_mouse_dy(), click = game_menu_click();
        if (p & GAME_QUIT || (click & NN_MOUSE_RIGHT)) { close_form(); return 0; }
        if (p & GAME_UP) field = (field + 3) & 3;
        if (p & GAME_DOWN) field = (field + 1) & 3;
        if (dx || dy || click) {
            cursor = 1;
            x += dx; y += dy;
            if (x < 0) x = 0;
            if (x > 127) x = 127;
            if (y < 0) y = 0;
            if (y > 63) y = 63;
            if (y >= 16 && y < 48) {
                field = (unsigned)(y - 16) / 8;
                if (click & NN_MOUSE_LEFT) p |= GAME_A;
            }
        }
        if (p & GAME_A) {
            if (field < 3) {
                close_form();
                error = edit(field);
                if (open_form()) return 1;
            } else if (valid(0, value[0]) && valid(1, value[1]) && valid(2, value[2])) {
                char line[24];
                nn_snprintf(line, sizeof line, "%s %s", value[0], value[1]);
                if (save("/home/.vox-server", "/home/.vox-tmp", line) ||
                    save("/home/.vox-name", "/home/.vox-name-tmp", value[2])) {
                    error = "COULD NOT SAVE";
                } else {
                    close_form();
                    drop_old_cache();
                    return voxsetup_connect(value);
                }
            } else {
                field = !valid(0, value[0]) ? 0u : !valid(1, value[1]) ? 1u : 2u;
                error = "CHECK THIS FIELD";
            }
        }
        if (!gray || !gray->phase) draw(error);
        if (gray) {
            if (nngray4_show_pages(gray, phase_page, game_fb()) < 0) {
                nngray4_stop(gray); sys_free(gray); gray = 0;
            }
        } else game_show_until(sys_uptime() + 30);
    }
}
