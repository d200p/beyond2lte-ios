/* SPDX-License-Identifier: BSD-2-Clause
 * Round 172: a file from the PC over the USB serial port (docs/usb-bringup.md, "A file from the PC"), for the installer of .ipa
 * files or for Files. Here is what needs no kernel: what is asked for, and the bytes between the USB driver, which must not wait
 * for a disk, and the thread that writes them. b2l_usb_gadget.c has both, b2l_usb_send.c the files; tests/test_usb_gadget.py runs it.
 */
#ifndef B2L_USB_SEND_H
#define B2L_USB_SEND_H
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#define B2L_SEND_NAME   255u            /* bytes of a name, at most */
#define B2L_SEND_MOST   (8ull << 30)

struct b2l_send_ask {
	uint32_t name;                  /* the first bytes that come are the file's name, so many: it is not in the line, nor in the log */
	uint64_t size;                  /* and then so many of the file */
	uint32_t sum;                   /* CRC-32 of all of them, the name's too */
};

/* "NAME-BYTES FILE-BYTES SUM", the sum in eight hexadecimal digits. NULL: understood; else what is wrong with it. */
static inline const char *
b2l_send_parse(const char *s, struct b2l_send_ask *ask)
{
	uint64_t v[2] = { 0, 0 };
	uint32_t sum = 0;

	for (unsigned i = 0; i < 2; i++, s++) {
		unsigned digits = 0;

		for (; *s >= '0' && *s <= '9'; s++) {
			v[i] = v[i] * 10 + (uint64_t)(*s - '0');
			if (++digits > 12) {
				return "a file too large";
			}
		}
		if (digits == 0 || *s != ' ') {
			return "send NAME-BYTES FILE-BYTES SUM";
		}
	}
	for (unsigned i = 0; i < 8; i++, s++) {
		const char c = *s;

		if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) {
			return "send NAME-BYTES FILE-BYTES SUM";
		}
		sum = sum << 4 | (uint32_t)(c <= '9' ? c - '0' : c - 'a' + 10);
	}
	if (*s != 0) {
		return "send NAME-BYTES FILE-BYTES SUM";
	}
	if (v[0] == 0 || v[0] > B2L_SEND_NAME) {
		return "a name of 1 to 255 bytes";
	}
	if (v[1] == 0 || v[1] > B2L_SEND_MOST) {
		return "a file of 1 byte to 8 GB";
	}
	*ask = (struct b2l_send_ask){ .name = (uint32_t)v[0], .size = v[1], .sum = sum };
	return 0;
}

/* A name that is one file's in the folder it is put in: no way out of it, nothing hidden, no byte a line cannot have. */
static inline bool
b2l_send_name(const char *name, uint32_t n)
{
	if (n == 0 || n > B2L_SEND_NAME || name[0] == '.') {
		return false;
	}
	for (uint32_t i = 0; i < n; i++) {
		if ((uint8_t)name[i] < 0x20 || name[i] == '/' || name[i] == 0x7f) {
			return false;
		}
	}
	return true;
}

/* The bytes on their way: one puts, another takes, neither waits for a lock. `room' is a power of two. */
struct b2l_send_ring {
	uint8_t *bytes;
	uint32_t room;
	uint64_t put, took;             /* since the beginning */
};

static inline uint32_t
b2l_send_free(const struct b2l_send_ring *r)
{
	return r->room - (uint32_t)(r->put - __atomic_load_n(&r->took, __ATOMIC_ACQUIRE));
}

/* (whoever calls has looked that there is room for them) */
static inline void
b2l_send_put(struct b2l_send_ring *r, const uint8_t *from, uint32_t n)
{
	const uint32_t at = (uint32_t)(r->put & (r->room - 1)), first = n < r->room - at ? n : r->room - at;

	memcpy(r->bytes + at, from, first);
	memcpy(r->bytes, from + first, n - first);
	__atomic_store_n(&r->put, r->put + n, __ATOMIC_RELEASE);
}

/* What lies in one piece at the front, `most' of it: b2l_send_took() when it is done with. */
static inline uint32_t
b2l_send_look(const struct b2l_send_ring *r, uint32_t most, const uint8_t **bytes)
{
	const uint64_t have = __atomic_load_n(&r->put, __ATOMIC_ACQUIRE) - r->took;
	const uint32_t at = (uint32_t)(r->took & (r->room - 1));
	uint32_t n = r->room - at;

	n = n < most ? n : most;
	*bytes = r->bytes + at;
	return have < n ? (uint32_t)have : n;
}

