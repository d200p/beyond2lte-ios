/* SPDX-License-Identifier: BSD-2-Clause */
/* S10 port, round 177: ndef.h has what this is. */
#include "ndef.h"

#include <string.h>

#define T2T_MS          250u
#define T4T_MS          3000u           /* a card may ask for time, and the chip gives it */
#define T5T_MS          400u
#define T2T_END         1024u           /* the first sector; what lies beyond is not read here */

/* ---- type 2: blocks of 4 bytes, four at a time -------------------------------------------------------------- */

struct window { struct nci *n; const struct ndef_place *p; uint32_t from, have; uint8_t d[256]; int e; };

static int
t2t_get(struct window *w, uint32_t at)
{
	if (at >= w->from && at < w->from + w->have) {
		return w->d[at - w->from];
	}
	if (at >= T2T_END) {
		return w->e = NCI_NONSENSE;
	}
	const uint8_t ask[] = { 0x30, (uint8_t)(at / 4) };
	int got = NCI_GONE;

	for (unsigned i = 0; i < 2 && got != 16; i++) {
		got = nci_exchange(w->n, ask, sizeof(ask), w->d, 16, T2T_MS);
		if (got >= 0 && got != 16) {
			return w->e = NCI_REFUSED;              /* four bits: it does not let that be read, and sleeps now */
		}
		if (got == NCI_WIRE) {
			break;
		}
	}
	w->have = 0;
	if (got != 16) {
		return w->e = got;
	}
	w->from = at / 4 * 4, w->have = 16;
	return w->d[at - w->from];
}

/* ---- type 5: blocks of the tag's own length ------------------------------------------------------------------ */

static int
t5t_blocks(struct nci *n, const struct ndef_place *p, uint32_t first, uint32_t count, uint8_t *d, uint32_t size)
{
	uint8_t ask[16], got[NCI_PACKET];
	unsigned l = 0;

	ask[l++] = 0x22;                                /* fast, and to this tag alone */
	ask[l++] = (uint8_t)(count > 1 ? 0x23 : 0x20) + (p->wide ? 0x10 : 0);
	memcpy(ask + l, n->active.uid, 8), l += 8;
	ask[l++] = (uint8_t)first;
	if (p->wide) {
		ask[l++] = (uint8_t)(first >> 8);
	}
	if (count > 1) {
		ask[l++] = (uint8_t)(count - 1);
		if (p->wide) {
			ask[l++] = 0;
		}
	}
	int r = NCI_GONE;

	for (unsigned i = 0; i < 2 && r == NCI_GONE; i++) {
		r = nci_exchange(n, ask, l, got, sizeof(got), T5T_MS);
	}
	if (r < 0) {
		return r;
	}
	if (r < 2 || (got[0] & 1) != 0) {
		return NCI_REFUSED;
	}
	if ((uint32_t)r - 1 > size) {
		return NCI_NONSENSE;
	}
	memcpy(d, got + 1, (unsigned)r - 1);
	return r - 1;
}

static int
t5t_get(struct window *w, uint32_t at)
{
	const struct ndef_place *p = w->p;

	if (at >= w->from && at < w->from + w->have) {
		return w->d[at - w->from];
	}
	const uint32_t first = at / p->block;
	uint32_t count = 1;

	if (first >= p->blocks) {
		return w->e = NCI_NONSENSE;
	}
	if (p->several) {
		/* not across a border of 32 blocks, where a tag's sectors end */
		count = 128 / p->block;
		count = count > 32 - first % 32 ? 32 - first % 32 : count;
		count = count > p->blocks - first ? p->blocks - first : count;
	}
	w->have = 0;
	int got = t5t_blocks(w->n, p, first, count, w->d, sizeof(w->d));

	if (got == NCI_REFUSED && count > 1) {
		count = 1;                                      /* it said it could, and cannot */
		got = t5t_blocks(w->n, p, first, 1, w->d, sizeof(w->d));
	}
	if (got < 0) {
		return w->e = got;
	}
	if ((uint32_t)got != count * p->block) {
		return w->e = NCI_NONSENSE;
	}
	w->from = first * p->block, w->have = (uint32_t)got;
	return w->d[at - w->from];
}

