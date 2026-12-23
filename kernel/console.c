/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "console.h"
#include "sync.h"
#include "task.h"
#include "tty.h"
#include "klog.h"
#include "vt.h"
#include "kmem.h"
#include "launch.h"
#include "menu.h"
#ifdef MENU_EXTERNAL
#include "xip.h"
#endif
#include "scrollback.h"
#include "../arch/nuc140/arch.h"
#include "../arch/nuc140/regs.h"
#include "../drivers/font3x5.h"
#include "../drivers/font5x7.h"
#include "../drivers/kbd.h"
#include "../drivers/lcd.h"
#include "../lib/sys.h"
#include "../net/http.h"
#include "../user/rescue.h"

#define INPUT_QUEUE 64u

static struct task *shell_task;
static struct menu *menu;
static uint32_t menu_return;   /* page, tile, row, first; not a heap pin */
static uint8_t button, tap;           /* a key from the keypad; one a mouse click stands for */
static uint8_t booting = 1;

static struct vt vt;
static struct tty tty0;
static uint8_t queue[INPUT_QUEUE];
static uint32_t head, tail;          /* protected by irq_save */
static struct sem input_ready;

/* The LCD is shared by the terminal (any task writing to tty0, kd's notices)
 * and /dev/lcd: lcd_lock keeps their SPI transfers apart. */
static struct mutex lcd_lock;
static volatile uint8_t graphics;    /* /dev/lcd owns the picture */
static uint16_t graphics_owner;      /* the pid that opened it */

/* ---- The text on the LCD ----
 * Two sizes: the 5x7 font in 6x8 cells (21x8) and the 3x5 font in 4x6 cells
 * (32x10). A 4x6 row straddles the LCD's 8-pixel pages, so a page is built
 * from the (at most two) rows it shows, column by column, and sent as it is
 * computed: no frame buffer, little stack. Everything below runs under
 * lcd_lock. */
static const struct shape { uint8_t w, h, cols, rows; } shapes[2] = { { 6, 8, 21, 8 }, { 4, 6, 32, 10 } };
static uint8_t small;                /* the size in use: shapes[small] */

/* Scrollback (scrollback.h), in a ring allocated while the console shell
 * runs (hist_size bytes). view: how many lines back the screen shows, 0 for
 * the live terminal. */
static struct scrollback hist;
static uint32_t hist_size = 512;
static uint32_t view;

static void scrolled(void *ctx, const char *row, int n)
{
    (void)ctx;
    scrollback_push(&hist, row, n);
    if (view && view < scrollback_lines(&hist)) view++;   /* the screen keeps showing the same lines */
}

static int unscroll(void *ctx, char *row, int n)
{
    (void)ctx;
    return !view && scrollback_pop(&hist, row, n);
}

/* Row r of the screen as shown: the terminal's, or one from the scrollback
 * (into buf); 0 for a blank one. */
static const char *shown_row(int r, char *buf)
{
    const struct shape *s = &shapes[small];
    if (r < 0 || r >= s->rows) return 0;
    if (!view) return vt.grid[r];
    int from_top = (int)view - r;                    /* the screen's top is `view` lines back */
    if (from_top <= 0) return vt.grid[-from_top];
    return scrollback_line(&hist, (uint32_t)from_top - 1u, buf, VT_COLS_MAX) ? buf : 0;
}

/* Where the pixels go: the LCD, or a frame (console_frame). */
static uint8_t *frame;
static int frame_at;

static int run_begin(int p, int x_hi)
{
    if (!frame) return lcd_run_begin(p, x_hi);
    frame_at = p * 128 + x_hi;
    return 0;
}
static int run_byte(uint8_t b)
{
    if (!frame) return lcd_run_byte(b);
    frame[frame_at--] = b;
    return 0;
}
static void run_end(void) { if (!frame) lcd_run_end(); }

/* Pixel column i of character c, bit 0 at the top. */
static uint32_t glyph(char c, int i)
{
    unsigned ch = (unsigned char)c >= 0x20 && (unsigned char)c <= 0x7f ? (unsigned char)c - 0x20u : '?' - 0x20u;
    if (!small) return i < 5 ? font5x7[ch][i] : 0;
    return i < 3 ? (font3x5[ch] >> (5 * i)) & 0x1fu : 0;
}

