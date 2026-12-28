/* SPDX-License-Identifier: BSD-2-Clause
 * What the chip does by itself when something goes wrong, and what it knows about it (round 171).
 *
 * Reading the stock kernel whole showed five things of the hardware this port never spoke to: the watchdog, which restarts a phone
 * that nobody runs any more; the watchers of the interconnect, which end a request nobody answers, so that it is an error with
 * an address and not a processor that waits for ever; the temperature units' own switch-off at 115 degrees; the line of the power
 * chip that halves the clocks for a moment when the battery's voltage falls; and the 2 MB cache before the memory. Addresses, numbers
 * and order are facts from the published kernel for this chip (GPL: nothing copied) and from the phone's device tree.
 *
 * Nothing but C's own types: tests/test_guard.py compiles this file as it is, on made-up registers.
 */
#ifndef B2L_GUARD_H
#define B2L_GUARD_H
#include <stdbool.h>
#include <stdint.h>

struct b2l_guard_io {
	void *ctx;
	uint32_t (*read)(void *ctx, uint32_t at);
	void (*write)(void *ctx, uint32_t at, uint32_t value);
};

/* ---- The watchdog: the first cluster's, which restarts the whole chip. 26 MHz / 128 / 93, 65525 ticks: 30 s. */
#define B2L_WDT                 0x10050000u
#define B2L_WDT_CONTROL         (B2L_WDT + 0x0u)
#define B2L_WDT_RELOAD          (B2L_WDT + 0x4u)
#define B2L_WDT_COUNT           (B2L_WDT + 0x8u)
#define B2L_WDT_CLEAR           (B2L_WDT + 0xcu)
#define B2L_WDT_LETS            0x15861244u     /* the PMU's: may it restart the chip (bit 2) */
#define B2L_WDT_LETS_IT         (1u << 2)
#define B2L_WDT_ON              ((92u << 8) | (1u << 5) | (3u << 3) | 1u)       /* divided by 93; runs; by 128; its end restarts */
#define B2L_WDT_TICKS           65525u
#define B2L_WDT_SECONDS         30u
#define B2L_WDT_FEED_SECONDS    8u

static inline void
b2l_wdt_stop(const struct b2l_guard_io *io)
{
	io->write(io->ctx, B2L_WDT_CONTROL, 0);
}

static inline void
b2l_wdt_feed(const struct b2l_guard_io *io)
{
	io->write(io->ctx, B2L_WDT_COUNT, B2L_WDT_TICKS);
}

/* False: it does not take what is written, and is left still. */
static inline bool
b2l_wdt_start(const struct b2l_guard_io *io)
{
	b2l_wdt_stop(io);
	io->write(io->ctx, B2L_WDT_LETS, io->read(io->ctx, B2L_WDT_LETS) | B2L_WDT_LETS_IT);
	io->write(io->ctx, B2L_WDT_CLEAR, 1);
	io->write(io->ctx, B2L_WDT_RELOAD, B2L_WDT_TICKS);
	io->write(io->ctx, B2L_WDT_COUNT, B2L_WDT_TICKS);
	if (io->read(io->ctx, B2L_WDT_RELOAD) != B2L_WDT_TICKS || !(io->read(io->ctx, B2L_WDT_LETS) & B2L_WDT_LETS_IT)) {
		return false;
	}
	io->write(io->ctx, B2L_WDT_CONTROL, B2L_WDT_ON);
	return io->read(io->ctx, B2L_WDT_CONTROL) == B2L_WDT_ON;
}

/* ---- The watchers of the interconnect: one at each end that serves. At +0x2010 whether it counts, at +0x2014 how long. An end
 * keeps what went wrong last, for each of four kinds of request, until it is cleared. */
#define B2L_WATCH_ON            0x2010u
#define B2L_WATCH_TIME          0x2014u
#define B2L_WATCH_LONG          0xfffffu
#define B2L_WATCH_HAPPENED      (1u << 27)