/* ---- the records both have: a kind, a length of one or three bytes, that ------------------------------------- */

typedef int (*getter)(struct window *w, uint32_t at);

static uint32_t
past_holes(const struct ndef_place *p, uint32_t at)
{
	for (unsigned turns = 0; turns < 4; turns++) {
		for (unsigned i = 0; i < p->hole; i++) {
			if (at >= p->holes[i].at && at < p->holes[i].at + p->holes[i].length) {
				at = p->holes[i].at + p->holes[i].length;
			}
		}
	}
	return at;
}

static int
next(struct window *w, getter get, uint32_t *at, uint32_t end)
{
	*at = past_holes(w->p, *at);
	if (*at >= end) {
		return w->e = NCI_REFUSED;
	}
	return get(w, (*at)++);
}

static int
walk(struct window *w, getter get, struct ndef_place *p, uint32_t at, uint32_t end)
{
	for (;;) {
		const int kind = next(w, get, &at, end);
		int c, high, low;

		if (kind < 0) {
			return kind;
		}
		if (kind == 0) {
			continue;                               /* a filler, one byte */
		}
		if (kind == 0xfe) {
			return NCI_REFUSED;                     /* the end, and no message before it */
		}
		if ((c = next(w, get, &at, end)) < 0) {
			return c;
		}
		uint32_t length = (uint32_t)c;

		if (c == 0xff) {
			if ((high = next(w, get, &at, end)) < 0 || (low = next(w, get, &at, end)) < 0) {
				return w->e;
			}
			length = (uint32_t)high << 8 | (uint32_t)low;
		}
		if (kind == 3) {
			at = past_holes(p, at);
			uint32_t room = end > at ? end - at : 0;

			for (unsigned i = 0; i < p->hole; i++) {
				if (p->holes[i].at >= at && p->holes[i].at < end) {
					const uint32_t left = end - p->holes[i].at;

					room -= p->holes[i].length < left ? p->holes[i].length : left;
				}
			}
			p->at = at, p->length = length, p->room = room;
			return length > room || length > NDEF_MOST ? NCI_NONSENSE : NCI_OK;
		}
		if ((kind == 1 || kind == 2) && length == 3 && get == t2t_get) {
			/* bytes for its locks (in bits) or for itself: which page and byte, how many, how long a page is */
			int v[3];

			for (unsigned i = 0; i < 3; i++) {
				if ((v[i] = next(w, get, &at, end)) < 0) {
					return v[i];
				}
			}
			const uint32_t many = v[1] == 0 ? 256 : (uint32_t)v[1];

			if (p->hole < sizeof(p->holes) / sizeof(p->holes[0])) {
				p->holes[p->hole].at = ((uint32_t)v[0] >> 4) * (1u << (v[2] & 15)) + ((uint32_t)v[0] & 15);
				p->holes[p->hole++].length = kind == 1 ? (many + 7) / 8 : many;
			}
			continue;
		}
		/* somebody else's: over it */
		for (uint32_t i = 0; i < length; i++) {
			at = past_holes(p, at) + 1;
			if (at > end) {
				return NCI_REFUSED;
			}
		}
	}
}

/* ---- type 4: files on a card --------------------------------------------------------------------------------- */

static int
apdu(struct nci *n, const uint8_t *ask, unsigned length, uint8_t *d, unsigned size, unsigned *status)
{
	uint8_t got[260];
	const int r = nci_exchange(n, ask, length, got, sizeof(got), T4T_MS);

	if (r < 2) {
		return r < 0 ? r : NCI_NONSENSE;
	}
	*status = (unsigned)got[r - 2] << 8 | got[r - 1];
	if ((unsigned)r - 2 > size) {
		return NCI_NONSENSE;
	}
	if (r > 2) {
		memcpy(d, got, (unsigned)r - 2);
	}
	return r - 2;
}