static inline void
b2l_send_took(struct b2l_send_ring *r, uint32_t n)
{
	__atomic_store_n(&r->took, r->took + n, __ATOMIC_RELEASE);
}

/* ---- one file, from the driver's side to the disk ---- */

/* b2l_usb_send.c. One file at a time; each answers 0 or an error. The name only when all of it is there (NULL: it is not). */
int b2l_send_open(uint64_t size);
int b2l_send_write(uint64_t at, const void *bytes, uint32_t n);
int b2l_send_close(const char *name, uint32_t name_bytes);

#define B2L_SEND_PIECE          (256u * 1024u)  /* of one write */
#define B2L_SEND_DAMAGED        (-1)            /* besides the errors of errno.h */
#define B2L_SEND_STOPPED        (-2)

enum { B2L_SEND_NONE, B2L_SEND_OPENING, B2L_SEND_GOING, B2L_SEND_OVER };
enum { B2L_SEND_MORE, B2L_SEND_WAIT, B2L_SEND_END };

struct b2l_send {
	int state;                      /* OPENING and NONE from the driver, GOING and OVER from the thread */
	bool stop;                      /* the driver: no more will come */
	int error;                      /* once OVER; 0: all of it is there */
	uint32_t sum;                   /* of what was taken */
	struct b2l_send_ask ask;
	struct b2l_send_ring ring;
	char name[B2L_SEND_NAME];
};

static inline int
b2l_send_state(const struct b2l_send *s)
{
	return __atomic_load_n(&s->state, __ATOMIC_ACQUIRE);
}

/* (the last thing the thread does to it: the driver may use it anew from here on) */
static inline int
b2l_send_over(struct b2l_send *s, int error)
{
	s->error = error;
	__atomic_store_n(&s->state, B2L_SEND_OVER, __ATOMIC_RELEASE);
	return B2L_SEND_END;
}

/* The thread's next step. It says nothing: the driver does, from what is left here. */
static inline int
b2l_send_step(struct b2l_send *s)
{
	const bool stopped = __atomic_load_n(&s->stop, __ATOMIC_ACQUIRE);       /* (before what there is: nothing comes after it) */
	const uint64_t at = s->ring.took;
	const uint8_t *bytes;
	uint32_t n;
	int error;

	if (b2l_send_state(s) == B2L_SEND_OPENING) {
		if ((error = b2l_send_open(s->ask.size)) != 0) {
			return b2l_send_over(s, error);
		}
		__atomic_store_n(&s->state, B2L_SEND_GOING, __ATOMIC_RELEASE);
		return B2L_SEND_MORE;
	}
	if (at == s->ask.name + s->ask.size) {
		if (s->sum != s->ask.sum) {
			(void)b2l_send_close(NULL, 0);
			return b2l_send_over(s, B2L_SEND_DAMAGED);
		}
		return b2l_send_over(s, b2l_send_close(s->name, s->ask.name));
	}
	n = b2l_send_look(&s->ring, at < s->ask.name ? s->ask.name - (uint32_t)at : B2L_SEND_PIECE, &bytes);
	if (n == 0) {
		if (!stopped) {
			return B2L_SEND_WAIT;
		}
		(void)b2l_send_close(NULL, 0);
		return b2l_send_over(s, B2L_SEND_STOPPED);
	}
	s->sum = (uint32_t)crc32(s->sum, bytes, n);
	if (at < s->ask.name) {
		memcpy(s->name + at, bytes, n);
		error = at + n < s->ask.name || b2l_send_name(s->name, s->ask.name) ? 0 : EINVAL;
	} else {
		error = b2l_send_write(at - s->ask.name, bytes, n);
	}
	if (error != 0) {
		(void)b2l_send_close(NULL, 0);
		return b2l_send_over(s, error);
	}
	b2l_send_took(&s->ring, n);
	return B2L_SEND_MORE;
}

/* b2l_usb_send.c: a thread that takes these steps to the end, and what tells it that there is more. */
int b2l_send_begin(struct b2l_send *s);
void b2l_send_wake(struct b2l_send *s);
#endif /* B2L_USB_SEND_H */
