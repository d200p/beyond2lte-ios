/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * H.264 with more than eight bits a sample, or 4:2:2, in software (round 162).
 *
 * The film Tips opens with is High 4:2:2 at ten bits, 2880 by 720, sixty pictures a second. An iPhone's video block decodes
 * that; this phone's takes H.264 of eight bits only (ten are for HEVC and VP9), and so does iOS's decoder in software: it
 * knows no picture format of more. Without this the three pictures of Tips stay empty.
 *
 * Written from ITU-T H.264 for what such films are: whole frames (no fields), CABAC, 4:2:0 or 4:2:2 of 8 to 10 bits; I, P and B
 * slices, both direct modes, both kinds of weights, 8x8 transforms, every kind of reference marking. h264_sets() says what it
 * does not take (fields, CAVLC, scaling matrices, ...) before the first picture, and the stream goes on to who comes next.
 *
 * No library and no Apple type: tests/test_h264.py runs it on a computer. A picture that cannot be read whole is never shown,
 * nor what leans on it: h264_picture() says so until the next IDR picture. Nothing read from the stream is trusted: sizes and
 * indices are checked where they are read.
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "b2l_h264_tables.h"

#define H264_PICTURES           18              /* sixteen that others lean on, the one being decoded, one more */
#define H264_LIST               32
#define H264_SIDE               4096            /* the longest side taken */
#define h264_abs                __builtin_abs
#define H264_INLINE             static inline __attribute__((always_inline))

enum { MB_NXN = 1, MB_16 = 2, MB_PCM = 4, MB_INTRA = 7, MB_SKIP = 8, MB_DIRECT = 16, MB_INTER = 32 };

typedef struct { int16_t x, y; } h264_mv;

struct h264_picture {
	uint16_t *plane[3];
	h264_mv *mv[2];                         /* by 4x4 block */
	int8_t *ref[2];                         /* by 8x8 block: the index in its slice's list, -1 none */
	uint32_t *refid[2];                     /* the same: the picture's number, 0 none */
	uint32_t id;
	int poc, frame_num, long_idx, pic_num;
	bool used, reference, is_long, damaged;
	void *memory;
};

struct h264_mb {
	uint16_t slice;
	uint16_t luma;                          /* the 4x4 blocks with coefficients, in rows */
	uint8_t chroma[2], dc;                  /* the chroma's AC blocks; bit 0 luma's DC, 1 and 2 chroma's */
	uint8_t kind, t8, cbp, chroma_mode;
	uint8_t direct;                         /* the 8x8 blocks whose motion was derived */
	uint8_t whole;                          /* it moves as one */
	int8_t qp, filter, alpha, beta;
	uint8_t mode[16];
	uint8_t mvd[2][16][2];
};

struct h264_bits { const uint8_t *p; size_t bytes, at; };       /* AT in bits */

struct h264_cabac {
	uint64_t value;                         /* the nine bits of the standard's offset, and BITS more below them */
	int bits;
	uint32_t range;
	const uint8_t *p, *start, *end;
	uint8_t state[460];
};

struct h264_dec {
	/* the parameter sets */
	bool have_sps, have_pps;
	int depth, chroma, max_frame_num, poc_type, max_poc_lsb, refs, mbw, mbh, crop[4], direct8, profile;
	int log2_frame_num, log2_poc_lsb;
	int poc_in_frame, active[2], weighted, bipred, init_qp, chroma_offset[2], deblock_here, constrained, transform8, redundant;
	int width, height, wide4, wide8;
	/* the pictures */
	struct h264_picture pic[H264_PICTURES], *cur;
	struct h264_mb *mb;
	uint32_t next_id;
	int prev_frame_num, prev_offset, prev_poc_msb, prev_poc_lsb;
	int top_over;                           /* what the first field comes after the picture */
	bool prev_mmco5, begun, damaged, waiting;
	unsigned slices, decoded;
	int filtered;                           /* the rows of macroblocks whose edges are done */
	void (*rows)(void *, int);              /* who does them, when it is another thread (b2l_h264_two.h) */
	void *rows_of;
	int nal_ref, nal_type;
	/* the slice */
	int type, frame_num, qp, qp_delta, cabac_init, spatial, filter, alpha, beta, count[2], idr_long, adaptive, mmcos;
	struct { int op, a, b; } mmco[66];
	struct h264_picture *list[2][H264_LIST];
	int logwd[2];
	int16_t weight[2][H264_LIST][3][2];
	int16_t implicit[H264_LIST][H264_LIST];
	uint16_t slice_no;
	struct h264_cabac c;
	/* the macroblock */
	int mbx, mby, addr;
	struct h264_mb *m, *left, *top;
	int32_t dq4[96][16], dq8[96][64];
	uint8_t *rbsp;
	size_t rbsp_room;
};

/* ---------------------------------------------------------------- bits */

H264_INLINE uint32_t
h264_u(struct h264_bits *b, unsigned n)
{
	uint32_t v = 0;

	while (n-- > 0) {
		const size_t byte = b->at >> 3;

		v = v << 1 | (byte < b->bytes ? b->p[byte] >> (7 - (b->at & 7)) & 1 : 0);
		b->at++;
	}
	return v;
}

static uint32_t
h264_ue(struct h264_bits *b)
{
	unsigned zeros = 0;

	while (h264_u(b, 1) == 0) {
		if (++zeros > 20 || b->at > b->bytes * 8) {     /* (nothing taken here counts past a million) */
			b->at = b->bytes * 8 + 1;       /* (past the end: the caller asks h264_over()) */
			return 0;
		}
	}
	return (1u << zeros) - 1 + (zeros ? h264_u(b, zeros) : 0);
}

static int32_t
h264_se(struct h264_bits *b)
{
	const uint32_t k = h264_ue(b);

	return k & 1 ? (int32_t)(k / 2 + 1) : -(int32_t)(k / 2);
}

H264_INLINE bool
h264_over(const struct h264_bits *b)
{
	return b->at > b->bytes * 8;
}

/* ---------------------------------------------------------------- CABAC */

static void
h264_refill(struct h264_cabac *c)
{
	while (c->bits <= 40) {
		c->value = c->value << 8 | (c->p < c->end ? *c->p : 0);
		c->p++;
		c->bits += 8;
	}
}

static bool
h264_cabac_start(struct h264_cabac *c, const uint8_t *p, const uint8_t *end)
{
	c->start = c->p = p;
	c->end = end;
	c->value = 0;
	c->bits = -9;
	c->range = 510;
	h264_refill(c);
	return p + 2 <= end;
}

H264_INLINE int
h264_bin(struct h264_cabac *c, unsigned at)
{
	const unsigned s = c->state[at], p = s >> 1;
	const uint32_t lps = h264_range_lps[p][c->range >> 6 & 3], r = c->range - lps;
	int bit = s & 1;

	if (__builtin_expect(c->bits < 9, 0)) {
		h264_refill(c);
	}
	if (c->value < (uint64_t)r << c->bits) {
		const int n = r < 256;

		c->range = r << n;
		c->bits -= n;
		c->state[at] = (uint8_t)(h264_next_state[p][1] << 1 | bit);
	} else {
		const int n = __builtin_clz(lps) - 23;

		c->value -= (uint64_t)r << c->bits;
		c->range = lps << n;
		c->bits -= n;
		c->state[at] = (uint8_t)(h264_next_state[p][0] << 1 | (p == 0 ? !bit : bit));
		bit = !bit;
	}
	return bit;
}

H264_INLINE int
h264_bypass(struct h264_cabac *c)
{
	if (__builtin_expect(c->bits < 9, 0)) {
		h264_refill(c);
	}
	c->bits--;
	if (c->value >= (uint64_t)c->range << c->bits) {
		c->value -= (uint64_t)c->range << c->bits;
		return 1;
	}
	return 0;
}

static int
h264_terminate(struct h264_cabac *c)
{
	if (c->bits < 9) {
		h264_refill(c);
	}
	c->range -= 2;
	if (c->value >= (uint64_t)c->range << c->bits) {
		return 1;
	}
	if (c->range < 256) {
		c->range <<= 1;
		c->bits--;
	}
	return 0;
}

/* The bytes ran out long ago: what is read now is made up. (Some more than there are is right: the window is ahead.) */
H264_INLINE bool
h264_starved(const struct h264_cabac *c)
{
	return c->p > c->end + 12;
}

/* ---------------------------------------------------------------- the parameter sets */

static size_t
h264_unescape(struct h264_dec *d, const uint8_t *nal, size_t bytes)
{
	size_t n = 0;
	unsigned zeros = 0;

	if (bytes + 16 > d->rbsp_room) {
		uint8_t *more = realloc(d->rbsp, bytes * 2 + 64);

		if (more == NULL) {
			return 0;
		}
		d->rbsp = more;
		d->rbsp_room = bytes * 2 + 64;
	}
	for (size_t i = 0; i < bytes; i++) {
		if (zeros >= 2 && nal[i] == 3) {
			zeros = 0;
			continue;
		}
		d->rbsp[n++] = nal[i];
		zeros = nal[i] == 0 ? zeros + 1 : 0;
	}
	memset(d->rbsp + n, 0, 16);
	return n;
}

static const char *
h264_sps(struct h264_dec *d, struct h264_bits b)
{
	h264_u(&b, 8);
	d->profile = (int)h264_u(&b, 8);
	h264_u(&b, 16);                         /* the constraints, the level */
	if (h264_ue(&b) != 0) {
		return "more than one sequence parameter set";
	}
	if (d->profile != 100 && d->profile != 110 && d->profile != 122) {
		return "another profile";
	}
	d->chroma = (int)h264_ue(&b);
	if (d->chroma != 1 && d->chroma != 2) {
		return "neither 4:2:0 nor 4:2:2";
	}
	const uint32_t luma = h264_ue(&b), chroma = h264_ue(&b);

	if (luma != chroma || luma > 2) {
		return "more than ten bits, or not the same for colours";
	}
	d->depth = 8 + (int)luma;
	if (h264_u(&b, 1)) {
		return "a transform that is left out";
	}
	if (h264_u(&b, 1)) {
		return "scaling matrices";
	}
	d->log2_frame_num = (int)h264_ue(&b) + 4;
	d->poc_type = (int)h264_ue(&b);
	d->log2_poc_lsb = d->poc_type == 0 ? (int)h264_ue(&b) + 4 : 4;
	if (d->log2_frame_num > 16 || d->log2_poc_lsb > 16 || (d->poc_type != 0 && d->poc_type != 2)) {
		return "an order of pictures of its own";
	}
	d->max_frame_num = 1 << d->log2_frame_num;
	d->max_poc_lsb = 1 << d->log2_poc_lsb;
	d->refs = (int)h264_ue(&b);
	if (d->refs > 16) {
		return "too many references";
	}
	if (h264_u(&b, 1)) {
		return "pictures left out on purpose";
	}
	const uint32_t w = h264_ue(&b) + 1, h = h264_ue(&b) + 1;

	if (w > H264_SIDE / 16 || h > H264_SIDE / 16 || w * h > 36864) {
		return "too large a picture";
	}
	d->mbw = (int)w;
	d->mbh = (int)h;
	if (!h264_u(&b, 1)) {
		return "fields";
	}
	d->direct8 = (int)h264_u(&b, 1);
	memset(d->crop, 0, sizeof(d->crop));
	if (h264_u(&b, 1)) {
		for (int i = 0; i < 4; i++) {
			const uint32_t v = h264_ue(&b);

			if (v > H264_SIDE) {
				return "a crop that cannot be";
			}
			d->crop[i] = (int)v * (i < 2 ? 2 : d->chroma == 1 ? 2 : 1);
		}
	}
	d->width = d->mbw * 16 - d->crop[0] - d->crop[1];
	d->height = d->mbh * 16 - d->crop[2] - d->crop[3];
	if (h264_over(&b) || d->width < 16 || d->height < 16) {
		return "a sequence parameter set that ends too soon";
	}
	d->wide4 = d->mbw * 4;
	d->wide8 = d->mbw * 2;
	d->have_sps = true;
	return NULL;
}

static const char *
h264_pps(struct h264_dec *d, struct h264_bits b, size_t bytes)
{
	size_t end = bytes * 8;

	while (end > 0 && !(b.p[(end - 1) >> 3] >> (7 - ((end - 1) & 7)) & 1)) {
		end--;
	}                                       /* (END: just past the stop bit) */
	h264_u(&b, 8);
	if (h264_ue(&b) != 0 || h264_ue(&b) != 0) {
		return "more than one picture parameter set";
	}
	if (!h264_u(&b, 1)) {
		return "CAVLC";
	}
	d->poc_in_frame = (int)h264_u(&b, 1);
	if (h264_ue(&b) != 0) {
		return "slice groups";
	}
	d->active[0] = (int)h264_ue(&b) + 1;
	d->active[1] = (int)h264_ue(&b) + 1;
	if (d->active[0] > H264_LIST || d->active[1] > H264_LIST) {
		return "too many references";
	}
	d->weighted = (int)h264_u(&b, 1);
	d->bipred = (int)h264_u(&b, 2);
	d->init_qp = 26 + h264_se(&b);
	h264_se(&b);
	d->chroma_offset[0] = d->chroma_offset[1] = h264_se(&b);
	d->deblock_here = (int)h264_u(&b, 1);
	d->constrained = (int)h264_u(&b, 1);
	d->redundant = (int)h264_u(&b, 1);
	d->transform8 = 0;
	if (b.at + 1 < end) {
		d->transform8 = (int)h264_u(&b, 1);
		if (h264_u(&b, 1)) {
			return "scaling matrices";
		}
		d->chroma_offset[1] = h264_se(&b);
	}
	if (h264_over(&b) || d->bipred == 3 || d->redundant || d->init_qp < -14 || d->init_qp > 51 || d->chroma_offset[0] < -12 ||
	    d->chroma_offset[0] > 12 || d->chroma_offset[1] < -12 || d->chroma_offset[1] > 12) {
		return "a picture parameter set that cannot be";
	}
	d->have_pps = true;
	return NULL;
}

static void
h264_free(struct h264_dec *d)
{
	if (d == NULL) {
		return;
	}
	for (int i = 0; i < H264_PICTURES; i++) {
		free(d->pic[i].memory);
	}
	free(d->mb);
	free(d->rbsp);
	free(d);
}

static struct h264_dec *
h264_new(void)
{
	static const uint8_t n4[6][3] = { { 10, 16, 13 }, { 11, 18, 14 }, { 13, 20, 16 }, { 14, 23, 18 }, { 16, 25, 20 }, { 18, 29, 23 } };
	static const uint8_t n8[6][6] = { { 20, 18, 32, 19, 25, 24 }, { 22, 19, 35, 21, 28, 26 }, { 26, 23, 42, 24, 33, 31 },
		{ 28, 25, 45, 26, 35, 33 }, { 32, 28, 51, 30, 40, 38 }, { 36, 32, 58, 34, 46, 43 } };
	struct h264_dec *d = calloc(1, sizeof(*d));

	if (d == NULL) {
		return NULL;
	}
	for (int qp = 0; qp < 96; qp++) {
		for (int i = 0; i < 16; i++) {
			const int x = i & 3, y = i >> 2;

			d->dq4[qp][i] = n4[qp % 6][(x & 1) && (y & 1) ? 1 : (x & 1) || (y & 1) ? 2 : 0] << (qp / 6);
		}
		for (int i = 0; i < 64; i++) {
			const int x = i & 7, y = i >> 3;
			const int k = !(x & 3) && !(y & 3) ? 0 : (x & 1) && (y & 1) ? 1 : (x & 3) == 2 && (y & 3) == 2 ? 2 :
			    (!(x & 3) && (y & 1)) || ((x & 1) && !(y & 3)) ? 3 : (!(x & 3) && (y & 3) == 2) || ((x & 3) == 2 && !(y & 3)) ? 4 : 5;

			d->dq8[qp][i] = n8[qp % 6][k];
		}
	}
	d->next_id = 1;
	d->waiting = true;
	return d;
}

