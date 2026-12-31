/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * S10 port, round 177: a memory card in the phone's tray, spoken to through the Exynos 9820's third DesignWare controller
 * (DWMMC2 at 0x13D00000, which has nothing else on it). What is said here is the SD association's public "Physical Layer
 * Simplified Specification" and the controller's registers; the wires to the phone are in b2l_sd.c.
 *
 * Four data wires at 2.8 V, 25 MHz, and 50 MHz ("high speed") for the cards that have it: 12 and 23 MB/s at most. The 1.8 V modes
 * need the wires' supply changed under a running card and a search for the right moment to listen: not done.
 *
 * Every wait here has an end, and every one of them also ends when the tray comes out.
 *
 * No kernel types: tests/test_sd.py compiles this file as it is, with a controller and cards of its own.
 */
#ifndef B2L_SD_H
#define B2L_SD_H
#include <stdbool.h>
#include <stdint.h>

#define B2L_SD_SECTOR           512u
#define B2L_SD_MOST             (128u * 1024u)          /* in one command: 32 pieces of the controller's list */
#define B2L_SD_PIECE            4096u
#define B2L_SD_LIST_WORDS       8u                      /* one piece, for a controller with addresses of 64 bits */

/* the controller */
#define SD_CTRL                 0x000
#define  SD_CTRL_RESETS         7u                      /* itself, its queue, its reader of memory: each clears by itself */
#define  SD_CTRL_LISTS          (1u << 25)              /* data goes by the list in memory */
#define SD_PWREN                0x004
#define SD_CLKDIV               0x008
#define SD_CLKSRC               0x00c
#define SD_CLKENA               0x010
#define  SD_CLKENA_ON           1u
#define  SD_CLKENA_REST         (1u << 16)              /* stops by itself when nothing is said */
#define SD_TMOUT                0x014
#define SD_CTYPE                0x018
#define SD_BLKSIZ               0x01c
#define SD_BYTCNT               0x020
#define SD_INTMASK              0x024
#define SD_CMDARG               0x028
#define SD_CMD                  0x02c
#define  SD_CMD_START           (1u << 31)
#define  SD_CMD_HOLD            (1u << 29)
#define  SD_CMD_CLOCK           (1u << 21)              /* no command: takes over the clock's three registers */
#define  SD_CMD_INIT            (1u << 15)              /* 80 clocks first */
#define  SD_CMD_STOPS           (1u << 14)
#define  SD_CMD_AFTER           (1u << 13)              /* once the data before it is over */
#define  SD_CMD_AUTO_STOP       (1u << 12)
#define  SD_CMD_OUT             (1u << 10)
#define  SD_CMD_DATA            (1u << 9)
#define  SD_CMD_CRC             (1u << 8)
#define  SD_CMD_LONG            (1u << 7)
#define  SD_CMD_ANSWER          (1u << 6)
#define SD_RESP0                0x030
#define SD_RINTSTS              0x044
#define  SD_INT_COMMAND         (1u << 2)
#define  SD_INT_DATA            (1u << 3)
#define  SD_INT_NO_ANSWER       (1u << 8)
#define  SD_INT_WRONG           0x1142u                 /* the answer: its bits, its check, none, the registers were taken */
#define  SD_INT_DATA_WRONG      0xae80u                 /* the data: its check, late, starved, the queue, its first and last bits */
#define  SD_INT_STOPPED         (1u << 14)
#define SD_STATUS               0x048
#define  SD_STATUS_BUSY         (1u << 9)               /* the card holds its first data wire down */
#define SD_FIFOTH               0x04c
#define SD_VERID                0x06c
#define SD_HCON                 0x070
#define SD_UHS                  0x074
#define SD_BMOD                 0x080
#define  SD_BMOD_RESET          1u
#define  SD_BMOD_ON             0x82u                   /* on, and in bursts of a fixed length */
#define SD_PLDMND               0x084
#define SD_LIST                 0x088                   /* and 0x08c */
#define SD_LIST_STATUS          0x090
#define  SD_LIST_DONE           3u
#define  SD_LIST_WRONG          0x0234u
#define SD_LIST_INTS            0x094
/* Samsung's own */
#define SD_CLKSEL               0x0a8
#define  SD_CLKSEL_TIMING       0x07c70007u
#define  SD_CLKSEL_SLOW         0x03020000u             /* the phone's device tree: a quarter of what comes in, driven at 2, heard at 0 */
#define SD_HOLD_CLOCK           0x0b0
#define  SD_HOLD_LETS_GO        (1u << 4)               /* the block may say it needs no clock */
#define SD_BURST                0x0b4
#define SD_STROBE               0x180
#define SD_QUARTER              4u

