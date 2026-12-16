/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "../../kernel/fwupdate.c"
#include "check.h"

static uint8_t input[259], slot[8192];
static unsigned offset, erases, mutate, short_read;

int vfs_stat(const char *path, struct nn_stat *st)
{
    (void)path;
    *st = (struct nn_stat){ .type = NN_TYPE_FILE, .size = sizeof input };
    return 0;
}
int vfs_open(const char *path, int flags) { (void)path; (void)flags; offset = 0; return 1; }
int vfs_close(int fd) { (void)fd; return 0; }
int vfs_lseek(int fd, int32_t off, int whence)
{
    (void)fd; (void)whence;
    if (mutate) input[sizeof input - 1] ^= 1;
    return offset = (unsigned)off;
}
int vfs_read(int fd, void *buf, uint32_t n)
{
    (void)fd;
    unsigned size = sizeof input - short_read;
    if (n > size - offset) n = size - offset;
    if (n > 7u) n = 7u;   /* exercise partial reads in both passes */
    memcpy(buf, input + offset, n);
    offset += n;
    return n;
}
int vfs_in_fsd(int (*fn)(void *), void *ctx) { return fn(ctx); }
static uint32_t capacity = FW_IMAGE_ADDR + FW_IMAGE_MAX;
uint32_t spiflash_probe_size(void) { return capacity; }
int rootfs_legacy(void) { return 0; }
int spiflash_erase_sector(uint32_t addr)
{
    memset(slot + (addr - FW_RECORD_ADDR), 0xff, SPIFLASH_SECTOR);
    ++erases;
    return 0;
}
int spiflash_read(uint32_t addr, void *buf, uint32_t n)
{
    memcpy(buf, slot + (addr - FW_RECORD_ADDR), n);
    return 0;
}
int spiflash_program(uint32_t addr, const void *buf, uint32_t n)
{
    memcpy(slot + (addr - FW_RECORD_ADDR), buf, n);
    return 0;
}
void kprintf(const char *fmt, ...) { (void)fmt; }
uint32_t lfs_crc(uint32_t crc, const void *buf, size_t n)
{
    const uint8_t *p = buf;
    while (n--) {
        crc ^= *p++;
        for (unsigned i = 0; i < 8; ++i) crc = (crc >> 1) ^ ((0u - (crc & 1u)) & 0xedb88320u);
    }
    return crc;
}

int main(void)
{
    uint8_t buf[CHUNK];
    struct fw_record r;
    memset(slot, 0x55, sizeof slot);
    CHECK_EQ_INT(stage("/home/update.bin", buf), SYS_ENOEXEC);
    CHECK_EQ_INT(erases, 0);
    CHECK_EQ_INT(slot[0], 0x55);
    uint32_t v[2] = { 0x20003ff8u, 9 };
    memcpy(input, v, sizeof v);
    short_read = 1;
    CHECK_EQ_INT(stage("/home/update.bin", buf), SYS_EIO);
    CHECK_EQ_INT(erases, 0);
    CHECK_EQ_INT(slot[0], 0x55);
    short_read = 0;
    capacity = FW_IMAGE_ADDR;
    CHECK_EQ_INT(stage("/home/update.bin", buf), SYS_ENOSPC);
    CHECK_EQ_INT(erases, 0);
    capacity = FW_IMAGE_ADDR + FW_IMAGE_MAX;
    CHECK_EQ_INT(stage("/home/update.bin", buf), 0);
    CHECK_EQ_INT(erases, 2);
    memcpy(&r, slot, sizeof r);
    CHECK(fw_record_valid(&r));
    CHECK(r.state == FW_STAGED);
    CHECK_EQ_INT(r.size, sizeof input + 1);
    CHECK(!memcmp(slot + SPIFLASH_SECTOR, input, sizeof input));
    CHECK_EQ_INT(slot[SPIFLASH_SECTOR + sizeof input], 0xff);
    mutate = 1;
    CHECK_EQ_INT(stage("/home/update.bin", buf), SYS_EIO);
    CHECK_EQ_INT(slot[0], 0xff);
    return check_summary("test_fwupdate");
}
