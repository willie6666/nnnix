/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Run the actual editor and save helper over RAM-backed littlefs.  The host
 * syscall shim uses the production path normalizer and filesystem operations,
 * but not the scheduler, descriptor table, or hardware SPI driver. */
#include "../../fs/vfs.h"
#include "../../drivers/spiflash.h"
#include "check.h"
#include <stdlib.h>
#include <string.h>

int cmd_ed(int argc, char **argv);

static uint8_t flash[256u * 1024u];
static struct mount root = { "/", &lfs_ops, 0, 1 };
static struct file opened;
static const char *cwd, *input, *destination;
static char staged[NN_PATH_MAX], output[128];
static unsigned write_count, renames, unlinks;
static size_t input_left;
static int fault;
enum { WRITE_FAIL = 1, CLOSE_FAIL, RENAME_FAIL, READ_FAIL };

uint32_t spiflash_probe_size(void) { return sizeof flash; }
int spiflash_read(uint32_t addr, void *buf, uint32_t n) { memcpy(buf, flash + addr, n); return 0; }
int spiflash_program(uint32_t addr, const void *buf, uint32_t n)
{
    const uint8_t *p = buf;
    for (uint32_t i = 0; i < n; ++i) flash[addr + i] &= p[i];
    return 0;
}
int spiflash_erase_sector(uint32_t addr) { memset(flash + addr, 255, SPIFLASH_SECTOR); return 0; }
void *kmalloc(size_t n) { return malloc(n); }
void kfree(void *p) { free(p); }
void kprintf(const char *fmt, ...) { (void)fmt; }
const char *errstr(int e) { (void)e; return "error"; }

static int file_is(const char *path, const char *contents)
{
    struct file f = { .mnt = &root };
    int e = lfs_ops.open(&root, path, O_RDONLY, &f);
    if (e) return !contents && e == SYS_ENOENT;
    char b[32];
    int n = lfs_ops.read(&f, b, sizeof b);
    e = lfs_ops.close(&f);
    return !e && contents && n == (int)strlen(contents) && !memcmp(b, contents, (size_t)n);
}

intptr_t host_syscall(int n, intptr_t a, intptr_t b, intptr_t c)
{
    char path[NN_PATH_MAX], to[NN_PATH_MAX];
    int ret;
    switch (n) {
    case SYS_ALLOC: return (intptr_t)malloc((size_t)a);
    case SYS_FREE: free((void *)a); return 0;
    case SYS_GETPID: return 42;
    case SYS_GETCWD:
        if (strlen(cwd) >= (size_t)b) return SYS_ENAMETOOLONG;
        strcpy((char *)a, cwd);
        return (intptr_t)strlen(cwd);
    case SYS_OPEN:
        ret = vfs_abspath(cwd, (const char *)a, path, sizeof path);
        if (ret < 0) return ret;
        opened = (struct file){ .mnt = &root };
        ret = lfs_ops.open(&root, path, (int)b, &opened);
        if (ret) return ret;
        if ((int)b != O_RDONLY) {
            CHECK_EQ_INT(b, O_WRONLY | O_CREAT | O_EXCL);
            strcpy(staged, path);
        }
        return 3;
    case SYS_CLOSE:
        ret = lfs_ops.close(&opened);
        return !ret && *staged && fault == CLOSE_FAIL ? SYS_EIO : ret;
    case SYS_READ:
        if (a != 0 && fault == READ_FAIL) return SYS_EIO;
        if (a != 0) return lfs_ops.read(&opened, (void *)b, (uint32_t)c);
        if (input_left < (size_t)c) c = (intptr_t)input_left;
        memcpy((void *)b, input, (size_t)c);
        input += c;
        input_left -= (size_t)c;
        return c;
    case SYS_WRITE:
        if (a == 1) {
            size_t o = strlen(output);
            if ((size_t)c < sizeof output - o) { memcpy(output + o, (const void *)b, (size_t)c); output[o + c] = 0; }
            return c;
        }
        CHECK(strcmp(staged, destination) != 0);
        if (fault == WRITE_FAIL && write_count++) return SYS_EIO;
        return lfs_ops.write(&opened, (const void *)b, fault == WRITE_FAIL ? 1u : (uint32_t)c);
    case SYS_RENAME:
        ret = vfs_abspath(cwd, (const char *)a, path, sizeof path);
        if (ret < 0) return ret;
        ret = vfs_abspath(cwd, (const char *)b, to, sizeof to);
        if (ret < 0) return ret;
        renames++;
        return fault == RENAME_FAIL ? SYS_EIO : lfs_ops.rename(&root, path, to);
    case SYS_UNLINK:
        ret = vfs_abspath(cwd, (const char *)a, path, sizeof path);
        if (ret < 0) return ret;
        unlinks++;
        return lfs_ops.remove(&root, path);
    default: return SYS_ENOSYS;
    }
}

static int edit_bytes(const char *name, const char *canonical, const char *script, size_t len, int fail)
{
    char *argv[] = { "ed", "-s", (char *)name, NULL };
    input = script;
    input_left = len;
    destination = canonical;
    fault = fail;
    staged[0] = output[0] = 0;
    write_count = renames = unlinks = 0;
    return cmd_ed(3, argv);
}