/* In 3x5 mode each group of three LCD pages spans four 6-pixel rows. */
static int page_row(int p) { return small ? p + p / 3 : p; }

/* The pixel columns x_hi down to x_lo of page p, which shows rows r0 = the
 * first that reaches into it, with text a, and r0 + 1 with text b (0: blank). */
static int paint_rows(int p, int r0, int x_lo, int x_hi, const char *a, const char *b)
{
    const struct shape *s = &shapes[small];
    int shift = 8 * p - r0 * s->h, top1 = s->h - shift;
    int cx = view ? -1 : vt.x, cy = vt.y, under = 1 << (s->h - 1);
    if (!small) b = 0;
    if (run_begin(p, x_hi)) return -1;
    int col = x_hi / s->w, i = x_hi % s->w;
    for (int x = x_hi; x >= x_lo; --x) {
        uint32_t bits = 0;
        if (col < s->cols) {
            if (a) {
                uint32_t g = glyph(a[col], i) | (col == cx && r0 == cy ? (uint32_t)under : 0);
                bits |= g >> shift;
            }
            if (b) bits |= (glyph(b[col], i) | (col == cx && r0 + 1 == cy ? (uint32_t)under : 0)) << top1;
        }
        if (run_byte((uint8_t)bits)) return -1;
        if (i) --i;
        else { i = s->w - 1; --col; }
    }
    run_end();
    return 0;
}

/* Page p of the live terminal: its rows come straight from the grid (this
 * runs on the stack of whoever writes to the console). */
static int paint(int p, int x_lo, int x_hi)
{
    const struct shape *s = &shapes[small];
    int r0 = page_row(p);
    return paint_rows(p, r0, x_lo, x_hi, r0 < s->rows ? vt.grid[r0] : 0, r0 + 1 < s->rows ? vt.grid[r0 + 1] : 0);
}

/* Scrolled terminal, visited bottom first: walk the history just once,
 * caching the two text rows that may share adjacent LCD pages. */
struct view_rows {
    struct scrollback_iter iter;
    char buf[2][VT_COLS_MAX];
    int last[2];
    uint32_t lines;
};

static const char *view_row(struct view_rows *v, int r)
{
    if (r >= shapes[small].rows) return 0;
    int back = (int)view - r - 1;
    if (back < 0) return vt.grid[-back - 1];
    if ((uint32_t)back >= v->lines) return 0;
    int slot = r & 1;
    if (v->last[slot] != r) {
        uint32_t target = v->lines - (uint32_t)back;
        while (v->iter.left > target) scrollback_prev(&hist, &v->iter, 0, 0);
        if (!scrollback_prev(&hist, &v->iter, v->buf[slot], VT_COLS_MAX)) return 0;
        v->last[slot] = r;
    }
    return v->buf[slot];
}

static void paint_all(void)
{
    if (!view) {
        for (int p = 0; p < 8; ++p) if (paint(p, 0, 127)) break;
        return;
    }
    struct view_rows v = { .last = { -1, -1 } };
    scrollback_iter(&hist, &v.iter);
    v.lines = v.iter.left;
    for (int p = 7; p >= 0; --p) {
        int r0 = page_row(p);
        const char *b = view_row(&v, r0 + 1), *a = view_row(&v, r0);
        if (paint_rows(p, r0, 0, 127, a, b)) break;
    }
}

/* Pixel columns waiting to be drawn: [dirty_lo, dirty_hi] of each page, none
 * when lo > hi. The terminal's callbacks only mark them, and flush() draws
 * once vt_write has returned: drawing deep under the terminal's own calls
 * (a newline's repaint) took a program printing to the LCD 176 B deeper into
 * its stack than one printing to telnet. A page is also drawn once however
 * many of its cells changed. */
static uint8_t dirty_lo[8] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff }, dirty_hi[8];

static void mark(int p, int lo, int hi)
{
    if (lo < dirty_lo[p]) dirty_lo[p] = (uint8_t)lo;
    if (hi > dirty_hi[p]) dirty_hi[p] = (uint8_t)hi;
}

static void flush(void)
{
    for (int p = 0; p < 8; ++p) {
        if (dirty_lo[p] <= dirty_hi[p] && !graphics && !view && !menu &&
            paint(p, dirty_lo[p], dirty_hi[p])) break;   /* leave the undrawn range pending */
        dirty_lo[p] = 0xff;
        dirty_hi[p] = 0;
    }
}

