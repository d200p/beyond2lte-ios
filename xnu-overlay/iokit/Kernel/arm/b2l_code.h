/* SPDX-License-Identifier: BSD-2-Clause
 * The phone's unlock code: whether there is one, whether it is asked for, the wrong ones and their delays, and the keys of
 * the keychain's protection classes that it guards (docs/passcode.md). B2LKeyStore.cpp has the disk, the clock and the
 * locks; tests/test_code_engine.py has others and cuts the power at every write.
 *
 * What is kept is one record of 1 KB in either of two places of a file, written in turn, each with a number that
 * grows and a SHA-256: a write that is cut short leaves the other. No file, no code: the phone is as it was before this.
 *
 *   the code -- Argon2id (salt, the chip's number) --> a key that wraps seven random keys, one for each class
 *   a number in the record and the chip's -- HKDF --> a key that wraps those of them that need no code
 *
 * Whoever reads the phone's storage and knows the chip's number can try codes elsewhere, one Argon2id each: a code of six
 * figures falls, a long one with letters does not. There is no Secure Enclave here that would stand in the way.
 */
#ifndef B2L_CODE_H
#define B2L_CODE_H
#include "b2l_code_crypto.h"
#include "b2l_code_board.h"

#define B2L_CODE_LONGEST        256u            /* bytes of a code */
#ifndef B2L_CODE_KIB                            /* (the tests have less: they enter thousands) */
#define B2L_CODE_KIB            (32u * 1024u)   /* Argon2id's memory and passes for a new code; each record has its own */
#define B2L_CODE_PASSES         4u
#endif
#define B2L_CODE_KIB_MOST       (128u * 1024u)
#define B2L_CODE_PASSES_MOST    16u
#define B2L_CODE_MOST           10u             /* as many as iOS allows, unless it asked for another number: b2l_code_look() */
#define B2L_CODE_COMING         120u            /* seconds a change that was prepared may still be put in force */
#define B2L_CODE_HELD_MOST      600u            /* and that a lock may be held up */

/* The keychain's classes (Security's SecKeybagSupport.h): when unlocked, after the first unlock, always; the same three for
 * this phone only; and, this phone only, when there is a code. */
#define B2L_CLASS_FIRST         6u
#define B2L_CLASS_LAST          12u
#define B2L_CLASSES             (B2L_CLASS_LAST - B2L_CLASS_FIRST + 1)

static inline bool b2l_class_always(uint32_t c) { return c == 8 || c == 11; }
static inline bool b2l_class_first(uint32_t c) { return c == 7 || c == 10; }

enum b2l_code_answer {
	B2L_CODE_DONE,
	B2L_CODE_WRONG,         /* not the code; or locked, and it takes the code first */
	B2L_CODE_WAIT,          /* too many wrong ones: not looked at, and not counted */
	B2L_CODE_NO_MEMORY,     /* not looked at, and not counted */
	B2L_CODE_DISK,          /* a change that could not be written: as it was before */
	B2L_CODE_BAD            /* no such thing asked */
};

/* where things stand, as told */
struct b2l_code_look {
	bool     code, locked, since_start;     /* there is one; asked for; it was entered since the start */
	uint32_t wrong, wait;                   /* wrong ones in a row; seconds until the next is looked at */
	uint32_t grace, most;                   /* what Settings asked to be kept: b2l_code_keep() */
};

struct b2l_code_record {
	uint8_t  magic[8];
	uint32_t version, flags;
	uint64_t number;                        /* the higher of two is the newer */
	uint32_t kib, passes, lanes;
	uint32_t wrong;                         /* in a row, the one that is being looked at counted */
	uint32_t grace, most;
	uint32_t keys[B2L_CLASSES];             /* the number of each class's key: another one for another key */
	uint8_t  salt[32], local[32];           /* the code's; the number for what needs no code */
	uint8_t  chip[8];                       /* what of the chip's number tells another phone */
	uint8_t  guarded[B2L_CLASSES][40];      /* with the code */
	uint8_t  open[B2L_CLASSES][40];         /* without: those of "always", all of them while there is no code */
	uint8_t  rest[284];
	uint8_t  sum[32];
};
#define B2L_CODE_SET            1u              /* flags: there is a code */
#define B2L_CODE_CHIP           2u              /* it needs the chip's number */

