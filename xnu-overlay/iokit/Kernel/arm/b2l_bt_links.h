/* SPDX-License-Identifier: BSD-2-Clause
 * S10 port, round 136: the life of each Bluetooth link, said as it happens.
 *
 * Boot 139, in a car: the link ended about nine seconds after the phone
 * joined the car's Wi-Fi, and only iOS's own log (read later, from the
 * recovery) said that it was for silence -- the supervision timeout -- and
 * that the car's last sign was eight seconds earlier. The kernel's log had
 * "ended 1" in a sum half a minute later. The H4 worker of B2LBluetooth.cpp
 * sees the event and both directions' data; this keeps, a link, when it was
 * made and when data last passed each way, and words the events that say how
 * a link is doing: made, failed, ended (with the reason and both silences),
 * sniff mode in and out, the supervision timeout, the role, encryption, and
 * what iOS itself asks about them.
 *
 * Never an address: the events that carry one are read around it. Never a
 * key: the events that carry one are not read at all.
 *
 * Events and commands: Bluetooth Core Specification, Vol 4, Part E, 7; the
 * reasons, Vol 1, Part F. `cap` is the packet's first 12 bytes, the H4 type
 * first, as the worker keeps them; bytes past a short packet's end are an
 * older packet's, so each event's own length is looked at first.
 *
 * tests/test_bt_links.py runs this on the host.
 */
#ifndef B2L_BT_LINKS_H
#define B2L_BT_LINKS_H

#include <stdint.h>
#include <stddef.h>
#ifndef KERNEL
#include <stdio.h>
#endif

#define B2L_BT_LINKS        6u      /* links followed at once */
#define B2L_BT_LINK_LINES   400u    /* lines in all */
#define B2L_BT_MODE_LINES   60u     /* of them, sniff in and out: a car does it all the time */

struct b2l_bt_link {
	uint8_t used, le, mode;
	uint16_t handle;
	uint64_t made_ms, heard_ms, said_ms;
	uint32_t heard, said;           /* data packets */
};

struct b2l_bt_links {
	struct b2l_bt_link link[B2L_BT_LINKS];
	uint32_t lines, mode_lines, unsaid;
};

static inline const char *
b2l_bt_reason(unsigned reason)
{
	switch (reason) {
	case 0x02: return "no such connection";
	case 0x04: return "the other side did not answer the page";
	case 0x05: return "authentication failed";
	case 0x06: return "the key is missing";
	case 0x08: return "silence: the supervision timeout";
	case 0x09: return "too many connections";
	case 0x0b: return "the connection is already there";
	case 0x0d: return "refused: no room";
	case 0x0e: return "refused for security";
	case 0x10: return "the other side did not accept in time";
	case 0x13: return "ended by the other side";
	case 0x14: return "ended by the other side: low resources";
	case 0x15: return "ended by the other side: it is switching off";
	case 0x16: return "ended by this side";
	case 0x1a: return "a feature the other side has not";
	case 0x1f: return "unspecified";
	case 0x22: return "the other side's link manager did not answer";
	case 0x28: return "the instant passed";
	case 0x3b: return "parameters not accepted";
	case 0x3d: return "the integrity check failed";
	case 0x3e: return "never established";
	default: return "see the specification";
	}
}

static inline struct b2l_bt_link *
b2l_bt_link_of(struct b2l_bt_links *l, unsigned handle, int make)
{
	struct b2l_bt_link *free_one = NULL;
	for (unsigned i = 0; i < B2L_BT_LINKS; i++) {
		if (l->link[i].used && l->link[i].handle == handle) {
			return &l->link[i];
		}
		if (!l->link[i].used && free_one == NULL) {
			free_one = &l->link[i];
		}
	}
	if (!make || free_one == NULL) {
		return NULL;
	}
	free_one->used = 1;
	free_one->le = free_one->mode = 0;
	free_one->handle = (uint16_t)handle;
	free_one->made_ms = free_one->heard_ms = free_one->said_ms = 0;
	free_one->heard = free_one->said = 0;
	return free_one;
}

/* Whether there is room for a line (counted either way). */
static inline int
b2l_bt_links_room(struct b2l_bt_links *l, int mode)
{
	if (l->lines >= B2L_BT_LINK_LINES || (mode && l->mode_lines >= B2L_BT_MODE_LINES)) {
		l->unsaid++;
		return 0;
	}
	l->lines++;
	l->mode_lines += mode != 0;
	return 1;
}

