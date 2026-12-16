/* SPDX-License-Identifier: GPL-3.0-or-later */
/* CH376S driver. Data bytes are sent one SPI transaction at a time: back-to-back
 * 32-bit bursts were measured to corrupt data. INT (PB14) signals completion.
 * A failed SPI transaction (spi.h) makes the command's status
 * CH376_SPI_ERROR; data read in it is not used. */
#include "ch376.h"
#include "spi.h"
#include "../arch/nuc140/regs.h"
#include "../arch/nuc140/arch.h"
#include "../kernel/sync.h"
#include "../kernel/task.h"

#ifdef NNNIX_HOST
volatile uint32_t *host_reg(uint32_t addr);
#undef REG
#define REG(a) (*host_reg(a))
#endif

static struct mutex device;
void ch376_lock(void) { mutex_lock(&device); }
int ch376_trylock(void) { return mutex_trylock(&device); }
void ch376_unlock(void) { mutex_unlock(&device); }

#define INT_ACTIVE() (!(GPIO_PIN(PORTB) & BIT(14)))

static uint32_t commands;            /* every command sent: a listing in progress is gone */
uint32_t ch376_commands(void) { return commands; }

static void begin(uint8_t cmd)
{
    ++commands;
    spi_select(SPI_CH376);
    spi_xfer8(cmd);
    delay_us(2);                     /* >= 1.5 us between command and data */
}
static uint8_t media_event;
static int end(void)
{
    int e = spi_end();
    if (e) media_event = 1;
    delay_us(1);
    return e;
}

static uint8_t cmd_read(uint8_t cmd)
{
    begin(cmd);
    uint8_t v = spi_xfer8(0);
    return end() ? CH376_SPI_ERROR : v;
}

/* INT's falling edge (board_ch376_irq) gives `done`. Commands answer within
 * microseconds or take milliseconds (disk I/O); for the long ones the caller
 * (usually fsd, priority 4) sleeps instead of spinning, so lower-priority
 * tasks such as a player keep running. The level is what counts: the
 * semaphore only wakes the wait, and the timeout re-checks every 10 ms in
 * case an edge was missed. Before the scheduler runs, it spins. */
static struct sem done;
void ch376_isr(void) { sem_give(&done); }

/* Both USB insertion and removal invalidate the observed mount. Transport
 * failures can leave a multi-packet command active; force RESET_ALL before
 * reusing the controller instead of trusting stale command completion. */
static uint8_t status_event(uint8_t s)
{
    if (s == 0x15 || s == 0x16 || s == CH376_TIMEOUT || s == CH376_SPI_ERROR)
        media_event = 1;
    return s;
}

int ch376_media_event(void)
{
    if (INT_ACTIVE()) {
        /* At an idle API boundary even unexpected pending status means our
         * open-file state is uncertain. Never clear it and proceed silently. */
        cmd_read(0x22);
        media_event = 1;
    }
    int event = media_event;
    media_event = 0;
    return event;
}

static uint8_t wait_status(uint32_t ms)
{
    uint32_t s = irq_save();
    done.count = 0;                  /* edges of earlier commands */
    irq_restore(s);
    for (int i = 0; i < 50 && !INT_ACTIVE(); ++i) delay_us(1);
    uint32_t start = jiffies;
    while (!INT_ACTIVE()) {
        uint32_t waited = jiffies - start;
        if (waited > ms) return CH376_TIMEOUT;
        if (sched_running()) sem_take(&done, ms - waited < 10u ? ms - waited + 1u : 10u);
    }
    return cmd_read(0x22);           /* GET_STATUS, clears INT */
}

static uint8_t op(uint8_t cmd, const uint8_t *data, unsigned n)
{
    begin(cmd);
    for (unsigned i = 0; i < n; ++i) spi_xfer8(data[i]);
    return status_event(end() ? CH376_SPI_ERROR : wait_status(5000));
}

static int set_mode(uint8_t mode)
{
    begin(0x15);
    spi_xfer8(mode);
    delay_us(20);
    uint8_t r = spi_xfer8(0);
    return !end() && r == 0x51;
}

static int set_name(const char *path)
{
    begin(0x2f);
    while (*path) spi_xfer8((uint8_t)*path++);
    spi_xfer8(0);
    return end();
}

int ch376_present(void)
{
    begin(0x06);
    spi_xfer8(0x5a);
    uint8_t v = spi_xfer8(0);
    return !end() && v == 0xa5;
}

uint8_t ch376_version(void) { return cmd_read(0x01); }

