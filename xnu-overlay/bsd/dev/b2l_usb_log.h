/* SPDX-License-Identifier: BSD-2-Clause
 * Round 115: the console's ring (arm64/b2l_persistent_log.c) as the USB serial
 * port reads it: a place in it, moved on as bytes go out, put back when a
 * transfer never reached the PC. Plain C, checked by tests/test_usb_gadget.py.
 */
#ifndef B2L_USB_LOG_H
#define B2L_USB_LOG_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define B2L_USB_LOG_WAIT 16u    /* fills a byte reserved but not written yet is waited for, then taken as dropped */

struct b2l_usb_log {
	uint64_t at;            /* the next byte to send */
	uint64_t from;          /* where the transfer under way began */
	uint64_t lost;          /* overwritten before the PC took them */
	uint64_t holes;         /* dropped by the console itself */
	uint32_t waited;
	uint32_t unsaid;        /* lost and not said to the PC yet */
};

struct b2l_usb_log_source {
	uint64_t (*end)(void);
	int (*read)(uint64_t position, uint8_t *byte);
	uint64_t kept;          /* how many bytes back from the end are still there */
};

/* Up to cap bytes of the log into out, LF as CR LF; how many. */
static inline uint32_t
b2l_usb_log_fill(struct b2l_usb_log *l, const struct b2l_usb_log_source *s, volatile uint8_t *out, uint32_t cap)
{
	uint64_t end = s->end(), oldest = end > s->kept ? end - s->kept : 0;
	uint32_t n = 0;

	if (l->at < oldest) {
		uint64_t gone = oldest - l->at;

		l->lost += gone;
		l->unsaid = gone > UINT32_MAX - l->unsaid ? UINT32_MAX : l->unsaid + (uint32_t)gone;
		l->at = oldest;
		l->waited = 0;
	}
	l->from = l->at;
	while (l->at < end && n + 2 <= cap) {
		uint8_t c = 0;

		if (!s->read(l->at, &c)) {
			if (l->waited < B2L_USB_LOG_WAIT) {
				l->waited++;
				break;
			}
			l->holes++;     /* and the rest of the hole without waiting again */
			l->at++;
			continue;
		}
		l->waited = 0;
		if (c == '\n') {
			out[n++] = '\r';
		}
		out[n++] = c;
		l->at++;
	}
	return n;
}

/* The transfer under way did not get there: the same bytes again next time. */
static inline void
b2l_usb_log_again(struct b2l_usb_log *l)
{
	l->at = l->from;
}

/* From the oldest byte kept, on purpose: not a loss. */
static inline void
b2l_usb_log_rewind(struct b2l_usb_log *l, const struct b2l_usb_log_source *s)
{
	uint64_t end = s->end();

	l->at = l->from = end > s->kept ? end - s->kept : 0;
	l->waited = 0;
}
#endif
