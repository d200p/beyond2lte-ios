/* SPDX-License-Identifier: BSD-2-Clause */
/* S10 port, round 177: nci.h has what this is. No allocation, no lock, no wait without an end. */
#include "nci.h"

#include <string.h>

#define ANSWER_MS       1000u           /* an order; the chip answers in a few ms */
#define OFF_MS          500u            /* a tag switched off */
#define ON_MS           700u            /* one switched on, or found again */
#define ROUND_MS        300u            /* the chip listens and calls once in so long */

#define UNFINISHED      10u             /* turns of nci_found() */

#define ORDER           0x20u
#define ANSWER          0x40u
#define NOTICE          0x60u
#define CORE            0u
#define RADIO           1u
#define MAKER           0xfu
#define MORE            0x10u           /* a piece, others follow */

static int
put(struct nci *n, const uint8_t *d, unsigned length)
{
	if (n->port.send(n->port.ctx, d, length) < 0) {
		return NCI_WIRE;
	}
	memcpy(n->last, d, length);
	n->last_length = length;
	return NCI_OK;
}

/* The technology's own words about a tag, as the chip tells them. */
static bool
read_technology(struct nci_tag *t, const uint8_t *p, unsigned length)
{
	switch (t->technology) {
	case NCI_A:
		/* ATQA (2), how long the UID, the UID, how long the SAK, the SAK */
		if (length < 4 || p[2] > 10 || length < 4u + p[2]) {
			return false;
		}
		t->atqa[0] = p[0], t->atqa[1] = p[1];
		t->uid_length = p[2];
		memcpy(t->uid, p + 3, p[2]);
		if (p[3 + p[2]] != 0) {
			if (length < 5u + p[2]) {
				return false;
			}
			t->sak = p[4 + p[2]];
		}
		return true;
	case NCI_B:
		if (length < 1 || p[0] < 11 || length < 1u + p[0]) {
			return false;
		}
		t->uid_length = p[0] > 12 ? 12 : p[0];
		memcpy(t->uid, p + 1, t->uid_length);
		t->guard = p[0] >= 12 ? p[12] >> 4 : 0;
		return true;
	case NCI_V:
		/* flags, DSFID, the UID; a chip that gives the UID alone is understood too. It ends in E0, whoever made the tag. */
		for (unsigned at = length >= 10 ? 2 : 0; at + 8 <= length; at += 2) {
			if (p[at + 7] == 0xe0) {
				t->uid_length = 8;
				memcpy(t->uid, p + at, 8);
				return true;
			}
		}
		return false;
	default:
		return false;
	}
}

/* what an ISO-DEP card of type A says when it is switched on, from the byte after its length: T0, TA, TB, TC, its history */
static void
read_ats(struct nci_tag *t, const uint8_t *p, unsigned length)
{
	unsigned at = 1;

	if (length == 0) {
		return;
	}
	at += (p[0] & 0x10) != 0;
	if ((p[0] & 0x20) != 0) {
		t->guard = at < length ? p[at] & 15 : 0;
		at++;
	}
	at += (p[0] & 0x40) != 0;
	if (at < length) {
		t->history_length = (uint8_t)(length - at > NCI_HISTORY ? NCI_HISTORY : length - at);
		memcpy(t->history, p + at, t->history_length);
	}
}

static void
heard_found(struct nci *n, const uint8_t *p, unsigned length)
{
	/* its number, protocol, technology, how much about it, that, and whether others are to be told of */
	struct nci_tag t = { 0 };

	if (n->state != NCI_LOOKING && n->state != NCI_CHOOSE) {
		return;
	}
	if (length < 5 || length < 5u + p[3]) {
		n->faults++;
		return;
	}
	t.id = p[0], t.protocol = p[1], t.technology = p[2];
	if (n->state == NCI_LOOKING) {
		n->tags = 0, n->unfinished = 0;
	}
	n->state = NCI_CHOOSE;
	n->more = p[4 + p[3]] == 2;
	if (read_technology(&t, p + 4, p[3]) && n->tags < NCI_TAGS) {
		n->tag[n->tags++] = t;
	}
}

