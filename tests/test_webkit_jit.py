#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""WebKit's JIT (round 157): osfmk/arm64/b2l_jit.c whole on a made-up kernel (tests/webkit_jit/service_test.c), then broken
on purpose one line at a time; the conversion's words against scripts/fix-jcvt.py's, which test_fix_jcvt.py proves; the two
routines of patches/0106 through the assembler; and what the patch does to mmap, to the traps and to each processor."""
import concurrent.futures
import importlib.util
import os
import pathlib
import platform
import re
import struct
import subprocess
import tempfile

ROOT = pathlib.Path(__file__).resolve().parents[1]
ARM, TESTS = ROOT / 'xnu-overlay/osfmk/arm64', ROOT / 'tests/webkit_jit'
FLAGS = ['-std=gnu11', '-O1', '-g', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function', '-Wno-unused-variable', '-fsanitize=address,undefined', '-fno-sanitize-recover=all']
SERVICE = (ARM / 'b2l_jit.c').read_text(encoding='utf-8')
CODE = (ARM / 'b2l_jit_code.h').read_text(encoding='utf-8')
PATCH = (ROOT / 'patches/0106-b2l-webkit-jit.patch').read_text(encoding='utf-8')
PLAIN = [str(ROOT / 'common/cache' / f) for f in ('b2l_cache_core.c', 'CacheSha.c')]

# (what, is it in the header, old, new)
MUTANTS = [
    ('a JIT without the caches', 0, 'webkit = b2l_jit_parts != 0;', 'webkit = 1;'),
    ('b2l_jit without the caches\' bit still on', 0, 'compat == 1 && (parts & PART_CACHES) ? parts : 0', 'compat == 1 ? parts : 0'),
    ('changed outside JIT memory', 0, 'entry->used_for_jit && ', ''),
    ('changed in a page shared with a copy', 0, ' && !entry->needs_copy', ''),
    ('changed in memory which is not code', 0, "(entry->protection & VM_PROT_EXECUTE) && ", ''),
    ('changed under a copy which wants the old page', 0, 'object->internal && object->vo_copy == VM_OBJECT_NULL', 'object->internal'),
    ('changed in a file\'s pages', 0, 'object->internal && object->vo_copy == VM_OBJECT_NULL', 'object->vo_copy == VM_OBJECT_NULL'),
    ('changed in a page in transit', 0, '!m->vmp_busy && ', ''),
    ('changed in a page which is not the memory\'s own', 0, ' &&\n\t\t    vm_page_is_canonical(m)', ''),
    ('the page not marked', 0, '\t\t\t\tSET_PAGE_DIRTY(m, TRUE);\n', ''),
    ('another thread\'s word written over', 0, 'changed += __atomic_compare_exchange_n(&words[(edit[i].at & PAGE_MASK) / 4], &was, edit[i].now, false,\n\t\t\t\t    __ATOMIC_RELAXED, __ATOMIC_RELAXED);',
     'words[(edit[i].at & PAGE_MASK) / 4] = edit[i].now + 0 * was; changed++;'),
    ('an ordinary process\'s code changed', 0, ' && b2l_arm64e_current_task()', ''),
    ('changed after it was made ready', 0, None, None),
    ('the conversion\'s words not made ready', 0, ' &&\n\t       b2l_jit_sync(slot & ~(uint64_t)(B2L_JIT_LINE - 1), slot + SLOT) == 0', ''),
    ('half of the conversion\'s last line not made ready', 0, 'slot + SLOT) == 0', 'slot + 64) == 0'),
    ('a conversion in another process\'s room', 0, 'pool->task != task || ', ''),
    ('the same words for two conversions', 0, 'pool->used++;', ';'),
    ('conversions past the end of the room', 0, 'slot >= pool->end || ', ''),
    ('conversions across two pages', 0, '(uint64_t)(pool->used / SLOTS_A_PAGE) * PAGE_SIZE + pool->used % SLOTS_A_PAGE * SLOT', '(uint64_t)pool->used * SLOT'),
    ('a conversion though that part is off', 0, '(b2l_jit_parts & PART_CONVERSIONS) && ', ''),
    ('a conversion begun though its words are not all there', 0, 'b2l_jit_change(map, edit, B2L_JIT_CONVERSION_WORDS) == B2L_JIT_CONVERSION_WORDS',
     'b2l_jit_change(map, edit, B2L_JIT_CONVERSION_WORDS) != 0'),
    ('the instruction not stepped over', 0, '\tset_user_saved_state_pc(state, pc + 4);\n\treturn B2L_JIT_SERVED;\n}', '\treturn B2L_JIT_SERVED;\n}'),
    ('one line too few', 0, '0 - left + (lines - 1)', '0 - left + lines'),
    ('the register of the line left', 0, '\t\tb2l_jit_set(state, a, address + (lines - 1) * B2L_JIT_LINE);\n', ''),
    ('no end to what one trap does', 0, 'MIN(loop ? left : 1, LINES_AT_ONCE)', '(loop ? left : 1)'),
    ('a line beyond EL0', 0, 'if (start >= vm_map_max(map)) {', 'if (0) {'),
    ('a range beyond EL0', 0, 'MIN(MIN(loop ? left : 1, LINES_AT_ONCE), (vm_map_max(map) - start) / B2L_JIT_LINE)', 'MIN(loop ? left : 1, LINES_AT_ONCE)'),
    ('the tag taken for an address', 0, ' & UINT64_C(0x00ffffffffffffff)', ''),
    ('memory out of reach passed over', 0, 'if (good != end || b2l_jit_sync(start, end)) {', 'if (b2l_jit_sync(start, good) && good != end) {'),
    ('the place of the fault not said', 0, '\t\t\t\t*fault = address + done * B2L_JIT_LINE;\n', ''),
    ('x30 forgotten', 0, "r == 30 ? get_saved_state_lr(state) : 0", '0'),
    ('any cache instruction taken for ic ivau', 0, 'if (op != B2L_CACHE_IC_IVAU) {', 'if (0) {'),
    ('a read taken for a cache instruction', 1, '(iss & 1) || ', ''),
    ('another group taken for the caches', 1, ' || (iss >> 10 & 15) != 7', ''),
    ('a barrier taken for the loop\'s countdown', 1, '\t    after[2] != (0x54000001u | 4u << 5) ||', '\t    after[2] == 0 ||'),
    ('a loop which counts by two taken for iOS\'s', 1, 'after[6] != (0xb1000000u | 1u << 10 | n << 5 | n)', '(after[6] & 0xff0003ffu) != (0xb1000000u | n << 5 | n)'),
    ('a loop of other lines taken for iOS\'s', 1, 'after[0] != (0x91000000u | B2L_JIT_LINE << 10 | a << 5 | a)', '(after[0] & 0xff0003ffu) != (0x91000000u | a << 5 | a)'),
    ('a loop which goes back elsewhere taken for iOS\'s', 1, 'after[7] != (0x54000001u | (0x7ffffu & (uint32_t)-8) << 5)', '(after[7] & 0xff00001fu) != 0x54000001u'),
    ('no-operations written over no-operations', 1, '\tif ((word & 0xfffff01fu) == B2L_JIT_NOP) {\n\t\treturn false;\n\t}\n', ''),
    ('a branch too long', 1, 'far < -(INT64_C(1) << 27) || far >= INT64_C(1) << 27', '0'),
    ('w31\'s conversion', 1, ' || d == 31', ''),
]


def build(work, name, service=SERVICE, code=CODE):
    folder = work / name
    folder.mkdir()
    (folder / 'b2l_jit.c').write_text(service, encoding='utf-8')
    (folder / 'b2l_jit_code.h').write_text(code, encoding='utf-8')
    for f in ('b2l_jit.h', 'b2l_fjcvtzs.h'):
        (folder / f).write_bytes((ARM / f).read_bytes())
    exe = folder / 'service'
    r = subprocess.run(['cc', *FLAGS, '-I', str(folder), '-I', str(ROOT / 'common/cache'), '-o', str(exe), str(TESTS / 'service_test.c'),
                        *PLAIN], capture_output=True, text=True)
    assert r.returncode == 0, (name, r.stderr[-1500:])
    return exe


def passes(exe):
    try:
        r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
    except subprocess.TimeoutExpired:
        return False, 'it does not end'
    return r.returncode == 0 and r.stdout.strip() == 'PASS', r.stdout[-300:] + r.stderr[-600:]


def broken(job):
    work, i, (what, header, old, new) = job
    service, code = SERVICE, CODE
    if old is None:                                     # translated only once the cores may already have fetched it
        old = '\tif ((b2l_jit_parts & PART_PLAIN) && b2l_arm64e_current_task()) {\n'
        new = '\t(void)b2l_jit_sync(start, end);\n' + old
        late = 'b2l_jit_sync(start, end)) {\n\t\t/* the instruction'
        assert service.count(old) == 1 and service.count(late) == 1
        service = service.replace(late, '0) {\n\t\t/* the instruction').replace(old, new)
    elif header:
        assert code.count(old) == 1, (what, code.count(old))
        code = code.replace(old, new)
    else:
        assert service.count(old) == 1, (what, service.count(old))
        service = service.replace(old, new)
    try:
        exe = build(work, f'm{i}', service, code)
    except (AssertionError, subprocess.CalledProcessError) as e:
        raise AssertionError((what, str(e)[-900:])) from e
    return what, passes(exe)[0]


def conversion_words(work):
    spec = importlib.util.spec_from_file_location('fix_jcvt', ROOT / 'scripts/fix-jcvt.py')
    fix = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(fix)
    (work / 'words.c').write_text('''
#include <stdio.h>
#include "b2l_jit_code.h"
int main(void) {
	for (uint32_t d = 0; d < 32; d++) for (uint32_t n = 0; n < 32; n++) {
		uint32_t out[B2L_JIT_CONVERSION_WORDS];
		const uint64_t at = 0x900000060ull + d * 96, back = 0x904000004ull + n * 4;
		if (!b2l_jit_conversion(0x1e7e0000u | n << 5 | d, at, back, out)) { printf("= none "); continue; }
		printf("= ");
		for (unsigned i = 0; i < B2L_JIT_CONVERSION_WORDS; i++) printf("%x ", (unsigned)out[i]);
	}
	return 0;
}
''')
    r = subprocess.run(['cc', *FLAGS, '-I', str(ARM), '-o', str(work / 'words'), str(work / 'words.c'), *PLAIN],
                       capture_output=True, text=True)
    assert r.returncode == 0, r.stderr[-1500:]
    said = subprocess.run([str(work / 'words')], capture_output=True, text=True, check=True).stdout.split('=')[1:]
    assert len(said) == 1024, len(said)
    for i, words in enumerate(said):
        d, n = i // 32, i % 32
        if d == 31:
            assert words.split() == ['none']
        else:
            assert [int(w, 16) for w in words.split()] == fix.stub(d, n, 0x900000060 + d * 96, 0x904000004 + n * 4), (d, n)
    assert (fix.WORDS, fix.MASK, fix.FJCVTZS) == (23, 0xFFFFFC00, 0x1E7E0000)


def routines(work):
    """The two routines, with stand-ins for the macros of machine_routines_asm.s; their cache instructions in their order."""
    text = '\n'.join(l[1:] for l in PATCH[PATCH.index('+++ b/osfmk/arm64/machine_routines_asm.s'):].split('\n--- ')[0].split('\n')[1:] if l.startswith('+'))
    assert text.count('COPYIO_RECOVER_RANGE 3f\n') == 2 and text.count('POP_FRAME') == 2 and text.count('PUSH_FRAME') == 2
    text = re.sub(r'\bEXT\((\w+)\)', r'_\1', text)
    text = re.sub(r'\bLEXT\((\w+)\)', r'_\1:', text)
    text = re.sub(r'^#.*$', '', text, flags=re.M)
    macros = ('.macro COPYIO_STACK_PROLOG\n0:\n.endmacro\n.macro PUSH_FRAME\nstp fp, lr, [sp, #-16]!\nmov fp, sp\n.endmacro\n'
              '.macro POP_FRAME\nmov sp, fp\nldp fp, lr, [sp], #16\n.endmacro\n.macro ARM64_STACK_EPILOG name\nret\n.endmacro\n'
              '.macro COPYIO_RECOVER_RANGE end_addr\n.align 3\n.pushsection __TEXT, __copyio_vectors, regular\n'
              '.quad Lcre_start_\\@ - _table\n.quad \\end_addr - _table\n.popsection\nLcre_start_\\@:\n.endmacro\n'
              '.pushsection __TEXT, __copyio_vectors, regular\n_table:\n.popsection\n')
    (work / 'r.s').write_text(macros + text)
    clang = os.environ.get('CLANG_ARM', 'clang')
    r = subprocess.run([clang, '-target', 'arm64-apple-macos12', '-c', '-o', str(work / 'r.o'), str(work / 'r.s')], capture_output=True, text=True)
    assert r.returncode == 0, r.stderr[-800:]
    data = (work / 'r.o').read_bytes()
    want = [0xD50B7B28, 0x8B020108, 0xEB01011F, None, 0xD5033B9F, 0xAA0003E8, 0xD50B7528, 0x8B030108, 0xEB01011F, None, 0xD5033B9F, 0xD5033FDF, 0xD2800000]
    for at in range(0, len(data) - 4 * len(want), 4):
        got = struct.unpack_from(f'<{len(want)}I', data, at)
        if all(w is None or w == g for w, g in zip(want, got)):
            assert got[3] == got[9] == 0x54FFFFA3       # b.lo to the instruction of the cache
            break
    else:
        raise AssertionError('the order is not: data lines, barrier, instruction lines, barriers')
    for w in (0xD50B7E20, 0xD50B7B20, 0xD50B7A20):      # civac, cvau, cvac of x0
        assert struct.pack('<I', w) in data
    return r


def patch_text():
    prepare = (ROOT / 'scripts/prepare-xnu.sh').read_text(encoding='utf-8')
    assert prepare.index('0105-b2l-apfs-root.patch') < prepare.index('0106-b2l-webkit-jit.patch')
    parts = {p.split('\n', 1)[0]: p for p in PATCH.split('--- a/')[1:]}
    new = {name: '\n'.join(l[1:] for l in p.split('\n') if l.startswith('+') and not l.startswith('+++')) for name, p in parts.items()}
    assert new['osfmk/arm/arm_init.c'].count('b2l_jit_cpu_init();') == 3, 'the first processor, the others, and each back from off'
    mmap = new['bsd/kern/kern_mman.c']
    assert mmap.index('if (!b2l_jit_webkit())') < mmap.index('user_size += b2l_room') < mmap.index('mach_vm_protect(')
    assert 'b2l_room, TRUE, VM_PROT_READ | VM_PROT_EXECUTE' in mmap, 'the room is never written from EL0'
    assert mmap.index('b2l_jit_room_made(user_addr, b2l_room)') < mmap.index('user_addr += b2l_room')
    trap = new['osfmk/arm64/sleh.c']
    assert trap.index('case B2L_JIT_SERVED:\n\t\treturn;') < trap.index('exception_triage(EXC_BAD_ACCESS')
    assert '\n-__attribute__((noreturn))\n static void\n handle_msr_trap(' in parts['osfmk/arm64/sleh.c'], 'it comes back now (build 151)'
    assert 'osfmk/arm64/b2l_jit.c optional b2l' in new['osfmk/conf/files']
    assert 'b2l_jit.o_CFLAGS_ADD += -mgeneral-regs-only' in new['osfmk/conf/Makefile.template'], 'the registers of numbers are the user\'s'
    assert 'python3 tests/test_webkit_jit.py' in (ROOT / 'scripts/ci/host-tests.sh').read_text(encoding='utf-8')
    # the enumeration the assembler routine counts on
    assert 'enum b2l_cache_op { B2L_CACHE_NONE, B2L_CACHE_IC_IVAU, B2L_CACHE_DC_CVAU, B2L_CACHE_DC_CVAC, B2L_CACHE_DC_CIVAC };' in CODE


def main():
    patch_text()
    with tempfile.TemporaryDirectory() as work:
        work = pathlib.Path(work)
        ok, said = passes(build(work, 'good'))
        assert ok, said
        conversion_words(work)
        have = platform.system() == 'Darwin' or 'CLANG_ARM' in os.environ
        if have:
            routines(work)
        with concurrent.futures.ThreadPoolExecutor(3) as pool:
            missed = [what for what, fine in pool.map(broken, [(work, i, m) for i, m in enumerate(MUTANTS)]) if fine]
        assert not missed, f'not noticed: {missed}'
    print(f'WebKit\'s JIT: the service, 992 conversions{", the two routines" if have else ""} and {len(MUTANTS)} broken variants caught: PASS')


if __name__ == '__main__':
    main()
