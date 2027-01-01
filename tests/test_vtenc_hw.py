#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Pictures to the phone's video codec block and back to VideoToolbox (userspace/b2l-vtenc-hw.c), run on a computer: the
device, the surfaces and the Apple frameworks are the test's own.

What is looked at: the client's settings as the device gets them (rate, limits, profile, colours, how often a key picture);
every reason for which the block is not used leaves nothing open and nothing behind; a picture's bytes as a film has them
(lengths, no header in them), its times, its marks, the description of the format; key pictures when the client's interval or
the client asks; a rate changed on the way; and whatever goes wrong with a picture before the session has counted it hands it
back, after that it is the session's error.

Round 177: HEVC the same way ("hvcC", units with a header of two bytes, no photograph); round 179: of ten bits, when the pictures and the
profile both are. And all that an H.264 session
gives the device and the client, CarPlay's among them, byte by byte as one number, against round 176's file.
"""
from pathlib import Path
import subprocess, tempfile
ROOT = Path(__file__).resolve().parents[1]
FAKES = {
    "CoreFoundation/CoreFoundation.h": r"""
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
typedef const void *CFStringRef, *CFDictionaryRef, *CFTypeRef, *CFAllocatorRef, *CFNumberRef, *CFArrayRef, *CFDataRef, *CFBooleanRef;
typedef void *CFMutableDictionaryRef;
typedef long CFIndex; typedef unsigned long CFTypeID; typedef unsigned char Boolean;
typedef struct { int unused; } CFDictionaryKeyCallBacks, CFDictionaryValueCallBacks;
extern const CFDictionaryKeyCallBacks kCFTypeDictionaryKeyCallBacks; extern const CFDictionaryValueCallBacks kCFTypeDictionaryValueCallBacks;
extern const CFBooleanRef kCFBooleanTrue, kCFBooleanFalse;
#define CFSTR(text) test_string(text)
CFStringRef test_string(const char *);
enum { kCFNumberDoubleType = 13, kCFStringEncodingUTF8 = 0x08000100 };
CFTypeID CFGetTypeID(CFTypeRef), CFNumberGetTypeID(void), CFArrayGetTypeID(void), CFBooleanGetTypeID(void), CFStringGetTypeID(void);
Boolean CFNumberGetValue(CFNumberRef, int, void *), CFBooleanGetValue(CFBooleanRef), CFStringGetCString(CFStringRef, char *, CFIndex, uint32_t);
CFIndex CFArrayGetCount(CFArrayRef); const void *CFArrayGetValueAtIndex(CFArrayRef, CFIndex);
CFDataRef CFDataCreate(CFAllocatorRef, const uint8_t *, CFIndex);
CFDictionaryRef CFDictionaryCreate(CFAllocatorRef, const void **, const void **, CFIndex, const CFDictionaryKeyCallBacks *, const CFDictionaryValueCallBacks *);
const void *CFDictionaryGetValue(CFDictionaryRef, const void *); void CFDictionarySetValue(CFMutableDictionaryRef, const void *, const void *);
void CFRelease(CFTypeRef);
""",
    "CoreMedia/CMTime.h": r"""
#pragma once
#include <stdint.h>
typedef struct { int64_t value; int32_t timescale; uint32_t flags; int64_t epoch; } CMTime;
extern const CMTime kCMTimeInvalid;
""",
    "CoreMedia/CMBlockBuffer.h": r"""
#pragma once
#include <CoreFoundation/CoreFoundation.h>
typedef void *CMBlockBufferRef; enum { kCMBlockBufferAssureMemoryNowFlag = 1 };
int CMBlockBufferCreateWithMemoryBlock(CFAllocatorRef, void *, size_t, CFAllocatorRef, const void *, size_t, size_t, uint32_t, CMBlockBufferRef *);
int CMBlockBufferGetDataPointer(CMBlockBufferRef, size_t, size_t *, size_t *, char **);
""",
    "CoreMedia/CMFormatDescription.h": "#pragma once\ntypedef const void *CMFormatDescriptionRef;\n",
    "CoreMedia/CMSampleBuffer.h": r"""
#pragma once
#include <CoreFoundation/CoreFoundation.h>
#include <CoreMedia/CMBlockBuffer.h>
#include <CoreMedia/CMFormatDescription.h>
#include <CoreMedia/CMTime.h>
typedef void *CMSampleBufferRef;
typedef struct { CMTime duration, presentationTimeStamp, decodeTimeStamp; } CMSampleTimingInfo;
int CMSampleBufferCreate(CFAllocatorRef, CMBlockBufferRef, Boolean, void *, void *, CMFormatDescriptionRef, CFIndex, CFIndex, const CMSampleTimingInfo *, CFIndex, const size_t *, CMSampleBufferRef *);
CFArrayRef CMSampleBufferGetSampleAttachmentsArray(CMSampleBufferRef, Boolean);
#define kCMSampleAttachmentKey_NotSync CFSTR("NotSync")
#define kCMSampleAttachmentKey_DependsOnOthers CFSTR("DependsOnOthers")
#define kCMSampleAttachmentKey_EarlierDisplayTimesAllowed CFSTR("EarlierDisplayTimesAllowed")
""",
    "CoreVideo/CVPixelBuffer.h": "#pragma once\n#include <CoreFoundation/CoreFoundation.h>\nCFTypeRef CVBufferCopyAttachment(void *, CFStringRef, void *);\nuint32_t CVPixelBufferGetPixelFormatType(void *);\n",
    "CoreVideo/CVPixelBufferIOSurface.h": "#pragma once\ntypedef struct test_surface *IOSurfaceRef;\nIOSurfaceRef CVPixelBufferGetIOSurface(void *);\n",
    "IOSurface/IOSurfaceRef.h": "#pragma once\nenum { kIOSurfaceLockReadOnly = 1 };\nuint32_t IOSurfaceGetID(IOSurfaceRef); int IOSurfaceLock(IOSurfaceRef, uint32_t, uint32_t *); int IOSurfaceUnlock(IOSurfaceRef, uint32_t, uint32_t *);\n",
    "dlfcn.h": "#pragma once\n#define RTLD_NOW 2\n#define RTLD_GLOBAL 8\nvoid *dlopen(const char *, int); void *dlsym(void *, const char *);\n",
    "errno.h": "#pragma once\nextern int test_errno;\n#define errno test_errno\nenum { ENOENT = 2, EIO = 5, EBUSY = 16, EINVAL = 22 };\n",
    "fcntl.h": "#pragma once\n#define O_RDWR 2\n#define O_CLOEXEC 0x1000000\nint test_open(const char *, int);\n#define open test_open\n",
    "unistd.h": "#pragma once\nint test_close(int);\n#define close test_close\n",
    "sys/ioctl.h": "#pragma once\nint test_ioctl(int, unsigned long, void *);\n#define ioctl test_ioctl\n",
    "sys/ioccom.h": "#pragma once\n#define _IO(g, n) (0x20000000u | (uint32_t)(g) << 8 | (n))\n#define _IOWR(g, n, t) (0xc0000000u | (uint32_t)sizeof(t) << 16 | (uint32_t)(g) << 8 | (n))\n",
}
TEST = r"""
#include <assert.h>
#include <stdlib.h>
#define malloc test_malloc
#define calloc test_calloc
#define free test_free
void *test_malloc(size_t); void *test_calloc(size_t, size_t); void test_free(void *);
#include "b2l-vtenc-hw.c"
#define SAME_AS_176 0xaf589fae733e50aaull
/* every byte the file gives to somebody else, in its order */
static uint64_t seen_all = 14695981039346656037ull;
static void note(const void *of, size_t n) { const uint8_t *b = of; for (size_t i = 0; i < n; i++) seen_all = (seen_all ^ b[i]) * 1099511628211ull; }
#undef malloc
#undef calloc
#undef free
int test_errno; static int blocks_live, refuse_memory;
void *test_malloc(size_t n) { if (refuse_memory && --refuse_memory == 0) return NULL; blocks_live++; return malloc(n); }
void *test_calloc(size_t n, size_t s) { if (refuse_memory && --refuse_memory == 0) return NULL; blocks_live++; return calloc(n, s); }
void test_free(void *p) { if (p) blocks_live--; free(p); }

