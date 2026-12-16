/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "usbedit.h"
#include "../lib/fs_private.h"
#include "../lib/savefile.h"
#include "../lib/stdio.h"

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
/* Boot-local identity of the mounted USB. The exact KEY is still required
 * when recovery binds the journal to a medium after reboot. */
static uint32_t media;

static int guard(const char *path, struct nn_fileguard *g)
{
    int e = sys_fileguard(path, g);
    if (e < 0) return e;
    return g->media && (!media || g->media == media) ? 0 : SYS_EBUSY;
}

static int guard_same(const char *path, const struct nn_fileguard *g)
{
    struct nn_fileguard now;
    int e = guard(path, &now);
    if (e < 0) return e;
    return now.media == g->media && now.revision == g->revision &&
           now.size == g->size && now.path_tag == g->path_tag ? 0 : SYS_EBUSY;
}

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
    struct nn_fileguard g;
    int e = guard(key, &g);
    if (e < 0) return e == SYS_ENOENT ? SYS_EBUSY : e;
    int fd = sys_open(key, O_RDONLY);
    if (fd < 0) return fd == SYS_ENOENT ? SYS_EBUSY : fd;
    const uint8_t *want = (const uint8_t *)&tx;
    unsigned at = 0;
    while ((e = sys_read(fd, chunk, sizeof chunk)) > 0) {
        if (at + (unsigned)e > sizeof tx || memcmp(want + at, chunk, (unsigned)e)) {
            e = SYS_EBUSY;
            break;
        }
        at += (unsigned)e;
    }
    int c = sys_close(fd);
    if (e < 0 || c < 0 || at != sizeof tx) return e < 0 ? e : c < 0 ? c : SYS_EBUSY;
    e = guard_same(key, &g);
    if (!e && !media) media = g.media;
    return e;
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

static int expect_state(const char *path, int state)
{
    int actual = identify(path);
    return actual == state ? 0 : actual < 0 ? actual : SYS_EBUSY;
}

static int exclusive(const char *path, const void *data, unsigned n, int *created)
{
    char parent[NN_PATH_MAX];
    unsigned at = 0;
    for (unsigned i = 0; path[i]; ++i) if (path[i] == '/') at = i;
    if (!at) return SYS_EINVAL;
    memcpy(parent, path, at);
    parent[at] = 0;
    struct nn_fileguard g;
    int e = guard(parent, &g);
    if (e < 0) return e;
    /* Exclusive create and media check run together; the returned handle
     * stays on that medium for write and close. */
    int fd = sys_mutate(path, 0, &g, NN_MUTATE_CREATE);
    if (fd < 0) return fd;
    if (created) *created = 1;
    e = nn_write_all(fd, data, n);
    int c = sys_close(fd);
    return e < 0 ? e : c;
}

static int move_checked(const char *from, const char *to, int kind,
                        const char *anchor, int anchor_kind)
{
    struct nn_fileguard g;
    int e = guard(from, &g);
    if (!e) e = marker();
    if (!e) e = expect_state(from, kind);
    if (!e) e = expect_state(to, ABSENT);
    if (!e && anchor) e = expect_state(anchor, anchor_kind);
    return e < 0 ? e : sys_mutate(from, to, &g, 0);
}

/* Capture the removal guard before checking the marker and contents so a
 * concurrent write, rename, or remount invalidates the eventual mutation. */
static int remove_checked(const char *path, int kind, int original_kind)
{
    struct nn_fileguard g;
    int e = guard(path, &g);
    if (!e) e = marker();
    if (!e && kind) e = expect_state(path, kind);
    if (!e && original_kind) e = expect_state(tx.path, original_kind);
    return e < 0 ? e : sys_mutate(path, 0, &g, 0);
}

/* Both publishing and removal compare the exact closed record and use a
 * guarded operation. An unrelated writer cannot overwrite, or be unlinked
 * as, this transaction between validation and the serialized mutation. */
