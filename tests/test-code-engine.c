/* SPDX-License-Identifier: BSD-2-Clause
 * The unlock code (b2l_code.h, b2l_code_aks.h, b2l_acm.h) as iOS calls it, on a disk whose power can be cut in the middle of
 * any write. Built and run by tests/test_code_engine.py.
 */
#define B2L_CODE_KIB 8u
#define B2L_CODE_PASSES 1u
#include <assert.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include "b2l_aks_core.c"
#define CALL(client, c, r) b2l_aks_call(client, &system_program, c, r)

/* ---- the phone ---- */
static struct phone {
	uint8_t disk[2][B2L_CODE_PLACE];
	bool file, broken;              /* broken: every access fails */
	unsigned writes, cut_at, cut_how;       /* the power goes in the middle of write number CUT_AT (from 1) */
	bool dead;
	uint64_t now;
	uint8_t chip[16];
	bool no_chip, no_memory;
	unsigned taken, told, first, said, slow;
	uint64_t seed;
} the_phone;
static pthread_mutex_t short_lock = PTHREAD_MUTEX_INITIALIZER, long_lock = PTHREAD_MUTEX_INITIALIZER, acm_lock = PTHREAD_MUTEX_INITIALIZER;
static uint64_t room[(8 + B2L_ARGON_WORK) * B2L_ARGON_BLOCK / 8];

static int
disk_read(void *ctx, unsigned place, uint8_t *bytes)
{
	(void)ctx;
	if (the_phone.broken) {
		return 5;
	}
	if (!the_phone.file) {
		return B2L_CODE_NO_FILE;
	}
	memcpy(bytes, the_phone.disk[place], B2L_CODE_PLACE);
	return 0;
}

/* 512 bytes at a time; at the cut some are the new ones, some the old ones, and one is neither */
static int
disk_write(void *ctx, unsigned place, const uint8_t *bytes)
{
	(void)ctx;
	if (the_phone.dead || the_phone.broken) {
		return 5;
	}
	the_phone.file = true;
	if (++the_phone.writes == the_phone.cut_at) {
		the_phone.dead = true;
		for (unsigned i = 0; i < B2L_CODE_PLACE / 512; i++) {
			if (the_phone.cut_how >> i & 1) {
				memcpy(the_phone.disk[place] + 512 * i, bytes + 512 * i, 512);
			}
		}
		if (the_phone.cut_how & 256) {
			memset(the_phone.disk[place] + 512 * (the_phone.cut_how & 1), 0xff, 512);
		}
		return 5;
	}
	memcpy(the_phone.disk[place], bytes, B2L_CODE_PLACE);
	return 0;
}
static uint64_t the_seconds(void *ctx) { (void)ctx; return the_phone.now; }
static void
the_random(void *ctx, void *bytes, size_t n)
{
	(void)ctx;
	for (size_t i = 0; i < n; i++) {
		the_phone.seed = the_phone.seed * 6364136223846793005ull + 1442695040888963407ull;
		((uint8_t *)bytes)[i] = (uint8_t)(the_phone.seed >> 56);
	}
}
static bool
the_chip(void *ctx, uint8_t id[16])
{
	(void)ctx;
	memcpy(id, the_phone.chip, 16);
	return !the_phone.no_chip;
}
static void *
take(void *ctx, size_t n)
{
	(void)ctx;
	assert(the_phone.taken == 0 && n <= sizeof(room));
	the_phone.taken = !the_phone.no_memory;
	the_phone.slow += !the_phone.no_memory;
	return the_phone.no_memory ? NULL : room;
}
static void
give(void *ctx, void *p, size_t n)
{
	(void)ctx;
	assert(p == room && the_phone.taken == 1);
	for (size_t i = 0; i < n / 8; i++) {
		assert(room[i] == 0);           /* nothing of the code is left in it */
	}
	the_phone.taken = 0;
}
static void lock_short(void *ctx) { (void)ctx; assert(pthread_mutex_lock(&short_lock) == 0); }
static void unlock_short(void *ctx) { (void)ctx; assert(pthread_mutex_unlock(&short_lock) == 0); }
static void lock_long(void *ctx) { (void)ctx; assert(pthread_mutex_lock(&long_lock) == 0); }
static void unlock_long(void *ctx) { (void)ctx; assert(pthread_mutex_unlock(&long_lock) == 0); }
static void tell(void *ctx, bool first) { (void)ctx; if (first) the_phone.first++; else the_phone.told++; }
static void say(void *ctx, const char *what, uint32_t a, uint32_t b) { (void)ctx; (void)what; (void)a; (void)b; the_phone.said++; }

static const struct b2l_code_board board = {
	.read = disk_read, .write = disk_write, .seconds = the_seconds, .random = the_random, .chip = the_chip, .take = take,
	.give = give, .lock = lock_short, .unlock = unlock_short, .turn = lock_long, .turn_over = unlock_long, .tell = tell, .say = say,
};

/* the contexts' memory: a heap of its own, to see that all of it comes back */
static uint8_t heap[64][B2L_ACM_CONTEXTS * sizeof(struct b2l_acm_context)];
static size_t heap_n[64];
static void *
acm_take(void *ctx, size_t n)
{
	(void)ctx;
	for (unsigned i = 0; i < 64; i++) {
		if (heap_n[i] == 0 && n != 0 && n <= sizeof(heap[i])) {
			memset(heap[i], 0, n);
			heap_n[i] = n;
			return heap[i];
		}
	}
	return NULL;
}
static void
acm_give(void *ctx, void *p, size_t n)
{
	(void)ctx;
	for (unsigned i = 0; i < 64; i++) {
		if (p == heap[i]) {
			assert(heap_n[i] == n);
			for (size_t j = 0; j < n; j++) {
				assert(heap[i][j] == 0);
			}
			heap_n[i] = 0;
			return;
		}
	}
	assert(0);
}
static void acm_in(void *ctx) { (void)ctx; assert(pthread_mutex_lock(&acm_lock) == 0); }
static void acm_out(void *ctx) { (void)ctx; assert(pthread_mutex_unlock(&acm_lock) == 0); }
static const struct b2l_acm_board acm_board = {
	.random = the_random, .seconds = the_seconds, .take = acm_take, .give = acm_give, .lock = acm_in, .unlock = acm_out,
};

