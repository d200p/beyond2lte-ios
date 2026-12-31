/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * S10 port, round 177: the phone's NFC chip (Samsung S3NRN82) as a reader of tags, over NCI, the NFC Forum's language between a
 * chip and a program. Without a phone: tests/test_nfc_reader.py, with a made-up chip and made-up tags.
 *
 * What is the chip's own and not the Forum's comes from Samsung's public HAL and its configuration for this phone's family
 * (LineageOS/android_hardware_samsung_nfc, Apache-2.0, read and not copied):
 *   - the first message after it is let go tells it the clock (26 MHz: 2f 28 01 12); before that its radio has none;
 *   - a chip that slept does not hear the first message: the second is the one it takes (the kernel's device says it again);
 *   - 6f 01 is "say that again": the last message is sent once more;
 *   - it speaks NCI 1.0, where a tag of ISO 15693 is a maker's matter: protocol 0x80, technology 6.
 * Nothing here writes what the chip keeps (its program, its radio's figures): those stay as Android left them.
 */
#ifndef B2L_NFC27_NCI_H
#define B2L_NFC27_NCI_H

#include <stdbool.h>
#include <stdint.h>

#define NCI_PACKET      258u            /* 3 bytes and 255 */
#define NCI_TAGS        5u              /* the most told of at once */
#define NCI_HISTORY     48u

enum nci_error {
	NCI_OK = 0,
	NCI_NOTHING = -1,               /* the time went by */
	NCI_WIRE = -2,                  /* the chip could not be written to or read */
	NCI_REFUSED = -3,               /* it said no */
	NCI_GONE = -4,                  /* the tag went, or did not answer */
	NCI_NONSENSE = -5,
};

/* the wires (the kernel's device): each says 0 or more when it could be done */
struct nci_port {
	void *ctx;
	int (*send)(void *ctx, const uint8_t *d, unsigned n);           /* one message */
	int (*receive)(void *ctx, uint8_t *d);                          /* one message, its length; 0: it has nothing to say */
	int (*wait)(void *ctx, unsigned ms);                            /* 1 it has something to say, 0 the time went by */
	uint64_t (*now_ms)(void *ctx);
};

enum nci_protocol { NCI_T2T = 2, NCI_T3T = 3, NCI_ISO_DEP = 4, NCI_T5T_2 = 6 /* NCI 2.0 */, NCI_T5T = 0x80, NCI_CLASSIC = 0x81 };
enum nci_technology { NCI_A = 0, NCI_B = 1, NCI_F = 2, NCI_V = 6 };
/* what to look for */
enum { NCI_LOOK_A = 1, NCI_LOOK_B = 2, NCI_LOOK_V = 4 };

struct nci_tag {
	uint8_t id, protocol, technology;
	uint8_t uid[12], uid_length;            /* B: the answer to REQB without its 0x50; ISO 15693: as on the air, E0 last */
	uint8_t sak, atqa[2];
	uint8_t history[NCI_HISTORY], history_length;
	uint8_t guard;                          /* SFGI */
	bool complete;                          /* it was switched on: what only then is known is here */
};

enum nci_state {
	NCI_OFF,
	NCI_IDLE,
	NCI_LOOKING,
	NCI_CHOOSE,                             /* several are there: one has to be named */
	NCI_ACTIVE,                             /* one tag is switched on */
};

struct nci {
	struct nci_port port;
	enum nci_state state;
	uint8_t version, looks;
	uint8_t last[NCI_PACKET]; unsigned last_length;         /* for "say that again" */
	/* an order's answer */
	uint8_t answer[NCI_PACKET]; unsigned answer_length; bool answered;
	/* what it said by itself */
	struct nci_tag tag[NCI_TAGS]; unsigned tags; bool more;  /* those there are; more are to be told */
	unsigned unfinished;
	struct nci_tag active;
	uint8_t interface;
	unsigned payload, credits, first_credits;
	bool trailer_known, trailer;            /* ISO 15693: does a byte that says how it went follow what the tag said? */
	bool ended;                             /* the tag was switched off */
	uint8_t fault;                          /* the last error of the air or of the choice, 0 none */
	bool stale;                             /* it was given up on: what it says now belongs to nobody */
	/* what the tag says */
	uint8_t *data; unsigned data_size, data_length; bool data_whole, data_over;
	unsigned messages, faults;
};

/* From its start: the clock, CORE_RESET, CORE_INIT, what to use for which tag. The chip is on already. */
int nci_begin(struct nci *n, const struct nci_port *port);
/* Look for tags of these kinds (NCI_LOOK_*), again and again, until something else is asked. */
int nci_look(struct nci *n, unsigned kinds);
/* Has something been found? Waits at most so long. How many tags are in n->tag (then the state is ACTIVE for one, CHOOSE for more),
 * 0 none yet, or an error. */
int nci_found(struct nci *n, unsigned ms);
/* The radio off. */
int nci_rest(struct nci *n);
/* So long, hearing what the chip has to say meanwhile. */
int nci_wait(struct nci *n, unsigned ms);
/* This one of n->tag, afresh (a card forgets what was chosen on it): it is switched off and on again. */
int nci_choose(struct nci *n, const struct nci_tag *t);
/* One message to the tag that is on and its answer: how long that is, or an error. ISO-DEP: a command and its answer as they are;
 * type 2 and ISO 15693: the bytes of the air without their check. */
int nci_exchange(struct nci *n, const uint8_t *d, unsigned length, uint8_t *answer, unsigned size, unsigned ms);
/* Is it still there? */
bool nci_present(struct nci *n);
bool nci_same_tag(const struct nci_tag *a, const struct nci_tag *b);
#endif
