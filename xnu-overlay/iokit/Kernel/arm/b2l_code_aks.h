/* SPDX-License-Identifier: BSD-2-Clause
 * The unlock code as iOS asks for it: AppleKeyStore's calls, answered from b2l_code.h (docs/passcode.md). Part of
 * b2l_aks_core.c, asked before the answers of a phone without a code; without one it answers only what those refuse, and
 * leaves the rest to them, byte for byte.
 *
 * keybagd changes a code, on a device without a Secure Enclave, in four calls: 15 prepares it and names a new bag, 3 gives
 * the bag's bytes, which it writes into its own file, 5 puts it in force, 4 drops the name. The calls' shapes are facts read
 * from iOS 27.2.1; Scion's docs/ios27/KEYSTORE.md has them for 27.0.1.
 */
#ifndef B2L_CODE_AKS_H
#define B2L_CODE_AKS_H
#include "b2l_code.h"
#include "b2l_acm.h"

#define B2L_VAULT_CLASS 7u              /* after the first unlock */

static struct b2l_code the_code;
static struct b2l_acm the_acm;
static uint32_t code_on;                /* the_code has been read */

static inline bool
code_there(void)
{
	return __atomic_load_n(&code_on, __ATOMIC_ACQUIRE) != 0;
}

void
b2l_aks_acm_start(const struct b2l_acm_board *board)
{
	the_acm.board = board;
}

int32_t
b2l_aks_acm_command(uint64_t who, const void *in, size_t n, void *out, size_t room, size_t *out_n)
{
	return b2l_acm_command(&the_acm, who, (const uint8_t *)in, n, (uint8_t *)out, room, out_n);
}

void
b2l_aks_acm_left(uint64_t who)
{
	b2l_acm_left(&the_acm, who);
}

void
b2l_aks_code_start(const struct b2l_code_board *board, bool forget)
{
	struct b2l_code_look look;

	b2l_code_start(&the_code, board);
	b2l_code_look(&the_code, &look);
	if (forget && look.code) {
		const enum b2l_code_answer answer = b2l_code_forget(&the_code);

		board->say(board->ctx, answer == B2L_CODE_DONE ? "FORGOTTEN, as the boot arguments ask: what it protected is lost" :
		    "THE BOOT ARGUMENTS ASK TO FORGET IT, AND THE DISK DOES NOT TAKE THAT", answer, 0);
		b2l_code_look(&the_code, &look);
	}
	board->say(board->ctx, !look.code ? "none is set: as before" : look.wait != 0 ? "set, and asked for; wrong ones, and seconds to wait" :
	    "set, and asked for; wrong ones so far", look.wrong, look.wait);
	__atomic_store_n(&code_on, 1, __ATOMIC_RELEASE);
}

bool
b2l_aks_code_locked(void)
{
	struct b2l_code_look look;

	if (!code_there()) {
		return false;
	}
	b2l_code_look(&the_code, &look);
	return look.locked;
}

bool
b2l_aks_code_set(void)
{
	struct b2l_code_look look;

	if (!code_there()) {
		return false;
	}
	b2l_code_look(&the_code, &look);
	return look.code;
}

static enum b2l_aks_result
code_result(enum b2l_code_answer answer)
{
	switch (answer) {
	case B2L_CODE_DONE: return B2L_AKS_SUCCESS;
	case B2L_CODE_WRONG: return B2L_AKS_NOT_PERMITTED;
	case B2L_CODE_WAIT: return B2L_AKS_WAIT;
	case B2L_CODE_NO_MEMORY: return B2L_AKS_NO_MEMORY;
	case B2L_CODE_DISK: return B2L_AKS_DISK;
	case B2L_CODE_BAD: break;
	}
	return B2L_AKS_BAD_ARGUMENT;
}

enum b2l_aks_result
b2l_aks_code_enter(const void *code, size_t n)
{
	return !code_there() ? B2L_AKS_UNSUPPORTED : code_result(b2l_code_enter(&the_code, (const uint8_t *)code, n, false));
}

_Static_assert(B2L_ITEM_HEAD + 8 + 32 == 52, "b2l_item_room(32), as b2l_vault.h has it");

