/* SPDX-License-Identifier: GPL-3.0-or-later */
/* What the LCD shows while Standard's launcher loads its renderer,
 * /bin/menuui: at boot, after a program, and when it is missing. The real
 * kernel/console.c and kernel/menu.c, with the tasks played by this file.
 * shown[] logs the pictures drawn: B boot, U the renderer's, R recovery. */
#include <setjmp.h>
#include <stdlib.h>
#include <string.h>
#include "../../arch/nuc140/regs.h"
#undef REG
#define REG(a) (*timer_reg(a))
static volatile uint32_t *timer_reg(uint32_t address);
#define menu_render logged_render
#define menu_boot logged_boot
#include "../../kernel/console.c"
#undef menu_render
#undef menu_boot
#include "../../kernel/exec.h"
#include "../../kernel/kmem.h"
#include "../../kernel/menu_api.h"
#include "../../kernel/modules.h"
#include "check.h"

volatile uint32_t jiffies;
const uint16_t font3x5[96];
const uint8_t font5x7[96][5];
struct modules_state modules;

static char shown[64];
static unsigned frames, renderer_calls;
static void log_picture(char c)
{
    size_t n = strlen(shown);
    if ((!n || shown[n - 1] != c) && n + 1 < sizeof shown) shown[n] = c;   /* repeats count once */
}

size_t menu_render(const struct menu *m, uint8_t *lo, uint8_t *hi, char *text, size_t size);
size_t logged_render(const struct menu *m, uint8_t *lo, uint8_t *hi, char *text, size_t size)
{
    unsigned was = renderer_calls;
    size_t n = menu_render(m, lo, hi, text, size);
    log_picture(renderer_calls != was ? 'U' : 'R');
    return n;
}
void logged_boot(uint8_t *lo, uint8_t *hi, unsigned ms)
{
    (void)ms;
    if (lo) memset(lo, 0, LCD_FRAME);
    memset(hi, 0, LCD_FRAME);
    log_picture('B');
}

/* ---- the renderer's loader ---- */
static struct loaded_image *const image = (struct loaded_image *)&frames;
static int load_result;
static uint32_t load_ms, loaded_at;
static struct task loader, painter;
static void (*loader_entry)(void *);
static int gray_works, gray_spawned;
static jmp_buf exited;

static size_t renderer(const struct menu_api *api, const struct menu *m, uint8_t *lo, uint8_t *hi, char *text, size_t size)
{
    CHECK(api && m);
    (void)text; (void)size;
    if (lo) memset(lo, 0, LCD_FRAME);
    if (hi) memset(hi, 0, LCD_FRAME);
    ++renderer_calls;
    return 0;
}
int exec_load_menu(const char *path, struct exec_image *out)
{
    CHECK(!strcmp(path, "/bin/menuui"));
    if (!load_result) {
        out->block = image;
        out->entry = (int (*)(int, char **))(void *)renderer;
    }
    return load_result;
}
void xip_release(struct loaded_image *block) { CHECK(block == image); }

struct task *task_spawn(const char *name, void (*entry)(void *), void *arg, uint32_t stack, uint8_t prio, int flags)
{
    (void)arg; (void)stack; (void)prio; (void)flags;
    if (entry == gray_main) { gray_spawned = 1; painter.state = TASK_READY; return &painter; }
    CHECK(!strcmp(name, "menuui"));
    loader_entry = entry;
    loader.state = TASK_READY;
    loaded_at = jiffies + load_ms;
    return &loader;
}
void task_exit(int code) { (void)code; longjmp(exited, 1); }
int task_join(struct task *t, uint32_t *cpu_ms)
{
    (void)cpu_ms;
    CHECK(t->state == TASK_ZOMBIE);
    return t == &loader ? load_result : 0;
}

static int pressed, pointing;
static unsigned kd_every = 4;
static void kd(void)                 /* one round of kd, and of the loader below it */
{
    if (loader_entry && (int32_t)(jiffies - loaded_at) >= 0) {
        void (*entry)(void *) = loader_entry;
        loader_entry = 0;
        jmp_buf outer;
        memcpy(outer, exited, sizeof outer);
        if (!setjmp(exited)) entry(0);
        memcpy(exited, outer, sizeof outer);
        loader.state = TASK_ZOMBIE;
    }
    if (pressed) { button = pressed; pressed = 0; }
    if (pointing && jiffies < 1450) console_mouse(0, (pointing = -pointing) * 200, 0, 0);
    console_poll(1);
}
static uint32_t end_at;
void task_sleep(uint32_t ms)         /* the gray task sleeps: kd's turn */
{
    static uint32_t turn;
    jiffies += ms;
    if (++turn % kd_every == 0) kd();      /* it draws several times before kd's next turn */
    if (gray && (int32_t)(jiffies - end_at) >= 0) gray->stop = 1;
}
static void run(uint32_t ms)
{
    end_at = jiffies + ms;
    while ((int32_t)(jiffies - end_at) < 0) {
        jiffies += 10;
        kd();
        if (gray_spawned) {
            gray_spawned = 0;
            if (!setjmp(exited)) gray_main(gray);
            painter.state = TASK_ZOMBIE;
        }
    }
}
static volatile uint32_t timer;
static volatile uint32_t *timer_reg(uint32_t address)
{
    CHECK(address == 0xe000e018u);
    if (timer < 4000) { ++jiffies; timer = TICKS_PER_MS - 1u; } else timer -= 4000;
    return &timer;
}