/* ---- iOS ---- */
static struct b2l_aks_client client;
static _Thread_local struct b2l_aks_reply reply;
static bool
fetch(void *ctx, uint64_t address, void *to, size_t n)
{
	(void)ctx;
	if (address < 4096) {
		return false;
	}
	memcpy(to, (const void *)(uintptr_t)address, n);
	return true;
}
static const struct b2l_aks_caller system_program = { .fetch = fetch, .may = true }, an_app = { .fetch = fetch, .may = false };
#define AT(p) ((uint64_t)(uintptr_t)(p))

static enum b2l_aks_result
call(const struct b2l_aks_caller *who, uint32_t selector, const uint64_t *in, size_t n, const void *bytes, size_t bytes_n, size_t out, size_t out_bytes)
{
	const struct b2l_aks_call c = { selector, in, n, bytes, bytes_n, out, out_bytes };

	return b2l_aks_call(&client, who, &c, &reply);
}

static void
start(bool forget)
{
	the_phone.dead = false;
	the_phone.cut_at = 0;
	the_phone.writes = 0;
	the_phone.now = 30;
	code_on = 0;
	memset(&client, 0, sizeof(client));
	b2l_aks_client_init(&client);
	b2l_aks_code_start(&board, forget);
	assert(call(&system_program, 0, NULL, 0, NULL, 0, 0, 0) == B2L_AKS_SUCCESS);
}

static void
new_phone(uint64_t seed)
{
	memset(&the_phone, 0, sizeof(the_phone));
	the_phone.seed = seed;
	memset(the_phone.chip, 0x5c, 16);
	start(false);
}

static enum b2l_aks_result
unlock(const char *code)
{
	const uint64_t in[4] = { 0, AT(code), strlen(code), 0 };

	return call(&system_program, 9, in, 4, NULL, 0, 0, 0);
}

static void
lock(void)
{
	const uint64_t in[1] = { 0 };

	assert(call(&system_program, 32, in, 1, NULL, 0, 0, 0) == B2L_AKS_SUCCESS);
}

static uint32_t
state(void)
{
	const uint64_t in[1] = { 0 };

	assert(call(&system_program, 7, in, 1, NULL, 0, 1, 0) == B2L_AKS_SUCCESS && reply.scalar_count == 1);
	return (uint32_t)reply.scalars[0];
}

static uint32_t
in_state(const char *key)
{
	const uint64_t in[1] = { 0 };
	uint32_t value = 0;

	assert(call(&system_program, 35, in, 1, NULL, 0, 0, 32768) == B2L_AKS_SUCCESS);
	assert(code_der_find(reply.structure, reply.structure_size, key, &value));
	return value;
}

/* as keybagd does it: 15, 3, 5, 105, 4 */
static enum b2l_aks_result
change(const char *old, const char *code)
{
	const uint64_t in[12] = { 0, 4, 0, AT(old), strlen(old), AT(code), strlen(code) };
	const enum b2l_aks_result result = call(&system_program, 15, in, 12, NULL, 0, 1, 0);
	uint64_t bag[5] = { 0 };
	enum b2l_aks_result done;

	if (result != B2L_AKS_SUCCESS) {
		return result;
	}
	assert(reply.scalar_count == 1 && reply.scalars[0] != 0 && (int32_t)reply.scalars[0] > 1);
	bag[0] = reply.scalars[0];
	assert(call(&system_program, 3, bag, 1, NULL, 0, 0, 16384) == B2L_AKS_SUCCESS && reply.structure_size == 64);
	done = call(&system_program, 5, bag, 5, NULL, 0, 0, 0);
	if (done == B2L_AKS_SUCCESS) {
		assert(call(&system_program, 105, bag, 4, NULL, 0, 0, 0) == B2L_AKS_SUCCESS);
		(void)call(&system_program, 4, bag, 1, NULL, 0, 0, 0);
	} else {
		(void)call(&system_program, 4, bag, 1, NULL, 0, 0, 0);
	}
	return done;
}

struct item { uint8_t bytes[96]; size_t n; };
static const uint8_t a_key[32] = "the key of one of the items....";

static enum b2l_aks_result
wrap(uint64_t class_id, struct item *it)
{
	const uint64_t in[2] = { 0, class_id };
	const enum b2l_aks_result result = call(&system_program, 10, in, 2, a_key, 32, 1, 72);

	if (result == B2L_AKS_SUCCESS) {
		assert(reply.structure_size <= 72 && reply.scalars[0] == class_id && reply.scalar_count == 1);
		memcpy(it->bytes, reply.structure, reply.structure_size);
		it->n = reply.structure_size;
	}
	return result;
}

static enum b2l_aks_result
unwrap(const struct item *it)
{
	const uint64_t in[2] = { 0, 0 };
	const enum b2l_aks_result result = call(&system_program, 11, in, 2, it->bytes, it->n, 0, 64);

	assert(result != B2L_AKS_SUCCESS || (reply.structure_size == 32 && memcmp(reply.structure, a_key, 32) == 0));
	return result;
}

/* ---- the tests ---- */

static void
without_a_code(void)
{
	const uint64_t in[2] = { 0, 60 };
	struct item it;
	uint32_t most = 0, grace = 1;

	new_phone(1);
	assert(state() == 4 && !b2l_aks_code_locked());
	lock_short(NULL);
	unlock_short(NULL);
	assert(call(&system_program, 32, in, 1, NULL, 0, 0, 0) == B2L_AKS_UNSUPPORTED);         /* as before */
	assert(call(&system_program, 31, in, 1, NULL, 0, 0, 32768) == B2L_AKS_SUCCESS);
	assert(code_der_find(reply.structure, reply.structure_size, "mua", &most) && most == 10);
	assert(code_der_find(reply.structure, reply.structure_size, "gp", &grace) && grace == 0);
	assert(wrap(6, &it) == B2L_AKS_SUCCESS && memcmp(it.bytes, "B2wr", 4) == 0);
	assert(unlock("1234") == B2L_AKS_UNSUPPORTED);
	assert(!the_phone.file && the_phone.writes == 0 && the_phone.slow == 0);
	start(true);                            /* asked to forget what is not there */
	assert(!the_phone.file && state() == 4);
}

