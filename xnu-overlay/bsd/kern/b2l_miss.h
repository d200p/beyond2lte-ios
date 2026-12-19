/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * What iOS asks of this kernel and does not get, counted (round 126).
 *
 * iOS 27.2.1 was written for xnu-13432.42.3 with its 304 drivers; this kernel
 * is xnu-12377.121.6 with about twenty of its own. iOS 27's own kernel was
 * read (docs/ios27-real-kernel.md): its drivers offer at least 1788 methods
 * in 92 dispatch tables, and most belong to hardware this phone does not
 * have. Which of them iOS misses here is a matter of what its programs ask
 * for, and until now only four drivers of this tree said what they refused.
 * This table is the same account for every request that passes through XNU's
 * common code:
 *
 *   service    a search for an IOKit service that finds none (the class or
 *              the name searched for)
 *   open       a service that cannot be opened (its class, the type asked,
 *              the error)
 *   method     a method a driver's user client does not have, or refuses the
 *              shape of (the client's class, the selector, the counts)
 *   property   a property read by name that the entry does not have (the
 *              entry's class and the property's name; never a value)
 *   sysctl     a sysctl name that does not exist
 *   syscall    a system call that answers ENOSYS (its number)
 *
 * Each different request has one slot. It is logged the first time, and
 * again at its 10th, 100th, 1000th and 10000th time, with the process that
 * made that request: a boot's log then holds every missing piece once, with
 * the order of magnitude of how often it is asked for. Properties are many
 * (MobileGestalt alone reads hundreds that no entry has): they are said the
 * 1st and the 100th time only. The log is a ring of 16 MB that a boot of an
 * hour fills a quarter of: the properties get 2000 lines of it and the rest
 * 2500, and one line says when either has run out. Names of classes,
 * services, properties and sysctls only: nothing a user owns.
 *
 * No lock: a slot is claimed with one compare-and-swap of its key and counted
 * with one atomic add, so it can be called from any thread context. Two
 * requests whose 64-bit keys collide are counted as one. Properties have
 * three quarters of the table to themselves, so that they cannot crowd the
 * rest out. Tested on the host by tests/test_miss.py.
 */
#ifndef B2L_MISS_H
#define B2L_MISS_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

#define B2L_MISS_SLOTS      4096u
#define B2L_MISS_COMMON     1024u       /* the slots of everything but properties */
#define B2L_MISS_PROBES     24u
#define B2L_MISS_PROPERTY_LINES 2000u
#define B2L_MISS_COMMON_LINES   2500u

struct b2l_miss_slot {
	uint64_t key;
	uint32_t count;
};

static struct b2l_miss_slot b2l_miss_table[B2L_MISS_SLOTS];
static uint32_t b2l_miss_dropped[2], b2l_miss_lines[2];

static inline uint64_t
b2l_miss_mix(uint64_t h, const char *text)
{
	for (unsigned i = 0; text != NULL && text[i] != 0 && i < 128; i++) {
		h = (h ^ (uint8_t)text[i]) * 0x100000001b3ull;
	}
	return (h ^ 0xff) * 0x100000001b3ull;           /* "ab" + "c" is not "a" + "bc" */
}

static inline uint64_t
b2l_miss_key(const char *kind, const char *what, const char *detail, uint64_t a)
{
	uint64_t h = b2l_miss_mix(b2l_miss_mix(b2l_miss_mix(0xcbf29ce484222325ull, kind), what), detail);
	for (unsigned i = 0; i < 8; i++) {
		h = (h ^ (uint8_t)(a >> (8 * i))) * 0x100000001b3ull;
	}
	return h != 0 ? h : 1;                          /* 0 is a free slot */
}

static inline bool
b2l_miss_is_property(const char *kind)
{
	return kind != NULL && kind[0] == 'p';
}

/* How many times this request has been made, this one included; 0 when its
 * part of the table has no room for another request. */
static inline uint32_t
b2l_miss_count(const char *kind, uint64_t key)
{
	const bool property = b2l_miss_is_property(kind);
	const uint32_t first = property ? B2L_MISS_COMMON : 0;
	const uint32_t slots = property ? B2L_MISS_SLOTS - B2L_MISS_COMMON : B2L_MISS_COMMON;
	for (uint32_t probe = 0; probe < B2L_MISS_PROBES; probe++) {
		struct b2l_miss_slot *slot = &b2l_miss_table[first + (uint32_t)((key + probe) % slots)];
		uint64_t held = __atomic_load_n(&slot->key, __ATOMIC_RELAXED);
		if (held == 0 && __atomic_compare_exchange_n(&slot->key, &held, key, false, __ATOMIC_RELAXED,
		    __ATOMIC_RELAXED)) {
			held = key;
		}
		if (held == key) {
			return __atomic_add_fetch(&slot->count, 1, __ATOMIC_RELAXED);
		}
	}
	return 0;
}

/* The times a request is logged: the 1st, 10th, 100th, 1000th and 10000th;
 * a property the 1st and the 100th. */
static inline bool
b2l_miss_said(bool property, uint32_t count)
{
	return count == 1 || count == 100 || (!property && (count == 10 || count == 1000 || count == 10000));
}

/* true: the caller logs this request, *count times so far. *dropped is set
 * the first time a part of the table has no slot, or the log no line, for
 * another one (the caller says so once). */
static inline bool
b2l_miss_note(const char *kind, const char *what, const char *detail, uint64_t a, uint32_t *count, bool *dropped)
{
	const bool property = b2l_miss_is_property(kind);
	*dropped = false;
	*count = b2l_miss_count(kind, b2l_miss_key(kind, what, detail, a));
	if (*count != 0 && !b2l_miss_said(property, *count)) {
		return false;
	}
	if (*count == 0 || __atomic_add_fetch(&b2l_miss_lines[property], 1, __ATOMIC_RELAXED) >
	    (property ? B2L_MISS_PROPERTY_LINES : B2L_MISS_COMMON_LINES)) {
		*dropped = __atomic_fetch_add(&b2l_miss_dropped[property], 1, __ATOMIC_RELAXED) == 0;
		return false;
	}
	return true;
}

#endif
