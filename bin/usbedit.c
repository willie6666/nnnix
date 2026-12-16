/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "usbedit.h"
#include "../lib/savefile.h"
#include "../lib/stdio.h"

#define JOURNAL "/home/.usbedit"
#define USBEDIT_MAGIC 0x3145554eu   /* NUE1 */
#define USBEDIT_MAX 1024u
#define ABSENT 0
#define OLD 1
#define NEW 2
#define OTHER 4

struct journal {
    uint32_t magic, tag, old_crc, new_crc, old_len, new_len;
    char path[NN_PATH_MAX];
    uint32_t seal;
};

/* One editor/recovery task owns the LCD; leave room on its 1 KiB stack. */
static struct journal tx;
static char key[NN_PATH_MAX], tmp[NN_PATH_MAX], bak[NN_PATH_MAX];
static uint8_t chunk[48];

uint32_t usbedit_crc(uint32_t crc, const void *data, unsigned n)
{
    const uint8_t *p = data;
    crc = ~crc;
    while (n--) {
        crc ^= *p++;
        for (unsigned i = 0; i < 8; ++i)
            crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1u)));
    }
    return ~crc;
}

static uint32_t seal(void)
{
    return usbedit_crc(0, &tx, sizeof tx - sizeof tx.seal);
}

static int paths(void)
{
    if (strncmp(tx.path, "/usb/", 5) || !tx.path[5] || tx.path[NN_PATH_MAX - 1]) return SYS_EINVAL;
    unsigned n = 0;
    for (unsigned i = 0; tx.path[i]; ++i) if (tx.path[i] == '/') n = i + 1;
    if (n + 13 > NN_PATH_MAX) return SYS_ENAMETOOLONG;
    /* Values under 28 bits fit exactly in the 7 hex digits after Z. */
    static const char hex[] = "0123456789abcdef";
    memcpy(key, tx.path, n);
    key[n] = 'z';
    for (unsigned i = 0; i < 7; ++i) key[n + i + 1] = hex[(tx.tag >> (24 - i * 4)) & 15u];
    strcpy(key + n + 8, ".key");
    memcpy(tmp, key, n + 8); strcpy(tmp + n + 8, ".tmp");
    memcpy(bak, key, n + 8); strcpy(bak + n + 8, ".bak");
    return 0;
}

static int exact(const char *path, void *dst, unsigned n)
{
    int fd = sys_open(path, O_RDONLY);
    if (fd < 0) return fd;
    int e = 0;
    for (unsigned got = 0; got < n; got += (unsigned)e) {
        e = sys_read(fd, (char *)dst + got, n - got);
        if (e <= 0) { if (!e) e = SYS_EIO; break; }
    }
    if (e > 0) {
        uint8_t surplus;
        e = sys_read(fd, &surplus, 1);
        if (e > 0) e = SYS_EIO;
    }
    int c = sys_close(fd);
    return e < 0 ? e : c;
}

static int marker(void)
{
    int fd = sys_open(key, O_RDONLY);
    if (fd < 0) return fd == SYS_ENOENT ? SYS_EBUSY : fd;
    const uint8_t *want = (const uint8_t *)&tx;
    unsigned at = 0;
    int e;
    while ((e = sys_read(fd, chunk, sizeof chunk)) > 0) {
        if (at + (unsigned)e > sizeof tx || memcmp(want + at, chunk, (unsigned)e)) {
            e = SYS_EBUSY;
            break;
        }
        at += (unsigned)e;
    }
    int c = sys_close(fd);
    return e < 0 ? e : c < 0 ? c : at == sizeof tx ? 0 : SYS_EBUSY;
}

