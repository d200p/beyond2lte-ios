/* SPDX-License-Identifier: BSD-2-Clause
 * The clocks that stop by themselves where nobody works (round 149). The stock kernel, once at its start, tells the buses of
 * every block, the memory controllers, the display block and the processors' ports to stop their clocks between two uses; the
 * boot chain does not, and nothing here ever did. Which registers and what they are set to is a fact of the chip, read in the
 * stock kernel's own tables; the code is this port's.
 *
 * A register of a block without power stops the phone when it is touched: each entry says which block it is in, and only
 * the ones with power are looked at. A value already there is not written again, one that does not stay is counted.
 *
 * Left out: the droop protection of the processors' and the GPU's clocks (it saves nothing), the storage's own gate (nothing
 * to win that is worth a doubt about the storage), audio and vts (their clocks are the audio driver's), and what only the
 * whole chip's sleep uses.
 */
#ifndef B2L_CLOCK_GATES_H
#define B2L_CLOCK_GATES_H
#include <stdbool.h>
#include <stdint.h>

#define B2L_GATE_ALWAYS         0xffu           /* in a block that always has power */
/* the places of b2l_domains (b2l_domains.h) that matter here; the test holds them against its names */
#define B2L_GATE_IN_DISPLAY     3u
#define B2L_GATE_IN_G3D         6u
#define B2L_GATE_IN_ISPPRE      11u
#define B2L_GATE_IN_MFC         13u

struct b2l_gate {
	uint32_t at, mask, value;
	uint8_t domain;
};
#define B2L_GATE_BUS(base, domain)      { (base) + 0x104u, 0xffffffffu, 0xffffffffu, (domain) }  /* the bus's parts, each for itself */
#define B2L_GATE_RAM(base, domain)      { (base) + 0x108u, 1u, 0u, (domain) }                    /* the clock of the block's own memories */
#define B2L_GATE_ALL(at, domain)        { (at), 0xffffffffu, 0xffffffffu, (domain) }

