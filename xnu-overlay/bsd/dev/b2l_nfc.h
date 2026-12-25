/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * Round 151: the S10's NFC controller, a Samsung S3NRN82, as far as its first words. The parts without registers:
 * bsd/dev/b2l_nfc.c has the wires. No locks here: tests/test_nfc.py.
 *
 * Facts, from the phone's own device tree (sec-nfc@27 on hsi2c@108E0000) and the stock kernel (drivers/nfc/sec_nfc.c,
 * GPL-2.0, read and not copied):
 *   - it answers at 0x27 on the bus of USI08, its line of 1.8 V is LDO22M of the S2MPS19;
 *   - gpp6-2 keeps it off when HIGH and turns it on when low; gpp6-3 while it starts chooses its own loader (high) or its
 *     program (low), and afterwards wakes it (high) or lets it sleep (low);
 *   - gpa1-2 is high while it has something to say; gpa2-6 is high while it wants the 26 MHz clock (CLKOUT1 of the PMU);
 *   - it is held off 20 ms, let go, and spoken to after half as much; the public HAL of Samsung for it
 *     (android_hardware_samsung_nfc, Apache-2.0) gives a wake up 10 ms more.
 * What is said is NCI, the NFC Forum's language: three bytes (kind and group, order, how many follow) and what follows.
 */
#ifndef B2L_NFC_H
#define B2L_NFC_H

#include <stdbool.h>
#include <stdint.h>

#define B2L_NFC_ADDRESS         0x27u
#define B2L_NFC_OFF_MS          20u             /* held off before it is let go */
#define B2L_NFC_BOOT_MS         20u             /* (the stock waits 10) */
#define B2L_NFC_WAKE_MS         10u
#define B2L_NFC_ANSWER_MS       600u            /* the most an answer may take; its program has just started */
#define B2L_NFC_STEP_MS         2u
#define B2L_NFC_MOST            258u            /* 3 bytes and 255 */

/* What the chip hangs on. Each says whether it could be done, `asks` whether the chip has something to say. */
struct b2l_nfc_wires {
	void *ctx;
	bool (*power)(void *ctx, bool on);              /* its line of 1.8 V and its clock */
	void (*enable)(void *ctx, bool on);
	void (*wake)(void *ctx, bool on);
	bool (*asks)(void *ctx);
	bool (*send)(void *ctx, const uint8_t *d, unsigned n);
	bool (*receive)(void *ctx, uint8_t *d, unsigned n);
	void (*wait_ms)(void *ctx, unsigned ms);
};

enum b2l_nfc_step {
	B2L_NFC_OK, B2L_NFC_NO_POWER, B2L_NFC_NOT_SENT, B2L_NFC_SILENT, B2L_NFC_NOT_READ, B2L_NFC_NOT_NCI, B2L_NFC_REFUSED
};

struct b2l_nfc_found {
	enum b2l_nfc_step reset, init;          /* how far each of the two orders came */
	uint8_t nci;                            /* 0x10, 0x11, 0x20 */
	uint8_t maker;                          /* the NFC Forum's number of who made it, 0 when not told */
	uint8_t status;                         /* the last refusal */
	uint32_t features;
	uint8_t interfaces;                     /* how many ways of speaking to a tag it knows */
	uint8_t told, words[8];                 /* the maker's own bytes: which program it runs */
	uint8_t messages;                       /* read in all */
};

/* one message of the chip's; what was asked for is an answer (0x40), what it says by itself a notice (0x60) */
static inline enum b2l_nfc_step
b2l_nfc_hear(const struct b2l_nfc_wires *w, uint8_t d[B2L_NFC_MOST], struct b2l_nfc_found *f)
{
	for (unsigned waited = 0; !w->asks(w->ctx); waited += B2L_NFC_STEP_MS) {
		if (waited >= B2L_NFC_ANSWER_MS) {
			return B2L_NFC_SILENT;
		}
		w->wait_ms(w->ctx, B2L_NFC_STEP_MS);
	}
	if (!w->receive(w->ctx, d, 3)) {
		return B2L_NFC_NOT_READ;
	}
	/* a data message (0x00), an order (0x20) or a piece of one to be continued (0x10) cannot come here */
	if ((d[0] & 0xf0) != 0x40 && (d[0] & 0xf0) != 0x60) {
		return B2L_NFC_NOT_NCI;
	}
	if (d[2] != 0 && !w->receive(w->ctx, d + 3, d[2])) {
		return B2L_NFC_NOT_READ;
	}
	if (f->messages < 0xff) {
		f->messages++;
	}
	return B2L_NFC_OK;
}

/* an order of the core's group and its answer; a notice before the answer is passed over, at most four */
static inline enum b2l_nfc_step
b2l_nfc_ask(const struct b2l_nfc_wires *w, const uint8_t *order, unsigned n, uint8_t d[B2L_NFC_MOST], struct b2l_nfc_found *f)
{
	/* a chip that slept answers no first message: the second is the one it hears (the public HAL does the same) */
	if (!w->send(w->ctx, order, n)) {
		w->wait_ms(w->ctx, B2L_NFC_WAKE_MS);
		if (!w->send(w->ctx, order, n)) {
			return B2L_NFC_NOT_SENT;
		}
	}
	for (unsigned i = 0; i < 5; i++) {
		const enum b2l_nfc_step e = b2l_nfc_hear(w, d, f);

		if (e != B2L_NFC_OK) {
			return e;
		}
		if ((d[0] & 0xe0) == 0x40) {
			return d[0] == 0x40 && d[1] == order[1] && d[2] != 0 ? B2L_NFC_OK : B2L_NFC_NOT_NCI;
		}
	}
	return B2L_NFC_NOT_NCI;
}

