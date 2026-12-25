/* SPDX-License-Identifier: BSD-2-Clause
 * S10 port, round 151: the disk's link asleep between two pieces of work ("hibern8", MIPI UniPro's word for it).
 *
 * The phone's disk hangs on two fast serial lanes, and their transmitters, receivers and PLL were on from the first moment to
 * the last, a disk at work or not. Both sides can put the link away and take it back in well under a millisecond, with what
 * the disk holds, its cache too, untouched; Samsung's own kernel does it whenever nothing was asked for a while.
 *
 * The order, the vendor registers and their values are facts from Samsung's published driver for this chip (ufs-exynos.c,
 * ufs-cal-9820.c, ufshcd.c; GPL: nothing copied), the commands are UFSHCI's:
 *   to sleep: DME_HIBERNATE_ENTER, its end in the interrupt status and "PWR_LOCAL" beside it, then the analogue part put away
 *             (four registers, and three more at the fast speeds), then the reference and the UniPro clocks stopped;
 *   awake:    all that backwards; the receivers have to have caught the clock again before DME_HIBERNATE_EXIT.
 * Whether the link is the one these values are for is asked of it first (two lanes, fast both ways), and not guessed.
 *
 * No kernel types: everything goes through struct b2l_link_io, for the test's controller.
 */
#ifndef B2L_UFS_LINK_H
#define B2L_UFS_LINK_H
#include <stdbool.h>
#include <stdint.h>

/* UFSHCI */
#define B2L_LINK_IS             0x20
#define B2L_LINK_HCS            0x30
#define B2L_LINK_UICCMD         0x90
#define B2L_LINK_ARG1           0x94
#define B2L_LINK_ARG2           0x98
#define B2L_LINK_ARG3           0x9c
#define B2L_LINK_ENDED_EXIT     (1u << 5)
#define B2L_LINK_ENDED_ENTER    (1u << 6)
#define B2L_LINK_ENDED_COMMAND  (1u << 10)
#define B2L_LINK_READY          (1u << 3)       /* HCS: a command may be given */
#define B2L_LINK_LISTS          7u              /* HCS: the device and both lists are there */
#define B2L_LINK_LOCAL          1u              /* HCS bits 10:8 after a change of ours */
#define B2L_LINK_DME_GET        0x01u
#define B2L_LINK_DME_ENTER      0x17u
#define B2L_LINK_DME_EXIT       0x18u
#define B2L_LINK_LANES          0x1580u         /* the receiving lanes in use */
#define B2L_LINK_POWER_MODE     0x1571u
#define B2L_LINK_FAST           0x11u

/* the vendor's window (0x13d61100) */
#define B2L_LINK_CLOCK_STOP     0xb0
#define B2L_LINK_STOPPED        0x17u           /* the reference's way out, the reference, UniPro's two */
#define B2L_LINK_CLOCK_MAY      0xb4
#define B2L_LINK_MAY_STOP       0x8e0u          /* the bits that let each of the four be stopped */

#define B2L_LINK_LANE           0x400u          /* from one lane's analogue registers to the next's */
#define B2L_LINK_CAUGHT         0x7b8u          /* a lane's receiver has the clock: bit 3 */
#define B2L_LINK_TIMEOUT_US     500000u

struct b2l_link_io {
	void *ctx;
	uint32_t (*hci_read)(void *ctx, uint32_t at);
	void (*hci_write)(void *ctx, uint32_t at, uint32_t value);
	uint32_t (*vendor_read)(void *ctx, uint32_t at);
	void (*vendor_write)(void *ctx, uint32_t at, uint32_t value);
	uint32_t (*analogue_read)(void *ctx, uint32_t at);
	void (*analogue_write)(void *ctx, uint32_t at, uint32_t value);
	void (*wait_us)(void *ctx, uint32_t us);
};

enum b2l_link_end {
	B2L_LINK_OK, B2L_LINK_NOT_READY, B2L_LINK_NO_END, B2L_LINK_REFUSED, B2L_LINK_NOT_CAUGHT, B2L_LINK_OTHER
};

struct b2l_link_step {
	uint16_t at;
	uint8_t value;
	uint8_t lanes;                  /* 0: one register for both; else each lane's */
};

static const struct b2l_link_step b2l_link_away[] = {
	{ 0x558, 0x10, 1 }, { 0x568, 0x0a, 1 }, { 0x04, 0x08, 0 }, { 0x00, 0x86, 0 }, { 0x18, 0x60, 0 }, { 0x460, 0x08, 1 }, { 0x4e8, 0x01, 1 } };
static const struct b2l_link_step b2l_link_back[] = {
	{ 0x00, 0xc6, 0 }, { 0x04, 0x0c, 0 }, { 0x558, 0x00, 1 }, { 0x568, 0x00, 1 }, { 0x18, 0xe0, 0 }, { 0x4e8, 0x03, 1 }, { 0x460, 0x18, 1 } };

static inline void
b2l_link_analogue(const struct b2l_link_io *io, const struct b2l_link_step *s, unsigned n)
{
	for (unsigned i = 0; i < n; i++) {
		for (unsigned lane = 0; lane < (s[i].lanes ? 2u : 1u); lane++) {
			io->analogue_write(io->ctx, s[i].at + lane * B2L_LINK_LANE, s[i].value);
		}
	}
}

