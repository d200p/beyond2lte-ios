/* SPDX-License-Identifier: BSD-2-Clause
 * AppleCredentialManager, as little of it as a code needs (docs/passcode.md). Settings puts a new code into a "context" here
 * and hands profiled the context's name instead of the code; LocalAuthentication asks here whether a context has had the
 * right one. A context is a random name of 16 bytes, some data, and the time until which a code counts for it. All of it is in
 * memory, until it is destroyed or the last program that had it is gone.
 *
 * Nothing is vouched for that did not happen: only the key store, after a code it has looked at, says that a context has one;
 * what asks for a face, a finger or a watch is "not supported"; every command not here is, too.
 *
 * The commands' numbers and shapes are facts read from iOS 27.2.1's own library and from TongHuaQWQ's MinimalAppleACM
 * (BSD-2-Clause-Patent, for macOS); no line of either is here. b2l_acm=0 in the boot arguments leaves it all out.
 */
#ifndef B2L_ACM_H
#define B2L_ACM_H
#include "b2l_code.h"

#define B2L_ACM_CONTEXTS        128u
#define B2L_ACM_DATA            6u              /* kinds of data in one context */
#define B2L_ACM_PROGRAMS        4u              /* that were given one's name, beside its maker */
#define B2L_ACM_VARIABLES       16u
#define B2L_ACM_VARIABLE_MOST   128u
#define B2L_ACM_COUNTS          300u            /* seconds for which a code counts */

enum {
	B2L_ACM_OK = 0, B2L_ACM_PARAMETER = B2L_ACM_BAD, B2L_ACM_MEMORY = -4, B2L_ACM_NOTHING = -7, B2L_ACM_CONTEXT = -8,
	B2L_ACM_REFUSED = -10, B2L_ACM_UNSUPPORTED = B2L_ACM_UNKNOWN, B2L_ACM_TOO_LONG = -20
};
/* kinds of data */
#define B2L_ACM_CODE_SHUT       5u              /* a code that is for the key store alone */
#define B2L_ACM_CODE            7u              /* a code that who has the context may read */
#define B2L_ACM_SEED            13u             /* 32 random bytes, made when first asked for: the key to hand a code over with */
#define B2L_ACM_SEED_2          14u

struct b2l_acm_datum { uint32_t kind, n; uint8_t *bytes; };
struct b2l_acm_context {
	uint8_t  name[16];
	bool     used, code;                    /* code: the right one was entered for it, */
	uint64_t until;                         /* and counts until then */
	uint64_t maker, made;                   /* whose it is, 0: of one that has left; which one it was of all */
	uint64_t lent[B2L_ACM_PROGRAMS];        /* who else has its name; 0: nobody */
	struct b2l_acm_datum data[B2L_ACM_DATA];
};
struct b2l_acm_variable { uint32_t id, n; uint8_t bytes[B2L_ACM_VARIABLE_MOST]; };
struct b2l_acm {
	const struct b2l_acm_board *board;
	struct b2l_acm_context *contexts;       /* taken with the first */
	struct b2l_acm_variable *variables;     /* and with the first of these */
	uint64_t made;                          /* contexts so far */
};

static struct b2l_acm_context *
b2l_acm_find(struct b2l_acm *a, const uint8_t name[16])
{
	for (unsigned i = 0; a->contexts != 0 && i < B2L_ACM_CONTEXTS; i++) {
		if (a->contexts[i].used && b2l_same(a->contexts[i].name, name, 16)) {
			return &a->contexts[i];
		}
	}
	return 0;
}

static void
b2l_acm_forget(struct b2l_acm *a, struct b2l_acm_datum *d)
{
	if (d->bytes != 0) {
		b2l_wipe(d->bytes, d->n);
		a->board->give(a->board->ctx, d->bytes, d->n);
	}
	b2l_wipe(d, sizeof(*d));
}