/* one piece of the list */
#define SD_PIECE_QUIET          (1u << 1)
#define SD_PIECE_LAST           (1u << 2)
#define SD_PIECE_FIRST          (1u << 3)
#define SD_PIECE_CHAIN          (1u << 4)
#define SD_PIECE_ITS            (1u << 31)              /* the controller's */

/* the card's answer to most commands: any of these is a no (a locked card says so all the time: apart) */
#define SD_CARD_WRONG           0xfdf98008u
#define SD_CARD_LOCKED          (1u << 25)
#define SD_CARD_STATE(r)        ((r) >> 9 & 15u)
#define SD_CARD_READY           (1u << 8)
#define SD_TRAN                 4u

struct b2l_sd_io {
	void *ctx;
	uint32_t (*rd)(void *ctx, uint32_t reg);
	void (*wr)(void *ctx, uint32_t reg, uint32_t v);
	void (*wait_us)(void *ctx, unsigned us);
	void (*wait_ms)(void *ctx, unsigned ms);        /* asleep */
	bool (*clock)(void *ctx, unsigned hz);          /* what comes into the controller; the card's own is stopped meanwhile */
	bool (*there)(void *ctx);                       /* the tray is in */
	void (*memory)(void *ctx, bool before, bool out, uint32_t bytes); /* the list and that much data: seen by both sides */
	volatile uint32_t *list;                        /* B2L_SD_MOST / B2L_SD_PIECE pieces */
	uint64_t list_pa, data_pa;                      /* data_pa: B2L_SD_MOST bytes, page aligned */
	const uint8_t *data;
};

struct b2l_sd_card {
	uint32_t id[4];                                 /* who made it, its name, its number */
	uint64_t sectors;
	uint32_t address;                               /* what it answers to, in the high half */
	uint32_t last;                                  /* its last answer, for the log */
	bool blocks;                                    /* told the number of a sector, not of a byte */
	bool fast, locked, read_only;
	unsigned khz, wrong;
};

enum b2l_sd_answer { B2L_SD_OK, B2L_SD_GONE, B2L_SD_SILENT, B2L_SD_NO, B2L_SD_DATA, B2L_SD_STUCK, B2L_SD_UNKNOWN };

static inline const char *
b2l_sd_says(enum b2l_sd_answer a)
{
	static const char *const says[] = { "ready", "the tray came out", "nobody answers", "the card says no", "its data did not come",
		"the controller does not move", "not a card this can use" };
	return says[a];
}

static inline void
b2l_sd_or(const struct b2l_sd_io *io, uint32_t reg, uint32_t clear, uint32_t set)
{
	io->wr(io->ctx, reg, (io->rd(io->ctx, reg) & ~clear) | set);
}

/* until (register & mask) == value, `most' looks `us' apart */
static inline enum b2l_sd_answer
b2l_sd_until(const struct b2l_sd_io *io, uint32_t reg, uint32_t mask, uint32_t value, unsigned most, unsigned us)
{
	for (unsigned i = 0; i < most; i++) {
		if ((io->rd(io->ctx, reg) & mask) == value) {
			return B2L_SD_OK;
		}
		if (!io->there(io->ctx)) {
			return B2L_SD_GONE;
		}
		if (us >= 1000) {
			io->wait_ms(io->ctx, us / 1000);
		} else {
			io->wait_us(io->ctx, us);
		}
	}
	return (io->rd(io->ctx, reg) & mask) == value ? B2L_SD_OK : B2L_SD_STUCK;
}

