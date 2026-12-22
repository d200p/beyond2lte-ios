/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * Which of the panel's buffers the next picture is drawn into (round 139).
 *
 * Until now every picture was drawn into the one buffer the display controller
 * reads, whenever iOS had it ready: when the drawing met the reading, the panel
 * showed the top of one picture and the bottom of the other. With three buffers
 * a picture is drawn where the controller is not reading and then shown whole.
 *
 * The controller takes the address asked for at its next refresh, and its
 * request register reads empty from then on (`taken`). So at any time one
 * buffer is shown, at most one waits for its refresh, and at least one of three
 * is neither: nobody ever waits. A picture that is ready while another still
 * waits takes its place, and the one replaced is never seen; `unseen` counts
 * them, two pictures inside one refresh. (A refresh that begins between the
 * look at the register and the next request, some 100 ns, is not noticed; a
 * third picture inside that same refresh would then be drawn into what is read.)
 *
 * Buffer 0 is the boot loader's, the one the CPU's paths, the console and a
 * panic write to. No registers here: tests/test_flip.py runs it on the host
 * against a model of the controller.
 */
#ifndef B2L_FLIP_H
#define B2L_FLIP_H

#include <stdbool.h>
#include <stdint.h>

#define B2L_FLIP_BUFFERS 3
/* So many requests in a row found untaken after two refreshes: the controller does not take them. */
#define B2L_FLIP_STUCK 8

struct b2l_flip {
	bool     on;
	unsigned shown;         /* what the controller reads */
	int      waiting;       /* asked for and not taken yet; -1: none */
	unsigned untaken;       /* requests in a row that were not taken in time */
	uint64_t shows, unseen;
};

static inline void
b2l_flip_start(struct b2l_flip *f, bool on)
{
	f->on = on;
	f->shown = 0;
	f->waiting = -1;
	f->untaken = 0;
	f->shows = f->unseen = 0;
}

/* `taken`: the request register is empty. `late`: the last request is more than two refreshes old and nothing keeps
 * the controller from taking it. False: it never will, and flipping has to end. */
static inline bool
b2l_flip_look(struct b2l_flip *f, bool taken, bool late)
{
	if (f->waiting < 0) {
		return true;
	}
	if (taken) {
		f->shown = (unsigned)f->waiting;
		f->waiting = -1;
		f->untaken = 0;
	} else if (late) {
		f->untaken++;
	}
	return f->untaken < B2L_FLIP_STUCK;
}

/* A buffer that is neither shown nor waiting. */
static inline unsigned
b2l_flip_free(const struct b2l_flip *f)
{
	unsigned b = f->on ? (f->shown + 1) % B2L_FLIP_BUFFERS : 0;

	if (f->on && (int)b == f->waiting) {
		b = (b + 1) % B2L_FLIP_BUFFERS;
	}
	return b;
}

/* Right before the controller is asked for `buffer`; `taken` as above, for the request before it. */
static inline void
b2l_flip_ask(struct b2l_flip *f, unsigned buffer, bool taken)
{
	if (f->waiting >= 0) {
		if (taken) {
			f->shown = (unsigned)f->waiting;
			f->untaken = 0;
		} else {
			f->unseen++;
		}
	}
	f->waiting = (int)buffer;
	f->shows++;
}

/* Is `buffer` what the panel shows, now or from the next refresh on? */
static inline bool
b2l_flip_shows(const struct b2l_flip *f, unsigned buffer)
{
	return f->waiting >= 0 ? f->waiting == (int)buffer : f->shown == buffer;
}

#endif
