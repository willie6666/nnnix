/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <setjmp.h>
#include <stdlib.h>
#include "../../arch/nuc140/regs.h"
#undef REG
#define REG(a) (*timer_reg(a))
static volatile uint32_t *timer_reg(uint32_t address);
#include "../../kernel/console.c"
#include "check.h"

volatile uint32_t jiffies;
static volatile uint32_t timer;
static jmp_buf exited;
static struct task worker, loader;
static int frame_live, stack_live, load_starts;
static struct menu launcher;
static int bad_page, bad_mode, bad_mono, starts, restores, mono_frames;
static int drawn, pages, move_test;
static uint32_t phase_ms;
static unsigned cursor_pos[48];

int menu_mouse(struct menu *m, int buttons, int dx, int dy, int wheel)
{
    (void)buttons;
    if (wheel) { m->first = wheel < 0; return 0; }
    m->pointer = 1;
    m->px = (uint16_t)(m->px + dx);
    m->py = (uint16_t)(m->py + dy);
    m->tile = m->px >= 120;
    return 0;
}

void menu_cursor(uint8_t *page, unsigned p, unsigned pos)
{
    (void)page;
    if (move_test) {
        CHECK_EQ_INT(p, pages % 8);
        CHECK((unsigned)pages < sizeof cursor_pos / sizeof cursor_pos[0]);
        if ((unsigned)pages < sizeof cursor_pos / sizeof cursor_pos[0]) cursor_pos[pages] = pos;
    }
}


const uint16_t font3x5[96] = { ['A' - 32] = 0x45a1, ['B' - 32] = 0x2c56 };
const uint8_t font5x7[96][5] = { ['A' - 32] = { 1, 2, 4, 8, 16 }, ['B' - 32] = { 0x3f, 4, 4, 8, 0x30 } };
int lcd_run_begin(int p, int hi) { (void)p; (void)hi; abort(); }
int lcd_run_byte(uint8_t v) { (void)v; abort(); }
void lcd_run_end(void) { abort(); }

static void test_page_rows(void)
{
    uint8_t image[LCD_FRAME];
    frame = image;
    for (small = 0; small < 2; ++small) {
        const struct shape *s = &shapes[small];
        vt.x = s->cols - 1; vt.y = s->rows - 1;
        for (unsigned row = 0; row < s->rows; ++row)
            for (unsigned col = 0; col < s->cols; ++col)
                vt.grid[row][col] = row & 1u ? 'B' : 'A';
        for (int p = 0; p < 8; ++p) {
            CHECK_EQ_INT(paint(p, 0, 127), 0);
            CHECK_EQ_INT(page_row(p), p * 8 / s->h);
            for (unsigned x = 0; x < 128u; ++x) {
                unsigned c = x / s->w, i = x % s->w, expected = 0;
                for (unsigned bit = 0; bit < 8; ++bit) {
                    unsigned y = (unsigned)p * 8u + bit;
                    unsigned r = y / s->h, j = y % s->h;
                    if (c >= s->cols || r >= s->rows) continue;
                    unsigned ink = glyph(vt.grid[r][c], (int)i);
                    if (c == vt.x && r == vt.y) ink |= 1u << (s->h - 1u);
                    expected |= ((ink >> j) & 1u) << bit;
                }
                CHECK_EQ_INT(image[p * 128 + x], expected);
            }
        }
    }
    frame = 0;
}