/* the queue, the reader of memory and (all) the controller itself, from their reset */
static inline enum b2l_sd_answer
b2l_sd_afresh(const struct b2l_sd_io *io, bool all)
{
	const uint32_t what = all ? SD_CTRL_RESETS : SD_CTRL_RESETS & ~1u;

	b2l_sd_or(io, SD_CTRL, 0, what);
	const enum b2l_sd_answer a = b2l_sd_until(io, SD_CTRL, what, 0, 2000, 10);
	b2l_sd_or(io, SD_BMOD, SD_BMOD_ON, SD_BMOD_RESET);
	io->wr(io->ctx, SD_RINTSTS, 0xffffffffu);
	io->wr(io->ctx, SD_LIST_STATUS, 0xffffffffu);
	return a;
}

/* The clock's registers are taken over by a word in the command's place. */
static inline enum b2l_sd_answer
b2l_sd_clock_word(const struct b2l_sd_io *io)
{
	io->wr(io->ctx, SD_CMDARG, 0);
	io->wr(io->ctx, SD_CMD, SD_CMD_START | SD_CMD_CLOCK | SD_CMD_AFTER | SD_CMD_HOLD);
	return b2l_sd_until(io, SD_CMD, SD_CMD_START, 0, 5000, 20);
}

/* The card's clock: 400 (390), 25000 or 50000 kHz. It stands still while what it is made of changes. */
static inline enum b2l_sd_answer
b2l_sd_clock(const struct b2l_sd_io *io, unsigned khz)
{
	const unsigned in = khz > 25000 ? 50000 : 25000;
	const unsigned half = khz >= in ? 0 : (in + 2 * khz - 1) / (2 * khz);
	enum b2l_sd_answer a;

	io->wr(io->ctx, SD_CLKENA, 0);
	io->wr(io->ctx, SD_CLKSRC, 0);
	if ((a = b2l_sd_clock_word(io)) != B2L_SD_OK) {
		return a;
	}
	if (!io->clock(io->ctx, in * 1000 * SD_QUARTER)) {
		return B2L_SD_STUCK;
	}
	io->wr(io->ctx, SD_CLKDIV, half);
	if ((a = b2l_sd_clock_word(io)) != B2L_SD_OK) {
		return a;
	}
	io->wr(io->ctx, SD_CLKENA, SD_CLKENA_ON | (khz > 400 ? SD_CLKENA_REST : 0));
	return b2l_sd_clock_word(io);
}

/* One command, its answer in r (four words for a long one; bit n of the card's register is bit n here). */
#define B2L_SD_R1               (SD_CMD_ANSWER | SD_CMD_CRC)
#define B2L_SD_R2               (SD_CMD_ANSWER | SD_CMD_CRC | SD_CMD_LONG)
#define B2L_SD_R3               SD_CMD_ANSWER
static inline enum b2l_sd_answer
b2l_sd_command(const struct b2l_sd_io *io, unsigned index, uint32_t argument, uint32_t how, uint32_t r[4])
{
	enum b2l_sd_answer a;

	io->wr(io->ctx, SD_RINTSTS, 0xffffffffu);
	io->wr(io->ctx, SD_CMDARG, argument);
	io->wr(io->ctx, SD_CMD, SD_CMD_START | SD_CMD_HOLD | how | index);
	if ((a = b2l_sd_until(io, SD_CMD, SD_CMD_START, 0, 5000, 20)) != B2L_SD_OK ||
	    (a = b2l_sd_until(io, SD_RINTSTS, SD_INT_COMMAND, SD_INT_COMMAND, 5000, 20)) != B2L_SD_OK) {
		return a;
	}
	const uint32_t seen = io->rd(io->ctx, SD_RINTSTS) & SD_INT_WRONG;
	if (seen != 0) {
		return (seen & SD_INT_NO_ANSWER) != 0 ? B2L_SD_SILENT : B2L_SD_DATA;
	}
	for (unsigned i = 0; r != NULL && i < ((how & SD_CMD_LONG) != 0 ? 4u : 1u); i++) {
		r[i] = io->rd(io->ctx, SD_RESP0 + 4 * i);
	}
	return B2L_SD_OK;
}

/* the same for an answer with the card's state in it */
static inline enum b2l_sd_answer
b2l_sd_ask(const struct b2l_sd_io *io, struct b2l_sd_card *c, unsigned index, uint32_t argument, uint32_t how)
{
	const enum b2l_sd_answer a = b2l_sd_command(io, index, argument, B2L_SD_R1 | how, &c->last);

	return a != B2L_SD_OK ? a : (c->last & SD_CARD_WRONG) != 0 ? B2L_SD_NO : B2L_SD_OK;
}

