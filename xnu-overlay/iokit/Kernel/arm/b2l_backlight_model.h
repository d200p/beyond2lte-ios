/* SPDX-License-Identifier: BSD-2-Clause
 * Round 115: from iOS's brightness to the S10's panel, as plain arithmetic
 * (tests/test_backlight_model.py).
 *
 * The panel (S6E3HA9) is dimmed with its AOR, "AMOLED off ratio": how many of a
 * frame's 3064 lines stay dark (DCS B1, two bytes, latched by F7 03, both behind
 * the level-2 key). Values and method: malthiscode/ios-b1lte, BSD-2-Clause, its
 * drivers/display/B2LPanel.h (builds B1L-0371 to 0373, checked by its owner on an
 * S10 over the whole slider), from the facts in Samsung's exynos9820 kernel
 * (panel/s6e3ha9, beyond1 a3 s0). Only the normal range is used: 0x0014 is the
 * brightest level outside high-brightness mode, 0x0bc9 the darkest one, which is
 * not black. The gamma stays the boot loader's, so nits are not calibrated.
 */
#ifndef _B2L_BACKLIGHT_MODEL_H
#define _B2L_BACKLIGHT_MODEL_H
#include <stdbool.h>
#include <stdint.h>

#define B2L_AOR_BRIGHTEST       0x0014u
#define B2L_AOR_DARKEST         0x0bc9u
#define B2L_BL_TABLE_STEPS      101u

static inline int
b2l_aor_allowed(uint32_t aor)
{
	return aor >= B2L_AOR_BRIGHTEST && aor <= B2L_AOR_DARKEST;
}

/*
 * The panel's own guard (round 148): ACL, the automatic current limit. When more
 * than half of the light the whole panel could give is asked for, over the mean
 * of the last 32 pictures, the panel takes up to 15 % off. Less current, heat and
 * wear on white pages; nothing changes on dark ones. Samsung's driver has it on
 * for every brightness below its high range with these very values (facts from
 * LineageOS's beyond1lte kernel, adaptive_control 5, which this phone's recovery
 * shows too); this port sent neither. Until round 171 the 15 % stood one byte too
 * early and "how much" was nought, the stock driver's word for off: the boot
 * loader's 00 55 40 ff 26 48 in the logs says where each belongs.
 */
#define B2L_ACL_BYTES   6
#define B2L_ACL_ON      0x02
#define B2L_ACL_OFF     0x00
static const uint8_t b2l_acl_control[1 + B2L_ACL_BYTES] = {
	0xb4, 0x00,
	0x55,                   /* the mean of 32 pictures */
	0x40, 0xff,             /* from half on */
	0x26,
	0x50,                   /* 15 % at most */
};

/* what the panel says of it, after: the same six bytes */
static inline bool
b2l_acl_reads_back(const uint8_t *bytes, unsigned count)
{
	for (unsigned i = 0; i < B2L_ACL_BYTES; i++) {
		if (count != B2L_ACL_BYTES || bytes[i] != b2l_acl_control[1 + i]) {
			return false;
		}
	}
	return true;
}

/* Nits (16.16) and the AOR for them: 1 to 1060 nits, what iOS asks for, on a log
 * scale over the lit lines (47 to 3044). In between, straight lines. */
static const uint32_t b2l_bl_nits[64] = {
	65536u, 73198u, 81756u, 91315u, 101991u, 113916u, 127234u, 142110u,
	158725u, 177283u, 198010u, 221161u, 247018u, 275899u, 308156u, 344184u,
	384425u, 429371u, 479571u, 535641u, 598266u, 668213u, 746339u, 833598u,
	931059u, 1039916u, 1161499u, 1297298u, 1448973u, 1618382u, 1807598u, 2018936u,
	2254983u, 2518628u, 2813097u, 3141994u, 3509346u, 3919646u, 4377918u, 4889769u,
	5461464u, 6099999u, 6813190u, 7609765u, 8499472u, 9493201u, 10603114u, 11842793u,
	13227412u, 14773915u, 16501231u, 18430498u, 20585328u, 22992093u, 25680250u, 28682696u,
	32036178u, 35781738u, 39965215u, 44637810u, 49856709u, 55685784u, 62196374u, 69468160u
};
static const uint16_t b2l_bl_aor[64] = {
	3017, 3014, 3010, 3007, 3003, 2999, 2994, 2989, 2984, 2979, 2973, 2967, 2960, 2953, 2945, 2937,
	2928, 2919, 2909, 2899, 2887, 2875, 2862, 2849, 2834, 2818, 2801, 2783, 2764, 2743, 2722, 2698,
	2673, 2646, 2618, 2587, 2554, 2520, 2482, 2443, 2400, 2355, 2306, 2254, 2199, 2139, 2076, 2009,
	1936, 1859, 1777, 1689, 1594, 1494, 1386, 1272, 1149, 1018, 878, 728, 568, 398, 215, 20
};

static inline uint32_t
b2l_aor_for_nits(uint32_t nits16)
{
	if (nits16 <= b2l_bl_nits[0]) {
		return b2l_bl_aor[0];
	}
	for (unsigned i = 1; i < 64; i++) {
		if (nits16 <= b2l_bl_nits[i]) {
			const uint32_t low = b2l_bl_nits[i - 1], high = b2l_bl_nits[i];
			const uint32_t dark = b2l_bl_aor[i - 1], bright = b2l_bl_aor[i];
			const uint32_t aor = dark - (uint32_t)((uint64_t)(dark - bright) * (nits16 - low) / (high - low));
			return aor < B2L_AOR_BRIGHTEST ? B2L_AOR_BRIGHTEST : aor > B2L_AOR_DARKEST ? B2L_AOR_DARKEST : aor;
		}
	}
	return b2l_bl_aor[63];
}

