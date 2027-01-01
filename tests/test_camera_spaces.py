#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Which colours iOS wants of a graph, from what our streams say (userspace/camera27/camera_films.h, camera_colour.c).

Boot 199: films in HDR were offered by a second entry in SupportedColorSpaces, and every ordinary graph was made for P3 and refused. Here are iOS's own steps
(read in CMCapture and AVFCapture of 24B156, written in our words) from the stream's keys to the comparison the graph is refused by. They are run first with
the keys of that build, and come to what the phone's log says: colour space 1, properties 3, refused. Then with what our code says now, the hook itself
compiled from its source: each camera, each of its formats, the Camera app, an app that leaves the choice to iOS, and one that asks for P3 or HLG itself.
"""
from pathlib import Path
import os
import re
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
CAMERA = ROOT / "userspace/camera27"
TEST = r'''
#include <assert.h>
#include <pthread.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "camera_films.h"

/* ---- what the hook needs, made up ---- */
struct numbers { int n[8]; size_t count; };
typedef const struct numbers *id, *CFArrayRef; typedef const char *SEL; typedef void (*IMP)(void);
#define nil NULL
static uint32_t offered = 0x1e; static uint32_t hakios_camera_hdr(void) { return offered; }
static CFArrayRef hakios_camera_numbers(const int *n, size_t count) { struct numbers *a = calloc(1, sizeof *a); assert(a && count <= 8); memcpy(a->n, n, count * sizeof *n); a->count = count; return a; }
static IMP o_wide;
#include "hook.h"

/* ---- iOS ---- */
enum { S420F, S420V, X420 };
static bool has(id a, int n) { for (size_t i = 0; a && i < a->count; i++) if (a->n[i] == n) return true; return false; }
/* a camera has wide colour: its profile's word, and more than one entry */
static bool ios_camera(bool profile, id spaces) { return profile && spaces->count > 1; }
/* what a format says it can do */
static struct numbers ios_format(int kind, bool wide) { struct numbers a = { { kind == X420 ? 2 : 0 }, 1 }; if (kind == S420F && wide) a.n[a.count++] = 1; return a; }
/* an app's device: what it chose itself (-1: nothing, AVCaptureSession does), or -1 for an exception */
static int ios_app(bool wide, id can, int asked, int before) {
	if (asked >= 0) return has(can, asked) ? asked : -1;
	const int is = has(can, before) ? before : can->n[0];
	return !wide ? is : has(can, 2) ? 2 : has(can, 1) ? 1 : is; }
/* the source node's properties for it */
static bool is_wide(int space) { return space == 2 || (space & ~4) == 1; }
static int ios_properties(id self, SEL sel, bool wide, int space, uint32_t from, struct size32 size, uint32_t to, id spaces) {
	(void)self, (void)sel, (void)to;
	if (!wide) return 0;
	if (from == S420F) return is_wide(space) ? 3 : 1;
	if (from == S420V) return size.width < 960 && size.height < 960 ? 1 : is_wide(space) ? 4 : 2;
	return space == 4 ? 12 : space == 3 ? 10 : is_wide(space) ? has(spaces, 4) ? 6 : 5 : 2; }
/* the ColorSpace the stream is set to */
static int ios_stream(int properties) { static const int is[] = { 1, 1, 3, 4, 3, 0, 0, 5, 1, 6 }; return properties < 3 || properties > 12 ? 0 : is[properties - 3]; }

/* our answer for an output, as properties: camera_colour.c, colour_info() */
static int ours(int node) { return node == 5 || node == 6 ? node : 1; }

struct way { int space, properties, stream; bool refused; };
static struct way graph(const struct numbers *spaces, bool hooked, int kind, int asked, int before) {
	static const struct size32 hd = { 1920, 1080 }; struct way w; const bool wide = ios_camera(true, spaces); const struct numbers can = ios_format(kind, wide);
	w.space = ios_app(wide, &can, asked, before); if (w.space < 0) { w.properties = w.stream = -1; w.refused = false; return w; }
	o_wide = (IMP)ios_properties; w.properties = (hooked ? w_wide : ios_properties)(NULL, "", wide, w.space, (uint32_t)kind, hd, (uint32_t)kind, spaces);
	w.stream = ios_stream(w.properties); w.refused = w.properties != 0 && ours(w.properties) != w.properties; return w; }

int main(void) {
	static const struct numbers then = { { 0, 4 }, 2 }, before = { { 0 }, 1 }; struct way w;
	/* the phone, build 167: the Camera app in Photo and in Video */
	w = graph(&then, false, S420F, -1, 0); assert(w.space == 1 && w.properties == 3 && w.stream == 1 && w.refused);
	/* build 166 */
	w = graph(&before, false, S420F, -1, 0); assert(w.space == 0 && w.properties == 0 && w.stream == 0 && !w.refused);

	struct numbers now = { { 0 }, sizeof films_spaces / sizeof films_spaces[0] }; memcpy(now.n, films_spaces, sizeof films_spaces);
	static const int kinds[] = { KINDS };
	for (unsigned i = 0; i < sizeof kinds / sizeof kinds[0]; i++) for (int off = 0; off < 2; off++) for (int was = 0; was < 3; was++) {
		if (off && kinds[i] == X420) continue;
		offered = off ? 0 : 0x1e;
		w = graph(&now, true, kinds[i], -1, was);               /* the Camera app, and whoever leaves it to iOS, after any other graph */
		if (kinds[i] == X420) assert(w.space == 2 && w.properties == 6 && w.stream == 4 && !w.refused);
		else assert(w.space == 0 && w.properties == 0 && w.stream == 0 && !w.refused);                /* to the letter as build 166 */
		w = graph(&now, true, kinds[i], 1, was); assert(w.space == -1);                            /* P3: not in the list, and refused where it is asked for */
		w = graph(&now, true, kinds[i], 2, was); if (kinds[i] == X420) assert(w.properties == 6 && !w.refused); else assert(w.space == -1);
		w = graph(&now, true, kinds[i], 0, was); if (kinds[i] == X420) assert(w.space == -1); else assert(w.properties == 0 && !w.refused);
	}
	offered = 0x1e; w = graph(&now, true, S420V, -1, 0); assert(w.properties == 0 && !w.refused);
	/* the photograph's way: no list of the stream's comes with the question, and none is put there; a source in HLG of P3 is one too */
	o_wide = (IMP)ios_properties; const struct size32 hd = { 1920, 1080 };
	assert(w_wide(NULL, "", false, 2, X420, hd, X420, NULL) == 5 && w_wide(NULL, "", false, 5, S420F, hd, S420F, NULL) == 3 && w_wide(NULL, "", false, 1, S420F, hd, S420F, NULL) == 0);
	/* not offered any more: as if it were not there */
	offered = 0; assert(w_wide(NULL, "", false, 2, X420, hd, X420, &now) == 0);
	/* what iOS says itself stays: a camera that has wide colour */
	assert(w_wide(NULL, "", true, 1, S420F, hd, S420F, &then) == 3);
	puts("the phone's case comes out as in its log; now every graph is in sRGB as before, and one in HLG is BT.2020's"); return 0;
}
'''
BROKEN = [
    ("the second entry of boot 199", "films_spaces[] = { 0 };", "films_spaces[] = { 0, 4 };"),
    ("sRGB, and P3 for good measure", "films_spaces[] = { 0 };", "films_spaces[] = { 0, 1 };"),
    ("HLG alone: no graph's list has sRGB", "films_spaces[] = { 0 };", "films_spaces[] = { 4, 0 };"),
    ("nothing said for a source in HLG", "return wide || (offered && (space == 2 || space == 5));", "return wide && (space || offered);"),
    ("wide colour for every graph", "return wide || (offered && (space == 2 || space == 5));", "return wide || offered || space < 0;"),
    ("wide colour for HLG though it is not offered", "(offered && (space == 2 || space == 5))", "((offered || space > 0) && (space == 2 || space == 5))"),
    ("HLG without BT.2020's colours", "films_spaces_hlg[] = { 0, 4 };", "films_spaces_hlg[] = { 0, 3 };"),
]


if __name__ == "__main__":
    header = (CAMERA / "camera_films.h").read_text(encoding="utf-8")
    colour = (CAMERA / "camera_colour.c").read_text(encoding="utf-8")
    device = (CAMERA / "camera_device.c").read_text(encoding="utf-8")
    formats = (CAMERA / "camera_formats.c").read_text(encoding="utf-8")
    hook = colour[colour.index("struct size32 {"):colour.index("/* ---- the entry every output gets:")]
    # the stream's own keys: the list is there to be read, it is that of camera_films.h, and ColorSpace can be set
    assert '{ "SupportedColorSpaces", "Collection", "ReadOnly" }' in device
    answer = device[device.index('key_is(key, "SupportedColorSpaces")'):]
    assert "hakios_camera_numbers(films_spaces, sizeof(films_spaces) / sizeof(films_spaces[0]))" in answer[:400]
    # every camera's formats: those for films in HDR are of ten bits, the others are not
    kinds = [("X420" if fps == "FILMS_HDR_FPS" else "S420F") for _, fps in re.findall(r'^\t\{ (\d), "[^"]+", \d+, \d+, (\w+), (?:true|false),', formats, flags=re.M)]
    assert kinds.count("X420") == 4 and kinds.count("S420F") >= 4
    # the hook is only put where the method is what it was, and without it nothing is offered
    assert '{ "@", ":", "B", "i", "I", "{?=ii}", "I", "@" }' in colour and "hakios_camera_hdr_way = true;" in colour and "block && hakios_camera_hdr_way && !fell" in device
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        (tmp / "t.c").write_text(TEST.replace("KINDS", ", ".join(kinds)), encoding="utf-8")
        (tmp / "hook.h").write_text(hook, encoding="utf-8")
        # (the photographs' colours in that header have a test of their own)
        cut = header[:header.index("/* ---- does the processor keep up? ---- */")].replace("#include <math.h>\n", "") + "\n#endif\n"

        def build(text):
            (tmp / "camera_films.h").write_text(text, encoding="utf-8")
            subprocess.run(["cc", "-std=gnu11", "-O1", "-Wall", "-Wextra", "-Werror", "-Wno-missing-braces", "-Wno-cast-function-type", "-Wno-unused-const-variable",
                            "-fsanitize=address,undefined", "-I", str(tmp), str(tmp / "t.c"), "-o", str(tmp / "t")], check=True)
            return subprocess.run([str(tmp / "t")], check=False, capture_output=True, text=True, env={**os.environ, "ASAN_OPTIONS": "detect_leaks=0"})

        whole = build(cut)
        assert whole.returncode == 0, whole.stdout + whole.stderr
        print(whole.stdout, end="")
        for what, old, new in BROKEN:
            assert cut.count(old) == 1, (what, cut.count(old))
            assert build(cut.replace(old, new)).returncode != 0, f"not caught: {what}"
        print(f"{len(BROKEN)} variants broken on purpose caught: PASS")
