/* SPDX-License-Identifier: BSD-2-Clause
 * Round 158: the screen seen, and a finger and the keys moved, over the USB serial port (docs/usb-bringup.md, "The phone
 * from the PC"). Here is what needs no kernel: the owner's key, the commands, where the finger is and when, and how a
 * picture goes out between two pieces of the log. b2l_usb_gadget.c does the rest; tests/test_usb_gadget.py runs both.
 *
 * Whoever holds the cable of a phone with this open sees and does what its owner can. So it answers only to a key which
 * is in no public build: the slot below is empty, scripts/attach-remote-key.py fills it in an image on the owner's
 * computer, and with an empty one nothing opens. Neither the key nor what is on the screen is ever written to the log.
 */
#ifndef B2L_USB_REMOTE_H
#define B2L_USB_REMOTE_H
#include <stdbool.h>
#include <stdint.h>

#define B2L_REMOTE_KEY_BYTES    32u
#define B2L_REMOTE_MAGIC_INIT   { 'B', '2', 'L', '-', 'U', 'S', 'B', '-', 'O', 'W', 'N', 'E', 'R', '-', 'K', '1' }

struct b2l_remote_slot {
	uint8_t magic[16];                      /* how the script finds it; the kernel never compares it */
	uint8_t key[B2L_REMOTE_KEY_BYTES];      /* all zero: none */
};
_Static_assert(sizeof(struct b2l_remote_slot) == 48, "the slot's layout is the script's too");

static inline int
b2l_remote_digit(char c)
{
	return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}

/* Whether these 64 digits are the slot's key. An empty slot has none; how long it takes does not say where they differ. */
static inline bool
b2l_remote_opens(const volatile struct b2l_remote_slot *slot, const char *digits)
{
	unsigned any = 0, other = 0;

	for (unsigned i = 0; i < 2 * B2L_REMOTE_KEY_BYTES; i++) {
		if (b2l_remote_digit(digits[i]) < 0) {
			return false;
		}
	}
	if (digits[2 * B2L_REMOTE_KEY_BYTES] != 0) {
		return false;
	}
	for (unsigned i = 0; i < B2L_REMOTE_KEY_BYTES; i++) {
		const unsigned have = slot->key[i];

		any |= have;
		other |= have ^ (unsigned)(b2l_remote_digit(digits[2 * i]) << 4 | b2l_remote_digit(digits[2 * i + 1]));
	}
	return any != 0 && other == 0;
}

/* ---- what is asked for ---- */

enum b2l_remote_kind { B2L_REMOTE_TOUCH, B2L_REMOTE_PRESS, B2L_REMOTE_WAIT, B2L_REMOTE_SCREEN, B2L_REMOTE_CODE, B2L_REMOTE_VAULT };
#define B2L_REMOTE_CODE_MOST    128u    /* bytes of an unlock code, or of what the vault is asked */

struct b2l_remote_act {
	uint8_t  kind;
	uint8_t  number;        /* PRESS: b2l_hid_key()'s; SCREEN: one pixel out of so many, each way */
	uint16_t x0, y0, x1, y1;        /* TOUCH: 0 to 4095 across what iOS shows */
	uint16_t apart0, apart1;        /* TOUCH, round 176: two fingers side by side, so far apart; 0 and 0: one */
	uint32_t ms;            /* the way from one place to the other, or how long a key or nothing lasts */
	uint32_t hold;          /* TOUCH: and then still, before it leaves */
};

#define B2L_REMOTE_NUMBERS 8u

/* The numbers of a line, one or more blanks between them; how many, or -1 for anything else. */
static inline int
b2l_remote_numbers(const char *s, uint32_t out[B2L_REMOTE_NUMBERS])
{
	int n = 0;

	for (;;) {
		uint32_t v = 0;
		unsigned digits = 0;

		while (*s == ' ') {
			s++;
		}
		if (*s == 0) {
			return n;
		}
		for (; *s >= '0' && *s <= '9'; s++) {
			v = v * 10 + (uint32_t)(*s - '0');
			if (++digits > 5) {
				return -1;
			}
		}
		if (digits == 0 || (*s != 0 && *s != ' ') || n == (int)B2L_REMOTE_NUMBERS) {
			return -1;
		}
		out[n++] = v;
	}
}

