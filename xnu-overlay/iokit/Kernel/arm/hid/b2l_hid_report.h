/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * S10 port, round 130: a HID report descriptor read, and a device's reports
 * turned into what iOS's event system is told (touches, keys, a wheel, a
 * knob's axes). For the virtual HID devices user space makes (B2LHIDResource.h)
 * and, above all, the ones CarPlay makes from a car's own descriptor: the
 * car's touch screen, knob and buttons reach the phone as raw HID reports.
 *
 * An iPhone's kernel does this in IOHIDFamily's event driver, which this
 * kernel does not have. What that driver takes from a descriptor, and what it
 * sends for it, was read in Apple's published source (IOHIDFamily-2238,
 * IOHIDEventDriver.cpp) and is said here in this file's own words:
 *  - a digitizer's contacts are the fields of one collection: an application
 *    collection of the digitizer page (usages 0x01..0x0e) or a physical or
 *    logical one (stylus 0x20, puck 0x21, finger 0x22). Position is X and Y of
 *    the generic desktop page, not relative; tip switch, touch or button 1
 *    say "touching", in range says "in range", contact identifier (or
 *    transducer index) names the contact;
 *  - keys are the fields of the keyboard page (usages 0x04..0xe7), of the
 *    consumer, telephony and camera control pages, and twenty usages of the
 *    generic desktop page (start, select, the system controls, the D-pad, do
 *    not disturb): down when the value is not zero, told when it changes;
 *  - wheel and dial are a vertical scroll, Z a horizontal one, the consumer
 *    page's AC pan a horizontal one the other way round;
 *  - in a multi-axis controller (the knob), X Y Z Rx Ry Rz are six axes from
 *    -1 to 1 and the button page's fields a button mask.
 * Nothing else of a descriptor becomes an event here; such fields are counted
 * (other), so that a log line says a device has more than this understands.
 *
 * The format is USB's (Device Class Definition for HID 1.11, section 6.2.2):
 * items of one prefix byte and 0, 1, 2 or 4 data bytes; fields of a report are
 * packed from bit 0 of its first byte, after the report's id when the
 * descriptor uses ids.
 *
 * No kernel types: tests/test_hid_report.py runs it on a computer. Every read
 * is bounded by the lengths given; a descriptor or a report of any content
 * ends in a table or an answer, never outside them.
 */
#ifndef B2L_HID_REPORT_H
#define B2L_HID_REPORT_H

#include <stdint.h>
#include <stddef.h>

#define B2L_HIDR_FIELDS    160     /* input fields kept */
#define B2L_HIDR_REPORTS   16      /* report ids */
#define B2L_HIDR_CONTACTS  10
#define B2L_HIDR_KEYS      24      /* key changes one report can give */
#define B2L_HIDR_HELD      16      /* array keys held down at once */
#define B2L_HIDR_USAGES    64      /* usages one main item can name */
#define B2L_HIDR_POOL      96      /* usages of arrays that name them one by one */
#define B2L_HIDR_DEPTH     8       /* nested collections */
#define B2L_HIDR_GROUPS    24      /* digitizer transducers */

#define B2L_HIDR_U(page, usage) (((uint32_t)(page) << 16) | (uint32_t)(usage))
#define B2L_HIDR_PAGE(u)        ((uint32_t)(u) >> 16)
#define B2L_HIDR_ID(u)          ((uint32_t)(u) & 0xffffu)

enum {
	B2L_HIDR_OTHER = 0,
	B2L_HIDR_X, B2L_HIDR_Y,               /* a contact's position */
	B2L_HIDR_TIP, B2L_HIDR_RANGE,         /* touching; in range */
	B2L_HIDR_CONTACT,                     /* the contact's name */
	B2L_HIDR_COUNT,                       /* how many contacts of the report are real */
	B2L_HIDR_KEY, B2L_HIDR_KEY_ARRAY,
	B2L_HIDR_SCROLL_V, B2L_HIDR_SCROLL_H, B2L_HIDR_SCROLL_PAN,
	B2L_HIDR_AXIS, B2L_HIDR_BUTTON,
};

