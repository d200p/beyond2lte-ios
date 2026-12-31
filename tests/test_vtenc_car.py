#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""The encoder of CarPlay's picture and of films (userspace/b2l-vtenc-car.c), run on a computer with a VideoToolbox of the
test's own.

Boot 155: the plain encoder in FaceTime's place, and the car showed nothing: the pictures its session's pool makes were
memory of one program, and backboardd, another one, has to draw in them. Here the session behaves as VideoToolbox's: the
last list an encoder gives counts, and a pool's pictures are IOSurfaces only when the client's list or that one asks for
them. So: with the plain encoder alone they are not (boot 155 as it was), with the car's encoder they are, of the size, the
formats and the border the plain one asked for. Every other call reaches the plain encoder as it was made, the functions it
does not have are not offered, what it answers comes back; it is told the average rate; it is let go of with the object in
front of it, once; every picture the plain one takes is asked back at once (boot 158: it looks ahead, and CarPlay gives no third
picture while two are inside), and one it refuses is not; whatever is missing, nothing is registered; and nothing made on the way stays behind.

Round 151: the pictures go to the phone's video block (tests/test_vtenc_hw.py; here one that says yes or no) as long as it
takes them, and the plain encoder sees none of them; the one it refuses goes to the plain encoder, and every one after it. A
film's encoder is made in front of the plain one registered for the same codec, and is not found again from inside.

Round 177: HEVC the same way, in front of iOS's software encoder, with a table of its own. Everything the file does for CarPlay's
encoder and for an H.264 film (what it registers, asks, makes, passes on, says, in its order) is one number, round 176's.
"""
from pathlib import Path
import subprocess, sys, tempfile
ROOT = Path(__file__).resolve().parents[1]
FAKES = {
    "CoreFoundation/CoreFoundation.h": r"""
#pragma once
#include <stddef.h>
#include <stdint.h>
typedef const void *CFStringRef, *CFDictionaryRef, *CFTypeRef, *CFAllocatorRef, *CFNumberRef, *CFArrayRef;
typedef long CFIndex;
typedef struct { int unused; } CFDictionaryKeyCallBacks, CFDictionaryValueCallBacks, CFArrayCallBacks;
extern const CFDictionaryKeyCallBacks kCFTypeDictionaryKeyCallBacks;
extern const CFDictionaryValueCallBacks kCFTypeDictionaryValueCallBacks;
extern const CFArrayCallBacks kCFTypeArrayCallBacks;
#define CFSTR(text) test_string(text)
CFStringRef test_string(const char *);
CFDictionaryRef CFDictionaryCreate(CFAllocatorRef, const void **, const void **, CFIndex, const CFDictionaryKeyCallBacks *,
    const CFDictionaryValueCallBacks *);
CFArrayRef CFArrayCreate(CFAllocatorRef, const void **, CFIndex, const CFArrayCallBacks *);
enum { kCFNumberSInt32Type = 3, kCFNumberIntType = 9 };
CFNumberRef CFNumberCreate(CFAllocatorRef, int, const void *);
CFTypeRef CFRetain(CFTypeRef);
void CFRelease(CFTypeRef);
""",
    "CoreMedia/CMTime.h": r"""
#pragma once
#include <stdint.h>
typedef struct { int64_t value; int32_t timescale; uint32_t flags; int64_t epoch; } CMTime;
""",
    "sys/sysctl.h": r"""
#pragma once
#include <stddef.h>
int sysctlbyname(const char *, void *, size_t *, void *, size_t);
""",
    "dlfcn.h": r"""
#pragma once
#define RTLD_NOW 2
#define RTLD_GLOBAL 8
void *dlopen(const char *, int);
void *dlsym(void *, const char *);
""",
}
TEST = r"""
#include <assert.h>
#include <stdlib.h>
#define SAME_AS_176 0x411c1f18b83845dcull
#include "b2l-vtenc-car.c"

/* Everything the file does that somebody else sees, in its order, as one number: round 177 compares it with round 176's. */
static uint64_t seen_all = 14695981039346656037ull;
static void note(const char *what, long long a, long long b) {
 char t[400]; const int n = snprintf(t, sizeof(t), "%s %lld %lld;", what, a, b); assert(n > 0 && n < (int)sizeof(t)); for (int i = 0; i < n; i++) seen_all = (seen_all ^ (uint8_t)t[i]) * 1099511628211ull; }