/* One parameter set (a NAL unit without its start code). NULL: taken; else why not, for the log. */
static const char *
h264_sets(struct h264_dec *d, const uint8_t *nal, size_t bytes)
{
	const size_t n = d->mb == NULL ? h264_unescape(d, nal, bytes) : 0;
	const struct h264_bits b = { d->rbsp, n, 0 };

	if (n < 4) {
		return d->mb == NULL ? "an empty parameter set" : "a parameter set after the first picture";
	}
	switch (nal[0] & 31) {
	case 7:
		return h264_sps(d, b);
	case 8:
		return d->have_sps ? h264_pps(d, b, n) : "a picture's parameters before the sequence's";
	default:
		return NULL;
	}
}

static bool
h264_ready(struct h264_dec *d)
{
	if (d->mb == NULL) {
		d->mb = calloc((size_t)d->mbw * (size_t)d->mbh, sizeof(*d->mb));
	}
	return d->have_sps && d->have_pps && d->mb != NULL;
}

/* ---------------------------------------------------------------- the pictures */

static struct h264_picture *
h264_take(struct h264_dec *d)
{
	const size_t mbs = (size_t)d->mbw * (size_t)d->mbh, luma = mbs * 256, side = luma / (d->chroma == 1 ? 4 : 2);

	for (int i = 0; i < H264_PICTURES; i++) {
		struct h264_picture *p = &d->pic[i];

		if (p->used) {
			continue;
		}
		if (p->memory == NULL) {
			uint8_t *m = calloc(1, (luma + 2 * side) * 2 + mbs * (2 * 16 * sizeof(h264_mv) + 2 * 4 * 4 + 2 * 4) + 256);

			if (m == NULL) {
				return NULL;
			}
			p->memory = m;
			m += 63 & -(uintptr_t)m;
			p->plane[0] = (uint16_t *)m;
			p->plane[1] = p->plane[0] + luma;
			p->plane[2] = p->plane[1] + side;
			m = (uint8_t *)(p->plane[2] + side);
			p->mv[0] = (h264_mv *)m;
			p->mv[1] = p->mv[0] + mbs * 16;
			p->refid[0] = (uint32_t *)(p->mv[1] + mbs * 16);
			p->refid[1] = p->refid[0] + mbs * 4;
			p->ref[0] = (int8_t *)(p->refid[1] + mbs * 4);
			p->ref[1] = p->ref[0] + mbs * 4;
		}
		p->used = true;
		p->reference = p->is_long = p->damaged = false;
		p->id = d->next_id++;
		return p;
	}
	return NULL;
}

static void
h264_drop(struct h264_picture *p)
{
	p->reference = p->is_long = false;
	p->used = false;
}

/* The lists as they are before the slice's own changes (8.2.4.2) */
static void
h264_sort(struct h264_picture **a, int n, int key, bool down)
{
	for (int i = 1; i < n; i++) {
		struct h264_picture *p = a[i];
		int j = i;

#define KEY(q) (key == 0 ? (q)->pic_num : key == 1 ? (q)->poc : (q)->long_idx)
		for (; j > 0 && (down ? KEY(a[j - 1]) < KEY(p) : KEY(a[j - 1]) > KEY(p)); j--) {
			a[j] = a[j - 1];
		}
#undef KEY
		a[j] = p;
	}
}

static void
h264_first_lists(struct h264_dec *d)
{
	struct h264_picture *shorts[H264_PICTURES], *longs[H264_PICTURES], *before[H264_PICTURES], *after[H264_PICTURES];
	int ns = 0, nl = 0, nb = 0, na = 0;

	memset(d->list, 0, sizeof(d->list));
	for (int i = 0; i < H264_PICTURES; i++) {
		struct h264_picture *p = &d->pic[i];

		if (!p->used || !p->reference || p == d->cur) {
			continue;
		}
		if (p->is_long) {
			longs[nl++] = p;
			continue;
		}
		p->pic_num = p->frame_num > d->frame_num ? p->frame_num - d->max_frame_num : p->frame_num;
		shorts[ns++] = p;
		if (p->poc < d->cur->poc) {
			before[nb++] = p;
		} else {
			after[na++] = p;
		}
	}
	h264_sort(longs, nl, 2, false);
	if (d->type == 0) {
		h264_sort(shorts, ns, 0, true);
		memcpy(d->list[0], shorts, (size_t)ns * sizeof(shorts[0]));
		memcpy(d->list[0] + ns, longs, (size_t)nl * sizeof(longs[0]));
	} else if (d->type == 1) {
		h264_sort(before, nb, 1, true);
		h264_sort(after, na, 1, false);
		memcpy(d->list[0], before, (size_t)nb * sizeof(before[0]));
		memcpy(d->list[0] + nb, after, (size_t)na * sizeof(after[0]));
		memcpy(d->list[0] + nb + na, longs, (size_t)nl * sizeof(longs[0]));
		memcpy(d->list[1], after, (size_t)na * sizeof(after[0]));
		memcpy(d->list[1] + na, before, (size_t)nb * sizeof(before[0]));
		memcpy(d->list[1] + na + nb, longs, (size_t)nl * sizeof(longs[0]));
		if (nb + na + nl > 1 && memcmp(d->list[0], d->list[1], (size_t)(nb + na + nl) * sizeof(longs[0])) == 0) {
			struct h264_picture *p = d->list[1][0];

			d->list[1][0] = d->list[1][1];
			d->list[1][1] = p;
		}
	}
}

/* The slice's changes to a list (8.2.4.3); false: it names a picture that is not there */
static bool
h264_change_list(struct h264_dec *d, struct h264_bits *b, int l)
{
	int pred = d->frame_num, at = 0;

	if (!h264_u(b, 1)) {
		return true;
	}
	for (;;) {
		const uint32_t op = h264_ue(b);
		struct h264_picture *p = NULL, *keep[H264_LIST + 1];
		uint32_t v;
		int n;

		if (op == 3) {
			return true;
		}
		if (op > 3 || at >= d->count[l] || h264_over(b)) {
			return false;
		}
		v = h264_ue(b);
		if (op < 2) {
			if (v >= (uint32_t)d->max_frame_num) {
				return false;
			}
			pred += op == 0 ? -(int)(v + 1) : (int)(v + 1);
			pred += pred < 0 ? d->max_frame_num : pred >= d->max_frame_num ? -d->max_frame_num : 0;
		}
		const int num = pred > d->frame_num ? pred - d->max_frame_num : pred;

		for (int i = 0; i < H264_PICTURES && p == NULL; i++) {
			struct h264_picture *q = &d->pic[i];

			if (q->used && q->reference && q != d->cur && (op < 2 ? !q->is_long && q->pic_num == num : q->is_long && q->long_idx == (int)v)) {
				p = q;
			}
		}
		if (p == NULL) {
			return false;
		}
		memcpy(keep, d->list[l], sizeof(d->list[l]));
		keep[H264_LIST] = NULL;
		n = at;
		d->list[l][n++] = p;
		for (int i = at; i < H264_LIST && n < H264_LIST; i++) {
			if (keep[i] != p) {
				d->list[l][n++] = keep[i];
			}
		}
		at++;
	}
}

static void
h264_forget_all(struct h264_dec *d)
{
	for (int i = 0; i < H264_PICTURES; i++) {
		if (&d->pic[i] != d->cur && d->pic[i].used) {
			h264_drop(&d->pic[i]);
		}
	}
}

/* What the picture that has just been decoded does to those kept (8.2.5) */
static void
h264_mark(struct h264_dec *d)
{
	struct h264_picture *c = d->cur;

	if (d->nal_type == 5) {
		h264_forget_all(d);
		c->is_long = d->idr_long;
		c->long_idx = 0;
		return;
	}
	if (!d->adaptive) {
		struct h264_picture *old = NULL;
		int n = 0;

		for (int i = 0; i < H264_PICTURES; i++) {
			struct h264_picture *p = &d->pic[i];

			if (p == c || !p->used || !p->reference) {
				continue;
			}
			n++;
			p->pic_num = p->frame_num > d->frame_num ? p->frame_num - d->max_frame_num : p->frame_num;
			if (!p->is_long && (old == NULL || p->pic_num < old->pic_num)) {
				old = p;
			}
		}
		if (n >= (d->refs > 0 ? d->refs : 1) && old != NULL) {
			h264_drop(old);
		}
		return;
	}
	for (int k = 0; k < d->mmcos; k++) {
		const int op = d->mmco[k].op, a = d->mmco[k].a, l = d->mmco[k].b;

		for (int i = 0; i < H264_PICTURES; i++) {
			struct h264_picture *p = &d->pic[i];

			if (p == c || !p->used || !p->reference) {
				continue;
			}
			p->pic_num = p->frame_num > d->frame_num ? p->frame_num - d->max_frame_num : p->frame_num;
			if ((op == 1 && !p->is_long && p->pic_num == d->frame_num - (a + 1)) || (op == 2 && p->is_long && p->long_idx == a) ||
			    (op == 4 && p->is_long && p->long_idx >= a) || op == 5) {
				h264_drop(p);
			} else if (op == 3 && p->is_long && p->long_idx == l) {
				h264_drop(p);           /* (its number goes to another) */
			} else if (op == 6 && p->is_long && p->long_idx == a) {
				h264_drop(p);
			}
		}
		if (op == 3) {
			for (int i = 0; i < H264_PICTURES; i++) {
				struct h264_picture *p = &d->pic[i];

				if (p != c && p->used && p->reference && !p->is_long && p->pic_num == d->frame_num - (a + 1)) {
					p->is_long = true;
					p->long_idx = l;
				}
			}
		} else if (op == 6) {
			c->is_long = true;
			c->long_idx = a;
		} else if (op == 5) {
			c->poc = 0;
			c->frame_num = 0;
			d->prev_mmco5 = true;
		}
	}
	/* (more kept than the stream said: the memory is not the stream's to fill) */
	for (;;) {
		struct h264_picture *old = NULL;
		int n = 0;

		for (int i = 0; i < H264_PICTURES; i++) {
			struct h264_picture *p = &d->pic[i];

			if (p != c && p->used && p->reference) {
				n++;
				old = old == NULL || p->id < old->id ? p : old;
			}
		}
		if (n <= 16 - 1 || old == NULL) {
			break;
		}
		h264_drop(old);
	}
}

/* ---------------------------------------------------------------- samples: transforms */

H264_INLINE uint16_t
h264_clip(int v, int max)
{
	return (uint16_t)(v < 0 ? 0 : v > max ? max : v);
}

/* A coefficient of a stream as it should be needs eighteen bits: more would only overflow what follows */
H264_INLINE int32_t
h264_limit(int64_t v)
{
	return v < -(1 << 20) ? -(1 << 20) : v > 1 << 20 ? 1 << 20 : (int32_t)v;
}

static void
h264_add4(uint16_t *to, ptrdiff_t row, int32_t *c, int max)
{
	int32_t t[16];

	for (int i = 0; i < 4; i++) {
		const int32_t a = c[i * 4] + c[i * 4 + 2], b = c[i * 4] - c[i * 4 + 2];
		const int32_t e = (c[i * 4 + 1] >> 1) - c[i * 4 + 3], f = c[i * 4 + 1] + (c[i * 4 + 3] >> 1);

		t[i * 4] = a + f;
		t[i * 4 + 1] = b + e;
		t[i * 4 + 2] = b - e;
		t[i * 4 + 3] = a - f;
	}
	for (int i = 0; i < 4; i++) {
		const int32_t a = t[i] + t[8 + i], b = t[i] - t[8 + i];
		const int32_t e = (t[4 + i] >> 1) - t[12 + i], f = t[4 + i] + (t[12 + i] >> 1);

		to[i] = h264_clip(to[i] + ((a + f + 32) >> 6), max);
		to[row + i] = h264_clip(to[row + i] + ((b + e + 32) >> 6), max);
		to[2 * row + i] = h264_clip(to[2 * row + i] + ((b - e + 32) >> 6), max);
		to[3 * row + i] = h264_clip(to[3 * row + i] + ((a - f + 32) >> 6), max);
	}
	memset(c, 0, 16 * sizeof(*c));
}

H264_INLINE void
h264_line8(int32_t *o, const int32_t *i, int s)
{
	const int32_t a0 = i[0] + i[4 * s], a2 = i[0] - i[4 * s], a4 = (i[2 * s] >> 1) - i[6 * s], a6 = i[2 * s] + (i[6 * s] >> 1);
	const int32_t b0 = a0 + a6, b2 = a2 + a4, b4 = a2 - a4, b6 = a0 - a6;
	const int32_t a1 = i[5 * s] - i[3 * s] - i[7 * s] - (i[7 * s] >> 1), a3 = i[s] + i[7 * s] - i[3 * s] - (i[3 * s] >> 1);
	const int32_t a5 = i[7 * s] - i[s] + i[5 * s] + (i[5 * s] >> 1), a7 = i[3 * s] + i[5 * s] + i[s] + (i[s] >> 1);
	const int32_t b1 = a1 + (a7 >> 2), b7 = a7 - (a1 >> 2), b3 = a3 + (a5 >> 2), b5 = (a3 >> 2) - a5;

	o[0] = b0 + b7;
	o[s] = b2 + b5;
	o[2 * s] = b4 + b3;
	o[3 * s] = b6 + b1;
	o[4 * s] = b6 - b1;
	o[5 * s] = b4 - b3;
	o[6 * s] = b2 - b5;
	o[7 * s] = b0 - b7;
}

static void
h264_add8(uint16_t *to, ptrdiff_t row, int32_t *c, int max)
{
	int32_t t[64], u[64];

	for (int i = 0; i < 8; i++) {
		h264_line8(t + i * 8, c + i * 8, 1);
	}
	for (int i = 0; i < 8; i++) {
		h264_line8(u + i, t + i, 8);
	}
	for (int y = 0; y < 8; y++) {
		for (int x = 0; x < 8; x++) {
			to[y * row + x] = h264_clip(to[y * row + x] + ((u[y * 8 + x] + 32) >> 6), max);
		}
	}
	memset(c, 0, 64 * sizeof(*c));
}

static void
h264_luma_dc(int32_t *c, int qp)
{
	/* C: the sixteen DCs in rows; what they become goes back in rows */
	static const uint8_t n[6] = { 10, 11, 13, 14, 16, 18 };
	int32_t t[16];

	for (int i = 0; i < 4; i++) {
		const int32_t a = c[i * 4] + c[i * 4 + 1], b = c[i * 4] - c[i * 4 + 1], e = c[i * 4 + 2] + c[i * 4 + 3], f = c[i * 4 + 2] - c[i * 4 + 3];

		t[i * 4] = a + e;
		t[i * 4 + 1] = a - e;
		t[i * 4 + 2] = b - f;
		t[i * 4 + 3] = b + f;
	}
	for (int i = 0; i < 4; i++) {
		const int32_t a = t[i] + t[4 + i], b = t[i] - t[4 + i], e = t[8 + i] + t[12 + i], f = t[8 + i] - t[12 + i];
		const int32_t r[4] = { a + e, a - e, b - f, b + f };

		for (int k = 0; k < 4; k++) {
			const int64_t v = (int64_t)r[k] * n[qp % 6] * 16;

			c[k * 4 + i] = h264_limit(qp >= 36 ? v * (1 << (qp / 6 - 6)) : (v + (1 << (5 - qp / 6))) >> (6 - qp / 6));
		}
	}
}

/* ---------------------------------------------------------------- samples: prediction inside the picture */

static void
h264_fill(uint16_t *to, ptrdiff_t row, int w, int h, int v)
{
	for (int y = 0; y < h; y++) {
		for (int x = 0; x < w; x++) {
			to[y * row + x] = (uint16_t)v;
		}
	}
}

