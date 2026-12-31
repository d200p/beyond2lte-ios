/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * S10 port, round 177: a HID report descriptor as the list of elements that
 * IOKit's IOHIDDevice shows a program, the values those elements have in a
 * report, and which game pads iOS has a driver for.
 *
 * b2l_hid_report.h reads a descriptor for what the kernel itself makes events
 * of (touches, keys, a knob). A game pad is different: on an iPhone the kernel
 * makes nothing of it. It shows the pad as an IOHIDDevice, and a plug-in of
 * iOS (one for each make of pad) opens that device, reads its reports and
 * sends it the ones for its motors and lights. That needs what this file has:
 *  - every element of the descriptor, also the ones of output and feature
 *    reports, in the order and with the numbers (cookies) of Apple's
 *    IOHIDFamily. The order matters: iOS's data base of pads names an element
 *    as "the third axis" or "the fifth button". What the order is, and which
 *    fields count as a button, was read in Apple's published source
 *    (IOHIDFamily-2238: IOHIDDescriptorParser, IOHIDElementContainer.cpp,
 *    IOHIDElementPrivate.cpp) and is said here in this file's own words:
 *      number 0 is a root that is not in the descriptor; then the collections
 *      as they come; then one empty element for each report id; then the
 *      buttons (fields of one bit, and arrays) of input, output and feature
 *      reports; then the other fields of input, output and feature reports;
 *      last one element for each report id that has input, whose value is the
 *      whole report;
 *    a program is told the list as a tree is walked: a collection, then all
 *    that is in it;
 *  - what differs: an array names its usages only, without the extra element
 *    of IOHIDFamily that has the usage 0xffffffff and stands for the array;
 *    and a usage past a field's count has no bits here, where IOHIDFamily
 *    would read the bits of the next field;
 *  - an element's value when a report comes, as the program's queue wants it.
 *
 * No kernel types: tests/test_hid_gamepad.py runs it on a computer. Every read
 * is bounded by the lengths given; a descriptor or a report of any content
 * ends in a list or an answer, never outside them.
 */
#ifndef B2L_HID_ELEMENTS_H
#define B2L_HID_ELEMENTS_H

#include <stdint.h>
#include <stddef.h>
#include <string.h>

#define B2L_HIDE_ELEMENTS   1024u   /* most a device may have; a pad has 20 to 200 */
#define B2L_HIDE_DEPTH      32u     /* nested collections */
#define B2L_HIDE_USAGES     128u    /* usages (or ranges of them) one main item names */
#define B2L_HIDE_STACK      8u      /* Push without Pop */
#define B2L_HIDE_BITS       65536u  /* of one report: 8 KB */
#define B2L_HIDE_WORDS      24u     /* of an element, as user space is told it */
#define B2L_HIDE_HEAD       20u     /* bytes before the value in a queue's entry */

/* IOHIDElementType, IOHIDReportType, and the bits of a main item. */
enum {
	B2L_HIDE_MISC = 1, B2L_HIDE_BUTTON = 2, B2L_HIDE_NULL = 5, B2L_HIDE_OUTPUT = 129, B2L_HIDE_FEATURE = 257,
	B2L_HIDE_COLLECTION = 513,
};
enum { B2L_HIDE_IN = 0, B2L_HIDE_OUT = 1, B2L_HIDE_FEAT = 2 };
enum { B2L_HIDE_VARIABLE = 2, B2L_HIDE_RELATIVE = 4 };

struct b2l_hide {
	uint32_t cookie, parent, type, collection, flags, page, usage;
	int32_t  lmin, lmax, pmin, pmax;
	uint32_t bits;                  /* of the whole value */
	uint32_t count;                 /* how many fields the descriptor says are in it */
	uint32_t report, unit, unit_exponent;
	uint32_t at;                    /* first bit in the report, its id included */
	uint32_t value;                 /* input elements: first word in the values */
	uint32_t select;                /* an array's usage: the number that names it */
	uint32_t slots, slot_bits;      /* an array: its fields; 0: no array */
	uint8_t  whole;                 /* the element that is the whole report */
	uint8_t  empty;                 /* a usage without bits */
};

struct b2l_hide_usage {
	uint32_t page, first, last;
	uint32_t range;
};

struct b2l_hide_globals {
	uint32_t page, unit, unit_exponent, size, count, id;
	int32_t  lmin, lmax, pmin, pmax;
};