static inline bool
b2l_remote_same(const char *a, const char *b)
{
	while (*a != 0 && *a == *b) {
		a++;
		b++;
	}
	return *a == *b;
}

/* A pixel's middle among 0 to 4095. */
static inline uint16_t
b2l_remote_place(uint32_t at, uint32_t size)
{
	return (uint16_t)(((uint64_t)at * 2 + 1) * 4095 / (2ull * size));
}

/*
 * tap X Y [MS]                         a finger there for so long, 60 ms without it
 * swipe X Y X Y [MS [HOLD]]            from the first to the second in MS, 300 without it; HOLD ms still at the end
 * pinch X Y X Y FROM TO [MS [HOLD]]    two fingers side by side, FROM and in the end TO pixels apart, their middle on its way like
 *                                      a swipe's: as far apart as before it tilts a map, with the middle still it makes it larger
 * press power|louder|quieter|action|home [MS]
 *                                      a key, 100 ms without it
 * wait MS
 * screen [N]                           a picture of what iOS shows, one pixel out of N each way, 2 without it
 * code CODE                            the phone's unlock code (round 177): until it is entered, here or on the phone, there are neither
 *                                      pictures nor fingers
 * vault [on | off | paper | key NUMBER]   files sealed under that code (round 179, docs/vault.md)
 *
 * Places are in the picture's own pixels, width x height. NULL: understood; else what is wrong with it.
 */
static inline const char *
b2l_remote_parse(const char *verb, char *arg, uint32_t width, uint32_t height, struct b2l_remote_act *act)
{
	uint32_t v[B2L_REMOTE_NUMBERS] = { 0 };
	const bool tap = b2l_remote_same(verb, "tap"), swipe = b2l_remote_same(verb, "swipe"), pinch = b2l_remote_same(verb, "pinch");

	*act = (struct b2l_remote_act){ 0 };
	if (b2l_remote_same(verb, "press")) {
		static const char *const keys[] = { "power", "louder", "quieter", "action", 0, "home" };     /* b2l_hid_key()'s */
		char *rest = arg;
		int n;

		while (*rest != 0 && *rest != ' ') {
			rest++;
		}
		n = b2l_remote_numbers(rest, v);
		if (*rest != 0) {
			*rest = 0;
		}
		act->kind = B2L_REMOTE_PRESS;
		act->ms = n == 1 ? v[0] : 100;
		while (act->number < 6 && (keys[act->number] == 0 || !b2l_remote_same(arg, keys[act->number]))) {
			act->number++;
		}
		return act->number == 6 || n < 0 || n > 1 || act->ms < 30 || act->ms > 5000 ? "press power|louder|quieter|action|home [30 to 5000 ms]" : 0;
	}
	if (b2l_remote_same(verb, "code") || b2l_remote_same(verb, "vault")) {
		const bool code = *verb == 'c';
		unsigned length = 0;

		while (arg[length] != 0 && length <= B2L_REMOTE_CODE_MOST) {
			length++;
		}
		act->kind = code ? B2L_REMOTE_CODE : B2L_REMOTE_VAULT;
		return (code && length == 0) || length > B2L_REMOTE_CODE_MOST ? code ? "code CODE" : "vault [on | off | paper | key NUMBER]" : 0;
	}
	const int n = b2l_remote_numbers(arg, v);

	if (b2l_remote_same(verb, "wait")) {
		act->kind = B2L_REMOTE_WAIT;
		act->ms = v[0];
		return n != 1 || v[0] > 30000 ? "wait [0 to 30000 ms]" : 0;
	}
	if (b2l_remote_same(verb, "screen")) {
		act->kind = B2L_REMOTE_SCREEN;
		act->number = n == 1 ? (uint8_t)(v[0] > 8 ? 0 : v[0]) : 2;
		return n < 0 || n > 1 || act->number == 0 ? "screen [1 to 8]" : 0;
	}
	if (!tap && !swipe && !pinch) {
		return "not a command";
	}
	if (width == 0 || height == 0) {
		return "no picture yet";
	}
	if (tap ? n != 2 && n != 3 : swipe ? n < 4 || n > 6 : n < 6) {
		return tap ? "tap X Y [MS]" : swipe ? "swipe X Y X Y [MS [HOLD]]" : "pinch X Y X Y FROM TO [MS [HOLD]]";
	}
	if (pinch) {
		const uint32_t from = v[4], to = v[5];

		/* (neither finger outside, and never the two on one place) */
		if (from < 40 || to < 40 || from > width || to > width || v[0] < from / 2 || v[2] < to / 2 || v[0] + from / 2 >= width || v[2] + to / 2 >= width) {
			return "outside the picture, or less than 40 pixels apart";
		}
		act->apart0 = (uint16_t)((uint64_t)from * 4095 / width);
		act->apart1 = (uint16_t)((uint64_t)to * 4095 / width);
		v[4] = n > 6 ? v[6] : 300;
		v[5] = v[7];
	}
	act->kind = B2L_REMOTE_TOUCH;
	act->ms = tap ? 0 : n > 4 ? v[4] : 300;
	act->hold = tap ? (n > 2 ? v[2] : 60) : n > (pinch ? 7 : 5) ? v[5] : 0;
	if (tap) {
		v[2] = v[0];
		v[3] = v[1];
	}
	if (v[0] >= width || v[2] >= width || v[1] >= height || v[3] >= height) {
		return "outside the picture";
	}
	if (act->ms > 10000 || act->hold > 10000 || act->ms + act->hold < 20) {
		return "20 to 10000 ms";
	}
	act->x0 = b2l_remote_place(v[0], width);
	act->y0 = b2l_remote_place(v[1], height);
	act->x1 = b2l_remote_place(v[2], width);
	act->y1 = b2l_remote_place(v[3], height);
	return 0;
}

