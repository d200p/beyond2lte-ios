/* SPDX-License-Identifier: BSD-2-Clause
 * S10 port, round 149: iOS's Bluetooth Low Energy scans, said to the phone's chip in the standard commands.
 *
 * An iPhone's chip has several receivers ("cores"), and bluetoothd starts a scan with two commands of the maker's:
 * 0xfe37, one receiver's parameters, and 0xfe29, the receivers to turn on or off. The S10's chip does not know them,
 * and the H4 worker answered "done" in its place (round 128, where an empty answer stopped bluetoothd). So iOS
 * believed in 317 scans in boot 157 and the chip never made one: in no boot was a device heard. No watch, sensor, tag
 * or headphones that show up by themselves could be found.
 *
 * The two carry what the standard commands carry (Bluetooth Core Specification, Vol 4, Part E, 7.8.64 and 7.8.65),
 * and a little more:
 *
 *   0xfe37  own address type, filter policy, PHYs, (its own flags), receiver, then for each PHY: type, interval,
 *           window, (one more of its own)               -> 0x2041 LE Set Extended Scan Parameters
 *   0xfe29  on (bit 0), PHYs, duplicates filtered, (its own), receivers, (two more)
 *                                                       -> 0x2042 LE Set Extended Scan Enable
 *
 * One command becomes one command, so the chip's credits stay right, and the answer iOS gets is the chip's own, under
 * the name it asked with. The S10 has one receiver: of the parameters given since the last scan the ones that listen
 * for the greatest part of the time are kept, and the scan is active if one of them is. iOS stops a scan before it
 * changes it, as the standard wants (its path for other makers' chips is the same code).
 *
 * And the mask of LE events (0x2001): Apple's leaves out the extended advertising report, which an iPhone's chip gives
 * in a form of its own (0xfd23 asks for it; this chip refuses). Without that bit the chip would hear and say nothing.
 * bluetoothd reads the standard report too, field by field as the specification has it.
 *
 * Whole H4 packets, type byte first. Nothing here waits or allocates. Host test: tests/test_bt_lescan.py.
 */
#ifndef B2L_BT_LESCAN_H
#define B2L_BT_LESCAN_H
#include <stdint.h>
#include <string.h>

#define B2L_LESCAN_PARAMETERS_IOS 0xfe37u
#define B2L_LESCAN_ENABLE_IOS     0xfe29u
#define B2L_LESCAN_PARAMETERS     0x2041u
#define B2L_LESCAN_ENABLE         0x2042u
#define B2L_LE_EVENT_MASK         0x2001u
#define B2L_LESCAN_ANSWER         16u     /* bytes of the answer iOS gets when the chip did it */

struct b2l_bt_lescan {
	uint16_t interval, window;      /* the best given since the last scan (0.625 ms) */
	uint8_t active;                 /* ... and whether one of them asks the devices for more */
	uint8_t parameters, enables;    /* translated and not answered yet */
	uint8_t first[2];               /* the first parameter byte of each, given back as before */
	uint8_t on;                     /* the last enable asked for a scan */
	uint32_t asked, done, refused;  /* scans asked, begun by the chip, refused (either command) */
	uint8_t why;                    /* the chip's last refusal */
	/* round 164, b2l_bt_rest.h: in the dark a scan listens for a tenth of the time at most */
	uint8_t low;                    /* now: so for what iOS asks from here on */
	uint8_t chip_low;               /* the chip has less than was asked */
	uint8_t once;                   /* each device is reported once */
	uint8_t body[8];                /* the last parameters as they were asked, in the standard form */
};

#define B2L_LESCAN_LOW_INTERVAL   480u    /* 300 ms */
#define B2L_LESCAN_LOW_WINDOW     48u     /* 30 ms */

/* Whether a command is one of this file's: it must be whole before it goes to the chip. */
static inline int
b2l_bt_lescan_mine(unsigned op)
{
	return op == B2L_LESCAN_PARAMETERS_IOS || op == B2L_LESCAN_ENABLE_IOS || op == B2L_LE_EVENT_MASK;
}

static inline unsigned
b2l_bt_lescan_le16(const uint8_t *p)
{
	return p[0] | (unsigned)p[1] << 8;
}

/* Whether what was asked is more than a tenth of the time. */
static inline int
b2l_bt_lescan_capped(const struct b2l_bt_lescan *s)
{
	return b2l_bt_lescan_le16(s->body + 6) * (B2L_LESCAN_LOW_INTERVAL / B2L_LESCAN_LOW_WINDOW) > b2l_bt_lescan_le16(s->body + 4);
}

/* The parameters for the chip, as asked or for the dark: eight bytes. */
static inline void
b2l_bt_lescan_body(const struct b2l_bt_lescan *s, uint8_t *q)
{
	memcpy(q, s->body, 8);
	if (s->low && b2l_bt_lescan_capped(s)) {
		q[4] = (uint8_t)B2L_LESCAN_LOW_INTERVAL;
		q[5] = (uint8_t)(B2L_LESCAN_LOW_INTERVAL >> 8);
		q[6] = (uint8_t)B2L_LESCAN_LOW_WINDOW;
		q[7] = 0;
	}
}

/* Two commands of our own (b2l_bt_rest.h): the parameters once more, and the scan off or on. */
static inline unsigned
b2l_bt_lescan_again(const struct b2l_bt_lescan *s, uint8_t *p)
{
	p[0] = 1;
	p[1] = (uint8_t)B2L_LESCAN_PARAMETERS;
	p[2] = (uint8_t)(B2L_LESCAN_PARAMETERS >> 8);
	p[3] = 8;
	b2l_bt_lescan_body(s, p + 4);
	return 12;
}