/* ---- the frameworks' objects ---- */
enum { STRING = 1, NUMBER, ARRAY, BOOLEAN, DATA, DICTIONARY, SAMPLE, BLOCK, FORMAT };
struct object { int count, kind; double number; const char *text; uint8_t *bytes; long n; const struct object *key[8], *value[8]; CMSampleTimingInfo timing; };
static int alive;
const CFDictionaryKeyCallBacks kCFTypeDictionaryKeyCallBacks = { 0 }; const CFDictionaryValueCallBacks kCFTypeDictionaryValueCallBacks = { 0 };
static struct object yes = { .count = 1000, .kind = BOOLEAN, .number = 1 }, no = { .count = 1000, .kind = BOOLEAN };
const CFBooleanRef kCFBooleanTrue = &yes, kCFBooleanFalse = &no;
const CMTime kCMTimeInvalid = { 0, 0, 0, 0 };
static struct object *new_object(int kind) { struct object *o = calloc(1, sizeof(*o)); assert(o); o->count = 1; o->kind = kind; alive++; return o; }
CFStringRef test_string(const char *text) {
 static struct object strings[64]; static int n;
 for (int i = 0; i < n; i++) if (!strcmp(strings[i].text, text)) return &strings[i];
 assert(n < 64); strings[n] = (struct object){ .count = 1000, .kind = STRING, .text = text }; return &strings[n++];
}
static const void *keep(const void *any) { ((struct object *)(uintptr_t)any)->count++; return any; }
void CFRelease(CFTypeRef any) {
 struct object *o = (struct object *)(uintptr_t)any; assert(o && o->count > 0); if (--o->count) return;
 for (long i = 0; i < 8; i++) { if (o->key[i]) CFRelease(o->key[i]); if (o->value[i]) CFRelease(o->value[i]); }
 free(o->bytes); o->kind = 0; alive--; free(o);
}
CFTypeID CFGetTypeID(CFTypeRef o) { return (CFTypeID)((const struct object *)o)->kind; }
CFTypeID CFNumberGetTypeID(void) { return NUMBER; } CFTypeID CFArrayGetTypeID(void) { return ARRAY; }
CFTypeID CFBooleanGetTypeID(void) { return BOOLEAN; } CFTypeID CFStringGetTypeID(void) { return STRING; }
Boolean CFNumberGetValue(CFNumberRef o, int type, void *v) { assert(type == kCFNumberDoubleType); *(double *)v = ((const struct object *)o)->number; return 1; }
Boolean CFBooleanGetValue(CFBooleanRef o) { return ((const struct object *)o)->number != 0; }
Boolean CFStringGetCString(CFStringRef o, char *to, CFIndex room, uint32_t e) {
 const char *t = ((const struct object *)o)->text; assert(e == kCFStringEncodingUTF8); if ((CFIndex)strlen(t) >= room) return 0; strcpy(to, t); return 1; }
CFIndex CFArrayGetCount(CFArrayRef a) { return ((const struct object *)a)->n; }
const void *CFArrayGetValueAtIndex(CFArrayRef a, CFIndex i) { assert(i < ((const struct object *)a)->n); return ((const struct object *)a)->value[i]; }
static int refuse_data;
CFDataRef CFDataCreate(CFAllocatorRef a, const uint8_t *b, CFIndex n) { assert(!a); if (refuse_data) return NULL; struct object *o = new_object(DATA); o->bytes = malloc((size_t)n); memcpy(o->bytes, b, (size_t)n); o->n = n; return o; }
CFDictionaryRef CFDictionaryCreate(CFAllocatorRef a, const void **k, const void **v, CFIndex n, const CFDictionaryKeyCallBacks *kc, const CFDictionaryValueCallBacks *vc) {
 assert(!a && kc == &kCFTypeDictionaryKeyCallBacks && vc == &kCFTypeDictionaryValueCallBacks); struct object *o = new_object(DICTIONARY); o->n = n;
 for (long i = 0; i < n; i++) { o->key[i] = keep(k[i]); o->value[i] = keep(v[i]); } return o; }
