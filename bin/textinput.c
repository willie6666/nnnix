/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "game.h"
#include "textedit.h"
#include "../lib/sys.h"
#include "nnnix.h"
#include "nngray4.h"
#include "../lib/string.h"
static struct textedit edit;
static int result, dirty, invalid;
static unsigned first;
static uint8_t mx, my, mouse, buttons, gray_mouse, phase_x, phase_y;
/* Shared coordinates and page masks for the nine phone-key interiors. */
static const uint8_t key_left[] = {0,43,86,0,43,86,0,43,86};
static const uint8_t key_top[] = {24,24,24,34,34,34,44,44,44};
static const uint8_t tile_rows[3][4] = {
    {0xfe,0,0,0}, {0,0xf8,0x03,0}, {0,0,0xe0,0x0f}
};

static int bound(int n, int max) { return n < 0 ? 0 : n > max ? max : n; }
static void mouse_event(const struct nn_input_event *ev, uint32_t now);

static void event(const struct nn_input_event *ev, unsigned action, uint32_t now)
{
    (void)action;
    if (!result && ev->type == NN_INPUT_MOUSE) { mouse_event(ev, now); return; }
    if (result || (ev->type != NN_INPUT_PAD && (ev->type != NN_INPUT_KEY || !ev->value))) return;
    int confirm = ev->type == NN_INPUT_KEY ? ev->code == NN_KEY_ENTER
                : !ev->value && edit.screen == TE_MENU && ev->code == 5 && edit.down == 5;
    result = textedit_event(&edit, ev, now);
    invalid = confirm && result == TE_EDIT;
    dirty = 1;
}
/* Mouse activation goes through the same validated keyboard/keypad paths.
 * A click on a phone cell is a tap, so consecutive clicks still multi-tap. */
static void mouse_key(unsigned key, int pad, int hold, uint32_t now)
{
    /* Do not release a physical keypad press or replace its hold timing. */
    if (edit.down) return;
    struct nn_input_event ev = { .type = pad ? NN_INPUT_PAD : NN_INPUT_KEY,
                                .code = (uint8_t)key, .value = 1,
                                .ch = !pad && key == NN_KEY_SPACE ? ' ' : 0, .ms = (uint16_t)now };
    if (pad) {
        textedit_event(&edit, &ev, now);
        if (hold) edit.down_ms = now - 500u;
        ev.value = 0;
    }
    event(&ev, 0, now);
}
static void mouse_event(const struct nn_input_event *ev, uint32_t now)
{
    unsigned click = ev->code & ~buttons;
    buttons = ev->code;
    int x = bound(mx + ev->dx, 127), y = bound(my + ev->dy, 63);
    if (!mouse || (!gray_mouse && (mx != x || my != y))) dirty = 1;
    mx = (uint8_t)x; my = (uint8_t)y; mouse = 1;
    if (click & NN_MOUSE_RIGHT) { mouse_key(1, 1, 1, now); return; }
    if (!(click & NN_MOUSE_LEFT)) return;
    if (y < 7 && x >= 102) { mouse_key(1, 1, 1, now); return; }
    if (y >= 55) {
        unsigned column = 0;
        for (; x >= 21; x -= 21) ++column;
        switch (column) {
        case 0: mouse_key(1, 1, 1, now); return;
        case 1: mouse_key(NN_KEY_BACKSPACE, 0, 0, now); return;
        case 2: if (edit.screen == TE_TYPING && (edit.mode != TE_TEXT || edit.layer == TE_DIGITS))
                    mouse_key(2, 1, 1, now);
                return;
        case 3: if (edit.screen == TE_TYPING && edit.mode == TE_IPV4) mouse_key(3, 1, 1, now);
                return;
        case 4: mouse_key(NN_KEY_ENTER, 0, 0, now); return;
        default: mouse_key(NN_KEY_ESC, 0, 0, now); return;
        }
    }
    for (unsigned k = 0; k < 9; ++k) {
        if ((unsigned)(y - key_top[k]) >= 9 || (unsigned)(x - key_left[k]) >= 41) continue;
        unsigned key = k + 1;
        if (key == 1 && edit.screen == TE_TYPING && edit.mode == TE_TEXT && edit.layer != TE_DIGITS)
            mouse_key(NN_KEY_SPACE, 0, 0, now);  /* one click even with a pending letter */
        else mouse_key(key, 1, 0, now);
        return;
    }
}
static __attribute__((noinline)) void cursor_page(uint8_t *out, unsigned x, int dy)
{
    if (dy < -2 || dy > 9) return;
    /* Clip the same five-pixel crosshair into this page. */
    uint8_t mask = dy < 2 ? (uint8_t)(31u >> (2 - dy)) : (uint8_t)(31u << (dy - 2));
    out[x] ^= mask;
    if ((unsigned)dy < 8u)
        for (int i = -2; i <= 2; ++i)
            if (i && x + (unsigned)i < GAME_W) out[x + (unsigned)i] ^= (uint8_t)(1u << dy);
}

