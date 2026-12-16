/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Bootloader decisions (boot/update.c) against modelled NOR flashes. */
#include "../../boot/update.h"
#include "../../boot/wait.h"
#include "../../lib/fwupdate.h"
#include "check.h"
#include <stdlib.h>
#include <string.h>

static uint8_t spi[2u * 1024u * 1024u];
static uint32_t aprom[AP_SIZE / 4];
static int writes, erases, fail_after = -1, spi_fail;
static int read_fail, ap_read_fail, erase_fail;
static char log_text[1024];

static int spi_read(uint32_t addr, void *buf, uint32_t n)
{
    if ((read_fail == 1 && addr == FW_RECORD_ADDR) ||
        (read_fail == 2 && addr == FW_IMAGE_ADDR) ||
        (read_fail == 3 && addr == FW_IMAGE_ADDR && erases)) return -1;
    memcpy(buf, spi + addr, n);
    return 0;
}
static int spi_program(uint32_t addr, const void *buf, uint32_t n)
{
    const uint8_t *p = buf;
    if (spi_fail) return -1;                          /* nothing written */
    for (uint32_t i = 0; i < n; ++i) spi[addr + i] &= p[i];
    return 0;
}
static int ap_read(uint32_t addr, uint32_t *out)
{
    if ((ap_read_fail == 1 && addr == 4) || (ap_read_fail == 2 && addr >= 8 && erases)) return -1;
    *out = aprom[addr / 4];
    return 0;
}
static int ap_erase(uint32_t page) { if (erase_fail) return -1; memset((uint8_t *)aprom + page, 0xff, AP_PAGE); erases++; return 0; }
static int ap_write(uint32_t addr, uint32_t word)
{
    if (fail_after == 0) return -1;                   /* "power lost": nothing more is written */
    if (fail_after > 0) fail_after--;
    aprom[addr / 4] &= word;
    writes++;
    return 0;
}
static void log_line(const char *s) { strncat(log_text, s, sizeof log_text - strlen(log_text) - 1); }
static const struct boot_hw hw = { spi_read, spi_program, ap_read, ap_erase, ap_write, log_line };

static int boot(void) { writes = erases = 0; log_text[0] = 0; return boot_decide(&hw); }

static uint32_t crc32(const uint8_t *p, uint32_t n) { return ~boot_crc(~0u, p, n); }

/* A firmware image: vectors, then a pattern. */
static void make_image(uint8_t *img, uint32_t size, uint8_t seed)
{
    for (uint32_t i = 0; i < size; ++i) img[i] = (uint8_t)(i * 7u + seed);
    uint32_t v[2] = { 0x20004000u, 0x101u };
    memcpy(img, v, 8);
}

static void stage(const uint8_t *img, uint32_t size, uint32_t crc)
{
    memset(spi + FW_RECORD_ADDR, 0xff, 4096 + FW_IMAGE_MAX);
    memcpy(spi + FW_IMAGE_ADDR, img, size);
    struct fw_record r = { FW_MAGIC, size, crc, ~(FW_MAGIC ^ size ^ crc), FW_STAGED };
    memcpy(spi + FW_RECORD_ADDR, &r, sizeof r);
}

static struct fw_record record(void) { struct fw_record r; memcpy(&r, spi + FW_RECORD_ADDR, sizeof r); return r; }