static volatile uint32_t *timer_reg(uint32_t address)
{
    CHECK_EQ_INT(address, 0xe000e018u);
    if (timer < 4000) {
        ++jiffies;
        timer = TICKS_PER_MS - 1u;
    } else timer -= 4000;
    return &timer;
}
static void *mono_buffer;
void *kmalloc(size_t n)
{
    if (n == sizeof(struct gray)) return malloc(n);
    CHECK(n == LCD_FRAME && !frame_live);
    frame_live = 1;
    return mono_buffer = malloc(n);
}
void *kmalloc_high(size_t n)
{
    CHECK(n != sizeof(struct gray));  /* Telnet must not pin the planes above it */
    return malloc(n);
}
void kfree(void *p)
{
    if (p == mono_buffer) { frame_live = 0; mono_buffer = 0; }
    free(p);
}
void task_sleep(uint32_t ms) { jiffies += ms; }
void task_exit(int status) { CHECK_EQ_INT(status, 0); worker.state = TASK_ZOMBIE; longjmp(exited, 1); }
static void run_worker(void);
int task_join(struct task *t, uint32_t *cpu_ms)
{
    CHECK(stack_live && t == &worker && !cpu_ms);
    if (worker.state != TASK_ZOMBIE) run_worker();
    CHECK(!gray && worker.state == TASK_ZOMBIE);
    stack_live = 0;
    return 0;
}
void menu_worker(void *arg) { (void)arg; abort(); }
struct task *task_spawn(const char *name, void (*entry)(void *), void *arg,
                        uint32_t stack_bytes, uint8_t prio, int flags)
{
    (void)name; (void)stack_bytes; (void)prio;
    CHECK(!flags && !frame_live && !stack_live);
    if (entry == menu_worker) {
        CHECK(!gray && arg == &launcher);
        ++load_starts;
        return &loader;
    }
    CHECK(entry == gray_main && arg == gray);
    stack_live = 1;
    worker.state = TASK_READY;
    ++starts;
    return &worker;
}
void mutex_lock(struct mutex *m) { CHECK(m == &lcd_lock); }
void mutex_unlock(struct mutex *m) { CHECK(m == &lcd_lock); }
void lcd_clear(void) { ++restores; }
int lcd_set_mode(unsigned mode) { return mode == NN_LCD_FAST && bad_mode ? -1 : 0; }
void lcd_fast_spi(void) {}
int lcd_bytes(uint32_t off, const uint8_t *p, uint32_t n)
{
    if (n == LCD_FRAME) {
        CHECK_EQ_INT(off, 0);
        CHECK_EQ_INT(p[0], 0x5a);
        if (bad_mono) return -1;
        ++mono_frames;
        return 0;
    }
    CHECK_EQ_INT(n, 128);
    ++pages;
    if (move_test) {
        if (off == 0) {
            if (phase_ms) CHECK(jiffies - phase_ms >= 10 && jiffies - phase_ms <= 11);
            phase_ms = jiffies;
        }
        if (pages == 4 || pages == 12) {       /* two moves within the same tile */
            console_mouse(4, 8, 4, 0);
            CHECK(!gray_dirty);
        }
        if (pages == 28) {
            console_mouse(4, 104, 0, 0);       /* changes selection */
            CHECK(gray_dirty);
        }
        if (pages == 48) gray->stop = 1;
    }
    return (int)(off / 128) == bad_page ? -1 : 0;
}
void menu_boot(uint8_t *lo, uint8_t *hi, unsigned ms)
{
    (void)ms;
    for (unsigned i = 0; i < LCD_FRAME; ++i) {
        if (lo) lo[i] = 0;
        hi[i] = 0x5a;
    }
    ++drawn;
}
size_t menu_render(const struct menu *m, uint8_t *lo, uint8_t *hi, char *text, size_t size)
{
    CHECK(m == &launcher);
    CHECK(!text && !size);
    menu_boot(lo, hi, jiffies);
    return 0;
}
static void run_worker(void)
{
    CHECK(gray);
    if (!setjmp(exited)) gray_main(gray);
    CHECK(!gray);
}
static unsigned input_wakes;
void sem_give(struct sem *s) { CHECK(s == &input_ready); ++input_wakes; }
unsigned shell_stack_size(void) { return 1536u; }
int launch_active(void) { return 0; }
int launch_take_error(int consume) { (void)consume; return 0; }
uint32_t scrollback_lines(const struct scrollback *s) { (void)s; abort(); }
void scrollback_iter(const struct scrollback *s, struct scrollback_iter *i) { (void)s; (void)i; abort(); }
int scrollback_prev(const struct scrollback *s, struct scrollback_iter *i, char *r, int n)
{ (void)s; (void)i; (void)r; (void)n; abort(); }
void vt_resize(struct vt *v, int c, int r) { (void)v; (void)c; (void)r; abort(); }

static void test_console_keypad(void)
{
    launcher.busy = 0;
    console_button(5);
    CHECK_EQ_INT(button, 5);          /* menu retains select */
    CHECK_EQ_INT(head, tail);
    shell_task = &worker;
    tty0.reading = 1;
    console_button(5);                /* command-owned reads are not a prompt */
    CHECK_EQ_INT(head, tail);
    tty0.prompt = 1;
    view = 2;
    console_button(5);
    CHECK_EQ_INT(view, 2);
    CHECK_EQ_INT(head, tail);         /* scrollback stays open */
    view = 0;
    console_button(5);
    CHECK_EQ_INT(head - tail, 1);
    CHECK_EQ_INT(queue[tail++ % INPUT_QUEUE], 0x14);
    console_button(9);
    CHECK_EQ_INT(head - tail, 1);
    CHECK_EQ_INT(queue[tail++ % INPUT_QUEUE], '\n');
    mode = CONSOLE_ASK;
    console_button(10);
    CHECK_EQ_INT(head - tail, 1);
    CHECK_EQ_INT(queue[tail++ % INPUT_QUEUE], 4);
    CHECK_EQ_INT(input_wakes, 3);
}