struct b2l_hidr_field {
	uint32_t usage;         /* page << 16 | usage; an array's first usage */
	uint32_t usage_last;    /* an array's last usage; else the same */
	int32_t  lmin, lmax;
	uint16_t bit, bits;     /* in the report's data, after the id */
	uint8_t  report;        /* report id; 0 when the descriptor has none */
	uint8_t  kind;
	uint8_t  group;         /* the digitizer transducer it belongs to; 0 none */
	uint8_t  relative;
	uint8_t  pool, pool_n;  /* an array naming its usages one by one: where they are, how many */
};

struct b2l_hidr_desc {
	struct b2l_hidr_field field[B2L_HIDR_FIELDS];
	uint32_t pool[B2L_HIDR_POOL];
	struct { uint8_t id; uint16_t bits; } report[B2L_HIDR_REPORTS];
	uint16_t fields, reports, pooled;
	uint32_t app;           /* the first application collection: what the device is */
	uint8_t  ids;           /* reports begin with their id */
	uint8_t  groups;
	uint16_t touch, keys, scroll, axes;   /* fields of each family */
	uint16_t other;         /* input fields that become nothing here */
	uint16_t dropped;       /* fields, reports or transducers past the tables */
	uint16_t bad;           /* the descriptor ended inside an item, or closed a collection it had not opened */
};

static inline int
b2l_hidr_key_usage(uint32_t u)
{
	const uint32_t page = B2L_HIDR_PAGE(u), id = B2L_HIDR_ID(u);

	switch (page) {
	case 0x07:
		return id >= 0x04 && id <= 0xe7;
	case 0x0c:
		return id != 0 && id != 0x238;        /* AC pan is a scroll */
	case 0x0b:
	case 0x90:
		return id != 0;
	case 0x01:
		return id == 0x3d || id == 0x3e || (id >= 0x81 && id <= 0x8d) || (id >= 0x90 && id <= 0x93) || id == 0x9b;
	default:
		return 0;
	}
}

/* What a variable input field is, by its usage and by where it sits. */
static inline uint8_t
b2l_hidr_kind(uint32_t u, uint32_t app, unsigned group, int relative)
{
	const uint32_t page = B2L_HIDR_PAGE(u), id = B2L_HIDR_ID(u);

	if (u == B2L_HIDR_U(0x0d, 0x54)) {
		return B2L_HIDR_COUNT;
	}
	if (group != 0) {
		if (page == 0x01 && !relative && (id == 0x30 || id == 0x31)) {
			return id == 0x30 ? B2L_HIDR_X : B2L_HIDR_Y;
		}
		if (page == 0x0d) {
			return id == 0x42 || id == 0x33 ? B2L_HIDR_TIP : id == 0x32 ? B2L_HIDR_RANGE :
			       id == 0x51 || id == 0x38 ? B2L_HIDR_CONTACT : B2L_HIDR_OTHER;
		}
		if (u == B2L_HIDR_U(0x09, 1)) {
			return B2L_HIDR_TIP;
		}
		return B2L_HIDR_OTHER;
	}
	if (app == B2L_HIDR_U(0x01, 0x08)) {
		if (page == 0x01 && id >= 0x30 && id <= 0x35 && !relative) {
			return B2L_HIDR_AXIS;
		}
		if (page == 0x09 && id >= 1 && id <= 32) {
			return B2L_HIDR_BUTTON;
		}
	}
	if (u == B2L_HIDR_U(0x01, 0x37) || u == B2L_HIDR_U(0x01, 0x38)) {
		return B2L_HIDR_SCROLL_V;
	}
	if (u == B2L_HIDR_U(0x01, 0x32)) {
		return B2L_HIDR_SCROLL_H;
	}
	if (u == B2L_HIDR_U(0x0c, 0x238)) {
		return B2L_HIDR_SCROLL_PAN;
	}
	return b2l_hidr_key_usage(u) ? B2L_HIDR_KEY : B2L_HIDR_OTHER;
}

static inline void
b2l_hidr_tally(struct b2l_hidr_desc *d, unsigned kind)
{
	uint16_t *n = kind == B2L_HIDR_OTHER ? &d->other :
	    kind == B2L_HIDR_KEY || kind == B2L_HIDR_KEY_ARRAY ? &d->keys :
	    kind == B2L_HIDR_SCROLL_V || kind == B2L_HIDR_SCROLL_H || kind == B2L_HIDR_SCROLL_PAN ? &d->scroll :
	    kind == B2L_HIDR_AXIS || kind == B2L_HIDR_BUTTON ? &d->axes : &d->touch;

	if (*n != 0xffff) {
		(*n)++;
	}
}

