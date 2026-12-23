/* SPDX-License-Identifier: GPL-3.0-or-later */
/* On-board launcher. The daemon handles button edges and painting. All file
 * operations run in a throwaway task, so a slow drive cannot stall kd. */
#include "menu.h"
#include "menu_api.h"
#ifdef MENU_EXTERNAL
#include "xip.h"
#endif
#include "console.h"
#include "exec.h"
#include "input.h"
#include "kmem.h"
#include "launch.h"
#include "modules.h"
#include "task.h"
#include "../arch/nuc140/arch.h"
#include "../drivers/font3x5.h"
#include "../drivers/font5x7.h"
#include "../drivers/lcd.h"
#include "../drivers/spiflash.h"
#include "../drivers/uart.h"
#include "../fs/vfs.h"
#include "../lib/fmt.h"
#include "../lib/string.h"
#include "../net/net.h"

enum { HOME, GAMES, APPS, SHELL, NETWORK, DEVICES, SYSTEM,
       TIMER, KEYS, DETAILS, STATIC_IP, CONFIRM, PINS, ABOUT, SERVICES };
#ifndef NNNIX_MENU_NXE
/* Slide from the launcher: audible (slide itself starts silent) and, with
 * no mouse or keyboard attached, VR1 setting the pitch (keypad 6 changes it).
 * Slide opens its own menu of folders and songs, kept in /etc/slide. */
static uint8_t slide_knob = 1;
/* Games: five rows, four shown at a time. Vox opens its server screen, a
 * program of its own, which then starts /bin/vox. Apps has five rows too. */
static const char *const games[] = { "/bin/slide", "/bin/snake", "/bin/tetris", "/bin/flappy", "/bin/voxsetup" };

static const char *menu_program(const struct menu *m)
{
    return m->page != APPS ? games[m->row] :
           m->row == 4 ? "/bin/clock" : m->row == 3 ? "/bin/picker" : "/bin/play";
}

void menu_worker(void *arg)
{
    struct menu *m = arg;
    task_exit(launch_load(menu_program(m)));
}

int menu_finish_load(const struct menu *m)
{
    const char *file = menu_program(m);
    char *argv[] = { (char *)file + 5, "-v", "7", "-k", 0 };
    int argc = 1;
    if (m->page == APPS) {
        if (m->row == 3) { argv[1] = "--open"; argv[2] = "/"; argc = 3; }
        else if (!m->row) argv[0] = "play-browser";
    }
    else if (!m->row) argc = 3 + slide_knob;
    struct nn_exec req = { file, argv, argc, -1, -1 };
    int pid = launch_finish(&req);
    return pid < 0 ? pid : 0;
}

static uint8_t *octet(struct menu *m)
{
    unsigned i = m->field;
    return i < 4 ? m->edit.ip+i : i < 8 ? m->edit.mask+(i-4) :
           i < 12 ? m->edit.gw+(i-8) : m->edit.dns+(i-12);
}

__attribute__((noinline)) static unsigned wrap(unsigned i, int dir, unsigned n)
{
    return dir < 0 ? (i ? i-1 : n-1) : (i+1 == n ? 0 : i+1);
}

static unsigned entries(unsigned page)
{
    return page == GAMES || page == APPS ? 5 : 4;
}

