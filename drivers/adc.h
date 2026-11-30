/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef NNNIX_ADC_H
#define NNNIX_ADC_H

/* The 12-bit ADC, one channel at a time, ADCn on pin PAn (the board's VR1
 * knob is on ADC7, PA7, as in its BSP sample ADC_VR1). The clock is HCLK / 8
 * (6.3 MHz); a single conversion takes a few microseconds, so a caller that
 * samples every few milliseconds starts one and reads it the next time. */
void adc_on(unsigned channel);       /* the pin analog, the converter powered */
void adc_off(unsigned channel);      /* and back to a plain input, the clock off */
void adc_start(void);                /* one conversion */
int  adc_read(unsigned channel);     /* the last result 0-4095, or -1 if none yet */

#endif
