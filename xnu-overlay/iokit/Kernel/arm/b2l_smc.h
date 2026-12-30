/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * The charge limit of Settings > Battery (80 to 100 %), round 171.
 *
 * iOS decides it (PowerUI) and powerd hands it to the charger through a service called AppleSMC, one key at a time: a structure of 80
 * bytes in and one out (24B156's powerd, 0x10001d088 and 0x10001d1ac). At 0 the key, at 0x1c how many bytes its value has, at 0x28 of
 * the answer 0 or an error, at 0x2a what is asked (9 what the key is, 5 its value, 6 write it), at 0x30 the value. The key "CHLS" has
 * two bytes: the percentage, 0 for none, and three bits: 1 go down to it with the cable in, 2 do not charge to full, 4 the end of a
 * charge (0x1000331e4). What this charger does with it: b2l_charge.h's `until', which stops there and begins again two under it. It
 * does not empty a battery on the cable, so bit 1 is heard and not followed.
 *
 * Every other key is answered as a chip that has none of the name (0x84).
 *
 * Round 174: thermalmonitord hands the chip its temperatures, in up to six groups of a key each, about every five seconds
 * (0x1000034c8..0x100003608): 168 bytes in and out, the same places, up to 120 of value. It was refused, and said so in iOS's log
 * each time, 4941 lines in six hours. An SMC keeps what is written to a key for whoever asks after it: so does this one, for groups
 * (names that begin with z) alone. Nobody asks here; the phone's own guards read its own sensors. Round 175: powerexperienced leaves
 * a group there too, "zEPE", in the same words and as often (its 0x100001fcc); it was refused a hundred times in seven minutes.
 *
 * Nothing but C's own types here: tests/test_smc.py.
 */
#ifndef B2L_SMC_H
#define B2L_SMC_H

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#define B2L_SMC_BYTES           80u
#define B2L_SMC_AT_SIZE         0x1c
#define B2L_SMC_AT_RESULT       0x28
#define B2L_SMC_AT_ASK          0x2a
#define B2L_SMC_AT_VALUE        0x30
#define B2L_SMC_NO_SUCH_KEY     0x84
#define B2L_SMC_WRONG_SIZE      0x87
#define B2L_SMC_CHLS            0x43484c53u     /* "CHLS" */
#define B2L_SMC_LEAST           50              /* no lower than this, whoever asks */

struct b2l_smc_limit { uint8_t percent, how; };

#define B2L_SMC_WIDE_BYTES      168u
#define B2L_SMC_WIDE_VALUE      (B2L_SMC_WIDE_BYTES - B2L_SMC_AT_VALUE)
#define B2L_SMC_GROUPS          8u
struct b2l_smc_groups { struct { uint32_t key, size; uint8_t value[B2L_SMC_WIDE_VALUE]; } group[B2L_SMC_GROUPS]; };

/* One of the wide ones */
static inline void
b2l_smc_ask_wide(struct b2l_smc_groups *g, const uint8_t in[B2L_SMC_WIDE_BYTES], uint8_t out[B2L_SMC_WIDE_BYTES])
{
	const uint8_t ask = in[B2L_SMC_AT_ASK];
	uint32_t key, size;
	unsigned i = 0;

	memset(out, 0, B2L_SMC_WIDE_BYTES);
	memcpy(&key, in, sizeof(key));
	memcpy(&size, in + B2L_SMC_AT_SIZE, sizeof(size));
	memcpy(out, &key, sizeof(key));
	while (i < B2L_SMC_GROUPS && g->group[i].key != key && g->group[i].key != 0) {
		i++;
	}
	if (key >> 24 != 'z' || i == B2L_SMC_GROUPS || (ask != 6 && (g->group[i].key == 0 || (ask != 5 && ask != 9)))) {
		out[B2L_SMC_AT_RESULT] = B2L_SMC_NO_SUCH_KEY;
		return;
	}
	if (ask == 6) {
		if (size == 0 || size > B2L_SMC_WIDE_VALUE) {
			out[B2L_SMC_AT_RESULT] = B2L_SMC_WRONG_SIZE;
			return;
		}
		g->group[i].key = key;
		g->group[i].size = size;
		memcpy(g->group[i].value, in + B2L_SMC_AT_VALUE, size);
	} else if (ask == 5) {
		memcpy(out + B2L_SMC_AT_VALUE, g->group[i].value, g->group[i].size);
	}
	memcpy(out + B2L_SMC_AT_SIZE, &g->group[i].size, sizeof(uint32_t));
}

/* `until' for the charger: 100, all of it, when there is no limit. */
static inline int
b2l_smc_until(const struct b2l_smc_limit *l)
{
	return l->percent == 0 || l->percent >= 100 ? 100 : l->percent < B2L_SMC_LEAST ? B2L_SMC_LEAST : l->percent;
}

/* One question. True: the limit was written. */
static inline bool
b2l_smc_ask(struct b2l_smc_limit *l, const uint8_t in[B2L_SMC_BYTES], uint8_t out[B2L_SMC_BYTES])
{
	uint32_t key, size;
	const uint32_t two = 2;

	memset(out, 0, B2L_SMC_BYTES);
	memcpy(&key, in, sizeof(key));
	memcpy(&size, in + B2L_SMC_AT_SIZE, sizeof(size));
	memcpy(out, &key, sizeof(key));
	if (key != B2L_SMC_CHLS) {
		out[B2L_SMC_AT_RESULT] = B2L_SMC_NO_SUCH_KEY;
		return false;
	}
	memcpy(out + B2L_SMC_AT_SIZE, &two, sizeof(two));
	switch (in[B2L_SMC_AT_ASK]) {
	case 9:
		return false;
	case 5:
		out[B2L_SMC_AT_VALUE] = l->percent;
		out[B2L_SMC_AT_VALUE + 1] = l->how;
		return false;
	case 6:
		if (size != two) {
			out[B2L_SMC_AT_RESULT] = B2L_SMC_WRONG_SIZE;
			return false;
		}
		l->percent = in[B2L_SMC_AT_VALUE];
		l->how = in[B2L_SMC_AT_VALUE + 1];
		return true;
	default:
		out[B2L_SMC_AT_RESULT] = B2L_SMC_NO_SUCH_KEY;
		return false;
	}
}

#endif /* B2L_SMC_H */