const void *CFDictionaryGetValue(CFDictionaryRef d, const void *key) { const struct object *o = d; assert(o->kind == DICTIONARY); for (long i = 0; i < o->n; i++) if (o->key[i] == key) return o->value[i]; return NULL; }
void CFDictionarySetValue(CFMutableDictionaryRef d, const void *k, const void *v) { struct object *o = d; assert(o->kind == DICTIONARY && o->n < 8 && !CFDictionaryGetValue(d, k)); o->key[o->n] = keep(k); o->value[o->n++] = keep(v); }

/* ---- pictures ---- */
struct test_surface { uint32_t id; int locks; };
struct picture { struct test_surface *surface; const struct object *primaries, *transfer, *matrix; uint32_t kind; };
static struct test_surface surface = { 77, 0 }; static struct picture pic = { .surface = &surface }; static int lock_fails;
static int hevc; uint32_t CVPixelBufferGetPixelFormatType(void *p) { assert(hevc); return ((struct picture *)p)->kind; }        /* never asked for H.264 */
IOSurfaceRef CVPixelBufferGetIOSurface(void *p) { return ((struct picture *)p)->surface; }
CFTypeRef CVBufferCopyAttachment(void *p, CFStringRef key, void *mode) { const struct picture *q = p; assert(!mode);
 const struct object *o = key == test_string("CVImageBufferColorPrimaries") ? q->primaries : key == test_string("CVImageBufferTransferFunction") ? q->transfer : key == test_string("CVImageBufferYCbCrMatrix") ? q->matrix : (assert(!"a mark"), NULL);
 return o ? keep(o) : NULL; }
uint32_t IOSurfaceGetID(IOSurfaceRef s) { return s->id; }
int IOSurfaceLock(IOSurfaceRef s, uint32_t o, uint32_t *seed) { assert(o == 1 && !seed); if (lock_fails) return -1; s->locks++; return 0; }
int IOSurfaceUnlock(IOSurfaceRef s, uint32_t o, uint32_t *seed) { assert(o == 1 && !seed && s->locks > 0); s->locks--; return 0; }

/* ---- the device ---- */
static struct { int absent, taken, open_error, frame_error, no_key, garbage, opens, closes, live, frames, keys; struct b2l_mfc_enc_open o; struct b2l_mfc_enc_frame f; } dev;
static uint32_t vps_at;
/* VPS, SPS and PPS of a real film's kind: 0 0 3 in the twelve bytes that are copied */
static const uint8_t hevc_head[] = { 0, 0, 0, 1, 0x40, 1, 0x0c, 1, 0xff, 0xff, 1, 0x60, 0, 0, 3, 0, 0x90, 0, 0, 3, 0, 0, 3, 0, 0x78, 0x95, 0x98, 9,
 0, 0, 0, 1, 0x42, 1, 1, 1, 0x60, 0, 0, 3, 0, 0x90, 0, 0, 3, 0, 0, 3, 0, 0x78, 0xa0, 3, 0xc0, 0x80, 0x10, 0xe5, 0, 0, 0, 1, 0x44, 1, 0xc1, 0x72, 0xb4, 0x62, 0x40 };
static const uint8_t head[] = { 0, 0, 0, 1, 0x67, 100, 0, 40, 0xAC, 0, 0, 3, 1, 0, 0, 0, 1, 0x68, 0xEE, 0x3C, 0x80 };
int test_open(const char *path, int mode) {
 assert(mode == (O_RDWR | O_CLOEXEC)); dev.opens++; const int n = path[strlen(path) - 1] - '0'; assert(!strncmp(path, "/dev/b2l-mfc-enc", 16) && (n == 0 || n == 1) && strlen(path) == 17);
 if (dev.absent) { errno = ENOENT; return -1; } if (dev.taken & (1 << n)) { errno = EBUSY; return -1; } dev.live++; return 100 + n; }
int test_close(int fd) { assert(fd >= 100 && dev.live == 1); dev.live--; dev.closes++; return 0; }
int test_ioctl(int fd, unsigned long cmd, void *arg) {
 assert(fd >= 100 && dev.live == 1);
 { const uint32_t which = (uint32_t)cmd; note(&which, 4); }
 if (cmd == (unsigned long)B2L_MFC_ENC_OPEN) { struct b2l_mfc_enc_open *o = arg; dev.o = *o; note(o, sizeof(*o)); if (dev.open_error) { errno = dev.open_error; return -1; }
  if (hevc) { memcpy(o->header, hevc_head, sizeof(hevc_head)); o->header_bytes = dev.garbage == 1 ? 4 : sizeof(hevc_head); if (o->profile == B2L_MFC_ENC_HEVC10) o->header[35] = 2; if (dev.garbage == 4) o->header[vps_at] = 0x50; o->stream_room = 4096; return 0; }
  memcpy(o->header, head, sizeof(head)); o->header_bytes = dev.garbage == 1 ? 4 : sizeof(head); o->stream_room = 4096; return 0; }
 assert(cmd == (unsigned long)B2L_MFC_ENC_FRAME); struct b2l_mfc_enc_frame *f = arg; dev.f = *f; { struct b2l_mfc_enc_frame p = *f; p.stream = 0; note(&p, sizeof(p)); } assert(f->surface == 77 && surface.locks == !lock_fails);
 if (dev.frame_error) { f->error_code = 9; errno = dev.frame_error; return -1; }
 uint8_t *to = (uint8_t *)(uintptr_t)f->stream; const int key = f->key && !dev.no_key; uint32_t n = 0;
 if (hevc) { static const uint8_t mark[] = { 0, 0, 0, 1, 0x46, 1, 0x50 }, words[] = { 0, 0, 1, 0x4e, 1, 5, 1, 7, 0x80 }; memcpy(to, mark, 7); n = 7;
  if (key) { memcpy(to + n, hevc_head, sizeof(hevc_head)); n += sizeof(hevc_head); } memcpy(to + n, words, 9); n += 9;
  if (dev.garbage != 2) for (int i = 0; i < 2; i++) { const uint8_t s[] = { 0, 0, 1, key ? 0x26 : 0x02, 1, (uint8_t)(dev.frames + 4), 0, 0, 3, 1, 0x55, 0 }; memcpy(to + n, s, sizeof(s)); n += sizeof(s); }
  f->bytes = n; f->is_key = (uint32_t)key; dev.frames++; return 0; }
 /* a mark between pictures, the header again before a key one, notes, two slices: as an encoder may write them */
 static const uint8_t aud[] = { 0, 0, 0, 1, 9, 0x10 }, sei[] = { 0, 0, 1, 6, 5, 1, 7, 0x80 }; memcpy(to + n, aud, 6); n += 6;
 if (key) { memcpy(to + n, head, sizeof(head)); n += sizeof(head); } memcpy(to + n, sei, 8); n += 8;
 if (dev.garbage != 2) for (int i = 0; i < 2; i++) { const uint8_t s[] = { 0, 0, 1, key ? 0x65 : 0x41, 0x80, (uint8_t)(dev.frames + 4), 0, 0, 3, 1, 0x55, 0, 0 }; memcpy(to + n, s, sizeof(s)); n += sizeof(s); }
 f->bytes = dev.garbage == 3 ? 5000 : n; f->is_key = (uint32_t)key; dev.frames++; dev.keys += key; return 0; }

