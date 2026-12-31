/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * The display controller's own enlarger (round 176): iOS draws 1179 x 2556 and the panel has 1440 x 3040. Until now the GPU drew every
 * picture a second time to make it larger, 1.55 ms and 35 MB of memory traffic each. Two of the controller's six channels can do it
 * while they read. Channel 1 is the one that shares its way to the memory with channel 0, the one in use, and has the same block for the
 * colours behind it (b2l_colours.h).
 *
 * A channel is two blocks: one that reads (DMA) and one that enlarges (DPP). All of it counts from the controller's next refresh on, with
 * the window's request. Across eight pixels are weighed and down four, by one of sixteen sets each; the controller holds nine, the others
 * are the same the other way round. The weights here are worked out (sinc with a window of three pixels across, of two down; 512 is one;
 * tests/test_scaler.py makes them again). Registers and their meaning: Samsung's published driver (GPL: facts only).
 *
 * Nothing but C's own types here.
 */
#ifndef B2L_SCALER_H
#define B2L_SCALER_H

#include <stdbool.h>
#include <stdint.h>

enum { B2L_SCALER_DMA, B2L_SCALER_DPP };        /* the two blocks */

/* both */
#define B2L_SC_ENABLE           0x000           /* bit 24: begin anew; reads 0 when it has. The clocks' gates: 0, none */
#define B2L_SC_RESET            (1u << 24)
#define B2L_SC_IRQ              0x004           /* bit 0 on, the masks above it, what happened from bit 16 on (written back: forgotten) */
#define B2L_SC_IN               0x008
#define B2L_SC_IMAGE            0x018           /* height above, width below, as every size here */
/* the reader */
#define B2L_SC_DMA_OUT          0x00c           /* the alpha of the whole picture above bit 24 */
#define B2L_SC_DMA_SOURCE       0x010           /* the memory's rows and their length in pixels */
#define B2L_SC_DMA_OFFSET       0x014
#define B2L_SC_DMA_BASE         0x040
#define B2L_SC_DMA_DYNAMIC      0x058
#define B2L_SC_DMA_ERROR        0x870
#define B2L_SC_DMA_WRONG        (1u << 21 | 1u << 19 | 1u << 17)        /* settings refused, the memory's answer an error, stuck */
#define B2L_SC_FORMAT(in)       ((in) >> 11 & 0x3f)
#define B2L_SC_FORMAT_MASK      (0x3fu << 11)
#define B2L_SC_TURNED           (0x7u << 8 | 1u << 7 | 1u << 3 | 1u << 31)      /* turned, packed, a hole in it, halved */
/* the enlarger */
#define B2L_SC_DPP_GATES        (7u << 8)
#define B2L_SC_DPP_COLOURS      (1u << 11)      /* which of the two blocks for the colours: b2l_colours.h's */
#define B2L_SC_DPP_KIND         0xfu            /* of its input: 0, eight bits a colour and no alpha of its own */
#define B2L_SC_DPP_SCALED       0x02c
#define B2L_SC_DPP_ACROSS       0x044           /* so much of a pixel is one step; 1 << 20 is one */
#define B2L_SC_DPP_DOWN         0x048
#define B2L_SC_DPP_W_DOWN       0x200           /* + 0x24 a tap + 4 a set; the second colour's are 0x200 on */
#define B2L_SC_DPP_W_ACROSS     0x290
#define B2L_SC_DPP_DYNAMIC      0xa54
#define B2L_SC_DPP_LINES        0xd00
#define B2L_SC_DPP_LINE         0xd04           /* the line it is at */
#define B2L_SC_DPP_ERROR        0xd08
#define B2L_SC_DPP_WRONG        (1u << 21)

struct b2l_scaler {
	uint32_t in_w, in_h, stride;    /* the picture; its rows' length in pixels */
	uint32_t out_w, out_h;
	uint32_t format;                /* the reader's number */
};

struct b2l_scaler_io {
	void    *owner;
	uint32_t (*get)(void *owner, unsigned block, uint32_t at);
	void    (*put)(void *owner, unsigned block, uint32_t at, uint32_t value);
	void    (*pause)(void *owner);  /* some 10 us */
};

static const int16_t b2l_scaler_across[9][8] = {
	{ 0, 0, 0, 512, 0, 0, 0, 0 },
	{ 0, 6, -24, 508, 29, -7, 0, 0 },
	{ 0, 10, -44, 499, 62, -16, 1, 0 },
	{ 0, 14, -58, 480, 99, -25, 2, 0 },
	{ 0, 15, -68, 457, 139, -35, 4, 0 },
	{ 0, 16, -74, 428, 181, -45, 6, 0 },
	{ 0, 16, -76, 393, 225, -54, 8, 0 },
	{ 0, 14, -74, 356, 269, -63, 10, 0 },
	{ 0, 13, -70, 313, 313, -70, 13, 0 },
};
static const int16_t b2l_scaler_down[9][4] = {
	{ 0, 512, 0, 0 },
	{ -18, 508, 23, -1 },
	{ -31, 494, 51, -2 },
	{ -39, 473, 83, -5 },
	{ -43, 445, 119, -9 },
	{ -44, 411, 159, -14 },
	{ -41, 372, 201, -20 },
	{ -37, 331, 244, -26 },
	{ -32, 288, 288, -32 },
};

