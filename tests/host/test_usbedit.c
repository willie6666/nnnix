/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Simulate the kernel's short-transfer, O_EXCL, no-clobber FAT behavior and
 * persistent files across process/board power cuts. */
#include "../../bin/usbedit.h"
#include "../../lib/sys.h"
#include "check.h"
#include <string.h>
#include <setjmp.h>

#define NFILE 20
#define TX "/home/.usbedit"
#define TARGET "/usb/sub/note.txt"
#define OLD_DATA "old text\n"
#define NEW_DATA "new text\n"

static struct file_image {
    char path[NN_PATH_MAX];
    char data[1024];
    unsigned size, disk;
} file[NFILE];

static int opened;
static unsigned pos, medium, tick, nth, cuts_at, updates_at, fail_at, fail_again, fail_cleanup;
static int cut_after, fail_with;
static unsigned rev[3], mounted_disk, epoch, switch_at;
static int fail_pre_create, fail_journal_create, fail_pre_write, collide_pre;
static int collide_journal, replace_journal_before_remove;

static unsigned epoch_now(void)
{
    if (medium != mounted_disk) { mounted_disk = medium; ++epoch; }
    return epoch;
}

static unsigned disk_of(const char *p) { return !strncmp(p, "/usb/", 5) ? medium : 0; }
static jmp_buf restart;

static int usb(const char *p) { return !strncmp(p, "/usb/", 5); }

static int lookup(const char *p)
{
    for (int i = 0; i < NFILE; ++i)
        if (file[i].path[0] && file[i].disk == (usb(p) ? medium : 0) &&
            !strcmp(file[i].path, p)) return i;
    return -1;
}

static int new(const char *p)
{
    for (int i = 0; i < NFILE; ++i) {
        if (file[i].path[0]) continue;
        strcpy(file[i].path, p);
        file[i].size = 0;
        file[i].disk = usb(p) ? medium : 0;
        return i;
    }
    return -1;
}

static void put(const char *p, const char *data)
{
    int i = lookup(p);
    if (i < 0) i = new(p);
    CHECK(i >= 0);
    if (i < 0) return;
    file[i].size = (unsigned)strlen(data);
    memcpy(file[i].data, data, file[i].size);
    ++rev[file[i].disk];
}

static int has(const char *p, const char *data)
{
    int i = lookup(p);
    return i >= 0 && file[i].size == strlen(data) && !memcmp(file[i].data, data, file[i].size);
}

static int suffix(const char *p, const char *ext)
{
    size_t n = strlen(p);
    return n >= 4 && !strcmp(p+n-4, ext);
}

static int extension(const char *ext)
{
    for (int i = 0; i < NFILE; ++i)
        if (file[i].disk == medium && suffix(file[i].path, ext)) return i;
    return -1;
}

static void cut(int after)
{
    if (opened >= 0) opened = -1;
    (void)after;
    longjmp(restart, 1);
}

static int token(const char *path, struct nn_fileguard *g)
{
    int i = lookup(path);
    if (i < 0 && strcmp(path, "/usb/sub")) return SYS_ENOENT;
    unsigned disk = disk_of(path);
    *g = (struct nn_fileguard){.size = i < 0 ? 0 : file[i].size,
                               .media = disk ? epoch_now() : 0, .revision = rev[disk],
                               .path_tag = usbedit_crc(0, path, (unsigned)strlen(path))};
    return 0;
}