int ch376_mount(void)
{
    media_event = 0;
    begin(0x05);                     /* RESET_ALL */
    if (end()) return 1;
    msleep(100);
    if (!set_mode(5)) return 1;
    if (wait_status(2000) != 0x15) return 2;   /* no disk attached */
    set_mode(7); msleep(50);
    set_mode(6); msleep(50);
    for (int i = 0; i < 8 && INT_ACTIVE(); ++i) cmd_read(0x22);
    if (op(0x30, 0, 0) != CH376_OK) return 3;  /* DISK_CONNECT */
    for (int i = 0; i < 5; ++i) {
        if (op(0x31, 0, 0) == CH376_OK) { media_event = 0; return 0; }  /* DISK_MOUNT */
        msleep(200);
    }
    return 4;
}

uint8_t ch376_open(const char *path) { return set_name(path) ? CH376_SPI_ERROR : op(0x32, 0, 0); }
uint8_t ch376_create(const char *path) { return set_name(path) ? CH376_SPI_ERROR : op(0x34, 0, 0); }
uint8_t ch376_erase(const char *path) { return set_name(path) ? CH376_SPI_ERROR : op(0x35, 0, 0); }

uint8_t ch376_close(int update_size)
{
    uint8_t arg = update_size ? 1 : 0;
    return op(0x36, &arg, 1);
}

/* WCH CH376DS1 5.20 / 8.4.8: the directory buffer represents a
 * single FAT entry. Reload it after reading before applying any changes. */
static uint8_t dir_entry(uint8_t index, uint8_t entry[32])
{
    uint8_t s = op(0x37, &index, 1);                  /* DIR_INFO_READ */
    if (s == CH376_OK && entry && ch376_read_entry(entry) != 32) s = CH376_BAD_DATA;
    return s;
}

static uint8_t dir_save(uint8_t offset, const uint8_t *buf, uint8_t n)
{
    uint8_t s = dir_entry(0xff, 0);
    if (s != CH376_OK) return s;
    begin(0x2e);                                     /* WR_OFS_DATA */
    spi_xfer8(offset); spi_xfer8(n);
    while (n--) spi_xfer8(buf ? *buf++ : 0);
    if (end()) return CH376_SPI_ERROR;
    return op(0x38, 0, 0);                           /* DIR_INFO_SAVE */
}

/* Uppercase 8.3 input, previously validated by usbfs. */
static int fat_name(const char *name, uint8_t out[11])
{
    unsigned j = 0;
    for (unsigned part = 0; part < 2; ++part) {
        unsigned limit = part ? 11 : 8;
        for (; j < limit; ++j) out[j] = *name && *name != '.' ? (uint8_t)*name++ : ' ';
        if (*name == '.') ++name;
    }
    return !*name;
}

static int fat_matches(const uint8_t entry[32], const uint8_t name[11])
{
    for (unsigned i = 0; i < 11; ++i) if (entry[i] != name[i]) return 0;
    return !(entry[11] & 0x18);                       /* no volume label or directory */
}

uint8_t ch376_zero_size(const char *name)
{
    uint8_t entry[32], short_name[11];
    uint8_t s = dir_entry(0xff, entry);
    if (s != CH376_OK) return s;
    if (!fat_name(name, short_name) || !fat_matches(entry, short_name) ||
        entry[28] > 1 || entry[29] || entry[30] || entry[31]) return CH376_BAD_DATA;
    return entry[28] ? dir_save(28, 0, 4) : CH376_OK;
}

/* CH376DS2: VAR_FAT_DIR_LBA is the sector containing the open entry.
 * SEC_LOCATE on the parent follows its logical sector/cluster order. Physical
 * LBA minus one is not the previous sector in a fragmented FAT directory. */
static uint8_t dir_lba(uint32_t *out)
{
    uint32_t v = 0;
    begin(0x0c);
    spi_xfer8(0x5c);
    delay_us(2);
    for (unsigned i = 0; i < 4; ++i) v |= (uint32_t)spi_xfer8(0) << (8 * i);
    if (end()) return CH376_SPI_ERROR;
    if (!v || v == UINT32_MAX) return CH376_BAD_DATA;
    *out = v;
    return CH376_OK;
}

static int live_lfn(uint8_t first, uint8_t attr)
{
    return first && first != 0xe5 && attr == 0x0f;
}

static void le32arg(uint8_t arg[4], uint32_t v)
{
    for (unsigned i = 0; i < 4; ++i) arg[i] = (uint8_t)(v >> (8 * i));
}

