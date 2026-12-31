/* SPDX-License-Identifier: BSD-2-Clause
 * Mali-G76 (Bifrost v7, TNOx r0p0) hardware layer shared by the kernel driver
 * (B2LMali.cpp), the recovery probe (tools/b2l-mali-probe.c) and the host test
 * (tests/test_mali_core.py). Free of kernel types so all three build it.
 *
 * Three parts: the descriptors of a fragment job that clears a surface, a
 * 4 KiB four-level GPU page table, and bring-up through a register interface.
 * Register offsets and descriptor layouts are the hardware's. Power domain,
 * clock and voltage are outside this file: bring-up needs the GPU block
 * already powered and clocked and never writes the PMU or CMU.
 */
#ifndef _B2L_MALI_CORE_H
#define _B2L_MALI_CORE_H

#include <stdint.h>
#include <stddef.h>

/* GPU_ID of this silicon: arch 7.2.1, product 1, r0p0. */
#define B2L_MALI_GPU_ID            0x72110000u

#define B2L_MALI_ID                0x000
#define B2L_MALI_L2_FEATURES       0x004
#define B2L_MALI_CORE_FEATURES     0x008
#define B2L_MALI_TILER_FEATURES    0x00c
#define B2L_MALI_MEM_FEATURES      0x010
#define B2L_MALI_MMU_FEATURES      0x014
#define B2L_MALI_AS_PRESENT        0x018
#define B2L_MALI_JS_PRESENT        0x01c
#define B2L_MALI_GPU_IRQ_RAWSTAT   0x020
#define B2L_MALI_GPU_IRQ_CLEAR     0x024
#define B2L_MALI_GPU_IRQ_MASK      0x028
#define B2L_MALI_GPU_COMMAND       0x030
#define B2L_MALI_GPU_STATUS        0x034
#define B2L_MALI_LATEST_FLUSH      0x038        /* counts the cache flushes the GPU has made */
#define B2L_MALI_GPU_FAULTSTATUS   0x03c
#define B2L_MALI_GPU_FAULTADDRESS  0x040
#define B2L_MALI_AFBC_FEATURES     0x04c
#define B2L_MALI_CYCLE_COUNT_LO    0x090
#define B2L_MALI_CYCLE_COUNT_HI    0x094
#define B2L_MALI_THREAD_MAX_THREADS 0x0a0
#define B2L_MALI_THREAD_MAX_WORKGROUP 0x0a4
#define B2L_MALI_THREAD_MAX_BARRIER 0x0a8
#define B2L_MALI_THREAD_FEATURES   0x0ac
#define B2L_MALI_TEXTURE_FEATURES(n) (0x0b0 + 4 * (n))
#define B2L_MALI_JS_FEATURES(n)    (0x0c0 + 4 * (n))
#define B2L_MALI_SHADER_PRESENT    0x100
#define B2L_MALI_TILER_PRESENT     0x110
#define B2L_MALI_L2_PRESENT        0x120
#define B2L_MALI_SHADER_READY      0x140
#define B2L_MALI_TILER_READY       0x150
#define B2L_MALI_L2_READY          0x160
#define B2L_MALI_SHADER_PWRON      0x180
#define B2L_MALI_TILER_PWRON       0x190
#define B2L_MALI_L2_PWRON          0x1a0
#define B2L_MALI_SHADER_PWROFF     0x1c0
#define B2L_MALI_TILER_PWROFF      0x1d0
#define B2L_MALI_L2_PWROFF         0x1e0
#define B2L_MALI_SHADER_PWRTRANS   0x200
#define B2L_MALI_TILER_PWRTRANS    0x210
#define B2L_MALI_L2_PWRTRANS       0x220
#define B2L_MALI_COHERENCY         0x300
#define B2L_MALI_THREAD_TLS_ALLOC  0x310
#define B2L_MALI_STACK_PRESENT     0xe00
#define B2L_MALI_JM_CONFIG         0xf00
#define B2L_MALI_SHADER_CONFIG     0xf04
#define B2L_MALI_L2_MMU_CONFIG     0xf0c
#define B2L_MALI_L2_MMU_LIMITS     (0x3fu << 12)   /* how much it may have under way to the memory; nought: no limit */
#define B2L_MALI_COHERENCY_ENABLE  0x304
#define B2L_MALI_COHERENCY_NONE    31u

#define B2L_MALI_CMD_SOFT_RESET    0x01
#define B2L_MALI_CMD_HARD_RESET    0x02
#define B2L_MALI_CMD_CYCLES_START  0x05
#define B2L_MALI_CMD_CYCLES_STOP   0x06
#define B2L_MALI_IRQ_RESET_DONE    (1u << 8)
#define B2L_MALI_IDVS_GROUP_DEFAULT (0xfu << 16)
#define B2L_MALI_SC_TLS_HASH       (1u << 17)

#define B2L_MALI_JOB_IRQ_RAWSTAT   0x1000
#define B2L_MALI_JOB_IRQ_CLEAR     0x1004
#define B2L_MALI_JOB_IRQ_MASK      0x1008
#define B2L_MALI_JOB_IRQ_JS_STATE  0x1010      /* taken when a bit is cleared: which slots had a chain on them, and 16 up one waiting */
#define B2L_MALI_JS0               0x1800
#define B2L_MALI_JS_STRIDE         0x80
#define B2L_MALI_SLOT_FRAGMENT     0
#define B2L_MALI_SLOT_TILER        1
#define B2L_MALI_JS_HEAD_LO        0x00
#define B2L_MALI_JS_COMMAND        0x20
#define B2L_MALI_JS_STATUS         0x24
#define B2L_MALI_JS_HEAD_NEXT_LO   0x40
#define B2L_MALI_JS_HEAD_NEXT_HI   0x44
#define B2L_MALI_JS_AFFINITY_NEXT_LO 0x50
#define B2L_MALI_JS_AFFINITY_NEXT_HI 0x54
#define B2L_MALI_JS_CONFIG_NEXT    0x58
#define B2L_MALI_JS_COMMAND_NEXT   0x60
#define B2L_MALI_JS_NOP            0u              /* in COMMAND_NEXT: takes back what has not begun */
#define B2L_MALI_JS_START          1u
#define B2L_MALI_JS_HARD_STOP      3u
#define B2L_MALI_JS_START_MMU      (1u << 10)      /* the address caches empty at each start: ARM's own driver never asks for it */
#define B2L_MALI_JS_CONFIG \
	((3u << 8) | B2L_MALI_JS_START_MMU | (3u << 12) | (8u << 16)) /* flush, MMU, priority */
/*
 * Round 136: flush reduction (a feature of the Mali-G76; Linux's panfrost asks for it on every GPU that has it).
 * A job starts with a flush of the GPU's caches, so that nothing it reads is older than what the CPU wrote.
 * With bit 14 of the job's configuration the GPU skips that flush when it has flushed already since the count
 * the driver read when the job was handed over (LATEST_FLUSH then, written to the slot's FLUSH_ID_NEXT): what
 * the CPU wrote before that count is behind a flush either way. The count has to be read after the client
 * finished writing the job, which a queued chain's is: when it is put on the queue.
 */