static void
heard_on(struct nci *n, const uint8_t *p, unsigned length)
{
	/* its number, the interface, protocol, technology, how long a piece may be, how many at once, how much about it, that, then how
	 * it is spoken to (3), how much more, that */
	struct nci_tag t = { 0 };

	if (length < 7 || length < 7u + p[6]) {
		n->faults++;
		return;
	}
	t.id = p[0], t.protocol = p[2], t.technology = p[3];
	const bool understood = read_technology(&t, p + 7, p[6]);
	const unsigned rest = 7u + p[6];

	if (length >= rest + 4 && length >= rest + 4 + p[rest + 3] && t.protocol == NCI_ISO_DEP && t.technology == NCI_A &&
	    p[rest + 3] >= 1) {
		const uint8_t *more = p + rest + 4;     /* how long what it said is, and that */
		const unsigned most = p[rest + 3] - 1u;

		read_ats(&t, more + 1, more[0] < most ? more[0] : most);
	}
	t.complete = true;
	n->active = t;
	n->interface = p[1];
	n->payload = p[4] != 0 ? p[4] : 255;
	n->first_credits = n->credits = p[5];
	n->trailer_known = false;
	n->ended = n->stale = false;
	if (n->state != NCI_CHOOSE) {
		n->tags = 0;
		if (understood) {
			n->tag[n->tags++] = t;
		}
	} else {
		for (unsigned i = 0; i < n->tags; i++) {
			if (n->tag[i].id == t.id) {
				n->tag[i] = t;
			}
		}
	}
	n->state = NCI_ACTIVE;
}

static void
heard_data(struct nci *n, const uint8_t *d, unsigned length)
{
	if (n->data == NULL || n->data_whole || n->state != NCI_ACTIVE) {
		return;         /* an answer to somebody who left */
	}
	const unsigned fits = n->data_size - n->data_length;

	if (length > fits) {
		n->data_over = true;
		length = fits;
	}
	if (length != 0) {
		memcpy(n->data + n->data_length, d, length);
	}
	n->data_length += length;
	n->data_whole = true;
}

/* one message of the chip's, if there is one: 1, 0, or an error */
static int
take(struct nci *n)
{
	uint8_t d[NCI_PACKET];
	const int got = n->port.receive(n->port.ctx, d);

	if (got <= 0) {
		return got == 0 ? 0 : NCI_WIRE;
	}
	if (got < 3 || (unsigned)got > NCI_PACKET || (unsigned)got != 3u + d[2]) {
		n->faults++;
		return NCI_NONSENSE;
	}
	n->messages++;
	const uint8_t kind = d[0] & 0xe0, group = d[0] & 15, order = d[1] & 0x3f;
	const uint8_t *p = d + 3;
	const unsigned length = d[2];

	if (kind == 0) {
		heard_data(n, p, length);
		if ((d[0] & MORE) != 0) {
			n->data_whole = false;          /* others follow */
		}
		return 1;
	}
	if ((d[0] & MORE) != 0) {
		n->faults++;                            /* none of what is asked for here is that long */
		return 1;
	}
	if (kind == ANSWER) {
		memcpy(n->answer, d, (unsigned)got);
		n->answer_length = (unsigned)got;
		n->answered = true;
		return 1;
	}
	if (kind != NOTICE) {
		n->faults++;
		return 1;
	}
	if (group == MAKER && order == 1) {
		if (n->last_length != 0) {
			(void)n->port.send(n->port.ctx, n->last, n->last_length);
			n->last_length = 0;             /* once */
		}
	} else if (group == CORE && order == 6) {       /* pieces that may be sent again: how many, which, how many of that */
		for (unsigned i = 0; length >= 1 && i < p[0] && 1 + 2 * i + 1 < length; i++) {
			if (p[1 + 2 * i] == 0 && n->credits != 0xff) {
				const unsigned c = n->credits + p[2 + 2 * i];

				n->credits = c > 0xfe ? 0xfe : c;
			}
		}
	} else if (group == CORE && (order == 7 || order == 8)) {       /* an error of the choice, or of the air */
		n->fault = length >= 1 && p[0] != 0 ? p[0] : 0xff;
	} else if (group == RADIO && order == 3) {
		heard_found(n, p, length);
	} else if (group == RADIO && order == 5) {
		heard_on(n, p, length);
	} else if (group == RADIO && order == 6) {
		n->ended = true;
		n->state = length >= 1 && p[0] == 3 ? NCI_LOOKING : length >= 1 && (p[0] == 1 || p[0] == 2) ? NCI_CHOOSE : NCI_IDLE;
	}
	return 1;
}