static struct b2l_acm_datum *
b2l_acm_datum(struct b2l_acm_context *c, uint32_t kind)
{
	for (unsigned i = 0; i < B2L_ACM_DATA; i++) {
		if (c->data[i].bytes != 0 && c->data[i].kind == kind) {
			return &c->data[i];
		}
	}
	return 0;
}

static void
b2l_acm_end(struct b2l_acm *a, struct b2l_acm_context *c)
{
	for (unsigned i = 0; i < B2L_ACM_DATA; i++) {
		b2l_acm_forget(a, &c->data[i]);
	}
	b2l_wipe(c, sizeof(*c));
}

/*
 * WHO was given its name by another program and looks it up: it is WHO's as well from here on, so that it outlives the one that
 * made it. Nobody says when that is over: iOS's library tells the kernel of a context's end when it is to be destroyed, and of
 * one that was only looked up it forgets its own copy and says nothing. (Until build 166 each looking up waited for an end of
 * its own: ctkd's were never over, and after some hours all 128 places were taken and no context could be made, a new code's
 * neither.)
 */
static void
b2l_acm_lend(struct b2l_acm_context *c, uint64_t who)
{
	for (unsigned i = 0; who != c->maker && i < B2L_ACM_PROGRAMS; i++) {
		if (c->lent[i] == who) {
			return;
		}
		if (c->lent[i] == 0) {
			c->lent[i] = who;
			return;
		}
	}
}

/* A place for one more: a free one, or that of the oldest whose maker has left. */
static struct b2l_acm_context *
b2l_acm_place(struct b2l_acm *a)
{
	struct b2l_acm_context *oldest = 0;

	for (unsigned i = 0; i < B2L_ACM_CONTEXTS; i++) {
		struct b2l_acm_context *c = &a->contexts[i];

		if (!c->used) {
			return c;
		}
		if (c->maker == 0 && (oldest == 0 || c->made < oldest->made)) {
			oldest = c;
		}
	}
	if (oldest != 0) {
		b2l_acm_end(a, oldest);
	}
	return oldest;
}

static int32_t
b2l_acm_create(struct b2l_acm *a, uint64_t who, struct b2l_acm_context **out)
{
	if (a->contexts == 0) {
		a->contexts = a->board->take(a->board->ctx, B2L_ACM_CONTEXTS * sizeof(a->contexts[0]));
		if (a->contexts == 0) {
			return B2L_ACM_MEMORY;
		}
	}
	struct b2l_acm_context *const c = b2l_acm_place(a);

	if (c == 0) {
		return B2L_ACM_MEMORY;
	}
	b2l_wipe(c, sizeof(*c));
	a->board->random(a->board->ctx, c->name, 16);
	c->used = true;
	c->maker = who;
	c->made = ++a->made;
	*out = c;
	return B2L_ACM_OK;
}

static int32_t
b2l_acm_keep(struct b2l_acm *a, struct b2l_acm_context *c, uint32_t kind, const uint8_t *bytes, uint32_t n)
{
	struct b2l_acm_datum *d = b2l_acm_datum(c, kind);
	uint8_t *mine;

	if (d != 0) {
		b2l_acm_forget(a, d);
	}
	for (unsigned i = 0; d == 0 && i < B2L_ACM_DATA; i++) {
		d = c->data[i].bytes == 0 ? &c->data[i] : 0;
	}
	mine = d != 0 ? a->board->take(a->board->ctx, n) : 0;
	if (mine == 0) {
		return B2L_ACM_MEMORY;
	}
	b2l_copy(mine, bytes, n);
	d->kind = kind;
	d->n = n;
	d->bytes = mine;
	return B2L_ACM_OK;
}

/* a code on its way in or out is under a key that only who can read the context's seed has */
static bool
b2l_acm_road(struct b2l_acm_context *c, uint8_t key[32])
{
	const struct b2l_acm_datum *seed = b2l_acm_datum(c, B2L_ACM_SEED);

	if (seed == 0) {
		return false;
	}
	b2l_hkdf(c->name, 16, seed->bytes, seed->n, "acm_transport", key);
	return true;
}
#define B2L_ACM_ROAD    33u     /* a 2, 16 bytes that are never the same, the code, 16 to check it with */