int main(void)
{
    booting = 0;
    menu = &launcher;
    for (int i = -1; i < 4; i += 2) {
        /* One-shot failure in fast mode, before the first phase or midway through it. */
        bad_mode = i < 0;
        bad_page = i == 1 ? 0 : i;
        pages = 0;
        show_menu();
        CHECK(!menu_redraw_due());
        run_worker();
        bad_mode = 0;
        CHECK_EQ_INT(pages, i < 0 ? 0 : bad_page + 1);
        CHECK_EQ_INT(gray_fallback, GRAY_REPAINT);
        CHECK(menu_redraw_due());
        int before = mono_frames, started = starts;
        bad_mono = 1;
        show_menu();
        CHECK(menu_redraw_due());
        bad_mono = 0;
        show_menu();
        CHECK_EQ_INT(gray_fallback, GRAY_MONO);
        CHECK_EQ_INT(mono_frames, before + 1);
        CHECK(!menu_redraw_due());
        show_menu();                 /* periodic refresh remains mono */
        CHECK_EQ_INT(mono_frames, before + 2);
        CHECK_EQ_INT(starts, started);
        gray_stop();                 /* give gray another chance on a new surface */
    }
    show_menu();
    CHECK(gray);
    gray->stop = 1;
    run_worker();
    CHECK_EQ_INT(gray_fallback, GRAY_OK);  /* deliberate handoff is not a failure */
    CHECK_EQ_INT(restores, 4);
    CHECK_EQ_INT(drawn, 11);
    show_menu();
    CHECK(gray && stack_live);
    launcher.busy = MENU_LOAD;
    int before = mono_frames;
    menu_start();
    CHECK(launcher.worker == &loader && load_starts == 1);
    CHECK(!gray && !stack_live && !frame_live);
    CHECK_EQ_INT(mono_frames, before + 1);
    test_page_rows();
    launcher = (struct menu){ .px = 8, .py = 8, .pointer = 1 };
    bad_page = -1;
    int renders = drawn;
    pages = 0;
    move_test = 1;
    show_menu();
    run_worker();
    gray_join();
    CHECK_EQ_INT(pages, 48);
    CHECK_EQ_INT(drawn, renders + 1);          /* no full redraw for cursor-only motion */
    for (int i = 0; i < 48; ++i) CHECK_EQ_INT(cursor_pos[i], i < 24 ? 0x202 : 0x406);
    CHECK(gray_dirty);                       /* hover change remains pending for next cycle */
    CHECK_EQ_INT(gray_fallback, GRAY_OK);
    gray_dirty = 0;
    launcher.refresh = jiffies + 1000;
    console_mouse(0, 0, 0, -1);       /* scrolling also works without a gray task */
    CHECK(gray_dirty && menu_redraw_due());
    CHECK_EQ_INT(launcher.first, 1);
    CHECK_EQ_INT(tap, 0);
    test_console_keypad();
    launcher.buttons = 1;
    unsigned px = launcher.px;
    console_mouse_reset();
    CHECK_EQ_INT(launcher.buttons, 0);
    CHECK_EQ_INT(launcher.px, px);
    menu = 0;
    CHECK(restore_menu());
    menu->page = 1;
    menu->tile = 0;
    menu->row = 4;
    menu->first = 1;
    release_launch_menu();
    CHECK(!menu && !frame_live && !stack_live);
    CHECK(restore_menu());
    CHECK_EQ_INT(menu->page, 1);
    CHECK_EQ_INT(menu->row, 4);
    CHECK_EQ_INT(menu->first, 1);
    CHECK_EQ_INT(menu->pointer, 0);
    hide_menu();
    CHECK(restore_menu());
    CHECK_EQ_INT(menu->page, 0);
    CHECK_EQ_INT(menu->row, 0);
    hide_menu();
    return check_summary("test_console_gray");
}