#define B2L_MALI_JS_FLUSH_ID_NEXT  0x70
#define B2L_MALI_JS_CONFIG_REDUCE  (1u << 14)
#define B2L_MALI_JOB_DONE(js)      (1u << (js))
#define B2L_MALI_JOB_FAILED(js)    (1u << ((js) + 16))

#define B2L_MALI_MMU_IRQ_RAWSTAT   0x2000
#define B2L_MALI_MMU_IRQ_CLEAR     0x2004
#define B2L_MALI_MMU_IRQ_MASK      0x2008
#define B2L_MALI_MMU_AS0_FAULT     ((1u << 0) | (1u << 16))   /* page fault, bus error of AS0 */
/* run_job's answer for a job stopped on a fault of its address space. */
#define B2L_MALI_STATUS_MMU_FAULT  0x100u
#define B2L_MALI_AS0               0x2400
#define B2L_MALI_AS_TRANSTAB_LO    0x00
#define B2L_MALI_AS_TRANSTAB_HI    0x04
#define B2L_MALI_AS_MEMATTR_LO     0x08
#define B2L_MALI_AS_MEMATTR_HI     0x0c
#define B2L_MALI_AS_COMMAND        0x18
#define B2L_MALI_AS_FAULTSTATUS    0x1c
#define B2L_MALI_AS_FAULTADDRESS_LO 0x20
#define B2L_MALI_AS_FAULTADDRESS_HI 0x24
#define B2L_MALI_AS_STATUS         0x28
#define B2L_MALI_AS_TRANSCFG_LO    0x30
#define B2L_MALI_AS_TRANSCFG_HI    0x34
#define B2L_MALI_AS_LOCKADDR_LO    0x10
#define B2L_MALI_AS_LOCKADDR_HI    0x14
#define B2L_MALI_AS_CMD_UPDATE     1u
#define B2L_MALI_AS_CMD_LOCK       2u
#define B2L_MALI_AS_CMD_FLUSH_PT   4u
#define B2L_MALI_AS_CMD_FLUSH_MEM  5u
#define B2L_MALI_CMD_CLEAN_INV_CACHES 0x08
#define B2L_MALI_IRQ_CLEAN_CACHES_DONE (1u << 17)
#define B2L_MALI_AS_ACTIVE         1u
/* AArch64 4 KiB walks, cached page-table reads with read-allocate. */
#define B2L_MALI_AS_TRANSCFG       (6ull | (2ull << 24) | (1ull << 30))
#define B2L_MALI_AS_MEMATTR \
	(0x88ull | (0x8full << 8) | (0x8dull << 16) | (0x88ull << 24) | \
	(0x8dull << 32) | (0x4cull << 40))

/* Descriptors, one 4 KiB page: job header + payload, FBD, render target. */
#define B2L_MALI_JOB_BYTES         0x400
#define B2L_MALI_FBD_OFFSET        0x100
#define B2L_MALI_RT_OFFSET         (B2L_MALI_FBD_OFFSET + 128)
#define B2L_MALI_SAMPLES_OFFSET    0x200
#define B2L_MALI_ROW_ALIGN         64u
#define B2L_MALI_JOB_FRAGMENT      9u

static inline void
b2l_mali_clear_job(void *page, uint64_t page_va, uint64_t rt_va, uint32_t width,
    uint32_t height, uint32_t stride, uint32_t colour)
{
	uint32_t *job = (uint32_t *)page;
	uint32_t *fbd = job + B2L_MALI_FBD_OFFSET / 4;
	uint32_t *rtd = job + B2L_MALI_RT_OFFSET / 4;
	uint16_t *samples = (uint16_t *)page + B2L_MALI_SAMPLES_OFFSET / 2;
	/* Bit 0 marks a Bifrost FBD; one render target, no ZS or CRC extension. */
	uint64_t pointer = (page_va + B2L_MALI_FBD_OFFSET) | 1;
	uint64_t samples_va = page_va + B2L_MALI_SAMPLES_OFFSET;
	unsigned i;

	for (i = 0; i < B2L_MALI_JOB_BYTES / 4; i++) {
		job[i] = 0;
	}
	samples[0] = samples[1] = 128;  /* one sample at the pixel centre */
	samples[64] = samples[65] = 128;

	job[4] = 1 | (B2L_MALI_JOB_FRAGMENT << 1) | (1u << 16); /* 64-bit, index 1 */
	job[9] = ((width - 1) >> 4) | (((height - 1) >> 4) << 16); /* tiles */
	job[10] = (uint32_t)pointer;
	job[11] = (uint32_t)(pointer >> 32);

	fbd[4] = (uint32_t)samples_va;
	fbd[5] = (uint32_t)(samples_va >> 32);
	fbd[8] = (width - 1) | ((height - 1) << 16);
	fbd[10] = (width - 1) | ((height - 1) << 16);
	fbd[11] = (2u << 6) | (8u << 9) | (1u << 24); /* tie break, 16x16, 1 KiB */

	rtd[0] = 1u << 26;              /* R8G8B8A8 tile buffer */
	rtd[1] = 1 | (19u << 3) | (2u << 8) | (0x688u << 16) | (1u << 31);
	rtd[8] = (uint32_t)rt_va;
	rtd[9] = (uint32_t)(rt_va >> 32);
	rtd[10] = stride;
	rtd[11] = stride * height;
	for (i = 12; i < 16; i++) {
		rtd[i] = colour;
	}
}

/*
 * GPU page table: `capacity` contiguous 4 KiB tables, the first is the root.
 *
 * Pages are inner shareable (SH = 3, bits 9:8), as Linux maps every Panfrost
 * buffer (io-pgtable sets SH_IS; with memory attribute 0x88, whose
 * shareability field is SH_MIDGARD_INNER, that is the Mali's internal
 * shareable domain, kept coherent through the L2). They were non-shareable
 * until boot 54, whose EAGL self-test drew the same quads three times in a
 * row: the first run of each new way of drawing came out empty and the next
 * two right, with the jobs at the same addresses. The tiler had read what the
 * previous run left at the vertex shader's output addresses, not what the
 * shader had just written, as boot 43 saw within IDVS jobs: non-shareable
 * write-back data written by the shader cores was not coherent with the
 * tiler's reads within one job chain (the chain's end flush wrote it back).
 */
#define B2L_MALI_PT_ENTRIES        512u
#define B2L_MALI_PT_TABLE          3ull
#define B2L_MALI_PT_PAGE \
	(3ull | (1ull << 6) | (3ull << 8) | (1ull << 10) | (1ull << 54)) /* RW, inner shareable, AF, no execute */