/* Only the mode badge and focused key are gray. Composite those rectangles
 * into the scan page, using the launcher's three-phase masks. No extra
 * 1 KiB plane is needed. The draft and legends stay solid. */
static unsigned drawn_key;
#ifdef NNNIX_HOST
void textinput_phase_page(uint8_t *out, const uint8_t *base, unsigned page, unsigned phase)
#else
static void textinput_phase_page(uint8_t *out, const uint8_t *base, unsigned page, unsigned phase)
#endif
{
    const uint8_t (*m)[8] = nngray4_phase_masks[phase];
    memcpy(out, base + 128u * page, 128);
    if (page == 0)
        for (unsigned x = 104; x < 127; ++x)
            out[x] |= m[0][x & 7u] & 0x3eu;
    if (drawn_key && page - 3u <= 3u) {
        unsigned k = drawn_key - 1u, left = key_left[k] + 2u;
        unsigned rows = tile_rows[k >= 6 ? 2 : k >= 3][page - 3u];
        if (rows)
            for (unsigned x = left; x < left + 37u; ++x)
                out[x] &= (uint8_t)(~rows | m[1][x & 7u]);
    }
    /* Snapshot movement at phase zero; all three frames use the same
     * crosshair, independent of gray shades and the base menu redraw. */
    if (gray_mouse && phase_y < 64) cursor_page(out, phase_x, (int)phase_y - (int)(8u * page));
}

static void draw(const char *title)
{
    static const char *const action[9] = {"BACK", "DEL", "abc", "SYM", "OK", "123", "ABC", "EDIT", "EXIT"};
    static const char *const cursors[9] = {"TYPE", "HOME", "", "<", "DEL", ">", "FWD", "END", "MENU"};
    unsigned digits = edit.mode != TE_TEXT || edit.layer == TE_DIGITS;
    unsigned active = (const uint8_t[]){3, 7, 6, 4}[edit.layer];
    drawn_key = edit.down;
    game_clear();
    game_text(1, 1, mouse && invalid ? "INVALID VALUE" : title);
    game_box(102, 0, 26, 7);
    game_text(106, 1, edit.screen == TE_CURSOR ? "EDIT" :
                       edit.mode == TE_IPV4 ? "IP" : digits ? "123" : action[active - 1]);
    game_box(0, 7, 128, 15);
    if (first + 20 > edit.len) first = edit.len > 20 ? edit.len - 20 : 0;
    if (edit.cursor < first) first = edit.cursor;
    if (edit.cursor > first + 20) first = edit.cursor - 20;
    unsigned shown = edit.len - first;
    if (shown > 20) shown = 20;
    char visible[21];
    memcpy(visible, edit.buf + first, shown);
    visible[shown] = 0;
    game_big(2, 10, visible);
    int caret = 2 + 6 * (int)(edit.cursor - first);
    game_fill(caret, 18, 4, 1, 1);
    for (unsigned k = 0; k < 9; ++k) {
        int x = key_left[k], y = key_top[k];
        char group[5] = {0};
        const char *caption = group;
        if (edit.screen == TE_MENU)
            caption = edit.mode != TE_TEXT && (k == 2 || k == 3 || k == 5 || k == 6) ? "" : action[k];
        else if (edit.screen == TE_CURSOR) caption = cursors[k];
        else if (digits) caption = k == 0 ? "MENU" : k == 1 ? ">0" : k == 2 && edit.mode == TE_IPV4 ? ">." : "";
        else if (k == 0) caption = "SPACE";
        else if (edit.layer == TE_SYMBOLS) caption = textedit_symbols[k - 1];
        else {
            caption = textedit_letters[k - 1];
            if (edit.layer == TE_UPPER) {
                for (unsigned j = 0; caption[j]; ++j) group[j] = (char)(caption[j] - 32);
                caption = group;
            }
        }
        char key[2] = {(char)('1' + k), 0};
        int down = edit.down == k + 1;
        game_box(x, y, 41, 9);
        game_text(x + 3, y + 2, key);
        game_text(x + 12, y + 2, caption);
        if (edit.screen == TE_MENU && edit.mode == TE_TEXT && k + 1 == active)
            game_fill(x + 12, y + 7, (int)strlen(caption) * 4 - 1, 1, 1);
        if (down) {
            uint8_t *frame = game_fb() + 3 * GAME_W + x + 2;
            const uint8_t *mask = tile_rows[k >= 6 ? 2 : k >= 3];
            for (unsigned page = 0; page < 4; ++page, frame += GAME_W)
                if (mask[page])
                    for (unsigned col = 0; col < 37; ++col) frame[col] ^= mask[page];
        }
    }
    if (mouse) {
        static const char *const tools[] = {"MENU", "DEL", "", "", "OK", "X"};
        for (int i = 0; i < 6; ++i) {
            int x = i * 21;
            game_box(x, 55, i == 5 ? 23 : 21, 9);
            game_text(x + 2, 57, i == 2 && digits && edit.screen == TE_TYPING ? "0" :
                      i == 3 && edit.mode == TE_IPV4 && edit.screen == TE_TYPING ? "." : tools[i]);
        }
        if (!gray_mouse)
            for (unsigned p = 0; p < 8; ++p)
                cursor_page(game_fb() + p * GAME_W, mx, (int)my - (int)(8u * p));
    } else game_text(1, 56, invalid ? (edit.mode == TE_IPV4 ? "NEED A VALID IPV4 ADDRESS" : edit.mode == TE_PORT ? "PORT: 1-65535" : "ENTER AT LEAST ONE DIGIT") :
              edit.screen == TE_CURSOR ? "5 DEL / 7 FORWARD DEL" :
              edit.screen == TE_MENU ? "5 OK / 8 EDIT / 9 CANCEL" :
              digits ? "HOLD 1 MENU  > = HOLD" : "HOLD 1 MENU / 8 FOR EDIT");
}
static int textinput_edit(char *value, unsigned cap, unsigned mode, const char *title)
{
    textedit_init(&edit, value, cap, mode);
    first = edit.len > 20 ? edit.len - 20 : 0;
    dirty = 1;
    mouse = buttons = 0;
    mx = 112; my = 3;
    result = invalid = 0;
#if defined(SIM_VOX_EXTERNAL) && !defined(SIM_VOX_SETUP)
    if (game_editor_frame(1)) return -1;
    sys_lseek(game_lcd_fd(), 0, SEEK_SET);
#endif
    struct nngray4 *gray = sys_alloc(sizeof *gray);
    if (gray && nngray4_start(gray, game_lcd_fd()) < 0) { sys_free(gray); gray = 0; }
    gray_mouse = gray != 0;
    game_watch(event);
    while (!result) {
        game_poll();
        if (nn_interrupted()) result = TE_CANCEL;
        if (result) break;
        if (dirty && (!gray || gray->phase == 0)) {
            dirty = 0;
            draw(title);
            if (!gray) game_show_until(sys_uptime() + 20);
        } else if (!gray) game_wait_until(sys_uptime() + 20);
        if (gray && !gray->phase) { phase_x = mx; phase_y = mouse ? my : 255; }
        if (gray && nngray4_show_pages(gray, textinput_phase_page, game_fb()) < 0) {
            nngray4_stop(gray);
            sys_lseek(game_lcd_fd(), 0, SEEK_SET);
            sys_free(gray);
            gray = 0;
            gray_mouse = 0;
            dirty = 1;
        }
    }
    if (gray) { nngray4_stop(gray); sys_free(gray); }
    gray_mouse = 0;
    game_watch(0);
#if defined(SIM_VOX_EXTERNAL) && !defined(SIM_VOX_SETUP)
    game_editor_frame(0);
#endif
    return result;
}