intptr_t host_syscall(int cmd, intptr_t a, intptr_t b, intptr_t c)
{
    const char *path = (const char *)a;
    int i;
    unsigned n;
    switch (cmd) {
    case SYS_FILEGUARD: return token(path, (struct nn_fileguard *)b);
    case SYS_MUTATE: {
        const struct nn_mutation *r = (const struct nn_mutation *)c;
        int create = !!(r->flags & NN_MUTATE_CREATE);
        struct nn_fileguard actual;
        if (!b && !strcmp(path, TX) && replace_journal_before_remove) {
            replace_journal_before_remove = 0;
            put(TX, "new owner");
        }
        if (create) {
            char parent[NN_PATH_MAX];
            strcpy(parent, path);
            *strrchr(parent, '/') = 0;
            if (token(parent, &actual)) return SYS_EBUSY;
        } else {
            if (b && nth + 1 == updates_at) {
                updates_at = 0;
                put(path, "external edit");
            }
            if (b && nth + 1 == switch_at) {
                switch_at = 0;
                medium = 2;
            }
            if (token(path, &actual)) return SYS_EBUSY;
        }
        if (actual.size != r->guard->size || actual.media != r->guard->media ||
            actual.revision != r->guard->revision || actual.path_tag != r->guard->path_tag)
            return SYS_EBUSY;
        if (b && !strcmp((const char *)b, TX) && collide_journal) {
            /* A pre-existing journal is visible to the serialized
             * no-clobber destination test. */
            collide_journal = 0;
            put(TX, "unrelated journal");
        }
        if (b && lookup((const char *)b) >= 0) return SYS_EEXIST;
        if (create) return host_syscall(SYS_OPEN, a, O_WRONLY | O_CREAT | O_EXCL, 0);
        return host_syscall(b ? SYS_RENAME : SYS_UNLINK, a, b, 0);
    }
    case SYS_UPTIME: return ++tick;
    case SYS_GETPID: return 8;
    case SYS_STAT:
        i = lookup(path);
        if (i < 0) return SYS_ENOENT;
        *(struct nn_stat *)b = (struct nn_stat){.size = file[i].size, .type = NN_TYPE_FILE};
        return 0;
    case SYS_OPEN:
        if (opened >= 0) return SYS_EBUSY;
        if (b & O_CREAT) {
            if (fail_pre_create && suffix(path, ".pre")) return SYS_ENOSPC;
            if (fail_journal_create && !strncmp(path, "/home/.nn", 9)) return SYS_ENOSPC;
            if (collide_pre && suffix(path, ".pre")) { put(path, "not ours"); return SYS_EEXIST; }
        }
        i = lookup(path);
        if (i >= 0 && (b & O_EXCL)) return SYS_EEXIST;
        if (i < 0 && !(b & O_CREAT)) return SYS_ENOENT;
        if (i < 0) { i = new(path); if (i >= 0) ++rev[file[i].disk]; }
        if (i < 0) return SYS_ENOSPC;
        opened = i; pos = 0;
        return i + 3;
    case SYS_CLOSE: opened = -1; return 0;
    case SYS_READ:
        if (opened < 0 || a != opened + 3) return SYS_EBADF;
        n = (unsigned)c;
        if (n > 7) n = 7;
        if (n > file[opened].size - pos) n = file[opened].size - pos;
        memcpy((void *)b, file[opened].data + pos, n); pos += n;
        return n;
    case SYS_WRITE:
        if (opened < 0 || a != opened + 3) return SYS_EBADF;
        if (fail_pre_write && pos && suffix(file[opened].path, ".pre")) return SYS_EIO;
        n = (unsigned)c;
        if (n > 5) n = 5;
        if (n + pos > sizeof file[opened].data) return SYS_ENOSPC;
        memcpy(file[opened].data + pos, (void *)b, n); pos += n;
        if (file[opened].size < pos) file[opened].size = pos;
        ++rev[file[opened].disk];
        return n;
    case SYS_UNLINK:
        i = lookup(path);
        if (i < 0) return SYS_ENOENT;
        if (suffix(path, ".bak") && fail_cleanup) return SYS_EIO;
        if (suffix(path, ".bak") || !strcmp(path, TX)) {
            ++nth;
            if (nth == cuts_at && !cut_after) cut(0);
            if (nth == fail_at || nth == fail_again) return fail_with;
            file[i].path[0] = 0;
            ++rev[file[i].disk];
            if (nth == cuts_at) cut(1);
        } else { file[i].path[0] = 0; ++rev[file[i].disk]; }
        return 0;
    case SYS_RENAME: {
        const char *to = (const char *)b;
        if (suffix(path, ".try")) CHECK(extension(".pre") >= 0);
        i = lookup(path);
        if (i < 0) return SYS_ENOENT;
        int dest = lookup(to);
        if (dest >= 0 && usb(path)) return SYS_EEXIST;
        ++nth;
        if (nth == cuts_at && !cut_after) cut(0);
        if (nth == fail_at || nth == fail_again) return fail_with;
        if (dest >= 0) file[dest].path[0] = 0;
        strcpy(file[i].path, to);
        ++rev[file[i].disk];
        if (nth == cuts_at) cut(1);
        return 0;
    }
    default: return SYS_ENOSYS;
    }
}

int nn_write_all(int fd, const void *p, size_t n)
{
    for (size_t at = 0; at < n;) {
        int r = sys_write(fd, (const char *)p + at, (uint32_t)(n - at));
        if (r <= 0) return r < 0 ? r : SYS_EIO;
        at += (unsigned)r;
    }
    return 0;
}