/* The parameters after a kind of data: {how many, {type, length, bytes} ...}. Type 14, one byte, 2: it comes so. */
static int32_t
b2l_acm_parameters(const uint8_t *in, size_t n, bool *road)
{
	size_t at = 4;
	uint32_t count;

	*road = false;
	if (n == 0) {
		return B2L_ACM_OK;
	}
	if (n < 4) {
		return B2L_ACM_PARAMETER;
	}
	count = b2l_le32(in);
	for (uint32_t i = 0; i < count; i++) {
		uint32_t type, length;

		if (n - at < 8) {
			return B2L_ACM_PARAMETER;
		}
		type = b2l_le32(in + at);
		length = b2l_le32(in + at + 4);
		at += 8;
		if (length > n - at) {
			return B2L_ACM_PARAMETER;
		}
		if (type == 14) {
			if (length != 1 || in[at] != 2) {
				return B2L_ACM_UNSUPPORTED;
			}
			*road = true;
		}
		at += length;
	}
	return B2L_ACM_OK;
}

static int32_t
b2l_acm_set(struct b2l_acm *a, struct b2l_acm_context *c, const uint8_t *in, size_t n)
{
	uint32_t kind, length;
	int32_t error;
	bool road;

	if (n < 8 || (length = b2l_le32(in + 4)) > n - 8) {
		return B2L_ACM_PARAMETER;
	}
	kind = b2l_le32(in);
	if (length > B2L_ACM_LONGEST) {
		return B2L_ACM_TOO_LONG;
	}
	error = b2l_acm_parameters(in + 8 + length, n - 8 - length, &road);
	if (error != B2L_ACM_OK) {
		return error;
	}
	if (kind == 1 || kind == B2L_ACM_CODE || kind == B2L_ACM_CODE_SHUT) {
		c->code = false;                /* another code than the one that was right */
	}
	if (length == 0) {
		struct b2l_acm_datum *d = b2l_acm_datum(c, kind);

		if (d != 0) {
			b2l_acm_forget(a, d);
		}
		return B2L_ACM_OK;
	}
	if (road) {
		uint8_t key[32], check[16], plain[B2L_CODE_LONGEST];
		const uint32_t text = length - B2L_ACM_ROAD;

		if (length < B2L_ACM_ROAD || text > sizeof(plain) || in[8] != 2 || !b2l_acm_road(c, key)) {
			return B2L_ACM_PARAMETER;
		}
		b2l_copy(plain, in + 8 + 17, text);
		b2l_gcm(key, in + 9, plain, text, true, check);
		error = !b2l_same(check, in + 8 + 17 + text, 16) ? B2L_ACM_REFUSED : text != 0 ? b2l_acm_keep(a, c, kind, plain, text) : B2L_ACM_OK;
		b2l_wipe(key, sizeof(key));
		b2l_wipe(plain, sizeof(plain));
		return error;
	}
	return b2l_acm_keep(a, c, kind, in + 8, length);
}

