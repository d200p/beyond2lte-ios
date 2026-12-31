#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 177: the weights of iOS's networks, from the owner's own macOS over the cable (bsd/dev/b2l_weights.h), on made-up files. What
scripts/weights-pack.py packs is what the kernel's part takes: made once, there the second time, taken away again; a pack for another version
of iOS, a place that is not for weights, a file of iOS's own, no room, an error in the middle: nothing of iOS's is touched, and what is not
finished can be read by nobody. Each rule is broken once, and noticed."""
from pathlib import Path
import json, re, subprocess, sys, tempfile

ROOT = Path(__file__).resolve().parents[1]
HEADER = (ROOT / "xnu-overlay/bsd/dev/b2l_weights.h").read_text(encoding="utf-8")
SEND = (ROOT / "xnu-overlay/bsd/dev/b2l_usb_send.c").read_text(encoding="utf-8")
# a pack is unpacked before the PC hears that it is there, and the installer never sees it
close = SEND[SEND.index("\nb2l_send_close("):]
assert close.index("error = weights_unpack();") < close.index("name = NULL;") < close.index("if (name == NULL) {") < close.index('"/ready"')
assert SEND.index("VATTR_SET(&va, va_flags, UF_NODUMP);") < SEND.index("va_data_size, 0);", SEND.index("va_flags, UF_NODUMP"))
assert SEND.index("VNOP_FSYNC(weights_vp") < SEND.index("va_mode, 0644);", SEND.index("VNOP_FSYNC(weights_vp"))

CODE = r'''
#include <stdio.h>
#include <stdlib.h>
#include "b2l_weights.h"
#define CHECK(x, ...) do { if (!(x)) { printf("line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); exit(1); } } while (0)
struct file { char path[600]; uint8_t *bytes; uint64_t size; bool ours, open, there; };
static struct file files[64];
static struct file *now;
static uint8_t pack[1 << 20];
static uint64_t pack_bytes, room = 1ull << 40;
static unsigned writes, fail_at, begun;
static struct file *find(const char *p) { for (unsigned i = 0; i < 64; i++) if (files[i].there && strcmp(files[i].path, p) == 0) return &files[i]; return NULL; }
static struct file *make(const char *p, uint64_t size, bool ours) { for (unsigned i = 0; i < 64; i++) if (!files[i].there) { files[i] = (struct file){ .size = size, .ours = ours, .open = true, .there = true, .bytes = calloc(1, size + 1) }; snprintf(files[i].path, sizeof(files[i].path), "%s", p); return &files[i]; } abort(); }
static int f_read(uint64_t at, void *to, uint32_t n) { CHECK(at + n <= pack_bytes, "read past the pack's end"); memcpy(to, pack + at, n); return 0; }
static int f_look(const char *p, uint64_t *b) { struct file *f = find(p); if (f == NULL) return B2L_WEIGHTS_NOTHING; *b = f->size; return !f->ours ? B2L_WEIGHTS_THEIRS : f->open ? B2L_WEIGHTS_WHOLE : B2L_WEIGHTS_PART; }
static uint64_t f_room(void) { return room; }
static int f_begin(const char *p) { struct file *f = find(p); begun++; CHECK(f == NULL || f->ours, "iOS's own file %s is written to", p); if (f == NULL) f = make(p, 0, true); f->open = false; f->size = 0; free(f->bytes); f->bytes = calloc(1, 1 << 20); now = f; return 0; }
static int f_write(uint64_t at, const void *from, uint32_t n) { CHECK(now != NULL && at == now->size && !now->open, "a write at %llu", (unsigned long long)at); if (fail_at != 0 && ++writes == fail_at) return 5; memcpy(now->bytes + at, from, n); now->size += n; return 0; }
static int f_end(bool whole) { CHECK(now != NULL, "ended twice"); now->open = whole; now = NULL; return 0; }
static int f_remove(const char *p) { struct file *f = find(p); CHECK(f != NULL && f->ours, "iOS's own file %s taken away", p); f->there = false; free(f->bytes); return 0; }
static const struct b2l_weights_ops ops = { f_read, f_look, f_room, f_begin, f_write, f_end, f_remove };
static uint8_t piece[4096];
static struct b2l_weights_said run(void) { return b2l_weights_run(&ops, pack_bytes, piece, sizeof(piece)); }
static void add32(uint32_t v) { memcpy(pack + pack_bytes, &v, 4); pack_bytes += 4; }
static void begin_pack(uint32_t n) { pack_bytes = 0; add32(B2L_WEIGHTS_MAGIC); add32(1); add32(n); }
static void add(const char *path, const char *plan, uint32_t plan_size, uint32_t size, uint8_t first) { add32((uint32_t)strlen(path)); add32((uint32_t)strlen(plan)); add32(plan_size); add32(size); memcpy(pack + pack_bytes, path, strlen(path)); pack_bytes += strlen(path); memcpy(pack + pack_bytes, plan, strlen(plan)); pack_bytes += strlen(plan); for (uint32_t i = 0; i < size; i++) pack[pack_bytes++] = (uint8_t)(first + i * 7); }
static bool right(const char *path, uint32_t size, uint8_t first) { struct file *f = find(path); if (f == NULL || !f->open || f->size != size) return false; for (uint32_t i = 0; i < size; i++) if (f->bytes[i] != (uint8_t)(first + i * 7)) return false; return true; }
static unsigned ours(void) { unsigned n = 0; for (unsigned i = 0; i < 64; i++) n += files[i].there && files[i].ours; return n; }
#define VISION "/System/Library/Frameworks/Vision.framework/"
#define SCENES "/System/Library/PrivateFrameworks/CoreSceneUnderstanding.framework/scenenet_v5_model/S_v5.13.0/"
static void refused(const char *why, const char *path, const char *plan, uint32_t plan_size, uint32_t size) { struct b2l_weights_said s; const unsigned had = ours(); begun = 0; begin_pack(1); add(path, plan, plan_size, size, 1); s = run(); CHECK(s.wrong != NULL && strstr(s.wrong, why) != NULL && begun == 0 && ours() == had, "%s: %s", path, s.wrong ? s.wrong : "taken"); }

int main(void)
{
	struct b2l_weights_said s;
	make(VISION "faces.espresso.net", 700, false); make(VISION "faces.espresso.shape", 70, false); make(VISION "bodies.espresso.weights", 5000, false); make(VISION "bodies.espresso.net", 300, false);
	make(SCENES "S.espresso.net", 24359, false); make(VISION "sub/in.espresso.net", 44, false); make("/System/Library/CoreServices/x.espresso.net", 5, false); make("/private/var/x.espresso.net", 5, false);
	/* what the script packed */
	FILE_PACK
	s = run();
	CHECK(s.wrong == NULL && s.files == 2 && s.made == 2 && s.there == 0 && s.gone == 0 && s.bytes == 10000 + 4096, "the script's pack: %s, %u made", s.wrong ? s.wrong : "taken", s.made);
	CHECK(right(VISION "faces.espresso.weights_nonane", 10000, 3) && right(SCENES "S.espresso.weights", 4096, 9), "their bytes");
	begun = 0; s = run(); CHECK(s.wrong == NULL && s.made == 0 && s.there == 2 && begun == 0, "the second time");
	/* another length of ours is written anew; one that was not finished too */
	begin_pack(1); add(VISION "faces.espresso.weights_nonane", "faces.espresso.net", 700, 9000, 5); s = run(); CHECK(s.made == 1 && right(VISION "faces.espresso.weights_nonane", 9000, 5), "a newer one");
	find(VISION "faces.espresso.weights_nonane")->open = false; s = run(); CHECK(s.made == 1 && s.there == 0 && right(VISION "faces.espresso.weights_nonane", 9000, 5), "begun again");
	/* an error in the middle of the second file: the first is whole, the second for nobody */
	begin_pack(3); add(VISION "faces.espresso.weights_nonane", "faces.espresso.net", 700, 0, 0); add(SCENES "S.espresso.weights", "S.espresso.net", 24359, 0, 0); add(VISION "never.espresso.weights", "never.espresso.net", 1, 0, 0);
	s = run(); CHECK(s.wrong == NULL && s.gone == 2 && s.made == 0 && ours() == 0, "taken away: %u", s.gone);
	begin_pack(2); add(VISION "faces.espresso.weights_nonane", "faces.espresso.net", 700, 10000, 3); add(SCENES "S.espresso.weights", "S.espresso.net", 24359, 20000, 9);
	writes = 0; fail_at = 5; s = run(); fail_at = 0;
	CHECK(s.wrong != NULL && s.error == 5 && s.made == 1 && s.at == 2 && right(VISION "faces.espresso.weights_nonane", 10000, 3) && !find(SCENES "S.espresso.weights")->open && now == NULL, "an error: %u made", s.made);
	s = run(); CHECK(s.wrong == NULL && s.made == 1 && s.there == 1 && right(SCENES "S.espresso.weights", 20000, 9), "and then whole");
	/* no room: what is there already needs none */
	room = B2L_WEIGHTS_SPARE - 1; s = run(); CHECK(s.wrong == NULL && s.there == 2, "there, and no room needed");
	begin_pack(2); add(VISION "faces.espresso.weights_nonane", "faces.espresso.net", 700, 10000, 3); add(VISION "faces.espresso.weights", "faces.espresso.net", 700, 100, 1);
	room = B2L_WEIGHTS_SPARE + 99; begun = 0; s = run(); CHECK(s.wrong != NULL && strstr(s.wrong, "no room") && begun == 0, "no room"); room++; s = run(); CHECK(s.made == 1, "just enough");
	room = 1ull << 40;
	/* what is not taken, and nothing is written for */
	refused("another version", VISION "faces.espresso.weights_nonane2.espresso.weights", "faces.espresso.net", 701, 10);
	refused("another version", VISION "new.espresso.weights", "new.espresso.net", 700, 10);
	refused("another version", VISION "faces2.espresso.weights", "faces.espresso.weights_nonane.espresso.net", 10000, 10);
	refused("iOS's own", VISION "bodies.espresso.weights", "bodies.espresso.net", 300, 5000);
	refused("iOS's own", VISION "bodies.espresso.weights", "bodies.espresso.net", 300, 0);
	refused("not for weights", "/System/Library/CoreServices/x.espresso.weights", "x.espresso.net", 5, 10);
	refused("not for weights", "/private/var/x.espresso.weights", "x.espresso.net", 5, 10);
	refused("not for weights", VISION "../../CoreServices/x.espresso.weights", "x.espresso.net", 5, 10);
	refused("not for weights", VISION "/faces.espresso.weights", "faces.espresso.net", 700, 10);
	refused("not for weights", VISION ".espresso.weights", "faces.espresso.net", 700, 10);
	refused("not for weights", VISION "faces.espresso.net", "faces.espresso.net", 700, 700);
	refused("not for weights", VISION "a b.espresso.weights", "faces.espresso.net", 700, 10);
	refused("not for weights", VISION "a.espresso.weights", "../Vision.framework/faces.espresso.net", 700, 10);
	refused("not for weights", VISION "a.espresso.weights", "sub/in.espresso.net", 44, 10);
	refused("not for weights", VISION "a.espresso.weights", "faces.espresso.shape", 70, 10);
	/* one that is wrong, and none is written */
	begin_pack(2); add(VISION "one.espresso.weights", "faces.espresso.net", 700, 10, 1); add(VISION "two.espresso.weights", "faces.espresso.net", 1, 10, 1);
	begun = 0; s = run(); CHECK(s.wrong != NULL && s.at == 2 && begun == 0, "all of it is looked at first");
	/* cut anywhere, or with something after it */
	begin_pack(2); add(VISION "one.espresso.weights", "faces.espresso.net", 700, 10, 1); add(VISION "two.espresso.weights", "faces.espresso.net", 700, 10, 1);
	const uint64_t all = pack_bytes; for (pack_bytes = 0; pack_bytes < all; pack_bytes++) { s = run(); CHECK(s.wrong != NULL && begun == 0, "cut at %llu", (unsigned long long)pack_bytes); }
	pack_bytes = all + 1; s = run(); CHECK(s.wrong != NULL && begun == 0, "more after it"); pack_bytes = all;
	pack[4] = 2; s = run(); CHECK(s.wrong != NULL && begun == 0, "another kind of pack"); pack[4] = 1; s = run(); CHECK(s.wrong == NULL && s.made == 2, "and right");
	printf("weights: made, there, taken away, refused: ok\n");
	return 0;
}
'''

MUTANTS = [
    ("another version's plan", "|| have != f.plan_size", ""),
    ("iOS's own file", "if (is == B2L_WEIGHTS_THEIRS || is == B2L_WEIGHTS_UNKNOWN) {", "if (is == B2L_WEIGHTS_UNKNOWN) {"),
    ("a way out", "|| path[i + 1] == '.')) {", ")) {"),
    ("two strokes", "|| path[i + 1] == '/' ", ""),
    ("anywhere", "if (!in || !(", "if (!("),
    ("any file", '!(b2l_weights_ends(path, n, ".espresso.weights") || b2l_weights_ends(path, n, ".espresso.weights_nonane"))', "false"),
    ("a plan elsewhere", " || plan[i] == '/') {", ") {"),
    ("any plan", '!b2l_weights_ends(plan, p, ".espresso.net") ||', ""),
    ("the room", "need != 0 && o->room() < need + B2L_WEIGHTS_SPARE", "need == ~0ull"),
    ("room for what is there", "need != 0 && o->room()", "o->room()"),
    ("a part taken for whole", "const int closed = o->end(error == 0);", "const int closed = o->end(true);"),
    ("the same again", "is == B2L_WEIGHTS_WHOLE && f.size != 0 && have == f.size", "false"),
    ("a part left as it is", "is == B2L_WEIGHTS_WHOLE && f.size != 0 && have == f.size", "is != B2L_WEIGHTS_NOTHING && f.size != 0 && have == f.size"),
    ("another length left", "f.size != 0 && have == f.size) {", "f.size != 0) {"),
    ("written before all is seen", "for (unsigned turn = 0; turn < 2; turn++) {", "for (unsigned turn = 1; turn < 2; turn++) {"),
    ("more than it says", "if (at != bytes) {", "if (false) {"),
    ("another kind", "|| head[1] != 1 ", ""),
    ("an error passed over", "error != 0 || closed != 0) {", "closed != 0) {"),
]


def main():
    with tempfile.TemporaryDirectory() as folder:
        d = Path(folder)
        (d / "faces").write_bytes(bytes((3 + i * 7) & 255 for i in range(10000)))
        (d / "scenes").write_bytes(bytes((9 + i * 7) & 255 for i in range(4096)))
        vision, scenes = "/System/Library/Frameworks/Vision.framework/", "/System/Library/PrivateFrameworks/CoreSceneUnderstanding.framework/scenenet_v5_model/S_v5.13.0/"
        listed = [{"path": vision + "faces.espresso.weights_nonane", "plan": "faces.espresso.net", "plan_size": 700, "file": "faces"},
                  {"path": scenes + "S.espresso.weights", "plan": "S.espresso.net", "plan_size": 24359, "file": "scenes"}]
        (d / "list.json").write_text(json.dumps(listed), encoding="utf-8")
        script = [sys.executable, str(ROOT / "scripts/weights-pack.py")]
        subprocess.run([*script, str(d / "list.json"), str(d / "weights.b2lw")], check=True, stdout=subprocess.DEVNULL)
        packed = (d / "weights.b2lw").read_bytes()
        subprocess.run([*script, "--gone", str(d / "list.json"), str(d / "gone.b2lw")], check=True, stdout=subprocess.DEVNULL)
        assert len((d / "gone.b2lw").read_bytes()) == len(packed) - 10000 - 4096
        listed[0]["path"] = "/etc/passwd"
        (d / "bad.json").write_text(json.dumps(listed), encoding="utf-8")
        assert subprocess.run([*script, str(d / "bad.json"), str(d / "bad.b2lw")], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL).returncode != 0
        given = "static const uint8_t given[] = {" + ",".join(map(str, packed)) + "}; memcpy(pack, given, sizeof(given)); pack_bytes = sizeof(given);"
        (d / "t.c").write_text(CODE.replace("FILE_PACK", given), encoding="utf-8")

        def run(header):
            (d / "b2l_weights.h").write_text(header, encoding="utf-8")
            subprocess.run(["clang", "-std=gnu11", "-O1", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", "-fsanitize=address,undefined",
                            str(d / "t.c"), "-I", str(d), "-o", str(d / "t")], check=True)
            return subprocess.run([str(d / "t")], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, timeout=60)

        whole = run(HEADER)
        assert whole.returncode == 0, whole.stdout
        print(whole.stdout.strip())
        for name, was, becomes in MUTANTS:
            assert HEADER.count(was) == 1, (name, HEADER.count(was))
            assert run(HEADER.replace(was, becomes)).returncode != 0, "not noticed: " + name
        print(f"{len(MUTANTS)} broken variants noticed")


if __name__ == "__main__":
    main()