int menu_key(struct menu *m, int k)
{
    int dir = k == 2 || k == 4 ? -1 : k == 6 || k == 8 ? 1 : 0;
    unsigned r = m->row;
    if (m->error) { m->error = 0; return MENU_IDLE; }
    if (m->page == KEYS && k != 10) { m->last_key = k; return MENU_IDLE; }
    if (k == 1 || k == 10) {
        m->running = 0;
        if (m->page == CONFIRM && r == 2) m->page = STATIC_IP;
        else if (m->page > SYSTEM) m->page = m->tile + 1;
        else m->page = HOME;
        return MENU_IDLE;
    }
    switch (m->page) {
    case HOME:
        if (k == 2 || k == 8) m->tile = (m->tile + 3) % 6;
        if (k == 4 || k == 6) m->tile = wrap(m->tile, dir, 6);
        if (k == 5) {
            if (m->tile+1 == SHELL) return MENU_SHELL;
            m->page = m->tile+1;
            m->row = m->first = 0;
        }
        break;
    case TIMER:
        if (k == 5) {
            if (m->running) m->timer.elapsed += jiffies - m->timer.start;
            else m->timer.start = jiffies;
            m->running ^= 1;
        } else if (k == 9) { m->timer.elapsed = 0; m->running = 0; }
        break;
    case PINS:
        if (dir) m->row = wrap(r, dir, 4);
        break;
    case STATIC_IP:
        if (k == 4 || k == 6) m->field = wrap(m->field, dir, 16);
        if (k == 2 || k == 8 || k == 3 || k == 9)
            *octet(m) += k == 2 ? 1 : k == 8 ? -1 : k == 3 ? 10 : -10;
        if (k == 5) {
            if (m->edit.mask[0] && net_valid_host(m->edit.ip, m->edit.mask)) m->page = CONFIRM;
            else m->error = SYS_EINVAL;
        }
        break;
    case CONFIRM:
        if (k == 5) {
            m->error = net_config(&m->edit, r == 1 ? NN_NET_DHCP : NN_NET_SET);
            m->page = NETWORK;
        }
        break;
    case SERVICES:
        if (dir) m->field ^= 1;
        if (k == 5) {
            struct nn_netcfg c;
            net_config(&c, NN_NET_GET);
            c.services ^= m->field ? NN_SVC_HTTPD : NN_SVC_TELNETD;
            m->error = net_config(&c, NN_NET_SERVICES);
        }
        break;
    case DETAILS:
        if (dir) m->field ^= 1;
        break;
    case ABOUT: break;
    default:
        if (dir) {
            m->row = wrap(r, dir, entries(m->page));
            if (m->row == 0) m->first = 0;
            if (m->row == 4) m->first = 1;
        }
        if (k != 5) break;
        m->field = 0;
        if (r < m->first || r >= m->first + 4u) {
            m->first = r == 4;         /* keyboard confirm first brings a hidden selection back */
            break;
        }
        if (m->page == GAMES) return MENU_LOAD;
        if (m->page == APPS) {
            if (r == 0 || r >= 3) return MENU_LOAD;
            m->page = r == 1 ? TIMER : KEYS;
            m->running = m->last_key = 0;
            m->timer.elapsed = 0;
        } else if (m->page == NETWORK) {
            static const uint8_t next[] = { DETAILS, CONFIRM, STATIC_IP, SERVICES };
            if (r == 2) net_config(&m->edit, NN_NET_GET);
            m->page = next[r];
        } else if (m->page == DEVICES) m->page = PINS;
        else if (r == 0) m->page = ABOUT;
        else if (r == 1) return MENU_FONT;
        else if (r == 2) {
            int n = console_history(-1);
            console_history(n == 0 ? 512 : n == 512 ? 1024 : 0);
        } else slide_knob ^= 1;
    }
    return MENU_IDLE;
}

/* The item under the pointer becomes the selected one. */
static void hover(struct menu *m)
{
    int x = m->px / 4, y = m->py / 4, i = (y - 12) / 11;
    if (y < 12 || y >= 56) return;
    if (m->page == HOME) { m->tile = (uint8_t)(x / 43 + 3 * (y >= 34)); return; }
    if (m->page > SYSTEM || m->page == SHELL) return;
    if (m->first + (unsigned)i < entries(m->page)) m->row = (uint8_t)(m->first + (unsigned)i);
}

int menu_mouse(struct menu *m, int b, int dx, int dy, int wheel)
{
    int x = m->px + dx, y = m->py + dy, pressed = b & ~m->buttons;
    m->px = (uint16_t)(x < 0 ? 0 : x > 511 ? 511 : x);
    m->py = (uint16_t)(y < 0 ? 0 : y > 255 ? 255 : y);
    m->buttons = (uint8_t)b;
    if (wheel && !pressed) {
        if (dx || dy) m->pointer = 1;
        if (entries(m->page) == 5 && !m->busy && !m->error) m->first = wheel < 0;
        return 0;
    }
    m->pointer = 1;
    if (pressed & 2) return 1;
    if (!m->busy && !m->error) hover(m);
    return pressed & 1 ? (m->py < 48 ? 1 : 5) : 0;
}

/* Draw the same layout into the LCD's native pages and the diagnostic
 * transcript. Shapes and type are painted in a shade (ink): 0 white, 1 light
 * gray, 2 dark gray, 3 black; INVERT flips what is under them. The selected
 * item is a black shape with white type on it. */
