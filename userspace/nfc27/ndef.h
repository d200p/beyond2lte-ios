/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * S10 port, round 177: the message (NDEF) on a tag of type 2, 4 or 5, found and read as the NFC Forum's own documents for each type
 * say. Read only: nothing here writes to a tag. tests/test_nfc_reader.py.
 */
#ifndef B2L_NFC27_NDEF_H
#define B2L_NFC27_NDEF_H

#include "nci.h"

#define NDEF_MOST       0x8000u         /* the longest that nfcd takes */

struct ndef_place {
	uint32_t length;                        /* of the message; 0: the tag is ready for one and has none */
	uint32_t room;                          /* for a message, at most */
	bool locked;                            /* the tag says that it is not to be written */
	/* where: type 2 and 5 the byte it begins at, counted from block 0; type 4 its file */
	uint32_t at;
	uint32_t block, blocks;                 /* type 5: how long one is, how many there are */
	bool several, wide;                     /* type 5: more than one block at once; block numbers of two bytes */
	uint8_t file[2]; uint16_t piece;        /* type 4: and how much of it at once */
	struct { uint32_t at, length; } holes[4]; unsigned hole;        /* type 2: bytes that are not the message's */
};

/* Is there room for a message on the tag that is on, and where? NCI_OK, NCI_REFUSED when the tag has none (that is an answer), or why
 * it could not be asked. */
int ndef_find(struct nci *n, struct ndef_place *p);
/* The message: its length, or an error. */
int ndef_read(struct nci *n, const struct ndef_place *p, uint8_t *d, uint32_t size);
#endif
