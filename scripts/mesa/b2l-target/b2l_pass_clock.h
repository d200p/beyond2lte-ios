// SPDX-License-Identifier: MIT
/*
 * S10 port, round 131 (boot 131: "the animations are not smooth", and turning
 * the glass off in Accessibility changed next to nothing).
 *
 * The kernel's B2L GPU PASSES lines said where the GPU's time goes by the size
 * of what a job draws on: 88% of it in fragment jobs over the whole panel,
 * 7 ms each on average and 160 ms at worst, three to nine of them a frame. It
 * cannot say what those passes draw. The Metal layer can: a command buffer
 * waits for the GPU at its end anyway, so one command buffer in sixteen waits
 * at the end of each of its render passes instead and takes the time. The
 * same work in more waits, and nothing at all once the last table is said.
 *
 * Round 144: that was so to the end of boot 150 (57 tables of the 60), a frame
 * now and then that waited at each of its passes with nothing encoded
 * meanwhile. After the first tables, one command buffer in ten seconds is
 * enough to say what changed.
 *
 * Round 174: the question is answered (docs/frame-time.md), and a picture that
 * waits for the GPU at each of its passes is not left to it either (work_leave):
 * nothing is timed any more unless the boot arguments have b2l_mtl_trace=1.
 *
 * What is kept of a timed pass: its size, samples and the bits a pixel of its
 * colours takes together (what the tile memory must hold); how many of its
 * colour attachments kept what was there (a load: the old contents are drawn
 * in first, a pass over the whole target by itself); its draws and how much of
 * the target their scissors and viewports allow at most, summed (2.0: twice
 * the target); and its fragment functions with their NIR instructions, the
 * largest first.
 *
 * Two kinds of line come of it. A pass of 25 ms and more is said by itself,
 * the first 48:
 *   pass 104 ms: 1179x2556 x1 192b, 3/3 kept, zs, 14 draws in 3.2 targets;
 *   fixed_frag_lph_cpf 28500 x2, variable_blur_frag_lph 562 x1; +11 draws
 * (x1: one sample; 3/3 kept: three colours, all three loaded; zs: it has depth
 * or stencil; "28500 x2": a function of 28500 instructions drawn twice; "+11
 * draws": by smaller functions than the three named; a name is cut at thirty
 * characters here, at 47 in the table). And every 128 timed
 * passes, or what there is after twenty seconds, a table: the passes by their
 * size and their largest fragment function, the most GPU time first.
 *
 * Nothing here knows Mesa or Metal: tests/test_pass_clock.py runs it on the
 * host. One clock a process, under the device's lock.
 */
#ifndef B2L_PASS_CLOCK_H
#define B2L_PASS_CLOCK_H

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define B2L_PASS_CLOCK_EVERY    16u             /* one command buffer in so many is timed */
#define B2L_PASS_CLOCK_OFTEN    4u              /* for the first so many tables; after them ... */
#define B2L_PASS_CLOCK_REST_US  10000000ull     /* ... one in this time */
#define B2L_PASS_CLOCK_TABLE    128u            /* timed passes that make a table ... */
#define B2L_PASS_CLOCK_FEW      16u             /* ... or so many, when the first of them is ... */
#define B2L_PASS_CLOCK_OLD_US   20000000ull     /* ... this old */
#define B2L_PASS_CLOCK_TABLES   60u             /* tables said in all; then nothing is timed any more */
#define B2L_PASS_CLOCK_TOP      6u              /* rows said of a table */
#define B2L_PASS_CLOCK_LONG_US  25000u          /* a pass this long is said by itself ... */
#define B2L_PASS_CLOCK_LONGS    48u             /* ... the first so many */
#define B2L_PASS_CLOCK_KEPT     3u              /* fragment functions kept of a pass: the largest */
#define B2L_PASS_CLOCK_ROWS     12u             /* rows of a table; the last takes what finds none */
#define B2L_PASS_CLOCK_NAME     48u
#define B2L_PASS_CLOCK_LINE     216u            /* a line: with "mtl M4: [pid name] " before it, under the log's 255 */

/* The kernel's sizes (b2l_mali_pass_kind): the panel iOS draws is 1179 x 2556, 3.01 million pixels. */
enum { B2L_PASS_CLOCK_SMALL, B2L_PASS_CLOCK_MEDIUM, B2L_PASS_CLOCK_PANEL };

struct b2l_pass_clock_fn {
	const void *id;                         /* whose it is: compared, never read */
	char name[B2L_PASS_CLOCK_NAME];
	uint32_t instructions, draws;
};

struct b2l_pass_clock_pass {
	uint32_t width, height, samples, bits, colours, loads;
	bool depth;
	uint32_t draws, kept, other_draws;      /* other_draws: by functions smaller than the kept ones */
	uint64_t allowed_px;
	struct b2l_pass_clock_fn fn[B2L_PASS_CLOCK_KEPT];       /* the largest first */
};