static int identify(const char *path)
{
    struct nn_stat st;
    int e = sys_stat(path, &st);
    if (e == SYS_ENOENT) return ABSENT;
    if (e < 0) return e;
    if (st.type != NN_TYPE_FILE || (st.size != tx.old_len && st.size != tx.new_len)) return OTHER;
    int fd = sys_open(path, O_RDONLY);
    if (fd < 0) return fd;
    uint32_t crc = 0, n = 0;
    while ((e = sys_read(fd, chunk, sizeof chunk)) > 0) {
        n += (unsigned)e;
        if (n > st.size) break;
        crc = usbedit_crc(crc, chunk, (unsigned)e);
    }
    int c = sys_close(fd);
    if (e < 0 || c < 0) return e < 0 ? e : c;
    if (n != st.size) return OTHER;
    unsigned matches = 0;
    if (n == tx.old_len && crc == tx.old_crc) matches |= OLD;
    if (n == tx.new_len && crc == tx.new_crc) matches |= NEW;
    return matches ? (int)matches : OTHER;
}

static int exclusive(const char *path, const void *data, unsigned n)
{
    int fd = sys_open(path, O_WRONLY | O_CREAT | O_EXCL);
    if (fd < 0) return fd;
    int e = nn_write_all(fd, data, n);
    int c = sys_close(fd);
    return e < 0 ? e : c;
}

static int finish(void)
{
    int e = marker();
    if (e < 0) return e;
    e = sys_unlink(JOURNAL);
    if (!e && !marker()) sys_unlink(key); /* orphan marker after any interruption is harmless */
    return e;
}

static int refuse(int e)
{
    return e == SYS_ENOTSUP || e == SYS_EROFS || e == SYS_EBUSY || e == SYS_EISDIR;
}

static int resume(void)
{
    int e = marker();
    if (e < 0) return e;
    int a = identify(tx.path), b = identify(bak), t = identify(tmp);
    if (a < 0 || b < 0 || t < 0) return a < 0 ? a : b < 0 ? b : t;
    if (a == OLD && b == ABSENT && t == NEW) {
        e = marker();
        if (e < 0) return e;
        e = sys_rename(tx.path, bak);
        if (e < 0) {
            /* These errors guarantee no change; discard only our proven
             * staging file, and only with the old original still in place. */
            if (refuse(e) && !marker() && identify(tx.path) == OLD &&
                identify(bak) == ABSENT && identify(tmp) == NEW && !sys_unlink(tmp)) finish();
            return e;
        }
        a = identify(tx.path); b = identify(bak);
    }
    if (a == ABSENT && b == OLD && t == NEW) {
        e = marker();
        if (e < 0) return e;
        e = sys_rename(tmp, tx.path);
        if (e < 0) {
            /* If staging cannot be renamed, put the intact original back.
             * A failure to restore leaves the journal and artifacts intact. */
            if (refuse(e) && !marker() && identify(tx.path) == ABSENT &&
                identify(bak) == OLD && identify(tmp) == NEW && !sys_rename(bak, tx.path) &&
                identify(tx.path) == OLD && identify(bak) == ABSENT && !marker() &&
                identify(tmp) == NEW && !sys_unlink(tmp)) finish();
            return e;
        }
        a = identify(tx.path); t = identify(tmp);
    }
    if (a == OLD && b == ABSENT && t == ABSENT) return finish(); /* interrupted safe rollback */
    if (a != NEW || t != ABSENT || (b != OLD && b != ABSENT)) return SYS_EIO;
    if (b == OLD) {
        /* Only a complete, independently verified committed target permits
         * removal of the exact old backup recorded for this transaction. */
        e = marker();
        if (e < 0) return e;
        if (identify(tx.path) != NEW || identify(bak) != OLD) return SYS_EIO;
        e = sys_unlink(bak);
        if (e < 0) return SYS_EAGAIN; /* new file verified; backup cleanup still pending */
    }
    return finish();
}

int usbedit_recover(void)
{
    int e = exact(JOURNAL, &tx, sizeof tx);
    if (e == SYS_ENOENT) return 0;
    if (e < 0) return e;
    if (tx.magic != USBEDIT_MAGIC || tx.seal != seal() || tx.old_len > USBEDIT_MAX ||
        tx.new_len > USBEDIT_MAX || paths()) return SYS_EIO;
    return resume();
}