static void
a_code(void)
{
	struct item old[13], with[13], after;
	unsigned slow;

	new_phone(2);
	for (unsigned c = 6; c <= 12; c++) {
		assert(wrap(c, &old[c]) == B2L_AKS_SUCCESS);
	}
	assert(change("", "123456") == B2L_AKS_SUCCESS);
	assert(state() == 4 && in_state("sls") == 0 && in_state("sfa") == 0 && the_phone.told != 0);
	for (unsigned c = 6; c <= 12; c++) {
		assert(wrap(c, &with[c]) == B2L_AKS_SUCCESS && memcmp(with[c].bytes, "B2cw", 4) == 0);
		assert(unwrap(&with[c]) == B2L_AKS_SUCCESS && unwrap(&old[c]) == B2L_AKS_SUCCESS);
	}
	/* locked: "when unlocked" is shut, "after the first unlock" and "always" are not, the old ones never were */
	lock();
	assert(state() == 5 && in_state("sls") == 1 && b2l_aks_code_locked());
	for (unsigned c = 6; c <= 12; c++) {
		const bool open = c != 6 && c != 9 && c != 12;

		assert(unwrap(&with[c]) == (open ? B2L_AKS_SUCCESS : B2L_AKS_NOT_PERMITTED));
		assert(wrap(c, &after) == (open ? B2L_AKS_SUCCESS : B2L_AKS_NOT_PERMITTED));
		assert(unwrap(&old[c]) == B2L_AKS_SUCCESS);
	}
	slow = the_phone.slow;
	assert(unlock("") == B2L_AKS_NOT_PERMITTED && the_phone.slow == slow && in_state("sfa") == 0);  /* whether none will do: no try */
	assert(unlock("123457") == B2L_AKS_NOT_PERMITTED && in_state("sfa") == 1 && in_state("sb") == 0);
	assert(unlock("123456") == B2L_AKS_SUCCESS && in_state("sfa") == 0 && state() == 4);
	assert(unwrap(&with[6]) == B2L_AKS_SUCCESS);
	/* a new start: it is asked for, and "after the first unlock" is shut too */
	start(false);
	assert(state() == 1 && b2l_aks_code_locked() && the_phone.first == 0);
	for (unsigned c = 6; c <= 12; c++) {
		assert(unwrap(&with[c]) == (c == 8 || c == 11 ? B2L_AKS_SUCCESS : B2L_AKS_NOT_PERMITTED));
		assert(unwrap(&old[c]) == B2L_AKS_SUCCESS);
	}
	assert(unlock("123456") == B2L_AKS_SUCCESS && the_phone.first == 1 && state() == 4);
	lock();
	assert(unlock("123456") == B2L_AKS_SUCCESS && the_phone.first == 1);
	/* another one */
	assert(change("654321", "abc") == B2L_AKS_NOT_PERMITTED);
	assert(change("", "abc") == B2L_AKS_NOT_PERMITTED);
	assert(change("123456", "a longer one, with \xc3\xa8") == B2L_AKS_SUCCESS);
	lock();
	assert(unlock("123456") == B2L_AKS_NOT_PERMITTED);
	assert(unlock("a longer one, with \xc3\xa8") == B2L_AKS_SUCCESS);
	for (unsigned c = 6; c <= 12; c++) {
		assert(unwrap(&with[c]) == B2L_AKS_SUCCESS);
	}
	/* and none any more: as it was before the first, and what was wrapped stays readable, after a start as well */
	assert(change("a longer one", "") == B2L_AKS_NOT_PERMITTED);
	assert(change("a longer one, with \xc3\xa8", "") == B2L_AKS_SUCCESS);
	for (unsigned again = 0; again < 2; again++) {
		assert(state() == 4 && !b2l_aks_code_locked() && in_state("sls") == 3);
		for (unsigned c = 6; c <= 12; c++) {
			assert(unwrap(&with[c]) == B2L_AKS_SUCCESS && unwrap(&old[c]) == B2L_AKS_SUCCESS);
			assert(wrap(c, &after) == B2L_AKS_SUCCESS && memcmp(after.bytes, old[c].bytes, after.n) == 0);
		}
		start(false);
	}
	/* set again: the same keys */
	assert(change("", "0000") == B2L_AKS_SUCCESS && unwrap(&with[6]) == B2L_AKS_SUCCESS);
}

static void
wrong_ones(void)
{
	static const uint32_t waits[] = { 0, 0, 0, 0, 60, 300, 900, 900, 3600, 3600, 3600, 3600 };

	new_phone(3);
	assert(change("", "2580") == B2L_AKS_SUCCESS);
	lock();
	for (unsigned i = 0; i < sizeof(waits) / sizeof(waits[0]); i++) {
		unsigned slow;

		assert(unlock("1111") == B2L_AKS_NOT_PERMITTED);
		assert(in_state("sfa") == (i + 1 < 9 ? i + 1 : 9) && in_state("sb") == waits[i]);
		if (waits[i] == 0) {
			continue;
		}
		slow = the_phone.slow;
		assert(unlock("2580") == B2L_AKS_WAIT && the_phone.slow == slow);       /* the right one has to wait too, uncounted */
		the_phone.now += waits[i] / 2;
		assert(unlock("2580") == B2L_AKS_WAIT && in_state("sb") == waits[i] - waits[i] / 2);
		/* a new start is no way around it */
		start(false);
		assert(in_state("sb") == waits[i] && in_state("sfa") == (i + 1 < 9 ? i + 1 : 9));
		assert(unlock("2580") == B2L_AKS_WAIT);
		the_phone.now += waits[i] - 1;
		assert(unlock("2580") == B2L_AKS_WAIT);
		the_phone.now += 1;
	}
	assert(unlock("2580") == B2L_AKS_SUCCESS && in_state("sfa") == 0);
	lock();
	assert(unlock("1111") == B2L_AKS_NOT_PERMITTED && in_state("sfa") == 1 && in_state("sb") == 0);
	/* the count is on the disk before the code is looked at: the power cut in between is no way to try for nothing */
	start(false);
	assert(in_state("sfa") == 1);
	the_phone.cut_at = 2;                   /* (the second write says that it was right) */
	assert(unlock("2580") == B2L_AKS_SUCCESS);
	start(false);
	assert(in_state("sfa") == 2);
	/* a full disk keeps nobody out, and nobody has more tries for it before the next start */
	the_phone.broken = true;
	for (unsigned i = 0; i < 2; i++) {
		assert(unlock("1111") == B2L_AKS_NOT_PERMITTED);
	}
	assert(in_state("sfa") == 4 && unlock("1111") == B2L_AKS_NOT_PERMITTED && unlock("2580") == B2L_AKS_WAIT);
	the_phone.now += 60;
	assert(unlock("2580") == B2L_AKS_SUCCESS);
	the_phone.broken = false;
	/* no memory: not looked at, not counted */
	lock();
	the_phone.no_memory = true;
	assert(unlock("1111") == B2L_AKS_NO_MEMORY && in_state("sfa") == 0);
	the_phone.no_memory = false;
	/* apps try none, change none, and lock nothing */
	const uint64_t in[7] = { 0, AT("2580"), 4, 0, 0, 0, 0 };
	assert(call(&an_app, 9, in, 4, NULL, 0, 0, 0) == B2L_AKS_NOT_PERMITTED && in_state("sfa") == 0);
	assert(call(&an_app, 15, in, 7, NULL, 0, 1, 0) == B2L_AKS_NOT_PERMITTED);
	assert(unlock("2580") == B2L_AKS_SUCCESS);
	assert(call(&an_app, 8, in, 1, NULL, 0, 0, 0) == B2L_AKS_NOT_PERMITTED && state() == 4);
}

