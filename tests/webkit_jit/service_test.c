/* SPDX-License-Identifier: BSD-2-Clause
 * osfmk/arm64/b2l_jit.c whole, on a made-up kernel: memory with what the data cache has, what has reached the point where
 * instructions are fetched from, and what the cores fetch; and EL0 running iOS's loop (tests/test_webkit_jit.py). */
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define PAGE_SIZE 4096u
#define PAGE_MASK 4095u
#define WORDS     1024u
#undef MIN
#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define STARTUP(a, b, c)
#define LCK_GRP_DECLARE(a, b) static int a __attribute__((unused))
#define LCK_MTX_DECLARE(a, b) static int a
#define KERN_SUCCESS 0
#define TRUE 1
#define VMRL_SH_STREAM_NO_HOLES 1
#define VM_PROT_READ 1
#define VM_PROT_WRITE 2
#define VM_PROT_EXECUTE 4
#define VM_OBJECT_NULL ((vm_object_t)0)
#define VM_PAGE_NULL ((vm_page_t)0)

/* what is held: nothing may be when memory of the user is touched */
static int mutex_held, map_held, object_held;
static void lck_mtx_lock(int *m) { assert(!*m && !map_held && !object_held); *m = 1; mutex_held = 1; }
static void lck_mtx_unlock(int *m) { assert(*m); *m = 0; mutex_held = 0; }

#define BASE   UINT64_C(0x900000000)
#define ROOM_PAGES 256u
#define PAGES  (ROOM_PAGES + 160u)
#define USER_MAX UINT64_C(0xfc0000000)
#define FAR_BASE (BASE + (UINT64_C(1) << 28))    /* the last pages are 256 MB further on */
#define FAR_PAGES 2u

typedef struct vm_page {
	bool vmp_busy, vmp_absent, vmp_error, vmp_cleaning, dirty, resident, out_of_reach, canonical;
	uint32_t words[WORDS], ready[WORDS], fetched[WORDS];
	unsigned changed;
} *vm_page_t;
static struct vm_page pages[PAGES + FAR_PAGES];
typedef struct vm_object { bool internal; void *vo_copy; } *vm_object_t;
typedef struct vm_map_entry { bool is_sub_map, used_for_jit, needs_copy; int protection; vm_object_t object; } *vm_map_entry_t;
typedef struct vm_map { int unused; } *vm_map_t;
typedef uint64_t vm_object_offset_t;
static struct vm_object the_object = { .internal = true };
static struct vm_map_entry the_entry = { .used_for_jit = true, .protection = VM_PROT_READ | VM_PROT_EXECUTE, .object = &the_object };
static struct vm_map the_map;
static void (*between)(void);
static unsigned looked_up;

static vm_page_t
page_of(uint64_t at)
{
	if (at >= FAR_BASE && at < FAR_BASE + FAR_PAGES * PAGE_SIZE) {
		return &pages[PAGES + (at - FAR_BASE) / PAGE_SIZE];
	}
	return at >= BASE && at < BASE + PAGES * PAGE_SIZE ? &pages[(at - BASE) / PAGE_SIZE] : NULL;
}
static uint32_t *word_of(uint64_t at) { return &page_of(at)->words[(at & PAGE_MASK) / 4]; }