int cmd_textinput(int argc, char **argv)
{
    static char buf[128];
    unsigned mode = TE_TEXT, max = sizeof buf - 1;
    int i = 1;
    const char *title = "Text input";
    for (; i < argc && argv[i][0] == '-' && argv[i][1] && !argv[i][2]; ++i) {
        switch (argv[i][1]) {
        case 'n': mode = TE_NUMBER; break;
        case 'p': mode = TE_PORT; break;
        case 'i': mode = TE_IPV4; break;
        case 't': mode = TE_TEXT; break;
        case 'm': {
            if (++i == argc) return 2;
            const char *p = argv[i];
            max = 0;
            while ((unsigned)(*p - '0') <= 9 && max < sizeof buf)
                max = max * 10 + (unsigned)(*p++ - '0');
            if (*p || !max || max >= sizeof buf) return 2;
            break;
        }
        case 'l':
            if (++i == argc || strlen(argv[i]) > 24) return 2;
            title = argv[i];
            for (const char *p = title; *p; ++p)
                if (!textedit_accept(TE_TEXT, *p)) return 2;
            break;
        case '-': ++i; goto initial;
        default: goto initial;
        }
    }
initial:
    if (argc > i + 1 || (i < argc && strlen(argv[i]) > max)) return 2;
    buf[0] = 0;
    if (i < argc) {
        for (const char *p = argv[i]; *p; ++p)
            if (!textedit_accept(mode, *p)) return 2;
        strcpy(buf, argv[i]);
    }
    if (game_open(0)) return 2;
    int status = textinput_edit(buf, max + 1, mode, title);
    game_close();
    if (status != TE_CONFIRM) return status < 0 ? 2 : 1;
    unsigned total = edit.len + 1;
    for (unsigned n = 0; n < total;) {
        int w = sys_write(1, buf + n, total - n);
        if (w <= 0) return 2;
        n += (unsigned)w;
    }
    return 0;
}