enum b2l_aks_result
b2l_aks_code_vault(bool wrap, uint8_t key[32], uint8_t item[52])
{
	uint8_t out[B2L_ITEM_MOST];
	enum b2l_code_answer answer;
	size_t n = 0;

	if (!code_there()) {
		return B2L_AKS_UNSUPPORTED;
	}
	if (wrap) {
		return code_result(b2l_code_wrap(&the_code, B2L_VAULT_CLASS, key, 32, item));
	}
	if (!b2l_code_wrapped(item, 52) || item[4] != B2L_VAULT_CLASS) {
		return B2L_AKS_BAD_ARGUMENT;
	}
	answer = b2l_code_unwrap(&the_code, item, 52, out, &n);
	if (answer == B2L_CODE_DONE && n == 32) {
		b2l_copy(key, out, 32);
	}
	b2l_wipe(out, sizeof(out));
	return answer == B2L_CODE_BAD ? B2L_AKS_LOST : answer == B2L_CODE_DONE && n != 32 ? B2L_AKS_BAD_ARGUMENT : code_result(answer);
}

/* ---- DER: a SET of SEQUENCE { UTF8String, INTEGER }, the shorter and the smaller first ---- */

struct code_der { uint8_t *out; size_t n; };

static void
code_der_add(struct code_der *d, const char *key, uint32_t value)
{
	uint8_t *p = d->out + d->n;
	uint32_t length = 0, bytes = 1;

	while (key[length] != 0) {
		length++;
	}
	while (bytes < 5 && (uint64_t)value >> (8 * bytes - 1) != 0) {
		bytes++;
	}
	p[0] = 0x30;
	p[1] = (uint8_t)(4 + length + bytes);
	p[2] = 0x0c;
	p[3] = (uint8_t)length;
	b2l_copy(p + 4, key, length);
	p[4 + length] = 2;
	p[5 + length] = (uint8_t)bytes;
	for (uint32_t i = 0; i < bytes; i++) {
		p[6 + length + i] = (uint8_t)((uint64_t)value >> (8 * (bytes - 1 - i)));
	}
	d->n += 6 + length + bytes;
}

static enum b2l_aks_result
code_der_end(struct code_der *d, const struct b2l_aks_call *c, struct b2l_aks_reply *r)
{
	r->structure[0] = 0x31;
	r->structure[1] = (uint8_t)(d->n - 2);          /* never more than 127 */
	if (c->structure_output_capacity < d->n) {
		return B2L_AKS_NO_SPACE;
	}
	r->structure_size = d->n;
	return B2L_AKS_SUCCESS;
}

/* the number that KEY has in such a set */
static bool
code_der_find(const uint8_t *in, size_t n, const char *key, uint32_t *value)
{
	size_t at = 2, end, length = 0;

	while (key[length] != 0) {
		length++;
	}
	if (n < 2 || in[0] != 0x31) {
		return false;
	}
	if (in[1] == 0x81 && n >= 3) {
		at = 3;
	}
	end = at + (size_t)(at == 3 ? in[2] : in[1]);
	if (end > n || (at == 2 && in[1] > 127)) {
		return false;
	}
	while (end - at >= 2 && in[at] == 0x30 && in[at + 1] < 128 && in[at + 1] <= end - at - 2) {
		const uint8_t *p = in + at + 2;
		const size_t size = in[at + 1];

		if (size >= 2 && p[0] == 0x0c && p[1] == length && size >= 4 + length && b2l_same(p + 2, key, length)) {
			const uint8_t bytes = p[3 + length];
			uint64_t all = 0;

			if (p[2 + length] != 2 || bytes == 0 || bytes > 5 || size != 4 + length + (size_t)bytes || (p[4 + length] & 0x80) != 0) {
				return false;
			}
			for (uint8_t i = 0; i < bytes; i++) {
				all = all << 8 | p[4 + length + i];
			}
			*value = all > 0xffffffffu ? 0xffffffffu : (uint32_t)all;
			return true;
		}
		at += 2 + size;
	}
	return false;
}

/* ---- the calls ---- */