struct b2l_code {
	const struct b2l_code_board *board;
	struct b2l_code_record now;     /* the newest one on the disk, or none */
	bool     there;                 /* now is one */
	bool     unread;                /* the file is there and the disk does not give it: no new one on top of it */
	unsigned next;                  /* where the next goes */
	bool     locked, since_start;
	bool     have[B2L_CLASSES];
	uint8_t  key[B2L_CLASSES][32];
	uint64_t wait_until;
	/* a change that iOS has prepared and not put in force (b2l_code_prepare) */
	bool     coming;
	uint32_t coming_handle;
	uint64_t coming_until;
	struct b2l_code_record then;
	uint8_t  then_key[B2L_CLASSES][32];
	/* who asked that the keys stay for a while should it be locked, and until when they may: b2l_code_hold() */
	uint32_t held;
	uint64_t held_until;
	bool     closing;               /* locked, and the keys that go with it are still here for them */
	bool     said_disk;
	bool     told_first;            /* keybagd has told of the first unlock: its own note */
	_Alignas(8) uint8_t page[B2L_CODE_PLACE];       /* under turn; read as a record */
};

static const uint8_t b2l_code_magic[8] = { 'B', '2', 'L', '-', 'C', 'O', 'D', 'E' };

_Static_assert(sizeof(struct b2l_code_record) == 1024, "no hole in it");

/* Seconds to wait after so many wrong ones in a row; Apple's Platform Security guide has them. Never longer, never for good. */
static inline uint32_t
b2l_code_delay(uint32_t wrong)
{
	return wrong < 5 ? 0 : wrong == 5 ? 60 : wrong == 6 ? 300 : wrong <= 8 ? 900 : 3600;
}

static void
b2l_code_sum(const struct b2l_code_record *r, uint8_t out[32])
{
	struct b2l_sha256 c;

	b2l_sha256_begin(&c);
	b2l_sha256_add(&c, r, offsetof(struct b2l_code_record, sum));
	b2l_sha256_end(&c, out);
}

static bool
b2l_code_whole(const struct b2l_code_record *r)
{
	uint8_t sum[32];

	b2l_code_sum(r, sum);
	return b2l_same(sum, r->sum, 32) && b2l_same(r->magic, b2l_code_magic, 8) && r->version == 1 &&
	       r->kib >= 8 && r->kib <= B2L_CODE_KIB_MOST && r->kib % 4 == 0 && r->passes != 0 && r->passes <= B2L_CODE_PASSES_MOST && r->lanes == 1;
}

/* the keys of those classes that need no code, or that need none for now */
static void
b2l_code_open_key(struct b2l_code *s, const struct b2l_code_record *r, struct b2l_aes *k)
{
	uint8_t secret[48] = { 0 }, key[32];

	b2l_copy(secret, r->local, 32);
	if (r->flags & B2L_CODE_CHIP) {
		(void)s->board->chip(s->board->ctx, secret + 32);
	}
	b2l_hkdf(r->salt, 32, secret, 48, "B2L keychain, no code", key);
	b2l_aes_key(k, key);
	b2l_wipe(secret, sizeof(secret));
	b2l_wipe(key, sizeof(key));
}

/* Which class, and the number of its key: what a wrapped key begins with once it is opened. */
static inline void
b2l_code_head(uint8_t head[8], uint32_t class_id, uint32_t number)
{
	head[0] = 'B';
	head[1] = '2';
	head[2] = 'L';
	head[3] = (uint8_t)class_id;
	b2l_put_le32(head + 4, number);
}

/* The chip's number, and what of it is in the record: another phone's record does not open here, and that is said. */
static bool
b2l_code_chip(struct b2l_code *s, uint8_t id[16], uint8_t mark[8])
{
	uint8_t whole[32];

	b2l_wipe(id, 16);
	if (!s->board->chip(s->board->ctx, id)) {
		b2l_wipe(id, 16);
		b2l_wipe(mark, 8);
		return false;
	}
	b2l_hkdf(id, 16, id, 16, "B2L which phone", whole);
	b2l_copy(mark, whole, 8);
	return true;
}