#endif /* !NNNIX_MENU_NXE */

enum { WHITE, LIGHT, DARK, BLACK, INVERT };

struct canvas {
#ifdef NNNIX_MENU_NXE
    const struct menu_api *api;
#endif
    uint8_t *plane[2]; char *text; size_t left; uint8_t ink;
};

static void dot(struct canvas *c, unsigned x, unsigned y)
{
    if (x >= 128 || y >= 64) return;
    unsigned i = 128*(y/8)+x, ink = c->ink;
    uint8_t b = (uint8_t)(1u << (y%8));
    for (int k = 0; k < 2; k++) {
        uint8_t *p = c->plane[k];
        if (p) p[i] = ink == INVERT ? p[i] ^ b : ink >> k & 1 ? p[i] | b : p[i] & ~b;
    }
}

/* Fill native LCD pages in column spans; the three gray phases must not
 * wait for per-pixel clipping and blending when a hover redraws the menu. */
static void fill_rect(struct canvas *c, int x0, int y0, int x1, int y1)
{
    if (x0 < 0) x0 = 0;
    if (x1 > 128) x1 = 128;
    if (y0 < 0) y0 = 0;
    if (y1 > 64) y1 = 64;
    if (x0 >= x1) return;
    while (y0 < y1) {
        unsigned page = (unsigned)y0 >> 3;
        unsigned end = (page + 1) << 3;
        if ((unsigned)y1 < end) end = (unsigned)y1;
        unsigned mask = (255u << (y0 & 7)) & (255u >> ((0u - end) & 7u));
        for (unsigned k = 0; k < 2; ++k) {
            uint8_t *p = c->plane[k];
            if (!p) continue;
            unsigned ink = c->ink;
            unsigned keep = ink == INVERT ? 255u : ~mask;
            unsigned flip = ink == INVERT || (ink >> k & 1u) ? mask : 0;
            p += page * 128u;
            for (int x = x0; x < x1; ++x) p[x] = (uint8_t)((p[x] & keep) ^ flip);
        }
        y0 = (int)end;
    }
}

static void box(struct canvas *c, int x, int y, int w, int h, int radius)
{
    if (!c->plane[0] && !c->plane[1]) return;
    if (radius < 0) radius = 0;
    for (int i = 0; i < h;) {
        int d = i < h / 2 ? i : h - 1 - i;
        int skip = d < radius ? radius - d : 0;
        int end = skip ? i + 1 : h - radius;
        fill_rect(c, x + skip, y + i, x + w - skip, y + end);
        i = end;
    }
}

/* Narrow the home captions by omitting blank side bearings and a
 * repeated column on rounded letters. Each cell is just 42 pixels. */
#ifdef NNNIX_MENU_NXE
#define font3x5 (c->api->font3)
#define font5x7 (c->api->font5)
#define jiffies (*c->api->clock)
#define modules (*c->api->modules)
#define slide_knob (*c->api->knob)
#define nn_snprintf c->api->format
#define net_config c->api->netcfg
#define uart1_stats(...) c->api->stats(__VA_ARGS__)
#define kmem_stats(...) c->api->mem(__VA_ARGS__)
#define spiflash_size c->api->flash_size
#define board_module_int c->api->module_int
#define console_text_size c->api->font
#define console_history c->api->history
#define input_hid_seen c->api->hid_seen
#define input_bad_bytes c->api->bad_bytes
#endif

static int skip_column(char ch, int i)
{
    if (ch == 'i' || ch == 'l') return !i || i == 4;
    if (ch == 't') return !i;
    return i == 2 && strchr("CDecos", ch);
}

static void label(struct canvas *c, int x, int y, int font, const char *s)
{
    int tiny = font == 1;
    if (font == 2) {
        int w = 0;
        for (const char *t = s; *t; ++t) {
            w++;
            for (int i = 0; i < 5; i++) w += !skip_column(*t, i);
        }
        x -= (w-1)/2;
    }
    for (; *s; ++s, x++) {
        if (c->left) { *c->text++ = *s; --c->left; }
        unsigned ch = (uint8_t)*s - 32u;
        if (ch >= 96) ch = '?' - 32;
        for (int i = 0; i < (tiny ? 3 : 5); i++) {
            if (font == 2 && skip_column(*s, i)) continue;
            unsigned b = tiny ? (font3x5[ch] >> (5*i)) & 31u : font5x7[ch][i];
            for (int j = 0; b; j++, b >>= 1) if (b & 1) dot(c, x, y+j);
            x++;
        }
    }
    if (c->left) { *c->text++ = '\n'; --c->left; }
}