/* The bits of a report id used so far; NULL when the table of ids is full. */
static inline uint16_t *
b2l_hidr_report_bits(struct b2l_hidr_desc *d, uint8_t id)
{
	for (unsigned i = 0; i < d->reports; i++) {
		if (d->report[i].id == id) {
			return &d->report[i].bits;
		}
	}
	if (d->reports >= B2L_HIDR_REPORTS) {
		return NULL;
	}
	d->report[d->reports].id = id;
	d->report[d->reports].bits = 0;
	return &d->report[d->reports++].bits;
}

/*
 * Read a report descriptor into the table. Returns 0, also for a descriptor
 * that names nothing; -1 when there is no descriptor or no table. What did not
 * fit or did not parse is counted in the table (dropped, bad), and what was
 * read up to there stays.
 */
static inline int
b2l_hidr_parse(const uint8_t *desc, size_t len, struct b2l_hidr_desc *d)
{
	struct { uint32_t page; int32_t lmin, lmax; uint32_t size, count; uint8_t id; } g = { 0, 0, 0, 0, 0, 0 }, saved[4];
	struct { uint32_t usage; uint8_t type, group; } open[B2L_HIDR_DEPTH];
	uint32_t usages[B2L_HIDR_USAGES], range_first = 0, range_last = 0;
	unsigned n_usages = 0, n_saved = 0, depth = 0, lost_depth = 0, have_first = 0, have_range = 0;
	size_t at = 0;

	if (d == NULL) {
		return -1;
	}
	for (size_t i = 0; i < sizeof(*d); i++) {
		((uint8_t *)d)[i] = 0;
	}
	if (desc == NULL) {
		return -1;
	}
	while (at < len) {
		const uint8_t prefix = desc[at++];
		unsigned size = prefix & 3u, type = (prefix >> 2) & 3u, tag = prefix >> 4;
		uint32_t u = 0;
		int32_t s;

		if (prefix == 0xfe) {             /* a long item: its size, its tag, its data */
			if (len - at < 2 || len - at - 2 < desc[at]) {
				d->bad++;
				break;
			}
			at += 2u + desc[at];
			continue;
		}
		size = size == 3 ? 4 : size;
		if (len - at < size) {
			d->bad++;
			break;
		}
		for (unsigned i = 0; i < size; i++) {
			u |= (uint32_t)desc[at + i] << (8 * i);
		}
		at += size;
		s = size == 1 ? (int32_t)(int8_t)u : size == 2 ? (int32_t)(int16_t)u : (int32_t)u;

		if (type == 1) {                  /* global */
			switch (tag) {
			case 0x0: g.page = u & 0xffffu; break;
			case 0x1: g.lmin = s; break;
			case 0x2: g.lmax = s; break;
			case 0x7: g.size = u; break;
			case 0x8: g.id = (uint8_t)u; d->ids = 1; break;
			case 0x9: g.count = u; break;
			case 0xa:
				if (n_saved < 4) {
					saved[n_saved++] = g;
				} else {
					d->bad++;
				}
				break;
			case 0xb:
				if (n_saved > 0) {
					g = saved[--n_saved];
				} else {
					d->bad++;
				}
				break;
			default: break;               /* physical range, unit, exponent */
			}
			continue;
		}
		if (type == 2) {                  /* local */
			const uint32_t full = size == 4 ? u : B2L_HIDR_U(g.page, u & 0xffffu);

			if (tag == 0x0) {
				if (n_usages < B2L_HIDR_USAGES) {
					usages[n_usages++] = full;
				}
			} else if (tag == 0x1) {
				range_first = full;
				have_first = 1;
			} else if (tag == 0x2 && have_first) {
				range_last = full;
				have_range = 1;
				have_first = 0;
				for (uint32_t x = range_first; x <= range_last && n_usages < B2L_HIDR_USAGES; x++) {
					usages[n_usages++] = x;
					if (x == 0xffffffffu) {
						break;
					}
				}
			}
			continue;
		}
		if (type != 0) {
			continue;
		}
		/* main */
		if (tag == 0xa) {                 /* collection */
			const uint32_t usage = n_usages ? usages[0] : B2L_HIDR_U(g.page, 0);
			const uint8_t kind = (uint8_t)u;

			if (depth >= B2L_HIDR_DEPTH) {
				lost_depth++;
				d->dropped++;
			} else {
				const uint32_t id = B2L_HIDR_ID(usage);
				uint8_t group = depth ? open[depth - 1].group : 0;

				if (B2L_HIDR_PAGE(usage) == 0x0d &&
				    ((kind == 1 && id >= 0x01 && id <= 0x0e) || ((kind == 0 || kind == 2) && id >= 0x20 && id <= 0x22))) {
					if (d->groups < B2L_HIDR_GROUPS) {
						group = ++d->groups;
					} else {
						group = 0;
						d->dropped++;
					}
				} else if (B2L_HIDR_PAGE(usage) == 0x0d && (kind == 0 || kind == 2) && (id == 0x23 || id == 0x24)) {
					group = 0;            /* device settings, gesture characters: not a transducer */
				}
				open[depth].usage = usage;
				open[depth].type = kind;
				open[depth].group = group;
				depth++;
				if (kind == 1 && d->app == 0) {
					d->app = usage;
				}
			}
		} else if (tag == 0xc) {          /* end collection */
			if (lost_depth) {
				lost_depth--;
			} else if (depth) {
				depth--;
			} else {
				d->bad++;
			}
		} else if (tag == 0x8) {          /* input */
			uint16_t *bits = b2l_hidr_report_bits(d, g.id);
			const int constant = u & 1u, variable = (u >> 1) & 1u, relative = (u >> 2) & 1u;
			uint32_t app = 0;
			unsigned group = depth ? open[depth - 1].group : 0;

			for (unsigned i = 0; i < depth; i++) {
				if (open[i].type == 1) {
					app = open[i].usage;
					break;
				}
			}
			if (bits == NULL || g.size > 32 || g.count > 0x400 || (uint64_t)*bits + (uint64_t)g.size * g.count > 0xfff8u) {
				d->dropped++;             /* a report nothing here could hold: its fields are left out */
			} else if (constant || g.size == 0 || n_usages == 0) {
				*bits = (uint16_t)(*bits + g.size * g.count);
			} else {
				uint8_t pool = 0, pool_n = 0;

				if (!variable && !have_range) {
					/* an array that names its usages one by one */
					if (n_usages <= 255 && d->pooled + n_usages <= B2L_HIDR_POOL && d->pooled <= 255) {
						pool = (uint8_t)d->pooled;
						pool_n = (uint8_t)n_usages;
						for (unsigned i = 0; i < n_usages; i++) {
							d->pool[d->pooled++] = usages[i];
						}
					} else {
						d->dropped++;
					}
				}
				for (uint32_t i = 0; i < g.count; i++) {
					struct b2l_hidr_field f;

					f.usage = variable ? usages[i < n_usages ? i : n_usages - 1] : usages[0];
					f.usage_last = variable ? f.usage : have_range ? range_last : usages[n_usages - 1];
					f.lmin = g.lmin;
					f.lmax = g.lmax;
					f.bit = (uint16_t)(*bits + i * g.size);
					f.bits = (uint16_t)g.size;
					f.report = g.id;
					f.group = (uint8_t)group;
					f.relative = (uint8_t)relative;
					f.pool = pool;
					f.pool_n = pool_n;
					if (variable) {
						f.kind = b2l_hidr_kind(f.usage, app, group, relative);
					} else {
						f.kind = (pool_n || have_range) && (b2l_hidr_key_usage(f.usage) || b2l_hidr_key_usage(f.usage_last)) ?
						    B2L_HIDR_KEY_ARRAY : B2L_HIDR_OTHER;
					}
					b2l_hidr_tally(d, f.kind);
					if (f.kind == B2L_HIDR_OTHER) {
						continue;         /* counted, and its bits pass by */
					}
					if (d->fields >= B2L_HIDR_FIELDS) {
						d->dropped++;
						continue;
					}
					d->field[d->fields++] = f;
				}
				*bits = (uint16_t)(*bits + g.size * g.count);
			}
		}
		/* output, feature and anything else: no part of an input report */
		n_usages = 0;
		have_first = 0;
		have_range = 0;
	}
	if (depth || lost_depth) {
		d->bad++;
	}
	return 0;
}