/* The terminal's own repaints; scrolled back, the screen stays. */
static void redraw(void *ctx)
{
    (void)ctx;
    for (int p = 0; p < 8; ++p) mark(p, 0, 127);
}

static void draw(void *ctx, int col, int row, char c, int cursor)
{
    (void)ctx; (void)c; (void)cursor;
    const struct shape *s = &shapes[small];
    for (int p = row * s->h / 8; p <= (row * s->h + s->h - 1) / 8; ++p)
        mark(p, col * s->w, col * s->w + s->w - 1);
}

/* The console's own keys (kbd.h); others while scrolled back return to the
 * terminal first. */
static void key(uint8_t k)
{
    const struct shape *s = &shapes[small];
    uint32_t was = view, max = scrollback_lines(&hist);
    if (k == KBD_PAGE_UP) view = view + s->rows - 1u < max ? view + s->rows - 1u : max;
    else if (k == KBD_LINE_UP) view = view < max ? view + 1u : max;
    else if (k == KBD_PAGE_DOWN) view = view > s->rows - 1u ? view - (s->rows - 1u) : 0;
    else if (k == KBD_LINE_DOWN) view = view ? view - 1u : 0;
    else if (k == KBD_TEXT_SMALL || k == KBD_TEXT_LARGE) {
        small = k == KBD_TEXT_SMALL;
        view = 0;
        vt_resize(&vt, shapes[small].cols, shapes[small].rows);
        flush();
        return;
    } else view = 0;
    if (view != was && !graphics) paint_all();
}

static void text(const char *s, size_t n)
{
    mutex_lock(&lcd_lock);
    vt_write(&vt, s, n);
    flush();
    mutex_unlock(&lcd_lock);
}

/* ---- The launcher in four shades ----
 * The way nngray4.h shows them (the user's pick, docs/GRAYSCALE.md): the
 * controller scanning at 95 Hz, SPI3 at 12.5 MHz, one picture every
 * 10549 us in a 3-phase cycle, each pixel's phases offset by an 8x8 Bayer
 * cell. A task above kd sends the phases while the launcher is up (2.2 KiB
 * for the two planes and a page, freed when it stops); the launcher's picture
 * is drawn again between two cycles whenever kd marks it dirty. It stops for
 * a program's display, a shell, or a launch, and lcd_clear() puts back the
 * kernel's SPI speed and scan. */
#define GRAY_US      10549u
#define GRAY_LEAD_US 600u            /* page 0 goes out this long before a phase */
#define GRAY_LATE_US 500u            /* later than this: restart the schedule */
struct gray { uint8_t planes[2 * LCD_FRAME], page[128]; volatile uint8_t stop; };
static struct gray *volatile gray;
static struct task *gray_task;          /* kd owns the join */
static volatile uint8_t gray_dirty;  /* draw the picture again */
enum { GRAY_OK, GRAY_REPAINT, GRAY_MONO };
static volatile uint8_t gray_fallback;

static uint32_t micros(void)
{
    uint32_t j, t;
    do { j = jiffies; t = SYST_CVR; } while (j != jiffies);
    return j * 1000u + (TICKS_PER_MS - 1u - t) * 1000u / TICKS_PER_MS;
}

static uint32_t until(uint32_t at)
{
    for (;;) {
        uint32_t now = micros();
        int32_t left = (int32_t)(at - now);
        if (left <= 0) return now;
        if (left > 1500) task_sleep((uint32_t)(left - 500) / 1000u);
    }
}

/* Page p of the picture for a phase: level 1 dark in one phase of three,
 * level 2 in two, the rows of each column taking turns by Bayer group. */
