#!/usr/bin/env python3
"""The Camera app's brightness (userspace/camera27/camera_isp.c, isp_ae()): the slider, the lock and the place tapped, against
a made-up sensor that takes an exposure two frames after it was told (round 147; until then the slider did nothing)."""
from pathlib import Path
import subprocess
import sys
import tempfile
sys.path.insert(0, str(Path(__file__).resolve().parent))
from test_camera_isp import FAKES

ROOT = Path(__file__).resolve().parents[1]
TEST = r"""
#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static char *test_getenv(const char *name) { (void)name; return NULL; }
#define getenv test_getenv
#define __thread
#include "camera_isp.c"

/* a room, a lamp in it, a dark corner: green above black for one line at gain 1 */
enum { LINES = 1443, UNITY = 32, MOST = 512, LATE = 2 };
struct room { double wall, lamp, corner; int lamp_cells, corner_cells; };
struct phone { unsigned iris, moves, still; struct isp isp; struct room room; uint32_t lines[LATE + 1], gain[LATE + 1]; unsigned told; double mean, spot; bool lost; };

static double level(double light, double exposure) { double v = light * exposure; return v > WHITE ? WHITE : v; }
static void frame(struct phone *p) {
	struct hakios_camera_frame f; struct isp_stats s; struct hakios_camera_command c;
	const int cells = 10000; double e; int rest;
	memset(&f, 0, sizeof f); memset(&s, 0, sizeof s);
	f.exposure_lines = p->lines[0]; f.gain = p->gain[0]; f.gain_unity = UNITY; f.gain_max = MOST; f.frame_lines_min = LINES; f.margin = 4;
	for (int i = 0; i < LATE; i++) { p->lines[i] = p->lines[i + 1]; p->gain[i] = p->gain[i + 1]; }
	f.line_ns = 23000; f.aperture = p->iris; if (p->still) { p->still--; return; }   /* (what the device does with frames of a moving iris) */
	e = (double)f.exposure_lines * f.gain / UNITY / (p->iris == 24 ? 2.56 : 1); rest = cells - p->room.lamp_cells - p->room.corner_cells;
	s.cells = (uint32_t)cells;
	s.mean[1] = (level(p->room.wall, e) * rest + level(p->room.lamp, e) * p->room.lamp_cells + level(p->room.corner, e) * p->room.corner_cells) / cells;
	s.bright = ((int)level(p->room.lamp_cells * 100 >= cells ? p->room.lamp : p->room.wall, e) >> 4) * 16 + 8;
	if ((p->isp.ae_window[2] - p->isp.ae_window[0]) * (p->isp.ae_window[3] - p->isp.ae_window[1]) < 0.6f && p->isp.ae_window[2] > 0) {
		s.spot = level(p->room.corner, e); s.spot_cells = 200;
	}
	p->mean = s.mean[1] * p->isp.digital; p->spot = level(p->room.corner, e) * p->isp.digital;
	if (isp_ae(&p->isp, &f, &s, &c)) {
		assert(c.command == HAKIOS_CAMERA_EXPOSURE && c.a >= 4 && c.a <= LINES - 4 && c.b >= UNITY && c.b <= MOST);
		p->told++;
		if (!p->lost) { p->lines[LATE] = c.a; p->gain[LATE] = c.b; }
	}
}
static void frames(struct phone *p, int n);
static void iris(struct phone *p, int n) {
	while (n-- > 0) {
		struct hakios_camera_frame f; struct hakios_camera_command c; const uint32_t lines = p->lines[0], gain = p->gain[0], held = p->still;
		frame(p); if (held) continue;
		memset(&f, 0, sizeof f); f.exposure_lines = lines; f.gain = gain; f.gain_unity = UNITY; f.gain_max = MOST; f.frame_lines_min = LINES; f.margin = 4; f.line_ns = 23000; f.aperture = p->iris;
		if (isp_iris(&p->isp, &f, &c)) {
			assert(c.command == HAKIOS_CAMERA_APERTURE && c.a != p->iris && (c.a == 15 || c.a == 24) && c.b >= 4 && c.c >= UNITY && c.c <= MOST);
			const double before = (double)lines * gain, after = (double)c.b * c.c; assert(c.a == 24 ? after > 2.4 * before && after < 2.7 * before : before > 2.4 * after && before < 2.7 * after);
			p->iris = c.a; p->moves++; p->still = 3; for (int i = 0; i <= LATE; i++) { p->lines[i] = c.b; p->gain[i] = c.c; }
		}
	}
}
static void frames(struct phone *p, int n) { while (n-- > 0) frame(p); }
static void begin(struct phone *p, struct room room) {
	memset(p, 0, sizeof *p); isp_init(&p->isp); p->room = room;
	for (int i = 0; i <= LATE; i++) { p->lines[i] = 481; p->gain[i] = 64; }
	frames(p, 60);
}
static bool near(double a, double b, double by) { return a > b * (1 - by) && a < b * (1 + by); }

int main(void) {
	const struct room plain = { 0.2, 0.2, 0.2, 0, 0 }, lamp = { 0.1, 1.2, 0.02, 400, 1500 }, night = { 0.0002, 0.0002, 0.0002, 0, 0 }, noon = { 60, 60, 60, 0, 0 };
	const double target = 0.15 * WHITE;
	struct phone p, q; unsigned told; double was;

	/* by itself: as bright as before this round, said to be stable, and quiet */
	begin(&p, plain); assert(near(p.mean, target, 0.07) && p.isp.ae_stable && !p.isp.ae_at_limit);
	told = p.told; frames(&p, 100); assert(p.told == told);

	/* the slider: so many times as bright, in the third frame and not in the tenth, up and down and back */
	static const double steps[] = { 2, 4, 0.5, 0.25, 1.26, 1 };
	for (unsigned i = 0; i < sizeof steps / sizeof *steps; i++) {
		double most = 0.65 * WHITE, want = target * steps[i] > most ? most : target * steps[i];
		p.isp.bias = (float)steps[i]; frames(&p, 4);
		assert(near(p.mean, want, i == 1 ? 0.35 : 0.13));
		frames(&p, 40); assert(near(p.mean, want, 0.07) && p.isp.ae_stable);
	}
	/* drawn along: a little more with every frame, and every frame follows */
	for (int over = 9; over <= 14; over++) {
		was = p.mean;
		for (int i = 1; i <= over; i++) { p.isp.bias = (float)(1 + 3.0 * i / over); frame(&p); assert(p.mean >= was * 0.99); was = p.mean; }
		frames(&p, 3); assert(near(p.mean, 4 * target, 0.09)); frames(&p, 30); assert(near(p.mean, 4 * target, 0.07));
		p.isp.bias = 1; frames(&p, 40);
	}

	/* a lamp in the picture: held back for it, the slider still counts, and the picture does not go on getting brighter */
	begin(&p, lamp); was = p.mean; assert(was < target * 0.95);
	p.isp.bias = 2; frames(&p, 30); assert(p.mean > was * 1.5 && p.mean < was * 2.1); told = p.told; was = p.mean; frames(&p, 200); assert(near(p.mean, was, 0.02) && p.told <= told + 1);
	p.isp.bias = 1; frames(&p, 40); assert(p.mean < target * 0.95);

	/* the dark corner tapped: it comes up, and goes back with the window */
	begin(&p, lamp); was = p.spot;
	p.isp.ae_window[0] = 0.8f; p.isp.ae_window[1] = 0.8f; p.isp.ae_window[2] = 0.95f; p.isp.ae_window[3] = 0.95f;
	frames(&p, 40); assert(p.spot > was * 1.8 && p.isp.ae_stable && near(0.75 * p.spot + 0.25 * p.mean, target, 0.07)); frames(&p, 100);
	/* locked there: the light may change, the exposure does not; the slider does */
	p.isp.ae_locked = true; frames(&p, 5); told = p.told; q = p;
	p.room.wall *= 3; p.room.corner *= 3; frames(&p, 60); assert(p.told == told && p.isp.ae_stable && near(p.spot, 3 * q.spot, 0.01));
	p.isp.bias = 0.5; frames(&p, 5); assert(p.told == told + 1 && near(p.spot, 1.5 * q.spot, 0.03));
	p.isp.ae_locked = false; p.isp.bias = 1; memset(p.isp.ae_window, 0, sizeof p.isp.ae_window); p.isp.ae_window[2] = p.isp.ae_window[3] = 0.95f;
	frames(&p, 60); assert(p.told > told + 1 && p.isp.ae_stable);

	/* the sensor's ends: it says so, stops asking, and comes back at once */
	begin(&p, night); assert(p.isp.ae_at_limit && p.isp.ae_stable); told = p.told; frames(&p, 100); assert(p.told == told);
	p.room = plain; frames(&p, 60); assert(near(p.mean, target, 0.07) && !p.isp.ae_at_limit);
	begin(&p, noon); assert(p.isp.ae_at_limit && p.isp.ae_stable && p.lines[0] == 4); told = p.told; frames(&p, 100); assert(p.told == told);
	p.isp.bias = 0.5; frames(&p, 50); p.isp.bias = 1; p.room = plain; frames(&p, 80); assert(near(p.mean, target, 0.07));

	/* the iris: closed out of doors, open in a room, as bright before as after; never to and fro, whatever the light between */
	{ const struct room outdoors = { 5, 5, 5, 0, 0 }; begin(&p, outdoors); p.iris = 15; iris(&p, 40); assert(p.iris == 24 && p.moves == 1 && near(p.mean, target, 0.07));
	  iris(&p, 300); assert(p.moves == 1); p.room = plain; iris(&p, 200); assert(p.iris == 15 && p.moves == 2 && near(p.mean, target, 0.07)); iris(&p, 300); assert(p.moves == 2);
	  for (double light = 5; light > 0.05; light *= 0.93) { const unsigned moves = p.moves; const struct room r = { light, light, light, 0, 0 }; p.room = r; iris(&p, 400); assert(p.moves <= moves + 1); }
	  assert(p.iris == 15 && p.moves == 4);
	  /* locked, or with one aperture, or none known: left alone */
	  begin(&p, outdoors); p.iris = 15; p.isp.ae_locked = true; iris(&p, 200); assert(p.moves == 0); p.isp.ae_locked = false; p.iris = 0; iris(&p, 200); assert(p.moves == 0); }

	/* round 171: under a lamp of 50 Hz whole beats of it (434.8 lines here), the picture as bright as ever, no going to and fro */
	{ const double beat = 10e6 / 23000; double last = 0; unsigned kinds = 0;
	  for (double light = 2; light > 0.012; light *= 0.985) {
		const struct room r = { light, light, light, 0, 0 };
		if (last == 0) begin(&p, r); else p.room = r;
		frames(&p, 60); assert(p.isp.ae_stable && (p.isp.ae_at_limit || near(p.mean, target, 0.07)));
		const double lines = p.lines[0], beats = lines / beat, whole = (int)(beats + 0.5), off = beats > whole ? beats - whole : whole - beats;
		assert(lines < beat - 2 || off * beat < 2.5); assert((p.lines[0] & 1) == 0 && lines <= 3 * beat); assert(lines >= last - 2 || lines >= beat);
		kinds |= lines < beat - 2 ? 1u : 1u << (int)whole; last = lines; told = p.told; frames(&p, 30); assert(p.told == told);
	  }
	  assert(kinds == (1u | 2u | 4u | 8u));
	  /* and lighter again; at every light in between it settles */
	  for (double light = 0.012; light < 2; light *= 1.02) { const struct room r = { light, light, light, 0, 0 }; p.room = r; frames(&p, 60); told = p.told; frames(&p, 30); assert(p.told == told && p.isp.ae_stable); }
	  /* not minded: any number of lines, as before */
	  begin(&p, plain); p.isp.beat_ns = 0; p.room.wall = p.room.lamp = p.room.corner = 0.27; frames(&p, 60); const double b = p.lines[0] / beat, o = b - (int)b; assert(o * beat > 10 && o * beat < beat - 10); }

	/* a command that is lost is not waited for without an end */
	begin(&p, plain); p.lost = true; p.isp.bias = 2; frames(&p, 6); assert(p.told); p.lost = false; frames(&p, 60); assert(near(p.mean, 2 * target, 0.07));
	printf("the brightness: slider, lock, place tapped and the sensor's ends, right in 4 frames\n");
	return 0;
}
"""


def main():
    with tempfile.TemporaryDirectory() as d:
        for name, text in FAKES.items():
            (Path(d) / name).parent.mkdir(parents=True, exist_ok=True)
            (Path(d) / name).write_text(text, encoding="utf-8")
        source, exe = Path(d) / "t.c", Path(d) / "t"
        source.write_text(TEST, encoding="utf-8")
        subprocess.run(["cc", "-std=gnu11", "-O2", "-fno-math-errno", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", "-fsanitize=address,undefined", "-I", d,
                        "-I", str(ROOT / "userspace/camera27"), str(source), "-o", str(exe)], check=True)
        print(subprocess.run([str(exe)], check=True, capture_output=True, text=True).stdout.strip())


if __name__ == "__main__":
    main()
