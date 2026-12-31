/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * iOS's own pictures on the panel, without a copy (round 176). The controller reads them from the surface that iOS drew them into and makes
 * them as large as the panel by itself (b2l_scaler.h). In b2l_flip.h's queue such a page is a buffer as the others, with a number from
 * B2L_FLIP_BUFFERS on.
 *
 * What is different: a page is iOS's, and it draws into it again. It has three and goes round them. Before it takes one it asks, with
 * SwapWait and the number of the picture that came after the one in it, whether that one is on the panel; "busy" makes it leave out a
 * refresh. Until now the answer was yes as soon as the copy was made. Now it is the truth: no while the controller still reads, or is
 * going to read, a page with an older picture than the one asked about (b2l_pages_older).
 *
 * And when: tests/test_scaler.py tried the rules against a window server with three pages, seven loads and five clocks. Only with nothing
 * waiting: one late picture, and all after it wait and are copied. With one waiting: all go, and with the GPU near its limit more pictures
 * are seen than with the copies, whose time it saves.
 *
 * Round 177: how long iOS waits for its answer. Two milliseconds, and an iOS that asked late in the refresh was told "busy" and lost its
 * turn; the eight pictures copied after that were two thirds of all on the phone (boot 192). Now it waits for the refresh that sets its page
 * free (b2l_pages_patience), and nothing is copied for it. Only when two pictures have waited in front of the panel for some time, which
 * is a clock of iOS's that runs a little before the panel's, is one question answered soon: the refresh that iOS then leaves out is one
 * nobody misses, for a picture more than the panel can show is there. No registers and no locks here.
 */
#ifndef B2L_PAGES_H
#define B2L_PAGES_H

#include "b2l_flip.h"

#define B2L_PAGES_BRIEF 2       /* milliseconds iOS waits when a picture more than enough is there */
#define B2L_PAGES_REFRESH 17    /* else: a refresh */
#define B2L_PAGES_FULL 12       /* so many questions in a row that found two waiting */
#define B2L_PAGES_STUCK 200     /* "busy" so many times in a row, two seconds at least: the controller shows nothing any more */
#define B2L_PAGES (B2L_FLIP_ALL - B2L_FLIP_BUFFERS)     /* shown, waiting, queued, and the one that comes */

struct b2l_page {
	void    *surface;       /* held; NULL: none */
	uint32_t base, swap;
};

struct b2l_pages {
	struct b2l_page of[B2L_PAGES];
	uint32_t full, refused;         /* questions in a row that found two waiting; "busy" in a row */
	uint64_t shown, copied, broken, busy, late;     /* pictures shown so, copied because two waited, not in one piece; answers */
};

static inline bool
b2l_pages_used(const struct b2l_flip *f, unsigned page)
{
	const int number = (int)(B2L_FLIP_BUFFERS + page);

	return f->on && ((int)f->shown == number || f->waiting == number || f->next == number);
}

static inline bool
b2l_pages_any(const struct b2l_flip *f)
{
	return f->on && (f->shown >= B2L_FLIP_BUFFERS || f->waiting >= B2L_FLIP_BUFFERS || f->next >= B2L_FLIP_BUFFERS);
}

/* (b2l_flip_settle() first) May this picture go as it is? With one waiting before it, still: then two pages are taken and the third is
 * free after the next refresh, as with Apple's own. Not with two before it. */
static inline bool
b2l_pages_may(const struct b2l_flip *f)
{
	return f->on && f->next < 0;
}

/* (b2l_flip_settle() first) iOS asks for a page: how many milliseconds may its answer take? */
static inline unsigned
b2l_pages_patience(struct b2l_pages *p, const struct b2l_flip *f)
{
	p->full = f->on && f->next >= 0 ? p->full + 1 : 0;
	if (p->full <= B2L_PAGES_FULL) {
		return B2L_PAGES_REFRESH;
	}
	p->full = 0;
	return B2L_PAGES_BRIEF;
}

/* Where to note this surface: where it is already, else a place that nothing uses. There is always one. */
static inline unsigned
b2l_pages_place(const struct b2l_pages *p, const struct b2l_flip *f, const void *surface)
{
	unsigned free = 0;

	for (unsigned i = 0; i < B2L_PAGES; i++) {
		if (p->of[i].surface == surface) {
			return i;
		}
		if (!b2l_pages_used(f, i)) {
			free = i;
		}
	}
	return free;
}

/* Is there a page with an older picture than `swap' that the controller reads or is going to? (`swap' as SwapBegin counts them.) */
static inline bool
b2l_pages_older(const struct b2l_pages *p, const struct b2l_flip *f, uint32_t swap)
{
	for (unsigned i = 0; i < B2L_PAGES; i++) {
		if (b2l_pages_used(f, i) && (int32_t)(p->of[i].swap - swap) < 0) {
			return true;
		}
	}
	return false;
}

#endif /* B2L_PAGES_H */
