/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The renderer and button state machine, with simulated device reports. */
#include "../../kernel/menu.c"
#include "check.h"
#include "../../kernel/sync.h"
#include <string.h>

volatile uint32_t jiffies;
struct modules_state modules = { .powered = 1, .w5500 = 1, .ch376 = 1, .link = 15 };
static struct nn_netcfg config = {
    .ip = {192,168,2,214}, .mask = {255,255,255,0}, .gw = {192,168,2,1},
    .link = 15, .dhcp = NN_DHCP_BOUND, .services = 3
};
static int last_op, history = 512;
static const char *launch_path;
static int launch_argc;
int launch_finish(const struct nn_exec *req)
{
    launch_path = req->path;
    launch_argc = req->argc;
    if (!strcmp(req->path, "/bin/slide")) {   /* no folder: Slide's own menu */
        CHECK_EQ_INT(strcmp(req->argv[1], "-v"), 0);
        CHECK_EQ_INT(strcmp(req->argv[2], "7"), 0);
        if (req->argc == 4) CHECK_EQ_INT(strcmp(req->argv[3], "-k"), 0);
    }
    if (!strcmp(req->path, "/bin/play")) {
        CHECK_EQ_INT(req->argc, 1);
        CHECK(!strcmp(req->argv[0], "play-browser"));
    }
    return 1;
}
int board_module_int(int usb) { return !usb; }
int input_hid_seen(void) { return 0; }
uint32_t input_bad_bytes(void) { return 0; }
uint32_t spiflash_size(void) { return 2097152; }
void uart1_stats(struct uart1_stats *u) { *u = (struct uart1_stats){0}; }
void kmem_stats(struct kmem_stats *k) { *k = (struct kmem_stats){ .free = 7000 }; }
int console_text_size(int n) { (void)n; return 0; }
int console_history(int n) { if (n >= 0) history = n; return history; }
void kprintf(const char *s, ...) { (void)s; }
void dhcp_start(void) { last_op = NN_NET_DHCP; }
void dhcp_stop(void) { last_op = NN_NET_SET; }
void dhcp_status(struct nn_netcfg *c) { c->dhcp = NN_DHCP_BOUND; }
int w5500_set_addr(const struct w5500_netcfg *n) { (void)n; return 0; }
uint32_t w5500_generation(void) { return 0; }
int mutex_lock_killable(struct mutex *m) { (void)m; return 0; }
void mutex_unlock(struct mutex *m) { (void)m; }

static struct menu m;
static uint8_t bytes[LCD_FRAME+2];

size_t menu_render_overlay(const struct menu_api *, const struct menu *, uint8_t *,
                           uint8_t *, char *, size_t);

/* The native NXE consumes exactly the same model, rendered both to its
 * grayscale planes and the diagnostic text transcript. */
static void compare_overlay(const struct menu *state)
{
    const struct menu_api api = {
        &jiffies, &modules, font3x5, font5x7, &slide_knob, nn_snprintf,
        net_config, uart1_stats, kmem_stats, spiflash_size, board_module_int,
        console_text_size, console_history, input_hid_seen, input_bad_bytes
    };
    uint8_t resident[2 * LCD_FRAME], overlay[2 * LCD_FRAME];
    char a[256], b[256];
    for (int mono = 0; mono < 2; ++mono) {
        size_t x = menu_render(state, mono ? 0 : resident, resident + LCD_FRAME, a, sizeof a);
        size_t y = menu_render_overlay(&api, state, mono ? 0 : overlay, overlay + LCD_FRAME, b, sizeof b);
        CHECK_EQ_INT(x, y);
        CHECK(!memcmp(a, b, x));
        CHECK(!memcmp(resident + (mono ? LCD_FRAME : 0), overlay + (mono ? LCD_FRAME : 0),
                      mono ? LCD_FRAME : 2 * LCD_FRAME));
    }
}

static void screen(const char *want)
{
    char out[256];
    size_t len = menu_render(&m, 0, 0, out, sizeof out - 1);
    out[len] = 0;
    CHECK(strstr(out, want));
    CHECK_EQ_INT(menu_render(&m, 0, 0, out, 2), 2);
    menu_render(&m, 0, bytes+1, 0, 0);
    CHECK_EQ_INT(bytes[0], 123);
    CHECK_EQ_INT(bytes[LCD_FRAME+1], 123);
    compare_overlay(&m);
}

static int press(const char *keys)
{
    int action = 0;
    while (*keys) action = menu_key(&m, *keys++ - '0');
    return action;
}

/* Compare the page compositor with the original row-major arrow for every
 * sub-page shift and for right/bottom clipping. */