/* The newest record that is whole. No file is an answer too: no code. */
static void
b2l_code_start(struct b2l_code *s, const struct b2l_code_board *board)
{
	unsigned damaged = 0, files = 0;

	b2l_wipe(s, sizeof(*s));
	s->board = board;
	for (unsigned place = 0; place < 2; place++) {
		const int error = board->read(board->ctx, place, s->page);
		const struct b2l_code_record *r = (const struct b2l_code_record *)(const void *)s->page;
		uint8_t any = 0;

		if (error == B2L_CODE_NO_FILE) {
			continue;
		}
		files++;
		if (error != 0) {
			damaged++;
			s->unread = true;
			continue;
		}
		for (unsigned i = 0; i < B2L_CODE_PLACE; i++) {
			any |= s->page[i];
		}
		if (any == 0) {
			continue;               /* not written yet */
		}
		if (!b2l_code_whole(r)) {
			damaged++;
			continue;
		}
		if (!s->there || r->number > s->now.number) {
			b2l_copy(&s->now, r, sizeof(s->now));
			s->there = true;
			s->next = place ^ 1;
		}
	}
	b2l_wipe(s->page, sizeof(s->page));
	if (damaged != 0) {
		/* One is a write that was cut short. With both the phone is open: who can spoil the file can take it away as well,
		 * and an owner that a fault of ours keeps out has nothing. The keys it had are lost. */
		board->say(board->ctx, s->there ? "one of the two records is damaged, the other counts" : "BOTH RECORDS ARE DAMAGED: no code, and the keys they had are lost",
		    damaged, files);
	}
	if (s->there) {
		struct b2l_aes k;

		b2l_code_open_key(s, &s->now, &k);
		for (uint32_t i = 0; i < B2L_CLASSES; i++) {
			if (!(s->now.flags & B2L_CODE_SET) || b2l_class_always(i + B2L_CLASS_FIRST)) {
				uint8_t head[8];

				b2l_code_head(head, i + B2L_CLASS_FIRST, s->now.keys[i]);
				s->have[i] = b2l_aes_unwrap(&k, head, s->now.open[i], 32, s->key[i]);
			}
		}
		b2l_wipe(&k, sizeof(k));
		if (s->now.flags & B2L_CODE_SET) {
			s->locked = true;
			s->wait_until = board->seconds(board->ctx) + b2l_code_delay(s->now.wrong);      /* all of it again */
		}
	}
}

static inline bool
b2l_code_is_set(const struct b2l_code *s)
{
	return s->there && (s->now.flags & B2L_CODE_SET) != 0;
}

/* Under turn, without lock. The record's number and sum are made here. */
static bool
b2l_code_write(struct b2l_code *s, struct b2l_code_record *r)
{
	const struct b2l_code_board *b = s->board;
	int error;

	r->number = s->there ? s->now.number + 1 : 1;
	b2l_code_sum(r, r->sum);
	b2l_wipe(s->page, sizeof(s->page));
	b2l_copy(s->page, r, sizeof(*r));
	error = b->write(b->ctx, s->next, s->page);
	b2l_wipe(s->page, sizeof(s->page));
	if (error != 0) {
		if (!s->said_disk) {
			s->said_disk = true;
			b->say(b->ctx, "the disk does not take a record", (uint32_t)error, r->wrong);
		}
		return false;
	}
	b->lock(b->ctx);
	b2l_copy(&s->now, r, sizeof(s->now));
	s->there = true;
	s->next ^= 1;
	b->unlock(b->ctx);
	return true;
}

/* The code's key: slow, and with much memory, on purpose. B2L_CODE_DONE or no memory. */
static enum b2l_code_answer
b2l_code_slow(struct b2l_code *s, const struct b2l_code_record *r, void *room, const uint8_t *code, size_t n, struct b2l_aes *k)
{
	static const uint8_t what[] = "B2L unlock code 1";
	uint8_t id[16], mark[8], key[32];
	struct b2l_argon p = { .password = code, .password_bytes = (uint32_t)n, .salt = r->salt, .salt_bytes = 32,
		.secret = id, .extra = what, .extra_bytes = sizeof(what) - 1, .kib = r->kib, .passes = r->passes, .lanes = r->lanes, .out = 32 };
	bool made;

	b2l_wipe(id, sizeof(id));
	if (r->flags & B2L_CODE_CHIP) {
		if (!b2l_code_chip(s, id, mark) || !b2l_same(mark, r->chip, 8)) {
			s->board->say(s->board->ctx, "THE CHIP'S NUMBER IS NOT THE ONE THE CODE WAS SET WITH: no code opens this", 0, 0);
		}
		p.secret_bytes = 16;
	}
	made = b2l_argon2id(&p, (uint64_t *)room, key, 0, 0);
	if (made) {
		b2l_aes_key(k, key);
	}
	b2l_wipe(id, sizeof(id));
	b2l_wipe(key, sizeof(key));
	return made ? B2L_CODE_DONE : B2L_CODE_BAD;
}

