/* SPDX-License-Identifier: BSD-2-Clause
 * WebKit's JIT on these cores (round 157; docs/arm64e-runtime.md, "WebKit's JIT").
 *
 * With SCTLR_EL1.UCI clear, "ic ivau" and "dc cva*" of EL0 come here. An "ic ivau" says that code has been written:
 * in the JIT memory of an arm64e process its instructions of ARMv8.3 are first replaced with what these cores have,
 * then the data cache is cleaned to where instructions are fetched from, then the instruction cache is invalidated.
 * iOS's own loop is served whole, up to 4096 lines at a time; any other code one line at a time, as written.
 *
 * The boot argument b2l_jit says what is done: 1 the caches, 2 the plain instructions, 4 the conversions of JavaScript
 * (7 without it). b2l_jit=0 leaves the processors as they were; b2l_wk_jit=0 leaves WebKit without a JIT.
 */
#ifndef B2L_JIT_HOST_TEST
#include <arm64/b2l_arm64e_compat.h>
#include <arm64/b2l_early.h>
#include <arm64/b2l_jit.h>
#include <arm64/proc_reg.h>
#include <kern/locks.h>
#include <kern/misc_protos.h>
#include <kern/startup.h>
#include <kern/task.h>
#include <kern/thread.h>
#include <mach/arm/thread_status.h>
#include <machine/atomic.h>
#include <mach/arm/vm_param.h>
#include <pexpert/pexpert.h>
#include <vm/pmap.h>
#include <vm/vm_map_internal.h>
#include <vm/vm_map_xnu.h>
#include <vm/vm_map_lock_internal.h>
#include <vm/vm_object_internal.h>
#include <vm/vm_page_internal.h>
#endif
#include "b2l_jit_code.h"

enum { PART_CACHES = 1, PART_PLAIN = 2, PART_CONVERSIONS = 4 };

#define LINES_AT_ONCE 4096u             /* 256 KB */
#define ROOM          UINT64_C(0x100000)
#define ROOM_WORTH    UINT64_C(0x1000000)       /* asked for a pool of at least 16 MB */
#define SLOT          96u
#define SLOTS_A_PAGE  ((unsigned)(PAGE_SIZE / SLOT))

static int b2l_jit_parts;               /* written at TUNABLES only */
static int b2l_jit_for_webkit;
static struct b2l_jit_numbers b2l_jit_count;

/* The room for conversions before each WebKit process's pool, which only the kernel writes. */
static struct b2l_jit_pool {
	uint64_t task, start, end;
	unsigned used;
} b2l_jit_pools[24];
static unsigned b2l_jit_pools_next;
LCK_GRP_DECLARE(b2l_jit_lck_grp, "b2l_jit");
LCK_MTX_DECLARE(b2l_jit_lock, &b2l_jit_lck_grp);

/* machine_routines_asm.s (patches/0106): both come back with EFAULT if the memory cannot be reached. */
extern int b2l_user_code_sync(uint64_t start, uint64_t end, uint64_t data_line, uint64_t code_line);
extern int b2l_user_data_line(uint64_t at, unsigned what);

static void
b2l_jit_init(void)
{
	int compat = 0, parts = PART_CACHES | PART_PLAIN | PART_CONVERSIONS, webkit;

	(void)PE_parse_boot_argn("b2l_arm64e_compat", &compat, sizeof(compat));
	(void)PE_parse_boot_argn("b2l_jit", &parts, sizeof(parts));
	b2l_jit_parts = compat == 1 && (parts & PART_CACHES) ? parts : 0;
	/* without the caches its code would not be seen (boot 110): only if asked for */
	webkit = b2l_jit_parts != 0;
	(void)PE_parse_boot_argn("b2l_wk_jit", &webkit, sizeof(webkit));
	b2l_jit_for_webkit = webkit != 0;
}
STARTUP(TUNABLES, STARTUP_RANK_MIDDLE, b2l_jit_init);

void
b2l_jit_cpu_init(void)
{
#ifndef B2L_JIT_HOST_TEST
	if (b2l_jit_parts & PART_CACHES) {
		__builtin_arm_wsr64("SCTLR_EL1", __builtin_arm_rsr64("SCTLR_EL1") & ~(uint64_t)SCTLR_UCI_ENABLED);
		__builtin_arm_isb(ISB_SY);
	}
#endif
}