static int gray_page(struct gray *g, unsigned p, unsigned phase, unsigned cursor)
{
    static const uint8_t group[3][8] = { { 0x55, 0x22, 0x55, 0x08, 0x55, 0x22, 0x55, 0x80 },
                                         { 0xaa, 0x44, 0xaa, 0x10, 0xaa, 0x44, 0xaa, 0x00 },
                                         { 0x00, 0x99, 0x00, 0xe7, 0x00, 0x99, 0x00, 0x7f } };
    const uint8_t *lo = g->planes + p * 128u, *hi = lo + LCD_FRAME;
    const uint8_t *d1 = group[phase], *d2 = group[phase == 2u ? 0 : phase + 1u];
    for (unsigned x = 0; x < 128; ++x) {
        uint8_t l = lo[x], h = hi[x];
        g->page[x] = (uint8_t)((l & h) | (l & d1[x & 7u]) | (h & ~d2[x & 7u]));
    }
    menu_cursor(g->page, p, cursor);
    mutex_lock(&lcd_lock);
    int e = lcd_bytes(p * 128u, g->page, 128);
    mutex_unlock(&lcd_lock);
    return e;
}

static void gray_main(void *arg)
{
    struct gray *g = arg;
    mutex_lock(&lcd_lock);
    int e = lcd_set_mode(NN_LCD_FAST);
    if (!e) lcd_fast_spi();
    mutex_unlock(&lcd_lock);
    if (e) goto restore;
    uint32_t next = micros() + 2u * GRAY_US;
    unsigned phase = 0, cursor = 128u;
    while (!g->stop && !graphics) {
        if (!phase) {
            if (gray_dirty) {
                gray_dirty = 0;
                mutex_lock(&lcd_lock);
                if (booting) menu_boot(g->planes, g->planes + LCD_FRAME, jiffies);
                else if (menu) menu_render(menu, g->planes, g->planes + LCD_FRAME, 0, 0);
                mutex_unlock(&lcd_lock);
            }
            cursor = menu_cursor_pos(menu);
        }
        until(next - GRAY_LEAD_US);
        if ((e = gray_page(g, 0, phase, cursor))) break;
        uint32_t at = until(next);
        if ((int32_t)(at - next) > (int32_t)GRAY_LATE_US) next = at;
        for (unsigned p = 1; p < 8; ++p) if ((e = gray_page(g, p, phase, cursor))) goto restore;
        next += GRAY_US;
        phase = phase == 2u ? 0 : phase + 1u;
    }
restore:
    mutex_lock(&lcd_lock);
    lcd_clear();
    /* Publish the fallback before releasing ownership of the display. */
    if (e) gray_fallback = GRAY_REPAINT;
    mutex_unlock(&lcd_lock);
    gray = 0;
    kfree(g);
    task_exit(0);
}

static void gray_join(void)
{
    if (gray_task) {
        task_join(gray_task, 0);
        gray_task = 0;
    }
}

/* kd: show the launcher in gray (a redraw if it already is); 0 if it cannot. */
static int gray_show(void)
{
    gray_dirty = 1;                    /* the new worker can preempt task_spawn */
    if (gray) return 1;                /* the worker publishes failures before clearing gray */
    gray_join();                     /* a failed worker can stop on its own */
    if (gray_fallback) return 0;

    /* A new Telnet session allocates from the top. Keep these temporary
     * planes beside the low renderer stack so reclaiming both coalesces. */
    struct gray *g = kmalloc(sizeof *g);
    if (!g) return 0;
    g->stop = 0;
    gray = g;
    gray_task = task_spawn("gray", gray_main, g, 768, 1, 0);
    if (!gray_task) {
        gray = 0;
        kfree(g);
        return 0;
    }
    return 1;
}

/* Stop gray and reclaim its task stack as well as its display planes. */
static void gray_stop(void)
{
    uint32_t s = irq_save();          /* gray_main can independently exit on graphics */
    if (gray) gray->stop = 1;
    irq_restore(s);
    gray_join();
    gray_fallback = GRAY_OK;          /* retry gray at the next launcher activation */
}

int console_lcd_claim(void)
{
    uint32_t s = irq_save();
    int busy = graphics;
    graphics = 1;
    if (!busy) graphics_owner = task_self()->pid;
    irq_restore(s);
    while (gray) task_sleep(2);          /* it stops when it sees graphics */
    return busy ? SYS_EBUSY : 0;
}

uint16_t console_lcd_owner(void) { return graphics ? graphics_owner : 0; }

int console_lcd_write(uint32_t off, const void *p, uint32_t n)
{
    mutex_lock(&lcd_lock);
    int e = lcd_bytes(off, p, n);
    mutex_unlock(&lcd_lock);
    return e ? SYS_EIO : 0;
}