static inline size_t
b2l_code_room(const struct b2l_code_record *r)
{
	return (size_t)(r->kib + B2L_ARGON_WORK) * B2L_ARGON_BLOCK;
}

/* Under turn. Is it the code? It is counted, and on the disk, before it is looked at: the power cut in the middle is no way
 * to try for nothing. KEYS, if it is: all the classes'. */
static enum b2l_code_answer
b2l_code_try(struct b2l_code *s, const uint8_t *code, size_t n, uint8_t keys[B2L_CLASSES][32])
{
	const struct b2l_code_board *b = s->board;
	struct b2l_code_record *r = &s->then;           /* (a change that was being prepared is over with this) */
	enum b2l_code_answer answer;
	struct b2l_aes k;
	uint64_t now, until;
	bool good = false;
	void *room;

	if (n == 0 || n > B2L_CODE_LONGEST) {
		return B2L_CODE_WRONG;          /* iOS asks whether none will do: that is no try */
	}
	now = b->seconds(b->ctx);
	b->lock(b->ctx);
	until = s->wait_until;
	b->unlock(b->ctx);
	if (now < until) {
		return B2L_CODE_WAIT;
	}
	room = b->take(b->ctx, b2l_code_room(&s->now));
	if (room == 0) {
		b->say(b->ctx, "no memory to look at a code with, KiB", s->now.kib, 0);
		return B2L_CODE_NO_MEMORY;
	}
	b2l_copy(r, &s->now, sizeof(*r));
	r->wrong = r->wrong < 1000 ? r->wrong + 1 : r->wrong;
	if (!b2l_code_write(s, r)) {
		b->lock(b->ctx);
		s->now.wrong = r->wrong;        /* then only until the next start: a full disk must not keep the owner out */
		b->unlock(b->ctx);
	}
	answer = b2l_code_slow(s, &s->now, room, code, n, &k);
	b->give(b->ctx, room, b2l_code_room(&s->now));
	if (answer == B2L_CODE_DONE) {
		good = true;
		for (uint32_t i = 0; i < B2L_CLASSES; i++) {
			uint8_t head[8];

			b2l_code_head(head, i + B2L_CLASS_FIRST, s->now.keys[i]);
			good &= b2l_aes_unwrap(&k, head, s->now.guarded[i], 32, keys[i]);
		}
		b2l_wipe(&k, sizeof(k));
	}
	if (!good) {
		b2l_wipe(keys, B2L_CLASSES * 32);
		b->lock(b->ctx);
		s->wait_until = b->seconds(b->ctx) + b2l_code_delay(s->now.wrong);
		b->unlock(b->ctx);
		b->say(b->ctx, "a wrong code; in a row, and seconds to wait", s->now.wrong, b2l_code_delay(s->now.wrong));
		return B2L_CODE_WRONG;
	}
	b2l_copy(r, &s->now, sizeof(*r));
	r->wrong = 0;
	if (!b2l_code_write(s, r)) {
		b->lock(b->ctx);
		s->now.wrong = 0;
		b->unlock(b->ctx);
	}
	b2l_wipe(r, sizeof(*r));
	return B2L_CODE_DONE;
}

static void
b2l_code_drop(struct b2l_code *s)
{
	s->coming = false;
	b2l_wipe(&s->then, sizeof(s->then));
	b2l_wipe(s->then_key, sizeof(s->then_key));
}

/* Open, with every class's key. Under turn. */
static void
b2l_code_open_all(struct b2l_code *s, uint8_t keys[B2L_CLASSES][32])
{
	s->board->lock(s->board->ctx);
	b2l_copy(s->key, keys, sizeof(s->key));
	for (unsigned i = 0; i < B2L_CLASSES; i++) {
		s->have[i] = true;
	}
	s->locked = s->closing = false;
	s->since_start = true;
	s->wait_until = 0;
	s->board->unlock(s->board->ctx);
}

/* Under lock: the keys that a lock takes away go, unless somebody has asked for a while and it is not over. */
static void
b2l_code_settle(struct b2l_code *s, uint64_t now)
{
	if (now >= s->held_until) {
		s->held = 0;
	}
	if (!s->closing || s->held != 0) {
		return;
	}
	s->closing = false;
	for (uint32_t i = 0; i < B2L_CLASSES; i++) {
		if (!b2l_class_always(i + B2L_CLASS_FIRST) && !b2l_class_first(i + B2L_CLASS_FIRST)) {
			s->have[i] = false;
			b2l_wipe(s->key[i], 32);
		}
	}
}

