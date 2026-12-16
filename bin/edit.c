/* SPDX-License-Identifier: GPL-3.0-or-later */
/* A bounded, transactional editor for small plain-text files. */
#include "list_ui.h"
#include "usbedit.h"
#include "../lib/savefile.h"
#include "../lib/stdio.h"

#define DOC_MAX 1024u
#define LINE_MAX 95u
static char doc[DOC_MAX + 1], line[LINE_MAX + 2], path[NN_PATH_MAX];
static unsigned len, final_lf, saved_len;
static uint32_t saved_crc;

static int open_doc(const char *p)
{
    struct nn_stat st;
    int e = sys_stat(p, &st);
    if (e < 0) return e;
    if (st.type != NN_TYPE_FILE || st.size > DOC_MAX) return SYS_EINVAL;
    int fd = sys_open(p, O_RDONLY);
    if (fd < 0) return fd;
    while (len < sizeof doc) {
        e = sys_read(fd, doc + len, sizeof doc - len);
        if (e <= 0) break;
        len += (unsigned)e;
    }
    int closed = sys_close(fd);
    if (e < 0 || closed < 0) return SYS_EIO;
    if (len > DOC_MAX) return SYS_EINVAL;
    if (len != st.size) return SYS_EIO;
    unsigned col = 0;
    for (unsigned i = 0; i < len; ++i) {
        unsigned ch = (uint8_t)doc[i];
        if (ch == '\n') col = 0;
        else if (ch < ' ' || ch > '~' || ++col > LINE_MAX) return SYS_EINVAL;
    }
    saved_len = len;
    saved_crc = usbedit_crc(0, doc, len);
    final_lf = len && doc[len - 1] == '\n';
    len -= final_lf;
    return 0;
}

static int save_doc(int usb)
{
    if (usb) {
        if (final_lf) doc[len] = '\n';
        unsigned n = len + final_lf;
        int e = usbedit_save(path, saved_crc, saved_len, doc, n);
        if (!e || e == SYS_EAGAIN) {
            saved_crc = usbedit_crc(0, doc, n);
            saved_len = n;
        }
        return e;
    }
    char temp[NN_PATH_MAX];
    int fd = nn_save_open(path, temp);
    if (fd < 0) return fd;
    if (final_lf) doc[len] = '\n';
    int e = nn_write_all(fd, doc, len + final_lf);
    return nn_save_finish(fd, path, temp, e < 0 ? e : 0);
}

/* No FAT rename is needed for this fallback. O_EXCL makes a new
 * internal file without touching an existing document or USB metadata. */
__attribute__((noinline)) static int save_copy(char dest[17])
{
    strcpy(dest, "/home/edit00.txt");
    int fd = SYS_EEXIST;
    for (unsigned i = 0; i < 100 && fd == SYS_EEXIST; ++i) {
        dest[10] = '0' + i / 10; dest[11] = '0' + i % 10;
        fd = sys_open(dest, O_WRONLY | O_CREAT | O_EXCL);
    }
    if (fd < 0) return fd;
    if (final_lf) doc[len] = '\n';
    unsigned n = len + final_lf;
    int e = nn_write_all(fd, doc, n);
    int c = sys_close(fd);
    if (e >= 0) e = c;
    if (!e) {
        fd = sys_open(dest, O_RDONLY);
        e = fd < 0 ? fd : 0;
        unsigned at = 0;
        while (!e && at < n) {
            c = sys_read(fd, line, sizeof line < n - at ? sizeof line : n - at);
            if (c <= 0 || memcmp(line, doc + at, (unsigned)c)) e = SYS_EIO;
            else at += (unsigned)c;
        }
        if (fd >= 0) {
            if (!e && sys_read(fd, line, 1) != 0) e = SYS_EIO;
            c = sys_close(fd);
            if (!e) e = c;
        }
    }
    if (e < 0) sys_unlink(dest);
    return e;
}

static unsigned count_lines(void)
{
    unsigned n = 1;
    for (unsigned i = 0; i < len; ++i) n += doc[i] == '\n';
    return n;
}

static unsigned line_offset(unsigned row)
{
    unsigned i = 0;
    while (row && i < len) if (doc[i++] == '\n') --row;
    return i;
}

static unsigned line_end(unsigned start)
{
    while (start < len && doc[start] != '\n') ++start;
    return start;
}