struct b2l_pass_clock_row {
	char name[B2L_PASS_CLOCK_NAME];
	uint32_t instructions, size;
	uint32_t passes, loads, draws;
	uint64_t gpu_us, longest_us, allowed_tenths;
	bool said;
};

struct b2l_pass_clock {
	/* since the last table */
	struct b2l_pass_clock_row rows[B2L_PASS_CLOCK_ROWS];
	uint32_t used, passes, buffers;
	uint64_t gpu_us, between_us, encode_us, first_us;
	/* since the start */
	uint32_t seen, tables, longs;
	uint64_t picked_us;
};

static inline unsigned
b2l_pass_clock_size(uint32_t width, uint32_t height)
{
	const uint64_t pixels = (uint64_t)width * height;
	return pixels >= 3000000 ? B2L_PASS_CLOCK_PANEL : pixels >= 500000 ? B2L_PASS_CLOCK_MEDIUM : B2L_PASS_CLOCK_SMALL;
}

static inline void
b2l_pass_clock_name(char to[B2L_PASS_CLOCK_NAME], const char *from)
{
	snprintf(to, B2L_PASS_CLOCK_NAME, "%s", from != NULL && from[0] != 0 ? from : "(unnamed)");
}

/* A command buffer arrives: is it one of the timed ones? */
static inline bool
b2l_pass_clock_pick(struct b2l_pass_clock *c, uint64_t now_us)
{
	if (c->tables >= B2L_PASS_CLOCK_TABLES || (c->tables >= B2L_PASS_CLOCK_OFTEN &&
	    now_us - c->picked_us < B2L_PASS_CLOCK_REST_US) || c->seen++ % B2L_PASS_CLOCK_EVERY != B2L_PASS_CLOCK_EVERY - 1) {
		return false;
	}
	c->picked_us = now_us;
	return true;
}

static inline void
b2l_pass_clock_open(struct b2l_pass_clock_pass *p, uint32_t width, uint32_t height, uint32_t samples, uint32_t bits,
    uint32_t colours, uint32_t loads, bool depth)
{
	memset(p, 0, sizeof(*p));
	p->width = width;
	p->height = height;
	p->samples = samples;
	p->bits = bits;
	p->colours = colours;
	p->loads = loads;
	p->depth = depth;
}

/* A draw of the open pass: its fragment function (id NULL: it has none) and the pixels it may touch at most. */
static inline void
b2l_pass_clock_draw(struct b2l_pass_clock_pass *p, const void *id, const char *name, uint32_t instructions,
    uint64_t allowed_px)
{
	p->draws++;
	p->allowed_px += allowed_px;
	for (unsigned i = 0; i < p->kept; i++) {
		if (p->fn[i].id == id) {
			p->fn[i].draws++;
			return;
		}
	}
	unsigned at = p->kept;
	if (p->kept == B2L_PASS_CLOCK_KEPT) {
		if (instructions <= p->fn[p->kept - 1].instructions) {
			p->other_draws++;
			return;
		}
		p->other_draws += p->fn[p->kept - 1].draws;     /* the smallest kept one makes room */
		at = p->kept - 1;
	} else {
		p->kept++;
	}
	while (at > 0 && p->fn[at - 1].instructions < instructions) {
		p->fn[at] = p->fn[at - 1];
		at--;
	}
	p->fn[at].id = id;
	b2l_pass_clock_name(p->fn[at].name, id != NULL ? name : "(no fragment function)");
	p->fn[at].instructions = instructions;
	p->fn[at].draws = 1;
}

/* The GPU's work between two passes of a timed command buffer (copies, blits, compute), waited for. */
static inline void
b2l_pass_clock_between(struct b2l_pass_clock *c, uint64_t gpu_us)
{
	c->between_us += gpu_us;
}

static inline uint32_t
b2l_pass_clock_tenths(const struct b2l_pass_clock_pass *p)
{
	const uint64_t target = (uint64_t)p->width * p->height;
	const uint64_t tenths = target != 0 ? p->allowed_px * 10 / target : 0;
	return tenths > 99999 ? 99999 : (uint32_t)tenths;
}

/*
 * The open pass ended and the GPU took gpu_us over it. Into the table; true when the pass is to be said by itself,
 * with the line for it.
 */