static void large(struct canvas *c, int x, int y, const char *s, int scale)
{
    for (; *s; ++s, x += 6*scale)
        for (int i = 0; i < 5; i++)
            for (int j = 0; j < 7; j++)
                if (font5x7[*s-32][i] & (1<<j)) box(c, x+i*scale, y+j*scale, scale, scale, 0);
}

static void clear(struct canvas *c)
{
    for (int k = 0; k < 2; k++) if (c->plane[k]) memset(c->plane[k], 0, LCD_FRAME);
}


#ifndef NNNIX_MENU_NXE
void menu_boot(uint8_t *p, uint8_t *hi, unsigned ms)
{
    struct canvas c = { { p, hi }, 0, 0, BLACK };
    clear(&c);
    const char *name = "nnnix";
    for (int i = 0; i < 5; i++) {
        int t = (int)ms/35 - 3*i;
        if (t < 0) continue;
        char s[2] = { name[i], 0 };
        c.ink = t < 3 ? LIGHT : t < 5 ? DARK : BLACK;      /* letters darken as they fall */
        large(&c, 20+i*18, 15 + (t < 5 ? (5-t)*(5-t) : t < 7 ? -2 : 0), s, 3);
    }
    for (unsigned i = 0; i < 15; i++) {
        c.ink = ms >= i*65 ? BLACK : LIGHT;
        box(&c, 20+i*6, 43, 4, 3, 0);
    }
    c.ink = DARK;
    if (ms > 1000) box(&c, 20+((ms/100)%15)*6, 43, 4, 3, 0);
    label(&c, 38, 54, 1, "NUC140  /  M0");
}

/* 15 x 9 pixel glyphs, one bit per column in each row. */
#endif /* !NNNIX_MENU_NXE */

#ifndef MENU_EXTERNAL
static const char *const tiles[] = { "Games", "Apps", "Console", "Network", "Devices", "System" };
static const char *const devices[] = { "W5500", "CH376S", "CH9350", "Onboard" };
static const char *const dhcp[] = { "Static", "Seeking", "Request", "Bound", "Renew", "Failed" };
static const uint16_t icons[][9] = {
    {0x1ffc,0x2002,0x280a,0x5c21,0x4801,0x4001,0x23e2,0x2412,0x180c},
    {0x1e78,0x1248,0x1248,0x1e78,0,0x1e78,0x1248,0x1248,0x1e78},
    {0x3ffe,0x2002,0x2202,0x2102,0x2082,0x2102,0x2272,0x2002,0x3ffe},
    {0x03e0,0x0220,0x03e0,0x0080,0x0ff8,0x0808,0x3e3e,0x2222,0x3e3e},
    {0x0540,0x1ff0,0x1010,0x37d8,0x1450,0x37d8,0x1010,0x1ff0,0x0540},
    {0x0e00,0x3ffe,0x0e00,0x0038,0x3ffe,0x0038,0x0380,0x3ffe,0x0380}
};

/* Tiles on light gray, the selected one black with a white icon. */
__attribute__((noinline)) static void home(struct canvas *c, const struct menu *m)
{
    for (int i = 0; i < 6; i++) {
        int x = 21+43*(i%3), y = 12+22*(i/3), on = i == m->tile;
        c->ink = on ? BLACK : LIGHT;
        box(c, x-21, y, 42, 21, 3);
        c->ink = on ? WHITE : BLACK;
        for (int j = 0; j < 9; j++) for (int a = 0; a < 15; a++)
            if (icons[i][j] & (1u << a)) dot(c, x+7-a, y+1+j);
        label(c, x, y+12, 2, tiles[i]);
    }
}

#endif /* !MENU_EXTERNAL */

/* White type on a dark gray bar. */
static void header(struct canvas *c, const char *title, const char *right)
{
    c->ink = DARK;
    box(c, 0, 0, 128, 11, 1);
    c->ink = WHITE;
    label(c, 3, 2, 0, title);
    label(c, 126-4*(int)strlen(right), 3, 1, right);
}