/* until `done` or for so long: 1, 0 the time went by, or an error */
static int
until(struct nci *n, const bool *done, unsigned ms)
{
	const uint64_t begun = n->port.now_ms(n->port.ctx);
	unsigned wrong = 0;

	while (!*done) {
		const uint64_t gone = n->port.now_ms(n->port.ctx) - begun;

		if (gone >= ms) {
			return 0;
		}
		const int asks = n->port.wait(n->port.ctx, (unsigned)(ms - gone));

		if (asks < 0) {
			return NCI_WIRE;
		}
		if (asks == 0) {
			continue;
		}
		const int e = take(n);

		if (e < 0 && ++wrong >= 3) {
			return e;
		}
	}
	return 1;
}

/* an order and its answer, whose first byte is how it went */
static int
order(struct nci *n, uint8_t group, uint8_t number, const uint8_t *d, unsigned length)
{
	uint8_t m[3 + 64];

	if (length > 64) {
		return NCI_NONSENSE;
	}
	m[0] = (uint8_t)(ORDER | group), m[1] = number, m[2] = (uint8_t)length;
	if (length != 0) {
		memcpy(m + 3, d, length);
	}
	n->answered = false;
	int e = put(n, m, 3 + length);

	for (unsigned i = 0; e == NCI_OK && i < 3; i++) {
		e = until(n, &n->answered, ANSWER_MS);
		if (e <= 0) {
			return e == 0 ? NCI_NOTHING : e;
		}
		if (n->answer[0] == (ANSWER | group) && n->answer[1] == number) {
			return n->answer_length < 4 ? NCI_NONSENSE : n->answer[3] != 0 ? NCI_REFUSED : NCI_OK;
		}
		n->answered = false;                    /* the answer to one that was given up on */
		e = NCI_OK;
	}
	return e != NCI_OK ? e : NCI_NONSENSE;
}

int
nci_begin(struct nci *n, const struct nci_port *port)
{
	static const uint8_t clock = 0x12, afresh = 1, none[2] = { 0, 0 };
	/* a card of ISO 14443-4 through the chip's own ISO-DEP; every other kind as it comes, which is what NCI does when not told */
	static const uint8_t ways[] = { 1, NCI_ISO_DEP, 1 /* to read */, 2 /* ISO-DEP */ };
	static const uint8_t round[] = { 1, 0 /* TOTAL_DURATION */, 2, ROUND_MS & 0xff, ROUND_MS >> 8 };

	*n = (struct nci){ .port = *port, .state = NCI_OFF };
	int e = order(n, MAKER, 0x28, &clock, 1);

	if (e != NCI_OK && e != NCI_REFUSED) {
		return e;
	}
	if ((e = order(n, CORE, 0, &afresh, 1)) != NCI_OK) {
		return e;
	}
	if (n->answer_length >= 5) {
		n->version = n->answer[4];              /* 1.0 and 1.1 */
	} else {
		n->version = 0x20;
	}
	if ((e = order(n, CORE, 1, none, n->version >= 0x20 ? 2 : 0)) != NCI_OK || (e = order(n, RADIO, 0, ways, sizeof(ways))) != NCI_OK) {
		return e;
	}
	e = order(n, CORE, 2, round, sizeof(round));
	if (e != NCI_OK && e != NCI_REFUSED) {
		return e;                               /* (refused: it keeps its own pace) */
	}
	n->state = NCI_IDLE;
	return NCI_OK;
}

