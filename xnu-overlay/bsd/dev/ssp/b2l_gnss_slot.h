/* SPDX-License-Identifier: BSD-2-Clause
 * S10 port: the software of the satellite receiver's baseband in the kernel image (b2l_shub_gnss.h).
 *
 * The receiver beside the sensor hub's processor has a small processor of its own, whose program (Broadcom's "ESW")
 * is in the phone vendor's /vendor/bin/hw/gpsd and in nothing else: the hub's own program carries no copy of it. As
 * for the hub (b2l_shub_slot.h) the kernel has a slot, empty (count 0) in every build, and scripts/attach-gnss-esw.py
 * fills it in a BOOT image on the owner's computer, from the owner's own file. With an empty slot the receiver can be
 * asked for its state and not started.
 *
 * The script finds the slot by its 16 bytes of magic; the kernel never compares them, so they are in the image once.
 */
#ifndef B2L_GNSS_SLOT_H
#define B2L_GNSS_SLOT_H
#include <stdint.h>

#define B2L_GNSS_SLOT_CAP        (64u * 1024u)
#define B2L_GNSS_SLOT_PIECES     4u
#define B2L_GNSS_SLOT_MAGIC_INIT { 'B', '2', 'L', '-', 'G', 'N', 'S', 'S', '-', 'E', 'S', 'W', '-', 'S', 'L', '1' }

struct b2l_gnss_piece {
	uint32_t address;       /* in the baseband's memory */
	uint32_t offset, length;        /* in data[] below; whole words */
};
struct b2l_gnss_slot {
	uint8_t  magic[16];
	uint32_t count;         /* pieces in use; 0: empty */
	uint32_t length;        /* bytes of data in use */
	struct b2l_gnss_piece piece[B2L_GNSS_SLOT_PIECES];
	uint8_t  sha256[32];    /* of data[0 .. length) */
	uint8_t  data[B2L_GNSS_SLOT_CAP];
};
_Static_assert(sizeof(struct b2l_gnss_slot) == 104 + B2L_GNSS_SLOT_CAP, "the slot's layout is the script's too");
#endif