/* A program that is in the middle of something asks for the keys to stay, for so long, should the phone be locked meanwhile.
 * It is locked all the same; and once it is, nobody gets this any more. */
static bool
b2l_code_hold(struct b2l_code *s, uint64_t for_seconds)
{
	const uint64_t now = s->board->seconds(s->board->ctx), until = now + (for_seconds < B2L_CODE_HELD_MOST ? for_seconds : B2L_CODE_HELD_MOST);
	bool yes;

	s->board->lock(s->board->ctx);
	b2l_code_settle(s, now);
	yes = !s->locked;
	if (yes) {
		s->held++;
		s->held_until = until > s->held_until ? until : s->held_until;
	}
	s->board->unlock(s->board->ctx);
	return yes;
}

static void
b2l_code_let_go(struct b2l_code *s)
{
	s->board->lock(s->board->ctx);
	s->held -= s->held != 0;
	b2l_code_settle(s, s->board->seconds(s->board->ctx));
	s->board->unlock(s->board->ctx);
}

/* The code from the lock screen. VERIFY: only whether it is the one, nothing opens. */
static enum b2l_code_answer
b2l_code_enter(struct b2l_code *s, const uint8_t *code, size_t n, bool verify)
{
	const struct b2l_code_board *b = s->board;
	uint8_t keys[B2L_CLASSES][32];
	enum b2l_code_answer answer;
	bool first = false, other = false;

	b->turn(b->ctx);
	if (!b2l_code_is_set(s)) {
		b->turn_over(b->ctx);
		return B2L_CODE_BAD;            /* the caller answers as for a phone without one */
	}
	if (s->coming && n != 0) {
		b2l_code_drop(s);
	}
	answer = b2l_code_try(s, code, n, keys);
	if (answer == B2L_CODE_DONE && !verify) {
		b->lock(b->ctx);
		other = s->locked;
		first = !s->since_start;
		b->unlock(b->ctx);
		b2l_code_open_all(s, keys);
	}
	b2l_wipe(keys, sizeof(keys));
	b->turn_over(b->ctx);
	if (first) {
		b->tell(b->ctx, true);
	}
	if (other || (answer == B2L_CODE_WRONG && n != 0)) {
		b->tell(b->ctx, false);         /* the wrong ones and their delay are in the state too */
	}
	return answer;
}

/* The display went off, or iOS says so. Without a code nothing happens. */
static void
b2l_code_lock(struct b2l_code *s)
{
	const struct b2l_code_board *b = s->board;
	bool other = false;

	b->lock(b->ctx);
	if (b2l_code_is_set(s) && !s->locked) {
		s->locked = s->closing = other = true;
		b2l_code_settle(s, b->seconds(b->ctx));
	}
	b->unlock(b->ctx);
	if (other) {
		b->tell(b->ctx, false);
	}
}

static void
b2l_code_look(struct b2l_code *s, struct b2l_code_look *out)
{
	const struct b2l_code_board *b = s->board;
	const uint64_t now = b->seconds(b->ctx);

	b2l_wipe(out, sizeof(*out));
	b->lock(b->ctx);
	b2l_code_settle(s, now);
	out->code = b2l_code_is_set(s);
	out->grace = s->there ? s->now.grace : 0;
	out->most = s->there && s->now.most > 1 ? s->now.most : B2L_CODE_MOST;
	if (out->code) {
		out->locked = s->locked;
		out->since_start = s->since_start;
		/* told of as many as it allows iOS says "iPhone unavailable" for good, and wants the phone erased: one less, always.
		 * Here the wait stays an hour */
		out->wrong = s->now.wrong < out->most ? s->now.wrong : out->most - 1;
		out->wait = s->wait_until > now ? (uint32_t)(s->wait_until - now) : 0;
	}
	b->unlock(b->ctx);
}

/* The classes' keys, wrapped; with ALWAYS those alone that need no code. */
static void
b2l_code_seal(const struct b2l_aes *k, const struct b2l_code_record *r, uint8_t keys[B2L_CLASSES][32], uint8_t out[B2L_CLASSES][40], bool always)
{
	for (uint32_t i = 0; i < B2L_CLASSES; i++) {
		uint8_t head[8];

		if (!always || b2l_class_always(i + B2L_CLASS_FIRST)) {
			b2l_code_head(head, i + B2L_CLASS_FIRST, r->keys[i]);
			b2l_aes_wrap(k, head, keys[i], 32, out[i]);
		}
	}
}

