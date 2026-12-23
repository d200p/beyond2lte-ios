/* SPDX-License-Identifier: BSD-2-Clause
 * S10 port, round 136: which iAP2 messages pass between iOS and an accessory
 * over Bluetooth, and when.
 *
 * Seven tests in a car (boots 131 to 139): pairing, iAP2 and its
 * authentication, the car's Wi-Fi settings, the join and the Bonjour
 * announcement are all there, and the car never opens the CarPlay control
 * connection. iOS's own log keeps "identified for CarPlay" and "sending
 * device transport identifiers" and nothing of what else is said: whether
 * "wireless CarPlay update: available" goes out, in which order, what the car
 * declares it takes, why the car leaves the first request for its Wi-Fi
 * settings unanswered and starts the session again. The H4 worker of
 * B2LBluetooth.cpp sees every byte both ways; this reads the ACL data as far
 * as the iAP2 message numbers and says them.
 *
 * What is said: a link packet that opens, resets or refuses (SYN, RST, EAK,
 * SLP) with its numbers; of a control-session message its number, its length
 * and each parameter's number and length; the one value of message 0x4E0D
 * (available or not); the message numbers an accessory's identification
 * (0x1D01) lists as sent and as taken. Never a parameter's bytes otherwise:
 * 0x5703 carries a network's name and password (not even its lengths are
 * said), the identifiers of 0x4E0E are addresses, an identification has
 * names and serial numbers.
 *
 * Beside the messages, who opens what on a link (boot 139's last sign of the
 * car was a request to open a channel, then eight seconds of nothing): an
 * L2CAP request to open a channel with its service number and the answer's
 * result, a channel closed, a command refused; an RFCOMM channel asked,
 * agreed, refused or closed. Numbers only.
 *
 * The layers, each only as far as needed (Bluetooth Core Specification Vol 3
 * Part A for L2CAP; RFCOMM is TS 07.10 as profiled by the RFCOMM
 * specification; iAP2's framing from public descriptions of the protocol):
 *   ACL       handle and flags (2), length (2). Flags 2 or 0: a PDU begins.
 *   L2CAP     length (2), channel (2), then that many bytes.
 *   RFCOMM    address, control (0xEF or 0xFF: UIH), length (1 or 2), a
 *             credit byte when control is 0xFF, the data, a check byte. A
 *             PDU is taken for a UIH frame only if its lengths add up.
 *   iAP2 link FF 5A, length (2, big-endian, of the whole packet), control,
 *             sequence, acknowledge, session, header check; then the
 *             session's bytes and a check byte.
 *   message   40 40, length (2, of the whole message), number (2); then
 *             parameters: length (2, of the whole parameter), number (2),
 *             bytes.
 * A link packet may come in several RFCOMM frames and a message in several
 * link packets; both are followed, one stream a data-link channel.
 *
 * Round 144: and one message can be taken away. 0x4E0E tells the car the
 * phone's names on Bluetooth and on USB. In the public logs of a car with the
 * same maker's head unit (github.com, fw867/hypercar issue 182) the phone was
 * invited to CarPlay in the six sessions without it and in none of the six
 * with it. A message cannot be cut out of a link packet that iOS has numbered,
 * so its number becomes one that nobody has, B2L_IAP2_NOBODY, and the packet's
 * check byte follows; what an accessory does not know it passes over. Only
 * when `away` is set, which the worker does (B2LBluetooth.cpp).
 *
 * Nothing here knows the kernel: tests/test_iap2_trace.py runs it on the
 * host. One struct b2l_iap2, fed by the H4 worker alone.
 */
#ifndef B2L_IAP2_TRACE_H
#define B2L_IAP2_TRACE_H

#include <stdint.h>
#include <stddef.h>
#include <stdarg.h>
#ifndef KERNEL
#include <stdio.h>
#endif

