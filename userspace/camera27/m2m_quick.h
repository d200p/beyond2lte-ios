/* SPDX-License-Identifier: MIT-0 */
/*
 * S10 port, round 151: the core's bilinear transfer of 8-bit pictures, the same bytes in a tenth of the time.
 *
 * The viewfinder's picture (1572 x 1178) is turned and made half a hundredth larger thirty times a second. In boot 161 that
 * took 17 to 27 ms on four processors at once: some ninety cycles a pixel, each looked up by itself. With the picture's own
 * making (camera_isp.c) cameracaptured kept three to four and a half processors busy while the Camera was open.
 *
 * A bilinear sum is one blend of two rows and one of two columns, and in whole numbers it does not matter which comes first.
 * So here a row of the destination is: two lines of the source blended into one of 16 bits, all of it at once; then that line
 * with itself moved by one, blended by each column's weight, in runs. A run is a stretch in which the source goes on by one
 * sample when the destination does: all of a line at one size, some two hundred at the viewfinder's. Both are loops the
 * compiler makes eight or sixteen samples at a time of. A turned picture's lines are the source's columns: they are brought
 * upright a few at a time first, in squares of sixteen by sixteen.
 *
 * tests/test_camera_transfer.py holds every byte against the plain sums, which m2m_core.h still has for all the rest (ten
 * bits, another range, less than half the size) and for when there is no memory.
 *
 * m2m_core.h includes this in its middle: it uses its names.
 */
#ifndef HAKIOS_M2M_QUICK_H
#define HAKIOS_M2M_QUICK_H

#define M2M_QUICK_LINES 40u     /* a turned picture's: so many columns of the source stand upright at once */
#define M2M_QUICK_RUN   8u      /* shorter ones go sample by sample */

typedef uint8_t m2m_bytes __attribute__((vector_size(16)));
typedef uint16_t m2m_pairs __attribute__((vector_size(16)));

/* 16 x 16 bytes (or 8 x 8 pairs) turned over their diagonal: from's row r, column c is to's row c, column r */
static inline void
m2m_square(const uint8_t *from, ptrdiff_t from_row, uint8_t *to, size_t to_row, unsigned comps)
{
	if (comps == 1) {
		m2m_bytes a[16], b[16];

		for (int i = 0; i < 16; i++) {
			M2M_COPY(&a[i], from + i * from_row, 16);
		}
		for (int round = 0; round < 4; round++) {
			for (int i = 0; i < 8; i++) {
				b[2 * i] = __builtin_shufflevector(a[i], a[i + 8], 0, 16, 1, 17, 2, 18, 3, 19, 4, 20, 5, 21, 6, 22, 7, 23);
				b[2 * i + 1] = __builtin_shufflevector(a[i], a[i + 8], 8, 24, 9, 25, 10, 26, 11, 27, 12, 28, 13, 29, 14, 30, 15, 31);
			}
			for (int i = 0; i < 16; i++) {
				a[i] = b[i];
			}
		}
		for (int i = 0; i < 16; i++) {
			M2M_COPY(to + (size_t)i * to_row, &a[i], 16);
		}
	} else {
		m2m_pairs a[8], b[8];

		for (int i = 0; i < 8; i++) {
			M2M_COPY(&a[i], from + i * from_row, 16);
		}
		for (int round = 0; round < 3; round++) {
			for (int i = 0; i < 4; i++) {
				b[2 * i] = __builtin_shufflevector(a[i], a[i + 4], 0, 8, 1, 9, 2, 10, 3, 11);
				b[2 * i + 1] = __builtin_shufflevector(a[i], a[i + 4], 4, 12, 5, 13, 6, 14, 7, 15);
			}
			for (int i = 0; i < 8; i++) {
				a[i] = b[i];
			}
		}
		for (int i = 0; i < 8; i++) {
			M2M_COPY(to + (size_t)i * to_row, &a[i], 16);
		}
	}
}

