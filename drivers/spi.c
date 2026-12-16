/* SPDX-License-Identifier: GPL-3.0-or-later */
/* A transfer that does not finish (GO_BUSY stuck: the controller or its
 * clock) fails the whole transaction: the chip select goes high at once, the
 * controller is reset, the rest of the transaction's transfers are skipped
 * and read zeros, and spi_end() reports it. */
#include "spi.h"
#include "../arch/nuc140/regs.h"
#include "../arch/nuc140/arch.h"
#ifdef NNNIX_HOST
/* tests/host/test_spi.c: the registers are its variables. */
volatile uint32_t *host_reg(uint32_t addr);
#undef REG
#define REG(a) (*host_reg(a))
struct mutex { int held; };
static void mutex_lock(struct mutex *m) { m->held = 1; }
static void mutex_unlock(struct mutex *m) { m->held = 0; }
#else
#include "../kernel/sync.h"
#endif

#define MODE0 BIT(2)                 /* TX_NEG: drive on falling edge, sample on rising */
#define GCR_IPRSTC2 REG(0x5000000cu)
#define SPI1_RST BIT(13)
static uint32_t timeouts;
static struct mutex bus;
static uint8_t divider[2] = { SPI_DEFAULT_DIVIDER, SPI_W5500_DIVIDER };
static int8_t selected = SPI_NONE;
static uint8_t pins_ready;
static uint8_t failed;               /* a transfer of this transaction timed out */

void spi_init(void)
{
    SPI_CNTRL(SPI1_BASE) = MODE0 | (8u << 3);
    SPI_DIVIDER(SPI1_BASE) = SPI_DEFAULT_DIVIDER;
    SPI_SSR(SPI1_BASE) = 0;          /* chip selects are plain GPIOs */
}

static void deselect(void)
{
    GPIO_BIT(PORTC,8) = 1;
    GPIO_BIT(PORTB, 10) = 1;
}

void spi_set_divider(int device, unsigned div) { if (device >= 0 && device < 2) divider[device] = (uint8_t)div; }
unsigned spi_divider(int device) { return device >= 0 && device < 2 ? divider[device] : 0; }
uint32_t spi_timeouts(void) { return timeouts; }

void spi_module_pins(int on, int ready)
{
    mutex_lock(&bus);
    board_spi_pins(on);
    pins_ready = (uint8_t)ready;
    mutex_unlock(&bus);
}

void spi_select(int device)
{
    if (device != SPI_NONE) {
        mutex_lock(&bus);
        failed = !pins_ready;
        if (failed) return;                     /* keep the lock until spi_end */
        SPI_DIVIDER(SPI1_BASE) = divider[device];
    }
    selected = (int8_t)device;
    if (pins_ready) {
        deselect();
        if (device == SPI_CH376) GPIO_BIT(PORTC,8) = 0;
        if (device == SPI_W5500) GPIO_BIT(PORTB, 10) = 0;
    }
    if (device == SPI_NONE) mutex_unlock(&bus);
}

int spi_end(void)
{
    int e = failed ? -1 : 0;
    spi_select(SPI_NONE);
    return e;
}

static uint32_t go(uint32_t cntrl)
{
    if (failed) return 0;
    SPI_CNTRL(SPI1_BASE) = cntrl;
    SPI_CNTRL(SPI1_BASE) = cntrl | 1u;
    for (uint32_t n = 0; SPI_CNTRL(SPI1_BASE) & 1u; ) {
        if (++n > 100000u) {
            timeouts++;
            failed = 1;
            deselect();
            GCR_IPRSTC2 |= SPI1_RST;                 /* the controller back to its reset state */
            GCR_IPRSTC2 &= ~SPI1_RST;
            spi_init();
            if (selected != SPI_NONE) SPI_DIVIDER(SPI1_BASE) = divider[selected];
            return 0;
        }
    }
    return SPI_RX0(SPI1_BASE);
}

uint8_t spi_xfer8(uint8_t byte)
{
    if (failed) return 0;
    SPI_TX0(SPI1_BASE) = byte;
    return (uint8_t)go(MODE0 | (8u << 3));
}

void spi_write(const void *buf, size_t n)
{
    const uint8_t *p = buf;
    for (; n >= 4; p += 4, n -= 4) {
        SPI_TX0(SPI1_BASE) = ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
        go(MODE0);                   /* TX_BIT_LEN 0 = 32 bits */
    }
    while (n--) spi_xfer8(*p++);
}

void spi_read(void *buf, size_t n)
{
    uint8_t *p = buf;
    for (; n >= 4; p += 4, n -= 4) {
        SPI_TX0(SPI1_BASE) = 0;
        uint32_t w = go(MODE0);
        p[0] = (uint8_t)(w >> 24); p[1] = (uint8_t)(w >> 16); p[2] = (uint8_t)(w >> 8); p[3] = (uint8_t)w;
    }
    while (n--) *p++ = spi_xfer8(0);
}