struct ctx { uint64_t start; };
#define VM_MAP_LOCK_CTX_DECLARE(name) struct ctx private_ctx, *name = &private_ctx
static int
vm_map_range_sh_lock(struct ctx *c, vm_map_t *map, uint64_t start, uint64_t end, int flags)
{
	assert(*map == &the_map && !(start & PAGE_MASK) && end == start + PAGE_SIZE && flags == VMRL_SH_STREAM_NO_HOLES);
	assert(!map_held && !object_held && !mutex_held);
	looked_up++;
	if (between) {
		between();
	}
	if (!page_of(start)) {
		return 1;
	}
	map_held = 1;
	*map = NULL;
	c->start = start;
	return 0;
}
static void vm_map_range_sh_unlock(struct ctx *c, vm_map_t *map) { assert(map_held && !object_held && c); map_held = 0; *map = &the_map; }
static vm_map_entry_t vm_map_range_stream_next(struct ctx *c) { assert(map_held && c); return &the_entry; }
static uint64_t vm_map_lock_ctx_offset_for_parent_address(struct ctx *c, uint64_t at) { assert(map_held && at == c->start); return at; }
static vm_object_t VME_OBJECT(vm_map_entry_t e) { assert(map_held); return e->object; }
static void vm_object_lock(vm_object_t o) { assert(o && map_held && !object_held); object_held = 1; }
static void vm_object_unlock(vm_object_t o) { assert(o && object_held); object_held = 0; }
static uint64_t vm_object_trunc_page(uint64_t at) { return at & ~(uint64_t)PAGE_MASK; }
static vm_page_t
vm_page_lookup(vm_object_t o, uint64_t at)
{
	assert(object_held && o);
	vm_page_t m = page_of(at);
	return m && m->resident ? m : NULL;
}
static bool vm_page_is_canonical(vm_page_t m) { return m->canonical; }
static uint64_t VM_PAGE_GET_PHYS_PAGE(vm_page_t m) { return (uint64_t)(m - pages) + 1; }
static uint64_t ptoa(uint64_t n) { return n; }
static uintptr_t
phystokv(uint64_t n)
{
	assert(object_held && n && n <= PAGES + FAR_PAGES);
	vm_page_t m = &pages[n - 1];
	assert(!m->vmp_busy && !m->vmp_absent && !m->vmp_error && !m->vmp_cleaning && m->resident && m->canonical);
	return (uintptr_t)m->words;
}
#define SET_PAGE_DIRTY(m, all) do { assert(object_held && (all)); (m)->dirty = true; (m)->changed++; } while (0)

static int touch(uint64_t at)
{
	vm_page_t m = page_of(at);
	assert(!map_held && !object_held && !mutex_held);
	if (!m || m->out_of_reach) {
		return EFAULT;
	}
	m->resident = true;
	return 0;
}

/* the code EL0 runs, and its registers */
#define CODE UINT64_C(0x180001000)
static uint32_t code[32];
static bool code_unreadable;
typedef struct arm_saved_state { uint64_t x[29], fp, lr, sp, pc; } arm_saved_state_t;
static uint64_t get_saved_state_reg(arm_saved_state_t *s, unsigned i) { assert(i < 29); return s->x[i]; }
static uint64_t get_saved_state_fp(arm_saved_state_t *s) { return s->fp; }
static uint64_t get_saved_state_lr(arm_saved_state_t *s) { return s->lr; }
static uint64_t get_saved_state_pc(arm_saved_state_t *s) { return s->pc; }
static void set_user_saved_state_reg(arm_saved_state_t *s, unsigned i, uint64_t v) { assert(i < 29); s->x[i] = v; }
static void set_saved_state_fp(arm_saved_state_t *s, uint64_t v) { s->fp = v; }
static void set_user_saved_state_lr(arm_saved_state_t *s, uint64_t v) { s->lr = v; }
static void set_user_saved_state_pc(arm_saved_state_t *s, uint64_t v) { s->pc = v; }

static int
copyin(uint64_t at, void *out, size_t size)
{
	if (at >= CODE && at + size <= CODE + sizeof(code)) {
		assert(!map_held && !object_held && !mutex_held);
		if (code_unreadable) {
			return EFAULT;
		}
		memcpy(out, (char *)code + (at - CODE), size);
		return 0;
	}
	assert(size <= PAGE_SIZE - (at & PAGE_MASK));
	if (touch(at)) {
		return EFAULT;
	}
	memcpy(out, word_of(at), size);
	return 0;
}

static unsigned syncs;
static uint64_t synced_bytes;
int
b2l_user_code_sync(uint64_t start, uint64_t end, uint64_t data, uint64_t instructions)
{
	assert(start < end && !(start & 63) && end <= USER_MAX && data && data <= 64 && instructions && instructions <= 64);
	syncs++;
	for (int pass = 0; pass < 2; pass++) {
		for (uint64_t at = start; at < end; at += pass ? instructions : data) {
			if (touch(at)) {
				return EFAULT;
			}
			vm_page_t m = page_of(at);
			unsigned w = (at & PAGE_MASK & ~63u) / 4;
			memcpy(pass ? &m->fetched[w] : &m->ready[w], pass ? &m->ready[w] : &m->words[w], 64);
		}
	}
	synced_bytes += end - start;
	return 0;
}
static unsigned data_ops[5];
static uint64_t data_at;
int
b2l_user_data_line(uint64_t at, unsigned what)
{
	assert(what < 5 && at < USER_MAX);
	if (touch(at)) {
		return EFAULT;
	}
	data_ops[what]++;
	data_at = at;
	return 0;
}