/* What is known of a device beside its elements. About 9 KB: never on a stack. */
struct b2l_hide_dev {
	uint32_t bits[3][256];          /* of the report of each kind and id, its id included */
	uint8_t  seen[256];
	uint8_t  ids[256];              /* the report ids, as they come */
	uint32_t reports;
	uint32_t with_ids;
	uint32_t elements;              /* how many there are, or would be */
	uint32_t words;                 /* of all input values */
	uint32_t collections;           /* the root included */
	uint32_t bad;                   /* why reading ended early; 0 it did not */
	uint32_t pad, other;            /* top collections: game pads or joysticks; anything else that sends input */
	uint32_t page, usage;           /* of the first top collection */
	/* The rest is the reader's own. */
	struct b2l_hide *out;
	uint32_t room;
	struct b2l_hide_globals g, stack[B2L_HIDE_STACK];
	struct b2l_hide_usage used[B2L_HIDE_USAGES];
	uint32_t depth, usages, nest, up[B2L_HIDE_DEPTH];
	uint32_t in_collection, next_collection;
	uint32_t min_page, min, max, have_min, have_max;
};

static struct b2l_hide *
b2l_hide_new(struct b2l_hide_dev *d, uint32_t type, uint32_t parent)
{
	struct b2l_hide *e = NULL;              /* stays that when only counting */

	if (d->elements >= B2L_HIDE_ELEMENTS) {
		d->bad = 1;
		return NULL;
	}
	if (d->out != NULL) {
		if (d->elements >= d->room) {
			d->bad = 2;
			return NULL;
		}
		e = &d->out[d->elements];
		memset(e, 0, sizeof(*e));
		e->cookie = d->elements;
		e->type = type;
		e->parent = parent;
	}
	d->elements++;
	return e;
}

static void
b2l_hide_words(struct b2l_hide_dev *d, struct b2l_hide *e, uint32_t bits)
{
	const uint32_t words = bits == 0 ? 1 : (bits + 31) / 32;

	if (e != NULL) {
		e->value = d->words;
	}
	d->words += words;
}

/* The usages of one main item as elements. Buttons: fields of one bit, and arrays; the rest are values.
 * An item that names no usage is padding. */
static void
b2l_hide_fields(struct b2l_hide_dev *d, int kind, uint32_t modes, uint32_t start, int buttons)
{
	const struct b2l_hide_globals *g = &d->g;
	const int array = (modes & B2L_HIDE_VARIABLE) == 0;
	int32_t lmin = g->lmin, lmax = g->lmax, pmin, pmax;
	uint32_t done = 0;                      /* fields given a usage so far */
	uint32_t type;

	if (d->usages == 0 || (array || g->size == 1) != (buttons != 0) || g->size == 0) {
		return;
	}
	{       /* IOHIDFamily's idea of a range that does not fit its field, or is upside down */
		const int32_t most = (int32_t)((UINT64_C(1) << (g->size >= 32 ? 31 : g->size)) - 1);

		if (lmin > most) {
			lmin = 0;
		}
		if (lmax > most) {
			lmax = most;
		}
		if (lmin > lmax) {
			const int32_t swap = lmin;

			lmin = lmax;
			lmax = swap;
		}
	}
	pmin = g->pmin;
	pmax = g->pmax;
	if (pmin >= pmax) {
		pmin = lmin;
		pmax = lmax;
	}
	type = kind == B2L_HIDE_OUT ? B2L_HIDE_OUTPUT : kind == B2L_HIDE_FEAT ? B2L_HIDE_FEATURE :
	    buttons ? B2L_HIDE_BUTTON : B2L_HIDE_MISC;
	for (uint32_t u = 0; u < d->usages && d->bad == 0; u++) {
		const struct b2l_hide_usage *use = &d->used[u];
		uint32_t many = use->last - use->first + 1;

		for (uint32_t i = 0; i < many && d->bad == 0; i++) {
			struct b2l_hide *e;
			uint32_t fields = 1;            /* this usage's share of the item */

			if (g->count == 0 && use->range) {
				break;
			}
			/* The last usage named has all the fields that are left; for a button only the first counts. */
			if (!array && !buttons && !use->range && u + 1 == d->usages && g->count > done + 1) {
				fields = g->count - done;
			}
			e = b2l_hide_new(d, type, d->in_collection);
			if (e != NULL) {
				e->flags = modes & 0x1ff;
				e->page = use->page;
				e->usage = use->first + i;
				e->report = g->id;
				e->unit = g->unit;
				e->unit_exponent = g->unit_exponent;
				e->lmin = lmin;
				e->lmax = lmax;
				e->pmin = pmin;
				e->pmax = pmax;
				e->count = fields;
				e->bits = g->size * fields;
				e->at = start + (array ? 0 : done * g->size);
				if (buttons) {
					e->lmin = e->pmin = 0;
					e->lmax = e->pmax = 1;
					e->bits = 1;
				}
				if (array) {
					e->slots = g->count;
					e->slot_bits = g->size;
					e->select = (uint32_t)lmin + done;
				} else if (done >= g->count) {
					e->empty = 1;
				}
			}
			if (kind == B2L_HIDE_IN) {
				b2l_hide_words(d, e, buttons ? 1 : g->size * fields);
			}
			done += array ? 1 : fields;
		}
	}
}

