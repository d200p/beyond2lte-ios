/* SPDX-License-Identifier: MIT */
/*
 * S10 port, round 153: the pieces of a file kept compressed, unpacked (apfs_unpack.h).
 *
 * Every length and distance here is off the disk: each is held against what there is before it is used.
 */
#include "apfs_unpack.h"
#include "libdeflate/libdeflate.h"
#include "libzbitmap/libzbitmap.h"

#ifndef MIN
#define MIN(a, b) ((a) < (b) ? (a) : (b))
#endif

static uint16_t
u16(const uint8_t *p)
{
	return (uint16_t)(p[0] | p[1] << 8);
}

static uint32_t
u32(const uint8_t *p)
{
	return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static uint64_t
u64(const uint8_t *p)
{
	return u32(p) | (uint64_t)u32(p + 4) << 32;
}

/* N bytes at D + O again, from FAR before them (no more than O): what is copied may be what was just put there */
static void
again_copy(uint8_t *d, size_t o, size_t far, size_t n)
{
	if (far >= n) {
		memcpy(d + o, d + o - far, n);
		return;
	}
	for (size_t i = 0; i < n; i++) {
		d[o + i] = d[o + i - far];
	}
}

/* ---- LZVN: some bytes taken as they are, then some of those already out again, at a distance ---- */

static int
lzvn(const uint8_t *s, size_t n, uint8_t *d, size_t size)
{
	size_t p = 0, o = 0, far = 0;

	while (o < size) {
		size_t take, again;
		uint8_t op, high;

		if (p >= n) {
			return EIO;
		}
		op = s[p];
		high = op >> 4;
		if (op == 0x06) {
			break;                                  /* the end */
		}
		if (op == 0x0e || op == 0x16) {
			p++;                                    /* nothing */
			continue;
		}
		if (n - p < (high >= 0xe ? 1u : high == 0xa || high == 0xb || (op & 7) == 7 ? 3u : (op & 7) == 6 ? 1u : 2u)) {
			return EIO;                             /* (a step cut short) */
		}
		if (high >= 0xe) {
			/* again only, at the same distance; or bytes as they are only */
			size_t many = op & 15;

			p++;
			if (many == 0) {
				if (p >= n) {
					return EIO;
				}
				many = (size_t)s[p++] + 16;
			}
			take = high == 0xe ? many : 0;
			again = high == 0xe ? 0 : many;
		} else if (high == 0xa || high == 0xb) {        /* a distance of 14 bits */
			const uint16_t w = u16(s + p + 1);

			take = op >> 3 & 3;
			again = (size_t)((op & 7) << 2 | (w & 3)) + 3;
			far = w >> 2;
			p += 3;
		} else if (high == 7 || high == 0xd) {
			return EIO;
		} else {
			take = op >> 6;
			again = (size_t)(op >> 3 & 7) + 3;
			if ((op & 7) == 7) {                    /* of 16 bits */
				far = u16(s + p + 1);
				p += 3;
			} else if ((op & 7) == 6) {             /* the same as before */
				if (take == 0) {
					return EIO;
				}
				p++;
			} else {                                /* of 11 bits */
				far = (size_t)(op & 7) << 8 | s[p + 1];
				p += 2;
			}
		}
		if (take > n - p) {
			return EIO;
		}
		take = MIN(take, size - o);
		memcpy(d + o, s + p, take);
		o += take;
		p += take;
		again = MIN(again, size - o);
		if (again != 0) {
			if (far == 0 || far > o) {
				return EIO;
			}
			again_copy(d, o, far, again);
			o += again;
		}
	}
	return o == size ? 0 : EIO;
}

/* ---- LZFSE ---- */

#define LITERALS 40000u                 /* in one block, at most */

static const uint8_t l_extra[20] = { [16] = 2, 3, 5, 8 };
static const uint32_t l_base[20] = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 20, 28, 60 };
static const uint8_t m_extra[20] = { [16] = 3, 5, 8, 11 };
static const uint32_t m_base[20] = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 24, 56, 312 };
/* how often each symbol comes: codes of 2, 3, 5, 8 or 14 bits */
static const uint8_t often_width[16] = { 2, 3, 2, 5, 2, 3, 2, 8, 2, 3, 2, 5, 2, 3, 2, 14 };
static const uint8_t often_value[32] = { 0, 2, 1, 4, 0, 3, 1, 0, 0, 2, 1, 5, 0, 3, 1, 0, 0, 2, 1, 6, 0, 3, 1, 0, 0, 2, 1, 7, 0, 3, 1, 0 };

