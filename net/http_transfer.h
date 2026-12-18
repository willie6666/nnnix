/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef NNNIX_HTTP_TRANSFER_H
#define NNNIX_HTTP_TRANSFER_H

#include <stddef.h>
#include "http.h"
#include "../lib/sys.h"

#define HTTP_TRANSFER_PATH "/bin/httpd"
#define HTTP_SOCKET 4

struct http_api {
    const volatile uint32_t *ticks;
    int (*recv)(int, void *, uint16_t, uint32_t);
    int (*send)(int, const void *, uint32_t);
    int (*format)(char *, size_t, const char *, ...);
    int (*stat)(const char *, struct nn_stat *);
    int (*open)(const char *, int);
    int (*seek)(int, int32_t, int);
    int (*read)(int, void *, uint32_t);
    int (*write)(int, const void *, uint32_t);
    int (*close)(int);
    int (*rename)(const char *, const char *);
    int (*guard)(const char *, struct nn_fileguard *);
    int (*mutate)(const char *, const char *, const struct nn_mutation *);
    int (*tag)(int);
    int (*owned)(const char *);
    void (*untag)(const char *, const char *);
};

struct http_transfer {
    struct http_request req;
    uint8_t rx[128];
    char line[HTTP_LINE];
    char temp[32];
    int pos, len;
    uint32_t deadline;
    const struct http_api *api;
    uint8_t *temp_scanned;
};
struct listener;
struct http_daemon_api {
    struct http_api transfer;
    int (*poll)(struct listener *, int);
    int (*admission)(int);   /* 0 = want service, 1 = claim request, -1 = release */
    void (*disconnect)(int);
    void (*abort)(int);
    void (*sleep)(uint32_t);
    void *(*alloc)(size_t);
    void (*free)(void *);
};
typedef void (*http_daemon_entry)(const struct http_daemon_api *);

void http_daemon_run(const struct http_daemon_api *api);
void http_request_run(struct http_transfer *t);

#endif