/* A field's value in a report's data; 0 when the data ends before the field does. */
static inline int
b2l_hidr_get(const struct b2l_hidr_field *f, const uint8_t *data, size_t len, int32_t *value)
{
	uint64_t raw = 0;
	const unsigned first = f->bit >> 3, shift = f->bit & 7u, bytes = (shift + f->bits + 7u) >> 3;

	if (f->bits == 0 || f->bits > 32 || (size_t)first + bytes > len) {
		return 0;
	}
	for (unsigned i = 0; i < bytes; i++) {
		raw |= (uint64_t)data[first + i] << (8 * i);
	}
	raw = (raw >> shift) & (f->bits == 32 ? 0xffffffffull : (1ull << f->bits) - 1);
	if (f->lmin < 0 && f->bits < 32 && (raw >> (f->bits - 1)) & 1u) {
		raw |= ~((1ull << f->bits) - 1);
	}
	*value = (int32_t)(uint32_t)raw;
	return 1;
}

/* A position in its field's range as 16.16 from 0 to 1. */
static inline int32_t
b2l_hidr_unit(const struct b2l_hidr_field *f, int32_t v)
{
	const int64_t span = (int64_t)f->lmax - f->lmin;
	int64_t r;

	if (span <= 0) {
		return 0;
	}
	r = (((int64_t)v - f->lmin) * 65536) / span;
	return (int32_t)(r < 0 ? 0 : r > 65536 ? 65536 : r);
}

