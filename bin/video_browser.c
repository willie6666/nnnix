/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The graphical video source list. Only its links are saved; movies are never changed. */
#include "list_ui.h"
#include "../lib/savefile.h"
#include "../lib/stdio.h"

int video_play_file(const char *path);

#define CONF "/etc/video"
#define SOURCE_MAX 8
enum { LEAVE, PICK_SOURCE, OPEN_SOURCE, LOST_DISPLAY };

struct library {
    char sources[SOURCE_MAX][NN_PATH_MAX];
    char path[NN_PATH_MAX];
    char note[24];
    unsigned n, selected, top;
};

static void load(struct library *lib)
{
    int fd = sys_open(CONF, O_RDONLY);
    if (fd == SYS_ENOENT) {
        struct nn_stat s;
        strcpy(lib->sources[lib->n++],
               !sys_stat("/usb/video", &s) && s.type == NN_TYPE_DIR ? "/usb/video" : "/usb");
        return;
    }
    if (fd < 0) { error_note(lib->note, fd); return; }
    char io[32];
    unsigned len = 0;
    int r = 0;
    while (lib->n < SOURCE_MAX && (r = sys_read(fd, io, sizeof io)) > 0)
        for (int i = 0; i < r && lib->n < SOURCE_MAX; ++i) {
            char *line = lib->sources[lib->n];
            if (io[i] == '\n') {
                if (len && len < NN_PATH_MAX && line[0] == '/') {
                    if (line[len - 1] == '\r') --len;
                    line[len] = 0;
                    ++lib->n;
                }
                len = 0;
            } else if (len < NN_PATH_MAX) {
                if (!io[i]) len = NN_PATH_MAX;
                else if (len + 1 < NN_PATH_MAX) line[len++] = io[i];
                else len = NN_PATH_MAX;       /* do not import truncated paths */
            }
        }
    if (lib->n < SOURCE_MAX) {
        char *last = lib->sources[lib->n];
        if (!r && len && len < NN_PATH_MAX && last[0] == '/') {
            if (last[len - 1] == '\r') --len;
            last[len] = 0;
            ++lib->n;
        }
        if (r < 0) error_note(lib->note, r);
    }
    sys_close(fd);
}

/* Publish only complete source lists. Pass an omitted row to remove just
 * that shortcut; the movie/folder itself is never opened for writing. */
__attribute__((noinline)) static int save(const struct library *lib, unsigned omit)
{
    char temp[NN_PATH_MAX];
    sys_mkdir("/etc");
    int fd = nn_save_open(CONF, temp);
    if (fd < 0) return fd;
    int error = 0;
    for (unsigned i = 0; !error && i < lib->n; ++i) if (i != omit) {
        int r = nn_write_all(fd, lib->sources[i], strlen(lib->sources[i]));
        if (r >= 0) r = nn_write_all(fd, "\n", 1);
        if (r < 0) error = r;
    }
    return nn_save_finish(fd, CONF, temp, error);
}

static void add(struct library *lib)
{
    for (unsigned i = 0; i < lib->n; ++i) if (!strcmp(lib->sources[i], lib->path)) {
        lib->selected = i;
        strcpy(lib->note, "ALREADY SAVED");
        return;
    }
    if (lib->n == SOURCE_MAX) { strcpy(lib->note, "SOURCE LIST FULL"); return; }
    strcpy(lib->sources[lib->n++], lib->path);
    int e = save(lib, SOURCE_MAX);
    if (e) { --lib->n; error_note(lib->note, e); }
    else { lib->selected = lib->n - 1; strcpy(lib->note, "SOURCE ADDED"); }
}

static void remove_source(struct library *lib, unsigned i)
{
    int e = save(lib, i);
    if (e) { error_note(lib->note, e); return; }
    --lib->n;
    if (i < lib->n) memmove(lib->sources[i], lib->sources[i + 1], (lib->n - i) * NN_PATH_MAX);
    strcpy(lib->note, "LINK REMOVED");
}

/* The picker runs only while the source list has released LCD and input.
 * Its output is exactly one absolute NUL-terminated path. */
__attribute__((noinline)) static int pick(char *out, char *start, int files)
{
    int fds[2], e = sys_pipe(fds), status = 0;
    if (e < 0) return e;
    char *argv[] = { "picker", "-0", "-e", ".nnv", start, 0, 0 };
    if (files) { argv[4] = "--flat"; argv[5] = start; }
    struct nn_exec req = { "/bin/picker", argv, 5 + files, -1, fds[1] };
    int pid = sys_exec(&req);
    sys_close(fds[1]);
    unsigned n = 0;
    if (pid > 0) {
        while (n < NN_PATH_MAX && (e = sys_read(fds[0], out + n, NN_PATH_MAX - n)) > 0) n += (unsigned)e;
        char extra;
        if (n == NN_PATH_MAX && sys_read(fds[0], &extra, 1) != 0) e = SYS_EIO;
    }
    sys_close(fds[0]);
    if (pid < 0) return pid;
    if (e == SYS_EINTR) sys_kill(pid);
    int waited;
    while ((waited = sys_wait(pid, &status, NN_FOREVER)) == SYS_EINTR) sys_kill(pid);
    if (waited < 0) return waited;
    if (e < 0) return e;
    if (status == 1 || status == 130) return 0;
    return !status && n && !out[n - 1] && strlen(out) == n - 1 && *out == '/' &&
           !strchr(out, '\n') && !strchr(out, '\r') ? 1 : SYS_EIO;
}

