#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Live Photos (userspace/camera27/camera_live.h, camera_live.c).

What is reckoned: when they are offered, a frame of a quarter of the pixels, what is said of a film. And iOS's side, over a made-up CoreMedia:
the frame that waits is a copy that shares nothing with the graph's, with its times and what hung on it; no more of them than there is room for,
and each is given back; opened, it is itself; whatever is no picture goes to iOS's own code; it is on trial before the graph is built, once,
and what did not go well twice is not offered again.
"""
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
CAMERA = ROOT / "userspace/camera27"
PLAN = r'''
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include "THE_PLAN"
static unsigned at(const uint8_t *p, size_t stride, unsigned x, unsigned y) { const uint8_t *g = p + y * stride + x / 4 * 5; return (unsigned)g[x % 4] << 2 | (g[4] >> 2 * (x % 4) & 3); }
int main(void) {
	for (long mode = -1; mode < 4; mode++) for (int sound = 0; sound < 2; sound++) for (unsigned tries = 0; tries < 4; tries++) {
		const enum live_offer is = live_offer(mode, sound ? 'M' : 0, tries, 2);
		assert(is == (mode < 1 || mode > 2 ? LIVE_OFF : tries >= 2 ? LIVE_FELL : mode == 1 && !sound ? LIVE_NO_SOUND_YET : LIVE_OFFERED)); }
	/* each pixel the mean of its four, of the same colour: against the plain sum, noise and all, rows apart from one another too */
	enum { W = 48, H = 20, S = W / 4 * 5 + 3, S2 = 2 * W / 4 * 5 + 7 }; static uint8_t in[2 * H * S2], out[H * S], other[H * S]; srand(5);
	for (int round = 0; round < 40; round++) {
		for (size_t i = 0; i < sizeof in; i++) in[i] = round == 0 ? 255 : (uint8_t)(rand() >> 5); memset(out, 0xAB, sizeof out); memset(other, 0xAB, sizeof other);
		live_half(out, S, in, S2, W / 4, 0, H); for (unsigned i = 0; i < 5; i++) live_half(other, S, in, S2, W / 4, H * i / 5, H * (i + 1) / 5); assert(!memcmp(out, other, sizeof out));
		for (unsigned y = 0; y < H; y++) { for (unsigned x = 0; x < W; x++) { const unsigned X = x / 2 * 4 + x % 2, Y = y / 2 * 4 + y % 2, sum = at(in, S2, X, Y) + at(in, S2, X + 2, Y) + at(in, S2, X, Y + 2) + at(in, S2, X + 2, Y + 2);
			const unsigned want = (sum + 2) / 4 > 1023 ? 1023 : (sum + 2) / 4; assert(at(out, S, x, y) == want); } for (unsigned i = W / 4 * 5; i < S; i++) assert(out[y * S + i] == 0xAB); } }
	struct live_film m = { 0 }; for (int i = 0; i < 90; i++) if (i < 40 || i > 45) live_film_frame(&m, 100 + i / 30.0);
	assert(m.frames == 84 && m.last - m.first > 2.96 && m.last - m.first < 2.97 && m.gap > 0.23 && m.gap < 0.24);
	uint8_t a[60], b[60]; for (int i = 0; i < 60; i++) { a[i] = (uint8_t)i; b[i] = 200; } live_plane(b, 12, a, 10, 5); for (int y = 0; y < 5; y++) for (int x = 0; x < 12; x++) assert(b[y * 12 + x] == (x < 10 ? y * 10 + x : 200));
	memset(b, 200, 60); live_plane(b, 10, a, 10, 5); assert(!memcmp(a, b, 50) && b[50] == 200);
	puts("camera live photo plan tests passed"); return 0;
}
'''
PHONE = r'''
#include <assert.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
typedef int32_t OSStatus; typedef uint32_t OSType;
struct thing { int kind, refs; bool forever; char text[48]; long number; int pairs; struct thing *key[8], *value[8];
	size_t w, h; uint32_t format; uint8_t *bytes; int locked; struct thing *pool, *image, *shape; double pts; int live; };
typedef struct thing *CFTypeRef, *CFStringRef, *CFNumberRef, *CFDictionaryRef, *CFMutableDictionaryRef, *CVPixelBufferRef, *CVPixelBufferPoolRef, *CMSampleBufferRef, *CMVideoFormatDescriptionRef, *id; typedef const char *SEL; typedef void (*IMP)(void);
enum { STRING = 1, NUMBER, DICTIONARY, IMAGE, POOL, SAMPLE, SHAPE }; static int lives; static struct thing names[32];
static CFStringRef CFSTR(const char *s) { for (int i = 0; i < 32; i++) { if (names[i].kind == 0) { names[i].kind = STRING; names[i].forever = true; strcpy(names[i].text, s); } if (!strcmp(names[i].text, s)) return &names[i]; } abort(); }
#define K(name) (CFSTR(#name))
static CFStringRef kCVPixelBufferWidthKey, kCVPixelBufferHeightKey, kCVPixelBufferPixelFormatTypeKey, kCVPixelBufferIOSurfacePropertiesKey, kCVPixelBufferPoolAllocationThresholdKey;
enum { kCFNumberIntType = 9, kCVReturnSuccess = 0, noErr = 0, kCVPixelBufferLock_ReadOnly = 1, kCMAttachmentMode_ShouldPropagate = 1 }; static int kCFTypeDictionaryKeyCallBacks, kCFTypeDictionaryValueCallBacks;
static struct thing *new_thing(int kind) { struct thing *t = calloc(1, sizeof *t); t->kind = kind; t->refs = 1; lives++; return t; }
static CFTypeRef CFRetain(CFTypeRef t) { assert(t->kind && (t->forever || t->refs > 0)); t->refs++; return t; }
static void CFRelease(CFTypeRef t) { assert(t != NULL && t->kind); if (t->forever) return; assert(t->refs > 0); if (--t->refs) return;
	for (int i = 0; i < t->pairs; i++) { CFRelease(t->key[i]); CFRelease(t->value[i]); } if (t->pool) { t->pool->live--; CFRelease(t->pool); } if (t->image) CFRelease(t->image); if (t->shape) CFRelease(t->shape); assert(t->locked == 0); free(t->bytes); memset(t, 0, sizeof *t); free(t); lives--; }
static CFNumberRef CFNumberCreate(void *a, int type, const void *v) { (void)a; assert(type == kCFNumberIntType); struct thing *t = new_thing(NUMBER); t->number = *(const int *)v; return t; }
static int CFGetTypeID(CFTypeRef t) { return t->kind; } static int CFDictionaryGetTypeID(void) { return DICTIONARY; }
static CFTypeRef CFDictionaryGetValue(CFDictionaryRef d, CFTypeRef k) { for (int i = 0; i < d->pairs; i++) if (d->key[i] == k) return d->value[i]; return NULL; }
static void CFDictionarySetValue(struct thing *d, CFTypeRef k, CFTypeRef v) { CFRetain(v); for (int i = 0; i < d->pairs; i++) if (d->key[i] == k) { CFRelease(d->value[i]); d->value[i] = v; return; } assert(d->pairs < 8); CFRetain(k); d->key[d->pairs] = k; d->value[d->pairs++] = v; }
static CFDictionaryRef CFDictionaryCreate(void *a, const void **k, const void **v, long n, const void *x, const void *y) { struct thing *t = new_thing(DICTIONARY); (void)a, (void)x, (void)y; for (long i = 0; i < n; i++) CFDictionarySetValue(t, (CFTypeRef)k[i], (CFTypeRef)v[i]); return t; }
static CFMutableDictionaryRef CFDictionaryCreateMutable(void *a, long n, const void *x, const void *y) { (void)a, (void)n, (void)x, (void)y; return new_thing(DICTIONARY); }
static CFMutableDictionaryRef CFDictionaryCreateMutableCopy(void *a, long n, CFDictionaryRef d) { (void)n; return CFDictionaryCreate(a, (const void **)d->key, (const void **)d->value, d->pairs, 0, 0); }
/* pictures of two planes; the graph's have longer rows than ours */
static struct thing *image(size_t w, size_t h, uint32_t format, size_t more) { struct thing *t = new_thing(IMAGE); t->w = w; t->h = h; t->format = format; t->number = (long)(w + more); t->bytes = calloc(1, (w + more) * h * 3 / 2); return t; }
static int no_pool, no_buffer; static void CVPixelBufferRelease(CVPixelBufferRef p) { CFRelease(p); } static void CVPixelBufferPoolRelease(CVPixelBufferPoolRef p) { CFRelease(p); }
static int CVPixelBufferPoolCreate(void *a, CFDictionaryRef p, CFDictionaryRef d, CVPixelBufferPoolRef *out) { (void)a; assert(p == NULL); if (no_pool) return -1; struct thing *t = new_thing(POOL); assert(CFDictionaryGetValue(d, kCVPixelBufferIOSurfacePropertiesKey)->pairs == 0);
	t->w = (size_t)CFDictionaryGetValue(d, kCVPixelBufferWidthKey)->number; t->h = (size_t)CFDictionaryGetValue(d, kCVPixelBufferHeightKey)->number; t->format = (uint32_t)CFDictionaryGetValue(d, kCVPixelBufferPixelFormatTypeKey)->number; *out = t; return 0; }
static int CVPixelBufferPoolCreatePixelBufferWithAuxAttributes(void *a, CVPixelBufferPoolRef p, CFDictionaryRef d, CVPixelBufferRef *out) { (void)a; if (no_buffer || p->live >= CFDictionaryGetValue(d, kCVPixelBufferPoolAllocationThresholdKey)->number) return -6689; *out = image(p->w, p->h, p->format, 0); (*out)->pool = CFRetain(p); p->live++; return 0; }
static size_t CVPixelBufferGetWidth(CVPixelBufferRef p) { return p->w; } static size_t CVPixelBufferGetHeight(CVPixelBufferRef p) { return p->h; } static OSType CVPixelBufferGetPixelFormatType(CVPixelBufferRef p) { return p->format; } static size_t CVPixelBufferGetPlaneCount(CVPixelBufferRef p) { (void)p; return 2; }
static size_t CVPixelBufferGetDataSize(CVPixelBufferRef p) { return p->w * p->h * 3 / 2; } static size_t CVPixelBufferGetBytesPerRow(CVPixelBufferRef p) { return (size_t)p->number; } static void *CVPixelBufferGetBaseAddress(CVPixelBufferRef p) { return p->bytes; }
static int CVPixelBufferLockBaseAddress(CVPixelBufferRef p, unsigned long f) { (void)f; p->locked++; return 0; } static int CVPixelBufferUnlockBaseAddress(CVPixelBufferRef p, unsigned long f) { (void)f; assert(p->locked-- > 0); return 0; }
static void *CVPixelBufferGetBaseAddressOfPlane(CVPixelBufferRef p, size_t i) { assert(p->locked > 0 && i < 2); return p->bytes + (i ? (size_t)p->number * p->h : 0); } static size_t CVPixelBufferGetBytesPerRowOfPlane(CVPixelBufferRef p, size_t i) { (void)i; return (size_t)p->number; } static size_t CVPixelBufferGetHeightOfPlane(CVPixelBufferRef p, size_t i) { return i ? p->h / 2 : p->h; }
static void carry(struct thing *a, struct thing *b) { for (int i = 0; i < a->pairs; i++) CFDictionarySetValue(b, a->key[i], a->value[i]); } static void CVBufferPropagateAttachments(CVPixelBufferRef a, CVPixelBufferRef b) { carry(a, b); }
/* and what the graph gives round */
typedef struct { double at; } CMTime; typedef struct { CMTime presentationTimeStamp; } CMSampleTimingInfo; static int no_sample; static double CMTimeGetSeconds(CMTime t) { return t.at; }
static CVPixelBufferRef CMSampleBufferGetImageBuffer(CMSampleBufferRef s) { return s->image; } static CMTime CMSampleBufferGetPresentationTimeStamp(CMSampleBufferRef s) { return (CMTime){ s->pts }; } static OSStatus CMSampleBufferGetSampleTimingInfo(CMSampleBufferRef s, long i, CMSampleTimingInfo *t) { assert(i == 0); t->presentationTimeStamp.at = s->pts; return 0; }
static OSStatus CMVideoFormatDescriptionCreateForImageBuffer(void *a, CVPixelBufferRef p, CMVideoFormatDescriptionRef *out) { (void)a, (void)p; *out = new_thing(SHAPE); return 0; }
static OSStatus CMSampleBufferCreateReadyWithImageBuffer(void *a, CVPixelBufferRef p, CMVideoFormatDescriptionRef f, const CMSampleTimingInfo *t, CMSampleBufferRef *out) { (void)a; if (no_sample) return -1; *out = new_thing(SAMPLE); (*out)->image = CFRetain(p); (*out)->shape = CFRetain(f); (*out)->pts = t->presentationTimeStamp.at; return 0; }
static void CMPropagateAttachments(CMSampleBufferRef a, CMSampleBufferRef b) { carry(a, b); } static CFTypeRef CMGetAttachment(CMSampleBufferRef s, CFStringRef k, void *m) { (void)m; return CFDictionaryGetValue(s, k); } static void CMSetAttachment(CMSampleBufferRef s, CFStringRef k, CFTypeRef v, int m) { assert(m == 1); CFDictionarySetValue(s, k, v); }
/* the rest of the phone */
static uint64_t now_us = 1000000; static uint64_t test_clock(int c) { (void)c; return now_us * 1000; }
#define clock_gettime_nsec_np test_clock      /* a Mac has it already */
#undef CLOCK_UPTIME_RAW
#define CLOCK_UPTIME_RAW 8
#define QOS_CLASS_UTILITY 0x11  /* (on a Mac there is one already, of an enum) */
enum { NOTIFY_STATUS_OK = 0, DISPATCH_TIME_NOW = 0 }; static uint64_t notice = 9;
#define NSEC_PER_SEC 1000000000ull
static uint32_t notify_register_check(const char *n, int *t) { assert(!strcmp(n, "org.hakios.camera.live")); *t = 7; return 0; } static uint32_t notify_set_state(int t, uint64_t s) { assert(t == 7); notice = s; return 0; }
static void (*later)(void *); static uint64_t dispatch_time(uint64_t w, int64_t d) { return w + (uint64_t)d; } static int dispatch_get_global_queue(long q, unsigned long f) { (void)q; return (int)f; } static void dispatch_after_f(uint64_t w, int q, void *c, void (*f)(void *)) { (void)w, (void)q, (void)c; later = f; }
static long asked_mode = 1; static uint64_t scion_boot_arg_number(const char *n, uint64_t other) { assert(!strcmp(n, "cam_live") && other == 1); return (uint64_t)asked_mode; }
static unsigned tries; static int begun, ended; static bool trying; static unsigned hakios_camera_tries(uint32_t w) { assert(w == 5); return tries; } static void hakios_camera_try(uint32_t w, bool b) { assert(w == 5); if (b != trying) { trying = b; tries = b ? tries + 1 : 0; begun += b; ended += !b; } }
#define HAKIOS_CAMERA_TRY_LIVE 5
#define HAKIOS_CAMERA_TRIES 2
static char said[400]; static int says; void hakios_camera_say(const char *f, ...) __attribute__((format(printf, 1, 2))); void hakios_camera_say(const char *f, ...) { va_list a; va_start(a, f); vsnprintf(said, sizeof said, f, a); va_end(a); says++; }
#include "camera_live.h"
#include "THE_PHONE"
static int theirs; static struct thing jpeg; static CMSampleBufferRef original(id self, SEL s, CMSampleBufferRef f) { (void)self, (void)s, (void)f; theirs++; return &jpeg; }
static struct thing *graphs(int i, double pts) { struct thing *s = new_thing(SAMPLE), *d = new_thing(DICTIONARY), *m = new_thing(DICTIONARY), *v = new_thing(NUMBER); s->image = image(64, 48, '420f', 32); s->pts = pts; v->number = i;
	for (size_t n = 0; n < 96 * 72; n++) s->image->bytes[n] = (uint8_t)(n * 7 + (size_t)i); CFDictionarySetValue(d, CFSTR("Exposure"), v); CFDictionarySetValue(s, CFSTR("MetadataDictionary"), d); CFDictionarySetValue(s, CFSTR("AttachedMedia"), m); CFDictionarySetValue(s->image, CFSTR("Colour"), v); CFRelease(d); CFRelease(m); CFRelease(v); return s; }
static void same(struct thing *a, struct thing *b) { assert(a != b && a->image != b->image && a->pts == b->pts && b->image->w == 64 && b->image->h == 48 && b->image->format == a->image->format);
	for (size_t y = 0; y < 72; y++) assert(!memcmp(a->image->bytes + y * 96, b->image->bytes + y * 64, 64)); struct thing *x = CFDictionaryGetValue(a, CFSTR("MetadataDictionary")), *z = CFDictionaryGetValue(b, CFSTR("MetadataDictionary"));
	assert(z != NULL && x != z && CFDictionaryGetValue(z, CFSTR("Exposure")) == CFDictionaryGetValue(x, CFSTR("Exposure")) && CFDictionaryGetValue(b, CFSTR("AttachedMedia")) != NULL && CFDictionaryGetValue(b, CFSTR("AttachedMedia")) != CFDictionaryGetValue(a, CFSTR("AttachedMedia")) && CFDictionaryGetValue(b->image, CFSTR("Colour")) != NULL); }
int main(void) {
	kCVPixelBufferWidthKey = K(W); kCVPixelBufferHeightKey = K(H); kCVPixelBufferPixelFormatTypeKey = K(F); kCVPixelBufferIOSurfacePropertiesKey = K(I); kCVPixelBufferPoolAllocationThresholdKey = K(T);
	live_original_squeeze = (IMP)original; live_original_open = (IMP)original;
	/* whether: told once, the same to all */
	const struct { long mode; char sound; unsigned tries; bool is; } offers[] = { { 0, 'M', 0, false }, { 1, 0, 0, false }, { 2, 0, 0, true }, { 1, 'M', 2, false }, { 1, 'M', 1, true } };
	for (int i = 0; i < 5; i++) { live.decided = false; asked_mode = offers[i].mode; tries = offers[i].tries; says = 0; hakios_camera_live_decide(offers[i].sound); assert(hakios_camera_live() == offers[i].is && notice == offers[i].is && says == 1); }
	hakios_camera_live_decide(0); assert(hakios_camera_live() && says == 1); tries = 0; assert(!hakios_camera_live_runs());
	for (int i = 0; i < 3; i++) hakios_camera_live_asked(); assert(begun == 1 && tries == 1 && ended == 0);
	/* two seconds of them, each let go of when there are 45: every one of ours is another's no more */
	struct thing *wait[LIVE_FRAMES + 1]; int n = 0, before = 0; says = 0;
	for (int i = 0; i < 300; i++) { struct thing *f = graphs(i, i / 30.0); now_us += 33333; if (n == 45) { CFRelease(wait[0]); memmove(wait, wait + 1, sizeof wait - sizeof wait[0]); n--; }
		wait[n] = live_squeeze(NULL, "", f); assert(wait[n] != NULL && hakios_camera_live_runs()); same(f, wait[n++]); CFRelease(f); if (i == 58) assert(tries == 1 && says == 0); if (i == 59) assert(tries == 0 && ended == 1 && says == 1); if (i == 200) before = lives; if (i > 200) assert(lives == before); }
	assert(theirs == 0 && says == 1);
	/* no more than there is room for, and then again */
	for (int i = 0; i < 40; i++) { struct thing *f = graphs(i, 10 + i / 30.0), *w = live_squeeze(NULL, "", f); CFRelease(f); if (w == NULL) { assert(n == LIVE_FRAMES); break; } wait[n++] = w; } assert(n == LIVE_FRAMES && live.refused == 1);
	/* the film: the same ones, and one line about it, afterwards */
	for (int i = 0; i < n; i++) { struct thing *o = live_open(NULL, "", wait[i]); assert(o == wait[i] && o->refs == 2); CFRelease(o); CFRelease(wait[i]); if (i == 0) assert(begun == 2 && tries == 1 && later != NULL); }
	assert(says == 1); struct thing *f = graphs(1, 20), *w; w = live_squeeze(NULL, "", f); CFRelease(w); assert(says == 1); now_us += 1100000; w = live_squeeze(NULL, "", f); CFRelease(w); assert(says == 2 && strstr(said, "a film of 75 frames")); later(NULL); assert(tries == 0 && ended == 2);
	w = live_squeeze(NULL, "", f); CFRelease(w); assert(says == 2); now_us += 400000; assert(!hakios_camera_live_runs());
	/* what cannot be made is none, and nothing is left over */
	before = lives; no_sample = 1; assert(live_squeeze(NULL, "", f) == NULL); no_sample = 0; no_buffer = 1; assert(live_squeeze(NULL, "", f) == NULL); no_buffer = 0; assert(lives == before);
	f->image->w = 32; no_pool = 1; assert(live_squeeze(NULL, "", f) == NULL); no_pool = 0; w = live_squeeze(NULL, "", f); assert(w != NULL && w->image->w == 32); CFRelease(w); f->image->w = 64;
	/* no picture: iOS's own */
	struct thing *none = new_thing(SAMPLE); assert(live_squeeze(NULL, "", none) == &jpeg && live_open(NULL, "", none) == &jpeg && live_open(NULL, "", NULL) == &jpeg && theirs == 3); CFRelease(none); CFRelease(f);
	puts("camera live photo tests passed"); return 0;
}
'''
BROKEN_PLAN = [
    ("the neighbour's colour", "y / 2 * 4 + y % 2", "y * 2"),
    ("the lower bits lost", "low |= (uint8_t)((mean & 3) << 2 * k);", "low |= (uint8_t)((mean & 3) << k);"),
    ("offered without a sound", "mode == 1 && sound == 0 ?", "mode == 3 && sound == 0 ?"),
    ("a gap not seen", "m->gap = at - m->last > m->gap ? at - m->last : m->gap;\n", ""),
]
BROKEN_PHONE = [
    ("the graph's own frame kept", "\tto = live_buffer(from);\n", "\tto = (CVPixelBufferRef)CFRetain(from);\n"),
    ("what waits never given back", "\tif (to != NULL) {\n\t\tCVPixelBufferRelease(to);\n\t}\n", ""),
    ("as many as they like", "const int n = LIVE_FRAMES;", "const int n = 100000;"),
    ("the metadata shared", "\t\tlive_own(made, CFSTR(\"MetadataDictionary\"));\n", ""),
    ("what hung on it lost", "\t\tCMPropagateAttachments(frame, made);\n", ""),
    ("the colours lost", "\tCVBufferPropagateAttachments(from, to);\n", ""),
    ("opened and not kept", "return (CMSampleBufferRef)CFRetain(frame);", "return frame;"),
    ("a squeezed one opened as a picture", "frame == NULL || CMSampleBufferGetImageBuffer(frame) == NULL", "frame == NULL"),
    ("tried without being counted", "\t\thakios_camera_try(HAKIOS_CAMERA_TRY_LIVE, true);\n\t}\n}", "\t}\n}"),
    ("the trial never over", "live.kept == LIVE_LASTS", "live.kept == 0"),
    ("the app told what is not so", "notify_set_state(live.notice, live.offered)", "notify_set_state(live.notice, 1)"),
    ("another size put in the old pool", "live.pool == NULL || live.width != width ||", "live.pool == NULL ||"),
    ("a film told for every frame after it", "\t\tlive.film = (struct live_film){ 0 };\n", ""),
]


def main():
    flags = ["cc", "-std=gnu11", "-O1", "-Wall", "-Wextra", "-Wno-unused-function", "-Wno-multichar", "-pthread", "-I", str(CAMERA)]
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)

        def run(name, test, place, text, *more):
            (tmp / f"{name}.inc").write_text(text, encoding="utf-8")
            (tmp / f"{name}.c").write_text(test.replace(place, f"{name}.inc"), encoding="utf-8")
            subprocess.run([*flags, *more, "-I", str(tmp), str(tmp / f"{name}.c"), "-o", str(tmp / name)], check=True)
            return subprocess.run([str(tmp / name)], capture_output=bool(more and "-w" in more), timeout=30).returncode

        plan = (CAMERA / "camera_live.h").read_text(encoding="utf-8")
        phone = "\n".join("" if line.startswith("#include") else line for line in (CAMERA / "camera_live.c").read_text(encoding="utf-8").splitlines()) + "\n"
        phone = '#define LIVE_NOTICE "org.hakios.camera.live"\n' + phone
        assert f'"org.hakios.camera.live"' in (CAMERA / "camera_live_ios.h").read_text(encoding="utf-8")
        assert f'"org.hakios.camera.live"' in (ROOT / "userspace/b2l-camera-app.h").read_text(encoding="utf-8")
        assert run("plan", PLAN, "THE_PLAN", plan, "-Werror") == 0
        assert run("phone", PHONE, "THE_PHONE", phone, "-Werror") == 0
        for test, place, text, broken in ((PLAN, "THE_PLAN", plan, BROKEN_PLAN), (PHONE, "THE_PHONE", phone, BROKEN_PHONE)):
            for i, (what, old, new) in enumerate(broken):
                assert text.count(old) == 1, (what, text.count(old))
                assert run(f"b{len(place)}{i}", test, place, text.replace(old, new), "-w") != 0, f"not noticed: {what}"
        print(f"{len(BROKEN_PLAN) + len(BROKEN_PHONE)} ways to break it on purpose noticed")


if __name__ == "__main__":
    main()