/* A new salt, a new number for what needs no code, and the chip this is on: nothing of the record before opens this one. */
static void
b2l_code_fresh(struct b2l_code *s, struct b2l_code_record *r, bool set)
{
	const struct b2l_code_board *b = s->board;
	uint8_t id[16];

	r->kib = B2L_CODE_KIB;
	r->passes = B2L_CODE_PASSES;
	r->lanes = 1;
	r->wrong = 0;
	b->random(b->ctx, r->salt, sizeof(r->salt));
	b->random(b->ctx, r->local, sizeof(r->local));
	r->flags = (set ? B2L_CODE_SET : 0) | (b2l_code_chip(s, id, r->chip) ? B2L_CODE_CHIP : 0);
	b2l_wipe(id, sizeof(id));
	b2l_wipe(r->guarded, sizeof(r->guarded));
	b2l_wipe(r->open, sizeof(r->open));
}

/*
 * A new code (N 0: none) in place of the old one, as iOS does it: prepared here, and in force with b2l_code_change(), in
 * between keybagd writes its own file. HANDLE: the name of what is prepared. Nothing changes until then.
 */
#define B2L_CODE_HANDLE 0x0b210000u     /* and a number: none that iOS has for a bag (0, 1, below 0) */

static enum b2l_code_answer
b2l_code_prepare(struct b2l_code *s, const uint8_t *old, size_t old_n, const uint8_t *code, size_t n, uint32_t *handle)
{
	const struct b2l_code_board *b = s->board;
	enum b2l_code_answer answer = B2L_CODE_DONE;
	struct b2l_code_record *r = &s->then;
	struct b2l_aes k;
	void *room = 0;

	if (n > B2L_CODE_LONGEST) {
		return B2L_CODE_BAD;
	}
	b->turn(b->ctx);
	b2l_code_drop(s);
	if (s->unread && !s->there) {
		answer = B2L_CODE_DISK;
	} else if (b2l_code_is_set(s)) {
		answer = b2l_code_try(s, old, old_n, s->then_key);
	} else if (s->there) {
		for (unsigned i = 0; i < B2L_CLASSES && answer == B2L_CODE_DONE; i++) {
			answer = s->have[i] ? B2L_CODE_DONE : B2L_CODE_DISK;
		}
		b2l_copy(s->then_key, s->key, sizeof(s->then_key));
	} else {
		b->random(b->ctx, s->then_key, sizeof(s->then_key));
	}
	if (answer != B2L_CODE_DONE) {
		goto out;
	}
	if (s->there) {
		b2l_copy(r, &s->now, sizeof(*r));
	} else {
		b2l_wipe(r, sizeof(*r));
		b2l_copy(r->magic, b2l_code_magic, 8);
		b->random(b->ctx, r->keys, sizeof(r->keys));
		r->version = 1;
	}
	b2l_code_fresh(s, r, n != 0);
	if (n != 0) {
		room = b->take(b->ctx, b2l_code_room(r));
		if (room == 0) {
			answer = B2L_CODE_NO_MEMORY;
			goto out;
		}
		answer = b2l_code_slow(s, r, room, code, n, &k);
		b->give(b->ctx, room, b2l_code_room(r));
		if (answer != B2L_CODE_DONE) {
			goto out;
		}
	}
	if (n != 0) {
		b2l_code_seal(&k, r, s->then_key, r->guarded, false);
	}
	b2l_code_open_key(s, r, &k);
	b2l_code_seal(&k, r, s->then_key, r->open, n != 0);
	b2l_wipe(&k, sizeof(k));
	b->lock(b->ctx);
	s->coming_handle = s->coming_handle % 0xffff + 1;
	*handle = B2L_CODE_HANDLE + s->coming_handle;
	s->coming_until = b->seconds(b->ctx) + B2L_CODE_COMING;
	s->coming = true;
	b->unlock(b->ctx);
out:
	if (answer != B2L_CODE_DONE) {
		b2l_code_drop(s);
	}
	b->turn_over(b->ctx);
	if (answer == B2L_CODE_WRONG && old_n != 0) {
		b->tell(b->ctx, false);
	}
	return answer;
}

