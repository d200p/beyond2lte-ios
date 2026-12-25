/* SPDX-License-Identifier: MIT
 * iOS's data volume: an APFS container in the parts of USERDATA no root uses.
 *
 * With two roots in USERDATA (b2l_root_slot.h) the 4 KiB after the root
 * selector, at 32 GiB + 4 KiB, may describe a third thing: up to four pieces
 * of the partition that together are one disk, /dev/disk1, whose only volume
 * is mounted on /private/var. The pieces may stand apart (the 32 GiB the first
 * iOS had, the 30 GiB after the second): the disk joins them.
 *
 *     0  "B2L-DATA-APFS=1\n"      the digit: the root slot that uses it
 *    16  le32 1, le32 pieces      the version, how many (1 to 4)
 *    24  le64 bytes               the disk's size: the pieces' sum
 *    32  { le64 offset, bytes }   four, from the partition's start
 *  4092  le32 CRC-32              of the 4092 bytes before it
 *
 * It is written from the recovery, after the container is there and checked.
 * Anything else in its place, a piece that touches the gap between the roots
 * or a volume that is still there, and the disk is not made: /private/var is
 * then the root's own folder, as it was before.
 *
 * Round 152: the 4 KiB after these, at 32 GiB + 8 KiB, may describe iOS's own
 * system on APFS in the same way, "B2L-ROOT-APFS=1\n" for its first 16 bytes:
 * the disk /dev/disk1s1, whose volume is the root instead of the slot's HFS+.
 * Its place is inside the data volume's, which keeps it as a file nobody opens
 * (B2L_SYSTEM_FILE): so each piece lies in one piece of the data volume, or,
 * where there is no data volume, where one could be. The HFS+ root is only
 * read from then on, and starts again as soon as this description is not
 * there, does not hold, or its volume does not mount.
 */
#ifndef B2L_DATA_VOLUME_H
#define B2L_DATA_VOLUME_H
#include <stdint.h>
#include "b2l_root_slot.h"

#define B2L_DATA_AT      (B2L_ROOT_SLOT_SELECTOR + 4096)
#define B2L_DATA_LEN     4096u
#define B2L_DATA_PREFIX  "B2L-DATA-APFS="
#define B2L_DATA_PIECES  4u
#define B2L_DATA_BLOCK   4096u
#define B2L_SYSTEM_AT     (B2L_ROOT_SLOT_SELECTOR + 8192)
#define B2L_SYSTEM_PREFIX "B2L-ROOT-APFS="
#define B2L_SYSTEM_FILE   ".b2l-system-volume"  /* in the data volume's first folder */

struct b2l_data_piece {
	uint64_t offset, bytes;         /* from the partition's start */
};

struct b2l_data_volume {
	unsigned slot, pieces;
	uint64_t bytes;
	struct b2l_data_piece piece[B2L_DATA_PIECES];
};

