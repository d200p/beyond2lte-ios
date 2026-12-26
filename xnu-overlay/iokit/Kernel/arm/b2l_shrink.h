/* SPDX-License-Identifier: BSD-2-Clause
 * Round 158: a picture of B, G, R, A made smaller for the USB cable (b2l_fb_grab): R, G, B, each the mean of a square of
 * `by` pixels a side; what is left over at the right and at the bottom is not in it. tests/test_usb_gadget.py.
 */
#ifndef B2L_SHRINK_H
#define B2L_SHRINK_H
#include <stdint.h>

static inline void
b2l_shrink(const uint8_t *from, uint32_t row_bytes, uint32_t width, uint32_t height, uint32_t by, uint8_t *to)
{
	const uint32_t all = by * by;

	for (uint32_t y = 0; y < height / by; y++) {
		for (uint32_t x = 0; x < width / by; x++, to += 3) {
			uint32_t sum[3] = { 0, 0, 0 };

			for (uint32_t j = 0; j < by; j++) {
				const uint8_t *p = from + (uint64_t)(y * by + j) * row_bytes + (uint64_t)x * by * 4;

				for (uint32_t i = 0; i < by; i++, p += 4) {
					sum[0] += p[2];
					sum[1] += p[1];
					sum[2] += p[0];
				}
			}
			for (unsigned c = 0; c < 3; c++) {
				to[c] = (uint8_t)((sum[c] + all / 2) / all);
			}
		}
	}
}
#endif /* B2L_SHRINK_H */