static void
b2l_hide_usage(struct b2l_hide_dev *d, uint32_t page, uint32_t first, uint32_t last, uint32_t range)
{
	if (d->usages >= B2L_HIDE_USAGES || last < first) {
		return;
	}
	d->used[d->usages].page = page;
	d->used[d->usages].first = first;
	d->used[d->usages].last = last;
	d->used[d->usages].range = range;
	d->usages++;
}

static void
b2l_hide_id(struct b2l_hide_dev *d, uint32_t id)
{
	id &= 0xff;
	if (!d->seen[id]) {
		d->seen[id] = 1;
		if (d->reports < 256) {
			d->ids[d->reports++] = (uint8_t)id;
		}
	}
}

/*
 * One reading of the descriptor. pass 0 takes the collections and the report
 * ids, passes 1 to 3 the buttons of input, output and feature reports, passes
 * 4 to 6 the other fields.
 */
static void
b2l_hide_pass(struct b2l_hide_dev *d, const uint8_t *p, size_t n, int pass)
{
	size_t at = 0;

	memset(&d->g, 0, sizeof(d->g));
	d->depth = d->usages = d->nest = 0;
	d->in_collection = 0;
	d->next_collection = 1;
	d->have_min = d->have_max = 0;
	for (unsigned kind = 0; kind < 3; kind++) {
		for (unsigned id = 0; id < 256; id++) {
			d->bits[kind][id] = d->with_ids && id != 0 ? 8 : 0;
		}
	}
	while (at < n && d->bad == 0) {
		const uint8_t prefix = p[at++];
		const uint32_t type = (prefix >> 2) & 3, tag = prefix >> 4;
		uint32_t size = prefix & 3, u = 0;
		int32_t s;

		if (prefix == 0xfe) {                   /* a long item: length, tag, data; nobody uses them */
			if (n - at < 2 || n - at - 2 < p[at]) {
				d->bad = 3;
				return;
			}
			at += 2u + p[at];
			continue;
		}
		size = size == 3 ? 4 : size;
		if (n - at < size) {
			d->bad = 3;
			return;
		}
		for (uint32_t i = 0; i < size; i++) {
			u |= (uint32_t)p[at + i] << (8 * i);
		}
		at += size;
		s = size == 1 ? (int32_t)(int8_t)u : size == 2 ? (int32_t)(int16_t)u : (int32_t)u;
		if (type == 1) {                        /* global */
			switch (tag) {
			case 0: d->g.page = u; break;
			case 1: d->g.lmin = s; break;
			case 2: d->g.lmax = s; break;
			case 3: d->g.pmin = s; break;
			case 4: d->g.pmax = s; break;
			case 5: d->g.unit_exponent = u; break;
			case 6: d->g.unit = u; break;
			case 7: d->g.size = u; break;
			case 8:
				d->g.id = u & 0xff;
				if (pass == 0) {
					d->with_ids = 1;
					b2l_hide_id(d, u);
				}
				break;
			case 9: d->g.count = u; break;
			case 10:
				if (d->depth >= B2L_HIDE_STACK) {
					d->bad = 4;
					return;
				}
				d->stack[d->depth++] = d->g;
				break;
			case 11:
				if (d->depth == 0) {
					d->bad = 4;
					return;
				}
				d->g = d->stack[--d->depth];
				break;
			default: break;
			}
		} else if (type == 2) {                 /* local */
			const uint32_t page = size == 4 ? u >> 16 : d->g.page;
			const uint32_t usage = size == 4 ? u & 0xffff : u;

			if (tag == 0) {
				b2l_hide_usage(d, page, usage, usage, 0);
			} else if (tag == 1 || tag == 2) {
				if (tag == 1) {
					d->min = usage;
					d->have_min = 1;
				} else {
					d->max = usage;
					d->have_max = 1;
				}
				if (d->have_min && d->have_max) {
					if (d->min_page == page) {
						b2l_hide_usage(d, page, d->min, d->max, 1);
					}
					d->have_min = d->have_max = 0;
				}
				d->min_page = page;
			}
		} else if (type == 0) {                 /* main */
			if (tag == 10) {
				if (d->nest >= B2L_HIDE_DEPTH) {
					d->bad = 5;
					return;
				}
				if (pass == 0) {
					struct b2l_hide *e = b2l_hide_new(d, B2L_HIDE_COLLECTION, d->in_collection);
					const uint32_t page = d->usages ? d->used[0].page : d->g.page;
					const uint32_t usage = d->usages ? d->used[0].first : 0;

					if (e != NULL) {
						e->page = page;
						e->usage = usage;
						e->collection = u;
					}
					if (d->nest == 0 && u == 1) {
						if (d->page == 0) {
							d->page = page;
							d->usage = usage;
						}
						if (page == 1 && (usage == 4 || usage == 5)) {
							d->pad++;
						} else if (page == 0xd || (page == 1 && (usage == 1 || usage == 2 || (usage >= 6 && usage <= 8)))) {
							d->other++;     /* a screen, a mouse, a keyboard, a knob */
						}
					}
				}
				d->up[d->nest++] = d->in_collection;
				d->in_collection = d->next_collection++;
			} else if (tag == 12) {
				if (d->nest == 0) {
					d->bad = 5;
					return;
				}
				d->in_collection = d->up[--d->nest];
			} else if (tag == 8 || tag == 9 || tag == 11) {
				const int kind = tag == 8 ? B2L_HIDE_IN : tag == 9 ? B2L_HIDE_OUT : B2L_HIDE_FEAT;
				uint32_t *bits = &d->bits[kind][d->g.id];
				const uint64_t more = (uint64_t)d->g.size * d->g.count;

				if (more > B2L_HIDE_BITS || *bits + more > B2L_HIDE_BITS) {
					d->bad = 6;
					return;
				}
				if (pass == 1 + kind) {
					b2l_hide_fields(d, kind, u, *bits, 1);
				} else if (pass == 4 + kind) {
					b2l_hide_fields(d, kind, u, *bits, 0);
				}
				*bits += (uint32_t)more;
			}
			d->usages = 0;
			d->have_min = d->have_max = 0;
		}
	}
}

