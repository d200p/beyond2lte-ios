/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * Round 143: what IOSurfaceSharedEvent is made of, apart from IOKit, so that a
 * host test can run it (tests/test_surface_event.py). An event is a number that
 * goes up: whoever holds its port reads it straight from memory, raises it,
 * waits for a value or leaves word to be told when it gets there. The caller
 * holds one lock around all of this.
 */
#ifndef B2L_SURFACE_EVENT_H
#define B2L_SURFACE_EVENT_H

#ifndef B2L_EVENT_SLOTS                 /* the values one shared page holds (16 KB of 8 bytes each) */
#define B2L_EVENT_SLOTS 2048u
#endif
#define B2L_EVENT_ROLLBACK 1u           /* option: the value may go down as well */
#define B2L_EVENT_NONE UINT32_MAX

struct b2l_event_slots {
	uint64_t used[B2L_EVENT_SLOTS / 64];
};

/* The first free slot, now used; B2L_EVENT_NONE when the page is full. */
static inline uint32_t
b2l_event_slot_take(struct b2l_event_slots *s)
{
	for (uint32_t i = 0; i < B2L_EVENT_SLOTS / 64; i++) {
		if (~s->used[i] != 0) {
			const uint32_t bit = (uint32_t)__builtin_ctzll(~s->used[i]);
			s->used[i] |= 1ull << bit;
			return i * 64 + bit;
		}
	}
	return B2L_EVENT_NONE;
}

static inline void
b2l_event_slot_give(struct b2l_event_slots *s, uint32_t slot)
{
	if (slot < B2L_EVENT_SLOTS) {
		s->used[slot / 64] &= ~(1ull << (slot % 64));
	}
}

/* Whether signalling VALUE changes an event that is at NOW. */
static inline int
b2l_event_moves(uint64_t now, uint64_t value, uint64_t options)
{
	return value > now || (value < now && (options & B2L_EVENT_ROLLBACK) != 0);
}

/* How long to wait, in nanoseconds; 0 for as long as it takes. */
static inline uint64_t
b2l_event_wait_ns(uint64_t ms)
{
	return ms > UINT64_MAX / 4000000ull ? 0 : ms * 1000000ull;
}

/* Someone to be told: LISTENER when EVENT reaches VALUE, with the two things the program gave to tell them apart. */
struct b2l_event_note {
	struct b2l_event_note *next;
	const void *event;
	void *listener;
	uint64_t value, object, block;
};

/* At the end: they are told in the order they asked. */
static inline void
b2l_event_note_add(struct b2l_event_note **list, struct b2l_event_note *note)
{
	note->next = NULL;
	while (*list != NULL) {
		list = &(*list)->next;
	}
	*list = note;
}

/* The first one EVENT, which is at VALUE now, has reached, off the list; NULL when there is none. */
static inline struct b2l_event_note *
b2l_event_note_due(struct b2l_event_note **list, const void *event, uint64_t value)
{
	for (; *list != NULL; list = &(*list)->next) {
		struct b2l_event_note *note = *list;
		if (note->event == event && note->value <= value) {
			*list = note->next;
			return note;
		}
	}
	return NULL;
}

/* The first one of LISTENER, or of EVENT, off the list; NULL when there is none. */
static inline struct b2l_event_note *
b2l_event_note_of(struct b2l_event_note **list, const void *listener, const void *event)
{
	for (; *list != NULL; list = &(*list)->next) {
		struct b2l_event_note *note = *list;
		if ((listener != NULL && note->listener == listener) || (event != NULL && note->event == event)) {
			*list = note->next;
			return note;
		}
	}
	return NULL;
}

#endif