/* 4x4: P[4] is the corner, P[5..12] what is above (eight), P[3..0] what is at the left (downwards) */
static void
h264_intra4(uint16_t *to, ptrdiff_t row, int mode, bool left, bool top, bool right, int mid)
{
	int e[13], *t = e + 5, *l = e + 3;      /* t[x], l[-y] */

	for (int i = 0; i < 4; i++) {
		l[-i] = left ? to[i * row - 1] : mid;
		t[i] = top ? to[i - row] : mid;
	}
	for (int i = 4; i < 8; i++) {
		t[i] = right ? to[i - row] : t[3];
	}
	e[4] = left && top ? to[-row - 1] : mid;
#define P(x, y) to[(y) * row + (x)]
#define F3(a, b, c) (uint16_t)(((a) + 2 * (b) + (c) + 2) >> 2)
#define F2(a, b) (uint16_t)(((a) + (b) + 1) >> 1)
	switch (mode) {
	case 0:
		for (int i = 0; i < 16; i++) {
			P(i & 3, i >> 2) = (uint16_t)t[i & 3];
		}
		break;
	case 1:
		for (int i = 0; i < 16; i++) {
			P(i & 3, i >> 2) = (uint16_t)l[-(i >> 2)];
		}
		break;
	case 2: {
		const int a = t[0] + t[1] + t[2] + t[3], b = l[0] + l[-1] + l[-2] + l[-3];

		h264_fill(to, row, 4, 4, left && top ? (a + b + 4) >> 3 : top ? (a + 2) >> 2 : left ? (b + 2) >> 2 : mid);
		break;
	}
	case 3:
		for (int i = 0; i < 16; i++) {
			const int k = (i & 3) + (i >> 2);

			P(i & 3, i >> 2) = k == 6 ? F3(t[6], t[7], t[7]) : F3(t[k], t[k + 1], t[k + 2]);
		}
		break;
	case 4:
		for (int i = 0; i < 16; i++) {
			const int k = 4 + (i & 3) - (i >> 2);

			P(i & 3, i >> 2) = F3(e[k - 1], e[k], e[k + 1]);
		}
		break;
	case 5:
		for (int y = 0; y < 4; y++) {
			for (int x = 0; x < 4; x++) {
				const int z = 2 * x - y, k = 4 + x - (y >> 1);

				P(x, y) = z >= 0 ? z & 1 ? F3(e[k - 1], e[k], e[k + 1]) : F2(e[k], e[k + 1]) :
				    z == -1 ? F3(e[3], e[4], e[5]) : F3(e[4 - y], e[5 - y], e[6 - y]);
			}
		}
		break;
	case 6:
		for (int y = 0; y < 4; y++) {
			for (int x = 0; x < 4; x++) {
				const int z = 2 * y - x, k = 4 - (y - (x >> 1));

				P(x, y) = z >= 0 ? z & 1 ? F3(e[k - 1], e[k], e[k + 1]) : F2(e[k], e[k - 1]) :
				    z == -1 ? F3(e[3], e[4], e[5]) : F3(e[4 + x], e[3 + x], e[2 + x]);
			}
		}
		break;
	case 7:
		for (int y = 0; y < 4; y++) {
			for (int x = 0; x < 4; x++) {
				const int k = x + (y >> 1);

				P(x, y) = y & 1 ? F3(t[k], t[k + 1], t[k + 2]) : F2(t[k], t[k + 1]);
			}
		}
		break;
	default:
		for (int y = 0; y < 4; y++) {
			for (int x = 0; x < 4; x++) {
				const int z = x + 2 * y, k = y + (x >> 1);

				P(x, y) = z > 5 ? (uint16_t)l[-3] : z == 5 ? F3(l[-2], l[-3], l[-3]) : z & 1 ? F3(l[-k], l[-k - 1], l[-k - 2]) :
				    F2(l[-k], l[-k - 1]);
			}
		}
	}
}

/* 8x8, with its borders smoothed first: E[8] the corner, E[9..24] above, E[7..0] at the left */
static void
h264_intra8(uint16_t *to, ptrdiff_t row, int mode, bool left, bool top, bool corner, bool right, int mid)
{
	int r[25], e[25], *t = e + 9, *l = e + 7, *rt = r + 9, *rl = r + 7;

	for (int i = 0; i < 8; i++) {
		rl[-i] = left ? to[i * row - 1] : mid;
		rt[i] = top ? to[i - row] : mid;
	}
	for (int i = 8; i < 16; i++) {
		rt[i] = top && right ? to[i - row] : rt[7];
	}
	r[8] = corner ? to[-row - 1] : mid;
	memcpy(e, r, sizeof(e));
	if (top) {
		t[0] = corner ? (r[8] + 2 * rt[0] + rt[1] + 2) >> 2 : (3 * rt[0] + rt[1] + 2) >> 2;
		for (int i = 1; i < 15; i++) {
			t[i] = (rt[i - 1] + 2 * rt[i] + rt[i + 1] + 2) >> 2;
		}
		t[15] = (rt[14] + 3 * rt[15] + 2) >> 2;
	}
	if (corner) {
		e[8] = top && left ? (rt[0] + 2 * r[8] + rl[0] + 2) >> 2 : top ? (3 * r[8] + rt[0] + 2) >> 2 : left ? (3 * r[8] + rl[0] + 2) >> 2 : r[8];
	}
	if (left) {
		l[0] = corner ? (r[8] + 2 * rl[0] + rl[-1] + 2) >> 2 : (3 * rl[0] + rl[-1] + 2) >> 2;
		for (int i = 1; i < 7; i++) {
			l[-i] = (rl[1 - i] + 2 * rl[-i] + rl[-i - 1] + 2) >> 2;
		}
		l[-7] = (rl[-6] + 3 * rl[-7] + 2) >> 2;
	}
	switch (mode) {
	case 0:
		for (int i = 0; i < 64; i++) {
			P(i & 7, i >> 3) = (uint16_t)t[i & 7];
		}
		break;
	case 1:
		for (int i = 0; i < 64; i++) {
			P(i & 7, i >> 3) = (uint16_t)l[-(i >> 3)];
		}
		break;
	case 2: {
		int a = 0, b = 0;

		for (int i = 0; i < 8; i++) {
			a += t[i];
			b += l[-i];
		}
		h264_fill(to, row, 8, 8, left && top ? (a + b + 8) >> 4 : top ? (a + 4) >> 3 : left ? (b + 4) >> 3 : mid);
		break;
	}
	case 3:
		for (int i = 0; i < 64; i++) {
			const int k = (i & 7) + (i >> 3);

			P(i & 7, i >> 3) = k == 14 ? F3(t[14], t[15], t[15]) : F3(t[k], t[k + 1], t[k + 2]);
		}
		break;
	case 4:
		for (int i = 0; i < 64; i++) {
			const int k = 8 + (i & 7) - (i >> 3);

			P(i & 7, i >> 3) = F3(e[k - 1], e[k], e[k + 1]);
		}
		break;
	case 5:
		for (int y = 0; y < 8; y++) {
			for (int x = 0; x < 8; x++) {
				const int z = 2 * x - y, k = 8 + x - (y >> 1);

				P(x, y) = z >= 0 ? z & 1 ? F3(e[k - 1], e[k], e[k + 1]) : F2(e[k], e[k + 1]) :
				    z == -1 ? F3(e[7], e[8], e[9]) : F3(e[8 - y + 2 * x], e[9 - y + 2 * x], e[10 - y + 2 * x]);
			}
		}
		break;
	case 6:
		for (int y = 0; y < 8; y++) {
			for (int x = 0; x < 8; x++) {
				const int z = 2 * y - x, k = 8 - (y - (x >> 1));

				P(x, y) = z >= 0 ? z & 1 ? F3(e[k - 1], e[k], e[k + 1]) : F2(e[k], e[k - 1]) :
				    z == -1 ? F3(e[7], e[8], e[9]) : F3(e[8 + x - 2 * y], e[7 + x - 2 * y], e[6 + x - 2 * y]);
			}
		}
		break;
	case 7:
		for (int y = 0; y < 8; y++) {
			for (int x = 0; x < 8; x++) {
				const int k = x + (y >> 1);

				P(x, y) = y & 1 ? F3(t[k], t[k + 1], t[k + 2]) : F2(t[k], t[k + 1]);
			}
		}
		break;
	default:
		for (int y = 0; y < 8; y++) {
			for (int x = 0; x < 8; x++) {
				const int z = x + 2 * y, k = y + (x >> 1);

				P(x, y) = z > 13 ? (uint16_t)l[-7] : z == 13 ? F3(l[-6], l[-7], l[-7]) : z & 1 ? F3(l[-k], l[-k - 1], l[-k - 2]) :
				    F2(l[-k], l[-k - 1]);
			}
		}
	}
}

static void
h264_plane(uint16_t *to, ptrdiff_t row, int w, int h, int max)
{
	const int hx = w / 2, hy = h / 2;
	int gh = 0, gv = 0;

	for (int i = 0; i < hx; i++) {
		gh += (i + 1) * (P(hx + i, -1) - P(hx - 2 - i, -1));
	}
	for (int i = 0; i < hy; i++) {
		gv += (i + 1) * (P(-1, hy + i) - P(-1, hy - 2 - i));
	}
	const int b = w == 16 ? (5 * gh + 32) >> 6 : (34 * gh + 32) >> 6, c = h == 16 ? (5 * gv + 32) >> 6 : (34 * gv + 32) >> 6;
	const int a = 16 * (P(-1, h - 1) + P(w - 1, -1));

	for (int y = 0; y < h; y++) {
		for (int x = 0; x < w; x++) {
			P(x, y) = h264_clip((a + b * (x - hx + 1) + c * (y - hy + 1) + 16) >> 5, max);
		}
	}
}

static bool
h264_intra16(uint16_t *to, ptrdiff_t row, int mode, bool left, bool top, bool corner, int mid, int max)
{
	if ((mode == 0 && !top) || (mode == 1 && !left) || (mode == 3 && !(left && top && corner))) {
		return false;
	}
	if (mode == 3) {
		h264_plane(to, row, 16, 16, max);
		return true;
	}
	if (mode == 2) {
		int a = 0, b = 0;

		for (int i = 0; i < 16; i++) {
			a += top ? P(i, -1) : 0;
			b += left ? P(-1, i) : 0;
		}
		h264_fill(to, row, 16, 16, left && top ? (a + b + 16) >> 5 : top ? (a + 8) >> 4 : left ? (b + 8) >> 4 : mid);
		return true;
	}
	for (int y = 0; y < 16; y++) {
		if (mode == 0) {
			memcpy(to + y * row, to - row, 32);
		} else {
			h264_fill(to + y * row, row, 16, 1, P(-1, y));
		}
	}
	return true;
}

static bool
h264_intra_chroma(uint16_t *to, ptrdiff_t row, int h, int mode, bool left, bool top, bool corner, int mid, int max)
{
	if ((mode == 1 && !left) || (mode == 2 && !top) || (mode == 3 && !(left && top && corner))) {
		return false;
	}
	switch (mode) {
	case 0:
		for (int k = 0; k < h / 2; k++) {
			const int x0 = (k & 1) * 4, y0 = (k >> 1) * 4;
			int a = 0, b = 0, v;

			for (int i = 0; i < 4; i++) {
				a += top ? to[x0 + i - row] : 0;
				b += left ? to[(y0 + i) * row - 1] : 0;
			}
			if ((x0 == 0) == (y0 == 0)) {
				v = left && top ? (a + b + 4) >> 3 : top ? (a + 2) >> 2 : left ? (b + 2) >> 2 : mid;
			} else if (y0 == 0) {
				v = top ? (a + 2) >> 2 : left ? (b + 2) >> 2 : mid;
			} else {
				v = left ? (b + 2) >> 2 : top ? (a + 2) >> 2 : mid;
			}
			h264_fill(to + y0 * row + x0, row, 4, 4, v);
		}
		break;
	case 1:
		for (int y = 0; y < h; y++) {
			h264_fill(to + y * row, row, 8, 1, P(-1, y));
		}
		break;
	case 2:
		for (int y = 0; y < h; y++) {
			memcpy(to + y * row, to - row, 16);
		}
		break;
	default:
		h264_plane(to, row, 8, h, max);
	}
	return true;
}
#undef P
#undef F2
#undef F3

/* ---------------------------------------------------------------- samples: prediction from other pictures */

#define H264_TAP(a, b, c, d, e, f) ((a) - 5 * (b) + 20 * (c) + 20 * (d) - 5 * (e) + (f))

/* The six taps in sixteen bits: at ten a sample the sum of what is added stays under 65536, and what is taken away stops at 0 */
H264_INLINE uint16_t
h264_half(uint16_t a, uint16_t b, uint16_t c, uint16_t d, uint16_t e, uint16_t f, uint16_t max)
{
	const uint16_t more = (uint16_t)((uint16_t)(20 * (uint16_t)(c + d)) + (uint16_t)(a + f) + 16), less = (uint16_t)(5 * (uint16_t)(b + e));
	const uint16_t v = (uint16_t)((uint16_t)(more > less ? more - less : 0) >> 5);

	return v < max ? v : max;
}

H264_INLINE void
h264_half_h(uint16_t *restrict to, const uint16_t *restrict s, ptrdiff_t row, int w, int h, int max)
{
	for (int y = 0; y < h; y++, to += 16, s += row) {
		for (int x = 0; x < w; x++) {
			to[x] = h264_half(s[x - 2], s[x - 1], s[x], s[x + 1], s[x + 2], s[x + 3], (uint16_t)max);
		}
	}
}

H264_INLINE void
h264_half_v(uint16_t *restrict to, const uint16_t *restrict s, ptrdiff_t row, int w, int h, int max)
{
	for (int y = 0; y < h; y++, to += 16, s += row) {
		for (int x = 0; x < w; x++) {
			to[x] = h264_half(s[x - 2 * row], s[x - row], s[x], s[x + row], s[x + 2 * row], s[x + 3 * row], (uint16_t)max);
		}
	}
}

H264_INLINE void
h264_half_c(uint16_t *restrict to, const uint16_t *restrict s, ptrdiff_t row, int w, int h, int max)
{
	int32_t t[21 * 16];

	s -= 2 * row;
	for (int y = 0; y < h + 5; y++, s += row) {
		for (int x = 0; x < w; x++) {
			t[y * 16 + x] = H264_TAP(s[x - 2], s[x - 1], s[x], s[x + 1], s[x + 2], s[x + 3]);
		}
	}
	for (int y = 0; y < h; y++, to += 16) {
		const int32_t *q = t + y * 16;

		for (int x = 0; x < w; x++) {
			to[x] = h264_clip((H264_TAP(q[x], q[x + 16], q[x + 32], q[x + 48], q[x + 64], q[x + 80]) + 512) >> 10, max);
		}
	}
}

H264_INLINE void
h264_copy(uint16_t *restrict to, const uint16_t *restrict s, ptrdiff_t row, int w, int h)
{
	for (int y = 0; y < h; y++) {
		memcpy(to + y * 16, s + y * row, (size_t)w * 2);
	}
}