/* ---- the rest of the kernel ---- */
void *kmalloc(size_t n) { return n == sizeof(struct gray) && !gray_works ? 0 : malloc(n); }
void *kmalloc_high(size_t n) { return malloc(n); }
void kfree(void *p) { free(p); }
void mutex_lock(struct mutex *m) { (void)m; }
void mutex_unlock(struct mutex *m) { (void)m; }
int lcd_bytes(uint32_t off, const uint8_t *p, uint32_t n) { (void)off; (void)p; (void)n; ++frames; return 0; }
int lcd_set_mode(unsigned m) { (void)m; return 0; }
void lcd_clear(void) {}
void lcd_fast_spi(void) {}
int launch_active(void) { return 0; }
int launch_take_error(int consume) { (void)consume; return 0; }
int nn_snprintf(char *s, size_t n, const char *f, ...) { (void)f; if (n) *s = 0; return 0; }
#define UNUSED(type, name, args) type name args { abort(); }
UNUSED(int, launch_finish, (const struct nn_exec *r))
UNUSED(int, launch_load, (const char *p))
UNUSED(void, kprintf, (const char *f, ...))
UNUSED(int, lcd_run_begin, (int p, int x))
UNUSED(int, lcd_run_byte, (uint8_t b))
UNUSED(void, lcd_run_end, (void))
UNUSED(void, scrollback_init, (struct scrollback *s, char *b, uint32_t n))
UNUSED(void, scrollback_iter, (const struct scrollback *s, struct scrollback_iter *i))
UNUSED(uint32_t, scrollback_lines, (const struct scrollback *s))
UNUSED(int, scrollback_prev, (const struct scrollback *s, struct scrollback_iter *i, char *r, int n))
UNUSED(int, sem_take, (struct sem *s, uint32_t ms))
UNUSED(void, shell_session, (void))
UNUSED(unsigned, shell_stack_size, (void))
UNUSED(struct task *, task_self, (void))
UNUSED(void, tty_init, (struct tty *t, const struct tty_ops *o, void *c))
UNUSED(void, vt_resize, (struct vt *v, int c, int r))
UNUSED(void, vt_write, (struct vt *v, const char *s, size_t n))
UNUSED(int, net_config, (struct nn_netcfg *c, int op))
UNUSED(int, net_valid_host, (const uint8_t *ip, const uint8_t *mask))
UNUSED(void, kmem_stats, (struct kmem_stats *s))
UNUSED(void, uart1_stats, (struct uart1_stats *s))
UNUSED(uint32_t, spiflash_size, (void))
UNUSED(int, board_module_int, (int i))
UNUSED(int, input_hid_seen, (void))
UNUSED(uint32_t, input_bad_bytes, (void))

/* A program that had the display ends, started from Apps. */
static void program_ends(void)
{
    if (menu) release_launch_menu();
    menu_return = 2u | 1u << 8;      /* Apps */
    memset(shown, 0, sizeof shown);
    frames = 0;
}

int main(void)
{
    load_ms = 400;
    for (gray_works = 0; gray_works < 2; ++gray_works) {
        /* Boot: its picture stays until the renderer has come. */
        booting = 1;
        jiffies = 0;
        memset(shown, 0, sizeof shown);
        run(1300);
        CHECK(!strcmp(shown, "B"));
        run(1500);
        CHECK(!strcmp(shown, "BU"));
        /* In one go, so that the gray task lives through it; the mouse asks
         * for new pictures while the renderer loads. */
        for (kd_every = 1; kd_every < 8; ++kd_every)
            for (uint32_t start = 0; start < 32; ++start) {   /* a gray cycle is 32 ms */
                hide_menu();
                jiffies = 0;
                menu_ui_hide();          /* notes the time */
                jiffies = start;
                booting = 1;
                memset(shown, 0, sizeof shown);
                pointing = start & 1u;
                run(2800);
                pointing = 0;
                CHECK(!strcmp(shown, "BU"));
            }
        kd_every = 4;

        /* After a program: nothing is drawn before the renderer has come, a
         * key pressed meanwhile counts, and then its picture is the first. */
        program_ends();
        run(200);
        CHECK(!frames && !*shown);
        console_mouse(0, 40, 90, 0);
        pressed = 8;
        run(100);
        CHECK(!frames && !*shown);
        run(1000);
        CHECK(!strcmp(shown, "U"));
        CHECK(frames && menu && menu->page == 2 && menu->row == 1);

        /* /bin/menuui is missing: the recovery screen once that is known. A
         * later attempt does not disturb it, until one succeeds. */
        load_result = SYS_ENOENT;
        program_ends();
        run(300);
        CHECK(!frames && !*shown);
        run(20000);
        CHECK(!strcmp(shown, "R"));
        load_result = 0;
        run(8000);
        CHECK(!strcmp(shown, "RU"));
        jiffies = 0;                     /* before menu_ui_hide() notes the time */
        hide_menu();
    }
    return check_summary("test_menu_return");
}