static inline void
b2l_nfc_words(struct b2l_nfc_found *f, const uint8_t *d, unsigned n)
{
	f->told = (uint8_t)(n > sizeof(f->words) ? sizeof(f->words) : n);
	for (unsigned i = 0; i < f->told; i++) {
		f->words[i] = d[i];
	}
}

/* CORE_RESET (its settings cleared), then CORE_INIT: what it is and what it knows. Leaves it off, whatever happened. */
static inline void
b2l_nfc_look(const struct b2l_nfc_wires *w, struct b2l_nfc_found *f)
{
	static const uint8_t reset[] = { 0x20, 0x00, 0x01, 0x01 }, init1[] = { 0x20, 0x01, 0x00 }, init2[] = { 0x20, 0x01, 0x02, 0x00, 0x00 };
	uint8_t d[B2L_NFC_MOST];

	*f = (struct b2l_nfc_found){ .reset = B2L_NFC_NO_POWER, .init = B2L_NFC_NO_POWER };
	w->enable(w->ctx, false);
	w->wake(w->ctx, false);                 /* (its program, not its loader) */
	if (!w->power(w->ctx, true)) {
		(void)w->power(w->ctx, false);
		return;
	}
	w->wait_ms(w->ctx, B2L_NFC_OFF_MS);
	w->enable(w->ctx, true);
	w->wait_ms(w->ctx, B2L_NFC_BOOT_MS);
	w->wake(w->ctx, true);
	w->wait_ms(w->ctx, B2L_NFC_WAKE_MS);

	f->reset = f->init = b2l_nfc_ask(w, reset, sizeof(reset), d, f);
	if (f->reset == B2L_NFC_OK && d[3] != 0) {
		f->reset = f->init = B2L_NFC_REFUSED, f->status = d[3];
	}
	if (f->reset == B2L_NFC_OK) {
		if (d[2] >= 3) {
			f->nci = d[4];                          /* 1.0 and 1.1 say it in the answer */
		} else {
			/* 2.0: in a notice of its own: why, the settings, the version, the maker, how many of the maker's bytes, those */
			f->reset = b2l_nfc_hear(w, d, f);
			if (f->reset == B2L_NFC_OK && (d[0] != 0x60 || d[1] != 0x00 || d[2] < 5)) {
				f->reset = B2L_NFC_NOT_NCI;
			}
			if (f->reset == B2L_NFC_OK) {
				f->nci = d[5], f->maker = d[6];
				b2l_nfc_words(f, d + 8, d[7] < d[2] - 5u ? d[7] : d[2] - 5u);
			}
			f->init = f->reset;
		}
	}
	if (f->reset == B2L_NFC_OK) {
		const bool two = f->nci >= 0x20;

		f->init = b2l_nfc_ask(w, two ? init2 : init1, two ? sizeof(init2) : sizeof(init1), d, f);
		if (f->init == B2L_NFC_OK && d[3] != 0) {
			f->init = B2L_NFC_REFUSED, f->status = d[3];
		}
		if (f->init == B2L_NFC_OK && d[2] >= 6) {
			const unsigned n = d[2];                /* counted from d + 3 */

			f->features = d[4] | (uint32_t)d[5] << 8 | (uint32_t)d[6] << 16 | (uint32_t)d[7] << 24;
			if (two) {
				/* status, features (4), logical links, routing table (2), control size, data size, credits, RF_V (2), then how many */
				f->interfaces = n >= 14 ? d[3 + 13] : 0;
			} else {
				/* status, features (4), how many, those, links, table (2), control size, parameters (2), the maker, its four */
				const unsigned i = d[8], rest = 6 + i;

				f->interfaces = (uint8_t)i;
				if (n >= rest + 6 + 5) {
					f->maker = d[3 + rest + 6];
					b2l_nfc_words(f, d + 3 + rest + 7, 4);
				}
			}
		}
	}
	w->wake(w->ctx, false);
	w->enable(w->ctx, false);
	(void)w->power(w->ctx, false);
}

static inline const char *
b2l_nfc_says(enum b2l_nfc_step s)
{
	switch (s) {
	case B2L_NFC_OK: return "answered";
	case B2L_NFC_NO_POWER: return "not reached: no power, clock or bus";
	case B2L_NFC_NOT_SENT: return "nobody at its address";
	case B2L_NFC_SILENT: return "taken, never answered";
	case B2L_NFC_NOT_READ: return "its answer could not be read";
	case B2L_NFC_NOT_NCI: return "answered with something that is not NCI";
	case B2L_NFC_REFUSED: return "refused";
	}
	return "?";
}
#endif
