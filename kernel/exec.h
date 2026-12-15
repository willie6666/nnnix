/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef NNNIX_EXEC_H
#define NNNIX_EXEC_H
#include "../lib/nnlib.h"
#include "../lib/sys.h"

extern const struct nn_lib nn_lib;

/* Start req->main (or, with image, a loaded program) as a child of the caller.
 * A non-null paused receives a stopped task with no parent; launch clears
 * its temporary terminal reference after the previous jobs are reaped. */
struct loaded_image;
struct task;
int spawn_child(const struct nn_spawn *req, struct loaded_image *image, struct task **paused);
/* Stage an image without a second task/stack. A staged image keeps its XIP
 * slot until exec_start consumes it (a null request discards it). */
struct exec_image {
    struct loaded_image *block;
    int (*entry)(int, char **);
    uint32_t stack;
};
int exec_load(const char *path, struct exec_image *out);
int exec_start(struct exec_image *image, const struct nn_exec *req, struct task **paused);
/* Load an NXE file (text preferably in APROM) and start it; pid or an error. */
int exec_program(const struct nn_exec *req);
/* Like exec_program, but leave the task paused for the launch manager. */
int exec_prepare(const struct nn_exec *req, struct task **paused);
/* pc lies in program text: APROM above the firmware (kernel/xip.c), or RAM
 * (where text goes when APROM has no room; the kernel never runs there). */
int exec_is_program_code(uint32_t pc);

#endif