struct b2l_watch_end {
	uint32_t at;
	const char *name;
	uint32_t time;
};
static const struct b2l_watch_end b2l_watch_ends[] = {
	{ 0x1a893000u, "core data", B2L_WATCH_LONG }, { 0x1a873000u, "memory 0", B2L_WATCH_LONG }, { 0x1a883000u, "memory 1", B2L_WATCH_LONG },
	{ 0x1b1e3000u, "bus data", B2L_WATCH_LONG }, { 0x1b1d3000u, "secure", B2L_WATCH_LONG }, { 0x1ac83000u, "alive", B2L_WATCH_LONG },
	{ 0x1ac73000u, "modem's", B2L_WATCH_LONG }, { 0x1ac43000u, "cluster 0", B2L_WATCH_LONG }, { 0x1ac53000u, "cluster 1", B2L_WATCH_LONG },
	{ 0x1ac63000u, "gpu", B2L_WATCH_LONG / 3u }, { 0x1ac33000u, "core", B2L_WATCH_LONG }, { 0x1ac23000u, "core trex", B2L_WATCH_LONG },
	{ 0x1b943000u, "audio", B2L_WATCH_LONG }, { 0x1b993000u, "bus", B2L_WATCH_LONG }, { 0x1b8b3000u, "display", B2L_WATCH_LONG },
	{ 0x1b913000u, "dsp", B2L_WATCH_LONG }, { 0x1b953000u, "fsys0", B2L_WATCH_LONG }, { 0x1b963000u, "fsys1", B2L_WATCH_LONG },
	{ 0x1b933000u, "g2d", B2L_WATCH_LONG }, { 0x1b8e3000u, "isphq", B2L_WATCH_LONG }, { 0x1b8d3000u, "isplp", B2L_WATCH_LONG },
	{ 0x1b8c3000u, "isppre", B2L_WATCH_LONG }, { 0x1b903000u, "iva", B2L_WATCH_LONG }, { 0x1b923000u, "video", B2L_WATCH_LONG },
	{ 0x1b843000u, "mif0", B2L_WATCH_LONG }, { 0x1b853000u, "mif1", B2L_WATCH_LONG }, { 0x1b863000u, "mif2", B2L_WATCH_LONG },
	{ 0x1b873000u, "mif3", B2L_WATCH_LONG }, { 0x1b8f3000u, "npu", B2L_WATCH_LONG }, { 0x1b893000u, "peric0", B2L_WATCH_LONG },
	{ 0x1b8a3000u, "peric1", B2L_WATCH_LONG }, { 0x1b883000u, "peris", B2L_WATCH_LONG }, { 0x1b813000u, "bus 0", B2L_WATCH_LONG },
	{ 0x1b823000u, "bus 1", B2L_WATCH_LONG }, { 0x1b973000u, "sirex", B2L_WATCH_LONG }, { 0x1b803000u, "bus trex", B2L_WATCH_LONG },
	{ 0x1b983000u, "voice", B2L_WATCH_LONG },
};
#define B2L_WATCH_ENDS ((unsigned)(sizeof(b2l_watch_ends) / sizeof(b2l_watch_ends[0])))

struct b2l_watch_end_found {
	unsigned counted, set, refused; /* ends that counted already; that do since now; that did not take it */
};

/* Those that do not count yet. What is kept there from before is cleared by nobody: b2l_watch_said() is asked first. */
static inline struct b2l_watch_end_found
b2l_watch_start(const struct b2l_guard_io *io)
{
	struct b2l_watch_end_found f = { 0, 0, 0 };

	for (unsigned i = 0; i < B2L_WATCH_ENDS; i++) {
		const struct b2l_watch_end *const e = &b2l_watch_ends[i];

		if ((io->read(io->ctx, e->at + B2L_WATCH_ON) & 1u) && io->read(io->ctx, e->at + B2L_WATCH_TIME) == e->time) {
			f.counted++;
			continue;
		}
		io->write(io->ctx, e->at + B2L_WATCH_TIME, e->time);
		io->write(io->ctx, e->at + B2L_WATCH_ON, 1);
		if ((io->read(io->ctx, e->at + B2L_WATCH_ON) & 1u) && io->read(io->ctx, e->at + B2L_WATCH_TIME) == e->time) {
			f.set++;
		} else {
			f.refused++;
		}
	}
	return f;
}

struct b2l_watch_said {
	const char *end, *kind, *why;
	uint64_t address;
	uint32_t info, more;
};