/* What a state of a decoder stands for: BITS to read, of which OWN are the value's, added to BASE; the rest, to STEP, the next */
struct state {
	uint32_t base;
	uint16_t step;
	uint8_t  bits, own;
};

struct lzfse {
	struct state l[64], m[64], d[256], b[1024];
	uint8_t      plain[LITERALS + 4];
	uint16_t     often[360];
};

/* COUNT states (a power of two) for SYMBOLS symbols; EXTRA and BASE NULL: a state's value is its symbol */
static int
states(struct state *t, uint32_t count, const uint16_t *often, uint32_t symbols, const uint8_t *extra, const uint32_t *base)
{
	uint32_t n = 0;

	for (uint32_t s = 0; s < symbols; s++) {
		const uint32_t f = often[s];
		uint32_t k, first;

		if (f == 0) {
			continue;
		}
		if (f > count - n) {
			return EIO;
		}
		k = (uint32_t)(__builtin_clz(f) - __builtin_clz(count));
		first = ((2 * count) >> k) - f;
		for (uint32_t j = 0; j < f; j++, n++) {
			const uint8_t own = extra != NULL ? extra[s] : 0;

			t[n].bits = (uint8_t)((j < first ? k : k - 1) + own);
			t[n].step = (uint16_t)(j < first ? ((f + j) << k) - count : (j - first) << (k - 1));
			t[n].own = own;
			t[n].base = base != NULL ? base[s] : s;
		}
	}
	for (; n < count; n++) {
		t[n].bits = 0xff;               /* (a state nothing leads to: bits_take() refuses it) */
		t[n].step = 0;
		t[n].own = 0;
		t[n].base = 0;
	}
	return 0;
}

/* Bits taken from the end of a piece towards its beginning */
struct backwards {
	const uint8_t *s;
	size_t         n;
	int64_t        left;
	bool           bad;
};

static void
bits_begin(struct backwards *b, const uint8_t *s, size_t n, int spare)
{
	b->s = s;
	b->n = n;
	b->left = (int64_t)n * 8 + spare;
	b->bad = b->left < 0 || (spare != 0 && s[b->left >> 3] >> (b->left & 7) != 0);
}

static uint32_t
bits_take(struct backwards *b, uint32_t count)
{
	uint32_t held = 0;
	size_t at;

	if (count > 25 || b->left < (int64_t)count) {
		b->bad = true;
		return 0;
	}
	b->left -= count;
	at = (size_t)(b->left >> 3);
	if (at + 4 <= b->n) {
		held = u32(b->s + at);
	} else {
		for (size_t i = 0; at + i < b->n; i++) {
			held |= (uint32_t)b->s[at + i] << 8 * i;
		}
	}
	return held >> (b->left & 7) & ((1u << count) - 1);
}

static uint32_t
value(struct backwards *b, const struct state *t, uint32_t *state)
{
	const struct state *s = &t[*state];
	const uint32_t x = bits_take(b, s->bits);

	*state = s->step + (x >> s->own);
	return s->base + (x & ((1u << s->own) - 1));
}