static int
t4t_file(struct nci *n, const uint8_t id[2], uint8_t how)
{
	const uint8_t ask[] = { 0, 0xa4, 0, how, 2, id[0], id[1] };
	uint8_t d[256];
	unsigned status = 0;
	const int r = apdu(n, ask, sizeof(ask), d, sizeof(d), &status);

	return r < 0 ? r : status == 0x9000 ? NCI_OK : NCI_REFUSED;
}

static int
t4t_read(struct nci *n, uint32_t at, uint8_t many, uint8_t *d)
{
	const uint8_t ask[] = { 0, 0xb0, (uint8_t)(at >> 8), (uint8_t)at, many };
	unsigned status = 0;
	const int r = apdu(n, ask, sizeof(ask), d, many, &status);

	/* 6282: the file ended before that */
	return r < 0 ? r : status == 0x9000 || (status == 0x6282 && r > 0) ? r : NCI_REFUSED;
}

static int
t4t_find(struct nci *n, struct ndef_place *p)
{
	static const uint8_t cc[2] = { 0xe1, 0x03 };
	uint8_t d[256], how = 0x0c;
	unsigned status = 0;
	int r = NCI_REFUSED;

	/* the application of the documents from 2.0 on, then that of 1.0, whose files are chosen without that bit */
	for (unsigned version = 0; version < 2; version++) {
		const uint8_t ask[] = { 0, 0xa4, 4, 0, 7, 0xd2, 0x76, 0, 0, 0x85, 1, version == 0 ? 1 : 0, 0 };

		r = apdu(n, ask, version == 0 ? 13 : 12, d, sizeof(d), &status);
		if (r < 0) {
			return r;
		}
		if (status == 0x9000) {
			how = version == 0 ? 0x0c : 0;
			break;
		}
		r = NCI_REFUSED;
	}
	if (r < 0) {
		return r;
	}
	if ((r = t4t_file(n, cc, how)) != NCI_OK) {
		return r;
	}
	/* how long (2), version, the most read at once (2), written at once (2); 4, 6, the file (2), its size (2), who may read, who write */
	r = t4t_read(n, 0, 15, d);
	if (r < 0) {
		return r;
	}
	if (r < 15 || d[7] != 4 || d[8] < 6) {
		return NCI_REFUSED;
	}
	const uint32_t most = (uint32_t)d[3] << 8 | d[4], size = (uint32_t)d[11] << 8 | d[12];

	if (d[13] != 0 || size < 5) {
		return NCI_REFUSED;                     /* its message is not for everybody */
	}
	p->file[0] = d[9], p->file[1] = d[10];
	p->piece = (uint16_t)(most == 0 ? 15 : most > 250 ? 250 : most);
	p->locked = d[14] != 0;
	p->room = size - 2 > NDEF_MOST ? NDEF_MOST : size - 2;
	if ((r = t4t_file(n, p->file, how)) != NCI_OK) {
		return r;
	}
	r = t4t_read(n, 0, 2, d);
	if (r < 0) {
		return r;
	}
	if (r != 2) {
		return NCI_NONSENSE;
	}
	p->length = (uint32_t)d[0] << 8 | d[1];
	p->at = 2;
	return p->length > p->room ? NCI_NONSENSE : NCI_OK;
}

/* -------------------------------------------------------------------------------------------------------------- */

