/* SPDX-License-Identifier: MIT */
/*
 * S10 port, round 153: the pieces of a file kept compressed (com.apple.decmpfs).
 *
 * The attribute begins with 16 bytes of head: 'cmpf', the kind, the length of what is kept. Of an odd kind the bytes
 * follow it there; of an even one they are in the resource fork, in pieces that give 64 KiB each. By kind: 1 and 9 as
 * they are, 3 and 4 zlib, 7 and 8 LZVN, 10 as they are, 11 and 12 LZFSE, 13 and 14 LZBITMAP. scripts/data-volume/unpack.py is the
 * same in Python, and where the formats are from is said there.
 */
#ifndef _MISCFS_APFS_APFS_UNPACK_H_
#define _MISCFS_APFS_APFS_UNPACK_H_

#include "apfs_lib.h"

#define APFS_PIECE 65536u

bool apfs_unpack_knows(uint32_t kind);

/* The N bytes at SRC of a file of KIND, into DST: SIZE bytes, no more and no fewer; EIO when they do not give that */
int apfs_unpack(uint32_t kind, const uint8_t *src, size_t n, uint8_t *dst, size_t size);

/*
 * Where the COUNT pieces of a resource fork of LENGTH bytes begin and end: AT[2 * i] and its length after it. HEAD is the
 * fork's first ROOM bytes (apfs_unpack_table() of them, or the whole fork when it is shorter).
 */
size_t apfs_unpack_table(uint64_t count);
int apfs_unpack_places(uint32_t kind, const uint8_t *head, size_t room, uint64_t length, uint64_t count, uint32_t *at);

#endif /* _MISCFS_APFS_APFS_UNPACK_H_ */
