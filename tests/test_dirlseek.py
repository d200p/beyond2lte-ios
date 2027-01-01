#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 180, patches/0121: a folder read a page at a time, each page going on after the last name of the one before (F_DIRLSEEK), as Files'
providers and Spotlight do. The patch's own lines, in a model of the two places the kernel keeps: the one of filesystems that list for
getattrlistbulk() themselves, and the buffer out of which it lists for the others. Every entry once, and an end. Then without the lines."""
import pathlib, subprocess, tempfile
ROOT = pathlib.Path(__file__).resolve().parents[1]
PATCH = (ROOT / 'patches/0121-b2l-dirlseek.patch').read_text(encoding='utf-8')
LINES = [l[1:] for l in PATCH.splitlines() if l.startswith('+') and not l.startswith('+++')]
RESET = [l for l in LINES if l.rstrip().endswith(';')]
assert len(RESET) == 5 and LINES[0].startswith('#if defined(ARM64_BOARD_CONFIG_B2L)') and LINES[-1] == '#endif'
assert ' \t\t\tfvdata->fv_eofflag = 0;' in PATCH.splitlines()          # right after Apple's own
assert 'patches/0121-b2l-dirlseek.patch"' in (ROOT / 'scripts/prepare-xnu.sh').read_text(encoding='utf-8')
SRC = r"""
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define NEED(x) do { if (!(x)) { printf("%d: %s\n", __LINE__, #x); exit(1); } } while (0)
typedef int64_t off_t_;
struct fd_vn_data { off_t_ fv_offset; int *fv_buf; size_t fv_bufsiz, fv_bufdone, fv_bufallocsiz; off_t_ fv_soff, fv_eoff; int fv_eofflag; };
static int held; static void give(int **p) { if (*p != NULL) { free(*p); held--; } *p = NULL; }
#define kfree_data(elem, size) ((void)(size), give(&(elem)))
enum { BASE = 16 };                     /* the place of entry N is BASE + N, as of the one after entry N - 1 */
static int entries, listed;             /* how many there are; how often the filesystem was asked */
struct fd { off_t_ fg_offset; struct fd_vn_data v; };

static void refill(struct fd_vn_data *fv, int room)     /* what the filesystem lists from a place on */
{
	int n = fv->fv_eoff < BASE ? 0 : (int)(fv->fv_eoff - BASE), got = 0;
	listed++;
	if (fv->fv_buf == NULL) { fv->fv_buf = malloc((size_t)room * sizeof(int)); held++; fv->fv_bufallocsiz = (size_t)room; fv->fv_bufdone = 0; }
	while (got < room && n < entries) fv->fv_buf[got++] = n++;
	if (got == 0) { fv->fv_eofflag = 1; give(&fv->fv_buf); return; }
	fv->fv_soff = fv->fv_eoff; fv->fv_eoff = BASE + n; fv->fv_bufsiz = (size_t)got; fv->fv_bufdone = 0;
}

/* a call of getattrlistbulk() with room for so many, for a filesystem that does not do it itself */
static int bulk(struct fd *f, int *to, int most, int room)
{
	struct fd_vn_data *fv = &f->v; int n = 0;
	if (f->fg_offset == 0) { give(&fv->fv_buf); fv->fv_bufsiz = fv->fv_bufdone = 0; fv->fv_offset = fv->fv_soff = fv->fv_eoff = 0; fv->fv_eofflag = 0; }
	while (n < most) {
		if (fv->fv_bufsiz == 0) { if (fv->fv_eofflag) break; refill(fv, room); if (fv->fv_eofflag) break; }
		to[n++] = fv->fv_buf[fv->fv_bufdone++];
		if (fv->fv_bufdone == fv->fv_bufsiz) fv->fv_bufdone = fv->fv_bufsiz = 0;
	}
	if (n != 0) f->fg_offset = fv->fv_offset = fv->fv_eoff;
	return n;
}

static void go_on_after(struct fd *f, int entry)
{
	struct { off_t_ offset; } fsioc_args = { BASE + entry + 1 }; struct fd_vn_data *fvdata = &f->v;
	f->fg_offset = fsioc_args.offset;
	fvdata->fv_offset = fsioc_args.offset;
	fvdata->fv_eofflag = 0;
@RESET@
}

/* All of the folder in pages; each on a descriptor of its own, or all on one that somebody read further on in between */
static void pages(int page, int room, bool anew, int further)
{
	struct fd f = { 0 }; int last = -1, seen = 0, got[64], n;
	for (int turn = 0;; turn++) {
		NEED(turn <= entries + 1);      /* or it never ends */
		if (anew) { give(&f.v.fv_buf); memset(&f, 0, sizeof(f)); }
		if (last >= 0) go_on_after(&f, last);
		if ((n = bulk(&f, got, page, room)) == 0) break;
		for (int i = 0; i < n; i++) NEED(got[i] == seen++);
		last = got[n - 1];
		if (!anew && further) (void)bulk(&f, got, further, room);
	}
	NEED(seen == entries);
	give(&f.v.fv_buf); NEED(held == 0);
}

int main(void)
{
	for (entries = 0; entries < 20; entries++)
		for (int page = 1; page < 9; page++)
			for (int room = 1; room < 9; room += 3) { pages(page, room, true, 0); for (int further = 0; further < 4; further++) pages(page, room, false, further); }
	/* "On My iPhone": two names in one page, and the next page is the end */
	entries = 2; listed = 0; pages(64, 64, true, 0); NEED(listed == 3);
	puts("every entry once, and an end"); return 0;
}
"""


def run(reset):
    with tempfile.TemporaryDirectory() as d:
        d = pathlib.Path(d)
        (d / 't.c').write_text(SRC.replace('@RESET@', '\n'.join(reset)), encoding='utf-8')
        subprocess.run(['cc', '-std=c11', '-Wall', str(d / 't.c'), '-o', str(d / 't')], check=True)
        r = subprocess.run([str(d / 't')], capture_output=True, text=True, errors='replace', timeout=30)
        return r.returncode == 0 and 'an end' in r.stdout, r.stdout


good, said = run(RESET)
assert good, said
print(said.strip())
assert not run([])[0], 'as it was until round 180: not noticed'
needed = [line.strip() for line in RESET if not run([l for l in RESET if l != line])[0]]
assert needed == ['fvdata->fv_bufsiz = 0;', 'fvdata->fv_eoff = fsioc_args.offset;'], needed
# the other three leave things as getattrlistbulk() itself does when a folder begins again: no buffer, nothing done of it, its true start
print('the two that matter, left out: noticed')
