/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef B2L_RAM_H
#define B2L_RAM_H
#include <pexpert/arm64/b2l_ram_ranges.h>
extern struct b2l_ram_range b2l_owned_ram[B2L_RAM_MAX_RANGES];
extern unsigned b2l_owned_ram_count;
extern unsigned long long b2l_owned_ram_bytes;
/*
 * pa_valid, pa_index and their inverse (osfmk/arm/pmap/pmap_data.h) are asked of
 * every page the pmap maps, unmaps or changes. The answers are those of
 * b2l_ram_contains_range, b2l_ram_pai and b2l_ram_pa; the way there starts at the
 * last range: they are in order (b2l_ram_validate), and the last two hold 85 % of
 * the memory, at the end of a walk through all fourteen from the first.
 * An address under the first range is a device's, and is answered at once.
 */
static inline int b2l_managed_pa(unsigned long long pa)
{
	if (b2l_owned_ram_count == 0 || pa < b2l_owned_ram[0].base) {
		return 0;
	}
	for (unsigned i = b2l_owned_ram_count; i-- != 0;) {
		if (pa >= b2l_owned_ram[i].base) {
			return pa - b2l_owned_ram[i].base < b2l_owned_ram[i].size;
		}
	}
	return 0;
}
/* ~0u: not ours. The end of the last range has an index of its own, one after the last page's. */
static inline unsigned b2l_managed_index(unsigned long long pa)
{
	unsigned first = (unsigned)(b2l_owned_ram_bytes / B2L_RAM_PAGE);
	for (unsigned i = b2l_owned_ram_count; i-- != 0;) {
		const struct b2l_ram_range r = b2l_owned_ram[i];
		first -= (unsigned)(r.size / B2L_RAM_PAGE);
		if (pa >= r.base) {
			return pa - r.base < r.size || (pa - r.base == r.size && i + 1 == b2l_owned_ram_count) ?
			    first + (unsigned)((pa - r.base) / B2L_RAM_PAGE) : ~0u;
		}
	}
	return ~0u;
}
static inline unsigned long long b2l_managed_pa_for_index(unsigned idx)
{
	unsigned first = (unsigned)(b2l_owned_ram_bytes / B2L_RAM_PAGE);
	if (idx >= first) {
		return 0;
	}
	for (unsigned i = b2l_owned_ram_count; i-- != 0;) {
		first -= (unsigned)(b2l_owned_ram[i].size / B2L_RAM_PAGE);
		if (idx >= first) {
			return b2l_owned_ram[i].base + (unsigned long long)(idx - first) * B2L_RAM_PAGE;
		}
	}
	return 0;
}
#endif