static inline unsigned
b2l_bt_links_made(struct b2l_bt_links *l, unsigned status, unsigned handle, int le, const char *role, uint64_t now_ms,
    char *line, size_t room)
{
	if (status != 0) {
		return b2l_bt_links_room(l, 0) ? (unsigned)snprintf(line, room, "a%s connection failed: status 0x%02x (%s)",
		           le ? " low-energy" : "", status, b2l_bt_reason(status)) : 0;
	}
	struct b2l_bt_link *k = b2l_bt_link_of(l, handle, 1);
	if (k != NULL) {
		k->le = le != 0;
		k->made_ms = now_ms;
		k->heard_ms = k->said_ms = 0;
		k->heard = k->said = 0;
		k->mode = 0;
	}
	return b2l_bt_links_room(l, 0) ? (unsigned)snprintf(line, room, "link %u made%s%s", handle, le ? ", low-energy" : "",
	           role) : 0;
}

/*
 * A whole packet the chip sent, at `now_ms`. Returns the length of a line
 * written to `line`, or 0 when there is nothing to say.
 */
static inline unsigned
b2l_bt_links_in(struct b2l_bt_links *l, const uint8_t *cap, uint64_t now_ms, char *line, size_t room)
{
	if (cap[0] == 2) {
		struct b2l_bt_link *k = b2l_bt_link_of(l, (cap[1] | (unsigned)cap[2] << 8) & 0xfffu, 0);
		if (k != NULL) {
			k->heard++;
			k->heard_ms = now_ms;
		}
		return 0;
	}
	if (cap[0] != 4) {
		return 0;
	}
	const unsigned length = cap[2];
	const unsigned handle = (cap[4] | (unsigned)cap[5] << 8) & 0xfffu;      /* where most of these events have it */
	switch (cap[1]) {
	case 0x03:              /* Connection Complete: status, handle, then the address */
		return length >= 3 ? b2l_bt_links_made(l, cap[3], handle, 0, "", now_ms, line, room) : 0;
	case 0x05: {            /* Disconnection Complete: status, handle, reason */
		if (length < 4 || cap[3] != 0) {
			return 0;
		}
		struct b2l_bt_link *k = b2l_bt_link_of(l, handle, 0);
		unsigned n = 0;
		if (!b2l_bt_links_room(l, 0)) {
			n = 0;
		} else if (k == NULL) {
			n = (unsigned)snprintf(line, room, "link %u ended: reason 0x%02x (%s); its beginning was not seen", handle, cap[6],
			    b2l_bt_reason(cap[6]));
		} else {
			const uint64_t lasted = now_ms - k->made_ms;
			n = (unsigned)snprintf(line, room, "link %u%s ended: reason 0x%02x (%s), after %u.%u s; data last heard %u ms before"
			    " and last said %u ms before; %u packets heard, %u said%s", handle, k->le ? " (low-energy)" : "", cap[6],
			    b2l_bt_reason(cap[6]), (unsigned)(lasted / 1000), (unsigned)(lasted % 1000 / 100),
			    k->heard ? (unsigned)(now_ms - k->heard_ms) : 0, k->said ? (unsigned)(now_ms - k->said_ms) : 0, k->heard, k->said,
			    k->mode == 2 ? "; it was in sniff mode" : "");
		}
		if (k != NULL) {
			k->used = 0;
		}
		return n;
	}
	case 0x06:              /* Authentication Complete: status, handle */
		return length >= 3 && cap[3] != 0 && b2l_bt_links_room(l, 0) ? (unsigned)snprintf(line, room,
		           "link %u: authentication failed, status 0x%02x (%s)", handle, cap[3], b2l_bt_reason(cap[3])) : 0;
	case 0x08:              /* Encryption Change: status, handle, on or off */
		return length >= 4 && b2l_bt_links_room(l, 0) ? (unsigned)snprintf(line, room, "link %u: encryption %s (status 0x%02x)",
		           handle, cap[6] ? "on" : "off", cap[3]) : 0;
	case 0x12:              /* Role Change: status, the address (not read), the role */
		return length >= 8 && b2l_bt_links_room(l, 0) ? (unsigned)snprintf(line, room, "a link's role is now %s (status 0x%02x)",
		           cap[10] ? "peripheral" : "central", cap[3]) : 0;
	case 0x14: {            /* Mode Change: status, handle, mode, interval in 0.625 ms */
		if (length < 6) {
			return 0;
		}
		struct b2l_bt_link *k = b2l_bt_link_of(l, handle, 0);
		if (k != NULL && cap[3] == 0) {
			k->mode = cap[6];
		}
		const unsigned interval = cap[7] | (unsigned)cap[8] << 8;
		return b2l_bt_links_room(l, 1) ? (unsigned)snprintf(line, room, "link %u: mode %s, interval %u ms (status 0x%02x)",
		           handle, cap[6] == 0 ? "active" : cap[6] == 2 ? "sniff" : cap[6] == 1 ? "hold" : "other", interval * 5 / 8,
		           cap[3]) : 0;
	}
	case 0x36:              /* Simple Pairing Complete: status, then the address */
		return length >= 1 && cap[3] != 0 && b2l_bt_links_room(l, 0) ? (unsigned)snprintf(line, room,
		           "pairing failed: status 0x%02x (%s)", cap[3], b2l_bt_reason(cap[3])) : 0;
	case 0x38: {            /* Link Supervision Timeout Changed: handle, timeout in 0.625 ms */
		const unsigned timeout = cap[5] | (unsigned)cap[6] << 8;
		return length >= 4 && b2l_bt_links_room(l, 0) ? (unsigned)snprintf(line, room,
		           "link %u: the supervision timeout is now %u ms", (cap[3] | (unsigned)cap[4] << 8) & 0xfffu, timeout * 5 / 8) : 0;
	}
	case 0x3e:              /* LE Meta: (Enhanced) Connection Complete: status, handle, role */
		if ((cap[3] == 0x01 || cap[3] == 0x0a) && length >= 5) {
			return b2l_bt_links_made(l, cap[4], (cap[5] | (unsigned)cap[6] << 8) & 0xfffu, 1,
			           cap[7] ? ", this side peripheral" : ", this side central", now_ms, line, room);
		}
		return 0;
	default:
		return 0;
	}
}