/* ---- CoreMedia and the session ---- */
static int refuse_block, refuse_sample, refuse_marks, enqueue_status, dequeue_status, emit_status, describe_status, emitted; static CMTime decode_to_give; static int given_decode;
static const struct object *last_sample, *last_format; static CMTime queued; static int queue;
int CMBlockBufferCreateWithMemoryBlock(CFAllocatorRef a, void *m, size_t n, CFAllocatorRef b, const void *c, size_t off, size_t len, uint32_t flags, CMBlockBufferRef *out) {
 assert(!a && !m && !b && !c && !off && len == n && flags == kCMBlockBufferAssureMemoryNowFlag); if (refuse_block == 1) return -12700; struct object *o = new_object(BLOCK); o->bytes = malloc(n); o->n = (long)n; *out = o; return 0; }
int CMBlockBufferGetDataPointer(CMBlockBufferRef b, size_t at, size_t *x, size_t *y, char **p) { assert(!at && !x && !y); if (refuse_block == 2) return -12701; *p = (char *)((struct object *)b)->bytes; return 0; }
int CMSampleBufferCreate(CFAllocatorRef a, CMBlockBufferRef b, Boolean ready, void *c, void *d, CMFormatDescriptionRef f, CFIndex n, CFIndex tn, const CMSampleTimingInfo *t, CFIndex sn, const size_t *s, CMSampleBufferRef *out) {
 assert(!a && ready && !c && !d && f == last_format && n == 1 && tn == 1 && sn == 1 && *s == (size_t)((struct object *)b)->n); if (refuse_sample) return -12731;
 struct object *o = new_object(SAMPLE); o->value[0] = keep(b); o->timing = *t; struct object *all = new_object(ARRAY); all->n = 1; all->value[0] = new_object(DICTIONARY); o->value[1] = all; *out = o; return 0; }
CFArrayRef CMSampleBufferGetSampleAttachmentsArray(CMSampleBufferRef s, Boolean make) { assert(make); return refuse_marks ? NULL : ((struct object *)s)->value[1]; }
static int the_session;
static int the_enqueue(void *s, CMTime t) { assert(s == &the_session); if (enqueue_status) return enqueue_status; queued = t; queue++; return 0; }
static int the_dequeue(void *s, CMTime *t) { assert(s == &the_session && queue == 1); queue--; if (dequeue_status) return dequeue_status; *t = given_decode ? decode_to_give : queued; return 0; }
static int the_describe(void *s, uint32_t codec, int32_t w, int32_t h, CFDictionaryRef e, CMFormatDescriptionRef *out) {
 if (hevc) { static const uint8_t hvcc[] = { 1, 1, 0x60, 0, 0, 0, 0x90, 0, 0, 0, 0, 0, 0x78, 0xf0, 0, 0xfc, 0xfd, 0xf8, 0xf8, 0, 0, 0x0f, 3, 0xa0, 0, 1, 0, 24 };
  const struct object *all = CFDictionaryGetValue(e, test_string("SampleDescriptionExtensionAtoms")), *called = CFDictionaryGetValue(e, test_string("FormatName")), *a = CFDictionaryGetValue(all, test_string("hvcC"));
  assert(s == &the_session && codec == 0x68766331u && w == 1920 && h == 1080 && !strcmp(called->text, "HEVC") && a->kind == DATA && a->n == 28 + 24 + 5 + 24 + 5 + 7);
  if (dev.o.profile == B2L_MFC_ENC_HEVC10) { uint8_t ten[28]; memcpy(ten, hvcc, 28); ten[1] = 2; ten[17] = ten[18] = 0xfa; assert(!memcmp(a->bytes, ten, 28)); last_format = new_object(FORMAT); *out = last_format; return 0; }
  assert(!memcmp(a->bytes, hvcc, 28));
  assert(!memcmp(a->bytes + 28, hevc_head + 4, 24) && !memcmp(a->bytes + 52, (const uint8_t[]){ 0xa1, 0, 1, 0, 24 }, 5) && !memcmp(a->bytes + 57, hevc_head + 32, 24) && !memcmp(a->bytes + 81, (const uint8_t[]){ 0xa2, 0, 1, 0, 7 }, 5) && !memcmp(a->bytes + 86, hevc_head + 60, 7));
  last_format = new_object(FORMAT); *out = last_format; return 0; }
 assert(s == &the_session && codec == 0x61766331u && w == 1920 && h == 1080); if (describe_status) return describe_status;
 const struct object *atoms = CFDictionaryGetValue(e, test_string("SampleDescriptionExtensionAtoms")), *name = CFDictionaryGetValue(e, test_string("FormatName")), *a = CFDictionaryGetValue(atoms, test_string("avcC"));
 assert(!strcmp(name->text, "H.264") && a->kind == DATA && ((const struct object *)e)->n == 2 && atoms->n == 1);
 static const uint8_t avcc[] = { 1, 100, 0, 40, 0xff, 0xe1, 0, 9, 0x67, 100, 0, 40, 0xAC, 0, 0, 3, 1, 1, 0, 4, 0x68, 0xEE, 0x3C, 0x80, 0xfd, 0xf8, 0xf8, 0 };
 note(a->bytes, (size_t)a->n);
 assert(a->n == (long)sizeof(avcc) && !memcmp(a->bytes, avcc, sizeof(avcc))); last_format = new_object(FORMAT); *out = last_format; return 0; }