/* RF_DEACTIVATE, and the notice that follows when a tag was on */
static int
deactivate(struct nci *n, uint8_t how)
{
	n->ended = false;
	const int e = order(n, RADIO, 6, &how, 1);

	if (e != NCI_OK) {
		return e;
	}
	if (n->state == NCI_ACTIVE && !n->ended) {
		const int s = until(n, &n->ended, OFF_MS);

		if (s <= 0) {
			return s == 0 ? NCI_NOTHING : s;
		}
	} else if (!n->ended) {
		n->state = how == 3 ? NCI_LOOKING : NCI_IDLE;
	}
	n->data = NULL;
	n->stale = false;
	return NCI_OK;
}

int
nci_rest(struct nci *n)
{
	if (n->state == NCI_OFF || n->state == NCI_IDLE) {
		return NCI_OK;
	}
	const int e = deactivate(n, 0);

	n->tags = 0;
	if (e == NCI_OK) {
		n->state = NCI_IDLE;
	}
	return e;
}

int
nci_wait(struct nci *n, unsigned ms)
{
	static const bool never = false;

	return until(n, &never, ms);
}

int
nci_look(struct nci *n, unsigned kinds)
{
	uint8_t d[1 + 2 * 3] = { 0 };
	int e = nci_rest(n);

	if (e != NCI_OK) {
		return e;
	}
	if (n->state != NCI_IDLE) {
		return NCI_NONSENSE;
	}
	for (unsigned i = 0; i < 3; i++) {
		static const uint8_t technology[] = { NCI_A, NCI_B, NCI_V };

		if ((kinds >> i & 1) != 0) {
			d[1 + 2 * d[0]] = technology[i], d[2 + 2 * d[0]] = 1 /* in every round */;
			d[0]++;
		}
	}
	if (d[0] == 0) {
		return NCI_OK;
	}
	n->looks = (uint8_t)kinds;
	n->tags = 0, n->more = false, n->ended = false;
	/* what it finds may be told before its answer is read: from here on it is listened to */
	n->state = NCI_LOOKING;
	e = order(n, RADIO, 3, d, 1u + 2u * d[0]);
	if (e != NCI_OK) {
		n->state = NCI_IDLE;
	}
	return e;
}

int
nci_found(struct nci *n, unsigned ms)
{
	const uint64_t begun = n->port.now_ms(n->port.ctx);
	unsigned wrong = 0;

	if (n->state == NCI_OFF || n->state == NCI_IDLE) {
		return NCI_REFUSED;
	}
	for (;;) {
		if (n->state == NCI_ACTIVE || (n->state == NCI_CHOOSE && !n->more)) {
			if (n->tags != 0) {
				return (int)n->tags;
			}
			/* one that nobody here can say anything about */
			const int e = deactivate(n, 3);

			if (e != NCI_OK) {
				return e;
			}
		}
		if (n->state == NCI_IDLE) {
			return NCI_GONE;
		}
		const uint64_t gone = n->port.now_ms(n->port.ctx) - begun;

		if (gone >= ms) {
			/* it said that more were to be told of, and never did: those there are, then */
			if (n->state == NCI_CHOOSE && ++n->unfinished >= UNFINISHED) {
				n->more = false;
			}
			return 0;
		}
		const int asks = n->port.wait(n->port.ctx, (unsigned)(ms - gone));

		if (asks < 0) {
			return NCI_WIRE;
		}
		if (asks > 0) {
			const int e = take(n);

			if (e < 0 && ++wrong >= 3) {
				return e;
			}
		}
	}
}

bool
nci_same_tag(const struct nci_tag *a, const struct nci_tag *b)
{
	return a->technology == b->technology && a->uid_length == b->uid_length && a->uid_length != 0 &&
	    memcmp(a->uid, b->uid, a->technology == NCI_B ? 4 : a->uid_length) == 0;
}

