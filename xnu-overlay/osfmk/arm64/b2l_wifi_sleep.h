/*
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * S10 port, round 164: the radio's whole chip asleep in the dark (b2l_wifi_diag.c).
 *
 * Since round 148 its radio sleeps between beacons, but the chip never does: in a night of boot 177 it asked for its deeper
 * sleep not once, and its PCIe link was never found at rest (0 looks of 40), because a chip that has not been told anything
 * keeps itself ready for a host that may read its memory at any moment. The stock driver tells it, a second after the last
 * frame: "the host sleeps" on the control ring (0x23, data 1); the chip finishes what it has under way and answers (0x24, data
 * 1); then the PCI power state of its function goes to D3hot, and the link rests by itself. From there on nobody may touch
 * its memory, and the chip may switch off all but the radio's ear. Something for the host, and it raises a pin (WLAN_HOST_WAKE). The way back:
 * D0, its configuration as it was, and the doorbell that says "the host is ready" (doorbell 1), as after its start. These are facts from
 * Samsung's and Broadcom's published driver (GPL: nothing copied) and from the PCI specification.
 *
 * What the network sends to everybody would wake it once a second. So in the dark the firmware's own filter lets pass only what
 * is for this phone: frames to its address, who asks for its IPv4 address (ARP), and who looks for an IPv6 neighbour.
 *
 * Each way out is counted. A sleep that the clock ends, with frames there that the pin did not tell of, counts against it, and so
 * does an answer that does not come; three of them and it stays awake until the phone starts again.
 *
 * Nothing but C's own types: tests/test_wifi_sleep.py compiles this file as it is.
 */
#ifndef B2L_WIFI_SLEEP_H
#define B2L_WIFI_SLEEP_H

#include <stdint.h>

#define B2L_WS_CHIP             0x447514e4u
#define B2L_WS_H2D_MAILBOX      0x23u           /* the message types, and what is in them */
#define B2L_WS_D2H_MAILBOX      0x24u
#define B2L_WS_HOST_SLEEPS      1u
#define B2L_WS_CHIP_AGREES      1u
#define B2L_WS_HOST_READY       0x12345678u

#define B2L_WS_QUIET_MS         500u            /* nothing for this phone, before it may sleep */
#define B2L_WS_ANSWER_MS        500u            /* how long the chip's answer is waited for */
#define B2L_WS_LOOK_MS          50u             /* how often the pin is looked at */
#define B2L_WS_REST_MS          1000u           /* and when it tells by its interrupt: for what nobody calls about */
#define B2L_WS_FIRST_MS         10000u          /* the longest sleep of the trial, and while the pin has not proved itself; */
#define B2L_WS_MOST_MS          60000u          /* after that */
#define B2L_WS_FAILS            3u
#define B2L_WS_TRIAL            6u              /* this many good sleeps are the trial */

/* The chip's configuration that D3 may lose. */
static const uint16_t b2l_ws_kept[] = { 0x0c, 0x10, 0x14, 0x18, 0x1c, 0x3c, 0x80, 0xb4, 0xbc, 0xd4, 0x1b4, 0x248, 0x24c, 0x04 };
#define B2L_WS_KEPT             (sizeof(b2l_ws_kept) / sizeof(b2l_ws_kept[0]))

struct b2l_ws_io {
	void *ctx;
	uint32_t (*read)(void *ctx, uint32_t at);       /* the chip's configuration */
	void (*write)(void *ctx, uint32_t at, uint32_t value);
	void (*wait_ms)(void *ctx, unsigned ms);
};

enum b2l_ws_answer { B2L_WS_NOT_YET, B2L_WS_IN_FORCE, B2L_WS_REFUSED, B2L_WS_LOST };
enum b2l_ws_why { B2L_WS_BY_CHIP, B2L_WS_BY_FRAMES, B2L_WS_BY_DISPLAY, B2L_WS_BY_IOS, B2L_WS_BY_CLOCK, B2L_WS_BY_LINK, B2L_WS_WHYS };