#define B2L_IAP2_STREAMS   3u      /* data-link channels followed in one direction at once */
#define B2L_IAP2_IDS       48u     /* message numbers counted in a stream */
#define B2L_IAP2_EACH      3u      /* times one number is said in a stream after a SYN; then it is counted */
#define B2L_IAP2_LINES     900u    /* lines in all */
#define B2L_IAP2_OPENINGS  260u    /* of them, lines about L2CAP and RFCOMM channels */
#define B2L_IAP2_LISTED    40u     /* message numbers said of one list of an identification */
#define B2L_IAP2_PARAMS    10u     /* parameters said of a message */
#define B2L_IAP2_LINE      600u    /* a line: under b2l_diag_record's 640 with what goes before it */
#define B2L_IAP2_TAIL      520u    /* what a message's line says after its number and length */
#define B2L_IAP2_NAMES     0x4e0eu /* the message with the phone's names */
#define B2L_IAP2_NOBODY    0x4efeu /* and the number it goes under when it is taken away: the first byte is the same */

enum { B2L_IAP2_OUT = 0, B2L_IAP2_IN = 1 };     /* from iOS to the chip; from the chip to iOS */

struct b2l_iap2_stream {
	uint8_t used, address;          /* the RFCOMM address byte this stream is of */
	uint32_t age;
	/* link packet */
	uint8_t state;                  /* 0 looking for FF, 1 for 5A, 2 in the header, 3 in the bytes after it */
	uint8_t header[9], have;
	uint32_t left;                  /* bytes of the packet still to come, its check byte among them */
	uint8_t control, session, skipping;
	uint8_t detect;                 /* place in FF 55 02 00 EE 10, the "do you speak iAP2" bytes */
	uint8_t syn[32], syn_have;
	uint8_t last_sequence, last_valid;
	/* round 144: the packet with a changed number: its sequence, where in it, and what its check byte is to make up for */
	uint8_t changed, changed_sequence, owed;
	uint32_t changed_left;
	/* message */
	uint8_t message[6], message_have, message_session;
	uint32_t message_left;          /* bytes of the message after its six */
	uint16_t number, length;
	uint8_t parameter[4], parameter_have;
	uint32_t parameter_left;
	uint16_t parameter_number;
	uint8_t parameters;             /* said so far of this message */
	uint8_t value, value_have;      /* 0x4E0D's parameter 0 */
	uint8_t odd, odd_have;          /* half a message number of a list */
	uint16_t listed[2][B2L_IAP2_LISTED];
	uint8_t listed_count[2], listed_more[2];
	char said[224];                 /* the parameters of the message, as they come */
	uint16_t said_have;
	/* how often each number was seen since the last SYN */
	uint16_t ids[B2L_IAP2_IDS];
	uint16_t seen[B2L_IAP2_IDS];
	uint8_t ids_count;
};

struct b2l_iap2_direction {
	uint16_t handle;                /* of the ACL packet being read */
	uint16_t pdu_handle;            /* of the PDU being read */
	uint8_t first;                  /* this ACL packet begins a PDU */
	uint8_t stray;                  /* this ACL packet goes on with another link's PDU: passed over */
	uint8_t l2cap[4], l2cap_have;
	uint32_t pdu_left;              /* bytes of the L2CAP PDU still to come */
	uint32_t pdu_length;
	uint8_t frame[12], frame_have;  /* an RFCOMM frame's first bytes, or a signalling command's */
	uint8_t frame_state;            /* 0 reading the header, 1 data, 2 passed over, 3 the credit byte, 4 signalling */
	uint32_t data_left;
	struct b2l_iap2_stream *stream;
	struct b2l_iap2_stream streams[B2L_IAP2_STREAMS];
	uint32_t ticks;
};

struct b2l_iap2 {
	struct b2l_iap2_direction direction[2];
	void (*say)(void *, const char *);
	void *context;
	uint32_t lines, unsaid;         /* lines said; messages counted and not said */
	uint32_t openings;
	uint32_t messages[2], packets[2], repeated[2], bad_checks[2];
	uint32_t names, taken;          /* 0x4E0E: said by iOS, and those of them that were taken away */
	uint8_t away;                   /* take it away */
	uint8_t swap, with;             /* for the byte just fed: another goes in its place, and which */
	char line[B2L_IAP2_LINE];       /* here and not on the worker's stack */
	char tail[B2L_IAP2_TAIL];
};