static int edit(const char *name, const char *canonical, const char *script, int fail)
{
    return edit_bytes(name, canonical, script, strlen(script), fail);
}

int main(void)
{
    const char replace[] = "1c\nnew\n.\nw\nQ\n";
    const char create[] = "a\nnew\n.\nw\nQ\n";
    memset(flash, 255, sizeof flash);
    if (rootfs_mount(&root)) return 1;
    cwd = "/home";
    CHECK_EQ_INT(edit("test", "/home/test", "a\nold\n.\nw\nQ\n", 0), 0);
    CHECK(file_is("/home/test", "old\n"));
    CHECK_EQ_INT(edit("test", "/home/test", "w\nQ\n", READ_FAIL), 1);
    CHECK(!strcmp(output, "? test: error\n"));
    CHECK_EQ_INT(renames, 0);
    CHECK(!*staged);
    CHECK(file_is("/home/test", "old\n"));
    /* Invalid command records must not run their valid-looking prefix. */
    const char nul_cmd[] = "a\nnew\n.\nw\0ignored\nQ\n";
    CHECK_EQ_INT(edit_bytes("test", "/home/test", nul_cmd, sizeof nul_cmd - 1, 0), 1);
    CHECK_EQ_INT(renames, 0);
    CHECK(file_is("/home/test", "old\n"));

    char script[240];
    snprintf(script, sizeof script, "a\nnew\n.\nw%160s\nQ\n", "");
    CHECK_EQ_INT(edit("test", "/home/test", script, 0), 1);
    CHECK_EQ_INT(renames, 0);
    CHECK(file_is("/home/test", "old\n"));

    snprintf(script, sizeof script, "a\n%160s\nvalid\n.\nw\nQ", "invalid");
    CHECK_EQ_INT(edit("append", "/home/append", script, 0), 1);
    CHECK(file_is("/home/append", "valid\n"));
    const char nul_append[] = "a\ninvalid\0line\nvalid\n.\nw\nQ";
    CHECK_EQ_INT(edit_bytes("append-nul", "/home/append-nul", nul_append, sizeof nul_append - 1, 0), 1);
    CHECK(file_is("/home/append-nul", "valid\n"));
    for (int f = WRITE_FAIL; f <= RENAME_FAIL; ++f) {
        CHECK_EQ_INT(edit("./test", "/home/test", replace, f), 1);
        CHECK(!strcmp(output, "? write error\n"));
        CHECK_EQ_INT(renames, f == RENAME_FAIL);
        CHECK_EQ_INT(unlinks, 1);
        CHECK(file_is("/home/test", "old\n"));
        CHECK(file_is(staged, NULL));
    }
    CHECK_EQ_INT(edit("test", "/home/test", replace, 0), 0);
    CHECK_EQ_INT(renames, 1);
    CHECK(file_is("/home/test", "new\n"));
    CHECK(file_is(staged, NULL));

    CHECK_EQ_INT(edit("./.nn002a00", "/home/.nn002a00", create, WRITE_FAIL), 1);
    CHECK(!strcmp(staged, "/home/.nn002a01"));
    CHECK(file_is("/home/.nn002a00", NULL));
    CHECK(file_is(staged, NULL));
    CHECK_EQ_INT(edit("./.nn002a00", "/home/.nn002a00", create, 0), 0);
    CHECK(file_is("/home/.nn002a00", "new\n"));
    CHECK_EQ_INT(edit("test", "/home/test", "w\nQ\n", 0), 0);
    CHECK(!strcmp(staged, "/home/.nn002a01"));    /* O_EXCL leaves stale candidates alone */
    CHECK(file_is("/home/.nn002a00", "new\n"));

    const char base[] = "/home/abcdefghijklmnopqrstuvwxyz";
    const char deep[] = "/home/abcdefghijklmnopqrstuvwxyz/abcdefghijklmnopqrstuvwxyz";
    const char deepfile[] = "/home/abcdefghijklmnopqrstuvwxyz/abcdefghijklmnopqrstuvwxyz/x";
    CHECK_EQ_INT(lfs_ops.mkdir(&root, base), 0);
    CHECK_EQ_INT(lfs_ops.mkdir(&root, deep), 0);
    cwd = deep;
    CHECK_EQ_INT(edit("./x", deepfile, create, 0), 0);
    CHECK(!strcmp(staged, "/.nn002a00"));
    CHECK(file_is(deepfile, "new\n"));
    CHECK(file_is(staged, NULL));
    /* A long argument may collapse to a short absolute filename. */
    cwd = "/home";
    CHECK_EQ_INT(edit("././././././././y", "/home/y", create, 0), 0);
    CHECK(!strcmp(staged, "/home/.nn002a01"));
    CHECK(file_is("/home/y", "new\n"));

    if (check_summary("test_ed_save")) { fputs(output, stderr); return 1; }
    fputs(output, stderr);
    return 0;
}