static int args[3];                     /* b2l_arm64e_compat, b2l_jit, b2l_wk_jit: -1 not given */
static bool
PE_parse_boot_argn(const char *name, void *out, unsigned size)
{
	int which = !strcmp(name, "b2l_arm64e_compat") ? 0 : !strcmp(name, "b2l_jit") ? 1 : !strcmp(name, "b2l_wk_jit") ? 2 : 3;
	assert(which < 3 && size == sizeof(int));
	if (args[which] < 0) {
		return false;
	}
	memcpy(out, &args[which], sizeof(int));
	return true;
}
static uint64_t task_now = 7;
static bool arm64e_now = true;
static int current_task(void) { return 0; }
static uint64_t get_task_uniqueid(int t) { (void)t; return task_now; }
static bool b2l_arm64e_current_task(void) { return arm64e_now; }
static vm_map_t current_map(void) { return &the_map; }
#define vm_map_max(m) USER_MAX

#define B2L_JIT_HOST_TEST 1
#include "b2l_jit.h"
#include "b2l_jit.c"

/* ---- */
#define SYNDROME(rt, crm, op2, read) (UINT64_C(0x18) << 26 | 1u << 25 | 1u << 20 | (op2) << 17 | 3u << 14 | 7u << 10 | (rt) << 5 | (crm) << 1 | (read))
#define IC(rt) SYNDROME(rt, 5u, 1u, 0u)
#define RETAB  0xd65f0fffu
#define RET    0xd65f03c0u
#define BLRAB  0xd73f0e1eu              /* blrab x16, x30: what boot 110 fell on */
#define BLR16  0xd63f0200u
#define FJ     0x1e7e0128u              /* fjcvtzs w8, d9 */

static void
again(int compat, int parts, int webkit)
{
	args[0] = compat;
	args[1] = parts;
	args[2] = webkit;
	memset(&b2l_jit_count, 0, sizeof(b2l_jit_count));
	memset(b2l_jit_pools, 0, sizeof(b2l_jit_pools));
	b2l_jit_pools_next = 0;
	for (unsigned i = 0; i < PAGES + FAR_PAGES; i++) {
		memset(&pages[i], 0, sizeof(pages[i]));
		pages[i].canonical = true;
		for (unsigned w = 0; i >= ROOM_PAGES && w < WORDS; w++) {
			pages[i].words[w] = 0x91000000u | w;         /* ordinary instructions, written and not yet ready */
			pages[i].fetched[w] = 0;
		}
	}
	the_entry = (struct vm_map_entry){ .used_for_jit = true, .protection = VM_PROT_READ | VM_PROT_EXECUTE, .object = &the_object };
	the_object = (struct vm_object){ .internal = true };
	between = NULL;
	arm64e_now = true;
	task_now = 7;
	code_unreadable = false;
	syncs = looked_up = 0;
	synced_bytes = 0;
	memset(data_ops, 0, sizeof(data_ops));
	b2l_jit_init();
}

/* A loop which does what the service looks for: the line in xA, minus the lines left in xN, xC counts down to a barrier,
 * which is left out if xF is not zero. */
enum { LOOP_WORDS = 12 };
static struct { unsigned a, c, n, f; } reg;
static uint32_t add_imm(uint32_t kind, unsigned r, unsigned by) { return kind | by << 10 | r << 5 | r; }
#define ADD(r, by)  add_imm(0x91000000u, r, by)
#define ADDS(r, by) add_imm(0xb1000000u, r, by)
#define SUBS(r, by) add_imm(0xf1000000u, r, by)
#define BNE(words)  (0x54000001u | ((uint32_t)(words) & 0x7ffffu) << 5)
#define MOV(r, v)   (0xd2800000u | (uint32_t)(v) << 5 | (r))
#define DSB_ISH     0xd5033b9fu
#define ISB         0xd5033fdfu
static void
make_loop(uint32_t w[LOOP_WORDS])
{
	w[0] = 0xd50b7520u | reg.a;                     /* ic ivau */
	w[1] = ADD(reg.a, 64);
	w[2] = SUBS(reg.c, 1);
	w[3] = BNE(4);
	w[4] = 0xb4000000u | 8u << 5 | reg.f;           /* cbz */
	w[5] = DSB_ISH;
	w[6] = MOV(reg.c, 20);
	w[7] = ADDS(reg.n, 1);
	w[8] = BNE(-8);
	w[9] = DSB_ISH;
	w[10] = ISB;
	w[11] = 0xd65f03c0u;
}