static void prep_name(char stage[NN_PATH_MAX], const char *ext)
{
    strcpy(stage, tmp);
    strcpy(stage + strlen(stage) - 3, ext);
}

static int prepare(const void *edited, unsigned len)
{
    /* A FAT sector's first entry is conservatively refused by rename.
     * Keep an owned first candidate in that slot while trying one other.
     * Removing it before retry can lead FAT to reuse the same slot. */
    char stage[NN_PATH_MAX];
    prep_name(stage, "pre");
    int e = marker();
    if (!e) e = exclusive(stage, edited, len);
    if (e < 0) return e;
    if (identify(stage) != NEW) return SYS_EIO;
    e = marker();
    if (e < 0) return e;
    e = sys_rename(stage, tmp);
    if (e == SYS_ENOTSUP) {
        if (marker() || identify(stage) != NEW || identify(tmp) != ABSENT) return SYS_EIO;
        prep_name(stage, "try");
        e = exclusive(stage, edited, len);
        if (!e) {
            if (identify(stage) != NEW || marker()) return SYS_EIO;
            e = sys_rename(stage, tmp);
            if (e == SYS_ENOTSUP && !marker() && identify(stage) == NEW && identify(tmp) == ABSENT)
                sys_unlink(stage);
        }
        prep_name(stage, "pre");
        if (!marker() && identify(stage) == NEW) sys_unlink(stage);
    }
    if (e < 0) {
        /* Do not assume an uncertain rename failed. Leave any candidate
         * whose ownership is not independently proven. */
        if (e != SYS_EIO && !marker() && identify(stage) == NEW && identify(tmp) == ABSENT)
            sys_unlink(stage);
        if (e != SYS_EIO && !marker() && identify(tmp) == ABSENT) sys_unlink(key);
    }
    return e;
}

int usbedit_save(const char *path, uint32_t old_crc, unsigned old_len,
                 const void *edited, unsigned len)
{
    struct nn_stat st;
    int e = sys_stat(JOURNAL, &st);
    if (!e) return SYS_EBUSY;
    if (e != SYS_ENOENT) return e;
    memset(&tx, 0, sizeof tx);
    if (old_len > USBEDIT_MAX || len > USBEDIT_MAX || nn_normalize(path, tx.path)) return SYS_EINVAL;
    tx.magic = USBEDIT_MAGIC;
    tx.old_crc = old_crc;
    tx.old_len = old_len;
    tx.new_crc = usbedit_crc(0, edited, len);
    tx.new_len = len;
    tx.tag = usbedit_crc(sys_uptime() ^ (uint32_t)sys_getpid(), tx.path, (unsigned)strlen(tx.path))
             ^ tx.old_crc ^ tx.new_crc;
    e = paths();
    if (e) return e;
    int current = identify(tx.path);
    if (current == (OLD | NEW)) return 0;
    if (current != OLD) return current < 0 ? current : SYS_EBUSY;
    for (unsigned i = 0;; ++i) {
        tx.seal = seal();
        int b = identify(bak), t = identify(tmp);
        if (b < 0 || t < 0) return b < 0 ? b : t;
        if (b == ABSENT && t == ABSENT) {
            e = exclusive(key, &tx, sizeof tx);
            if (e != SYS_EEXIST) break;
        }
        if (i == 15) return SYS_EEXIST;
        ++tx.tag;
        paths();
    }
    if (e < 0) return e;
    e = prepare(edited, len);
    if (e < 0) return e;
    if (identify(tmp) != NEW || identify(tx.path) != OLD || identify(bak) != ABSENT) return SYS_EIO;
    e = marker();
    if (e < 0) return e;
    char stage[NN_PATH_MAX];
    int fd = nn_save_open(JOURNAL, stage);
    if (fd < 0) return fd;
    e = nn_write_all(fd, &tx, sizeof tx);
    e = nn_save_finish(fd, JOURNAL, stage, e < 0 ? e : 0);
    return e < 0 ? e : resume();
}