static inline uint32_t
b2l_data_le32(const unsigned char *p)
{
	return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static inline uint64_t
b2l_data_le64(const unsigned char *p)
{
	return b2l_data_le32(p) | (uint64_t)b2l_data_le32(p + 4) << 32;
}

static inline uint32_t
b2l_data_crc32(const unsigned char *p, uint32_t n)
{
	uint32_t c = UINT32_MAX;
	while (n--) {
		c ^= *p++;
		for (unsigned i = 0; i < 8; i++) c = (c >> 1) ^ (0xedb88320U & (0U - (c & 1U)));
	}
	return c ^ UINT32_MAX;
}

/* Two spans of the partition that have a byte in common (an empty one has none). */
static inline int
b2l_data_touch(uint64_t a, uint64_t alen, uint64_t b, uint64_t blen)
{
	return alen && blen && (a < b ? b - a < alen : a - b < blen);
}

/*
 * What the 4 KiB d say, for a partition of size bytes booted from slot. first
 * and second are the volume headers of the two roots; prefix is the 14 letters
 * of the kind of disk. NULL when *out is a disk that may be used, else why not
 * ("" when nothing is described at all).
 */
static inline const char *
b2l_disk_read(const unsigned char d[B2L_DATA_LEN], const char prefix[14], const unsigned char *first,
    const unsigned char *second, int slot, uint64_t size, struct b2l_data_volume *out)
{
	const uint64_t root[2] = { b2l_root_slot_hfs_bytes(first), b2l_root_slot_hfs_bytes(second) };
	uint64_t sum = 0;

	for (unsigned i = 0; i < 14; i++) {
		if (d[i] != (unsigned char)prefix[i]) return "";
	}
	if ((d[14] != '0' && d[14] != '1') || d[15] != '\n') return "";
	if (b2l_data_crc32(d, B2L_DATA_LEN - 4) != b2l_data_le32(d + B2L_DATA_LEN - 4)) return "its description is damaged";
	out->slot = (unsigned)(d[14] - '0');
	out->pieces = b2l_data_le32(d + 20);
	out->bytes = b2l_data_le64(d + 24);
	if (b2l_data_le32(d + 16) != 1) return "its description is of another version";
	if (slot < 0 || (unsigned)slot != out->slot) return "it belongs to the other root";
	if (!out->pieces || out->pieces > B2L_DATA_PIECES) return "no pieces, or too many";
	for (unsigned i = 0; i < out->pieces; i++) {
		struct b2l_data_piece *p = &out->piece[i];
		p->offset = b2l_data_le64(d + 32 + 16 * i);
		p->bytes = b2l_data_le64(d + 40 + 16 * i);
		if (!p->bytes || p->offset % B2L_DATA_BLOCK || p->bytes % B2L_DATA_BLOCK) return "a piece is not of whole blocks";
		if (p->offset > size || p->bytes > size - p->offset) return "a piece ends after the partition";
		if (b2l_data_touch(p->offset, p->bytes, B2L_ROOT_SLOT_SELECTOR,
		    B2L_ROOT_SLOT_SECOND - B2L_ROOT_SLOT_SELECTOR)) return "a piece reaches the gap between the roots";
		if (b2l_data_touch(p->offset, p->bytes, 0, root[0]) ||
		    b2l_data_touch(p->offset, p->bytes, B2L_ROOT_SLOT_SECOND, root[1])) return "a piece reaches a root that is there";
		for (unsigned j = 0; j < i; j++) {
			if (b2l_data_touch(p->offset, p->bytes, out->piece[j].offset, out->piece[j].bytes))
				return "two pieces overlap";
		}
		sum += p->bytes;
	}
	return sum == out->bytes ? NULL : "the pieces do not make its size";
}

static inline const char *
b2l_data_volume_read(const unsigned char d[B2L_DATA_LEN], const unsigned char *first,
    const unsigned char *second, int slot, uint64_t size, struct b2l_data_volume *out)
{
	return b2l_disk_read(d, B2L_DATA_PREFIX, first, second, slot, size, out);
}

/* The same for the system's disk; data is the data volume of the same partition (no pieces: there is none). */
static inline const char *
b2l_system_volume_read(const unsigned char d[B2L_DATA_LEN], const unsigned char *first,
    const unsigned char *second, int slot, uint64_t size, const struct b2l_data_volume *data,
    struct b2l_data_volume *out)
{
	const char *why = b2l_disk_read(d, B2L_SYSTEM_PREFIX, first, second, slot, size, out);

	for (unsigned i = 0; !why && data->pieces && i < out->pieces; i++) {
		const struct b2l_data_piece *p = &out->piece[i];
		unsigned in = 0;

		for (unsigned j = 0; j < data->pieces; j++) {
			const struct b2l_data_piece *q = &data->piece[j];
			in += p->offset >= q->offset && p->bytes <= q->bytes && p->offset - q->offset <= q->bytes - p->bytes;
		}
		if (!in) why = "a piece is not inside the data volume's";
	}
	return why;
}

/* The piece the disk's byte at falls in, *within it, and how many bytes on it goes; -1 after the end. */
static inline int
b2l_data_volume_piece(const struct b2l_data_volume *v, uint64_t at, uint64_t *within, uint64_t *run)
{
	for (unsigned i = 0; i < v->pieces; i++) {
		if (at < v->piece[i].bytes) {
			*within = at;
			*run = v->piece[i].bytes - at;
			return (int)i;
		}
		at -= v->piece[i].bytes;
	}
	return -1;
}
#endif
