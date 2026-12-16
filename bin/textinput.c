/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "game.h"
#include "textedit.h"
#include "../lib/sys.h"
#include "nnnix.h"
#include "../lib/string.h"
static char buf[128];
static struct textedit edit;
static int result, dirty, invalid;
static void event(const struct nn_input_event *ev, unsigned action, uint32_t now)
{
    (void)action;
    if (result || (ev->type != NN_INPUT_PAD && (ev->type != NN_INPUT_KEY || !ev->value))) return;
    int confirm = ev->type == NN_INPUT_KEY ? ev->code == NN_KEY_ENTER
                : !ev->value && edit.actions && ev->code == 5 && edit.down == 5;
    result = textedit_event(&edit, ev, now);
    invalid = confirm && result == TE_EDIT;
    dirty = 1;
}
/* The panel is 1-bit. A fixed 2x2 pattern gives a pale (25%) or dark
 * (75%) surface in the same frame, without another buffer or timed PWM. */
static void shade(int x, int y, int w, int h, int dark)
{
    for (int j = y; j < y + h; ++j)
        for (int i = x; i < x + w; ++i)
            if (((i | j) & 1) == 0 ? !dark : dark) game_pixel(i, j, 1);
}

static void draw(const char *title)
{
    static const char upper[8][5] = {"ABC", "DEF", "GHI", "JKL", "MNO", "PQRS", "TUV", "WXYZ"};
    static const char *const action[9] = {"BACK", "DEL", "MODE", "SYM", "OK", "", "", "", "EXIT"};
    unsigned digits = edit.mode != TE_TEXT || (edit.layer == 2 && !edit.symbols);
    game_clear();
    game_text(1, 1, title);
    shade(101, 0, 27, 7, 0);
    game_fill(105, 1, 13, 5, 0);
    game_text(106, 1, edit.mode == TE_IPV4 ? "IP" : digits ? "123" : edit.symbols ? "SYM" : edit.layer ? "ABC" : "abc");
    game_box(0, 7, 128, 15);
    game_big(2, 10, buf + (edit.len > 20 ? edit.len - 20 : 0));
    int caret = 2 + 6 * (edit.len > 20 ? 20 : (int)edit.len);
    game_fill(caret, 18, 4, 1, 1);
    for (unsigned k = 0; k < 9; ++k) {
        int x = (int)(k % 3) * 43, y = 24 + (int)(k / 3) * 10;
        char group[5] = {0};
        const char *caption = group;
        if (edit.actions) caption = (k == 2 || k == 3) && edit.mode != TE_TEXT ? "" : action[k];
        else if (digits) caption = k == 0 ? "MENU" : k == 1 ? ">0" : k == 2 && edit.mode == TE_IPV4 ? ">." : "";
        else if (k == 0) caption = "SPACE";
        else if (edit.symbols) caption = textedit_symbols[k - 1];
        else for (unsigned j = 0; upper[k - 1][j]; ++j)
            group[j] = (char)(upper[k - 1][j] + (edit.layer ? 0 : 32));
        char key[2] = {(char)('1' + k), 0};
        int down = edit.down == k + 1;
        game_box(x, y, 41, 9);
        shade(x + 1, y + 1, 39, 7, down);
        /* Solid backing at the 3x5 legends preserves contrast. */
        game_fill(x + 2, y + 1, 5, 7, 0);
        int width = (int)strlen(caption) * 4;
        if (width) game_fill(x + 11, y + 1, width + 1, 7, 0);
        game_text(x + 3, y + 2, key);
        game_text(x + 12, y + 2, caption);
        if (down) {
            for (int row = y + 1; row < y + 8; ++row) {
                for (int col = x + 2; col < x + 7; ++col)
                    game_pixel(col, row, !game_get(col, row));
                if (width) for (int col = x + 11; col < x + 12 + width; ++col)
                    game_pixel(col, row, !game_get(col, row));
            }
        }
    }
    game_text(1, 56, invalid ? (edit.mode == TE_IPV4 ? "NEED A VALID IPV4 ADDRESS" : "ENTER AT LEAST ONE DIGIT") :
              edit.actions ? (edit.mode == TE_TEXT ? "4 SYM / 5 OK / 9 CANCEL" : "5 OK / 9 CANCEL") :
              digits ? "HOLD 1 MENU  > = HOLD" : "HOLD 1 MENU  USB ENTER / ESC");
}
int cmd_textinput(int argc, char **argv)
{
    unsigned mode = TE_TEXT;
    int i = 1;
    const char *title = "Text input";
    while (i < argc) {
        if (!strcmp(argv[i], "-n")) mode = TE_NUMBER;
        else if (!strcmp(argv[i], "-i")) mode = TE_IPV4;
        else if (!strcmp(argv[i], "-t")) mode = TE_TEXT;
        else if (!strcmp(argv[i], "-l")) {
            if (++i == argc || strlen(argv[i]) > 24) return 2;
            title = argv[i];
            for (const char *p = title; *p; ++p)
                if (!textedit_accept(TE_TEXT, *p)) return 2;
        } else {
            if (!strcmp(argv[i], "--")) ++i;
            break;
        }
        ++i;
    }
    if (argc > i + 1 || (i < argc && strlen(argv[i]) >= sizeof buf)) return 2;
    buf[0] = 0;
    if (i < argc) {
        for (const char *p = argv[i]; *p; ++p)
            if (!textedit_accept(mode, *p)) return 2;
        strcpy(buf, argv[i]);
    }
    textedit_init(&edit, buf, sizeof buf, mode);
    dirty = 1;
    result = invalid = 0;
    if (game_open(0)) return 2;
    game_watch(event);
    while (!result) {
        game_poll();
        if (nn_interrupted()) result = TE_CANCEL;
        if (dirty && !result) {
            dirty = 0;
            draw(title);
            game_show_until(sys_uptime() + 20);
        } else if (!result) game_wait_until(sys_uptime() + 20);
    }
    game_watch(0);
    game_close();
    if (result != TE_CONFIRM) return 1;
    unsigned total = edit.len + 1;
    for (unsigned n = 0; n < total;) {
        int w = sys_write(1, buf + n, total - n);
        if (w <= 0) return 2;
        n += (unsigned)w;
    }
    return 0;
}