/* A block of luma at a quarter's place (8.4.2.2.1), into rows of 16. S lies far enough inside. */
H264_INLINE void
h264_luma_w(uint16_t *restrict to, const uint16_t *restrict s, ptrdiff_t row, int fx, int fy, int w, int h, int max)
{
	uint16_t o[256];

	if (fy == 0 || (fx & 1 && fy & 1) || (fx == 2 && fy & 1)) {
		h264_half_h(to, s + (fy == 3 ? row : 0), row, w, h, max);               /* b or s */
	} else if (fx == 0 || (fx & 1 && fy == 2)) {
		h264_half_v(to, s + (fx == 3), row, w, h, max);                         /* h or m */
	} else {
		h264_half_c(to, s, row, w, h, max);                                     /* j alone */
		return;
	}
	if (fy == 0 && fx != 2) {
		h264_copy(o, s + (fx == 3), row, w, h);
	} else if (fx == 0 && fy != 2) {
		h264_copy(o, s + (fy == 3 ? row : 0), row, w, h);
	} else if (fx & 1 && fy & 1) {
		h264_half_v(o, s + (fx == 3), row, w, h, max);
	} else if (fx != 0 && fy != 0) {
		h264_half_c(o, s, row, w, h, max);
	} else {
		return;
	}
	for (int y = 0; y < h; y++) {
		for (int x = 0; x < w; x++) {
			to[y * 16 + x] = (uint16_t)((to[y * 16 + x] + o[y * 16 + x] + 1) >> 1);
		}
	}
}

static void
h264_luma(uint16_t *to, const uint16_t *s, ptrdiff_t row, int fx, int fy, int w, int h, int max)
{
	if (w == 16) {
		h264_luma_w(to, s, row, fx, fy, 16, h, max);
	} else if (w == 8) {
		h264_luma_w(to, s, row, fx, fy, 8, h, max);
	} else {
		h264_luma_w(to, s, row, fx, fy, 4, h, max);
	}
}

H264_INLINE void
h264_chroma_w(uint16_t *restrict to, const uint16_t *restrict s, ptrdiff_t row, int fx, int fy, int w, int h)
{
	const int a = (8 - fx) * (8 - fy), b = fx * (8 - fy), c = (8 - fx) * fy, e = fx * fy;

	for (int y = 0; y < h; y++, to += 16, s += row) {
		for (int x = 0; x < w; x++) {
			/* (64 times ten bits and 32 more: just under 65536) */
			to[x] = (uint16_t)((uint16_t)(a * s[x] + b * s[x + 1] + c * s[x + row] + e * s[x + row + 1] + 32) >> 6);
		}
	}
}

static void
h264_chroma(uint16_t *to, const uint16_t *s, ptrdiff_t row, int fx, int fy, int w, int h)
{
	if (w == 8) {
		h264_chroma_w(to, s, row, fx, fy, 8, h);
	} else {
		h264_chroma_w(to, s, row, fx, fy, w, h);
	}
}

/* A place of a picture of W by H to read a block of BW by BH from, with BEFORE and AFTER more on each side: in it, or copied */
static const uint16_t *
h264_from(const uint16_t *plane, ptrdiff_t *row, int w, int h, int x, int y, int bw, int bh, int before, int after, uint16_t *copy)
{
	const ptrdiff_t r = *row;

	if (x >= before && y >= before && x + bw + after <= w && y + bh + after <= h) {
		return plane + y * r + x;
	}
	for (int j = -before; j < bh + after; j++) {
		const int yy = y + j < 0 ? 0 : y + j >= h ? h - 1 : y + j;

		for (int i = -before; i < bw + after; i++) {
			const int xx = x + i < 0 ? 0 : x + i >= w ? w - 1 : x + i;

			copy[(j + before) * 32 + i + before] = plane[yy * r + xx];
		}
	}
	*row = 32;
	return copy + before * 32 + before;
}

struct h264_part { const uint16_t *at; ptrdiff_t row; };

H264_INLINE void
h264_put_w(uint16_t *restrict to, ptrdiff_t row, const uint16_t *restrict a, ptrdiff_t arow, const uint16_t *restrict b, ptrdiff_t brow,
    int w, int h, int wd, int w0, int w1, int o0, int o1, int max)
{
	if (b == NULL) {
		if (w0 == 1 << wd && o0 == 0) {
			for (int y = 0; y < h; y++) {
				memcpy(to + y * row, a + y * arow, (size_t)w * 2);
			}
			return;
		}
		for (int y = 0; y < h; y++, to += row, a += arow) {
			for (int x = 0; x < w; x++) {
				to[x] = h264_clip((wd > 0 ? (a[x] * w0 + (1 << (wd - 1))) >> wd : a[x] * w0) + o0, max);
			}
		}
		return;
	}
	if (w0 == w1 && w0 == 1 << wd && o0 + o1 == 0) {
		for (int y = 0; y < h; y++, to += row, a += arow, b += brow) {
			for (int x = 0; x < w; x++) {
				to[x] = (uint16_t)((a[x] + b[x] + 1) >> 1);
			}
		}
		return;
	}
	const int o = (o0 + o1 + 1) >> 1;

	for (int y = 0; y < h; y++, to += row, a += arow, b += brow) {
		for (int x = 0; x < w; x++) {
			to[x] = h264_clip(((a[x] * w0 + b[x] * w1 + (1 << wd)) >> (wd + 1)) + o, max);
		}
	}
}

static void
h264_put(uint16_t *to, ptrdiff_t row, struct h264_part a, struct h264_part b, int w, int h, int wd, int w0, int w1, int o0, int o1, int max)
{
	if (w == 16) {
		h264_put_w(to, row, a.at, a.row, b.at, b.row, 16, h, wd, w0, w1, o0, o1, max);
	} else if (w == 8) {
		h264_put_w(to, row, a.at, a.row, b.at, b.row, 8, h, wd, w0, w1, o0, o1, max);
	} else {
		h264_put_w(to, row, a.at, a.row, b.at, b.row, w, h, wd, w0, w1, o0, o1, max);
	}
}

/* The motion of the 4x4 block (X4, Y4) for a part of W by H samples of the macroblock */
static void
h264_move(struct h264_dec *d, int x4, int y4, int w, int h)
{
	struct h264_picture *c = d->cur;
	const int at4 = (d->mby * 4 + y4) * d->wide4 + d->mbx * 4 + x4, at8 = (d->mby * 2 + y4 / 2) * d->wide8 + d->mbx * 2 + x4 / 2;
	const int r[2] = { c->ref[0][at8], c->ref[1][at8] }, max = (1 << d->depth) - 1;
	const int lw = d->mbw * 16, lh = d->mbh * 16, cw = lw / 2, sv = d->chroma == 1 ? 1 : 0, ch = lh >> sv;
	const int px = d->mbx * 16 + x4 * 4, py = d->mby * 16 + y4 * 4;
	uint16_t buffer[2][3][256], copy[2][3][32 * 32];
	const struct h264_part none = { NULL, 0 };
	struct h264_part part[2][3];
	const bool explicit = d->type == 0 ? d->weighted != 0 : d->bipred == 1, both = r[0] >= 0 && r[1] >= 0;

	for (int l = 0; l < 2; l++) {
		if (r[l] < 0) {
			continue;
		}
		const struct h264_picture *s = d->list[l][r[l]];
		const h264_mv v = c->mv[l][at4];
		ptrdiff_t row = lw;
		const uint16_t *from = h264_from(s->plane[0], &row, lw, lh, px + (v.x >> 2), py + (v.y >> 2), w, h, 2, 3, copy[l][0]);

		part[l][0] = (struct h264_part){ from, row };
		if ((v.x | v.y) & 3) {
			h264_luma(buffer[l][0], from, row, v.x & 3, v.y & 3, w, h, max);
			part[l][0] = (struct h264_part){ buffer[l][0], 16 };
		}
		for (int k = 1; k < 3; k++) {
			row = cw;
			from = h264_from(s->plane[k], &row, cw, ch, px / 2 + (v.x >> 3), (py >> sv) + (v.y >> (2 + sv)), w / 2, h >> sv, 0, 1, copy[l][k]);
			part[l][k] = (struct h264_part){ from, row };
			if ((v.x & 7) | (sv ? v.y & 7 : v.y & 3)) {
				h264_chroma(buffer[l][k], from, row, v.x & 7, sv ? v.y & 7 : (v.y & 3) << 1, w / 2, h >> sv);
				part[l][k] = (struct h264_part){ buffer[l][k], 16 };
			}
		}
	}
	for (int k = 0; k < 3; k++) {
		const ptrdiff_t row = k ? cw : lw;
		uint16_t *to = c->plane[k] + (k ? (py >> sv) * row + px / 2 : py * row + px);
		int wd = 0, w0 = 1, w1 = 1, o0 = 0, o1 = 0;

		if (explicit) {
			wd = d->logwd[k > 0];
			if (r[0] >= 0) {
				w0 = d->weight[0][r[0]][k][0];
				o0 = d->weight[0][r[0]][k][1];
			}
			if (r[1] >= 0) {
				w1 = d->weight[1][r[1]][k][0];
				o1 = d->weight[1][r[1]][k][1];
			}
		} else if (both && d->type == 1 && d->bipred == 2) {
			wd = 5;
			w1 = d->implicit[r[0]][r[1]];
			w0 = 64 - w1;
		}
		if (both) {
			h264_put(to, row, part[0][k], part[1][k], k ? w / 2 : w, k ? h >> sv : h, wd, w0, w1, o0, o1, max);
		} else if (r[0] >= 0) {
			h264_put(to, row, part[0][k], none, k ? w / 2 : w, k ? h >> sv : h, wd, w0, 0, o0, 0, max);
		} else if (r[1] >= 0) {
			h264_put(to, row, part[1][k], none, k ? w / 2 : w, k ? h >> sv : h, wd, w1, 0, o1, 0, max);
		}
	}
}

/* ---------------------------------------------------------------- motion vectors */

/* the order in which a macroblock's 4x4 blocks are decoded, by place */
static const uint8_t h264_order[16] = { 0, 1, 4, 5, 2, 3, 6, 7, 8, 9, 12, 13, 10, 11, 14, 15 };

struct h264_near { int ref; h264_mv v; };       /* REF -2: not there */

H264_INLINE bool
h264_there(const struct h264_dec *d, int mbx, int mby)
{
	return mbx >= 0 && mby >= 0 && mbx < d->mbw && d->mb[mby * d->mbw + mbx].slice == d->slice_no;
}

/* What moves at the 4x4 block (X, Y) as counted from this macroblock's corner; CUR is the block that asks */
H264_INLINE struct h264_near
h264_near(struct h264_dec *d, int l, int x, int y, int cur)
{
	struct h264_near n = { -2, { 0, 0 } };

	if (y >= 0 && (x > 3 || (x >= 0 && h264_order[y * 4 + x] > h264_order[cur]))) {
		return n;
	}
	if (x < 0 || y < 0 || x > 3) {
		if (!h264_there(d, d->mbx + (x < 0 ? -1 : x > 3 ? 1 : 0), d->mby + (y < 0 ? -1 : 0))) {
			return n;
		}
	}
	const int gx = d->mbx * 4 + x, gy = d->mby * 4 + y;

	n.ref = d->cur->ref[l][(gy >> 1) * d->wide8 + (gx >> 1)];
	n.v = d->cur->mv[l][gy * d->wide4 + gx];
	return n;
}

H264_INLINE int
h264_mid(int a, int b, int c)
{
	const int lo = a < b ? a : b, hi = a < b ? b : a;

	return c < lo ? lo : c > hi ? hi : c;
}

/* SHAPE: 0 any, 1 the upper of 16x8, 2 the lower, 3 the left of 8x16, 4 the right */
static h264_mv
h264_guess(struct h264_dec *d, int l, int ref, int x4, int y4, int w4, int shape)
{
	const int cur = y4 * 4 + x4;
	const struct h264_near a = h264_near(d, l, x4 - 1, y4, cur), b = h264_near(d, l, x4, y4 - 1, cur);
	struct h264_near c = h264_near(d, l, x4 + w4, y4 - 1, cur);
	h264_mv v;

	if (c.ref == -2) {
		c = h264_near(d, l, x4 - 1, y4 - 1, cur);
	}
	if (shape == 1 && b.ref == ref) {
		return b.v;
	}
	if ((shape == 2 || shape == 3) && a.ref == ref) {
		return a.v;
	}
	if (shape == 4 && c.ref == ref) {
		return c.v;
	}
	if (b.ref == -2 && c.ref == -2 && a.ref != -2) {
		return a.v;
	}
	const int same = (a.ref == ref) + (b.ref == ref) + (c.ref == ref);

	if (same == 1) {
		return a.ref == ref ? a.v : b.ref == ref ? b.v : c.v;
	}
	v.x = (int16_t)h264_mid(a.v.x, b.v.x, c.v.x);
	v.y = (int16_t)h264_mid(a.v.y, b.v.y, c.v.y);
	return v;
}

static void
h264_set_mv(struct h264_dec *d, int l, int x4, int y4, int w4, int h4, h264_mv v)
{
	h264_mv *to = d->cur->mv[l] + (d->mby * 4 + y4) * d->wide4 + d->mbx * 4 + x4;

	for (int y = 0; y < h4; y++, to += d->wide4) {
		for (int x = 0; x < w4; x++) {
			to[x] = v;
		}
	}
}

static void
h264_set_ref(struct h264_dec *d, int l, int b8, int ref)
{
	const int at = (d->mby * 2 + (b8 >> 1)) * d->wide8 + d->mbx * 2 + (b8 & 1);

	d->cur->ref[l][at] = (int8_t)ref;
	d->cur->refid[l][at] = ref >= 0 ? d->list[l][ref]->id : 0;
}

/* The derived motion of the 8x8 blocks in WHICH (8.4.1.2); REFS and VS are the spatial mode's, for the whole macroblock */
static bool
h264_direct(struct h264_dec *d, unsigned which)
{
	const struct h264_picture *col = d->list[1][0];
	int ref[2] = { -1, -1 };
	h264_mv v[2] = { { 0, 0 }, { 0, 0 } };

	if (col == NULL || d->list[0][0] == NULL) {
		return false;
	}
	if (d->spatial) {
		for (int l = 0; l < 2; l++) {
			const struct h264_near a = h264_near(d, l, -1, 0, 0), b = h264_near(d, l, 0, -1, 0);
			struct h264_near c = h264_near(d, l, 4, -1, 0);

			if (c.ref == -2) {
				c = h264_near(d, l, -1, -1, 0);
			}
			const unsigned least = (unsigned)a.ref < (unsigned)b.ref ? (unsigned)a.ref : (unsigned)b.ref;
			const unsigned one = least < (unsigned)c.ref ? least : (unsigned)c.ref;

			ref[l] = one < H264_LIST ? (int)one : -1;       /* (the least that is not negative) */
			if (ref[l] >= 0) {
				v[l] = h264_guess(d, l, ref[l], 0, 0, 4, 0);
			}
		}
		if (ref[0] < 0 && ref[1] < 0) {
			ref[0] = ref[1] = 0;
		}
	}
	for (int b8 = 0; b8 < 4; b8++) {
		const int bx = d->mbx * 2 + (b8 & 1), by = d->mby * 2 + (b8 >> 1), at8 = by * d->wide8 + bx;
		const int cl = col->ref[0][at8] >= 0 ? 0 : 1, cref = col->ref[cl][at8];
		int r0 = 0;

		if (!(which & 1u << b8)) {
			continue;
		}
		if (d->spatial) {
			h264_set_ref(d, 0, b8, ref[0]);
			h264_set_ref(d, 1, b8, ref[1]);
		} else {
			if (cref >= 0) {
				const uint32_t id = col->refid[cl][at8];

				for (r0 = 0; r0 < d->count[0] && (d->list[0][r0] == NULL || d->list[0][r0]->id != id); r0++) {
				}
				if (r0 == d->count[0]) {
					return false;           /* what it leaned on is not in the list */
				}
			}
			h264_set_ref(d, 0, b8, r0);
			h264_set_ref(d, 1, b8, 0);
		}
		for (int k = 0; k < 4; k++) {
			const int x4 = (b8 & 1) * 2 + (k & 1), y4 = (b8 >> 1) * 2 + (k >> 1);
			/* with direct_8x8_inference the corner of the macroblock speaks for all four */
			const int cx = d->direct8 ? (b8 & 1) * 3 : x4, cy = d->direct8 ? (b8 >> 1) * 3 : y4;
			const h264_mv cv = cref >= 0 ? col->mv[cl][(d->mby * 4 + cy) * d->wide4 + d->mbx * 4 + cx] : (h264_mv){ 0, 0 };
			h264_mv to[2];

			if (d->spatial) {
				const bool still = !col->is_long && cref == 0 && cv.x >= -1 && cv.x <= 1 && cv.y >= -1 && cv.y <= 1;

				for (int l = 0; l < 2; l++) {
					to[l] = ref[l] < 0 || (ref[l] == 0 && still) ? (h264_mv){ 0, 0 } : v[l];
				}
			} else {
				const struct h264_picture *p0 = d->list[0][r0];
				const int td = col->poc - p0->poc < -128 ? -128 : col->poc - p0->poc > 127 ? 127 : col->poc - p0->poc;
				const int now = d->cur->poc - p0->poc, tb = now < -128 ? -128 : now > 127 ? 127 : now;

				if (p0->is_long || td == 0) {
					to[0] = cv;
					to[1] = (h264_mv){ 0, 0 };
				} else {
					const int tx = (16384 + h264_abs(td / 2)) / td;
					int s = (tb * tx + 32) >> 6;

					s = s < -1024 ? -1024 : s > 1023 ? 1023 : s;
					to[0] = (h264_mv){ (int16_t)((s * cv.x + 128) >> 8), (int16_t)((s * cv.y + 128) >> 8) };
					to[1] = (h264_mv){ (int16_t)(to[0].x - cv.x), (int16_t)(to[0].y - cv.y) };
				}
			}
			h264_set_mv(d, 0, x4, y4, 1, 1, to[0]);
			h264_set_mv(d, 1, x4, y4, 1, 1, to[1]);
		}
	}
	return true;
}