int console_lcd_mode(unsigned mode)
{
    if (mode & ~(NN_LCD_ALL_ON | NN_LCD_INVERT | NN_LCD_FAST)) return SYS_EINVAL;
    mutex_lock(&lcd_lock);
    int e = !graphics || graphics_owner != task_self()->pid ? SYS_ENODEV :
            lcd_set_mode(mode) ? SYS_EIO : 0;
    mutex_unlock(&lcd_lock);
    return e;
}

#if LCD_SCAN
int console_lcd_scan(struct nn_lcdscan *scan)
{
    if (!graphics || graphics_owner != task_self()->pid) return SYS_ENODEV;
    return lcd_scan(scan) ? SYS_EINVAL : 0;
}
#endif

void console_lcd_owner_exit(uint16_t pid)
{
#if LCD_SCAN
    if (graphics_owner == pid) lcd_scan(0);
#else
    (void)pid;
#endif
}

void console_lcd_release(void)
{
    mutex_lock(&lcd_lock);
    graphics = 0;
    graphics_owner = 0;
    view = 0;
    lcd_clear();
    if (menu) menu->refresh = jiffies;
    vt_redraw(&vt);
    flush();
    mutex_unlock(&lcd_lock);
}

void console_input(const uint8_t *bytes, int n)
{
    int queued = 0;
    for (int i = 0; i < n; ++i) {
        if (bytes[i] >= 0x80u || view) {             /* the console's keys; any key ends scrolling */
            mutex_lock(&lcd_lock);
            key(bytes[i]);
            mutex_unlock(&lcd_lock);
            if (bytes[i] >= 0x80u) continue;
        }
        uint32_t s = irq_save();
        if (head - tail < INPUT_QUEUE) { queue[head++ % INPUT_QUEUE] = bytes[i]; queued = 1; }
        irq_restore(s);
    }
    if (queued) sem_give(&input_ready);
}

/* The scrollback ring, while the console shell runs: a new one, empty, or
 * none. 0, or -1 when there is no memory for the new one (the old one stays).
 * The ring gets the size its buffer was allocated for, read once; a resize
 * that another one overtook meanwhile installs nothing (review R48: two
 * shells resizing at once installed one's size with the other's buffer). */
static int history(int on)
{
    uint32_t size = hist_size;
    char *buf = on && size ? kmalloc_high(size) : 0;
    if (on && size && !buf) return -1;
    mutex_lock(&lcd_lock);
    if (on && size != hist_size) {                     /* overtaken: the newer size's ring stays */
        mutex_unlock(&lcd_lock);
        kfree(buf);
        return 0;
    }
    kfree(hist.buf);
    scrollback_init(&hist, buf, size);
    if (view) { view = 0; redraw(0); flush(); }
    mutex_unlock(&lcd_lock);
    return 0;
}

static volatile uint8_t mode = CONSOLE_ASK;
static uint8_t notice_shown;         /* the off notice is on the screen */

static int console_getc(void *ctx, uint32_t timeout_ms)
{
    (void)ctx;
    uint32_t start = jiffies;
    for (;;) {
        if (task_self()->killed || mode == CONSOLE_OFF) return -1;
        if (tty0.interrupt_pending) return TTY_TIMEOUT;
        uint32_t s = irq_save();
        if (tail != head) {
            int c = queue[tail++ % INPUT_QUEUE];
            irq_restore(s);
            return c;
        }
        irq_restore(s);
        uint32_t wait = 200;
        if (timeout_ms) {
            uint32_t waited = jiffies - start;
            if (waited >= timeout_ms) return TTY_TIMEOUT;
            if (timeout_ms - waited < wait) wait = timeout_ms - waited;
        }
        sem_take(&input_ready, wait);
    }
}

static int console_poll_byte(void *ctx)
{
    (void)ctx;
    if (task_self()->killed || mode == CONSOLE_OFF) return TTY_HANGUP;
    uint32_t s = irq_save();
    int c = tail != head ? queue[tail++ % INPUT_QUEUE] : -1;
    irq_restore(s);
    return c;
}

static void console_write(void *ctx, const char *s, size_t n)
{
    (void)ctx;
    text(s, n);
}

static const struct tty_ops console_ops = { console_getc, console_write, console_poll_byte };

