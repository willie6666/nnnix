/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The public mode API must reject other tasks and unsupported commands. */
#include "../../kernel/console.c"
#include "check.h"

static struct task self = { .pid = 17 };
static int calls, pixel_mode, failed, locked;
struct task *task_self(void) { return &self; }
void task_sleep(uint32_t ms) { (void)ms; }
void mutex_lock(struct mutex *m) { (void)m; CHECK(!locked); locked = 1; }
void mutex_unlock(struct mutex *m) { (void)m; CHECK(locked); locked = 0; }
int lcd_set_mode(unsigned value) { CHECK(locked); ++calls; pixel_mode = (int)value; return failed ? -1 : 0; }

int main(void)
{
    CHECK_EQ_INT(console_lcd_mode(NN_LCD_ALL_ON), SYS_ENODEV);
    CHECK_EQ_INT(console_lcd_mode(8), SYS_EINVAL);
    CHECK_EQ_INT(calls, 0);
    CHECK_EQ_INT(console_lcd_claim(), 0);
    CHECK_EQ_INT(console_lcd_mode(NN_LCD_ALL_ON), 0); CHECK_EQ_INT(pixel_mode, 1);
    CHECK_EQ_INT(console_lcd_mode(NN_LCD_NORMAL), 0); CHECK_EQ_INT(pixel_mode, 0);
    self.pid = 18;
    CHECK_EQ_INT(console_lcd_mode(NN_LCD_ALL_ON), SYS_ENODEV); CHECK_EQ_INT(calls, 2);
    self.pid = 17; failed = 1;
    CHECK_EQ_INT(console_lcd_mode(NN_LCD_ALL_ON), SYS_EIO);
    CHECK_EQ_INT(calls, 3); CHECK(!locked);
    return check_summary("test_lcdmode");
}