static inline void
b2l_iap2_begin(struct b2l_iap2 *t, void (*say)(void *, const char *), void *context)
{
	const uint8_t *end = (const uint8_t *)(t + 1);
	for (uint8_t *p = (uint8_t *)t; p != end; p++) {
		*p = 0;
	}
	t->say = say;
	t->context = context;
}

/* A line, if there is room for one. printf's own checks apply to the callers. */
static inline void b2l_iap2_line(struct b2l_iap2 *t, unsigned direction, const char *format, ...)
__attribute__((format(printf, 3, 4)));

static inline unsigned
b2l_iap2_put(char *to, unsigned have, unsigned room, const char *format, ...) __attribute__((format(printf, 4, 5)));

static inline unsigned
b2l_iap2_put(char *to, unsigned have, unsigned room, const char *format, ...)
{
	if (have + 1 >= room) {
		return have;
	}
	va_list list;
	va_start(list, format);
	const int n = vsnprintf(to + have, room - have, format, list);
	va_end(list);
	if (n < 0) {
		return have;
	}
	return (unsigned)n >= room - have ? room - 1 : have + (unsigned)n;
}

static inline void
b2l_iap2_line(struct b2l_iap2 *t, unsigned direction, const char *format, ...)
{
	if (t->lines >= B2L_IAP2_LINES || t->say == NULL) {
		t->unsaid++;
		return;
	}
	char *const line = t->line;
	const struct b2l_iap2_direction *d = &t->direction[direction];
	unsigned have = b2l_iap2_put(line, 0, B2L_IAP2_LINE, "%s link %u: ", direction == B2L_IAP2_OUT ? "iOS says on" : "iOS hears on",
	    d->handle & 0xfffu);
	if (have + 1 < B2L_IAP2_LINE) {
		va_list list;
		va_start(list, format);
		(void)vsnprintf(line + have, B2L_IAP2_LINE - have, format, list);
		va_end(list);
	}
	t->lines++;
	t->say(t->context, line);
}

/* How many times `number` has now been seen in this stream since its last SYN; 0xffff when the table is full. */
static inline unsigned
b2l_iap2_count(struct b2l_iap2_stream *s, unsigned number)
{
	for (unsigned i = 0; i < s->ids_count; i++) {
		if (s->ids[i] == number) {
			if (s->seen[i] != 0xffff) {
				s->seen[i]++;
			}
			return s->seen[i];
		}
	}
	if (s->ids_count >= B2L_IAP2_IDS) {
		return 0xffff;
	}
	s->ids[s->ids_count] = (uint16_t)number;
	s->seen[s->ids_count] = 1;
	s->ids_count++;
	return 1;
}

/* The numbers that are said every time: the steps of the CarPlay hand-over and of the session's start. */
static inline int
b2l_iap2_always(unsigned number)
{
	return number == 0x4e0d || number == 0x4e0e || number == 0x5702 || number == 0x5703 ||
	       (number >= 0x1d00 && number <= 0x1d03) || (number >= 0xaa00 && number <= 0xaa05);
}

/* Whether a message's parameters are told at all (number and length each; never their bytes). */
static inline int
b2l_iap2_tells(unsigned number)
{
	return number != 0x5703;        /* a network's name and password: not even how long they are */
}