#define B2L_MALI_PT_EXECUTE        (1ull << 54)       /* clear this for shaders */
#define B2L_MALI_PT_ADDRESS        0x0000fffffffff000ull

/*
 * Round 126 (boot 126): which tables were written since the caller last took
 * them out of the processor's cache, one bit each. The driver used to clean
 * every table in use at each object made or freed: 1500 tables, 6 MB, for a
 * change of one or two of them, and with the lock every client waits for.
 */
#define B2L_MALI_PT_DIRTY_WORDS    64u     /* 4096 tables; more than that: all of them */

struct b2l_mali_pt {
	uint64_t *tables;
	uint64_t tables_pa;
	unsigned used, capacity;
	unsigned dirty_all;
	uint64_t dirty[B2L_MALI_PT_DIRTY_WORDS];
};

static inline void
b2l_mali_pt_touch(struct b2l_mali_pt *pt, const uint64_t *table)
{
	uint64_t index = (uint64_t)(table - pt->tables) / B2L_MALI_PT_ENTRIES;

	if (index >= B2L_MALI_PT_DIRTY_WORDS * 64u) {
		pt->dirty_all = 1;
	} else {
		pt->dirty[index / 64] |= 1ull << (index % 64);
	}
}

/*
 * The next run of written tables: its length, with the first one in *first,
 * and 0 when none is left. What it gives out counts as clean from then on.
 */
static inline unsigned
b2l_mali_pt_dirty_next(struct b2l_mali_pt *pt, unsigned *first)
{
	unsigned limit = pt->used < B2L_MALI_PT_DIRTY_WORDS * 64u ? pt->used : B2L_MALI_PT_DIRTY_WORDS * 64u;
	unsigned word, i;

	if (pt->dirty_all) {
		pt->dirty_all = 0;
		for (word = 0; word < B2L_MALI_PT_DIRTY_WORDS; word++) {
			pt->dirty[word] = 0;
		}
		*first = 0;
		return pt->used;
	}
	for (word = 0; word * 64u < limit; word++) {
		uint64_t bits = pt->dirty[word];
		unsigned start;

		if (!bits) {
			continue;
		}
		start = word * 64u;
		while (!(bits & 1)) {
			bits >>= 1;
			start++;
		}
		for (i = start; i < limit && (pt->dirty[i / 64] >> (i % 64) & 1); i++) {
			pt->dirty[i / 64] &= ~(1ull << (i % 64));
		}
		if (i == start) {               /* a bit past the tables in use: nothing to clean */
			pt->dirty[word] &= ~(1ull << (start % 64));
			continue;
		}
		*first = start;
		return i - start;
	}
	return 0;
}

static inline int
b2l_mali_pt_init(struct b2l_mali_pt *pt, uint64_t *tables, uint64_t tables_pa,
    unsigned capacity)
{
	unsigned i;

	if (!capacity || (tables_pa & 0xfff)) {
		return 0;
	}
	for (i = 0; i < capacity * B2L_MALI_PT_ENTRIES; i++) {
		tables[i] = 0;
	}
	pt->tables = tables;
	pt->tables_pa = tables_pa;
	pt->used = 1;
	pt->capacity = capacity;
	for (i = 0; i < B2L_MALI_PT_DIRTY_WORDS; i++) {
		pt->dirty[i] = 0;
	}
	pt->dirty_all = 1;              /* the zeroes just written */
	return 1;
}

static inline int
b2l_mali_pt_map_flags(struct b2l_mali_pt *pt, uint64_t va, uint64_t pa, uint64_t flags)
{
	uint64_t *table = pt->tables;
	int level;

	if ((va | pa) & 0xfff || va >> 48 || pa & ~B2L_MALI_PT_ADDRESS) {
		return 0;
	}
	for (level = 0; level < 3; level++) {
		unsigned index = (unsigned)(va >> (39 - 9 * level)) & (B2L_MALI_PT_ENTRIES - 1);
		uint64_t entry = table[index];

		if (!entry) {
			if (pt->used == pt->capacity) {
				return 0;
			}
			entry = (pt->tables_pa + (uint64_t)pt->used * 4096) | B2L_MALI_PT_TABLE;
			pt->used++;
			table[index] = entry;
			b2l_mali_pt_touch(pt, table);
		}
		table = pt->tables +
		    ((entry & B2L_MALI_PT_ADDRESS) - pt->tables_pa) / sizeof(uint64_t);
	}
	table[(va >> 12) & (B2L_MALI_PT_ENTRIES - 1)] = pa | flags;
	b2l_mali_pt_touch(pt, table);
	return 1;
}

/* Clear a page entry; the walk tables stay, so the same VA reuses them. */
static inline void
b2l_mali_pt_unmap(struct b2l_mali_pt *pt, uint64_t va)
{
	uint64_t *table = pt->tables;
	int level;

	for (level = 0; level < 3; level++) {
		uint64_t entry = table[(va >> (39 - 9 * level)) & (B2L_MALI_PT_ENTRIES - 1)];

		if (!entry) {
			return;
		}
		table = pt->tables +
		    ((entry & B2L_MALI_PT_ADDRESS) - pt->tables_pa) / sizeof(uint64_t);
	}
	if (table[(va >> 12) & (B2L_MALI_PT_ENTRIES - 1)]) {
		table[(va >> 12) & (B2L_MALI_PT_ENTRIES - 1)] = 0;
		b2l_mali_pt_touch(pt, table);
	}
}

static inline int
b2l_mali_pt_map(struct b2l_mali_pt *pt, uint64_t va, uint64_t pa)
{
	return b2l_mali_pt_map_flags(pt, va, pa, B2L_MALI_PT_PAGE);
}

static inline int
b2l_mali_pt_map_code(struct b2l_mali_pt *pt, uint64_t va, uint64_t pa)
{
	return b2l_mali_pt_map_flags(pt, va, pa, B2L_MALI_PT_PAGE & ~B2L_MALI_PT_EXECUTE);
}

/*
 * Round 127: which job of a chain failed, and what its draw points at.
 *
 * Boot 127 had 1233 failed jobs and the log said only the chain's address and
 * the address the GPU could not read; that the draws had no table of uniform
 * buffers was found by reading Panfrost's machine code. Job header and draw
 * descriptor as in Mesa's src/panfrost/lib/genxml/v7.xml (MIT): a vertex
 * (compute) job's draw is 64 bytes in, a tiler job's 128.
 */
typedef int (*b2l_mali_gpu_read)(void *ctx, uint64_t va, void *to, unsigned bytes);

struct b2l_mali_chain {
	unsigned jobs, draws;
	unsigned no_ubos, no_push, no_state;    /* draws whose pointer is 0 */
	int found;                              /* a job that is not done, the first one: */
	unsigned position, type;                /* from 1 */
	uint32_t status;
	uint64_t va, fault;
	uint32_t draw[32];                      /* type 4, 5 or 7 */
	int has_draw;
};

