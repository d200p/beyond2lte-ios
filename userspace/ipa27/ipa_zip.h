/*
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * An .ipa is a zip archive with the app in Payload/ (S10 port, round 153). It comes from anywhere, so nothing it says is believed: each
 * offset is checked against the file, a name may not lead out of the folder it is unpacked to, and what comes out has the size and the
 * sum the archive gives. Pure C over the file in memory (mapped), for tests/test_ipa_zip.py. Whoever includes it gives
 * ipa_inflate(in, in_size, out, out_size): true when exactly out_size bytes came out.
 */
#ifndef IPA_ZIP_H
#define IPA_ZIP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

bool ipa_inflate(const uint8_t *in, size_t in_size, uint8_t *out, size_t out_size);

struct ipa_zip {
	const uint8_t   *d;
	size_t          size;
	uint64_t        at, end;        /* the directory: where the next entry is, and where it ends */
	uint64_t        left;
	uint64_t        unpacked;       /* of the entries so far */
};

struct ipa_entry {
	const uint8_t   *name;          /* not ended by a zero */
	uint16_t        name_size, method;
	uint32_t        mode, sum;      /* the Unix mode (0: none given); CRC-32 */
	const uint8_t   *data;
	uint64_t        packed, size;
	bool            folder, link;
};

static inline uint16_t ipa_z16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static inline uint32_t ipa_z32(const uint8_t *p) { return (uint32_t)ipa_z16(p) | (uint32_t)ipa_z16(p + 2) << 16; }
static inline uint64_t ipa_z64(const uint8_t *p) { return ipa_z32(p) | (uint64_t)ipa_z32(p + 4) << 32; }

/* The directory that the record at `at' tells of. */
static inline bool
ipa_zip_directory(struct ipa_zip *z, size_t at)
{
	const uint8_t *const d = z->d;
	const size_t size = z->size;
	uint64_t count = ipa_z16(d + at + 10), bytes = ipa_z32(d + at + 12), from = ipa_z32(d + at + 16);

	if (count == 0xffff || bytes == 0xffffffffu || from == 0xffffffffu) {
		/* more than 65,534 files, or 4 GiB */
		if (at < 20 || ipa_z32(d + at - 20) != 0x07064b50) {
			return false;
		}
		const uint64_t wide = ipa_z64(d + at - 20 + 8);

		if (wide > size || size - wide < 56 || ipa_z32(d + wide) != 0x06064b50) {
			return false;
		}
		count = ipa_z64(d + wide + 32);
		bytes = ipa_z64(d + wide + 40);
		from = ipa_z64(d + wide + 48);
	}
	if (from > at || bytes > at - from || count > bytes / 46 || (count != 0 && ipa_z32(d + from) != 0x02014b50)) {
		return false;
	}
	z->at = from;
	z->end = from + bytes;
	z->left = count;
	return true;
}

/* (round 172: a few bytes behind the archive's end -- a line's end, zeros -- do not make it another; the record that ends with the file
 * is the first choice all the same) */
static inline bool
ipa_zip_open(struct ipa_zip *z, const uint8_t *d, size_t size)
{
	const size_t last = size > 22 + 65535 ? size - 22 - 65535 : 0;

	memset(z, 0, sizeof(*z));
	z->d = d;
	z->size = size;
	for (int loose = 0; loose < 2 && size >= 22; loose++) {
		for (size_t at = size - 22; ; at--) {
			if (ipa_z32(d + at) == 0x06054b50) {
				const size_t end = at + 22 + ipa_z16(d + at + 20);

				if ((end == size || (loose != 0 && end < size)) && ipa_zip_directory(z, at)) {
					return true;
				}
			}
			if (at == last) {
				break;
			}
		}
	}
	return false;
}

/* An archive's beginning without its end: what is left of one that did not come whole. (Only of what ipa_zip_open() refuses.) */
static inline bool
ipa_zip_is_cut(const uint8_t *d, size_t size)
{
	return size >= 4 && ipa_z32(d) == 0x04034b50;
}