static int journal_guard(const char *path, struct nn_fileguard *g)
{
    int e = sys_fileguard(path, g);
    if (e < 0) return e;
    if (g->media || g->size != sizeof tx) return SYS_EBUSY;
    struct journal copy;
    e = exact(path, &copy, sizeof copy);
    return e < 0 ? e : memcmp(&copy, &tx, sizeof tx) ? SYS_EBUSY : 0;
}

static int publish(void)
{
    char stage[NN_PATH_MAX];
    int fd = nn_save_open(NN_USBEDIT_JOURNAL, stage);
    if (fd < 0) return fd;
    int e = nn_write_all(fd, &tx, sizeof tx), closed = sys_close(fd);
    if (e >= 0) e = closed;
    struct nn_fileguard g;
    int checked = journal_guard(stage, &g);
    if (!e) e = checked ? checked : sys_mutate(stage, NN_USBEDIT_JOURNAL, &g, 0);
    /* Do not touch an unknown path when a short or ambiguous write failed. */
    if (e < 0 && !journal_guard(stage, &g)) sys_mutate(stage, 0, &g, 0);
    return e;
}

static int finish(void)
{
    int e = marker();
    if (e < 0) return e;
    struct nn_fileguard g;
    e = journal_guard(NN_USBEDIT_JOURNAL, &g);
    if (!e) e = sys_mutate(NN_USBEDIT_JOURNAL, 0, &g, 0);
    if (!e) remove_checked(key, 0, 0); /* orphan marker after interruption is harmless */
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
        e = move_checked(tx.path, bak, OLD, tmp, NEW);
        if (e < 0) {
            /* No destructive rollback if the source's state is uncertain. */
            if (refuse(e) && !expect_state(bak, ABSENT) &&
                !remove_checked(tmp, NEW, OLD)) finish();
            return e;
        }
        a = identify(tx.path); b = identify(bak);
    }
    if (a == ABSENT && b == OLD && t == NEW) {
        e = move_checked(tmp, tx.path, NEW, bak, OLD);
        if (e < 0) {
            if (refuse(e) && !move_checked(bak, tx.path, OLD, tmp, NEW) &&
                !remove_checked(tmp, NEW, OLD)) finish();
            return e;
        }
        a = identify(tx.path); t = identify(tmp);
    }
    if (a == OLD && b == ABSENT && t == ABSENT) return finish(); /* interrupted safe rollback */
    if (a != NEW || t != ABSENT || (b != OLD && b != ABSENT)) return SYS_EIO;
    if (b == OLD) {
        /* Keep the backup unless the exact replacement is still present
         * when the guarded unlink runs. */
        e = remove_checked(bak, OLD, NEW);
        if (e < 0) {
            /* Report committed only if it can still be read on the same USB. */
            return !marker() && !expect_state(tx.path, NEW) ? SYS_EAGAIN : e;
        }
    }
    e = finish();
    return e < 0 && !marker() && !expect_state(tx.path, NEW) ? SYS_EAGAIN : e;
}

static int recover(uint32_t expected_media)
{
    media = expected_media;
    int e = exact(NN_USBEDIT_JOURNAL, &tx, sizeof tx);
    if (e == SYS_ENOENT) return 0;
    if (e < 0) return e;
    if (tx.magic != USBEDIT_MAGIC || tx.seal != seal() || tx.old_len > USBEDIT_MAX ||
        tx.new_len > USBEDIT_MAX || paths()) return SYS_EIO;
    return resume();
}

int usbedit_recover(void) { return recover(0); }

static void prep_name(char stage[NN_PATH_MAX], const char *ext)
{
    strcpy(stage, tmp);
    strcpy(stage + strlen(stage) - 3, ext);
}

enum { OWN_PRE = 1, OWN_TRY = 2, OWN_TMP = 4, UNCERTAIN = 8 };