static unsigned traps;
static uint64_t fell;

/* EL0 from CODE until it returns (true) or falls (false) */
static bool
run(arm_saved_state_t *s)
{
	bool zero = false;

	traps = 0;
	s->pc = CODE;
	for (unsigned steps = 0; steps < 2000000; steps++) {
		const uint32_t w = code[(s->pc - CODE) / 4];
		const unsigned d = w & 31, n = w >> 5 & 31;
		uint64_t next = s->pc + 4;
		if ((w & 0xffffffe0u) == 0xd50b7520u) {
			traps++;
			const arm_saved_state_t was = *s;
			const enum b2l_jit_answer a = b2l_jit_cache_trap(s, IC(d), &fell);
			if (a == B2L_JIT_FAULT) {
				assert(s->pc == was.pc);
				return false;
			}
			assert(a == B2L_JIT_SERVED && s->pc == was.pc + 4 && s->sp == was.sp);
			for (unsigned i = 0; i < 29; i++) {
				assert(i == reg.a || i == reg.n || s->x[i] == was.x[i]);
			}
			continue;
		} else if ((w & 0xffc00000u) == 0x91000000u) {
			s->x[d] = s->x[n] + (w >> 10 & 0xfff);
		} else if ((w & 0xffc00000u) == 0xf1000000u) {
			s->x[d] = s->x[n] - (w >> 10 & 0xfff);
			zero = s->x[d] == 0;
		} else if ((w & 0xffc00000u) == 0xb1000000u) {
			s->x[d] = s->x[n] + (w >> 10 & 0xfff);
			zero = s->x[d] == 0;
		} else if ((w & 0xff00001fu) == 0x54000001u) {
			if (!zero) {
				next = s->pc + (uint64_t)((int64_t)(int32_t)(w << 8 & 0xffffe000u) >> 11);
			}
		} else if ((w & 0xff000000u) == 0xb4000000u) {
			assert(s->x[d] == 0);           /* the other way reads iOS's page of facts, and comes back to the count */
			next = CODE + 4 * 7;
		} else if ((w & 0xffe00000u) == 0xd2800000u) {
			s->x[d] = w >> 5 & 0xffff;
		} else if (w == RET) {
			return true;
		} else {
			assert(w == 0xd5033b9fu || w == 0xd5033fdfu || w == 0xd503201fu);
		}
		s->pc = next;
	}
	assert(!"the loop does not end");
	return false;
}

static bool
ready(uint64_t at, uint64_t size)
{
	arm_saved_state_t s = { .sp = 0x1000 };
	for (unsigned i = 0; i < 29; i++) {
		s.x[i] = i * UINT64_C(0x1111111111);
	}
	s.x[reg.a] = at & ~UINT64_C(63);
	s.x[reg.n] = ~((size + (at & 63) - 1) >> 6);
	s.x[reg.c] = 20;
	s.x[reg.f] = 0;
	make_loop(code);
	return run(&s);
}

static void
all_seen(uint64_t start, uint64_t end)
{
	for (uint64_t at = start; at < end; at += 4) {
		vm_page_t m = page_of(at);
		assert(m->fetched[(at & PAGE_MASK) / 4] == m->words[(at & PAGE_MASK) / 4]);
	}
}

static uint64_t pool(unsigned page) { return BASE + (uint64_t)(ROOM_PAGES + page) * PAGE_SIZE; }

