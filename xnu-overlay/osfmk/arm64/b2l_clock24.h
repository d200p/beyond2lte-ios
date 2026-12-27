/* SPDX-License-Identifier: BSD-2-Clause
 * The system's clock counts as an iPhone's does: 24 000 000 a second (round 170, docs/clock.md).
 *
 * This chip's counter runs from a 26 MHz crystal, and until here so did everything: mach_absolute_time() counted 26 000 000 a
 * second and mach_timebase_info() said so. Who asks was right. Much of iOS does not ask: Swift's own sleeps, AVFAudio,
 * CoreHaptics, CoreAudio and who knows which apps have 24 000 000 written in them, and each had to be found by what it broke.
 *
 * Now the counter is read in one place of the kernel and turned into 24 000 000 a second there, and in one function of iOS's
 * (mach_absolute_time; scripts/fix-clock24.py), by the same sum: 12 / 13 of it, rounded down. Timers are set the other way round,
 * rounded up. What works with the counter itself stays with it: a processor's own wait (b2l_idle_down.h), the event stream.
 *
 * Nothing but C's own types: tests/test_clock24.py compiles this file as it is.
 */
#ifndef B2L_CLOCK24_H
#define B2L_CLOCK24_H
#include <stdbool.h>
#include <stdint.h>

#define B2L_CLOCK_COUNTER_HZ    26000000u
#define B2L_CLOCK_HZ            24000000u
#define B2L_CLOCK_SHARE         0xec4ec4ec4ec4ec4full   /* 2^64 * 12 / 13, rounded up */
#define B2L_CLOCK_TIMER_MOST    0x7fffffffu             /* the timer's register has a sign */

/* What the clock says at a count of the counter. The same as count * 12 / 13 for the first 2^60, 1400 years. */
static inline uint64_t
b2l_clock_of(uint64_t count)
{
	return (uint64_t)(((unsigned __int128)count * B2L_CLOCK_SHARE) >> 64);
}

/* So many counts until the clock is that much further: never fewer, or its interrupt would come before the time and once more. */
static inline uint32_t
b2l_clock_timer(uint32_t ticks)
{
	const uint64_t counts = ((uint64_t)ticks * 13 + 11) / 12;

	return ticks > B2L_CLOCK_TIMER_MOST || counts > B2L_CLOCK_TIMER_MOST ? B2L_CLOCK_TIMER_MOST : (uint32_t)counts;
}

/* The other way: what is left on the timer. One that is past stays past. */
static inline uint32_t
b2l_clock_timer_left(uint32_t counts)
{
	return counts > B2L_CLOCK_TIMER_MOST ? counts : (uint32_t)b2l_clock_of(counts);
}

/* What EL0 asked for when the processor did not know it, or was told not to answer: mrs x<rt>, the counter in one of its names. */
#define B2L_CLOCK_MRS_COUNTER   0xd53be040u     /* CNTVCT_EL0 */
#define B2L_CLOCK_MRS_IN_ORDER  0xd53be0c0u     /* CNTVCTSS_EL0, of ARMv8.6: iOS's function takes this way when told to */

enum b2l_clock_asked { B2L_CLOCK_NOT_MINE, B2L_CLOCK_COUNTER, B2L_CLOCK_IN_ORDER };

static inline enum b2l_clock_asked
b2l_clock_what(uint32_t instruction)
{
	const uint32_t what = instruction & ~31u;

	return what == B2L_CLOCK_MRS_IN_ORDER ? B2L_CLOCK_IN_ORDER : what == B2L_CLOCK_MRS_COUNTER ? B2L_CLOCK_COUNTER : B2L_CLOCK_NOT_MINE;
}

#ifndef B2L_CLOCK_HOST_TEST
struct arm_saved_state;
#ifdef __cplusplus
extern "C" {
#endif
extern bool b2l_clock24;                        /* true from the first instruction on; b2l_clock24=0 or another counter: false */
uint32_t b2l_clock24_begin(uint32_t counter_hz);  /* pe_identify_machine: what to call the clock's rate */
bool b2l_clock24_trap(struct arm_saved_state *state, uint32_t instruction);
/* Who reads the counter past iOS's own function (over the cable: sysctl kern.b2l_clock). */
extern volatile uint32_t b2l_clock_watch;
extern uint32_t b2l_clock_watched[];
void b2l_clock_watch_here(unsigned cpu);
struct b2l_clock_reader { uint64_t pc; uint32_t times; char name[20]; };
unsigned b2l_clock_readers(struct b2l_clock_reader *out, unsigned most, uint64_t *not_known);
void b2l_clock_watch_begin(void);
void b2l_clock_watch_end(void);
#ifdef __cplusplus
}
#endif
#endif
#endif /* B2L_CLOCK24_H */