/* A name in black and its value in dark gray; selected, both white on black. */
static void row(struct canvas *c, int i, int selected, const char *name, const char *value)
{
    int y = 12+i*11;
    c->ink = BLACK;
    if (selected) {
        box(c, 0, y, 128, 11, 2);
        c->ink = WHITE;
        box(c, 3, y+3, 2, 5, 0);
    }
    label(c, 9, y+2, 0, name);
    if (!selected) c->ink = DARK;
    if (value) label(c, 124-6*(int)strlen(value), y+2, 0, value);
}

/* Read-only pages store four successive name/value pairs, without a
 * pointer table. Empty values omit the value label. */
#ifndef MENU_EXTERNAL
static void fixed_rows(struct canvas *c, const char *p, unsigned count)
{
    for (unsigned i = 0; i < count; ++i) {
        const char *v = p + strlen(p) + 1;
        row(c, i, 0, p, *v ? v : 0);
        p = v + strlen(v) + 1;
    }
}

#endif /* !MENU_EXTERNAL */

/* Black hints on a light gray band. */
static void footer(struct canvas *c, const char *s)
{
    c->ink = LIGHT;
    box(c, 0, 56, 128, 8, 0);
    c->ink = BLACK;
    label(c, 64-2*(int)strlen(s), 58, 1, s);
}

/* Apply the black/white cursor after a gray page is composited. Keeping
 * it out of the gray planes means normal motion need not repaint the menu. */
void menu_cursor(uint8_t *page, unsigned p, unsigned pos)
{
    static const uint16_t edge[] = { 0x1ff, 0x102, 0x084, 0x048, 0x050, 0x060, 0x040 };
    static const uint8_t fill[] = { 0, 0xfc, 0x78, 0x30, 0x20, 0, 0 };
    unsigned x = pos & 255u, y = pos >> 8, at = p * 8u;
    if (y >= at + 8u || y + 8u < at) return;
    for (unsigned i = 0; i < sizeof fill && x + i < 128u; ++i) {
        unsigned black = (unsigned)edge[i] << (y & 7u), white = (unsigned)fill[i] << (y & 7u);
        unsigned shift = at - (y & ~7u);
        page[x + i] = (uint8_t)((page[x + i] & ~(white >> shift)) | (black >> shift));
    }
}

#ifndef MENU_EXTERNAL
static void addr(struct canvas *c, char *s, const uint8_t *a, int padded)
{
    (void)c;
    nn_snprintf(s, 16, padded ? "%03u.%03u.%03u.%03u" : "%u.%u.%u.%u", a[0], a[1], a[2], a[3]);
}

static const char *device(struct canvas *c, unsigned i)
{
    (void)c;
    if (i == 2) return input_hid_seen() ? "RX seen" : "Unknown";
    if (i == 3) return spiflash_size() ? "Flash OK" : "Check";
    if (!modules.powered) return "No rail?";
    return (i ? modules.ch376 : modules.w5500) ? "SPI OK" : "No reply";
}

__attribute__((noinline)) static void pinout(struct canvas *c, unsigned r)
{
    char status[24];
    if (r < 2) {
        nn_snprintf(status, sizeof status, "%s  INT %c", device(c, r), board_module_int(r) ? 'H' : 'L');
        header(c, devices[r], status);
    } else header(c, devices[r], device(c, r));
    if (r != 2) {
        const char *p = r == 0 ? "SCK\0PC9\0MISO / MOSI\0PC10/11\0CS / INT\0PB10/PB2\0RESET\0PB8" :
                        r == 1 ? "SCK / D5\0PC9\0MISO / MOSI\0PC10/11\0D3 / INT\0PC8/PB14\0D7 / D6\0MISO/MOSI" :
                                 "Keypad\0PA0-5\0SW / VR1\0PB15/PA7\0LCD\0PD8/9/11\0Flash\0PD0-3";
        fixed_rows(c, p, 4);
    } else {
        struct uart1_stats u;
        uart1_stats(&u);
        char s[16];
        fixed_rows(c, "TX to RX\0PB4\0UART1\0" "115200", 2);
        nn_snprintf(s, sizeof s, "%u", (unsigned)u.bytes);
        row(c, 2, 0, "RX bytes", s);
        nn_snprintf(s, sizeof s, "%u", (unsigned)(u.errors + u.drops + input_bad_bytes()));
        row(c, 3, 0, "Bad/drop", s);
    }
    footer(c, "EXPECTED PINS  4/6 NEXT  1 BACK");
}

