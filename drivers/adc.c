/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "adc.h"
#include "../arch/nuc140/arch.h"
#include "../arch/nuc140/regs.h"

#define ADC_BASE     0x400e0000u
#define ADC_ADDR(ch) REG(ADC_BASE + 4u * (ch))   /* [11:0] result, bit 17 valid */
#define ADC_ADCR     REG(ADC_BASE + 0x20u)       /* bit 0 ADEN, [3:2] mode (0 single), bit 11 ADST */
#define ADC_ADCHER   REG(ADC_BASE + 0x24u)       /* [7:0] channels */
#define ADC_ADSR     REG(ADC_BASE + 0x30u)       /* bit 0 ADF, write 1 to clear */
#define GPIO_OFFD(p) REG(0x50004004u + 0x40u * (p))   /* [31:16] digital input off */

void adc_on(unsigned channel)
{
    uint32_t s = irq_save();
    regs_unlock();
    CLK_CLKSEL1 = (CLK_CLKSEL1 & ~(3u << 2)) | (2u << 2);           /* ADC from HCLK */
    CLK_CLKDIV = (CLK_CLKDIV & ~(0xffu << 16)) | (7u << 16);         /* / 8 */
    CLK_APBCLK |= BIT(28);
    regs_lock();
    irq_restore(s);
    gpio_mode(PORTA, channel, 0);
    GPIO_OFFD(PORTA) |= BIT(16 + channel);
    SYS_GPA_MFP |= BIT(channel);                                     /* PAn: ADCn */
    ADC_ADCHER = BIT(channel);
    ADC_ADCR = BIT(0);                                               /* on, single conversions */
}

void adc_off(unsigned channel)
{
    ADC_ADCR = 0;
    SYS_GPA_MFP &= ~BIT(channel);
    GPIO_OFFD(PORTA) &= ~BIT(16 + channel);
    uint32_t s = irq_save();
    regs_unlock();
    CLK_APBCLK &= ~BIT(28);
    regs_lock();
    irq_restore(s);
}

void adc_start(void)
{
    ADC_ADSR = 1u;
    ADC_ADCR |= BIT(11);
}

int adc_read(unsigned channel)
{
    uint32_t d = ADC_ADDR(channel);
    return d & BIT(17) ? (int)(d & 0xfffu) : -1;
}
