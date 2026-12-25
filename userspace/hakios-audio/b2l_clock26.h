/* SPDX-License-Identifier: BSD-2-Clause
 * S10 port, round 151: the clock that iOS's audio libraries have written in them.
 *
 * An iPhone's clock counts 24 000 000 a second, and iOS's audio code does not ask: it has that number, and one over it, as
 * constants (AVFAudio's are why Voice Memos kept 0 seconds in round 145). This phone's counts 26 000 000. In CoreAudio's
 * hardware layer the constant is a device's first idea of how long a sample lasts: 8 % off, until the first time stamps put
 * it right, so the first turns of every sound that starts are planned for the wrong moment. AudioToolbox and AudioToolboxCore
 * begin and end their queues by it.
 *
 * This corrects them in the memory of the process that asks (audiomxd, where the sound of all of iOS is mixed, and
 * cameracaptured): a private copy of a few pages of constants. Nothing on the disk is touched, and no page with code in it.
 * It looks only at the libraries it is told, by name, in their constants, for these two numbers.
 */
#ifndef B2L_CLOCK26_H
#define B2L_CLOCK26_H
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <mach-o/dyld.h>
#include <mach-o/getsect.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

/* How many of the two numbers were put right in one library's constants; -1: a page could not be written. */
static int
b2l_clock_correct_constants(uint8_t *start, size_t size, double hertz)
{
	const double was[2] = { 24000000.0, 1.0 / 24000000.0 }, is[2] = { hertz, 1.0 / hertz };
	const uintptr_t page_size = vm_page_size, first = ((uintptr_t)start + page_size - 1) & ~(page_size - 1);
	const uintptr_t end = (uintptr_t)start + size;
	int corrected = 0;

	/* (whole pages that begin inside the constants: what comes after them in a library is no code either) */
	for (uintptr_t page = first; page < end; page += page_size) {
		const uintptr_t stop = end - page < page_size ? end : page + page_size;
		bool open = false;

		for (uintptr_t at = page; at + 8 <= stop; at += 8) {
			double v;

			memcpy(&v, (const void *)at, 8);
			for (unsigned k = 0; k < 2; k++) {
				if (memcmp(&v, &was[k], 8) != 0) {
					continue;
				}
				if (!open && vm_protect(mach_task_self(), page, page_size, FALSE, VM_PROT_READ | VM_PROT_WRITE | VM_PROT_COPY) !=
				    KERN_SUCCESS) {
					return -1;
				}
				open = true;
				memcpy((void *)at, &is[k], 8);
				corrected++;
			}
		}
		if (open) {
			(void)vm_protect(mach_task_self(), page, page_size, FALSE, VM_PROT_READ);
		}
	}
	return corrected;
}

/* The libraries whose path ends in one of these, if they are in the process. What was done is said by `said`. */
static void
b2l_clock_correct(const char *const *ends, unsigned n, void (*said)(const char *library, int corrected, double hertz))
{
	mach_timebase_info_data_t base = { 0, 0 };

	if (mach_timebase_info(&base) != KERN_SUCCESS || base.numer == 0) {
		return;
	}
	const double hertz = 1e9 * base.denom / base.numer;
	if (hertz > 23999990.0 && hertz < 24000010.0) {
		return;                 /* (a kernel that counts as an iPhone's: nothing is wrong) */
	}
	for (uint32_t i = 0; i < _dyld_image_count(); i++) {
		const char *path = _dyld_get_image_name(i);
		const size_t length = path != NULL ? strlen(path) : 0;

		for (unsigned k = 0; k < n; k++) {
			const size_t m = strlen(ends[k]);
			unsigned long size = 0;

			if (length < m || strcmp(path + length - m, ends[k]) != 0) {
				continue;
			}
			uint8_t *constants = getsectiondata((const struct mach_header_64 *)(const void *)_dyld_get_image_header(i), "__TEXT",
			    "__const", &size);
			const int corrected = constants != NULL ? b2l_clock_correct_constants(constants, size, hertz) : 0;
			if (corrected != 0) {
				said(ends[k] + 1, corrected, hertz);
			}
		}
	}
}
#endif
