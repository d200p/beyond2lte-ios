#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""The library that tells videocodecd of iOS's software HEVC encoder (userspace/b2l-vtenc.c), run on a computer.

The real source is compiled against a VideoToolbox, a codec and a CoreFoundation of the test's own making. In
videocodecd, with everything there, the encoder is registered once, for 'hvc1', under its own identifier, as
software, with the codec's own function, and the dictionary is given back. In any other program nothing is
looked up at all. Whatever is missing (the codec, its function, VideoToolbox, its registration, a key, a key
that holds nothing) nothing is registered and the log says what. A registration that fails is reported.

Rounds 146 and 147: airplayd registers the encoder of CarPlay's picture for 'ftvc' and does nothing else, videocodecd registers
nothing of the kind, no other program does either; what is missing is said. The
encoder itself is tests/test_vtenc_car.py's.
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
static int codec_handle, toolbox_handle;         /* their addresses are the handles */
/* b2l-vtenc-car.c's side */
static int cars, films, hevcs, film_logs, car_status, registered;
static uint32_t car_codec;
static const char *car_why;
int b2l_car_register(uint32_t codec, const char **why) { if (codec == 0x61766331u) { films++; *why = NULL; return 0; }
 if (codec == 0x68766331u) { assert(films == 1 && registered == 1 && !cars); hevcs++; *why = NULL; return 0; } cars++; car_codec = codec; *why = car_why; return car_why != NULL ? -1 : car_status; }
static int codec_loads = 1, toolbox_loads = 1, has_create = 1, has_register = 1, key_holds = 7, has_keys = 7;
static int opens, lookups, status_to_give, made, released, logs;
static uint32_t codec_type;
static const void *info_given, *create_given;
static const void *dict_keys[3], *dict_values[3];
static const void *dict_key_calls, *dict_value_calls;
static char last_log[400], own_log[400]; static int hevc_logs;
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
 assert(!"an unexpected library"); return NULL;
}
void *dlsym(void *handle, const char *name) {
 lookups++;
 if (handle == &codec_handle) { assert(!strcmp(name, "HEVCVideoEncoder_CreateInstance")); return has_create ? (void *)(uintptr_t)codec_create : NULL; }
 assert(handle == &toolbox_handle);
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
 assert(object == &dictionary); released++;
}
void test_log(const char *format, ...) {
 va_list arguments; va_start(arguments, format);
 /* the log's own public-string conversion is not C's: the test prints it as a plain string */
 char plain[300]; size_t n = 0;
 for (const char *c = format; *c && n < sizeof(plain) - 2; c++) {
  if (!strncmp(c, "%{public}s", 10)) { plain[n++] = '%'; plain[n++] = 's'; c += 9; } else plain[n++] = *c;
 }
 plain[n] = 0;
 vsnprintf(last_log, sizeof(last_log), plain, arguments); va_end(arguments);
 if (strstr(last_log, "registered for 'avc1', status 0 ")) film_logs++; else if (strstr(last_log, "video block registered for 'hvc1', status 0 ")) hevc_logs++; else { logs++; strcpy(own_log, last_log); }
}
static void fresh(void) {
 program = "videocodecd"; codec_loads = toolbox_loads = has_create = has_register = 1; key_holds = has_keys = 7;
 opens = lookups = registered = status_to_give = made = released = logs = 0; codec_type = 0;
 info_given = create_given = NULL; last_log[0] = 0;
 cars = films = hevcs = film_logs = hevc_logs = car_status = 0; car_codec = 0; car_why = NULL;
}
static void refused(const char *why) {
 b2l_vtenc_init();
 assert(!registered && !made && !released && logs == 1 && !hevcs);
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
 assert(strstr(own_log, "registered for 'hvc1', status 0 ") && strstr(own_log, "software"));
 /* round 177: and the phone's video block in front of it, only where there is one to stand in front of */
 assert(hevcs == 1 && hevc_logs == 1);
 /* a registration VideoToolbox refuses is said, with its number, and the dictionary still goes back */
 fresh(); status_to_give = -12910; b2l_vtenc_init();
 assert(registered == 1 && released == 1 && logs == 1 && strstr(last_log, "status -12910 ") && !hevcs);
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
 /* the car's encoder is airplayd's alone; videocodecd has the same for 'avc1', whatever becomes of 'hvc1' */
 fresh(); b2l_vtenc_init(); assert(!cars && films == 1 && film_logs == 1);
 fresh(); codec_loads = 0; b2l_vtenc_init(); assert(films == 1);
 fresh(); program = "cameracaptured"; b2l_vtenc_init(); assert(!cars && !films);
 /* airplayd: the car's encoder for 'ftvc', and nothing of videocodecd's */
 fresh(); program = "airplayd"; b2l_vtenc_init();
 assert(!opens && !lookups && !registered && !made && cars == 1 && logs == 1);
 assert(car_codec == (('f' << 24) | ('t' << 16) | ('v' << 8) | 'c') && strstr(last_log, "registered for the car's picture, status 0 "));
 fresh(); program = "airplayd"; car_status = -5; b2l_vtenc_init(); assert(logs == 1 && strstr(last_log, "status -5 "));
 fresh(); program = "airplayd"; car_why = "a reason"; b2l_vtenc_init();
 assert(logs == 1 && strstr(last_log, "stays with iOS's own choice of encoder: a reason"));
 fresh(); program = "airplayd2"; b2l_vtenc_init(); assert(!opens && !registered && !logs && !cars);
 fresh(); b2l_car_say("a line"); assert(logs == 1 && !strcmp(last_log, "b2l-vtenc: in videocodecd: a line"));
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
assert "userspace/b2l-vtenc.c" in build and "userspace/b2l-vtenc-car.c" in build and "userspace/b2l-vtenc-hw.c" in build and "B2L_HAS_VTENC_PAYLOAD" in build and "b2l_vtenc_library" in build
seed = (ROOT / "xnu-overlay/bsd/kern/b2l_userspace_seed.h").read_text(encoding="utf-8")
assert 'PE_parse_boot_argn("b2l_vtenc"' in seed and "B2L_VTENC_LIBRARY" in seed
paths = (ROOT / "xnu-overlay/bsd/kern/b2l_device_paths.h").read_text(encoding="utf-8")
assert '"/usr/libexec/videocodecd")) return B2L_DEVICE_VIDEOCODEC;' in paths
assert '"/usr/libexec/airplayd")) return B2L_DEVICE_AIRPLAY;' in paths
print("test_vtenc: sources ok")
