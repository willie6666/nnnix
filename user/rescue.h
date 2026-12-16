/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef NNNIX_RESCUE_H
#define NNNIX_RESCUE_H
#define NSH_NXE_STACK 1536u

unsigned shell_stack_size(void);

void shell_session(void);
void shell_boot(void *arg);
int shell_boot_done(void);
#endif
