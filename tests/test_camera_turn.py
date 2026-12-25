#!/usr/bin/env python3
"""Round 151: a film's picture turned AND mirrored in one go (userspace/camera27/camera_scale.c, session_turn): the turn comes
first, the mirror is made in what it gives, as VideoToolbox does it with two steps of its own. Every pair of the four turns
and the four mirrors, against a picture turned and mirrored cell by cell; a turn nobody knows is refused."""
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
CAMERA = ROOT / "userspace/camera27"
scale = (CAMERA / "camera_scale.c").read_text(encoding="utf-8")
part = scale[scale.index("static bool\nsession_turn("):scale.index("/* the processor's: 0, or the reason")]
TEST = r'''
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "camera_transfer_check.h"
typedef const char *CFStringRef; typedef const void *CFTypeRef;
#define CFSTR(s) s
static const char yes, no; static const CFTypeRef kCFBooleanFalse = &no;
struct asked { const char *turn; bool across, down; };
/* a property not set says what `unset` says (camera_scale.c's session_says) */
static bool session_says(const struct asked *a, CFStringRef name, CFTypeRef value, bool unset) {
 if (!strcmp(name, "Rotation")) return a->turn ? !strcmp(a->turn, (const char *)value) : unset;
 const bool on = !strcmp(name, "FlipHorizontalOrientation") ? a->across : a->down;
 return (on ? (CFTypeRef)&yes : (CFTypeRef)&no) == value;
}
@PART@
/* where the cell (x, y) of the destination, W x H, comes from: undo the mirror, then the turn */
static void from(const struct asked *a, int x, int y, int w, int h, int *sx, int *sy) {
 if (a->across) x = w - 1 - x;
 if (a->down) y = h - 1 - y;
 if (!a->turn || !strcmp(a->turn, "Rotation0")) { *sx = x; *sy = y; }
 else if (!strcmp(a->turn, "Rotation180")) { *sx = w - 1 - x; *sy = h - 1 - y; }
 else if (!strcmp(a->turn, "RotationCW90")) { *sx = y; *sy = w - 1 - x; }       /* the source's bottom row becomes the first column */
 else { *sx = h - 1 - y; *sy = x; }
}
/* the same by the core's bits (m2m_core.h: the turn, clockwise, then the mirrors) */
static void core(uint32_t t, int x, int y, int w, int h, int *sx, int *sy) {
 if (t & M2M_XF_FLIP_H) x = w - 1 - x;
 if (t & M2M_XF_FLIP_V) y = h - 1 - y;
 if (t & M2M_XF_ROTATE_90) { *sx = y; *sy = w - 1 - x; } else { *sx = x; *sy = y; }
}
int main(void) {
 static const char *const turns[5] = { 0, "Rotation0", "RotationCW90", "Rotation180", "RotationCCW90" }; static const int degrees[5] = { 0, 0, 90, 180, 270 };
 for (int i = 0; i < 20; i++) {
  const struct asked a = { turns[i / 4], i & 1, i & 2 }; uint32_t t = 99; const int across = i / 4 == 2 || i / 4 == 4, w = across ? 3 : 5, h = across ? 5 : 3;
  assert(session_turn(&a, &t) && t == ct_transform(degrees[i / 4], i & 1, i & 2));       /* the viewfinder's way of saying it is the same */
  for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) { int p, q, r, s; from(&a, x, y, w, h, &p, &q); core(t, x, y, w, h, &r, &s); assert(p == r && q == s && p >= 0 && p < 5 && q >= 0 && q < 3); }
 }
 const struct asked odd = { "Rotation45", false, false }; uint32_t t; assert(!session_turn(&odd, &t));
 puts("PASS"); return 0;
}
'''
with tempfile.TemporaryDirectory() as tmp:
    src, exe = Path(tmp) / "turn.c", Path(tmp) / "turn"
    src.write_text(TEST.replace("@PART@", part), encoding="utf-8")
    subprocess.run(["clang", "-std=gnu11", "-g", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", "-Wno-pointer-sign", "-I", str(CAMERA),
                    str(src), "-o", str(exe)], check=True)
    run = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
    assert run.returncode == 0 and run.stdout.strip() == "PASS", run.stdout + run.stderr
print("test_camera_turn: ok")