/* What the next end from *from on keeps; false: none left. *from is a number that starts at 0. */
static inline bool
b2l_watch_next(const struct b2l_guard_io *io, unsigned *from, struct b2l_watch_said *said)
{
	static const char *const kinds[4] = { "a read asked for", "a write asked for", "a read's answer", "a write's answer" };
	static const char *const why[8] = { "refused", "no such address", "not supported", "NO POWER THERE", "unknown", "unknown",
		                            "NO ANSWER IN TIME", "unknown" };

	while (*from < B2L_WATCH_ENDS * 4u) {
		const struct b2l_watch_end *const e = &b2l_watch_ends[*from / 4u];
		const unsigned kind = *from % 4u;
		const uint32_t info = io->read(io->ctx, e->at + kind * 0x20u + 0x8u);

		(*from)++;
		if (info & B2L_WATCH_HAPPENED) {
			said->end = e->name;
			said->kind = kinds[kind];
			said->why = why[info >> 28 & 7u];
			said->address = io->read(io->ctx, e->at + kind * 0x20u + 0x10u) |
			    (uint64_t)(io->read(io->ctx, e->at + kind * 0x20u + 0x14u) & 0xfu) << 32;
			said->info = info;
			said->more = io->read(io->ctx, e->at + kind * 0x20u + 0x18u);
			return true;
		}
	}
	return false;
}

/* ---- The two temperature units. Only read: is their own switch-off armed, at which temperature, and what is it now. */
#define B2L_TMU_CPUS            0x10090000u
#define B2L_TMU_REST            0x100a0000u

struct b2l_tmu_state {
	bool on, trips;
	int now_c, hottest_c;   /* of the sensor asked for; its highest mark */
	uint32_t control;
};

/* The unit's number for a temperature, back to degrees: known at 25 (and at 85, when bit 23 of its first word says so). */
static inline int
b2l_tmu_degrees(uint32_t trim, bool two, uint32_t code)
{
	const int e1 = (int)(trim & 0x1ffu), e2 = (int)(trim >> 9 & 0x1ffu);

	if (code == 0) {
		return -1;
	}
	return two && e2 > e1 ? ((int)code - e1) * 60 / (e2 - e1) + 25 : (int)code - e1 + 25;
}

static inline struct b2l_tmu_state
b2l_tmu_look(const struct b2l_guard_io *io, uint32_t unit, unsigned sensor)
{
	struct b2l_tmu_state s;
	const uint32_t trim = io->read(io->ctx, unit + sensor * 4u);
	const bool two = io->read(io->ctx, unit) >> 23 & 1u;
	const uint32_t now = io->read(io->ctx, unit + 0x84u + sensor / 2u * 4u) >> (sensor % 2u * 16u) & 0x1ffu;

	s.control = io->read(io->ctx, unit + 0x50u);
	s.on = s.control & 1u;
	s.trips = s.control >> 12 & 1u;
	s.now_c = b2l_tmu_degrees(trim, two, now);
	s.hottest_c = b2l_tmu_degrees(trim, two, io->read(io->ctx, unit + 0xd0u + sensor * 0x50u) >> 16 & 0x1ffu);
	return s;
}

/* ---- The battery's voltage falls: the power chip's line halves the clocks for a moment. Its own mark is register 0x15 of the power
 * chip (B2LMali.cpp); these are the four that listen. The GPU's only with its block on; b2l_gpu_power.h keeps it across that. */
#define B2L_DROOP_PIN           0x10430060u     /* gpp3: four bits a pin, the fifth is the line's */
#define B2L_DROOP_PIN_MASK      (0xfu << 16)
#define B2L_DROOP_PULL          0x10430068u
#define B2L_DROOP_CHIP          0x15u
#define B2L_DROOP_CHIP_MASK     0xf8u
#define B2L_DROOP_CHIP_VALUE    0xa0u

static const uint32_t b2l_droop_at[4] = { 0x1d020840u, 0x1d030830u, 0x1d120838u, 0x18400824u }; /* A55, A75, M4, GPU */