/*
 * Reads a descriptor. With out NULL it only counts: elements and words say how
 * much room a second call wants. Answers 0, or why the list ends early (the
 * list is then of no use).
 */
static int
b2l_hide_read(struct b2l_hide_dev *d, const uint8_t *p, size_t n, struct b2l_hide *out, uint32_t room)
{
	memset(d, 0, sizeof(*d));
	d->out = out;
	d->room = room;
	b2l_hide_new(d, B2L_HIDE_COLLECTION, 0);        /* the root */
	b2l_hide_id(d, 0);                              /* report 0 is always there, also when the others have names */
	b2l_hide_pass(d, p, n, 0);
	d->collections = d->elements;
	for (uint32_t i = 0; i < d->reports && d->bad == 0; i++) {
		struct b2l_hide *e = b2l_hide_new(d, B2L_HIDE_NULL, 0);

		if (e != NULL) {
			e->report = d->ids[i];
		}
		b2l_hide_words(d, e, 0);
	}
	for (int pass = 1; pass <= 6 && d->bad == 0; pass++) {
		b2l_hide_pass(d, p, n, pass);
	}
	for (uint32_t i = 0; i < d->reports && d->bad == 0; i++) {
		const uint32_t bits = d->bits[B2L_HIDE_IN][d->ids[i]];
		struct b2l_hide *e;

		if (bits == 0) {
			continue;
		}
		e = b2l_hide_new(d, B2L_HIDE_MISC, 0);
		if (e != NULL) {
			e->flags = B2L_HIDE_VARIABLE | B2L_HIDE_RELATIVE;
			e->report = d->ids[i];
			e->bits = bits;
			e->count = 1;
			e->whole = 1;
		}
	}
	return (int)d->bad;
}