__attribute__((noinline)) static void network(struct canvas *c, const struct menu *m, const struct nn_netcfg *n)
{
    char s[24];
    int r = m->row;
    if (m->page == CONFIRM) {
        header(c, "Apply?", "UNTIL REBOOT");
        row(c, 0, 0, r == 1 ? "Request DHCP" : "Use static IP", 0);
        if (r != 1) {
            addr(c, s, m->edit.ip, 0);
            row(c, 1, 0, s, 0);
        }
        row(c, 2, 0, "May disconnect", 0);
        footer(c, "1 CANCEL    5 APPLY");
    } else if (m->page == SERVICES) {
        header(c, "Services", "UNTIL REBOOT");
        row(c, 0, !m->field, "Telnet 23", n->services & NN_SVC_TELNETD ? "On" : "Off");
        row(c, 1, m->field, "HTTP 8080", n->services & NN_SVC_HTTPD ? "On" : "Off");
        c->ink = BLACK;
        label(c, 9, 36, 0, "No passwords");
        label(c, 9, 47, 0, "Trusted LAN only");
        footer(c, "2/8 MOVE   5 TOGGLE   1 BACK");
    } else if (m->page == NETWORK) {
        header(c, "Network", n->link & 1 ? (n->link & 2 ? "100M LINK" : "10M LINK") : "LINK DOWN");
        addr(c, s, n->ip, 0);
        row(c, 0, r == 0, "IP", s);
        row(c, 1, r == 1, "DHCP", dhcp[n->dhcp]);
        row(c, 2, r == 2, "Set static IP", ">");
        row(c, 3, r == 3, "Services", ">");
        footer(c, "2/8 MOVE   5 OPEN   1 BACK");
    } else if (m->page == DETAILS && m->field) {
        header(c, "Ethernet", "2/2");
        const uint8_t *a = n->mac;
        nn_snprintf(s, sizeof s, "%02X:%02X:%02X:%02X:%02X:%02X", a[0], a[1], a[2], a[3], a[4], a[5]);
        row(c, 0, 0, s, 0);
        row(c, 1, 0, "DHCP", dhcp[n->dhcp]);
        if (n->dhcp == NN_DHCP_BOUND || n->dhcp == NN_DHCP_RENEWING) {
            addr(c, s, n->server, 0);
            row(c, 2, 0, "Srv", s);
            nn_snprintf(s, sizeof s, "%u s", (unsigned)n->lease);
            row(c, 3, 0, "Lease", s);
        }
        footer(c, "4/6 PAGE  1 BACK");
    } else {
        int edit = m->page == STATIC_IP;
        if (edit) n = &m->edit;
        static const char *const names[] = { "IP", "MSK", "GW", "DNS" };
        const uint8_t *a[] = { n->ip, n->mask, n->gw, n->dns };
        header(c, edit ? "Static IP" : "IPv4", edit ? "3/9 +/-10" : "1/2");
        for (int i = 0; i < 4; i++) {
            addr(c, s, a[i], edit);
            row(c, i, 0, names[i], s);
        }
        c->ink = INVERT;
        if (edit) box(c, 33+(m->field%4)*24, 12+(m->field/4)*11, 19, 11, 1);
        footer(c, edit ? "4/6 MOVE 2/8 +/- 5 OK 1 CANCEL" : "4/6 PAGE  1 BACK");
    }
}

#ifdef NNNIX_MENU_NXE
void menu_cursor(uint8_t *page, unsigned p, unsigned pos);
size_t menu_render_overlay(const struct menu_api *api, const struct menu *m,
                           uint8_t *pixels, uint8_t *hi, char *text, size_t size)