static const struct b2l_gate b2l_gates[] = {
	/* the clock units' own: a whole branch stops when all behind it has */
	{ 0x1a240850u, 0x01u, 0x01u, B2L_GATE_ALWAYS },         /* the top one */
	{ 0x1a030850u, 0x01u, 0x01u, B2L_GATE_ALWAYS },         /* the interconnect's */
	{ 0x1d020850u, 0x7fu, 0x01u, B2L_GATE_ALWAYS },         /* the small processors' */
	{ 0x1d030840u, 0x7fu, 0x01u, B2L_GATE_ALWAYS },         /* the middle ones' */
	{ 0x1bc00850u, 0x01u, 0x01u, B2L_GATE_ALWAYS },         /* the four memory controllers' */
	{ 0x1bd00850u, 0x01u, 0x01u, B2L_GATE_ALWAYS },
	{ 0x1be00850u, 0x01u, 0x01u, B2L_GATE_ALWAYS },
	{ 0x1bf00850u, 0x01u, 0x01u, B2L_GATE_ALWAYS },
	{ 0x10020850u, 0x1fu, 0x00u, B2L_GATE_ALWAYS },
	/* the buses */
	B2L_GATE_BUS(0x15820000u, B2L_GATE_ALWAYS),             /* apm */
	B2L_GATE_BUS(0x1a220000u, B2L_GATE_ALWAYS),             /* busc */
	B2L_GATE_BUS(0x15c20000u, B2L_GATE_ALWAYS),             /* cmgp */
	B2L_GATE_BUS(0x1a020000u, B2L_GATE_ALWAYS),             /* core */
	B2L_GATE_BUS(0x1d100000u, B2L_GATE_ALWAYS),             /* the big processors' */
	B2L_GATE_BUS(0x1d000000u, B2L_GATE_ALWAYS),             /* the others' */
	B2L_GATE_BUS(0x13020000u, B2L_GATE_ALWAYS),             /* fsys0 */
	B2L_GATE_BUS(0x13c10000u, B2L_GATE_ALWAYS),             /* fsys1 */
	{ 0x1bc20104u, 0xffffffffu, 0x7fffffffu, B2L_GATE_ALWAYS },     /* the first memory controller: all but the last bit */
	B2L_GATE_BUS(0x1bd20000u, B2L_GATE_ALWAYS),
	B2L_GATE_BUS(0x1be20000u, B2L_GATE_ALWAYS),
	B2L_GATE_BUS(0x1bf20000u, B2L_GATE_ALWAYS),
	B2L_GATE_BUS(0x10420000u, B2L_GATE_ALWAYS),             /* peric0 */
	B2L_GATE_BUS(0x10820000u, B2L_GATE_ALWAYS),             /* peric1 */
	B2L_GATE_BUS(0x10030000u, B2L_GATE_ALWAYS),             /* peris */
	B2L_GATE_BUS(0x19010000u, B2L_GATE_IN_DISPLAY),
	B2L_GATE_BUS(0x18420000u, B2L_GATE_IN_G3D),
	B2L_GATE_BUS(0x17020000u, B2L_GATE_IN_ISPPRE),
	B2L_GATE_BUS(0x18810000u, B2L_GATE_IN_MFC),
	/* the blocks' own memories */
	B2L_GATE_RAM(0x15820000u, B2L_GATE_ALWAYS),
	B2L_GATE_RAM(0x1a220000u, B2L_GATE_ALWAYS),
	B2L_GATE_RAM(0x1a020000u, B2L_GATE_ALWAYS),
	B2L_GATE_RAM(0x1d000000u, B2L_GATE_ALWAYS),
	B2L_GATE_RAM(0x13c10000u, B2L_GATE_ALWAYS),
	B2L_GATE_RAM(0x10420000u, B2L_GATE_ALWAYS),
	B2L_GATE_RAM(0x10820000u, B2L_GATE_ALWAYS),
	B2L_GATE_RAM(0x10030000u, B2L_GATE_ALWAYS),
	B2L_GATE_RAM(0x19010000u, B2L_GATE_IN_DISPLAY),
	B2L_GATE_RAM(0x17020000u, B2L_GATE_IN_ISPPRE),
	B2L_GATE_RAM(0x18810000u, B2L_GATE_IN_MFC),
	/* the display block's layers, their readers of memory, and its way back into memory */
	B2L_GATE_ALL(0x19021a54u, B2L_GATE_IN_DISPLAY), B2L_GATE_ALL(0x19022a54u, B2L_GATE_IN_DISPLAY),
	B2L_GATE_ALL(0x19023a54u, B2L_GATE_IN_DISPLAY), B2L_GATE_ALL(0x19024a54u, B2L_GATE_IN_DISPLAY),
	B2L_GATE_ALL(0x19025a54u, B2L_GATE_IN_DISPLAY), B2L_GATE_ALL(0x19026a54u, B2L_GATE_IN_DISPLAY),
	B2L_GATE_ALL(0x19071058u, B2L_GATE_IN_DISPLAY), B2L_GATE_ALL(0x19072058u, B2L_GATE_IN_DISPLAY),
	B2L_GATE_ALL(0x19073058u, B2L_GATE_IN_DISPLAY), B2L_GATE_ALL(0x19074058u, B2L_GATE_IN_DISPLAY),
	B2L_GATE_ALL(0x19075058u, B2L_GATE_IN_DISPLAY), B2L_GATE_ALL(0x19076058u, B2L_GATE_IN_DISPLAY),
	B2L_GATE_ALL(0x19077354u, B2L_GATE_IN_DISPLAY), B2L_GATE_ALL(0x19060a54u, B2L_GATE_IN_DISPLAY),
	/* the processors' ports and the counters on them: their clock only while asked for */
	{ 0x1d0230b4u, 7u, 6u, B2L_GATE_ALWAYS },
	{ 0x1a0330b4u, 7u, 6u, B2L_GATE_ALWAYS }, { 0x1a0330b8u, 7u, 6u, B2L_GATE_ALWAYS },
	{ 0x1a0330bcu, 7u, 6u, B2L_GATE_ALWAYS }, { 0x1a0330c0u, 7u, 6u, B2L_GATE_ALWAYS },
	{ 0x1a0330e0u, 7u, 6u, B2L_GATE_ALWAYS }, { 0x1a0330e4u, 7u, 6u, B2L_GATE_ALWAYS },
	{ 0x1a0330e8u, 7u, 6u, B2L_GATE_ALWAYS }, { 0x1a0330ecu, 7u, 6u, B2L_GATE_ALWAYS },
};
#define B2L_GATES_COUNT ((unsigned)(sizeof(b2l_gates) / sizeof(b2l_gates[0])))

struct b2l_gates_io {
	void *ctx;
	uint32_t (*read)(void *ctx, uint32_t at);
	void (*write)(void *ctx, uint32_t at, uint32_t value);
};