/* the samples of the 8x8 blocks in WHICH whose motion was derived: together when they move together */
static void
h264_move_direct(struct h264_dec *d, unsigned which)
{
	const struct h264_picture *c = d->cur;
	const h264_mv *m[2] = { c->mv[0] + d->mby * 4 * d->wide4 + d->mbx * 4, c->mv[1] + d->mby * 4 * d->wide4 + d->mbx * 4 };
	const int8_t *r[2] = { c->ref[0] + d->mby * 2 * d->wide8 + d->mbx * 2, c->ref[1] + d->mby * 2 * d->wide8 + d->mbx * 2 };
	bool one = which == 15 && r[0][0] == r[0][1] && r[1][0] == r[1][1] && memcmp(r[0], r[0] + d->wide8, 2) == 0 && memcmp(r[1], r[1] + d->wide8, 2) == 0;

	for (int l = 0; l < 2 && one; l++) {
		for (int i = 0; i < 16 && one; i++) {
			one = memcmp(&m[l][(i >> 2) * d->wide4 + (i & 3)], &m[l][0], sizeof(h264_mv)) == 0;
		}
	}
	if (one) {
		d->m->whole = 1;
		h264_move(d, 0, 0, 16, 16);
		return;
	}
	for (int b8 = 0; b8 < 4; b8++) {
		const int x4 = (b8 & 1) * 2, y4 = (b8 >> 1) * 2;

		if (!(which & 1u << b8)) {
			continue;
		}
		if (d->direct8) {
			h264_move(d, x4, y4, 8, 8);
			continue;
		}
		for (int k = 0; k < 4; k++) {
			h264_move(d, x4 + (k & 1), y4 + (k >> 1), 4, 4);
		}
	}
}

/* ---------------------------------------------------------------- the macroblock's elements */

H264_INLINE bool
h264_intra_there(const struct h264_dec *d, int mbx, int mby)
{
	return h264_there(d, mbx, mby) && (!d->constrained || (d->mb[mby * d->mbw + mbx].kind & MB_INTRA));
}

static int
h264_intra_type(struct h264_dec *d, unsigned base, bool slice)
{
	struct h264_cabac *c = &d->c;
	int t;

	if (slice) {
		const unsigned inc = (d->left != NULL && !(d->left->kind & MB_NXN)) + (d->top != NULL && !(d->top->kind & MB_NXN));

		if (!h264_bin(c, base + inc)) {
			return 0;
		}
		base += 2;
	} else if (!h264_bin(c, base)) {
		return 0;
	}
	if (h264_terminate(c)) {
		return 25;
	}
	t = 1 + 12 * h264_bin(c, base + 1);
	if (h264_bin(c, base + 2)) {
		t += 4 + 4 * h264_bin(c, base + 2 + slice);
	}
	t += 2 * h264_bin(c, base + 3 + slice);
	t += h264_bin(c, base + 3 + 2 * slice);
	return t;
}

/* Coefficients of a block into C (by place, times what the step makes of them); how many. CAT as in table 9-42. */
static int
h264_residual(struct h264_dec *d, int cat, int32_t *to, const uint8_t *scan, int n, const int32_t *dq, int shift8)
{
	static const uint16_t sig[6] = { 105, 120, 134, 149, 152, 402 }, last[6] = { 166, 181, 195, 210, 213, 417 }, levels[6] = { 227, 237, 247, 257, 266, 426 };
	struct h264_cabac *c = &d->c;
	const unsigned s0 = sig[cat], l0 = last[cat], a0 = levels[cat];
	uint8_t at[64];
	int count = 0, i, ones = 0, more = 0;

	for (i = 0; i < n - 1; i++) {
		const int k = cat == 3 ? (i / (d->chroma == 1 ? 1 : 2) < 2 ? i / (d->chroma == 1 ? 1 : 2) : 2) : i;

		if (h264_bin(c, s0 + (cat == 5 ? h264_sig8[i] : (unsigned)k))) {
			at[count++] = (uint8_t)i;
			if (h264_bin(c, l0 + (cat == 5 ? h264_last8[i] : (unsigned)k))) {
				break;
			}
		}
	}
	if (i == n - 1) {
		at[count++] = (uint8_t)i;
	}
	for (int k = count - 1; k >= 0; k--) {
		int level = 1;

		if (h264_bin(c, a0 + (more ? 0 : ones < 3 ? 1 + (unsigned)ones : 4))) {
			const unsigned g = a0 + 5 + (unsigned)(more < 4 - (cat == 3) ? more : 4 - (cat == 3));

			level = 2;
			while (level < 15 && h264_bin(c, g)) {
				level++;
			}
			if (level == 15) {
				int e = 0;

				while (e < 18 && h264_bypass(c)) {
					level += 1 << e++;
				}
				while (e-- > 0) {
					level += h264_bypass(c) << e;
				}
			}
			more++;
		} else {
			ones++;
		}
		const int place = scan[at[k]], v = h264_bypass(c) ? -level : level;

		if (dq == NULL) {
			to[place] = v;
		} else if (shift8 < 0) {
			to[place] = h264_limit((int64_t)v * dq[place]);
		} else {
			/* (8x8: sixteen times the flat matrix, and the step's sixth) */
			const int64_t w = (int64_t)v * dq[place] * 16;

			to[place] = h264_limit(shift8 >= 6 ? w * (1 << (shift8 - 6)) : (w + (1 << (5 - shift8))) >> (6 - shift8));
		}
	}
	return count;
}

/* the flag before a block's coefficients: A and B what the blocks at the left and above have; -1: no macroblock there */
H264_INLINE int
h264_coded(struct h264_dec *d, int cat, int a, int b)
{
	const int none = (d->m->kind & MB_INTRA) != 0;

	return h264_bin(&d->c, 85 + 4 * (unsigned)cat + (unsigned)(a < 0 ? none : a) + 2 * (unsigned)(b < 0 ? none : b));
}

static int
h264_luma_near(const struct h264_dec *d, int x4, int y4)
{
	if (x4 < 0) {
		return d->left == NULL ? -1 : d->left->luma >> (y4 * 4 + 3) & 1;
	}
	if (y4 < 0) {
		return d->top == NULL ? -1 : d->top->luma >> (12 + x4) & 1;
	}
	return d->m->luma >> (y4 * 4 + x4) & 1;
}

static int
h264_chroma_near(const struct h264_dec *d, int k, int x, int y)
{
	if (x < 0) {
		return d->left == NULL ? -1 : d->left->chroma[k] >> (y * 2 + 1) & 1;
	}
	if (y < 0) {
		return d->top == NULL ? -1 : d->top->chroma[k] >> ((d->chroma == 1 ? 2 : 6) + x) & 1;
	}
	return d->m->chroma[k] >> (y * 2 + x) & 1;
}

H264_INLINE int
h264_chroma_step(const struct h264_dec *d, int k, int qp)
{
	const int off = 6 * (d->depth - 8), q = qp + d->chroma_offset[k], i = q < -off ? -off : q > 51 ? 51 : q;

	return i < 0 ? i : h264_chroma_qp[i];
}

static void
h264_chroma_residual(struct h264_dec *d)
{
	struct h264_mb *m = d->m;
	struct h264_picture *c = d->cur;
	const int row = d->mbw * 8, high = d->chroma == 1 ? 8 : 16, blocks = high / 2, max = (1 << d->depth) - 1;
	static const uint8_t dc420[4] = { 0, 1, 2, 3 }, dc422[8] = { 0, 2, 1, 4, 6, 3, 5, 7 };
	int32_t ac[2][8][16], dc[2][8];

	if (!(m->cbp >> 4)) {
		return;
	}
	memset(ac, 0, sizeof(ac));
	memset(dc, 0, sizeof(dc));
	/* (dc422: the place, two a row, of each coefficient) */
	for (int k = 0; k < 2; k++) {
		const int a = d->left == NULL ? -1 : d->left->dc >> (k + 1) & 1, b = d->top == NULL ? -1 : d->top->dc >> (k + 1) & 1;

		if (h264_coded(d, 3, a, b)) {
			m->dc |= (uint8_t)(2 << k);
			h264_residual(d, 3, dc[k], d->chroma == 1 ? dc420 : dc422, blocks, NULL, -1);
		}
	}
	for (int k = 0; k < 2 && m->cbp >> 4 == 2; k++) {
		const int qp = h264_chroma_step(d, k, m->qp) + 6 * (d->depth - 8);

		for (int i = 0; i < blocks; i++) {
			const int x = i & 1, y = i >> 1;

			if (h264_coded(d, 4, h264_chroma_near(d, k, x - 1, y), h264_chroma_near(d, k, x, y - 1))) {
				m->chroma[k] |= (uint8_t)(1 << i);
				h264_residual(d, 4, ac[k][i], h264_zigzag4 + 1, 15, d->dq4[qp], -1);
			}
		}
	}
	for (int k = 0; k < 2; k++) {
		const int qp = h264_chroma_step(d, k, m->qp) + 6 * (d->depth - 8);
		uint16_t *to = c->plane[k + 1] + d->mby * high * row + d->mbx * 8;

		if (m->dc >> (k + 1) & 1) {
			int32_t *v = dc[k], f[8];

			if (d->chroma == 1) {
				f[0] = v[0] + v[1] + v[2] + v[3];
				f[1] = v[0] - v[1] + v[2] - v[3];
				f[2] = v[0] + v[1] - v[2] - v[3];
				f[3] = v[0] - v[1] - v[2] + v[3];
				for (int i = 0; i < 4; i++) {
					ac[k][i][0] = h264_limit(((int64_t)f[i] * d->dq4[qp % 6][0] * 16 * (1 << (qp / 6))) >> 5);
				}
			} else {
				const int q = qp + 3;

				for (int x = 0; x < 2; x++) {
					const int32_t s = x ? -1 : 1, r0 = v[0] + s * v[1], r1 = v[2] + s * v[3], r2 = v[4] + s * v[5], r3 = v[6] + s * v[7];

					f[x] = r0 + r1 + r2 + r3;
					f[2 + x] = r0 + r1 - r2 - r3;
					f[4 + x] = r0 - r1 - r2 + r3;
					f[6 + x] = r0 - r1 + r2 - r3;
				}
				for (int i = 0; i < 8; i++) {
					const int64_t w = (int64_t)f[i] * d->dq4[q % 6][0] * 16;

					ac[k][i][0] = h264_limit(q >= 36 ? w * (1 << (q / 6 - 6)) : (w + (1 << (5 - q / 6))) >> (6 - q / 6));
				}
			}
		}
		for (int i = 0; i < blocks; i++) {
			if (ac[k][i][0] != 0 || (m->chroma[k] >> i & 1)) {
				h264_add4(to + (i >> 1) * 4 * row + (i & 1) * 4, row, ac[k][i], max);
			}
		}
	}
}

/* The luma of the block B8 that has coefficients: read, and into RES (4x4: sixteen a block; 8x8: all) */
static void
h264_luma_read(struct h264_dec *d, int b8, int32_t *res, int cat, int qp)
{
	struct h264_mb *m = d->m;

	if (m->t8) {
		h264_residual(d, 5, res, h264_zigzag8, 64, d->dq8[qp], qp / 6);
		m->luma |= (uint16_t)(0x33 << ((b8 & 1) * 2 + (b8 >> 1) * 8));
		return;
	}
	for (int k = 0; k < 4; k++) {
		const int x = (b8 & 1) * 2 + (k & 1), y = (b8 >> 1) * 2 + (k >> 1);

		if (h264_coded(d, cat, h264_luma_near(d, x - 1, y), h264_luma_near(d, x, y - 1))) {
			m->luma |= (uint16_t)(1 << (y * 4 + x));
			h264_residual(d, cat, res + k * 16, cat == 1 ? h264_zigzag4 + 1 : h264_zigzag4, cat == 1 ? 15 : 16, d->dq4[qp], -1);
		}
	}
}

static bool
h264_qp_delta(struct h264_dec *d)
{
	struct h264_cabac *c = &d->c;
	const int off = 6 * (d->depth - 8), all = 52 + off;
	unsigned ctx = 60 + (d->qp_delta != 0);
	int v = 0;

	while (h264_bin(c, ctx)) {
		ctx = v == 0 ? 62 : 63;
		if (++v > all + 1) {
			return false;
		}
	}
	d->qp_delta = v & 1 ? (v + 1) / 2 : -(v / 2);
	d->qp = (d->qp + off + d->qp_delta + 2 * all) % all - off;
	return true;
}

static bool
h264_pcm(struct h264_dec *d)
{
	struct h264_cabac *c = &d->c;
	struct h264_picture *p = d->cur;
	const int row = d->mbw * 16, high = d->chroma == 1 ? 8 : 16;
	/* (what the engine has read, the nine bits of its window with it, is what the encoder wrote for its end; then whole bytes) */
	const int64_t read = (int64_t)(c->p - c->start) * 8 - c->bits;
	struct h264_bits b = { c->start, (size_t)(c->end - c->start), ((size_t)read + 7) & ~(size_t)7 };

	for (int y = 0; y < 16; y++) {
		for (int x = 0; x < 16; x++) {
			p->plane[0][(d->mby * 16 + y) * row + d->mbx * 16 + x] = (uint16_t)h264_u(&b, (unsigned)d->depth);
		}
	}
	for (int k = 1; k < 3; k++) {
		for (int y = 0; y < high; y++) {
			for (int x = 0; x < 8; x++) {
				p->plane[k][(d->mby * high + y) * (row / 2) + d->mbx * 8 + x] = (uint16_t)h264_u(&b, (unsigned)d->depth);
			}
		}
	}
	if (h264_over(&b)) {
		return false;
	}
	const uint8_t *start = c->start;
	const bool more = h264_cabac_start(c, start + (b.at >> 3), c->end);

	d->m->luma = 0xffff;
	d->m->chroma[0] = d->m->chroma[1] = 0xff;
	d->m->dc = 7;
	d->m->cbp = 0x2f;
	return more;
}