#else
size_t menu_render(const struct menu *m, uint8_t *pixels, uint8_t *hi, char *text, size_t size)
#endif
{
    struct canvas canvas = { .plane = { pixels, hi }, .text = text, .left = size, .ink = BLACK }, *c = &canvas;
#ifdef NNNIX_MENU_NXE
    c->api = api;
#endif
    clear(c);
    struct nn_netcfg n;
    net_config(&n, NN_NET_GET);
    char s[24];
    int r = m->row;
    const char *hint = "2/8 MOVE   5 OPEN   1 BACK";
    if (m->busy || m->error) {
        header(c, "nnnix", m->busy ? "PLEASE WAIT" : "NOTICE");
        const char *msg = m->busy ? "Opening..." :
            m->error == SYS_ENOENT ? "File not found" : m->error == SYS_ENODEV ? "No device" :
            m->error == EXEC_XIP_BUSY ? "App space in use" : m->error == SYS_ENOEXEC ? "Invalid program" :
            m->error == SYS_ENOMEM ? "Low memory" : m->error == SYS_EINVAL ? "Invalid IP / mask" : "Open failed";
        row(c, 1, 0, msg, 0);
        if (m->error == EXEC_XIP_BUSY) row(c, 2, 0, "Close other shells", 0);
        else if (m->error) {
            nn_snprintf(s, sizeof s, "Error %d", m->error);
            row(c, 2, 0, s, 0);
        }
        hint = m->busy ? "LOADING" : "ANY KEY TO RETURN";
    } else switch (m->page) {
    case HOME:
        addr(c, s, n.ip, 0);
        if (!(n.link & 1)) strcpy(s, "OFFLINE");
        else if (n.dhcp == NN_DHCP_SELECTING || n.dhcp == NN_DHCP_REQUESTING) strcpy(s, "DHCP...");
        else if (n.dhcp == NN_DHCP_FAILED) strcpy(s, "DHCP FAILED");
        header(c, "nnnix", s);
        if (n.link & 1) {
            for (int i = 0; i < 3; ++i) box(c, 114-4*(int)strlen(s)+3*i, 7-2*i, 2, 2+2*i, 0);
        }
        home(c, m);
        hint = "2/8/4/6 MOVE  5 OPEN";
        break;
    case GAMES: case APPS: {
        static const char *const list[][5] = {
            { "Slide", "Snake", "Tetris", "Flappy", "Vox" },
            { "Video Player", "Stopwatch", "Key tester", "File Manager", "Clock" }
        };
        static const char *const info[][5] = {
            { ".nns", "Arcade", "Blocks", "Arcade", "MC 1.8" },
            { ".nnv", "Timer", "1-9", "Open", "NTP" }
        };
        int i = m->page == APPS, first = m->first;
        header(c, tiles[m->tile], "QUICK START");
        for (int j = 0; j < 4; j++) row(c, j, first + j == (int)r, list[i][first + j], info[i][first + j]);
        c->ink = LIGHT;               /* five entries, four rows: a scroll bar */
        box(c, 126, 12, 2, 44, 0);
        c->ink = DARK;
        box(c, 126, 12 + 9*first, 2, 35, 0);
        break;
    }
    case TIMER: {
        uint32_t t = (m->timer.elapsed + (m->running ? jiffies - m->timer.start : 0))/100;
        header(c, "Stopwatch", m->running ? "RUNNING" : "PAUSED");
        nn_snprintf(s, sizeof s, "%02u:%02u.%u", (unsigned)(t/600%100), (unsigned)(t/10%60), (unsigned)(t%10));
        c->ink = BLACK;
        large(c, 3, 21, s, 3);
        if (!hi) label(c, 0, 0, 0, s);
        hint = "5 START/STOP  9 RESET  1 BACK";
        break;
    }
    case KEYS:
        header(c, "Key tester", "PA0-5");
        for (int i = 0; i < 9; i++) {
            int x = 35+i%3*27, y = 15+i/3*14, on = i+1 == m->last_key;
            s[0] = '1'+i; s[1] = 0;
            c->ink = on ? BLACK : LIGHT;
            box(c, x-7, y-2, 19, 11, 2);
            c->ink = on ? WHITE : BLACK;
            label(c, x, y, 0, s);
        }
        hint = "1-9 TEST       SW_INT BACK";
        break;
    case DEVICES:
        header(c, "Devices", "LIVE");
        for (int i = 0; i < 4; ++i) row(c, i, r == i, devices[i], device(c, i));
        hint = "2/8 MOVE    5 PINS    1 BACK";
        break;
    case PINS: pinout(c, r); goto done;
    case SYSTEM:
        header(c, "System", "UNTIL REBOOT");
        row(c, 0, !r, "Board info", ">");
        row(c, 1, r == 1, "Font", console_text_size(-1) ? "32x10" : "21x8");
        nn_snprintf(s, sizeof s, "%d B", console_history(-1));
        row(c, 2, r == 2, "Scrollback", s);
        row(c, 3, r == 3, "Slide VR1", slide_knob ? "On" : "Off");
        hint = "2/8 MOVE   5 SELECT   1 BACK";
        break;
    case ABOUT: {
        struct kmem_stats mem;
        kmem_stats(&mem);
        header(c, "NUC140", "CORTEX-M0");
        row(c, 0, 0, "Clock", "50 MHz");
        nn_snprintf(s, sizeof s, "%u s", (unsigned)(jiffies/1000));
        row(c, 1, 0, "Uptime", s);
        nn_snprintf(s, sizeof s, "%u B", (unsigned)mem.free);
        row(c, 2, 0, "Heap free", s);
        nn_snprintf(s, sizeof s, "%u KiB", (unsigned)(spiflash_size()/1024));
        row(c, 3, 0, "SPI flash", s);
        hint = "1 BACK";
        break;
    }
    default: network(c, m, &n); goto done;
    }
    footer(c, hint);
done:
    if (!pixels && hi && m->pointer)
        for (unsigned p = 0; p < 8; ++p) menu_cursor(hi + p * 128u, p, menu_cursor_pos(m));
    return size-c->left;
}

