/* SPDX-License-Identifier: BSD-2-Clause
 * Which blocks of the chip have power (round 147), said beside the battery's drain. Boot 155 drew 430 mA with the display
 * off and the processors at rest: more than half of it is somewhere else, and a block the boot chain left on, which stock
 * switches off when nobody uses it, is the first place to look. Only read, nothing is switched.
 *
 * The table is the phone's own device tree (its samsung,exynos-pd nodes: name and address). Each has its settings at that
 * place of the PMU and its state in the next word, bit 0: 1 while it has power, as b2l_camera.c and b2l_mfc.c read it.
 */
#ifndef B2L_DOMAINS_H
#define B2L_DOMAINS_H
#include <stdint.h>
#include <stddef.h>

#define B2L_DOMAINS_BYTES 0x3000u       /* of the PMU's page, from its start */
#define B2L_DOMAINS_COUNT 16u

struct b2l_domain {
	uint16_t at;
	const char *name;
};
static const struct b2l_domain b2l_domains[B2L_DOMAINS_COUNT] = {
	{ 0x1900, "audio" }, { 0x1d00, "npu0" }, { 0x1d80, "npu1" }, { 0x1e00, "display" }, { 0x1e80, "dspm" }, { 0x1f00, "dsps" },
	{ 0x2100, "g3d" }, { 0x2200, "fsys0a" }, { 0x2300, "g2d" }, { 0x2400, "isphq" }, { 0x2480, "isplp" }, { 0x2500, "isppre" },
	{ 0x2580, "iva" }, { 0x2600, "mfc" }, { 0x2a80, "vts" }, { 0x2b00, "vra2" },
};

/* One bit for each that has power, in the table's order. */
static inline uint32_t
b2l_domains_read(const volatile uint8_t *pmu)
{
	uint32_t on = 0;
	for (unsigned i = 0; i < B2L_DOMAINS_COUNT; i++) {
		on |= (*(const volatile uint32_t *)(const volatile void *)(pmu + b2l_domains[i].at + 4) & 1u) << i;
	}
	return on;
}

/* Their names, a space before each; what does not fit is left out whole. Returns how many are named. */
static inline unsigned
b2l_domains_names(uint32_t mask, char *text, size_t size)
{
	size_t n = 0;
	unsigned named = 0;
	for (unsigned i = 0; i < B2L_DOMAINS_COUNT; i++) {
		size_t length = 0;
		while (b2l_domains[i].name[length] != '\0') {
			length++;
		}
		if ((mask >> i & 1u) == 0 || n + length + 2 > size) {
			continue;
		}
		text[n++] = ' ';
		for (size_t c = 0; c < length; c++) {
			text[n++] = b2l_domains[i].name[c];
		}
		named++;
	}
	if (size != 0) {
		text[n] = '\0';
	}
	return named;
}
#endif