/* The screen's text as shown (scrolled back or not), for tests. */
size_t console_snapshot(char *buf, size_t size)
{
    char row[VT_COLS_MAX];
    size_t n = 0;
    mutex_lock(&lcd_lock);
    if (menu && !graphics) {
        n = menu_render(menu, 0, 0, buf, size);
        mutex_unlock(&lcd_lock);
        return n;
    }
    for (int r = 0; r < shapes[small].rows; ++r) {
        const char *t = shown_row(r, row);
        int end = t ? shapes[small].cols : 0;
        while (end > 0 && t[end - 1] == ' ') --end;
        for (int c = 0; c < end && n < size; ++c) buf[n++] = t[c];
        if (n < size) buf[n++] = '\n';
    }
    mutex_unlock(&lcd_lock);
    return n;
}

void console_frame(uint8_t out[1024])
{
    mutex_lock(&lcd_lock);
    if (menu && !graphics) menu_render(menu, 0, out, 0, 0);
    else {
        frame = out;
        paint_all();
        frame = 0;
    }
    mutex_unlock(&lcd_lock);
}

int console_text_size(int s)
{
    if (s > 1) return -1;
    if (s >= 0 && s != small) {
        mutex_lock(&lcd_lock);
        key(s ? KBD_TEXT_SMALL : KBD_TEXT_LARGE);
        mutex_unlock(&lcd_lock);
    }
    return small;
}

int console_history(int bytes)
{
    if (bytes > 8192) return SYS_EINVAL;
    if (bytes >= 0 && (uint32_t)bytes != hist_size) {
        uint32_t was = hist_size;
        hist_size = (uint32_t)bytes;
        if (shell_task && history(1)) {              /* a new ring, empty */
            uint32_t s = irq_save();
            if (hist_size == (uint32_t)bytes) hist_size = was;   /* unless another resize came since */
            irq_restore(s);
            return SYS_ENOMEM;
        }
    }
    return shell_task && !hist.buf ? 0 : (int)hist_size;
}


static void shell(void *arg)
{
    (void)arg;
    task_self()->tty = &tty0;
    shell_session();
}

static const char clear[] = "\x1b[2J\x1b[H";

static void start_shell(void)
{
    tty_init(&tty0, &console_ops, 0);
    text(clear, sizeof clear - 1);
    shell_task = task_spawn("nsh", shell, 0, shell_stack_size(), 5, TASK_LONG_LIVED);
    if (shell_task && history(1)) kprintf("console: no memory for the %u-byte scrollback\n", hist_size);
    notice_shown = 0;
}

struct tty *console_tty(void) { return &tty0; }

int console_menu_active(void) { return menu != 0; }

/* Only kd sends button edges. A held key cannot repeat across a handoff. */
void console_button(int key)
{
    if (shell_task) {
        uint8_t c;
        if (tty0.prompt && !view && (key == 5 || key == 9))
            c = key == 5 ? 0x14 : '\n';     /* edit or submit, at command prompt only */
        else if (key == 10 && tty0.reading == 1 && mode == CONSOLE_ASK) c = 4;
        else return;
        console_input(&c, 1);
    } else if (menu && !menu->busy && !launch_active()) button = key;
}

void console_mouse_reset(void)
{
    if (menu) menu->buttons = 0;       /* pointer position and hover stay as they were */
}

/* kd only: a mouse report while the launcher is up moves its pointer. */
void console_mouse(int buttons, int dx, int dy, int wheel)
{
    if (!menu || graphics) return;
    if (!gray) {
        if (!wheel) return;             /* monochrome fallback has no pointer */
        buttons = dx = dy = 0;
    }
    mutex_lock(&lcd_lock);
    unsigned old = menu->tile | ((unsigned)menu->row << 8);
    unsigned first = menu->first;
    int k = menu_mouse(menu, buttons, dx, dy, wheel);
    if (first != menu->first) {
        menu->refresh = jiffies;       /* also refresh a monochrome fallback */
        gray_dirty = 1;
    }
    if (old != (menu->tile | ((unsigned)menu->row << 8))) gray_dirty = 1;
    mutex_unlock(&lcd_lock);
    if (k) tap = (uint8_t)k;
}

