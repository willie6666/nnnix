/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef NNNIX_FS_PRIVATE_H
#define NNNIX_FS_PRIVATE_H

/* Recovery state belongs to the editor, not the HTTP file service. */
#define NN_USBEDIT_JOURNAL "/home/.usbedit"


/* Versioned HTTP stage slots. Older .http-XXXXXXXX.tmp files have no
 * ownership proof and must never be inferred to be safe to delete. */
#define NN_HTTP_STAGE_PREFIX "/home/.http-upload-"
#define NN_HTTP_STAGE_SLOTS 8

/* Private HTTP transaction, not a syscall: begin returns the exclusive
 * writer; end consumes it (NULL destination = discard). */
int vfs_http_begin(const char *stage);
int vfs_http_end(int fd, const char *destination);
int vfs_http_reap(const char *stage);

#endif