/* a command of the SD cards' own */
static inline enum b2l_sd_answer
b2l_sd_ask_own(const struct b2l_sd_io *io, struct b2l_sd_card *c, unsigned index, uint32_t argument)
{
	const enum b2l_sd_answer a = b2l_sd_ask(io, c, 55, c->address, 0);

	return a != B2L_SD_OK ? a : b2l_sd_ask(io, c, index, argument, 0);
}

/* Until the card has let go of its wire and is where it takes the next command. */
static inline enum b2l_sd_answer
b2l_sd_settled(const struct b2l_sd_io *io, struct b2l_sd_card *c)
{
	enum b2l_sd_answer a = b2l_sd_until(io, SD_STATUS, SD_STATUS_BUSY, 0, 1000, 1000);

	for (unsigned i = 0; a == B2L_SD_OK && i < 1000; i++) {
		a = b2l_sd_ask(io, c, 13, c->address, 0);
		if (a != B2L_SD_OK || ((c->last & SD_CARD_READY) != 0 && SD_CARD_STATE(c->last) == SD_TRAN)) {
			return a;
		}
		io->wait_ms(io->ctx, 1);
	}
	return a == B2L_SD_OK ? B2L_SD_STUCK : a;
}

/* A command with data, by the list in memory: `bytes' of them in blocks of `block'. The caller keeps to B2L_SD_MOST. */
static inline enum b2l_sd_answer
b2l_sd_data(const struct b2l_sd_io *io, struct b2l_sd_card *c, unsigned index, uint32_t argument, uint32_t block, uint32_t bytes, bool out, bool stop)
{
	const unsigned pieces = (bytes + B2L_SD_PIECE - 1) / B2L_SD_PIECE;
	enum b2l_sd_answer a = b2l_sd_afresh(io, false);

	if (a != B2L_SD_OK) {
		return a;
	}
	for (unsigned i = 0; i < pieces; i++) {
		volatile uint32_t *const p = io->list + i * B2L_SD_LIST_WORDS;
		const uint64_t at = io->data_pa + i * B2L_SD_PIECE, next = io->list_pa + (i + 1) * B2L_SD_LIST_WORDS * 4;
		const bool last = i + 1 == pieces;

		p[0] = SD_PIECE_ITS | (i == 0 ? SD_PIECE_FIRST : 0) | (last ? SD_PIECE_LAST : SD_PIECE_CHAIN | SD_PIECE_QUIET);
		p[1] = p[3] = 0;
		p[2] = last ? bytes - i * B2L_SD_PIECE : B2L_SD_PIECE;
		p[4] = (uint32_t)at;
		p[5] = (uint32_t)(at >> 32);
		p[6] = last ? 0 : (uint32_t)next;
		p[7] = last ? 0 : (uint32_t)(next >> 32);
	}
	io->memory(io->ctx, true, out, bytes);
	io->wr(io->ctx, SD_LIST, (uint32_t)io->list_pa);
	io->wr(io->ctx, SD_LIST + 4, (uint32_t)(io->list_pa >> 32));
	b2l_sd_or(io, SD_CTRL, 0, SD_CTRL_LISTS);
	b2l_sd_or(io, SD_BMOD, 0, SD_BMOD_ON);
	io->wr(io->ctx, SD_BLKSIZ, block);
	io->wr(io->ctx, SD_BYTCNT, bytes);
	io->wr(io->ctx, SD_PLDMND, 1);
	a = b2l_sd_ask(io, c, index, argument, SD_CMD_DATA | SD_CMD_AFTER | (out ? SD_CMD_OUT : 0) | (stop ? SD_CMD_AUTO_STOP : 0));
	/* the controller itself calls a card that is late (335 ms at 50 MHz, twice that at 25), so this end is for one that hangs */
	for (unsigned ms = 0; a == B2L_SD_OK; ms++) {
		const uint32_t seen = io->rd(io->ctx, SD_RINTSTS), list = io->rd(io->ctx, SD_LIST_STATUS);

		if ((seen & SD_INT_DATA_WRONG) != 0 || (list & SD_LIST_WRONG) != 0) {
			a = B2L_SD_DATA;
		} else if ((seen & SD_INT_DATA) != 0 && (list & SD_LIST_DONE) != 0 && (!stop || (seen & SD_INT_STOPPED) != 0)) {
			break;
		} else if (!io->there(io->ctx)) {
			a = B2L_SD_GONE;
		} else if (ms >= 2000) {
			a = B2L_SD_STUCK;
		} else {
			io->wait_ms(io->ctx, 1);
		}
	}
	b2l_sd_or(io, SD_CTRL, SD_CTRL_LISTS, 0);
	b2l_sd_or(io, SD_BMOD, SD_BMOD_ON, 0);
	io->memory(io->ctx, false, out, bytes);
	if (a == B2L_SD_OK && out) {
		a = b2l_sd_settled(io, c);
	} else if (a != B2L_SD_OK && a != B2L_SD_GONE) {
		/* whatever it was in the middle of, it leaves; what it answers to this is of no use */
		(void)b2l_sd_afresh(io, false);
		if (stop) {
			(void)b2l_sd_command(io, 12, 0, B2L_SD_R1 | SD_CMD_STOPS, NULL);
		}
		(void)b2l_sd_afresh(io, false);
		(void)b2l_sd_settled(io, c);
	}
	return a;
}