static inline uint64_t
b2l_mali_draw_pointer(const uint32_t *draw, unsigned word)
{
	return (uint64_t)draw[word] | (uint64_t)draw[word + 1] << 32;
}

#define B2L_MALI_DRAW_UBOS     6
#define B2L_MALI_DRAW_PUSH     12
#define B2L_MALI_DRAW_STATE    14
#define B2L_MALI_DRAW_STORAGE  28

static inline void
b2l_mali_chain_walk(b2l_mali_gpu_read read, void *ctx, uint64_t jc, struct b2l_mali_chain *c)
{
	uint32_t h[8], draw[32];
	unsigned i;

	for (i = 0; i < sizeof(*c); i++) {
		((uint8_t *)c)[i] = 0;
	}
	while (jc != 0 && c->jobs < 2048 && read(ctx, jc, h, sizeof(h))) {
		const unsigned type = h[4] >> 1 & 0x7f;
		const int drawing = (type == 4 || type == 5 || type == 7) &&
		    read(ctx, jc + (type == 7 ? 128 : 64), draw, sizeof(draw));

		c->jobs++;
		if (drawing) {
			c->draws++;
			c->no_ubos += b2l_mali_draw_pointer(draw, B2L_MALI_DRAW_UBOS) == 0;
			c->no_push += b2l_mali_draw_pointer(draw, B2L_MALI_DRAW_PUSH) == 0;
			c->no_state += b2l_mali_draw_pointer(draw, B2L_MALI_DRAW_STATE) == 0;
		}
		if (!c->found && h[0] != 1) {        /* 1: done */
			c->found = 1;
			c->position = c->jobs;
			c->type = type;
			c->status = h[0];
			c->va = jc;
			c->fault = (uint64_t)h[2] | (uint64_t)h[3] << 32;
			c->has_draw = drawing;
			for (i = 0; drawing && i < 32; i++) {
				c->draw[i] = draw[i];
			}
		}
		jc = (uint64_t)h[6] | (uint64_t)h[7] << 32;
	}
}

/*
 * Round 128 (boot 128): what the draws of a pass hold, for a job that fails
 * while it shades pixels. Round 127's lines said the chain of vertex and
 * tiler jobs was whole; Maps and the widgets still lost 271 fragment jobs
 * and nothing said to which draw. A tiler job's draw is the fragment
 * shader's: its state gives the counts of what the shader may index
 * (Renderer State, Texture and Uniform Buffer of the same v7.xml).
 */
#define B2L_MALI_NO_STATE      0x01u
#define B2L_MALI_NO_UBOS       0x02u   /* counted in the state, and no table */
#define B2L_MALI_NO_TEXTURES   0x04u
#define B2L_MALI_NO_SAMPLERS   0x08u
#define B2L_MALI_NO_STORAGE    0x10u
#define B2L_MALI_NO_PROGRAM    0x20u
#define B2L_MALI_UNREADABLE    0x40u   /* a table outside the process's buffers */
/*
 * Round 129 (boot 129): varyings counted in the state, and no table of them or
 * of their buffers. Panfrost joined a vertex shader to the first fragment
 * shader it drew with and kept that for every later partner; a first partner
 * that read no varying left the later ones no table, and they read address 0
 * (Maps). Found by reading Mesa, because nothing here looked at these two.
 */
#define B2L_MALI_NO_VARYINGS   0x80u
#define B2L_MALI_DRAW_VARYING_BUFFERS 20
#define B2L_MALI_DRAW_VARYINGS 22
#define B2L_MALI_FORMAT_CONSTANT 95u   /* a varying nobody wrote: the GPU reads no memory for it */

struct b2l_mali_look {
	unsigned ubos, textures, samplers, attributes, varyings;
	uint32_t ubo_zero;      /* bit i: entry i of the uniform table has no address (the first 32) */
	uint32_t texture_zero;  /* bit i: descriptor i is no texture, or has no surface (the first 16) */
	uint32_t varying_zero;  /* bit i: varying i is read from a buffer with no address (the first 16) */
	uint32_t missing;       /* B2L_MALI_NO_* */
	uint64_t program;
};

static inline void
b2l_mali_draw_look(b2l_mali_gpu_read read, void *ctx, const uint32_t *draw, struct b2l_mali_look *l)
{
	const uint64_t state = b2l_mali_draw_pointer(draw, B2L_MALI_DRAW_STATE);
	uint32_t s[5], table[64];
	unsigned i, n;

	for (i = 0; i < sizeof(*l); i++) {
		((uint8_t *)l)[i] = 0;
	}
	if (state == 0) {
		l->missing = B2L_MALI_NO_STATE;
		return;
	}
	if (!read(ctx, state, s, sizeof(s))) {
		l->missing = B2L_MALI_UNREADABLE;
		return;
	}
	l->program = (uint64_t)s[0] | (uint64_t)s[1] << 32;
	l->samplers = s[2] & 0xffff;
	l->textures = s[2] >> 16;
	l->attributes = s[3] & 0xffff;
	l->varyings = s[3] >> 16;
	l->ubos = s[4] & 0xff;
	l->missing |= l->program == 0 ? B2L_MALI_NO_PROGRAM : 0;
	l->missing |= b2l_mali_draw_pointer(draw, B2L_MALI_DRAW_STORAGE) == 0 ? B2L_MALI_NO_STORAGE : 0;
	l->missing |= l->samplers != 0 && b2l_mali_draw_pointer(draw, 10) == 0 ? B2L_MALI_NO_SAMPLERS : 0;
	n = l->ubos < 32 ? l->ubos : 32;
	if (n != 0) {
		const uint64_t at = b2l_mali_draw_pointer(draw, B2L_MALI_DRAW_UBOS);
		if (at == 0) {
			l->missing |= B2L_MALI_NO_UBOS;
		} else if (!read(ctx, at, table, n * 8)) {
			l->missing |= B2L_MALI_UNREADABLE;
		} else {
			for (i = 0; i < n; i++) {       /* Entries in bits 0 to 11, the address from bit 12 */
				l->ubo_zero |= (table[2 * i] >> 12) == 0 && table[2 * i + 1] == 0 ? 1u << i : 0;
			}
		}
	}
	n = l->varyings < 16 ? l->varyings : 16;
	if (n != 0) {
		/* Attribute and Attribute Buffer of the same v7.xml: 8 and 16 bytes. */
		const uint64_t records = b2l_mali_draw_pointer(draw, B2L_MALI_DRAW_VARYINGS),
		    buffers = b2l_mali_draw_pointer(draw, B2L_MALI_DRAW_VARYING_BUFFERS);
		if (records == 0 || buffers == 0) {
			l->missing |= B2L_MALI_NO_VARYINGS;
		} else {
			for (i = 0; i < n; i++) {
				uint32_t r[2], b[4];
				if (!read(ctx, records + 8 * i, r, sizeof(r)) ||
				    !read(ctx, buffers + 16 * (uint64_t)(r[0] & 0x1ff), b, sizeof(b))) {
					l->missing |= B2L_MALI_UNREADABLE;
					break;
				}
				/* the record: buffer in bits 0 to 8, format from bit 22; the buffer: type in
				 * bits 0 to 5 (1: an array), the address in the 50 bits from bit 6 */
				if ((r[0] >> 22 & 0xff) != B2L_MALI_FORMAT_CONSTANT && (b[0] & 0x3f) == 1 && (b[0] >> 6) == 0 &&
				    (b[1] & 0xffffff) == 0) {
					l->varying_zero |= 1u << i;
				}
			}
		}
	}
	n = l->textures < 16 ? l->textures : 16;
	if (n != 0) {
		const uint64_t at = b2l_mali_draw_pointer(draw, 8);
		if (at == 0) {
			l->missing |= B2L_MALI_NO_TEXTURES;
			return;
		}
		for (i = 0; i < n; i++) {
			uint32_t t[8], first[2];
			if (!read(ctx, at + 32 * i, t, sizeof(t))) {
				l->missing |= B2L_MALI_UNREADABLE;
				return;
			}
			const uint64_t surfaces = (uint64_t)t[4] | (uint64_t)t[5] << 32;
			if ((t[0] & 0xf) != 2 || surfaces == 0 || !read(ctx, surfaces, first, sizeof(first)) ||
			    (first[0] | first[1]) == 0) {
				l->texture_zero |= 1u << i;
			}
		}
	}
}