static void
arguments(void)
{
	static const struct { int compat, parts, webkit, on, given; } cases[] = {
		{ 1, -1, -1, 7, 1 }, { 1, 0, -1, 0, 0 }, { 1, 0, 1, 0, 1 }, { 1, -1, 0, 7, 0 }, { 1, 1, -1, 1, 1 }, { 1, 3, -1, 3, 1 },
		{ -1, -1, -1, 0, 0 }, { 0, 7, -1, 0, 0 }, { 1, 6, -1, 0, 0 },
	};
	for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
		again(cases[i].compat, cases[i].parts, cases[i].webkit);
		assert(b2l_jit_parts == cases[i].on);
		assert(b2l_jit_webkit() == !!cases[i].given);
		assert(b2l_jit_room(UINT64_C(0x20000000)) == (cases[i].on == 7 ? ROOM_PAGES * PAGE_SIZE : 0));
		assert(b2l_jit_room(0x10000) == 0);
		arm_saved_state_t s = { .x[9] = pool(0), .pc = CODE };
		memset(code, 0, sizeof(code));
		assert(b2l_jit_cache_trap(&s, IC(9), &fell) == (cases[i].on ? B2L_JIT_SERVED : B2L_JIT_NOT_MINE));
		assert(s.pc == CODE + (cases[i].on ? 4 : 0) && s.x[9] == pool(0) && syncs == !!cases[i].on);
	}
}

static void
which_instruction(void)
{
	again(1, -1, -1);
	memset(code, 0, sizeof(code));
	unsigned served = 0;
	for (unsigned crm = 0; crm < 16; crm++) {
		for (unsigned op2 = 0; op2 < 8; op2++) {
			for (unsigned read = 0; read < 2; read++) {
				arm_saved_state_t s = { .x[4] = pool(1) + 0x47, .pc = CODE };
				const bool mine = !read && op2 == 1 && (crm == 5 || (crm >= 10 && crm <= 14));
				assert(b2l_jit_cache_trap(&s, SYNDROME(4u, crm, op2, read), &fell) == (mine ? B2L_JIT_SERVED : B2L_JIT_NOT_MINE));
				assert(s.pc == CODE + 4 * mine && s.x[4] == pool(1) + 0x47);
				served += mine;
				assert(!mine || crm == 5 || data_at == pool(1) + 0x40);
			}
		}
	}
	assert(served == 6 && syncs == 1 && data_ops[B2L_CACHE_DC_CVAU] == 1 && data_ops[B2L_CACHE_DC_CVAC] == 3 && data_ops[B2L_CACHE_DC_CIVAC] == 1);
	/* the other groups of system instructions: reading CTR_EL0, dc zva, a register of the timer */
	arm_saved_state_t s = { .x[4] = pool(1), .pc = CODE };
	assert(b2l_jit_cache_trap(&s, (IC(4) & ~(UINT64_C(3) << 20)) | UINT64_C(3) << 20, &fell) == B2L_JIT_NOT_MINE);
	assert(b2l_jit_cache_trap(&s, (IC(4) & ~(UINT64_C(7) << 14)) | UINT64_C(0) << 14, &fell) == B2L_JIT_NOT_MINE);
	assert(b2l_jit_cache_trap(&s, (IC(4) & ~(UINT64_C(15) << 10)) | UINT64_C(14) << 10, &fell) == B2L_JIT_NOT_MINE);
	/* x29, x30, xzr; an address with a tag; one beyond EL0; one of nobody's */
	s = (arm_saved_state_t){ .fp = pool(2), .lr = pool(3) | UINT64_C(0xab) << 56, .pc = CODE };
	assert(b2l_jit_cache_trap(&s, IC(29), &fell) == B2L_JIT_SERVED && b2l_jit_cache_trap(&s, IC(30), &fell) == B2L_JIT_SERVED);
	all_seen(pool(2), pool(2) + 64);
	all_seen(pool(3), pool(3) + 64);
	assert(s.fp == pool(2) && s.lr == (pool(3) | UINT64_C(0xab) << 56));
	assert(b2l_jit_cache_trap(&s, IC(31), &fell) == B2L_JIT_FAULT && fell == 0);
	const unsigned before = syncs;
	s.x[0] = UINT64_C(0xfffffff007004000);
	assert(b2l_jit_cache_trap(&s, IC(0), &fell) == B2L_JIT_FAULT && fell == s.x[0]);
	assert(b2l_jit_cache_trap(&s, SYNDROME(0u, 14u, 1u, 0u), &fell) == B2L_JIT_FAULT && syncs == before && data_ops[B2L_CACHE_DC_CIVAC] == 1);
	s.x[0] = BASE - 64;
	assert(b2l_jit_cache_trap(&s, SYNDROME(0u, 11u, 1u, 0u), &fell) == B2L_JIT_FAULT && s.pc == CODE + 8);
}

