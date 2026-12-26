/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * Streams of H.264 out of nothing, for tests/test_h264.py. The decoder itself (a copy of userspace/b2l_h264.h with its names
 * begun by g264_, and with this file's engine in place of CABAC's reader) asks for one element after the other; each is
 * answered at random, about as often as its context says, and written with the standard's encoder. What the decoder does not
 * accept is taken back and asked again. So a stream has everything the syntax allows, and no picture anybody drew.
 *
 * Five things are left out because the decoder it was compared with takes them for others than the standard does: P and B slices
 * in one picture (it looks at one list only when they smooth the edge between them), slices with other lists in a picture that
 * temporal direct looks back at (it keeps the last one's), B pictures after one that begins the count of pictures again (it does not give that one its new
 * place), numbers of long kept pictures with a gap before them (past the count of them it finds none), and coefficients and
 * vectors larger than any encoder may write.
 */

/* ---------------------------------------------------------------- numbers */
static uint64_t gen_seed;
static uint32_t
rnd(uint32_t n)
{
	gen_seed ^= gen_seed << 13;
	gen_seed ^= gen_seed >> 7;
	gen_seed ^= gen_seed << 17;
	return (uint32_t)((gen_seed * 0x9e3779b97f4a7c15ull) >> 32) % n;
}

/* ---------------------------------------------------------------- the writer of bits, and CABAC's encoder (9.3.4) */
#define GEN_ROOM (4 << 20)
static uint8_t gen_out[GEN_ROOM];
static struct gen_enc { size_t bits; uint32_t low, range, outstanding; int first; } gen_e;

static void
gen_bit(unsigned b)
{
	const size_t at = gen_e.bits++ >> 3;
	const unsigned s = 7 - ((gen_e.bits - 1) & 7);

	gen_out[at] = (uint8_t)((gen_out[at] & (0xff00u >> (7 - s))) | b << s);
}
static void gen_u(uint32_t v, unsigned n) { while (n-- > 0) { gen_bit(v >> n & 1); } }
static void
gen_ue(uint32_t v)
{
	const unsigned n = 31 - (unsigned)__builtin_clz(v + 1);

	gen_u(0, n);
	gen_u(v + 1, n + 1);
}
static void gen_se(int v) { gen_ue(v > 0 ? (uint32_t)v * 2 - 1 : (uint32_t)-v * 2); }
static void
gen_put(unsigned b)
{
	if (gen_e.first) {
		gen_e.first = 0;
	} else {
		gen_bit(b);
	}
	for (; gen_e.outstanding > 0; gen_e.outstanding--) {
		gen_bit(!b);
	}
}
static void
gen_renorm(void)
{
	while (gen_e.range < 256) {
		if (gen_e.low < 256) {
			gen_put(0);
		} else if (gen_e.low >= 512) {
			gen_e.low -= 512;
			gen_put(1);
		} else {
			gen_e.low -= 256;
			gen_e.outstanding++;
		}
		gen_e.range <<= 1;
		gen_e.low <<= 1;
	}
}

/* ---------------------------------------------------------------- the engine the decoder gets */
static int64_t gen_most;                        /* the largest coefficient; one past it, and the macroblock is asked again */

static int32_t
g264_limit(int64_t v)
{
	gen_large |= v > gen_most || v < -gen_most;
	return (int32_t)(gen_large ? 0 : v);
}
static struct g264_dec *gen_d;
static uint32_t gen_calm, gen_end, gen_pcm;     /* how seldom the unlikely comes; one in how many ends a slice; is whole samples */