/* What was prepared as HANDLE is in force once this returns B2L_CODE_DONE; with any other answer all is as it was. */
static enum b2l_code_answer
b2l_code_change(struct b2l_code *s, uint32_t handle)
{
	const struct b2l_code_board *b = s->board;
	enum b2l_code_answer answer = B2L_CODE_BAD;

	b->turn(b->ctx);
	if (s->coming && handle == B2L_CODE_HANDLE + s->coming_handle && b->seconds(b->ctx) < s->coming_until) {
		answer = B2L_CODE_DISK;
		if (b2l_code_write(s, &s->then)) {
			const bool set = (s->now.flags & B2L_CODE_SET) != 0;

			answer = B2L_CODE_DONE;
			b2l_code_open_all(s, s->then_key);      /* who sets it has the phone in hand, and has just entered it */
			b->say(b->ctx, set ? "a code is set; Argon2id's KiB and passes" : "no code any more", set ? s->now.kib : 0, set ? s->now.passes : 0);
		}
		b2l_code_drop(s);
	}
	b->turn_over(b->ctx);
	if (answer == B2L_CODE_DONE) {
		b->tell(b->ctx, false);
	}
	return answer;
}

/* The way out, asked for in the boot arguments: the code is gone without being known. So is every key that needed it: new
 * ones take their place, and what the old ones wrapped is lost for good. */
static enum b2l_code_answer
b2l_code_forget(struct b2l_code *s)
{
	const struct b2l_code_board *b = s->board;
	struct b2l_code_record *r = &s->then;
	enum b2l_code_answer answer = B2L_CODE_BAD;
	struct b2l_aes k;

	b->turn(b->ctx);
	b2l_code_drop(s);
	if (b2l_code_is_set(s)) {
		b2l_copy(r, &s->now, sizeof(*r));
		b->random(b->ctx, s->then_key, sizeof(s->then_key));
		for (unsigned i = 0; i < B2L_CLASSES; i++) {
			if (s->have[i] && b2l_class_always(i + B2L_CLASS_FIRST)) {
				b2l_copy(s->then_key[i], s->key[i], 32);
			} else {
				b->random(b->ctx, &r->keys[i], sizeof(r->keys[i]));
			}
		}
		b2l_code_fresh(s, r, false);
		b2l_code_open_key(s, r, &k);
		b2l_code_seal(&k, r, s->then_key, r->open, false);
		b2l_wipe(&k, sizeof(k));
		answer = b2l_code_write(s, r) ? B2L_CODE_DONE : B2L_CODE_DISK;
		if (answer == B2L_CODE_DONE) {
			b2l_code_open_all(s, s->then_key);
		}
		b2l_code_drop(s);
	}
	b->turn_over(b->ctx);
	return answer;
}

static bool
b2l_code_is_coming(struct b2l_code *s, uint32_t handle)
{
	bool yes;

	s->board->lock(s->board->ctx);
	yes = s->coming && handle == B2L_CODE_HANDLE + s->coming_handle;
	s->board->unlock(s->board->ctx);
	return yes;
}

static void
b2l_code_forget_coming(struct b2l_code *s, uint32_t handle)
{
	s->board->turn(s->board->ctx);
	if (s->coming && handle == B2L_CODE_HANDLE + s->coming_handle) {
		b2l_code_drop(s);
	}
	s->board->turn_over(s->board->ctx);
}

/* What Settings wants kept and handed back. Only with a record: without a code nothing is written. */
static enum b2l_code_answer
b2l_code_keep(struct b2l_code *s, const uint32_t *grace, const uint32_t *most)
{
	enum b2l_code_answer answer = B2L_CODE_DONE;

	s->board->turn(s->board->ctx);
	if (!s->there) {
		answer = B2L_CODE_BAD;
	} else if ((grace != 0 && *grace != s->now.grace) || (most != 0 && *most != s->now.most)) {
		b2l_code_drop(s);
		b2l_copy(&s->then, &s->now, sizeof(s->then));
		s->then.grace = grace != 0 ? *grace : s->then.grace;
		s->then.most = most != 0 ? *most : s->then.most;
		answer = b2l_code_write(s, &s->then) ? B2L_CODE_DONE : B2L_CODE_DISK;
		b2l_wipe(&s->then, sizeof(s->then));
	}
	s->board->turn_over(s->board->ctx);
	return answer;
}

/* ---- the keychain's keys ---- */

#define B2L_ITEM_MOST   64u     /* bytes of a key */
#define B2L_ITEM_HEAD   12u     /* "B2cw", the class, 0, 0, how long the key is, the number of the class's key; then it, wrapped
                                 * (RFC 5649's way: class, length and number are inside as well, so none can be another's) */
static const uint8_t b2l_item_mark[4] = { 'B', '2', 'c', 'w' };

static inline size_t
b2l_item_room(size_t n)
{
	return B2L_ITEM_HEAD + 8 + (n <= 16 ? 16 : (n + 7) / 8 * 8);
}

