#!/usr/bin/env python3
"""Round 148: the S10's microphones through the contrary of iOS's own filters (userspace/hakios-audio/b2l_mic_eq.h).

iOS's chain takes back what the iPhone's case does to each of its microphones, and did so to this phone's too. The
contrary, worked out from the filter that is on the phone, has to leave the two together flat; must be stable and
finite whatever is read; gives the same samples however a recording is cut into pieces; and the plug-in's own reader
of the file (with a made-up CoreFoundation) takes a missing, short or wrong one as no filter, and tries again.
The filters here are made up: none of iOS's numbers are in this tree.
"""
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
AUDIO = ROOT / "userspace/hakios-audio"
plugin = (AUDIO / "audio_plugin.c").read_text(encoding="utf-8")


def cut(text, first, last):
    a = text.index(first)
    return text[a:text.index(last, a)]


READER = cut(plugin, "static struct b2l_mic_eq mic_eq;", "static void\ncodec_open(void)")
# read before the first sample, never on the thread that has a deadline
assert "\tmic_filters_read();\n\tb2l_mic_eq_begin(&mic_eq);" in cut(plugin, "static void\ncodec_open(void)", "static void\ncodec_close(void)")
assert "mic_filters_read" not in cut(plugin, "static void\ncodec_read_pair(", "static void haptic_open(void);")

