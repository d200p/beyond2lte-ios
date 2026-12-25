/* SPDX-License-Identifier: BSD-2-Clause
 * Round 154: a number nobody knows, new at every start.
 *
 * XNU makes its random numbers from 256 bytes the loader hands to it. This phone's firmware has no random numbers for the
 * loader, so they are the ones the boot image was packed with: the same at every start of a build, and in a file others can
 * have read. The time interrupts take to come mends that slowly. The chip has a generator of its own, which Samsung's kernel
 * asks its secure world for (one call, 0x82001012: begin 0, end 1, eight bytes 2; answers 0 done, 2 not yet): before launchd
 * starts, so before any key is made, 64 bytes of it are stirred in, and the counter as it stood between the calls.
 *
 * Nothing is taken from what was there: write_random() adds. If the generator does not answer the counter is stirred in alone.
 * Boot-arg b2l_trng=0 does not ask it. Included by b2l_userspace_seed.h; tests/test_random_seed.py has the includer's three.
 */
#ifndef B2L_RANDOM_SEED_H
#define B2L_RANDOM_SEED_H

enum { B2L_TRNG_BEGIN = 0, B2L_TRNG_END = 1, B2L_TRNG_GET = 2, B2L_TRNG_LATER = 2 };
#define B2L_TRNG_WORDS  8u              /* 64 bytes: the reseed takes no more */
#define B2L_TRNG_TRIES  2000u           /* of 100 us */

/* One call, again while it says "not yet". Its answer; the two halves of a number in HALVES. */
static uint64_t
b2l_trng_ask(uint64_t what, uint32_t halves[2])
{
	uint64_t answer = B2L_TRNG_LATER;

	for (unsigned tries = 0; tries < B2L_TRNG_TRIES && answer == B2L_TRNG_LATER; tries++) {
		if (tries != 0) {
			B2L_TRNG_REST(100);
		}
		answer = B2L_TRNG_CALL(what, halves);
	}
	return answer;
}

/* How many of the numbers came; the answer that ended it in LAST. */
static unsigned
b2l_trng_read(uint64_t out[B2L_TRNG_WORDS], uint64_t *last)
{
	uint32_t halves[2] = { 0, 0 };
	unsigned got = 0;

	*last = b2l_trng_ask(B2L_TRNG_BEGIN, halves);
	if (*last != 0) {
		return 0;
	}
	while (got < B2L_TRNG_WORDS && (*last = b2l_trng_ask(B2L_TRNG_GET, halves)) == 0) {
		out[got++] = (uint64_t)halves[1] << 32 | halves[0];
	}
	(void)b2l_trng_ask(B2L_TRNG_END, halves);
	return got;
}

static void
b2l_random_seed(bool wanted)
{
	struct { uint64_t number[B2L_TRNG_WORDS], counter[B2L_TRNG_WORDS + 2]; } mix;
	uint64_t last = 0;
	unsigned got = 0, apart = 0;

	bzero(&mix, sizeof(mix));
	mix.counter[0] = B2L_TRNG_COUNTER();
	if (wanted) {
		got = b2l_trng_read(mix.number, &last);
	}
	for (unsigned i = 1; i < B2L_TRNG_WORDS + 2; i++) {
		mix.counter[i] = B2L_TRNG_COUNTER();
	}
	/* a generator that says the same twice in 64 bits is broken: said, and what it gave does no harm */
	for (unsigned i = 1; i < got; i++) {
		apart += mix.number[i] != mix.number[i - 1] && mix.number[i] != 0;
	}
	(void)write_random(&mix, sizeof(mix));
	(void)memset_s(&mix, sizeof(mix), 0, sizeof(mix));
	printf("B2L RANDOM: the chip's generator %s: %u of %u numbers stirred in before launchd (last answer 0x%llx)%s\n",
	    !wanted ? "not asked" : got == B2L_TRNG_WORDS ? "answers" : "DOES NOT ANSWER", got, B2L_TRNG_WORDS, (unsigned long long)last,
	    got > 1 && apart != got - 1 ? "; IT REPEATS ITSELF" : "");
}
#endif /* B2L_RANDOM_SEED_H */