/* The other channel reads the same kind of pixels as the one that shows the panel's memory (`in': its B2L_SC_IN), but never their alpha:
 * iOS leaves there what it likes. False: that one is not set up as expected. */
static inline bool
b2l_scaler_format(uint32_t in, uint32_t *format)
{
	const uint32_t f = B2L_SC_FORMAT(in);

	if (f > 7 || (in & B2L_SC_TURNED) != 0) {
		return false;
	}
	*format = f | 4;
	return true;
}

/* What the hardware takes: up to eight times larger, never smaller here. */
static inline bool
b2l_scaler_can(const struct b2l_scaler *s)
{
	return s->in_w >= 16 && s->in_h >= 16 && s->out_w <= 4096 && s->out_h <= 4096 && s->in_w <= s->out_w && s->in_h <= s->out_h &&
	    s->out_w <= 8 * s->in_w && s->out_h <= 8 * s->in_h && s->stride >= s->in_w && s->stride <= 0xffff && s->format <= 7;
}

static inline uint32_t
b2l_scaler_step(uint32_t in, uint32_t out)
{
	return (uint32_t)(((uint64_t)in << 20) / out);
}

/* From its beginning; only while no window shows it. False: it does not come back. */
static inline bool
b2l_scaler_reset(const struct b2l_scaler_io *io)
{
	if (io->get(io->owner, B2L_SCALER_DMA, B2L_SC_ENABLE) == UINT32_MAX || io->get(io->owner, B2L_SCALER_DPP, B2L_SC_ENABLE) == UINT32_MAX) {
		return false;
	}
	io->put(io->owner, B2L_SCALER_DMA, B2L_SC_ENABLE, io->get(io->owner, B2L_SCALER_DMA, B2L_SC_ENABLE) | B2L_SC_RESET);
	io->put(io->owner, B2L_SCALER_DPP, B2L_SC_ENABLE, io->get(io->owner, B2L_SCALER_DPP, B2L_SC_ENABLE) | B2L_SC_RESET);
	for (unsigned i = 0; i < 100; i++) {
		if (((io->get(io->owner, B2L_SCALER_DMA, B2L_SC_ENABLE) | io->get(io->owner, B2L_SCALER_DPP, B2L_SC_ENABLE)) & B2L_SC_RESET) == 0) {
			return true;
		}
		io->pause(io->owner);
	}
	return false;
}

/* Is it as b2l_scaler_put() left it? (The controller may have lost its supply meanwhile.) */
static inline bool
b2l_scaler_there(const struct b2l_scaler *s, const struct b2l_scaler_io *io)
{
	return io->get(io->owner, B2L_SCALER_DMA, B2L_SC_IMAGE) == (s->in_h << 16 | s->in_w) &&
	    io->get(io->owner, B2L_SCALER_DMA, B2L_SC_DMA_SOURCE) == (s->in_h << 16 | s->stride) &&
	    B2L_SC_FORMAT(io->get(io->owner, B2L_SCALER_DMA, B2L_SC_IN)) == s->format &&
	    io->get(io->owner, B2L_SCALER_DPP, B2L_SC_DPP_SCALED) == (s->out_h << 16 | s->out_w) &&
	    io->get(io->owner, B2L_SCALER_DPP, B2L_SC_DPP_DOWN) == b2l_scaler_step(s->in_h, s->out_h) &&
	    (io->get(io->owner, B2L_SCALER_DPP, B2L_SC_ENABLE) & B2L_SC_DPP_COLOURS) != 0;
}