static void test_cursor(void)
{
    static const uint8_t edge[] = {1, 3, 5, 9, 17, 33, 121, 5, 3};
    static const uint8_t fill[] = {0, 0, 2, 6, 14, 30, 6, 2, 0};
    static const unsigned positions[] = {0, 63, 121, 127, 128};
    uint8_t actual[LCD_FRAME], want[LCD_FRAME];
    for (unsigned n = 0; n < sizeof positions / sizeof positions[0]; ++n) {
        unsigned x = positions[n];
        for (unsigned y = 0; y < 64; ++y) {
            memset(actual, 0xaa, sizeof actual);
            memset(want, 0xaa, sizeof want);
            for (unsigned j = 0; j < sizeof edge && y + j < 64; ++j) {
                unsigned row = y + j, b = 1u << (row & 7u);
                for (unsigned i = 0; i < 7 && x + i < 128; ++i) {
                    uint8_t *v = want + (row / 8) * 128 + x + i;
                    if (edge[j] >> i & 1u) *v |= b;
                    if (fill[j] >> i & 1u) *v &= ~b;
                }
            }
            for (unsigned p = 0; p < 8; ++p) menu_cursor(actual + p * 128, p, x | (y << 8));
            CHECK(!memcmp(actual, want, sizeof actual));
        }
    }
}

static void test_wheel(void)
{
    m = (struct menu){ .page = GAMES, .px = 200, .py = 60 };
    screen("Slide");
    CHECK_EQ_INT(menu_mouse(&m, 0, 0, 0, -1), 0);
    CHECK_EQ_INT(m.first, 1);
    CHECK_EQ_INT(m.row, 0);       /* a hidden selection stays selected */
    CHECK_EQ_INT(m.pointer, 0);   /* a wheel-only report does not show the cursor */
    screen("Vox");
    CHECK_EQ_INT(menu_mouse(&m, 0, 0, 0, -24), 0);
    CHECK_EQ_INT(m.first, 1);
    CHECK_EQ_INT(menu_key(&m, 5), MENU_IDLE);
    CHECK_EQ_INT(m.first, 0);     /* reveal before keyboard confirmation */
    CHECK_EQ_INT(menu_mouse(&m, 0, 0, 0, -1), 0);
    CHECK_EQ_INT(menu_mouse(&m, 1, 0, 0, 0), 5);
    CHECK_EQ_INT(m.row, 1);       /* click first visible row: Snake, not Slide */
    CHECK_EQ_INT(menu_key(&m, 5), MENU_LOAD);
    CHECK(!strcmp(menu_program(&m), "/bin/snake"));
    CHECK_EQ_INT(menu_mouse(&m, 0, 0, 0, 1), 0);
    CHECK_EQ_INT(m.first, 0);
    CHECK_EQ_INT(m.row, 1);
    CHECK_EQ_INT(menu_mouse(&m, 0, 0, 0, 9), 0);
    CHECK_EQ_INT(m.first, 0);
    const unsigned pages[] = {HOME, NETWORK, STATIC_IP, SERVICES, TIMER, KEYS};
    for (unsigned i = 0; i < sizeof pages / sizeof pages[0]; ++i) {
        m = (struct menu){ .page = pages[i], .row = 1, .field = 1, .px = 200, .py = 60 };
        struct menu before = m;
        CHECK_EQ_INT(menu_mouse(&m, 0, 0, 0, 1), 0);
        CHECK_EQ_INT(menu_mouse(&m, 0, 0, 0, -1), 0);
        CHECK(!memcmp(&m, &before, sizeof m));  /* no scrollbar, nothing changes */
    }
}

/* Reference rounded boxes, including clipping and all plane combinations. */
static void test_box(void)
{
    uint8_t expected[2][LCD_FRAME], actual[2][LCD_FRAME];
    uint32_t rng = 281u;
    for (unsigned k = 0; k < 1800; ++k) {
        rng = rng * 1664525u + 1013904223u;
        int x = (int)(rng % 178) - 25, y = (int)(rng >> 8 & 127) - 30;
        int w = (int)(rng >> 16 & 127), h = (int)(rng >> 24 & 63);
        int radius = (int)(rng >> 20 & 15) - 1;
        unsigned planes = k % 4, ink = k % 5;
        struct canvas ref = { .plane = {planes & 1 ? expected[0] : 0, planes & 2 ? expected[1] : 0}, .ink = ink };
        struct canvas got = { .plane = {planes & 1 ? actual[0] : 0, planes & 2 ? actual[1] : 0}, .ink = ink };
        memset(expected, (int)k, sizeof expected);
        memset(actual, (int)k, sizeof actual);
        for (int i = 0; i < h; ++i) {
            int d = i < h / 2 ? i : h - 1 - i;
            int skip = d < radius ? radius - d : 0;
            for (int j = skip; j < w - skip; ++j) dot(&ref, x + j, y + i);
        }
        box(&got, x, y, w, h, radius);
        CHECK(!memcmp(expected, actual, sizeof actual));
    }
}