struct b2l_gates_end {
	unsigned had;           /* the value was there already */
	unsigned set;           /* written, and it stayed */
	unsigned refused;       /* written, and it did not */
	unsigned dark;          /* in a block without power: not touched */
	uint32_t first_refused;
};

/* `on': b2l_domains_read()'s word, the blocks with power. */
static inline struct b2l_gates_end
b2l_gates_apply(const struct b2l_gates_io *io, uint32_t on)
{
	struct b2l_gates_end end = { 0, 0, 0, 0, 0 };

	for (unsigned i = 0; i < B2L_GATES_COUNT; i++) {
		const struct b2l_gate *g = &b2l_gates[i];
		if (g->domain != B2L_GATE_ALWAYS && (on >> g->domain & 1u) == 0) {
			end.dark++;
			continue;
		}
		const uint32_t was = io->read(io->ctx, g->at);
		if ((was & g->mask) == g->value) {
			end.had++;
			continue;
		}
		io->write(io->ctx, g->at, (was & ~g->mask) | g->value);
		if ((io->read(io->ctx, g->at) & g->mask) == g->value) {
			end.set++;
		} else if (end.refused++ == 0) {
			end.first_refused = g->at;
		}
	}
	return end;
}

/*
 * Only looked at: whether each clock unit stops its own clocks and lets its block sleep (bits 28 and 29 of the word at 0x800).
 * The stock kernel never writes them, so the boot chain has them on or nobody has.
 */
struct b2l_clock_unit {
	uint32_t at;
	uint8_t domain;
	const char *name;
};
static const struct b2l_clock_unit b2l_clock_units[] = {
	{ 0x1a240800u, B2L_GATE_ALWAYS, "top" }, { 0x1a030800u, B2L_GATE_ALWAYS, "core" }, { 0x1a200800u, B2L_GATE_ALWAYS, "busc" },
	{ 0x1d020800u, B2L_GATE_ALWAYS, "cl0" }, { 0x1d030800u, B2L_GATE_ALWAYS, "cl1" }, { 0x1d120800u, B2L_GATE_ALWAYS, "cl2" },
	{ 0x1bc00800u, B2L_GATE_ALWAYS, "mif" }, { 0x13000800u, B2L_GATE_ALWAYS, "fsys0" }, { 0x13c00800u, B2L_GATE_ALWAYS, "fsys1" },
	{ 0x10400800u, B2L_GATE_ALWAYS, "peric0" }, { 0x10800800u, B2L_GATE_ALWAYS, "peric1" }, { 0x10020800u, B2L_GATE_ALWAYS, "peris" },
	{ 0x15800800u, B2L_GATE_ALWAYS, "apm" }, { 0x19000800u, B2L_GATE_IN_DISPLAY, "display" }, { 0x18400800u, B2L_GATE_IN_G3D, "g3d" },
	{ 0x17000800u, B2L_GATE_IN_ISPPRE, "isppre" }, { 0x18800800u, B2L_GATE_IN_MFC, "mfc" },
};
#define B2L_CLOCK_UNITS_COUNT   ((unsigned)(sizeof(b2l_clock_units) / sizeof(b2l_clock_units[0])))
#define B2L_CLOCK_UNIT_STOPS    (3u << 28)

/* The names of those that do not do both, a space before each. How many there are. */
static inline unsigned
b2l_clock_units_awake(const struct b2l_gates_io *io, uint32_t on, char *text, unsigned size)
{
	unsigned n = 0, awake = 0;

	for (unsigned i = 0; i < B2L_CLOCK_UNITS_COUNT; i++) {
		const struct b2l_clock_unit *u = &b2l_clock_units[i];
		if ((u->domain != B2L_GATE_ALWAYS && (on >> u->domain & 1u) == 0) ||
		    (io->read(io->ctx, u->at) & B2L_CLOCK_UNIT_STOPS) == B2L_CLOCK_UNIT_STOPS) {
			continue;
		}
		awake++;
		unsigned length = 0;
		while (u->name[length] != '\0') {
			length++;
		}
		if (n + length + 2 > size) {
			continue;
		}
		text[n++] = ' ';
		for (unsigned c = 0; c < length; c++) {
			text[n++] = u->name[c];
		}
	}
	if (size != 0) {
		text[n] = '\0';
	}
	return awake;
}
#endif