static bool
h264_intra(struct h264_dec *d, int type)
{
	struct h264_mb *m = d->m;
	struct h264_cabac *c = &d->c;
	const int off = 6 * (d->depth - 8), row = d->mbw * 16, mid = 1 << (d->depth - 1), max = (1 << d->depth) - 1;
	uint16_t *to = d->cur->plane[0] + d->mby * 16 * row + d->mbx * 16;
	const bool left = h264_intra_there(d, d->mbx - 1, d->mby), top = h264_intra_there(d, d->mbx, d->mby - 1);
	const bool corner = h264_intra_there(d, d->mbx - 1, d->mby - 1), right = h264_intra_there(d, d->mbx + 1, d->mby - 1);
	int32_t res[4][64];

	for (int l = 0; l < 2; l++) {
		for (int b8 = 0; b8 < 4; b8++) {
			h264_set_ref(d, l, b8, -1);
		}
		h264_set_mv(d, l, 0, 0, 4, 4, (h264_mv){ 0, 0 });
	}
	memset(m->mode, 2, sizeof(m->mode));
	if (type == 25) {
		m->kind = MB_PCM;
		d->qp_delta = 0;
		m->qp = (int8_t)-off;           /* (for its edges: the finest step there is; with more bits the text says 0, no encoder does) */
		return h264_pcm(d);
	}
	m->kind = type == 0 ? MB_NXN : MB_16;
	if (type == 0) {
		if (d->transform8) {
			m->t8 = (uint8_t)h264_bin(c, 399 + (d->left != NULL && d->left->t8) + (d->top != NULL && d->top->t8));
		}
		for (int i = 0; i < 16; i += m->t8 ? 4 : 1) {
			const int x = (i >> 2 & 1) * 2 + (i & 1), y = (i >> 3) * 2 + (i >> 1 & 1);
			int a = 2, b = 2, best, mode;
			/* (a neighbour that is not there, or not to be used, makes both the mean) */
			const bool la = x > 0 || left, tb = y > 0 || top;

			if (la && tb) {
				a = x > 0 ? m->mode[y * 4 + x - 1] : d->left->mode[y * 4 + 3];
				b = y > 0 ? m->mode[(y - 1) * 4 + x] : d->top->mode[12 + x];
			}
			best = a < b ? a : b;
			mode = best;
			if (!h264_bin(c, 68)) {
				mode = h264_bin(c, 69);
				mode |= h264_bin(c, 69) << 1;
				mode |= h264_bin(c, 69) << 2;
				mode += mode >= best;
			}
			m->mode[y * 4 + x] = (uint8_t)mode;
			if (m->t8) {
				m->mode[y * 4 + x + 1] = m->mode[(y + 1) * 4 + x] = m->mode[(y + 1) * 4 + x + 1] = (uint8_t)mode;
			}
		}
	}
	{
		const unsigned inc = (d->left != NULL && d->left->chroma_mode != 0) + (d->top != NULL && d->top->chroma_mode != 0);

		if (h264_bin(c, 64 + inc)) {
			m->chroma_mode = (uint8_t)(!h264_bin(c, 67) ? 1 : !h264_bin(c, 67) ? 2 : 3);
		}
	}
	if (type == 0) {
		goto pattern;
	}
	m->cbp = (uint8_t)((type - 1) / 12 * 15 | ((type - 1) / 4 % 3) << 4);
	goto step;
pattern:
	for (int i = 0; i < 4; i++) {
		const int x = i & 1, y = i >> 1;
		const int a = x ? m->cbp >> (i - 1) & 1 : d->left != NULL ? d->left->cbp >> (i + 1) & 1 : 1;
		const int b = y ? m->cbp >> (i - 2) & 1 : d->top != NULL ? d->top->cbp >> (i + 2) & 1 : 1;

		m->cbp |= (uint8_t)(h264_bin(c, 73 + (unsigned)!a + 2 * (unsigned)!b) << i);
	}
	{
		const int a = d->left != NULL ? d->left->cbp >> 4 : 0, b = d->top != NULL ? d->top->cbp >> 4 : 0;

		if (h264_bin(c, 77 + (a != 0) + 2 * (b != 0))) {
			m->cbp |= (uint8_t)((1 + h264_bin(c, 81 + (a == 2) + 2 * (b == 2))) << 4);
		}
	}
step:
	if (m->cbp != 0 || type != 0) {
		if (!h264_qp_delta(d)) {
			return false;
		}
	} else {
		d->qp_delta = 0;
	}
	m->qp = (int8_t)d->qp;
	memset(res, 0, sizeof(res));
	if (type != 0) {
		int32_t dc[16] = { 0 };
		const int a = d->left == NULL ? -1 : d->left->dc & 1, b = d->top == NULL ? -1 : d->top->dc & 1;

		if (h264_coded(d, 0, a, b)) {
			m->dc |= 1;
			h264_residual(d, 0, dc, h264_zigzag4, 16, NULL, -1);
			h264_luma_dc(dc, d->qp + off);
		}
		for (int b8 = 0; b8 < 4 && m->cbp & 15; b8++) {
			h264_luma_read(d, b8, res[b8], 1, d->qp + off);
		}
		if (!h264_intra16(to, row, (type - 1) & 3, left, top, corner, mid, max)) {
			return false;
		}
		for (int i = 0; i < 16; i++) {
			const int x = (i >> 2 & 1) * 2 + (i & 1), y = (i >> 3) * 2 + (i >> 1 & 1);
			int32_t *r = res[i >> 2] + (i & 3) * 16;

			r[0] = dc[y * 4 + x];
			if (r[0] != 0 || (m->luma >> (y * 4 + x) & 1)) {
				h264_add4(to + y * 4 * row + x * 4, row, r, max);
			}
		}
	} else {
		for (int b8 = 0; b8 < 4; b8++) {
			if (m->cbp >> b8 & 1) {
				h264_luma_read(d, b8, res[b8], 2, d->qp + off);
			}
		}
		for (int i = 0; i < 16; i += m->t8 ? 4 : 1) {
			const int x = (i >> 2 & 1) * 2 + (i & 1), y = (i >> 3) * 2 + (i >> 1 & 1), n = m->t8 ? 2 : 1, mode = m->mode[y * 4 + x];
			const bool l = x > 0 || left, t = y > 0 || top, k = x > 0 && y > 0 ? true : x > 0 ? top : y > 0 ? left : corner;
			const bool r = y == 0 ? x + n < 4 ? top : right : x + n < 4 && h264_order[(y - 1) * 4 + x + n] < i;
			uint16_t *at = to + y * 4 * row + x * 4;
			static const uint8_t needs[9] = { 2, 1, 0, 2, 7, 7, 7, 2, 1 };          /* 1 the left, 2 above, 4 the corner */

			if (((needs[mode] & 1) && !l) || ((needs[mode] & 2) && !t) || ((needs[mode] & 4) && !k)) {
				return false;
			}
			if (m->t8) {
				h264_intra8(at, row, mode, l, t, k, r, mid);
				if (m->cbp >> (i >> 2) & 1) {
					h264_add8(at, row, res[i >> 2], max);
				}
			} else {
				h264_intra4(at, row, mode, l, t, r, mid);
				if (m->luma >> (y * 4 + x) & 1) {
					h264_add4(at, row, res[i >> 2] + (i & 3) * 16, max);
				}
			}
		}
	}
	const int high = d->chroma == 1 ? 8 : 16;

	for (int k = 1; k < 3; k++) {
		if (!h264_intra_chroma(d->cur->plane[k] + d->mby * high * (row / 2) + d->mbx * 8, row / 2, high, m->chroma_mode, left, top, corner, mid, max)) {
			return false;
		}
	}
	h264_chroma_residual(d);
	return true;
}

static int
h264_ref_index(struct h264_dec *d, int l, int b8)
{
	struct h264_cabac *c = &d->c;
	const int bx = d->mbx * 2 + (b8 & 1), by = d->mby * 2 + (b8 >> 1);
	unsigned ctx = 0;
	int ref = 0;

	/* (a block whose motion was derived counts as nought) */
	if (b8 & 1 ? !(d->m->direct >> (b8 - 1) & 1) : d->left != NULL && !(d->left->direct >> (b8 + 1) & 1)) {
		ctx += d->cur->ref[l][by * d->wide8 + bx - 1] > 0;
	}
	if (b8 & 2 ? !(d->m->direct >> (b8 - 2) & 1) : d->top != NULL && !(d->top->direct >> (b8 + 2) & 1)) {
		ctx += 2 * (d->cur->ref[l][(by - 1) * d->wide8 + bx] > 0);
	}
	while (h264_bin(c, 54 + ctx)) {
		if (++ref >= H264_LIST) {
			return -1;
		}
		ctx = (ctx >> 2) + 4;
	}
	return ref < d->count[l] && d->list[l][ref] != NULL ? ref : -1;
}

static int
h264_mvd(struct h264_dec *d, int l, int x4, int y4, int part)
{
	struct h264_cabac *c = &d->c;
	unsigned ctx = part ? 47 : 40;
	int v = 1;
	const int a = x4 > 0 ? d->m->mvd[l][y4 * 4 + x4 - 1][part] : d->left != NULL ? d->left->mvd[l][y4 * 4 + 3][part] : 0;
	const int b = y4 > 0 ? d->m->mvd[l][(y4 - 1) * 4 + x4][part] : d->top != NULL ? d->top->mvd[l][12 + x4][part] : 0;

	if (!h264_bin(c, ctx + (a + b < 3 ? 0 : a + b > 32 ? 2 : 1))) {
		return 0;
	}
	ctx += 3;
	while (v < 9 && h264_bin(c, ctx)) {
		ctx += v < 4;
		v++;
	}
	if (v == 9) {
		int k = 3;

		while (k < 16 && h264_bypass(c)) {
			v += 1 << k++;
		}
		while (k-- > 0) {
			v += h264_bypass(c) << k;
		}
	}
	return h264_bypass(c) ? -v : v;
}

/* a part's vector: what is guessed and what is read on top of it */
static void
h264_read_mv(struct h264_dec *d, int l, int ref, int x4, int y4, int w4, int h4, int shape)
{
	h264_mv v = h264_guess(d, l, ref, x4, y4, w4, shape);
	const int dx = h264_mvd(d, l, x4, y4, 0), dy = h264_mvd(d, l, x4, y4, 1);

	v.x = (int16_t)(v.x + dx);
	v.y = (int16_t)(v.y + dy);
	h264_set_mv(d, l, x4, y4, w4, h4, v);
	for (int y = y4; y < y4 + h4; y++) {
		for (int x = x4; x < x4 + w4; x++) {
			d->m->mvd[l][y * 4 + x][0] = (uint8_t)(h264_abs(dx) > 66 ? 66 : h264_abs(dx));
			d->m->mvd[l][y * 4 + x][1] = (uint8_t)(h264_abs(dy) > 66 ? 66 : h264_abs(dy));
		}
	}
}

static bool
h264_inter(struct h264_dec *d, int type)
{
	/* the lists (1, 2, 3) of the two parts of the B types 1 to 21 */
	static const uint8_t lists[22][2] = { { 0, 0 }, { 1, 0 }, { 2, 0 }, { 3, 0 }, { 1, 1 }, { 1, 1 }, { 2, 2 }, { 2, 2 }, { 1, 2 }, { 1, 2 }, { 2, 1 },
		{ 2, 1 }, { 1, 3 }, { 1, 3 }, { 2, 3 }, { 2, 3 }, { 3, 1 }, { 3, 1 }, { 3, 2 }, { 3, 2 }, { 3, 3 }, { 3, 3 } };
	struct h264_mb *m = d->m;
	struct h264_cabac *c = &d->c;
	const int off = 6 * (d->depth - 8), row = d->mbw * 16, max = (1 << d->depth) - 1;
	uint16_t *to = d->cur->plane[0] + d->mby * 16 * row + d->mbx * 16;
	bool small = false;             /* a part of less than 8x8 */

	m->kind = MB_INTER;
	memset(m->mode, 2, sizeof(m->mode));
	for (int l = 0; l < 2; l++) {
		h264_set_mv(d, l, 0, 0, 4, 4, (h264_mv){ 0, 0 });
		for (int b8 = 0; b8 < 4; b8++) {
			h264_set_ref(d, l, b8, -1);
		}
	}
	if (d->type == 1 && type == 0) {
		m->kind |= MB_DIRECT;
		m->direct = 15;
		if (!h264_direct(d, 15)) {
			return false;
		}
		h264_move_direct(d, 15);
		small = !d->direct8;
	} else if ((d->type == 0 && type == 3) || (d->type == 1 && type == 22)) {
		uint8_t sub[4], use[4], shape[4];
		int ref[2][4];

		for (int b8 = 0; b8 < 4; b8++) {
			if (d->type == 0) {
				sub[b8] = h264_bin(c, 21) ? 0 : !h264_bin(c, 22) ? 1 : h264_bin(c, 23) ? 2 : 3;
				use[b8] = 1;
				shape[b8] = sub[b8];
			} else {
				static const uint8_t what[13][2] = { { 0, 0 }, { 1, 0 }, { 2, 0 }, { 3, 0 }, { 1, 1 }, { 1, 2 }, { 2, 1 }, { 2, 2 }, { 3, 1 }, { 3, 2 },
					{ 1, 3 }, { 2, 3 }, { 3, 3 } };
				int t = 0;

				if (h264_bin(c, 36)) {
					if (!h264_bin(c, 37)) {
						t = 1 + h264_bin(c, 39);
					} else {
						t = 3;
						if (h264_bin(c, 38)) {
							if (h264_bin(c, 39)) {
								t = 11 + h264_bin(c, 39);
								goto known;
							}
							t += 4;
						}
						t += 2 * h264_bin(c, 39);
						t += h264_bin(c, 39);
					}
				}
known:
				sub[b8] = (uint8_t)t;
				use[b8] = what[t][0];
				shape[b8] = what[t][1];
				if (t == 0) {
					m->direct |= (uint8_t)(1 << b8);
				}
			}
			small = small || (use[b8] ? shape[b8] != 0 : !d->direct8);
		}
		if (m->direct && !h264_direct(d, m->direct)) {
			return false;
		}
		for (int l = 0; l < 2; l++) {
			for (int b8 = 0; b8 < 4; b8++) {
				ref[l][b8] = -1;
				if (use[b8] >> l & 1) {
					ref[l][b8] = d->count[l] > 1 ? h264_ref_index(d, l, b8) : d->list[l][0] != NULL ? 0 : -1;
					if (ref[l][b8] < 0) {
						return false;
					}
				}
				if (use[b8]) {
					h264_set_ref(d, l, b8, ref[l][b8]);
				}
			}
		}
		for (int l = 0; l < 2; l++) {
			for (int b8 = 0; b8 < 4; b8++) {
				const int x = (b8 & 1) * 2, y = (b8 >> 1) * 2, w = shape[b8] & 2 ? 1 : 2, h = shape[b8] & 1 ? 1 : 2;

				if (!(use[b8] >> l & 1)) {
					continue;
				}
				for (int yy = y; yy < y + 2; yy += h) {
					for (int xx = x; xx < x + 2; xx += w) {
						h264_read_mv(d, l, ref[l][b8], xx, yy, w, h, 0);
					}
				}
			}
		}
		for (int b8 = 0; b8 < 4; b8++) {
			const int x = (b8 & 1) * 2, y = (b8 >> 1) * 2, w = shape[b8] & 2 ? 1 : 2, h = shape[b8] & 1 ? 1 : 2;

			if (!use[b8]) {
				h264_move_direct(d, 1u << b8);
				continue;
			}
			for (int yy = y; yy < y + 2; yy += h) {
				for (int xx = x; xx < x + 2; xx += w) {
					h264_move(d, xx, yy, w * 4, h * 4);
				}
			}
		}
	} else {
		const bool wide = d->type == 0 ? type == 1 : type >= 4 && !(type & 1), tall = d->type == 0 ? type == 2 : type >= 4 && (type & 1);
		const int parts = wide || tall ? 2 : 1;
		int ref[2][2];

		for (int l = 0; l < 2; l++) {
			for (int p = 0; p < parts; p++) {
				const int use = d->type == 0 ? 1 : lists[type][p], first = p == 0 ? 0 : wide ? 2 : 1;

				ref[l][p] = -1;
				if (use >> l & 1) {
					ref[l][p] = d->count[l] > 1 ? h264_ref_index(d, l, first) : d->list[l][0] != NULL ? 0 : -1;
					if (ref[l][p] < 0) {
						return false;
					}
				}
				for (int b8 = 0; b8 < 4; b8++) {
					if (parts == 1 || (wide ? b8 >> 1 : b8 & 1) == p) {
						h264_set_ref(d, l, b8, ref[l][p]);
					}
				}
			}
		}
		for (int l = 0; l < 2; l++) {
			for (int p = 0; p < parts; p++) {
				if (ref[l][p] >= 0) {
					h264_read_mv(d, l, ref[l][p], tall && p ? 2 : 0, wide && p ? 2 : 0, tall ? 2 : 4, wide ? 2 : 4, wide ? 1 + p : tall ? 3 + p : 0);
				}
			}
		}
		m->whole = parts == 1;
		for (int p = 0; p < parts; p++) {
			h264_move(d, tall && p ? 2 : 0, wide && p ? 2 : 0, tall ? 8 : 16, wide ? 8 : 16);
		}
	}
	for (int i = 0; i < 4; i++) {
		const int x = i & 1, y = i >> 1;
		const int a = x ? m->cbp >> (i - 1) & 1 : d->left != NULL ? d->left->cbp >> (i + 1) & 1 : 1;
		const int b = y ? m->cbp >> (i - 2) & 1 : d->top != NULL ? d->top->cbp >> (i + 2) & 1 : 1;

		m->cbp |= (uint8_t)(h264_bin(c, 73 + (unsigned)!a + 2 * (unsigned)!b) << i);
	}
	{
		const int a = d->left != NULL ? d->left->cbp >> 4 : 0, b = d->top != NULL ? d->top->cbp >> 4 : 0;

		if (h264_bin(c, 77 + (a != 0) + 2 * (b != 0))) {
			m->cbp |= (uint8_t)((1 + h264_bin(c, 81 + (a == 2) + 2 * (b == 2))) << 4);
		}
	}
	if ((m->cbp & 15) && d->transform8 && !small) {
		m->t8 = (uint8_t)h264_bin(c, 399 + (d->left != NULL && d->left->t8) + (d->top != NULL && d->top->t8));
	}
	if (m->cbp == 0) {
		d->qp_delta = 0;
		m->qp = (int8_t)d->qp;
		return true;
	}
	if (!h264_qp_delta(d)) {
		return false;
	}
	m->qp = (int8_t)d->qp;
	for (int b8 = 0; b8 < 4; b8++) {
		int32_t res[64] = { 0 };
		uint16_t *at = to + (b8 >> 1) * 8 * row + (b8 & 1) * 8;

		if (!(m->cbp >> b8 & 1)) {
			continue;
		}
		h264_luma_read(d, b8, res, 2, d->qp + off);
		if (m->t8) {
			h264_add8(at, row, res, max);
			continue;
		}
		for (int k = 0; k < 4; k++) {
			const int x = (b8 & 1) * 2 + (k & 1), y = (b8 >> 1) * 2 + (k >> 1);

			if (m->luma >> (y * 4 + x) & 1) {
				h264_add4(at + (k >> 1) * 4 * row + (k & 1) * 4, row, res + k * 16, max);
			}
		}
	}
	h264_chroma_residual(d);
	return true;
}