/* A whole packet iOS sent. */
static inline unsigned
b2l_bt_links_out(struct b2l_bt_links *l, const uint8_t *cap, uint64_t now_ms, char *line, size_t room)
{
	if (cap[0] == 2) {
		struct b2l_bt_link *k = b2l_bt_link_of(l, (cap[1] | (unsigned)cap[2] << 8) & 0xfffu, 0);
		if (k != NULL) {
			k->said++;
			k->said_ms = now_ms;
		}
		return 0;
	}
	if (cap[0] != 1) {
		return 0;
	}
	const unsigned op = cap[1] | (unsigned)cap[2] << 8, length = cap[3];
	const unsigned handle = (cap[4] | (unsigned)cap[5] << 8) & 0xfffu;
	const unsigned first = cap[6] | (unsigned)cap[7] << 8;
	switch (op) {
	case 0x0c03:            /* Reset: every link is over, and the chip ends none of them by an event */
		for (unsigned i = 0; i < B2L_BT_LINKS; i++) {
			l->link[i].used = 0;
		}
		return 0;
	case 0x0406:            /* Disconnect: handle, reason */
		return length >= 3 && b2l_bt_links_room(l, 0) ? (unsigned)snprintf(line, room, "iOS ends link %u: reason 0x%02x (%s)",
		           handle, cap[6], b2l_bt_reason(cap[6])) : 0;
	case 0x0803:            /* Sniff Mode: handle, longest and shortest interval in 0.625 ms */
		return length >= 6 && b2l_bt_links_room(l, 1) ? (unsigned)snprintf(line, room,
		           "iOS asks sniff mode on link %u: an interval of %u to %u ms", handle, (cap[8] | (unsigned)cap[9] << 8) * 5 / 8,
		           first * 5 / 8) : 0;
	case 0x0804:            /* Exit Sniff Mode: handle */
		return length >= 2 && b2l_bt_links_room(l, 1) ? (unsigned)snprintf(line, room, "iOS asks link %u out of sniff mode",
		           handle) : 0;
	case 0x080d:            /* Write Link Policy Settings: handle, what the link may do */
		return length >= 4 && b2l_bt_links_room(l, 0) ? (unsigned)snprintf(line, room,
		           "iOS lets link %u:%s%s%s%s", handle, first & 1 ? " change role" : "", first & 2 ? " hold" : "",
		           first & 4 ? " sniff" : "", (first & 7) == 0 ? " nothing" : "") : 0;
	case 0x0c37:            /* Write Link Supervision Timeout: handle, timeout in 0.625 ms */
		return length >= 4 && b2l_bt_links_room(l, 0) ? (unsigned)snprintf(line, room,
		           "iOS sets the supervision timeout of link %u to %u ms", handle, first * 5 / 8) : 0;
	default:
		return 0;
	}
}

#endif
