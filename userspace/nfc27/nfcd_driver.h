/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * S10 port, round 177: what iOS's nfcd asks of its driver library, answered with this phone's chip (nci.h) - the reading of tags and
 * nothing else. b2l-nfc.c puts it in the place of Apple's functions; tests/test_nfc_reader.py runs it with a made-up chip.
 *
 * nfcd's side was worked out from how it calls and what it does with the answers, on the phone's own 24B156 (docs/nfc.md): the
 * numbers and the places in the structures below are what it reads. What the phone has not, a payment chip of Apple's above all, is
 * refused; nothing is ever said to have been done that was not.
 */
#ifndef B2L_NFC27_NFCD_DRIVER_H
#define B2L_NFC27_NFCD_DRIVER_H

#include <stddef.h>

#include "nci.h"
#include "ndef.h"

/* how nfcd's driver says that something went wrong (it turns them into its own errors) */
enum nd_error {
	ND_DONE = 0,
	ND_FAILED = 1,
	ND_NO_SECURE_ELEMENT = 4,
	ND_WRONG_QUESTION = 5,
	ND_NO_TAG = 6,
	ND_NO_MESSAGE = 0xc,            /* "Tag Not NDEF formatted" */
	ND_GONE = 0x12,                 /* "RF Deactivated": it goes back to looking */
	ND_TAG_ERROR = 0x14,
};

/* what it is to look for */
enum { ND_POLL_A = 1, ND_POLL_B = 2, ND_POLL_F = 4, ND_POLL_V = 8 };
/* who wants tags */
enum { ND_NOBODY = 0, ND_APP = 1, ND_BACKGROUND = 2, ND_SEVERAL = 3 };

/* a tag, as nfcd reads it */
struct nd_told {
	void *handle;                   /* anything but 0; it comes back with every question */
	uint32_t kind;                  /* 1 A, 2 B, 3 FeliCa, 4 A of NXP's kind, 5 ISO 15693 */
	uint32_t variant;               /* A: 2 an ISO 14443-4 card; B: 1 one */
	union {
		struct { uint8_t sak, atqa[2], history[48], history_length, guard; } a;
		struct { uint8_t guard; } b;
		uint8_t room[56];
	};
	uint8_t uid[16], uid_length, rest[7];
};
_Static_assert(sizeof(struct nd_told) == 0x60 && offsetof(struct nd_told, kind) == 8 && offsetof(struct nd_told, variant) == 0xc &&
    offsetof(struct nd_told, a.sak) == 0x10 && offsetof(struct nd_told, a.atqa) == 0x11 && offsetof(struct nd_told, a.history) == 0x13 &&
    offsetof(struct nd_told, a.history_length) == 0x43 && offsetof(struct nd_told, a.guard) == 0x44 &&
    offsetof(struct nd_told, uid) == 0x48 && offsetof(struct nd_told, uid_length) == 0x58, "a tag as nfcd reads it");

struct nd_ndef { uint64_t length, room; uint8_t readable, writable; };
_Static_assert(offsetof(struct nd_ndef, readable) == 0x10 && offsetof(struct nd_ndef, writable) == 0x11, "a message's place as nfcd reads it");

/* which card of NXP's (nfcd: 13 to 16, then an ISO 14443-4 card like any other; anything else: not told apart) */
enum { ND_CARD_ULTRALIGHT = 2, ND_CARD_PLUS = 3, ND_CARD_DESFIRE = 4, ND_CARD_OTHER_ISO = 5, ND_CARD_NOT_KNOWN = 6 };

typedef void (*nd_found)(void *ctx, struct nd_told *tags, uint32_t count, bool drop);

/* what the library gives: a lock (the thread that looks lets everybody else go first), a word to that thread (never with the lock),
 * and the chip */
struct nd_host {
	void *ctx;
	void (*lock)(void *ctx, bool looker);
	void (*unlock)(void *ctx);
	void (*wake)(void *ctx);
	int (*on)(void *ctx, struct nci_port *port);            /* the chip on, and its wires; below 0: it cannot be had */
	void (*off)(void *ctx);
	void (*say)(const char *line, long a, long b);
};

struct nd {
	uint8_t shown[0x80];                    /* what nfcd looks at itself behind its handle: all 0, and it writes there */
	struct nd_host host;
	bool background;                        /* tags may be looked for without an app that asks */
	bool on, wanted, held, afresh, poke;
	uint32_t who, kinds;
	struct nci chip;
	struct nci_tag tag[NCI_TAGS]; unsigned tags;
	int chosen;                             /* the one that is on, -1 none */
	bool used;                              /* something was asked of it since it was switched on */
	uint32_t turn;                          /* each finding has its number: a handle of an older one is good for nothing */
	bool leaving; struct nci_tag left; uint64_t left_ms;    /* read, and not told of again before it went */
	uint64_t rest_ms;                       /* the radio stays off until then */
	uint64_t looked_ms;
	unsigned lost;                          /* the chip did not answer, one time after the other */
	unsigned found, messages, trouble;
	nd_found tell; void *tell_ctx;
	struct ndef_place place; bool placed;
};

void nd_begin(struct nd *d, const struct nd_host *host, bool background);
void nd_listen(struct nd *d, nd_found tell, void *ctx);
void nd_kinds(struct nd *d, uint32_t kinds);
/* who wants tags (ND_*): false when the chip cannot be had, or is not for them */
bool nd_who(struct nd *d, uint32_t who);
/* does the chip answer? It is off again afterwards */
bool nd_try(struct nd *d);
bool nd_again(struct nd *d);
void nd_end(struct nd *d);

/* The thread that looks: one turn of at most 50 ms. False: nothing to look for until host.wake(). */
bool nd_turn(struct nd *d);

int nd_connect(struct nd *d, const void *handle, struct nd_told *now);
int nd_disconnect(struct nd *d, const void *handle, bool until_gone);
int nd_present(struct nd *d, const void *handle);
int nd_check(struct nd *d, const void *handle, struct nd_ndef *n);
int nd_read(struct nd *d, const void *handle, uint8_t *to, uint32_t size, uint32_t *length);
/* one message to the tag and its answer; ND_DONE and *length */
int nd_transceive(struct nd *d, const void *handle, const uint8_t *ask, uint64_t asks, uint8_t *answer, uint32_t size, uint32_t *length, double seconds);
int nd_card(struct nd *d, const void *handle, uint32_t *card);
#endif