static inline void
b2l_iap2_message_end(struct b2l_iap2 *t, unsigned direction, struct b2l_iap2_stream *s)
{
	t->messages[direction]++;
	const unsigned times = b2l_iap2_count(s, s->number);
	if (!b2l_iap2_always(s->number) && times > B2L_IAP2_EACH) {
		t->unsaid++;
		return;
	}
	char *const tail = t->tail;
	unsigned have = 0;
	tail[0] = 0;
	if (s->number == 0x4e0d) {
		if (s->value_have) {
			have = b2l_iap2_put(tail, have, B2L_IAP2_TAIL, ": wireless CarPlay update, its value %u", s->value);
		} else {
			have = b2l_iap2_put(tail, have, B2L_IAP2_TAIL, ": wireless CarPlay update, without a value");
		}
	} else if (s->number == 0x1d01) {
		static const char *const which[2] = { "the accessory sends", "the accessory takes" };
		for (unsigned k = 0; k < 2; k++) {
			have = b2l_iap2_put(tail, have, B2L_IAP2_TAIL, "%s %s", k == 0 ? ":" : ";", which[k]);
			if (s->listed_count[k] == 0) {
				have = b2l_iap2_put(tail, have, B2L_IAP2_TAIL, " nothing");
			}
			for (unsigned i = 0; i < s->listed_count[k]; i++) {
				have = b2l_iap2_put(tail, have, B2L_IAP2_TAIL, " %04x", s->listed[k][i]);
			}
			if (s->listed_more[k]) {
				have = b2l_iap2_put(tail, have, B2L_IAP2_TAIL, " and more");
			}
		}
	}
	if (s->said_have != 0 && b2l_iap2_tells(s->number)) {
		have = b2l_iap2_put(tail, have, B2L_IAP2_TAIL, "%s parameters (number/bytes)%s", have ? ";" : ":", s->said);
	}
	if (direction == B2L_IAP2_OUT && s->number == B2L_IAP2_NAMES && s->changed) {
		have = b2l_iap2_put(tail, have, B2L_IAP2_TAIL, "; taken away from the car (it gets number %04x)", B2L_IAP2_NOBODY);
	}
	(void)have;
	b2l_iap2_line(t, direction, "message %04x, %u bytes%s%s", s->number, s->length, tail,
	    times == B2L_IAP2_EACH && !b2l_iap2_always(s->number) ? " (this number is only counted from now on)" : "");
}

/* One byte of a control-session message's parameters. */
static inline void
b2l_iap2_parameter_byte(struct b2l_iap2_stream *s, uint8_t b)
{
	if (s->parameter_left == 0) {
		s->parameter[s->parameter_have++] = b;
		if (s->parameter_have < 4) {
			return;
		}
		s->parameter_have = 0;
		const unsigned whole = (unsigned)s->parameter[0] << 8 | s->parameter[1];
		s->parameter_number = (uint16_t)(s->parameter[2] << 8 | s->parameter[3]);
		s->parameter_left = whole > 4 ? whole - 4 : 0;
		s->odd_have = 0;
		if (s->parameters < B2L_IAP2_PARAMS) {
			s->said_have = (uint16_t)b2l_iap2_put(s->said, s->said_have, sizeof(s->said), " %u/%u", s->parameter_number,
			    whole > 4 ? whole - 4 : 0);
		} else if (s->parameters == B2L_IAP2_PARAMS) {
			s->said_have = (uint16_t)b2l_iap2_put(s->said, s->said_have, sizeof(s->said), " and more");
		}
		if (s->parameters != 0xff) {
			s->parameters++;
		}
		return;
	}
	s->parameter_left--;
	if (s->number == 0x4e0d && s->parameter_number == 0 && !s->value_have) {
		s->value = b;
		s->value_have = 1;
	}
	if (s->number == 0x1d01 && (s->parameter_number == 6 || s->parameter_number == 7)) {
		const unsigned k = s->parameter_number - 6;
		if (!s->odd_have) {
			s->odd = b;
			s->odd_have = 1;
		} else {
			s->odd_have = 0;
			if (s->listed_count[k] < B2L_IAP2_LISTED) {
				s->listed[k][s->listed_count[k]++] = (uint16_t)(s->odd << 8 | b);
			} else {
				s->listed_more[k] = 1;
			}
		}
	}
}

/* The byte just fed goes out as another; the packet's check byte makes up for it. */
static inline void
b2l_iap2_change(struct b2l_iap2 *t, struct b2l_iap2_stream *s, uint8_t b)
{
	t->swap = 1;
	t->with = B2L_IAP2_NOBODY & 0xffu;
	s->owed = (uint8_t)(s->owed + b - t->with);
}

