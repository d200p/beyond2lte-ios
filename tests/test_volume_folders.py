#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 180: the folders on which an iPhone has volumes (apfs_rw.c, b2l_folder_for_volume(); patches/0120). Settings' "iPhone Storage" adds up what
"/" and those volumes take; each folder answered with all of the volume around it, and iOS was 121 GB large. Here the four answers, as the kernel
makes them, give the system volume's own size; anything else in those volumes answers as ever. Then the function broken in each way that matters."""
import pathlib, subprocess, tempfile
ROOT = pathlib.Path(__file__).resolve().parents[1]
APFS = (ROOT / 'xnu-overlay/bsd/miscfs/apfs/apfs_rw.c').read_text(encoding='utf-8')
MINE = APFS[APFS.index('bool b2l_folder_for_volume(vnode_t vp);'):]
PATCH = (ROOT / 'patches/0120-b2l-volume-folders.patch').read_text(encoding='utf-8')
ADDED = [l[1:] for l in PATCH.splitlines() if l.startswith('+') and not l.startswith('+++')]
ASKS = next(l for l in ADDED if 'folder = (alp->volattr' in l)
SETS = '\n'.join(ADDED[ADDED.index('\t\tif (folder) {'):][:3])
assert 'patches/0120-b2l-volume-folders.patch"' in (ROOT / 'scripts/prepare-xnu.sh').read_text(encoding='utf-8')
# what a volume takes is its own count of blocks, not all that is not free in its container
GET = APFS[APFS.index('\napfs_rw_vfs_getattr('):]
assert 'used = vsb->apfs_fs_alloc_count;' in GET and 'VFSATTR_RETURN(fsap, f_bused, MIN(used, rm->rm_w.block_count));' in GET
SRC = r"""
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define NEED(x) do { if (!(x)) { printf("%d: %s\n", __LINE__, #x); exit(1); } } while (0)
struct node { const char *path; bool dir, root; uint64_t volume; }; typedef const struct node *vnode_t;
#define NULLVP ((vnode_t)0)
static int walks; static bool vnode_isdir(vnode_t v) { return v->dir; } static bool vnode_isvroot(vnode_t v) { return v->root; }
static int vn_getpath(vnode_t v, char *to, int *size) { const int n = (int)strlen(v->path) + 1; walks++; if (n > *size) return 28; memcpy(to, v->path, (size_t)n); *size = n; return 0; }
#define ATTR_VOL_SIZE 4u
#define ATTR_VOL_SPACEUSED 0x00800000u
#include "mine.h"
struct attrlist { uint32_t volattr; }; struct vfs_attr { uint64_t f_bused; };
#define VFSATTR_RETURN(v, a, x) ((v)->a = (x))
static uint64_t takes(vnode_t vp, uint32_t asked)
{
	const struct attrlist list = { asked }, *alp = &list; struct vfs_attr vs = { vp->volume }; bool folder = false;
@ASKS@
@SETS@
	return vs.f_bused;
}
int main(void)
{
	enum { SYSTEM = 6091803, DATA = 10848005 };
	static const struct node four[] = { { "/", true, true, SYSTEM }, { "/private/preboot", true, false, SYSTEM }, { "/private/var/hardware", true, false, DATA }, { "/private/xarts", true, false, SYSTEM } };
	uint64_t sum = 0;
	for (int i = 0; i < 4; i++) sum += takes(&four[i], ATTR_VOL_SIZE | ATTR_VOL_SPACEUSED);
	NEED(sum == SYSTEM);
	static const struct node others[] = { { "/private/var", true, true, DATA }, { "/private/var/mobile", true, false, DATA }, { "/private/preboot2", true, false, SYSTEM }, { "/private/preboo", true, false, SYSTEM },
		{ "/private/var/hardware/Pearl", true, false, DATA }, { "/private/xarts", false, false, SYSTEM }, { "/private/var/mobile/Library/a much longer one than any of the three", true, false, DATA },
		/* as a volume of its own it answers for itself */ { "/private/preboot", true, true, 77 } };
	for (unsigned i = 0; i < sizeof(others) / sizeof(others[0]); i++) NEED(takes(&others[i], ATTR_VOL_SPACEUSED) == others[i].volume);
	/* who asks for something else pays nothing */
	walks = 0; NEED(takes(&four[1], ATTR_VOL_SIZE) == SYSTEM && walks == 0); NEED(!b2l_folder_for_volume(NULLVP));
	puts("what iOS takes: the system volume, once"); return 0;
}
""".replace('@ASKS@', ASKS).replace('@SETS@', SETS)


def run(mine, src=SRC):
    with tempfile.TemporaryDirectory() as d:
        d = pathlib.Path(d)
        (d / 'mine.h').write_text(mine, encoding='utf-8')
        (d / 't.c').write_text(src, encoding='utf-8')
        subprocess.run(['cc', '-std=c11', '-Wall', '-Wno-unused-function', '-I', str(d), str(d / 't.c'), '-o', str(d / 't')], check=True)
        r = subprocess.run([str(d / 't')], capture_output=True, text=True, errors='replace', timeout=20)
        return r.returncode == 0 and 'once' in r.stdout, r.stdout


good, said = run(MINE)
assert good, said
print(said.strip())
for old, new in [('"/private/xarts", ', ''), ('!vnode_isdir(vp) || ', ''), ('vp == NULLVP || ', ''), (' == 0) {\n\t\t\treturn true;', ' >= 0) {\n\t\t\treturn true;'),
                 ('strncmp(path, places[i], sizeof(path))', 'strncmp(path, places[i], strlen(places[i]))')]:
    assert MINE.count(old) == 1, old
    assert not run(MINE.replace(old, new))[0], 'not noticed: ' + old
for old in ['!vnode_isvroot(vp) && ', '(alp->volattr & ATTR_VOL_SPACEUSED) != 0 && ']:
    assert ASKS.count(old) == 1, old
    assert not run(MINE, SRC.replace(ASKS, ASKS.replace(old, '')))[0], 'not noticed: ' + old
print('broken in each way that matters: noticed')
