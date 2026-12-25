/* SPDX-License-Identifier: BSD-2-Clause
 * S10 port, round 144: the camera sensors' register tables in the kernel image (b2l_camera.c).
 *
 * A camera sensor does nothing until it is told some thousands of register
 * values, which its maker gave to Samsung and Samsung's kernel carries. They
 * are in no public build and never in the repository. As for the video block
 * (mfc/b2l_mfc_slot.h) and the sensor hub (ssp/b2l_shub_slot.h) the kernel
 * carries a slot, empty (length 0) in every build, and
 * scripts/attach-camera-tables.py takes the tables out of the phone's own
 * original kernel and writes them into the slot of a BOOT image, on the
 * owner's computer. A kernel whose slot is empty powers no camera:
 * /dev/hakios-camera gives the test pattern, as before.
 *
 * data[] is `tables` directory entries (struct b2l_cam_table), then the tables
 * themselves: 32-bit words in threes, {register, value, bytes} (b2l_cam_model.h
 * says how they are walked).
 *
 * The script finds the slot by its 16 bytes of magic; the kernel never compares
 * them, so they are in the image once. Shared with tests/test_camera_slot.py.
 */
#ifndef B2L_CAM_SLOT_H
#define B2L_CAM_SLOT_H
#include <stdint.h>

#define B2L_CAM_SLOT_CAP        (64u * 1024u)
#define B2L_CAM_SLOT_MAGIC_INIT { 'B', '2', 'L', '-', 'C', 'A', 'M', '-', 'T', 'A', 'B', '-', 'S', 'L', 'T', '1' }

struct b2l_cam_slot {
	uint8_t  magic[16];
	uint32_t length;        /* bytes of data in use; 0: empty */
	uint32_t tables;        /* directory entries at the start of data */
	uint8_t  sha256[32];    /* of data[0 .. length) */
	uint8_t  data[B2L_CAM_SLOT_CAP];
};
_Static_assert(sizeof(struct b2l_cam_slot) == 56 + B2L_CAM_SLOT_CAP, "the slot's layout is the script's too");

enum { B2L_CAM_TABLE_PATCH, B2L_CAM_TABLE_GLOBAL, B2L_CAM_TABLE_MODE, B2L_CAM_TABLE_WHOLE /* the mode with every pixel */, B2L_CAM_TABLE_KINDS };

struct b2l_cam_table {
	uint32_t sensor;        /* B2L_CAM_WIDE ... */
	uint32_t kind;          /* the order they are written in: B2L_CAM_TABLE_PATCH, _GLOBAL, and _MODE or _WHOLE */
	uint32_t at;            /* bytes from the start of data; a multiple of 4 */
	uint32_t words;         /* a multiple of 3 */
};
#endif
