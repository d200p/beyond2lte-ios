#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 177: the memory card (xnu-overlay/bsd/dev/b2l_sd.h and b2l_sd.c, iokit/Kernel/arm/b2l_card_power.h).

The whole driver, its disk included, over a made-up phone: the PMIC's two supplies, clocks, pins, the tray's switch, the controller
with its list in memory (the memory the processor sees and the one the controller sees are two, joined only by what the driver does to
the cache), and cards: a big one, one of 1 GB, one from before 2006, one that has no 50 MHz, one that says it has and gets it wrong,
one locked, one of another voltage, none, one that hangs, one pulled out while it is read, one changed for another while open.
Then the driver broken on purpose, each time caught.
"""
from pathlib import Path
import re, subprocess, tempfile
ROOT = Path(__file__).resolve().parents[1]
DEV, ARM = ROOT / 'xnu-overlay/bsd/dev', ROOT / 'xnu-overlay/iokit/Kernel/arm'
HOST = r'''
#include <assert.h>
#include <errno.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef uintptr_t vm_offset_t; typedef size_t vm_size_t; typedef void *thread_t; typedef int wait_result_t; typedef const void *event_t;
typedef int kern_return_t; typedef int dev_t; typedef unsigned long u_long; typedef char *caddr_t; typedef uint32_t ppnum_t; typedef uint64_t addr64_t;
#undef __unused
#define __unused __attribute__((unused))
#define KERN_SUCCESS 0
#define PAGE_SIZE 16384u
#define PAGE_MASK 16383u
#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define NSEC_PER_MSEC 1000000ull
#define THREAD_UNINT 0
#define THREAD_AWAKENED 0
#define THREAD_CONTINUE_NULL 0
#define LCK_GRP_DECLARE(a, b) int a
#define LCK_MTX_DECLARE(a, b) int a
#define minor(d) ((d) & 0xff)
#define FWRITE 2
#define S_IFCHR 0020000
#define S_IFBLK 0060000
#define B_READ 1
#define VM_PROT_READ 1
#define VM_PROT_WRITE 2
#define UIO_READ 0
#define UIO_WRITE 1
#define Z_WAITOK 0
#define B2L_SYNC() ((void)0)
extern const char *scene;
#define SCENE(s) (strcmp(scene, s) == 0)
static char log_[24][320]; static unsigned lines;
static void keep(const char *f, va_list a) { assert(lines < 24); const int n = vsnprintf(log_[lines], 320, f, a); assert(n > 0 && n < 320 && log_[lines++][n - 1] == '\n'); }
void b2l_diag_record(const char *f, ...) { va_list a; va_start(a, f); keep(f, a); va_end(a); }
static bool logged(const char *s) { for (unsigned i = 0; i < lines; i++) if (strstr(log_[i], s)) return true; return false; }

/* ---- the made-up phone ---- */
static uint64_t us;
static int held_;                                       /* the driver's lock */
static void lck_mtx_lock(int *l) { (void)l; assert(!held_); held_ = 1; }
static void lck_mtx_unlock(int *l) { (void)l; assert(held_); held_ = 0; }
static uint64_t mach_absolute_time(void) { return us * 1000; }
static void absolutetime_to_nanoseconds(uint64_t t, uint64_t *ns) { *ns = t; }
static bool tray = true, tray_irq_masked = true; static uint64_t tray_changes_at; static bool tray_becomes;
static void tray_moves(void);
static void passes(uint64_t n) { const uint64_t was = us; us += n; if (tray_changes_at > was && tray_changes_at <= us) { tray = tray_becomes; tray_moves(); } }
static void delay(int n) { assert(n > 0 && n <= 1000); passes((uint64_t)n); }
static uint64_t wait_ms_; static bool woken, for_ever;
static void assert_wait_timeout(event_t e, int how, uint32_t ms, uint64_t scale) { (void)e; (void)how; assert(scale == NSEC_PER_MSEC); wait_ms_ = ms; for_ever = false; woken = false; }
static void assert_wait(event_t e, int how) { (void)e; (void)how; wait_ms_ = 0; for_ever = true; woken = false; }
static thread_t current_thread(void) { return NULL; }
static void clear_wait(thread_t t, int how) { (void)t; (void)how; woken = true; }
static void thread_wakeup(event_t e) { (void)e; woken = true; }
static int thread_block(void *f) { (void)f; if (!woken) { assert(!for_ever); passes(wait_ms_ * 1000); } return 0; }
static uint8_t pmic[256] = { [0x47] = 0x28, [0x54] = 0x28 }; static unsigned pmic_writes; static bool pmic_dead;
static int b2l_pmic_rw(uint32_t type, uint32_t reg, uint32_t func, uint8_t *v)
{
	assert(type == 1 && (reg == 0x47 || reg == 0x54) && func <= 1 && (func == 0 || b2l_card_may_write(reg, *v)));
	if (pmic_dead) return -1;
	if (func) { if ((pmic[reg] ^ *v) & 0xc0) pmic_writes++; pmic[reg] = *v; } else *v = pmic[reg];
	return 0;
}
static bool lit(void) { return pmic[0x54] == 0xe8 && pmic[0x47] == 0xe8; }
enum { GPIO = 0x100000, ALIVE = 0x200000, TOP = 0x300000, CMU = 0x400000, SD = 0x500000, MEMORY = 0x600000 };
static vm_offset_t ml_io_map(vm_offset_t pa, vm_size_t size)
{
	(void)size;
	return pa == 0x13C40000 ? GPIO : pa == 0x15850000 ? ALIVE : pa == 0x1A240000 ? TOP : pa == 0x13C00000 ? CMU : pa == 0x13D00000 ? SD : 0;
}
static uint32_t gpf[4] = { 0, 0, 0x222222, 0 }, gpa1_con = 0, eint_kind = 0, eint_mask = 0xff;
static uint32_t top_mux = 0, top_gate = 0, pll = 1u << 31 | 1u << 29 | 400u << 16 | 13u << 8, user_ = 0, mux_ = 1, div_ = 7, gates[3] = { 0, 0, 0 };
static int (*irq)(void *, unsigned);
static int b2l_spi_attach(unsigned id, int (*h)(void *, unsigned), void *c) { (void)c; assert(id == 50); if (SCENE("no interrupt")) return 5; irq = h; return 0; }
static void tray_moves(void) { if (irq && !(eint_mask >> 5 & 1) && (eint_kind >> 20 & 15) == 4 && gpa1_con >> 20 == 15) assert(irq(NULL, 50) == 1); }
static void b2l_pins_rmw(volatile uint32_t *reg, uint32_t mask, uint32_t value)
{
	const uintptr_t a = (uintptr_t)reg; uint32_t none = 0, *const to = a >= GPIO && a < GPIO + 16 ? &gpf[(a - GPIO) / 4] : a == ALIVE + 0x20 ? &gpa1_con : a == ALIVE + 0x28 ? &none :
	    a == ALIVE + 0x704 ? &eint_kind : a == ALIVE + 0x904 ? &eint_mask : NULL;
	assert(to != NULL && (value & ~mask) == 0);
	if (a < ALIVE) assert(mask == 0xffffff);
	*to = (*to & ~mask) | value;
}

/* ---- the memory: what the processor sees, and what the controller does ---- */
static uint8_t cpu_mem[PAGE_SIZE + 131072] __attribute__((aligned(16))), dram[PAGE_SIZE + 131072]; static bool fresh[(PAGE_SIZE + 131072) / 4096];
#define MEM_PA 0x890004000ull
static void CleanPoC_DcacheRegion(vm_offset_t va, size_t n) { const size_t o = va - (vm_offset_t)cpu_mem; assert(o + n <= sizeof(dram)); memcpy(dram + o, cpu_mem + o, n); }
static void FlushPoC_DcacheRegion(vm_offset_t va, size_t n)
{
	const size_t o = va - (vm_offset_t)cpu_mem; assert(o + n <= sizeof(dram));
	for (size_t i = o; i < o + n; i++) if (fresh[i / 4096]) cpu_mem[i] = dram[i]; else dram[i] = cpu_mem[i];
	for (size_t i = o / 4096; i * 4096 < o + n; i++) fresh[i] = false;
}

/* ---- the card ---- */
static struct {
	bool none, old, small, slow, liar, locked, volts, silent_data, hangs, sick, protected_, mmc; uint64_t sectors; uint32_t id;
	unsigned state; bool app, wide, hs; uint32_t rca, r1; unsigned polls; uint64_t busy_until; bool selected;
} k;
static unsigned commands, reads, wrongs, power_ups; static bool was_lit; static uint8_t written[64][512]; static uint64_t written_at[64]; static unsigned written_n_;
static void sector_of(uint64_t s, uint8_t *to)
{
	memset(to, 0, 512);
	for (unsigned i = written_n_; i-- > 0;) if (written_at[i] == s) { memcpy(to, written[i], 512); return; }
	if (s == 0 && !SCENE("bare")) { to[510] = 0x55; to[511] = 0xaa; to[446 + 4] = 7; to[446 + 9] = 0x80; /* from 32768 */
		const uint32_t n = (uint32_t)(k.sectors - 32768 - 100); memcpy(to + 446 + 12, &n, 4); if (SCENE("too long")) to[446 + 15] = 0xff; return; }
	if (s == (SCENE("bare") ? 0 : 32768)) { to[510] = 0x55; to[511] = 0xaa; memcpy(to + 3, "EXFAT   ", 8); return; }
	for (unsigned i = 0; i < 512; i += 8) { const uint64_t v = s * 0x9e3779b97f4a7c15ull + i; memcpy(to + i, &v, 8); }
}

/* ---- the controller ---- */
static uint32_t r_[0x80], ctrl, bmod, clkena, clkdiv, clkena_now, clkdiv_now, rint_, idsts, status_reads; static unsigned reset_looks;
static uint32_t khz_now(void)
{
	assert((gates[0] & 0x300000) == 0x300000 && (gates[1] & 0x300000) == 0x300000 && (gates[2] & 3) == 3 && (top_gate & 0x300000) == 0x300000 &&
	    (top_mux & 3) == 1 && (user_ & 16) && !(mux_ & 1));
	assert((r_[0xa8 / 4] >> 24 & 7) == 3 && (r_[0xa8 / 4] >> 16 & 7) == 2 && (r_[0xa8 / 4] & 7) == 0);
	return 800000 / ((div_ & 0x1ff) + 1) / 4 / (clkdiv_now ? 2 * clkdiv_now : 1);
}
static void data_moves(uint32_t cmd, uint64_t from)
{
	const uint32_t bytes = r_[0x20 / 4], block = r_[0x1c / 4]; uint32_t left = bytes, at = 0; static uint8_t all[131072];
	const bool out = cmd >> 10 & 1;
	uint64_t list = (uint64_t)r_[0x8c / 4] << 32 | r_[0x88 / 4];
	assert((ctrl >> 25 & 1) && (bmod & 0x82) == 0x82 && bytes && bytes <= sizeof(all) && r_[0x4c / 4] == (3u << 28 | 15u << 16 | 48u));
	assert((r_[0x18 / 4] & 1) == k.wide);
	if (!out) { if ((cmd & 63) == 6) { memset(all, 0, 64); all[13] = k.slow && !SCENE("refuses 50") ? 1 : 3; const bool set = r_[0x28 / 4] >> 31; all[16] = !k.slow || !set ? 1 : 15; if (set && !k.slow) k.hs = true; }
		else for (uint32_t i = 0; i < bytes / 512; i++) sector_of(from + i, all + i * 512); }
	for (unsigned i = 0; left; i++) {
		assert(i < 32 && list >= MEM_PA && list + 32 <= MEM_PA + PAGE_SIZE);
		uint32_t d[8]; memcpy(d, dram + (list - MEM_PA), 32);
		const uint64_t a = (uint64_t)d[5] << 32 | d[4]; const uint32_t n = d[2] & 0x1fff;
		assert((d[0] >> 31) && n && n <= 4096 && n <= left && a >= MEM_PA + PAGE_SIZE && a + n <= MEM_PA + sizeof(dram));
		assert(((d[0] & 8) != 0) == (i == 0) && ((d[0] & 4) != 0) == (n == left) && ((d[0] & 16) != 0) == (n != left));
		if (out) memcpy(all + at, dram + (a - MEM_PA), n); else { memcpy(dram + (a - MEM_PA), all + at, n); for (uint64_t p = (a - MEM_PA) / 4096; p * 4096 < a - MEM_PA + n; p++) fresh[p] = true; }
		at += n; left -= n; list = (uint64_t)d[7] << 32 | d[6];
	}
	if (out) { assert(block == 512); for (uint32_t i = 0; i < bytes / 512; i++) { assert(written_n_ < 64); memcpy(written[written_n_], all + i * 512, 512); written_at[written_n_++] = from + i; } k.busy_until = us + 30000; }
	rint_ |= 8 | (cmd >> 12 & 1 ? 1u << 14 : 0); idsts |= out ? 1 : 2; reads++;
}
static void command(uint32_t v)
{
	const unsigned i = v & 63; const uint32_t arg = r_[0x28 / 4]; const uint64_t from = k.small ? arg / 512 : arg; uint32_t *const a = &r_[0x30 / 4];
	const bool app = k.app;
	commands++;
	assert(tray || k.none || tray_changes_at);
	assert((v >> 29 & 1) && (clkena_now & 1) && gpf[0] == 0x222222 && gpf[2] == 0x333330 && lit() && (r_[4 / 4] & 1));
	const uint32_t khz = khz_now(); assert(khz >= 100 && khz <= (k.state < 4 ? 400u : k.hs ? 50000u : 25000u));
	if (k.state < 4) assert(!(clkena_now >> 16));
	rint_ |= 4; k.app = false;
	if (!was_lit) { was_lit = true; power_ups++; assert(i == 0 && (v >> 15 & 1)); }
	if (k.none || !tray) { if (v >> 6 & 1) rint_ |= 0x100; return; }
	a[0] = k.r1 | (us >= k.busy_until ? 0x100 : 0) | k.state << 9 | (app ? 0x20 : 0) | (k.locked ? 1u << 25 : 0); k.r1 = 0;
	switch (i) {
	case 0: assert(!(v >> 6 & 1)); k.state = 0; k.wide = k.hs = false; k.polls = 0; return;
	case 8: if (k.old || k.mmc) { k.r1 = 1u << 22; rint_ |= 0x100; return; } assert(arg == 0x1aa); a[0] = 0x1aa; return;
	case 55: if (k.mmc) { rint_ |= 0x100; return; } k.app = true; a[0] |= 0x20; return;
	case 41: assert(app && !(v >> 8 & 1) && (arg & 0xff8000) == 0x18000 && (arg >> 30 & 1) == !k.old); a[0] = k.volts ? 0x00f00000 : 0x00ff8000;
		if (++k.polls > 20 && !k.hangs) { a[0] |= 1u << 31 | (k.small ? 0 : 1u << 30); k.state = 1; } return;
	case 2: assert(k.state == 1 && (v >> 7 & 1)); a[0] = k.id; a[1] = 2; a[2] = 3; a[3] = 0x03534453; k.state = 2; return;
	case 3: assert(k.state == 2); k.state = 3; k.rca = 0xb368; a[0] = k.rca << 16 | 0x500; return;
	case 9: assert(k.state == 3 && arg == k.rca << 16);
		if (k.small) { a[3] = 0x007f0032; a[2] = 0x5b590000u | 3796 >> 2; a[1] = (3796u & 3) << 30 | 0x3fffff80u; a[0] = 0x16800091; }
		else { const uint32_t c = (uint32_t)(k.sectors / 1024 - 1); a[3] = 0x400e0032; a[2] = 0x5b590000u | c >> 16; a[1] = c << 16 | 0x7f80; a[0] = 0x0a4000fb; }
		if (k.protected_) a[0] |= 1u << 12;
		return;
	case 7: assert(k.state == 3 && arg == k.rca << 16); k.state = 4; return;
	case 6: if (app) { assert(arg == 2 && k.state == 4); k.wide = true; return; }
		assert(k.state == 4 && (v >> 9 & 1) && r_[0x1c / 4] == 64 && r_[0x20 / 4] == 64 && (arg & 0xffffff) == 0xfffff1); data_moves(v, 0); return;
	case 16: assert(k.small && arg == 512); return;
	case 13: assert(arg == k.rca << 16); return;
	case 12: assert(v >> 14 & 1); rint_ |= 0x100; return;
	case 17: case 18: case 24: case 25:
		assert(k.state == 4 && arg % (k.small ? 512 : 1) == 0 && (v >> 13 & 1) && us >= k.busy_until);
		assert((v >> 12 & 1) == (i == 18 || i == 25) && (v >> 10 & 1) == (i >= 24) && r_[0x1c / 4] == 512 && r_[0x20 / 4] % 512 == 0 && (r_[0x20 / 4] > 512) == (i == 18 || i == 25));
		if (from + r_[0x20 / 4] / 512 > k.sectors) { a[0] |= 1u << 31; return; }
		if (k.silent_data) return;
		if (k.sick || (k.liar && khz > 25000)) { wrongs++; rint_ |= 0x80 | 8; return; }
		data_moves(v, from); return;
	default: assert(!"a command nobody knows");
	}
}
static uint32_t rd(vm_offset_t base, uint32_t off)
{
	if (base == ALIVE) { assert(off == 0x24); passes(1); return tray ? 0 : 0x20; }
	if (base == TOP) return off == 0x1a0 ? pll : off == 0x106c ? top_mux : off == 0x2004 ? top_gate : (assert(0), 0);
	if (base == CMU) return off == 0x120 ? user_ : off == 0x1004 ? mux_ : off == 0x1804 ? div_ | (SCENE("divider stuck") ? 1u << 16 : 0) : off == 0x2028 ? gates[0] : off == 0x202c ? gates[1] : off == 0x3030 ? gates[2] : (assert(0), 0);
	assert(base == SD && off < 0x200 && (gates[0] & 0x300000) == 0x300000);
	if (off == 0) { if ((ctrl & 7) && ++reset_looks > 2 && !SCENE("dead controller")) { ctrl &= ~7u; reset_looks = 0; } return ctrl; }
	if (off == 0x44) return rint_;
	if (off == 0x48) return us < k.busy_until ? 0x200 : 0;
	if (off == 0x70) return SCENE("other controller") ? 0x00c43081 : 1u << 27 | 2u << 7;
	if (off == 0x80) return bmod;
	if (off == 0x90) return idsts;
	return r_[off / 4];
}
static void wr(vm_offset_t base, uint32_t off, uint32_t v)
{
	if (base == ALIVE) { assert(off == 0xa04 && v == 0x20); return; }
	if (base == TOP) { assert(off == 0x106c || off == 0x2004); *(off == 0x106c ? &top_mux : &top_gate) = v; return; }
	if (base == CMU) { uint32_t *const to = off == 0x120 ? &user_ : off == 0x1004 ? &mux_ : off == 0x1804 ? &div_ : off == 0x2028 ? &gates[0] : off == 0x202c ? &gates[1] : off == 0x3030 ? &gates[2] : NULL;
		assert(to); if (to == &div_) assert(!(clkena_now & 1) || !(gates[1] & 0x300000)); *to = v; return; }
	assert(base == SD && off < 0x200 && (gates[0] & 0x300000) == 0x300000);
	switch (off) {
	case 0: ctrl = v; return;
	case 0x44: rint_ &= ~v; return;
	case 0x80: bmod = v & ~1u; return;
	case 0x90: idsts &= ~v; return;
	case 0x24: assert(v == 0); return;
	case 0x2c: assert(v >> 31); if (v >> 21 & 1) { clkena_now = r_[4]; clkdiv_now = r_[2]; } else command(v); return;       /* (the start bit reads back clear) */
	default: r_[off / 4] = v; return;
	}
}

/* ---- the marks on the disk ---- */
static unsigned begun, ended;
static bool b2l_try_begin(const char *p) { assert(!held_ && strcmp(p, "/usr/local/lib/.b2l-sd") == 0); begun++; return !SCENE("fell twice"); }
static void b2l_try_end(const char *p) { (void)p; assert(!held_); ended++; }

/* ---- the kernel's disks ---- */
struct proc; struct buf { dev_t dev; int flags, error, over; int64_t block; uint32_t count, resid; uint8_t *data; };
struct uio { int64_t off, resid; int rw; uint8_t *data; };
static dev_t buf_device(struct buf *b) { return b->dev; } static uint32_t buf_count(struct buf *b) { return b->count; } static int buf_flags(struct buf *b) { return b->flags; }
static int64_t buf_blkno(struct buf *b) { return b->block; } static void buf_setresid(struct buf *b, uint32_t r) { b->resid = r; } static void buf_seterror(struct buf *b, int e) { b->error = e; }
static int buf_map_range_with_prot(struct buf *b, caddr_t *to, int prot) { assert(prot == (b->flags & B_READ ? 3 : 1)); *to = (caddr_t)b->data; return 0; }
static int buf_unmap_range(struct buf *b) { (void)b; return 0; } static void buf_biodone(struct buf *b) { assert(!b->over); b->over = 1; }
static int uio_rw(struct uio *u) { return u->rw; } static int64_t uio_offset(struct uio *u) { return u->off; } static int64_t uio_resid(struct uio *u) { return u->resid; }
static int uiomove(caddr_t p, int n, struct uio *u) { assert(!held_ && n <= u->resid); if (u->rw == UIO_READ) memcpy(u->data, p, n); else memcpy(p, u->data, n); u->data += n; u->off += n; u->resid -= n; return 0; }
static void *kalloc_data(size_t n, int how) { (void)how; assert(!held_); return malloc(n); }
#define kfree_data(p, n) do { free(p); (p) = NULL; } while (0)
enum { DKIOCSYNCHRONIZE = 100, DKIOCSYNCHRONIZECACHE, DKIOCGETBLOCKSIZE, DKIOCGETPHYSICALBLOCKSIZE, DKIOCSETBLOCKSIZE, DKIOCGETBLOCKCOUNT, DKIOCGETBASE, DKIOCISFORMATTED, DKIOCISSOLIDSTATE,
	DKIOCISWRITABLE, DKIOCGETFEATURES, DKIOCGETMAXBLOCKCOUNTREAD, DKIOCGETMAXBLOCKCOUNTWRITE, DKIOCGETMAXBYTECOUNTREAD, DKIOCGETMAXBYTECOUNTWRITE, DKIOCGETMAXSEGMENTCOUNTREAD,
	DKIOCGETMAXSEGMENTCOUNTWRITE, DKIOCGETMAXSEGMENTBYTECOUNTREAD, DKIOCGETMAXSEGMENTBYTECOUNTWRITE, DKIOCGETMINSEGMENTALIGNMENTBYTECOUNT, DKIOCGETCOMMANDPOOLSIZE };
'''
MAIN = r'''
static bool in_ = false;
static uint32_t look(void) { const uint32_t l = tray_look(&in_); if (!lit()) { was_lit = false; k.state = 0; } return l; }
/* the thread, for that long */
static void lives(unsigned ms) { const uint64_t end = us + ms * 1000ull; while (us < end) { const uint32_t l = look(); tray_wait(l && l < 100 ? l : 100); } }
static bool dark(void) { return (pmic[0x54] & 0xc0) == 0 && (pmic[0x47] & 0xc0) == 0 && gpf[0] == 0 && gates[0] == 0 && gates[1] == 0 && gates[2] == 0 && top_gate == 0 && !powered && !clocked; }
static int get(int n, uint64_t at, uint32_t bytes, uint8_t *to) { struct uio u = { (int64_t)at, bytes, UIO_READ, to }; const int e = node_rw(n, &u, 0); if (!lit()) was_lit = false; return e ? e : u.resid ? -(int)u.resid : 0; }
static int put_(int n, uint64_t at, uint32_t bytes, uint8_t *to) { struct uio u = { (int64_t)at, bytes, UIO_WRITE, to }; return node_rw(n, &u, 0); }
static bool right(uint64_t sector, const uint8_t *d, unsigned n) { uint8_t s[512]; for (unsigned i = 0; i < n; i++) { sector_of(sector + i, s); if (memcmp(s, d + 512 * i, 512)) return false; } return true; }
const char *scene;
int main(int argc, char **argv)
{
	static uint8_t some[400 * 1024]; uint8_t v; uint32_t w; uint64_t q;
	assert(argc == 2); scene = argv[1];
	/* the two supplies, at 2.8 V, on or off, and nothing else */
	for (unsigned r = 0; r < 256; r++) for (unsigned x = 0; x < 256; x++) assert(b2l_card_may_write(r, (uint8_t)x) == ((r == 0x47 || r == 0x54) && (x == 0x28 || x == 0xe8)));
	assert(B2L_CARD_MV(0xe8) == 2800);
	k.sectors = 62333952; k.id = 0x1234;
	k.none = SCENE("sim only"); k.old = SCENE("before 2006"); k.small = SCENE("1 GB") || k.old; k.slow = SCENE("no 50") || SCENE("refuses 50"); k.liar = SCENE("wrong at 50"); k.locked = SCENE("locked");
	k.volts = SCENE("other voltage"); k.silent_data = SCENE("no data"); k.hangs = SCENE("never awake"); k.sick = SCENE("sick"); k.protected_ = SCENE("protected"); k.mmc = SCENE("mmc");
	if (k.small) k.sectors = 3797ull << 9;          /* (C_SIZE + 1) << (mult 7 + 2 + 9 - 9) */
	pmic_dead = SCENE("no pmic"); if (SCENE("left on")) pmic[0x54] = pmic[0x47] = 0xe8; if (SCENE("pll off")) pll &= ~(1u << 29);
	writes = SCENE("written") || SCENE("protected");
	tray = !SCENE("empty");
	gpio = GPIO; alive = ALIVE; top = TOP; cmu = CMU; regs = SD; memory = (vm_offset_t)cpu_mem;
	io.list = (volatile uint32_t *)cpu_mem; io.list_pa = MEM_PA; io.data_pa = MEM_PA + PAGE_SIZE; io.data = cpu_mem + PAGE_SIZE;
	assert(tray_listen() == !SCENE("no interrupt") && gpa1_con == 0xf00000 && eint_kind == 0x400000 && (eint_mask & 0x20) == (SCENE("no interrupt") ? 0x20 : 0));
	if (SCENE("pulled at once")) { tray_changes_at = us + 420000; tray_becomes = false; }
	(void)look();
	if (SCENE("empty")) {
		assert(commands == 0 && pmic_writes == 0 && dark() && !known && look() == 0 && lines == 0);
		tray = true; tray_moves(); lives(3000); assert(known && logged("a card of 30436 MB, 50 MHz, 4 wires, only read; on it: exFAT, 30420 MB from sector 32768"));
		goto end;
	}
	if (SCENE("sim only") || SCENE("mmc") || SCENE("other voltage") || SCENE("locked") || SCENE("never awake") || SCENE("no pmic") || SCENE("pll off") || SCENE("dead controller") ||
	    SCENE("other controller") || SCENE("divider stuck") || SCENE("pulled at once")) {
		assert(!known && lines >= 1 && lines <= 2);
		assert(logged(SCENE("sim only") || SCENE("mmc") ? "no card to use: nobody answers (" : SCENE("other voltage") ? "not a card this can use (" : SCENE("locked") ? "not a card this can use, locked with a password (" :
		    SCENE("never awake") ? "does not move (" : SCENE("no pmic") ? "its supplies do not answer" : SCENE("pll off") ? "not at 800 MHz" : SCENE("divider stuck") ? "does not change over" :
		    SCENE("pulled at once") ? "the tray came out" : "not the controller this is for"));
		if (!SCENE("no pmic")) assert(dark());
		assert(us < 8000000 && node_open(0, 0, S_IFCHR, NULL) == ENXIO && get(0, 0, 512, some) == ENXIO);
		const unsigned c = commands; if (!SCENE("pulled at once")) { lives(60000); assert(commands == c && look() == 0); }         /* not asked again until the tray moves */
		goto end;
	}
	assert(known && lit() && us < (SCENE("no data") ? 30000000u : 3000000u));
	if (SCENE("sick") || SCENE("no data")) {
		assert(logged(SCENE("sick") ? "its data did not come" : "does not move") && logged("no volume") && us < 30000000);
		assert(node_open(1, 0, S_IFCHR, NULL) == ENXIO && node_open(0, 0, S_IFCHR, NULL) == 0 && get(0, 4096, 512, some) == EIO);
		lives(6000); assert(dark()); goto end;
	}
	assert(logged(k.small ? "a card of 949 MB, " : "a card of 30436 MB, ") && card.khz == (k.slow || k.liar ? 25000 : 50000) && card.sectors == k.sectors);
	assert(logged(writes && !k.protected_ ? "MHz, 4 wires, read and written; on it" : "MHz, 4 wires, only read; on it"));
	if (SCENE("too long")) { assert(logged("on it: no volume, 0 MB") && node_open(1, 0, S_IFCHR, NULL) == ENXIO); goto end; }
	assert(logged(SCENE("bare") ? "exFAT, 30436 MB from sector 0" : "MB from sector 32768") && logged("on it: exFAT"));
	if (SCENE("left on")) assert(pmic_writes == 4);
	/* asleep after five seconds, and back at the first sector */
	const unsigned ups = power_ups; lives(4000); assert(lit()); lives(2000); assert(dark() && look() == 0);
	assert(node_open(2, 0, S_IFCHR, NULL) == ENXIO && node_open(0, FWRITE, S_IFCHR, NULL) == (writes && !k.protected_ ? 0 : EROFS) && node_open(1, 0, S_IFCHR, NULL) == 0);
	assert(dark());
	assert(get(1, 5 * 512, 1024, some) == 0 && right((SCENE("bare") ? 0 : 32768) + 5, some, 2) && lit() && power_ups == ups + 1);
	assert(get(1, 100 * 512, 300 * 1024, some) == 0 && right((SCENE("bare") ? 0 : 32768) + 100, some, 600));
	assert(get(1, 100, 512, some) == EINVAL && get(1, 512, 100, some) == EINVAL && get(0, k.sectors * 512, 512, some) == -512 && get(0, k.sectors * 512 - 512, 1024, some) == -512);
	assert(right(k.sectors - 1, some, 1));
	{ const unsigned c = commands; assert(b2l_sd_move(&io, &card, k.sectors - 1, 2, false) == B2L_SD_NO && b2l_sd_move(&io, &card, k.sectors, 1, false) == B2L_SD_NO && b2l_sd_move(&io, &card, 0, 257, false) == B2L_SD_NO &&
	    b2l_sd_move(&io, &card, 0, 0, false) == B2L_SD_NO && (!k.protected_ || b2l_sd_move(&io, &card, 0, 1, true) == B2L_SD_NO) && commands == c); }
	{ struct buf b = { .dev = 0, .flags = B_READ, .block = 40000, .count = 300 * 1024, .data = some }; node_strategy(&b); assert(b.over && !b.error && b.resid == 0 && right(40000, some, 600));
	  b = (struct buf){ .dev = 0, .flags = B_READ, .block = (int64_t)k.sectors - 256, .count = 300 * 1024, .data = some }; node_strategy(&b); assert(b.over && b.error == EINVAL && b.resid == 172 * 1024);
	  b = (struct buf){ .dev = 1, .flags = B_READ, .block = (int64_t)volume.sectors - 1, .count = 1024, .data = some }; node_strategy(&b); assert(b.over && b.error == EINVAL && b.resid == 1024);
	  b = (struct buf){ .dev = 0, .flags = 0, .block = 7, .count = 512, .data = some }; memset(some, 0x5a, 512); node_strategy(&b); assert(b.over && b.error == (writes && !k.protected_ ? 0 : EINVAL)); }
	assert(node_ioctl(1, DKIOCGETBLOCKCOUNT, (caddr_t)&q, 0, NULL) == 0 && q == volume.sectors && node_ioctl(0, DKIOCISWRITABLE, (caddr_t)&w, 0, NULL) == 0 && w == (writes && !k.protected_) &&
	    node_ioctl(0, DKIOCGETBLOCKSIZE, (caddr_t)&w, 0, NULL) == 0 && w == 512 && node_ioctl(0, 7, (caddr_t)&w, 0, NULL) == ENOTTY);
	if (SCENE("written")) {
		for (unsigned i = 0; i < 20 * 512; i++) some[i] = (uint8_t)(i * 7 + i / 512);
		static uint8_t back[20 * 512]; const uint64_t t = us;
		assert(put_(1, 1000 * 512, 20 * 512, some) == 0 && us - t >= 30000 && get(0, (32768 + 1000) * 512, 20 * 512, back) == 0 && memcmp(some, back, sizeof(back)) == 0);
		assert(put_(0, 7 * 512, 512, some) == 0 && get(0, 7 * 512, 512, back) == 0 && memcmp(some, back, 512) == 0);
	} else assert(put_(1, 0, 512, some) == EINVAL && written_n_ == 0);
	if (k.liar) assert(wrongs == 2 && card.wrong == 2);
	if (SCENE("pulled while read")) {
		tray_changes_at = us + 40; tray_becomes = false; const uint64_t t = us; const int e = get(0, 0, 400 * 1024, some); assert(e == ENXIO && us - t < 100000);
		(void)look(); assert(dark()); lives(1000); assert(!known && logged("the tray is out: ") && stale);
		/* another card: what was open stays shut, until it is closed */
		tray_changes_at = 0; tray = true; k.id = 0x9999; k.sectors = 1000 * 2048; tray_moves(); lives(2000); assert(known && logged("a card of 1000 MB"));
		assert(get(0, 0, 512, some) == ENXIO && node_open(0, 0, S_IFCHR, NULL) == ENXIO); node_close(0, 0, S_IFCHR, NULL); node_close(1, 0, S_IFCHR, NULL);
		assert(node_open(0, 0, S_IFCHR, NULL) == 0 && get(0, 512 * 9, 512, some) == 0 && right(9, some, 1));
	}
	if (SCENE("bounces")) {
		/* out for less than the contacts take to settle: the same card goes on */
		tray = false; tray_changes_at = us + 120000; tray_becomes = true; assert(look() == 50 && dark() && known && tray && look() == 0 && known && get(0, 512 * 9, 512, some) == 0 && right(9, some, 1));
		/* swapped that fast: it is another one, and nobody reads it for the first */
		sd_off(); was_lit = false; k.id = 77; assert(get(0, 512 * 9, 512, some) == ENXIO && dark());
	}
	lives(7000); assert(dark());
end:
	assert(!held_); (void)v; (void)sd_thread; (void)begun; (void)ended;
	puts("ok");
	return 0;
}
'''
SCENES = ('a card', '1 GB', 'before 2006', 'no 50', 'refuses 50', 'wrong at 50', 'bare', 'too long', 'left on', 'written', 'protected', 'pulled while read', 'bounces', 'no interrupt',
          'empty', 'sim only', 'mmc', 'other voltage', 'locked', 'never awake', 'no pmic', 'pll off', 'dead controller', 'other controller', 'divider stuck', 'pulled at once',
          'sick', 'no data')
driver, header, power = (DEV / 'b2l_sd.c').read_text(), (DEV / 'b2l_sd.h').read_text(), (ARM / 'b2l_card_power.h').read_text()

def cut(text, a, b):
    assert text.count(a) == 1 and b in text, (a, b)
    return text[:text.index(a)] + text[text.index(b, text.index(a)):]

def body(source):
    source = source[source.index('#define MARK_PATH'):source.index('static const struct bdevsw')]
    source = cut(source, 'static inline uint32_t\nrd(', 'static void\nnap(')
    source = source.replace('__builtin_arm_dsb(15)', '((void)0)')
    return source.replace('thread_terminate(current_thread());', 'return;').replace('static LCK_', 'static LCK_')

def build(directory, name, source, head):
    path = Path(directory) / (name + '.c')
    path.write_text(power + HOST + head + body(source) + MAIN)
    binary = Path(directory) / name
    subprocess.run(['clang', '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function', '-Wno-unused-variable', '-Wno-int-to-pointer-cast', '-g', '-fsanitize=address,undefined', str(path), '-o', str(binary)], check=True)
    return binary

def run(binary, scene):
    return subprocess.run([str(binary), scene], capture_output=True, text=True, timeout=60)

# (which file, what it is, what is there, what is put in its place)
BROKEN = (
    ('h', 'the card is told bytes for sectors', 'c->blocks ? sector : sector * B2L_SD_SECTOR', 'sector'),
    ('h', 'no fall to 25 MHz', 'a == B2L_SD_DATA && c->wrong >= 2 && c->khz > 25000', 'false'),
    ('h', 'the clock changes under a running card', '	io->wr(io->ctx, SD_CLKENA, 0);\n	io->wr(io->ctx, SD_CLKSRC, 0);', '	io->wr(io->ctx, SD_CLKSRC, 0);'),
    ('h', '50 MHz whatever the card says', '(io->data[16] & 15) == 1) {', 'true) {'),
    ('h', 'the last sector is one too many', 'count > c->sectors - sector ||', ''),
    ('h', 'a write is not waited for', '	if (a == B2L_SD_OK && out) {', '	if (false) {'),
    ('h', 'the tray is not looked at', '		if (!io->there(io->ctx)) {\n			return B2L_SD_GONE;', '		if (false) {\n			return B2L_SD_GONE;'),
    ('h', 'the last piece says there is more', 'last ? SD_PIECE_LAST :', 'last ? SD_PIECE_LAST | SD_PIECE_CHAIN :'),
    ('h', 'the wires stay one', '	io->wr(io->ctx, SD_CTYPE, 1);', ''),
    ('h', 'any voltage', '	if ((r[0] & 0x18000u) == 0) {', '	if (false) {'),
    ('h', 'a locked card', '	if (c->locked) {', '	if (false) {'),
    ('h', 'a partition past the end', '		    n <= sectors - first) {', '		    n != 0) {'),
    ('h', 'the switch of the write tab', '	c->read_only = b2l_sd_bits(r, 13, 12) != 0;', '	c->read_only = false;'),
    ('h', 'the size of a small one', 'b2l_sd_bits(csd, 49, 47) + 2 + length - 9', 'b2l_sd_bits(csd, 49, 47) + length - 9'),
    ('h', 'the clock rests while the card is asked who it is', '(khz > 400 ? SD_CLKENA_REST : 0)', 'SD_CLKENA_REST'),
    ('c', 'what the card sent is not looked at afresh', '	} else if (!out) {\n		FlushPoC_DcacheRegion(memory + PAGE_SIZE, bytes);', '	} else if (!out) {'),
    ('c', 'the list stays in the cache', '		CleanPoC_DcacheRegion(memory, PAGE_SIZE);\n', ''),
    ('c', 'the supply never ends', '		if (idle >= RESTS_MS) {', '		if (false) {'),
    ('c', 'the supply stays when the tray is out', '		if (*in) {\n			lck_mtx_lock(&lock);\n			sd_off();', '		if (*in) {\n			lck_mtx_lock(&lock);'),
    ('c', 'another card under an open disk', 'known && memcmp(c.id, card.id, sizeof(c.id)) != 0', 'false'),
    ('c', 'another card for the one that was open', '	stale = opened[0][0] || opened[0][1] || opened[1][0] || opened[1][1];\n', ''),
    ('c', 'written though only read', '|| (out && !writes)', ''),
    ('c', 'opened for writing though only read', '(!writes || card.read_only) ? EROFS : 0', 'false ? EROFS : 0'),
    ('c', 'the pins stay driven', '		b2l_sd_end(&io);\n		pins(false);', '		b2l_sd_end(&io);'),
    ('c', 'the clocks stay on', '			wr(cmu, own[i - 1][0], own_was[i - 1]);', '			(void)own_was;'),
    ('c', 'any clock source', '	if ((rd(top, TOP_PLL_CON0) & TOP_PLL_BITS) != TOP_PLL_WANTED) {', '	if (false) {'),
    ('c', 'a card the boot loader left on', '	if ((card_was & B2L_CARD_ON) != 0) {\n		pins(false);\n		(void)supply(B2L_CARD_REG, false);\n		(void)supply(B2L_CARD_WIRES_REG, false);\n		nap(NULL, EMPTIES_MS);', '	if (false) {'),
    ('c', 'the end of the volume is the end of the card', 'bytes / B2L_SD_SECTOR > sectors - at / B2L_SD_SECTOR', 'false'),
    ('c', 'the memory moved with the lock held', '		const uint32_t whole = out', '		lck_mtx_lock(&lock); const uint32_t whole = out'),
    ('c', 'the first level of the tray is the other one', '>> TRAY_PIN & 1) == 0; }', '>> TRAY_PIN & 1) != 0; }'),
    ('p', 'a supply at 3 V', '#define B2L_CARD_2V8            0x28u', '#define B2L_CARD_2V8            0x30u'),
    ('p', 'another supply', 'reg == B2L_CARD_WIRES_REG || reg == B2L_CARD_REG', 'reg >= B2L_CARD_WIRES_REG && reg <= B2L_CARD_REG'),
)

with tempfile.TemporaryDirectory() as d:
    binary = build(d, 'sd', driver, header)
    for scene in SCENES:
        r = run(binary, scene)
        assert r.returncode == 0 and r.stdout.strip().endswith('ok'), (scene, r.returncode, r.stdout[-300:], r.stderr[-600:])
    whole = power
    for n, (where, what, a, b) in enumerate(BROKEN):
        text = {'h': header, 'c': driver, 'p': whole}[where]
        assert text.count(a) == 1, (what, text.count(a))
        text = text.replace(a, b)
        power = text if where == 'p' else whole
        try:
            bad = build(d, 'bad%d' % n, text if where == 'c' else driver, text if where == 'h' else header)
        finally:
            power = whole
        for scene in SCENES:
            try:
                if run(bad, scene).returncode != 0:
                    break
            except subprocess.TimeoutExpired:
                break
        else:
            raise AssertionError('not caught: ' + what)

# the rest of the kernel knows of it
mali = (ARM / 'B2LMali.cpp').read_text()
assert '#include "b2l_card_power.h"' in mali and '|| b2l_card_may_write(reg, v);' in mali
assert 'bsd/dev/b2l_sd.c optional b2l' in (ROOT / 'patches/0115-b2l-prese.patch').read_text()
assert '\tb2l_sd_init();' in (ROOT / 'xnu-overlay/bsd/kern/b2l_hakios_dev.h').read_text()
print('the memory card: %d scenes, %d drivers broken on purpose caught: PASS' % (len(SCENES), len(BROKEN)))
