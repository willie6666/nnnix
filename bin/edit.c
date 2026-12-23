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
static struct nn_fileguard document;

static int open_doc(const char *p)
{
    struct nn_stat st;
    struct nn_fileguard start;
    int usb = nn_under_usb(p);
    int e = sys_stat(p, &st);
    if (e < 0) return e;
    if (st.type != NN_TYPE_FILE || st.size > DOC_MAX) return SYS_EINVAL;
    e = sys_fileguard(p, &start);
    if (e < 0) return e;
    if (!!start.media != usb || start.size != st.size) return SYS_EBUSY;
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
    e = sys_fileguard(p, &document);
    if (e < 0) return e;
    if (document.media != start.media || document.revision != start.revision ||
        document.size != start.size || document.path_tag != start.path_tag) return SYS_EBUSY;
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
        int e = usbedit_save(path, document.media, saved_crc, saved_len, doc, n);
        if (!e || e == SYS_EAGAIN) {
            saved_crc = usbedit_crc(0, doc, n);
            saved_len = n;
        }
        return e;
    }
    if (final_lf) doc[len] = '\n';
    return sys_replacefile(path, &document, doc, len + final_lf);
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

/* USB keyboard digit keys and the board's keypad use different events. The
 * keypad's 6 is GAME_RIGHT, as the arrow and D are, which must not add lines:
 * a line below has an action of its own, which only the two 6 keys give. */
#define ADD_BELOW GAME_BAG
static unsigned usb_shortcuts;
static void edit_key(const struct nn_input_event *ev, unsigned action, uint32_t at)
{
    (void)action;
    (void)at;
    if (!ev->value) return;
    unsigned code = ev->code;
    if (ev->type == NN_INPUT_PAD && code == 6) usb_shortcuts |= ADD_BELOW;
    if (ev->type != NN_INPUT_KEY) return;
    unsigned digit = code >= NN_KEY_1 && code < NN_KEY_1 + 9 ? code - NN_KEY_1 + 1 :
                     code >= 0x59 && code <= 0x61 ? code - 0x59 + 1 : 0;
    static const uint16_t actions[10] = { 0, GAME_QUIT, GAME_UP, GAME_LOUDER, 0, GAME_A, ADD_BELOW,
                                          GAME_FASTER, GAME_DOWN, GAME_QUIETER };
    usb_shortcuts |= actions[digit];
}

/* Mouse footer zones mirror keypad actions. */
static unsigned footer_action(void)
{
    unsigned x = (unsigned)mx / 4u;
    return x < 19 ? GAME_LOUDER : x < 48 ? ADD_BELOW : x < 73 ? GAME_FASTER : x < 102 ? GAME_QUIETER : GAME_QUIT;
}

int cmd_edit(int argc, char **argv)
{
    if (argc == 2 && !strcmp(argv[1], "--recover")) {
        int lcd = sys_open("/dev/lcd", O_WRONLY);
        if (lcd < 0) return 1;
        int e = usbedit_recover();
        sys_close(lcd);
        if (e == SYS_ENOSYS) { puts("edit: update firmware for USB recovery"); return 4; }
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
        if (recovery == SYS_ENOSYS) { puts("edit: update firmware for USB recovery"); return 4; }
        printf("edit: USB recovery pending: %s\n", errstr(recovery));
        return recovery == SYS_EBUSY || recovery == SYS_ENODEV ? 3 : 2;
    }
    len = 0;
    int e = open_doc(path);
    if (e < 0) {
        game_close();
        if (e == SYS_ENOSYS) { puts("edit: update firmware for safe editing"); return 4; }
        printf("edit: expected a readable ASCII/LF file (1 KiB, 95 columns): %s\n", errstr(e));
        return 2;
    }
    unsigned row = 0, top = 0;
    int dirty = 0, discard = 0;
    const char *note = recovery == SYS_EAGAIN ? "BAK CLEANUP PENDING" : "";
    usb_shortcuts = 0;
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
            if (discard) {
                if (my / 4 >= 56) pressed |= mx / 4 < 42 ? GAME_QUIT : mx / 4 < 87 ? GAME_A : GAME_QUIETER;
            }
            else if (my / 4 >= 56) pressed |= footer_action();
            else if (hit >= 0) { row = (unsigned)hit; pressed |= GAME_A; }
        }
        int exit_save = discard && (pressed & GAME_QUIETER);
        if (exit_save) goto save;
        if (discard) {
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
        } else if (pressed & (GAME_LOUDER | ADD_BELOW)) {   /* a blank line, then selected */
            if (len + final_lf == DOC_MAX) note = "FILE FULL";
            else {
                unsigned at = line_offset(row);
                if (pressed & ADD_BELOW) { at = line_end(at); ++row; }
                memmove(doc + at + 1, doc + at, len - at);
                ++len;
                doc[at] = '\n';
                dirty = 1; note = ""; ++rows;
                top = follow_row(top, row, 4);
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
            else if (usb && e == SYS_EAGAIN) { dirty = 0; note = "SAVED; CLEANUP PENDING"; }
            else if (e == SYS_ENOSYS) note = "UPDATE FIRMWARE";
            else if (!usb && (e == SYS_EBUSY || e == SYS_ENOENT)) note = "FILE CHANGED; NOT SAVED";
            else if (usb && e == SYS_ENOTSUP) note = "USB RENAME REFUSED";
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
        if (discard) {
            menu_footer("");
            game_text(4, 58, "1 BACK");
            game_text(45, 58, "5 DISCARD");
            game_text(90, 58, "9 SAVE");
        } else {
            menu_footer("");
            game_text(1, 58, "3+UP");
            game_text(22, 58, "6+DOWN");
            game_text(51, 58, "7 DEL");
            game_text(76, 58, "9 SAVE");
            game_text(105, 58, "1 EXIT");
        }
        gray_show();
    }
    menu_mouse_stop();
    gray_off();
    game_close();
    return 0;
}
