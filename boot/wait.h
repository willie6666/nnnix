/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef NNNIX_BOOT_WAIT_H
#define NNNIX_BOOT_WAIT_H
#include <stdint.h>

/* Iteration budget, so waits are bounded before the system clock is ready. */
static inline int boot_wait(volatile uint32_t *reg, uint32_t mask, uint32_t want, unsigned budget)
{
    while (budget--)
        if ((*reg & mask) == want) return 0;
    return -1;
}
#endif
