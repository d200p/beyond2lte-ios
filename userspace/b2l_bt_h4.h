/* SPDX-License-Identifier: BSD-2-Clause */
/* The call bluetoothd makes when its stack goes down, which the H4 transport does not have
 * (userspace/b2l-bluetool.c; tests/test_bt_h4.py).
 *
 * bluetoothd keeps one record for each way of reaching the chip (USB, H4, H4DS, H4BC, H5, the PCIe ones): a number,
 * a name and a row of functions. BT_HCI_TRANSPORT=H4:... (bsd/kern/b2l_exec_devices.h) picks the one named "H4",
 * number 1. When the stack goes down - Bluetooth switched off in Settings, or the phone shutting down - bluetoothd
 * calls the function at byte 0x60 of the chosen record for every number but 0 and 11, without looking whether there
 * is one. The transports of Apple's own phones have one there (it sets a flag of theirs and returns); H4, H4DS and
 * H5 have none, so with H4 the call goes to address 0.
 *
 * Boot 130: Bluetooth switched off in Settings, bluetoothd fell there, was started again, found Bluetooth off and
 * fell again: 14 starts in three minutes, each with the chip set up from the start and a crash report, and a slow,
 * hot phone. Boot 129's one fall while shutting down was the same call.
 *
 * Read in iOS 27.2.1's bluetoothd (24B156): of the functions that are called without a check, this is the only one
 * H4's record lacks.
 *
 * b2l_bt_h4_slot() finds the record in bluetoothd's writable data without knowing the build: the number 1, a name
 * that is the string "H4" inside bluetoothd's own text, the eight functions that are always called inside that text
 * too, and nothing at byte 0x60. It gives that empty place, or NULL when there is no such record or more than
 * one. A pointer's bits above a user address are not looked at (a signed pointer on a phone that signs them). */
#ifndef B2L_BT_H4_H
#define B2L_BT_H4_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define B2L_BT_H4_NUMBER  1u
#define B2L_BT_H4_FIRST   2u     /* the first function, at byte 0x10 */
#define B2L_BT_H4_ALWAYS  8u     /* the functions called without a check: bytes 0x10 to 0x48 */
#define B2L_BT_H4_DOWN    12u    /* the one at byte 0x60 */
#define B2L_BT_H4_WORDS   13u
#define B2L_BT_H4_ADDRESS 0x00007fffffffffffull

static inline bool
b2l_bt_h4_inside(uint64_t p, uint64_t lo, uint64_t hi, uint64_t bytes)
{
	p &= B2L_BT_H4_ADDRESS;
	return p >= lo && p < hi && hi - p >= bytes;
}

static inline uint64_t *
b2l_bt_h4_slot(uint64_t *data, size_t words, uint64_t text_lo, uint64_t text_hi)
{
	uint64_t *found = NULL;
	for (size_t i = 0; i + B2L_BT_H4_WORDS <= words; i++) {
		uint64_t *r = data + i;
		if (r[0] != B2L_BT_H4_NUMBER || r[B2L_BT_H4_DOWN] != 0 || !b2l_bt_h4_inside(r[1], text_lo, text_hi, 3)) {
			continue;
		}
		const char *name = (const char *)(uintptr_t)(r[1] & B2L_BT_H4_ADDRESS);
		if (name[0] != 'H' || name[1] != '4' || name[2] != 0) {
			continue;
		}
		bool whole = true;
		for (unsigned k = 0; k < B2L_BT_H4_ALWAYS; k++) {
			whole = whole && b2l_bt_h4_inside(r[B2L_BT_H4_FIRST + k], text_lo, text_hi, 4);
		}
		if (!whole) {
			continue;
		}
		if (found != NULL) {
			return NULL;   /* two of them: which one bluetoothd uses is not known here */
		}
		found = &r[B2L_BT_H4_DOWN];
	}
	return found;
}
#endif