TEST = r'''
#include <assert.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include "b2l_mic_eq.h"
#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

static double level(const float *h, size_t n, double hz) {                     /* dB at this frequency */
 double re = 0, im = 0;
 for (size_t i = 0; i < n; i++) { re += h[i] * cos(2 * M_PI * hz / 48000 * (double)i); im -= h[i] * sin(2 * M_PI * hz / 48000 * (double)i); }
 return 10 * log10(re * re + im * im + 1e-30);
}
/* a cut around hz, as deep as iOS's: 15 taps by the window method's opposite, a cosine series fitted to the wanted curve */
static void cut_at(float h[15], double hz, double db, double wide) {
 for (int i = 0; i < 15; i++) {
  double s = 0;
  for (int k = 0; k < 240; k++) { const double f = (k + .5) * 100, x = (f - hz) / wide, g = pow(10, -db / 20 * exp(-x * x)); s += g * cos(2 * M_PI * f / 48000 * (i - 7)); }
  h[i] = (float)(s / 240 * (.54 + .46 * cos(M_PI * (i - 7) / 8.)));
 }
}

/* ---- a made-up CoreFoundation: the file is a line of text that says what tree it is ---- */
typedef const void *CFTypeRef; typedef const struct any *CFDataRef, *CFPropertyListRef; typedef const char *CFStringRef;
typedef unsigned long CFTypeID; typedef long CFIndex; typedef uint8_t UInt8; typedef uint32_t UInt32; typedef uint64_t UInt64;
struct any { CFTypeID type; const char *key[5]; const struct any *value[5]; UInt8 bytes[2048]; CFIndex size; };
static int alive;
#define CFSTR(s) s
#define kCFPropertyListImmutable 0
static CFTypeID CFGetTypeID(CFTypeRef o) { return ((const struct any *)o)->type; }
static CFTypeID CFDictionaryGetTypeID(void) { return 1; }
static CFTypeID CFDataGetTypeID(void) { return 2; }
static CFTypeRef CFDictionaryGetValue(CFTypeRef d, CFStringRef k) {
 const struct any *t = d; assert(t->type == 1);
 for (int i = 0; i < 5; i++) if (t->key[i] && !strcmp(t->key[i], k)) return t->value[i];
 return NULL;
}
static CFIndex CFDataGetLength(CFDataRef d) { assert(d->type == 2); return d->size; }
static const UInt8 *CFDataGetBytePtr(CFDataRef d) { return d->bytes; }
static CFDataRef CFDataCreate(void *a, const UInt8 *p, CFIndex n) { (void)a; struct any *d = calloc(1, sizeof *d); d->type = 2; memcpy(d->bytes, p, (size_t)n); d->size = n; alive++; return d; }
static void CFRelease(CFTypeRef o) { const struct any *t = o; if (t->type == 2) free((void *)(uintptr_t)t); alive--; }
static struct any filter[4], rate, all;
static CFPropertyListRef CFPropertyListCreateWithData(void *a, CFDataRef d, int how, void *f, void *e) {
 (void)a; (void)how; (void)f; (void)e; if (memcmp(d->bytes, "a list", 6)) return NULL; alive++; return &all;
}
static void set_errno(int e);
static const char *on_disk; static int opened, disk_error;
static int f_open(const char *path, int flags) { assert(!strcmp(path, "/Library/Audio/Tunings/AID8017/AU/aufx-firf-appl.plist") && !flags); if (disk_error) { set_errno(disk_error); return -1; } opened++; return 9; }
static ptrdiff_t f_read(int fd, void *p, size_t n) { assert(fd == 9 && n >= 64); memcpy(p, on_disk, strlen(on_disk)); return (ptrdiff_t)strlen(on_disk); }
static void f_close(int fd) { assert(fd == 9); opened--; }
static char told[512]; static int tellings;
__attribute__((__format__(__printf__, 1, 2))) static void say(const char *f, ...) { va_list a; va_start(a, f); assert(vsnprintf(told, sizeof told, f, a) < 199); va_end(a); tellings++; }
#undef O_RDONLY
#define O_RDONLY 0
#define open f_open
#define read f_read
#define close f_close
#define ssize_t ptrdiff_t
#undef errno
static int errno_;
#define errno errno_
static void set_errno(int e) { errno_ = e; }
#undef strerror
#define strerror(e) ((e) == 2 ? "no such file" : "another error")
@@READER@@
static void fill(struct any *o, const float *h, int n) { o->type = 2; o->size = 4 * n; for (int i = 0; i < n; i++) { uint32_t v; memcpy(&v, &h[i], 4); for (int k = 0; k < 4; k++) o->bytes[4 * i + k] = (UInt8)(v >> (24 - 8 * k)); } }

static int16_t in[2 * 6000], one[4 * 6000], cutup[4 * 6000];
int main(void) {
 static const double where[] = { 50, 200, 1000, 2000, 4000, 6000, 8000, 10000, 12000, 16000, 20000 };
 float h[300], a[B2L_MIC_EQ_TAPS], worst = 0;

 /* ---- cuts such as iOS's, and others: the two together are flat ---- */
 for (int hz = 7000; hz <= 13000; hz += 1000) for (int db = 0; db <= 18; db += 3) {
  cut_at(h, hz, db, 3500); assert(b2l_mic_eq_contrary(h, 15, a));
  for (size_t i = 0; i < sizeof where / sizeof where[0]; i++) { const float off = (float)fabs(level(h, 15, where[i]) + level(a, B2L_MIC_EQ_TAPS, where[i])); worst = off > worst ? off : worst; }
 }
 assert(worst < 0.6f);
 h[0] = 1; assert(b2l_mic_eq_contrary(h, 1, a) && fabsf(a[0] - 1) < 0.01f && fabsf(a[1]) < 1e-6f);       /* nothing done, nothing undone */
 /* a hole with no bottom: filled up to a point */
 h[0] = .5f; h[1] = .5f; assert(b2l_mic_eq_contrary(h, 2, a) && level(a, B2L_MIC_EQ_TAPS, 24000) < 36 && fabs(level(a, B2L_MIC_EQ_TAPS, 100)) < 0.3);
 /* what is no such filter: refused, and nothing written */
 for (int i = 0; i < 300; i++) h[i] = 0; a[0] = 42; assert(!b2l_mic_eq_contrary(h, 15, a) && !b2l_mic_eq_contrary(h, 0, a) && !b2l_mic_eq_contrary(h, 257, a));
 h[0] = 1; h[3] = NAN; assert(!b2l_mic_eq_contrary(h, 15, a)); h[3] = INFINITY; assert(!b2l_mic_eq_contrary(h, 15, a)); h[3] = 100; assert(!b2l_mic_eq_contrary(h, 15, a));
 h[3] = 0; h[0] = .1f; assert(!b2l_mic_eq_contrary(h, 15, a)); h[0] = 5; assert(!b2l_mic_eq_contrary(h, 15, a) && a[0] == 42);
 /* anything at all: refused, or something finite and not wild */
 uint32_t seed = 1; unsigned taken = 0;
 for (int n = 0; n < 20000; n++) {
  const size_t taps = 1 + n % 40;
  for (size_t i = 0; i < taps; i++) { seed = seed * 1664525u + 1013904223u; h[i] = (float)((int)(seed >> 16) % 2000 - 1000) / 700; }
  if (!b2l_mic_eq_contrary(h, taps, a)) continue;
  taken++; double sum = 0; for (unsigned i = 0; i < B2L_MIC_EQ_TAPS; i++) { assert(isfinite(a[i])); sum += fabsf(a[i]); } assert(sum < 65);
 }
 assert(taken > 2000);

 /* ---- the samples: however they are cut into pieces, whose they are, and never round the corner ---- */
 static struct b2l_mic_eq q; b2l_mic_eq_flat(&q);
 for (int i = 0; i < 12000; i++) { seed = seed * 1664525u + 1013904223u; in[i] = (int16_t)((int)(seed >> 16) % 4000 - 2000); }
 b2l_mic_eq_begin(&q); for (int i = 0; i < 6000; i += 500) b2l_mic_eq_run(&q, in + 2 * i, one + 4 * i, 500);
 for (int i = 0; i < 6000; i++) assert(one[4 * i] == in[2 * i] && one[4 * i + 1] == in[2 * i + 1] && one[4 * i + 2] == in[2 * i + 1] && one[4 * i + 3] == in[2 * i]);
 for (int c = 0; c < 4; c++) { cut_at(h, 8000 + 1000 * c, 15, 3500); assert(b2l_mic_eq_contrary(h, 15, q.taps[c])); }
 b2l_mic_eq_begin(&q); for (int i = 0; i < 6000; i += 500) b2l_mic_eq_run(&q, in + 2 * i, one + 4 * i, 500);
 b2l_mic_eq_begin(&q); for (int i = 0, n; i < 6000; i += n) { seed = seed * 1664525u + 1013904223u; n = 1 + (int)(seed >> 16) % 512; n = n > 6000 - i ? 6000 - i : n; b2l_mic_eq_run(&q, in + 2 * i, cutup + 4 * i, (unsigned)n); }
 assert(!memcmp(one, cutup, sizeof one) && !q.clipped && memcmp(one, in, 100));
 b2l_mic_eq_begin(&q); assert(q.line[0][0] == 0 && q.line[1][30] == 0 && q.taps[0][0] != 0);
 for (int i = 0; i < 512; i++) in[2 * i] = in[2 * i + 1] = i % 5 < 2 ? 32767 : -32768;
 b2l_mic_eq_run(&q, in, one, 512); assert(q.clipped > 100);
 { int most = 0, least = 0; for (int i = 0; i < 2048; i++) { most = one[i] > most ? one[i] : most; least = one[i] < least ? one[i] : least; } assert(most == 32767 && least == -32768); }

 /* ---- the file on the phone ---- */
 all = (struct any){ .type = 1, .key = { "44100", "48000" }, .value = { &filter[0], &rate } };
 rate = (struct any){ .type = 1, .key = { "3", "1", "2", "0" }, .value = { &filter[3], &filter[1], &filter[2], &filter[0] } };
 for (int c = 0; c < 4; c++) { cut_at(h, 8000 + 1000 * c, 15, 3500); fill(&filter[c], h, 15); assert(b2l_mic_eq_contrary(h, 15, q.taps[c])); }
#define FLAT(c) (mic_eq.taps[c][0] == 1 && mic_eq.taps[c][1] == 0)
 disk_error = 2; mic_filters_read(); assert(tellings == 1 && strstr(told, "0 of 4") && strstr(told, "no such file") && FLAT(0) && FLAT(3)); mic_filters_read(); assert(tellings == 1); disk_error = 0;
 on_disk = "rubbish"; mic_filters_read(); assert(FLAT(0) && !alive && !opened); on_disk = ""; mic_filters_read(); assert(FLAT(0) && !alive && !opened);
 on_disk = "a list"; all.key[1] = "96000"; mic_filters_read(); assert(FLAT(1)); all.key[1] = "48000"; all.value[1] = &filter[1]; mic_filters_read(); assert(FLAT(1));
 all.value[1] = &rate; filter[2].size = 0; mic_filters_read(); assert(!FLAT(0) && !FLAT(1) && FLAT(2) && !FLAT(3) && tellings == 1);           /* the ones that can be */
 filter[2].size = 2048; mic_filters_read(); assert(FLAT(2));                                                                                /* far too long: none */
 filter[2].size = 60; mic_filters_read(); assert(!memcmp(mic_eq.taps, q.taps, sizeof q.taps) && tellings == 2 && strstr(told, "4 of 4") && !alive && !opened);
 disk_error = 2; mic_filters_read(); assert(!memcmp(mic_eq.taps, q.taps, sizeof q.taps) && tellings == 2);                                   /* once is enough */
 printf("off by %u thousandths of a dB at most, %u of 20000 taken\n", (unsigned)(worst * 1000), taken);
 puts("PASS");
 return 0;
}
'''.replace("@@READER@@", READER)
with tempfile.TemporaryDirectory() as tmp:
    src, exe = Path(tmp) / "miceq.c", Path(tmp) / "miceq"
    src.write_text(TEST, encoding="utf-8")
    subprocess.run(["clang", "-std=gnu11", "-g", "-O1", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", "-Wno-pass-failed", "-fsanitize=address,undefined",
                    "-I", str(AUDIO), str(src), "-o", str(exe), "-lm"], check=True)
    run = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
    assert run.returncode == 0 and run.stdout.strip().endswith("PASS"), run.stdout + run.stderr[-2000:]
print("test_mic_eq: ok,", run.stdout.split("\n")[0])