static inline void
b2l_item_inner(uint8_t head[8], uint32_t class_id, size_t n, uint32_t number)
{
	b2l_code_head(head, class_id, number);
	head[0] = 'K';
	head[1] = (uint8_t)n;
	head[2] = 0;
}

/* The key of one class, if it is there now. NUMBER: whether or not; 0: there is no record. */
static bool
b2l_code_class(struct b2l_code *s, uint32_t class_id, struct b2l_aes *k, uint32_t *number)
{
	uint8_t key[32];
	bool there = false;

	*number = 0;
	if (class_id < B2L_CLASS_FIRST || class_id > B2L_CLASS_LAST) {
		return false;
	}
	s->board->lock(s->board->ctx);
	b2l_code_settle(s, s->board->seconds(s->board->ctx));
	if (s->there) {
		*number = s->now.keys[class_id - B2L_CLASS_FIRST];
		if (s->have[class_id - B2L_CLASS_FIRST]) {
			b2l_copy(key, s->key[class_id - B2L_CLASS_FIRST], 32);
			there = true;
		}
	}
	s->board->unlock(s->board->ctx);
	if (there) {
		b2l_aes_key(k, key);
		b2l_wipe(key, sizeof(key));
	}
	return there;
}

/* OUT has b2l_item_room(N). B2L_CODE_WRONG: the class is shut for now. */
static enum b2l_code_answer
b2l_code_wrap(struct b2l_code *s, uint32_t class_id, const uint8_t *key, size_t n, uint8_t *out)
{
	uint8_t padded[B2L_ITEM_MOST] = { 0 }, head[8];
	uint32_t number;
	struct b2l_aes k;

	if (n == 0 || n > B2L_ITEM_MOST || class_id < B2L_CLASS_FIRST || class_id > B2L_CLASS_LAST) {
		return B2L_CODE_BAD;
	}
	if (!b2l_code_class(s, class_id, &k, &number)) {
		return B2L_CODE_WRONG;
	}
	b2l_copy(out, b2l_item_mark, 4);
	out[4] = (uint8_t)class_id;
	out[5] = out[6] = 0;
	out[7] = (uint8_t)n;
	b2l_put_le32(out + 8, number);
	b2l_copy(padded, key, n);
	b2l_item_inner(head, class_id, n, number);
	b2l_aes_wrap(&k, head, padded, b2l_item_room(n) - B2L_ITEM_HEAD - 8, out + B2L_ITEM_HEAD);
	b2l_wipe(padded, sizeof(padded));
	b2l_wipe(&k, sizeof(k));
	return B2L_CODE_DONE;
}

static inline bool
b2l_code_wrapped(const uint8_t *in, size_t n)
{
	return n > B2L_ITEM_HEAD && b2l_same(in, b2l_item_mark, 4);
}

/*
 * OUT has B2L_ITEM_MOST. securityd deletes an item whose key is said to be damaged, and keeps one that is "not permitted": so
 * that is what everything is that does not open (B2L_CODE_WRONG), but for one case: the class has another key now, since the
 * code was forgotten. Nothing will ever open that one, and as long as it stays its app can neither read it nor write a new one.
 */
static enum b2l_code_answer
b2l_code_unwrap(struct b2l_code *s, const uint8_t *in, size_t n, uint8_t *out, size_t *out_n)
{
	const uint32_t class_id = in[4], of = b2l_le32(in + 8);
	const size_t key_n = in[7];
	uint8_t head[8];
	uint32_t number = 0;
	struct b2l_aes k;
	bool good, there;

	*out_n = 0;
	if (key_n == 0 || key_n > B2L_ITEM_MOST || n != b2l_item_room(key_n)) {
		return B2L_CODE_WRONG;
	}
	there = b2l_code_class(s, class_id, &k, &number);
	if (number != 0 && number != of) {
		b2l_wipe(&k, sizeof(k));
		return B2L_CODE_BAD;
	}
	if (!there) {
		return B2L_CODE_WRONG;
	}
	b2l_item_inner(head, class_id, key_n, number);
	good = b2l_aes_unwrap(&k, head, in + B2L_ITEM_HEAD, n - B2L_ITEM_HEAD - 8, out);
	b2l_wipe(&k, sizeof(k));
	*out_n = good ? key_n : 0;
	return good ? B2L_CODE_DONE : B2L_CODE_WRONG;
}
#endif /* B2L_CODE_H */
