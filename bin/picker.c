/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Choose a filesystem path and write exactly one result to stdout. */
#include "list_ui.h"
#include "../lib/stdio.h"
#include "../lib/savefile.h"  /* nn_normalize */

/* --- the folder picker ------------------------------------------------------- */

/* One bounded page, sorted folders-first; slot numbers preserve the scan order. */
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
static unsigned picks_n, page_first, page_cap;
static int picks_error, page_more;
#define PAGE_MAX 64u
#define PICK_BYTES (NN_NAME_MAX + 2u)
enum { ALL, FILES, DIRS };
static unsigned mode, binary, flat, opener;
static const char *suffix;
static size_t suffix_len;

/* File manager opens only the project's native media formats. */
static const char *media_app(const char *name)
{
    size_t n = strlen(name);
    if (n >= 4 && name[n - 4] == '.' && lower(name[n - 3]) == 't' &&
        lower(name[n - 2]) == 'x' && lower(name[n - 1]) == 't') return "/bin/edit";
    if (n < 4 || name[n - 4] != '.' || lower(name[n - 3]) != 'n' ||
        lower(name[n - 2]) != 'n') return 0;
    int kind = lower(name[n - 1]);
    return kind == 'v' ? "/bin/play" : kind == 's' ? "/bin/slide" : 0;
}

