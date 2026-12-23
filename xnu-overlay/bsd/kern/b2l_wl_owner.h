// SPDX-License-Identifier: BSD-2-Clause
/*
 * Who owns a workloop, with iOS 27's provisional owners (docs/ios27-port.md, boot 123).
 *
 * From iOS 27 a dispatch_sync() that waits on an inner queue tells the workloop underneath which thread holds
 * that inner queue, with a kevent that is a SYNC_WAKE for that thread's knote plus bit 9. The kernel of iOS 26
 * does not know the bit. To it the kevent was an ordinary one: a thread that was itself waiting there was woken
 * before its turn, and its block, on its stack, was run after it had gone (locationd, eight times in boot 122);
 * otherwise the named thread became a full owner, which keeps every other thread from serving the workloop
 * until it gives it up, and it never does because it does not know (locationd and then Maps, boot 123).
 *
 * The rules, as iOS 27's kernel applies them:
 *  - a provisional owner is taken only by a workloop that has neither an owner nor a servicer;
 *  - an ordinary thread request without NOTE_WL_DISCOVER_OWNER puts an end to it: the queue below is free;
 *  - an ordinary NOTE_WL_DISCOVER_OWNER that finds the same thread makes it an owner like any other;
 *  - the knote of the kevent is never attached, touched or waited for.
 *
 * They are looked at only by a kevent that has something to do: one that changes no owner, asks for no thread
 * and wakes nobody leaves filt_wlupdate() before them, in iOS 27's kernel too (its code was read for this). So
 * an ordinary NOTE_WL_DISCOVER_OWNER alone, for the thread that is already the provisional owner, leaves it so.
 */
#ifndef B2L_WL_OWNER_H
#define B2L_WL_OWNER_H

static inline bool
b2l_wl_provisional_useful(const void *owner, const void *servicer, const void *named)
{
	return owner == NULL && servicer == NULL && named != NULL;
}

static inline bool
b2l_wl_provisional_ends(uint32_t fflags, bool provisional)
{
	return provisional && (fflags & (NOTE_WL_THREAD_REQUEST | NOTE_WL_DISCOVER_OWNER)) == NOTE_WL_THREAD_REQUEST;
}

static inline bool
b2l_wl_provisional_after(uint32_t fflags, bool provisional, const void *old_owner, const void *new_owner)
{
	if (new_owner == NULL) {
		return false;
	}
	if (old_owner != new_owner) {
		return (fflags & NOTE_WL_PROVISIONAL_OWNER) != 0;
	}
	return provisional &&
	       (fflags & (NOTE_WL_DISCOVER_OWNER | NOTE_WL_PROVISIONAL_OWNER)) != NOTE_WL_DISCOVER_OWNER;
}

#endif /* B2L_WL_OWNER_H */