int main(void)
{
    test_box();
    for (unsigned page = HOME; page <= SERVICES; ++page) {
        struct menu state = { .page = page, .row = 1, .field = 1,
                              .pointer = 1, .px = 300, .py = 180 };
        compare_overlay(&state);
    }
    for (int e = 0; e > -25; --e)
        compare_overlay(&(struct menu){ .error = e, .busy = !e });
    net_config(&config, NN_NET_SET);
    last_op = 0;
    bytes[0] = bytes[LCD_FRAME+1] = 123;
    uint8_t initial[LCD_FRAME];
    menu_boot(0, initial, 0);
    for (unsigned t = 100; t < 2000; t += 100) {
        menu_boot(0, bytes+1, t);
        CHECK(memcmp(initial, bytes+1, LCD_FRAME));
    }
    screen("192.168.2.214");
    memcpy(initial, bytes+1, LCD_FRAME);
    press("6");
    screen("Console");
    CHECK(memcmp(initial, bytes+1, LCD_FRAME));
    CHECK_EQ_INT(press("65"), MENU_SHELL);
    CHECK_EQ_INT(press("4455"), MENU_LOAD);   /* Slide picks its own source */
    CHECK_EQ_INT(m.page, GAMES);
    CHECK_EQ_INT(m.row, 0);
    CHECK_EQ_INT(menu_finish_load(&m), 0);
    CHECK(!strcmp(launch_path, "/bin/slide"));
    CHECK_EQ_INT(launch_argc, 4);
    CHECK_EQ_INT(press("186658885"), MENU_IDLE);   /* System: Slide VR1 off */
    screen("Off");
    CHECK_EQ_INT(press("184455"), MENU_LOAD);
    CHECK_EQ_INT(menu_finish_load(&m), 0);
    CHECK_EQ_INT(launch_argc, 3);
    CHECK_EQ_INT(press("186658885"), MENU_IDLE);   /* and on again */
    CHECK_EQ_INT(press("184455"), MENU_LOAD);
    CHECK_EQ_INT(menu_finish_load(&m), 0);
    CHECK_EQ_INT(launch_argc, 4);
    CHECK_EQ_INT(menu_mouse(&m, 1, 40, 24 * 4, 0), 5);
    CHECK_EQ_INT(m.row, 1);
    CHECK_EQ_INT(press("5"), MENU_LOAD);
    CHECK_EQ_INT(menu_finish_load(&m), 0);
    CHECK(!strcmp(launch_path, "/bin/snake"));
    CHECK_EQ_INT(launch_argc, 1);
    CHECK_EQ_INT(menu_mouse(&m, 2, 0, 0, 0), 1);
    CHECK_EQ_INT(press("5"), MENU_LOAD);
    CHECK_EQ_INT(m.row, 1);
    press("888");                     /* the fifth game: the list scrolls */
    screen("Vox");
    CHECK(!strcmp(menu_program(&m), "/bin/voxsetup"));   /* which then starts vox */
    screen("MC 1.8");
    CHECK_EQ_INT(press("5"), MENU_LOAD);
    CHECK_EQ_INT(m.row, 4);
    press("8");                       /* wraps to the first */
    CHECK_EQ_INT(m.row, 0);
    screen("Flappy");
    press("1855");
    screen("255.255.255.0");
    press("6");
    screen("Lease");
    press("18856662");
    screen("192.168.002.215");
    press("5");
    screen("Apply?");
    press("11");
    CHECK_EQ_INT(last_op, 0);
    CHECK_EQ_INT(net_cfg.ip[3], 214);
    press("5666255");
    CHECK_EQ_INT(last_op, NN_NET_SET);
    CHECK_EQ_INT(net_cfg.ip[3], 215);
    press("5666625");                 /* 255 wraps to zero in mask byte 0 */
    screen("Invalid IP");
    press("118");
    screen("Network");
    press("55");
    CHECK_EQ_INT(net_services, NN_SVC_HTTPD);
    press("18855");
    CHECK_EQ_INT(last_op, NN_NET_DHCP);
    press("165");
    screen("SPI OK");
    screen("Unknown");
    modules.w5500 = 0;
    press("5");
    screen("No reply");
    screen("INT H");
    press("6");
    screen("INT L");
    press("6");
    screen("PB4");
    press("11655");
    screen("Heap free");
    press("1885");
    CHECK_EQ_INT(history, 1024);
    press("1845");
    CHECK_EQ_INT(press("5"), MENU_LOAD);
    screen("Video Player");
    CHECK_EQ_INT(menu_finish_load(&m), 0);
    CHECK(!strcmp(launch_path, "/bin/play"));
    press("855");
    jiffies = 12345;
    screen("00:12.3");
    press("9");
    screen("00:00.0");
    press("1851");
    screen("Key tester");
    CHECK_EQ_INT(m.last_key, 1);
    menu_key(&m, 10);
    screen("Video Player");
    m.row = 3;
    screen("File Manager");
    screen("Open");
    /* Selected row: black pixels between the 12-character title and the
     * right-aligned Open hint. A longer hint would intrude into this gap. */
    uint8_t app_lo[LCD_FRAME], app_hi[LCD_FRAME];
    menu_render(&m, app_lo, app_hi, 0, 0);
    unsigned gap = 1;
    for (unsigned y = 47; y <= 53; ++y)
        for (unsigned x = 81; x < 100; ++x)
            gap &= (app_lo[(y / 8) * 128 + x] & app_hi[(y / 8) * 128 + x]) >> (y % 8) & 1u;
    CHECK(gap);
    CHECK_EQ_INT(menu_key(&m, 5), MENU_LOAD);
    CHECK_EQ_INT(menu_finish_load(&m), 0);
    CHECK(!strcmp(launch_path, "/bin/picker"));
    CHECK_EQ_INT(launch_argc, 3);
    menu_key(&m, 8);                  /* the fifth app: the list scrolls */
    CHECK_EQ_INT(m.first, 1);
    screen("Clock");
    CHECK_EQ_INT(menu_key(&m, 5), MENU_LOAD);
    CHECK_EQ_INT(menu_finish_load(&m), 0);
    CHECK(!strcmp(launch_path, "/bin/clock"));
    CHECK_EQ_INT(launch_argc, 1);
    CHECK_EQ_INT(menu_mouse(&m, 0, 0, 0, 1), 0);
    CHECK_EQ_INT(m.first, 0);
    CHECK_EQ_INT(menu_key(&m, 5), MENU_IDLE);   /* shows it again before opening it */
    CHECK_EQ_INT(m.first, 1);
    menu_key(&m, 8);
    CHECK_EQ_INT(m.row + m.first, 0);
    /* The mouse: the pointer selects what it is over, clicks and the wheel
     * stand for keys. */
    memset(&m, 0, sizeof m);
    m.px = 256; m.py = 128;           /* the middle, in quarter pixels */
    CHECK_EQ_INT(menu_mouse(&m, 0, 0, 0, 0), 0);
    CHECK_EQ_INT(m.pointer, 1);
    CHECK_EQ_INT(m.tile, 1);
    menu_mouse(&m, 0, 144, 32, 0);    /* (100, 40): the lower right tile */
    CHECK_EQ_INT(m.tile, 5);
    uint8_t shown[LCD_FRAME];
    menu_render(&m, 0, bytes+1, 0, 0);
    memcpy(shown, bytes+1, LCD_FRAME);
    m.pointer = 0;
    menu_render(&m, 0, bytes+1, 0, 0);
    CHECK(memcmp(shown, bytes+1, LCD_FRAME));
    CHECK_EQ_INT(menu_mouse(&m, 0, 0, 0, 1), 0);
    CHECK_EQ_INT(menu_mouse(&m, 0, 0, 0, -1), 0);
    CHECK_EQ_INT(menu_mouse(&m, 2, 0, 0, 0), 1);   /* right button: back */
    CHECK_EQ_INT(menu_mouse(&m, 0, 0, 0, 0), 0);
    CHECK_EQ_INT(menu_mouse(&m, 1, 0, 0, 0), 5);   /* left button: open */
    CHECK_EQ_INT(menu_mouse(&m, 1, 0, 0, 0), 0);   /* held, no repeat */
    menu_mouse(&m, 0, -1000, -1000, 0);
    CHECK_EQ_INT(m.px, 0);
    CHECK_EQ_INT(m.py, 0);
    CHECK_EQ_INT(menu_mouse(&m, 1, 0, 0, 0), 1);   /* on the header: back */
    menu_mouse(&m, 0, 2000, 2000, 0);
    CHECK_EQ_INT(m.px, 511);
    CHECK_EQ_INT(m.py, 255);
    m = (struct menu){ .page = APPS };
    CHECK_EQ_INT(menu_finish_load(&m), 0);
    CHECK(!strcmp(launch_path, "/bin/play"));
    test_cursor();
    test_wheel();
    return check_summary("test_menu");
}