static const char *leaf(const char *s)
{
    if (!strcmp(s, "/usb")) return "USB drive";
    if (!strcmp(s, "/home")) return "Internal";
    for (const char *p = s; *p; ++p) if (*p == '/' && p[1]) s = p + 1;
    return s;
}

static void draw(struct library *lib, int confirm)
{
    char cut[24];
    menu_clear();
    menu_bar("Video", confirm ? "REMOVE LINK ONLY?" : *lib->note ? fit(cut, lib->note, 19, 0) :
             lib->selected < lib->n ? fit(cut, lib->sources[lib->selected], 19, 1) : "ADD FILE OR FOLDER");
    for (unsigned r = 0; r < 4 && lib->top + r <= lib->n; ++r) {
        unsigned i = lib->top + r;
        if (i == lib->n) menu_row((int)r, lib->selected == i, ICON_ADD, "Add source", 0);
        else menu_row((int)r, i == lib->selected, ICON_FILE, fit(cut, leaf(lib->sources[i]), 14, 0),
                      confirm && lib->selected == i ? "YES" : "DEL");
    }
    menu_scroll(lib->top, lib->n + 1, 4, 12, 44);
    menu_footer(confirm ? "5 REMOVE LINK    1 KEEP" : "2/8 MOVE  5 OPEN  4 DEL  1 EXIT");
}

__attribute__((noinline)) static int browser(struct library *lib)
{
    if (game_open("video")) return LOST_DISPLAY;
    menu_mouse_start();
    lib->top = follow_row(lib->top, lib->selected, 4);
    int confirm = 0, action = LEAVE;
    draw(lib, confirm);
    for (;;) {
        unsigned pressed = game_pressed(), previous = lib->selected, previous_top = lib->top;
        int wheel = game_menu_wheel(), mouse = menu_input();
        lib->top = scroll_top(lib->top, lib->n + 1, 4, -wheel);
        int hit = mouse & (wheel ? NN_MOUSE_LEFT : NN_MOUSE_LEFT | MOUSE_MOTION) ?
                  click_row(lib->top, lib->n + 1, 4, 12, 11) : -1;
        if (mouse & NN_MOUSE_RIGHT || (mouse & NN_MOUSE_LEFT && my < 44)) pressed |= GAME_QUIT;
        if (hit >= 0) {
            if (!confirm) lib->selected = (unsigned)hit;
            if (mouse & NN_MOUSE_LEFT && (!confirm || lib->selected == (unsigned)hit))
                pressed |= !confirm && lib->selected < lib->n && mx >= 108 * 4 ? GAME_LEFT : GAME_A;
        }
        if (pressed) lib->note[0] = 0;
        if (confirm) {
            if (pressed & GAME_A) remove_source(lib, lib->selected);
            if (pressed) confirm = 0;
        } else {
            if (pressed & GAME_QUIT) break;
            int step = pressed & GAME_UP ? -1 : pressed & GAME_DOWN ? 1 : 0;
            lib->selected = (unsigned)clamp((int)lib->selected + step, (int)lib->n);
            if (pressed & GAME_LEFT && lib->selected < lib->n) confirm = 1;
            else if (pressed & GAME_A) {
                action = lib->selected == lib->n ? PICK_SOURCE : OPEN_SOURCE;
                break;
            }
        }
        if (lib->selected > lib->n) lib->selected = lib->n;
        if (lib->selected != previous) lib->top = follow_row(lib->top, lib->selected, 4);
        lib->top = scroll_top(lib->top, lib->n + 1, 4, 0);
        if (pressed || previous != lib->selected || previous_top != lib->top) draw(lib, confirm);
        gray_show();
    }
    menu_mouse_stop();
    gray_off();
    game_close();
    return action;
}

int video_browser(void)
{
    struct library *lib = sys_alloc(sizeof *lib);
    if (!lib) return 1;
    memset(lib, 0, sizeof *lib);
    load(lib);
    int action;
    while ((action = browser(lib)) == PICK_SOURCE || action == OPEN_SOURCE) {
        if (action == PICK_SOURCE) {
            if (lib->n == SOURCE_MAX) { strcpy(lib->note, "SOURCE LIST FULL"); continue; }
            int e = pick(lib->path, "/", 0);
            if (e < 0) { if (e == SYS_ENOENT) strcpy(lib->note, "INSTALL PICKER"); else error_note(lib->note, e); }
            else if (e > 0) add(lib);
        } else {
            char *p = lib->sources[lib->selected];
            struct nn_stat s;
            int e = sys_stat(p, &s);
            if (e < 0) { error_note(lib->note, e); continue; }
            if (s.type == NN_TYPE_DIR) {
                /* Browsing a saved folder is a media list, not a file manager.
                 * Closing a film returns here; Back leaves this folder. */
                while ((e = pick(lib->path, p, 1)) > 0)
                    if (video_play_file(lib->path)) {
                        strcpy(lib->note, "COULD NOT PLAY");
                        break;
                    }
                if (e < 0) { if (e == SYS_ENOENT) strcpy(lib->note, "INSTALL PICKER"); else error_note(lib->note, e); }
                continue;
            } else if (s.type != NN_TYPE_FILE) { strcpy(lib->note, "NOT A VIDEO"); continue; }
            if (video_play_file(p)) strcpy(lib->note, "COULD NOT PLAY");
        }
    }
    sys_free(lib);
    return action == LOST_DISPLAY;
}
