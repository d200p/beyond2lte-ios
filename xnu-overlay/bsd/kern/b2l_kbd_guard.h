/* SPDX-License-Identifier: BSD-2-Clause
 * S10 port (round 123): whether an app starts again and again, which people do not do and
 * an app that ends at its start does (boot 122: WidgetRenderer, eleven times a second).
 * Round 178: one and the same app is counted, not all of them together: with the display off
 * and a charger attached iOS starts thirty different ones in a row to refresh them (boots 186
 * and 197), and every app was then without the library until the next start. Included by
 * b2l_userspace_seed.h; tests/test_exec_gpu_ui.py runs it. */
#ifndef B2L_KBD_GUARD_H
#define B2L_KBD_GUARD_H
#include <stdint.h>
#define B2L_KBD_BURST    10             /* this many starts of one app ... */
#define B2L_KBD_BURST_MS 20000          /* ... within this time */
#define B2L_KBD_STARTS   128            /* the last starts of all apps: twelve may fall together and each is still seen */
/* One more app starts, `now` ms after the boot. Safe from several CPUs: each
 * start has a place of its own, one word: when, and which app (24 bits of its path). */
static int
b2l_kbd_burst(const char *path, uint64_t now)
{
	static uint64_t at[B2L_KBD_STARTS];
	static unsigned count;
	uint32_t app = 2166136261u;

	while (*path != '\0') {
		app = (app ^ (uint8_t)*path++) * 16777619u;
	}
	app = (app ^ app >> 24) & 0xffffff;
	const unsigned n = __atomic_fetch_add(&count, 1, __ATOMIC_RELAXED);
	unsigned same = 0;

	__atomic_store_n(&at[n % B2L_KBD_STARTS], (now + 1) << 24 | app, __ATOMIC_RELAXED);
	for (unsigned k = 0; k < B2L_KBD_STARTS; k++) {
		const uint64_t one = __atomic_load_n(&at[k], __ATOMIC_RELAXED);

		same += one != 0 && (one & 0xffffff) == app && now + 1 < (one >> 24) + B2L_KBD_BURST_MS;
	}
	return same >= B2L_KBD_BURST;
}
#endif
