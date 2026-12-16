/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The real driver, with scripted SPI replies and INT held active. */
#include "../../drivers/ch376.h"
#include "../../drivers/spi.h"
#include "../../kernel/sync.h"
#include "check.h"
#include <string.h>

volatile uint32_t jiffies;
static volatile uint32_t pins;
volatile uint32_t *host_reg(uint32_t addr) { (void)addr; return &pins; }
void delay_us(uint32_t us) { (void)us; }
void msleep(uint32_t ms) { jiffies += ms; }
int sched_running(void) { return 0; }
void mutex_lock(struct mutex *m) { (void)m; }
int mutex_trylock(struct mutex *m) { (void)m; return 1; }
void mutex_unlock(struct mutex *m) { (void)m; }
void sem_give(struct sem *s) { (void)s; }
int sem_take(struct sem *s, uint32_t ms) { (void)s; jiffies += ms; return 0; }

static struct transaction { uint8_t cmd, reply, error; } steps[64];
static unsigned count, at, byte, unexpected;
static uint8_t entry[32] = { 'B','L','A','N','K',' ',' ',' ','T','X','T', [28] = 1 };
static unsigned dir_index, rename_write;
static const uint8_t target[] = "RENAMED BIN";
static void reset(void) { count = at = byte = unexpected = dir_index = rename_write = 0; }
static void expect(unsigned cmd, unsigned reply, int error)
{
    steps[count++] = (struct transaction){ (uint8_t)cmd, (uint8_t)reply, (uint8_t)error };
}
void spi_select(int dev) { (void)dev; byte = 0; }
uint8_t spi_xfer8(uint8_t v)
{
    if (at >= count) { ++unexpected; return 0; }
    if (!byte++) { CHECK_EQ_INT(v, steps[at].cmd); return 0; }
    if (steps[at].cmd == 0x2e) {
        if (rename_write) CHECK_EQ_INT(v, byte == 2 ? 0 : byte == 3 ? 11 : target[byte - 4]);
        else CHECK_EQ_INT(v, byte == 2 ? 28 : byte == 3 ? 4 : 0);
    }
    if (steps[at].cmd == 0x37) {
        dir_index = v;
        CHECK_EQ_INT(v, steps[at].reply ? steps[at].reply - 1 : 0xff);
    }
    if (steps[at].cmd == 0x0a) {
        if (byte == 2) CHECK_EQ_INT(v, 0x3b);
        if (byte == 3) return steps[at].reply;
        return 0;
    }
    if (steps[at].cmd == 0x0c) {
        if (byte == 2) CHECK_EQ_INT(v, 0x5c);
        if (byte == 3) return steps[at].reply;
        return 0;
    }
    if (steps[at].cmd == 0x4a || steps[at].cmd == 0x54) {
        CHECK_EQ_INT(v, byte == 2 ? steps[at].reply : byte == 6 ? 1 : 0);
        return 0;
    }
    if (steps[at].cmd == 0x27 && steps[at].reply == 4 && byte == 3)
        return steps[at].error >> 1;
    if (steps[at].cmd == 0x27 && steps[at].reply == 64 && steps[at].error > 1) {
        if (byte == 35) return 'T';
        if (byte == 46) return 0x0f;
    }
    if (steps[at].cmd == 0x27 && steps[at].reply == 32 && byte > 2 && byte <= 34) {
        if (dir_index == 1) return byte == 3 ? 'A' : byte == 14 ? steps[at].error >> 1 : 0;
        return entry[byte - 3];
    }
    return byte == 2 ? steps[at].reply : 0;
}
int spi_end(void) { return at < count ? (steps[at++].error & 1) ? -1 : 0 : -1; }