/* One step of a fade: a quarter of what is left, one line at least. */
static inline uint32_t
b2l_aor_fade(uint32_t now, uint32_t target)
{
	const uint32_t left = now > target ? now - target : target - now;
	const uint32_t step = left / 4 ? left / 4 : left != 0;
	return now > target ? now - step : now + step;
}

/*
 * Round 171: what the sensor hub is told of the panel, for the light sensor sits under it and sees it (Samsung's PANEL_INFORMATION):
 * the backlight's number, a hundred for each of its 255 steps, and how much of a picture's time the panel is dark, in 1/10000. The
 * steps' nits are those of Samsung's table for this panel; here the gamma always is the brightest one's, 420 nits, so what the panel
 * gives is 420 less its dark part, and the step told is the one that gives as much.
 */
static const uint16_t b2l_bl_steps[][2] = {     /* step, nits */
	{ 0, 2 }, { 7, 3 }, { 14, 4 }, { 21, 5 }, { 28, 6 }, { 35, 7 }, { 36, 8 }, { 38, 9 }, { 40, 10 }, { 42, 11 }, { 44, 12 }, { 46, 13 },
	{ 48, 14 }, { 50, 15 }, { 52, 16 }, { 54, 17 }, { 56, 19 }, { 57, 20 }, { 59, 21 }, { 61, 22 }, { 63, 24 }, { 65, 25 }, { 67, 27 }, { 69, 29 },
	{ 70, 30 }, { 72, 32 }, { 74, 34 }, { 76, 37 }, { 78, 39 }, { 80, 41 }, { 82, 44 }, { 84, 47 }, { 86, 50 }, { 88, 53 }, { 90, 56 }, { 92, 60 },
	{ 94, 64 }, { 96, 68 }, { 98, 72 }, { 100, 77 }, { 102, 82 }, { 104, 87 }, { 106, 93 }, { 108, 98 }, { 110, 105 }, { 112, 111 }, { 114, 119 }, { 116, 126 },
	{ 118, 134 }, { 120, 143 }, { 122, 152 }, { 124, 162 }, { 126, 172 }, { 128, 183 }, { 135, 195 }, { 142, 207 }, { 149, 220 }, { 157, 234 }, { 165, 249 }, { 174, 265 },
	{ 183, 282 }, { 193, 300 }, { 201, 316 }, { 210, 333 }, { 219, 350 }, { 223, 357 }, { 227, 365 }, { 230, 372 }, { 234, 380 }, { 238, 387 }, { 242, 395 }, { 246, 403 },
	{ 250, 412 }, { 255, 420 }
};
#define B2L_BL_STEPS (sizeof(b2l_bl_steps) / sizeof(b2l_bl_steps[0]))
#define B2L_BL_LINES 3064u
static inline void
b2l_panel_told(uint32_t aor, uint32_t *brightness, uint32_t *dark)
{
	const uint32_t off = aor < B2L_AOR_BRIGHTEST ? B2L_AOR_BRIGHTEST : aor > B2L_AOR_DARKEST ? B2L_AOR_DARKEST : aor;
	const uint32_t centi = 42000u * (B2L_BL_LINES - off) / (B2L_BL_LINES - B2L_AOR_BRIGHTEST);     /* nits, a hundredth */

	*dark = (off * 100000u / B2L_BL_LINES + 5) / 10;
	*brightness = 100u * b2l_bl_steps[B2L_BL_STEPS - 1][0];
	for (unsigned i = 1; i < B2L_BL_STEPS; i++) {
		const uint32_t low = 100u * b2l_bl_steps[i - 1][1], high = 100u * b2l_bl_steps[i][1];

		if (centi <= high) {
			*brightness = 100u * b2l_bl_steps[i - 1][0] +
			    (centi <= low ? 0 : 100u * (b2l_bl_steps[i][0] - b2l_bl_steps[i - 1][0]) * (centi - low) / (high - low));
			return;
		}
	}
}

/*
 * And the panel's own count of the picture's light, "COPR", that the hub reads over a wire of its own: on, one weight for each colour,
 * six areas of the glass, the last two the spot over the light sensor. Samsung's driver sends this after every start of the panel.
 */
static const uint8_t b2l_panel_count[] = {
	0xe1, 0x05, 0x3f, 0x3f, 0, 0, 0, 0, 0, 0, 0x00, 0x03, 0x3f,
	0x00, 0x00, 0x00, 0x00, 0x05, 0x9f, 0x00, 0x5f,         /* from x, y to x, y */
	0x00, 0x00, 0x00, 0x60, 0x05, 0x9f, 0x00, 0xc4,
	0x00, 0x00, 0x00, 0xc5, 0x05, 0x9f, 0x0a, 0xcf,
	0x00, 0x00, 0x0a, 0xd0, 0x05, 0x9f, 0x0b, 0x8f,
	0x04, 0x24, 0x00, 0xa9, 0x04, 0x4b, 0x00, 0xcb,
	0x04, 0x24, 0x00, 0xa9, 0x04, 0x4b, 0x00, 0xcb
};

/*
 * CoreBrightness turns the slider (0 to 100 %) into nits with a table of 101
 * values, 16.16, published as backlight-marketing-table. A curve of our own with
 * the range of the calibration published beside it, 1 to 2175 nits:
 * 1 + 8 x + 2166 x^4, x = percent / 100. Integers only.
 */
static inline uint32_t
b2l_bl_slider_nits(uint32_t percent)
{
	const uint64_t p = percent > 100 ? 100 : percent;
	return (uint32_t)(65536 + 65536 * 8 * p / 100 + 65536 * 2166 * (p * p * p * p) / 100000000);
}
#endif