static inline uint32_t
b2l_sd_bits(const uint32_t r[4], unsigned high, unsigned low)
{
	const uint64_t two = (uint64_t)(low / 32 < 3 ? r[low / 32 + 1] : 0) << 32 | r[low / 32];

	return (uint32_t)(two >> low % 32) & (uint32_t)((1ull << (high - low + 1)) - 1);
}

/* Its size, from its description (CSD): the first form for up to 2 GB, the second up to 2 TB. The third (more) is not known here. */
static inline bool
b2l_sd_size(const uint32_t csd[4], bool blocks, uint64_t *sectors)
{
	const uint32_t form = b2l_sd_bits(csd, 127, 126);

	if (form == 1 && blocks) {
		*sectors = ((uint64_t)b2l_sd_bits(csd, 69, 48) + 1) * 1024;
		return true;
	}
	if (form == 0 && !blocks) {
		const uint32_t length = b2l_sd_bits(csd, 83, 80);

		*sectors = length < 9 || length > 11 ? 0 : ((uint64_t)b2l_sd_bits(csd, 73, 62) + 1) << (b2l_sd_bits(csd, 49, 47) + 2 + length - 9);
		return *sectors != 0;
	}
	return false;
}

/* The controller by itself, before a card has its supply. False: it is not the one this was written for. */
static inline bool
b2l_sd_begin(const struct b2l_sd_io *io)
{
	const uint32_t built = io->rd(io->ctx, SD_HCON), wide = built >> 7 & 7;         /* 1: words of 32 bits in the queue, 2: of 64 */

	if ((built >> 27 & 1) == 0 || (wide != 1 && wide != 2) || b2l_sd_afresh(io, true) != B2L_SD_OK) {
		return false;
	}
	io->wr(io->ctx, SD_INTMASK, 0);                 /* its line is not taken: what happened is read */
	io->wr(io->ctx, SD_LIST_INTS, SD_LIST_DONE);
	io->wr(io->ctx, SD_TMOUT, 0xffffffffu);
	/* 64 places in the queue, 16 (of the small words: 8) at a time */
	io->wr(io->ctx, SD_FIFOTH, wide == 2 ? 3u << 28 | 15u << 16 | 48u : 2u << 28 | 7u << 16 | 56u);
	io->wr(io->ctx, SD_CTYPE, 0);
	io->wr(io->ctx, SD_UHS, 0);
	b2l_sd_or(io, SD_BURST, 1u << 31, 0);
	b2l_sd_or(io, SD_STROBE, 0, 1u << 7);
	b2l_sd_or(io, SD_CLKSEL, SD_CLKSEL_TIMING | 1u << 30 | 1u << 19, SD_CLKSEL_SLOW);
	b2l_sd_or(io, SD_HOLD_CLOCK, SD_HOLD_LETS_GO, 0);
	b2l_sd_or(io, SD_PWREN, 0, 1);
	return true;
}