static int wanted(const struct nn_dirent *d)
{
    if (!strcmp(d->name, ".") || !strcmp(d->name, "..") ||
        (!binary && (strchr(d->name, '\r') || strchr(d->name, '\n')))) return 0;
    if (d->type == NN_TYPE_DIR) return !flat;
    if (d->type != NN_TYPE_FILE || mode == DIRS) return 0;
    if (!suffix_len) return 1;
    size_t n = strlen(d->name);
    if (n < suffix_len) return 0;
    const char *tail = d->name + n - suffix_len;
    for (size_t i = 0; i < suffix_len; ++i)
        if (lower(tail[i]) != lower(suffix[i])) return 0;
    return 1;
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

/* The synthetic mount is the first entry at root, even if /usb is not
 * shown by littlefs. The index counts only entries accepted by the filter. */
static int next_entry(int fd, struct nn_dirent *d, unsigned *at)
{
    if (!flat && !*at && !dir[1]) {
        d->type = NN_TYPE_DIR;
        strcpy(d->name, "usb");
        ++*at;
        return 1;
    }
    int r;
    while ((r = sys_readdir(fd, d)) == 1) {
        if ((!dir[1] && !strcmp(d->name, "usb")) || !wanted(d)) continue;
        ++*at;
        break;
    }
    return r;
}

/* Directory order supplies page boundaries, then each page is sorted.
 * Every eligible entry appears once, including at the smallest RAM limit. */
__attribute__((noinline)) static void picks_load(void)
{
    struct nn_dirent d;
    picks_n = 0;
    picks_error = page_more = 0;
    int fd = sys_open(dir, O_RDONLY | O_DIRECTORY);
    if (fd < 0) { picks_error = fd; return; }
    unsigned at = 0;
    int r = 0;
    while (at < page_first && (r = next_entry(fd, &d, &at)) == 1) {}
    while (picks_n < page_cap && (r = next_entry(fd, &d, &at)) == 1) {
        unsigned off = picks_n * PICK_BYTES;
        picks[off] = (char)d.type;
        strcpy(picks + off + 1, d.name);
        unsigned j = picks_n++;
        pick_at[j] = (uint16_t)off;
        while (j && pick_less(j, j - 1)) {
            uint16_t t = pick_at[j];
            pick_at[j] = pick_at[j - 1];
            pick_at[--j] = t;
        }
    }
    if (picks_n == page_cap) page_more = (r = next_entry(fd, &d, &at)) == 1;
    sys_close(fd);
    if (r < 0) { picks_n = 0; picks_error = r; }
}

/* Restore the parent page and selected folder even when it was far down. */
__attribute__((noinline)) static unsigned folder_page(const char *name)
{
    struct nn_dirent d;
    int fd = sys_open(dir, O_RDONLY | O_DIRECTORY);
    if (fd < 0) return 0;
    unsigned at = 0, first = 0;
    while (next_entry(fd, &d, &at) == 1)
        if (!strcmp(name, d.name)) { first = (at - 1) / page_cap * page_cap; break; }
    sys_close(fd);
    return first;
}

/* dir one folder up. */
static void dir_up(void)
{
    char *slash = dir;
    for (char *c = dir; *c; ++c) if (*c == '/') slash = c;
    slash[slash == dir] = 0;
}

enum { BROWSE_OK, BROWSE_CANCEL, BROWSE_ERROR, NEW_FILE, NEW_FOLDER };

static int new_menu(void)
{
    unsigned choice = 0;
    for (;;) {
        unsigned key = game_pressed();
        int mouse = menu_input();
        int hit = mouse & (NN_MOUSE_LEFT | MOUSE_MOTION) ? click_row(0, 2, 2, 12, 11) : -1;
        if (hit >= 0) choice = (unsigned)hit;
        if (key & GAME_UP) choice = 0;
        if (key & GAME_DOWN) choice = 1;
        if ((key & (GAME_QUIT | GAME_LEFT)) || (mouse & NN_MOUSE_RIGHT) ||
            ((mouse & NN_MOUSE_LEFT) && my >= 56 * 4)) return 0;
        if ((key & GAME_A) || ((mouse & NN_MOUSE_LEFT) && hit >= 0))
            return choice ? NEW_FOLDER : NEW_FILE;
        menu_clear();
        menu_bar("New", 0);
        menu_row(0, !choice, ICON_FILE, "File", 0);
        menu_row(1, choice, ICON_FOLDER, "Folder", 0);
        menu_footer("5 CREATE       1 BACK");
        gray_show();
    }
}

/* Including New, return only after releasing the listing. */
__attribute__((noinline)) static int browse(void)
{
    unsigned sel = 0, top = 0;
    int result = -2;
    unsigned saved_first = page_first;
    for (page_cap = PAGE_MAX; page_cap; page_cap /= 2) {
        pick_at = sys_alloc(page_cap * (sizeof *pick_at + PICK_BYTES));
        if (!pick_at) continue;
        picks = (char *)(pick_at + page_cap);
        page_first = saved_first / page_cap * page_cap;
        picks_load();
        if (!picks_error) break;
        picks_free();
        if (picks_error != SYS_ENOMEM) return 2;
    }
    if (!pick_at) { picks_error = SYS_ENOMEM; return 2; }
    if (page_first && !picks_n && !picks_error) { page_first = 0; picks_load(); }
    unsigned here = !opener && mode != FILES;
    menu_mouse_start();
    while (result == -2) {
        unsigned fixed = here + (!flat && !!dir[1]), prev = !!page_first;
        unsigned n = fixed + picks_n;
        unsigned pressed = game_pressed(), go = 0;
        int step = pressed & GAME_UP ? -1 : pressed & GAME_DOWN ? 1 : 0;
        if (pressed & GAME_PAGE) step += 4;
        if (step && n) {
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
        int back = (pressed & GAME_LEFT) || (mouse & NN_MOUSE_RIGHT);
        if (pressed & GAME_QUIT || (back && flat) || (mouse & NN_MOUSE_RIGHT && !dir[1])) break;
        int footer = (mouse & NN_MOUSE_LEFT) && my >= 56 * 4;
        if (opener && footer && mx >= 40 * 4 && mx < 64 * 4) break;
        if (opener && ((pressed & GAME_FASTER) || (footer && mx >= 64 * 4 && mx < 88 * 4))) {
            int action = new_menu();
            if (!action) continue;
            picks_free();
            menu_mouse_stop();
            return action;
        }
        if (back && dir[1]) go = 1;
        else if (prev && ((pressed & GAME_LOUDER) || (footer && mx < 40 * 4))) go = 3;  /* keypad 3 */
        else if (page_more && ((pressed & GAME_QUIETER) || (footer && mx >= 88 * 4))) go = 4;  /* keypad 9 */
        else if ((pressed & GAME_A) && n) {
            if (here && sel == 0) {                                     /* this folder */
                if (!picks_error) result = 1;
            } else if (sel < fixed) go = 1;
            else {
                const char *e = picks + pick_at[sel - fixed];
                if (opener && *e != NN_TYPE_DIR && !media_app(e + 1)) say("OPEN .NNV .NNS .TXT", 1500u);
                else if (strlen(dir) + strlen(e + 1) + 1 + !!dir[1] > NN_PATH_MAX) say("THE PATH IS TOO LONG", 1500u);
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
            if (go == 3 || go == 4) {
                page_first = go == 3 ? page_first - page_cap : page_first + page_cap;
                picks_load();
                if (page_first && !picks_n && !picks_error) { page_first = 0; picks_load(); }
                sel = top = 0;
                continue;
            }
            const char *was = "";
            if (go == 1) {
                for (const char *c = dir; *c; ++c) if (*c == '/') was = c + 1;
                strcpy(cut, was);                                  /* the folder left: at most 31 */
                was = cut;
                dir_up();
            }
            page_first = *was ? folder_page(was) : 0;
            picks_load();
            sel = top = 0;
            for (unsigned i = 0; i < picks_n && *was; ++i)       /* back on the folder left */
                if (!strcmp(picks + pick_at[i] + 1, was)) sel = here + !!dir[1] + i;
            top = follow_row(top, sel, 4);
            continue;
        }
        if (result == 1) break;
        menu_clear();
        if (page_first || page_more) nn_snprintf(cut, sizeof cut, "PAGE %u   %u ITEMS", page_first / page_cap + 1, picks_n);
        menu_bar(flat || opener ? "Files" : "Pick", (int32_t)(note_until - sys_uptime()) > 0 ? note :
                 page_first || page_more ? cut : fit(cut, dir, 19, 1));
        for (unsigned r = 0; r < 4 && top + r < n; ++r) {
            unsigned i = top + r;
            if (here && i == 0) menu_row(0, sel == 0, ICON_HERE, "This folder", "Pick");
            else if (i < fixed) menu_row((int)r, sel == i, ICON_UP, "..", "Up");
            else {
                const char *e = picks + pick_at[i - fixed];
                menu_row((int)r, sel == i, *e == NN_TYPE_DIR ? ICON_FOLDER : ICON_FILE, fit(cut2, e + 1, 14, 0),
                         *e == NN_TYPE_DIR ? ">" : opener ? "Open" : "Pick");
            }
        }
        if (picks_error) {
            error_note(cut2, picks_error);
            game_text(13, 12 + 11 * (int)(fixed - top) + 3, cut2);
        } else if (!picks_n) game_text(13, 12 + 11 * (int)(fixed - top) + 3, "NO MATCHING ENTRIES");
        menu_scroll(top, n, 4, 12, 44);
        if (prev || page_more || opener) {
            menu_footer(opener ? "" : "1 BACK");
            if (opener) {
                game_text(40, 58, "1 BACK");
                game_text(65, 58, "7 NEW");
            }
            if (prev) { game_text(3, 58, "3 PREV"); game_fill(39, 57, 1, 6, 1); }
            if (page_more) { game_text(101, 58, "9 NEXT"); game_fill(88, 57, 1, 6, 1); }
        } else menu_footer(flat ? (n ? "5 OPEN   1 BACK" : "1 BACK") :
                           !n ? "1 CANCEL" : sel < fixed ?
                           (here && !sel ? "5 PICK THIS   1 CANCEL" : "5 GO UP   1 CANCEL") :
                           picks[pick_at[sel - fixed]] == NN_TYPE_DIR || opener ?
                               "5 OPEN   4 UP   1 CANCEL" : "5 PICK   4 UP   1 CANCEL");
        gray_show();
    }
    picks_free();
    menu_mouse_stop();
    return result == 1 ? 0 : 1;
}

/* Errors are reported on fd 2, never mixed with a selected path on fd 1. */
static int error(const char *s)
{
    sys_write(2, s, strlen(s));
    sys_write(2, "\n", 1);
    return 2;
}

/* The browser has already released its listing, input, LCD and framebuffer.
 * Retain only the path and its small image while the child owns the devices. */
__attribute__((noinline)) static void launch_media(void)
{
    const char *app = media_app(dir);
    if (!app) return;
    int slide = app[5] == 's', edit = app[5] == 'e';
    char *argv[] = { slide ? "slide" : edit ? "edit" : "play-lcd", dir, "-v", "7", "-k", 0 };
    struct nn_exec req = { app, argv, slide ? 5 : 2, -1, -1 };
    int pid = sys_exec(&req), status = 0;
    if (pid > 0) {
        int result;
        while ((result = sys_wait(pid, &status, NN_FOREVER)) == SYS_EINTR) sys_kill(pid);
        if (result < 0 || (status && status != 130)) say(edit ? "CANNOT EDIT TEXT" : "PLAYER EXITED", 1800u);
    } else say(edit ? "CANNOT OPEN EDITOR" : "CANNOT OPEN PLAYER", 1800u);
    dir_up();                         /* back in the folder, not at filesystem root */
}

/* The listing and both devices are released before launch. textinput's
 * bounded result fits in one pipe; read one extra byte to reject overflow. */
__attribute__((noinline)) static int create_entry(int folder)
{
    int ends[2], status = 0;
    int e = sys_pipe(ends);
    if (e < 0) return e;
    char *args[] = { "textinput", "-m", "31", "-l", folder ? "New folder name" : "New file name", 0 };
    struct nn_exec ex = { "/bin/textinput", args, 5, -1, ends[1] };
    int pid = sys_exec(&ex);
    sys_close(ends[1]);
    if (pid == SYS_ENOENT) {
        sys_close(ends[0]);
        say("NEED /bin/textinput", 1800u);
        return 0;
    }
    e = pid;
    unsigned n = 0;
    char name[NN_NAME_MAX + 1];
    if (pid > 0) {
        while (n < sizeof name && (e = sys_read(ends[0], name + n, sizeof name - n)) > 0)
            n += (unsigned)e;
    }
    sys_close(ends[0]);
    if (pid > 0) {
        int r;
        if (e == SYS_EINTR) sys_kill(pid);
        while ((r = sys_wait(pid, &status, NN_FOREVER)) == SYS_EINTR) sys_kill(pid);
        if (r < 0) e = r;
    }
    if (e < 0) return e;
    if (status == 1 || status == 130) return 0;
    if (status || !n || n == sizeof name || name[n - 1]) return SYS_EIO;
    if (n == 1 || !strcmp(name, ".") || !strcmp(name, "..")) return SYS_EINVAL;
    for (unsigned i = 0; i + 1 < n; ++i)
        if ((unsigned char)name[i] < ' ' || (unsigned char)name[i] > '~' || name[i] == '/')
            return SYS_EINVAL;
    char path[NN_PATH_MAX];
    unsigned len = (unsigned)strlen(dir), slash = !!dir[1];
    if (len + slash + n > sizeof path) return SYS_ENAMETOOLONG;
    memcpy(path, dir, len);
    if (slash) path[len++] = '/';
    memcpy(path + len, name, n);
    /* The USB driver checks FAT 8.3 names and case. */
    if (folder) e = sys_mkdir(path);
    else {
        e = sys_open(path, O_WRONLY | O_CREAT | O_EXCL);
        if (e >= 0) e = sys_close(e);
    }
    if ((e == SYS_ENAMETOOLONG || e == SYS_EINVAL) &&
        (!strcmp(dir, "/usb") || !strncmp(dir, "/usb/", 5))) {
        say("USB NEEDS 8.3 NAME", 1800u);
        return 0;
    }
    return e < 0 ? e : 1;
}

int cmd_picker(int argc, char **argv)
{
    const char *start = 0;
    int options = 1;
    mode = ALL;
    binary = flat = opener = 0;
    suffix_len = 0;
    for (int i = 1; i < argc; ++i) {
        const char *opt = argv[i];
        if (options && !strcmp(opt, "--")) options = 0;
        else if (options && !strcmp(opt, "--open")) opener = 1;
        else if (options && !strcmp(opt, "-0")) binary = 1;
        else if (options && !strcmp(opt, "-f") && mode != DIRS) mode = FILES;
        else if (options && !strcmp(opt, "--flat") && mode != DIRS) { mode = FILES; flat = 1; }
        else if (options && !strcmp(opt, "-d") && mode != FILES) mode = DIRS;
        else if (options && !strcmp(opt, "-e") && i + 1 < argc) {
            suffix = argv[++i];
            if (suffix[0] != '.' || !suffix[1] || strchr(suffix, '/')) goto usage;
            suffix_len = strlen(suffix);
        } else if (start || (options && opt[0] == '-')) goto usage;
        else { start = opt; options = 0; }
    }
    if (opener && (binary || mode != ALL || suffix_len)) goto usage;
    if (nn_normalize(start ? start : opener ? "/" : ".", dir) ||
        (!binary && (strchr(dir, '\r') || strchr(dir, '\n'))))
        return error("picker: invalid starting directory");
    note_until = sys_uptime();
    if (opener) {
        struct nn_stat st;
        if (!sys_stat("/home/.usbedit", &st)) {
            char *args[] = { "edit", "--recover", 0 };
            struct nn_exec req = { "/bin/edit", args, 2, -1, -1 };
            int pid = sys_exec(&req), status = 0;
            if (pid > 0) {
                int result;
                while ((result = sys_wait(pid, &status, NN_FOREVER)) == SYS_EINTR) sys_kill(pid);
                if (result < 0) status = 1;
            } else status = 1;
            if (status) say(status == 3 ? "RECONNECT ORIGINAL USB" : "USB RECOVERY PENDING", 2500u);
            else say("USB SAVE RECOVERED", 1800u);
        }
    }
    page_first = 0;
    for (;;) {
        if (game_open(0)) return error("picker: cannot open input/display");
        int status = browse();
        gray_off();
        game_close();
        if (status == BROWSE_ERROR) return error(errstr(picks_error));
        if (status == NEW_FILE || status == NEW_FOLDER) {
            int e = create_entry(status == NEW_FOLDER);
            if (e < 0) { error_note(cut2, e); say(cut2, 1800u); }
            else if (e) say(status == NEW_FOLDER ? "FOLDER CREATED" : "FILE CREATED", 1800u);
            continue;
        }
        if (status || !opener) {
            if (status) return status;
            break;
        }
        launch_media();
        page_first = 0;
    }
    size_t len = strlen(dir);
    if (!binary) dir[len] = '\n';
    return nn_write_all(1, dir, len + 1) < 0 ? 2 : 0;
usage:
    return error("usage: picker [-0] [-f|-d|--flat] [-e SUFFIX] [DIR] | picker --open [DIR]");
}