/* The draws of a chain by what they hold: each different kind once, with how
 * many draws are of it and the first one's place in the chain. `types`: a bit
 * for each job type looked at (1 << 7: tiler jobs, the fragment shader's side).
 * `fault`: an address the GPU gave, or 0; the table of the pass that begins
 * nearest below it is named in near_*. */
#define B2L_MALI_KINDS 8
struct b2l_mali_draws {
	unsigned draws, kinds, more;
	struct {
		struct b2l_mali_look look;
		unsigned count, first;
	} kind[B2L_MALI_KINDS];
	uint64_t near_bytes;            /* ~0: nothing within 1 MiB */
	unsigned near_draw, near_word;  /* the draw's place in the chain, the pointer's word in the draw (0: its program) */
	unsigned fault_job, fault_type; /* round 129: the job that begins at `fault`, from 1 (0: none does), and its type */
	uint32_t storage[6];            /* the first draw's Local Storage */
};

static inline void
b2l_mali_draws_look(b2l_mali_gpu_read read, void *ctx, uint64_t jc, unsigned types, uint64_t fault,
    struct b2l_mali_draws *p)
{
	static const uint8_t words[] = { B2L_MALI_DRAW_UBOS, 8, 10, B2L_MALI_DRAW_PUSH, B2L_MALI_DRAW_STATE, 16, 18, 20, 22,
		                         B2L_MALI_DRAW_STORAGE };
	uint32_t h[8], draw[32];
	unsigned i, k, jobs = 0;

	for (i = 0; i < sizeof(*p); i++) {
		((uint8_t *)p)[i] = 0;
	}
	p->near_bytes = ~0ull;
	while (jc != 0 && jobs < 2048 && read(ctx, jc, h, sizeof(h))) {
		const unsigned type = h[4] >> 1 & 0x7f;
		struct b2l_mali_look l;

		jobs++;
		if (fault != 0 && fault == jc) {
			/* Boot 129: a failed fragment job gave the address of a tiler job, the one
			 * whose fragments it was shading; the nearest table (352 bytes into the
			 * samplers of another draw) was reported instead and meant nothing. */
			p->fault_job = jobs;
			p->fault_type = type;
		}
		if ((type == 4 || type == 5 || type == 7) && (types & 1u << type) != 0 &&
		    read(ctx, jc + (type == 7 ? 128 : 64), draw, sizeof(draw))) {
			b2l_mali_draw_look(read, ctx, draw, &l);
			if (p->draws++ == 0) {
				(void)read(ctx, b2l_mali_draw_pointer(draw, B2L_MALI_DRAW_STORAGE), p->storage, sizeof(p->storage));
			}
			for (k = 0; k < p->kinds; k++) {
				const struct b2l_mali_look *o = &p->kind[k].look;
				if (o->ubos == l.ubos && o->textures == l.textures && o->samplers == l.samplers &&
				    o->ubo_zero == l.ubo_zero && o->texture_zero == l.texture_zero &&
				    o->varying_zero == l.varying_zero && o->missing == l.missing) {
					break;
				}
			}
			if (k < p->kinds) {
				p->kind[k].count++;
			} else if (p->kinds < B2L_MALI_KINDS) {
				p->kind[p->kinds].look = l;
				p->kind[p->kinds].count = 1;
				p->kind[p->kinds++].first = jobs;
			} else {
				p->more++;
			}
			for (i = 0; fault != 0 && i <= sizeof(words); i++) {
				const uint64_t at = i < sizeof(words) ? b2l_mali_draw_pointer(draw, words[i]) : l.program;
				if (at != 0 && fault >= at && fault - at < p->near_bytes && fault - at < (1u << 20)) {
					p->near_bytes = fault - at;
					p->near_draw = jobs;
					p->near_word = i < sizeof(words) ? words[i] : 0;
				}
			}
		}
		jc = (uint64_t)h[6] | (uint64_t)h[7] << 32;
	}
}

/* Register access and bounded wait, supplied by the caller. */
struct b2l_mali_io {
	void *ctx;
	uint32_t (*read)(void *ctx, uint32_t offset);
	void (*write)(void *ctx, uint32_t offset, uint32_t value);
	void (*delay_us)(void *ctx, uint32_t us);
	/*
	 * Microseconds of a clock that runs on its own, or NULL. Boot 91: a delay
	 * may sleep longer than asked (B2LMali sleeps at least 50 us and the
	 * scheduler adds to it), so counting 10 us a loop made the 1 s job
	 * timeout 8.8 s of a frozen screen. With a clock a wait ends on time.
	 */
	uint64_t (*now_us)(void *ctx);
	/*
	 * Round 136: the pause between two looks at a running job, or NULL for
	 * delay_us. `finished` are the job's bits of JOB_IRQ_RAWSTAT: B2LMali
	 * sleeps until the GPU's interrupt says one of them is set.
	 */
	void (*job_wait)(void *ctx, uint32_t finished);
	uint32_t cores;         /* round 171: those there are, once they were counted: a job is given all of them */
};

static inline uint32_t
b2l_mali_r(const struct b2l_mali_io *io, uint32_t offset)
{
	return io->read(io->ctx, offset);
}

static inline void
b2l_mali_w(const struct b2l_mali_io *io, uint32_t offset, uint32_t value)
{
	io->write(io->ctx, offset, value);
}

