/* SPDX-License-Identifier: BSD-2-Clause
 * S10 port (round 123): whether apps start in a burst, which people do not do and
 * apps that end at their start do (boot 122: eleven a second). Included by
 * b2l_userspace_seed.h; tests/test_exec_gpu_ui.py runs it. */
#ifndef B2L_KBD_GUARD_H
#define B2L_KBD_GUARD_H
#include <stdint.h>
#define B2L_KBD_BURST    30             /* this many starts ... */
#define B2L_KBD_BURST_MS 20000          /* ... within this time */
/* One more app starts, `now` ms after the boot. Safe from several CPUs: each
 * start has a place of its own, and holds the time of the one BURST before it. */
static int
b2l_kbd_burst(uint64_t now)
{
	static uint64_t at[B2L_KBD_BURST];
	static unsigned count;
	const unsigned n = __atomic_fetch_add(&count, 1, __ATOMIC_RELAXED);
	const uint64_t before = __atomic_exchange_n(&at[n % B2L_KBD_BURST], now, __ATOMIC_RELAXED);
	return n >= B2L_KBD_BURST && now - before < B2L_KBD_BURST_MS;
}
#endif