static bool
h264_skipped(struct h264_dec *d)
{
	struct h264_mb *m = d->m;

	m->kind = MB_SKIP | MB_INTER;
	m->qp = (int8_t)d->qp;
	d->qp_delta = 0;
	memset(m->mode, 2, sizeof(m->mode));
	if (d->type == 1) {
		m->kind |= MB_DIRECT;
		m->direct = 15;
		if (!h264_direct(d, 15)) {
			return false;
		}
		h264_move_direct(d, 15);
		return true;
	}
	if (d->list[0][0] == NULL) {
		return false;
	}
	const struct h264_near a = h264_near(d, 0, -1, 0, 0), b = h264_near(d, 0, 0, -1, 0);
	h264_mv v = { 0, 0 };

	if (a.ref != -2 && b.ref != -2 && !(a.ref == 0 && a.v.x == 0 && a.v.y == 0) && !(b.ref == 0 && b.v.x == 0 && b.v.y == 0)) {
		v = h264_guess(d, 0, 0, 0, 0, 4, 0);
	}
	for (int b8 = 0; b8 < 4; b8++) {
		h264_set_ref(d, 0, b8, 0);
		h264_set_ref(d, 1, b8, -1);
	}
	h264_set_mv(d, 0, 0, 0, 4, 4, v);
	h264_set_mv(d, 1, 0, 0, 4, 4, (h264_mv){ 0, 0 });
	m->whole = 1;
	h264_move(d, 0, 0, 16, 16);
	return true;
}

/*
 * The edges follow the decoding one row of macroblocks behind: what a row predicts from (inside the picture) is the row above as
 * it was before its edges were smoothed, and both are still in the processor's cache.
 */
static void h264_filter_mb(struct h264_dec *, struct h264_picture *, int, int);

static void
h264_filter_rows(struct h264_dec *d, int rows)
{
	for (; d->filtered < rows; d->filtered++) {
		for (int x = 0; x < d->mbw; x++) {
			h264_filter_mb(d, d->cur, x, d->filtered);
		}
	}
}

/* ROWS of them may be done now (all: they are when this returns); -1: only what was asked before, to its end */
static void
h264_filter_to(struct h264_dec *d, int rows)
{
	if (d->rows != NULL) {
		d->rows(d->rows_of, rows);
	} else {
		h264_filter_rows(d, rows);
	}
}

/* ---------------------------------------------------------------- the slice */

static bool
h264_slice_data(struct h264_dec *d, int first)
{
	struct h264_cabac *c = &d->c;
	const int all = d->mbw * d->mbh;

	for (int addr = first; addr < all; addr++) {
		struct h264_mb *m = &d->mb[addr];
		bool good;

		d->addr = addr;
		d->mbx = addr % d->mbw;
		d->mby = addr / d->mbw;
		if (m->slice != 0xffff) {
			return false;                   /* decoded already */
		}
		d->left = h264_there(d, d->mbx - 1, d->mby) ? m - 1 : NULL;
		d->top = h264_there(d, d->mbx, d->mby - 1) ? m - d->mbw : NULL;
		memset(m, 0, sizeof(*m));
		m->slice = d->slice_no;
		m->filter = (int8_t)d->filter;
		m->alpha = (int8_t)d->alpha;
		m->beta = (int8_t)d->beta;
		d->m = m;
		if (d->type != 2) {
			const unsigned inc = (d->left != NULL && !(d->left->kind & MB_SKIP)) + (d->top != NULL && !(d->top->kind & MB_SKIP));

			if (h264_bin(c, (d->type == 0 ? 11 : 24) + inc)) {
				if (!h264_skipped(d)) {
					return false;
				}
				goto next;
			}
		}
		if (d->type == 2) {
			good = h264_intra(d, h264_intra_type(d, 3, true));
		} else if (d->type == 0) {
			if (h264_bin(c, 14)) {
				good = h264_intra(d, h264_intra_type(d, 17, false));
			} else {
				good = h264_inter(d, h264_bin(c, 15) ? 2 - h264_bin(c, 17) : 3 * h264_bin(c, 16));
			}
		} else {
			const unsigned inc = (d->left != NULL && !(d->left->kind & MB_DIRECT)) + (d->top != NULL && !(d->top->kind & MB_DIRECT));
			int t = 0;

			if (h264_bin(c, 27 + inc)) {
				if (!h264_bin(c, 30)) {
					t = 1 + h264_bin(c, 32);
				} else {
					int bits = h264_bin(c, 31) << 3;

					bits |= h264_bin(c, 32) << 2;
					bits |= h264_bin(c, 32) << 1;
					bits |= h264_bin(c, 32);
					if (bits < 8) {
						t = bits + 3;
					} else if (bits == 13) {
						t = -1;
					} else if (bits == 14) {
						t = 11;
					} else if (bits == 15) {
						t = 22;
					} else {
						bits = bits << 1 | h264_bin(c, 32);
						t = bits - 4;
					}
				}
			}
			good = t < 0 ? h264_intra(d, h264_intra_type(d, 32, false)) : h264_inter(d, t);
		}
		if (!good) {
			return false;
		}
next:
		d->decoded++;
		if (h264_starved(c)) {
			return false;
		}
		if (d->mbx == d->mbw - 1 && (int)d->decoded == addr + 1) {
			h264_filter_to(d, d->mby);
		}
		if (h264_terminate(c)) {
			return true;
		}
	}
	return false;                           /* the picture is full and the slice goes on */
}

static bool
h264_weights(struct h264_dec *d, struct h264_bits *b)
{
	d->logwd[0] = (int)h264_ue(b);
	d->logwd[1] = (int)h264_ue(b);
	if (d->logwd[0] > 7 || d->logwd[1] > 7) {
		return false;
	}
	for (int l = 0; l < (d->type == 1 ? 2 : 1); l++) {
		for (int i = 0; i < d->count[l]; i++) {
			for (int k = 0; k < 3; k++) {
				d->weight[l][i][k][0] = (int16_t)(1 << d->logwd[k > 0]);
				d->weight[l][i][k][1] = 0;
			}
			for (int k = 0; k < 2; k++) {
				if (!h264_u(b, 1)) {
					continue;
				}
				for (int j = k; j < 1 + 2 * k; j++) {
					const int w = h264_se(b), o = h264_se(b);

					if (w < -128 || w > 127 || o < -128 || o > 127) {
						return false;
					}
					d->weight[l][i][j][0] = (int16_t)w;
					d->weight[l][i][j][1] = (int16_t)(o * (1 << (d->depth - 8)));
				}
			}
		}
	}
	return !h264_over(b);
}

static void
h264_implicit(struct h264_dec *d)
{
	for (int i = 0; i < d->count[0]; i++) {
		for (int j = 0; j < d->count[1]; j++) {
			const struct h264_picture *a = d->list[0][i], *b = d->list[1][j];
			int w = 32;

			if (a != NULL && b != NULL && !a->is_long && !b->is_long && a->poc != b->poc) {
				const int far = b->poc - a->poc, td = far < -128 ? -128 : far > 127 ? 127 : far;
				const int near = d->cur->poc - a->poc, tb = near < -128 ? -128 : near > 127 ? 127 : near;
				const int tx = (16384 + h264_abs(td / 2)) / td;
				int s = (tb * tx + 32) >> 6;

				s = s < -1024 ? -1024 : s > 1023 ? 1023 : s;
				if (s >> 2 >= -64 && s >> 2 <= 128) {
					w = s >> 2;
				}
			}
			d->implicit[i][j] = (int16_t)w;
		}
	}
}

/* One slice. false: it could not be read whole. */
static bool
h264_slice(struct h264_dec *d, const uint8_t *nal, size_t bytes)
{
	const size_t n = h264_unescape(d, nal, bytes);
	struct h264_bits b = { d->rbsp, n, 8 };
	const uint32_t first = h264_ue(&b), type = h264_ue(&b);
	int poc_lsb = 0, poc_delta = 0;

	d->nal_ref = nal[0] >> 5 & 3;
	d->nal_type = nal[0] & 31;
	if (type > 9 || (type % 5) > 2 || h264_ue(&b) != 0 || first >= (uint32_t)(d->mbw * d->mbh) || (first == 0) == d->begun) {
		return false;
	}
	d->type = (int)(type % 5);
	d->frame_num = (int)h264_u(&b, (unsigned)d->log2_frame_num);
	if (d->nal_type == 5) {
		h264_ue(&b);
	}
	if (d->poc_type == 0) {
		poc_lsb = (int)h264_u(&b, (unsigned)d->log2_poc_lsb);
		poc_delta = d->poc_in_frame ? h264_se(&b) : 0;
	}
	if (first == 0) {
		struct h264_picture *c;
		int poc;

		if (d->nal_type == 5) {
			h264_forget_all(d);
			d->prev_poc_msb = d->prev_poc_lsb = d->prev_frame_num = d->prev_offset = 0;
			d->prev_mmco5 = false;
			if (d->frame_num != 0) {
				return false;
			}
		}
		if (d->poc_type == 0) {
			int msb = d->prev_poc_msb;
			const int before = d->prev_poc_lsb;

			if (poc_lsb < before && before - poc_lsb >= d->max_poc_lsb / 2) {
				msb += d->max_poc_lsb;
			} else if (poc_lsb > before && poc_lsb - before > d->max_poc_lsb / 2) {
				msb -= d->max_poc_lsb;
			}
			poc = msb + poc_lsb + (poc_delta < 0 ? poc_delta : 0);
			d->top_over = poc_delta < 0 ? -poc_delta : 0;
			if (d->nal_ref != 0) {
				d->prev_poc_msb = msb;
				d->prev_poc_lsb = poc_lsb;
			}
		} else {
			int offset = d->prev_offset;

			offset += d->nal_type != 5 && d->prev_frame_num > d->frame_num ? d->max_frame_num : 0;
			poc = d->nal_type == 5 ? 0 : 2 * (offset + d->frame_num) - (d->nal_ref == 0);
			d->prev_offset = offset;
		}
		d->prev_mmco5 = false;
		c = h264_take(d);
		if (c == NULL) {
			return false;
		}
		c->poc = poc;
		c->frame_num = d->frame_num;
		d->cur = c;
		d->begun = true;
		d->slices = d->decoded = 0;
		d->filtered = 0;
		for (int i = 0; i < d->mbw * d->mbh; i++) {
			d->mb[i].slice = 0xffff;
		}
	}
	d->slice_no = (uint16_t)d->slices++;
	if (d->slice_no == 0xffff) {
		return false;
	}
	d->spatial = d->type == 1 ? (int)h264_u(&b, 1) : 0;
	d->count[0] = d->type == 2 ? 0 : d->active[0];
	d->count[1] = d->type == 1 ? d->active[1] : 0;
	if (d->type != 2) {
		if (h264_u(&b, 1)) {
			d->count[0] = (int)h264_ue(&b) + 1;
			if (d->type == 1) {
				d->count[1] = (int)h264_ue(&b) + 1;
			}
		}
		if (d->count[0] < 1 || d->count[0] > H264_LIST || d->count[1] < 0 || d->count[1] > H264_LIST) {
			return false;
		}
		h264_first_lists(d);
		if (!h264_change_list(d, &b, 0) || (d->type == 1 && !h264_change_list(d, &b, 1))) {
			return false;
		}
		if ((d->type == 0 && d->weighted) || (d->type == 1 && d->bipred == 1)) {
			if (!h264_weights(d, &b)) {
				return false;
			}
		} else if (d->type == 1 && d->bipred == 2) {
			h264_implicit(d);
		}
	}
	d->adaptive = d->mmcos = d->idr_long = 0;
	if (d->nal_ref != 0) {
		if (d->nal_type == 5) {
			h264_u(&b, 1);
			d->idr_long = (int)h264_u(&b, 1);
		} else if ((d->adaptive = (int)h264_u(&b, 1))) {
			for (;;) {
				const int op = (int)h264_ue(&b);

				if (op == 0) {
					break;
				}
				if (op > 6 || d->mmcos >= 64 || h264_over(&b)) {
					return false;
				}
				d->mmco[d->mmcos].op = op;
				d->mmco[d->mmcos].a = op == 5 ? 0 : (int)h264_ue(&b);
				d->mmco[d->mmcos].b = op == 3 ? (int)h264_ue(&b) : 0;
				d->mmcos++;
			}
		}
	}
	d->cabac_init = d->type == 2 ? 0 : (int)h264_ue(&b) + 1;
	d->qp = d->init_qp + h264_se(&b);
	d->filter = d->alpha = d->beta = 0;
	if (d->deblock_here) {
		d->filter = (int)h264_ue(&b);
		if (d->filter != 1) {
			d->alpha = 2 * h264_se(&b);
			d->beta = 2 * h264_se(&b);
		}
	}
	if (h264_over(&b) || d->cabac_init > 3 || d->filter > 2 || d->qp > 51 || d->qp < -6 * (d->depth - 8) || d->alpha < -12 || d->alpha > 12 ||
	    d->beta < -12 || d->beta > 12) {
		return false;
	}
	for (int i = 0; i < 460; i++) {
		const int8_t *s = h264_context_start[i][d->cabac_init];
		int p = ((s[0] * (d->qp < 0 ? 0 : d->qp)) >> 4) + s[1];

		p = p < 1 ? 1 : p > 126 ? 126 : p;
		d->c.state[i] = (uint8_t)(p <= 63 ? (63 - p) << 1 : (p - 64) << 1 | 1);
	}
	d->qp_delta = 0;
	return h264_cabac_start(&d->c, d->rbsp + ((b.at + 7) >> 3), d->rbsp + n) && h264_slice_data(d, (int)first);
}