/*
 * Round 144: how long a wait looks without a pause. A command of the address
 * space ends in a few microseconds, and the pause is a sleep of 50 us and more
 * in B2LMali: every buffer object freed or mapped cost two of those with the
 * GPU's lock held (boot 150: 120 us a free, 4860 frees). B2L_MALI_SPIN_LOOKS
 * ends the looking under a clock that stands still.
 */
#define B2L_MALI_SPIN_US        10
#define B2L_MALI_SPIN_LOOKS     200

/* Wait until (register & mask) == value; 0 on timeout. */
static inline int
b2l_mali_wait(const struct b2l_mali_io *io, uint32_t offset, uint32_t mask,
    uint32_t value, uint32_t timeout_us)
{
	uint32_t waited;

	if (io->now_us != NULL) {
		const uint64_t start = io->now_us(io->ctx);
		for (unsigned looks = 0;; looks++) {
			if ((b2l_mali_r(io, offset) & mask) == value) {
				return 1;
			}
			const uint64_t passed = io->now_us(io->ctx) - start;
			if (passed > timeout_us) {
				return 0;
			}
			if (passed >= B2L_MALI_SPIN_US || looks >= B2L_MALI_SPIN_LOOKS) {
				io->delay_us(io->ctx, 10);
			}
		}
	}
	for (waited = 0; waited <= timeout_us; waited += 10) {
		if ((b2l_mali_r(io, offset) & mask) == value) {
			return 1;
		}
		io->delay_us(io->ctx, 10);
	}
	return 0;
}

/* Wait until any bit of mask is set in the register; 0 on timeout. */
static inline int
b2l_mali_wait_any(const struct b2l_mali_io *io, uint32_t offset, uint32_t mask, uint32_t timeout_us)
{
	const uint64_t start = io->now_us != NULL ? io->now_us(io->ctx) : 0;
	uint32_t waited = 0;

	for (;;) {
		if (b2l_mali_r(io, offset) & mask) {
			return 1;
		}
		if (io->now_us != NULL ? io->now_us(io->ctx) - start > timeout_us : waited > timeout_us) {
			return 0;
		}
		io->delay_us(io->ctx, 10);
		waited += 10;
	}
}

static inline void
b2l_mali_quiet_irqs(const struct b2l_mali_io *io)
{
	b2l_mali_w(io, B2L_MALI_GPU_IRQ_MASK, 0);
	b2l_mali_w(io, B2L_MALI_JOB_IRQ_MASK, 0);
	b2l_mali_w(io, B2L_MALI_MMU_IRQ_MASK, 0);
	b2l_mali_w(io, B2L_MALI_GPU_IRQ_CLEAR, 0xffffffffu);
	b2l_mali_w(io, B2L_MALI_JOB_IRQ_CLEAR, 0xffffffffu);
	b2l_mali_w(io, B2L_MALI_MMU_IRQ_CLEAR, 0xffffffffu);
}

static inline int
b2l_mali_soft_reset(const struct b2l_mali_io *io)
{
	b2l_mali_quiet_irqs(io);
	b2l_mali_w(io, B2L_MALI_GPU_COMMAND, B2L_MALI_CMD_SOFT_RESET);
	if (!b2l_mali_wait(io, B2L_MALI_GPU_IRQ_RAWSTAT, B2L_MALI_IRQ_RESET_DONE,
	    B2L_MALI_IRQ_RESET_DONE, 250000)) {
		/* Round 171: one that is stuck too deep for the soft one gets the other, as ARM's driver has it. */
		b2l_mali_w(io, B2L_MALI_GPU_COMMAND, B2L_MALI_CMD_HARD_RESET);
		if (!b2l_mali_wait(io, B2L_MALI_GPU_IRQ_RAWSTAT, B2L_MALI_IRQ_RESET_DONE, B2L_MALI_IRQ_RESET_DONE, 500000)) {
			return 0;
		}
	}
	b2l_mali_w(io, B2L_MALI_GPU_IRQ_CLEAR, 0xffffffffu);
	/* The same settings the Android driver applies to tNOx after reset. */
	b2l_mali_w(io, B2L_MALI_SHADER_CONFIG,
	    b2l_mali_r(io, B2L_MALI_SHADER_CONFIG) | B2L_MALI_SC_TLS_HASH);
	b2l_mali_w(io, B2L_MALI_JM_CONFIG,
	    b2l_mali_r(io, B2L_MALI_JM_CONFIG) | B2L_MALI_IDVS_GROUP_DEFAULT);
	b2l_mali_w(io, B2L_MALI_L2_MMU_CONFIG, b2l_mali_r(io, B2L_MALI_L2_MMU_CONFIG) & ~B2L_MALI_L2_MMU_LIMITS);
	b2l_mali_w(io, B2L_MALI_COHERENCY_ENABLE, B2L_MALI_COHERENCY_NONE);
	return 1;
}

/* L2 first and off last, as the hardware requires. 0 names the block that failed. */
static inline const char *
b2l_mali_power_on(const struct b2l_mali_io *io)
{
	uint32_t l2 = b2l_mali_r(io, B2L_MALI_L2_PRESENT);
	uint32_t tiler = b2l_mali_r(io, B2L_MALI_TILER_PRESENT);
	uint32_t shader = b2l_mali_r(io, B2L_MALI_SHADER_PRESENT);

	b2l_mali_w(io, B2L_MALI_L2_PWRON, l2);
	if (!b2l_mali_wait(io, B2L_MALI_L2_READY, l2, l2, 100000)) {
		return "l2";
	}
	b2l_mali_w(io, B2L_MALI_TILER_PWRON, tiler);
	if (!b2l_mali_wait(io, B2L_MALI_TILER_READY, tiler, tiler, 100000)) {
		return "tiler";
	}
	b2l_mali_w(io, B2L_MALI_SHADER_PWRON, shader);
	if (!b2l_mali_wait(io, B2L_MALI_SHADER_READY, shader, shader, 100000)) {
		return "shader";
	}
	return NULL;
}

static inline void
b2l_mali_cores_off(const struct b2l_mali_io *io)
{
	uint32_t shader = b2l_mali_r(io, B2L_MALI_SHADER_READY);
	uint32_t tiler = b2l_mali_r(io, B2L_MALI_TILER_READY);
	uint32_t l2 = b2l_mali_r(io, B2L_MALI_L2_READY);

	b2l_mali_w(io, B2L_MALI_SHADER_PWROFF, shader);
	b2l_mali_wait(io, B2L_MALI_SHADER_PWRTRANS, 0xffffffffu, 0, 100000);
	b2l_mali_w(io, B2L_MALI_TILER_PWROFF, tiler);
	b2l_mali_wait(io, B2L_MALI_TILER_PWRTRANS, 0xffffffffu, 0, 100000);
	b2l_mali_w(io, B2L_MALI_L2_PWROFF, l2);
	b2l_mali_wait(io, B2L_MALI_L2_PWRTRANS, 0xffffffffu, 0, 100000);
}

