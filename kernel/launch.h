/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef NNNIX_LAUNCH_H
#define NNNIX_LAUNCH_H
#include <stdint.h>
struct nn_exec;

/* A protected shell hands one program to kd, then returns normally. The
 * program starts only after that shell's allocations have been reaped. */
int launch_program(const struct nn_exec *req);
/* Menu worker loads; kd finishes only after joining/reaping that worker.
 * A null request discards the image, e.g. on unexpected worker failure. */
int launch_load(const char *path);
int launch_menu_request(void);             /* Standard: reserve in kd before worker allocation */
void launch_menu_cancel(void);
int launch_finish(const struct nn_exec *req);
int launch_active(void);
int launch_take_error(int consume);               /* kd: peek or consume last deferred failure */
void launch_poll(void);                    /* kd, after console/telnet cleanup */
void launch_task_reaped(uint16_t pid);      /* task_free, after all frees */
#endif