static int
g264_bin(struct g264_cabac *c, unsigned at)
{
	const unsigned s = c->state[at], p = s >> 1;
	const uint32_t lps = g264_range_lps[p][gen_e.range >> 6 & 3];
	const int less = rnd(gen_e.range * gen_calm / 4) < lps, bit = (int)(s & 1) ^ less;

	gen_e.range -= lps;
	if (less) {
		gen_e.low += gen_e.range;
		gen_e.range = lps;
		c->state[at] = (uint8_t)(g264_next_state[p][0] << 1 | (p == 0 ? !(s & 1) : (s & 1)));
	} else {
		c->state[at] = (uint8_t)(g264_next_state[p][1] << 1 | (s & 1));
	}
	gen_renorm();
	return bit;
}
static int
g264_bypass(struct g264_cabac *c)
{
	const int bit = (int)rnd(2);

	(void)c;
	gen_e.low <<= 1;
	gen_e.low += bit ? gen_e.range : 0;
	if (gen_e.low >= 1024) {
		gen_put(1);
		gen_e.low -= 1024;
	} else if (gen_e.low < 512) {
		gen_put(0);
	} else {
		gen_e.low -= 512;
		gen_e.outstanding++;
	}
	return bit;
}
static int
g264_terminate(struct g264_cabac *c)
{
	const bool done = gen_d->m->kind != 0;          /* after a macroblock; else: is it whole samples? */
	const int bit = done ? gen_d->addr == gen_d->mbw * gen_d->mbh - 1 || rnd(gen_end) == 0 : rnd(gen_pcm) == 0;

	(void)c;
	gen_e.range -= 2;
	if (bit) {
		gen_e.low += gen_e.range;
		gen_e.range = 2;
		gen_renorm();
		gen_put(gen_e.low >> 9 & 1);
		gen_u((gen_e.low >> 7 & 3) | 1, 2);
	} else {
		gen_renorm();
	}
	return bit;
}
static bool
g264_cabac_start(struct g264_cabac *c, const uint8_t *p, const uint8_t *end)
{
	c->start = c->p = p;
	c->end = end;
	gen_e.low = gen_e.outstanding = 0;
	gen_e.range = 510;
	gen_e.first = 1;
	return true;
}
static bool
gen_samples(struct g264_dec *d)
{
	const unsigned n = 256 + (d->chroma == 1 ? 128 : 256), base = rnd(1u << d->depth), noise = 1 + rnd(1u << rnd((uint32_t)d->depth));

	while (gen_e.bits & 7) {
		gen_bit(0);
	}
	for (unsigned i = 0; i < n; i++) {
		gen_u((base + rnd(noise)) & ((1u << d->depth) - 1), (unsigned)d->depth);
	}
	d->m->luma = 0xffff;
	d->m->chroma[0] = d->m->chroma[1] = 0xff;
	d->m->dc = 7;
	d->m->cbp = 0x2f;
	return g264_cabac_start(&d->c, d->c.start, d->c.end);
}

/* before a macroblock, and back to it when the decoder does not take what came */
static struct { struct g264_dec d; struct gen_enc e; } gen_kept;
static unsigned gen_tries;
static void gen_keep(struct g264_dec *d) { gen_kept.d = *d; gen_kept.e = gen_e; }
static void gen_back(struct g264_dec *d) { gen_large = false; *d = gen_kept.d; gen_e = gen_kept.e; gen_tries++; }

/* ---------------------------------------------------------------- the stream */
struct gen_kind { int chroma, depth, mbw, mbh, refs, poc_type, direct8, weighted, bipred, constrained, transform8, poc_in_frame, crop, calm, temporal; };
static uint8_t *gen_stream;                     /* as a film has it: each picture's NAL units after four bytes of their size */
static size_t gen_bytes, gen_room;
static struct { size_t at, bytes; int idr; } gen_picture[512];
static uint8_t gen_sets[2][64];
static size_t gen_set_bytes[2];