/* {kind (the upper half: a property of it), only its size, parameters} */
static int32_t
b2l_acm_get(struct b2l_acm *a, struct b2l_acm_context *c, const uint8_t *in, size_t n, uint8_t *out, size_t room, size_t *out_n)
{
	const struct b2l_acm_datum *d;
	uint32_t kind, size;
	int32_t error;
	bool road;

	if (n < 5) {
		return B2L_ACM_PARAMETER;
	}
	kind = b2l_le32(in);
	error = b2l_acm_parameters(in + 5, n - 5, &road);
	if (error != B2L_ACM_OK) {
		return error;
	}
	if (kind >> 16 != 0) {
		return B2L_ACM_NOTHING;
	}
	d = b2l_acm_datum(c, kind);
	if (d == 0 && (kind == B2L_ACM_SEED || kind == B2L_ACM_SEED_2)) {
		uint8_t seed[32];

		a->board->random(a->board->ctx, seed, sizeof(seed));
		error = b2l_acm_keep(a, c, kind, seed, sizeof(seed));
		b2l_wipe(seed, sizeof(seed));
		if (error != B2L_ACM_OK) {
			return error;
		}
		d = b2l_acm_datum(c, kind);
	}
	if (d == 0 || kind == B2L_ACM_CODE_SHUT) {
		return B2L_ACM_NOTHING;
	}
	size = road ? d->n + B2L_ACM_ROAD : d->n;
	if (in[4] != 0) {
		if (room < 4) {
			return B2L_ACM_PARAMETER;
		}
		b2l_put_le32(out, size);
		*out_n = 4;
		return B2L_ACM_OK;
	}
	if (room < size) {
		return B2L_ACM_PARAMETER;
	}
	if (road) {
		uint8_t key[32];

		if (!b2l_acm_road(c, key)) {
			return B2L_ACM_PARAMETER;
		}
		out[0] = 2;
		a->board->random(a->board->ctx, out + 1, 16);
		b2l_copy(out + 17, d->bytes, d->n);
		b2l_gcm(key, out + 1, out + 17, d->n, false, out + 17 + d->n);
		b2l_wipe(key, sizeof(key));
	} else {
		b2l_copy(out, d->bytes, d->n);
	}
	*out_n = size;
	return B2L_ACM_OK;
}

/* does a policy ask for what this phone cannot tell? */
static bool
b2l_acm_body(const uint8_t *policy, size_t n)
{
	static const char *const parts[] = { "iometr", "TouchID", "FaceID", "Watch", "Wrist", "Companion", "OpticID" };

	for (unsigned i = 0; i < sizeof(parts) / sizeof(parts[0]); i++) {
		size_t length = 0;

		while (parts[i][length] != 0) {
			length++;
		}
		for (size_t at = 0; at + length <= n; at++) {
			if (b2l_same(policy + at, parts[i], length)) {
				return true;
			}
		}
	}
	return false;
}

static bool
b2l_acm_counts(struct b2l_acm *a, struct b2l_acm_context *c)
{
	if (c->code && a->board->seconds(a->board->ctx) >= c->until) {
		c->code = false;
	}
	return c->code;
}

/* {policy's name, 0, ...}: one requirement, "the code was entered", and whether it is met */
static int32_t
b2l_acm_policy(struct b2l_acm *a, struct b2l_acm_context *c, const uint8_t *in, size_t n, uint8_t *out, size_t room, size_t *out_n)
{
	size_t length = 0;
	bool met;

	while (length < n && in[length] != 0) {
		length++;
	}
	if (length == 0 || length == n) {
		return B2L_ACM_PARAMETER;
	}
	if (b2l_acm_body(in, length)) {
		return B2L_ACM_UNSUPPORTED;
	}
	if (room < 24) {
		return B2L_ACM_PARAMETER;
	}
	met = b2l_acm_counts(a, c);
	b2l_put_le32(out, met);
	b2l_put_le32(out + 4, 1);               /* a requirement of the kind "the code" */
	b2l_put_le32(out + 8, met ? 2 : 1);
	b2l_put_le32(out + 12, 0);
	b2l_put_le32(out + 16, 4);              /* and what belongs to it: nothing */
	b2l_put_le32(out + 20, 0);
	*out_n = 24;
	return B2L_ACM_OK;
}

