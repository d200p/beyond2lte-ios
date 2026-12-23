#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""pexpert/arm64/b2l_ram.h: the pmap's questions about a page, answered from the last range down.

The answers are compared with b2l_ram_ranges.h's plain walk for every page of the phone's fourteen ranges (boot 150's
list), both sides of every edge and the holes; then the looks each answer costs are counted on the ranges themselves.
"""
import os, pathlib, shutil, subprocess, tempfile

root = pathlib.Path(__file__).resolve().parents[1]
header = (root / 'xnu-overlay/pexpert/pexpert/arm64/b2l_ram.h').read_text(encoding='utf-8')
code = header[header.index('static inline int b2l_managed_pa('):header.rindex('#endif')]
assert '#include <pexpert/arm64/b2l_ram_ranges.h>' in header
assert 'b2l_ram_contains_range(' not in code and 'b2l_ram_pai(' not in code and 'b2l_ram_pa(' not in code      # the plain walks
body = r'''
#include <assert.h>
#include <pexpert/arm64/b2l_ram_ranges.h>
static struct b2l_ram_range real[B2L_RAM_MAX_RANGES] = {
    { 0x80004000, 0x6ffc000 }, { 0x87200000, 0xa000000 }, { 0x91204000, 0x4dfc000 }, { 0xb4800000, 0x6300000 },
    { 0xc0080000, 0x8f80000 }, { 0xcb400000, 0x914000 }, { 0xcbe18000, 0x1a80000 }, { 0xcd8a8000, 0x8000 },
    { 0xcf050000, 0xfb0000 }, { 0xd1600000, 0xea00000 }, { 0xe1900000, 0x9a08000 }, { 0xed210000, 0x2dec000 },
    { 0x88ad00000, 0x75300000 }, { 0x900000000, 0xfb800000 },
};
static unsigned b2l_owned_ram_count, looks;
static unsigned long long b2l_owned_ram_bytes;
static struct b2l_ram_range *looked(void) { looks++; return real; }
#define b2l_owned_ram (looked())
@CODE@
static void same(unsigned long long pa)
{
    const unsigned n = b2l_owned_ram_count;
    assert(b2l_managed_pa(pa) == b2l_ram_contains_range(real, n, pa, 1));
    assert(b2l_managed_index(pa) == b2l_ram_pai(real, n, pa));
}
int main(void)
{
    /* before the list is read, nothing is ours */
    assert(!b2l_managed_pa(0x900000000) && b2l_managed_index(0x900000000) == ~0u && b2l_managed_pa_for_index(0) == 0);
    b2l_owned_ram_count = 14;
    b2l_owned_ram_bytes = b2l_ram_bytes(real, 14);
    assert(b2l_ram_validate(real, 14, 0x900000000, 0xfb800000) == 0);
    const unsigned pages = (unsigned)(b2l_owned_ram_bytes / B2L_RAM_PAGE);
    unsigned long long cost = 0;
    for (unsigned i = 0; i < pages; i++) {
        const unsigned long long pa = b2l_ram_pa(real, 14, i);
        assert(b2l_managed_pa_for_index(i) == pa);
        looks = 0;
        assert(b2l_managed_pa(pa) == 1);
        cost += looks;
        assert(b2l_managed_index(pa) == i && b2l_managed_index(pa + 16383) == i);
    }
    assert(b2l_managed_pa_for_index(pages) == 0 && b2l_managed_pa_for_index(~0u) == 0);
    for (unsigned i = 0; i < 14; i++) {
        const unsigned long long a = real[i].base, b = a + real[i].size;
        const unsigned long long at[] = { a - 1, a, a + 1, b - 1, b, b + 1, a - B2L_RAM_PAGE, b + B2L_RAM_PAGE, a / 2 + b / 2 };
        for (unsigned k = 0; k < sizeof(at) / sizeof(at[0]); k++) same(at[k]);
    }
    for (unsigned long long pa = 0; pa < 0xb00000000ull; pa += 0x1fc123) same(pa);
    same(~0ull); same(~0ull - 1);
    looks = 0;
    assert(!b2l_managed_pa(0x1a240000) && looks == 1);              /* a device's register: one look */
    assert(cost < 6ull * pages);                                    /* six at most on average, and forty from the other end */
    return 0;
}
'''.replace('@CODE@', code)
with tempfile.TemporaryDirectory(prefix='b2l-ram-') as td:
    p = pathlib.Path(td)
    (p / 't.c').write_text(body)
    cc = os.environ.get('CC') or shutil.which('clang') or 'clang'
    subprocess.run([*cc.split(), '-std=gnu11', '-O1', '-Wall', '-Wextra', '-Werror', '-I', str(root / 'xnu-overlay/pexpert'), str(p / 't.c'), '-o', str(p / 't')], check=True)
    subprocess.run([str(p / 't')], check=True)
print('the ranges of memory looked at from the last PASS')
