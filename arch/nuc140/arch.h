/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Architecture interface: clock, time, board pins, faults. */
#ifndef NNNIX_ARCH_H
#define NNNIX_ARCH_H
#include <stdint.h>

#define HCLK_HZ      50191800u   /* 22.1184 MHz HIRC * 59 / 13 / 2 */
#define TICKS_PER_MS 50192u

extern volatile uint32_t jiffies;    /* milliseconds since boot */

void clock_init(void);
void delay_ms(uint32_t ms);
void delay_us(uint32_t us);

void board_init(void);
int  board_modules_powered(void);    /* MB-102 rail sensed through CH376S/W5500 INT lines */
int  board_module_int(int usb);     /* sample PB14 (USB) or PB2 (Ethernet) */
void board_spi_pins(int on);
void board_w5500_reset(int asserted);   /* PB8 */
int board_seg_open(void);
void board_seg_write(const char digits[4]);
void board_seg_close(void);
void board_seg_tick(void);
void board_seg_bar(uint8_t time);      /* PC12..15 fill in time * 64 ms; 0 clears */
void board_led_toggle(void);
void board_led_set(int on);         /* PC12, active low */
void board_w5500_irq(int enable);   /* PB2 falling edge -> w5500_isr() */
void board_ch376_irq(int enable);   /* PB14 falling edge -> ch376_isr() */
uint32_t board_reset_cause(void);    /* SYS_RSTSRC captured at boot */

void fault_report_last(void);        /* print the crash record left by a previous HardFault */
const char *fault_last_report(void); /* that report as text, "" if the last boot was clean */
void fault_trigger(void) __attribute__((noreturn));
void arch_reboot(void) __attribute__((noreturn));
void arch_reboot_bootloader(void) __attribute__((noreturn));   /* through LDROM (fmc.c) */
void arch_reboot_chip(void) __attribute__((noreturn));         /* like power-on */
uint32_t fmc_read(uint32_t addr);                              /* LDROM 0x100000, CONFIG 0x300000 */
/* fn(argc, argv, &nn_lib) with r9 = sb: a loaded program's static base (lib/nnlib.h). */
int arch_call_sb(int (*fn)(int, char **, const void *), int argc, char **argv, void *sb);
/* APROM above the firmware: erase a 512-byte page, write a word (once per
 * erase). Interrupts stay off for each: 20 ms for an erase, 40 us a word. */
#define FMC_PAGE 512u
int fmc_erase(uint32_t page);
int fmc_write(uint32_t addr, uint32_t word);
int  wdt_set(int seconds);           /* watchdog: 0 off, 2, 7 or 26 s; -1 for other values (wdt.c) */
int  wdt_seconds(void);
void wdt_kick(void);

#ifdef NNNIX_HOST                    /* host tests: one thread, no interrupts */
static inline void irq_disable(void) { }
static inline void irq_enable(void) { }
static inline uint32_t irq_save(void) { return 0; }
static inline void irq_restore(uint32_t primask) { (void)primask; }
static inline int in_interrupt(void) { return 0; }
#else
static inline void irq_disable(void) { __asm volatile("cpsid i" ::: "memory"); }
static inline void irq_enable(void) { __asm volatile("cpsie i" ::: "memory"); }

/* Nestable critical section: returns the previous PRIMASK. */
static inline uint32_t irq_save(void)
{
    uint32_t primask;
    __asm volatile("mrs %0, primask\n cpsid i" : "=r"(primask) :: "memory");
    return primask;
}
static inline void irq_restore(uint32_t primask)
{
    __asm volatile("msr primask, %0" :: "r"(primask) : "memory");
}
static inline int in_interrupt(void)
{
    uint32_t ipsr;
    __asm volatile("mrs %0, ipsr" : "=r"(ipsr));
    return ipsr != 0;
}
#endif

/* Context switching (switch.c). Tasks run in thread mode on PSP; handlers use MSP. */
void arch_sched_init(void);                       /* exception priorities */
void arch_pend_switch(void);                      /* request PendSV */
void arch_start_first_task(uint32_t *sp) __attribute__((noreturn));
uint32_t *arch_task_stack_init(uint32_t *top, void (*entry)(void *), void *arg, void (*exit)(void));

/* Record a kernel panic like a fault (message kept across reboot), then reboot. */
void arch_panic(const char *msg, uint32_t pc) __attribute__((noreturn));

#endif