#endif /* !MENU_EXTERNAL */

#ifdef MENU_EXTERNAL
static const struct menu_api menu_api = {
    &jiffies, &modules, font3x5, font5x7, &slide_knob, nn_snprintf,
    net_config, uart1_stats, kmem_stats, spiflash_size, board_module_int,
    console_text_size, console_history, input_hid_seen, input_bad_bytes
};
static struct exec_image menu_image;
static struct task *ui_loader;
static uint32_t retry_at;

static void ui_load(void *arg)
{
    (void)arg;
    task_exit(exec_load_menu(MENU_UI_PATH, &menu_image));
}

/* kd must keep servicing input and network while the worker reads Flash.
 * Join only completed workers; INPUT events remain queued during the load. */
int menu_ui_reap(void)
{
    if (!ui_loader) return 0;
    if (ui_loader->state != TASK_ZOMBIE) return -1;
    if (task_join(ui_loader, 0) != 0) retry_at = jiffies + 5000u;
    ui_loader = 0;
    return menu_image.block != 0;
}

int menu_ui_request(void)
{
    if (!ui_loader && !menu_image.block && (int32_t)(jiffies - retry_at) >= 0) {
        ui_loader = task_spawn("menuui", ui_load, 0, 1152, 5, 0);
        retry_at = jiffies + 5000u;
    }
    return ui_loader != 0;
}

struct loaded_image *menu_ui_drop(void)
{
    return ui_loader ? 0 : menu_image.block;
}

void menu_ui_hide(void)
{
    menu_image.block = 0;
    retry_at = jiffies;
}

/* If /bin/menuui is missing or damaged, the resident menu still opens the
 * recovery console, games, or apps. This is deliberately small; normal
 * installations use the byte-identical complete renderer above. */
size_t menu_render(const struct menu *m, uint8_t *pixels, uint8_t *hi, char *text, size_t size)
{
    if (menu_image.block && !ui_loader)
        return ((menu_overlay_entry)(void *)menu_image.entry)(&menu_api, m, pixels, hi, text, size);
    struct canvas c = { { pixels, hi }, text, size, BLACK };
    static const char *const quick[] = { "Video Player", "Stopwatch", "Key tester", "File Manager", "Clock" };
    static const char *const roots[] = { "Games", "Apps", "Console", "Network", "Devices", "System" };
    clear(&c);
    header(&c, "nnnix", m->busy ? "PLEASE WAIT" : "RECOVERY");
    if (m->error) {
        char s[16];
        nn_snprintf(s, sizeof s, "Error %d", m->error);
        row(&c, 1, 0, s, 0);
    } else if (m->page == GAMES || m->page == APPS) {
        for (unsigned i = 0, r = m->first; i < 4; ++i, ++r)
            row(&c, i, r == m->row, m->page == APPS ? quick[r] : r == 4 ? "vox" : games[r] + 5, 0);
    } else {
        row(&c, 0, 1, roots[m->tile], 0);
        row(&c, 1, 0, "Install /bin/menuui", 0);
        row(&c, 2, 0, "Enter for console", 0);
    }
    footer(&c, "2/8 MOVE  5 OPEN  1 BACK");
    return size - c.left;
}
#endif
