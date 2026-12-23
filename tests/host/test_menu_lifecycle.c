/* SPDX-License-Identifier: GPL-3.0-or-later */
#define MENU_EXTERNAL
#include "../../kernel/menu.c"
#include "check.h"
#include <setjmp.h>

volatile uint32_t jiffies;
static struct task worker;
static struct loaded_image image;
static jmp_buf done;
static int loads, joins, spawns, result, exitcode;

struct task *task_spawn(const char *name, void (*entry)(void *), void *arg,
                        uint32_t stack, uint8_t prio, int flags)
{
    CHECK(name && entry == ui_load && !arg && stack && prio && !flags);
    ++spawns;
    worker.state = TASK_READY;
    return &worker;
}

int exec_load_menu(const char *path, struct exec_image *out)
{
    CHECK(path && out == &menu_image);
    ++loads;
    if (!result) out->block = &image;
    return result;
}

void task_exit(int code)
{
    exitcode = code;
    worker.state = TASK_ZOMBIE;
    longjmp(done, 1);
}

int task_join(struct task *t, uint32_t *cpu_ms)
{
    CHECK(t == &worker && t->state == TASK_ZOMBIE && !cpu_ms);
    ++joins;
    return exitcode;
}

static void finish(void)
{
    if (!setjmp(done)) ui_load(0);
}

int main(void)
{
    CHECK(menu_ui_request());
    CHECK_EQ_INT(spawns, 1);
    CHECK_EQ_INT(menu_ui_reap(), -1);
    CHECK(menu_ui_drop() == 0);
    menu_ui_request();
    CHECK_EQ_INT(spawns, 1);
    CHECK_EQ_INT(joins, 0);
    finish();
    CHECK_EQ_INT(loads, 1);
    CHECK(menu_ui_drop() == 0);  /* publish only after reaping the task */
    CHECK_EQ_INT(menu_ui_reap(), 1);
    CHECK_EQ_INT(joins, 1);
    CHECK(menu_ui_drop() == &image);
    CHECK(!menu_ui_request());   /* it is there */
    menu_ui_hide();
    CHECK(menu_ui_drop() == 0);

    jiffies = 100;
    result = SYS_EIO;
    menu_ui_request();
    CHECK_EQ_INT(spawns, 2);
    finish();
    CHECK_EQ_INT(menu_ui_reap(), 0);
    CHECK_EQ_INT(joins, 2);
    CHECK(menu_ui_drop() == 0);
    jiffies += 4999;
    CHECK(!menu_ui_request());   /* it just failed: the recovery screen */
    CHECK_EQ_INT(spawns, 2);
    ++jiffies;
    result = 0;
    menu_ui_request();
    CHECK_EQ_INT(spawns, 3);
    finish();
    CHECK_EQ_INT(menu_ui_reap(), 1);
    CHECK(menu_ui_drop() == &image);
    return check_summary("test_menu_lifecycle");
}
