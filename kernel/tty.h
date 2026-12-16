/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef NNNIX_TTY_H
#define NNNIX_TTY_H
#include <stddef.h>
#include <stdint.h>
#include "ledit.h"
#include "sync.h"

#define TTY_LINE 96
#define EINTR 4

/* A terminal: a session and its tasks share canonical line editing. */
#define TTY_TIMEOUT (-2)
#define TTY_EDIT    (-5)             /* local prompt asks for the keypad editor */
#define TTY_HANGUP  (-3)             /* polling backend: terminal input has ended */
struct tty_ops {
    /* Next input byte; -1 when hung up, TTY_TIMEOUT after timeout_ms (0: wait forever). */
    int  (*getc)(void *ctx, uint32_t timeout_ms);
    void (*write)(void *ctx, const char *s, size_t n);
    int  (*poll)(void *ctx);                           /* byte, -1 if empty, TTY_HANGUP at EOF */
};

struct tty {
    const struct tty_ops *ops;
    void *ctx;
    struct ledit ed;
    char line[TTY_LINE];
    uint16_t rpos, rlen;             /* finished line not yet read */
    uint8_t ahead[16], ahead_len;    /* typed while a command ran; read before new input */
    volatile uint8_t prompt;         /* local shell is reading a command prompt */
    volatile uint8_t reading;        /* canonical input owner: 1 reader, 2 poller */
    volatile uint8_t interrupt_pending; /* out-of-band cancel, e.g. SW_INT */
    uint8_t ahead_drop;             /* discard an overflowing type-ahead line through its end */
    /* A shell, its background jobs and pipeline stages all write here; the
     * backend's send (socket pointers, LCD cursor) must not interleave. */
    struct mutex wlock;
};

/* Idle logout (sysctl idle_logout): a terminal read with no input for this
 * many seconds returns end of file, so a waiting shell logs out. 0: never.
 * Readers check it every second, so a change also applies to them. */
#define TTY_IDLE_MAX_SECONDS (7u * 86400u)
extern volatile uint32_t tty_idle_logout_s;

void tty_init(struct tty *t, const struct tty_ops *ops, void *ctx);
/* Explain a keypad editor startup failure without changing the command. */
void tty_keypad_unavailable(struct tty *t);
void tty_edit_replace(struct tty *t, const char *s, unsigned n); /* one printable NUL record, no Enter */
/* The prompt syscall retains the claim across its nested keypad editor. */
int tty_reader_claim(struct tty *t);
void tty_reader_release(struct tty *t);
int tty_read_owned(struct tty *t, char *buf, size_t n);
int  tty_read(struct tty *t, char *buf, size_t n);    /* bytes; 0 at end of file; -EINTR on Ctrl-C */
void tty_write(struct tty *t, const char *s, size_t n);   /* "\n" becomes "\r\n" */
/* Non-blocking check for Ctrl-C while nobody reads the terminal: pending input
 * is moved to the type-ahead buffer; returns 1 (and drops the ^C) if one came. */
int  tty_interrupted(struct tty *t);
/* Request cancellation without putting a byte into a possibly full input
 * queue. The next read or foreground interrupt check consumes it. */
void tty_interrupt(struct tty *t);

#endif