static int
t2t_find(struct nci *n, struct ndef_place *p)
{
	struct window w = { .n = n, .p = p };
	uint8_t cc[4];

	for (unsigned i = 0; i < 4; i++) {
		const int v = t2t_get(&w, 12 + i);

		if (v < 0) {
			return v;
		}
		cc[i] = (uint8_t)v;
	}
	/* E1, the version, how many times 8 bytes, who may read (high) and write (low) */
	if (cc[0] != 0xe1 || cc[1] >> 4 != 1 || cc[2] == 0 || cc[3] >> 4 != 0) {
		return NCI_REFUSED;
	}
	p->locked = (cc[3] & 15) != 0;
	return walk(&w, t2t_get, p, 16, 16 + 8u * cc[2]);
}

static int
t5t_find(struct nci *n, struct ndef_place *p)
{
	struct window w = { .n = n, .p = p };
	uint8_t cc[72];
	int got = t5t_blocks(n, p, 0, 1, cc, sizeof(cc));

	if (got < 0) {
		return got;
	}
	/* E1, or E2 with block numbers of two bytes; the version (01), who may read, who write; how many times 8 bytes, or 0 and then
	 * the third and fourth pair; whether several blocks may be read at once */
	if (got < 4 || (cc[0] != 0xe1 && cc[0] != 0xe2) || cc[1] >> 6 != 1 || (cc[1] >> 2 & 3) != 0) {
		return NCI_REFUSED;
	}
	p->block = (uint32_t)got;
	uint32_t length = cc[2], begins = 4;

	if (length == 0) {
		if (got < 8) {
			const int second = t5t_blocks(n, p, 1, 1, cc + 4, sizeof(cc) - 4);

			if (second < 4) {
				return second < 0 ? second : NCI_NONSENSE;
			}
		}
		length = (uint32_t)cc[6] << 8 | cc[7], begins = 8;
	}
	if (length == 0) {
		return NCI_REFUSED;
	}
	p->wide = cc[0] == 0xe2;
	p->several = (cc[3] & 1) != 0;
	p->locked = (cc[1] & 3) != 0;
	const uint32_t end = begins + 8 * length;

	p->blocks = (end + p->block - 1) / p->block;
	if (!p->wide && p->blocks > 256) {
		p->blocks = 256;
	}
	return walk(&w, t5t_get, p, begins, end < p->blocks * p->block ? end : p->blocks * p->block);
}

int
ndef_find(struct nci *n, struct ndef_place *p)
{
	*p = (struct ndef_place){ 0 };
	if (n->state != NCI_ACTIVE) {
		return NCI_GONE;
	}
	if (n->active.protocol == NCI_ISO_DEP) {
		return t4t_find(n, p);
	}
	if (n->active.protocol == NCI_T2T) {
		return t2t_find(n, p);
	}
	if (n->active.technology == NCI_V) {
		return t5t_find(n, p);
	}
	return NCI_REFUSED;
}

int
ndef_read(struct nci *n, const struct ndef_place *p, uint8_t *d, uint32_t size)
{
	if (p->length > size || p->length > NDEF_MOST) {
		return NCI_NONSENSE;
	}
	if (n->state != NCI_ACTIVE) {
		return NCI_GONE;
	}
	if (n->active.protocol == NCI_ISO_DEP) {
		/* its file is the one chosen last by ndef_find() */
		for (uint32_t at = 0; at < p->length;) {
			const uint32_t left = p->length - at;
			const int r = t4t_read(n, p->at + at, (uint8_t)(left < p->piece ? left : p->piece), d + at);

			if (r <= 0) {
				return r < 0 ? r : NCI_NONSENSE;
			}
			at += (uint32_t)r;
		}
		return (int)p->length;
	}
	struct window w = { .n = n, .p = p };
	const getter get = n->active.technology == NCI_V ? t5t_get : t2t_get;
	uint32_t at = p->at;

	for (uint32_t i = 0; i < p->length; i++) {
		at = past_holes(p, at);
		const int v = get(&w, at++);

		if (v < 0) {
			return v;
		}
		d[i] = (uint8_t)v;
	}
	return (int)p->length;
}