/* An element in the words user space reads (IOHIDElementStruct). */
static void
b2l_hide_tell(const struct b2l_hide *e, uint32_t w[B2L_HIDE_WORDS])
{
	const uint32_t words = e->bits <= 32 ? 1 : (e->bits + 31) / 32;

	memset(w, 0, B2L_HIDE_WORDS * sizeof(uint32_t));
	w[0] = w[1] = e->cookie;
	w[2] = e->parent;
	w[3] = e->type;
	w[4] = e->collection;
	w[5] = e->flags;
	w[6] = e->page;
	w[7] = w[8] = e->usage;
	w[9] = (uint32_t)e->lmin;
	w[10] = (uint32_t)e->lmax;
	w[11] = (uint32_t)e->pmin;
	w[12] = (uint32_t)e->pmax;
	w[13] = w[14] = e->bits;
	w[15] = e->type == B2L_HIDE_COLLECTION || e->type == B2L_HIDE_NULL ? 0 : 1;
	w[16] = e->report;
	w[17] = e->unit;
	w[18] = e->unit_exponent;
	w[21] = (e->bits + 7) / 8;
	w[22] = 24 + (words - 1) * 4;           /* the size of the kernel's own record of the value */
	w[23] = e->count;
}

/*
 * The next element of the list user space gets: a collection, then all that is
 * in it. Call with 0 first and then with the last answer; 0 is the end.
 */
static uint32_t
b2l_hide_after(const struct b2l_hide *e, uint32_t n, uint32_t last)
{
	uint32_t in = last, from = 0;

	if (last >= n) {
		return 0;
	}
	if (last != 0 && e[last].type != B2L_HIDE_COLLECTION) {
		in = e[last].parent;
		from = last;
	}
	for (uint32_t turn = 0; turn <= n; turn++) {    /* each turn goes one collection up: never more than there are */
		for (uint32_t i = from + 1; i < n; i++) {
			if (e[i].parent == in && !e[i].whole && i != in) {
				return i;
			}
		}
		if (in == 0) {
			return 0;
		}
		from = in;
		in = e[in].parent;
	}
	return 0;
}

static uint32_t
b2l_hide_bits(const uint8_t *p, uint32_t at, uint32_t bits)
{
	uint64_t v = 0;
	const uint32_t shift = at & 7;

	for (uint32_t i = 0; i * 8 < shift + bits; i++) {       /* five bytes at most: bits is 32 or less */
		v |= (uint64_t)p[(at >> 3) + i] << (8 * i);
	}
	return (uint32_t)((v >> shift) & ((UINT64_C(1) << bits) - 1));
}

/* An input report's id, or -1 when the device has no such report, -2 when it is shorter than the descriptor says. */
static int
b2l_hide_check(const struct b2l_hide_dev *d, const uint8_t *p, size_t n)
{
	const uint32_t id = d->with_ids ? (n != 0 ? p[0] : 0u) : 0u;

	if (n == 0 || !d->seen[id] || d->bits[B2L_HIDE_IN][id] <= (d->with_ids ? 8u : 0u)) {
		return -1;
	}
	return (uint64_t)n * 8 < d->bits[B2L_HIDE_IN][id] ? -2 : (int)id;
}

/*
 * The value of one input element in a report that b2l_hide_check has let
 * through; 1 when it is news (it changed, or it says a movement).
 */
static int
b2l_hide_take(const struct b2l_hide *e, const uint8_t *p, size_t n, uint32_t *values)
{
	uint32_t *was = &values[e->value];
	const uint32_t words = e->bits <= 32 ? 1 : (e->bits + 31) / 32;
	int news = 0;

	if (e->empty || (uint64_t)e->at + (e->slots ? (uint64_t)e->slots * e->slot_bits : e->bits) > (uint64_t)n * 8) {
		return 0;
	}
	for (uint32_t w = 0; w < words; w++) {
		const uint32_t left = e->bits - w * 32, take = left < 32 ? left : 32;
		uint32_t v = 0;

		if (e->slots) {
			const uint32_t sb = e->slot_bits < 32 ? e->slot_bits : 32;

			for (uint32_t i = 0; i < e->slots && !v; i++) {
				v = b2l_hide_bits(p, e->at + i * e->slot_bits, sb) == e->select;
			}
		} else {
			v = b2l_hide_bits(p, e->at + w * 32, take);
			if (words == 1 && take < 32 && e->lmin < 0 && (v >> (take - 1)) != 0) {
				v |= ~0u << take;
			}
		}
		news |= v != was[w];
		was[w] = v;
	}
	return news || (!e->slots && (e->flags & B2L_HIDE_RELATIVE) != 0);
}

