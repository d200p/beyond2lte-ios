/* SPDX-License-Identifier: BSD-2-Clause
 * S10 port, round 136: the address tables of the video block (b2l_mfc.c).
 *
 * The Exynos 9820's video codec block reaches memory through two System MMUs.
 * They translate the block's 32-bit addresses with one table in memory, so the
 * block can be given any pages the kernel has, and nothing but the pages it is
 * given: an address outside them faults inside the SysMMU and never becomes a
 * write. (Scion's port of the same block on the Exynos 9810 lets addresses
 * pass through, and so needs memory in one piece below 4 GB.)
 *
 * The table's form is a fact of the hardware, as Samsung's kernel for this
 * phone uses it: 4096 first-level words, one for each MB, each naming a second-
 * level table of 256 words, one for each 4 KB page. A word is the address
 * shifted right by 4 with the kind in its low bits: 1 for a first-level word
 * that names a table, 2 for a 4 KB page, 0 for nothing (a fault).
 *
 * The block's address space here:
 *   B2L_MFC_WINDOW_AT   the driver's own memory (firmware, sessions), 32 MB;
 *   B2L_MFC_FRAME_AT    B2L_MFC_REGIONS places of 16 MB, each for one frame (round 177: a frame larger than that, a 4K picture
 *                       of ten bits a sample, 25 MB, takes two that lie side by side);
 *   B2L_MFC_ENC_AT      B2L_MFC_ENC_PLACES places of 64 MB, each for what an
 *                       encoding session has besides its pictures (round 151).
 * Every second-level table those need is made at the start and named once, so
 * giving and taking a frame writes second-level words only. The walk does not
 * look into the CPU's caches: whoever changes words writes them back to memory
 * (b2l_sysmmu_words says which) and flushes the SysMMUs' TLBs before the block
 * runs again.
 *
 * Plain C, no kernel names: tests/test_mfc_driver.py walks the tables the way
 * the hardware does.
 */
#ifndef B2L_SYSMMU_H
#define B2L_SYSMMU_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define B2L_SYSMMU_PAGE         4096u
#define B2L_SYSMMU_L1_BYTES     16384u          /* 4096 words; its address a multiple of its size */
#define B2L_SYSMMU_L2_BYTES     1024u           /* 256 words */
#define B2L_SYSMMU_MB           0x100000u
#define B2L_SYSMMU_TABLE        1u
#define B2L_SYSMMU_SMALL        2u
#define B2L_SYSMMU_PA_END       (1ull << 36)

#define B2L_MFC_WINDOW_AT       0x10000000u
#define B2L_MFC_WINDOW_BYTES    0x02000000u     /* 32 MB */
#define B2L_MFC_FRAME_AT        0x40000000u
#define B2L_MFC_FRAME_BYTES     0x01000000u     /* 16 MB a place: a 4096 x 2304 frame is 14.2 MB */
#define B2L_MFC_REGIONS         36u             /* the block holds at most 32 frames; the self-test two more */
#define B2L_MFC_ENC_AT          0x20000000u
#define B2L_MFC_ENC_BYTES       0x04000000u     /* 64 MB: a 4096 x 2304 picture's three copies are 45 MB */
#define B2L_MFC_ENC_PLACES      2u

#define B2L_MFC_WINDOW_MB       (B2L_MFC_WINDOW_BYTES / B2L_SYSMMU_MB)
#define B2L_MFC_FRAME_MB        (B2L_MFC_FRAME_BYTES / B2L_SYSMMU_MB)
#define B2L_MFC_ENC_MB          (B2L_MFC_ENC_BYTES / B2L_SYSMMU_MB)
#define B2L_MFC_L2_TABLES       (B2L_MFC_WINDOW_MB + B2L_MFC_REGIONS * B2L_MFC_FRAME_MB + B2L_MFC_ENC_PLACES * B2L_MFC_ENC_MB)
#define B2L_MFC_TABLE_BYTES     (B2L_SYSMMU_L1_BYTES + B2L_MFC_L2_TABLES * B2L_SYSMMU_L2_BYTES)