/* Set, change and remove with the power cut in every write, in many ways: then the one code or the other, never neither. */
static void
power_cuts(void)
{
	static const char *const steps[][2] = { { "", "1111" }, { "1111", "2222" }, { "2222", "" }, { "", "3333" } };
	static const unsigned how[] = { 0, 1, 3, 2, 127, 254, 255, 256, 257, 510 };
	unsigned cuts = 0;

	for (unsigned step = 0; step < 4; step++) {
		for (unsigned at = 1; at <= 8; at++) {
			const bool again = at > 4;

			for (unsigned h = 0; h < sizeof(how) / sizeof(how[0]); h++) {
				struct item it, first;
				enum b2l_aks_result result;
				const char *is;
				bool old, new_one;

				new_phone(100 + 10 * step + at);
				memset(&it, 0, sizeof(it));
				memset(&first, 0, sizeof(first));
				for (unsigned i = 0; i < step; i++) {
					assert(change(steps[i][0], steps[i][1]) == B2L_AKS_SUCCESS);
					if (i == 0) {
						assert(wrap(8, &first) == B2L_AKS_SUCCESS && wrap(6, &it) == B2L_AKS_SUCCESS);
					}
				}
				if (again) {
					start(false);   /* (which of the two is the newer is then read from them) */
				}
				the_phone.cut_at = the_phone.writes + (at - 1) % 4 + 1;
				the_phone.cut_how = how[h];
				result = change(steps[step][0], steps[step][1]);
				if (!the_phone.dead) {
					assert(result == B2L_AKS_SUCCESS);
					continue;       /* (it has fewer writes) */
				}
				cuts++;
				start(false);
				assert(first.n == 0 || unwrap(&first) == B2L_AKS_SUCCESS);
				old = new_one = false;
				for (unsigned i = 0; i < 2; i++) {
					is = steps[step][i];
					if (is[0] == 0 ? state() == 4 : state() == 1 && unlock(is) == B2L_AKS_SUCCESS) {
						*(i == 0 ? &old : &new_one) = true;
						break;
					}
				}
				assert(old || new_one);
				assert(result != B2L_AKS_SUCCESS || new_one || (at - 1) % 4 < 2);
				assert(it.n == 0 || unwrap(&it) == B2L_AKS_SUCCESS);
				/* and it goes on from there */
				is = steps[step][old ? 0 : 1];
				assert(change(is, "4444") == B2L_AKS_SUCCESS);
				start(false);
				assert(unlock("4444") == B2L_AKS_SUCCESS && (it.n == 0 || unwrap(&it) == B2L_AKS_SUCCESS));
			}
		}
	}
	assert(cuts >= 40);
}

static void
damage(void)
{
	struct item it, always, lost;

	/* one of the two spoiled, whichever: the other counts */
	for (unsigned place = 0; place < 2; place++) {
		new_phone(4);
		assert(change("", "1111") == B2L_AKS_SUCCESS);
		lock();
		assert(unlock("1111") == B2L_AKS_SUCCESS);      /* now both are written, with the same code */
		the_phone.disk[place][700] ^= 4;
		start(false);
		assert(state() == 1 && unlock("1111") == B2L_AKS_SUCCESS);
	}
	/* both: open, the keys are lost, and that is said; items are kept until there is another record */
	new_phone(5);
	assert(change("", "1111") == B2L_AKS_SUCCESS && wrap(7, &it) == B2L_AKS_SUCCESS);
	lock();
	assert(unlock("1111") == B2L_AKS_SUCCESS);
	the_phone.disk[0][3] ^= 1;
	the_phone.disk[1][3] ^= 1;
	start(false);
	assert(state() == 4 && unwrap(&it) == B2L_AKS_NOT_PERMITTED);
	assert(change("", "2222") == B2L_AKS_SUCCESS && unwrap(&it) == B2L_AKS_LOST);
	/* the disk does not answer: open, nothing is written over it, and nothing is said to be lost */
	new_phone(6);
	assert(change("", "1111") == B2L_AKS_SUCCESS && wrap(7, &it) == B2L_AKS_SUCCESS);
	the_phone.broken = true;
	start(false);
	the_phone.broken = false;
	assert(state() == 4 && unwrap(&it) == B2L_AKS_NOT_PERMITTED && change("", "2222") == B2L_AKS_DISK);
	start(false);
	assert(state() == 1 && unlock("1111") == B2L_AKS_SUCCESS && unwrap(&it) == B2L_AKS_SUCCESS);
	/* on another phone the right code does not open it, and what needs none does not either */
	assert(wrap(8, &always) == B2L_AKS_SUCCESS);
	the_phone.chip[0] ^= 1;
	start(false);
	assert(state() == 1 && unlock("1111") == B2L_AKS_NOT_PERMITTED && unwrap(&always) == B2L_AKS_NOT_PERMITTED);
	the_phone.chip[0] ^= 1;
	the_phone.no_chip = true;
	start(false);
	assert(unlock("1111") == B2L_AKS_NOT_PERMITTED);
	the_phone.no_chip = false;
	start(false);
	assert(unlock("1111") == B2L_AKS_SUCCESS && unwrap(&always) == B2L_AKS_SUCCESS);
	/* without a number from the start: not bound, and says so nowhere but in the record */
	new_phone(7);
	the_phone.no_chip = true;
	assert(change("", "1111") == B2L_AKS_SUCCESS);
	start(false);
	assert(unlock("1111") == B2L_AKS_SUCCESS);
	/* the way out: open, "always" stays, the rest is lost and says so; once, and a new code may be set */
	new_phone(8);
	assert(change("", "1111") == B2L_AKS_SUCCESS);
	assert(wrap(6, &it) == B2L_AKS_SUCCESS && wrap(11, &always) == B2L_AKS_SUCCESS && wrap(7, &lost) == B2L_AKS_SUCCESS);
	start(false);
	assert(state() == 1);
	start(true);
	assert(state() == 4 && in_state("sls") == 3 && unwrap(&always) == B2L_AKS_SUCCESS);
	assert(unwrap(&it) == B2L_AKS_LOST && unwrap(&lost) == B2L_AKS_LOST);
	start(false);
	assert(state() == 4 && unwrap(&always) == B2L_AKS_SUCCESS);
	assert(change("", "2222") == B2L_AKS_SUCCESS);
	start(false);
	assert(unlock("2222") == B2L_AKS_SUCCESS && unwrap(&always) == B2L_AKS_SUCCESS && unwrap(&it) == B2L_AKS_LOST);
	/* with the engine off: no code is asked for, and an item from then is "not permitted" */
	code_on = 0;
	assert(state() == 4 && unwrap(&always) == B2L_AKS_NOT_PERMITTED);
}