static int the_emit(void *s, void *frame, int status, uint32_t flags, CMSampleBufferRef b) {
 assert(s == &the_session && frame == (void *)5 && !status && !flags && !surface.locks); if (last_sample) CFRelease(last_sample); last_sample = keep(b); emitted++; { const struct object *o = last_sample->value[0], *m = last_sample->value[1]->value[0]; note(o->bytes, (size_t)o->n); note(&last_sample->timing.presentationTimeStamp.value, 8); note(&last_sample->timing.decodeTimeStamp.value, 8);
  for (long i = 0; i < m->n; i++) { note(m->key[i]->text, strlen(m->key[i]->text)); note(&m->value[i]->number, 8); } } return emit_status; }
static const char *lacking = ""; static int toolbox_handle;
void *dlopen(const char *p, int m) { assert(m == (RTLD_NOW | RTLD_GLOBAL) && !strcmp(p, "/System/Library/Frameworks/VideoToolbox.framework/VideoToolbox")); return strcmp(lacking, "all") ? &toolbox_handle : NULL; }
void *dlsym(void *h, const char *n) { static const struct { const char *name; void *at; } known[] = { { "VTEncoderSessionEnqueuePresentationTimeStamp", the_enqueue }, { "VTEncoderSessionDequeueDecodeTimeStamp", the_dequeue }, { "VTEncoderSessionCreateVideoFormatDescription", the_describe }, { "VTEncoderSessionEmitEncodedFrame", the_emit } };
 assert(h == &toolbox_handle); for (int i = 0; i < 4; i++) if (!strcmp(n, known[i].name)) return strcmp(n, lacking) ? known[i].at : NULL; assert(!"a name"); return NULL; }

/* ---- the client ---- */
static struct { const char *key; const struct object *value; } asks[8]; static int nasks;
static void tell(const char *key, struct object *value) { for (int i = 0; i < nasks; i++) if (!strcmp(asks[i].key, key)) { asks[i].value = value; return; } asks[nasks].key = key; asks[nasks++].value = value; }
static struct object num[8]; static struct object *numb(int i, double v) { num[i] = (struct object){ .count = 1000, .kind = NUMBER, .number = v }; return &num[i]; }
static struct object *text(const char *t) { return (struct object *)(uintptr_t)test_string(t); }
static int ask(void *from, CFStringRef key, void *value) { assert(from == &nasks);
 for (int i = 0; i < nasks; i++) if (!strcmp(asks[i].key, ((const struct object *)key)->text)) { *(const void **)value = asks[i].value ? keep(asks[i].value) : NULL; return 0; } return -12900; }
static char why[200];
static struct b2l_hw *opened(void) { struct b2l_hw *hw = (hevc ? b2l_hw_open_hevc : b2l_hw_open)(&the_session, 1920, 1080, &pic, ask, &nasks, why, sizeof(why)); note(why, strlen(why)); return hw; }
static CMTime at(int64_t v) { return (CMTime){ v, 600, 1, 0 }; }
static uint32_t flags;
static int shown(struct b2l_hw *hw, int64_t t, const void *options, bool again) { flags = 9; return b2l_hw_frame(hw, (void *)5, &pic, at(t), at(20), options, &flags, again, why, sizeof(why)); }
static void fresh(void) { if (last_sample) CFRelease(last_sample); last_sample = NULL; memset(&dev, 0, sizeof(dev)); nasks = 0; pic = (struct picture){ .surface = &surface }; lacking = ""; memset(&vt, 0, sizeof(vt)); lock_fails = 0;
 refuse_data = refuse_memory = refuse_block = refuse_sample = refuse_marks = enqueue_status = dequeue_status = emit_status = describe_status = given_decode = emitted = queue = 0; assert(!alive && !blocks_live && !surface.locks); }
static void not_for_it(const char *said, int opens) { assert(!opened() && strstr(why, said) && !dev.live && dev.opens == opens && !alive && !blocks_live); fresh(); }
static const struct object *mark(const char *name) { return CFDictionaryGetValue(last_sample->value[1]->value[0], test_string(name)); }