static void initialise(void)
{
    memset(file, 0, sizeof file);
    opened = -1; mounted_disk = medium = epoch = 1;
    memset(rev, 0, sizeof rev);
    nth = cuts_at = updates_at = fail_at = fail_again = fail_cleanup = switch_at = 0;
    fail_pre_create = fail_journal_create = fail_pre_write = collide_pre = 0;
    collide_journal = replace_journal_before_remove = 0;
    cut_after = fail_with = 0;
    put(TARGET, OLD_DATA);
}

static int save(void)
{
    return usbedit_save(TARGET, 1, usbedit_crc(0, OLD_DATA, sizeof OLD_DATA - 1),
                         sizeof OLD_DATA - 1, NEW_DATA, sizeof NEW_DATA - 1);
}

static void power_cut(unsigned point, int after)
{
    cuts_at = point; cut_after = after;
    if (!setjmp(restart)) {
        (void)save();
        CHECK(0); /* the scripted crash should have interrupted save */
    }
    cuts_at = 0;
}

int main(void)
{
    CHECK_EQ_INT(usbedit_crc(0, "123456789", 9), 0xcbf43926u);
    CHECK_EQ_INT(usbedit_crc(usbedit_crc(0, "123", 3), "456789", 6), 0xcbf43926u);
    initialise();
    CHECK_EQ_INT(save(), 0);
    CHECK(has(TARGET, NEW_DATA));
    CHECK(lookup(TX) < 0 && extension(".bak") < 0 && extension(".key") < 0);

    /* PRE probe #1, journal publish #2, two USB renames #3/#4,
     * verified backup unlink #5 and journal unlink #6. */
    for (unsigned p = 1; p <= 6; ++p) for (int after = 0; after < 2; ++after) {
        initialise();
        power_cut(p, after);
        CHECK_EQ_INT(usbedit_recover(), 0);
        CHECK(has(TARGET, p < 2 || (p == 2 && !after) ? OLD_DATA : NEW_DATA));
        CHECK(lookup(TX) < 0 && extension(".bak") < 0);
    }

    initialise();
    power_cut(3, 1);
    medium = 2;
    put(TARGET, "other USB");
    CHECK_EQ_INT(usbedit_recover(), SYS_EBUSY);
    CHECK(has(TARGET, "other USB"));
    CHECK(lookup(TX) >= 0);
    medium = 1;
    CHECK_EQ_INT(usbedit_recover(), 0);
    CHECK(has(TARGET, NEW_DATA));

    initialise();
    power_cut(3, 1);
    put(TARGET, "external new file");
    CHECK_EQ_INT(usbedit_recover(), SYS_EIO);
    CHECK(has(TARGET, "external new file"));
    CHECK(extension(".bak") >= 0 && lookup(TX) >= 0);

    initialise();
    power_cut(4, 1);
    put(TARGET, "changed after installation");
    CHECK_EQ_INT(usbedit_recover(), SYS_EIO);
    CHECK(has(TARGET, "changed after installation"));
    CHECK(extension(".bak") >= 0 && lookup(TX) >= 0);

    initialise();
    power_cut(4, 1);
    int owner = extension(".key");
    CHECK(owner >= 0);
    if (owner >= 0) file[owner].data[0] ^= 1;
    CHECK_EQ_INT(usbedit_recover(), SYS_EBUSY);
    CHECK(has(TARGET, NEW_DATA));
    CHECK(extension(".bak") >= 0 && lookup(TX) >= 0);

    initialise();
    put(TARGET, "changed before save");
    CHECK_EQ_INT(save(), SYS_EBUSY);
    CHECK(has(TARGET, "changed before save"));
    CHECK(extension(".tmp") < 0 && extension(".key") < 0 && lookup(TX) < 0);

    initialise();
    updates_at = 3; /* external write before the serialized rename */
    CHECK_EQ_INT(save(), SYS_EBUSY);
    CHECK(has(TARGET, "external edit") && extension(".bak") < 0 && lookup(TX) >= 0);

    initialise();
    fail_cleanup = 1;
    CHECK_EQ_INT(save(), SYS_EAGAIN);
    CHECK(has(TARGET, NEW_DATA) && extension(".bak") >= 0 && lookup(TX) >= 0);
    fail_cleanup = 0;
    CHECK_EQ_INT(usbedit_recover(), 0);
    CHECK(extension(".bak") < 0 && lookup(TX) < 0);

    initialise();
    fail_at = 1;                              /* PRE is in sector slot zero */
    fail_with = SYS_ENOTSUP;
    CHECK_EQ_INT(save(), 0);                  /* TRY stays in a different slot */
    CHECK(has(TARGET, NEW_DATA));
    CHECK(lookup(TX) < 0 && extension(".pre") < 0 && extension(".try") < 0 &&
          extension(".tmp") < 0 && extension(".bak") < 0 && extension(".key") < 0);

    for (unsigned p = 1; p <= 4; p += (p == 1 ? 2 : 1)) {
        initialise();
        fail_at = p;
        fail_again = p == 1 ? 2 : 0;         /* both PRE and TRY refused */
        fail_with = SYS_ENOTSUP;
        CHECK_EQ_INT(save(), SYS_ENOTSUP);
        CHECK(has(TARGET, OLD_DATA));
        CHECK(lookup(TX) < 0 && extension(".pre") < 0 && extension(".try") < 0 && extension(".tmp") < 0 &&
              extension(".bak") < 0 && extension(".key") < 0);
    }

    initialise();
    medium = 2;
    put(TARGET, OLD_DATA); /* same name, size, and CRC, different drive */
    CHECK_EQ_INT(save(), SYS_EBUSY);
    CHECK(has(TARGET, OLD_DATA) && extension(".key") < 0 && extension(".bak") < 0 && lookup(TX) < 0);
    medium = 1;
    CHECK(has(TARGET, OLD_DATA));

    initialise();
    medium = 2; put(TARGET, OLD_DATA); medium = 1;
    switch_at = 3; /* connection changes between verification and guarded rename */
    CHECK_EQ_INT(save(), SYS_EBUSY);
    CHECK(has(TARGET, OLD_DATA) && extension(".bak") < 0 && extension(".key") < 0);
    medium = 1;
    CHECK_EQ_INT(usbedit_recover(), 0);
    CHECK(has(TARGET, NEW_DATA));

    initialise();
    fail_cleanup = 1;
    CHECK_EQ_INT(save(), SYS_EAGAIN);
    static const char newer[] = "newer draft\n";
    CHECK_EQ_INT(usbedit_save(TARGET, 1, usbedit_crc(0, NEW_DATA, sizeof NEW_DATA - 1),
                             sizeof NEW_DATA - 1, newer, sizeof newer - 1), SYS_EBUSY);
    CHECK(has(TARGET, NEW_DATA) && lookup(TX) >= 0);
    fail_cleanup = 0;
    CHECK_EQ_INT(usbedit_save(TARGET, 1, usbedit_crc(0, NEW_DATA, sizeof NEW_DATA - 1),
                             sizeof NEW_DATA - 1, newer, sizeof newer - 1), 0);
    CHECK(has(TARGET, newer) && lookup(TX) < 0 && extension(".bak") < 0);

    initialise();
    fail_pre_create = 1;
    CHECK_EQ_INT(save(), SYS_ENOSPC);
    CHECK(has(TARGET, OLD_DATA) && extension(".key") < 0 && extension(".pre") < 0 && lookup(TX) < 0);

    initialise();
    fail_journal_create = 1;
    CHECK_EQ_INT(save(), SYS_ENOSPC);
    CHECK(has(TARGET, OLD_DATA) && extension(".key") < 0 && extension(".tmp") < 0 && lookup(TX) < 0);

    initialise();
    collide_pre = 1;
    CHECK_EQ_INT(save(), SYS_EEXIST);
    int stranger = extension(".pre");
    CHECK(stranger >= 0 && has(file[stranger].path, "not ours") && extension(".key") < 0);
    CHECK(has(TARGET, OLD_DATA) && lookup(TX) < 0);

    initialise();
    collide_journal = 1;
    CHECK_EQ_INT(save(), SYS_EEXIST);
    CHECK(has(TARGET, OLD_DATA) && has(TX, "unrelated journal"));
    CHECK(extension(".tmp") < 0 && extension(".key") < 0 && extension(".bak") < 0);

    initialise();
    replace_journal_before_remove = 1;
    CHECK_EQ_INT(save(), SYS_EAGAIN);
    CHECK(has(TARGET, NEW_DATA) && has(TX, "new owner"));

    initialise();
    fail_pre_write = 1;
    CHECK_EQ_INT(save(), SYS_EIO);
    CHECK(has(TARGET, OLD_DATA) && extension(".pre") >= 0 && extension(".tmp") < 0 && lookup(TX) < 0);

    initialise();
    CHECK_EQ_INT(usbedit_save(TARGET, 1, usbedit_crc(0, OLD_DATA, sizeof OLD_DATA - 1),
                             sizeof OLD_DATA - 1, "", 0), 0);
    CHECK(has(TARGET, ""));
    return check_summary("test_usbedit");
}
