/* SPDX-License-Identifier: GPL-3.0-or-later */
/* NU-LB_002 Rev 2.1 pin setup for nnnix.
 *
 * PB1  UART0 TX  -> CP2102 RXD (kernel log)
 * PB4  UART1 RX  <- CH9350 TX (receive only)
 * PB5/PB6/PB7 GPIO HIGH: onboard LIN transceiver TXD recessive, NWake inactive,
 *      EN normal -> its RXD (wired to PB4) stays released. Never put LIN to sleep:
 *      the sleep/wake path was measured pulling PB4 low.
 * SPI1 PC9 CLK, PC10 MISO, PC11 MOSI; PC8 CH376S CS; PB10 W5500 CS; PB8 W5500 RST
 * PB14 CH376S INT, PB2 W5500 INT (also sense module power); PC12 LED (active low)
 */
#include "regs.h"
#include "arch.h"

static uint32_t reset_cause;

void board_init(void)
{
    reset_cause = SYS_RSTSRC;
    SYS_RSTSRC = reset_cause;                       /* write 1 to clear */

    GPIO_DOUT(PORTB) |= BIT(5) | BIT(6) | BIT(7);
    gpio_mode(PORTB, 5, GPIO_OUTPUT);
    gpio_mode(PORTB, 6, GPIO_OUTPUT);
    gpio_mode(PORTB, 7, GPIO_OUTPUT);
    GPIO_DOUT(PORTB) |= BIT(4);
    gpio_mode(PORTB, 4, GPIO_QUASI);                /* weak pull-up on CH9350 RX */
    gpio_mode(PORTB, 14, GPIO_INPUT);
    gpio_mode(PORTB, 2, GPIO_INPUT);
    board_spi_pins(0);
    GPIO_DOUT(PORTC) |= BIT(12);
    gpio_mode(PORTC, 12, GPIO_OUTPUT);              /* LED off */

    SYS_GPB_MFP = (SYS_GPB_MFP & ~(BIT(2) | BIT(5) | BIT(6) | BIT(7) | BIT(8) | BIT(10) | BIT(14)))
                | BIT(1) | BIT(4);                  /* PB1 UART0 TXD, PB4 UART1 RXD */
}

int board_modules_powered(void)
{
    /* Both INT lines read low while MB-102 is off (measured); either high means
     * power. Both low can also be two pending interrupts (active low): the
     * caller (kernel/modules.c) asks the modules before it believes it. */
    uint32_t pins = GPIO_PIN(PORTB);
    return ((pins >> 14) & 1u) || ((pins >> 2) & 1u);
}

int board_module_int(int usb)
{
    return !!(GPIO_PIN(PORTB) & BIT(usb ? 14 : 2));
}

void board_spi_pins(int on)
{
    if (on) {
        GPIO_BIT(PORTC,8) = 1;
        GPIO_DOUT(PORTB) |= BIT(10) | BIT(8);
        gpio_mode(PORTC, 8, GPIO_OUTPUT);
        gpio_mode(PORTB, 10, GPIO_OUTPUT);
        gpio_mode(PORTB, 8, GPIO_OUTPUT);
        SYS_GPC_MFP |= BIT(9) | BIT(10) | BIT(11);
        gpio_mode(PORTC, 9, GPIO_OUTPUT);
        gpio_mode(PORTC, 10, GPIO_INPUT);
        gpio_mode(PORTC, 11, GPIO_OUTPUT);
    } else {
        /* Released while the modules are unpowered so nothing back-powers them. */
        SYS_GPC_MFP &= ~(BIT(9) | BIT(10) | BIT(11));
        for (unsigned pin = 8; pin <= 11; ++pin) gpio_mode(PORTC, pin, GPIO_INPUT);
        gpio_mode(PORTB, 10, GPIO_INPUT);
        gpio_mode(PORTB, 8, GPIO_INPUT);
    }
}

/* NU-LB_002, left to right PC7..4. PE0..7 = c,dp,f,a,b,d,e,g,
 * active low. A single writer owns the scan until its last fd closes. */
static volatile uint8_t seg[4], scanning;
static volatile uint16_t bar_step, bar_wait;
static volatile uint8_t bar_pin;

int board_seg_open(void)
{
    uint32_t irq = irq_save();
    if (scanning) { irq_restore(irq); return 0; }
    /* PC12..15 are active low, PC12 first on the left. */
    GPIO_DOUT(PORTC) = (GPIO_DOUT(PORTC) & ~0xf0u) | 0xf000u;
    GPIO_PMD(PORTC) = (GPIO_PMD(PORTC) & ~0xff00ff00u) | 0x55005500u;
    GPIO_DOUT(PORTE) |= 255;
    GPIO_PMD(PORTE) |= 0xffff;
    for (int i = 0; i < 4; i++) seg[i] = 255;
    scanning = 1;
    irq_restore(irq);
    return 1;
}