/* No edit is applied until the child returned a complete printable record. */
__attribute__((noinline)) static int edit_line(unsigned from, unsigned to)
{
    memcpy(line, doc + from, to - from);
    line[to - from] = 0;
    int fds[2], status = 1;
    int e = sys_pipe(fds);
    if (e < 0) return e;
    menu_mouse_stop();
    gray_off();
    game_close();
    char *args[] = { "textinput", "-m", "95", "-l", "EDIT LINE", "--", 0, 0 };
    args[6] = line;
    struct nn_exec req = { "/bin/textinput", args, 7, -1, fds[1] };
    int pid = sys_exec(&req);
    sys_close(fds[1]);
    e = pid;
    if (pid > 0) {
        while ((e = sys_wait(pid, &status, NN_FOREVER)) == SYS_EINTR) sys_kill(pid);
        if (e >= 0) e = 0;
    }
    unsigned n = 0;
    if (!e && !status) {
        while (n < sizeof line && (e = sys_read(fds[0], line + n, sizeof line - n)) > 0) n += (unsigned)e;
        if (e >= 0) {
            if (!n || n == sizeof line || line[n - 1]) e = SYS_EIO;
            else {
                for (unsigned i = 0; i + 1 < n; ++i)
                    if ((uint8_t)line[i] < ' ' || (uint8_t)line[i] > '~') e = SYS_EIO;
            }
        }
    }
    sys_close(fds[0]);
    if (game_open(0)) return 2;               /* terminal/display could not be restored */
    menu_mouse_start();
    if (e < 0) return e;
    if (status == 1 || status == 130) return 0;   /* cancel, including SW_INT */
    if (status || !n) return SYS_EIO;
    unsigned repl = n - 1;
    if (len - (to - from) + repl + final_lf > DOC_MAX) return SYS_ENOSPC;
    if (repl == to - from && !memcmp(line, doc + from, repl)) return 0;
    memmove(doc + from + repl, doc + to, len - to);
    memcpy(doc + from, line, repl);
    len = len - (to - from) + repl;
    return 1;
}

/* USB keyboard digit keys and the board's keypad use different events. */
static unsigned usb_shortcuts;
static void edit_key(const struct nn_input_event *ev, unsigned action, uint32_t at)
{
    (void)action;
    (void)at;
    if (ev->type != NN_INPUT_KEY || !ev->value) return;
    unsigned code = ev->code;
    unsigned digit = code >= NN_KEY_1 && code < NN_KEY_1 + 9 ? code - NN_KEY_1 + 1 :
                     code >= 0x59 && code <= 0x61 ? code - 0x59 + 1 : 0;
    static const uint16_t actions[10] = { 0, GAME_QUIT, GAME_UP, GAME_LOUDER, 0, GAME_A, GAME_NEXT,
                                          GAME_FASTER, GAME_DOWN, GAME_QUIETER };
    usb_shortcuts |= actions[digit];
}

/* Mouse footer zones mirror keypad actions. */
static unsigned footer_action(void)
{
    unsigned x = (unsigned)mx / 4u;
    return x < 32 ? GAME_LOUDER : x < 64 ? GAME_FASTER : x < 96 ? GAME_QUIETER : GAME_QUIT;
}