/* Where the finger is so long after it came down; false once it has left. */
static inline bool
b2l_remote_finger(const struct b2l_remote_act *act, uint64_t ms, int *x, int *y)
{
	const int64_t part = ms < act->ms ? (int64_t)ms : (int64_t)act->ms, whole = act->ms ? (int64_t)act->ms : 1;

	*x = act->x0 + (int)(((int64_t)act->x1 - act->x0) * part / whole);
	*y = act->y0 + (int)(((int64_t)act->y1 - act->y0) * part / whole);
	if (act->ms == 0) {
		*x = act->x1;
		*y = act->y1;
	}
	return ms < (uint64_t)act->ms + act->hold;
}

/* How far each of two fingers is from their middle then; 0: there is one. */
static inline int
b2l_remote_apart(const struct b2l_remote_act *act, uint64_t ms)
{
	const int64_t part = ms < act->ms ? (int64_t)ms : (int64_t)act->ms, whole = act->ms ? (int64_t)act->ms : 1;

	return (act->ms == 0 ? act->apart1 : act->apart0 + (int)(((int64_t)act->apart1 - act->apart0) * part / whole)) / 2;
}

/* ---- a picture on its way ---- */

struct b2l_remote_shot {
	char           head[96];
	uint32_t       head_len;
	const uint8_t *data;
	uint32_t       len;
	uint32_t       at;      /* the next byte to send, the head and the end counted; 0 with len 0: no picture */
};

/* The line's end after it, and never a whole number of packets: the PC's driver hands over what it has at a short one. */
static inline uint32_t
b2l_remote_shot_total(const struct b2l_remote_shot *s)
{
	const uint32_t n = s->head_len + s->len + 2;

	return n % 64 ? n : n + 1;
}

static inline uint32_t
b2l_remote_shot_fill(struct b2l_remote_shot *s, volatile uint8_t *out, uint32_t cap)
{
	const uint32_t total = b2l_remote_shot_total(s);
	uint32_t n = 0;

	for (; n < cap && s->at < total; n++, s->at++) {
		const uint32_t at = s->at;

		out[n] = at < s->head_len ? (uint8_t)s->head[at] : at - s->head_len < s->len ? s->data[at - s->head_len] :
		    at == s->head_len + s->len ? '\r' : '\n';
	}
	return n;
}
#endif /* B2L_USB_REMOTE_H */
