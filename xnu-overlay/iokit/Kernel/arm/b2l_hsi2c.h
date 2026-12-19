/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef B2L_HSI2C_H
#define B2L_HSI2C_H
#include <stdint.h>

/* Exynos HSI2C fast-mode (400 kHz) timing for a given input clock, exactly as
 * the platform UEFI HsI2cDxe computes it: fs3[23:16] = div, fs2[7:0] = t,
 * fs1[23:16] = t_minus_1. */
static inline void
b2l_hsi2c_fast_timing(uint32_t clock, uint32_t *div, uint32_t *t, uint32_t *t_minus_1)
{
    uint32_t d = (clock / (400000u * 15u)) & 0xFFu;
    uint32_t base = ((9u * clock) / 1000000u) / ((d + 1u) * 10u);
    *div = d;
    *t = base >= 32 ? 0 : ((0xFFFFFFFFu >> base) << base) & 0xFFu;
    *t_minus_1 = (base == 0 || base > 32) ? 0 : ((0xFFFFFFFFu >> (base - 1)) << (base - 1)) & 0xFFu;
}
#endif
