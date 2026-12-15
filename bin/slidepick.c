/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Choose a folder or .nns file; write the choice to stdout. */
#include "slide_ui.h"
#include "../lib/stdio.h"

/* --- the folder picker ------------------------------------------------------- */

/* The folders and .nns files in dir, folders first, each a type byte and its
 * name in one block from sys_alloc; pick_at holds where each starts. */
static char dir[NN_PATH_MAX], cut[NN_NAME_MAX], cut2[24];
static char note[24];
static uint32_t note_until;
static void say(const char *s, uint32_t ms)
{
    strcpy(note, s);
    note_until = sys_uptime() + ms;
}

static int lower(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }
static char *picks;
static uint16_t *pick_at;
static unsigned picks_n;
static int picks_error;

static int wanted(const struct nn_dirent *d)
{
    if (d->name[0] == '.' || strchr(d->name, '\r') || strchr(d->name, '\n')) return 0;
    if (d->type == NN_TYPE_DIR) return dir[1] || (strcmp(d->name, "dev") && strcmp(d->name, "proc"));
    size_t n = strlen(d->name);
    return d->type == NN_TYPE_FILE && n >= 5 && d->name[n - 4] == '.' &&
           lower(d->name[n - 3]) == 'n' && lower(d->name[n - 2]) == 'n' && lower(d->name[n - 1]) == 's';
}

static int pick_less(unsigned a, unsigned b)
{
    const char *x = picks + pick_at[a], *y = picks + pick_at[b];
    if (*x != *y) return *x == NN_TYPE_DIR;
    for (++x, ++y; *x && lower(*x) == lower(*y); ++x, ++y) {}
    return lower(*x) < lower(*y);
}

static void picks_free(void)
{
    if (pick_at) sys_free(pick_at);
    pick_at = 0;
    picks = 0;
    picks_n = 0;
}

/* List dir; at the top, the USB drive even when littlefs does not show it. */
__attribute__((noinline)) static void picks_load(void)
{
    struct nn_dirent d;
    picks_free();
    picks_error = 0;
    int usb = !dir[1], fd = sys_open(dir, O_RDONLY | O_DIRECTORY);
    if (fd < 0) { picks_error = fd; return; }
    unsigned n = usb, bytes = usb ? 5 : 0;
    while (sys_readdir(fd, &d) == 1) {
        if (!wanted(&d)) continue;
        if (usb && !strcmp(d.name, "usb")) usb = 0, --n, bytes -= 5;
        if (n == 200) break;
        ++n;
        bytes += (unsigned)strlen(d.name) + 2;
    }
    sys_close(fd);
    void *block = n ? sys_alloc(n * 2u + bytes) : 0;
    if (!n) return;
    if (!block) { picks_error = SYS_ENOMEM; return; }
    pick_at = block;
    picks = (char *)(pick_at + n);
    unsigned used = 0;
    if (usb) { memcpy(picks, "\x02usb", 5); pick_at[picks_n++] = 0; used = 5; }
    fd = sys_open(dir, O_RDONLY | O_DIRECTORY);
    while (fd >= 0 && picks_n < n && sys_readdir(fd, &d) == 1) {
        unsigned len = (unsigned)strlen(d.name) + 2;
        if (!wanted(&d) || used + len > bytes) continue;
        picks[used] = (char)d.type;
        strcpy(picks + used + 1, d.name);
        unsigned j = picks_n++;
        pick_at[j] = (uint16_t)used;
        used += len;
        while (j && pick_less(j, j - 1)) {                   /* insertion: a few hundred at most */
            uint16_t t = pick_at[j]; pick_at[j] = pick_at[j - 1]; pick_at[j - 1] = t;
            --j;
        }
    }
    if (fd >= 0) sys_close(fd);
}

/* dir one folder up. */
static void dir_up(void)
{
    char *slash = dir;
    for (char *c = dir; *c; ++c) if (*c == '/') slash = c;
    slash[slash == dir] = 0;
}

/* Choose a folder or song starting at /. Rows: This folder, .. below /,
 * then the folders and songs. Return 1 with dir set, or 0 for cancellation. */