/* An axis in its field's range as 16.16 from -1 to 1, the middle 0. */
static inline int32_t
b2l_hidr_centred(const struct b2l_hidr_field *f, int32_t v)
{
	const int64_t span = (int64_t)f->lmax - f->lmin;
	int64_t r;

	if (span <= 0) {
		return 0;
	}
	r = ((2 * (int64_t)v - f->lmin - f->lmax) * 65536) / span;
	return (int32_t)(r < -65536 ? -65536 : r > 65536 ? 65536 : r);
}

struct b2l_hidr_state {
	struct { uint32_t id; int32_t x, y; uint8_t used, touching, in_range; } slot[B2L_HIDR_CONTACTS];
	uint8_t  key[(B2L_HIDR_FIELDS + 7) / 8];      /* the key fields that are down */
	struct { uint32_t usage; uint8_t report, used; } held[B2L_HIDR_HELD];
	uint32_t buttons;
};

struct b2l_hidr_touch {
	uint32_t id;
	int32_t  x, y;                  /* 16.16, 0 to 1 */
	uint8_t  slot;                  /* 0..9: the finger's place while it is on the screen */
	uint8_t  touching, in_range, was_touching, was_in_range, moved;
};

struct b2l_hidr_out {
	struct b2l_hidr_touch touch[B2L_HIDR_CONTACTS];   /* the contacts on the screen, and the ones that just left */
	unsigned touches, touch_changed;
	struct { uint32_t usage; uint8_t down; } key[B2L_HIDR_KEYS];
	unsigned keys;
	int32_t  scroll_v, scroll_h;    /* 16.16 */
	int32_t  axis[6];               /* 16.16, -1 to 1: X Y Z Rx Ry Rz */
	uint32_t buttons, buttons_before;
	unsigned axes;                  /* the report had axes or their buttons */
	unsigned unknown, cut, lost;    /* a report id the descriptor has not; data ending before a field; no room */
};

static inline void
b2l_hidr_key_event(struct b2l_hidr_out *out, uint32_t usage, int down)
{
	out->key[out->keys].usage = usage;
	out->key[out->keys].down = (uint8_t)(down != 0);
	out->keys++;
}

/* The usage an array field's value stands for; 0 for none. */
static inline uint32_t
b2l_hidr_array_usage(const struct b2l_hidr_desc *d, const struct b2l_hidr_field *f, int32_t v)
{
	const int64_t index = (int64_t)v - f->lmin;
	uint32_t usage;

	if (v < f->lmin || v > f->lmax) {
		return 0;
	}
	if (f->pool_n) {
		usage = index < f->pool_n ? d->pool[f->pool + index] : 0;
	} else {
		usage = (uint64_t)f->usage + (uint64_t)index <= f->usage_last ? f->usage + (uint32_t)index : 0;
	}
	return b2l_hidr_key_usage(usage) ? usage : 0;
}