#ifdef MENU_EXTERNAL
static void release_menu_ui(void)
{
    struct loaded_image *block = menu_ui_drop();
    if (!block) return;
    mutex_lock(&lcd_lock);
    menu_ui_hide();
    mutex_unlock(&lcd_lock);
    xip_release(block);
}
#else
#define release_menu_ui() ((void)0)
#endif

static void hide_menu(void)
{
    gray_stop();
    release_menu_ui();
    mutex_lock(&lcd_lock);
    kfree(menu);
    menu = 0;
    mutex_unlock(&lcd_lock);
}

/* Preserve navigation, not a heap allocation: a foreground app may hand
 * off to an image that needs the whole contiguous high block. */
static void release_launch_menu(void)
{
    menu_return = menu->page | (uint32_t)menu->tile << 8 |
                  (uint32_t)menu->row << 16 | (uint32_t)menu->first << 24;
    hide_menu();
}

static int restore_menu(void)
{
    struct menu *m = kmalloc_high(sizeof *m);
    if (!m) return 0;
    *m = (struct menu){ .refresh = jiffies, .px = 256, .py = 128 };
    /* Cortex-M0 cannot use a combined unaligned store for these fields. */
    volatile struct menu *fields = m;
    fields->page = (uint8_t)menu_return;
    fields->tile = (uint8_t)(menu_return >> 8);
    fields->row = (uint8_t)(menu_return >> 16);
    fields->first = (uint8_t)(menu_return >> 24);
    menu_return = 0;
    menu = m;
    return 1;
}

/* A temporary frame costs no RAM while a game or shell is running. */
static void show_menu(void)
{
    if (!booting) menu->refresh = jiffies + (menu->running ? 100 : 1000);
    if (graphics || ((booting || !menu->busy) && gray_show())) return;
    uint8_t *p = kmalloc(LCD_FRAME);
    if (!p) return;
    mutex_lock(&lcd_lock);
    if (!graphics) {
        if (booting) menu_boot(0, p, jiffies);
        else menu_render(menu, 0, p, 0, 0);
        if (!lcd_set_mode(0) && !lcd_bytes(0, p, LCD_FRAME) && gray_fallback)
            gray_fallback = GRAY_MONO;
    }
    mutex_unlock(&lcd_lock);
    kfree(p);
}

/* Finish painting and release the temporary frame before loading NXE. */
static void menu_start(void)
{
    gray_stop();
    show_menu();
    release_menu_ui();
    menu->worker = task_spawn("open", menu_worker, menu, 1152u, 5, 0);
    if (!menu->worker) { menu->busy = 0; menu->error = SYS_ENOMEM; }
}

static int menu_redraw_due(void)
{
    return gray_fallback == GRAY_REPAINT || (int32_t)(jiffies - menu->refresh) >= 0;
}

