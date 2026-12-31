#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Photographs at night (userspace/camera27/camera_night.h, camera_moon.c).

What is reckoned: when a scene is one for it, without flickering; that a photograph's frames never ask of a sensor what it cannot do, are as
bright as the viewfinder's or up to twice that, whole beats of a lamp long, and take less than the three seconds from where on the app offers
to stop them. And iOS's side, over a made-up CoreFoundation: CMCapture is told 0 and the wish is kept, the notices say what the camera does,
nobody is told who did not ask, nothing is lost, and with cam_night=0 every method answers what it always did.
"""
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
CAMERA = ROOT / "userspace/camera27"
PLAN = r'''
#include <assert.h>
#include <stdio.h>
#include "THE_PLAN"
int main(void) {
	struct night n = { 0 }; int changes = 0;
	/* from day to night and back, by a hundredth each: each state once, and in between what it was */
	double gain[700]; for (int i = 0; i < 700; i++) gain[i] = i == 0 ? 1 : gain[i - 1] * 1.007;
	for (int i = 0; i < 700; i++) { const int was = n.says; if (night_frame(&n, gain[i])) { changes++; assert(n.says == was + 1); } }
	assert(n.says == 2 && changes == 2);
	for (int i = 700; i-- > 0;) { const int was = n.says; if (night_frame(&n, gain[i])) { changes++; assert(n.says == was - 1); } }
	assert(n.says == 0 && changes == 4);
	/* a light that goes a tenth up and down where one state becomes the next, and one that is off for ten frames */
	n = (struct night){ 0 }; changes = 0; for (int i = 0; i < 900; i++) changes += night_frame(&n, NIGHT_SHOULD * (i % 2 ? 1.1 : 0.9)); assert(changes == 1 && n.says == 1);
	for (int i = 0; i < 40; i++) night_frame(&n, 40); assert(n.says == 2);
	for (int i = 0; i < 900; i++) assert(!night_frame(&n, NIGHT_SHOULD * (i % 40 < 20 ? 1.1 : 0.85)));
	for (int i = 0; i < 900; i++) assert(!night_frame(&n, i % 20 < 10 ? 1 : 40)); assert(!night_frame(&n, NIGHT_SHOULD * 0.8) && n.says == 2);
	for (int sensor = 0; sensor < 7; sensor++) for (int longest = 0; longest < 2; longest++) for (double light = 1; light < 9000; light *= 1.07) for (double lacks = 0; lacks < 9; lacks += 0.7)
		for (double most = 16; most < 63; most += 23) {
			struct night_plan p; const bool is = night_plan(&p, sensor, longest, light, lacks, most); const double lift = lacks < 1 ? 1 : lacks > 2 ? 2 : lacks, want = light * lift;
			if (sensor == 0 || sensor > 4) { assert(!is); continue; }
			if (!is) { assert(want < 70); continue; }
			assert(p.ms >= 60 && p.ms <= 400 && p.ms <= night_longest[sensor][longest] && p.ms / 10 == (int)(p.ms / 10) && p.gain >= 1 && p.gain <= most);
			assert(p.digital >= 1 && p.digital <= 4); const double made = p.ms * p.gain * p.digital; assert(made <= want * 1.0001 || p.digital == 1); assert(made > want * 0.85 || p.digital == 4); assert(made < want * 1.35);
			const double darker = p.light / (p.dark_ms * p.dark_gain); assert(darker > 7.9 && darker < 8.1 && p.dark_ms <= 50.1 && p.dark_gain >= 1 && p.dark_gain <= p.gain && p.dark_ms * 1e6 / 23088 > 8);
			assert(p.takes_ms < 3000 && p.takes_ms > 6 * p.ms + 300);
			struct night_plan other; if (longest) { assert(night_plan(&other, sensor, false, light, lacks, most) && other.takes_ms <= p.takes_ms && other.gain >= p.gain); }
			if (light >= 264) { assert(p.ms == night_longest[sensor][longest] || want < 400); if (!longest) assert(night_plan(&other, sensor, true, light, lacks, most) && other.takes_ms > p.takes_ms + 300); }
		}
	puts("camera night plan tests passed"); return 0;
}
'''
MOON = r'''
#include <assert.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
/* a CoreFoundation of four kinds of things, each counted */
typedef const void *CFTypeRef; typedef const struct thing *CFStringRef, *CFNumberRef, *CFDictionaryRef, *CFAllocatorRef; typedef struct thing *CFMutableDictionaryRef; typedef unsigned long CFTypeID;
struct thing { int kind, refs; bool forever; char text[64]; double number; int pairs; const struct thing *key[8], *value[8]; };
static int lives; static struct thing names[64]; static struct thing yes = { 4, 1, true, "", 1, 0, { 0 }, { 0 } }, no = { 4, 1, true, "", 0, 0, { 0 }, { 0 } };
#define kCFBooleanFalse ((CFTypeRef)&no)
#define kCFBooleanTrue ((CFTypeRef)&yes)
static CFStringRef CFSTR(const char *s) { for (int i = 0; i < 64; i++) { if (names[i].kind == 0) { names[i].kind = 1; names[i].forever = true; strcpy(names[i].text, s); } if (!strcmp(names[i].text, s)) return &names[i]; } abort(); }
enum { kCFNumberDoubleType = 1, kCFNumberIntType }; static int kCFTypeDictionaryKeyCallBacks, kCFTypeDictionaryValueCallBacks;
static struct thing *new_thing(int kind) { struct thing *t = calloc(1, sizeof *t); t->kind = kind; t->refs = 1; lives++; return t; }
static CFTypeRef CFRetain(CFTypeRef v) { struct thing *t = (struct thing *)v; assert(t->kind && (t->forever || t->refs > 0)); t->refs++; return v; }
static void CFRelease(CFTypeRef v) { struct thing *t = (struct thing *)v; assert(t != NULL && t->kind); if (t->forever) return; assert(t->refs > 0); if (--t->refs == 0) { for (int i = 0; i < t->pairs; i++) { CFRelease(t->key[i]); CFRelease(t->value[i]); } memset(t, 0, sizeof *t); free(t); lives--; } }
static CFNumberRef CFNumberCreate(CFAllocatorRef a, int type, const void *v) { struct thing *t = new_thing(2); (void)a; if (type == kCFNumberIntType) { int i; memcpy(&i, v, 4); t->number = i; } else memcpy(&t->number, v, 8); return t; }
static CFTypeID CFGetTypeID(CFTypeRef v) { return (CFTypeID)((const struct thing *)v)->kind; } static CFTypeID CFStringGetTypeID(void) { return 1; } static CFTypeID CFDictionaryGetTypeID(void) { return 3; }
static bool CFEqual(CFTypeRef a, CFTypeRef b) { return a == b; }
static CFTypeRef CFDictionaryGetValue(CFDictionaryRef d, CFTypeRef k) { assert(d->kind == 3); for (int i = 0; i < d->pairs; i++) if (d->key[i] == k) return d->value[i]; return NULL; }
static void CFDictionarySetValue(CFMutableDictionaryRef d, CFTypeRef k, CFTypeRef v) { CFRetain(v); for (int i = 0; i < d->pairs; i++) if (d->key[i] == k) { CFRelease(d->value[i]); d->value[i] = v; return; } assert(d->pairs < 8); CFRetain(k); d->key[d->pairs] = k; d->value[d->pairs++] = v; }
static CFDictionaryRef CFDictionaryCreate(CFAllocatorRef a, const void **k, const void **v, long n, const void *x, const void *y) { struct thing *t = new_thing(3); (void)a, (void)x, (void)y; for (long i = 0; i < n; i++) CFDictionarySetValue(t, k[i], v[i]); return t; }
static CFMutableDictionaryRef CFDictionaryCreateMutableCopy(CFAllocatorRef a, long n, CFDictionaryRef d) { (void)n; return (CFMutableDictionaryRef)CFDictionaryCreate(a, (const void **)d->key, (const void **)d->value, d->pairs, 0, 0); }
/* the runtime */
typedef struct thing *id; typedef const char *SEL; typedef id (*IMP)(id, SEL); static id weak_one; static bool device_there = true; static int device_refs = 1; static struct thing device = { 5, 1, true, "", 0, 0, { 0 }, { 0 } };
static SEL sel_registerName(const char *s) { return s; }
static id objc_storeWeak(id *at, id v) { *at = v; weak_one = v; return v; } static id objc_loadWeakRetained(id *at) { if (*at != NULL && device_there) { device_refs++; return *at; } return NULL; } static void objc_release(id v) { assert(v == &device && device_refs > 1); device_refs--; }
static id pool[64]; static int pooled; static id objc_autorelease(id v) { pool[pooled++] = v; return v; } static void drain(void) { while (pooled) CFRelease(pool[--pooled]); }
typedef int pthread_mutex_t; 
#define PTHREAD_MUTEX_INITIALIZER 0
static void pthread_mutex_lock(pthread_mutex_t *m) { assert(!*m); *m = 1; } static void pthread_mutex_unlock(pthread_mutex_t *m) { assert(*m); *m = 0; }
#define QOS_CLASS_USER_INITIATED 25
static void (*later[64])(void *); static int laters; static int dispatch_get_global_queue(int a, int b) { return a + b; } static void dispatch_async_f(int q, void *c, void (*f)(void *)) { (void)q; assert(c == NULL && laters < 64); later[laters++] = f; }
static void run_later(void) { for (int i = 0; i < laters; i++) later[i](NULL); laters = 0; }
static long arg_night = 1, arg_whole = 1; static long long scion_boot_arg_number(const char *n, long long d) { (void)d; return !strcmp(n, "cam_night") ? arg_night : !strcmp(n, "cam_whole") ? arg_whole : d; }
void hakios_camera_say(const char *f, ...) { (void)f; }
/* iOS's own methods, and what they were told */
static int posts, told_status, told_pairs, told_night = -1, own_wish, streamed; static double told_least, told_most; static bool told_flash;
static void post(id self, SEL s, id name, id payload) { assert(self == &device && !strcmp(s, "_postNotificationWithPayload:notificationPayload:")); if (name != CFSTR("StillImageSceneChanged")) { posts += 100; return; } posts++;
	const struct thing *scene = CFDictionaryGetValue(payload, CFSTR("DigitalFlashScene")), *times = CFDictionaryGetValue(scene, CFSTR("ExposureTimes")); assert(payload->pairs == 4 && scene->pairs == 2);
	told_status = (int)((const struct thing *)CFDictionaryGetValue(scene, CFSTR("Status")))->number; told_pairs = times->pairs; told_flash = ((const struct thing *)CFDictionaryGetValue(payload, CFSTR("FlashScene")))->number != 0;
	if (times->pairs) { told_least = ((const struct thing *)CFDictionaryGetValue(times, CFSTR("Min")))->number; told_most = ((const struct thing *)CFDictionaryGetValue(times, CFSTR("Max")))->number; } }
void moon_post(id self, SEL s, id name, id payload);
static void send(id self, SEL s, id a, id b) { moon_post(self, s, a, b); }
#define objc_msgSend send
static int wish(id s, SEL c) { (void)s, (void)c; return own_wish; } static bool ready(id s, SEL c) { (void)s, (void)c; return true; } static int status(id s, SEL c) { (void)s, (void)c; return 77; }
static struct thing own_times = { 3, 1, true, "", 0, 0, { 0 }, { 0 } }, own_ranges = { 3, 1, true, "", 0, 0, { 0 }, { 0 } }; static id times(id s, SEL c) { (void)s, (void)c; return &own_times; } static id ranges(id s, SEL c) { (void)s, (void)c; return &own_ranges; }
static int monitor(id s, SEL c, int a, int b, int d, int e) { (void)s, (void)c; assert(a == 1 && b == 2 && d == 3); told_night = e; return 5; } static void stream(id s, SEL c, int n) { (void)s, (void)c; streamed = n; }
#include "THE_MOON"
static double in(id d, const char *k) { return ((const struct thing *)CFDictionaryGetValue(d, CFSTR(k)))->number; }
int main(int argc, char **argv) {
	(void)argv; moon_original_wish = moon_original_moment = (IMP)wish; moon_original_ready = (IMP)ready; moon_original_status = (IMP)status; moon_original_times = (IMP)times; moon_original_monitor = (IMP)monitor; moon_original_post = (IMP)post; moon_original_ranges = (IMP)ranges; moon_original_stream = (IMP)stream;
	SEL posting = "_postNotificationWithPayload:notificationPayload:"; const void *k4[4] = { CFSTR("FlashScene"), CFSTR("HDRScene"), CFSTR("SISScene"), CFSTR("DigitalFlashScene") }; const void *none[1]; CFDictionaryRef empty = CFDictionaryCreate(NULL, none, none, 0, 0, 0); int zero = 0; CFNumberRef nought = CFNumberCreate(NULL, kCFNumberIntType, &zero);
	const void *k2[2] = { CFSTR("Status"), CFSTR("ExposureTimes") }, *v2[2] = { nought, empty }; CFDictionaryRef scene = CFDictionaryCreate(NULL, k2, v2, 2, 0, 0); const void *v4[4] = { &yes, &no, &no, scene }; CFDictionaryRef apples = CFDictionaryCreate(NULL, k4, v4, 4, 0, 0); const int had = lives;
	if (argc > 1) { /* off: every answer is iOS's own */
		arg_night = argc == 2 ? 0 : 1; arg_whole = argc == 2; own_wish = 2; assert(hakios_camera_night() == 0 && moon_wish(&device, "x") == 2 && moon_moment(&device, "x") == 2 && moon_ready(&device, "x") && moon_status(&device, "x") == 77 && moon_times(&device, "x") == &own_times && moon_ranges(&device, "x") == &own_ranges);
		assert(moon_monitor(&device, "x", 1, 2, 3, 4) == 5 && told_night == 4); moon_stream(&device, "x", 2); assert(streamed == 2); hakios_camera_night_says(2, 1, 2); assert(laters == 0 && hakios_camera_night_asked() == 0); moon_post(&device, posting, (id)CFSTR("StillImageSceneChanged"), (id)apples); assert(posts == 1 && told_status == 0 && lives == had); return 0; }
	/* nobody has asked: known, and nobody told */
	hakios_camera_night_says(2, 1.3, 2.8); assert(laters == 0 && moon_status(&device, "x") == 2); hakios_camera_night_says(0, 0, 0);
	id t = moon_times(&device, "x"); assert(t->pairs == 0); drain();
	/* somebody asks; iOS itself does not look for one */
	assert(moon_monitor(&device, "x", 1, 2, 3, 1) == 5 && told_night == 0 && laters == 0);
	hakios_camera_night_says(1, 1.3, 2.8); assert(laters == 1); run_later(); assert(posts == 1 && told_status == 1 && told_pairs == 2 && told_least == 1.3 && told_most == 2.8 && !told_flash && device_refs == 1 && lives == had);
	hakios_camera_night_says(1, 1.3, 2.8); assert(laters == 0); hakios_camera_night_says(2, 1.3, 2.8); hakios_camera_night_says(2, 1.3, 2.4); assert(laters == 2); run_later(); assert(posts == 3 && told_status == 2 && told_most == 2.4);
	t = moon_times(&device, "x"); assert(t->pairs == 2 && in(t, "Min") == 1.3 && in(t, "Max") == 2.4); drain();
	/* a notice of iOS's own keeps the night, and its own flash; another is as it was */
	moon_post(&device, posting, (id)CFSTR("StillImageSceneChanged"), (id)apples); assert(posts == 4 && told_status == 2 && told_flash && told_pairs == 2 && lives == had && apples->refs == 1 && CFDictionaryGetValue(apples, CFSTR("DigitalFlashScene")) == scene);
	moon_post(&device, posting, (id)CFSTR("StationaryStatusChanged"), (id)scene); assert(posts == 104 && scene->refs == 2);
	/* the photograph's wish: kept, and CMCapture told 0; its time */
	assert(hakios_camera_night_asked() == 0 && moon_ranges(&device, "x") == &own_ranges);
	own_wish = 1; assert(moon_wish(&device, "x") == 0 && hakios_camera_night_asked() == 1); t = moon_ranges(&device, "x"); assert(t->pairs == 1); id r = (id)CFDictionaryGetValue(t, CFSTR("WYSIWYG")); assert(in(r, "Min") == 1300 && in(r, "Max") == 1300); drain();
	own_wish = 2; assert(moon_moment(&device, "x") == 0 && hakios_camera_night_asked() == 2); t = moon_ranges(&device, "x"); r = (id)CFDictionaryGetValue(t, CFSTR("WYSIWYG")); assert(in(r, "Min") == 2400); drain();
	hakios_camera_night_says(0, 0, 0); assert(hakios_camera_night_asked() == 0 && moon_ranges(&device, "x") == &own_ranges); run_later(); assert(told_status == 0 && told_pairs == 0);
	hakios_camera_night_says(1, 1, 2); own_wish = 0; assert(moon_wish(&device, "x") == 0 && hakios_camera_night_asked() == 0 && moon_ranges(&device, "x") == &own_ranges); own_wish = 9; assert(moon_wish(&device, "x") == 0 && hakios_camera_night_asked() == 0);
	assert(!moon_ready(&device, "x")); moon_stream(&device, "x", 2); assert(streamed == 0);
	/* who asked has gone; nobody asks any more */
	run_later(); posts = 0; device_there = false; hakios_camera_night_says(2, 1, 2); run_later(); assert(posts == 0); device_there = true; assert(moon_monitor(&device, "x", 1, 2, 3, 0) == 5); hakios_camera_night_says(1, 1, 2); assert(laters == 0); moon_post(&device, posting, (id)CFSTR("StillImageSceneChanged"), (id)apples); assert(posts == 1 && told_status == 0);
	assert(moon_monitor(&device, "x", 1, 2, 3, 1) == 5 && laters == 1); run_later(); assert(posts == 2 && told_status == 1); drain(); assert(lives == had && device_refs == 1);
	puts("camera moon tests passed"); return 0;
}
'''
BROKEN_PLAN = [
    ("it goes to and fro", "NIGHT_SHOULD * NIGHT_BACK : NIGHT_SHOULD", "NIGHT_SHOULD : NIGHT_SHOULD"),
    ("one frame is enough", "if (n->frames < NIGHT_HOLDS)", "if (n->frames < 1)"),
    ("not in whole beats", "(double)(int)(want / NIGHT_BEAT_MS) * NIGHT_BEAT_MS", "want"),
    ("more gain than there is", "p->gain > most ? most : ", ""),
    ("as bright as day", "lacks > NIGHT_LIFT ? NIGHT_LIFT : ", ""),
    ("the time without the sensor's", "p->takes_ms = NIGHT_TURNS_MS + NIGHT_FIRST_MS + ", "p->takes_ms = "),
    ("more than the app waits for", "{ 160, 400 }", "{ 160, 480 }"),
    ("the lamps' frame as light as it comes", "p->dark_ms = p->light / NIGHT_DARK / p->dark_gain;", "p->dark_ms = NIGHT_DARK_MS;"),
]
BROKEN_MOON = [
    ("CMCapture told what was wished", "\tpthread_mutex_unlock(&moon.lock);\n\treturn 0;\n}", "\tpthread_mutex_unlock(&moon.lock);\n\treturn asked;\n}"),
    ("nobody asked, and told", "\t\tif (monitored) {\n\t\t\tmoon_tell_soon();\n\t\t}", "\t\tmoon_tell_soon();"),
    ("iOS looks for one itself", "flash, hdr, quality, 0);", "flash, hdr, quality, night);"),
    ("its own notice puts the moon out", "original(self, selector, name, (id)ours);", "original(self, selector, name, payload);"),
    ("a scene lost with each notice", "\tCFRelease(ours);\n\tCFRelease(scene);", "\tCFRelease(ours);"),
    ("the device held for good", "\tobjc_release(device);\n", ""),
    ("the time of the other kind", "asked == 2 ? moon.most : moon.least", "asked == 1 ? moon.most : moon.least"),
    ("told on the frames' own thread", "dispatch_async_f(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), NULL, moon_tell);", "moon_tell(NULL);"),
    ("off, and it answers still", "return hakios_camera_night() == 0 && (", "return ("),
    ("a time where there is no night", "(const void **)of, says != 0 ? 2 : 0, &kCFTypeDictionaryKeyCallBacks,\n\t    &kCFTypeDictionaryValueCallBacks);\n\tCFNumberRef status", "(const void **)of, 2, &kCFTypeDictionaryKeyCallBacks,\n\t    &kCFTypeDictionaryValueCallBacks);\n\tCFNumberRef status"),
]

if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        flags = ["-std=gnu11", "-O1", "-Wall", "-Wextra", "-Wno-unused-function", "-Wno-unused-variable", "-Wno-cast-function-type", "-I", str(CAMERA)]
        night = (CAMERA / "camera_night.h").read_text(encoding="utf-8")
        moon = (CAMERA / "camera_moon.c").read_text(encoding="utf-8")
        for line in ("CoreFoundation/CoreFoundation.h", "dispatch/dispatch.h", "objc/message.h", "objc/runtime.h", "pthread.h"):
            assert moon.count(f"#include <{line}>") == 1
            moon = moon.replace(f"#include <{line}>\n", "")
        moon = moon.replace('#include "scion_bootline.h"\n', "").replace('#include "camera_moon.h"\n', (CAMERA / "camera_moon.h").read_text(encoding="utf-8").replace("#include <objc/runtime.h>\n", ""))
        moon = "\n".join(line for line in moon.split("\n") if not line.startswith(("id objc_", "void objc_", "void hakios_camera_say")))

        def made(name, program, slot, text, *more):
            (tmp / f"{name}.h").write_text(text, encoding="utf-8")
            (tmp / f"{name}.c").write_text(program.replace(slot, f"{name}.h"), encoding="utf-8")
            subprocess.run(["cc", *flags, *more, "-I", str(tmp), str(tmp / f"{name}.c"), "-o", str(tmp / name)], check=True)
            return tmp / name

        def fails(program, *args):
            try:
                return subprocess.run([str(program), *args], capture_output=True, timeout=20).returncode != 0
            except subprocess.TimeoutExpired:
                return True

        subprocess.run([str(made("plan", PLAN, "THE_PLAN", night, "-Werror"))], check=True)
        program = made("moon", MOON, "THE_MOON", moon)
        for args in ([], ["off"], ["not", "every pixel"]):
            subprocess.run([str(program), *args], check=True)
        for i, (what, old, new) in enumerate(BROKEN_PLAN):
            assert night.count(old) == 1, (what, night.count(old))
            assert fails(made(f"p{i}", PLAN, "THE_PLAN", night.replace(old, new), "-w")), f"not noticed: {what}"
        for i, (what, old, new) in enumerate(BROKEN_MOON):
            assert moon.count(old) == 1, (what, moon.count(old))
            program = made(f"m{i}", MOON, "THE_MOON", moon.replace(old, new), "-w")
            assert fails(program) or fails(program, "off"), f"not noticed: {what}"
        print(f"{len(BROKEN_PLAN) + len(BROKEN_MOON)} nights broken on purpose noticed")