int
nci_choose(struct nci *n, const struct nci_tag *wanted)
{
	const struct nci_tag t = *wanted;
	int e;

	if (n->state == NCI_ACTIVE) {
		/* to sleep, and then by its number */
		e = deactivate(n, 1);
		if (e == NCI_WIRE) {
			return e;
		}
	}
	if (n->state == NCI_CHOOSE) {
		const uint8_t d[] = { t.id, t.protocol, t.protocol == NCI_ISO_DEP ? 2 : 1 };
		const uint64_t begun = n->port.now_ms(n->port.ctx);

		n->fault = 0;
		e = order(n, RADIO, 4, d, sizeof(d));
		if (e == NCI_WIRE) {
			return e;
		}
		while (e == NCI_OK && n->fault == 0 && n->state == NCI_CHOOSE && n->port.now_ms(n->port.ctx) - begun < ON_MS) {
			const int asks = n->port.wait(n->port.ctx, 20);

			if (asks < 0 || (asks > 0 && take(n) == NCI_WIRE)) {
				return NCI_WIRE;
			}
		}
		if (n->state == NCI_ACTIVE && nci_same_tag(&n->active, &t)) {
			return NCI_OK;
		}
	}
	/* it did not wake: called anew with everybody else, and taken if it is the one that answers */
	const unsigned kinds = n->looks != 0 ? n->looks : NCI_LOOK_A | NCI_LOOK_B | NCI_LOOK_V;
	const uint64_t begun = n->port.now_ms(n->port.ctx);

	e = nci_look(n, kinds);
	while (e == NCI_OK && n->port.now_ms(n->port.ctx) - begun < ON_MS) {
		const int found = nci_found(n, 50);

		if (found == NCI_WIRE) {
			return NCI_WIRE;
		}
		if (found < 0) {
			break;
		}
		if (found > 0 && n->state == NCI_ACTIVE) {
			if (nci_same_tag(&n->active, &t)) {
				return NCI_OK;
			}
			break;
		}
		if (found > 0) {
			for (unsigned i = 0; i < n->tags; i++) {
				if (nci_same_tag(&n->tag[i], &t)) {
					const uint8_t d[] = { n->tag[i].id, n->tag[i].protocol, n->tag[i].protocol == NCI_ISO_DEP ? 2 : 1 };
					const bool *on = &n->tag[i].complete;

					e = order(n, RADIO, 4, d, sizeof(d));
					return e == NCI_WIRE ? e : e == NCI_OK && until(n, on, ON_MS) == 1 && n->state == NCI_ACTIVE ? NCI_OK : NCI_GONE;
				}
			}
			break;
		}
	}
	return e == NCI_WIRE ? e : NCI_GONE;
}

/* one message out, in as many pieces as the chip wants, each when it has room */
static int
say(struct nci *n, const uint8_t *d, unsigned length, unsigned ms)
{
	const uint64_t begun = n->port.now_ms(n->port.ctx);

	for (unsigned at = 0;;) {
		uint8_t m[NCI_PACKET];
		const unsigned most = n->payload < 255 ? n->payload : 255;
		const unsigned some = length - at < most ? length - at : most;

		while (n->credits == 0) {
			const uint64_t gone = n->port.now_ms(n->port.ctx) - begun;

			if (n->state != NCI_ACTIVE || n->fault != 0) {
				return NCI_GONE;
			}
			if (gone >= ms) {
				return NCI_NOTHING;
			}
			const int asks = n->port.wait(n->port.ctx, 10);

			if (asks < 0 || (asks > 0 && take(n) == NCI_WIRE)) {
				return NCI_WIRE;
			}
		}
		m[0] = at + some < length ? MORE : 0, m[1] = 0, m[2] = (uint8_t)some;
		if (some != 0) {
			memcpy(m + 3, d + at, some);
		}
		if (put(n, m, 3 + some) != NCI_OK) {
			return NCI_WIRE;
		}
		if (n->credits != 0xff) {
			n->credits--;
		}
		at += some;
		if (at >= length) {
			return NCI_OK;
		}
	}
}