int cmd_edit(int argc, char **argv)
{
    if (argc == 2 && !strcmp(argv[1], "--recover")) {
        int lcd = sys_open("/dev/lcd", O_WRONLY);
        if (lcd < 0) return 1;
        int e = usbedit_recover();
        sys_close(lcd);
        if (e < 0) printf("edit: USB recovery pending: %s\n", errstr(e));
        return e == SYS_EBUSY || e == SYS_ENODEV ? 3 : e < 0 ? 1 : 0;
    }
    if (argc != 2 || nn_normalize(argv[1], path)) {
        printf("usage: edit FILE.txt | edit --recover\n");
        return 2;
    }
    (void)error_note;
    int usb = nn_under_usb(path);
    if (nn_under_mount(path, "/dev", 4) || nn_under_mount(path, "/proc", 5)) return 2;
    if (game_open("edit")) return 2;
    int recovery = usb ? usbedit_recover() : 0;
    if (recovery < 0 && recovery != SYS_EAGAIN) {
        game_close();
        printf("edit: USB recovery pending: %s\n", errstr(recovery));
        return recovery == SYS_EBUSY || recovery == SYS_ENODEV ? 3 : 2;
    }
    len = 0;
    int e = open_doc(path);
    if (e < 0) {
        game_close();
        printf("edit: expected a readable ASCII/LF file (1 KiB, 95 columns): %s\n", errstr(e));
        return 2;
    }
    unsigned row = 0, top = 0;
    int dirty = 0, discard = 0, copy = 0;
    char copy_path[17];
    const char *note = recovery == SYS_EAGAIN ? "BAK CLEANUP PENDING" : "";
    usb_shortcuts = 0;
    game_pad_map(6, GAME_NEXT);
    game_watch(edit_key);
    menu_mouse_start();
    for (;;) {
        unsigned rows = count_lines(), pressed = game_pressed();
        pressed |= usb_shortcuts;
        usb_shortcuts = 0;
        if (pressed & GAME_UP && row) { --row; top = follow_row(top, row, 4); }
        if (pressed & GAME_DOWN && row + 1 < rows) { ++row; top = follow_row(top, row, 4); }
        int wheel = game_menu_wheel(), mouse = menu_input();
        top = scroll_top(top, rows, 4, -wheel);
        if (mouse & NN_MOUSE_RIGHT) pressed |= GAME_QUIT;
        if (mouse & NN_MOUSE_LEFT) {
            int hit = click_row(top, rows, 4, 12, 11);
            if (copy) {
                if (my / 4 >= 56) pressed |= mx / 4 < 64 ? GAME_QUIT : GAME_NEXT;
            } else if (discard) {
                if (my / 4 >= 56) pressed |= mx / 4 < 42 ? GAME_QUIT : mx / 4 < 87 ? GAME_A : GAME_QUIETER;
            }
            else if (my / 4 >= 56) pressed |= footer_action();
            else if (hit >= 0) { row = (unsigned)hit; pressed |= GAME_A; }
        }
        int exit_save = discard && (pressed & GAME_QUIETER);
        if (copy) {
            if (pressed & GAME_QUIT) { copy = 0; note = ""; }
            else if (pressed & GAME_NEXT) {
                int r = save_copy(copy_path);
                if (r < 0) note = "COPY FAILED";
                else {
                    strcpy(path, copy_path);
                    copy = dirty = usb = 0;
                    note = copy_path;
                }
            }
        } else if (exit_save) goto save;
        else if (discard) {
            if (pressed & GAME_A) break;
            if (pressed & GAME_QUIT) { discard = 0; note = ""; }
        } else if (pressed & GAME_QUIT) {
            if (!dirty) break;
            discard = 1;
            note = "SAVE BEFORE EXIT?";
        } else if (pressed & GAME_A) {
            unsigned pos = line_offset(row);
            e = edit_line(pos, line_end(pos));
            if (e == 2) return 2;
            if (e == 1) dirty = 1;
            note = e < 0 ? "LINE EDIT FAILED" : "";
        } else if (pressed & GAME_LOUDER) {
            if (len + final_lf == DOC_MAX) note = "FILE FULL";
            else {
                unsigned at = line_offset(row);
                memmove(doc + at + 1, doc + at, len - at);
                ++len;
                doc[at] = '\n';
                dirty = 1; note = ""; ++rows;
            }
        } else if (pressed & GAME_FASTER) {
            unsigned a = line_offset(row), b = line_end(a);
            if (b < len) ++b;
            else if (a) --a;
            if (b > a || (rows == 1 && final_lf)) {
                if (rows == 1) final_lf = 0;
                memmove(doc + a, doc + b, len - b);
                len -= b - a;
                dirty = 1; note = "";
                if (row >= --rows) row = rows ? rows - 1 : 0;
                if (!rows) rows = 1;
                top = follow_row(top, row, 4);
            }
        } else if (pressed & GAME_QUIETER) {
save:
            if (dirty) {
                menu_clear();
                menu_bar("EDIT*", "SAVING...");
                gray_show();
            }
            e = dirty ? save_doc(usb) : 0;
            if (exit_save && (!e || (usb && e == SYS_EAGAIN))) break;
            if (!e) { dirty = 0; note = "SAVED"; }
            else if (usb && e == SYS_EAGAIN) { dirty = 0; note = "SAVED; BAK PENDING"; }
            else if (usb && e == SYS_ENOTSUP) {
                copy = 1;
                discard = 0;
                note = "USB RENAME REFUSED";
            }
            else if (usb && (e == SYS_EBUSY || e == SYS_ENODEV)) note = "USB CHECK FILE/DRIVE";
            else note = "SAVE FAILED";
        }
        menu_clear();
        char title[24];
        menu_bar(dirty ? "EDIT*" : "EDIT", *note ? note : usb ? fit(title, path, 18, 1) : "5 EDIT LINE");
        unsigned at = line_offset(top);
        for (unsigned i = 0; i < 4 && top + i < rows; ++i) {
            unsigned end = line_end(at), n = end - at;
            if (n > 17) n = 17;
            memcpy(title, doc + at, n);
            title[n] = 0;
            menu_row((int)i, top + i == row, ICON_FILE, title, 0);
            at = end + 1;
        }
        menu_scroll(top, rows, 4, 12, 44);
        if (copy) {
            menu_footer("");
            game_text(4, 58, "1 BACK");
            game_text(65, 58, "6 COPY /HOME");
        } else if (discard) {
            menu_footer("");
            game_text(4, 58, "1 BACK");
            game_text(45, 58, "5 DISCARD");
            game_text(90, 58, "9 SAVE");
        } else {
            menu_footer("");
            game_text(3, 58, "3+LINE");
            game_text(35, 58, "7-ROW");
            game_text(66, 58, "9 SAVE");
            game_text(98, 58, "1 EXIT");
        }
        gray_show();
    }
    menu_mouse_stop();
    gray_off();
    game_close();
    return 0;
}