void board_seg_write(const char digits[4])
{
    static const uint8_t glyph[] = { 0x82,0xee,0x07,0x46,0x6a,0x52,0x12,0xe6,0x02,0x42 };
    for (int i = 0; i < 4; ++i) {
        unsigned d = (unsigned)digits[i] - '0';
        seg[i] = d < 10 ? glyph[d] : 255;
    }
}

/* A progress bar: the first LED at once, one more each quarter of TIME * 64
 * ms, independently of the frame rate. The last stays until the owner
 * finishes or cancels the action. */
void board_seg_bar(uint8_t time)
{
    uint32_t irq = irq_save();
    GPIO_DOUT(PORTC) |= 0xf000u;
    bar_pin = 12;
    bar_step = (uint16_t)(time * 16u);
    bar_wait = time != 0;
    irq_restore(irq);
}

void board_seg_tick(void)
{
    if (!scanning) return;
    if (bar_wait && !--bar_wait) {
        GPIO_DOUT(PORTC) &= ~BIT(bar_pin);
        if (++bar_pin < 16) bar_wait = bar_step;
    }
    unsigned i = jiffies & 3;
    GPIO_DOUT(PORTC) &= ~0xf0u;
    GPIO_DOUT(PORTE) = (GPIO_DOUT(PORTE) & ~255u) | seg[i];
    GPIO_DOUT(PORTC) |= BIT(7 - i);
}

void board_seg_close(void)
{
    uint32_t irq = irq_save();
    scanning = bar_wait = 0;
    GPIO_DOUT(PORTC) = (GPIO_DOUT(PORTC) & ~0xf0u) | 0xf000u;
    GPIO_DOUT(PORTE) |= 255;
    irq_restore(irq);
}

void board_led_toggle(void) { if (!scanning) GPIO_BIT(PORTC,12) = !(GPIO_DOUT(PORTC) & BIT(12)); }
void board_led_set(int on) { if (!scanning) GPIO_BIT(PORTC,12) = !on; }

void board_w5500_reset(int asserted)
{
    if (asserted) GPIO_DOUT(PORTB) &= ~BIT(8);
    else GPIO_DOUT(PORTB) |= BIT(8);
}

void w5500_isr(void);

void ch376_isr(void);

/* PB14 is the chip's /INT0 pin: its interrupt has a vector of its own (EINT0),
 * not the shared GPIO A/B one. */
void EINT0_IRQHandler(void)
{
    GPIO_ISRC(PORTB) = BIT(14);
    ch376_isr();
}

void board_ch376_irq(int enable)
{
    GPIO_IMD(PORTB) &= ~BIT(14);                    /* edge triggered */
    GPIO_ISRC(PORTB) = BIT(14);
    if (enable) GPIO_IEN(PORTB) |= BIT(14);        /* INT falling edge: a command finished */
    else GPIO_IEN(PORTB) &= ~BIT(14);
    NVIC_IPR(IRQ_EINT0) = (NVIC_IPR(IRQ_EINT0) & ~(0xffu << (8 * (IRQ_EINT0 % 4))))
                        | (0x40u << (8 * (IRQ_EINT0 % 4)));
    if (enable) NVIC_ISER = BIT(IRQ_EINT0);
    else NVIC_ICER = BIT(IRQ_EINT0);
}

void board_w5500_irq(int enable)
{
    GPIO_IMD(PORTB) &= ~BIT(2);                     /* edge triggered */
    GPIO_ISRC(PORTB) = BIT(2);
    if (enable) GPIO_IEN(PORTB) |= BIT(2);         /* INTn falling edge */
    else GPIO_IEN(PORTB) &= ~BIT(2);
    NVIC_IPR(IRQ_GPAB) = (NVIC_IPR(IRQ_GPAB) & ~(0xffu << (8 * (IRQ_GPAB % 4))))
                       | (0x40u << (8 * (IRQ_GPAB % 4)));
    if (enable) NVIC_ISER = BIT(IRQ_GPAB);
}

void GPAB_IRQHandler(void)
{
    uint32_t pending = GPIO_ISRC(PORTB);
    GPIO_ISRC(PORTB) = pending;
    GPIO_ISRC(PORTA) = GPIO_ISRC(PORTA);
    if (pending & BIT(2)) w5500_isr();
}
uint32_t board_reset_cause(void) { return reset_cause; }

void arch_reboot(void)
{
    __asm volatile("dsb" ::: "memory");
    SCB_AIRCR = 0x05fa0004u;                        /* SYSRESETREQ */
    for (;;) { }
}