static int32_t
b2l_acm_variable(struct b2l_acm *a, bool set, const uint8_t *in, size_t n, uint8_t *out, size_t room, size_t *out_n)
{
	struct b2l_acm_variable *v = 0;
	uint32_t id;

	if (n < 4) {
		return B2L_ACM_PARAMETER;
	}
	id = b2l_le32(in);
	if (!set && id == 69) {                 /* how many contexts there may be, may be before it is said, and are */
		uint32_t used = 0;

		if (room < 26) {
			return B2L_ACM_PARAMETER;
		}
		for (unsigned i = 0; a->contexts != 0 && i < B2L_ACM_CONTEXTS; i++) {
			used += a->contexts[i].used;
		}
		b2l_wipe(out, 26);
		out[0] = B2L_ACM_CONTEXTS;
		out[2] = B2L_ACM_CONTEXTS * 3 / 4;
		out[4] = out[6] = (uint8_t)used;
		*out_n = 26;
		return B2L_ACM_OK;
	}
	if (set && a->variables == 0) {
		a->variables = a->board->take(a->board->ctx, B2L_ACM_VARIABLES * sizeof(a->variables[0]));
	}
	for (unsigned i = 0; a->variables != 0 && i < B2L_ACM_VARIABLES; i++) {
		if (a->variables[i].n != 0 && a->variables[i].id == id) {
			v = &a->variables[i];
			break;
		}
		if (set && v == 0 && a->variables[i].n == 0) {
			v = &a->variables[i];
		}
	}
	if (v == 0) {
		return set ? B2L_ACM_MEMORY : B2L_ACM_NOTHING;
	}
	if (set) {
		if (n - 4 == 0 || n - 4 > B2L_ACM_VARIABLE_MOST) {
			return B2L_ACM_PARAMETER;
		}
		v->id = id;
		v->n = (uint32_t)(n - 4);
		b2l_copy(v->bytes, in + 4, n - 4);
		return B2L_ACM_OK;
	}
	if (room < v->n) {
		return B2L_ACM_PARAMETER;
	}
	b2l_copy(out, v->bytes, v->n);
	*out_n = v->n;
	return B2L_ACM_OK;
}

/* One command: "DRCS", its number, 0, 0, 2, and what belongs to it. WHO: the program's own number. */
static int32_t
b2l_acm_command(struct b2l_acm *a, uint64_t who, const uint8_t *in, size_t n, uint8_t *out, size_t room, size_t *out_n)
{
	static const uint8_t mark[4] = { 'D', 'R', 'C', 'S' };
	struct b2l_acm_context *c = 0;
	int32_t error = B2L_ACM_OK;
	size_t need = 0;
	uint8_t number;

	*out_n = 0;
	if (n < 8 || !b2l_same(in, mark, 4)) {
		return B2L_ACM_PARAMETER;
	}
	number = in[4];
	in += 8;
	n -= 8;
	a->board->lock(a->board->ctx);
	switch (number) {
	case 0x01: case 0x24: case 0x34:        /* a new one: its name, and a byte and a number that say nothing special */
		need = number == 0x01 ? 17 : 21;
		error = room < need ? B2L_ACM_PARAMETER : b2l_acm_create(a, who, &c);
		if (error == B2L_ACM_OK) {
			b2l_wipe(out, need);
			b2l_copy(out, c->name, 16);
			if (need == 21) {
				b2l_put_le32(out + 17, 1);
			}
			*out_n = need;
		}
		goto done;
	case 0x16:                              /* asked first of all, to see whether anybody answers */
		error = room < 1 ? B2L_ACM_PARAMETER : B2L_ACM_OK;
		if (error == B2L_ACM_OK) {
			out[0] = 0;
			*out_n = 1;
		}
		goto done;
	case 0x19: case 0x2c:
		error = b2l_acm_variable(a, number == 0x2c, in, n, out, room, out_n);
		goto done;
	case 0x02: case 0x03: case 0x04: case 0x09: case 0x12: case 0x13: case 0x25: case 0x28: case 0x29: case 0x35:
		break;
	default:
		error = B2L_ACM_UNSUPPORTED;
		goto done;
	}
	if (n < 16) {
		error = B2L_ACM_PARAMETER;
		goto done;
	}
	c = b2l_acm_find(a, in);
	if (c == 0) {
		error = B2L_ACM_CONTEXT;
		goto done;
	}
	in += 16;
	n -= 16;
	switch (number) {
	case 0x02:                              /* only ever sent to destroy it, whoever else has its name */
		b2l_acm_end(a, c);
		break;
	case 0x03:
		error = b2l_acm_policy(a, c, in, n, out, room, out_n);
		break;
	case 0x04: case 0x09: {                 /* {kind of proof, ...}: is it there; take it away */
		const uint32_t kind = n >= 4 ? b2l_le32(in) : 0;
		struct b2l_acm_datum *d = kind == 13 ? b2l_acm_datum(c, B2L_ACM_CODE) : 0;

		if (n < 4 || (number == 0x04 && room < 4)) {
			error = B2L_ACM_PARAMETER;
		} else if (number == 0x04) {
			b2l_put_le32(out, kind == 1 || kind == 10 ? b2l_acm_counts(a, c) : d != 0);
			*out_n = 4;
		} else {
			c->code = c->code && kind != 1 && kind != 10;
			if (d != 0) {
				b2l_acm_forget(a, d);
			}
		}
		break;
	}
	case 0x12: case 0x25:                   /* another program has been given its name */
		need = number == 0x12 ? 5 : 9;
		if (room < need) {
			error = B2L_ACM_PARAMETER;
		} else {
			b2l_acm_lend(c, who);
			b2l_wipe(out, need);
			b2l_put_le32(out, 1);
			if (need == 9) {
				b2l_put_le32(out + 5, 1);
			}
			*out_n = need;
		}
		break;
	case 0x28:
		error = b2l_acm_set(a, c, in, n);
		break;
	case 0x29: case 0x35:
		error = b2l_acm_get(a, c, in, n, out, room, out_n);
		break;
	default:                                /* 0x13: is it there */
		break;
	}
done:
	a->board->unlock(a->board->ctx);
	return error;
}