static void
b2l_jit_add(uint64_t *number, uint64_t more)
{
	__atomic_fetch_add(number, more, __ATOMIC_RELAXED);
}

void
b2l_jit_snapshot(struct b2l_jit_numbers *out)
{
	out->pools = __atomic_load_n(&b2l_jit_count.pools, __ATOMIC_RELAXED);
	out->calls = __atomic_load_n(&b2l_jit_count.calls, __ATOMIC_RELAXED);
	out->lines = __atomic_load_n(&b2l_jit_count.lines, __ATOMIC_RELAXED);
	out->plain = __atomic_load_n(&b2l_jit_count.plain, __ATOMIC_RELAXED);
	out->conversions = __atomic_load_n(&b2l_jit_count.conversions, __ATOMIC_RELAXED);
	out->left = __atomic_load_n(&b2l_jit_count.left, __ATOMIC_RELAXED);
	out->faults = __atomic_load_n(&b2l_jit_count.faults, __ATOMIC_RELAXED);
	out->data = __atomic_load_n(&b2l_jit_count.data, __ATOMIC_RELAXED);
}

bool
b2l_jit_webkit(void)
{
	if (b2l_jit_for_webkit) {
		b2l_jit_add(&b2l_jit_count.pools, 1);
	}
	return b2l_jit_for_webkit;
}

uint64_t
b2l_jit_room(uint64_t size)
{
	const int all = PART_CACHES | PART_PLAIN | PART_CONVERSIONS;

	return (b2l_jit_parts & all) == all && size >= ROOM_WORTH ? ROOM : 0;
}

void
b2l_jit_room_made(uint64_t start, uint64_t size)
{
	const uint64_t task = get_task_uniqueid(current_task());

	lck_mtx_lock(&b2l_jit_lock);
	struct b2l_jit_pool *pool = &b2l_jit_pools[b2l_jit_pools_next++ % (sizeof(b2l_jit_pools) / sizeof(b2l_jit_pools[0]))];
	*pool = (struct b2l_jit_pool){ .task = task, .start = start, .end = start + size };
	lck_mtx_unlock(&b2l_jit_lock);
}

struct b2l_jit_edit {
	uint64_t at;
	uint32_t was, now;
};

/*
 * Changes words of one page of the current process's JIT memory, each only if it is still what was read. Its own
 * mapping cannot be written, so it is done through the kernel's, with the page's object held: the page cannot become
 * someone else's meanwhile. Not JIT memory, or a page shared with a copy: nothing is changed.
 */
static unsigned
b2l_jit_change(vm_map_t source, const struct b2l_jit_edit *edit, unsigned count)
{
	VM_MAP_LOCK_CTX_DECLARE(ctx);
	vm_map_t map = source;
	const uint64_t page = edit[0].at & ~(uint64_t)PAGE_MASK;
	unsigned changed = 0;

	if (vm_map_range_sh_lock(ctx, &map, page, page + PAGE_SIZE, VMRL_SH_STREAM_NO_HOLES) != KERN_SUCCESS) {
		return 0;
	}
	vm_map_entry_t entry = vm_map_range_stream_next(ctx);
	if (entry && !entry->is_sub_map && entry->used_for_jit && !entry->needs_copy &&
	    (entry->protection & VM_PROT_EXECUTE) && VME_OBJECT(entry) != VM_OBJECT_NULL) {
		vm_object_offset_t offset = vm_map_lock_ctx_offset_for_parent_address(ctx, page);
		vm_object_t object = VME_OBJECT(entry);

		vm_object_lock(object);
		vm_page_t m = object->internal && object->vo_copy == VM_OBJECT_NULL ?
		    vm_page_lookup(object, vm_object_trunc_page(offset)) : VM_PAGE_NULL;
		if (m != VM_PAGE_NULL && !m->vmp_busy && !m->vmp_absent && !m->vmp_error && !m->vmp_cleaning &&
		    vm_page_is_canonical(m)) {
			uint32_t *words = (uint32_t *)phystokv(ptoa(VM_PAGE_GET_PHYS_PAGE(m)));

			for (unsigned i = 0; i < count; i++) {
				uint32_t was = edit[i].was;
				changed += __atomic_compare_exchange_n(&words[(edit[i].at & PAGE_MASK) / 4], &was, edit[i].now, false,
				    __ATOMIC_RELAXED, __ATOMIC_RELAXED);
			}
			if (changed) {
				SET_PAGE_DIRTY(m, TRUE);
			}
		}
		vm_object_unlock(object);
	}
	vm_map_range_sh_unlock(ctx, &map);
	return changed;
}

