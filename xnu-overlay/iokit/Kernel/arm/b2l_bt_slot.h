/* SPDX-License-Identifier: BSD-2-Clause
 * The Bluetooth patch RAM file's place inside the kernel image (B2LBluetooth.cpp).
 *
 * The BCM4375's Bluetooth half runs from its ROM until it is given the phone
 * vendor's patch RAM file (bcm4375B1_semco.hcd, 176 645 bytes), and bluetoothd
 * does not accept the ROM. That file is the vendor's: it is in no public build
 * and never in the repository. The kernel instead carries this slot, empty
 * (length 0), and scripts/attach-bt-firmware.py writes the file into the slot
 * of a BOOT image on the owner's computer, the way attach-wifi-firmware.py
 * adds the Wi-Fi firmware. No loader and no file system is involved, and the
 * Wi-Fi attachment and its checks stay as they were.
 *
 * The script finds the slot by its 16 bytes of magic followed by an empty
 * header; the kernel never compares the magic, so the bytes are in the image
 * once. Shared with the host test (tests/test_bt_slot.py).
 */
#ifndef B2L_BT_SLOT_H
#define B2L_BT_SLOT_H
#include <stdint.h>
#include <stddef.h>

#define B2L_BT_SLOT_CAP        (192u * 1024u)
#define B2L_BT_SLOT_MAGIC_INIT { 'B', '2', 'L', '-', 'B', 'T', '-', 'H', 'C', 'D', '-', 'S', 'L', 'O', 'T', '1' }

struct b2l_bt_slot {
	uint8_t  magic[16];
	uint32_t length;      /* bytes of data in use; 0: empty */
	uint32_t reserved;    /* 0 */
	uint8_t  sha256[32];  /* of data[0 .. length) */
	uint8_t  data[B2L_BT_SLOT_CAP];
};
_Static_assert(sizeof(struct b2l_bt_slot) == 56 + B2L_BT_SLOT_CAP, "the slot's layout is the script's too");

/* A .hcd file is HCI commands one after the other: opcode (2 bytes, low first),
 * payload length (1 byte), payload. A file the chip can be given is made of
 * whole records, vendor commands only (0xfc..), and its last one is Launch_RAM
 * (0xfc4e), as Linux's btbcm reads it. 1: such a file. */
static inline int
b2l_bt_slot_records(const uint8_t *file, size_t length)
{
	size_t offset = 0;
	unsigned opcode = 0, records = 0;
	while (offset + 3 <= length) {
		opcode = (unsigned)file[offset] | ((unsigned)file[offset + 1] << 8);
		if ((opcode >> 8) != 0xfc) {
			return 0;
		}
		offset += 3u + file[offset + 2];
		records++;
		if (opcode == 0xfc4e) {
			break;
		}
	}
	return records >= 2 && offset == length && opcode == 0xfc4e;
}
#endif