/* A program has closed its door: what it made goes with it, but for what another was given; and that with the last of those. */
static void
b2l_acm_left(struct b2l_acm *a, uint64_t who)
{
	a->board->lock(a->board->ctx);
	for (unsigned i = 0; a->contexts != 0 && i < B2L_ACM_CONTEXTS; i++) {
		struct b2l_acm_context *c = &a->contexts[i];
		bool had = c->used && c->maker == who, left = false;

		if (had) {
			c->maker = 0;
		}
		for (unsigned j = 0; c->used && j < B2L_ACM_PROGRAMS; j++) {
			if (c->lent[j] == who) {
				c->lent[j] = 0;
				had = true;
			}
			left |= c->lent[j] != 0;
		}
		if (had && c->maker == 0 && !left) {
			b2l_acm_end(a, c);
		}
	}
	a->board->unlock(a->board->ctx);
}

/* For the key store: the code in the context of that name. */
static bool
b2l_acm_code(struct b2l_acm *a, const uint8_t name[16], uint8_t code[B2L_CODE_LONGEST], size_t *n)
{
	const struct b2l_acm_datum *d = 0;
	struct b2l_acm_context *c;

	a->board->lock(a->board->ctx);
	c = b2l_acm_find(a, name);
	if (c != 0) {
		d = b2l_acm_datum(c, B2L_ACM_CODE);
		d = d != 0 ? d : b2l_acm_datum(c, B2L_ACM_CODE_SHUT);
		d = d != 0 && d->n <= B2L_CODE_LONGEST ? d : 0;
	}
	if (d != 0) {
		b2l_copy(code, d->bytes, d->n);
		*n = d->n;
	}
	a->board->unlock(a->board->ctx);
	return d != 0;
}

/* And: the right code was entered for it. */
static void
b2l_acm_right(struct b2l_acm *a, const uint8_t name[16])
{
	struct b2l_acm_context *c;

	a->board->lock(a->board->ctx);
	c = b2l_acm_find(a, name);
	if (c != 0) {
		c->code = true;
		c->until = a->board->seconds(a->board->ctx) + B2L_ACM_COUNTS;
	}
	a->board->unlock(a->board->ctx);
}
#endif /* B2L_ACM_H */