/* Memory of the user written by now, seen by every core's next fetch. */
static int
b2l_jit_sync(uint64_t start, uint64_t end)
{
	uint64_t type = 0, data, code;
	int error;

#ifndef B2L_JIT_HOST_TEST
	type = __builtin_arm_rsr64("CTR_EL0");
#endif
	data = MIN(UINT64_C(4) << (type >> 16 & 15), B2L_JIT_LINE);
	code = MIN(UINT64_C(4) << (type & 15), B2L_JIT_LINE);
#if __ARM_PAN_AVAILABLE__
	__builtin_arm_wsr("pan", 0);
#endif
	error = b2l_user_code_sync(start, end, data, code);
#if __ARM_PAN_AVAILABLE__
	__builtin_arm_wsr("pan", 1);
#endif
	return error;
}

/* The branch which takes the place of a conversion, its words written before the pool. */
static bool
b2l_jit_convert(vm_map_t map, uint64_t at, uint32_t word, uint32_t *now)
{
	const uint64_t task = get_task_uniqueid(current_task());
	uint32_t code[B2L_JIT_CONVERSION_WORDS], first;
	struct b2l_jit_edit edit[B2L_JIT_CONVERSION_WORDS];
	uint64_t slot = 0;

	lck_mtx_lock(&b2l_jit_lock);
	for (unsigned i = 0; i < sizeof(b2l_jit_pools) / sizeof(b2l_jit_pools[0]); i++) {
		struct b2l_jit_pool *pool = &b2l_jit_pools[i];
		if (pool->task != task || pool->end == 0) {
			continue;
		}
		slot = pool->start + (uint64_t)(pool->used / SLOTS_A_PAGE) * PAGE_SIZE + pool->used % SLOTS_A_PAGE * SLOT;
		/* taken for good: a thread may be in those words long after the code around it is gone */
		if (slot >= pool->end || !b2l_jit_branch(at, slot, now) || !b2l_jit_conversion(word, slot, at + 4, code)) {
			slot = 0;
		} else {
			pool->used++;
		}
		break;
	}
	lck_mtx_unlock(&b2l_jit_lock);
	if (slot == 0 || copyin(slot, &first, sizeof(first))) {
		return false;
	}
	for (unsigned i = 0; i < B2L_JIT_CONVERSION_WORDS; i++) {
		edit[i] = (struct b2l_jit_edit){ .at = slot + 4 * i, .was = 0, .now = code[i] };
	}
	return b2l_jit_change(map, edit, B2L_JIT_CONVERSION_WORDS) == B2L_JIT_CONVERSION_WORDS &&
	       b2l_jit_sync(slot & ~(uint64_t)(B2L_JIT_LINE - 1), slot + SLOT) == 0;
}

/* The instructions of [start, end) which these cores lack. Returns the first address that cannot be read, or end. */
static uint64_t
b2l_jit_translate(vm_map_t map, uint64_t start, uint64_t end)
{
	uint32_t words[64];
	struct b2l_jit_edit edit[64];

	for (uint64_t at = start; at < end;) {
		const uint64_t page_end = (at & ~(uint64_t)PAGE_MASK) + PAGE_SIZE;
		const unsigned size = (unsigned)MIN(MIN(end, page_end) - at, sizeof(words));
		unsigned count = 0, conversions = 0;

		if (copyin(at, words, size)) {
			return at;
		}
		for (unsigned i = 0; i < size / 4; i++) {
			uint32_t now;
			bool conversion = false;
			if (!b2l_jit_plain(words[i], &now)) {
				conversion = (b2l_jit_parts & PART_CONVERSIONS) && (words[i] & B2L_FJCVTZS_MASK) == B2L_FJCVTZS_VALUE &&
				    b2l_jit_convert(map, at + 4 * i, words[i], &now);
				if (!conversion) {
					continue;
				}
			}
			conversions += conversion;
			edit[count++] = (struct b2l_jit_edit){ .at = at + 4 * i, .was = words[i], .now = now };
		}
		if (count) {
			const unsigned changed = b2l_jit_change(map, edit, count);
			b2l_jit_add(&b2l_jit_count.plain, changed);
			b2l_jit_add(&b2l_jit_count.conversions, changed ? conversions : 0);
			b2l_jit_add(&b2l_jit_count.left, count - changed);
		}
		at += size;
	}
	return end;
}

