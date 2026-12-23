/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef NNNIX_LCD_H
#define NNNIX_LCD_H
#include <stdint.h>

/* Onboard 128x64 monochrome LCD on SPI3 (PD8 CS, PD9 CLK, PD11 MOSI), 9-bit
 * frames: bit 8 selects data (1) or command (0). 8 pages of 8 pixel rows; the
 * board maps logical x to controller column 129 - x. The console draws its
 * text itself (kernel/console.c). */
struct nn_lcdscan;
/* Only VoxMob uses the timer scan and it does not fit beside the Diagnostic
 * firmware, which leaves the scan out: SYS_LCDSCAN then answers ENOSYS and
 * VoxMob scans from its own loop. */
#if defined(NNNIX_COMPACT) || defined(NNNIX_HOST)
#define LCD_SCAN 1
#else
#define LCD_SCAN 0
#endif
int lcd_scan(struct nn_lcdscan *scan);
void lcd_init(void);
void lcd_clear(void);
int lcd_set_mode(unsigned mode);     /* NN_LCD_* flags, 0 or -1 on SPI timeout */
void lcd_fast_spi(void);             /* SPI3 at 12.5 MHz for gray, until lcd_clear() */
/* Pixel columns of one page from x_hi down to lower x, one byte each (bit 0
 * the top row): begin, a byte per column, end. A timeout returns -1 and
 * deasserts CS, so the caller must stop that run. */
int lcd_run_begin(int page, int x_hi);
int lcd_run_byte(uint8_t b);
void lcd_run_end(void);
/* Graphics: n bytes of a 1024-byte frame starting at byte off (< 1024). Byte i
 * holds x = i % 128 of page i / 128, bit 0 the top pixel row; set bits are dark. */
int lcd_bytes(uint32_t off, const uint8_t *p, uint32_t n);
uint32_t lcd_timeouts(void);         /* SPI transfers that never finished, since boot */
#define LCD_FRAME 1024u

#endif
