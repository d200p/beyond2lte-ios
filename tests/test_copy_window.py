#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 148, patch 0095: a program's page that is not resident, copied to or from a page that needs a CPU's window.

write(2) of a good buffer failed with EFAULT (boot 154, locationd). XNU's own bcopy_phys_internal with the patch in it is
run here over a model of memory: pages of "physical" memory, some of them only through a window; a program whose pages are
not there until a fault that is allowed to be served brings them, and one that never comes.
usage: test_copy_window.py [prepared kernel sources]"""
import pathlib, re, subprocess, sys, tempfile
ROOT = pathlib.Path(__file__).resolve().parents[1]
patch = (ROOT / 'patches/0095-b2l-copy-window-faults.patch').read_text(encoding='utf-8')
prepare = (ROOT / 'scripts/prepare-xnu.sh').read_text(encoding='utf-8')
assert prepare.index('patches/0094-') < prepare.index('patches/0095-b2l-copy-window-faults.patch') < prepare.index('patches/0100-')
assert not re.search(r'^-(?!--)', patch, re.M)                     # nothing of XNU's goes
if len(sys.argv) < 2:
    print('test_copy_window: the patch ok (the function itself needs the prepared sources)')
    sys.exit(0)
SRC = (pathlib.Path(sys.argv[1]) / 'osfmk/arm64/loose_ends.c').read_text(encoding='utf-8')
start = SRC.index('#define BCOPY_PHYS_SRC_IS_PHYS(flags)')
code = SRC[start:SRC.index('\nvoid\nbcopy_phys(', start)]
assert 'b2l_copy_by_the_stack(src, dst, count, flags)' in code
PROGRAM = r"""
#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#define ARM64_BOARD_CONFIG_B2L 1
#define __improbable(x) (x)
#define __assert_only __attribute__((unused))
#define os_add_overflow(a, b, r) __builtin_add_overflow(a, b, r)
#define os_atomic_inc(p, o) (++*(p))
#define PAGE_SHIFT 14
#define PAGE_SIZE 16384ul
#define PAGE_MASK 16383ul
#define VM_WIMG_MASK 0xff
#define VM_WIMG_DEFAULT 2
#define VM_PROT_READ 1
#define VM_PROT_WRITE 2
#define TRUE 1
#define FALSE 0
#define KERN_SUCCESS 0
#define EFAULT_ 14
typedef uint64_t addr64_t, pmap_paddr_t, user_addr_t;
typedef uintptr_t vm_offset_t, vm_size_t;
typedef uint32_t ppnum_t;
typedef int kern_return_t, boolean_t;
enum { cppvPsnk = 1, cppvPsrc = 2, cppvKmap = 32, cppvDisableTagCheck = 256, cppvDenoteAccessMayFault = 512, cppvFixupPhysmapTag = 1024, cppvCopyTags = 2048 };
enum { PAGES = 6 };
/* (4096: a Mac's linker keeps no more, and the compiler believes what is written here: a sum became an "or") */
static _Alignas(4096) unsigned char ram[PAGES][16384], window[2][16384], user[PAGES][16384];
static unsigned wimg[PAGES] = { 2, 1, 2, 1, 2, 2 }, windows[2];
static bool readonly[PAGES] = { [4] = true }, resident[PAGES], never[PAGES];
static int level, faults, said, refused;
static void mp_disable_preemption(void) { level++; }
static void mp_enable_preemption(void) { level--; }
static unsigned cpu_number(void) { return 0; }
static bool pmap_valid_address(addr64_t p) { return p >> PAGE_SHIFT < PAGES; }
static uintptr_t phystokv(pmap_paddr_t p) { return (uintptr_t)ram + p; }
static uintptr_t phystokv_range(pmap_paddr_t p, vm_size_t *n) { vm_size_t l = PAGE_SIZE - (p & PAGE_MASK); if (*n > l) *n = l; return phystokv(p); }
static pmap_paddr_t mmu_kvtop_wpreflight(uintptr_t v) { const uintptr_t p = v - (uintptr_t)ram; return readonly[p >> PAGE_SHIFT] ? 0 : p + 1; }
static unsigned pmap_cache_attributes(ppnum_t n) { assert(n < PAGES); return wimg[n]; }
static unsigned pmap_map_cpu_windows_copy(ppnum_t n, int prot, unsigned w)
{
	(void)prot; (void)w; assert(level > 0);
	const unsigned i = windows[0] ? 1 : 0; assert(!windows[i]); windows[i] = n + 1; memcpy(window[i], ram[n], PAGE_SIZE); return i;
}
static uintptr_t pmap_cpu_windows_copy_addr(unsigned c, unsigned i) { (void)c; return (uintptr_t)window[i]; }
static void pmap_unmap_cpu_windows_copy(unsigned i) { assert(windows[i]); memcpy(ram[windows[i] - 1], window[i], PAGE_SIZE); windows[i] = 0; }
/* a program's address: 1 << 40 and up */
static bool there(user_addr_t a, vm_size_t n)
{
	for (addr64_t p = (a - (1ull << 40)) >> PAGE_SHIFT; p <= (a - (1ull << 40) + n - 1) >> PAGE_SHIFT; p++) {
		if (p >= PAGES || never[p]) { refused++; return false; }
		if (!resident[p]) {
			if (level) { refused++; return false; }                 /* vm_fault() with preemption off */
			resident[p] = true; faults++;
		}
	}
	return true;
}
static int copyin(user_addr_t a, void *k, vm_size_t n) { if (!there(a, n)) return EFAULT_; memcpy(k, &user[0][a - (1ull << 40)], n); return 0; }
static int copyout(const void *k, user_addr_t a, vm_size_t n) { if (!there(a, n)) return EFAULT_; memcpy(&user[0][a - (1ull << 40)], k, n); return 0; }
#undef bcopy
#define bcopy(from, to, n) memcpy(to, from, n)
#define printf(...) (said++)
""" + code + r"""
#undef printf
static void fresh(void)
{
	for (unsigned i = 0; i < sizeof(ram); i++) { (&ram[0][0])[i] = (unsigned char)(i * 7 + i / 251); (&user[0][0])[i] = (unsigned char)(i * 13 + i / 241 + 5); }
	memset(resident, 0, sizeof(resident)); memset(never, 0, sizeof(never)); faults = refused = 0;
}
static unsigned char was_ram[sizeof(ram)], was_user[sizeof(user)];
static void copy(unsigned long phys, unsigned long prog, unsigned long n, int expected)
{
	for (int in = 0; in < 2; in++) {
		bool bad[PAGES]; memcpy(bad, never, sizeof(bad)); fresh(); memcpy(never, bad, sizeof(bad));
		memcpy(was_ram, ram, sizeof(ram)); memcpy(was_user, user, sizeof(user));
		const int r = in ? bcopy_phys_internal((1ull << 40) + prog, phys, n, cppvPsnk) : bcopy_phys_internal(phys, (1ull << 40) + prog, n, cppvPsrc);
		assert(r == expected && level == 0 && !windows[0] && !windows[1]);
		if (r != 0) continue;
		assert(!memcmp(&ram[0][phys], &user[0][prog], n));                    /* the copy */
		if (in) { memcpy(was_ram + phys, was_user + prog, n); }               /* and nothing but the copy */
		else { memcpy(was_user + prog, was_ram + phys, n); }
		assert(!memcmp(was_ram, ram, sizeof(ram)) && !memcmp(was_user, user, sizeof(user)));
	}
}
int main(void)
{
	/* a page as the others: straight, and the fault is served there */
	copy(0, 100, 16384, 0); assert(said == 0);
	/* one of the GPU's kind, one that is read only in the physical map: each a window; the program's page is not there */
	copy(1 * 16384, 100, 16384, 0); assert(said == 2 && refused == 1);
	copy(4 * 16384 + 9, 3 * 16384 - 40, 9000, 0);
	/* small, odd, over several pages of both kinds */
	copy(16384 - 3, 5, 7, 0);
	copy(100, 77, 3 * 16384 + 1234, 0);
	copy(1 * 16384 + 1, 2 * 16384 - 1, 1, 0);
	copy(1 * 16384, 0, 512, 0); copy(1 * 16384, 0, 513, 0); copy(1 * 16384, 0, 511, 0);
	/* a program's page that never comes is refused as before, of either kind */
	never[1] = true;
	copy(1 * 16384, 100, 16384, EFAULT_); copy(2 * 16384, 100, 16384, EFAULT_);
	never[1] = false;
	/* kernel to kernel is not touched */
	fresh(); const int before = said;
	assert(bcopy_phys_internal(0, 1 * 16384, 5000, cppvPsrc | cppvPsnk) == 0 && !memcmp(ram[0], ram[1], 5000) && said == before);
	/* resident already: the window alone, nothing by the stack */
	fresh(); memset(resident, 1, sizeof(resident));
	assert(bcopy_phys_internal((1ull << 40), 1 * 16384, 16384, cppvPsnk) == 0 && !memcmp(ram[1], user[0], 16384) && said == before && !faults);
	puts("copying through a window: a program's page that is not there is waited for PASS");
	return 0;
}
"""
with tempfile.TemporaryDirectory() as td:
    c = pathlib.Path(td, 't.c')
    c.write_text(PROGRAM, encoding='utf-8')
    subprocess.run(['cc', '-std=gnu11', '-O1', '-Wall', '-Wno-unused-variable', '-Wno-unused-but-set-variable', '-Wno-unused-function',
                    str(c), '-o', str(c.with_suffix(''))], check=True)
    subprocess.run([str(c.with_suffix(''))], check=True)