int main(void)
{
    volatile uint32_t reg = 3;
    CHECK_EQ_INT(boot_wait(&reg, 1, 1, 1), 0);
    CHECK_EQ_INT(boot_wait(&reg, 4, 0, 1), 0);
    CHECK_EQ_INT(boot_wait(&reg, 2, 0, 5), -1); /* stuck UART TX full */
    CHECK_EQ_INT(boot_wait(&reg, 4, 4, 5), -1); /* clock / drain never ready */
    CHECK_EQ_INT(boot_wait(&reg, 1, 1, 0), -1);
    static uint8_t old[4096], img[6000];
    memset(spi, 0xff, sizeof spi);
    memset(aprom, 0xff, sizeof aprom);

    /* Empty APROM and no update: stay. */
    CHECK_EQ_INT(boot(), BOOT_STAY);
    CHECK(strstr(log_text, "no firmware") != NULL);

    /* A firmware already in APROM (put there with Nu-Link), no update: start it, write nothing. */
    make_image(old, sizeof old, 1);
    memcpy(aprom, old, sizeof old);
    CHECK_EQ_INT(boot(), BOOT_RUN_APROM);
    CHECK_EQ_INT(writes + erases, 0);

    /* A staged update is installed, verified and marked done. */
    make_image(img, sizeof img, 2);
    stage(img, sizeof img, crc32(img, sizeof img));
    CHECK_EQ_INT(boot(), BOOT_RUN_APROM);
    CHECK(!memcmp(aprom, img, sizeof img));
    CHECK_EQ_INT(record().state, FW_DONE);
    CHECK_EQ_INT(erases, (sizeof img + AP_PAGE - 1) / AP_PAGE);
    CHECK(strstr(log_text, "written and verified") != NULL);

    /* Done: the next boot leaves APROM alone, also after Nu-Link replaced it. */
    CHECK_EQ_INT(boot(), BOOT_RUN_APROM);
    CHECK_EQ_INT(writes + erases, 0);
    CHECK(strstr(log_text, "differs") == NULL);
    aprom[128] ^= 1;                                 /* changed content, vectors still valid */
    CHECK_EQ_INT(boot(), BOOT_RUN_APROM);
    CHECK_EQ_INT(writes + erases, 0);
    CHECK(strstr(log_text, "differs") != NULL);
    memcpy(aprom, old, sizeof old);                  /* legitimate direct image */
    CHECK_EQ_INT(boot(), BOOT_RUN_APROM);
    CHECK_EQ_INT(writes + erases, 0);
    CHECK(strstr(log_text, "keeping APROM") != NULL);
    CHECK(!memcmp(aprom, old, sizeof old));

    /* An interrupted installation is repeated at the next boot. */
    stage(img, sizeof img, crc32(img, sizeof img));
    fail_after = 700;
    CHECK_EQ_INT(boot(), BOOT_STAY);
    CHECK_EQ_INT(record().state, FW_STAGED);
    fail_after = -1;
    CHECK_EQ_INT(boot(), BOOT_RUN_APROM);
    CHECK(!memcmp(aprom, img, sizeof img));
    CHECK_EQ_INT(record().state, FW_DONE);

    /* Marking the update done fails: APROM is right, so the next boot only
     * marks it, without erasing and writing APROM again. */
    make_image(img, sizeof img, 3);
    stage(img, sizeof img, crc32(img, sizeof img));
    spi_fail = 1;
    CHECK_EQ_INT(boot(), BOOT_RUN_APROM);
    CHECK(strstr(log_text, "could not mark") != NULL);
    CHECK_EQ_INT(record().state, FW_STAGED);
    CHECK(!memcmp(aprom, img, sizeof img));
    spi_fail = 0;
    CHECK_EQ_INT(boot(), BOOT_RUN_APROM);
    CHECK_EQ_INT(writes + erases, 0);
    CHECK(strstr(log_text, "already in APROM") != NULL);
    CHECK_EQ_INT(record().state, FW_DONE);

    /* APROM erased later: restored from the stored image. */
    memset(aprom, 0xff, sizeof aprom);
    CHECK_EQ_INT(boot(), BOOT_RUN_APROM);
    CHECK(strstr(log_text, "restoring") != NULL);
    CHECK(!memcmp(aprom, img, sizeof img));

    /* Lose power at every word boundary of a FW_DONE restore. */
    for (unsigned cut = 0; cut < sizeof img / 4; ++cut) {
        memset(aprom, 0xff, sizeof aprom);
        fail_after = (int)cut;
        CHECK_EQ_INT(boot(), BOOT_STAY);
        CHECK(!fw_vectors_valid(aprom[0], aprom[1], AP_SIZE));
        fail_after = -1;
        CHECK_EQ_INT(boot(), BOOT_RUN_APROM);
        CHECK(!memcmp(aprom, img, sizeof img));
    }

    /* A damaged staged image, or a damaged record, is not installed. */
    memcpy(aprom, old, sizeof old);
    stage(img, sizeof img, crc32(img, sizeof img) ^ 1u);
    CHECK_EQ_INT(boot(), BOOT_RUN_APROM);
    CHECK_EQ_INT(writes + erases, 0);
    CHECK(strstr(log_text, "damaged") != NULL);
    stage(img, sizeof img, crc32(img, sizeof img));
    spi[FW_RECORD_ADDR + 4] ^= 0x10;                  /* size changed: check fails */
    CHECK_EQ_INT(boot(), BOOT_RUN_APROM);
    CHECK_EQ_INT(writes + erases, 0);
    CHECK(!memcmp(aprom, old, sizeof old));
    /* An unreadable record or payload must not overwrite valid APROM. */
    for (read_fail = 1; read_fail <= 2; ++read_fail) {
        stage(img, sizeof img, crc32(img, sizeof img));
        CHECK_EQ_INT(boot(), BOOT_RUN_APROM);
        CHECK_EQ_INT(writes + erases, 0);
        CHECK(!memcmp(aprom, old, sizeof old));
    }
    read_fail = 2;
    memset(aprom, 0xff, sizeof aprom);
    CHECK_EQ_INT(boot(), BOOT_STAY);
    CHECK_EQ_INT(writes + erases, 0);

    /* APROM read failure cannot be mistaken for a valid vector or data word. */
    memcpy(aprom, old, sizeof old);
    read_fail = 0;
    ap_read_fail = 1;
    CHECK_EQ_INT(boot(), BOOT_STAY);
    CHECK_EQ_INT(writes + erases, 0);
    ap_read_fail = 2;
    CHECK_EQ_INT(boot(), BOOT_STAY);
    CHECK_EQ_INT(aprom[0], UINT32_MAX);
    ap_read_fail = 0;

    /* Read fails after preflight: keep the vectors erased and the retry staged. */
    memcpy(aprom, old, sizeof old);
    read_fail = 3;
    CHECK_EQ_INT(boot(), BOOT_STAY);
    CHECK_EQ_INT(aprom[0], UINT32_MAX);
    CHECK_EQ_INT(record().state, FW_STAGED);
    CHECK(strstr(log_text, "stay in LDROM") != NULL);
    read_fail = 2;
    CHECK_EQ_INT(boot(), BOOT_STAY);
    CHECK_EQ_INT(writes + erases, 0);
    read_fail = 0;
    CHECK_EQ_INT(boot(), BOOT_RUN_APROM);
    CHECK(!memcmp(aprom, img, sizeof img));

    /* Even a CRC-correct candidate may not contain bootable vectors. */
    memcpy(aprom, old, sizeof old);
    memset(img, 0, 8);
    stage(img, sizeof img, crc32(img, sizeof img));
    CHECK_EQ_INT(boot(), BOOT_RUN_APROM);
    CHECK_EQ_INT(writes + erases, 0);
    CHECK(!memcmp(aprom, old, sizeof old));

    make_image(img, sizeof img, 4);
    stage(img, sizeof img, crc32(img, sizeof img));
    erase_fail = 1;
    CHECK_EQ_INT(boot(), BOOT_STAY);
    CHECK_EQ_INT(writes + erases, 0);
    return check_summary("test_boot");
}
