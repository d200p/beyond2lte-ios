#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 167: a light that has not changed keeps its white (userspace/camera27/camera_white.h, as it is): in the dark, where
every frame says something else; and one that has changed is followed all the way, soon."""
import pathlib, subprocess, tempfile
ROOT = pathlib.Path(__file__).resolve().parents[1]
HEADER = (ROOT / 'userspace/camera27/camera_white.h').read_text(encoding='utf-8')
SOURCE = (ROOT / 'userspace/camera27/camera_isp.c').read_text(encoding='utf-8')
SRC = r"""
#include <stdio.h>
#include <stdlib.h>
#include "camera_white.h"
#define NEED(x) do { if (!(x)) { printf("%d: %s\n", __LINE__, #x); exit(1); } } while (0)
static unsigned r = 12345; static float noise(float most) { r = r * 1103515245u + 12345u; return ((float)(r >> 16 & 1023) / 511.5f - 1) * most; }
static struct white_rest w; static float white; static int moves;
static void frame(float light, float trust) { if (white_moves(&w, white, light, trust)) { white += (w.seen - white) * 0.1f; moves++; } }
int main(void)
{
	/* by day, steady: it comes to rest there and stays */
	white = 180; white_begins(&w, white); for (int i = 0; i < 100; i++) frame(181 + noise(3), 1);
	NEED(w.rests && white > 178 && white < 184); moves = 0; const float day = white; for (int i = 0; i < 3000; i++) frame(181 + noise(3), 1); NEED(moves == 0 && white == day);
	/* a lamp instead: there in two seconds, and at rest again */
	int n = 0; for (; n < 300 && !(w.rests && white > 330); n++) frame(340, 1); NEED(n < 90 && white > 336 && white < 341);
	/* less than one can see: nothing */
	moves = 0; for (int i = 0; i < 600; i++) frame(343, 1); NEED(moves == 0); for (int i = 0; i < 600; i++) frame(352, 1); NEED(moves > 0 && white > 349 && w.rests);
	/* the dark room of boot 175: any two pictures the same */
	white = 259; white_begins(&w, white); for (int i = 0; i < 200; i++) frame(245 + noise(30), 0.3f);
	NEED(w.rests && white > 232 && white < 258); moves = 0; for (int i = 0; i < 9000; i++) frame(245 + noise(30), 0.3f); NEED(moves == 0);
	/* each time the camera is opened in it: the same white, nearly */
	for (int again = 0; again < 60; again++) { white = 245 + noise(30); white_begins(&w, white); for (int i = 0; i < 400; i++) frame(245 + noise(30), 0.3f); NEED(white > 230 && white < 260); }
	/* somebody turns the light on in it */
	for (n = 0; n < 300 && !(w.rests && white > 330); n++) frame(345, 1); NEED(n < 90);
	/* a sunset, half an hour long: followed */
	for (int i = 0; i < 54000; i++) { const float sun = 345 - 150 * (i / 54000.0f); frame(sun, 1); NEED(white - sun < 12 && sun - white < 12); }
	/* no light at all: nothing is learnt from it */
	white = 200; white_begins(&w, 200); for (int i = 0; i < 100; i++) frame(200, 1); for (int i = 0; i < 3000; i++) frame(400, 0); NEED(white == 200);
	puts("a light that has not changed keeps its white: ok"); return 0;
}
"""


def run(header):
    with tempfile.TemporaryDirectory() as d:
        d = pathlib.Path(d)
        (d / 'camera_white.h').write_text(header, encoding='utf-8')
        (d / 't.c').write_text(SRC, encoding='utf-8')
        subprocess.run(['clang', '-std=c11', '-O1', '-Wall', '-I', str(d), str(d / 't.c'), '-o', str(d / 't')], check=True)
        return subprocess.run([str(d / 't')], capture_output=True, text=True, timeout=60)


r = run(HEADER)
assert r.returncode == 0, r.stdout + r.stderr
for old, new in [('w->rests ? off <= room : ', ''), (' + WHITE_ROOM_DARK * (1 - trust)', ''), (' && w->frames >= WHITE_FRAMES', ''),
                 ('off < WHITE_THERE', 'off <= room'), ('0.1f * trust;', '0.1f;')]:
    assert HEADER.count(old) == 1, old
    assert run(HEADER.replace(old, new)).returncode != 0, 'not noticed: ' + old
awb = SOURCE[SOURCE.index('\nisp_awb('):]
awb = awb[:awb.index('\n}\n')]
assert awb.index('white_begins(&isp->settled, mired)') < awb.index('white_moves(&isp->settled, 1e6f / isp_cct(isp), mired, trust)') < awb.index('isp->wb[0] += ')
print(r.stdout.strip())