/* ---------------------------------------------------------------- the edges */

H264_INLINE bool
h264_far(h264_mv a, h264_mv b)
{
	return h264_abs(a.x - b.x) >= 4 || h264_abs(a.y - b.y) >= 4;
}

/* do the 4x4 blocks P and Q (their 8x8 blocks P8, Q8) move apart? */
H264_INLINE int
h264_apart(const struct h264_picture *c, int p, int q, int p8, int q8)
{
	const uint32_t p0 = c->refid[0][p8], p1 = c->refid[1][p8], q0 = c->refid[0][q8], q1 = c->refid[1][q8];

	if (!((p0 == q0 && p1 == q1) || (p0 == q1 && p1 == q0))) {
		return 1;
	}
	const bool same = h264_far(c->mv[0][p], c->mv[0][q]) || h264_far(c->mv[1][p], c->mv[1][q]);
	const bool cross = h264_far(c->mv[0][p], c->mv[1][q]) || h264_far(c->mv[1][p], c->mv[0][q]);

	return p0 != p1 ? p0 == q0 ? same : cross : same && cross;
}

/* Four samples' edge (luma; chroma TWO or FOUR): S steps across it, T along it */
H264_INLINE void
h264_edge_luma(uint16_t *s, ptrdiff_t a, ptrdiff_t t, int strength, int alpha, int beta, int tc0, int max)
{
	for (int i = 0; i < 4; i++, s += t) {
		const int p0 = s[-a], p1 = s[-2 * a], q0 = s[0], q1 = s[a];

		if (h264_abs(p0 - q0) >= alpha || h264_abs(p1 - p0) >= beta || h264_abs(q1 - q0) >= beta) {
			continue;
		}
		const int p2 = s[-3 * a], q2 = s[2 * a];
		const bool ap = h264_abs(p2 - p0) < beta, aq = h264_abs(q2 - q0) < beta;

		if (strength < 4) {
			const int tc = tc0 + ap + aq, v = ((q0 - p0) * 4 + (p1 - q1) + 4) >> 3, e = v < -tc ? -tc : v > tc ? tc : v;

			if (ap) {
				const int w = (p2 + ((p0 + q0 + 1) >> 1) - 2 * p1) >> 1;

				s[-2 * a] = (uint16_t)(p1 + (w < -tc0 ? -tc0 : w > tc0 ? tc0 : w));
			}
			if (aq) {
				const int w = (q2 + ((p0 + q0 + 1) >> 1) - 2 * q1) >> 1;

				s[a] = (uint16_t)(q1 + (w < -tc0 ? -tc0 : w > tc0 ? tc0 : w));
			}
			s[-a] = h264_clip(p0 + e, max);
			s[0] = h264_clip(q0 - e, max);
			continue;
		}
		const bool strong = h264_abs(p0 - q0) < (alpha >> 2) + 2;

		if (ap && strong) {
			const int p3 = s[-4 * a];

			s[-a] = (uint16_t)((p2 + 2 * p1 + 2 * p0 + 2 * q0 + q1 + 4) >> 3);
			s[-2 * a] = (uint16_t)((p2 + p1 + p0 + q0 + 2) >> 2);
			s[-3 * a] = (uint16_t)((2 * p3 + 3 * p2 + p1 + p0 + q0 + 4) >> 3);
		} else {
			s[-a] = (uint16_t)((2 * p1 + p0 + q1 + 2) >> 2);
		}
		if (aq && strong) {
			const int q3 = s[3 * a];

			s[0] = (uint16_t)((p1 + 2 * p0 + 2 * q0 + 2 * q1 + q2 + 4) >> 3);
			s[a] = (uint16_t)((p0 + q0 + q1 + q2 + 2) >> 2);
			s[2 * a] = (uint16_t)((2 * q3 + 3 * q2 + q1 + q0 + p0 + 4) >> 3);
		} else {
			s[0] = (uint16_t)((2 * q1 + q0 + p1 + 2) >> 2);
		}
	}
}

H264_INLINE void
h264_edge_chroma(uint16_t *s, ptrdiff_t a, ptrdiff_t t, int n, int strength, int alpha, int beta, int tc0, int max)
{
	for (int i = 0; i < n; i++, s += t) {
		const int p0 = s[-a], p1 = s[-2 * a], q0 = s[0], q1 = s[a];

		if (h264_abs(p0 - q0) >= alpha || h264_abs(p1 - p0) >= beta || h264_abs(q1 - q0) >= beta) {
			continue;
		}
		if (strength < 4) {
			const int tc = tc0 + 1, v = ((q0 - p0) * 4 + (p1 - q1) + 4) >> 3, e = v < -tc ? -tc : v > tc ? tc : v;

			s[-a] = h264_clip(p0 + e, max);
			s[0] = h264_clip(q0 - e, max);
		} else {
			s[-a] = (uint16_t)((2 * p1 + p0 + q1 + 2) >> 2);
			s[0] = (uint16_t)((2 * q1 + q0 + p1 + 2) >> 2);
		}
	}
}

static void
h264_filter_mb(struct h264_dec *d, struct h264_picture *c, int mbx, int mby)
{
	const struct h264_mb *q = &d->mb[mby * d->mbw + mbx];
	const int row = d->mbw * 16, crow = row / 2, up = d->depth - 8, max = (1 << d->depth) - 1, high = d->chroma == 1 ? 8 : 16;
	uint16_t *y = c->plane[0] + mby * 16 * row + mbx * 16;

	if (q->filter == 1) {
		return;
	}
	for (int dir = 0; dir < 2; dir++) {             /* 0: the upright edges */
		for (int e = 0; e < 4; e++) {
			const struct h264_mb *p = e > 0 ? q : dir == 0 ? (mbx > 0 ? q - 1 : NULL) : (mby > 0 ? q - d->mbw : NULL);
			int s[4], any = 0;

			if (p == NULL || (e == 0 && q->filter == 2 && p->slice != q->slice)) {
				continue;
			}
			/* (colours have no 8x8 transform: 4:2:2 has an edge there even when the luma has none) */
			const bool luma = !(q->t8 && (e & 1)), colour = dir == 0 || d->chroma == 1 ? !(e & 1) : true;

			if ((!luma && !colour) || (e > 0 && q->whole && q->luma == 0)) {
				continue;
			}
			const bool one = p->whole && q->whole;

			for (int i = 0; i < 4; i++) {
				const int qx = dir == 0 ? e : i, qy = dir == 0 ? i : e, qb = qy * 4 + qx;
				const int pb = e > 0 ? (dir == 0 ? qb - 1 : qb - 4) : dir == 0 ? qb + 3 : qb + 12;

				if ((p->kind | q->kind) & MB_INTRA) {
					s[i] = e == 0 ? 4 : 3;
				} else if ((q->luma >> qb & 1) || (p->luma >> pb & 1)) {
					s[i] = 2;
				} else if (e > 0 && one) {
					s[i] = 0;
				} else if (one && i > 0 && s[i - 1] < 2) {
					s[i] = s[i - 1];
				} else {
					const int x4 = mbx * 4 + qx, y4 = mby * 4 + qy, px = x4 - (dir == 0), py = y4 - (dir == 1);

					s[i] = h264_apart(c, py * d->wide4 + px, y4 * d->wide4 + x4, (py >> 1) * d->wide8 + (px >> 1),
					    (y4 >> 1) * d->wide8 + (x4 >> 1));
				}
				any |= s[i];
			}
			if (!any) {
				continue;
			}
			if (luma) {
				const int mean = (p->qp + q->qp + 1) >> 1, ia = mean + q->alpha, ib = mean + q->beta;
				const int a = h264_alpha[ia < 0 ? 0 : ia > 51 ? 51 : ia] << up, b = h264_beta[ib < 0 ? 0 : ib > 51 ? 51 : ib] << up;
				const int8_t *tc = h264_tc0[ia < 0 ? 0 : ia > 51 ? 51 : ia];

				for (int i = 0; i < 4 && a != 0 && b != 0; i++) {
					if (s[i] == 0) {
						continue;
					}
					if (dir == 0) {
						h264_edge_luma(y + i * 4 * row + e * 4, 1, row, s[i], a, b, s[i] < 4 ? tc[s[i]] * (1 << up) : 0, max);
					} else {
						h264_edge_luma(y + e * 4 * row + i * 4, row, 1, s[i], a, b, s[i] < 4 ? tc[s[i]] * (1 << up) : 0, max);
					}
				}
			}
			for (int k = 0; k < 2 && colour; k++) {
				const int mean = (h264_chroma_step(d, k, p->qp) + h264_chroma_step(d, k, q->qp) + 1) >> 1, ia = mean + q->alpha, ib = mean + q->beta;
				const int a = h264_alpha[ia < 0 ? 0 : ia > 51 ? 51 : ia] << up, b = h264_beta[ib < 0 ? 0 : ib > 51 ? 51 : ib] << up;
				const int8_t *tc = h264_tc0[ia < 0 ? 0 : ia > 51 ? 51 : ia];
				uint16_t *u = c->plane[k + 1] + mby * high * crow + mbx * 8;

				for (int i = 0; i < 4 && a != 0 && b != 0; i++) {
					const int t = s[i] < 4 ? tc[s[i]] * (1 << up) : 0;

					if (s[i] == 0) {
						continue;
					}
					if (dir == 0) {
						h264_edge_chroma(u + i * (high / 4) * crow + e * 2, 1, crow, high / 4, s[i], a, b, t, max);
					} else {
						h264_edge_chroma(u + (d->chroma == 1 ? e * 2 : e * 4) * crow + i * 2, crow, 1, 2, s[i], a, b, t, max);
					}
				}
			}
		}
	}
}

/* ---------------------------------------------------------------- a whole picture */

/* The NAL units of one picture. How it went: 1 there is a picture (h264_shown), 0 there is none to show. */
static int
h264_finish(struct h264_dec *d)
{
	struct h264_picture *c = d->cur;

	if (!d->begun) {
		return 0;
	}
	d->begun = false;
	if (d->decoded != (unsigned)(d->mbw * d->mbh)) {
		d->damaged = true;
	}
	h264_filter_to(d, d->damaged ? -1 : d->mbh);
	if (d->damaged) {
		h264_drop(c);
		d->cur = NULL;
		d->waiting = true;
		d->damaged = false;
		return 0;
	}
	d->prev_frame_num = d->frame_num;
	if (d->nal_ref != 0) {
		h264_mark(d);
		if (d->prev_mmco5) {
			d->prev_poc_msb = d->prev_frame_num = d->prev_offset = 0;
			d->prev_poc_lsb = d->top_over;
		}
		c->reference = true;
	}
	return 1;
}

/* the picture that is done was looked at: its memory is free unless others lean on it */
static void
h264_release(struct h264_dec *d)
{
	if (d->cur != NULL && !d->cur->reference) {
		h264_drop(d->cur);
	}
	d->cur = NULL;
}

/*
 * One picture's NAL units, each after LENGTH bytes of its size (a film's own form). 1: it is in d->cur, to be copied out and
 * let go with h264_release(); 0: nothing to show (it is damaged, or leans on one that is: until the next IDR picture).
 */
static int
h264_decode(struct h264_dec *d, const uint8_t *p, size_t bytes, int length)
{
	size_t at = 0;

	d->begun = d->damaged = false;
	while (at + (size_t)length <= bytes) {
		size_t n = 0;

		for (int i = 0; i < length; i++) {
			n = n << 8 | p[at + (size_t)i];
		}
		at += (size_t)length;
		if (n > bytes - at) {
			d->damaged = true;
			break;
		}
		if (n > 1 && ((p[at] & 31) == 1 || (p[at] & 31) == 5)) {
			if ((p[at] & 31) == 5) {
				d->waiting = false;
			}
			if (d->waiting) {
				return 0;
			}
			if (!d->damaged && !h264_slice(d, p + at, n)) {
				d->damaged = true;
			}
		}
		at += n;
	}
	if (d->damaged && !d->begun) {
		d->waiting = true;
		return 0;
	}
	return h264_finish(d);
}

/*
 * The picture as eight bits and 4:2:0, luma and then both colours together: what everything on the phone shows films from. The
 * bits left out are spread over a square of two (a slope of ten bits has no steps); a colour of 4:2:2 is the mean of two rows.
 * Its rows FIRST to LAST, both even (or the last one's end).
 */
static void
h264_nv12_rows(const struct h264_dec *d, uint8_t *y, size_t yrow, uint8_t *uv, size_t uvrow, int first, int last)
{
	const struct h264_picture *c = d->cur;
	const int row = d->mbw * 16, crow = row / 2, n = d->depth - 8, tall = d->chroma == 2;

	for (int j = first; j < last; j++) {
		const uint16_t *s = c->plane[0] + (j + d->crop[2]) * row + d->crop[0];
		const int e0 = n == 0 ? 0 : n == 1 ? j & 1 : (j & 1 ? 3 : 0), e1 = n == 0 ? 0 : n == 1 ? !(j & 1) : (j & 1 ? 1 : 2);
		uint8_t *to = y + (size_t)j * yrow;

		for (int i = 0; i < d->width / 2; i++) {
			const int a = (s[2 * i] + e0) >> n, b = (s[2 * i + 1] + e1) >> n;

			to[2 * i] = (uint8_t)(a > 255 ? 255 : a);
			to[2 * i + 1] = (uint8_t)(b > 255 ? 255 : b);
		}
	}
	for (int j = first / 2; j < last / 2; j++) {
		const int at = tall ? j * 2 + d->crop[2] : j + d->crop[2] / 2, down = tall ? crow : 0;
		const uint16_t *u = c->plane[1] + at * crow + d->crop[0] / 2, *v = c->plane[2] + at * crow + d->crop[0] / 2;
		uint8_t *to = uv + (size_t)j * uvrow;

		for (int i = 0; i < d->width / 2; i++) {
			const int a = (u[i] + u[i + down] + (1 << n)) >> (n + 1), b = (v[i] + v[i + down] + (1 << n)) >> (n + 1);

			to[2 * i] = (uint8_t)(a > 255 ? 255 : a);
			to[2 * i + 1] = (uint8_t)(b > 255 ? 255 : b);
		}
	}
}

static void
h264_to_nv12(const struct h264_dec *d, uint8_t *y, size_t yrow, uint8_t *uv, size_t uvrow)
{
	h264_nv12_rows(d, y, yrow, uv, uvrow, 0, d->height);
}