/*
 * One input report, as the device sent it (with its id in front when the
 * descriptor uses ids). The state goes from what it was to what the report
 * says, and out is what changed. Returns 1 when out holds something to tell
 * (a touch, a key, a scroll, axes), else 0.
 */
static inline int
b2l_hidr_report(const struct b2l_hidr_desc *d, struct b2l_hidr_state *s, const uint8_t *report, size_t len,
    struct b2l_hidr_out *out)
{
	uint8_t id = 0, seen[B2L_HIDR_CONTACTS];
	uint32_t in_report[B2L_HIDR_HELD];
	unsigned n_in_report = 0, known = 0, ordinal = 0, arrays = 0, buttons_seen = 0;
	uint32_t limit = 0, buttons = 0;
	int64_t scroll_v = 0, scroll_h = 0;
	int32_t v;

	for (size_t i = 0; i < sizeof(*out); i++) {
		((uint8_t *)out)[i] = 0;
	}
	for (unsigned i = 0; i < B2L_HIDR_CONTACTS; i++) {
		seen[i] = 0;
	}
	if (d->ids) {
		if (len == 0) {
			out->cut = 1;
			return 0;
		}
		id = report[0];
		report++;
		len--;
	}
	for (unsigned i = 0; i < d->reports; i++) {
		known |= d->report[i].id == id;
	}
	if (!known) {
		out->unknown = 1;
		return 0;
	}

	/* Everything that is one field. */
	for (unsigned i = 0; i < d->fields; i++) {
		const struct b2l_hidr_field *f = &d->field[i];

		if (f->report != id || f->kind == B2L_HIDR_X || f->kind == B2L_HIDR_Y || f->kind == B2L_HIDR_TIP ||
		    f->kind == B2L_HIDR_RANGE || f->kind == B2L_HIDR_CONTACT) {
			continue;
		}
		if (!b2l_hidr_get(f, report, len, &v)) {
			out->cut = 1;
			continue;
		}
		switch (f->kind) {
		case B2L_HIDR_COUNT:
			limit = v > 0 ? (uint32_t)v : 0;
			break;
		case B2L_HIDR_KEY: {
			const unsigned was = (s->key[i >> 3] >> (i & 7u)) & 1u, now = v != 0;

			if (was != now) {
				if (out->keys >= B2L_HIDR_KEYS) {
					out->lost = 1;        /* left as it was: told with the next report */
					break;
				}
				b2l_hidr_key_event(out, f->usage, (int)now);
				s->key[i >> 3] = (uint8_t)((s->key[i >> 3] & ~(1u << (i & 7u))) | (now << (i & 7u)));
			}
			break;
		}
		case B2L_HIDR_KEY_ARRAY: {
			const uint32_t usage = b2l_hidr_array_usage(d, f, v);
			unsigned have = 0;

			arrays = 1;
			for (unsigned k = 0; k < n_in_report; k++) {
				have |= in_report[k] == usage;
			}
			if (usage && !have) {
				if (n_in_report < B2L_HIDR_HELD) {
					in_report[n_in_report++] = usage;
				} else {
					out->lost = 1;
				}
			}
			break;
		}
		case B2L_HIDR_SCROLL_V:
			scroll_v += v;
			break;
		case B2L_HIDR_SCROLL_H:
			scroll_h += v;
			break;
		case B2L_HIDR_SCROLL_PAN:
			scroll_h -= v;
			break;
		case B2L_HIDR_AXIS:
			out->axis[B2L_HIDR_ID(f->usage) - 0x30] = b2l_hidr_centred(f, v);
			out->axes = 1;
			break;
		case B2L_HIDR_BUTTON:
			buttons |= v != 0 ? 1u << (B2L_HIDR_ID(f->usage) - 1) : 0;
			buttons_seen = 1;
			out->axes = 1;
			break;
		default:
			break;
		}
	}
	if (out->axes) {
		out->buttons_before = s->buttons;
		out->buttons = buttons_seen ? buttons : s->buttons;
		s->buttons = out->buttons;
	}
	/* Whole clicks as 16.16; more than 32767 of them in one report is 32767. */
	out->scroll_v = (int32_t)((scroll_v < -32767 ? -32767 : scroll_v > 32767 ? 32767 : scroll_v) * 65536);
	out->scroll_h = (int32_t)((scroll_h < -32767 ? -32767 : scroll_h > 32767 ? 32767 : scroll_h) * 65536);

