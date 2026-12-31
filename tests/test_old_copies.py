#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 177: our own old libraries on the system volume (bsd/kern/b2l_old_copies.h). Which names are ours, which go, in what order; and
the walk itself over a made-up folder: some a start, none of this build's nor of the last one's, never a mark, never a kind this build has
not written, never one in use. Each rule is broken once, and noticed."""
from pathlib import Path
import re, subprocess, tempfile

ROOT = Path(__file__).resolve().parents[1]
KERN = ROOT / "xnu-overlay/bsd/kern"
HEADER = (KERN / "b2l_old_copies.h").read_text(encoding="utf-8")
SEED = (KERN / "b2l_userspace_seed.h").read_text(encoding="utf-8")

# The kinds are those the generators write into that folder, in the order the seed names them; and it starts after the publications.
made = set()
for name in ("scripts/build-gpu-library.py", "scripts/build-mesa-payload.py"):
    text = (ROOT / name).read_text(encoding="utf-8")
    made |= set(re.findall(r'"/usr/local/lib/b2l-([a-z]+)-\{\w+\}\.dylib"', text))
    assert "hexdigest()[:12]" in text
kinds = re.findall(r'"(\w+)"', HEADER[HEADER.index("b2l_old_kinds[] = {"):HEADER.index("};", HEADER.index("b2l_old_kinds[] = {"))])
assert set(kinds) == made, (kinds, made)
macros = re.search(r"paths\[\]=\{(.*?)\}", SEED).group(1).split(",")
names = {"mesa": "MESA", "gpu": "GPU_UI", "bluetool": "BT_TOOL", "cam": "CAM", "vtenc": "VTENC", "ipa": "IPA", "gnss": "GNSS", "nfc": "NFC"}
assert macros == [f"B2L_{names[k]}_LIBRARY" for k in kinds]
persona = (KERN / "b2l_persona_seed.c").read_text(encoding="utf-8")
assert persona.index("    b2l_userspace_before_init();") < persona.index("    b2l_old_copies_start();")

CODE = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define B2L_OLD_COPIES_RULES_ONLY
#include "b2l_old_copies.h"
/* what the driver's part uses, over a folder in memory */
typedef int vfs_context_t; typedef void *thread_t; typedef int wait_result_t; typedef int vnode_t;
static struct { char name[64]; int file; bool busy; } folder[600]; static unsigned entries;      /* two names may be one file */
static struct { int64_t made; uint64_t bytes; unsigned names; unsigned owner; } files[600]; static unsigned nfiles;
static unsigned waited, asked_most = 48, removed, said_going, said_gone; static uint64_t said_mb; static bool read_only, ended;
#define INT64_MAX_ INT64_MAX
#define hz 100
#define PWAIT 0
#define KERN_SUCCESS 0
#define NULLVP 0
#define Z_WAITOK 0
#define UIO_SYSSPACE 0
#define VNODE_REMOVE_NODELETEBUSY 1
#define CAST_USER_ADDR_T(x) (x)
static int rootvnode = 1;
static int vfs_context_kernel(void) { return 7; }
static int vnode_mount(int v) { return v; }
static bool vfs_isrdonly(int m) { (void)m; return read_only; }
static void *kalloc_data(size_t n, int f) { (void)f; return malloc(n); }
#define kfree_data(p, n) free(p)
static int tsleep(void *c, int p, const char *w, int t) { (void)c; (void)p; (void)w; waited += (unsigned)t / hz; return 0; }
#define PE_parse_boot_argn(n, v, s) (assert(!strcmp(n, "b2l_old_copies")), *(v) = asked_most)
static void *current_thread(void) { return NULL; }
static void thread_terminate(void *t) { (void)t; ended = true; }
static int find(const char *path)
{
	assert(!strncmp(path, "/usr/local/lib/", 15));
	for (unsigned i = 0; i < entries; i++) if (!strcmp(folder[i].name, path + 15)) return (int)i;
	return -1;
}
static unsigned b2l_old_list(struct b2l_old_name *all, vfs_context_t ctx)
{
	unsigned n = 0; assert(ctx == 7);
	for (unsigned i = 0; i < entries; i++) if (b2l_old_parse(folder[i].name, strlen(folder[i].name), &all[n])) n++;
	return n;
}
static int b2l_old_look(const char *path, int64_t *made, uint64_t *bytes, uint64_t *names, vfs_context_t ctx)
{
	const int i = find(path); (void)ctx;
	assert(i >= 0);
	*made = files[folder[i].file].made; *bytes = files[folder[i].file].bytes; *names = files[folder[i].file].names;
	return files[folder[i].file].owner ? 1 : 0;
}
static int unlink1(vfs_context_t ctx, vnode_t from, const char *path, int seg, int flags)
{
	const int i = find(path); (void)ctx; (void)from; (void)seg;
	assert(i >= 0 && flags == VNODE_REMOVE_NODELETEBUSY && waited >= 600);
	if (folder[i].busy) return 16;
	files[folder[i].file].names--; folder[i] = folder[--entries]; removed++;
	return 0;
}
#define printf(f, ...) said(__VA_ARGS__)
static void said(unsigned count, unsigned going, unsigned gone, unsigned long long mb, unsigned refused, unsigned later) { (void)count; assert(gone + refused + later == going); said_going = going; said_gone = gone; said_mb = mb; }
#define b2l_old_list_ b2l_old_list
'''
AFTER = r'''
#undef printf
static void put(const char *kind, const char *tag, int64_t made, uint64_t bytes, bool linked)
{
	for (unsigned k = 0; k < 2; k++) {
		snprintf(folder[entries].name, sizeof(folder[0].name), "%sb2l-%s-%s%s", k ? "" : ".", kind, tag, k ? ".dylib" : "");
		if (k == 0 || !linked) { files[nfiles].made = made; files[nfiles].bytes = bytes; files[nfiles].names = linked ? 2 : 1; nfiles++; }
		folder[entries++].file = (int)nfiles - 1;
	}
}
static void other(const char *name) { files[nfiles].made = 1; files[nfiles].bytes = 1; files[nfiles].names = 1; snprintf(folder[entries].name, 64, "%s", name); folder[entries++].file = (int)nfiles++; }
static bool there(const char *name) { char p[100]; snprintf(p, sizeof(p), "/usr/local/lib/%s", name); return find(p) >= 0; }
static const char *const marks[] = { ".b2l-gpu-rest", ".b2l-gpu-chain", ".b2l-gpu-beside", ".b2l-lens-0", ".b2l-lens-2", ".b2l-camera-1", ".b2l-camera-bus", ".b2l-chip-rest",
	".b2l-system-volume", "b2l-mesa-0123456789ab", "b2l-mesa-0123456789ab.dylib.old", ".b2l-mesa-0123456789ab.dylib", ".b2l-mesa-0123456789a", "b2l-mesa-0123456789abc.dylib",
	"b2l-mesa-0123456789AB.dylib", "b2l-mesa-0123456789ag.dylib", "xb2l-mesa-0123456789ab.dylib", "b2l-kbd-0123456789ab.dylib", "b2l-cam27-0123456789ab.dylib", "libdummy.dylib",
	"b2l-mesa_0123456789ab.dylib", "b2l-mesa-0123456789ab.other", ".b2l-gnss", "b2l-", "." };
#define MARKS (sizeof(marks) / sizeof(marks[0]))
static const char *mine[B2L_OLD_KINDS];
static void phone(bool linked)
{
	char tag[16];
	entries = nfiles = removed = waited = 0; read_only = ended = false; asked_most = 48; memset(folder, 0, sizeof(folder));
	for (unsigned i = 0; i < MARKS; i++) other(marks[i]);
	for (unsigned i = 0; i < 32; i++) { snprintf(tag, sizeof(tag), "%012x", 0xabc000 + i); put("mesa", tag, 1000 + i, 16u << 20, linked); put("gpu", tag, 1000 + i, 1u << 20, linked); }
	for (unsigned i = 0; i < 16; i++) { snprintf(tag, sizeof(tag), "%012x", 0xdef000 + i); put("cam", tag, 2000 + i, 1u << 20, linked); }
	put("ipa", "aaaaaaaaaaaa", 5, 9, linked); put("ipa", "bbbbbbbbbbbb", 6, 9, linked); put("ipa", "cccccccccccc", 7, 9, linked);
	mine[0] = b2l_old_tag_of("/usr/local/lib/b2l-mesa-000000abc01f.dylib"); mine[1] = b2l_old_tag_of("/usr/local/lib/b2l-gpu-000000abc005.dylib");
	mine[2] = NULL; mine[3] = b2l_old_tag_of("/usr/local/lib/b2l-cam-000000def00f.dylib");
	mine[4] = NULL; mine[5] = b2l_old_tag_of("/usr/local/lib/b2l-ipa-dddddddddddd.dylib"); mine[6] = NULL;         /* the last: not written, for whatever reason */
}
int main(void)
{
	struct b2l_old_name n; char path[80];
	for (unsigned i = 0; i < MARKS; i++) assert(!b2l_old_parse(marks[i], strlen(marks[i]), &n));
	assert(!b2l_old_parse("", 0, &n));
	assert(b2l_old_parse("b2l-bluetool-0123456789ab.dylib", 31, &n) && n.kind == 2 && !n.staging); b2l_old_path(&n, path, sizeof(path)); assert(!strcmp(path, "/usr/local/lib/b2l-bluetool-0123456789ab.dylib"));
	assert(b2l_old_parse(".b2l-gnss-0123456789ab", 22, &n) && n.kind == 6 && n.staging); b2l_old_path(&n, path, sizeof(path)); assert(!strcmp(path, "/usr/local/lib/.b2l-gnss-0123456789ab"));
	assert(!b2l_old_tag_of("/usr/lib/b2l-gpu-0123456789ab.dylib") && !b2l_old_tag_of("/usr/local/lib/.b2l-gpu-0123456789ab"));

	/* the whole phone, start after start, with the two names of a file as links and as two files */
	for (unsigned linked = 0; linked < 2; linked++) {
		phone(linked);
		const unsigned before = entries, going = 2 * (30 + 30 + 14);
		uint64_t mb = 0;
		for (unsigned start = 0; start < 5; start++) {
			removed = waited = 0; ended = false; said_going = 0; said_mb = 0;
			b2l_old_main(mine, 0);
			assert(ended && removed <= 48 && waited < 700 && (removed == 48 || start >= 3));
			assert(said_going == (start * 48 < going ? going - start * 48 : 0));
			mb += said_mb;
			assert(there("b2l-mesa-000000abc01f.dylib") && there(".b2l-mesa-000000abc01f") && there("b2l-mesa-000000abc01e.dylib") && there(".b2l-mesa-000000abc01e"));
			assert(there("b2l-gpu-000000abc005.dylib") && there("b2l-gpu-000000abc01f.dylib") && there("b2l-cam-000000def00f.dylib") && there("b2l-cam-000000def00e.dylib"));
			if (start == 0) assert(!there("b2l-mesa-000000abc000.dylib") && there("b2l-mesa-000000abc01d.dylib"));          /* the oldest first */
		}
		assert(entries == before - going && mb == (30 * 16 + 30 + 14) * (linked ? 1u : 2u));
		for (unsigned i = 0; i < MARKS; i++) assert(there(marks[i]));
		assert(there("b2l-ipa-aaaaaaaaaaaa.dylib"));                  /* this build's own is not there: nothing of that kind */
	}
	/* off, a volume that cannot be written, one in use, one that is not root's */
	phone(true); asked_most = 0; b2l_old_main(mine, 0); assert(ended && !removed && !waited);
	phone(true); read_only = true; b2l_old_main(mine, 0); assert(ended && !removed);
	phone(true); asked_most = 6; folder[MARKS + 1].busy = true; b2l_old_main(mine, 0); assert(removed == 5 && there("b2l-mesa-000000abc000.dylib") && !there(".b2l-mesa-000000abc000"));
	phone(true); files[folder[MARKS].file].owner = 501; b2l_old_main(mine, 0); assert(there("b2l-mesa-000000abc000.dylib"));
	/* the newest is somebody else's: it stays, and is not taken for the last build's */
	phone(true); files[folder[find("/usr/local/lib/b2l-mesa-000000abc01e.dylib")].file].owner = 501; asked_most = 500; b2l_old_main(mine, 0);
	assert(there("b2l-mesa-000000abc01e.dylib") && there("b2l-mesa-000000abc01d.dylib") && !there("b2l-mesa-000000abc01c.dylib"));
	puts("old copies: ok");
	return 0;
}
'''
at = HEADER.index("static void\nb2l_old_main(")
MAIN = HEADER[at:HEADER.index("\n}\n", at) + 3]
RULES = HEADER[:HEADER.index("#ifndef B2L_OLD_COPIES_RULES_ONLY")] + "#endif\n"
WHOLE = RULES + "/*MAIN*/" + MAIN

BROKEN = [
    ("letters that are no digits", "tag[i] <= 'f'", "tag[i] <= 'z'"),
    ("something after the name", "(size_t)(end - at) != n + rest", "(size_t)(end - at) < n + rest"),
    ("a name without its end", '!staging && memcmp(tag + B2L_OLD_TAG, ".dylib", 6) != 0', "0"),
    ("this build's own", "memcmp(all[i].tag, mine[k], B2L_OLD_TAG) != 0 && memcmp(all[i].tag, newest", "memcmp(all[i].tag, newest"),
    ("the last build's", " && memcmp(all[i].tag, newest->tag, B2L_OLD_TAG) != 0", ""),
    ("the oldest kept, not the newest", "all[i].made > newest->made", "all[i].made < newest->made"),
    ("a kind that this build did not write", "there && newest != NULL", "newest != NULL"),
    ("all at once", "gone + refused < most && ", ""),
    ("at once after the start", "s < B2L_OLD_AFTER_S", "s < 60"),
    ("the newest first", "all[i].made < oldest->made ||", "all[i].made > oldest->made ||"),
    ("counted twice", "names <= 1 ? bytes : 0", "bytes"),
    ("one in use", "UIO_SYSSPACE, VNODE_REMOVE_NODELETEBUSY", "UIO_SYSSPACE, 0"),
    ("somebody else's file", "if (b2l_old_look(path, &n.made, &bytes, &names, ctx) == 0) {", "if (b2l_old_look(path, &n.made, &bytes, &names, ctx) != 77) {"),
    ("the same one again", "\t\t\tn->goes = false;\n", ""),
    ("off, and all the same", "for (unsigned s = 0; most != 0 && ", "for (unsigned s = 0; "),
]

def run(whole, quiet):
    rules, main = whole.split("/*MAIN*/")
    with tempfile.TemporaryDirectory(prefix="b2l-old-") as tmp:
        tmp = Path(tmp)
        (tmp / "b2l_old_copies.h").write_text(rules, encoding="utf-8")
        (tmp / "t.c").write_text(CODE + main + AFTER, encoding="utf-8")
        subprocess.run(["cc", "-std=gnu11", "-O1", "-g", "-Wall", "-Wextra", "-Wno-unused-function", "-fsanitize=address,undefined", "-I", str(tmp),
                        str(tmp / "t.c"), "-o", str(tmp / "t")], check=True)
        out = subprocess.DEVNULL if quiet else None
        try:
            return subprocess.run([str(tmp / "t")], timeout=10, stdout=out, stderr=out).returncode
        except subprocess.TimeoutExpired:
            return 1

if run(WHOLE, False) != 0:
    raise SystemExit("b2l_old_copies.h fails")
for name, old, new in BROKEN:
    assert WHOLE.count(old) == 1, f"{name}: the line is not there once"
    if run(WHOLE.replace(old, new), True) == 0:
        raise SystemExit(f"not noticed: {name}")
print(f"PASS: {len(BROKEN)} broken variants noticed")