static int prepare(const void *edited, unsigned len, unsigned *owned)
{
    /* Probe rename before the journaled swap. A free slot immediately
     * following a long-name entry can still be refused by FAT. */
    char stage[NN_PATH_MAX];
    prep_name(stage, "pre");
    int e = marker(), created = 0;
    if (!e) e = exclusive(stage, edited, len, &created);
    if (e < 0) { if (created) *owned |= UNCERTAIN; return e; }
    *owned |= OWN_PRE;
    e = move_checked(stage, tmp, NEW, 0, 0);
    if (!e) { *owned = OWN_TMP; return 0; }
    if (e != SYS_ENOTSUP) return e;
    prep_name(stage, "try");
    e = marker();
    created = 0;
    if (!e) e = exclusive(stage, edited, len, &created);
    if (e < 0) { if (created) *owned |= UNCERTAIN; return e; }
    *owned |= OWN_TRY;
    e = move_checked(stage, tmp, NEW, 0, 0);
    if (e < 0) return e;
    *owned = OWN_PRE | OWN_TMP;
    prep_name(stage, "pre");
    e = remove_checked(stage, NEW, 0);
    if (!e) *owned &= ~OWN_PRE;
    return e;
}

/* Before publishing the journal, the original has not been moved. Only
 * remove candidates exclusive-created by this attempt that verify exactly
 * on the same medium. Leave uncertain or partial artifacts alone. */
static void drop_preparation(unsigned owned)
{
    char stage[NN_PATH_MAX];
    int clean = !(owned & UNCERTAIN);
    if (owned & OWN_PRE) {
        prep_name(stage, "pre");
        if (remove_checked(stage, NEW, OLD) < 0) clean = 0;
    }
    if (owned & OWN_TRY) {
        prep_name(stage, "try");
        if (remove_checked(stage, NEW, OLD) < 0) clean = 0;
    }
    if (owned & OWN_TMP)
        if (remove_checked(tmp, NEW, OLD) < 0) clean = 0;
    /* Unexpected TMP can mean a failed rename actually reached the disk. */
    if (clean && !expect_state(tmp, ABSENT)) remove_checked(key, 0, OLD);
}

int usbedit_save(const char *path, uint32_t expected_media, uint32_t old_crc, unsigned old_len,
                 const void *edited, unsigned len)
{
    struct nn_stat st;
    int e = sys_stat(NN_USBEDIT_JOURNAL, &st);
    if (!expected_media) return SYS_EBUSY;
    if (!e) {
        e = recover(expected_media);
        /* EAGAIN describes the prior transaction, not this draft. */
        if (e < 0) return e == SYS_EAGAIN ? SYS_EBUSY : e;
    } else if (e != SYS_ENOENT) return e;
    media = expected_media;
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
    struct nn_fileguard g;
    e = guard(tx.path, &g);
    if (e < 0) return e;
    int current = identify(tx.path);
    e = guard_same(tx.path, &g);
    if (e < 0) return e;
    /* A retried transaction can already contain exactly this draft. */
    if (current >= 0 && (current & NEW)) return 0;
    if (current != OLD) return current < 0 ? current : SYS_EBUSY;
    for (unsigned i = 0;; ++i) {
        tx.seal = seal();
        int b = identify(bak), t = identify(tmp);
        if (b < 0 || t < 0) return b < 0 ? b : t;
        if (b == ABSENT && t == ABSENT) {
            e = exclusive(key, &tx, sizeof tx, 0);
            if (e != SYS_EEXIST) break;
        }
        if (i == 15) return SYS_EEXIST;
        ++tx.tag;
        paths();
    }
    if (e < 0) return e;
    unsigned owned = 0;
    e = prepare(edited, len, &owned);
    if (!e) e = marker();
    if (!e) e = expect_state(tmp, NEW);
    if (!e) e = expect_state(tx.path, OLD);
    if (!e) e = expect_state(bak, ABSENT);
    if (!e) e = publish();
    if (!e) return resume();
    /* An uncertain journal write could still have published the record. */
    if (e == SYS_EEXIST || sys_stat(NN_USBEDIT_JOURNAL, &st) == SYS_ENOENT)
        drop_preparation(owned);
    return e;
}
