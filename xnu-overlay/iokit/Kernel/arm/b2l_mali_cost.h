/* SPDX-License-Identifier: BSD-2-Clause
 * S10 port, round 176: what the interface's job chains cost, by what they draw. The Control Center's late pictures have 230 to 310
 * chains of some 95 us and its GPU is what they wait for (docs/frame-time.md); the caches are not it (`B2L GPU FLUSH': 2 to 4 us a
 * chain) and neither is the time between two chains (1 us). So which are they: many small targets, or a few large ones? Asked of the
 * client by five bits beside its marks (B2L_MALI_REQ_SIZE: the size of the drawn part as a power of two), summed here for 5000 chains.
 * A DIAGNOSIS: it goes again when it has answered. Plain C, tests/test_mali_cost.py. */
#ifndef B2L_MALI_COST_H
#define B2L_MALI_COST_H
#include <stdint.h>
#include <stddef.h>

#define B2L_MALI_COST_SIZES     32u

struct b2l_mali_cost {
	uint32_t times[2][B2L_MALI_COST_SIZES]; /* geometry, pixels */
	uint64_t ns[2][B2L_MALI_COST_SIZES];
};

static inline void
b2l_mali_cost_add(struct b2l_mali_cost *c, int pixels, uint32_t size, uint64_t ns)
{
	c->times[pixels != 0][size % B2L_MALI_COST_SIZES]++;
	c->ns[pixels != 0][size % B2L_MALI_COST_SIZES] += ns;
}

static inline char *
b2l_mali_cost_number(char *p, const char *end, uint64_t v)
{
	char digits[20];
	unsigned n = 0;

	do {
		digits[n++] = (char)('0' + v % 10);
		v /= 10;
	} while (v != 0);
	while (n != 0 && p < end) {
		*p++ = digits[--n];
	}
	return p;
}

/* "2^12 800x31 ..": the size, how often, us each; what no size was said of is 2^0. Cut at a whole one where there is no more room. */
static inline void
b2l_mali_cost_tell(const struct b2l_mali_cost *c, int pixels, char *out, size_t room)
{
	const char *end = out + room - 1;
	char *p = out;

	for (unsigned i = 0; i < B2L_MALI_COST_SIZES; i++) {
		const uint32_t times = c->times[pixels != 0][i];

		if (times == 0) {
			continue;
		}
		if (end - p < 40) {
			break;
		}
		*p++ = ' ';
		*p++ = '2';
		*p++ = '^';
		p = b2l_mali_cost_number(p, end, i);
		*p++ = ' ';
		p = b2l_mali_cost_number(p, end, times);
		*p++ = 'x';
		p = b2l_mali_cost_number(p, end, c->ns[pixels != 0][i] / times / 1000);
	}
	*p = 0;
}
#endif