	/* Array keys: the ones this report no longer has go up, the new ones go down. */
	if (arrays) {
		for (unsigned k = 0; k < B2L_HIDR_HELD; k++) {
			unsigned still = 0;

			if (!s->held[k].used || s->held[k].report != id) {
				continue;
			}
			for (unsigned j = 0; j < n_in_report; j++) {
				still |= in_report[j] == s->held[k].usage;
			}
			if (!still) {
				if (out->keys >= B2L_HIDR_KEYS) {
					out->lost = 1;
					continue;
				}
				b2l_hidr_key_event(out, s->held[k].usage, 0);
				s->held[k].used = 0;
			}
		}
		for (unsigned j = 0; j < n_in_report; j++) {
			unsigned held = 0, room = B2L_HIDR_HELD;

			for (unsigned k = 0; k < B2L_HIDR_HELD; k++) {
				held |= s->held[k].used && s->held[k].report == id && s->held[k].usage == in_report[j];
				if (!s->held[k].used && room == B2L_HIDR_HELD) {
					room = k;
				}
			}
			if (held) {
				continue;
			}
			if (room == B2L_HIDR_HELD || out->keys >= B2L_HIDR_KEYS) {
				out->lost = 1;
				continue;
			}
			s->held[room].usage = in_report[j];
			s->held[room].report = id;
			s->held[room].used = 1;
			b2l_hidr_key_event(out, in_report[j], 1);
		}
	}

	/* The contacts: one for every transducer that has a position in this report. */
	for (unsigned g = 1; g <= d->groups; g++) {
		const struct b2l_hidr_field *fx = NULL, *fy = NULL;
		int32_t x = 0, y = 0, tip = 0, range = 0, contact = 0;
		unsigned has_tip = 0, has_range = 0, has_contact = 0, slot = B2L_HIDR_CONTACTS, room = B2L_HIDR_CONTACTS;
		unsigned touching, in_range, was_touching = 0, was_in_range = 0, moved = 0;
		uint32_t name;
		struct b2l_hidr_touch *t;

		for (unsigned i = 0; i < d->fields; i++) {
			const struct b2l_hidr_field *f = &d->field[i];

			if (f->group != g || f->report != id || !b2l_hidr_get(f, report, len, &v)) {
				if (f->group == g && f->report == id && f->kind != B2L_HIDR_OTHER && f->kind != B2L_HIDR_COUNT) {
					out->cut = 1;
				}
				continue;
			}
			switch (f->kind) {
			case B2L_HIDR_X: fx = f; x = v; break;
			case B2L_HIDR_Y: fy = f; y = v; break;
			case B2L_HIDR_TIP: tip |= v != 0; has_tip = 1; break;
			case B2L_HIDR_RANGE: range = v != 0; has_range = 1; break;
			case B2L_HIDR_CONTACT: contact = v; has_contact = 1; break;
			default: break;
			}
		}
		if (fx == NULL || fy == NULL) {
			continue;
		}
		if (limit != 0 && ordinal++ >= limit) {
			continue;                 /* past the count the report gives: not a contact */
		}
		touching = has_tip ? tip != 0 : 0;
		in_range = touching || (has_range && range);
		name = has_contact ? (uint32_t)contact : 0x80000000u | g;
		for (unsigned k = 0; k < B2L_HIDR_CONTACTS; k++) {
			if (s->slot[k].used && s->slot[k].id == name) {
				slot = k;
			} else if (!s->slot[k].used && room == B2L_HIDR_CONTACTS) {
				room = k;
			}
		}
		if (slot != B2L_HIDR_CONTACTS && seen[slot]) {
			out->lost = 1;            /* the same contact twice in one report: the first one counts */
			continue;
		}
		if (slot == B2L_HIDR_CONTACTS) {
			if (!in_range) {
				continue;             /* not on the screen before, not on it now */
			}
			if (room == B2L_HIDR_CONTACTS) {
				out->lost = 1;
				continue;
			}
			slot = room;
			s->slot[slot].used = 1;
			s->slot[slot].id = name;
			s->slot[slot].touching = 0;
			s->slot[slot].in_range = 0;
			s->slot[slot].x = b2l_hidr_unit(fx, x);
			s->slot[slot].y = b2l_hidr_unit(fy, y);
			moved = 1;
		}
		was_touching = s->slot[slot].touching;
		was_in_range = s->slot[slot].in_range;
		if (in_range) {                   /* a contact that leaves keeps where it was: many send 0,0 with it */
			const int32_t nx = b2l_hidr_unit(fx, x), ny = b2l_hidr_unit(fy, y);

			moved |= nx != s->slot[slot].x || ny != s->slot[slot].y;
			s->slot[slot].x = nx;
			s->slot[slot].y = ny;
		}
		s->slot[slot].touching = (uint8_t)touching;
		s->slot[slot].in_range = (uint8_t)in_range;
		seen[slot] = 1;
		t = &out->touch[out->touches++];
		t->id = name;
		t->slot = (uint8_t)slot;
		t->x = s->slot[slot].x;
		t->y = s->slot[slot].y;
		t->touching = (uint8_t)touching;
		t->in_range = (uint8_t)in_range;
		t->was_touching = (uint8_t)was_touching;
		t->was_in_range = (uint8_t)was_in_range;
		t->moved = (uint8_t)(moved && in_range);
		out->touch_changed |= was_touching != touching || was_in_range != in_range || t->moved;
	}
	/* And the fingers this report did not speak of stay where they are. */
	if (out->touch_changed) {
		for (unsigned k = 0; k < B2L_HIDR_CONTACTS; k++) {
			struct b2l_hidr_touch *t;

			if (!s->slot[k].used || seen[k]) {
				continue;
			}
			t = &out->touch[out->touches++];
			t->id = s->slot[k].id;
			t->slot = (uint8_t)k;
			t->x = s->slot[k].x;
			t->y = s->slot[k].y;
			t->touching = t->was_touching = s->slot[k].touching;
			t->in_range = t->was_in_range = s->slot[k].in_range;
			t->moved = 0;
		}
	} else {
		out->touches = 0;
	}
	/*
	 * A contact that left gives its place back only now: within one report a
	 * place is told once, so the report's contacts are never more than the places.
	 */
	for (unsigned k = 0; k < B2L_HIDR_CONTACTS; k++) {
		if (s->slot[k].used && !s->slot[k].in_range) {
			s->slot[k].used = 0;
		}
	}
	return out->touch_changed || out->keys || out->scroll_v || out->scroll_h || out->axes;
}