static int
lzfse(const uint8_t *s, size_t n, uint8_t *d, size_t size)
{
	struct lzfse *z = apfs_alloc(sizeof(*z));
	uint32_t d_base[64], base = 0;
	uint8_t d_extra[64];
	size_t p = 0, o = 0;
	int err = EIO;

	if (z == NULL) {
		return ENOMEM;
	}
	for (uint32_t i = 0; i < 64; i++) {
		d_extra[i] = (uint8_t)(i / 4);
		d_base[i] = base;
		base += 1u << (i / 4);
	}
	for (;;) {
		uint32_t magic, raw, literals, matches, lbytes, mbytes, four[4], ls, ms, ds, used = 0;
		int lspare, mspare;
		size_t head, far = 0, end;
		struct backwards b;

		if (n - p < 4) {
			break;
		}
		magic = u32(s + p);
		if (magic == 0x24787662) {                      /* bvx$: the end */
			err = o == size ? 0 : EIO;
			break;
		}
		if (n - p < 12 || (raw = u32(s + p + 4)) > size - o) {
			break;
		}
		if (magic == 0x2d787662) {                      /* bvx-: as it is */
			if (raw > n - p - 8) {
				break;
			}
			memcpy(d + o, s + p + 8, raw);
			o += raw;
			p += 8 + (size_t)raw;
			continue;
		}
		if (magic == 0x6e787662) {                      /* bvxn: LZVN */
			const uint32_t many = u32(s + p + 8);

			if (many > n - p - 12 || lzvn(s + p + 12, many, d + o, raw) != 0) {
				break;
			}
			o += raw;
			p += 12 + (size_t)many;
			continue;
		}
		if (magic == 0x32787662) {                      /* bvx2 */
			uint64_t v0, v1, v2, held = 0;
			uint32_t have = 0;
			size_t at = p + 32;

			if (n - p < 32) {
				break;
			}
			v0 = u64(s + p + 8);
			v1 = u64(s + p + 16);
			v2 = u64(s + p + 24);
			literals = v0 & 0xfffff;
			lbytes = v0 >> 20 & 0xfffff;
			matches = v0 >> 40 & 0xfffff;
			lspare = (int)(v0 >> 60 & 7) - 7;
			for (int i = 0; i < 4; i++) {
				four[i] = v1 >> 10 * i & 0x3ff;
			}
			mbytes = v1 >> 40 & 0xfffff;
			mspare = (int)(v1 >> 60 & 7) - 7;
			head = (uint32_t)v2;
			ls = v2 >> 32 & 0x3ff;
			ms = v2 >> 42 & 0x3ff;
			ds = v2 >> 52 & 0x3ff;
			if (head < 32 || head > n - p) {
				break;
			}
			for (int i = 0; i < 360; i++) {
				uint32_t w;

				for (; have < 32 && at < p + head; have += 8) {
					held |= (uint64_t)s[at++] << have;
				}
				w = often_width[held & 15];
				z->often[i] = w == 8 ? (uint16_t)(8 + (held >> 4 & 15)) : w == 14 ? (uint16_t)(24 + (held >> 4 & 0x3ff)) :
				    often_value[held & 31];
				held >>= w;
				have -= MIN(have, w);
			}
		} else if (magic == 0x31787662) {               /* bvx1 */
			if (n - p < 772) {
				break;
			}
			head = 772;
			literals = u32(s + p + 12);
			matches = u32(s + p + 16);
			lbytes = u32(s + p + 20);
			mbytes = u32(s + p + 24);
			lspare = (int)u32(s + p + 28);
			for (int i = 0; i < 4; i++) {
				four[i] = u16(s + p + 32 + 2 * i);
			}
			mspare = (int)u32(s + p + 40);
			ls = u16(s + p + 44);
			ms = u16(s + p + 46);
			ds = u16(s + p + 48);
			for (int i = 0; i < 360; i++) {
				z->often[i] = u16(s + p + 50 + 2 * i);
			}
		} else {
			break;
		}
		if (literals > LITERALS || lspare > 0 || lspare < -7 || mspare > 0 || mspare < -7 || ls >= 64 || ms >= 64 || ds >= 256 ||
		    (four[0] | four[1] | four[2] | four[3]) >= 1024 || lbytes > n - p - head || mbytes > n - p - head - lbytes ||
		    states(z->l, 64, z->often, 20, l_extra, l_base) != 0 || states(z->m, 64, z->often + 20, 20, m_extra, m_base) != 0 ||
		    states(z->d, 256, z->often + 40, 64, d_extra, d_base) != 0 || states(z->b, 1024, z->often + 104, 256, NULL, NULL) != 0) {
			break;
		}
		p += head;
		bits_begin(&b, s + p, lbytes, lspare);
		for (uint32_t i = 0; i < literals && !b.bad; i++) {
			z->plain[i] = (uint8_t)value(&b, z->b, &four[i & 3]);
		}
		if (b.bad) {
			break;
		}
		p += lbytes;
		end = o + raw;
		bits_begin(&b, s + p, mbytes, mspare);
		for (; matches != 0 && !b.bad; matches--) {
			const uint32_t take = value(&b, z->l, &ls), again = value(&b, z->m, &ms), back = value(&b, z->d, &ds);

			far = back != 0 ? back : far;
			if (b.bad || take > literals - used || take > end - o || again > end - o - take ||
			    (again != 0 && (far == 0 || far > o + take))) {
				b.bad = true;
				break;
			}
			memcpy(d + o, z->plain + used, take);
			used += take;
			o += take;
			if (again != 0) {
				again_copy(d, o, far, again);
				o += again;
			}
		}
		if (b.bad || o != end) {
			break;
		}
		p += mbytes;
	}
	apfs_free(z, sizeof(*z));
	return err;
}

