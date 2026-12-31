#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 177: the kernel's own memory that only the start needs, given back (patches/0115, b2l_static_mfree). The function from the patch
against a made-up map: whole pages only, none outside of what was named, none that cannot be written, the counts right. And that nobody
reads the libraries' copies after they were given back."""
from pathlib import Path
import re, subprocess, tempfile

ROOT = Path(__file__).resolve().parents[1]
read = lambda name: (ROOT / name).read_text(encoding="utf-8")
patch = read("patches/0117-b2l-consumi.patch")
added = "\n".join(line[1:] for line in patch.splitlines() if line.startswith("+") and not line.startswith("+++"))
at = added.index("void\nb2l_static_mfree(vm_offset_t vaddr")
FUNCTION = added[at:added.index("\n}\n", at) + 3]

# every array of the two generated headers is in the section, and the section is given back once all are on the disk
for name in ("scripts/build-gpu-library.py", "scripts/build-mesa-payload.py"):
    arrays = re.findall(r"static const unsigned char (b2l_\w+)\[\](.*?)=", read(name))
    assert arrays and all(rest.strip() == "B2L_PAYLOAD" for _, rest in arrays), name
seed = read("xnu-overlay/bsd/kern/b2l_userspace_seed.h")
assert seed.index("#define B2L_PAYLOAD") < seed.index('#include "b2l_gpu_payload.h"') < seed.index('#include "b2l_mesa_seed.h"')
persona = read("xnu-overlay/bsd/kern/b2l_persona_seed.c")
assert "    b2l_userspace_before_init();\n    b2l_payload_give_back();\n" in persona
# the symbols stay only if they are asked for, and the loader does not
assert "keepsyms" not in read("uefi/XnuLoader/XnuLoader.c") and "if (!keepsyms) {" in added
# who could still come for them: nothing of the publications is called from anywhere else
names = set(re.findall(r"b2l_\w+(?=\[\] B2L_PAYLOAD)", read("scripts/build-gpu-library.py") + read("scripts/build-mesa-payload.py")))
assert len(names) == 12
for path in (ROOT / "xnu-overlay").rglob("*.[ch]*"):
    text = path.read_text(encoding="utf-8", errors="replace")
    if any(re.search(rf"\b{n}\b", text) for n in names):
        assert path.name in ("b2l_userspace_seed.h", "b2l_mesa_seed.h", "b2l_hakios_dev.h"), path
for publisher in ("b2l_gpu_ui_publish", "b2l_mesa_publish"):
    calls = [p.name for p in (ROOT / "xnu-overlay").rglob("*.[ch]*") if f"{publisher}(vfs_context_current())" in p.read_text(encoding="utf-8", errors="replace")]
    assert calls == ["b2l_userspace_seed.h"], (publisher, calls)

