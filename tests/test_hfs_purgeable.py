#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Compile the APFS purgeable fsctls scripts/stage-hfs.py puts in hfs_vnop_ioctl.

Without arguments the code goes into a small stand-in of hfs_readwrite.c; with
an XNU tree, the staged file's own helper and cases are used.
"""
import importlib.util
import pathlib
import re
import subprocess
import sys
import tempfile

ROOT = pathlib.Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location('stage', ROOT / 'scripts/stage-hfs.py')
stage = importlib.util.module_from_spec(spec)
spec.loader.exec_module(stage)

PLAIN = """#include <sys/fsctl.h>

/*
 * before
 */
int
before(void) { return 0; }

/*
 * vnop_ioctl
 */
int
hfs_vnop_ioctl( struct vnop_ioctl_args *ap)
{
\tswitch (ap->a_command) {
\tcase FIOPINSWAP:
\t\treturn 7;

\tcase FSIOC_CAS_BSDFLAGS:
\t\treturn 9;

\tdefault:
\t\treturn (ENOTTY);
\t}
}
"""
if len(sys.argv) > 1:
    text = (pathlib.Path(sys.argv[1]) / 'bsd/b2l_hfs/upstream/core/hfs_readwrite.c').read_text()
else:
    text = stage.accept_purgeable(PLAIN)
    assert text.index('hfs_b2l_purgeable_noop(void)') < text.index('/*\n * vnop_ioctl')
assert text.count('#include <pexpert/pexpert.h>') == 1
helper = re.search(r"#if defined\(ARM64_BOARD_CONFIG_B2L\)\n/\* APFS's fsctls.*?\n#endif\n", text, re.S).group(0)
case = re.search(r'#if defined\(ARM64_BOARD_CONFIG_B2L\)\n\tcase HFS_B2L_APFS_DIR_COUNTED:.*?\n#endif\n', text, re.S).group(0)

PROGRAM = r"""
#include <assert.h>
#include <errno.h>
#include <stddef.h>
#ifndef ENOTTY
#define ENOTTY 25
#endif
static int argument = -1;
static int PE_parse_boot_argn(const char *name, void *out, size_t size)
{ (void)name; if (argument < 0) return 0; assert(size == sizeof(int)); *(int *)out = argument; return 1; }
""" + helper + r"""
/* a_command is a u_long in XNU, 64 bits there */
static int answer(unsigned long long command)
{
	switch (command) {
	case 1: return 7;
""" + case + r"""
	default: return ENOTTY;
	}
}
int main(int argc, char **argv)
{
	static const unsigned long long taken[] = { 0x40184a03ull, 0xc0084a44ull, 0x40304a6dull, 0xc0304a6full, 0xc1104a71ull };
	(void)argv;
	if (argc > 1) argument = 0;
	for (int i = 0; i < 5; i++) assert(answer(taken[i]) == (argc > 1 ? ENOTTY : 0));
	assert(answer(1) == 7 && answer(0xc0084a43ull) == ENOTTY && answer(0xffffffffc0084a44ull) == ENOTTY);
	return 0;
}
"""
with tempfile.TemporaryDirectory(prefix='b2l-hfs-purgeable-') as td:
    p = pathlib.Path(td)
    (p / 'test.c').write_text(PROGRAM)
    subprocess.run(['clang', '-std=c11', '-Wall', '-Wextra', '-Werror', '-DARM64_BOARD_CONFIG_B2L',
                    str(p / 'test.c'), '-o', str(p / 'test')], check=True)
    subprocess.run([str(p / 'test')], check=True)
    subprocess.run([str(p / 'test'), 'off'], check=True)
print('APFS purgeable fsctls on HFS: five taken, the rest ENOTTY, b2l_hfs_purgeable_noop=0 refuses all: passed')