/* what gen_out holds, as a NAL unit */
static size_t
gen_escape(uint8_t *to, uint8_t head)
{
	size_t n = 0;
	unsigned zeros = 0;

	to[n++] = head;
	for (size_t i = 0; i < (gen_e.bits + 7) / 8; i++) {
		const uint8_t v = i == gen_e.bits / 8 ? (uint8_t)(gen_out[i] & (0xff00u >> (gen_e.bits & 7))) : gen_out[i];

		if (zeros >= 2 && v <= 3) {
			to[n++] = 3;
			zeros = 0;
		}
		to[n++] = v;
		zeros = v == 0 ? zeros + 1 : 0;
	}
	return n;
}
static void gen_trail(void) { gen_bit(1); while (gen_e.bits & 7) { gen_bit(0); } }

static void
gen_parameters(const struct gen_kind *k, int log2_fn, int log2_lsb, int offset0, int offset1)
{
	gen_e.bits = 0;
	gen_u(k->chroma == 2 ? 122 : k->depth > 8 ? 110 : 100, 8);
	gen_u(0, 8);
	gen_u(51, 8);
	gen_ue(0);
	gen_ue((uint32_t)k->chroma);
	gen_ue((uint32_t)k->depth - 8);
	gen_ue((uint32_t)k->depth - 8);
	gen_u(0, 2);
	gen_ue((uint32_t)log2_fn - 4);
	gen_ue((uint32_t)k->poc_type);
	if (k->poc_type == 0) {
		gen_ue((uint32_t)log2_lsb - 4);
	}
	gen_ue((uint32_t)k->refs);
	gen_u(0, 1);
	gen_ue((uint32_t)k->mbw - 1);
	gen_ue((uint32_t)k->mbh - 1);
	gen_u(1, 1);
	gen_u((uint32_t)k->direct8, 1);
	gen_u(k->crop != 0, 1);
	for (int i = 0; i < 4 && k->crop; i++) {
		gen_ue((uint32_t)(i & 1 ? k->crop : 0));       /* (right and below: the judge shows the rest from the corner) */
	}
	gen_u(1, 1);                            /* how far the pictures are out of order: all the way */
	gen_u(0, 8);
	gen_u(1, 1);
	gen_u(1, 1);
	gen_ue(0);
	gen_ue(0);
	gen_ue(16);
	gen_ue(16);
	gen_ue(16);
	gen_ue(16);
	gen_trail();
	gen_set_bytes[0] = gen_escape(gen_sets[0], 0x67);
	gen_e.bits = 0;
	gen_ue(0);
	gen_ue(0);
	gen_u(1, 1);
	gen_u((uint32_t)k->poc_in_frame, 1);
	gen_ue(0);
	gen_ue(0);
	gen_ue(0);
	gen_u((uint32_t)k->weighted, 1);
	gen_u((uint32_t)k->bipred, 2);
	gen_se(0);
	gen_se(0);
	gen_se(offset0);
	gen_u(1, 1);
	gen_u((uint32_t)k->constrained, 1);
	gen_u(0, 1);
	gen_u((uint32_t)k->transform8, 1);
	gen_u(0, 1);
	gen_se(offset1);
	gen_trail();
	gen_set_bytes[1] = gen_escape(gen_sets[1], 0x68);
}

/* what the picture says of those kept: OPS as they are written */
static struct { int op, a, b; } gen_op[8];
static int gen_ops;
static int
gen_pic_num(const struct g264_dec *d, const struct g264_picture *p, int frame_num)
{
	return p->frame_num > frame_num ? p->frame_num - d->max_frame_num : p->frame_num;
}
static bool gen_kept_one(const struct g264_picture *p) { return p->used && p->reference; }