static void
whole_ranges(void)
{
	static const struct { unsigned at, size, traps; } cases[] = {
		{ 0, 4, 1 }, { 60, 8, 1 }, { 63, 1, 1 }, { 0, 64, 1 }, { 4, 64, 1 }, { 100, 5000, 1 }, { 0, 64 * 19, 1 }, { 0, 64 * 20, 1 }, { 0, 64 * 21, 1 },
		{ 0, 262144, 1 }, { 0, 262148, 2 }, { 32, 600000, 3 },
	};
	for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
		again(1, -1, -1);
		assert(ready(pool(0) + cases[i].at, cases[i].size) && traps == cases[i].traps);
		const uint64_t start = (pool(0) + cases[i].at) & ~UINT64_C(63), end = (pool(0) + cases[i].at + cases[i].size + 63) & ~UINT64_C(63);
		all_seen(start, end);
		assert(synced_bytes == end - start);            /* each line once, and no other */
		assert(b2l_jit_count.lines == (end - start) / 64 && b2l_jit_count.calls == traps && !b2l_jit_count.faults);
		assert(looked_up == 0);                         /* nothing to change: no lock of the map taken */
	}
	/* not quite iOS's loop: a line at a time, and still all of it */
	for (unsigned k = 1; k < 9; k++) {
		again(1, -1, -1);
		uint32_t w[LOOP_WORDS];
		make_loop(w);
		w[k] = k == 1 ? ADD(9, 64) : k == 2 ? SUBS(3, 1) : k == 3 ? BNE(5) : k == 4 ? B2L_JIT_NOP : k == 5 ? ISB : k == 6 ? MOV(3, 20) :
		    k == 7 ? ADDS(10, 1) : BNE(-8);
		uint64_t x[31] = { [2] = 20, [9] = pool(0), [10] = (uint64_t)-5 };
		unsigned counter;
		assert(b2l_jit_loop(&w[1], 9, x, &counter) == (k == 1 || k >= 7 ? 5 : 0));
		assert(b2l_jit_loop(&w[1], 8, x, &counter) == 0);
		if (k == 1) {
			w[7] = ADDS(9, 1);              /* counts in the register of the line */
			assert(b2l_jit_loop(&w[1], 9, x, &counter) == 0);
			w[7] = ADDS(2, 1);              /* and in the countdown's */
			assert(b2l_jit_loop(&w[1], 9, x, &counter) == 0);
			w[7] = ADDS(10, 2);             /* by two */
			assert(b2l_jit_loop(&w[1], 9, x, &counter) == 0);
			w[7] = ADDS(10, 1);
			w[1] = ADD(9, 32);              /* lines of 32 */
			assert(b2l_jit_loop(&w[1], 9, x, &counter) == 0);
			w[1] = ADD(9, 64);
			w[8] = BNE(-7);                 /* back to the instruction after */
			assert(b2l_jit_loop(&w[1], 9, x, &counter) == 0);
		}
	}
	again(1, -1, -1);
	code_unreadable = true;
	assert(ready(pool(0), 64 * 30) && traps == 30);
	all_seen(pool(0), pool(0) + 64 * 30);
}

