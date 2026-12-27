/* SPDX-License-Identifier: BSD-2-Clause
 * The clock at 24 000 000 a second (b2l_clock24.h): the switch, what EL0's reads of the counter get, and who makes them.
 */
#ifndef B2L_CLOCK_HOST_TEST
#include <arm64/proc_reg.h>
#include <arm/cpu_data_internal.h>
#include <machine/atomic.h>
#include <kern/startup.h>
#include <kern/misc_protos.h>
#include <kern/thread.h>
#include <mach/arm/thread_status.h>
#include <pexpert/pexpert.h>
#include <string.h>
#endif
#include <arm64/b2l_clock24.h>

#ifndef B2L_CLOCK_HOST_TEST
extern void proc_selfname(char *buf, int size);
#endif

bool b2l_clock24 = true;
static uint32_t b2l_clock_counter_hz;
static uint64_t b2l_clock_not_known;            /* reads the processor did not know: a copy of iOS's function that is as Apple made it */

/* Before anybody has kept a time: the platform's description is read first of all. */
uint32_t
b2l_clock24_begin(uint32_t counter_hz)
{
	int wanted = 1;

	(void)PE_parse_boot_argn("b2l_clock24", &wanted, sizeof(wanted));
	b2l_clock_counter_hz = counter_hz;
	b2l_clock24 = wanted != 0 && counter_hz == B2L_CLOCK_COUNTER_HZ;
	return b2l_clock24 ? B2L_CLOCK_HZ : counter_hz;
}

static void
b2l_clock24_say(void)
{
	printf("B2L CLOCK: %u a second, out of a counter of %u\n", b2l_clock24 ? B2L_CLOCK_HZ : b2l_clock_counter_hz, b2l_clock_counter_hz);
}
STARTUP(EARLY_BOOT, STARTUP_RANK_MIDDLE, b2l_clock24_say);

/*
 * Who reads the counter itself, and not through iOS's function: what it gets is the counter, as ever, which is nobody's clock now.
 * For a second, when asked over the cable, no read of it is answered by the processor; each is written down here.
 */
#define B2L_CLOCK_READERS       32u
volatile uint32_t b2l_clock_watch;
uint32_t b2l_clock_watched[MAX_CPUS];
static struct b2l_clock_reader b2l_clock_table[B2L_CLOCK_READERS];

/* On its own processor, interrupts off (ml_set_decrementer). */
void
b2l_clock_watch_here(unsigned cpu)
{
	const uint32_t want = b2l_clock_watch;
	uint64_t control = __builtin_arm_rsr64("CNTKCTL_EL1");

	control = want ? control & ~(uint64_t)CNTKCTL_EL1_PL0VCTEN : control | CNTKCTL_EL1_PL0VCTEN;
	__builtin_arm_wsr64("CNTKCTL_EL1", control);
	__builtin_arm_isb(ISB_SY);
	b2l_clock_watched[cpu] = want;
}

static void
b2l_clock_read_at(uint64_t pc)
{
	for (unsigned i = 0; i < B2L_CLOCK_READERS; i++) {
		struct b2l_clock_reader *r = &b2l_clock_table[i];
		uint64_t none = 0;

		if (__atomic_load_n(&r->pc, __ATOMIC_RELAXED) != pc) {
			if (!__atomic_compare_exchange_n(&r->pc, &none, pc, false, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {
				if (none != pc) {
					continue;
				}
			} else {
				proc_selfname(r->name, sizeof(r->name));
			}
		}
		__atomic_fetch_add(&r->times, 1, __ATOMIC_RELAXED);
		return;
	}
}

void
b2l_clock_watch_begin(void)
{
	memset(b2l_clock_table, 0, sizeof(b2l_clock_table));
	b2l_clock_watch = 1;
}

void
b2l_clock_watch_end(void)
{
	b2l_clock_watch = 0;
}

unsigned
b2l_clock_readers(struct b2l_clock_reader *out, unsigned most, uint64_t *not_known)
{
	unsigned n = 0;

	for (unsigned i = 0; i < B2L_CLOCK_READERS && n < most; i++) {
		if (b2l_clock_table[i].pc != 0) {
			out[n] = b2l_clock_table[i];
			out[n++].name[sizeof(out->name) - 1] = 0;
		}
	}
	*not_known = __atomic_load_n(&b2l_clock_not_known, __ATOMIC_RELAXED);
	return n;
}

/* An instruction of EL0 that did not go by itself. True: it was a read of the counter, and has its answer. */
bool
b2l_clock24_trap(arm_saved_state_t *state, uint32_t instruction)
{
	const enum b2l_clock_asked asked = b2l_clock_what(instruction);
	const unsigned rt = instruction & 31;

	if (asked == B2L_CLOCK_NOT_MINE || !is_saved_state64(state) || !PSR64_IS_USER64(get_saved_state_cpsr(state))) {
		return false;
	}
	__builtin_arm_isb(ISB_SY);
	uint64_t value = __builtin_arm_rsr64("CNTVCT_EL0");
	if (asked == B2L_CLOCK_COUNTER) {
		b2l_clock_read_at(get_saved_state_pc(state));
	} else {
		__atomic_fetch_add(&b2l_clock_not_known, 1, __ATOMIC_RELAXED);
		value = b2l_clock24 ? b2l_clock_of(value) : value;
	}
	if (rt == 29) {
		set_saved_state_fp(state, value);
	} else if (rt == 30) {
		set_user_saved_state_lr(state, value);
	} else if (rt != 31) {
		set_user_saved_state_reg(state, rt, value);
	}
	set_user_saved_state_pc(state, get_saved_state_pc(state) + 4);
	return true;
}