/* round 177: a film in HEVC */
static void the_hevc(void) {
 struct b2l_hw *hw; hevc = 1; vps_at = 4;
 tell("AverageBitRate", numb(0, 8000000)); tell("ProfileLevel", text("HEVC_Main_AutoLevel")); tell("ExpectedFrameRate", numb(1, 30)); tell("Quality", numb(2, 0.5)); tell("H264EntropyMode", text("CAVLC")); pic.primaries = pic.transfer = pic.matrix = test_string("ITU_R_709_2");
 hw = opened(); assert(hw && dev.o.abi == 0x27000101u && dev.o.profile == B2L_MFC_ENC_HEVC && dev.o.level == 0 && dev.o.bitrate == 8000000 && !dev.o.constant && dev.o.fps == 30 && dev.o.primaries == 1 && strstr(why, "HEVC, level 0, 8000 kbit/s"));
 assert(shown(hw, 1000, NULL, false) == 0 && emitted == 1 && dev.f.key == 1);
 { static const uint8_t film[] = { 0, 0, 0, 6, 0x4e, 1, 5, 1, 7, 0x80, 0, 0, 0, 8, 0x26, 1, 4, 0, 0, 3, 1, 0x55 }; const struct object *b = last_sample->value[0]; assert(b->n == 10 + 2 * 12 && !memcmp(b->bytes, film, 22) && !memcmp(b->bytes + 22, film + 10, 12)); }
 assert(!mark("NotSync") && mark("DependsOnOthers") == &no && shown(hw, 1020, NULL, false) == 0 && !dev.f.key && mark("NotSync") == &yes && ((const struct object *)last_sample->value[0])->bytes[14] == 2);
 dev.garbage = 2; assert(shown(hw, 1040, NULL, false) == B2L_HW_NOT && strstr(why, "no picture in what came")); dev.garbage = 0; b2l_hw_close(hw); fresh();
 tell("ProfileLevel", text("HEVC_Main_4_1")); hw = opened(); assert(hw && dev.o.level == 41); b2l_hw_close(hw); fresh(); hw = opened(); assert(hw && dev.o.profile == B2L_MFC_ENC_HEVC); b2l_hw_close(hw); fresh();
 /* ten bits (round 179), for HDR: the pictures and the profile, or neither */
 for (int full = 0; full < 2; full++) { pic.kind = full ? 0x78663230 : 0x78343230; pic.primaries = pic.matrix = test_string("ITU_R_2020"); pic.transfer = test_string("ITU_R_2100_HLG"); tell("ProfileLevel", text("HEVC_Main10_AutoLevel")); tell("AverageBitRate", numb(0, 12000000));
  hw = opened(); assert(hw && dev.o.profile == B2L_MFC_ENC_HEVC10 && dev.o.primaries == 9 && dev.o.transfer == 18 && dev.o.matrix == 9 && strstr(why, "HEVC of ten bits, level 0, 12000 kbit/s")); assert(shown(hw, 1000, NULL, false) == 0 && emitted == 1); b2l_hw_close(hw); fresh(); }
 { static const char *const names[] = { "HEVC_Main_AutoLevel", "", "HEVC_Main42210_AutoLevel" }; for (int i = 0; i < 3; i++) { pic.kind = 0x78343230; tell("ProfileLevel", text(names[i])); not_for_it("of pictures of ten bits", 0); } }
 pic.kind = 0x78343230; dev.open_error = 6; tell("ProfileLevel", text("HEVC_Main10_AutoLevel")); not_for_it("does not take them (6)", 1);
 /* what stays with iOS's encoder: ten bits of eight, stills, a quality without a rate; a kernel that has it not; a header that is none */
 { static const char *const names[] = { "HEVC_Main10_AutoLevel", "HEVC_MainStill_AutoLevel", "HEVC_Main42210_AutoLevel", "HEVC_Main4228_AutoLevel", "HEVC_Monochrome_AutoLevel", "H264_High_AutoLevel" };
  for (int i = 0; i < 6; i++) { tell("ProfileLevel", text(names[i])); tell("AverageBitRate", numb(0, 8000000)); not_for_it(names[i], 0); } }
 tell("Quality", numb(0, 0.8)); not_for_it("a quality is asked for", 0); tell("AllowTemporalCompression", &no); not_for_it("every picture is to be a key one", 0);
 { struct object some = { .count = 1000, .kind = ARRAY, .n = 2 }; some.value[0] = numb(1, 750000); some.value[1] = numb(2, 1); tell("Quality", numb(0, 0.8)); tell("DataRateLimits", &some); hw = opened(); assert(hw && dev.o.constant); b2l_hw_close(hw); fresh(); }
 dev.open_error = EINVAL; not_for_it("does not take them (22)", 1); dev.open_error = EBUSY; not_for_it("does not take them (16)", 1); dev.garbage = 1; not_for_it("no description", 1);
 for (vps_at = 4; vps_at <= 60; vps_at += 28) { dev.garbage = 4; not_for_it("no description", 1); }          /* one of the three is not there */
 { uint8_t small[60], to[8]; const uint8_t slice[] = { 0, 0, 1, 2, 1 }, parameter[] = { 0, 0, 1, 0x40, 1 }; assert(b2l_hvcc(hevc_head, sizeof(hevc_head), small, sizeof(small)) == 0 && b2l_hevc_lengths(slice, 5, to) == 6 && to[4] == 2 && b2l_hevc_lengths(parameter, 5, NULL) == 0); }
 hevc = 0;
}

