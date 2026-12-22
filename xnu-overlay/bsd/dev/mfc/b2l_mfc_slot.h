/* SPDX-License-Identifier: BSD-2-Clause
 * S10 port, round 136: the video block's firmware in the kernel image (b2l_mfc.c).
 *
 * The block's own processor runs a program of Samsung's, mfc_fw.bin (687 912
 * bytes on this phone, in the vendor partition's /firmware). It is in no public
 * build and never in the repository. As for the Bluetooth patch RAM
 * (iokit/Kernel/arm/b2l_bt_slot.h) the kernel carries a slot, empty (length 0)
 * in every build, and scripts/attach-mfc-firmware.py writes the file into the
 * slot of a BOOT image on the owner's computer. A kernel whose slot is empty
 * makes no video device, and video is decoded as before.
 *
 * The script finds the slot by its 16 bytes of magic; the kernel never compares
 * them, so they are in the image once. Shared with tests/test_mfc_slot.py.
 */
#ifndef B2L_MFC_SLOT_H
#define B2L_MFC_SLOT_H
#include <stdint.h>

#define B2L_MFC_SLOT_CAP        (704u * 1024u)
#define B2L_MFC_SLOT_MAGIC_INIT { 'B', '2', 'L', '-', 'M', 'F', 'C', '-', 'F', 'W', '-', 'S', 'L', 'O', 'T', '1' }

struct b2l_mfc_slot {
	uint8_t  magic[16];
	uint32_t length;        /* bytes of data in use; 0: empty */
	uint32_t reserved;      /* 0 */
	uint8_t  sha256[32];    /* of data[0 .. length) */
	uint8_t  data[B2L_MFC_SLOT_CAP];
};
_Static_assert(sizeof(struct b2l_mfc_slot) == 56 + B2L_MFC_SLOT_CAP, "the slot's layout is the script's too");
#endif
