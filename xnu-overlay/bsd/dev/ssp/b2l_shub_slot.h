/* SPDX-License-Identifier: BSD-2-Clause
 * S10 port, round 136: the sensor hub's firmware in the kernel image (b2l_shub.c).
 *
 * The hub starts in its ROM and is given its program at every power-up: Samsung's
 * patch for the BCM47752, a text file on the phone whose <Blob=> is the program
 * in hexadecimal. It is in no public build and never in the repository. As for
 * the video block (mfc/b2l_mfc_slot.h) the kernel carries a slot, empty (length
 * 0) in every build, and scripts/attach-shub-firmware.py writes the program, as
 * bytes, into the slot of a BOOT image on the owner's computer. A kernel whose
 * slot is empty leaves the hub alone: no sensors, as before.
 *
 * The script finds the slot by its 16 bytes of magic; the kernel never compares
 * them, so they are in the image once. Shared with tests/test_shub_slot.py.
 */
#ifndef B2L_SHUB_SLOT_H
#define B2L_SHUB_SLOT_H
#include <stdint.h>

#define B2L_SHUB_SLOT_CAP        (448u * 1024u)
#define B2L_SHUB_SLOT_MAGIC_INIT { 'B', '2', 'L', '-', 'S', 'H', 'U', 'B', '-', 'F', 'W', '-', 'S', 'L', 'T', '1' }

struct b2l_shub_slot {
	uint8_t  magic[16];
	uint32_t length;        /* bytes of data in use; 0: empty */
	uint32_t entry;         /* the address the program is started at (<PatchAddress=>) */
	uint8_t  sha256[32];    /* of data[0 .. length) */
	uint8_t  data[B2L_SHUB_SLOT_CAP];
};
_Static_assert(sizeof(struct b2l_shub_slot) == 56 + B2L_SHUB_SLOT_CAP, "the slot's layout is the script's too");
#endif