/* One byte of a session's bytes in a link packet. */
static inline void
b2l_iap2_session_byte(struct b2l_iap2 *t, unsigned direction, struct b2l_iap2_stream *s, uint8_t b)
{
	if (s->skipping) {
		return;
	}
	if (s->message_left != 0 && s->session != s->message_session) {
		s->skipping = 1;        /* another session's packet between the two halves of a message */
		return;
	}
	if (s->message_left == 0) {
		/* a message begins: 40 40, or these are not a control session's bytes and the packet's rest is skipped */
		if ((s->message_have == 0 || s->message_have == 1) && b != 0x40) {
			s->message_have = 0;
			s->skipping = 1;
			return;
		}
		s->message[s->message_have++] = b;
		if (s->message_have < 6) {
			return;
		}
		s->message_have = 0;
		s->message_session = s->session;
		s->length = (uint16_t)(s->message[2] << 8 | s->message[3]);
		s->number = (uint16_t)(s->message[4] << 8 | s->message[5]);
		if (direction == B2L_IAP2_OUT && s->number == B2L_IAP2_NAMES) {
			t->names++;
			s->changed = 0;
			if (t->away) {
				b2l_iap2_change(t, s, b);
				t->taken++;
				s->changed = 1;
				s->changed_sequence = s->header[5];
				s->changed_left = s->left;
			}
		}
		s->parameter_have = 0;
		s->parameter_left = 0;
		s->parameters = 0;
		s->value_have = 0;
		s->said_have = 0;
		s->said[0] = 0;
		s->listed_count[0] = s->listed_count[1] = 0;
		s->listed_more[0] = s->listed_more[1] = 0;
		if (s->length <= 6) {
			b2l_iap2_message_end(t, direction, s);
			return;
		}
		s->message_left = (uint32_t)s->length - 6;
		return;
	}
	b2l_iap2_parameter_byte(s, b);
	if (--s->message_left == 0) {
		b2l_iap2_message_end(t, direction, s);
	}
}

/* A link packet's header is whole. */
static inline void
b2l_iap2_header(struct b2l_iap2 *t, unsigned direction, struct b2l_iap2_stream *s)
{
	const unsigned length = (unsigned)s->header[2] << 8 | s->header[3];
	unsigned sum = 0;
	for (unsigned i = 0; i < 9; i++) {
		sum += s->header[i];
	}
	t->packets[direction]++;
	t->bad_checks[direction] += (sum & 0xff) != 0;
	s->control = s->header[4];
	s->session = s->header[7];
	s->left = length - 9;
	s->owed = 0;
	s->skipping = 0;
	s->syn_have = 0;
	const int again = s->left != 0 && s->last_valid && s->last_sequence == s->header[5];
	if (s->left != 0) {
		s->last_sequence = s->header[5];
		s->last_valid = 1;
	}
	t->repeated[direction] += again != 0;
	if (s->control & 0x80) {
		/* a new link: every number is said again, and a message cut by the old link is forgotten */
		s->ids_count = 0;
		s->message_left = 0;
		s->message_have = 0;
		s->last_valid = 0;
		s->changed = 0;
		if (s->left == 0) {
			b2l_iap2_line(t, direction, "link packet SYN%s without its settings, sequence %u", s->control & 0x40 ? "+ACK" : "",
			    s->header[5]);
		}
	} else if (s->control & 0x38) {
		b2l_iap2_line(t, direction, "link packet%s%s%s, sequence %u, acknowledging %u", s->control & 0x10 ? " RST (reset)" : "",
		    s->control & 0x20 ? " EAK (some packets missing)" : "", s->control & 0x08 ? " SLP (sleep)" : "", s->header[5],
		    s->header[6]);
	} else if (again) {
		b2l_iap2_line(t, direction, "link packet %u sent again (%u bytes)", s->header[5], length);
		s->skipping = 1;        /* its messages were said the first time */
	}
}