/* All of it but the address. The last one written is one b2l_scaler_there() looks at. */
static inline void
b2l_scaler_put(const struct b2l_scaler *s, const struct b2l_scaler_io *io)
{
	uint32_t v;

	/* the reader: all it has to say, no gates, nothing turned nor packed */
	io->put(io->owner, B2L_SCALER_DMA, B2L_SC_IRQ, 0x3fbu << 16 | 1);
	io->put(io->owner, B2L_SCALER_DMA, B2L_SC_ENABLE, io->get(io->owner, B2L_SCALER_DMA, B2L_SC_ENABLE) & ~(1u << 9));
	io->put(io->owner, B2L_SCALER_DMA, B2L_SC_DMA_DYNAMIC, io->get(io->owner, B2L_SCALER_DMA, B2L_SC_DMA_DYNAMIC) & ~0x7ffffffu);
	v = io->get(io->owner, B2L_SCALER_DMA, B2L_SC_DMA_OUT);
	io->put(io->owner, B2L_SCALER_DMA, B2L_SC_DMA_OUT, v | 0xffu << 24);
	v = io->get(io->owner, B2L_SCALER_DMA, B2L_SC_IN) & ~(B2L_SC_FORMAT_MASK | B2L_SC_TURNED);
	io->put(io->owner, B2L_SCALER_DMA, B2L_SC_IN, v | s->format << 11);
	io->put(io->owner, B2L_SCALER_DMA, B2L_SC_DMA_OFFSET, 0);
	io->put(io->owner, B2L_SCALER_DMA, B2L_SC_DMA_SOURCE, s->in_h << 16 | s->stride);
	io->put(io->owner, B2L_SCALER_DMA, B2L_SC_IMAGE, s->in_h << 16 | s->in_w);
	/* the enlarger */
	io->put(io->owner, B2L_SCALER_DPP, B2L_SC_IRQ, 0x21u << 16 | 1);
	v = io->get(io->owner, B2L_SCALER_DPP, B2L_SC_ENABLE) & ~B2L_SC_DPP_GATES;
	io->put(io->owner, B2L_SCALER_DPP, B2L_SC_ENABLE, v | B2L_SC_DPP_COLOURS);
	io->put(io->owner, B2L_SCALER_DPP, B2L_SC_DPP_DYNAMIC, io->get(io->owner, B2L_SCALER_DPP, B2L_SC_DPP_DYNAMIC) & ~0x7fu);
	io->put(io->owner, B2L_SCALER_DPP, B2L_SC_DPP_LINES, (io->get(io->owner, B2L_SCALER_DPP, B2L_SC_DPP_LINES) & ~2u) | 1);
	io->put(io->owner, B2L_SCALER_DPP, B2L_SC_IN, io->get(io->owner, B2L_SCALER_DPP, B2L_SC_IN) & ~B2L_SC_DPP_KIND);
	for (unsigned set = 0; set < 9; set++) {
		for (unsigned colour = 0; colour < 2; colour++) {
			for (unsigned tap = 0; tap < 8; tap++) {
				io->put(io->owner, B2L_SCALER_DPP, B2L_SC_DPP_W_ACROSS + 4 * set + 0x24 * tap + 0x200 * colour,
				    (uint32_t)b2l_scaler_across[set][tap] & 0x7ff);
			}
			for (unsigned tap = 0; tap < 4; tap++) {
				io->put(io->owner, B2L_SCALER_DPP, B2L_SC_DPP_W_DOWN + 4 * set + 0x24 * tap + 0x200 * colour,
				    (uint32_t)b2l_scaler_down[set][tap] & 0x7ff);
			}
		}
	}
	io->put(io->owner, B2L_SCALER_DPP, B2L_SC_IMAGE, s->in_h << 16 | s->in_w);
	io->put(io->owner, B2L_SCALER_DPP, B2L_SC_DPP_ACROSS, b2l_scaler_step(s->in_w, s->out_w));
	io->put(io->owner, B2L_SCALER_DPP, B2L_SC_DPP_DOWN, b2l_scaler_step(s->in_h, s->out_h));
	io->put(io->owner, B2L_SCALER_DPP, B2L_SC_DPP_SCALED, s->out_h << 16 | s->out_w);
}

/* What went wrong since the last time, forgotten by it: 0 nothing; else the reader's word above, the enlarger's bit 21 as bit 0. */
static inline uint32_t
b2l_scaler_wrong(const struct b2l_scaler_io *io)
{
	const uint32_t dma = io->get(io->owner, B2L_SCALER_DMA, B2L_SC_IRQ), dpp = io->get(io->owner, B2L_SCALER_DPP, B2L_SC_IRQ);

	io->put(io->owner, B2L_SCALER_DMA, B2L_SC_IRQ, dma);
	io->put(io->owner, B2L_SCALER_DPP, B2L_SC_IRQ, dpp);
	return (dma & B2L_SC_DMA_WRONG) | ((dpp & B2L_SC_DPP_WRONG) ? 1 : 0);
}

/* The controller's word on which channel each of its six windows shows (three bits every four): `window' shows channel `to', and the one
 * that had that channel gets the other: no two windows ever have the same. */
static inline uint32_t
b2l_scaler_map(uint32_t map, unsigned window, uint32_t to)
{
	const uint32_t from = map >> (4 * window) & 7;

	for (unsigned w = 0; w < 6; w++) {
		if (w != window && (map >> (4 * w) & 7) == to) {
			map = (map & ~(7u << (4 * w))) | from << (4 * w);
		}
	}
	return (map & ~(7u << (4 * window))) | to << (4 * window);
}

#endif /* B2L_SCALER_H */