/* A code that is passed as an address in the program and a length; FORM: it is the name of a context that has it. */
static bool
code_fetch(const struct b2l_aks_caller *who, uint64_t address, uint64_t length, bool form, uint8_t code[B2L_CODE_LONGEST], size_t *n)
{
	uint8_t name[16];

	*n = 0;
	if (length == 0) {
		return true;
	}
	if (form) {
		return length == 16 && who->fetch(who->ctx, address, name, 16) && the_acm.board != 0 && b2l_acm_code(&the_acm, name, code, n);
	}
	if (length > B2L_CODE_LONGEST || !who->fetch(who->ctx, address, code, (size_t)length)) {
		return false;
	}
	*n = (size_t)length;
	return true;
}

/* 42: {how many, {length, bytes, up to a multiple of 4} ...}: the code, and the name of the context that is to have it */
static enum b2l_aks_result
code_verify(const struct b2l_aks_caller *who, const struct b2l_aks_call *c, bool set)
{
	uint8_t list[4 + 4 + B2L_CODE_LONGEST + 4 + 64], code[B2L_CODE_LONGEST], name[16];
	enum b2l_aks_result result = B2L_AKS_BAD_ARGUMENT;
	size_t n = 0, at, code_n = 0;
	uint32_t count, length;
	bool named = false, form = c->scalar_input_count >= 5 && c->scalar_input[4] != 0;

	if (c->scalar_input_count >= 4 && c->scalar_input[2] != 0) {
		n = c->scalar_input[3] <= sizeof(list) ? (size_t)c->scalar_input[3] : 0;
		if (n == 0 || !who->fetch(who->ctx, c->scalar_input[2], list, n)) {
			return B2L_AKS_BAD_ARGUMENT;
		}
	} else if (c->structure_input_size != 0 && c->structure_input_size <= sizeof(list)) {
		n = c->structure_input_size;
		b2l_copy(list, c->structure_input, n);
	}
	if (n < 8) {
		return B2L_AKS_BAD_ARGUMENT;
	}
	count = b2l_le32(list);
	length = b2l_le32(list + 4);
	if (count == 0 || length > n - 8) {
		goto out;
	}
	if (form) {
		if (length != 16 || the_acm.board == 0 || !b2l_acm_code(&the_acm, list + 8, code, &code_n)) {
			goto out;
		}
	} else if (length <= B2L_CODE_LONGEST) {
		b2l_copy(code, list + 8, length);
		code_n = length;
	} else {
		goto out;
	}
	at = 8 + ((size_t)length + 3) / 4 * 4;
	if (count >= 2 && at + 4 + 16 <= n && b2l_le32(list + at) == 16) {
		b2l_copy(name, list + at + 4, 16);
		named = true;
	}
	if (!set) {                             /* none is set: nothing is what is right, and no context has had a code */
		result = code_n == 0 ? B2L_AKS_SUCCESS : B2L_AKS_NOT_PERMITTED;
		goto out;
	}
	result = code_result(b2l_code_enter(&the_code, code, code_n, true));
	if (result == B2L_AKS_SUCCESS && named && the_acm.board != 0) {
		b2l_acm_right(&the_acm, name);
	}
out:
	b2l_wipe(list, sizeof(list));
	b2l_wipe(code, sizeof(code));
	return result;
}

/* 15: [1] a new bag, please; [3] [4] the code there was, [5] [6] the one there is to be */
static enum b2l_aks_result
code_prepare(const struct b2l_aks_caller *who, const struct b2l_aks_call *c, struct b2l_aks_reply *r)
{
	uint8_t old[B2L_CODE_LONGEST], code[B2L_CODE_LONGEST];
	enum b2l_aks_result result = B2L_AKS_BAD_ARGUMENT;
	size_t old_n, code_n;
	uint32_t handle = 0;

	if (c->scalar_input_count < 7 || c->scalar_output_capacity < 1) {
		return B2L_AKS_BAD_ARGUMENT;
	}
	if (c->scalar_input[0] != 0 || c->scalar_input[1] == 0) {
		return B2L_AKS_UNSUPPORTED;     /* another bag than the phone's; or in one step, which nobody asks for */
	}
	if (code_fetch(who, c->scalar_input[3], c->scalar_input[4], false, old, &old_n) &&
	    code_fetch(who, c->scalar_input[5], c->scalar_input[6], false, code, &code_n)) {
		result = code_result(b2l_code_prepare(&the_code, old, old_n, code, code_n, &handle));
	}
	b2l_wipe(old, sizeof(old));
	b2l_wipe(code, sizeof(code));
	if (result == B2L_AKS_SUCCESS) {
		r->scalars[0] = handle;
		r->scalar_count = 1;
	}
	return result;
}

