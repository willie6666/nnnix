/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "game.h"
#include "textedit.h"
#include "../lib/sys.h"
#include "nnnix.h"
#include "../lib/string.h"
static char buf[128];
static struct textedit edit;
static int result, dirty;
static void event(const struct nn_input_event *ev, unsigned action, uint32_t now)
{
    (void)action;
    if (!result) result = textedit_event(&edit, ev, now);
    if (ev->type == NN_INPUT_PAD || ev->type == NN_INPUT_KEY) dirty = 1;
}
int cmd_textinput(int argc, char **argv)
{
    unsigned mode = TE_TEXT;
    int i = 1;
    if (i < argc && !strcmp(argv[i], "-n")) { mode = TE_NUMBER; ++i; }
    else if (i < argc && !strcmp(argv[i], "-i")) { mode = TE_IPV4; ++i; }
    else if (i < argc && (!strcmp(argv[i], "-t") || !strcmp(argv[i], "--"))) ++i;
    if (argc > i + 1 || (i < argc && strlen(argv[i]) >= sizeof buf)) return 2;
    buf[0] = 0;
    if (i < argc) {
        for (const char *p = argv[i]; *p; ++p)
            if (!textedit_accept(mode, *p)) return 2;
        strcpy(buf, argv[i]);
    }
    textedit_init(&edit, buf, sizeof buf, mode);
    dirty = 1;
    result = 0;
    if (game_open(0)) return 2;
    game_watch(event);
    while (!result) {
        game_poll();
        if (nn_interrupted()) result = TE_CANCEL;
        if (dirty && !result) {
            dirty = 0;
            game_clear();
            game_text(0, 0, "Text input");
            game_big(0, 16, buf + (edit.len > 21 ? edit.len - 21 : 0));
            game_text(0, 41, textedit_reference(&edit));
            game_text(0, 56, "USB ENTER: OK  ESC: BACK");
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
