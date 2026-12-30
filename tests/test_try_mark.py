#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""The mark of a try on the disk (bsd/dev/b2l_try.c), whole, over a made-up file: what this kernel left, what another one did
(round 171), and what is neither. And that the disk's rest, tried by the build before, still goes through this build's own mark."""
from pathlib import Path
import subprocess, tempfile
ROOT = Path(__file__).resolve().parents[1]
DEV = ROOT / "xnu-overlay/bsd/dev"
source = "\n".join(l for l in (DEV / "b2l_try.c").read_text(encoding="utf-8").splitlines() if not l.startswith("#include <"))
SRC = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#define ARM64_BOARD_CONFIG_B2L 1
typedef void *vfs_context_t, *kauth_cred_t, *proc_t; typedef int *vnode_t;
#define NULLVP NULL
enum { FREAD = 1, FWRITE = 2, O_CREAT = 0x200, VNODE_LOOKUP_NOFOLLOW = 1, UIO_READ = 0, UIO_WRITE = 1, UIO_SYSSPACE = 2, IO_SYNC = 4, F_FULLFSYNC = 51 };
static const char *version = "build A";
static char file[64]; static int bytes = -1, node, opened, flushed, full;
static vfs_context_t vfs_context_kernel(void) { return &node; }
static kauth_cred_t vfs_context_ucred(vfs_context_t c) { return c; }
static proc_t vfs_context_proc(vfs_context_t c) { return c; }
static int vnode_open(const char *p, int mode, int m, int f, vnode_t *vp, vfs_context_t c)
{ (void)m; (void)f; (void)c; assert(!strcmp(p, "/mark")); if (bytes < 0) { if (!(mode & O_CREAT)) return 2; bytes = 0; } *vp = &node; opened++; return 0; }
static int vnode_isreg(vnode_t v) { assert(v == &node); return 1; }
static int vnode_close(vnode_t v, int f, vfs_context_t c) { (void)v; (void)f; (void)c; opened--; return 0; }
static int vn_rdwr(int rw, vnode_t v, char *b, int n, long at, int seg, int fl, kauth_cred_t cr, int *resid, proc_t p)
{
	(void)v; (void)at; (void)seg; (void)fl; (void)cr; (void)p;
	if (rw == UIO_WRITE) { if (full) return 28; memcpy(file, b, (size_t)n); bytes = n; *resid = 0; return 0; }
	const int got = bytes < n ? bytes : n; memcpy(b, file, (size_t)got); *resid = n - got; return 0;
}
static int VNOP_IOCTL(vnode_t v, int cmd, void *a, int b, vfs_context_t c) { (void)v; (void)a; (void)b; (void)c; flushed += cmd == F_FULLFSYNC; return 0; }
extern void b2l_sha256(const void *, size_t, uint8_t[32]);
void b2l_sha256(const void *p, size_t n, uint8_t out[32]) { memset(out, 0, 32); for (size_t i = 0; i < n; i++) out[i % 32] = (uint8_t)(out[i % 32] * 31 + ((const uint8_t *)p)[i]); }
WHOLE
int main(void)
{
	assert(!b2l_try_done("/mark") && !b2l_try_known("/mark"));
	assert(b2l_try_begin("/mark") && file[0] == 'S' && bytes == 19 && flushed == 1 && !b2l_try_done("/mark") && !b2l_try_known("/mark"));
	assert(b2l_try_begin("/mark") && file[0] == 'T' && !b2l_try_begin("/mark") && !b2l_try_known("/mark"));  /* twice, and it stops */
	b2l_try_end("/mark");
	assert(b2l_try_done("/mark") && b2l_try_known("/mark"));
	/* round 175: a try whose answer was no is not begun again by this kernel, nor taken for one that went well by any */
	b2l_try_refuse("/mark");
	assert(file[0] == 'N' && !b2l_try_done("/mark") && !b2l_try_known("/mark") && !b2l_try_begin("/mark") && file[0] == 'N');
	version = "build AA"; assert(b2l_try_begin("/mark") && file[0] == 'S'); version = "build A";
	b2l_try_end("/mark");
	/* another build: known, not done, and its own two tries are ahead of it */
	version = "build B";
	assert(!b2l_try_done("/mark") && b2l_try_known("/mark"));
	assert(b2l_try_begin("/mark") && file[0] == 'S' && !b2l_try_known("/mark"));    /* (should it stop here, the next start waits for the dark) */
	b2l_try_end("/mark");
	assert(b2l_try_done("/mark") && b2l_try_known("/mark"));
	/* anything else in the file is nothing */
	static const char *const others[] = { "D", "D 0123456789abcdeg\n", "D-0123456789abcdef\n", "D 0123456789abcdef ", "D 0123456789ABCDEF\n" };
	for (unsigned i = 0; i < 5; i++) { bytes = (int)strlen(others[i]); memcpy(file, others[i], (size_t)bytes); assert(!b2l_try_known("/mark") && !b2l_try_done("/mark")); }
	full = 1; assert(!b2l_try_begin("/mark"));      /* a mark that cannot be kept */
	assert(opened == 0);
	puts("the mark of a try: ok");
	return 0;
}
'''
with tempfile.TemporaryDirectory() as d:
    c, exe = Path(d) / "t.c", Path(d) / "t"
    c.write_text(SRC.replace("WHOLE", source), encoding="utf-8")
    subprocess.run(["clang", "-std=c11", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", "-fsanitize=address,undefined", "-I", str(DEV), str(c), "-o", str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
battery = (ROOT / "xnu-overlay/iokit/Kernel/arm/B2LBattery.cpp").read_text(encoding="utf-8")
assert battery.count("b2l_try_known(darkOf[i].mark)") == 1 and "i == B2L_DARK_DISK && b2l_try_known(" in battery
assert "m == B2L_DARK_DISK && b2l_try_begin(B2L_DISK_MARK_PATH)" in battery
panel = battery[battery.index("m == B2L_DARK_PANEL && b2l_try_begin("):]
panel = panel[:panel.index("} else if (m == ")]
assert panel.index("if (now == 0) {") < panel.index("b2l_try_refuse(B2L_PANEL_MARK_PATH);") < panel.index("b2l_try_end(B2L_PANEL_MARK_PATH);")
print("the disk's rest after a new build: tried with this build's own mark PASS")
