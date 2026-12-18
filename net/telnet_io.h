/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef NNNIX_TELNET_IO_H
#define NNNIX_TELNET_IO_H

#include "telnet.h"
#include "../kernel/tty.h"

#define TELNET_IO_PATH "/bin/telnetio"

struct telnet_io;
struct telnet_io_api {
    const volatile uint32_t *ticks;
    int (*recv)(int sn, void *buf, uint16_t n, uint32_t timeout_ms);
    int (*send)(int sn, const void *buf, uint32_t n);
    uint16_t (*available)(int sn);
};
struct telnet_io_ops {
    struct tty_ops tty;
    int (*greet)(struct telnet_io *);
};
struct telnet_io {
    const struct telnet_io_api *api;
    const volatile uint8_t *interrupt_pending;
    struct telnet tn;
    uint8_t sn, rpos, rlen;
    volatile uint8_t hangup, closing;
    uint8_t rx[32];
};

#ifndef NNNIX_TELNET_NXE
extern const struct telnet_io_ops telnet_stream_ops;
#endif

#endif