int main(void) {
 struct b2l_hw *hw; struct object limits = { .count = 1000, .kind = ARRAY, .n = 4 };
 /* the car: a limit of 750,000 bytes in any second, 12 Mbit/s in a tenth of one, 5 Mbit/s the mean, 60 a second */
 limits.value[0] = numb(0, 750000); limits.value[1] = numb(1, 1); limits.value[2] = numb(2, 150000); limits.value[3] = numb(3, 0.1);
 tell("AverageBitRate", numb(4, 5000000)); tell("DataRateLimits", &limits); tell("ExpectedFrameRate", numb(5, 59.94)); tell("ProfileLevel", text("H264_High_AutoLevel"));
 tell("ColorPrimaries", text("ITU_R_709_2")); tell("TransferFunction", text("ITU_R_709_2")); pic.matrix = test_string("ITU_R_601_4"); tell("AllowTemporalCompression", &yes);
 hw = opened(); assert(hw && dev.live == 1 && dev.o.abi == B2L_MFC_ENC_ABI && dev.o.surface == 77 && dev.o.width == 1920 && dev.o.height == 1080 && dev.o.bitrate == 5000000 && dev.o.constant == 1);
 assert(dev.o.fps == 60 && dev.o.profile == 2 && dev.o.level == 0 && dev.o.primaries == 1 && dev.o.transfer == 1 && dev.o.matrix == 6 && strstr(why, "high, level 40, 5000 kbit/s (a limit), 60 a second"));
 /* its first picture, whole */
 assert(shown(hw, 1000, NULL, false) == 0 && flags == 0 && emitted == 1 && dev.f.key == 1 && dev.f.ms == 0 && dev.f.bitrate == 0);
 { static const uint8_t film[] = { 0, 0, 0, 4, 6, 5, 1, 7 }; const struct object *b = last_sample->value[0]; assert(b->n == 9 + 2 * 12 && b->bytes[3] == 5 && !memcmp(b->bytes + 4, film + 4, 4) && b->bytes[8] == 0x80);
   static const uint8_t slice[] = { 0, 0, 0, 8, 0x65, 0x80, 4, 0, 0, 3, 1, 0x55 }; assert(!memcmp(b->bytes + 9, slice, 12) && !memcmp(b->bytes + 21, slice, 12)); }
 assert(last_sample->timing.presentationTimeStamp.value == 1000 && last_sample->timing.decodeTimeStamp.value == 1000 && last_sample->timing.duration.value == 20);
 assert(!mark("NotSync") && mark("DependsOnOthers") == &no && mark("EarlierDisplayTimesAllowed") == &no);
 /* the next leans on it, a sixtieth later; a time to decode after the picture's own is not passed on, one before is */
 given_decode = 1; decode_to_give = at(1011); assert(shown(hw, 1010, NULL, false) == 0 && !dev.f.key && dev.f.ms == 17 && last_sample->timing.decodeTimeStamp.flags == 0);
 assert(mark("NotSync") == &yes && mark("DependsOnOthers") == &yes); decode_to_give = at(1000); assert(shown(hw, 1020, NULL, false) == 0 && last_sample->timing.decodeTimeStamp.value == 1000);
 enqueue_status = -1; assert(shown(hw, 1030, NULL, false) == 0 && last_sample->timing.decodeTimeStamp.flags == 0 && !queue); enqueue_status = 0; given_decode = 0;
 dequeue_status = -1; assert(shown(hw, 1040, NULL, false) == 0 && last_sample->timing.decodeTimeStamp.flags == 0); dequeue_status = 0;
 /* a rate changed on the way: read when it may have changed, given once; a time that stands still, or jumps */
 tell("AverageBitRate", numb(4, 2000000)); assert(shown(hw, 1040, NULL, false) == 0 && !dev.f.bitrate && dev.f.ms == 0); assert(shown(hw, 4040, NULL, true) == 0 && dev.f.bitrate == 2000000 && dev.f.ms == 1000);
 assert(shown(hw, 4050, NULL, true) == 0 && !dev.f.bitrate);
 /* a key picture the client asks for, in either name; one that is not one is no answer */
 for (int i = 0; i < 2; i++) for (int k = 0; k < 2; k++) { const void *key[] = { test_string(i ? "ForceKeyFrame" : "EncoderForceKeyframe") }, *v[] = { k ? (const void *)&yes : &no };
  CFDictionaryRef o = CFDictionaryCreate(NULL, key, v, 1, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks); assert(shown(hw, 4060 + 10 * (i * 2 + k), o, false) == 0 && dev.f.key == (uint32_t)k); CFRelease(o); }
 lock_fails = 1; assert(shown(hw, 4110, NULL, false) == 0); lock_fails = 0; refuse_marks = 1; assert(shown(hw, 4120, NULL, false) == 0); refuse_marks = 0;
 /* what goes wrong before the session has counted it: handed back */
 { const int before = emitted; const void *key[] = { test_string("ForceKeyFrame") }, *v[] = { &yes }; CFDictionaryRef o = CFDictionaryCreate(NULL, key, v, 1, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
  dev.frame_error = EIO; assert(shown(hw, 4130, NULL, false) == B2L_HW_NOT && strstr(why, "not encoded (5, the firmware's error 9)")); dev.frame_error = 0;
  dev.no_key = 1; assert(shown(hw, 4130, o, false) == B2L_HW_NOT && strstr(why, "a key picture was asked for")); dev.no_key = 0; CFRelease(o);
  dev.garbage = 2; assert(shown(hw, 4130, NULL, false) == B2L_HW_NOT && strstr(why, "no picture in what came")); dev.garbage = 3; assert(shown(hw, 4130, NULL, false) == B2L_HW_NOT); dev.garbage = 0;
  for (refuse_block = 1; refuse_block < 3; refuse_block++) assert(shown(hw, 4130, NULL, false) == B2L_HW_NOT && strstr(why, "no memory"));
  refuse_block = 0; pic.surface = NULL; assert(shown(hw, 4130, NULL, false) == B2L_HW_NOT && strstr(why, "not a surface")); pic.surface = &surface; assert(emitted == before && !queue);
  /* and after: its error */
  refuse_sample = 1; assert(shown(hw, 4140, NULL, false) == -12731 && emitted == before); refuse_sample = 0; emit_status = -12903; assert(shown(hw, 4150, NULL, false) == -12903); emit_status = 1; assert(shown(hw, 4160, NULL, false) == -1); }
 b2l_hw_close(hw); assert(dev.closes == 1 && !dev.live); fresh();

 /* a film: its pictures' own colours, a mean and no limit, a key picture every 4, or every half second */
 tell("AverageBitRate", numb(0, 17000000)); tell("ProfileLevel", text("H264_High_4_1")); tell("MaxKeyFrameInterval", numb(1, 4)); pic.primaries = pic.transfer = pic.matrix = test_string("ITU_R_709_2");
 hw = opened(); assert(hw && dev.o.bitrate == 17000000 && !dev.o.constant && dev.o.fps == 30 && dev.o.level == 41 && dev.o.primaries == 1 && dev.o.transfer == 1 && dev.o.matrix == 1);
 for (int i = 0; i < 12; i++) { assert(shown(hw, 20 * i, NULL, false) == 0 && dev.f.key == (i % 4 == 0)); }
 tell("MaxKeyFrameInterval", numb(1, 0)); tell("MaxKeyFrameIntervalDuration", numb(2, 0.5)); for (int i = 0; i < 40; i++) assert(shown(hw, 240 + 20 * i, NULL, i == 0) == 0 && dev.f.key == (i == 11 || i == 26));
 b2l_hw_close(hw); fresh();
 /* nothing said at all: main profile, an eighth of a bit a pixel; one encoder taken: the other */
 dev.taken = 1; hw = opened(); assert(hw && dev.o.profile == 1 && dev.o.bitrate == 7776000 && !dev.o.primaries && dev.opens == 2); b2l_hw_close(hw); fresh();
 tell("ConstantBitRate", numb(0, 3000000)); tell("ProfileLevel", text("H264_Baseline_3_1")); tell("H264EntropyMode", text("CAVLC")); hw = opened(); assert(hw && dev.o.constant && dev.o.bitrate == 3000000 && dev.o.profile == 3 && dev.o.level == 31); b2l_hw_close(hw); fresh();
 /* what is not for the block, and why; nothing is left open */
 dev.taken = 3; not_for_it("both of the block's encoders are taken", 2); dev.absent = 1; not_for_it("does not encode here (2)", 2);
 dev.open_error = EINVAL; not_for_it("does not take them (22)", 1); dev.garbage = 1; not_for_it("no description", 1); describe_status = -1; not_for_it("no description", 1); refuse_data = 1; not_for_it("no description", 1);
 refuse_memory = 1; not_for_it("no memory", 0); refuse_memory = 2; not_for_it("no memory", 1);
 tell("AllowTemporalCompression", &no); not_for_it("every picture is to be a key one", 0); tell("MultiPassStorage", numb(0, 1)); not_for_it("two passes", 0);
 tell("H264EntropyMode", text("CAVLC")); tell("ProfileLevel", text("H264_Main_AutoLevel")); not_for_it("CAVLC", 0); pic.surface = NULL; not_for_it("not surfaces", 0);
 { static const char *const names[] = { "all", "VTEncoderSessionEnqueuePresentationTimeStamp", "VTEncoderSessionDequeueDecodeTimeStamp", "VTEncoderSessionCreateVideoFormatDescription", "VTEncoderSessionEmitEncodedFrame" };
  for (int i = 0; i < 5; i++) { lacking = names[i]; not_for_it("VideoToolbox lacks", 0); } }
 /* the numbers */
 assert(b2l_hw_rate(5e6, 6e6, 1, 1, 30) == 5000000 && b2l_hw_rate(0, 6e6, 1, 1, 30) == 5400000 && b2l_hw_rate(12e6, 6e6, 1, 1, 30) == 5700000 && b2l_hw_rate(1, 0, 1, 1, 30) == 64000 && b2l_hw_rate(1e12, 0, 1, 1, 30) == 100000000);
 assert(b2l_hw_level("H264_High_AutoLevel") == 0 && b2l_hw_level("H264_ConstrainedHigh_5_2") == 52 && b2l_hw_level("") == 0 && b2l_hw_profile("H264_ConstrainedBaseline_AutoLevel") == 3 && b2l_hw_profile("H264_Main_3_2") == 1);
 assert(b2l_hw_colour(0, "P3_D65") == 12 && b2l_hw_colour(1, "ITU_R_2100_HLG") == 18 && b2l_hw_colour(2, "ITU_R_2020") == 9 && b2l_hw_colour(2, "?") == 0);
 { uint32_t p = 0, from = 0; const uint8_t none[] = { 0, 0, 1 }, tail[] = { 0, 0, 1, 0x41 }; uint8_t to[8]; assert(b2l_nal_next(none, 3, &p, &from) == 0 && b2l_nal_lengths(tail, 4, to) == 5 && to[3] == 1 && to[4] == 0x41 && b2l_nal_lengths(none, 0, NULL) == 0);
  uint8_t small[20]; assert(b2l_avcc(head, sizeof(head), small, sizeof(small)) == 0); }
 fresh(); if (seen_all != SAME_AS_176) { printf("0x%llx\n", (unsigned long long)seen_all); return 1; }
 the_hevc(); puts("test_vtenc_hw: ok"); return 0;
}
"""

# Broken on purpose, one at a time: each must be caught.
SOURCE, HEADER = "b2l-vtenc-hw.c", "b2l_vtenc_hw.h"
MUTANTS = [
    ("the header left in an HEVC picture", HEADER, "if (type >= 32 && type <= 35) {\n\t\t\tcontinue;", "if (type == 35) {\n\t\t\tcontinue;"),
    ("the 3s left in the profile", HEADER, "if (zeros >= 2 && b == 3) {", "if (zeros > 9 && b == 3) {"),
    ("no VPS in the description", HEADER, "(0x80 | (32 + i))", "(0x80 | (33 + i))"),
    ("a still taken", HEADER, 'strncmp(name, "HEVC_Main_", 10) == 0', 'strncmp(name, "HEVC_Main", 9) == 0'),
    ("ten bits asked for as eight", SOURCE, "o.profile = B2L_MFC_ENC_HEVC10;", ";"),
    ("ten bits described as eight", HEADER, "to[k++] = (ptl[1] & 31) == 2 ? 0xfa : 0xf8;\n\tto[k++] = (ptl[1] & 31) == 2 ? 0xfa : 0xf8;", "to[k++] = 0xf8;\n\tto[k++] = 0xf8;"),
    ("pictures of ten bits in a film of eight", HEADER, 'ten ? strncmp(name, "HEVC_Main10_", 12) == 0 : name[0]', 'ten ? name[0] == 0 || strncmp(name, "HEVC_Main", 9) == 0 : name[0]'),
    ("ten bits of full range not known", SOURCE, "kind == B2L_HW_X420 || kind == B2L_HW_XF20", "kind == B2L_HW_X420"),
    ("HEVC described as H.264", SOURCE, "hevc ? 0x68766331u", "hevc ? 0x61766331u"),
    ("a quality nobody listens to", SOURCE, 'snprintf(why, room, "a quality is asked for and no rate");', "(void)room;"),
    ("H.264 asked for in another profile", SOURCE, "hevc ? B2L_MFC_ENC_HEVC : b2l_hw_profile(name)", "hevc ? B2L_MFC_ENC_HEVC : 2 + 0 * b2l_hw_profile(name)"),
    ("H.264's header left in its pictures", HEADER, "if (type >= 7 && type <= 9) {", "if (type >= 8 && type <= 9) {"),
]


def run(tmp, name, change=None):
    for file in (SOURCE, HEADER):
        text = (ROOT / "userspace" / file).read_text(encoding="utf-8")
        if change is not None and change[1] == file:
            assert text.count(change[2]) == 1, f"{change[0]}: {text.count(change[2])} places"
            text = text.replace(change[2], change[3])
        (tmp / file).write_text(text, encoding="utf-8")
    (tmp / "t.c").write_text(TEST)
    exe = tmp / name
    subprocess.run(["cc", "-std=gnu11", "-Wall", "-Wextra", "-Werror", "-I", str(tmp), "-I", str(tmp / "fake"), "-I", str(ROOT / "userspace"),
                    "-I", str(ROOT / "xnu-overlay/bsd/dev/mfc"), str(tmp / "t.c"), "-o", str(exe)], check=True)
    return subprocess.run([str(exe)], check=False, capture_output=True, text=True)


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        for name, text in FAKES.items():
            (tmp / "fake" / name).parent.mkdir(parents=True, exist_ok=True)
            (tmp / "fake" / name).write_text(text)
        whole = run(tmp, "test_vtenc_hw")
        assert whole.returncode == 0, whole.stdout + whole.stderr
        for i, change in enumerate(MUTANTS):
            assert run(tmp, f"test_vtenc_hw-m{i}", change).returncode != 0, f"not caught: {change[0]}"
        print(f"{whole.stdout.strip()}, and {len(MUTANTS)} variants broken on purpose caught")