/* One command to the link and the end it has: `ends' in the interrupt status, taken away again. The third word is the answer. */
static inline enum b2l_link_end
b2l_link_command(const struct b2l_link_io *io, uint32_t command, uint32_t arg1, uint32_t ends, uint32_t *answer)
{
	uint32_t us = 0;

	if (!(io->hci_read(io->ctx, B2L_LINK_HCS) & B2L_LINK_READY)) {
		return B2L_LINK_NOT_READY;
	}
	io->hci_write(io->ctx, B2L_LINK_IS, ends | B2L_LINK_ENDED_COMMAND);
	io->hci_write(io->ctx, B2L_LINK_ARG1, arg1);
	io->hci_write(io->ctx, B2L_LINK_ARG2, 0);
	io->hci_write(io->ctx, B2L_LINK_ARG3, 0);
	io->hci_write(io->ctx, B2L_LINK_UICCMD, command);
	while ((io->hci_read(io->ctx, B2L_LINK_IS) & ends) != ends) {
		if (us >= B2L_LINK_TIMEOUT_US) {
			return B2L_LINK_NO_END;
		}
		io->wait_us(io->ctx, 5);
		us += 5;
	}
	if (answer) {
		*answer = io->hci_read(io->ctx, B2L_LINK_ARG3);
	}
	const uint32_t result = io->hci_read(io->ctx, B2L_LINK_ARG2) & 0xffu;
	io->hci_write(io->ctx, B2L_LINK_IS, ends | B2L_LINK_ENDED_COMMAND);
	return ends == B2L_LINK_ENDED_COMMAND && result != 0 ? B2L_LINK_REFUSED : B2L_LINK_OK;
}

/* Two lanes, fast both ways: what the values above are for. Asked with nothing on its way. */
static inline enum b2l_link_end
b2l_link_known(const struct b2l_link_io *io, uint32_t *lanes, uint32_t *mode)
{
	enum b2l_link_end e = b2l_link_command(io, B2L_LINK_DME_GET, B2L_LINK_LANES << 16, B2L_LINK_ENDED_COMMAND, lanes);

	if (e == B2L_LINK_OK) {
		e = b2l_link_command(io, B2L_LINK_DME_GET, B2L_LINK_POWER_MODE << 16, B2L_LINK_ENDED_COMMAND, mode);
	}
	return e != B2L_LINK_OK ? e : *lanes == 2 && *mode == B2L_LINK_FAST ? B2L_LINK_OK : B2L_LINK_OTHER;
}

static inline uint32_t
b2l_link_change(const struct b2l_link_io *io)
{
	return io->hci_read(io->ctx, B2L_LINK_HCS) >> 8 & 7u;
}

/* Awake: also after a sleep that did not come to its end, whatever part of it was done. */
static inline enum b2l_link_end
b2l_link_wake(const struct b2l_link_io *io)
{
	enum b2l_link_end e = B2L_LINK_OK;

	for (unsigned attempt = 0; attempt < 3; attempt++) {
		io->vendor_write(io->ctx, B2L_LINK_CLOCK_STOP, io->vendor_read(io->ctx, B2L_LINK_CLOCK_STOP) & ~B2L_LINK_STOPPED);
		b2l_link_analogue(io, b2l_link_back, sizeof(b2l_link_back) / sizeof(b2l_link_back[0]));
		e = B2L_LINK_OK;
		for (unsigned lane = 0; lane < 2 && e == B2L_LINK_OK; lane++) {
			const uint32_t at = lane * B2L_LINK_LANE;
			unsigned looks = 0;
			for (;;) {
				io->wait_us(io->ctx, 40);
				if (io->analogue_read(io->ctx, B2L_LINK_CAUGHT + at) & 8u) {
					break;
				}
				if (++looks == 100) {
					e = B2L_LINK_NOT_CAUGHT;
					break;
				}
				io->wait_us(io->ctx, 1);
				io->analogue_write(io->ctx, 0x460 + at, 0x10);
				io->analogue_write(io->ctx, 0x460 + at, 0x18);
			}
		}
		if (e == B2L_LINK_OK) {
			e = b2l_link_command(io, B2L_LINK_DME_EXIT, 0, B2L_LINK_ENDED_EXIT, 0);
		}
		if (e == B2L_LINK_OK && b2l_link_change(io) != B2L_LINK_LOCAL) {
			e = B2L_LINK_REFUSED;
		}
		if (e == B2L_LINK_OK && (io->hci_read(io->ctx, B2L_LINK_HCS) & B2L_LINK_LISTS) != B2L_LINK_LISTS) {
			e = B2L_LINK_NOT_READY;
		}
		if (e == B2L_LINK_OK) {
			return e;
		}
	}
	return e;
}

/* Asleep, with nothing on its way. When it does not come to that the link is awake as it was, or b2l_link_wake() is due: *due. */
static inline enum b2l_link_end
b2l_link_sleep(const struct b2l_link_io *io, bool *due)
{
	enum b2l_link_end e = b2l_link_command(io, B2L_LINK_DME_ENTER, 0, B2L_LINK_ENDED_ENTER, 0);

	*due = e != B2L_LINK_NOT_READY;
	if (e == B2L_LINK_OK && b2l_link_change(io) != B2L_LINK_LOCAL) {
		e = B2L_LINK_REFUSED;
	}
	if (e != B2L_LINK_OK) {
		return e;
	}
	b2l_link_analogue(io, b2l_link_away, sizeof(b2l_link_away) / sizeof(b2l_link_away[0]));
	io->vendor_write(io->ctx, B2L_LINK_CLOCK_MAY, io->vendor_read(io->ctx, B2L_LINK_CLOCK_MAY) | B2L_LINK_MAY_STOP);
	io->vendor_write(io->ctx, B2L_LINK_CLOCK_STOP, io->vendor_read(io->ctx, B2L_LINK_CLOCK_STOP) | B2L_LINK_STOPPED);
	return e;
}
#endif