static void
other_calls(void)
{
	uint64_t in[7] = { 0, 9, 60, 0, 0, 0, 0 }, handle;
	const uint8_t config[] = { 0x31, 0x11, 0x30, 0x07, 0x0c, 0x02, 'g', 'p', 0x02, 0x01, 0x3c, 0x30, 0x06, 0x0c, 0x03, 'm', 'u', 'a', 0x02 };
	const uint8_t good[] = { 0x31, 0x13, 0x30, 0x08, 0x0c, 0x03, 'm', 'u', 'a', 0x02, 0x01, 0x05, 0x30, 0x07, 0x0c, 0x02, 'g', 'p', 0x02, 0x01, 0x3c };
	uint32_t value = 0;
	struct item it;

	new_phone(9);
	assert(call(&system_program, 30, in, 1, good, sizeof(good), 0, 0) == B2L_AKS_UNSUPPORTED);      /* nowhere to keep it */
	assert(change("", "1111") == B2L_AKS_SUCCESS && wrap(6, &it) == B2L_AKS_SUCCESS);
	(void)call(&system_program, 30, in, 1, config, sizeof(config), 0, 0);   /* cut short */
	assert(call(&system_program, 30, in, 1, good, sizeof(good), 0, 0) == B2L_AKS_SUCCESS);
	start(false);
	assert(call(&system_program, 31, in, 1, NULL, 0, 0, 32768) == B2L_AKS_SUCCESS);
	assert(code_der_find(reply.structure, reply.structure_size, "gp", &value) && value == 60);
	assert(code_der_find(reply.structure, reply.structure_size, "mua", &value) && value == 5);
	assert(call(&system_program, 31, in, 1, NULL, 0, 0, 8) == B2L_AKS_NO_SPACE);
	/* never told of as many wrong ones as it allows: iOS would shut the phone for good */
	for (unsigned i = 0; i < 5; i++) {
		assert(unlock("0") == B2L_AKS_NOT_PERMITTED);
	}
	assert(in_state("sfa") == 4 && in_state("sb") == 60);
	the_phone.now += 60;
	/* a hold is for who has the phone open: then the keys stay for it, but the phone is locked */
	assert(call(&system_program, 26, in, 3, NULL, 0, 0, 0) == B2L_AKS_NOT_PERMITTED);
	assert(unlock("1111") == B2L_AKS_SUCCESS);
	assert(call(&system_program, 26, in, 3, NULL, 0, 0, 0) == B2L_AKS_SUCCESS);
	lock();
	assert(state() == 5 && unwrap(&it) == B2L_AKS_SUCCESS);
	assert(call(&system_program, 26, in, 3, NULL, 0, 0, 0) == B2L_AKS_NOT_PERMITTED);
	assert(call(&system_program, 27, in, 2, NULL, 0, 0, 0) == B2L_AKS_SUCCESS && unwrap(&it) == B2L_AKS_NOT_PERMITTED);
	assert(unlock("1111") == B2L_AKS_SUCCESS && call(&system_program, 26, in, 3, NULL, 0, 0, 0) == B2L_AKS_SUCCESS);
	lock();
	the_phone.now += 59;
	assert(unwrap(&it) == B2L_AKS_SUCCESS);
	the_phone.now += 1;                     /* who never lets go has had its time */
	assert(unwrap(&it) == B2L_AKS_NOT_PERMITTED);
	/* keybagd's note */
	assert(call(&system_program, 103, NULL, 0, NULL, 0, 1, 0) == B2L_AKS_SUCCESS && reply.scalars[0] == 0);
	assert(call(&system_program, 102, NULL, 0, NULL, 0, 0, 0) == B2L_AKS_SUCCESS);
	assert(call(&system_program, 103, NULL, 0, NULL, 0, 1, 0) == B2L_AKS_SUCCESS && reply.scalars[0] == 1);
	/* the paths of a Secure Enclave stay shut */
	assert(call(&system_program, 139, in, 1, NULL, 0, 0, 4096) == B2L_AKS_UNSUPPORTED);
	assert(call(&system_program, 135, in, 2, NULL, 0, 0, 16384) == B2L_AKS_UNSUPPORTED);
	/* a change that is prepared and dropped, or left lying, changes nothing */
	assert(unlock("1111") == B2L_AKS_SUCCESS);
	in[1] = 4; in[2] = 0; in[3] = AT("1111"); in[4] = 4; in[5] = AT("2222"); in[6] = 4;
	assert(call(&system_program, 15, in, 7, NULL, 0, 1, 0) == B2L_AKS_SUCCESS);
	handle = reply.scalars[0];
	assert(call(&system_program, 4, &handle, 1, NULL, 0, 0, 0) == B2L_AKS_SUCCESS);
	assert(call(&system_program, 5, &handle, 1, NULL, 0, 0, 0) == B2L_AKS_UNSUPPORTED);
	assert(call(&system_program, 15, in, 7, NULL, 0, 1, 0) == B2L_AKS_SUCCESS && reply.scalars[0] != handle);
	handle = reply.scalars[0];
	the_phone.now += B2L_CODE_COMING;
	assert(call(&system_program, 5, &handle, 1, NULL, 0, 0, 0) == B2L_AKS_BAD_ARGUMENT);
	lock();
	assert(unlock("1111") == B2L_AKS_SUCCESS);
	/* an address that is not the program's, a length that cannot be */
	in[1] = 16; in[2] = 4; in[3] = 0;
	assert(call(&system_program, 9, in, 4, NULL, 0, 0, 0) == B2L_AKS_BAD_ARGUMENT);
	in[1] = AT("1111"); in[2] = ~0ull;
	assert(call(&system_program, 9, in, 4, NULL, 0, 0, 0) == B2L_AKS_BAD_ARGUMENT && in_state("sfa") == 0);
	/* the data volume's key (docs/vault.md): shut before the code is entered, open from then on, locked or not; the same after the code was
	 * changed, and taken away; gone with a code that was forgotten */
	{
		uint8_t number[32], back[32] = { 0 }, item[52];

		for (unsigned i = 0; i < 32; i++) {
			number[i] = (uint8_t)(i * 11 + 3);
		}
		assert(unlock("1111") == B2L_AKS_SUCCESS && b2l_aks_code_set());
		assert(b2l_aks_code_vault(true, number, item) == B2L_AKS_SUCCESS);
		lock();
		assert(b2l_aks_code_vault(false, back, item) == B2L_AKS_SUCCESS && memcmp(number, back, 32) == 0);
		start(false);
		memset(back, 0, sizeof(back));
		assert(b2l_aks_code_vault(false, back, item) == B2L_AKS_NOT_PERMITTED && b2l_aks_code_vault(true, number, item) == B2L_AKS_NOT_PERMITTED && back[1] == 0);
		assert(unlock("1111") == B2L_AKS_SUCCESS && change("1111", "2222") == B2L_AKS_SUCCESS);
		start(false);
		assert(unlock("2222") == B2L_AKS_SUCCESS && b2l_aks_code_vault(false, back, item) == B2L_AKS_SUCCESS && memcmp(number, back, 32) == 0);
		item[30] ^= 1;
		assert(b2l_aks_code_vault(false, back, item) == B2L_AKS_NOT_PERMITTED);
		item[30] ^= 1;
		item[4] = 8;
		assert(b2l_aks_code_vault(false, back, item) == B2L_AKS_BAD_ARGUMENT);
		item[4] = 7;
		assert(change("2222", "") == B2L_AKS_SUCCESS && !b2l_aks_code_set());
		start(false);
		memset(back, 0, sizeof(back));
		assert(!b2l_aks_code_locked() && b2l_aks_code_vault(false, back, item) == B2L_AKS_SUCCESS && memcmp(number, back, 32) == 0);
		assert(change("", "1111") == B2L_AKS_SUCCESS);
		start(true);
		assert(!b2l_aks_code_set() && b2l_aks_code_vault(false, back, item) == B2L_AKS_LOST);
		assert(change("", "1111") == B2L_AKS_SUCCESS);
	}
	/* the cable's way in is the same one */
	lock();
	assert(b2l_aks_code_enter("1110", 4) == B2L_AKS_NOT_PERMITTED && in_state("sfa") == 1);
	assert(b2l_aks_code_enter("1111", 4) == B2L_AKS_SUCCESS && !b2l_aks_code_locked());
}