/* The settings of a SYN are whole (or as much as is kept of them). */
static inline void
b2l_iap2_syn(struct b2l_iap2 *t, unsigned direction, struct b2l_iap2_stream *s)
{
	char sessions[96];
	unsigned have = 0;
	sessions[0] = 0;
	/* version, packets outstanding, longest packet (2), two timeouts (2 each), two counts; then a session each three bytes */
	for (unsigned i = 10; i + 3 <= s->syn_have; i += 3) {
		have = b2l_iap2_put(sessions, have, sizeof(sessions), " %u:%s", s->syn[i],
		    s->syn[i + 1] == 0 ? "control" : s->syn[i + 1] == 1 ? "files" : s->syn[i + 1] == 2 ? "accessory data" : "other");
	}
	(void)have;
	if (s->syn_have >= 10) {
		b2l_iap2_line(t, direction, "link packet SYN%s, sequence %u: version %u, packets up to %u bytes, %u outstanding, "
		    "sent again after %u ms up to %u times; sessions%s", s->control & 0x40 ? "+ACK" : "", s->header[5], s->syn[0],
		    (unsigned)s->syn[2] << 8 | s->syn[3], s->syn[1], (unsigned)s->syn[4] << 8 | s->syn[5], s->syn[8],
		    sessions[0] ? sessions : " none");
	} else {
		b2l_iap2_line(t, direction, "link packet SYN%s, sequence %u, with %u bytes of settings", s->control & 0x40 ? "+ACK" : "",
		    s->header[5], s->syn_have);
	}
}

/* One byte of an RFCOMM frame's data. */
static inline void
b2l_iap2_data_byte(struct b2l_iap2 *t, unsigned direction, struct b2l_iap2_stream *s, uint8_t b)
{
	static const uint8_t detect[6] = { 0xff, 0x55, 0x02, 0x00, 0xee, 0x10 };
	switch (s->state) {
	case 0:
	case 1:
		/* FF 55 02 00 EE 10 is said once a stream; FF 5A begins a packet */
		if (s->detect < 6 && b == detect[s->detect]) {
			if (++s->detect == 6) {
				b2l_iap2_line(t, direction, "the six bytes that ask \"iAP2?\"");
				s->detect = 0;
				s->state = 0;
				return;
			}
		} else {
			s->detect = b == 0xff ? 1 : 0;
		}
		if (s->state == 1 && b == 0x5a) {
			s->header[0] = 0xff;
			s->header[1] = 0x5a;
			s->have = 2;
			s->state = 2;
			s->detect = 0;
		} else {
			s->state = b == 0xff ? 1 : 0;
		}
		return;
	case 2:
		s->header[s->have++] = b;
		if (s->have < 9) {
			return;
		}
		/* a length under the header's own, or bits no packet has: these were not a packet's first bytes */
		if (((unsigned)s->header[2] << 8 | s->header[3]) < 9 || (s->header[4] & 0x07) != 0) {
			s->state = 0;
			return;
		}
		b2l_iap2_header(t, direction, s);
		s->state = s->left != 0 ? 3 : 0;
		return;
	default:
		if (--s->left == 0) {
			/* the check byte; a SYN's settings are said now */
			if (s->owed != 0) {
				t->swap = 1;
				t->with = (uint8_t)(b + s->owed);
				s->owed = 0;
			}
			if (s->control & 0x80) {
				b2l_iap2_syn(t, direction, s);
			}
			s->state = 0;
			return;
		}
		if (s->control & 0x80) {
			if (s->syn_have < sizeof(s->syn)) {
				s->syn[s->syn_have++] = b;
			}
			return;
		}
		if (s->skipping && s->changed && s->changed_sequence == s->header[5] && s->changed_left == s->left &&
		    b == (B2L_IAP2_NAMES & 0xffu)) {
			b2l_iap2_change(t, s, b);       /* the same packet once more: the same change */
		}
		b2l_iap2_session_byte(t, direction, s, b);
		return;
	}
}

/* The stream of an RFCOMM address in one direction: its own, or the one unused the longest. */
static inline struct b2l_iap2_stream *
b2l_iap2_stream_of(struct b2l_iap2_direction *d, uint8_t address)
{
	struct b2l_iap2_stream *oldest = &d->streams[0];
	d->ticks++;
	for (unsigned i = 0; i < B2L_IAP2_STREAMS; i++) {
		struct b2l_iap2_stream *s = &d->streams[i];
		if (s->used && s->address == address) {
			s->age = d->ticks;
			return s;
		}
		if (!s->used || (oldest->used && s->age < oldest->age)) {
			oldest = s;
		}
	}
	const uint8_t *end = (const uint8_t *)(oldest + 1);
	for (uint8_t *p = (uint8_t *)oldest; p != end; p++) {
		*p = 0;
	}
	oldest->used = 1;
	oldest->address = address;
	oldest->age = d->ticks;
	return oldest;
}