/* and as it is left: its clock let go */
static inline void
b2l_sd_end(const struct b2l_sd_io *io)
{
	io->wr(io->ctx, SD_CLKENA, 0);
	(void)b2l_sd_clock_word(io);
	b2l_sd_or(io, SD_PWREN, 1, 0);
	b2l_sd_or(io, SD_HOLD_CLOCK, 0, SD_HOLD_LETS_GO);
}

/* A card that has just got its supply: who it is and how big, and its fastest way of the ones used here (slow: it got 50 MHz wrong before). */
static inline enum b2l_sd_answer
b2l_sd_meet(const struct b2l_sd_io *io, struct b2l_sd_card *c, bool slow)
{
	uint32_t r[4] = { 0 };
	enum b2l_sd_answer a;

	*c = (struct b2l_sd_card){ .khz = 400 };
	if ((a = b2l_sd_clock(io, 400)) != B2L_SD_OK) {
		return a;
	}
	io->wait_ms(io->ctx, 2);
	if ((a = b2l_sd_command(io, 0, 0, SD_CMD_INIT | SD_CMD_STOPS, NULL)) != B2L_SD_OK) {
		return a;
	}
	io->wait_ms(io->ctx, 1);
	/* one from before 2006 does not know the question, and is no worse for it */
	a = b2l_sd_command(io, 8, 0x1aa, B2L_SD_R1, r);
	if (a != B2L_SD_OK && a != B2L_SD_SILENT) {
		return a;
	}
	const bool newer = a == B2L_SD_OK;
	if (newer && (r[0] & 0xfff) != 0x1aa) {
		return B2L_SD_UNKNOWN;
	}
	/* 2.7 to 2.9 V, and big ones are welcome; up to a second and a half until it is awake. Nobody there: a tray with the SIM alone */
	for (unsigned i = 0;; i++) {
		a = b2l_sd_command(io, 55, 0, B2L_SD_R1, r);
		if (a == B2L_SD_OK) {
			a = b2l_sd_command(io, 41, 0x18000u | (newer ? 1u << 30 : 0), B2L_SD_R3, r);
		}
		if (a != B2L_SD_OK) {
			return a;
		}
		if ((r[0] & 1u << 31) != 0) {
			break;
		}
		if (i >= 150) {
			return B2L_SD_STUCK;
		}
		io->wait_ms(io->ctx, 10);
	}
	if ((r[0] & 0x18000u) == 0) {
		return B2L_SD_UNKNOWN;
	}
	c->blocks = (r[0] & 1u << 30) != 0;
	if ((a = b2l_sd_command(io, 2, 0, B2L_SD_R2, c->id)) != B2L_SD_OK || (a = b2l_sd_command(io, 3, 0, B2L_SD_R1, r)) != B2L_SD_OK) {
		return a;
	}
	c->address = r[0] & 0xffff0000u;
	if (c->address == 0) {
		return B2L_SD_UNKNOWN;
	}
	if ((a = b2l_sd_command(io, 9, c->address, B2L_SD_R2, r)) != B2L_SD_OK) {
		return a;
	}
	if (!b2l_sd_size(r, c->blocks, &c->sectors)) {
		return B2L_SD_UNKNOWN;
	}
	c->read_only = b2l_sd_bits(r, 13, 12) != 0;
	const bool switches = (b2l_sd_bits(r, 95, 84) >> 10 & 1) != 0;

	if ((a = b2l_sd_ask(io, c, 7, c->address, 0)) != B2L_SD_OK) {
		return a;
	}
	c->locked = (c->last & SD_CARD_LOCKED) != 0;
	if (c->locked) {
		return B2L_SD_UNKNOWN;                  /* by a password somebody gave it */
	}
	if ((a = b2l_sd_ask_own(io, c, 6, 2)) != B2L_SD_OK) {
		return a;
	}
	io->wr(io->ctx, SD_CTYPE, 1);
	if (!c->blocks && (a = b2l_sd_ask(io, c, 16, B2L_SD_SECTOR, 0)) != B2L_SD_OK) {
		return a;
	}
	if ((a = b2l_sd_clock(io, 25000)) != B2L_SD_OK) {
		return a;
	}
	c->khz = 25000;
	/* asked whether it has it, then told; one that will not stays at 25 MHz */
	if (switches && !slow && b2l_sd_data(io, c, 6, 0x00fffff1u, 64, 64, false, false) == B2L_SD_OK && (io->data[13] & 2) != 0 &&
	    b2l_sd_data(io, c, 6, 0x80fffff1u, 64, 64, false, false) == B2L_SD_OK && (io->data[16] & 15) == 1) {
		io->wait_us(io->ctx, 10);
		if ((a = b2l_sd_clock(io, 50000)) != B2L_SD_OK) {
			return a;
		}
		c->khz = 50000;
		c->fast = true;
	}
	return io->there(io->ctx) ? B2L_SD_OK : B2L_SD_GONE;
}