static inline int
b2l_mali_set_as0(const struct b2l_mali_io *io, uint64_t root_pa)
{
	b2l_mali_w(io, B2L_MALI_AS0 + B2L_MALI_AS_TRANSCFG_LO, (uint32_t)B2L_MALI_AS_TRANSCFG);
	b2l_mali_w(io, B2L_MALI_AS0 + B2L_MALI_AS_TRANSCFG_HI, (uint32_t)(B2L_MALI_AS_TRANSCFG >> 32));
	b2l_mali_w(io, B2L_MALI_AS0 + B2L_MALI_AS_TRANSTAB_LO, (uint32_t)root_pa);
	b2l_mali_w(io, B2L_MALI_AS0 + B2L_MALI_AS_TRANSTAB_HI, (uint32_t)(root_pa >> 32));
	b2l_mali_w(io, B2L_MALI_AS0 + B2L_MALI_AS_MEMATTR_LO, (uint32_t)B2L_MALI_AS_MEMATTR);
	b2l_mali_w(io, B2L_MALI_AS0 + B2L_MALI_AS_MEMATTR_HI, (uint32_t)(B2L_MALI_AS_MEMATTR >> 32));
	b2l_mali_w(io, B2L_MALI_AS0 + B2L_MALI_AS_COMMAND, B2L_MALI_AS_CMD_UPDATE);
	return b2l_mali_wait(io, B2L_MALI_AS0 + B2L_MALI_AS_STATUS, B2L_MALI_AS_ACTIVE, 0, 100000);
}

/*
 * Drop GPU TLB entries for [va, va + 2^log2_bytes), a naturally aligned region,
 * after its page entries changed. The GPU must be idle.
 */
static inline int
b2l_mali_flush_region(const struct b2l_mali_io *io, uint64_t va, unsigned log2_bytes)
{
	uint64_t lock = (va & ~((1ull << log2_bytes) - 1)) | (log2_bytes - 1);

	b2l_mali_w(io, B2L_MALI_AS0 + B2L_MALI_AS_LOCKADDR_LO, (uint32_t)lock);
	b2l_mali_w(io, B2L_MALI_AS0 + B2L_MALI_AS_LOCKADDR_HI, (uint32_t)(lock >> 32));
	b2l_mali_w(io, B2L_MALI_AS0 + B2L_MALI_AS_COMMAND, B2L_MALI_AS_CMD_LOCK);
	if (!b2l_mali_wait(io, B2L_MALI_AS0 + B2L_MALI_AS_STATUS, B2L_MALI_AS_ACTIVE, 0, 100000)) {
		return 0;
	}
	b2l_mali_w(io, B2L_MALI_AS0 + B2L_MALI_AS_COMMAND, B2L_MALI_AS_CMD_FLUSH_PT);
	return b2l_mali_wait(io, B2L_MALI_AS0 + B2L_MALI_AS_STATUS, B2L_MALI_AS_ACTIVE, 0, 100000);
}

/*
 * After a fault or a timeout: the address space stays stopped until the GPU is
 * reset. 1 with the GPU ready for the next job; 0 with the cores off, because
 * a GPU that did not come back from its reset runs nothing that could be
 * waited for: the caller resets it again before its next job.
 */
static inline int
b2l_mali_recover(const struct b2l_mali_io *io, uint64_t root_pa)
{
	if (b2l_mali_soft_reset(io) && b2l_mali_power_on(io) == NULL && b2l_mali_set_as0(io, root_pa)) {
		return 1;
	}
	b2l_mali_cores_off(io);
	return 0;
}

/* What the GPU's caches hold and the memory has not is written back, and nothing stays in them. Returns 1 when it was done. */
static inline int
b2l_mali_clean_caches(const struct b2l_mali_io *io)
{
	b2l_mali_w(io, B2L_MALI_GPU_IRQ_CLEAR, B2L_MALI_IRQ_CLEAN_CACHES_DONE);
	b2l_mali_w(io, B2L_MALI_GPU_COMMAND, B2L_MALI_CMD_CLEAN_INV_CACHES);
	const int cleaned = b2l_mali_wait(io, B2L_MALI_GPU_IRQ_RAWSTAT, B2L_MALI_IRQ_CLEAN_CACHES_DONE,
	    B2L_MALI_IRQ_CLEAN_CACHES_DONE, 100000);
	b2l_mali_w(io, B2L_MALI_GPU_IRQ_CLEAR, B2L_MALI_IRQ_CLEAN_CACHES_DONE);
	return cleaned;
}

/* Round 171: what the cores hold is written back before they lose their power (ARM's own order: a fault of this GPU otherwise). */
static inline void
b2l_mali_power_off(const struct b2l_mali_io *io)
{
	(void)b2l_mali_clean_caches(io);
	b2l_mali_cores_off(io);
}

/* Round 177: the shader cores alone, off and on again; the L2, the tiler and the address space stay. ARM's list of this GPU's faults wants
 * the caches cleaned before its cores go (TTRX_921). Nothing may be on the GPU. */
static inline int
b2l_mali_shaders(const struct b2l_mali_io *io, int on)
{
	const uint32_t shader = b2l_mali_r(io, B2L_MALI_SHADER_PRESENT);

	if (on) {
		b2l_mali_w(io, B2L_MALI_SHADER_PWRON, shader);
		return b2l_mali_wait(io, B2L_MALI_SHADER_READY, shader, shader, 20000);
	}
	if (!b2l_mali_clean_caches(io)) {
		return 0;
	}
	b2l_mali_w(io, B2L_MALI_SHADER_PWROFF, shader);
	return b2l_mali_wait(io, B2L_MALI_SHADER_PWRTRANS, 0xffffffffu, 0, 20000);
}

/*
 * Clean and invalidate all GPU caches (GPU_COMMAND CLEAN_INV_CACHES), then
 * drop every TLB entry of address space 0 with FLUSH_MEM over the region
 * 2^log2_bytes from 0. The GPU must be idle. Returns 1 when both finished.
 */
static inline int
b2l_mali_flush_everything(const struct b2l_mali_io *io, unsigned log2_bytes)
{
	int cleaned = b2l_mali_clean_caches(io);
	uint64_t lock = (uint64_t)(log2_bytes - 1);
	b2l_mali_w(io, B2L_MALI_AS0 + B2L_MALI_AS_LOCKADDR_LO, (uint32_t)lock);
	b2l_mali_w(io, B2L_MALI_AS0 + B2L_MALI_AS_LOCKADDR_HI, (uint32_t)(lock >> 32));
	b2l_mali_w(io, B2L_MALI_AS0 + B2L_MALI_AS_COMMAND, B2L_MALI_AS_CMD_LOCK);
	if (!b2l_mali_wait(io, B2L_MALI_AS0 + B2L_MALI_AS_STATUS, B2L_MALI_AS_ACTIVE, 0, 100000)) {
		return 0;
	}
	b2l_mali_w(io, B2L_MALI_AS0 + B2L_MALI_AS_COMMAND, B2L_MALI_AS_CMD_FLUSH_MEM);
	return cleaned && b2l_mali_wait(io, B2L_MALI_AS0 + B2L_MALI_AS_STATUS, B2L_MALI_AS_ACTIVE, 0, 100000);
}