struct b2l_ws {
	uint8_t answer, down, pin;      /* pin: it has told of a frame at least once */
	uint8_t fails;
	uint16_t power;                 /* where the power state is, 0: not looked for */
	uint32_t was[B2L_WS_KEPT];
	uint32_t since, times, asleep_ms, good, lost_registers, by[B2L_WS_WHYS];
};

/* The place of the power state among the chip's capabilities; 0: this is not the chip, or it has none, or it is not awake. */
static inline unsigned
b2l_ws_find(const struct b2l_ws_io *io)
{
	unsigned at;

	if (io->read(io->ctx, 0) != B2L_WS_CHIP) {
		return 0;
	}
	at = io->read(io->ctx, 0x34) & 0xfcu;
	for (unsigned n = 0; n < 16 && at >= 0x40; n++) {
		const uint32_t head = io->read(io->ctx, at);
		if ((head & 0xffu) == 1u) {
			return (io->read(io->ctx, at + 4) & 3u) == 0 ? at + 4 : 0;
		}
		at = head >> 8 & 0xfcu;
	}
	return 0;
}

/* Status halves are taken away by writing ones: written as zero. (In the header only the command's; in the PCIe capability two.) */
static inline uint32_t
b2l_ws_value(unsigned at, uint32_t was)
{
	return at == 0x04 || at == 0xb4 || at == 0xbc ? was & 0xffffu : was;
}

/* 1: it is awake, with its configuration as it was. 0: it is not there any more. */
static inline int
b2l_ws_up(struct b2l_ws *w, const struct b2l_ws_io *io)
{
	uint32_t state = 0;

	if (!w->down) {
		return 1;
	}
	for (unsigned tries = 0; tries < 10; tries++) {
		state = io->read(io->ctx, w->power);
		if (state != UINT32_MAX) {
			io->write(io->ctx, w->power, (state & 0xffffu & ~0x103u) | 0x8000u);    /* D0, no more PME, its mark taken away */
		}
		io->wait_ms(io->ctx, 10);                                                       /* PCI: 10 ms from D3hot */
		state = io->read(io->ctx, w->power);
		if (state != UINT32_MAX && (state & 3u) == 0 && io->read(io->ctx, 0) == B2L_WS_CHIP) {
			break;
		}
		state = UINT32_MAX;
	}
	if (state == UINT32_MAX) {
		return 0;
	}
	w->lost_registers = 0;
	for (unsigned i = 0; i < B2L_WS_KEPT; i++) {            /* the command is the last one: memory only when it is where it was */
		const unsigned at = b2l_ws_kept[i];
		const uint32_t want = b2l_ws_value(at, w->was[i]);
		if (b2l_ws_value(at, io->read(io->ctx, at)) != want) {
			w->lost_registers += at != 0x04u;       /* (that one was changed here) */
			io->write(io->ctx, at, want);
			if (b2l_ws_value(at, io->read(io->ctx, at)) != want) {
				return 0;
			}
		}
	}
	w->down = 0;
	return 1;
}

/* After the chip's answer. 1: it sleeps. 0: it would not, and is as it was. -1: it is not there any more. */
static inline int
b2l_ws_down(struct b2l_ws *w, const struct b2l_ws_io *io)
{
	uint32_t state;

	for (unsigned i = 0; i < B2L_WS_KEPT; i++) {
		w->was[i] = io->read(io->ctx, b2l_ws_kept[i]);
		if (w->was[i] == UINT32_MAX) {
			return -1;
		}
	}
	state = io->read(io->ctx, w->power);
	if ((state & 3u) != 0) {
		return -1;
	}
	w->down = 1;
	io->write(io->ctx, 0x04, w->was[B2L_WS_KEPT - 1] & 0xffffu & ~4u);      /* it writes no more memory of the phone's */
	/* it may say "PME" from here, where it can: the pin says it as well */
	state = (state & 0xffffu & ~0x8003u) | 3u | ((io->read(io->ctx, w->power - 4u) >> 30 & 1u) != 0 ? 0x100u : 0);
	io->write(io->ctx, w->power, state);
	io->wait_ms(io->ctx, 10);
	state = io->read(io->ctx, w->power);
	if (state != UINT32_MAX && (state & 3u) == 3u) {
		return 1;
	}
	return b2l_ws_up(w, io) ? 0 : -1;
}