void console_poll(int ready)
{
    if (booting) {
        if (jiffies < 1100u || !ready) { show_menu(); return; }
        gray_dirty = 0;              /* the boot picture stays until show_menu() */
        booting = 0;
    }
    if (shell_task && shell_task->state == TASK_ZOMBIE) {
        task_join(shell_task, 0);
        shell_task = 0;
        history(0);
        mutex_lock(&lcd_lock);
        vt_write(&vt, clear, sizeof clear - 1);       /* discard the previous session's text */
        mutex_unlock(&lcd_lock);
    }
    if (shell_task) return;
#ifdef MENU_EXTERNAL
    int menu_ready = menu_ui_reap();
    if (menu_ready < 0) { gray_dirty = 0; return; }   /* the mouse may have asked for a picture */
    if (menu_ready && menu) { menu->refresh = jiffies; gray_dirty = 1; }
#endif
    int k = button, enter = 0, mouse = tap;
    button = tap = 0;
    uint32_t s = irq_save();
    while (tail != head) {
        uint8_t ch = queue[tail++ % INPUT_QUEUE];
        if (ch == '\r' || ch == '\n') enter = 1;
        if (ch >= '1' && ch <= '9') k = ch - '0';
        if (ch == ' ') k = 5;
        if (ch == 27 || ch == 0x7f) k = 10;
        /* Arrows (ESC [ A-D) move as 2 8 6 4. */
        if (ch == 27 && head - tail >= 2u && queue[tail % INPUT_QUEUE] == '[') {
            unsigned a = queue[(tail + 1u) % INPUT_QUEUE] - 'A';
            if (a < 4u) { k = "\2\10\6\4"[a]; tail += 2u; }
        }
    }
    irq_restore(s);
    if (menu && k) menu->pointer = 0;     /* keys hide the pointer */
    if (!k) k = mouse;
    if (menu && menu->worker) {
        if (menu->worker->state != TASK_ZOMBIE) return;
        int result = task_join(menu->worker, 0);
        if (menu->busy == MENU_LOAD) {
            if (!result) {
                result = menu_finish_load(menu);
                if (!result) { release_launch_menu(); return; }
            } else launch_finish(0);
        }
        mutex_lock(&lcd_lock);
        menu->worker = 0;
        menu->error = result;
        menu->busy = 0;
        menu->refresh = jiffies;
        mutex_unlock(&lcd_lock);
        k = enter = 0;
    }
#if defined(NNNIX_COMPACT) && !defined(NNNIX_COMPACT_DIAG)
    if (menu && menu->busy == MENU_LOAD && !menu->worker) {
        if (!graphics && httpd_quiesced()) {
            menu_start();
            if (menu->worker) return;
        } else {
            if (!graphics && (int32_t)(jiffies - menu->refresh) < 0) return;
            menu->busy = 0;
            menu->error = SYS_EBUSY;
        }
        launch_menu_cancel();
        menu->refresh = jiffies;
        k = enter = 0;
    }
#endif
    if (launch_active() || graphics) {
        gray_stop();
        release_menu_ui();
        if (menu) menu->refresh = jiffies;
        notice_shown = 0;
        return;
    }
    int launch_error = launch_take_error(0);
    if (!launch_error && !(menu && menu->error) && (mode != CONSOLE_ASK || enter)) {
        gray_stop();
        if (menu) hide_menu();
        if (mode != CONSOLE_OFF) start_shell();
        else if (!notice_shown) {
            static const char off[] = "\x1b[2J\x1b[Hnnnix console\r\n\r\nThe console is off.";
            text(off, sizeof off - 1);
            notice_shown = 1;
        }
        return;
    }
    if (!menu && !restore_menu()) return;
    if (launch_error) {
        (void)launch_take_error(1);  /* keep it pending if menu allocation failed */
        mutex_lock(&lcd_lock);
        menu->error = launch_error;
        menu->refresh = jiffies;
        mutex_unlock(&lcd_lock);
        k = 0;                /* do not dismiss the result with a queued prior key */
    }
    if (enter && menu->error && !launch_error) k = 5; /* Enter also dismisses notices */
    if (k) {
        mutex_lock(&lcd_lock);
        int action = menu_key(menu, k);
        if (action == MENU_LOAD) menu->busy = action;
        mutex_unlock(&lcd_lock);
        if (action == MENU_SHELL) { hide_menu(); start_shell(); return; }
        if (action == MENU_FONT) console_text_size(!small);
        if (menu->busy) {
#if defined(NNNIX_COMPACT) && !defined(NNNIX_COMPACT_DIAG)
            int e = launch_menu_request();
            if (!e) {
                gray_stop();
                show_menu();
                menu->refresh = jiffies + 1500u;
                return;
            }
            menu->busy = 0;
            menu->error = e;
#else
            menu_start();
            if (menu->worker) return;
#endif
        }
        menu->refresh = jiffies;
    }
#ifdef MENU_EXTERNAL
    /* At boot or after a program, the recovery screen waits until the
     * renderer has failed to load: until then the display stays as it is. */
    if (!menu->busy && menu_ui_request()) return;
#endif
    if (menu_redraw_due()) show_menu();
}

int console_mode(int m)
{
    static const char *const names[] = { "off", "ask", "on" };
    if (m > CONSOLE_ON) return -1;
    if (m >= 0 && m != mode) {
        mode = (uint8_t)m;
        notice_shown = 0;                 /* redraw the notice for the new mode */
        kprintf("console: %s\n", names[m]);
    }
    return mode;
}

void console_init(void)
{
    lcd_init();
    vt_init(&vt, draw, 0);
    vt.redraw = redraw;
    vt.scrolled = scrolled;
    vt.unscroll = unscroll;
    flush();
    /* console_poll draws the first frame on kd's stack. Until then the
     * high end of the heap is still the boot stack (link.ld). */
}