/* A line about a channel, while there is room for those. */
#define B2L_IAP2_OPENING(t, direction, ...) \
	do { \
	        if ((t)->openings < B2L_IAP2_OPENINGS) { \
	                (t)->openings++; \
	                b2l_iap2_line((t), (direction), __VA_ARGS__); \
	        } else { \
	                (t)->unsaid++; \
	        } \
	} while (0)

static inline const char *
b2l_iap2_service(unsigned psm)
{
	switch (psm) {
	case 0x0001: return "service discovery";
	case 0x0003: return "RFCOMM";
	case 0x000f: return "network";
	case 0x0011: return "HID control";
	case 0x0013: return "HID interrupt";
	case 0x0017: return "remote control";
	case 0x0019: return "audio stream";
	case 0x001b: return "remote control browsing";
	case 0x001f: return "attributes";
	default: return "another";
	}
}

/* One byte of the signalling channel: the first command of a PDU, as far as its twelfth byte. */
static inline void
b2l_iap2_signal_byte(struct b2l_iap2 *t, unsigned direction, uint8_t b)
{
	struct b2l_iap2_direction *d = &t->direction[direction];
	const unsigned need = d->pdu_length < 12 ? d->pdu_length : 12;
	d->frame[d->frame_have++] = b;
	if (d->frame_have < need) {
		return;
	}
	d->frame_state = 2;
	const uint8_t *f = d->frame;
	if (f[0] == 0x02 && need >= 8) {
		const unsigned psm = (unsigned)f[4] | (unsigned)f[5] << 8;
		B2L_IAP2_OPENING(t, direction, "L2CAP asks to open a channel for service 0x%04x (%s)", psm, b2l_iap2_service(psm));
	} else if (f[0] == 0x03 && need >= 12) {
		const unsigned result = (unsigned)f[8] | (unsigned)f[9] << 8;
		if (result != 1) {      /* 1: not yet */
			B2L_IAP2_OPENING(t, direction, "L2CAP answers a request to open: %s (result %u)", result == 0 ? "opened" :
			    result == 2 ? "no such service" : result == 3 ? "refused for security" : result == 4 ? "no room" : "refused",
			    result);
		}
	} else if (f[0] == 0x06) {
		B2L_IAP2_OPENING(t, direction, "L2CAP closes a channel");
	} else if (f[0] == 0x01 && need >= 6) {
		B2L_IAP2_OPENING(t, direction, "L2CAP refuses a command (reason %u)", (unsigned)f[4] | (unsigned)f[5] << 8);
	}
}

/* One byte of an L2CAP PDU, after its four. */
static inline void
b2l_iap2_pdu_byte(struct b2l_iap2 *t, unsigned direction, uint8_t b)
{
	struct b2l_iap2_direction *d = &t->direction[direction];
	if (d->frame_state == 4) {
		b2l_iap2_signal_byte(t, direction, b);
		return;
	}
	if (d->frame_state == 1) {
		if (d->data_left != 0) {
			d->data_left--;
			b2l_iap2_data_byte(t, direction, d->stream, b);
		}
		return;
	}
	if (d->frame_state != 0) {
		return;
	}
	d->frame[d->frame_have++] = b;
	/* address, control, one or two bytes of length: whole after 3 bytes, or after 4 when the first has no end mark */
	if (d->frame_have < 3 || (d->frame_have == 3 && (d->frame[2] & 1) == 0)) {
		return;
	}
	const unsigned header = d->frame_have;
	const unsigned length = (d->frame[2] & 1) ? d->frame[2] >> 1 : (unsigned)(d->frame[2] >> 1) | (unsigned)d->frame[3] << 7;
	const int uih = (d->frame[0] & 1) && (d->frame[1] == 0xef || d->frame[1] == 0xff) && (d->frame[0] >> 2) != 0;
	unsigned credit = 0;
	d->frame_state = 2;
	/* a frame without data that asks, agrees, refuses or closes a channel (the bit 0x10 is not of the kind) */
	const unsigned kind = d->frame[1] & 0xefu;
	if ((d->frame[0] & 1) && length == 0 && header + 1 == d->pdu_length &&
	    (kind == 0x2f || kind == 0x63 || kind == 0x0f || kind == 0x43)) {
		B2L_IAP2_OPENING(t, direction, "RFCOMM %s %u: %s", (d->frame[0] >> 2) == 0 ? "session, channel" : "channel",
		    (unsigned)d->frame[0] >> 3, kind == 0x2f ? "asks to open" : kind == 0x63 ? "agrees" :
		    kind == 0x0f ? "refuses or is closed" : "closes");
		return;
	}
	if (!uih || length == 0) {
		return;
	}
	if (header + length + 1 == d->pdu_length) {
		credit = 0;
	} else if (d->frame[1] == 0xff && header + 1 + length + 1 == d->pdu_length) {
		credit = 1;
	} else {
		return;         /* the lengths do not add up: not an RFCOMM frame */
	}
	d->stream = b2l_iap2_stream_of(d, d->frame[0]);
	d->data_left = length;
	d->frame_state = credit ? 3 : 1;
}

