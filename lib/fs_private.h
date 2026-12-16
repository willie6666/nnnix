/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef NNNIX_FS_PRIVATE_H
#define NNNIX_FS_PRIVATE_H

/* Recovery state belongs to the editor, not the HTTP file service. */
#define NN_USBEDIT_JOURNAL "/home/.usbedit"


/* Versioned HTTP stage slots. Older .http-XXXXXXXX.tmp files have no
 * ownership proof and must never be inferred to be safe to delete. */
#define NN_HTTP_STAGE_PREFIX "/home/.http-upload-"
#define NN_HTTP_STAGE_SLOTS 8

/* Kernel-only. These enqueue littlefs attribute access on fsd. */
int rootfs_http_tag(int fd);
int rootfs_http_owned(const char *stage);
void rootfs_http_untag(const char *path, const char *stage);

#endif
