/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "spiflash.h"
#include "../arch/nuc140/regs.h"
#include "../arch/nuc140/arch.h"
#include "../kernel/task.h"

#define SPI2_BASE 0x40130000u
#define DIVIDER   1u                 /* 50.19 MHz / 4 = 12.5 MHz (the W25Q16 reads at up to 50) */
enum { CMD_WRITE_ENABLE = 0x06, CMD_READ_STATUS = 0x05, CMD_READ = 0x03, CMD_PAGE_PROGRAM = 0x02,
       CMD_SECTOR_ERASE = 0x20, CMD_JEDEC_ID = 0x9f, CMD_RELEASE_POWER_DOWN = 0xab };

__attribute__((noinline)) static void cs(int active)
{
    GPIO_BIT(PORTD, 0) = !active;
}

/* A transfer the controller never finished (it should take microseconds):
 * the operation it belongs to reports an error instead of returning whatever
 * the receive register held. Cleared at the start of each operation. */
static uint8_t timed_out;
static uint32_t timeouts;
uint32_t spiflash_timeouts(void) { return timeouts; }

static int finished(void)
{
    for (uint32_t n = 0; n < 10000u; ++n) if (!(SPI_CNTRL(SPI2_BASE) & 1u)) return 1;
    timed_out = 1;
    ++timeouts;
    return 0;
}

static uint8_t xfer(uint8_t v)
{
    if (timed_out) return 0;
    SPI_TX0(SPI2_BASE) = v;
    SPI_CNTRL(SPI2_BASE) = BIT(2) | (8u << 3) | 1u;
    if (!finished()) return 0;
    return (uint8_t)SPI_RX0(SPI2_BASE);
}

static void command_addr(uint8_t cmd, uint32_t addr)
{
    xfer(cmd);
    xfer((uint8_t)(addr >> 16));
    xfer((uint8_t)(addr >> 8));
    xfer((uint8_t)addr);
}

static void simple(uint8_t cmd) { cs(1); xfer(cmd); cs(0); }

static int wait_ready(uint32_t timeout_ms)
{
    uint32_t start = jiffies;
    for (;;) {
        if (timed_out) return -1;
        cs(1);
        xfer(CMD_READ_STATUS);
        uint8_t status = xfer(0);
        cs(0);
        if (timed_out) return -1;
        if (!(status & 1u)) return 0;           /* BUSY clear */
        if (jiffies - start > timeout_ms) return -1;
        if (timeout_ms > 10u) msleep(1);        /* erases take tens of ms: let others run */
    }
}

static uint32_t jedec_id;

void spiflash_init(void)
{
    regs_unlock();
    CLK_APBCLK |= BIT(14);                      /* SPI2 clock */
    CLK_CLKSEL1 |= BIT(6);                      /* from HCLK */
    regs_lock();
    cs(0);
    gpio_mode(PORTD, 0, GPIO_OUTPUT);           /* chip select as a plain GPIO */
    SYS_GPD_MFP |= BIT(1) | BIT(2) | BIT(3);    /* SPI2 CLK, MISO, MOSI */
    SPI_CNTRL(SPI2_BASE) = BIT(2) | (8u << 3);  /* master, mode 0, 8 bits */
    SPI_DIVIDER(SPI2_BASE) = DIVIDER;
    SPI_SSR(SPI2_BASE) = 0;
    (void)spiflash_probe_size();
}

static uint32_t read_jedec_id(void)
{
    timed_out = 0;
    cs(0);
    simple(CMD_RELEASE_POWER_DOWN);
    delay_us(5);
    cs(1);
    xfer(CMD_JEDEC_ID);
    uint32_t id = (uint32_t)xfer(0) << 16;
    id |= (uint32_t)xfer(0) << 8;
    id |= xfer(0);
    cs(0);
    return timed_out ? 0 : id;
}

uint32_t spiflash_jedec_id(void) { return jedec_id; }

uint32_t spiflash_size(void)
{
    uint32_t id = jedec_id, cap = id & 0xffu;
    if (id == 0 || id == 0xffffffu || cap < 0x10u || cap > 0x18u) return 0;
    return 1u << cap;                           /* Winbond: 0x15 = 2 MiB, 0x17 = 8 MiB */
}

uint32_t spiflash_probe_size(void)
{
    uint32_t size = spiflash_size();
    if (size) return size;
    jedec_id = read_jedec_id();
    return spiflash_size();
}

/* Reads move 32 bits per SPI transfer (the length field 0 means 32; the
 * first byte on the wire is the top one): littlefs scans whole metadata
 * blocks, and per-byte transfers spent more time starting than shifting. */
int spiflash_read(uint32_t addr, void *buf, uint32_t n)
{
    uint8_t *p = buf;
    timed_out = 0;
    cs(1);
    command_addr(CMD_READ, addr);
    for (; !timed_out && n >= 4u; n -= 4u, p += 4) {
        SPI_TX0(SPI2_BASE) = 0;
        SPI_CNTRL(SPI2_BASE) = BIT(2) | 1u;
        if (!finished()) break;
        uint32_t w = SPI_RX0(SPI2_BASE);
        p[0] = (uint8_t)(w >> 24); p[1] = (uint8_t)(w >> 16); p[2] = (uint8_t)(w >> 8); p[3] = (uint8_t)w;
    }
    while (!timed_out && n--) {
        uint8_t v = xfer(0);
        if (!timed_out) *p++ = v;
    }
    cs(0);
    return timed_out ? -1 : 0;
}

int spiflash_program(uint32_t addr, const void *buf, uint32_t n)
{
    const uint8_t *p = buf;
    timed_out = 0;
    while (n) {
        uint32_t room = SPIFLASH_PAGE - (addr % SPIFLASH_PAGE), chunk = n < room ? n : room;
        simple(CMD_WRITE_ENABLE);
        cs(1);
        command_addr(CMD_PAGE_PROGRAM, addr);
        for (uint32_t i = 0; i < chunk && !timed_out; ++i) xfer(p[i]);
        cs(0);
        if (wait_ready(10) || timed_out) return -1;   /* page program: 0.7 ms typical, 3 ms max */
        addr += chunk; p += chunk; n -= chunk;
    }
    return 0;
}

int spiflash_erase_sector(uint32_t addr)
{
    timed_out = 0;
    simple(CMD_WRITE_ENABLE);
    cs(1);
    command_addr(CMD_SECTOR_ERASE, addr & ~(SPIFLASH_SECTOR - 1u));
    cs(0);
    return wait_ready(500) || timed_out ? -1 : 0;   /* 45 ms typical, 400 ms max */
}