static uint64_t
b2l_jit_get(arm_saved_state_t *state, unsigned r)
{
	return r < 29 ? get_saved_state_reg(state, r) : r == 29 ? get_saved_state_fp(state) :
	       r == 30 ? get_saved_state_lr(state) : 0;
}

static void
b2l_jit_set(arm_saved_state_t *state, unsigned r, uint64_t value)
{
	if (r < 29) {
		set_user_saved_state_reg(state, r, value);
	} else if (r == 29) {
		set_saved_state_fp(state, value);
	} else if (r == 30) {
		set_user_saved_state_lr(state, value);
	}
}

enum b2l_jit_answer
b2l_jit_cache_trap(arm_saved_state_t *state, uint64_t esr, uint64_t *fault)
{
	unsigned a, counter = 0;
	const enum b2l_cache_op op = b2l_cache_op((uint32_t)(esr & 0x1ffffff), &a);
	vm_map_t map = current_map();

	if (op == B2L_CACHE_NONE || !(b2l_jit_parts & PART_CACHES)) {
		return B2L_JIT_NOT_MINE;
	}
	const uint64_t address = b2l_jit_get(state, a), pc = get_saved_state_pc(state);
	/* the top byte is not part of an address of EL0 */
	const uint64_t start = address & UINT64_C(0x00ffffffffffffff) & ~(uint64_t)(B2L_JIT_LINE - 1);

	*fault = address;
	if (start >= vm_map_max(map)) {
		b2l_jit_add(&b2l_jit_count.faults, 1);
		return B2L_JIT_FAULT;
	}
	if (op != B2L_CACHE_IC_IVAU) {
		int error;
#if __ARM_PAN_AVAILABLE__
		__builtin_arm_wsr("pan", 0);
#endif
		error = b2l_user_data_line(start, op);
#if __ARM_PAN_AVAILABLE__
		__builtin_arm_wsr("pan", 1);
#endif
		b2l_jit_add(error ? &b2l_jit_count.faults : &b2l_jit_count.data, 1);
		if (error) {
			return B2L_JIT_FAULT;
		}
		set_user_saved_state_pc(state, pc + 4);
		return B2L_JIT_SERVED;
	}

	uint32_t after[B2L_JIT_LOOP_WORDS];
	uint64_t left = 0;
	if (!copyin(pc + 4, after, sizeof(after))) {
		uint64_t x[31];
		for (unsigned r = 0; r < 31; r++) {
			x[r] = b2l_jit_get(state, r);
		}
		left = b2l_jit_loop(after, a, x, &counter);
	}
	const bool loop = left != 0;
	const uint64_t lines = MIN(MIN(loop ? left : 1, LINES_AT_ONCE), (vm_map_max(map) - start) / B2L_JIT_LINE);
	const uint64_t end = start + lines * B2L_JIT_LINE;
	uint64_t good = end;

	if (lines == 0) {
		b2l_jit_add(&b2l_jit_count.faults, 1);
		return B2L_JIT_FAULT;
	}
	if ((b2l_jit_parts & PART_PLAIN) && b2l_arm64e_current_task()) {
		good = b2l_jit_translate(map, start, end);
	}
	b2l_jit_add(&b2l_jit_count.calls, 1);
	if (good != end || b2l_jit_sync(start, end)) {
		/* the instruction stays where it is, at the line it could not reach if that is known */
		if (loop && good != end) {
			const uint64_t done = (good - start) / B2L_JIT_LINE;
			if (done && b2l_jit_sync(start, good) == 0) {
				b2l_jit_set(state, a, address + done * B2L_JIT_LINE);
				b2l_jit_set(state, counter, 0 - left + done);
				*fault = address + done * B2L_JIT_LINE;
			}
		}
		b2l_jit_add(&b2l_jit_count.faults, 1);
		return B2L_JIT_FAULT;
	}
	b2l_jit_add(&b2l_jit_count.lines, lines);
	if (loop) {
		/* as if it had just done the last of these lines: the loop itself counts that one, and ends or comes back */
		b2l_jit_set(state, a, address + (lines - 1) * B2L_JIT_LINE);
		b2l_jit_set(state, counter, 0 - left + (lines - 1));
	}
	set_user_saved_state_pc(state, pc + 4);
	return B2L_JIT_SERVED;
}