/*
 * `count' sectors from `sector' on, from or to the data's place in memory. Three tries; what comes wrong twice at 50 MHz goes on at 25.
 */
static inline enum b2l_sd_answer
b2l_sd_move(const struct b2l_sd_io *io, struct b2l_sd_card *c, uint64_t sector, uint32_t count, bool out)
{
	enum b2l_sd_answer a = B2L_SD_NO;

	if (count == 0 || count > B2L_SD_MOST / B2L_SD_SECTOR || sector >= c->sectors || count > c->sectors - sector || (out && c->read_only)) {
		return B2L_SD_NO;
	}
	const uint32_t at = (uint32_t)(c->blocks ? sector : sector * B2L_SD_SECTOR);
	const bool many = count > 1;
	for (unsigned tries = 0; tries < 3; tries++) {
		a = b2l_sd_data(io, c, (out ? 24u : 17u) + (many ? 1u : 0), at, B2L_SD_SECTOR, count * B2L_SD_SECTOR, out, many);
		if (a == B2L_SD_OK || a == B2L_SD_GONE) {
			break;
		}
		c->wrong++;
		if (a == B2L_SD_DATA && c->wrong >= 2 && c->khz > 25000) {
			if (b2l_sd_clock(io, 25000) != B2L_SD_OK) {
				return B2L_SD_STUCK;
			}
			c->khz = 25000;
		}
	}
	return a;
}

/* What is on it: the whole card or its first partition, by what the first sector of each says. */
struct b2l_sd_volume { uint64_t first, sectors; const char *kind; };

static inline uint32_t
b2l_sd_le32(const uint8_t *p)
{
	return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static inline bool
b2l_sd_is(const uint8_t *p, const char *name)
{
	for (unsigned i = 0; i < 8; i++) {
		if (p[i] != (uint8_t)name[i]) {
			return false;
		}
	}
	return true;
}

static inline const char *
b2l_sd_kind(const uint8_t s[B2L_SD_SECTOR])
{
	return s[510] != 0x55 || s[511] != 0xaa ? NULL : b2l_sd_is(s + 3, "EXFAT   ") ? "exFAT" : b2l_sd_is(s + 82, "FAT32   ") ? "FAT32" :
	       b2l_sd_is(s + 54, "FAT16   ") || b2l_sd_is(s + 54, "FAT12   ") ? "FAT16" : NULL;
}

/* From the card's first sector. True with kind NULL: a partition, whose own first sector is to be shown to b2l_sd_kind. */
static inline bool
b2l_sd_volume_find(const uint8_t s[B2L_SD_SECTOR], uint64_t sectors, struct b2l_sd_volume *v)
{
	*v = (struct b2l_sd_volume){ .sectors = sectors, .kind = b2l_sd_kind(s) };
	if (v->kind != NULL) {
		return true;
	}
	v->sectors = 0;
	if (s[510] != 0x55 || s[511] != 0xaa) {
		return false;
	}
	for (unsigned i = 0; i < 4; i++) {
		const uint8_t *const p = s + 446 + 16 * i;
		const uint64_t first = b2l_sd_le32(p + 8), n = b2l_sd_le32(p + 12);

		if ((p[4] == 0x07 || p[4] == 0x0b || p[4] == 0x0c || p[4] == 0x06 || p[4] == 0x0e) && first != 0 && n != 0 && first < sectors &&
		    n <= sectors - first) {
			v->first = first;
			v->sectors = n;
			return true;
		}
	}
	return false;
}
#endif
