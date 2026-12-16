/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <stdint.h>
#include <string.h>
#include "../../arch/nuc140/regs.h"
#include "check.h"

static volatile uint32_t *host_reg(uint32_t addr);
#undef REG
#define REG(a) (*host_reg(a))
#define regs_unlock() ((void)0)
#define regs_lock() ((void)0)
#include "../../drivers/rtc.c"

volatile uint32_t jiffies;
static unsigned notices, inir_reads, aer_reads;
static volatile uint32_t clk[3], inir, aer, tssr, date, ticks;
static volatile uint32_t *host_reg(uint32_t addr)
{
    switch (addr) {
    case 0x50000200u: return clk;
    case 0x50000208u: return clk + 1;
    case 0x5000020cu: return clk + 2;
    case 0x40008000u: ++inir_reads; return &inir;
    case 0x40008004u: ++aer_reads; return &aer;
    case 0x4000800cu: return &ticks;
    case 0x40008010u: return &date;
    case 0x40008014u: return &tssr;
    default: CHECK(0); return &inir;
    }
}
void kprintf(const char *fmt, ...) { CHECK(strstr(fmt, "rtc:")); ++notices; }
static void setup(uint32_t start)
{
    jiffies = start;
    state = STARTING;
    notices = inir_reads = aer_reads = 0;
    clk[0] = clk[1] = clk[2] = inir = aer = tssr = ticks = 0;
    date = 0x260101;
    soft_at = start;
    soft_base = 0;
    rtc_init();
}
int main(void)
{
    setup(UINT32_MAX - 2000u);
    rtc_poll();
    jiffies += LXT_WAIT_MS;
    rtc_poll();
    CHECK(!rtc_running() && notices == 1);
    jiffies += 2000;
    rtc_poll();
    CHECK_EQ_INT(time_now(), 7);

    setup(0);
    clk[2] = BIT(1);
    rtc_poll();
    CHECK_EQ_INT(inir, INIT_KEY);
    inir = 0;                        /* peripheral does not acknowledge the write */
    jiffies = 1000;
    rtc_poll();
    CHECK_EQ_INT(inir, 0);            /* don't poll in a loop or reissue the key */
    CHECK_EQ_INT(inir_reads, 3);
    jiffies = LXT_WAIT_MS;
    rtc_poll();
    CHECK(!rtc_running() && notices == 1);
    CHECK_EQ_INT(inir_reads, 3);

    setup(0);
    clk[2] = BIT(1);
    inir = 1;
    rtc_poll();
    CHECK_EQ_INT(aer, ACCESS_KEY);
    jiffies = 1000;
    rtc_poll();
    CHECK(!rtc_running());
    jiffies = LXT_WAIT_MS;
    rtc_poll();
    CHECK(!rtc_running() && notices == 1);
    CHECK_EQ_INT(aer_reads, 3);

    setup(0);
    clk[2] = BIT(1);
    inir = 1;
    rtc_poll();
    aer |= BIT(16);
    jiffies = 1000;
    rtc_poll();
    CHECK(rtc_running() && notices == 1);
    CHECK_EQ_INT(tssr, 1);
    return check_summary("test_rtc");
}
