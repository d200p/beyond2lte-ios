#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""The darker frame a photograph asks for (userspace/camera27/camera_device.c, struct bracket).

A sensor that does what it is told two frames later, and a worker that is quick, or slow and misses frames. Whatever happens: the
photograph is made, soon, with one dark frame in it when one came; the exposure is afterwards what it was; no dark frame is
shown; nothing is asked for that nobody needs, and no memory is lost.
"""
from pathlib import Path
import runpy
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
CAMERA = ROOT / "userspace/camera27"
FAKES = runpy.run_path(str(ROOT / "tests/test_camera_isp.py"))["FAKES"]
device = (CAMERA / "camera_device.c").read_text(encoding="utf-8")
MADE = device[device.index("struct bracket {"):device.index("/*\n * What is done with a frame that has been read and measured")]
at = device.index("\tstruct past {")
PAST = device[at:device.index("} past;", at)] + "};\n"

TEST = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static char *test_getenv(const char *n) { (void)n; return NULL; }
#define getenv test_getenv
#define __thread
#include "camera_isp.c"
static int lives, wrote, no_memory; static struct hakios_camera_command last;
static void *test_malloc(size_t n) { if (no_memory) return NULL; lives++; return calloc(1, n); }
static void test_free(void *p) { if (p != NULL) { lives--; free(p); } }
static long test_write(int d, const void *p, size_t n);
static int hdr = 1; static int scion_boot_arg_number(const char *n, int other) { assert(strcmp(n, "cam_hdr") == 0); (void)other; return hdr; }
#define say(...) ((void)0)
#define malloc test_malloc
#define free test_free
#define write test_write
PAST
MADE
#undef malloc
#undef free
enum { LATE = 2 };
static uint32_t lines[LATE + 1], gain[LATE + 1];
static bool lost;
static long test_write(int d, const void *p, size_t n) {
	assert(d == 7 && n == sizeof last); memcpy(&last, p, n); assert(last.command == HAKIOS_CAMERA_EXPOSURE && last.a >= 4 && last.b >= 32); wrote++;
	if (!lost) { lines[LATE] = last.a; gain[LATE] = last.b; }
	return (long)n;
}
static void next(int frames) { while (frames-- > 0) for (int i = 0; i < LATE; i++) { lines[i] = lines[i + 1]; gain[i] = gain[i + 1]; } }

/* a photograph asked for in frame 3; misses: frames that pass unseen for each one seen. Gives after how many seen it was made */
static int photograph(struct isp *isp, unsigned bright, int misses, bool *dark, int *shown_dark) {
	struct past p = { 0 }; struct bracket b = { 0 }; struct isp_stats st; const size_t bytes = sizeof(struct hakios_camera_frame) + 8;
	uint8_t *buffer = test_malloc(bytes); bool wanted = false; int made = -1; const uint32_t l0 = 1000, g0 = 64;
	for (int i = 0; i <= LATE; i++) { lines[i] = l0; gain[i] = g0; }
	memset(&st, 0, sizeof st); st.bright = bright; *dark = false; *shown_dark = 0; wrote = 0;
	for (int i = 0; i < 40; i++) {
		struct hakios_camera_frame *f;
		if (buffer == NULL) { while (p.frames) test_free(p.frame[--p.frames]); test_free(p.dark); p.dark = NULL; b.step = BRACKET_NONE; no_memory = 0; buffer = test_malloc(bytes); }
		f = (void *)buffer; memset(f, 0, sizeof *f); f->exposure_lines = lines[0]; f->gain = gain[0]; f->gain_unity = 32; f->gain_max = 512; f->line_ns = 10000; f->sequence = i;
		next(1);
		if (i == 3) wanted = true;
		if (i == 6 && bright == 901) no_memory = 1;
		if (bracket_took(&b, &p, 7, &buffer, bytes)) { next(misses); continue; }
		*shown_dark += f->exposure_lines * f->gain < l0 * g0;
		{ const bool waits = bracket_goes(&b, &p, 7, isp, f, &st, wanted);
		  if (wanted && !waits) { wanted = false; made = i - 3; *dark = p.dark != NULL; if (*dark) { const struct hakios_camera_frame *d = (void *)p.dark; assert(d->exposure_lines * d->gain * 19 < l0 * g0 * 10); } } }
		next(misses);
	}
	assert(lines[0] == l0 && gain[0] == g0 && b.step == BRACKET_NONE && p.dark == NULL && !wanted);
	test_free(buffer); while (p.frames) test_free(p.frame[--p.frames]);
	assert(lives == 0);
	return made;
}
int main(void) {
	struct isp isp; bool dark; int shown, n;
	isp_init(&isp); isp.held = 1;
	for (int misses = 0; misses < 4; misses++) {
		n = photograph(&isp, 900, misses, &dark, &shown); printf("%d frames missed for each seen: made after %d, %s, %d commands\n", misses, n, dark ? "with a dark one" : "without", wrote);
		assert(dark && shown == 0 && n > 0 && n <= 4 && wrote == 2);
	}
	/* what AE has asked for and is not here yet is what is asked for again */
	isp.asked = true; isp.asked_lines = 1000; isp.asked_gain = 64; n = photograph(&isp, 900, 0, &dark, &shown); assert(dark && last.a == 1000 && last.b == 64); isp.asked = false;
	/* nothing white: at once, and nothing asked for; and with cam_hdr=0 */
	n = photograph(&isp, 300, 0, &dark, &shown); assert(n == 0 && !dark && wrote == 0);
	hdr = 0; n = photograph(&isp, 900, 0, &dark, &shown); assert(n == 0 && !dark && wrote == 0); hdr = 1;
	/* a sensor that does not hear: without, and not for ever */
	lost = true; n = photograph(&isp, 900, 0, &dark, &shown); assert(n > 0 && n <= 7 && !dark && shown == 0); lost = false;
	/* no memory for another buffer as the dark one comes */
	n = photograph(&isp, 901, 0, &dark, &shown); assert(n >= 0);
	puts("camera bracket tests passed");
	return 0;
}
'''
BROKEN = [
    ("the exposure not put back when no frame came between", "\tif (b->step == BRACKET_ASKED) {\n\t\t(void)write(device, &b->before, sizeof(b->before));\n\t}\n", ""),
    ("nor when one did", "\t\t(void)write(device, &b->before, sizeof(b->before));\n\t\tb->step = BRACKET_WAITS;\n", "\t\tb->step = BRACKET_WAITS;\n"),
    ("the dark one waited for without an end", "\t\tif (++b->waited < 5) {\n", "\t\tif (true) {\n"),
    ("the dark one kept for the next photograph", "\t\t\tfree(p->dark);\n\t\t\tp->dark = NULL;\n\t\t\tb->step = BRACKET_NONE;\n", "\t\t\tb->step = BRACKET_NONE;\n"),
]

if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        for name, text in FAKES.items():
            (tmp / "fake" / name).parent.mkdir(parents=True, exist_ok=True)
            (tmp / "fake" / name).write_text(text)
        flags = ["-std=gnu11", "-O1", "-fno-math-errno", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", "-Wno-unused-variable", "-Wno-unused-parameter", "-I", str(tmp / "fake"), "-I", str(CAMERA)]

        def made(name, text):
            (tmp / f"{name}.c").write_text(TEST.replace("PAST\n", PAST).replace("MADE\n", text))
            subprocess.run(["cc", *flags, str(tmp / f"{name}.c"), "-o", str(tmp / name)], check=True)
            return tmp / name

        subprocess.run([str(made("t", MADE))], check=True)
        for i, (what, old, new) in enumerate(BROKEN):
            assert MADE.count(old) == 1, (what, MADE.count(old))
            assert subprocess.run([str(made(f"b{i}", MADE.replace(old, new)))], capture_output=True).returncode != 0, f"not noticed: {what}"
        print(f"{len(BROKEN)} brackets broken on purpose noticed")