/* ---- the contexts ---- */
static uint8_t cmd[B2L_ACM_ROOM], ans[B2L_ACM_ROOM];
static size_t cmd_n, ans_n;
static void
begin(uint8_t number)
{
	memcpy(cmd, "DRCS", 4);
	cmd[4] = number;
	cmd[5] = cmd[6] = 0;
	cmd[7] = 2;
	cmd_n = 8;
}
static void add(const void *p, size_t n) { memcpy(cmd + cmd_n, p, n); cmd_n += n; }
static void add32(uint32_t v) { add(&v, 4); }
static int32_t go(uint64_t who) { memset(ans, 0xee, sizeof(ans)); return b2l_aks_acm_command(who, cmd, cmd_n, ans, sizeof(ans), &ans_n); }

static int32_t
context_data(uint64_t who, const uint8_t name[16], uint32_t kind, bool road)
{
	begin(0x29);
	add(name, 16);
	add32(kind);
	add("", 1);
	add32(road);
	if (road) {
		add32(14);
		add32(1);
		add("\x02", 1);
	}
	return go(who);
}

static bool
policy(uint64_t who, const uint8_t name[16], const char *what, int32_t *error)
{
	begin(0x03);
	add(name, 16);
	add(what, strlen(what) + 1);
	add("\0\0\0\0\0", 5);
	*error = go(who);
	assert(*error != 0 || (ans_n == 24 && ans[8] == (ans[0] ? 2 : 1)));
	return *error == 0 && ans[0] == 1;
}

static enum b2l_aks_result
verify(const char *code, const uint8_t name[16])
{
	uint8_t list[4 + 4 + 64 + 4 + 16];
	const uint32_t n = (uint32_t)strlen(code), two = 2, sixteen = 16;
	const size_t at = 8 + (n + 3) / 4 * 4;
	const uint64_t in[5] = { 0, 0, AT(list), at + 20, 0 };

	memset(list, 0, sizeof(list));
	memcpy(list, &two, 4);
	memcpy(list + 4, &n, 4);
	memcpy(list + 8, code, n);
	memcpy(list + at, &sixteen, 4);
	memcpy(list + at + 4, name, 16);
	return call(&system_program, 42, in, 5, NULL, 0, 0, 0);
}