/* ---- CoreFoundation, as much as is needed ---- */
const CFDictionaryKeyCallBacks kCFTypeDictionaryKeyCallBacks = { 0 };
const CFDictionaryValueCallBacks kCFTypeDictionaryValueCallBacks = { 0 };
const CFArrayCallBacks kCFTypeArrayCallBacks = { 0 };
struct object { int count, kind, number; const char *text; CFIndex n; const struct object *key[8], *value[8]; };
enum { STRING = 1, NUMBER, ARRAY, DICTIONARY, ENCODER };
static int alive, refuse_at, creations;                        /* objects made and not let go; the creation that fails */
static struct object *new_object(int kind) {
 note("object", kind, 0);
 if (++creations == refuse_at) return NULL;
 struct object *o = calloc(1, sizeof(*o)); assert(o); o->count = 1; o->kind = kind; alive++; return o;
}
CFStringRef test_string(const char *text) {
 static struct object strings[64]; static int n;
 for (int i = 0; i < n; i++) if (!strcmp(strings[i].text, text)) return &strings[i];
 assert(n < 64); strings[n] = (struct object){ .count = 1000, .kind = STRING, .text = text }; return &strings[n++];
}
CFTypeRef CFRetain(CFTypeRef o) { ((struct object *)o)->count++; return o; }
static void encoder_gone(const void *o);
void CFRelease(CFTypeRef any) {
 struct object *o = (struct object *)any; assert(o && o->count > 0);
 if (--o->count) return;
 assert(o->kind != STRING);
 if (o->kind == ENCODER) { encoder_gone(o); return; }
 for (CFIndex i = 0; i < o->n; i++) { if (o->key[i]) CFRelease(o->key[i]); CFRelease(o->value[i]); }
 o->kind = 0; alive--; free(o);
}
CFNumberRef CFNumberCreate(CFAllocatorRef a, int type, const void *value) {
 assert(!a && (type == kCFNumberIntType || type == kCFNumberSInt32Type));
 struct object *o = new_object(NUMBER); if (o) o->number = *(const int *)value; return o;
}
static struct object *collect(int kind, const void **keys, const void **values, CFIndex n) {
 assert(n <= 8); struct object *o = new_object(kind); if (!o) return NULL;
 o->n = n;
 for (CFIndex i = 0; i < n; i++) { if (keys) o->key[i] = CFRetain(keys[i]); assert(values[i]); o->value[i] = CFRetain(values[i]); }
 return o;
}
CFDictionaryRef CFDictionaryCreate(CFAllocatorRef a, const void **k, const void **v, CFIndex n, const CFDictionaryKeyCallBacks *kc,
    const CFDictionaryValueCallBacks *vc) {
 assert(!a && kc == &kCFTypeDictionaryKeyCallBacks && vc == &kCFTypeDictionaryValueCallBacks); return collect(DICTIONARY, k, v, n);
}
CFArrayRef CFArrayCreate(CFAllocatorRef a, const void **v, CFIndex n, const CFArrayCallBacks *c) {
 assert(!a && c == &kCFTypeArrayCallBacks); return collect(ARRAY, NULL, v, n);
}
static const struct object *get(const struct object *d, const char *key) {
 for (CFIndex i = 0; d && i < d->n; i++) if (!strcmp(d->key[i]->text, key)) return d->value[i];
 return NULL;
}

/* ---- CoreMedia's objects ---- */
struct encoder { struct object head; const struct b2l_car_vtable *table; int invalid; void *own[12]; };
static const void *plain_table;
static int encoders, create_status, no_table; static const char allocator_object;
static uintptr_t the_class(void) { return 77; }
static int the_create(const void *a, const void *table, uintptr_t class, void **out) {
 assert(a == &allocator_object && class == 77); if (create_status) return create_status;
 struct encoder *e = calloc(1, sizeof(*e)); assert(e); *e = (struct encoder){ .head = { .count = 1, .kind = ENCODER }, .table = table };
 if (table != plain_table) { note("create", (long long)e->table->base->version, 0); for (int i = 0; i < 20; i++) note("slot", i, e->table->encoder->slot[i] != NULL); }
 assert(e->table->base->version == 1 && e->table->base->storage <= sizeof(e->own)); encoders++; *out = e; return 0;
}
static void *the_storage(void *e) { return ((struct encoder *)e)->own; }
static const struct b2l_car_vtable *the_table(void *e) { return no_table ? NULL : ((struct encoder *)e)->table; }
static void encoder_gone(const void *o) {
 struct encoder *e = (struct encoder *)o; ((void (*)(void *))e->table->base->finalize)(e); encoders--; free(e);
}