static inline bool
b2l_pass_clock_close(struct b2l_pass_clock *c, const struct b2l_pass_clock_pass *p, uint64_t gpu_us, uint64_t now_us,
    char *line, size_t size)
{
	const char *name = p->kept != 0 ? p->fn[0].name : "(no draw)";
	const uint32_t instructions = p->kept != 0 ? p->fn[0].instructions : 0, kind = b2l_pass_clock_size(p->width, p->height);
	unsigned at = 0;
	while (at < c->used && (c->rows[at].size != kind || strcmp(c->rows[at].name, name) != 0)) {
		at++;
	}
	if (at == c->used) {
		if (c->used < B2L_PASS_CLOCK_ROWS - 1) {
			c->used++;
			memset(&c->rows[at], 0, sizeof(c->rows[at]));
			b2l_pass_clock_name(c->rows[at].name, name);
			c->rows[at].instructions = instructions;
			c->rows[at].size = kind;
		} else {
			at = B2L_PASS_CLOCK_ROWS - 1;           /* the others, whatever their size */
			if (c->rows[at].passes == 0) {
				memset(&c->rows[at], 0, sizeof(c->rows[at]));
				b2l_pass_clock_name(c->rows[at].name, "(others)");
				c->rows[at].size = B2L_PASS_CLOCK_PANEL + 1;
			}
		}
	}
	struct b2l_pass_clock_row *r = &c->rows[at];
	r->passes++;
	r->loads += p->loads != 0;
	r->draws += p->draws;
	r->gpu_us += gpu_us;
	r->allowed_tenths += b2l_pass_clock_tenths(p);
	if (gpu_us > r->longest_us) {
		r->longest_us = gpu_us;
	}
	if (c->passes++ == 0) {
		c->first_us = now_us;
	}
	c->gpu_us += gpu_us;
	if (gpu_us < B2L_PASS_CLOCK_LONG_US || c->longs >= B2L_PASS_CLOCK_LONGS || size == 0) {
		return false;
	}
	c->longs++;
	const uint32_t tenths = b2l_pass_clock_tenths(p);
	int n = snprintf(line, size, "pass %llu ms: %ux%u x%u %ub, %u/%u kept%s, %u draws in %u.%u targets;",
	    (unsigned long long)(gpu_us / 1000), p->width, p->height, p->samples, p->bits, p->loads, p->colours,
	    p->depth ? ", zs" : "", p->draws, tenths / 10, tenths % 10);
	for (unsigned i = 0; i < p->kept && n > 0 && (size_t)n < size; i++) {
		char name[31];          /* thirty characters of a name: three of them and the rest stay inside a line */
		snprintf(name, sizeof(name), "%s", p->fn[i].name);
		n += snprintf(line + n, size - (size_t)n, "%s %s %u x%u", i != 0 ? "," : "", name, p->fn[i].instructions,
		    p->fn[i].draws);
	}
	if (p->other_draws != 0 && n > 0 && (size_t)n < size) {
		snprintf(line + n, size - (size_t)n, "; +%u draws", p->other_draws);
	}
	return true;
}

/* A timed command buffer is done; encode_us is what the CPU took over it, the waits left out. */
static inline void
b2l_pass_clock_buffer(struct b2l_pass_clock *c, uint64_t encode_us)
{
	c->buffers++;
	c->encode_us += encode_us;
}

static inline bool
b2l_pass_clock_due(const struct b2l_pass_clock *c, uint64_t now_us)
{
	return c->passes >= B2L_PASS_CLOCK_TABLE ||
	    (c->passes >= B2L_PASS_CLOCK_FEW && now_us - c->first_us >= B2L_PASS_CLOCK_OLD_US);
}

/* Line number `row` of the table that is due, from 0; false: there is no such line. */
static inline bool
b2l_pass_clock_table(struct b2l_pass_clock *c, unsigned row, char *line, size_t size)
{
	static const char *const sizes[] = { "under 0.5 Mpx", "0.5 to 3 Mpx", "whole panel", "any size" };
	if (row == 0) {
		snprintf(line, size, "%u passes timed in %u command buffers: GPU %llu ms in them, %llu ms between them;"
		    " encoding %llu ms", c->passes, c->buffers, (unsigned long long)(c->gpu_us / 1000),
		    (unsigned long long)(c->between_us / 1000), (unsigned long long)(c->encode_us / 1000));
		return true;
	}
	if (row > B2L_PASS_CLOCK_TOP) {
		return false;
	}
	struct b2l_pass_clock_row *most = NULL;
	for (unsigned i = 0; i < B2L_PASS_CLOCK_ROWS; i++) {
		struct b2l_pass_clock_row *r = &c->rows[i];
		const bool in_use = i < c->used || (i == B2L_PASS_CLOCK_ROWS - 1 && r->passes != 0);
		if (in_use && !r->said && (most == NULL || r->gpu_us > most->gpu_us)) {
			most = r;
		}
	}
	if (most == NULL) {
		return false;
	}
	most->said = true;
	const uint64_t tenths = most->allowed_tenths / most->passes;
	snprintf(line, size, "%s, largest %s (%u): %u passes, %u kept, GPU %llu ms (longest %llu), %u draws, %llu.%llu"
	    " targets", sizes[most->size], most->name, most->instructions, most->passes, most->loads,
	    (unsigned long long)(most->gpu_us / 1000), (unsigned long long)(most->longest_us / 1000), most->draws,
	    (unsigned long long)(tenths / 10), (unsigned long long)(tenths % 10));
	return true;
}

/* The table is said: a new one starts. */
static inline void
b2l_pass_clock_table_done(struct b2l_pass_clock *c)
{
	memset(c->rows, 0, sizeof(c->rows));
	c->used = c->passes = c->buffers = 0;
	c->gpu_us = c->between_us = c->encode_us = c->first_us = 0;
	c->tables++;
}

#endif /* B2L_PASS_CLOCK_H */