/* `columns` of the source from `column` on, `rows` long each, from the row at `from` and then by from_row: upright, one a to_row */
static inline void
m2m_upright(const uint8_t *from, ptrdiff_t from_row, uint32_t columns, uint32_t rows, uint8_t *to, size_t to_row, unsigned comps)
{
	const uint32_t side = 16 / comps, whole_c = columns / side * side, whole_r = rows / side * side;

	for (uint32_t r = 0; r < whole_r; r += side) {
		for (uint32_t c = 0; c < whole_c; c += side) {
			m2m_square(from + (ptrdiff_t)r * from_row + (size_t)c * comps, from_row, to + (size_t)c * to_row + (size_t)r * comps,
			    to_row, comps);
		}
	}
	for (uint32_t r = 0; r < rows; r++) {
		const uint8_t *s = from + (ptrdiff_t)r * from_row;

		for (uint32_t c = r < whole_r ? whole_c : 0; c < columns; c++) {
			for (unsigned k = 0; k < comps; k++) {
				to[(size_t)c * to_row + (size_t)r * comps + k] = s[(size_t)c * comps + k];
			}
		}
	}
}

/* two lines into one: OTHER's share is by/256 */
static inline void
m2m_blend_lines(const uint8_t *restrict one, const uint8_t *restrict other, uint32_t by, uint32_t n, uint16_t *restrict out)
{
	const uint16_t b = (uint16_t)by, a = (uint16_t)(256 - by);

	for (uint32_t i = 0; i < n; i++) {
		out[i] = (uint16_t)(one[i] * a + other[i] * b);
	}
}

/* a line with itself, `step` further on, by the weights: the core's own two roundings */
static inline void
m2m_blend_run(const uint16_t *restrict line, unsigned step, const uint16_t *restrict weight, uint32_t n, uint8_t *restrict out)
{
	for (uint32_t i = 0; i < n; i++) {
		const uint32_t v = (uint32_t)line[i] * (uint16_t)(256 - weight[i]) + (uint32_t)line[i + step] * weight[i];

		out[i] = (uint8_t)((((v + 128) >> 8) + 128) >> 8);
	}
}

/* where a sample falls along one way of the source: the first of its two, one before `lo` at the least, and the second's share */
static inline int64_t
m2m_quick_at(int64_t at, int64_t lo, int64_t hi, uint32_t *share)
{
	const int64_t a = at >> 32;

	*share = (uint32_t)((at >> 24) & 0xff);
	return a < lo - 1 ? lo - 1 : a > hi ? hi : a;
}

