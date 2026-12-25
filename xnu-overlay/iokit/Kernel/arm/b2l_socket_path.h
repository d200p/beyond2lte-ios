/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * S10 port, round 151: the switch on the USB socket's data wires.
 *
 * After every restart from TWRP the cable had to be pulled and put back before a PC saw the phone. In 25 boots the
 * controller offered itself from the first second and no PC ever answered before a person had touched the cable (boot 160:
 * the charger lost its voltage at 120 s, had it back at 121, the first bus reset came then).
 *
 * D+ and D- go through the MAX77705, the chip of the charger and the gauge, whose USB block (I2C 0x25) has a switch: open,
 * USB, UART. The stock kernel that runs under TWRP opens it when it goes down (its MUIC driver's shutdown) and then resets
 * that block. The chip closes it by itself for a cable that comes, not for one that is there already, and no one else did.
 *
 * So: with a voltage in the socket and no PC heard, the switch is read, and closed to USB when it is not. If it was closed
 * and still nobody speaks, the chip is asked to look at the cable again (what the stock driver calls charger detection),
 * and the last time its USB block is reset, as the stock kernel does whenever it goes down. Three times for a cable at
 * the most, and none once a PC has been heard on it. When the cable goes the switch gets back what it had: that is the state
 * from which the chip closes it by itself. A wall charger's cable (its data wires joined) is left alone.
 *
 * Commands to that block (the register and command numbers are facts of the stock kernel, drivers/muic and drivers/ccic):
 * the number and its byte from 0x21 on, then 0 to 0x41; bit 7 of 0x02 says that the answer is there, and it is read from
 * 0x51: the number again, and what was asked. 0x05 reads the switch, 0x06 writes it, 0x01 and 0x02 the detection's.
 *
 * Nothing here knows the kernel: tests/test_socket_path.py runs it against a made-up chip. One struct, used by the battery
 * driver's timer alone.
 */
#ifndef B2L_SOCKET_PATH_H
#define B2L_SOCKET_PATH_H

#include <stdbool.h>
#include <stdint.h>

#define B2L_PATH_ADDR           0x25
#define B2L_PATH_USB            0x09    /* both wires to USB */
#define B2L_PATH_WIRES          0x3f    /* the bits of the two wires; the others stay as they are found */
#define B2L_PATH_TRIES          3u      /* for one cable */
#define B2L_PATH_FIRST_MS       1500u   /* from the voltage to the first look: a PC that is there has spoken by then */
#define B2L_PATH_AGAIN_MS       6000u
#define B2L_PATH_ANSWER_MS      3000u   /* the stock driver's */
#define B2L_PATH_LOOK_MS        20u     /* while an answer is waited for */
#define B2L_PATH_SETTLE_MS      1500u   /* after a reset of the block, or a detection */

enum { B2L_PATH_REST = 0, B2L_PATH_ASK, B2L_PATH_CLOSE, B2L_PATH_CHECK, B2L_PATH_DETECT_ASK, B2L_PATH_DETECT, B2L_PATH_SETTLE,
       B2L_PATH_GIVE_BACK };

struct b2l_path {
	/* the bus: true when it worked. write: the register, then its bytes */
	bool (*read)(void *ctx, uint8_t reg, uint8_t *to, unsigned n);
	bool (*write)(void *ctx, const uint8_t *bytes, unsigned n);
	void (*say)(void *ctx, const char *what, uint8_t a, uint8_t b);
	void *ctx;
	bool only_look;                 /* reads and says, writes nothing to the switch */
	uint8_t step;
	uint8_t tries;
	bool heard;                     /* a PC spoke on this cable */
	bool settled;                   /* the reading asked for is the one after a detection or a reset */
	bool ours;                      /* the switch is as this put it, and `had` is what it was */
	uint8_t had;
	uint64_t cable_ms, next_ms, sent_ms;
};

static inline bool
b2l_path_command(struct b2l_path *p, uint64_t now, uint8_t number, bool has, uint8_t value, uint8_t step)
{
	const uint8_t send[3] = { 0x21, number, value }, end[2] = { 0x41, 0 };

	p->sent_ms = now;
	p->step = step;
	return p->write(p->ctx, send, has ? 3 : 2) && p->write(p->ctx, end, 2);
}

static inline void
b2l_path_rest(struct b2l_path *p, uint64_t now)
{
	p->step = B2L_PATH_REST;
	p->next_ms = now + B2L_PATH_AGAIN_MS;
}

/* The answer to `number`: 1 with its byte, 0 not yet, -1 none, another's, or the bus failed. */
static inline int
b2l_path_answer(struct b2l_path *p, uint64_t now, uint8_t number, uint8_t *value)
{
	uint8_t state = 0, answer[2] = { 0, 0 };

	if (p->read(p->ctx, 0x02, &state, 1) && (state & 0x80) != 0) {
		if (p->read(p->ctx, 0x51, answer, 2) && answer[0] == number) {
			*value = answer[1];
			return 1;
		}
		p->say(p->ctx, "the chip answered something else", number, answer[0]);
		return -1;
	}
	if (now - p->sent_ms < B2L_PATH_ANSWER_MS) {
		return 0;
	}
	p->say(p->ctx, "the chip does not answer", number, state);
	return -1;
}

/*
 * A step, from the timer. volts: the socket has a voltage; pc: a PC is heard on the cable. Milliseconds until it wants to be
 * called again, 0: whenever the timer comes by.
 */
static inline unsigned
b2l_path_step(struct b2l_path *p, uint64_t now, bool volts, bool pc)
{
	uint8_t v = 0, seen[2] = { 0, 0 };
	int r;

	p->heard = volts && (p->heard || pc);
	if (!volts) {
		p->tries = 0;
		p->cable_ms = 0;
		if (p->step != B2L_PATH_REST && p->step != B2L_PATH_GIVE_BACK) {
			p->step = B2L_PATH_REST;
		}
	} else if (p->cable_ms == 0) {
		p->cable_ms = now != 0 ? now : 1;
		p->next_ms = now + B2L_PATH_FIRST_MS;
	}
	switch (p->step) {
	case B2L_PATH_REST:
		if (!volts) {
			if (p->ours) {
				p->ours = false;
				(void)b2l_path_command(p, now, 0x06, true, p->had, B2L_PATH_GIVE_BACK);
				return B2L_PATH_LOOK_MS;
			}
			return 0;
		}
		if (p->heard || p->tries >= B2L_PATH_TRIES || now < p->next_ms) {
			return 0;
		}
		/* 0x02 to 0x05 are the block's events: read, they are gone, and an old answer with them */
		if (!p->read(p->ctx, 0x02, &v, 1) || !p->read(p->ctx, 0x08, &seen[0], 1) || !p->read(p->ctx, 0x0a, &seen[1], 1)) {
			p->tries++;
			b2l_path_rest(p, now);
			p->say(p->ctx, "the chip's USB block is not heard", 0, 0);
			return 0;
		}
		if ((seen[0] & 0x83) == 0x83) {
			p->tries = B2L_PATH_TRIES;
			p->say(p->ctx, "a wall charger's cable: the data wires are left alone", seen[0], seen[1]);
			return 0;
		}
		p->tries++;
		p->settled = false;
		p->say(p->ctx, "a cable with a voltage and no PC heard", seen[0], seen[1]);
		if (!b2l_path_command(p, now, 0x05, false, 0, B2L_PATH_ASK)) {
			b2l_path_rest(p, now);
		}
		return B2L_PATH_LOOK_MS;
	case B2L_PATH_ASK:
		r = b2l_path_answer(p, now, 0x05, &v);
		if (r == 0) {
			return B2L_PATH_LOOK_MS;
		}
		if (r < 0) {
			b2l_path_rest(p, now);
			return 0;
		}
		if (p->only_look) {
			p->say(p->ctx, "the switch, only looked at", v, v);
			p->tries = B2L_PATH_TRIES;
			b2l_path_rest(p, now);
			return 0;
		}
		if ((v & B2L_PATH_WIRES) != B2L_PATH_USB) {
			if (!p->ours) {
				p->had = v;
			}
			p->ours = true;
			p->say(p->ctx, "the switch was not on USB: closed now", v,
			    (uint8_t)((v & ~B2L_PATH_WIRES) | B2L_PATH_USB));
			if (!b2l_path_command(p, now, 0x06, true, (uint8_t)((v & ~B2L_PATH_WIRES) | B2L_PATH_USB), B2L_PATH_CLOSE)) {
				b2l_path_rest(p, now);
			}
			return B2L_PATH_LOOK_MS;
		}
		if (p->settled) {
			p->say(p->ctx, "the data wires go to USB", v, p->had);
			b2l_path_rest(p, now);
			return 0;
		}
		if (p->tries >= B2L_PATH_TRIES) {
			static const uint8_t reset[2] = { 0x80, 0x0f };

			p->say(p->ctx, "the switch is on USB and no PC speaks: the chip's USB block is reset", v, v);
			(void)p->write(p->ctx, reset, 2);
			p->sent_ms = now;
			p->step = B2L_PATH_SETTLE;
			return B2L_PATH_SETTLE_MS;
		}
		p->say(p->ctx, "the switch is on USB and no PC speaks: the chip looks at the cable again", v, v);
		if (!b2l_path_command(p, now, 0x01, false, 0, B2L_PATH_DETECT_ASK)) {
			b2l_path_rest(p, now);
		}
		return B2L_PATH_LOOK_MS;
	case B2L_PATH_CLOSE:
	case B2L_PATH_GIVE_BACK:
		r = b2l_path_answer(p, now, 0x06, &v);
		if (r == 0) {
			return B2L_PATH_LOOK_MS;
		}
		if (r < 0 || p->step == B2L_PATH_GIVE_BACK) {
			b2l_path_rest(p, now);
			return 0;
		}
		if (!b2l_path_command(p, now, 0x05, false, 0, B2L_PATH_CHECK)) {
			b2l_path_rest(p, now);
		}
		return B2L_PATH_LOOK_MS;
	case B2L_PATH_CHECK:
		r = b2l_path_answer(p, now, 0x05, &v);
		if (r == 0) {
			return B2L_PATH_LOOK_MS;
		}
		if (r > 0) {
			p->say(p->ctx, (v & B2L_PATH_WIRES) == B2L_PATH_USB ? "the data wires go to USB" : "the switch did not follow", v, p->had);
		}
		b2l_path_rest(p, now);
		return 0;
	case B2L_PATH_DETECT_ASK:
		r = b2l_path_answer(p, now, 0x01, &v);
		if (r == 0) {
			return B2L_PATH_LOOK_MS;
		}
		if (r < 0 || !b2l_path_command(p, now, 0x02, true, (uint8_t)(v | 3), B2L_PATH_DETECT)) {
			b2l_path_rest(p, now);
			return 0;
		}
		return B2L_PATH_LOOK_MS;
	case B2L_PATH_DETECT:
		r = b2l_path_answer(p, now, 0x02, &v);
		if (r == 0) {
			return B2L_PATH_LOOK_MS;
		}
		p->sent_ms = now;
		p->step = B2L_PATH_SETTLE;
		return B2L_PATH_SETTLE_MS;
	case B2L_PATH_SETTLE:
		if (now - p->sent_ms < B2L_PATH_SETTLE_MS) {
			return B2L_PATH_LOOK_MS;
		}
		if (p->heard) {
			b2l_path_rest(p, now);
			return 0;
		}
		/* after either the switch may be open again: read once more, and closed if it is */
		p->settled = true;
		(void)p->read(p->ctx, 0x02, &v, 1);
		if (!b2l_path_command(p, now, 0x05, false, 0, B2L_PATH_ASK)) {
			b2l_path_rest(p, now);
		}
		return B2L_PATH_LOOK_MS;
	default:
		b2l_path_rest(p, now);
		return 0;
	}
}

#endif /* B2L_SOCKET_PATH_H */