/* How long this sleep may last at most. */
static inline uint32_t
b2l_ws_most(const struct b2l_ws *w)
{
	return w->pin && w->answer == B2L_WS_IN_FORCE ? B2L_WS_MOST_MS : B2L_WS_FIRST_MS;
}

/* One more thing that did not go as it should. 1: that was the last one. */
static inline int
b2l_ws_failed(struct b2l_ws *w)
{
	if (++w->fails < B2L_WS_FAILS) {
		return 0;
	}
	w->answer = B2L_WS_REFUSED;
	return 1;
}

/*
 * A sleep has ended: after `ms', by `why', and `frames' of them were there. 1 when `answer' has just been given.
 * The clock's ends are how it is known that the pin works at all: frames there and the pin low is a phone that would not hear.
 */
static inline int
b2l_ws_ended(struct b2l_ws *w, uint32_t ms, enum b2l_ws_why why, unsigned frames)
{
	w->times++;
	w->asleep_ms += ms;
	w->by[why]++;
	if (why == B2L_WS_BY_CHIP && frames != 0) {
		w->pin = 1;
	}
	if (why == B2L_WS_BY_CLOCK && frames != 0) {
		return b2l_ws_failed(w);
	}
	w->good++;
	if (w->good % 32u == 0 && w->fails != 0) {
		w->fails--;             /* a frame in the very moment of the clock's end is no fault of the pin's */
	}
	if (w->answer != B2L_WS_NOT_YET || w->good < B2L_WS_TRIAL) {
		return 0;
	}
	w->answer = B2L_WS_IN_FORCE;
	return 1;
}

/*
 * What "pkt_filter_add" is given: id, type 0 (a pattern), not turned round, the offset, the size, the mask, the pattern. Returns
 * its length. 0: to this phone's address (the bit for a group is not set); 1: ARP, somebody asks for `ip'; 2: IPv6, somebody
 * looks for a neighbour (the groups 33:33:ff:...), whichever of the phone's addresses it is.
 */
#define B2L_WS_FILTERS          3u
#define B2L_WS_FILTER_ID        164u
#define B2L_WS_FILTER_ARP       1u              /* (left out while the chip answers by itself: round 171) */
#define B2L_WS_ARP_MODE         0x19u           /* it is an agent, answers who asks, learns the phone's own */
#define B2L_WS_FILTER_ROOM      84u

static inline unsigned
b2l_ws_filter(unsigned n, const uint8_t ip[4], uint8_t out[B2L_WS_FILTER_ROOM])
{
	static const uint8_t size[B2L_WS_FILTERS] = { 1, 30, 3 }, offset[B2L_WS_FILTERS] = { 0, 12, 0 };
	uint8_t *const mask = out + 20, *const pattern = mask + size[n];

	for (unsigned i = 0; i < B2L_WS_FILTER_ROOM; i++) {
		out[i] = 0;
	}
	out[0] = (uint8_t)(B2L_WS_FILTER_ID + n);
	out[12] = offset[n];
	out[16] = size[n];
	if (n == 0) {
		mask[0] = 1;
	} else if (n == 1) {
		mask[0] = mask[1] = 0xff;
		pattern[0] = 0x08;
		pattern[1] = 0x06;
		for (unsigned i = 0; i < 4; i++) {
			mask[26 + i] = 0xff;
			pattern[26 + i] = ip[i];
		}
	} else {
		mask[0] = mask[1] = mask[2] = 0xff;
		pattern[0] = pattern[1] = 0x33;
		pattern[2] = 0xff;
	}
	return 20u + 2u * size[n];
}
#endif