/* where a frame's place begins in the block's addresses */
static inline uint32_t
b2l_mfc_region_at(uint32_t region)
{
	return B2L_MFC_FRAME_AT + region * B2L_MFC_FRAME_BYTES;
}

/* the second-level table for the block's address `at`, counted from the first; -1: none is made for it */
static inline int
b2l_sysmmu_l2_index(uint32_t at)
{
	if (at >= B2L_MFC_WINDOW_AT && at - B2L_MFC_WINDOW_AT < B2L_MFC_WINDOW_BYTES) {
		return (int)((at - B2L_MFC_WINDOW_AT) / B2L_SYSMMU_MB);
	}
	if (at >= B2L_MFC_FRAME_AT && (at - B2L_MFC_FRAME_AT) / B2L_MFC_FRAME_BYTES < B2L_MFC_REGIONS) {
		return (int)(B2L_MFC_WINDOW_MB + (at - B2L_MFC_FRAME_AT) / B2L_SYSMMU_MB);
	}
	if (at >= B2L_MFC_ENC_AT && (at - B2L_MFC_ENC_AT) / B2L_MFC_ENC_BYTES < B2L_MFC_ENC_PLACES) {
		return (int)(B2L_MFC_WINDOW_MB + B2L_MFC_REGIONS * B2L_MFC_FRAME_MB + (at - B2L_MFC_ENC_AT) / B2L_SYSMMU_MB);
	}
	return -1;
}

/* `tables` (B2L_MFC_TABLE_BYTES, zeroed): the word of the block's address `at`, or NULL when it has none */
static inline uint32_t *
b2l_sysmmu_words(uint32_t *tables, uint32_t at)
{
	const int index = b2l_sysmmu_l2_index(at);

	if (index < 0) {
		return NULL;
	}
	return tables + (B2L_SYSMMU_L1_BYTES + (uint32_t)index * B2L_SYSMMU_L2_BYTES) / 4 + (at % B2L_SYSMMU_MB) / B2L_SYSMMU_PAGE;
}

/*
 * The first-level words, once: `pa_of(ctx, offset)` is the physical address of
 * the tables' byte `offset` (the memory need not be one piece: only the first
 * level's 16 KB, and a second-level table is 1 KB inside one page). False when
 * an address will not do.
 */
static inline bool
b2l_sysmmu_name_tables(uint32_t *tables, uint64_t (*pa_of)(void *ctx, uint32_t offset), void *ctx)
{
	const uint64_t base = pa_of(ctx, 0);

	if (base == 0 || base >= B2L_SYSMMU_PA_END || (base & (B2L_SYSMMU_L1_BYTES - 1)) != 0) {
		return false;
	}
	for (uint32_t at = B2L_SYSMMU_PAGE; at < B2L_SYSMMU_L1_BYTES; at += B2L_SYSMMU_PAGE) {
		if (pa_of(ctx, at) != base + at) {
			return false;
		}
	}
	for (uint32_t mb = 0; mb < 4096; mb++) {
		const int index = b2l_sysmmu_l2_index(mb * B2L_SYSMMU_MB);

		if (index < 0) {
			tables[mb] = 0;
			continue;
		}
		const uint64_t pa = pa_of(ctx, B2L_SYSMMU_L1_BYTES + (uint32_t)index * B2L_SYSMMU_L2_BYTES);

		if (pa == 0 || pa >= B2L_SYSMMU_PA_END || (pa & (B2L_SYSMMU_L2_BYTES - 1)) != 0) {
			return false;
		}
		tables[mb] = (uint32_t)(pa >> 4) | B2L_SYSMMU_TABLE;
	}
	return true;
}

/* one 4 KB page of the block's addresses to `pa`; false: no table for it, or no page address, or something is there */
static inline bool
b2l_sysmmu_map(uint32_t *tables, uint32_t at, uint64_t pa)
{
	uint32_t *word = b2l_sysmmu_words(tables, at);

	if (word == NULL || (at & (B2L_SYSMMU_PAGE - 1)) != 0 || pa == 0 || (pa & (B2L_SYSMMU_PAGE - 1)) != 0 || pa >= B2L_SYSMMU_PA_END ||
	    *word != 0) {
		return false;
	}
	*word = (uint32_t)(pa >> 4) | B2L_SYSMMU_SMALL;
	return true;
}