/* 1 and the next entry, 0 at the end, -1 when the archive is broken */
static inline int
ipa_zip_next(struct ipa_zip *z, struct ipa_entry *e)
{
	const uint8_t *c = z->d + z->at;

	if (z->left == 0) {
		return 0;
	}
	if (z->end - z->at < 46 || ipa_z32(c) != 0x02014b50) {
		return -1;
	}
	const uint16_t flags = ipa_z16(c + 8), name = ipa_z16(c + 28), extra = ipa_z16(c + 30), comment = ipa_z16(c + 32);
	const uint32_t attributes = ipa_z32(c + 38);
	uint64_t local = ipa_z32(c + 42);

	if (z->end - z->at - 46 < (uint64_t)name + extra + comment || name == 0 || (flags & 1) != 0) {
		return -1;                                      /* (bit 0: a password) */
	}
	memset(e, 0, sizeof(*e));
	e->name = c + 46;
	e->name_size = name;
	e->method = ipa_z16(c + 10);
	e->sum = ipa_z32(c + 16);
	e->packed = ipa_z32(c + 20);
	e->size = ipa_z32(c + 24);
	e->mode = c[5] == 3 || c[5] == 19 ? attributes >> 16 : 0;       /* (made by a Unix, or a Mac) */
	for (uint32_t at = 0; at + 4 <= extra;) {
		const uint8_t *x = c + 46 + name + at;
		uint32_t length = ipa_z16(x + 2), used = 4;

		if (length > extra - at - 4) {
			break;
		}
		if (ipa_z16(x) == 1) {                          /* the 64-bit ones, those that did not fit and in this order */
			uint64_t *const wide[3] = { &e->size, &e->packed, &local };

			for (int i = 0; i < 3; i++) {
				if (*wide[i] == 0xffffffffu) {
					if (used - 4 + 8 > length) {
						return -1;
					}
					*wide[i] = ipa_z64(x + used);
					used += 8;
				}
			}
		}
		at += 4 + length;
	}
	if (local > z->size || z->size - local < 30 || ipa_z32(z->d + local) != 0x04034b50) {
		return -1;
	}
	const uint64_t data = local + 30 + ipa_z16(z->d + local + 26) + ipa_z16(z->d + local + 28);

	if (data > z->size || e->packed > z->size - data || (e->method == 0 && e->packed != e->size)) {
		return -1;
	}
	e->data = z->d + data;
	while (e->name_size > 2 && e->name[0] == '.' && e->name[1] == '/') {
		e->name += 2;                                   /* (some write "./Payload/...") */
		e->name_size -= 2;
	}
	e->folder = e->name[e->name_size - 1] == '/' || (e->mode & 0170000) == 0040000;
	e->link = (e->mode & 0170000) == 0120000;
	z->unpacked += e->size;
	z->at += 46 + (uint64_t)name + extra + comment;
	z->left--;
	return 1;
}

/* a name that stays in the folder it is put in: no "..", nothing from the root, no empty piece, no byte a path cannot have */
static inline bool
ipa_name_stays(const uint8_t *name, size_t size)
{
	size_t from = 0;

	if (size == 0 || size > 900 || name[0] == '/') {
		return false;
	}
	for (size_t i = 0; i <= size; i++) {
		if (i < size && (name[i] == 0 || name[i] == '\\' || name[i] < 0x20)) {
			return false;
		}
		if (i == size || name[i] == '/') {
			const size_t piece = i - from;

			if ((piece == 0 && i != size) || (piece == 1 && name[from] == '.') || (piece == 2 && name[from] == '.' && name[from + 1] == '.') ||
			    piece > 255) {
				return false;
			}
			from = i + 1;
		}
	}
	return true;
}

/* a link inside the app, "Versions/Current/Foo": as deep as its name is, it may go up; not out (depth: folders above it, in the app) */
static inline bool
ipa_link_stays(const uint8_t *to, size_t size, int depth)
{
	size_t from = 0;

	if (size == 0 || size > 900 || to[0] == '/') {
		return false;
	}
	for (size_t i = 0; i <= size; i++) {
		if (i < size && to[i] < 0x20) {
			return false;
		}
		if (i == size || to[i] == '/') {
			const size_t piece = i - from;

			if (piece == 2 && to[from] == '.' && to[from + 1] == '.') {
				if (--depth < 0) {
					return false;
				}
			} else if (piece != 0 && !(piece == 1 && to[from] == '.')) {
				depth++;
			}
			from = i + 1;
		}
	}
	return true;
}

static inline uint32_t
ipa_sum(const uint8_t *d, size_t size)
{
	static uint32_t table[256];
	uint32_t c = 0xffffffffu;

	if (table[255] == 0) {
		for (uint32_t i = 0; i < 256; i++) {
			uint32_t v = i;

			for (int k = 0; k < 8; k++) {
				v = (v & 1) != 0 ? v >> 1 ^ 0xedb88320u : v >> 1;
			}
			table[i] = v;
		}
	}
	for (size_t i = 0; i < size; i++) {
		c = table[(c ^ d[i]) & 255] ^ c >> 8;
	}
	return ~c;
}

/* the entry's bytes into `out', e->size of them */
static inline bool
ipa_unpack(const struct ipa_entry *e, uint8_t *out)
{
	if (e->method == 0) {
		memcpy(out, e->data, (size_t)e->size);
	} else if (e->method != 8 || !ipa_inflate(e->data, (size_t)e->packed, out, (size_t)e->size)) {
		return false;
	}
	return ipa_sum(out, (size_t)e->size) == e->sum;
}

#endif
