/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef NNNIX_LAUNCH_H
#define NNNIX_LAUNCH_H
#include <stdint.h>
struct nn_exec;

/* A protected shell hands one program to kd, then returns normally. The
 * program starts only after that shell's allocations have been reaped. */
int launch_program(const struct nn_exec *req);
int launch_active(void);
void launch_poll(void);                    /* kd, after console/telnet cleanup */
void launch_task_reaped(uint16_t pid);      /* task_free, after all frees */
#endif
