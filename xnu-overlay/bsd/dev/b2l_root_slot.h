/* SPDX-License-Identifier: MIT
 * Two iOS roots in one USERDATA partition.
 *
 * The first volume (slot 0) is 32 GiB at the partition's start, as it always
 * was; the partition is far larger. A second one (slot 1, the iOS 27 root) may
 * stand at 33 GiB, and the 4 KiB at 32 GiB, outside both, say which one boots:
 *
 *   "B2L-ROOT-SLOT=0\n"  two roots here, boot the first (bounded to 32 GiB)
 *   "B2L-ROOT-SLOT=1\n"  two roots here, boot the second
 *   anything else        one root: the whole partition, as before
 *
 * They are written from the recovery, so going back needs no new BOOT image.
 * The selector counts only when the first volume cannot reach it, and slot 1
 * only when an HFS volume is really there: otherwise slot 0 boots.
 */
#ifndef B2L_ROOT_SLOT_H
#define B2L_ROOT_SLOT_H
#include <stdint.h>

#define B2L_ROOT_SLOT_SELECTOR (32ULL << 30)
#define B2L_ROOT_SLOT_SECOND   (33ULL << 30)
#define B2L_ROOT_SLOT_LEN      16u
#define B2L_ROOT_SLOT_PREFIX   "B2L-ROOT-SLOT="

/* The two roots' slot the selector asks for, or -1 when there is only one. */
static inline int
b2l_root_slot_selector(const unsigned char s[B2L_ROOT_SLOT_LEN])
{
	static const char prefix[] = B2L_ROOT_SLOT_PREFIX;
	for (unsigned i = 0; i < sizeof(prefix) - 1; i++) {
		if (s[i] != (unsigned char)prefix[i]) return -1;
	}
	if ((s[14] != '0' && s[14] != '1') || s[15] != '\n') return -1;
	return s[14] - '0';
}

static inline uint32_t
b2l_root_slot_be32(const unsigned char *p)
{
	return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

/* Bytes of the HFS volume whose header (at 1024) is vh; 0 when it is none. */
static inline uint64_t
b2l_root_slot_hfs_bytes(const unsigned char *vh)
{
	if (vh[0] != 'H' || (vh[1] != '+' && vh[1] != 'X')) return 0;
	return (uint64_t)b2l_root_slot_be32(vh + 40) * b2l_root_slot_be32(vh + 44);
}

/*
 * The view of the partition (size bytes) holding the root: its offset and size.
 * first and second are the volume headers of the two slots. Returns the slot,
 * or -1 for the single root.
 */
static inline int
b2l_root_slot_view(const unsigned char selector[B2L_ROOT_SLOT_LEN],
    const unsigned char *first, const unsigned char *second, uint64_t size,
    uint64_t *offset, uint64_t *bytes)
{
	int slot = b2l_root_slot_selector(selector);
	*offset = 0;
	*bytes = size;
	if (slot < 0 || size <= B2L_ROOT_SLOT_SECOND ||
	    b2l_root_slot_hfs_bytes(first) > B2L_ROOT_SLOT_SELECTOR) return -1;
	if (slot == 1 && b2l_root_slot_hfs_bytes(second) != 0) {
		*offset = B2L_ROOT_SLOT_SECOND;
		*bytes = size - B2L_ROOT_SLOT_SECOND;
		return 1;
	}
	*bytes = B2L_ROOT_SLOT_SELECTOR;
	return 0;
}
#endif
