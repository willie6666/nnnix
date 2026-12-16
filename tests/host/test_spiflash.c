/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "../../arch/nuc140/regs.h"
#include "check.h"

static volatile uint32_t cntrl, tx, rx, select, misc;
static uint32_t mock_id = 0xef4015u;
static unsigned probes, byte, stalled;

static volatile uint32_t *reg(uint32_t addr)
{
    switch (addr) {
    case 0x40130000u:
        if ((cntrl & 1u) && !stalled) {
            cntrl &= ~1u;
            if (tx == 0x9fu) {
                ++probes;
                byte = 3;
            } else if (tx == 0 && byte) {
                rx = mock_id >> (8u * --byte);
            }
        }
        return &cntrl;
    case 0x40130020u: return &tx;
    case 0x40130010u: return &rx;
    case 0x500042c0u: return &select;
    default: return &misc;
    }
}

/* Use the driver's actual init/probe; redirect the NUC140 registers and the
 * board helpers whose inline definitions already captured the physical MMIO. */
#undef REG
#define REG(a) (*reg(a))
#define regs_unlock() ((void)0)
#define regs_lock() ((void)0)
#define gpio_mode(p, n, mode) ((void)0)
#include "../../drivers/spiflash.c"

volatile uint32_t jiffies;
void delay_us(uint32_t us) { (void)us; }
void msleep(uint32_t ms) { jiffies += ms; }

int main(void)
{
    stalled = 1;
    spiflash_init();
    CHECK_EQ_INT(spiflash_timeouts(), 1);
    CHECK_EQ_INT(spiflash_size(), 0);
    CHECK_EQ_INT(spiflash_jedec_id(), 0);
    CHECK_EQ_INT(probes, 0);

    /* Returning invalid bytes on the first fsd retry must also remain retryable. */
    stalled = 0;
    mock_id = 0xffffffu;
    CHECK_EQ_INT(spiflash_probe_size(), 0);
    CHECK_EQ_INT(probes, 1);
    CHECK_EQ_INT(spiflash_size(), 0);
    CHECK_EQ_INT(probes, 1);

    mock_id = 0xef4015u;
    CHECK_EQ_INT(spiflash_probe_size(), 2u * 1024u * 1024u);
    CHECK_EQ_INT(spiflash_jedec_id(), 0xef4015u);
    CHECK_EQ_INT(spiflash_probe_size(), spiflash_size());
    CHECK_EQ_INT(probes, 2);
    CHECK_EQ_INT(select, 1);
    uint8_t buf[64];
    stalled = 1;
    CHECK_EQ_INT(spiflash_read(0, buf, sizeof buf), -1);
    CHECK_EQ_INT(spiflash_timeouts(), 2);
    CHECK_EQ_INT(spiflash_program(0, buf, sizeof buf), -1);
    CHECK_EQ_INT(spiflash_timeouts(), 3);
    CHECK_EQ_INT(spiflash_erase_sector(0), -1);
    CHECK_EQ_INT(spiflash_timeouts(), 4);
    CHECK_EQ_INT(select, 1);
    return check_summary("test_spiflash");
}