CODE = r'''
#include <assert.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef uint64_t vm_offset_t, vm_size_t; typedef uint32_t ppnum_t;
#define PAGE_SIZE 16384ull
#define round_page_64(x) (((x) + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1))
#define trunc_page_64(x) ((x) & ~(PAGE_SIZE - 1))
#define VM_PROT_READ 1
#define VM_PROT_WRITE 2
#define KERN_SUCCESS 0
#define PAGES 200u
static const vm_offset_t gVirtBase = 0xfffffff007004000ull; static const vm_size_t gPhysSize = PAGES * PAGE_SIZE;
static uint8_t writable[PAGES], given[PAGES], hole[PAGES]; static uint32_t free_ = 1, locked;
static uint32_t vm_page_wire_count, vm_page_wire_count_initial, vm_page_kernelcache_count;
static int kernel_pmap; static char said[200];
static void PE_parse_boot_argn(const char *n, uint32_t *v, unsigned s) { assert(!strcmp(n, "b2l_static_free") && s == 4); if (free_ != 1) *v = free_; }
static unsigned page(vm_offset_t va) { assert(va >= gVirtBase && va < gVirtBase + gPhysSize && !(va % PAGE_SIZE)); return (unsigned)((va - gVirtBase) / PAGE_SIZE); }
static int ml_static_protect(vm_offset_t va, vm_size_t size, int prot)
{
	assert(prot == 3 && size && !(size % PAGE_SIZE));
	for (vm_size_t i = 0; i < size; i += PAGE_SIZE) if (writable[page(va + i)] == 2) return 5; else writable[page(va + i)] = 1;
	return 0;
}
static ppnum_t pmap_find_phys(int m, vm_offset_t va) { assert(m == kernel_pmap); return hole[page(va)] ? 0 : 1000 + page(va); }
static void vm_page_create_canonical(ppnum_t n) { assert(n >= 1000 && writable[n - 1000] == 1 && !given[n - 1000]); given[n - 1000] = 1; }
#define Z_WAITOK 0
typedef ppnum_t vm_page_t; static int ml_static_mfree_queue_up = 1, ml_static_mfree_pre_slide_list; static unsigned waiting[PAGES], nwaiting;
static vm_page_t vm_page_create(ppnum_t n, int canonical, int how) { assert(canonical && how == Z_WAITOK && ml_static_mfree_queue_up); return n; }
static void vm_page_list_push(int *list, vm_page_t m) { assert(list == &ml_static_mfree_pre_slide_list && writable[m - 1000] == 1); waiting[nwaiting++] = m; }
static void vm_page_lockspin_queues(void) { assert(!locked); locked = 1; }
static void vm_page_unlock_queues(void) { assert(locked); locked = 0; }
#define printf(...) snprintf(said, sizeof(said), __VA_ARGS__)
'''
MAIN = r'''
#undef printf
static unsigned all(void) { unsigned n = 0; for (unsigned i = 0; i < PAGES; i++) n += given[i]; return n; }
int main(void)
{
	vm_page_wire_count = vm_page_wire_count_initial = vm_page_kernelcache_count = 1000;
	/* before the map is as it stays, a page waits */
	b2l_static_mfree(gVirtBase + 100 * PAGE_SIZE, 4 * PAGE_SIZE, "z"); assert(all() == 0 && nwaiting == 4 && waiting[0] == 1100 && waiting[3] == 1103 && vm_page_wire_count == 996);
	ml_static_mfree_queue_up = 0; vm_page_wire_count = vm_page_wire_count_initial = vm_page_kernelcache_count = 1000;
	b2l_static_mfree(gVirtBase + 10 * PAGE_SIZE + 5, 3 * PAGE_SIZE, "a");           /* the pages at both ends are another's too */
	assert(all() == 2 && !given[10] && given[11] && given[12] && !given[13] && strstr(said, "32 KB"));
	assert(vm_page_wire_count == 998 && vm_page_wire_count_initial == 998 && vm_page_kernelcache_count == 998 && !locked);
	b2l_static_mfree(gVirtBase + 20 * PAGE_SIZE + 5, PAGE_SIZE, "b"); b2l_static_mfree(gVirtBase + 20 * PAGE_SIZE, 0, "b"); assert(all() == 2);
	writable[32] = 2; b2l_static_mfree(gVirtBase + 30 * PAGE_SIZE, 5 * PAGE_SIZE, "c"); assert(all() == 2 && strstr(said, "stay"));
	hole[41] = 1; b2l_static_mfree(gVirtBase + 40 * PAGE_SIZE, 3 * PAGE_SIZE, "d"); assert(all() == 4 && vm_page_wire_count == 996);
	b2l_static_mfree(gVirtBase - PAGE_SIZE, 2 * PAGE_SIZE, "e"); b2l_static_mfree(gVirtBase + (PAGES - 1) * PAGE_SIZE, 2 * PAGE_SIZE, "e"); assert(all() == 4);
	free_ = 0; b2l_static_mfree(gVirtBase + 50 * PAGE_SIZE, 5 * PAGE_SIZE, "f"); assert(all() == 4);
	puts("the start's memory given back: ok");
	return 0;
}
'''
BROKEN = [
    ("the first page's other half", "start = round_page_64(vaddr)", "start = trunc_page_64(vaddr)"),
    ("the last page's other half", "end = trunc_page_64(vaddr + size)", "end = round_page_64(vaddr + size)"),
    ("what cannot be written", "VM_PROT_WRITE | VM_PROT_READ) != KERN_SUCCESS", "VM_PROT_WRITE | VM_PROT_READ) == 77"),
    ("beyond the image", "start < gVirtBase || end - gVirtBase > gPhysSize ||", ""),
    ("no switch", "|| on == 0", ""),
    ("a hole counted", "if (ppn == 0) {", "if (0) {"),
    ("given at once", "if (ml_static_mfree_queue_up) {", "if (0) {"),
    ("one count forgotten", "\tvm_page_wire_count_initial -= pages;\n", ""),
]

def run(function, quiet):
    with tempfile.TemporaryDirectory(prefix="b2l-static-") as tmp:
        tmp = Path(tmp)
        (tmp / "t.c").write_text(CODE + function + MAIN, encoding="utf-8")
        subprocess.run(["cc", "-std=gnu11", "-O1", "-g", "-Wall", "-Wextra", "-Wno-unused-parameter", "-fsanitize=address,undefined", str(tmp / "t.c"), "-o", str(tmp / "t")], check=True)
        out = subprocess.DEVNULL if quiet else None
        return subprocess.run([str(tmp / "t")], timeout=60, stdout=out, stderr=out).returncode

if run(FUNCTION, False) != 0:
    raise SystemExit("b2l_static_mfree fails")
for name, old, new in BROKEN:
    assert FUNCTION.count(old) == 1, f"{name}: the line is not there once"
    if run(FUNCTION.replace(old, new), True) == 0:
        raise SystemExit(f"not noticed: {name}")
print(f"PASS: {len(BROKEN)} broken variants noticed")