static void
plain(void)
{
	static const struct { uint32_t was, now; } words[] = {
		{ RETAB, RET }, { 0xd65f0bff, RET }, { BLRAB, BLR16 }, { 0xd71f0a11, 0xd61f0200 }, { 0xd63f081f, 0xd63f0000 }, { 0xd61f0d1f, 0xd61f0100 },
		{ 0xdac10e11, B2L_JIT_NOP }, { 0xdac11e30, B2L_JIT_NOP }, { 0xdac147f1, B2L_JIT_NOP }, { 0xdac123f0, B2L_JIT_NOP },
		{ 0xf8208528, 0xf9402128 }, { 0x38bfc128, 0x08dffd28 }, { 0xf8bfc128, 0xc8dffd28 },
		/* as they are */
		{ 0xd503237f, 0xd503237f }, { 0xd50323ff, 0xd50323ff }, { RET, RET }, { 0x9ac03020, 0x9ac03020 }, { 0x1e7e013f, 0x1e7e013f },
		{ 0x00000000, 0 }, { 0xffffffff, 0xffffffff }, { 0xd4200000, 0xd4200000 }, { 0x14000010, 0x14000010 },
	};
	const unsigned n = sizeof(words) / sizeof(words[0]);
	for (unsigned way = 0; way < 12; way++) {
		again(1, way == 1 ? 1 : 3, -1);
		bool changes = way == 0 || way == 11;
		vm_page_t m = page_of(pool(5));
		for (unsigned i = 0; i < n; i++) {
			m->words[200 + i] = words[i].was;
		}
		switch (way) {
		case 2: arm64e_now = false; break;                      /* an ordinary process */
		case 3: the_entry.used_for_jit = false; break;          /* not JIT memory: a program's own pages, say */
		case 4: the_entry.protection = VM_PROT_READ | VM_PROT_WRITE; break;
		case 5: the_entry.needs_copy = true; break;             /* the page is another process's too */
		case 6: the_object.vo_copy = &the_object; break;
		case 7: the_object.internal = false; break;
		case 8: m->vmp_busy = true; break;
		case 9: m->canonical = false; break;
		case 10: the_entry.object = NULL; break;
		}
		assert(ready(pool(5) + 700, 600));
		for (unsigned i = 0; i < n; i++) {
			assert(m->words[200 + i] == (changes ? words[i].now : words[i].was));
		}
		all_seen(pool(5) + 704, pool(5) + 1280);                /* and ready in any case */
		assert(m->dirty == changes);
		assert(b2l_jit_count.plain == (changes ? 13 : 0));
		assert(b2l_jit_count.left == (changes || way < 3 ? 0 : 13));
		if (changes) {                                          /* a second time there is nothing to do */
			const unsigned was = m->changed;
			assert(ready(pool(5) + 700, 600) && m->changed == was && b2l_jit_count.plain == 13);
		}
	}
}

static void other_writer(void) { *word_of(pool(1) + 8) = 0x91abc000; }

static void
changed_meanwhile(void)
{
	again(1, 3, -1);
	*word_of(pool(1) + 4) = RETAB;
	*word_of(pool(1) + 8) = BLRAB;
	between = other_writer;
	assert(ready(pool(1), 64));
	assert(*word_of(pool(1) + 4) == RET && *word_of(pool(1) + 8) == 0x91abc000);
	assert(b2l_jit_count.plain == 1 && b2l_jit_count.left == 1);
}

static uint64_t branch_to(uint64_t at, uint32_t w)
{
	assert(w >> 26 == 5);
	return at + (uint64_t)((int64_t)(int32_t)(w << 6) >> 4);
}

