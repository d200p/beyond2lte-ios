/*
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * S10 port: which program is told the model's product id, and when it no longer is. No kernel calls here:
 * tests/test_product_id.py runs it on a computer; B2LSound.cpp's b2l_product_id_for() is the caller.
 *
 * MobileGestalt finds the product type by /product product-id. A program that does not get it is on no product at
 * all: "is this one of these devices" is no for every device. Two programs need the answer:
 *
 *   audiomxd    its VirtualAudio picks the routes by it (docs/audio-bringup.md);
 *   locationd   its table of what a model can do is by product. With no product the table's row is the first one,
 *               all zero, and the phone "supports" neither Wi-Fi nor any other source: locationd runs, its sources of a
 *               position ask for no scan and it never has one (docs/location.md; boot 150's log: "@ClxWifi,
 *               supported, 0").
 *
 * backboardd must never have it: it ends there (ios-b1lte's build 0275).
 *
 * locationd gets a guard the audio daemon never needed: with a model it does work it never did on this phone. If it
 * starts over and over soon after it was told, it is told no more for this boot, and is again what it was before.
 */
#ifndef B2L_PRODUCT_ID_H
#define B2L_PRODUCT_ID_H

#define B2L_PRODUCT_ID_AUDIO            1u
#define B2L_PRODUCT_ID_LOCATION         2u
#define B2L_PRODUCT_ID_DEFAULT          (B2L_PRODUCT_ID_AUDIO | B2L_PRODUCT_ID_LOCATION)

#define B2L_PRODUCT_ID_QUICK_S          90u     /* a start this soon after the one before is a quick one */
#define B2L_PRODUCT_ID_QUICK_MOST       5u      /* so many in a row: told no more */

struct b2l_product_id_guard {
	int pid;                        /* the locationd told last */
	unsigned quick;                 /* quick starts in a row */
	unsigned starts;                /* processes told, all of this boot */
	unsigned long long told_at;     /* seconds of uptime at the last start */
	int off;
};

/* The bit of a program's name (as the kernel has it, cut to its own length), 0 for everybody else. */
static inline unsigned
b2l_product_id_who(const char *name)
{
	static const char *const names[2] = { "audiomxd", "locationd" };

	for (unsigned i = 0; i < 2; i++) {
		unsigned n = 0;
		while (names[i][n] != 0 && names[i][n] == name[n]) {
			n++;
		}
		if (names[i][n] == 0 && name[n] == 0) {
			return 1u << i;
		}
	}
	return 0;
}

/* locationd asks: 1 it is told, 0 it is not any more. One process asks many times and counts once. */
static inline int
b2l_product_id_tell(struct b2l_product_id_guard *g, int pid, unsigned long long now_s)
{
	if (g->off) {
		return 0;
	}
	if (pid == g->pid) {
		return 1;
	}
	if (g->starts != 0 && now_s - g->told_at < B2L_PRODUCT_ID_QUICK_S) {
		g->quick++;
	} else {
		g->quick = 0;
	}
	if (g->quick >= B2L_PRODUCT_ID_QUICK_MOST) {
		g->off = 1;
		return 0;
	}
	g->pid = pid;
	g->told_at = now_s;
	g->starts++;
	return 1;
}

#endif /* B2L_PRODUCT_ID_H */