/* ---- the plain encoder, as iOS's: its list says nothing of IOSurfaces ---- */
static struct session { const struct object *list; int seed; } session;
static int plain_finalized, plain_invalidated, plain_status, seen, answer = 40, frame_status, end_status, inside, ends, select_status, gives_nothing, attributes_status;
static void *plain;
#define check_plain(e) (assert((e) == plain), note(__func__, 0, 0))
static int the_attributes(void *s, const void *list) {
 assert(s == &session); { const struct object *d = list; note("attributes", d->n, 0); for (CFIndex i = 0; i < d->n; i++) { note(d->key[i]->text, d->value[i]->number, d->value[i]->n); for (CFIndex k = 0; k < d->value[i]->n; k++) note("of", k, d->value[i]->value[k]->number); } }
 if (attributes_status) return attributes_status;
 CFRetain(list); if (session.list) CFRelease(session.list); session.list = list; session.seed++; return 0;
}
static int plain_start(void *e, void *s, struct dimensions size, const void *options) {
 check_plain(e); assert(s == &session && options == &answer); if (plain_status) return plain_status;
 const int f[3] = { 0x34323076, 0x34323066, 0x79757632 }, z[4] = { size.width, size.height, -size.width & 15, -size.height & 15 };
 const void *n[3], *k[] = { CFSTR("PixelFormatType"), CFSTR("Width"), CFSTR("Height"), CFSTR("ExtendedPixelsRight"), CFSTR("ExtendedPixelsBottom") }, *v[5];
 for (int i = 0; i < 3; i++) n[i] = CFNumberCreate(NULL, kCFNumberIntType, &f[i]);
 v[0] = CFArrayCreate(NULL, n, 3, &kCFTypeArrayCallBacks); for (int i = 0; i < 4; i++) v[1 + i] = CFNumberCreate(NULL, kCFNumberIntType, &z[i]);
 const void *list = CFDictionaryCreate(NULL, k, v, 5, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
 int was = attributes_status; attributes_status = 0; the_attributes(s, list); attributes_status = was;
 CFRelease(list); for (int i = 0; i < 5; i++) CFRelease(v[i]);
 for (int i = 0; i < 3; i++) CFRelease(n[i]);
 return 0;
}
/* as VideoToolbox calls it and iOS's encoder reads it (iOS 27.2.1, _vtCompressionSessionCompressionWork and the second
 * function of H264SW.videocodec's table); boot 156 had a session here too, in the encoder and in this test alike */
typedef int (*frame_fn)(void *, void *, void *, CMTime, CMTime, const void *, uint32_t *);
static const void *options_given = (void *)10;
static int plain_frame(void *e, void *f, void *b, CMTime t, CMTime d, const void *o, uint32_t *flags) {
 check_plain(e); assert(f == (void *)5 && b == (void *)6 && t.value == 7 && t.timescale == 30 && t.epoch == 9 && d.value == 8 && o == options_given);
 *flags = 11; seen |= 1; if (frame_status) return frame_status;
 inside++; return 0;
}
/* looks ahead, as iOS's: what is inside comes out here and nowhere else */
static int plain_end(void *e, CMTime t) {
 check_plain(e); assert((t.value == 12 && t.epoch == 13) || (t.value == 7 && t.timescale == 30 && t.epoch == 9)); ends++;
 if (end_status) return end_status;
 inside = 0; seen |= 2; return 0;
}
static uintptr_t plain_other(void *e, uintptr_t b, uintptr_t c, uintptr_t d, uintptr_t g, uintptr_t h, uintptr_t i, uintptr_t j) {
 check_plain(e); assert(b == 1 && c == 2 && d == 3 && g == 4 && h == 5 && i == 6 && j == (uintptr_t)&session); seen |= 4; return (uintptr_t)-12900;
}
static uintptr_t plain_last(void *e, uintptr_t b, uintptr_t c, uintptr_t d, uintptr_t g, uintptr_t h, uintptr_t i, uintptr_t j) {
 check_plain(e); assert(b == 1 && c == 2 && d == 3 && g == 4 && h == 5 && i == 6 && j == 7); seen |= 8; return 21;
}
static int plain_invalidate(void *e) { check_plain(e); plain_invalidated++; return 3; }
static void plain_finalize(void *e) { check_plain(e); plain_finalized++; }
static int plain_copy(void *e, const void *key, const void *a, void *value) { check_plain(e); assert(key == (void *)1 && (a == (void *)2 || !a)); *(int *)value = 99; return -12782; }
static int set_answer = -12780, sets; static const void *set_key = (void *)3;
static int plain_set(void *e, const void *key, const void *value) { check_plain(e); assert(key == set_key && value == (void *)4); seen |= 16; sets++; return set_answer; }
static struct b2l_car_base plain_base = { 1, 16, NULL, plain_invalidate, plain_finalize, NULL, plain_copy, plain_set, { NULL } };
static struct b2l_car_class plain_class = { 2, { plain_start, plain_frame, plain_end, plain_other, NULL, NULL, NULL, plain_other,
 plain_other, plain_other, plain_other, plain_other, plain_other, plain_other, plain_other, plain_last, NULL, NULL, NULL, NULL } };
static const struct b2l_car_vtable plain_vtable = { NULL, &plain_base, &plain_class };

/* ---- the phone's video block, or none ---- */
struct b2l_hw { int open; };
static struct b2l_hw block; static int block_takes, block_opens, block_pictures, block_agains, block_status;
struct b2l_hw *b2l_hw_open(void *s, int w, int h, void *picture, b2l_hw_property ask, void *from, char *why, size_t room) {
 int value = 0; note("block", w, h); assert(s == &session && w && h && picture == (void *)6 && !block.open); block_opens++;
 if (plain_base.copy_property) assert(ask(from, (void *)1, &value) == -12782 && value == 99); else assert(ask(from, (void *)1, &value) != 0);
 snprintf(why, room, block_takes ? "yes" : "no"); if (!block_takes) return NULL;
 block.open = 1; return &block;
}
int b2l_hw_frame(struct b2l_hw *hw, void *f, void *picture, CMTime t, CMTime d, const void *o, uint32_t *flags, bool again, char *why, size_t room) {
 assert(hw == &block && block.open && f == (void *)5 && picture == (void *)6 && t.value == 7 && d.value == 8 && (!o || o == (void *)10));
 note("picture", again, flags != NULL); block_agains += again; if (block_status == B2L_HW_NOT) { snprintf(why, room, "enough"); return B2L_HW_NOT; }
 block_pictures++; *flags = 22; return block_status;
}
void b2l_hw_close(struct b2l_hw *hw) { note("over", 0, 0); assert(hw == &block && block.open); block.open = 0; }

/* ---- VideoToolbox ---- */
static int registered, register_status, average, set_status;
static uint32_t registered_for; static int rating; static char registered_id[80];
static int (*maker)(uint32_t, const void *, void **);
static int the_register(uint32_t codec, const void *info, void *create) {
 const struct object *d = info; registered++; registered_for = codec; rating = get(d, "VTRating")->number;
 note("register", codec, rating); note(get(d, "CMClassImplementationID")->text, 0, 0); note(get(d, "VTEncoderName")->text, 0, 0);
 snprintf(registered_id, sizeof(registered_id), "%s", get(d, "CMClassImplementationID")->text); assert(get(d, "VTEncoderName"));
 maker = (int (*)(uint32_t, const void *, void **))(uintptr_t)create; return register_status;
}
static uint32_t behind_codec = 0x61766331u;
static int the_select(uint32_t codec, const void *a, const void *spec, void **out) {
 note("select", codec, 0); assert(codec == behind_codec && !spec); if (select_status) return select_status;
 /* the best first, and the next when it says no */
 if (registered_for == codec && maker) { void *again = NULL; int status = maker(codec, a, &again); assert(status == -12908 && !again); }
 if (gives_nothing) { *out = NULL; return 0; }
 int was = create_status; create_status = 0; the_create(a, &plain_vtable, 77, out); create_status = was; plain = *out; return 0;
}
static void *the_base(void *e) { check_plain(e); return e; }
static int the_set(void *e, const void *key, int32_t value) {
 check_plain(e); note("rate", value, 0); assert(!strcmp(((const struct object *)key)->text, "AverageBitRate")); average = value; return set_status;
}
/* a picture of the session's pool can be shared when either list asks for it */
static int pool_shares(const struct object *client) { return get(client, "IOSurfaceProperties") != NULL || get(session.list, "IOSurfaceProperties") != NULL; }

/* ---- the loader ---- */
static int vt_handle, cm_handle, lines; static char last[300]; static const char *lacking = ""; static const void *rating_text, *nothing;
static const struct { const char *name; void *address; int media; } known[] = {
 { "VTRegisterVideoEncoderWithInfo", the_register, 0 }, { "VTSelectAndCreateVideoEncoderInstance", the_select, 0 },
 { "kVTVideoEncoder_Rating", &rating_text, 0 }, { "VTEncoderSessionSetPixelBufferAttributes", the_attributes, 0 },
 { "VTVideoEncoderGetClassID", the_class, 0 }, { "VTVideoEncoderGetCMBaseObject", the_base, 0 }, { "CMDerivedObjectCreate", the_create, 1 },
 { "CMBaseObjectGetDerivedStorage", the_storage, 1 }, { "CMBaseObjectGetVTable", the_table, 1 }, { "CMBaseObjectSetSInt32Property", the_set, 1 } };
void *dlopen(const char *path, int mode) {
 assert(mode == (RTLD_NOW | RTLD_GLOBAL)); if (!strcmp(path, lacking)) return NULL;
 if (!strcmp(path, "/System/Library/Frameworks/VideoToolbox.framework/VideoToolbox")) return &vt_handle;
 assert(!strcmp(path, "/System/Library/Frameworks/CoreMedia.framework/CoreMedia")); return &cm_handle;
}
void *dlsym(void *handle, const char *name) {
 for (size_t i = 0; i < sizeof(known) / sizeof(known[0]); i++) if (!strcmp(name, known[i].name)) {
  assert(handle == (known[i].media ? &cm_handle : &vt_handle)); return strcmp(name, lacking) ? known[i].address : NULL; }
 assert(!"an unexpected name"); return NULL;
}
static const char *args_now = ""; static int args_asked;
int sysctlbyname(const char *name, void *to, size_t *size, void *n, size_t m) { assert(!strcmp(name, "kern.bootargs") && !n && !m); args_asked++;
 if (!args_now) return -1; assert(*size > strlen(args_now)); *size = strlen(args_now) + 1; memcpy(to, args_now, *size); return 0; }
void b2l_car_say(const char *line) { note(line, 0, 0); lines++; snprintf(last, sizeof(last), "%s", line); }

static void fresh(void) {
 if (session.list) CFRelease(session.list);
 session = (struct session){ 0 }; rating_text = CFSTR("VTRating"); lacking = ""; creations = refuse_at = 0;
 registered = register_status = average = set_status = plain_finalized = plain_invalidated = plain_status = seen = select_status = 0;
 block_takes = block_opens = block_pictures = block_agains = block_status = 0; assert(!block.open); registered_for = 0;
 gives_nothing = attributes_status = frame_status = end_status = inside = ends = create_status = no_table = lines = 0; maker = NULL; plain = NULL;
 assert(!alive && !encoders);
}
static void *made_for(uint32_t codec) {
 const char *why = "?"; void *e = NULL; fresh(); assert(b2l_car_register(codec, &why) == 0 && !why && registered_for == codec);
 assert(maker(codec, &allocator_object, &e) == 0 && e && e != plain && encoders == 2); return e;
}
static void *made(void) { return made_for(B2L_CAR_FTVC); }
#define TABLE(e) (((struct encoder *)(e))->table)
#define START(e, w, h) ((int (*)(void *, void *, struct dimensions, const void *))TABLE(e)->encoder->slot[0])(e, &session, (struct dimensions){ w, h }, &answer)
#define FRAME(e) ((frame_fn)TABLE(e)->encoder->slot[1])(e, (void *)5, (void *)6, (CMTime){ 7, 30, 1, 9 }, (CMTime){ 8, 30, 1, 0 }, options_given, &flags)
static void the_block(uint32_t codec) {
 const int car = codec == B2L_CAR_FTVC; uint32_t flags = 0; void *e = made_for(codec); options_given = (void *)10;
 assert(!strcmp(registered_id, car ? "com.b2l.videotoolbox.videoencoder.h264.carplay" : "com.b2l.videotoolbox.videoencoder.h264"));
 assert(average == (car ? 5000000 : 0) && strstr(last, "behind it: made 0")); block_takes = 1;
 assert(START(e, 1920, 640) == 0 && !block_opens);                            /* not before a picture: settings come after the start */
 for (int i = 0; i < 3; i++) assert(FRAME(e) == 0 && flags == 22 && block_pictures == i + 1 && block_opens == 1 && !(seen & 1) && !inside && !ends);
 assert(b2l_car_state.block == 1 && strstr(last, car ? "the car's picture, 1920 x 640, goes to the phone's video block: yes" : "a film, 1920 x 640, goes"));
#define SET(e) ((int (*)(void *, const void *, const void *))TABLE(e)->base->set_property)(e, set_key, (void *)4)
 assert(!block_agains && SET(e) == -12780 && FRAME(e) == 0 && !block_agains);                 /* what was refused changed nothing */
 { struct object *key = new_object(NUMBER), *other = new_object(NUMBER); int before = sets; set_answer = -12900; set_key = key;     /* not there: asked for once */
  assert(SET(e) == -12900 && SET(e) == -12900 && sets == before + 1 && key->count == 2 && FRAME(e) == 0 && !block_agains);
  set_key = other; assert(SET(e) == -12900 && SET(e) == -12900 && sets == before + 3 && other->count == 1); CFRelease(key); CFRelease(other); set_key = (void *)3; }
 set_answer = 0; assert(SET(e) == 0); set_answer = -12780;
 assert(FRAME(e) == 0 && block_agains == 1 && FRAME(e) == 0 && block_agains == 1);          /* read again once */
 assert((int)((any_fn)TABLE(e)->encoder->slot[9])(e, 1, 2, 3, 4, 5, 6, (uintptr_t)&session) == -12900 && FRAME(e) == 0 && block_agains == 2);
 assert(((int (*)(void *, CMTime))TABLE(e)->encoder->slot[2])(e, (CMTime){ 12, 1, 1, 13 }) == 0 && !ends);
 block_status = -12902; assert(FRAME(e) == -12902 && block.open && !(seen & 1)); block_status = 0;     /* the session's error is the session's */
 /* it gives up: this picture and the next are the plain encoder's, and it is not asked again */
 block_status = B2L_HW_NOT; assert(FRAME(e) == 0 && flags == 11 && (seen & 1) && !block.open && b2l_car_state.block == 0 && strstr(last, "gives up, iOS's encoder goes on: enough"));
 assert(inside == !car && ends == car); block_status = 0; flags = 0; assert(FRAME(e) == 0 && flags == 11 && block_opens == 1 && inside == (car ? 0 : 2));
 if (!car) assert(((int (*)(void *, CMTime))TABLE(e)->encoder->slot[2])(e, (CMTime){ 12, 1, 1, 13 }) == 0 && !inside && ends == 1);
 assert(START(e, 1280, 720) == 0 && FRAME(e) == 0 && flags == 22 && block_opens == 2);      /* started again: asked again */
 assert(((int (*)(void *))TABLE(e)->base->invalidate)(e) == 3 && !block.open); CFRelease(e); fresh();
 /* let go of without a word */
 e = made_for(codec); block_takes = 1; assert(START(e, 1920, 640) == 0 && FRAME(e) == 0 && block.open); CFRelease(e); assert(!block.open); fresh();
 /* one that says no from the start */
 e = made_for(codec); assert(START(e, 1920, 640) == 0 && FRAME(e) == 0 && flags == 11 && FRAME(e) == 0 && block_opens == 1 && b2l_car_state.block == 0);
 inside = 0; CFRelease(e); fresh();
}
static void lacks(const char *what, const char *said) {
 const char *why = NULL; fresh(); lacking = what; assert(b2l_car_register(B2L_CAR_FTVC, &why) != 0 && !registered && why && strstr(why, said)); assert(!alive);
}
/* ---- round 177: HEVC, in front of the software encoder registered for it ---- */
int b2l_hw_calls_hevc;
struct b2l_hw *b2l_hw_open_hevc(void *s, int w, int h, void *picture, b2l_hw_property ask, void *from, char *why, size_t room) {
 b2l_hw_calls_hevc++; return b2l_hw_open(s, w, h, picture, ask, from, why, room); }
static void the_hevc(void) {
 const char *why = "?"; uint32_t flags = 0;
 /* a car's encoder and a film's in one table's neighbourhood: what this one has is its own */
 void *car_object = made(); const struct b2l_car_vtable *cars = TABLE(car_object); const struct b2l_car_class before = *cars->encoder; CFRelease(car_object); fresh();
 behind_codec = B2L_CAR_HVC1; plain_class.version = 3; for (int i = 16; i < 20; i++) plain_class.slot[i] = (void *)plain_other; plain_class.slot[4] = NULL; options_given = (void *)10;
 b2l_hw_calls_hevc = 0; void *e = made_for(B2L_CAR_HVC1); block_takes = 1;
 assert(!strcmp(registered_id, "com.b2l.videotoolbox.videoencoder.hevc") && !average && strstr(last, "a film (HEVC) has iOS's software HEVC encoder behind it: made 0"));
 assert(TABLE(e) != cars && !memcmp(cars->encoder, &before, sizeof(before)) && TABLE(e)->encoder->version == 3);
 for (int i = 0; i < 20; i++) assert((TABLE(e)->encoder->slot[i] != NULL) == (plain_class.slot[i] != NULL));
 assert(START(e, 1920, 1080) == 0 && session.seed == 1 && b2l_car_state.shared == -1);              /* its own list of pictures stays the last */
 assert(FRAME(e) == 0 && flags == 22 && b2l_hw_calls_hevc == 1 && block_pictures == 1 && strstr(last, "a film (HEVC), 1920 x 1080, goes to the phone's video block: yes"));
 /* a photograph's tiles go by, whether the block has the session or not */
 for (int i = 16; i < 20; i++) { seen &= ~4; assert((int)((any_fn)TABLE(e)->encoder->slot[i])(e, 1, 2, 3, 4, 5, 6, (uintptr_t)&session) == -12900 && (seen & 4)); }
 block_status = B2L_HW_NOT; assert(FRAME(e) == 0 && flags == 11 && !block.open && inside == 1 && !ends); block_status = 0;       /* handed on, and left to look ahead */
 { CFStringRef text = ((CFStringRef (*)(void *))TABLE(e)->base->copy_description)(e); assert(strstr(((const struct object *)text)->text, "HEVC")); CFRelease(text); }
 inside = 0; CFRelease(e); fresh();
 /* asked for on the way: no, or the one behind could not be found; and no switch, or one that is another's */
 for (int k = 0; k < 4; k++) { static const char *const with[] = { "b2l_mfc_enc_hevc=1 debug=0x8", "b2l_mfc_enc=0", NULL, "" }; args_now = with[k]; e = made_for(B2L_CAR_HVC1); CFRelease(e); fresh(); }
 args_now = "debug=0x8 b2l_mfc_enc_hevc=0 -v"; assert(b2l_car_register(B2L_CAR_HVC1, &why) == -1 && !strcmp(why, "b2l_mfc_enc_hevc=0") && !registered);
 behind_codec = B2L_CAR_AVC1; e = made(); CFRelease(e); args_now = ""; fresh();
 plain_class.version = 2; for (int i = 16; i < 20; i++) plain_class.slot[i] = NULL;
}
int main(void) {
 const char *why = "?"; plain_table = &plain_vtable;
 /* the client's list, as MediaToolbox's: a format and nothing else */
 int format = 0x34323066; struct object number = { 1000, NUMBER, format, NULL, 0, { 0 }, { 0 } };
 struct object client = { 1000, DICTIONARY, 0, NULL, 1, { CFSTR("PixelFormatType") }, { &number } };

 /* registered for the codec asked, above FaceTime's 1000, and nothing left over */
 fresh(); assert(b2l_car_register(B2L_CAR_FTVC, &why) == 0 && !why && registered == 1 && registered_for == 0x66747663u && rating > 1000);
 assert(!strcmp(registered_id, "com.b2l.videotoolbox.videoencoder.h264.carplay") && !alive);
 fresh(); register_status = -7; assert(b2l_car_register(B2L_CAR_FTVC, &why) == -7 && !why && !alive);

 /* boot 155: the plain encoder alone */
 fresh(); assert(b2l_car_register(B2L_CAR_FTVC, &why) == 0); { void *alone = NULL; the_select(0x61766331u, &allocator_object, NULL, &alone);
  assert(START(alone, 1940, 640) == 0 && !pool_shares(&client)); CFRelease(alone); }

 /* the car's: the same list, and pictures two programs can share */
 for (int k = 0; k < 2; k++) {
  int w = k ? 1920 : 1940, h = k ? 638 : 640; void *e = made();
  assert(average == 5000000 && lines == 1 && b2l_car_state.block == -1 && strstr(last, "made 0, average rate set 0") && b2l_car_state.made == 0 && b2l_car_state.shared == -1);
  assert(START(e, w, h) == 0 && session.seed == 2 && pool_shares(&client) && b2l_car_state.shared == 0 && lines == 2 && strstr(last, "as IOSurfaces: 0 "));
  const struct object *d = session.list, *f = get(d, "PixelFormatType"); assert(d->n == 6 && f->kind == ARRAY && f->n == 3);
  assert(f->value[0]->number == 0x34323076 && f->value[1]->number == 0x34323066 && f->value[2]->number == 0x79757632);
  assert(get(d, "Width")->number == w && get(d, "Height")->number == h && get(d, "IOSurfaceProperties")->kind == DICTIONARY);
  assert(get(d, "ExtendedPixelsRight")->number == (k ? 0 : 12) && get(d, "ExtendedPixelsBottom")->number == (k ? 2 : 0));
  /* every call on to the plain one, as it was made; what it has not is not there */
  const struct b2l_car_class *c = TABLE(e)->encoder; uint32_t flags = 0; int value = 0; assert(c->version == 2);
  for (int i = 0; i < B2L_CAR_SLOTS; i++) assert((c->slot[i] == NULL) == (plain_class.slot[i] == NULL));
  for (int o = 0; o < 2; o++) {                                /* most pictures come with no options */
   options_given = o ? (void *)10 : NULL; flags = 0;
   assert(((frame_fn)c->slot[1])(e, (void *)5, (void *)6, (CMTime){ 7, 30, 1, 9 }, (CMTime){ 8, 30, 1, 0 }, options_given, &flags) == 0 && flags == 11 && !inside && ends == o + 1);
  }
  frame_status = -12633; assert(FRAME(e) == -12633 && ends == 2); frame_status = 0;       /* not taken: nothing to ask back */
  end_status = -7; int said = lines; assert(FRAME(e) == 0 && inside == 1 && b2l_car_state.kept == -7 && lines == said + 1 && strstr(last, "at once: -7"));
  assert(FRAME(e) == 0 && inside == 2 && lines == said + 1);                                 /* said once */
  assert(((int (*)(void *, CMTime))c->slot[2])(e, (CMTime){ 12, 1, 1, 13 }) == -7); end_status = 0;
  assert(((int (*)(void *, CMTime))c->slot[2])(e, (CMTime){ 12, 1, 1, 13 }) == 0 && !inside);
  for (int i = 3; i < 15; i++) if (c->slot[i]) { seen &= ~4; assert((int)((any_fn)c->slot[i])(e, 1, 2, 3, 4, 5, 6, (uintptr_t)&session) == -12900 && (seen & 4)); }
  assert(((any_fn)c->slot[15])(e, 1, 2, 3, 4, 5, 6, 7) == 21);
  const struct b2l_car_base *b = TABLE(e)->base;
  assert(((int (*)(void *, const void *, const void *, void *))b->copy_property)(e, (void *)1, (void *)2, &value) == -12782 && value == 99);
  assert(((int (*)(void *, const void *, const void *))b->set_property)(e, (void *)3, (void *)4) == -12780 && seen == 31);
  CFStringRef text = ((CFStringRef (*)(void *))b->copy_description)(e); assert(text); CFRelease(text); assert(!b->equal);
  assert(((int (*)(void *))b->invalidate)(e) == 3 && plain_invalidated == 1 && !plain_finalized);
  CFRelease(e); assert(plain_finalized == 1 && !encoders); fresh();
 }
 the_block(B2L_CAR_FTVC); the_block(B2L_CAR_AVC1);
 /* a function each time another one lacks: not offered either */
 for (int i = 3; i < 16; i++) { void *was = plain_class.slot[i]; plain_class.slot[i] = NULL; void *e = made(); assert(!TABLE(e)->encoder->slot[i]);
  CFRelease(e); plain_class.slot[i] = was; }
 { void *e; plain_base.invalidate = NULL; plain_base.copy_property = NULL; plain_base.set_property = NULL; e = made();
  assert(!TABLE(e)->base->invalidate && !TABLE(e)->base->copy_property && !TABLE(e)->base->set_property); CFRelease(e);
  plain_base.invalidate = plain_invalidate; plain_base.copy_property = plain_copy; plain_base.set_property = plain_set; }

 /* a start the plain one refuses: its answer, and nothing asked for; a list VideoToolbox refuses is said */
 { void *e = made(); plain_status = -12902; assert(START(e, 1920, 640) == -12902 && !session.seed && b2l_car_state.shared == -1); CFRelease(e); }
 { void *e = made(); attributes_status = -12903; assert(START(e, 1920, 640) == 0 && b2l_car_state.shared == -12903 && strstr(last, "IOSurfaces: -12903 ")); CFRelease(e); }
 /* no memory for the list, at any of its parts: nothing half made is given, nothing stays behind */
 for (int k = 1; k <= 10; k++) { void *e = made(); creations = 0; refuse_at = 9 + k;     /* the plain one's own list takes nine */
  assert(START(e, 1940, 640) == 0 && session.seed == 1 && !pool_shares(&client) && b2l_car_state.shared == -1); refuse_at = 0; CFRelease(e); fresh(); }
 { void *e = made(); creations = 0; refuse_at = 20; assert(START(e, 1940, 640) == 0 && session.seed == 2 && creations == 19); refuse_at = 0; CFRelease(e); fresh(); }

 /* not made: the error goes back to VideoToolbox, which takes FaceTime's, and the plain one is let go */
 for (int k = 0; k < 6; k++) { void *e = NULL, *was = plain_class.slot[k == 5 ? 2 : 0]; fresh(); assert(b2l_car_register(B2L_CAR_FTVC, &why) == 0);
  if (k == 0) select_status = -12908; else if (k == 1) gives_nothing = 1; else if (k == 2) create_status = -12786; else if (k == 3) no_table = 1; else plain_class.slot[k == 5 ? 2 : 0] = NULL;
  int status = maker(B2L_CAR_FTVC, &allocator_object, &e); assert(status != 0 && !e && !encoders && b2l_car_state.made == status);
  assert(k != 0 || status == -12908); assert(k != 2 || status == -12786); plain_class.slot[k == 5 ? 2 : 0] = was; }
 /* without the two functions an option is set with: made all the same */
 for (int k = 0; k < 2; k++) { void *e = NULL; fresh(); lacking = k ? "CMBaseObjectSetSInt32Property" : "VTVideoEncoderGetCMBaseObject";
  assert(b2l_car_register(B2L_CAR_FTVC, &why) == 0 && maker(B2L_CAR_FTVC, &allocator_object, &e) == 0 && e && !average && b2l_car_state.average == -1); CFRelease(e); }

 lacks("/System/Library/Frameworks/VideoToolbox.framework/VideoToolbox", "VideoToolbox does not load");
 lacks("/System/Library/Frameworks/CoreMedia.framework/CoreMedia", "CoreMedia does not load");
 lacks("VTRegisterVideoEncoderWithInfo", "no registration"); lacks("VTSelectAndCreateVideoEncoderInstance", "chooses an encoder");
 lacks("kVTVideoEncoder_Rating", "rating"); lacks("VTEncoderSessionSetPixelBufferAttributes", "an encoder is made with");
 lacks("VTVideoEncoderGetClassID", "an encoder is made with"); lacks("CMDerivedObjectCreate", "an object is made with");
 lacks("CMBaseObjectGetDerivedStorage", "an object is made with"); lacks("CMBaseObjectGetVTable", "an object is made with");
 fresh(); rating_text = nothing; assert(b2l_car_register(B2L_CAR_FTVC, &why) != 0 && strstr(why, "rating"));
 /* round 177: all that was up to here, CarPlay's encoder and the one of H.264 films, is what round 176's file did, call by call */
 fresh(); if (seen_all != SAME_AS_176) { printf("0x%llx\n", (unsigned long long)seen_all); return 1; }
 assert(!args_asked);
 the_hevc(); puts("test_vtenc_car: ok"); return 0;
}
"""


def build(tmp, source=None, name="test_vtenc_car"):
    for name, text in FAKES.items():
        (tmp / "fake" / name).parent.mkdir(parents=True, exist_ok=True)
        (tmp / "fake" / name).write_text(text)
    if source is not None:
        (tmp / "b2l-vtenc-car.c").write_text(source, encoding="utf-8")
    (tmp / "t.c").write_text(TEST)
    exe = tmp / name
    subprocess.run(["cc", "-std=gnu11", "-Wall", "-Wextra", "-Werror", "-I", str(tmp), "-I", str(tmp / "fake"),
                    "-I", str(ROOT / "userspace"), str(tmp / "t.c"), "-o", str(exe)], check=True)
    return exe


# Broken on purpose, one at a time: each must be caught.
MUTANTS = [
    ("the films' functions in the car's table", "&vtable[hevc], car", "&vtable[0], car"),
    ("the H.264 encoder behind HEVC", "car.select(hevc ? B2L_CAR_HVC1 : B2L_CAR_AVC1,", "car.select(B2L_CAR_AVC1,"),
    ("HEVC's own list of pictures lost", "if (status == 0 && !f->hevc) {", "if (status == 0) {"),
    ("HEVC pictures to the block as H.264", "(f->hevc ? b2l_hw_open_hevc : b2l_hw_open)(", "b2l_hw_open("),
    ("the switch not looked at", "if (codec == B2L_CAR_HVC1 && hevc_off()) {", "if (0 && hevc_off()) {"),
    ("the switch asked for the car too", "if (codec == B2L_CAR_HVC1 && hevc_off()) {", "if (hevc_off() && codec == B2L_CAR_HVC1) {"),
    ("no average rate for the car", "if (behind.carplay && car.base_object", "if (hevc && car.base_object"),
    ("one answer a picture lost", "if (status == 0 && f->carplay) {", "if (status == 0 && f->hevc) {"),
]

if __name__ == "__main__":
    text = (ROOT / "userspace/b2l-vtenc-car.c").read_text(encoding="utf-8")
    with tempfile.TemporaryDirectory() as tmp:
        whole = subprocess.run([str(build(Path(tmp)))], check=True, capture_output=True, text=True).stdout.strip()
    for i, (what, old, new) in enumerate(MUTANTS):
        assert text.count(old) == 1, f"{what}: {text.count(old)} places"
        with tempfile.TemporaryDirectory() as tmp:
            exe = build(Path(tmp), text.replace(old, new), f"test_vtenc_car-m{i}")
            assert subprocess.run([str(exe)], check=False, capture_output=True).returncode != 0, f"not caught: {what}"
    print(f"{whole}, and {len(MUTANTS)} variants broken on purpose caught")