static void
contexts(void)
{
	uint8_t name[16], other[16], key[32], blob[64], tag[16];
	int32_t error;
	unsigned used = 0;

	new_phone(10);
	b2l_aks_acm_start(&acm_board);
	begin(0x16);
	add("", 1);
	assert(go(1) == 0 && ans_n == 1 && ans[0] == 0);
	begin(0x24);
	assert(go(1) == 0 && ans_n == 21 && ans[17] == 1);
	memcpy(name, ans, 16);
	/* Settings hands the code over under the context's seed; profiled, another program, reads it */
	assert(context_data(1, name, 13, false) == 0 && ans_n == 32);
	b2l_hkdf(name, 16, ans, 32, "acm_transport", key);
	blob[0] = 2;
	memset(blob + 1, 0x33, 16);
	memcpy(blob + 17, "2468", 4);
	b2l_gcm(key, blob + 1, blob + 17, 4, false, tag);
	memcpy(blob + 21, tag, 16);
	for (unsigned good = 0; good < 2; good++) {
		blob[18] ^= !good;
		begin(0x28);
		add(name, 16);
		add32(7);
		add32(37);
		add(blob, 37);
		add32(1);
		add32(14);
		add32(1);
		add("\x02", 1);
		assert(go(1) == (good ? 0 : B2L_ACM_REFUSED));
		blob[18] ^= !good;
	}
	begin(0x25);
	add(name, 16);
	assert(go(2) == 0 && ans_n == 9 && ans[0] == 1 && ans[5] == 1);
	assert(context_data(2, name, 7, false) == 0 && ans_n == 4 && memcmp(ans, "2468", 4) == 0);
	assert(context_data(2, name, 7, true) == 0 && ans_n == 37 && ans[0] == 2 && memcmp(ans + 17, "2468", 4) != 0);
	b2l_gcm(key, ans + 1, ans + 17, 4, true, tag);
	assert(memcmp(ans + 17, "2468", 4) == 0 && memcmp(tag, ans + 21, 16) == 0);
	assert(context_data(2, name, 5, false) == B2L_ACM_NOTHING && context_data(2, name, 7 | 1 << 16, false) == B2L_ACM_NOTHING);
	/* nobody has entered a code for it: no policy is met, and one that asks for a face is not even known */
	assert(!policy(1, name, "DeviceOwnerAuthentication", &error) && error == 0);
	assert(verify("2468", name) == B2L_AKS_NOT_PERMITTED);          /* there is none on the phone */
	assert(!policy(1, name, "DeviceOwnerAuthentication", &error) && error == 0);
	assert(change("", "2468") == B2L_AKS_SUCCESS);
	assert(verify("2469", name) == B2L_AKS_NOT_PERMITTED && in_state("sfa") == 1);
	assert(!policy(1, name, "DeviceOwnerAuthentication", &error) && error == 0);
	assert(verify("2468", name) == B2L_AKS_SUCCESS && in_state("sfa") == 0);
	assert(policy(1, name, "DeviceOwnerAuthentication", &error));
	assert(!policy(1, name, "DeviceOwnerAuthenticationWithBiometrics", &error) && error == B2L_ACM_UNSUPPORTED);
	assert(!policy(1, name, "TouchIDOrWatch", &error) && error == B2L_ACM_UNSUPPORTED);
	the_phone.now += B2L_ACM_COUNTS;
	assert(!policy(1, name, "DeviceOwnerAuthentication", &error) && error == 0);
	/* to check a code opens nothing; to unlock with a context that has it does */
	lock();
	assert(verify("2468", name) == B2L_AKS_SUCCESS && state() == 5);
	const uint64_t in[4] = { 0, AT(name), 16, 1 };
	assert(call(&system_program, 9, in, 4, NULL, 0, 0, 0) == B2L_AKS_SUCCESS && state() == 4);
	/* another code put into it: what was entered counts no more */
	assert(policy(1, name, "DeviceOwnerAuthentication", &error));
	begin(0x28);
	add(name, 16);
	add32(7);
	add32(0);
	assert(go(1) == 0 && !policy(1, name, "DeviceOwnerAuthentication", &error) && context_data(1, name, 7, false) == B2L_ACM_NOTHING);
	/* a name nobody gave, a command nobody knows, one cut short anywhere */
	memset(other, 7, 16);
	assert(context_data(1, other, 7, false) == B2L_ACM_CONTEXT);
	begin(0x1a);
	assert(go(1) == B2L_ACM_UNSUPPORTED);
	begin(0x28);
	add(name, 16);
	add32(9);
	add32(4);
	add("abcd", 4);
	add32(1);
	add32(3);
	add32(2);
	add("xy", 2);
	for (size_t whole = cmd_n, n = 0; n <= whole; n++) {
		cmd_n = n;
		assert((go(1) == 0) == (n == whole || n == 36));        /* (36: it has no parameters) */
	}
	begin(0x28);
	add(name, 16);
	add32(9);
	add32(0xffffffff);
	assert(go(1) != 0);
	/* it lives as long as the last that has it open, and leaves nothing */
	b2l_aks_acm_left(1);
	assert(context_data(2, name, 9, false) == 0 && ans_n == 4);
	begin(0x02);
	add(name, 16);
	assert(go(2) == 0 && context_data(2, name, 9, false) == B2L_ACM_CONTEXT);
	/* looked up by name again and again, as ctkd does, which never says that it is done: gone with the maker's word (boot 197) */
	for (unsigned i = 0; i < 3 * B2L_ACM_CONTEXTS; i++) {
		begin(0x24);
		assert(go(1) == 0);
		memcpy(name, ans, 16);
		for (uint64_t who = 2; who < 9; who++) {
			begin(0x12);
			add(name, 16);
			assert(go(who) == 0 && ans_n == 5 && ans[0] == 1);
		}
		begin(0x02);
		add(name, 16);
		assert(go(1) == 0 && context_data(2, name, 9, false) == B2L_ACM_CONTEXT);
	}
	/* the maker leaves: it stays with whom it was given to, until the place is wanted; the oldest goes first */
	for (unsigned i = 0; i < B2L_ACM_CONTEXTS; i++) {
		begin(0x24);
		assert(go(3) == 0);
		memcpy(i == 0 ? name : i == 1 ? other : ans + 32, ans, 16);
		memcpy(ans + 48, ans, 16);
		begin(0x12);
		add(ans + 48, 16);
		assert(go(4) == 0 && go(4) == 0);
	}
	begin(0x24);
	assert(go(5) == B2L_ACM_MEMORY);        /* (nobody has left: no place) */
	b2l_aks_acm_left(3);
	assert(context_data(4, name, 9, false) == B2L_ACM_NOTHING && context_data(4, other, 9, false) == B2L_ACM_NOTHING);
	begin(0x24);
	assert(go(5) == 0 && context_data(4, name, 9, false) == B2L_ACM_CONTEXT && context_data(4, other, 9, false) == B2L_ACM_NOTHING);
	b2l_aks_acm_left(4);
	assert(context_data(4, other, 9, false) == B2L_ACM_CONTEXT);
	b2l_aks_acm_left(5);
	/* as many as there may be, and then all back */
	for (unsigned i = 0; i < B2L_ACM_CONTEXTS + 1; i++) {
		begin(0x24);
		used += go(3) == 0;
	}
	assert(used == B2L_ACM_CONTEXTS);
	b2l_aks_acm_left(3);
	begin(0x24);
	assert(go(3) == 0);
	b2l_aks_acm_left(3);
	used = 0;
	for (unsigned i = 0; i < 64; i++) {
		used += heap_n[i] != 0;
	}
	assert(used == 1);                      /* the list of them, that stays */
	/* a variable */
	begin(0x19);
	add32(12);
	assert(go(1) == B2L_ACM_NOTHING);
	begin(0x2c);
	add32(12);
	add("value", 5);
	assert(go(1) == 0);
	begin(0x19);
	add32(12);
	assert(go(2) == 0 && ans_n == 5 && memcmp(ans, "value", 5) == 0);
	begin(0x19);
	add32(69);
	assert(go(2) == 0 && ans_n == 26 && ans[0] == B2L_ACM_CONTEXTS && ans[4] == 0);
}