/* false: this one is answered as on a phone without a code */
static bool
code_answer(const struct b2l_aks_caller *who, const struct b2l_aks_call *c, struct b2l_aks_reply *r, enum b2l_aks_result *result)
{
	const uint8_t *in = (const uint8_t *)c->structure_input;
	const uint64_t *a = c->scalar_input;
	const uint32_t handle = c->scalar_input_count != 0 && a[0] <= 0xffffffffu ? (uint32_t)a[0] : 0;
	struct code_der der = { r->structure, 2 };
	struct b2l_code_look look;
	uint8_t code[B2L_CODE_LONGEST];
	size_t n = 0;

	b2l_code_look(&the_code, &look);
	switch (c->selector) {
	case 3: case 4: case 5:                 /* the bag that 15 named; any other: as before */
		if (!b2l_code_is_coming(&the_code, handle)) {
			return false;
		}
		break;
	case 9: case 15: case 30: case 42: case 8: case 32: case 102:
		if (!who->may) {                /* an app: it neither tries codes nor locks the phone */
			*result = B2L_AKS_NOT_PERMITTED;
			return look.code || c->selector == 15;
		}
		break;
	default:
		break;
	}
	*result = B2L_AKS_SUCCESS;
	switch (c->selector) {
	case 3:                                 /* for keybagd's file: nobody reads it back, and there is no key in it */
		if (c->structure_output_capacity < 64) {
			*result = B2L_AKS_NO_SPACE;
			return true;
		}
		b2l_copy(r->structure, "B2L bag: see .b2l-code", 22);
		r->structure_size = 64;
		return true;
	case 4:
		b2l_code_forget_coming(&the_code, handle);
		return true;
	case 5:
		*result = !who->may ? B2L_AKS_NOT_PERMITTED : code_result(b2l_code_change(&the_code, handle));
		return true;
	case 15:
		*result = code_prepare(who, c, r);
		return true;
	case 105:                               /* a change is over: all of it was in 5 */
		return true;
	case 31:
		if (c->scalar_input_count != 1) {
			*result = B2L_AKS_BAD_ARGUMENT;
			return true;
		}
		code_der_add(&der, "bd", 0);
		code_der_add(&der, "gp", look.grace);
		code_der_add(&der, "mua", look.most);
		*result = code_der_end(&der, c, r);
		return true;
	case 42:
		*result = code_verify(who, c, look.code);
		return true;
	case 11:                                /* wrapped while there was a code: whether or not there is one now */
		if (!b2l_code_wrapped(in, c->structure_input_size)) {
			return false;
		}
		*result = code_result(b2l_code_unwrap(&the_code, in, c->structure_input_size, code, &n));
		if (*result == B2L_AKS_BAD_ARGUMENT) {
			*result = B2L_AKS_LOST;
		} else if (*result == B2L_AKS_SUCCESS && c->structure_output_capacity < n) {
			*result = B2L_AKS_NO_SPACE;
		} else if (*result == B2L_AKS_SUCCESS) {
			b2l_copy(r->structure, code, n);
			r->structure_size = n;
		}
		b2l_wipe(code, B2L_ITEM_MOST);
		return true;
	default:
		break;
	}
	if (!look.code) {
		return false;
	}
	switch (c->selector) {
	case 7:
		if (c->scalar_input_count != 1 || c->scalar_output_capacity != 1) {
			return false;
		}
		r->scalars[0] = (look.locked ? 1 : 0) | (look.since_start ? 4 : 0);
		r->scalar_count = 1;
		return true;
	case 8: case 32:
		b2l_code_lock(&the_code);
		return true;
	case 9:                                 /* handle, the code's address and length, 1: they are of a context's name */
		if (c->scalar_input_count < 3 || !code_fetch(who, a[1], a[2], c->scalar_input_count > 3 && a[3] == 1, code, &n)) {
			*result = B2L_AKS_BAD_ARGUMENT;
		} else {
			*result = code_result(b2l_code_enter(&the_code, code, n, false));
		}
		b2l_wipe(code, sizeof(code));
		return true;
	case 10:
		if (c->scalar_input_count < 2 || a[1] < B2L_CLASS_FIRST || a[1] > B2L_CLASS_LAST) {
			return false;                   /* none of the keychain's: as before */
		}
		if (c->structure_input_size == 0 || c->structure_input_size > B2L_ITEM_MOST) {
			*result = B2L_AKS_BAD_ARGUMENT;
		} else if (c->structure_output_capacity < b2l_item_room(c->structure_input_size)) {
			*result = B2L_AKS_NO_SPACE;
		} else {
			*result = code_result(b2l_code_wrap(&the_code, (uint32_t)a[1], in, c->structure_input_size, r->structure));
			if (*result == B2L_AKS_SUCCESS) {
				r->structure_size = b2l_item_room(c->structure_input_size);
				if (c->scalar_output_capacity != 0) {
					r->scalars[0] = a[1];
					r->scalar_count = 1;
				}
			}
		}
		return true;
	case 17: case 35:
		if (c->scalar_input_count != 1 || c->scalar_output_capacity != 0) {
			return false;
		}
		code_der_add(&der, "sb", look.wait);
		code_der_add(&der, "ss", (look.locked ? 1 : 0) | (look.since_start ? 4 : 0));
		code_der_add(&der, "sfa", look.wrong);
		code_der_add(&der, "sls", look.locked ? 1 : 0);
		*result = code_der_end(&der, c, r);
		return true;
	case 26: case 100:                      /* handle, (26: what for,) for how long */
		n = c->selector == 26 ? 2 : 1;
		*result = c->scalar_input_count > n && b2l_code_hold(&the_code, a[n]) ? B2L_AKS_SUCCESS : B2L_AKS_NOT_PERMITTED;
		return true;
	case 27: case 101:
		b2l_code_let_go(&the_code);
		return true;
	case 30: {
		uint32_t grace, most;
		const bool g = code_der_find(in, c->structure_input_size, "gp", &grace), m = code_der_find(in, c->structure_input_size, "mua", &most);

		*result = code_result(b2l_code_keep(&the_code, g ? &grace : 0, m ? &most : 0));
		return true;
	}
	case 40:
		if (c->scalar_output_capacity < 1) {
			return false;
		}
		r->scalar_count = 1;
		return true;
	case 102: case 103:                     /* has it been told that the code was entered for the first time? */
		if (c->selector == 102) {
			__atomic_store_n(&the_code.told_first, true, __ATOMIC_RELAXED);
		} else if (c->scalar_output_capacity < 1) {
			return false;
		} else {
			r->scalars[0] = __atomic_load_n(&the_code.told_first, __ATOMIC_RELAXED);
			r->scalar_count = 1;
		}
		return true;
	default:
		return false;
	}
}

enum b2l_aks_result
b2l_aks_call(struct b2l_aks_client *s, const struct b2l_aks_caller *who, const struct b2l_aks_call *c, struct b2l_aks_reply *r)
{
	enum b2l_aks_result result;

	if (code_there() && s != 0 && who != 0 && c != 0 && r != 0 && s->opened && !s->closed && c->scalar_input_count <= B2L_AKS_MAX_SCALARS &&
	    c->scalar_output_capacity <= B2L_AKS_MAX_SCALARS && (c->scalar_input_count == 0 || c->scalar_input != 0) &&
	    c->structure_input_size <= B2L_AKS_MAX_STRUCTURE && (c->structure_input_size == 0 || c->structure_input != 0)) {
		clear_reply(r);
		if (code_answer(who, c, r, &result)) {
			if (result != B2L_AKS_SUCCESS) {
				clear_reply(r);
			}
			return result;
		}
	}
	return b2l_aks_dispatch(s, c, r);
}
#endif /* B2L_CODE_AKS_H */