static inline unsigned
b2l_bt_lescan_switch(const struct b2l_bt_lescan *s, int on, uint8_t *p)
{
	memset(p, 0, 10);
	p[0] = 1;
	p[1] = (uint8_t)B2L_LESCAN_ENABLE;
	p[2] = (uint8_t)(B2L_LESCAN_ENABLE >> 8);
	p[3] = 6;
	p[4] = on != 0;
	p[5] = on != 0 && s->once;
	return 10;
}

/* A whole command of iOS's (`len` bytes at `p`). Rewritten in place where it is one of ours; returns its new length,
 * never more than it had. A form this does not know goes as it is, and the chip refuses it. */
static inline unsigned
b2l_bt_lescan_out(struct b2l_bt_lescan *s, uint8_t *p, unsigned len)
{
	if (len < 4 || p[0] != 1 || len != 4u + p[3]) {
		return len;
	}
	const unsigned op = b2l_bt_lescan_le16(p + 1);
	uint8_t *q = p + 4;
	const unsigned n = p[3];

	if (op == B2L_LE_EVENT_MASK && n == 8) {
		q[1] |= 1u << 4;                /* bit 12: LE Extended Advertising Report */
		return len;
	}
	if (op == B2L_LESCAN_PARAMETERS_IOS && n >= 5) {
		const uint8_t phys = q[2];
		const unsigned each = 7, many = (phys & 1u) + (phys >> 1 & 1u) + (phys >> 2 & 1u);
		if (many == 0 || n != 5 + each * many || s->parameters == 255) {
			return len;
		}
		/* the PHYs share one antenna here: the first's (1M, where every device can be heard) speaks for all */
		const unsigned interval = b2l_bt_lescan_le16(q + 6), window = b2l_bt_lescan_le16(q + 8);
		if (window >= 4 && interval >= window &&
		    (s->window == 0 || (uint64_t)window * s->interval > (uint64_t)s->window * interval)) {
			s->interval = (uint16_t)interval;
			s->window = (uint16_t)window;
		}
		s->active |= q[5] == 1;
		s->first[0] = q[0];
		s->parameters++;
		const unsigned i = s->window ? s->interval : 0x10, w = s->window ? s->window : 0x10;   /* the standard's own */
		p[1] = (uint8_t)B2L_LESCAN_PARAMETERS;
		p[2] = (uint8_t)(B2L_LESCAN_PARAMETERS >> 8);
		p[3] = 8;
		q[2] = 1;                       /* own address and policy stay where they are */
		q[3] = s->active;
		q[4] = (uint8_t)i;
		q[5] = (uint8_t)(i >> 8);
		q[6] = (uint8_t)w;
		q[7] = (uint8_t)(w >> 8);
		memcpy(s->body, q, 8);
		b2l_bt_lescan_body(s, q);
		s->chip_low = s->low && b2l_bt_lescan_capped(s);
		return 12;
	}
	if (op == B2L_LESCAN_ENABLE_IOS && n == 9 && s->enables != 255) {
		const uint8_t on = q[0] & 1, once = q[2] != 0;
		s->first[1] = q[0];
		s->enables++;
		s->on = on;
		s->asked += on;
		s->once = once;
		s->interval = s->window = 0;    /* the next scan's parameters begin anew */
		s->active = 0;
		p[1] = (uint8_t)B2L_LESCAN_ENABLE;
		p[2] = (uint8_t)(B2L_LESCAN_ENABLE >> 8);
		p[3] = 6;
		q[0] = on;
		q[1] = once;
		memset(q + 2, 0, 4);            /* until it is stopped */
		return 10;
	}
	return len;
}

/* A whole event of the chip's (`len` bytes at `p`, room for `room`). The answer to a translated command is given the
 * name iOS asked with; returns the new length. */
static inline unsigned
b2l_bt_lescan_in(struct b2l_bt_lescan *s, uint8_t *p, unsigned len, unsigned room)
{
	unsigned op, status, credits;
	if (len < 7 || p[0] != 4 || room < B2L_LESCAN_ANSWER) {
		return len;
	}
	if (p[1] == 0x0e) {             /* Command Complete: credits, opcode, status */
		credits = p[3];
		op = b2l_bt_lescan_le16(p + 4);
		status = p[6];
	} else if (p[1] == 0x0f) {      /* Command Status: status, credits, opcode */
		status = p[3];
		credits = p[4];
		op = b2l_bt_lescan_le16(p + 5);
	} else {
		return len;
	}
	uint8_t first;
	if (op == B2L_LESCAN_PARAMETERS && s->parameters) {
		s->parameters--;
		op = B2L_LESCAN_PARAMETERS_IOS;
		first = s->first[0];
	} else if (op == B2L_LESCAN_ENABLE && s->enables) {
		s->enables--;
		op = B2L_LESCAN_ENABLE_IOS;
		first = s->first[1];
		s->done += status == 0 && s->on;
	} else {
		return len;             /* iOS's own standard command, or not one of these */
	}
	p[1] = 0x0e;
	p[3] = (uint8_t)credits;
	p[4] = (uint8_t)op;
	p[5] = (uint8_t)(op >> 8);
	p[6] = (uint8_t)status;
	if (status) {                   /* a refusal is a refusal, in the form bluetoothd takes from this chip */
		s->refused++;
		s->why = (uint8_t)status;
		p[2] = 4;
		return 7;
	}
	p[2] = B2L_LESCAN_ANSWER - 3;   /* the form its reader has taken since round 128 */
	p[7] = first;
	memset(p + 8, 0, B2L_LESCAN_ANSWER - 8);
	return B2L_LESCAN_ANSWER;
}
#endif
