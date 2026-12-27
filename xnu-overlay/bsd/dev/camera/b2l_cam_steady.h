/* SPDX-License-Identifier: BSD-2-Clause
 * Round 168: the wide lens held against the hand's shaking. The processor that moves the iris (b2l_cam_model.h) does this too: it
 * reads the gyroscope by wires of its own, and pushes the lens the other way. It has to be told how much this very lens moves for
 * how much it is told (its maker wrote that into the module's memory), which way round the gyroscope sits, and where the focus is.
 *
 * Only what is said, and what is believed of the memory: no register is touched here (tests/test_camera_steady.py). The numbers are
 * facts of the hardware, as Samsung's kernel for this phone and its device tree have them. The telephoto's lens hangs on the
 * same processor; its driver's supply is not known yet, and it is left as it is.
 */
#ifndef B2L_CAM_STEADY_H
#define B2L_CAM_STEADY_H

#define B2L_CAM_STEADY_GO       0x0000u         /* 1: hold it; 0: let it go */
#define B2L_CAM_STEADY_HOW      0x0002u         /* 0: as for a photograph */
#define B2L_CAM_STEADY_SLEEP    0x0030u         /* 3: the gyroscope's second door is shut */
#define B2L_CAM_STEADY_FOCUS    0x003au         /* half the lens motor's place: the magnets of the two feel each other */
#define B2L_CAM_STEADY_IDLE     0x13u           /* what the status says besides 1 when it has nothing to do */
/* the maker's own test: the lens is sent round, and the processor says whether it went where it was sent */
#define B2L_CAM_STEADY_TEST     0x0050u         /* 1: begin; 0 again when it is over */
#define B2L_CAM_STEADY_RESULT   0x0051u         /* 0: it followed */
#define B2L_CAM_STEADY_SEEN     0x00e4u         /* 8 bytes: times it was too far off, x and y, then by how much */
#define B2L_CAM_STEADY_TESTS_MS 1000u

/* what the module's memory says: two numbers of four bytes for each lens, and two of two */
#define B2L_CAM_STEADY_GAINS    0x7550u
#define B2L_CAM_STEADY_SHIFTS   0xb625u
#define B2L_CAM_STEADY_BYTES    8u

struct b2l_cam_steady_write {
	uint16_t reg;
	uint8_t bytes, value[4];
};
#define B2L_CAM_STEADY_WRITES   16u

static const struct b2l_cam_steady_write b2l_cam_steady_test[] = {
	{ 0x0052, 1, { 0xff } },        /* so far off is allowed: a lens nobody pushes is off by all of the way */
	{ 0x00be, 1, { 1 } },           /* the wide one */
	{ 0x0053, 1, { 0 } },
	{ 0x0054, 1, { 5 } },
	{ 0x0055, 1, { 0x34 } },
	{ 0x0056, 1, { 3 } },
	{ 0x0057, 1, { 2 } },
	{ B2L_CAM_STEADY_TEST, 1, { 1 } },
};

/* a number with a point (IEEE, the lowest byte first) between a 64th and 128: what an empty or a foreign memory holds is not */
static inline bool
b2l_cam_steady_number(const uint8_t at[4])
{
	const uint32_t power = (uint32_t)(at[3] & 0x7f) << 1 | at[2] >> 7;

	return power >= 127 - 6 && power < 127 + 7;
}

/* what the processor is told before it begins; how many of OUT, 0: the memory says nothing that can be believed */
static inline unsigned
b2l_cam_steady_plan(const uint8_t gains[B2L_CAM_STEADY_BYTES], const uint8_t shifts[B2L_CAM_STEADY_BYTES],
    struct b2l_cam_steady_write out[B2L_CAM_STEADY_WRITES])
{
	static const struct b2l_cam_steady_write rest[] = {
		{ 0x0240, 1, { 1 } },           /* the lens' two poles, and how the gyroscope sits: this phone's device tree */
		{ 0x0241, 1, { 1 } },
		{ 0x0242, 1, { 0x20 } },
		{ 0x00be, 1, { 1 } },           /* only the wide lens is pushed */
		{ B2L_CAM_STEADY_FOCUS, 1, { 0 } },
		{ 0x0039, 1, { 1 } },           /* the focus is taken into account */
		{ 0x0348, 4, { 0x06, 0x81, 0x55, 0x3f } },      /* as far as it goes: 1.25 degrees' worth in place of 1.5 */
		{ 0x03d8, 4, { 0x06, 0x81, 0x55, 0x3f } },
		{ 0x0238, 2, { 1000 & 0xff, 1000 >> 8 } },      /* it comes in, and goes out, by and by */
		{ 0x023a, 2, { 1000 & 0xff, 1000 >> 8 } },
		{ B2L_CAM_STEADY_HOW, 1, { 0 } },
	};
	unsigned n = 0;

	if (!b2l_cam_steady_number(gains) || !b2l_cam_steady_number(gains + 4)) {
		return 0;
	}
	for (unsigned i = 0; i < 2; i++) {
		out[n++] = (struct b2l_cam_steady_write){ (uint16_t)(0x0254 + 4 * i), 4,
		    { gains[4 * i], gains[4 * i + 1], gains[4 * i + 2], gains[4 * i + 3] } };
	}
	if ((shifts[0] & shifts[1] & shifts[2] & shifts[3]) != 0xff) {
		out[n++] = (struct b2l_cam_steady_write){ 0x0442, 2, { shifts[0], shifts[1] } };
		out[n++] = (struct b2l_cam_steady_write){ 0x0444, 2, { shifts[2], shifts[3] } };
		out[n++] = (struct b2l_cam_steady_write){ 0x0440, 1, { 1 } };
	}
	for (unsigned i = 0; i < sizeof(rest) / sizeof(rest[0]); i++) {
		out[n++] = rest[i];
	}
	return n;
}

#endif /* B2L_CAM_STEADY_H */
