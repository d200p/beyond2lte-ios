/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * S10 port, round 144: a mark on the disk around the first use of something
 * that could not be tried on the phone before the build, as the sensor hub's
 * (b2l_shub.c) and the video block's (mfc/b2l_mfc_mark.h), for any path.
 *
 * b2l_try_begin() says whether this kernel may go ahead: no when it began twice
 * before and never came to b2l_try_end(). Another build tries again. Both write
 * to the disk: from a thread of one's own, never with a lock held.
 */
#ifndef B2L_TRY_H
#define B2L_TRY_H
#include <stdbool.h>

#define B2L_TRY_FIRST   'S'
#define B2L_TRY_SECOND  'T'
#define B2L_TRY_DONE    'D'
#define B2L_TRY_AGAIN   'A'     /* round 177: it ended without what it was for: as if it had never begun */
#define B2L_TRY_REFUSED 'N'     /* round 175: it ended, and the answer was no: not tried again by this kernel */

/* From what this kernel left ('\0' nothing) to what it writes now; '\0': it stops. */
static inline char
b2l_try_next(char left)
{
	return left == B2L_TRY_SECOND || left == B2L_TRY_REFUSED ? '\0' : left == B2L_TRY_FIRST ? B2L_TRY_SECOND : B2L_TRY_FIRST;
}

bool b2l_try_begin(const char *path);
void b2l_try_end(const char *path);
/* Round 175: the end of a try whose answer is no, for every later start of this kernel too. Until here such a one was written down as done,
 * and the next start put it in force at once: a display that had not come back would have gone the same way after every start (boot 189). */
void b2l_try_refuse(const char *path);
void b2l_try_forget(const char *path);
/* Round 151: has this very kernel come to the end of that try, in a start before this one or in this one? Reads the disk. */
bool b2l_try_done(const char *path);
/* Round 171: has any kernel, this one or the last that was tried here? Then this one still has its own b2l_try_begin() before it. */
bool b2l_try_known(const char *path);
/* Round 179: a note of any text, by the same way: on the disk itself when it says true; and read again, all of it or false. */
bool b2l_try_keep(const char *path, char *text, unsigned bytes);
bool b2l_try_kept(const char *path, char *text, unsigned bytes);
#endif