static inline void
b2l_sysmmu_unmap(uint32_t *tables, uint32_t at)
{
	uint32_t *word = b2l_sysmmu_words(tables, at);

	if (word != NULL) {
		*word = 0;
	}
}

/* ---- the SysMMUs' registers (version 7) and what is written to them ---- */

#define B2L_SYSMMU_CTRL         0x000u          /* bit 0: translate; bit 1: block; bit 2: raise the fault interrupt */
#define B2L_SYSMMU_CFG          0x004u
#define B2L_SYSMMU_STATUS       0x008u
#define B2L_SYSMMU_BASE         0x00Cu          /* the first level's address >> 12 */
#define B2L_SYSMMU_FLUSH_ALL    0x010u
#define B2L_SYSMMU_VERSION      0x034u
#define B2L_SYSMMU_INT_STATUS   0x060u
#define B2L_SYSMMU_INT_CLEAR    0x064u
#define B2L_SYSMMU_FAULT_AT     0x070u
#define B2L_SYSMMU_FAULT_INFO   0x078u          /* bit 20: a write */
#define B2L_SYSMMU_TLB_CFG(n)   (0x2004u + (n) * 0x20u)
#define B2L_SYSMMU_TLB_MATCH(n) (0x2008u + (n) * 0x20u)
#define B2L_SYSMMU_TLB_ID(n)    (0x2014u + (n) * 0x20u)
#define B2L_SYSMMU_ON           0x5u
#define B2L_SYSMMU_BLOCKED      0x3u            /* nothing passes, nothing is translated */
#define B2L_SYSMMU_TLB_CFG_BITS 0x000000EEu
#define B2L_SYSMMU_TLB_MATCH_BITS 0xFFFF0300u
#define B2L_SYSMMU_CFG_KEPT     (~0x301F1F8Cu)
#define B2L_SYSMMU_CFG_QOS      ((1u << 11) | (15u << 7))       /* the block's own priority, 15, in the place of the request's */

/* the two SysMMUs' TLB ports as the phone's own device tree gives them: a setting, and whose requests it is for */
struct b2l_sysmmu_port {
	uint32_t setting, id;
};
static const struct b2l_sysmmu_port b2l_mfc_mmu0_ports[] = { { 0x160, 0 } };
static const struct b2l_sysmmu_port b2l_mfc_mmu1_ports[] = { { 0x160, 0 }, { 0x00010320, 0x00010001 } };

/*
 * One SysMMU made ready: its ports, its priority, the table's address, the TLB
 * emptied, and only then on. `wr` and `rd` are the caller's.
 */
static inline void
b2l_sysmmu_start(void *mmu, void (*wr)(void *mmu, uint32_t reg, uint32_t value), uint32_t (*rd)(void *mmu, uint32_t reg),
    const struct b2l_sysmmu_port *ports, uint32_t count, uint64_t base)
{
	for (uint32_t i = 0; i < count; i++) {
		wr(mmu, B2L_SYSMMU_TLB_CFG(i), ports[i].setting & B2L_SYSMMU_TLB_CFG_BITS);
		if (i != 0) {           /* port 0 is everyone else's: it matches nothing in particular */
			wr(mmu, B2L_SYSMMU_TLB_MATCH(i), ports[i].setting & B2L_SYSMMU_TLB_MATCH_BITS);
			wr(mmu, B2L_SYSMMU_TLB_ID(i), ports[i].id);
		}
	}
	wr(mmu, B2L_SYSMMU_CFG, (rd(mmu, B2L_SYSMMU_CFG) & B2L_SYSMMU_CFG_KEPT) | B2L_SYSMMU_CFG_QOS);
	wr(mmu, B2L_SYSMMU_BASE, (uint32_t)(base >> 12));
	wr(mmu, B2L_SYSMMU_FLUSH_ALL, 1);
	wr(mmu, B2L_SYSMMU_CTRL, B2L_SYSMMU_ON);
}
#endif