/*
 * An entry of a program's queue (IOHIDElementValue): the element's number, its
 * size over flags of 0, the time, a counter, the value. Answers the entry's
 * size in whole words, or 0 when it does not fit.
 */
static uint32_t
b2l_hide_entry(uint32_t cookie, uint64_t when, uint32_t turn, const void *value, uint32_t bytes, uint8_t *to, uint32_t room)
{
	const uint32_t size = (B2L_HIDE_HEAD + bytes + 3) & ~3u;
	const uint32_t total = (B2L_HIDE_HEAD + bytes) << 8;

	if (bytes > B2L_HIDE_BITS / 8 || size > room) {
		return 0;
	}
	memcpy(to, &cookie, 4);
	memcpy(to + 4, &total, 4);
	memcpy(to + 8, &when, 8);
	memcpy(to + 16, &turn, 4);
	if (size > B2L_HIDE_HEAD) {
		memset(to + size - 4, 0, 4);     /* what is after a value of odd bytes */
	}
	memcpy(to + B2L_HIDE_HEAD, value, bytes);
	return size;
}

/*
 * The pads iOS 27.2.1 has a plug-in of its own for, by maker and product: the
 * facts of an iPhone's AppleGameControllerPersonality. Every other pad is
 * looked up by iOS itself (gamecontrollerd and its data base of pads).
 */
struct b2l_pad_make {
	uint16_t vendor, product;
	const char *category;
};
static const struct b2l_pad_make b2l_pad_makes[] = {
	{ 0x054c, 0x0ce6, "ps5" }, { 0x054c, 0x0df2, "ps5" },           /* DualSense, DualSense Edge */
	{ 0x054c, 0x09cc, "ps4" }, { 0x054c, 0x05c4, "ps4" },           /* DualShock 4 */
	{ 0x054c, 0x0e5f, "psaccess" },
	{ 0x045e, 0x02e0, "xbox" }, { 0x045e, 0x02fd, "xbox" }, { 0x045e, 0x0b20, "xbox" },     /* Xbox One, by Bluetooth */
	{ 0x045e, 0x0b13, "xbox" }, { 0x045e, 0x0b23, "xbox" }, { 0x045e, 0x0b4f, "xbox" },     /* Xbox Series */
	{ 0x045e, 0x0b02, "xbox" }, { 0x045e, 0x0b05, "xbox" }, { 0x045e, 0x0b22, "xbox" }, { 0x045e, 0x0b3c, "xbox" }, /* Elite 2 */
	{ 0x045e, 0x0b0c, "xbox" }, { 0x045e, 0x0b21, "xbox" },         /* Adaptive */
	{ 0x045e, 0x028e, "xbox" }, { 0x045e, 0x02ea, "xbox" }, { 0x045e, 0x0b00, "xbox" }, { 0x045e, 0x0b12, "xbox" }, /* by wire */
	{ 0x057e, 0x2006, "switch" }, { 0x057e, 0x2007, "switch" }, { 0x057e, 0x200e, "switch" },       /* Joy-Con */
	{ 0x057e, 0x2009, "switch" }, { 0x057e, 0x2017, "switch" }, { 0x057e, 0x2019, "switch" },       /* Pro, SNES, N64 */
	{ 0x0171, 0x0419, "luna" },
};

static const char *
b2l_pad_category(uint32_t vendor, uint32_t product)
{
	for (unsigned i = 0; i < sizeof(b2l_pad_makes) / sizeof(b2l_pad_makes[0]); i++) {
		if (b2l_pad_makes[i].vendor == vendor && b2l_pad_makes[i].product == product) {
			return b2l_pad_makes[i].category;
		}
	}
	return NULL;
}

/*
 * Is this device to be shown as a game pad? When one of its top collections is
 * a pad's or a joystick's; but a device that is also a keyboard, a mouse or a
 * screen stays what it was before, unless it is one of the makes above.
 */