/* ---- a piece ---- */

bool
apfs_unpack_knows(uint32_t kind)
{
	return kind == 1 || kind == 3 || kind == 4 || (kind >= 7 && kind <= 14);
}

int
apfs_unpack(uint32_t kind, const uint8_t *src, size_t n, uint8_t *dst, size_t size)
{
	/* (by the kind whose bytes are in the attribute: the byte that says "as it is, from the next one") */
	const uint32_t how = kind - (kind & 1 ? 0 : 1);
	const uint8_t as_is = how == 7 ? 0x06 : 0xff;
	size_t got = 0;
	int err = EIO;

	if (size == 0) {
		return 0;
	}
	if (!apfs_unpack_knows(kind) || n == 0) {
		return EIO;
	}
	if (how == 1 || how == 9) {
		const size_t skip = kind != 10 && n == size ? 0 : 1;

		if (n - skip < size) {
			return EIO;
		}
		memcpy(dst, src + skip, size);
		return 0;
	}
	if (src[0] == as_is) {
		if (n - 1 < size) {
			return EIO;
		}
		memcpy(dst, src + 1, size);
		return 0;
	}
	if (how == 7) {
		return lzvn(src, n, dst, size);
	}
	if (how == 11) {
		return lzfse(src, n, dst, size);
	}
	if (how == 13) {
		return zbm_decompress(dst, size, src, n, &got) == 0 && got == size ? 0 : EIO;
	}
	{
		struct libdeflate_decompressor *z = libdeflate_alloc_decompressor();

		if (z == NULL) {
			return ENOMEM;
		}
		err = libdeflate_zlib_decompress(z, src, n, dst, size, &got) == LIBDEFLATE_SUCCESS && got == size ? 0 : EIO;
		libdeflate_free_decompressor(z);
	}
	return err;
}

/* ---- where the pieces are ---- */

#define FORK_HEAD 260u                  /* a true resource fork's, before the count of its pieces */

size_t
apfs_unpack_table(uint64_t count)
{
	return FORK_HEAD + 4 + (size_t)count * 8;
}

int
apfs_unpack_places(uint32_t kind, const uint8_t *head, size_t room, uint64_t length, uint64_t count, uint32_t *at)
{
	const bool fork = (kind == 4 || kind == 10) && room >= 4 && head[0] == 0 && head[1] == 0 && head[2] == 1 && head[3] == 0;
	const uint32_t base = fork ? FORK_HEAD : 0;

	if (count == 0 || room < (fork ? base + 4 + count * 8 : (count + 1) * 4) || (fork && u32(head + base) != count)) {
		return EIO;
	}
	for (uint64_t i = 0; i < count; i++) {
		const uint32_t from = fork ? u32(head + base + 4 + 8 * i) : u32(head + 4 * i);
		const uint32_t many = fork ? u32(head + base + 8 + 8 * i) : u32(head + 4 * i + 4) - from;

		/* (a piece is a little longer than what it gives when that would not be made shorter) */
		if (many == 0 || many > APFS_PIECE + 1024 || (uint64_t)base + from + many > length) {
			return EIO;
		}
		at[2 * i] = base + from;
		at[2 * i + 1] = many;
	}
	return 0;
}