int main(void)
{
    uint8_t buf[4]; uint32_t got;
    for (int write = 0; write < 2; ++write) {
        for (int n = 0; n <= 2; ++n) {
            reset(); expect(write ? 0x3c : 0x3a, 0, 0);
            expect(0x22, write ? 0x1e : 0x1d, 0);
            expect(write ? 0x2d : 0x27, (unsigned)n, 0);
            if (n == 1) { expect(write ? 0x3d : 0x3b, 0, 0); expect(0x22, CH376_OK, 0); }
            int e = write ? ch376_write("x", 1) : ch376_read(buf, 1, &got);
            CHECK_EQ_INT(e, n == 1 ? CH376_OK : CH376_BAD_DATA);
            CHECK_EQ_INT(unexpected, 0);
            CHECK_EQ_INT(at, count);
        }
    }
    /* A name transfer failure must not issue a create/enumerate command. */
    for (int dir = 0; dir < 2; ++dir) {
        reset(); expect(0x2f, 0, 1);
        CHECK_EQ_INT(dir ? ch376_dir_create("NEW") : ch376_enum_first("*"), CH376_SPI_ERROR);
        CHECK_EQ_INT(unexpected, 0);
        CHECK_EQ_INT(at, count);
    }
    /* DISK_QUERY must provide all nine bytes before either result is used. */
    for (unsigned n = 0; n <= 10; ++n) {
        reset(); expect(0x3f, 0, 0); expect(0x22, CH376_OK, 0); expect(0x27, n, 0);
        uint32_t total = 123, free_sectors = 456;
        CHECK_EQ_INT(ch376_disk_query(&total, &free_sectors), n == 9 ? CH376_OK : CH376_BAD_DATA);
        CHECK_EQ_INT(total, n == 9 ? 0 : 123);
        CHECK_EQ_INT(free_sectors, n == 9 ? 0 : 456);
        CHECK_EQ_INT(unexpected, 0);
    }
    reset();
    expect(0x37, 0, 0); expect(0x22, CH376_OK, 0); expect(0x27, 32, 0);
    expect(0x37, 0, 0); expect(0x22, CH376_OK, 0); expect(0x2e, 0, 0);
    expect(0x38, 0, 0); expect(0x22, CH376_OK, 0);
    CHECK_EQ_INT(ch376_zero_size("BLANK.TXT"), CH376_OK);
    CHECK_EQ_INT(at, count);
    CHECK_EQ_INT(unexpected, 0);
    reset();
    expect(0x37, 0, 0); expect(0x22, CH376_OK, 0); expect(0x27, 32, 0);
    CHECK_EQ_INT(ch376_zero_size("WRONG.TXT"), CH376_BAD_DATA);
    CHECK_EQ_INT(at, count);
    /* Source at index 2, with slot 1 the predecessor. No write when its
     * name is long, previous sector is unknown, or source is read-only. */
    for (int variant = 0; variant < 4; ++variant) {
        reset();
        rename_write = 1;
        entry[11] = variant == 3 ? 1 : 0x20;
        expect(0x0a, variant == 2 ? 0 : 2, 0);
        if (variant == 2) expect(0x0c, 123, 0);
        expect(0x37, 0, 0); expect(0x22, CH376_OK, 0); expect(0x27, 32, 0);
        if (variant == 2) {
            expect(0x37, 1, 0); expect(0x22, CH376_OK, 0); expect(0x27, 32, 0);
        }
        if (variant < 2) {
            expect(0x37, 3, 0); expect(0x22, CH376_OK, 0); expect(0x27, 32, 0);
            expect(0x37, 2, 0); expect(0x22, CH376_OK, 0); expect(0x27, 32, variant == 1 ? 30 : 0);
        }
        if (!variant) {
            expect(0x37, 0, 0); expect(0x22, CH376_OK, 0); expect(0x2e, 0, 0);
            expect(0x38, 0, 0); expect(0x22, CH376_OK, 0);
        }
        uint32_t sector = 0;
        CHECK_EQ_INT(ch376_rename_open("BLANK.TXT", "RENAMED.BIN", &sector),
                     variant == 3 ? CH376_READONLY : variant == 2 ? CH376_NEED_PARENT :
                     variant == 1 ? CH376_UNSUPPORTED : CH376_OK);
        CHECK_EQ_INT(sector, variant == 2 ? 123 : 0);
        CHECK_EQ_INT(at, count);
        CHECK_EQ_INT(unexpected, 0);
    }
    /* Directory starts at LBA 100, next FAT cluster at LBA 123. Only LBA
     * 100 is a valid predecessor; reject a long entry that crosses the gap. */
    for (unsigned mode = 0; mode < 4; ++mode) {
        reset();
        expect(0x4a, 0, 0); expect(0x22, CH376_OK, 0); expect(0x27, 4, 200);
        if (mode) {
            expect(0x4a, 1, 0); expect(0x22, CH376_OK, 0); expect(0x27, 4, 246);
            expect(0x54, 100, 0);
            for (unsigned i = 0; i < (mode == 3 ? 7 : 8); ++i) {
                expect(0x22, CH376_ENTRY_READY, 0);
                expect(0x27, 64, mode == 2 && i == 7 ? 2 : 0);
                expect(0x55, 0, 0);
            }
            expect(0x22, CH376_OK, 0);
        }
        CHECK_EQ_INT(ch376_check_parent(mode ? 123 : 100),
                     mode == 2 ? CH376_UNSUPPORTED : mode == 3 ? CH376_BAD_DATA : CH376_OK);
        CHECK_EQ_INT(at, count);
        CHECK_EQ_INT(unexpected, 0);
    }
    for (unsigned mismatch = 0; mismatch < 2; ++mismatch) {
        reset(); rename_write = 1; entry[11] = 0x20;
        expect(0x0a, 0, 0);
        expect(0x0c, mismatch ? 111 : 123, 0);
        if (!mismatch) {
            expect(0x37, 0, 0); expect(0x22, CH376_OK, 0); expect(0x27, 32, 0);
            expect(0x37, 1, 0); expect(0x22, CH376_OK, 0); expect(0x27, 32, 0);
            expect(0x37, 0, 0); expect(0x22, CH376_OK, 0); expect(0x2e, 0, 0);
            expect(0x38, 0, 0); expect(0x22, CH376_OK, 0);
        }
        uint32_t sector = 123;
        CHECK_EQ_INT(ch376_rename_open("BLANK.TXT", "RENAMED.BIN", &sector),
                     mismatch ? CH376_BAD_DATA : CH376_OK);
        CHECK_EQ_INT(at, count);
        CHECK_EQ_INT(unexpected, 0);
    }
    /* A raw read with a zero-length packet must be abandoned; the next
     * filesystem boundary consumes the media/transport-uncertain flag. */
    reset();
    expect(0x4a, 0, 0); expect(0x22, CH376_OK, 0); expect(0x27, 4, 200);
    expect(0x4a, 1, 0); expect(0x22, CH376_OK, 0); expect(0x27, 4, 246);
    expect(0x54, 100, 0); expect(0x22, CH376_ENTRY_READY, 0); expect(0x27, 0, 0);
    CHECK_EQ_INT(ch376_check_parent(123), CH376_BAD_DATA);
    pins = 1u << 14; /* no pending interrupt, test only the latched flag */
    CHECK_EQ_INT(ch376_media_event(), 1);
    CHECK_EQ_INT(ch376_media_event(), 0);
    pins = 0; /* unsolicited disconnect arrives while chip remains present */
    expect(0x22, 0x16, 0);
    CHECK_EQ_INT(ch376_media_event(), 1);
    CHECK_EQ_INT(at, count);
    CHECK_EQ_INT(unexpected, 0);
    return check_summary("test_ch376");
}