static int
exchange(struct nci *n, const uint8_t *d, unsigned length, uint8_t *answer, unsigned size, unsigned ms)
{
	const uint64_t begun = n->port.now_ms(n->port.ctx);
	int e;

	if (n->state != NCI_ACTIVE || n->stale) {
		return NCI_GONE;
	}
	/* whatever it still had to say belongs to nobody any more */
	n->data = NULL;
	for (unsigned i = 0; i < 8 && n->port.wait(n->port.ctx, 0) > 0; i++) {
		if (take(n) == NCI_WIRE) {
			return NCI_WIRE;
		}
	}
	if (n->state != NCI_ACTIVE) {
		return NCI_GONE;
	}
	n->fault = 0;
	n->data = answer, n->data_size = size, n->data_length = 0, n->data_whole = n->data_over = false;
	e = say(n, d, length, ms);
	while (e == NCI_OK && !n->data_whole) {
		const uint64_t gone = n->port.now_ms(n->port.ctx) - begun;

		if (n->state != NCI_ACTIVE || n->fault != 0) {
			e = NCI_GONE;
			break;
		}
		if (gone >= ms) {
			e = NCI_NOTHING;
			break;
		}
		const int asks = n->port.wait(n->port.ctx, (unsigned)(ms - gone) > 50 ? 50 : (unsigned)(ms - gone));

		if (asks < 0 || (asks > 0 && take(n) == NCI_WIRE)) {
			e = NCI_WIRE;
		}
	}
	n->data = NULL;
	if (e == NCI_NOTHING) {
		n->stale = true;                /* its answer may come yet, and must not be taken for the next one's */
		return NCI_GONE;
	}
	return e != NCI_OK ? e : n->data_over ? NCI_NONSENSE : (int)n->data_length;
}

/* ISO 15693 is a maker's matter in NCI 1.0, and what is public does not say whether a byte of how it went follows the tag's own. The
 * tag tells: block 0 is flags and a whole number of two bytes, an error flags and one byte. */
static void
learn_trailer(struct nci *n)
{
	uint8_t ask[11] = { 0x22, 0x20 }, d[72];

	n->trailer_known = true, n->trailer = false;
	memcpy(ask + 2, n->active.uid, 8);
	const int got = exchange(n, ask, sizeof(ask), d, sizeof(d), 300);

	if (got >= 2) {
		n->trailer = (d[0] & 1) != 0 ? got == 3 : (got & 1) == 0;
	} else {
		n->trailer_known = false;       /* it did not answer: asked again the next time */
	}
}

int
nci_exchange(struct nci *n, const uint8_t *d, unsigned length, uint8_t *answer, unsigned size, unsigned ms)
{
	uint8_t trailing[NCI_PACKET];

	if (n->state != NCI_ACTIVE || length == 0) {
		return NCI_GONE;
	}
	if (n->active.protocol == NCI_ISO_DEP) {
		return exchange(n, d, length, answer, size, ms);
	}
	if (n->active.technology == NCI_V && n->active.protocol != NCI_T5T_2 && !n->trailer_known) {
		learn_trailer(n);
	}
	/* the frame of a type 2 or 15693 tag is short: read here, for the byte after it */
	const int got = exchange(n, d, length, trailing, sizeof(trailing), ms);
	const bool extra = n->active.technology != NCI_V || n->active.protocol == NCI_T5T_2 || n->trailer;

	if (got < 0 || !extra) {
		if (got > 0 && (unsigned)got > size) {
			return NCI_NONSENSE;
		}
		if (got > 0) {
			memcpy(answer, trailing, (unsigned)got);
		}
		return got;
	}
	if (got == 0) {
		return NCI_NONSENSE;
	}
	if (trailing[got - 1] != 0) {
		return NCI_GONE;                /* cut short on the air */
	}
	if ((unsigned)got - 1 > size) {
		return NCI_NONSENSE;
	}
	if (got > 1) {
		memcpy(answer, trailing, (unsigned)got - 1);
	}
	return got - 1;
}

bool
nci_present(struct nci *n)
{
	uint8_t d[NCI_PACKET];
	static const uint8_t block0[] = { 0x30, 0 };
	uint8_t single[11] = { 0x22, 0x20 };

	if (n->state != NCI_ACTIVE || n->stale) {
		return false;
	}
	if (n->active.protocol == NCI_ISO_DEP) {
		/* an empty message: the card's own way of saying it is there; its answer is empty too */
		return exchange(n, NULL, 0, d, sizeof(d), 300) >= 0;
	}
	if (n->active.technology == NCI_V) {
		memcpy(single + 2, n->active.uid, 8);
		return nci_exchange(n, single, sizeof(single), d, sizeof(d), 200) >= 0;
	}
	return nci_exchange(n, block0, sizeof(block0), d, sizeof(d), 200) >= 0;
}