static inline bool
b2l_droop_armed(const struct b2l_guard_io *io)
{
	bool all = (io->read(io->ctx, B2L_DROOP_PIN) & B2L_DROOP_PIN_MASK) == B2L_DROOP_PIN_MASK;

	for (unsigned i = 0; i < 4; i++) {
		all = all && (io->read(io->ctx, b2l_droop_at[i]) & (i == 0 ? 0x01u : 0x81u)) == 1u;
	}
	return all;
}

static inline bool
b2l_droop_arm(const struct b2l_guard_io *io)
{
	io->write(io->ctx, B2L_DROOP_PULL, io->read(io->ctx, B2L_DROOP_PULL) & ~B2L_DROOP_PIN_MASK);
	io->write(io->ctx, B2L_DROOP_PIN, io->read(io->ctx, B2L_DROOP_PIN) | B2L_DROOP_PIN_MASK);
	for (unsigned i = 1; i < 4; i++) {
		io->write(io->ctx, b2l_droop_at[i], io->read(io->ctx, b2l_droop_at[i]) & ~0x80u);
	}
	for (unsigned i = 0; i < 4; i++) {
		io->write(io->ctx, b2l_droop_at[i], io->read(io->ctx, b2l_droop_at[i]) | 1u);
	}
	return b2l_droop_armed(io);
}

/* ---- The 2 MB cache before the memory. The power firmware switches it, on a channel of its own; the first word: what, 1: set it,
 * and to what. */
#define B2L_LLC_CHANNEL         10u
#define B2L_LLC_STATE           0x1a0000a8u
#define B2L_LLC_STATE_OFF       (1u << 9)
#define B2L_LLC_EMPTY           0x0001u
#define B2L_LLC_ASK_WHOSE       0x0002u
#define B2L_LLC_ASK_ON          0x0003u
#define B2L_LLC_ON              0x1043u
#define B2L_LLC_WHOSE(w)        (0x1002u | (uint32_t)(w) << 6)
#define B2L_LLC_SMALL_AND_MIDDLE 1u     /* the A55 and the A75: stock's */

/* The answer's second word: 0 it did it, and the data beside it. */
static inline unsigned
b2l_llc_error(uint32_t word)
{
	return word >> 13 & 7u;
}
static inline unsigned
b2l_llc_data(uint32_t word)
{
	return word >> 6 & 0x3fu;
}

/* ---- Why the chip started: the PMU's word, which whoever restarts it on purpose sets to 0 before. */
#define B2L_RST_WATCHDOG        (1u << 24)
#define B2L_RST_WATCHDOG_2      (1u << 23)
#define B2L_RST_PROGRAM         (1u << 29)      /* boot 184, after TWRP's `reboot' */

static inline const char *
b2l_reset_cause(uint32_t word)
{
	return word & B2L_RST_WATCHDOG ? "THE WATCHDOG: nobody ran the phone any more" : word & B2L_RST_WATCHDOG_2 ? "the other watchdog" :
	       word == 0 || (word & B2L_RST_PROGRAM) ? "asked for" : "something else";
}

/* The power chip's own two words, 0x10 why it switched on and 0x11 why it had gone off, a name for each bit that is set, a space
 * before each. Only read: who clears the second is the stock kernel and the boot chain. */
#define B2L_POWER_ON_WHY        0x10u
#define B2L_POWER_OFF_WHY       0x11u

static inline void
b2l_power_why(uint8_t word, bool off, char *text, unsigned size)
{
	static const char *const names[2][8] = {
		{ "the key", "the test jig", "a charger", "the reset keys", "alarm 1", "alarm 2", "a short loss of power", "its own watchdog" },
		{ "0", "ITS OWN HEAT", "a time that ran out", "a supply that failed", "told to", "5", "6", "THE BATTERY'S VOLTAGE" },
	};
	unsigned n = 0;

	for (unsigned bit = 0; bit < 8; bit++) {
		const char *from = names[off][bit];
		unsigned length = 0;

		if ((word >> bit & 1u) == 0) {
			continue;
		}
		while (from[length] != '\0') {
			length++;
		}
		if (n + length + 3 > size) {
			break;
		}
		if (n != 0) {
			text[n++] = ',';
		}
		text[n++] = ' ';
		while (length-- > 0) {
			text[n++] = *from++;
		}
	}
	if (size != 0) {
		text[n] = '\0';
	}
}
#endif