/* Raw read only. Drain every packet but retain just the preceding FAT entry's
 * markers. Never issue a disk write or allocate a whole sector buffer. */
static uint8_t tail_check(uint32_t lba)
{
    uint8_t arg[5], first = 0, attr = 0;
    le32arg(arg, lba); arg[4] = 1;
    unsigned pos = 0;
    uint8_t s = op(0x54, arg, sizeof arg);
    while (s == CH376_ENTRY_READY && pos < 512) {
        begin(0x27);
        unsigned n = spi_xfer8(0);
        for (unsigned i = 0; i < n; ++i, ++pos) {
            uint8_t v = spi_xfer8(0);
            if (pos == 480) first = v;
            if (pos == 491) attr = v;
        }
        if (end()) return status_event(CH376_SPI_ERROR);
        if (!n || n > 64 || pos > 512) { media_event = 1; return CH376_BAD_DATA; }
        s = op(0x55, 0, 0);
    }
    if (s != CH376_OK || pos != 512) { media_event = 1; return s == CH376_OK ? CH376_BAD_DATA : s; }
    return live_lfn(first, attr) ? CH376_UNSUPPORTED : CH376_OK;
}

uint8_t ch376_check_parent(uint32_t wanted)
{
    uint32_t prev = 0;
    /* FAT has at most 65,536 entries per directory (16 per sector). */
    for (uint32_t i = 0; i < 4096; ++i) {
        uint8_t arg[4], value[32];
        le32arg(arg, i);
        uint8_t s = op(0x4a, arg, sizeof arg);
        if (s != CH376_OK) return s;
        if (ch376_read_entry(value) != 4) return CH376_BAD_DATA;
        uint32_t here = (uint32_t)value[0] | (uint32_t)value[1] << 8 |
                        (uint32_t)value[2] << 16 | (uint32_t)value[3] << 24;
        if (!here || here == UINT32_MAX) break;
        if (here == wanted) return prev ? tail_check(prev) : CH376_OK;
        prev = here;
    }
    return CH376_BAD_DATA;
}

uint8_t ch376_rename_open(const char *from, const char *to, uint32_t *sector)
{
    uint8_t entry[32], source[11], target[11];
    if (!fat_name(from, source) || !fat_name(to, target)) return CH376_BAD_DATA;
    /* Read the open-file location before DIR_INFO_READ borrows the chip's
     * internal registers. Some CH376 revisions overwrite VAR_FAT_DIR_LBA
     * while serving an indexed directory entry. */
    begin(0x0a);                                     /* READ_VAR8, CH376DS2 */
    spi_xfer8(0x3b);                                 /* VAR_FILE_DIR_INDEX */
    delay_us(2);
    uint8_t index = spi_xfer8(0);
    if (end()) return CH376_SPI_ERROR;
    if (index > 15 || (*sector && index)) return CH376_BAD_DATA;
    uint32_t actual = 0;
    if (!index) {
        uint8_t s = dir_lba(&actual);
        if (s != CH376_OK) return s;
        if (*sector && actual != *sector) return CH376_BAD_DATA;
    }
    uint8_t s = dir_entry(0xff, entry);
    if (s != CH376_OK) return s;
    if (!fat_matches(entry, source)) return CH376_BAD_DATA;
    if (entry[11] & 1) return CH376_READONLY;
    s = dir_entry(index, entry);
    if (s != CH376_OK) return s;
    if (!fat_matches(entry, source)) return CH376_BAD_DATA;
    if (!index) {
        if (!*sector) { *sector = actual; return CH376_NEED_PARENT; }
    } else {
        s = dir_entry((uint8_t)(index - 1), entry);
        if (s != CH376_OK) return s;
        if (live_lfn(entry[0], entry[11])) return CH376_UNSUPPORTED;
    }
    return dir_save(0, target, sizeof target);        /* preserve cluster, size, attributes */
}

uint8_t ch376_file_size(uint32_t *size)
{
    *size = 0;
    begin(0x0c);
    spi_xfer8(0x68);
    delay_us(2);
    for (int i = 0; i < 4; ++i) *size |= (uint32_t)spi_xfer8(0) << (8 * i);
    return end() ? CH376_SPI_ERROR : CH376_OK;
}