static void
conversions(void)
{
	again(1, -1, -1);
	const uint64_t sites[] = { pool(0), pool(3) + 4092, pool(40) + 60, pool(41) };
	b2l_jit_room_made(BASE, ROOM_PAGES * PAGE_SIZE);
	for (unsigned i = 0; i < 4; i++) {
		const uint32_t w = 0x1e7e0000u | i << 5 | (i + 3);
		*word_of(sites[i]) = w;
		assert(ready(sites[i], 4));
		all_seen(sites[i] & ~UINT64_C(63), (sites[i] & ~UINT64_C(63)) + 64);
		const uint64_t slot = branch_to(sites[i], *word_of(sites[i]));
		assert(slot == BASE + 96 * i);
		uint32_t want[B2L_JIT_CONVERSION_WORDS];
		assert(b2l_jit_conversion(w, slot, sites[i] + 4, want));
		assert(!memcmp(word_of(slot), want, sizeof(want)));
		all_seen(slot, slot + 92);
		assert(page_of(slot)->dirty);
	}
	assert(b2l_jit_count.conversions == 4 && b2l_jit_count.plain == 4);
	/* another process has no room, or its own */
	task_now = 8;
	*word_of(pool(6)) = FJ;
	assert(ready(pool(6), 4) && *word_of(pool(6)) == FJ && b2l_jit_count.conversions == 4);
	all_seen(pool(6), pool(6) + 64);
	task_now = 7;
	/* too far for a branch */
	*word_of(FAR_BASE + 64) = FJ;
	assert(ready(FAR_BASE + 64, 4) && *word_of(FAR_BASE + 64) == FJ && b2l_jit_pools[0].used == 4);
	all_seen(FAR_BASE + 64, FAR_BASE + 128);
	/* its room is in use by nobody else when it is not all zeros: left alone */
	*word_of(BASE + 96 * 4 + 8) = 1;
	*word_of(pool(7)) = FJ;
	assert(ready(pool(7), 4) && *word_of(pool(7)) == FJ);
	/* until the room is full: 42 in a page, none across two, none in what comes after it */
	unsigned made = 0;
	memset(page_of(pool(0))->words, 0, sizeof(pages[0].words));
	for (unsigned i = 0; i < 11000; i++) {
		*word_of(pool(8) + 4 * (i % 1024)) = FJ;
		assert(ready(pool(8) + 4 * (i % 1024), 4));
		const uint32_t w = *word_of(pool(8) + 4 * (i % 1024));
		if (w == FJ) {
			break;
		}
		const uint64_t slot = branch_to(pool(8) + 4 * (i % 1024), w);
		assert(slot >= BASE && slot + 92 <= BASE + ROOM_PAGES * PAGE_SIZE && slot / PAGE_SIZE == (slot + 91) / PAGE_SIZE);
		made++;
	}
	assert(made == 42 * ROOM_PAGES - 5);
	/* without that part, or for its flags only (w31), the kernel makes them one by one */
	again(1, 3, -1);
	b2l_jit_room_made(BASE, ROOM_PAGES * PAGE_SIZE);
	*word_of(pool(6)) = FJ;
	assert(ready(pool(6), 4) && *word_of(pool(6)) == FJ);
	again(1, 7, -1);
	b2l_jit_room_made(BASE, ROOM_PAGES * PAGE_SIZE);
	*word_of(pool(6)) = FJ | 31;
	assert(ready(pool(6), 4) && *word_of(pool(6)) == (FJ | 31) && b2l_jit_pools[0].used == 0);
	/* the room itself is out of reach */
	page_of(BASE)->out_of_reach = true;
	*word_of(pool(6)) = FJ;
	assert(ready(pool(6), 4) && *word_of(pool(6)) == FJ);
}

static void
out_of_reach(void)
{
	for (unsigned part = 1; part <= 3; part += 2) {
		again(1, part, -1);
		page_of(pool(2))->out_of_reach = true;
		assert(!ready(pool(0) + 128, 3 * PAGE_SIZE));
		assert(b2l_jit_count.faults == 1);
		if (part == 3) {                                        /* known where: what is before it is done */
			assert(fell == pool(2));
			all_seen(pool(0) + 128, pool(2));
		}
		/* the same again after someone mapped it */
		page_of(pool(2))->out_of_reach = false;
		assert(ready(pool(0) + 128, 3 * PAGE_SIZE));
		all_seen(pool(0) + 128, pool(3) + 128);
	}
	/* a loop which would leave EL0's half ends there */
	for (unsigned part = 1; part <= 3; part += 2) {
		again(1, part, -1);
		arm_saved_state_t s = { .x = { [2] = 20, [9] = USER_MAX - 128, [10] = (uint64_t)-100 }, .pc = CODE };
		make_loop(code);
		assert(b2l_jit_cache_trap(&s, IC(9), &fell) == B2L_JIT_FAULT && s.pc == CODE && s.x[9] == USER_MAX - 128 && s.x[10] == (uint64_t)-100);
	}
}

int
main(void)
{
	arguments();
	which_instruction();
	reg.a = 9, reg.c = 2, reg.n = 10, reg.f = 3;
	whole_ranges();
	plain();
	changed_meanwhile();
	conversions();
	out_of_reach();
	/* the same loop with other registers */
	reg.a = 0, reg.c = 27, reg.n = 28, reg.f = 1;
	again(1, -1, -1);
	assert(ready(pool(0) + 20, 300000) && traps == 2);
	all_seen(pool(0), pool(0) + 300032);
	struct b2l_jit_numbers n;
	b2l_jit_snapshot(&n);
	assert(n.faults == b2l_jit_count.faults && n.calls == b2l_jit_count.calls && n.lines == b2l_jit_count.lines);
	b2l_jit_cpu_init();
	puts("PASS");
	return 0;
}