/*
 * Run one job chain on a slot in address space 0 and wait for it. Returns the
 * JS_STATUS exception code (1 is done), 0 after a timeout, or
 * B2L_MALI_STATUS_MMU_FAULT plus the AS_FAULTSTATUS exception type when the
 * job faulted in the MMU; in both of the last two the job has been
 * hard-stopped and the address space needs a reset before the next job.
 *
 * Boot 91: a job that reads an unmapped address does not finish. It waits on
 * its page fault (MMU_IRQ_RAWSTAT, AS0) until somebody answers; nobody did,
 * and the timeout (8.8 s, see now_us) froze the screen three times. A fault
 * now stops the job at once.
 */
static inline void
b2l_mali_slot_start(const struct b2l_mali_io *io, unsigned slot, uint64_t job_va, uint32_t config, uint32_t flush_id)
{
	const uint32_t js = B2L_MALI_JS0 + slot * B2L_MALI_JS_STRIDE;
	const uint32_t shader = io->cores != 0 ? io->cores : b2l_mali_r(io, B2L_MALI_SHADER_PRESENT);

	b2l_mali_w(io, js + B2L_MALI_JS_HEAD_NEXT_LO, (uint32_t)job_va);
	b2l_mali_w(io, js + B2L_MALI_JS_HEAD_NEXT_HI, (uint32_t)(job_va >> 32));
	b2l_mali_w(io, js + B2L_MALI_JS_AFFINITY_NEXT_LO, shader);
	b2l_mali_w(io, js + B2L_MALI_JS_AFFINITY_NEXT_HI, 0);
	b2l_mali_w(io, js + B2L_MALI_JS_CONFIG_NEXT, config);
	if (config & B2L_MALI_JS_CONFIG_REDUCE) {
		b2l_mali_w(io, js + B2L_MALI_JS_FLUSH_ID_NEXT, flush_id);
	}
	b2l_mali_w(io, js + B2L_MALI_JS_COMMAND_NEXT, B2L_MALI_JS_START);
}

/* With nothing else on the GPU: whatever was raised before is cleared. */
static inline void
b2l_mali_start_job(const struct b2l_mali_io *io, unsigned slot, uint64_t job_va, uint32_t config, uint32_t flush_id)
{
	b2l_mali_w(io, B2L_MALI_JOB_IRQ_CLEAR, 0xffffffffu);
	b2l_mali_w(io, B2L_MALI_MMU_IRQ_CLEAR, B2L_MALI_MMU_AS0_FAULT);
	b2l_mali_slot_start(io, slot, job_va, config, flush_id);
}

/* Round 170: with a job on the other slot, whose bits stay as they are: it may have ended since anybody looked. */
static inline void
b2l_mali_start_beside(const struct b2l_mali_io *io, unsigned slot, uint64_t job_va, uint32_t config, uint32_t flush_id)
{
	b2l_mali_w(io, B2L_MALI_JOB_IRQ_CLEAR, B2L_MALI_JOB_DONE(slot) | B2L_MALI_JOB_FAILED(slot));
	b2l_mali_slot_start(io, slot, job_va, config, flush_id);
}

/* (round 144: the start and the wait apart, for b2l_mali_chain.h) */
static inline uint32_t
b2l_mali_finish_job(const struct b2l_mali_io *io, unsigned slot, uint32_t timeout_us)
{
	const uint32_t js = B2L_MALI_JS0 + slot * B2L_MALI_JS_STRIDE;
	const uint32_t finished = B2L_MALI_JOB_DONE(slot) | B2L_MALI_JOB_FAILED(slot);
	uint32_t status;

	/* As b2l_mali_wait, but a fault of the address space ends the wait too. */
	const uint64_t start = io->now_us != NULL ? io->now_us(io->ctx) : 0;
	uint32_t waited = 0, irq;
	for (;;) {
		irq = b2l_mali_r(io, B2L_MALI_JOB_IRQ_RAWSTAT);
		if ((irq & finished) == B2L_MALI_JOB_DONE(slot)) {
			return 1;
		}
		if (irq & finished) {
			status = b2l_mali_r(io, js + B2L_MALI_JS_STATUS);
			return status ? status : 1;
		}
		if (b2l_mali_r(io, B2L_MALI_MMU_IRQ_RAWSTAT) & B2L_MALI_MMU_AS0_FAULT) {
			uint32_t fault = b2l_mali_r(io, B2L_MALI_AS0 + B2L_MALI_AS_FAULTSTATUS);
			b2l_mali_w(io, js + B2L_MALI_JS_COMMAND, B2L_MALI_JS_HARD_STOP);
			b2l_mali_wait_any(io, B2L_MALI_JOB_IRQ_RAWSTAT, finished, 2000);
			return B2L_MALI_STATUS_MMU_FAULT | (fault & 0xffu);
		}
		if (io->now_us != NULL ? io->now_us(io->ctx) - start > timeout_us : waited > timeout_us) {
			break;
		}
		if (io->job_wait != NULL && io->now_us != NULL) {
			io->job_wait(io->ctx, finished);
		} else {
			io->delay_us(io->ctx, 10);
		}
		waited += 10;
	}
	/* Boot 91: this waited for DONE and FAILED both, which a stopped job never
	 * raises (FAILED only), so every timeout added the whole 100 ms. */
	b2l_mali_w(io, js + B2L_MALI_JS_COMMAND, B2L_MALI_JS_HARD_STOP);
	b2l_mali_wait_any(io, B2L_MALI_JOB_IRQ_RAWSTAT, finished, 100000);
	return 0;
}

static inline uint32_t
b2l_mali_run_job_from(const struct b2l_mali_io *io, unsigned slot, uint64_t job_va, uint32_t timeout_us, int reduce,
    uint32_t flush_id)
{
	b2l_mali_start_job(io, slot, job_va, B2L_MALI_JS_CONFIG | (reduce ? B2L_MALI_JS_CONFIG_REDUCE : 0), flush_id);
	return b2l_mali_finish_job(io, slot, timeout_us);
}

/* A job that always starts with the flush: every job until round 136, and still the ones not queued. */
static inline uint32_t
b2l_mali_run_job(const struct b2l_mali_io *io, unsigned slot, uint64_t job_va, uint32_t timeout_us)
{
	return b2l_mali_run_job_from(io, slot, job_va, timeout_us, 0, 0);
}

#endif /* _B2L_MALI_CORE_H */