/*
 * One byte of the H4 stream in one direction. `type`: the packet's first
 * byte (2: ACL data); `place`: where this byte is in the packet, the type
 * byte at 0. Other packets are not looked at. Afterwards `swap` says whether
 * the byte `with` is to go on in this one's place (from iOS only).
 */
static inline void
b2l_iap2_h4(struct b2l_iap2 *t, unsigned direction, unsigned type, unsigned place, uint8_t b)
{
	t->swap = 0;
	if (type != 2 || place == 0) {
		return;
	}
	struct b2l_iap2_direction *d = &t->direction[direction];
	if (place == 1) {
		d->handle = b;
		return;
	}
	if (place == 2) {
		d->handle |= (uint16_t)b << 8;
		/* flags 2 (or 0, the older form): a PDU begins here; 1: the one begun goes on */
		d->first = ((b >> 4) & 3) != 1;
		d->stray = 0;
		if (d->first) {
			d->l2cap_have = 0;
			d->pdu_left = 0;
			d->pdu_handle = d->handle & 0xfffu;
		} else if ((d->handle & 0xfffu) != d->pdu_handle) {
			d->stray = 1;
		}
		return;
	}
	if (place < 5 || d->stray) {
		return;         /* the ACL length: the packet's end is the H4 worker's to find */
	}
	if (d->l2cap_have < 4) {
		if (!d->first && d->pdu_left == 0 && d->l2cap_have == 0) {
			return;         /* a continuation of a PDU whose beginning was not seen */
		}
		d->l2cap[d->l2cap_have++] = b;
		if (d->l2cap_have == 4) {
			d->pdu_length = (unsigned)d->l2cap[0] | (unsigned)d->l2cap[1] << 8;
			d->pdu_left = d->pdu_length;
			d->frame_have = 0;
			d->data_left = 0;
			/* channel 1 is signalling; the others under 0x40 are fixed ones: no RFCOMM there */
			const unsigned channel = (unsigned)d->l2cap[2] | (unsigned)d->l2cap[3] << 8;
			d->frame_state = channel >= 0x40 ? 0 : channel == 1 && d->pdu_length >= 4 ? 4 : 2;
		}
		return;
	}
	if (d->pdu_left == 0) {
		return;
	}
	d->pdu_left--;
	if (d->frame_state == 3) {
		d->frame_state = 1;     /* the credit byte */
		return;
	}
	b2l_iap2_pdu_byte(t, direction, b);
}

/* The sums, for a line now and then. */
static inline unsigned
b2l_iap2_sums(const struct b2l_iap2 *t, char *to, unsigned room)
{
	return b2l_iap2_put(to, 0, room, "iAP2 so far: iOS said %u messages in %u link packets (%u sent again, %u with a header "
	    "check that does not add up), heard %u in %u (%u again, %u); %u lines said (%u about channels), %u messages or lines only counted",
	    t->messages[0], t->packets[0], t->repeated[0], t->bad_checks[0], t->messages[1], t->packets[1], t->repeated[1],
	    t->bad_checks[1], t->lines, t->openings, t->unsaid);
}

#endif