uint8_t ch376_write(const void *buf, uint32_t len)
{
    const uint8_t *p = buf;
    while (len) {
        uint32_t chunk = len > 0x8000u ? 0x8000u : len, done = 0;
        uint8_t arg[2] = { (uint8_t)chunk, (uint8_t)(chunk >> 8) };
        uint8_t s = op(0x3c, arg, 2);                  /* BYTE_WRITE */
        while (s == 0x1e) {
            begin(0x2d);                               /* WR_REQ_DATA */
            uint32_t n = spi_xfer8(0);
            if (!n || n > chunk - done) {              /* mid BYTE_WRITE: reset at the next boundary */
                media_event = 1;
                return end() ? CH376_SPI_ERROR : CH376_BAD_DATA;
            }
            for (uint32_t i = 0; i < n; ++i) spi_xfer8(p[done + i]);
            if (end()) return CH376_SPI_ERROR;
            done += n;
            s = op(0x3d, 0, 0);                        /* BYTE_WR_GO */
        }
        if (s != CH376_OK) return s;
        if (done != chunk) return 0xfe;
        p += chunk;
        len -= chunk;
    }
    return CH376_OK;
}

uint8_t ch376_read(void *buf, uint32_t len, uint32_t *got)
{
    uint8_t *p = buf;
    *got = 0;
    while (len) {
        uint32_t chunk = len > 0x8000u ? 0x8000u : len, done = 0;
        uint8_t arg[2] = { (uint8_t)chunk, (uint8_t)(chunk >> 8) };
        uint8_t s = op(0x3a, arg, 2);                  /* BYTE_READ */
        while (s == 0x1d) {
            begin(0x27);                               /* RD_USB_DATA0 */
            uint32_t n = spi_xfer8(0);
            for (uint32_t i = 0; i < n; ++i) {
                uint8_t v = spi_xfer8(0);
                if (done + i < chunk) p[done + i] = v;
            }
            if (end()) return CH376_SPI_ERROR;
            if (!n || n > chunk - done) { media_event = 1; return CH376_BAD_DATA; }   /* mid BYTE_READ */
            done += n;
            s = op(0x3b, 0, 0);                        /* BYTE_RD_GO */
        }
        if (s != CH376_OK) return s;
        *got += done;
        if (done < chunk) return CH376_OK;             /* end of file */
        p += chunk;
        len -= chunk;
    }
    return CH376_OK;
}

uint8_t ch376_byte_locate(uint32_t offset)
{
    uint8_t arg[4] = { (uint8_t)offset, (uint8_t)(offset >> 8), (uint8_t)(offset >> 16), (uint8_t)(offset >> 24) };
    return op(0x39, arg, 4);                           /* BYTE_LOCATE */
}

uint8_t ch376_dir_create(const char *name) { return set_name(name) ? CH376_SPI_ERROR : op(0x40, 0, 0); }

/* FILE_ERASE removes whatever is currently open: open the target itself first.
 * (Opening only its parent directory and naming the target removes the parent.) */
uint8_t ch376_erase_open(void) { return op(0x35, 0, 0); }

/* Directory listing: open the directory first, then ch376_enum_first("*"). Each
 * CH376_ENTRY_READY status leaves one 32-byte FAT entry to fetch with
 * ch376_read_entry(); ch376_enum_next() moves on until CH376_MISS_FILE. */
uint8_t ch376_enum_first(const char *pattern) { return set_name(pattern) ? CH376_SPI_ERROR : op(0x32, 0, 0); }
uint8_t ch376_enum_next(void) { return op(0x33, 0, 0); }

int ch376_read_entry(uint8_t entry[32])
{
    begin(0x27);                                       /* RD_USB_DATA0 */
    uint32_t n = spi_xfer8(0);
    for (uint32_t i = 0; i < n; ++i) {
        uint8_t v = spi_xfer8(0);
        if (i < 32) entry[i] = v;
    }
    return end() ? -1 : (int)n;
}

uint8_t ch376_disk_query(uint32_t *total_sectors, uint32_t *free_sectors)
{
    uint8_t s = op(0x3f, 0, 0);                        /* DISK_QUERY */
    if (s != CH376_OK) return s;
    uint8_t d[9] = { 0 };
    begin(0x27);
    uint32_t n = spi_xfer8(0);
    for (uint32_t i = 0; i < n; ++i) { uint8_t v = spi_xfer8(0); if (i < sizeof d) d[i] = v; }
    if (end()) return CH376_SPI_ERROR;
    if (n != sizeof d) return CH376_BAD_DATA;
    *total_sectors = d[0] | (uint32_t)d[1] << 8 | (uint32_t)d[2] << 16 | (uint32_t)d[3] << 24;
    *free_sectors = d[4] | (uint32_t)d[5] << 8 | (uint32_t)d[6] << 16 | (uint32_t)d[7] << 24;
    return CH376_OK;
}