static int
b2l_pad_is(const struct b2l_hide_dev *d, uint32_t vendor, uint32_t product)
{
	return d->pad != 0 && (d->other == 0 || b2l_pad_category(vendor, product) != NULL);
}

/*
 * Pads made for iPhone (MFi) are the ones the kernel does make events of. How
 * IOHIDFamily knows one: a pad with the four directions of its cross as four
 * fields, buttons 1 to 8, and the consumer page's "AC home", which is its menu
 * button. With two sticks and two triggers it is an extended one, and only
 * those are taken here (the others are of 2013, without sticks).
 */
enum {
	B2L_MFI_X, B2L_MFI_Y, B2L_MFI_Z, B2L_MFI_RZ,                    /* sticks: -1 to 1 */
	B2L_MFI_UP, B2L_MFI_DOWN, B2L_MFI_LEFT, B2L_MFI_RIGHT,          /* the rest: 0 to 1 */
	B2L_MFI_B1,                                                     /* button 1; 2 to 16 follow */
	B2L_MFI_HOME = B2L_MFI_B1 + 16,
	B2L_MFI_FIELDS
};
struct b2l_mfi {
	uint32_t element[B2L_MFI_FIELDS];       /* its number; 0 none */
	int32_t  now[B2L_MFI_FIELDS];           /* 16.16 */
};

static int
b2l_mfi_find(struct b2l_mfi *m, const struct b2l_hide *e, uint32_t n)
{
	memset(m, 0, sizeof(*m));
	for (uint32_t i = 1; i < n; i++) {
		int f = -1;

		if ((e[i].type != B2L_HIDE_MISC && e[i].type != B2L_HIDE_BUTTON) || e[i].whole || e[i].empty || e[i].slots ||
		    e[i].bits > 32 || (e[i].flags & B2L_HIDE_RELATIVE) != 0) {
			continue;
		}
		if (e[i].page == 1 && e[i].usage >= 0x30 && e[i].usage <= 0x32) {
			f = B2L_MFI_X + (int)(e[i].usage - 0x30);
		} else if (e[i].page == 1 && e[i].usage == 0x35) {
			f = B2L_MFI_RZ;
		} else if (e[i].page == 1 && e[i].usage >= 0x90 && e[i].usage <= 0x93) {
			static const uint8_t way[] = { B2L_MFI_UP, B2L_MFI_DOWN, B2L_MFI_RIGHT, B2L_MFI_LEFT };  /* the usages' order */

			f = way[e[i].usage - 0x90];
		} else if (e[i].page == 9 && e[i].usage >= 1 && e[i].usage <= 16) {
			f = B2L_MFI_B1 + (int)e[i].usage - 1;
		} else if (e[i].page == 0xc && e[i].usage == 0x223) {
			f = B2L_MFI_HOME;
		}
		if (f >= 0 && m->element[f] == 0) {
			m->element[f] = i;
		}
	}
	for (int f = 0; f < B2L_MFI_B1 + 8; f++) {
		if (m->element[f] == 0) {
			return 0;
		}
	}
	return m->element[B2L_MFI_HOME] != 0;
}

/* The fields' values after a report; 1 when the pad moved, 2 when its menu button did, 3 both. */
static int
b2l_mfi_take(struct b2l_mfi *m, const struct b2l_hide *e, const uint32_t *values)
{
	int news = 0;

	for (int f = 0; f < B2L_MFI_FIELDS; f++) {
		const struct b2l_hide *of = &e[m->element[f]];
		int64_t v, range;

		if (m->element[f] == 0) {
			continue;
		}
		v = of->lmin < 0 ? (int64_t)(int32_t)values[of->value] : (int64_t)values[of->value];
		range = (int64_t)of->lmax - of->lmin;
		v = v < of->lmin ? of->lmin : v > of->lmax ? of->lmax : v;
		if (range <= 0) {
			v = 0;
		} else if (f <= B2L_MFI_RZ) {
			v = (2 * (v - of->lmin) - range) * 65536 / range;
		} else {
			v = (v - of->lmin) * 65536 / range;
		}
		if (m->now[f] != (int32_t)v) {
			m->now[f] = (int32_t)v;
			news |= f == B2L_MFI_HOME ? 2 : 1;
		}
	}
	return news;
}

#endif /* B2L_HID_ELEMENTS_H */