/*
 * The device goes away: every finger leaves the screen and every key goes up.
 * Called until it returns 0 (the keys may need more than one turn).
 */
static inline int
b2l_hidr_release(const struct b2l_hidr_desc *d, struct b2l_hidr_state *s, struct b2l_hidr_out *out)
{
	for (size_t i = 0; i < sizeof(*out); i++) {
		((uint8_t *)out)[i] = 0;
	}
	for (unsigned k = 0; k < B2L_HIDR_CONTACTS; k++) {
		struct b2l_hidr_touch *t;

		if (!s->slot[k].used) {
			continue;
		}
		t = &out->touch[out->touches++];
		t->id = s->slot[k].id;
		t->slot = (uint8_t)k;
		t->x = s->slot[k].x;
		t->y = s->slot[k].y;
		t->was_touching = s->slot[k].touching;
		t->was_in_range = s->slot[k].in_range;
		out->touch_changed = 1;
		s->slot[k].used = 0;
	}
	for (unsigned i = 0; i < d->fields && out->keys < B2L_HIDR_KEYS; i++) {
		if (d->field[i].kind == B2L_HIDR_KEY && (s->key[i >> 3] >> (i & 7u)) & 1u) {
			b2l_hidr_key_event(out, d->field[i].usage, 0);
			s->key[i >> 3] = (uint8_t)(s->key[i >> 3] & ~(1u << (i & 7u)));
		}
	}
	for (unsigned k = 0; k < B2L_HIDR_HELD && out->keys < B2L_HIDR_KEYS; k++) {
		if (s->held[k].used) {
			b2l_hidr_key_event(out, s->held[k].usage, 0);
			s->held[k].used = 0;
		}
	}
	if (s->buttons) {
		out->axes = 1;
		out->buttons_before = s->buttons;
		s->buttons = 0;
	}
	return out->touch_changed || out->keys || out->axes;
}

#endif /* B2L_HID_REPORT_H */
