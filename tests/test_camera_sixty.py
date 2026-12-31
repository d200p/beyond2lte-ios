#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Films of sixty frames a second (userspace/camera27/camera_sixty.h): when the kernel is asked for them, against a made-up one.

It is asked once and not with every frame, again after another sensor or another program, never of a sensor that cannot, never of a frame of every
pixel, and not for ever where nothing comes of it. What is said of a film is what the sensor gave and what was missed. The formats iOS is shown are
looked at as text: the stream's and the device's have the same name and rate, and only with the kernel's word for it.
"""
from pathlib import Path
import re
import runpy
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
CAMERA = ROOT / "userspace/camera27"
HEADER = (CAMERA / "camera_sixty.h").read_text(encoding="utf-8")
ISP = (CAMERA / "camera_isp.c").read_text(encoding="utf-8")
FAKES = runpy.run_path(str(ROOT / "tests/test_camera_isp.py"))["FAKES"]
TEST = r'''
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "b2l_cam_model.h"
#include HEADER
/* the kernel's side: what it was told, how many frames after it the frames are so, whether it hears at all */
static struct { uint32_t sensor, rate, was, late, asked; bool deaf; uint64_t seq, now; } k = { 1, 30, 30, 0, 0, false, 0, 1000 };
static struct hakios_camera_frame frame(bool whole) {
	struct b2l_cam_sensor s, is = b2l_cam_sensors[k.sensor]; struct hakios_camera_frame f; memset(&f, 0, sizeof f);
	if (k.late > 0 && --k.late == 0) k.was = k.rate;
	if (k.was == 60 && b2l_cam_fast_of(&s, k.sensor)) is = s;
	if (whole) assert(b2l_cam_whole_of(&is, k.sensor));
	f.sensor = k.sensor; f.whole = whole ? 2 : 1; f.frame_lines_min = is.frame_lines; f.line_ns = is.line_ns; k.now += (uint64_t)is.frame_lines * is.line_ns * 3 / 125; f.time = k.now; f.sequence = ++k.seq; return f; }
static void told(uint32_t rate) { if (rate == 0) return; k.asked++; if (k.deaf) return; assert((rate == 60 || rate == 30) && rate != k.rate); k.rate = rate; k.late = 3; }
static struct sixty q; static const uint32_t can = 1u << 1 | 1u << 3;
static void run(double most, unsigned frames) { for (unsigned i = 0; i < frames; i++) { const struct hakios_camera_frame f = frame(false); told(sixty_ask(&q, most, can, &f)); } }
int main(void) {
	/* the kernel's own sensors: a frame of the shorter length has room for its rows (the wide one counts four lines for each), and is sixty a second */
	struct b2l_cam_sensor s; assert(b2l_cam_fast_of(&s, B2L_CAM_WIDE) && s.frame_lines > 4 * s.height + s.margin && s.frame_lines * (uint64_t)s.line_ns / 1000 == 16659 && b2l_cam_fast_of(&s, B2L_CAM_ULTRA) && s.frame_lines > s.height && s.frame_lines * (uint64_t)s.line_ns / 1000 == 16656);
	assert(!b2l_cam_fast_of(&s, B2L_CAM_TELE) && !b2l_cam_fast_of(&s, B2L_CAM_FRONT) && !b2l_cam_fast_of(&s, 0) && !b2l_cam_fast_of(&s, 99));
	/* thirty: nothing is asked. Sixty: once; and it stays */
	run(30, 50); assert(k.asked == 0); run(60, 50); assert(k.asked == 1 && k.rate == 60); run(59.94, 50); assert(k.asked == 1); run(30, 50); assert(k.asked == 2 && k.rate == 30); run(24, 20); assert(k.asked == 2);
	/* a photograph in between: its frames say nothing of it */
	run(60, 20); assert(k.asked == 3); for (int i = 0; i < 6; i++) { const struct hakios_camera_frame f = frame(true); assert(sixty_ask(&q, 60, can, &f) == 0 && !sixty_is(&f)); } run(60, 20); assert(k.asked == 3);
	/* another sensor: the telephoto cannot and is not asked; back again; the ultra-wide can */
	k.sensor = 4; run(60, 30); assert(k.asked == 3); k.sensor = 1; run(60, 30); assert(k.asked == 3 && k.rate == 60); k.sensor = 3; run(60, 30); assert(k.asked == 3); k.sensor = 2; run(60, 20); assert(k.asked == 3);
	/* another program had the camera, and it is at thirty again: asked again */
	k.sensor = 1; k.rate = k.was = 30; run(60, 30); assert(k.asked == 4 && k.rate == 60);
	/* a kernel that has none, and one that does not do it: no more than so many times */
	run(30, 30); k.asked = 0; { const struct hakios_camera_frame f = frame(false); struct sixty other = { 0 }; for (int i = 0; i < 99; i++) assert(sixty_ask(&other, 60, 0, &f) == 0); }
	k.deaf = true; run(60, 11); assert(k.asked == 1); run(60, 1000); assert(k.asked == SIXTY_TRIES); run(30, 1); k.deaf = false; run(60, 30); assert(k.rate == 60);
	/* what is said: once a film; the sensor's own rate, and those that were not taken */
	double a = 0; unsigned missed = 9, times = 0; q = (struct sixty){ .wants = true }; for (unsigned i = 0; i < 900; i++) { if (i % 10 == 9) (void)frame(false); const struct hakios_camera_frame f = frame(false); (void)sixty_ask(&q, 60, can, &f); if (sixty_counts(&q, &f, 125 / 3.0, &a, &missed)) { times++; assert(i == 300); } }
	assert(times == 1 && a > 59.9 && a < 60.2 && missed == 30);
	k.rate = k.was = 30; q = (struct sixty){ 0 }; for (unsigned i = 0; i < 900; i++) { const struct hakios_camera_frame f = frame(false); (void)sixty_ask(&q, 30, can, &f); assert(!sixty_counts(&q, &f, 1, &a, &missed)); }
	puts("camera sixty a second tests passed"); return 0;
}
'''
# the exposure (isp_ae()) as the frame's shortest length changes in a room that is dim and already as bright as it should be
AE = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static char *test_getenv(const char *n) { (void)n; return NULL; }
#define getenv test_getenv
#include ISP
static struct isp isp; static struct hakios_camera_frame f; static struct isp_stats st; static unsigned told;
static double light(void) { return (double)f.exposure_lines * f.gain; }
static void run(unsigned frames, uint32_t least) { f.frame_lines_min = least; for (unsigned i = 0; i < frames; i++) { struct hakios_camera_command c;
	if (isp_ae(&isp, &f, &st, &c)) { told++; assert(c.command == HAKIOS_CAMERA_EXPOSURE); f.exposure_lines = c.a; f.gain = c.b; f.frame_lines = c.a + 48 > least ? c.a + 48 : least; } } }
static void room(uint32_t lines, uint32_t gain, bool locked) { isp_init(&isp); isp.beat_ns = 10e6; isp.digital = 1; isp.ae_locked = locked; memset(&f, 0, sizeof f); memset(&st, 0, sizeof st);
	f.sensor = 1; f.line_ns = 1318; f.margin = 48; f.exposure_lines = lines; f.gain = gain; f.gain_unity = 32; f.gain_max = 512; f.frame_lines = 25280; st.mean[0] = st.mean[1] = st.mean[2] = 0.15 * WHITE; told = 0; }
int main(void) {
	for (int locked = 0; locked < 2; locked++) {
		room(22760, 100, locked); const double was = light(); run(40, 25280); assert(told == 0 && f.exposure_lines == 22760);
		/* sixty: at once a whole beat of the lamps, in a frame of 12640, as bright as before; and then it rests */
		run(1, 12640); assert(told == 1 && f.exposure_lines == 7586 && f.frame_lines == 12640 && light() > was * 0.98 && light() < was * 1.02); run(40, 12640); assert(told == 1);
		/* thirty again: three beats and the gain of before */
		run(1, 25280); assert(told == 2 && f.exposure_lines == 22760 && f.gain < 104 && light() > was * 0.96 && light() < was * 1.02); run(40, 25280); assert(told == 2);
	}
	/* bright: the exposure is short anyway, and nothing is told */
	room(400, 32, false); run(20, 25280); run(20, 12640); run(20, 25280); assert(told == 0 && f.exposure_lines == 400);
	/* another lens's lines: that is no other rate */
	room(22760, 100, false); run(20, 25280); f.line_ns = 9092; f.exposure_lines = 3200; isp.asked = false; struct hakios_camera_command c; f.frame_lines_min = 3664; assert(!isp_ae(&isp, &f, &st, &c));
	puts("camera sixty a second: the exposure follows"); return 0;
}
'''
AE_BROKEN = [
    ("the exposure left as it is", "changed = changed || anew;", ""),
    ("shared out again and again", "isp->least_lines = f->frame_lines_min;\n", "isp->least_lines = isp->least_lines != 0 ? isp->least_lines : f->frame_lines_min;\n"),
    ("another lens taken for another rate", "isp->least_ns == f->line_ns && ", ""),
]
BROKEN = [
    ("asked with every frame", "(q->asked != 0 && ++q->waited < SIXTY_WAITS)", "false"),
    ("asked for ever", "q->asked >= SIXTY_TRIES || ", ""),
    ("asked of a sensor that cannot", "&& (can >> f->sensor & 1) != 0;", ";"),
    ("a photograph taken for thirty", "if (can == 0 || f->whole == 2) {", "if (can == 0) {"),
    ("never thirty again", "return wants ? 60 : 30;", "return 60;"),
    ("a kernel that has none asked", "if (can == 0 || f->whole == 2) {", "if (f->whole == 2) {\n\t\treturn 0;\n\t}\n\tif (can == 0) {\n\t\treturn 60;\n\t}\n\tif (false) {"),
    ("the missed ones not counted", "(unsigned)(f->sequence - q->sequence) - SIXTY_COUNTED", "0"),
    ("said again and again", "q->counted > SIXTY_COUNTED) {", "false) {"),
    ("thirty taken for sixty", "< 22000000", "< 42000000"),
]

if __name__ == "__main__":
    formats = (CAMERA / "camera_formats.c").read_text(encoding="utf-8")
    profile = (CAMERA / "camera27.c").read_text(encoding="utf-8")
    device = (CAMERA / "camera_device.c").read_text(encoding="utf-8")
    app = (ROOT / "userspace/b2l-camera-app.h").read_text(encoding="utf-8")
    kernel = (ROOT / "xnu-overlay/bsd/dev/b2l_camera.c").read_text(encoding="utf-8")
    # CMCapture looks for the stream's format by size, rate and SIFR (camera_formats.c): both sides say the same, of the back camera and the ultra-wide
    assert set(re.findall(r'\{ (\d), "Video-60 \(cut profile\)", 4224, 3024, 60, false, 0, 0, 0 \}', formats)) == {"1", "3"}
    assert "(hakios_camera_sixty() >> sensor & 1) == 0" in formats
    piece = profile[profile.index("if ((hakios_camera_sixty() >>"):]
    piece = piece[:piece.index("CFRelease(sixty);")]
    assert 'CFSTR("Video-60"), video' in piece and 'CFSTR("CaptureStreamFormat"), CFSTR("Video-60")' in piece and piece.count("60);") == 2
    # no preset has it: a program that says nothing gets thirty, as before
    assert "1080p60" not in profile[profile.index("AVCaptureSessionPresetPhoto\", \"AVCaptureSessionPresetHigh"):][:1400]
    assert "SYSCTL_PROC(_kern, OID_AUTO, b2l_camera_fast," in kernel and '"kern.b2l_camera_fast"' in device
    notice = re.search(r'#define SIXTY_NOTICE\s+("[^"]+")', HEADER).group(1)
    assert re.search(r'#define CAMERA_SIXTY_NOTICE\s+' + re.escape(notice), app)
    # not in the middle of a darker frame for a photograph, and after the exposure
    assert device.index("isp_ae(&isp, f, &st, &c)") < device.index("holds ? 0 : sixty_ask(") < device.index("isp_iris(&isp, f, &c)")
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)

        def made(name, text, *more):
            (tmp / f"{name}.h").write_text(text, encoding="utf-8")
            (tmp / f"{name}.c").write_text(TEST.replace("#include HEADER", f'#include "{name}.h"'), encoding="utf-8")
            subprocess.run(["cc", "-std=gnu11", "-O1", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", "-Wno-missing-field-initializers",
                            "-I", str(ROOT / "xnu-overlay/bsd/dev/camera"), "-I", str(CAMERA), "-I", str(tmp), *more, str(tmp / f"{name}.c"), "-o",
                            str(tmp / name)], check=True)
            return tmp / name

        subprocess.run([str(made("t", HEADER))], check=True)
        for i, (what, old, new) in enumerate(BROKEN):
            assert HEADER.count(old) == 1, (what, HEADER.count(old))
            assert subprocess.run([str(made(f"b{i}", HEADER.replace(old, new), "-Wno-error", "-w"))], capture_output=True).returncode != 0, f"not noticed: {what}"
        for name, text in FAKES.items():
            (tmp / "fake" / name).parent.mkdir(parents=True, exist_ok=True)
            (tmp / "fake" / name).write_text(text)

        def exposed(name, text):
            (tmp / f"{name}_isp.c").write_text(text, encoding="utf-8")
            (tmp / f"{name}.c").write_text(AE.replace("#include ISP", f'#include "{name}_isp.c"'), encoding="utf-8")
            subprocess.run(["cc", "-std=gnu11", "-O2", "-fno-math-errno", "-w", "-I", str(tmp / "fake"), "-I", str(CAMERA), "-I", str(tmp),
                            str(tmp / f"{name}.c"), "-o", str(tmp / name), "-lm"], check=True)
            return tmp / name

        subprocess.run([str(exposed("ae", ISP))], check=True)
        for i, (what, old, new) in enumerate(AE_BROKEN):
            assert ISP.count(old) == 1, (what, ISP.count(old))
            assert subprocess.run([str(exposed(f"a{i}", ISP.replace(old, new)))], capture_output=True).returncode != 0, f"not noticed: {what}"
        print(f"{len(BROKEN) + len(AE_BROKEN)} wrong ways to ask and to expose noticed")