__attribute__((noinline)) static int picker(void)
{
    unsigned sel = 0, top = 0;
    int result = -2;
    strcpy(dir, "/");
    note_until = sys_uptime();                              /* the path, not the menu's note */
    picks_load();
    menu_mouse_start();
    while (result == -2) {
        unsigned extra = dir[1] ? 2u : 1u, n = extra + picks_n;
        unsigned pressed = game_pressed(), go = 0;
        int step = pressed & GAME_UP ? -1 : pressed & GAME_DOWN ? 1 : 0;
        if (pressed & GAME_PAGE) step += 4;
        if (step) {
            sel = (unsigned)clamp((int)sel + step, (int)n - 1);
            top = follow_row(top, sel, 4);
        }
        int wheel = game_menu_wheel(), mouse = menu_input();
        top = scroll_top(top, n, 4, -wheel);
        int hit = mouse & (wheel ? NN_MOUSE_LEFT : NN_MOUSE_LEFT | MOUSE_MOTION) ?
                  click_row(top, n, 4, 12, 11) : -1;
        if (hit >= 0) {
            sel = (unsigned)hit;
            if (mouse & NN_MOUSE_LEFT) pressed |= GAME_A;
        }
        if (pressed & GAME_QUIT || (mouse & NN_MOUSE_RIGHT && !dir[1])) break;
        if ((pressed & GAME_LEFT || mouse & NN_MOUSE_RIGHT) && dir[1]) go = 1;
        else if (pressed & GAME_A) {
            if (sel == 0) {                                     /* this folder */
                if (!picks_error) result = 1;
            } else if (sel == 1 && extra == 2) go = 1;
            else {
                const char *e = picks + pick_at[sel - extra];
                if (strlen(dir) + strlen(e + 1) + 2 > NN_PATH_MAX) say("THE PATH IS TOO LONG", 1500u);
                else {
                    size_t l = strlen(dir);
                    if (dir[1]) dir[l++] = '/';
                    strcpy(dir + l, e + 1);
                    if (*e == NN_TYPE_DIR) go = 2;
                    else result = 1;
                }
            }
        }
        if (go) {
            const char *was = "";
            if (go == 1) {
                for (const char *c = dir; *c; ++c) if (*c == '/') was = c + 1;
                strcpy(cut, was);                                  /* the folder left: at most 31 */
                was = cut;
                dir_up();
            }
            picks_load();
            sel = top = 0;
            for (unsigned i = 0; i < picks_n && *was; ++i)       /* back on the folder left */
                if (!strcmp(picks + pick_at[i] + 1, was)) sel = (dir[1] ? 2 : 1) + i;
            top = follow_row(top, sel, 4);
            continue;
        }
        if (result == 1) break;
        menu_clear();
        menu_bar("Add", (int32_t)(note_until - sys_uptime()) > 0 ? note : fit(cut, dir, 19, 1));
        for (unsigned r = 0; r < 4 && top + r < n; ++r) {
            unsigned i = top + r;
            if (i == 0) menu_row(0, sel == 0, ICON_HERE, "This folder", "Add");
            else if (i == 1 && extra == 2) menu_row((int)r, sel == 1, ICON_UP, "..", "Up");
            else {
                const char *e = picks + pick_at[i - extra];
                menu_row((int)r, sel == i, *e == NN_TYPE_DIR ? ICON_FOLDER : ICON_SONG, fit(cut2, e + 1, 14, 0),
                         *e == NN_TYPE_DIR ? ">" : "Add");
            }
        }
        if (picks_error) {
            error_note(cut2, picks_error);
            game_text(13, 12 + 11 * (int)(extra - top) + 3, cut2);
        } else if (!picks_n) game_text(13, 12 + 11 * (int)(extra - top) + 3, "NO FOLDERS OR .NNS");
        menu_scroll(top, n, 4, 12, 44);
        menu_footer(sel < extra ? (sel ? "5 GO UP        1 CANCEL" : dir[1] ? "5 ADD THIS   4 UP   1 CANCEL" : "5 ADD THIS      1 CANCEL")
                    : picks[pick_at[sel - extra]] == NN_TYPE_DIR ? "5 OPEN   4 UP   1 CANCEL" : "5 ADD    4 UP   1 CANCEL");
        gray_show();
    }
    picks_free();
    menu_mouse_stop();
    return result == 1;
}

int cmd_slidepick(int argc, char **argv)
{
    int binary = argc == 2 && !strcmp(argv[1], "-0");
    if (argc != 1 && !binary) { printf("usage: slidepick [-0]\n"); return 2; }
    if (game_open("slidepick")) return 2;
    int selected = picker();
    gray_off();
    game_close();
    if (!selected) return 0;
    size_t len = strlen(dir);
    if (!binary) dir[len] = '\n';
    return nn_write_all(1, dir, len + 1) < 0 ? 2 : 0;
}
