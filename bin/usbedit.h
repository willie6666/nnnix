/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef NNNIX_USBEDIT_H
#define NNNIX_USBEDIT_H
#include <stdint.h>

/* Serialize with the editor's existing display ownership, including recovery.
 * Return 0 on success/no pending transaction, or a negative SYS_* error.
 * EBUSY can mean a pending journal, changed original or wrong USB marker.
 * EAGAIN means the new file is verified, but backup cleanup must be retried.
 * EIO may mean an
 * ambiguous transaction; don't delete or rewrite its files automatically. */
int usbedit_recover(void);
/* Media is the boot-local epoch captured when the document was opened. */
int usbedit_save(const char *path, uint32_t media, uint32_t old_crc, unsigned old_len,
                 const void *edited, unsigned len);
uint32_t usbedit_crc(uint32_t crc, const void *p, unsigned n);
#endif