static bool
gen_marking(const struct gen_kind *k, struct g264_dec *d, int frame_num, bool *longs, bool all)
{
	struct g264_picture *of[H264_PICTURES];
	int n = 0;

	gen_ops = 0;
	for (int i = 0; i < H264_PICTURES; i++) {
		if (gen_kept_one(&d->pic[i])) {
			of[n++] = &d->pic[i];
		}
	}
	if (all) {
		gen_op[gen_ops++] = (__typeof__(gen_op[0])){ 5, 0, 0 };
		*longs = false;
		return true;
	}
	if (rnd(2) || n == 0) {
		bool any = false;

		for (int i = 0; i < n; i++) {
			any |= !of[i]->is_long;
		}
		return any || n < k->refs ? false : gen_marking(k, d, frame_num, longs, true);
	}
	if (!*longs) {
		gen_op[gen_ops++] = (__typeof__(gen_op[0])){ 4, 4, 0 };
		for (int i = 0; i < n; i++) {
			if (of[i]->is_long && of[i]->long_idx >= 4) {
				of[i--] = of[--n];
			}
		}
		*longs = true;
	}
	/* (long ones go from the last, and come in place of another or after the last) */
	int last = -1;

	for (int i = 0; i < n; i++) {
		last = of[i]->is_long && of[i]->long_idx > last ? of[i]->long_idx : last;
	}
	if (n >= k->refs || (n > 1 && rnd(3) == 0)) {
		int i = (int)rnd((uint32_t)n);

		for (; of[i]->is_long && of[i]->long_idx != last; i = (i + 1) % n) {
		}
		last -= of[i]->is_long;
		if (of[i]->is_long) {
			gen_op[gen_ops++] = (__typeof__(gen_op[0])){ 2, of[i]->long_idx, 0 };
		} else {
			gen_op[gen_ops++] = (__typeof__(gen_op[0])){ 1, frame_num - gen_pic_num(d, of[i], frame_num) - 1, 0 };
		}
		of[i] = of[--n];
	}
	if (n > 0 && rnd(2)) {
		const struct g264_picture *p = of[rnd((uint32_t)n)];

		if (!p->is_long) {
			gen_op[gen_ops++] = (__typeof__(gen_op[0])){ 3, frame_num - gen_pic_num(d, p, frame_num) - 1, (int)rnd(last < 3 ? (uint32_t)last + 2 : 4) };
		}
	} else if (rnd(4) == 0) {
		gen_op[gen_ops++] = (__typeof__(gen_op[0])){ 6, (int)rnd(last < 3 ? (uint32_t)last + 2 : 4), 0 };
	}
	return true;
}

static void
gen_change(struct g264_dec *d, int frame_num, int count)
{
	struct g264_picture *of[H264_PICTURES];
	int n = 0, pred = frame_num;

	for (int i = 0; i < H264_PICTURES; i++) {
		if (gen_kept_one(&d->pic[i]) && &d->pic[i] != d->cur) {
			of[n++] = &d->pic[i];
		}
	}
	if (rnd(2)) {
		gen_u(0, 1);
		return;
	}
	gen_u(1, 1);
	for (int i = 1 + (int)rnd((uint32_t)count); i > 0; i--) {
		const struct g264_picture *p = of[rnd((uint32_t)n)];

		if (p->is_long) {
			gen_ue(2);
			gen_ue((uint32_t)p->long_idx);
		} else {
			const int num = p->frame_num, diff = num - pred;

			gen_ue(diff > 0);
			gen_ue((uint32_t)((diff > 0 ? diff : diff == 0 ? d->max_frame_num : -diff) - 1));
			pred = num;
		}
	}
	gen_ue(3);
}

static void
gen_weights(struct g264_dec *d, int type, const int *count)
{
	const int logwd[2] = { (int)rnd(6), (int)rnd(6) };

	(void)d;
	gen_ue((uint32_t)logwd[0]);
	gen_ue((uint32_t)logwd[1]);
	for (int l = 0; l <= type; l++) {
		for (int i = 0; i < count[l]; i++) {
			for (int c = 0; c < 2; c++) {
				const int on = rnd(3) > 0;

				gen_u((uint32_t)on, 1);
				for (int j = 0; j < 1 + c && on; j++) {
					gen_se((1 << logwd[c]) + (int)rnd(41) - 20);
					gen_se((int)rnd(3) == 0 ? (int)rnd(256) - 128 : (int)rnd(17) - 8);
				}
			}
		}
	}
}

