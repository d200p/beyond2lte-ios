#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Photographs of every pixel (userspace/camera27/camera_whole.h).

A kernel that gives the viewfinder's frames or, when it is asked, every pixel's: it takes them as they come, late ones and failed ones
too. Whatever happens the viewfinder is asked for again and no memory is lost; the darker frame is the one that was asked for; a sensor
that gives something else than the scene is found out. And the photographs are made one after the other, in order, all of them.
"""
from pathlib import Path
import runpy
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
CAMERA = ROOT / "userspace/camera27"
FAKES = runpy.run_path(str(ROOT / "tests/test_camera_isp.py"))["FAKES"]
HEADER = (CAMERA / "camera_whole.h").read_text(encoding="utf-8")

TEST = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
static char *test_getenv(const char *n) { (void)n; return NULL; }
#define getenv test_getenv
#define __thread
#include "camera_isp.c"
#ifndef EAGAIN
#define EAGAIN 35
#endif
#undef errno
static int test_errno;
#define errno test_errno
#define pthread_setname_np(name) ((void)0)
static int lives, no_memory_at = -1, mallocs;
static void *test_malloc(size_t n) { if (mallocs++ == no_memory_at) return NULL; __atomic_add_fetch(&lives, 1, __ATOMIC_SEQ_CST); void *p = malloc(n); memset(p, 0xEE, n); return p; }
static void test_free(void *p) { if (p != NULL) { __atomic_sub_fetch(&lives, 1, __ATOMIC_SEQ_CST); free(p); } }
static long test_read(int d, void *p, size_t n); static long test_write(int d, const void *p, size_t n);
static int threads = 1, joined;
static int test_create(pthread_t *t, const void *a, void *(*f)(void *), void *c) { return threads ? pthread_create(t, a, f, c) : 35; }
#define malloc test_malloc
#define free test_free
#define read test_read
#define write test_write
#define pthread_create test_create
#define ssize_t long
#include HEADER
#undef malloc
#undef free
#undef read
#undef write
#undef pthread_create
#undef ssize_t
enum { W = 512, H = 384 };
static struct { bool whole, stuck, never, stays, garbage, other, dead; int eagain, shorter, late; double level; uint32_t lines[3], gain[3]; int ahead; uint32_t had_lines[4], had_gain[4]; int reads, whole_reads, told, asked_whole, asked_back; bool wide; } k;
static double scene(double u, double v) { return 40 + 300 * u * v + ((int)(u * 9) + (int)(v * 7)) % 2 * 160; }
static void fill(uint8_t *to, uint32_t w, uint32_t h, double level, bool whole) {
	struct hakios_camera_frame *f = (void *)to; memset(f, 0, sizeof *f); memcpy(f->magic, HAKIOS_CAMERA_MAGIC, 8);
	f->header_bytes = sizeof *f; f->width = w; f->height = h; f->stride = w / 4 * 5; f->format = 1; f->bayer = 1; f->black = 64; f->sensor = 1; f->whole = whole ? 2 : 1;
	f->line_ns = whole ? 2636 : 1318; f->exposure_lines = k.lines[0]; f->gain = k.gain[0]; f->gain_unity = 32; f->gain_max = 512; f->sequence = (uint64_t)k.reads; f->time = (uint64_t)k.reads * 1000 + 7;
	uint8_t *raw = to + sizeof *f; for (int i = 3; i > 0; i--) { k.had_lines[i] = k.had_lines[i - 1]; k.had_gain[i] = k.had_gain[i - 1]; } k.had_lines[0] = k.lines[0]; k.had_gain[0] = k.gain[0];
	/* (round 170: a sensor that does as it is told later than its frames say) */
	const int was = k.had_lines[k.ahead] != 0 ? k.ahead : 0; if (k.stuck) { k.had_lines[0] = 2500; k.had_gain[0] = 32; if (!whole) k.had_lines[0] = k.lines[0]; } const double light = level * k.had_lines[was] * f->line_ns / 13180000.0 * k.had_gain[was] / 32;
	for (uint32_t y = 0; y < h; y++) for (uint32_t x = 0; x < w; x += 4) {
		double v = k.garbage && whole ? (x * 7919 + y * 104729) % 700 : scene((x + 2.0) / w, (y + 0.5) / h) * light + 64; const int q = v > 1023 ? 1023 : (int)v;
		uint8_t *g = raw + (size_t)y * f->stride + x / 4 * 5; g[0] = g[1] = g[2] = g[3] = (uint8_t)(q >> 2); g[4] = (uint8_t)((q & 3) * 0x55); }
}
static long test_write(int d, const void *p, size_t n) {
	const struct hakios_camera_command *c = p; assert(d == 7 && n == sizeof *c); if (k.dead) return -1;
	if (c->command == HAKIOS_CAMERA_SENSOR) { assert(c->a == 1 && (c->b == 1 || c->b == ~0u)); k.whole = c->b == 1 && !k.never; k.asked_whole += c->b == 1; k.asked_back += c->b == ~0u; return (long)n; }
	assert(c->command == HAKIOS_CAMERA_EXPOSURE && c->c == 0 && c->a >= 4 && c->b >= 32); k.told++; if (!k.stays) { k.lines[2] = c->a; k.gain[2] = c->b; }
	return (long)n;
}
static uint8_t sent[sizeof(struct hakios_camera_frame) + 2 * W / 4 * 5 * 2 * H + 64];
static long test_read(int d, void *p, size_t n) {
	assert(d == 7); k.reads++; if (k.eagain > 0) { k.eagain--; test_errno = EAGAIN; return -1; }
	if (k.dead) { test_errno = 5; return -1; }
	const bool whole = k.whole; const uint32_t w = whole ? 2 * W : W, h = whole ? 2 * H : H; size_t bytes = sizeof(struct hakios_camera_frame) + (size_t)w / 4 * 5 * h;
	for (int i = 0; i <= k.late; i++) { for (int j = 0; j < 2; j++) { k.lines[j] = k.lines[j + 1]; k.gain[j] = k.gain[j + 1]; } }
	fill(sent, w, h, whole ? k.level : 1, whole); k.whole_reads += whole; if (k.other) ((struct hakios_camera_frame *)(void *)sent)->sensor = 2;
	if (k.shorter > 0) { k.shorter--; bytes -= 5; }
	bytes = bytes < n ? bytes : n; memcpy(p, sent, bytes); return (long)bytes;
}
static uint8_t *finder; static const struct hakios_camera_frame *ff;
static void begin(uint32_t gain) { memset(&k, 0, sizeof k); k.level = 1; for (int i = 0; i < 3; i++) { k.lines[i] = 5000; k.gain[i] = gain; } fill(finder, W, H, 32.0 / gain, false); for (int i = 0; i < 3; i++) k.lines[i] = 2500; k.level = 32.0 / gain; memset(k.had_lines, 0, sizeof k.had_lines); }
static bool take(const struct hakios_camera_command *dark, unsigned most, struct whole *o) {
	const bool got = whole_take(7, ff, finder + sizeof *ff, dark, most, NULL, o);
	assert(k.dead || (k.asked_whole == 1 && k.asked_back == 1 && !k.whole)); assert(got == (o->frames != 0) && (got || (o->why != NULL && o->dark == NULL)));
	for (unsigned i = 0; i < o->frames; i++) { const struct hakios_camera_frame *f = (void *)o->frame[i]; assert(f->whole == 2 && f->width == 2 * W && f->height == 2 * H && f->exposure_lines == 2500 && (i == 0 || f->sequence > ((struct hakios_camera_frame *)(void *)o->frame[i - 1])->sequence)); assert(o->frame[i][sizeof *f + 2 * W / 4 * 5 * 2 * H - 1] != 0xEE); }
	return got;
}
static void gone(struct whole *o) { whole_drop(o); assert(lives == 0 && o->frames == 0 && o->dark == NULL); }
static volatile int made[64], nmade, inside; static int slow;
static void make(void *c, struct photo *p) { assert(c == (void *)&slow && !inside); inside = 1; volatile unsigned long spin = 0; for (int i = 0; i < slow * 400000; i++) spin += i; made[nmade] = (int)p->asked_us; nmade = nmade + 1; inside = 0; }
static void one_by_one(size_t n, void *c, void (*w)(void *, size_t)) { while (n > 0) w(c, --n); }
int main(void) {
	struct whole o; const struct hakios_camera_command dark = { .command = HAKIOS_CAMERA_EXPOSURE, .a = 1250, .b = 32 };
	finder = malloc(sizeof *ff + W / 4 * 5 * H); ff = (void *)finder;
	/* the usual ones: as many as asked for, at the viewfinder's level or not, and the darker one at the end */
	for (unsigned most = 1; most < 9; most++) for (int with = 0; with < 2; with++) for (int late = 0; late < 3; late++) {
		begin(32); k.late = late; assert(take(with ? &dark : NULL, most, &o)); const unsigned want = most > ISP_MERGE_MOST ? ISP_MERGE_MOST : most;
		assert(o.why == NULL && o.level > 0.97f && o.level < 1.03f && o.apart < 0.05f && k.told == with);
		assert(late != 0 || o.frames == want); assert(o.frames >= (want > 1 ? want - 1 : 1));
		if (with) { const struct hakios_camera_frame *d = (void *)o.dark; assert(d != NULL && d->exposure_lines == 625 && d->gain == 32); } else assert(o.dark == NULL);
		assert(k.whole_reads <= (int)want + 3); gone(&o);
	}
	begin(32); k.level = 0.5; assert(take(NULL, 4, &o) && o.level > 1.9f && o.level < 2.1f && o.apart < 0.05f); gone(&o);
	begin(64); assert(take(NULL, 4, &o) && o.level > 0.95f && o.level < 1.05f); gone(&o);
	/* the sensor is later than its frames say: the one taken is the one that is darker, and one that never is is none */
	for (int ahead = 1; ahead < 4; ahead++) { begin(32); k.ahead = ahead; assert(take(&dark, 4, &o) && o.frames == 4 && o.early == (unsigned)ahead && o.dark != NULL);
		const struct hakios_camera_frame *a = (void *)o.frame[0], *d = (void *)o.dark; bool sure; const float seen = isp_lighter(a, o.frame[0] + sizeof *a, d, o.dark + sizeof *d, &sure); if (!(seen > 3.6f && seen < 4.4f)) printf("ahead %d early %u seen %d\n", ahead, o.early, (int)(100 * seen)); assert(seen > 3.6f && seen < 4.4f); gone(&o); }
	begin(32); k.ahead = 3; assert(take(&dark, 4, &o)); gone(&o); begin(32); k.stuck = true; assert(take(&dark, 4, &o) && o.frames == 4 && o.dark == NULL && o.early > 1 && k.reads < 12); gone(&o);
	/* the darker one does not come: without, and not for ever */
	begin(32); k.stays = true; assert(take(&dark, 4, &o) && o.frames == 4 && o.dark == NULL && k.reads < 12); gone(&o);
	/* what the kernel says while it changes over; a frame cut short; for ever */
	begin(32); k.eagain = 2; k.shorter = 1; assert(take(NULL, 4, &o) && o.frames == 4); gone(&o);
	begin(32); k.eagain = 1000; assert(!take(NULL, 4, &o) && !strcmp(o.why, "none came") && k.reads < 12); gone(&o);
	begin(32); k.never = true; assert(!take(NULL, 4, &o) && !strcmp(o.why, "the kernel gives the viewfinder's") && k.reads == 1); gone(&o);
	begin(32); k.other = true; assert(!take(NULL, 4, &o) && !strcmp(o.why, "no frame")); gone(&o);
	begin(32); k.dead = true; assert(!take(NULL, 4, &o)); gone(&o);
	/* not the scene: noise, black, all white where it is not */
	begin(32); k.garbage = true; assert(!take(NULL, 4, &o) && !strcmp(o.why, "it is not the viewfinder's scene") && k.whole_reads == 1); gone(&o);
	begin(32); k.level = 0; assert(!take(NULL, 4, &o)); gone(&o); begin(32); k.level = 20; (void)take(NULL, 4, &o); gone(&o);
	/* in the dark there is nothing to tell by */
	begin(32); memset(finder + sizeof *ff, 16, W / 4 * 5 * H); k.level = 0.004; assert(take(NULL, 6, &o) && o.level == 1 && o.frames == 6); gone(&o);
	/* round 177, at night: as long as they are asked for, none of the usual ones among them, and the one for the lamps after them */
	const struct night_plan night = { .ms = 26.36, .gain = 8, .digital = 1 }; const struct hakios_camera_command lamps = { .command = HAKIOS_CAMERA_EXPOSURE, .a = 5000, .b = 64 };
	for (int ahead = 0; ahead < 4; ahead++) for (int late = 0; late < 2; late++) { begin(512); k.late = late; k.ahead = ahead; for (int i = 0; i < 4; i++) { k.had_lines[i] = 2500; k.had_gain[i] = 512; }
		assert(whole_take(7, ff, finder + sizeof *ff, &lamps, 6, &night, &o) && o.why == NULL && o.frames >= 6u - late && o.dark != NULL && k.asked_back == 1 && !k.whole && k.told == 2);
		assert(o.level > 0.9f && o.level < 1.1f && o.apart < 0.1f);
		for (unsigned i = 0; i < o.frames; i++) { const struct hakios_camera_frame *a = (void *)o.frame[i], *z = (void *)o.frame[0]; bool sure; assert(a->exposure_lines == 10000 && a->gain == 256 && a->whole == 2);
			const float seen = isp_lighter(z, o.frame[0] + sizeof *z, a, o.frame[i] + sizeof *a, &sure); if (!(seen > 0.9f && seen < 1.1f)) printf("ahead %d late %d frame %u seen %d\n", ahead, late, i, (int)(100 * seen)); assert(seen > 0.9f && seen < 1.1f); }
		const struct hakios_camera_frame *d = (void *)o.dark, *z = (void *)o.frame[0]; bool sure; assert(d->exposure_lines == 2500 && d->gain == 64); const float seen = isp_lighter(z, o.frame[0] + sizeof *z, d, o.dark + sizeof *d, &sure); assert(seen > 12 && seen < 20); gone(&o); }
	begin(512); k.stays = true; assert(!whole_take(7, ff, finder + sizeof *ff, &lamps, 6, &night, &o) && k.reads < 18 && k.asked_back == 1); gone(&o);
	begin(512); k.garbage = true; assert(!whole_take(7, ff, finder + sizeof *ff, &lamps, 6, &night, &o) && !strcmp(o.why, "it is not the viewfinder's scene") && k.whole_reads == 1); gone(&o);
	for (int at = 0; at < 9; at++) { begin(512); mallocs = 0; no_memory_at = at; const bool got = whole_take(7, ff, finder + sizeof *ff, &lamps, 6, &night, &o); assert(got == (at >= 3)); assert(!got || o.frames == (at < 7 ? (unsigned)at - 1 : 6)); gone(&o); } no_memory_at = -1;
	/* for the film of a Live Photo: what the viewfinder would have shown then, each at its own time, and as many as there is memory for */
	for (int with = 0; with < 2; with++) { begin(32); k.level = with ? 0.5 : 1; assert(take(NULL, 4, &o)); struct whole_half h; whole_half(&h, &o, ff, one_by_one); assert(h.frames == 4);
		for (unsigned i = 0; i < 4; i++) { const struct hakios_camera_frame *a = (void *)h.frame[i], *n = (void *)o.frame[i]; bool sure; assert(a->whole == 1 && a->width == W && a->height == H && a->stride == ff->stride && a->header_bytes == sizeof *a);
			assert(a->sequence == n->sequence && a->time == n->time && a->gain == n->gain && a->exposure_lines == 5000); const float seen = isp_lighter(ff, finder + sizeof *ff, a, h.frame[i] + sizeof *a, &sure); assert(seen > h.level[i] * 0.96f && seen < h.level[i] * 1.04f); }
		whole_half_drop(&h); assert(h.frames == 0); gone(&o); }
	begin(32); assert(take(NULL, 4, &o)); ((struct hakios_camera_frame *)(void *)o.frame[2])->gain = 64; mallocs = 0; no_memory_at = 3; { struct whole_half h; whole_half(&h, &o, ff, one_by_one); assert(h.frames == 3 && h.level[2] < h.level[0] * 0.51f && h.level[2] > h.level[0] * 0.49f); whole_half_drop(&h);
		mallocs = 0; no_memory_at = 0; whole_half(&h, &o, ff, one_by_one); assert(h.frames == 0); } no_memory_at = -1; gone(&o);
	/* no memory, at each of them */
	for (int at = 0; at < 6; at++) { begin(32); mallocs = 0; no_memory_at = at; const bool got = take(&dark, 4, &o); assert(got == (at >= 2)); assert(!got || o.frames == (at < 4 ? (unsigned)at : 4)); gone(&o); } no_memory_at = -1;
	/* made in order, all of them, with a thread and without; a second time after its end */
	for (threads = 0; threads < 2; threads++) for (slow = 0; slow < 8; slow += 7) {
		struct photos q; photos_begin(&q, make, &slow); nmade = 0; photos_end(&q); photos_wait(&q, 0);
		for (int i = 0; i < 24; i++) { struct photo *p = test_malloc(sizeof *p); memset(p, 0, sizeof *p); p->whole.frame[0] = test_malloc(9); p->whole.frames = 1; p->whole.dark = test_malloc(3); p->asked_us = (uint64_t)i;
			photos_wait(&q, WHOLE_WAITING); assert(photos_left(&q) <= WHOLE_WAITING); photos_give(&q, p); if (i == 11) { photos_wait(&q, 0); assert(nmade == 12); photos_end(&q); assert(!q.there); } }
		photos_end(&q); assert(nmade == 24 && photos_left(&q) == 0 && lives == 0); for (int i = 0; i < 24; i++) assert(made[i] == i);
	}
	(void)joined; puts("camera whole photograph tests passed"); return 0;
}
'''
BROKEN = [
    ("the viewfinder not asked for again", "\tc = (struct hakios_camera_command){ .command = HAKIOS_CAMERA_SENSOR, .a = f->sensor, .b = ~0u };\n\t(void)write(device, &c, sizeof(c));\n", ""),
    ("whatever comes taken for the scene", "night == NULL && o->frames == 1 && !whole_like(o, f, raw)", "false"),
    ("the darker one among the others", "if (asked && whole_light(n)", "if (false && whole_light(n)"),
    ("its lines not this mode's", "(uint64_t)dark->a * f->line_ns / (first->line_ns != 0 ? first->line_ns : 1)", "(uint64_t)dark->a * (first->line_ns != 0)"),
    ("one that does not come waited for", "left != 0 && (o->frames", "(left != 0 || true) && (o->frames"),
    ("the viewfinder's frames taken for these", "if (n->whole != 2) {", "if (false) {"),
    ("a frame cut short taken", "\t\tif (got != (ssize_t)bytes) {\n\t\t\tcontinue;\n\t\t}\n", ""),
    ("the darker one's word taken for it", "if (seen > 0 && (double)", "if (seen > 1e9f && (double)"),
    ("a usual frame among the long ones", "if (n->exposure_lines < longer - longer / 4 || ", "if ("),
    ("a long one's word taken for it", "(seen > 0 && (double)seen * seen < said)) {\n\t\t\t\to->early +=", "false) {\n\t\t\t\to->early +="),
    ("the first one lost", "\tfree(usual);\n", ""),
    ("the last buffer lost", "\tfree(place);\n\tc = ", "\tc = "),
    ("a film's frame at the photograph's time", "\t\tmade->time = n->time;\n", ""),
    ("a film's frame darker than the others", "(float)(o->level * whole_light((const void *)o->frame[0]) / whole_light(n))", "1"),
    ("the lower rows of a film's frame left out", "rows * (piece + 1) / WHOLE_HALF_PIECES", "rows * piece / WHOLE_HALF_PIECES + 1"),
    ("the last photograph first", "for (last = &q->first; *last != NULL; last = &(*last)->next) {\n\t}\n\t*last = p;", "last = &q->first;\n\tp->next = *last;\n\t*last = p;"),
    ("what is left when it ends not made", "while (q->first == NULL && !q->ends)", "if (q->ends) {\n\t\t\tbreak;\n\t\t}\n\t\twhile (q->first == NULL && !q->ends)"),
]

if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        for name, text in FAKES.items():
            (tmp / "fake" / name).parent.mkdir(parents=True, exist_ok=True)
            (tmp / "fake" / name).write_text(text)
        flags = ["-std=gnu11", "-O1", "-fno-math-errno", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", "-Wno-unused-variable", "-Wno-unused-parameter", "-pthread", "-I", str(tmp / "fake"), "-I", str(CAMERA)]

        def made(name, text, *more):
            (tmp / f"{name}.h").write_text(text, encoding="utf-8")
            (tmp / f"{name}.c").write_text(TEST.replace("#include HEADER", f'#include "{name}.h"'), encoding="utf-8")
            subprocess.run(["cc", *flags, *more, "-I", str(tmp), str(tmp / f"{name}.c"), "-o", str(tmp / name)], check=True)
            return tmp / name

        subprocess.run([str(made("t", HEADER))], check=True)
        for i, (what, old, new) in enumerate(BROKEN):
            assert HEADER.count(old) == 1, (what, HEADER.count(old))
            try:
                code = subprocess.run([str(made(f"b{i}", HEADER.replace(old, new), "-Wno-error", "-w"))], capture_output=True, timeout=20).returncode
            except subprocess.TimeoutExpired:
                code = -1
            assert code != 0, f"not noticed: {what}"
        print(f"{len(BROKEN)} ways to take it broken on purpose noticed")