/* 0: not done, nothing written */
static inline int
m2m_run_plane_quick(const struct m2m_job *j, int chroma, const struct m2m_geom *g, uint32_t i0, uint32_t i1, uint32_t k0, uint32_t k1)
{
	const struct m2m_plane *sp = &j->src.plane[chroma], *dp = &j->dst.plane[chroma];
	const int turned = (j->transform & M2M_XF_ROTATE_90) != 0;
	const unsigned comps = chroma ? 2 : 1;
	/* along a destination's row the source goes across, or down it when turned */
	const int64_t lo = turned ? g->lo_y : g->lo_x, hi = turned ? g->hi_y : g->hi_x, across_lo = turned ? g->lo_x : g->lo_y,
	    across_hi = turned ? g->hi_x : g->hi_y;
	const uint32_t wide = i1 - i0, n = (uint32_t)(hi - lo + 1);
	const size_t line = ((size_t)n * comps + 15) & ~(size_t)15;
	int64_t x, y, before = 0;
	int down;                       /* the source goes backwards along a destination's row */

	if (i0 >= i1 || k0 >= k1) {
		return 1;
	}
	if (hi < lo || across_hi < across_lo) {
		return 0;
	}
	uint16_t *memory = (uint16_t *)malloc(((size_t)n + 2) * comps * 2 + (size_t)wide * comps * 2 + (size_t)wide * 2 * 4 +
	    (turned ? line * M2M_QUICK_LINES : line * 2));
	if (memory == NULL) {
		return 0;
	}
	uint32_t *starts = (uint32_t *)(void *)memory, *lengths = starts + wide;     /* of the runs: the first sample's place, how many */
	uint16_t *mixed = (uint16_t *)(void *)(lengths + wide), *weight = mixed + ((size_t)n + 2) * comps;
	uint8_t *lines = (uint8_t *)(weight + (size_t)wide * comps);
	uint32_t runs = 0;

	m2m_index_of(j, g, chroma, i0, k0, &x, &y);
	before = turned ? y : x;
	m2m_index_of(j, g, chroma, i0 + 1, k0, &x, &y);
	down = (turned ? y : x) < before;
	for (uint32_t i = 0; i < wide; i++) {
		uint32_t share, place;
		int64_t a;

		m2m_index_of(j, g, chroma, i0 + i, k0, &x, &y);
		a = m2m_quick_at(turned ? y : x, lo, hi, &share);
		/* its place in `mixed`, which has one more sample before the first and after the last */
		place = (uint32_t)(down ? hi - a : a - lo + 1);
		for (unsigned c = 0; c < comps; c++) {
			weight[(size_t)i * comps + c] = (uint16_t)(down ? 256 - share : share);
		}
		if (runs != 0 && place == starts[runs - 1] + lengths[runs - 1]) {
			lengths[runs - 1]++;
		} else {
			starts[runs] = place;
			lengths[runs++] = 1;
		}
	}

	int64_t have = 0;               /* turned: the first column that stands upright in `lines`, and how many do */
	uint32_t upright = 0;

	for (uint32_t k = k0; k < k1; k++) {
		const uint8_t *one, *other;
		uint32_t share;
		int64_t a, b;

		m2m_index_of(j, g, chroma, i0, k, &x, &y);
		a = m2m_quick_at(turned ? x : y, across_lo, across_hi, &share);
		b = a + 1 > across_hi ? across_hi : a + 1;
		a = a < across_lo ? across_lo : a;
		if (turned) {
			if (a < have || b >= have + (int64_t)upright) {
				/* the next ones this way: the columns are wanted one after the other, up or down */
				int64_t x1, y1, first;

				m2m_index_of(j, g, chroma, i0, k + 1, &x1, &y1);
				first = x1 >= x ? a : b - (int64_t)M2M_QUICK_LINES + 1;
				have = first < across_lo ? across_lo : first;
				upright = across_hi - have + 1 > (int64_t)M2M_QUICK_LINES ? M2M_QUICK_LINES : (uint32_t)(across_hi - have + 1);
				m2m_upright(sp->base + (size_t)(down ? hi : lo) * sp->bytes_per_row + (size_t)have * comps,
				    down ? -(ptrdiff_t)sp->bytes_per_row : (ptrdiff_t)sp->bytes_per_row, upright, n, lines, line, comps);
			}
			one = lines + (size_t)(a - have) * line;
			other = lines + (size_t)(b - have) * line;
		} else {
			one = sp->base + (size_t)a * sp->bytes_per_row + (size_t)lo * comps;
			other = sp->base + (size_t)b * sp->bytes_per_row + (size_t)lo * comps;
			if (down) {
				for (uint32_t i = 0; i < n; i++) {
					for (unsigned c = 0; c < comps; c++) {
						lines[(size_t)i * comps + c] = one[(size_t)(n - 1 - i) * comps + c];
						lines[line + (size_t)i * comps + c] = other[(size_t)(n - 1 - i) * comps + c];
					}
				}
				one = lines;
				other = lines + line;
			}
		}
		m2m_blend_lines(one, other, share, n * comps, mixed + comps);
		for (unsigned c = 0; c < comps; c++) {
			mixed[c] = mixed[comps + c];
			mixed[((size_t)n + 1) * comps + c] = mixed[(size_t)n * comps + c];
		}

		uint8_t *out = dp->base + (size_t)k * dp->bytes_per_row + (size_t)i0 * comps;
		const uint16_t *w = weight;

		for (uint32_t r = 0; r < runs; r++) {
			const uint16_t *from = mixed + (size_t)starts[r] * comps;
			const uint32_t many = lengths[r] * comps;

			if (lengths[r] >= M2M_QUICK_RUN) {
				m2m_blend_run(from, comps, w, many, out);
			} else {
				for (uint32_t i = 0; i < many; i++) {
					const uint32_t v = (uint32_t)from[i] * (256u - w[i]) + (uint32_t)from[i + comps] * w[i];

					out[i] = (uint8_t)((((v + 128) >> 8) + 128) >> 8);
				}
			}
			out += many;
			w += many;
		}
	}
	free(memory);
	return 1;
}

#endif /* HAKIOS_M2M_QUICK_H */