/* PICTURES of kind K from SEED into gen_stream. false: the generator could not. */
static bool
gen_make(const struct gen_kind *k, uint64_t seed, int pictures)
{
	struct g264_dec *d = g264_new();
	int log2_fn, log2_lsb, last_ref = 0, anchor = 0, slots[16], free = 0, idr_id = 0, idrs = 0;
	bool longs = false, last_kept = true, again = false;

	gen_seed = seed * 0x2545f4914f6cdd1dull + 88172645463325252ull;
	log2_fn = k->temporal ? 8 : 4 + (int)rnd(4);
	log2_lsb = 5 + (int)rnd(4);
	/* one after the other: which argument of a call comes first is the compiler's affair, and not the same everywhere */
	const int cr = (int)rnd(25) - 12, cb = (int)rnd(25) - 12;
	gen_parameters(k, log2_fn, log2_lsb, cb, cr);
	if (d == NULL || g264_sets(d, gen_sets[0], gen_set_bytes[0]) != NULL || g264_sets(d, gen_sets[1], gen_set_bytes[1]) != NULL || !g264_ready(d)) {
		return false;
	}
	gen_d = d;
	gen_most = 8 << k->depth;
	for (int i = 0; i < H264_PICTURES; i++) {       /* (their memory at once: what is taken back must not lose any) */
		if (g264_take(d) == NULL) {
			return false;
		}
	}
	for (int i = 0; i < H264_PICTURES; i++) {
		g264_drop(&d->pic[i]);
	}
	gen_bytes = 0;
	for (int n = 0; n < pictures; n++) {
		const bool idr = n == 0 || rnd(14) == 0;
		int kept, refs = 0, poc, frame_num, idr_long = (int)rnd(4) == 0, first = 0, delta = 0;
		bool adaptive = false, all = false;

		if (idr) {
			free = 0;
			anchor = 0;
			longs = again = false;
			idr_id = (idr_id + 1) & 7;
			idrs++;
			kept = 1 + (int)rnd(3);
			poc = frame_num = 0;
		} else {
			kept = rnd(3) == 0 && last_kept ? 0 : 1 + (int)rnd(3);
			if (k->poc_type == 0) {
				if (free > 0) {
					const int i = (int)rnd((uint32_t)free);

					poc = slots[i];
					slots[i] = slots[--free];
				} else {
					const int far = 1 + (int)rnd(4);

					for (int i = 1; i < far; i++) {
						slots[free++] = anchor + 2 * i;
					}
					anchor += 2 * far;
					poc = anchor;
				}
			} else {
				poc = 0;
			}
			frame_num = (last_ref + 1) & (d->max_frame_num - 1);
		}
		delta = k->poc_in_frame ? idr ? (int)rnd(2) : (int)rnd(3) - 1 : 0;
		for (int i = 0; i < H264_PICTURES; i++) {
			refs += gen_kept_one(&d->pic[i]);
		}
		if (idr) {
			refs = 0;
		} else if (kept) {
			all = rnd(24) == 0 && free == 0;
			adaptive = gen_marking(k, d, frame_num, &longs, all);
			all = adaptive && gen_op[0].op == 5;
			free = all ? 0 : free;
		}
		gen_picture[n].at = gen_bytes;
		gen_picture[n].idr = idr;
		d->begun = d->damaged = d->waiting = false;
		const int moves = (int)rnd(3) > 0 && !again;      /* 1: B */

		while (first < k->mbw * k->mbh) {
			const int type = refs == 0 || rnd(6) == 0 ? 2 : moves, qp = 10 + (int)rnd(40) - 6 * (k->depth - 8) * (rnd(4) == 0);
			const int filter = rnd(3) == 0 ? (int)rnd(3) : 0;
			const uint8_t head = (uint8_t)(kept << 5 | (idr ? 5 : 1));
			int count[2] = { 0, 0 };
			static uint8_t nal[256];

			if (gen_room < gen_bytes + GEN_ROOM) {
				gen_room = gen_bytes + 2 * GEN_ROOM;
				gen_stream = realloc(gen_stream, gen_room);
				if (gen_stream == NULL) {
					return false;
				}
			}
			gen_e.bits = 0;
			gen_ue((uint32_t)first);
			gen_ue((uint32_t)type);
			gen_ue(0);
			gen_u((uint32_t)frame_num, (unsigned)log2_fn);
			if (idr) {
				gen_ue((uint32_t)idr_id);
			}
			if (k->poc_type == 0) {
				gen_u((uint32_t)(poc & ((1 << log2_lsb) - 1)), (unsigned)log2_lsb);
				if (k->poc_in_frame) {
					gen_se(delta);
				}
			}
			if (type == 1) {
				gen_u(k->temporal ? rnd(4) == 0 : 1, 1);
			}
			if (type != 2) {
				const int most = refs > 1 && rnd(8) == 0 ? 32 : refs;

				count[0] = 1 + (int)rnd((uint32_t)(most > refs ? refs : most));
				count[1] = type == 1 ? 1 + (int)rnd((uint32_t)refs) : 0;
				gen_u(1, 1);
				gen_ue((uint32_t)count[0] - 1);
				if (type == 1) {
					gen_ue((uint32_t)count[1] - 1);
				}
				gen_change(d, frame_num, count[0]);
				if (type == 1) {
					gen_change(d, frame_num, count[1]);
				}
				if (type == 0 ? k->weighted : k->bipred == 1) {
					gen_weights(d, type, count);
				}
			}
			if (kept && idr) {
				gen_u(0, 1);
				gen_u((uint32_t)idr_long, 1);
			} else if (kept) {
				gen_u(adaptive, 1);
				for (int i = 0; i < gen_ops && adaptive; i++) {
					gen_ue((uint32_t)gen_op[i].op);
					if (gen_op[i].op != 5) {
						gen_ue((uint32_t)gen_op[i].a);
					}
					if (gen_op[i].op == 3) {
						gen_ue((uint32_t)gen_op[i].b);
					}
				}
				if (adaptive) {
					gen_ue(0);
				}
			}
			if (type != 2) {
				gen_ue(rnd(3));
			}
			gen_se(qp - 26);
			gen_ue((uint32_t)filter);
			if (filter != 1) {
				gen_se((int)rnd(13) - 6);
				gen_se((int)rnd(13) - 6);
			}
			while (gen_e.bits & 7) {
				gen_bit(1);
			}
			gen_calm = (uint32_t)(4 + rnd(3) * (uint32_t)k->calm);
			gen_end = k->temporal ? 1u << 30 : 4u << rnd(9);
			gen_pcm = 60;
			gen_kept.e = gen_e;
			/* (the reader wants what it reads escaped as a stream is; the engine above goes on after the header) */
			const size_t bytes = gen_escape(nal, head);

			if (!g264_slice(d, nal, bytes)) {
				return false;
			}
			const size_t at = gen_bytes + 4, whole = gen_escape(gen_stream + at, head);

			for (int i = 0; i < 4; i++) {
				gen_stream[gen_bytes + (size_t)i] = (uint8_t)(whole >> (24 - 8 * i));
			}
			gen_bytes = at + whole;
			first = d->addr + 1;
		}
		gen_picture[n].bytes = gen_bytes - gen_picture[n].at;
		if (g264_finish(d) != 1) {
			return false;
		}
		g264_release(d);
		last_kept = kept != 0;
		if (kept) {
			last_ref = all ? 0 : frame_num;
			if (idr && !idr_long) {
				longs = false;
			}
			if (all) {
				anchor = 0;
				again = true;
			}
		}
	}
	g264_free(d);
	return idrs > 0;
}
