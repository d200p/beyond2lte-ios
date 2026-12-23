#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""The library that tells videocodecd of iOS's software HEVC encoder (userspace/b2l-vtenc.c), run on a computer.

The real source is compiled against a VideoToolbox, a codec and a CoreFoundation of the test's own making. In
videocodecd, with everything there, the encoder is registered once, for 'hvc1', under its own identifier, as
software, with the codec's own function, and the dictionary is given back. In any other program nothing is
looked up at all. Whatever is missing (the codec, its function, VideoToolbox, its registration, a key, a key
that holds nothing) nothing is registered and the log says what. A registration that fails is reported.

Round 146, airplayd: one encoder is registered for 'ftvc' and nothing else, rated above VideoProcessing's (1000); what it
makes is what VideoToolbox makes for 'avc1', told the average rate; when that fails its error goes back (VideoToolbox then
takes FaceTime's); whatever is missing of what it needs, nothing is registered. Without the two functions an option is set
with the encoder is still made.
"""
from pathlib import Path
import subprocess, tempfile
ROOT = Path(__file__).resolve().parents[1]
FAKES = {
    "CoreFoundation/CoreFoundation.h": r"""
#pragma once
#include <stddef.h>
typedef const void *CFStringRef, *CFDictionaryRef, *CFTypeRef, *CFBooleanRef, *CFAllocatorRef, *CFNumberRef;
typedef long CFIndex;
typedef struct { int unused; } CFDictionaryKeyCallBacks, CFDictionaryValueCallBacks;
extern const CFDictionaryKeyCallBacks kCFTypeDictionaryKeyCallBacks;
extern const CFDictionaryValueCallBacks kCFTypeDictionaryValueCallBacks;
extern const CFBooleanRef kCFBooleanFalse, kCFBooleanTrue;
#define CFSTR(text) ((CFStringRef)(text))
CFDictionaryRef CFDictionaryCreate(CFAllocatorRef, const void **, const void **, CFIndex, const CFDictionaryKeyCallBacks *,
    const CFDictionaryValueCallBacks *);
void CFRelease(CFTypeRef);
enum { kCFNumberIntType = 9 };
CFNumberRef CFNumberCreate(CFAllocatorRef, int, const void *);
""",
    "dlfcn.h": r"""
#pragma once
#define RTLD_NOW 2
#define RTLD_LOCAL 4
#define RTLD_GLOBAL 8
void *dlopen(const char *, int);
void *dlsym(void *, const char *);
""",
    "os/log.h": r"""
#pragma once
#define OS_LOG_DEFAULT 0
void test_log(const char *, ...);
#define os_log(log, ...) test_log(__VA_ARGS__)
""",
}
TEST = r"""
#include <assert.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "b2l-vtenc.c"

const CFDictionaryKeyCallBacks kCFTypeDictionaryKeyCallBacks = { 0 };
const CFDictionaryValueCallBacks kCFTypeDictionaryValueCallBacks = { 0 };
static const int false_object = 0, true_object = 1;
const CFBooleanRef kCFBooleanFalse = &false_object, kCFBooleanTrue = &true_object;

/* the process */
static const char *program = "videocodecd";
const char *b2l_vtenc_test_progname(void) { return program; }
static int codec_handle, toolbox_handle, media_handle;         /* their addresses are the handles */
static int checks;                                             /* the try-out of b2l-h264-check.c asked for */
void b2l_h264_check_later(void) { checks++; }
/* airplayd's side */
static int has_select, has_rating, rating_holds, has_base, has_set, media_loads, select_status, numbers, number_value, number_object;
static int plain, plain_base, sets, set_value;
static const char *key_rating = "VTRating";
static int the_select(uint32_t type, const void *allocator, const void *spec, void **out) {
 assert(type == 0x61766331u && allocator == (void *)&number_object && spec == NULL);
 *out = select_status ? NULL : &plain; return select_status;
}
static void *the_base(void *encoder) { assert(encoder == &plain); return &plain_base; }
static int the_set(void *object, const void *key, int32_t value) {
 assert(object == &plain_base && !strcmp(key, "AverageBitRate")); sets++; set_value = value; return 0;
}
CFNumberRef CFNumberCreate(CFAllocatorRef allocator, int type, const void *value) {
 assert(allocator == NULL && type == kCFNumberIntType); numbers++; number_value = *(const int *)value; return &number_object;
}
static int codec_loads = 1, toolbox_loads = 1, has_create = 1, has_register = 1, key_holds = 7, has_keys = 7;
static int opens, lookups, registered, status_to_give, made, released, logs;
static uint32_t codec_type;
static const void *info_given, *create_given;
static const void *dict_keys[3], *dict_values[3];
static const void *dict_key_calls, *dict_value_calls;
static char last_log[400];
static const char *key_id = "EncoderID", *key_name = "EncoderName", *key_hardware = "IsHardwareAccelerated", *key_empty;
static int dictionary;                                         /* its address is the dictionary */
static void codec_create(void) {}
static int the_register(uint32_t type, const void *info, void *create) {
 registered++; codec_type = type; info_given = info; create_given = create; assert(!released); return status_to_give;
}
void *dlopen(const char *path, int mode) {
 opens++;
 if (!strcmp(path, "/System/Library/VideoCodecs/VCPHEVC.videocodec")) { assert(mode == (RTLD_NOW | RTLD_LOCAL)); return codec_loads ? &codec_handle : NULL; }
 if (!strcmp(path, "/System/Library/Frameworks/VideoToolbox.framework/VideoToolbox")) return toolbox_loads ? &toolbox_handle : NULL;
 if (!strcmp(path, "/System/Library/Frameworks/CoreMedia.framework/CoreMedia")) { assert(!strcmp(program, "airplayd")); return media_loads ? &media_handle : NULL; }
 assert(!"an unexpected library"); return NULL;
}
void *dlsym(void *handle, const char *name) {
 lookups++;
 if (handle == &codec_handle) { assert(!strcmp(name, "HEVCVideoEncoder_CreateInstance")); return has_create ? (void *)(uintptr_t)codec_create : NULL; }
 if (handle == &media_handle) { assert(!strcmp(name, "CMBaseObjectSetSInt32Property")); return has_set ? (void *)(uintptr_t)the_set : NULL; }
 assert(handle == &toolbox_handle);
 if (!strcmp(name, "VTSelectAndCreateVideoEncoderInstance")) return has_select ? (void *)(uintptr_t)the_select : NULL;
 if (!strcmp(name, "VTVideoEncoderGetCMBaseObject")) return has_base ? (void *)(uintptr_t)the_base : NULL;
 if (!strcmp(name, "kVTVideoEncoder_Rating")) return !has_rating ? NULL : rating_holds ? (void *)&key_rating : (void *)&key_empty;
 if (!strcmp(name, "VTRegisterVideoEncoderWithInfo")) return has_register ? (void *)(uintptr_t)the_register : NULL;
 int bit = !strcmp(name, "kVTVideoEncoderList_EncoderID") ? 1 : !strcmp(name, "kVTVideoEncoderList_EncoderName") ? 2 :
     !strcmp(name, "kVTVideoEncoderList_IsHardwareAccelerated") ? 4 : 0;
 assert(bit);
 if (!(has_keys & bit)) return NULL;
 if (!(key_holds & bit)) return &key_empty;
 return bit == 1 ? (void *)&key_id : bit == 2 ? (void *)&key_name : (void *)&key_hardware;
}
CFDictionaryRef CFDictionaryCreate(CFAllocatorRef allocator, const void **keys, const void **values, CFIndex count,
    const CFDictionaryKeyCallBacks *key_calls, const CFDictionaryValueCallBacks *value_calls) {
 assert(allocator == NULL && count == 3);
 made++; dict_key_calls = key_calls; dict_value_calls = value_calls;
 for (int i = 0; i < 3; i++) { dict_keys[i] = keys[i]; dict_values[i] = values[i]; }
 return &dictionary;
}
void CFRelease(CFTypeRef object) {
 if (object == &number_object) { assert(numbers == 1 && registered <= 1); numbers = 0; return; }
 assert(object == &dictionary); released++;
}
void test_log(const char *format, ...) {
 va_list arguments; va_start(arguments, format); logs++;
 /* the log's own public-string conversion is not C's: the test prints it as a plain string */
 char plain[300]; size_t n = 0;
 for (const char *c = format; *c && n < sizeof(plain) - 2; c++) {
  if (!strncmp(c, "%{public}s", 10)) { plain[n++] = '%'; plain[n++] = 's'; c += 9; } else plain[n++] = *c;
 }
 plain[n] = 0;
 vsnprintf(last_log, sizeof(last_log), plain, arguments); va_end(arguments);
}
static void fresh(void) {
 program = "videocodecd"; codec_loads = toolbox_loads = has_create = has_register = 1; key_holds = has_keys = 7;
 opens = lookups = registered = status_to_give = made = released = logs = 0; codec_type = 0;
 info_given = create_given = NULL; last_log[0] = 0;
 has_select = has_rating = rating_holds = has_base = has_set = media_loads = 1; select_status = numbers = number_value = sets = set_value = checks = 0;
 memset(&car, 0, sizeof(car));
}
static void car_refused(const char *why) {
 b2l_vtenc_init();
 assert(!registered && !made && !released && !numbers && logs == 1 && !checks);
 assert(strstr(last_log, "stays with FaceTime's encoder") && strstr(last_log, why));
}
static void refused(const char *why) {
 b2l_vtenc_init();
 assert(!registered && !made && !released && logs == 1);
 assert(strstr(last_log, "no software HEVC encoder registered") && strstr(last_log, why));
}
int main(void) {
 /* any other program: not a library opened, not a line */
 fresh(); program = "mediaserverd"; b2l_vtenc_init(); assert(!opens && !lookups && !registered && !logs);
 fresh(); program = "videocodecd2"; b2l_vtenc_init(); assert(!opens && !registered && !logs);
 fresh(); program = "cameracaptured"; b2l_vtenc_init(); assert(!opens && !registered && !logs);
 /* videocodecd with everything there: once, for 'hvc1', under its own identifier, as software */
 fresh(); b2l_vtenc_init();
 assert(opens == 2 && registered == 1 && made == 1 && released == 1 && logs == 1);
 assert(codec_type == 0x68766331u && codec_type == (('h' << 24) | ('v' << 16) | ('c' << 8) | '1'));
 assert(info_given == &dictionary && create_given == (const void *)(uintptr_t)codec_create);
 assert(dict_key_calls == &kCFTypeDictionaryKeyCallBacks && dict_value_calls == &kCFTypeDictionaryValueCallBacks);
 assert(dict_keys[0] == key_id && !strcmp(dict_values[0], "com.apple.videotoolbox.videoencoder.hevc.vcp"));
 assert(dict_keys[1] == key_name && !strcmp(dict_values[1], "HEVC (VCPHEVC, software)"));
 assert(dict_keys[2] == key_hardware && dict_values[2] == kCFBooleanFalse && dict_values[2] != kCFBooleanTrue);
 assert(strstr(last_log, "registered for 'hvc1', status 0 ") && strstr(last_log, "software"));
 /* a registration VideoToolbox refuses is said, with its number, and the dictionary still goes back */
 fresh(); status_to_give = -12910; b2l_vtenc_init();
 assert(registered == 1 && released == 1 && logs == 1 && strstr(last_log, "status -12910 "));
 /* whatever is missing: nothing registered, and the line says what */
 fresh(); codec_loads = 0; refused("VCPHEVC.videocodec does not load");
 fresh(); has_create = 0; refused("no function that makes an encoder");
 fresh(); toolbox_loads = 0; refused("VideoToolbox does not load");
 fresh(); has_register = 0; refused("no registration with an info dictionary");
 for (int bit = 1; bit <= 4; bit <<= 1) {
  fresh(); has_keys = 7 & ~bit; refused("lacks a key of the encoder list");
  fresh(); key_holds = 7 & ~bit; refused("lacks a key of the encoder list");     /* there, and holding nothing */
 }
 /* the first thing missing is the one named */
 fresh(); codec_loads = 0; toolbox_loads = 0; refused("VCPHEVC.videocodec does not load");
 /* videocodecd, and it alone, tries CarPlay's picture */
 fresh(); b2l_vtenc_init(); assert(checks == 1);
 fresh(); program = "cameracaptured"; b2l_vtenc_init(); assert(!checks);
 /* airplayd: one encoder, for 'ftvc', rated above 1000, and nothing of videocodecd's */
 fresh(); program = "airplayd"; b2l_vtenc_init();
 assert(opens == 2 && registered == 1 && made == 1 && released == 1 && !numbers && logs == 1 && !checks);
 assert(codec_type == (('f' << 24) | ('t' << 16) | ('v' << 8) | 'c') && info_given == &dictionary);
 assert(dict_keys[0] == key_rating && dict_values[0] == &number_object && number_value > 1000);
 assert(!strcmp(dict_keys[1], "CMClassImplementationID") && strstr(dict_values[1], "carplay") && !strcmp(dict_keys[2], "VTEncoderName"));
 assert(strstr(last_log, "registered for the car's picture, status 0 "));
 /* what it makes: the plain encoder, told an average below CarPlay's own limit of 6 Mbit/s */
 { int (*make)(uint32_t, const void *, void **) = (int (*)(uint32_t, const void *, void **))(uintptr_t)create_given; void *out = NULL;
   assert(make == b2l_vtenc_make_plain && make(0x66747663u, &number_object, &out) == 0 && out == &plain);
   assert(sets == 1 && set_value > 1000000 && set_value < 6000000 && strstr(last_log, "made 0, average rate set 0 "));
   select_status = -12908; assert(make(0x66747663u, &number_object, &out) == -12908 && sets == 1 && strstr(last_log, "made -12908"));
   select_status = 0; }
 /* without the function an option is set with, or CoreMedia: still made */
 for (int k = 0; k < 3; k++) { void *out = NULL; fresh(); program = "airplayd"; has_base = k != 0; has_set = k != 1; media_loads = k != 2;
   b2l_vtenc_init(); assert(registered == 1 && b2l_vtenc_make_plain(0x66747663u, &number_object, &out) == 0 && out == &plain && !sets); }
 fresh(); program = "airplayd"; status_to_give = -5; b2l_vtenc_init(); assert(released == 1 && strstr(last_log, "status -5 "));
 fresh(); program = "airplayd"; toolbox_loads = 0; car_refused("VideoToolbox does not load");
 fresh(); program = "airplayd"; has_register = 0; car_refused("no registration with an info dictionary");
 fresh(); program = "airplayd"; has_select = 0; car_refused("no function that chooses an encoder");
 fresh(); program = "airplayd"; has_rating = 0; car_refused("lacks the key of an encoder's rating");
 fresh(); program = "airplayd"; rating_holds = 0; car_refused("lacks the key of an encoder's rating");
 fresh(); program = "airplayd2"; b2l_vtenc_init(); assert(!opens && !registered && !logs);
 /* b2l_vtenc_missing by itself */
 { struct b2l_vtenc_host h; memset(&h, 0, sizeof(h)); assert(b2l_vtenc_missing(&h) != NULL);
   h.codec_loaded = h.toolbox_loaded = 1; h.create = &h; h.register_encoder = the_register;
   h.id_key = (const void **)&key_id; h.name_key = (const void **)&key_name; h.hardware_key = (const void **)&key_hardware;
   assert(b2l_vtenc_missing(&h) == NULL);
   h.hardware_key = (const void **)&key_empty; assert(b2l_vtenc_missing(&h) != NULL); }
 puts("test_vtenc: ok");
 return 0;
}
"""
with tempfile.TemporaryDirectory() as tmp:
    tmp = Path(tmp)
    for name, text in FAKES.items():
        (tmp / "fake" / name).parent.mkdir(parents=True, exist_ok=True)
        (tmp / "fake" / name).write_text(text)
    (tmp / "t.c").write_text(TEST)
    exe = tmp / "t"
    subprocess.run(["cc", "-std=gnu11", "-Wall", "-Wextra", "-Werror", "-DB2L_VTENC_HOST_TEST", "-I", str(tmp / "fake"),
                    "-I", str(ROOT / "userspace"), str(tmp / "t.c"), "-o", str(exe)], check=True)
    print(subprocess.run([str(exe)], check=True, capture_output=True, text=True).stdout.strip())

# what the test cannot run: the real entry is a constructor, and the build and the kernel know the library
source = (ROOT / "userspace/b2l-vtenc.c").read_text(encoding="utf-8")
assert "#define B2L_VTENC_ENTRY __attribute__((constructor)) static void" in source
entry = source[source.index("B2L_VTENC_ENTRY\nb2l_vtenc_init(void)"):]
assert entry.index('strcmp(getprogname(), "airplayd")') < entry.index('strcmp(getprogname(), "videocodecd")') < entry.index("dlopen(")  # nothing before the name
build = (ROOT / "scripts/build-gpu-library.py").read_text(encoding="utf-8")
assert "userspace/b2l-vtenc.c" in build and "B2L_HAS_VTENC_PAYLOAD" in build and "b2l_vtenc_library" in build
seed = (ROOT / "xnu-overlay/bsd/kern/b2l_userspace_seed.h").read_text(encoding="utf-8")
assert 'PE_parse_boot_argn("b2l_vtenc"' in seed and "B2L_VTENC_LIBRARY" in seed
paths = (ROOT / "xnu-overlay/bsd/kern/b2l_device_paths.h").read_text(encoding="utf-8")
assert '"/usr/libexec/videocodecd")) return B2L_DEVICE_VIDEOCODEC;' in paths
assert '"/usr/libexec/airplayd")) return B2L_DEVICE_AIRPLAY;' in paths
assert "userspace/b2l-h264-check.c" in build and "'-framework', 'VideoToolbox'" in build
print("test_vtenc: sources ok")