/* ---- many at once: who enters codes, who locks, who asks, who wraps ---- */
static bool threads_stop;
static void *
entering(void *arg)
{
	for (unsigned i = 0; i < 150; i++) {
		const enum b2l_aks_result r = b2l_aks_code_enter(arg, 4);

		assert(r == (strcmp(arg, "1111") == 0 ? B2L_AKS_SUCCESS : B2L_AKS_NOT_PERMITTED) || r == B2L_AKS_WAIT);
	}
	return NULL;
}
static void *
asking(void *arg)
{
	struct item it;

	(void)arg;
	while (!__atomic_load_n(&threads_stop, __ATOMIC_ACQUIRE)) {
		const uint32_t s = state();

		assert(s == 4 || s == 5);
		if (wrap(7, &it) == B2L_AKS_SUCCESS) {
			assert(unwrap(&it) == B2L_AKS_SUCCESS);
		} else {
			assert(0);
		}
		if (wrap(6, &it) == B2L_AKS_SUCCESS) {
			const enum b2l_aks_result r = unwrap(&it);

			assert(r == B2L_AKS_SUCCESS || r == B2L_AKS_NOT_PERMITTED);
		}
		lock();
	}
	return NULL;
}

static void
at_once(void)
{
	pthread_t t[4];

	new_phone(11);
	assert(change("", "1111") == B2L_AKS_SUCCESS);
	assert(pthread_create(&t[0], NULL, entering, "1111") == 0 && pthread_create(&t[1], NULL, entering, "1111") == 0);
	assert(pthread_create(&t[2], NULL, asking, NULL) == 0 && pthread_create(&t[3], NULL, asking, NULL) == 0);
	assert(pthread_join(t[0], NULL) == 0 && pthread_join(t[1], NULL) == 0);
	__atomic_store_n(&threads_stop, true, __ATOMIC_RELEASE);
	assert(pthread_join(t[2], NULL) == 0 && pthread_join(t[3], NULL) == 0);
	assert(in_state("sfa") == 0 && the_phone.taken == 0);
	/* two at once, both wrong: both are counted */
	assert(pthread_create(&t[0], NULL, entering, "1112") == 0 && pthread_create(&t[1], NULL, entering, "1113") == 0);
	assert(pthread_join(t[0], NULL) == 0 && pthread_join(t[1], NULL) == 0);
	assert(in_state("sfa") == 5 && in_state("sb") == 60);
	start(false);
	assert(in_state("sfa") == 5);
}

/* What today's phone answers, as one number: DIGEST in tests/test_code_engine.py is the one of the code before this. */
static void
as_before(bool on)
{
	static const uint32_t answered[] = { 0, 7, 10, 11, 14, 17, 26, 27, 35 };
	unsigned good[9] = { 0 };
	struct b2l_sha256 sum;
	uint8_t out[32];
	char line[65];

	new_phone(12);
	code_on = on;
	b2l_sha256_begin(&sum);
	for (unsigned i = 0; i < 200000; i++) {
		uint64_t in[4], r;
		uint8_t bytes[80], told[4 + 32 + 80];
		struct b2l_aks_call c;

		the_random(NULL, in, sizeof(in));
		the_random(NULL, &r, sizeof(r));
		the_random(NULL, bytes, sizeof(bytes));
		c.selector = answered[r % 9];
		for (unsigned j = 0; j < 4; j++) {
			in[j] = in[j] >> 62 == 0 ? 0 : in[j] >> 62 == 1 ? ~0ull : in[j] % 14;
		}
		c.scalar_input = in;
		c.scalar_input_count = r >> 8 & 3;
		c.scalar_output_capacity = r >> 10 & 1;
		c.structure_input = bytes;
		c.structure_input_size = (r >> 11 & 3) == 0 || (c.selector != 10 && c.selector != 11) ? 0 : (r >> 13) % 80;
		c.structure_output_capacity = (r >> 20 & 1) != 0 ? 0 : (r >> 21) % 100;
		if (c.selector == 11 && (r >> 30 & 7) != 0) {
			memcpy(bytes, "B2wr", 4);
		}
		client.opened = 1;
		memset(told, 0, sizeof(told));
		told[0] = (uint8_t)CALL(&client, &c, &reply);
		good[r % 9] += told[0] == 0;
		told[1] = (uint8_t)reply.scalar_count;
		told[2] = (uint8_t)reply.structure_size;
		assert(reply.scalar_count <= 4 && reply.structure_size <= 80);
		memcpy(told + 4, reply.scalars, 8 * reply.scalar_count);
		memcpy(told + 36, reply.structure, reply.structure_size);
		b2l_sha256_add(&sum, told, sizeof(told));
	}
	for (unsigned i = 0; i < 9; i++) {
		assert(good[i] > 200);
	}
	b2l_sha256_end(&sum, out);
	for (unsigned i = 0; i < 32; i++) {
		line[2 * i] = "0123456789abcdef"[out[i] >> 4];
		line[2 * i + 1] = "0123456789abcdef"[out[i] & 15];
	}
	line[64] = 0;
	printf("%s\n", line);
	assert(!the_phone.file && the_phone.slow == 0);
}

int
main(void)
{
	as_before(true);
	as_before(false);
	without_a_code();
	a_code();
	wrong_ones();
	power_cuts();
	damage();
	other_calls();
	contexts();
	at_once();
	printf("done\n");
	return 0;
}
