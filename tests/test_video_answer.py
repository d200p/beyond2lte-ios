#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""What an app and mediaplaybackd are told of hardware decoding (userspace/b2l_video_answer.h), with a VideoToolbox of the
test's own that looks as iOS's does: among the decoders known, those marked as hardware, without making one.

H.264 and HEVC are "yes" once made known, everything else stays "no"; a decoder asked for all the same is the software one, as
before; nothing is made known when b2l_video_answer=0, when b2l_mfc=0, on a kernel without the block or without the function;
a program that may not look at the device goes by the boot arguments; nothing made on the way stays behind.
"""
from pathlib import Path
import subprocess, tempfile
ROOT = Path(__file__).resolve().parents[1]
FAKES = {
    "CoreFoundation/CoreFoundation.h": r"""
#pragma once
#include <stddef.h>
typedef const void *CFStringRef, *CFDictionaryRef, *CFTypeRef, *CFBooleanRef;
typedef struct { int unused; } CFDictionaryKeyCallBacks, CFDictionaryValueCallBacks;
extern const CFDictionaryKeyCallBacks kCFTypeDictionaryKeyCallBacks; extern const CFDictionaryValueCallBacks kCFTypeDictionaryValueCallBacks;
extern const CFBooleanRef kCFBooleanTrue;
#define CFSTR(text) ((CFStringRef)(text))
CFDictionaryRef CFDictionaryCreate(const void *, const void **, const void **, long, const CFDictionaryKeyCallBacks *, const CFDictionaryValueCallBacks *);
void CFRelease(CFTypeRef);
""",
    "dlfcn.h": "#pragma once\nvoid *dlsym(void *, const char *);\n",
    "errno.h": "#pragma once\nextern int test_errno;\n#define errno test_errno\nenum { EPERM = 1, ENOENT = 2 };\n",
    "unistd.h": "#pragma once\n#define F_OK 0\nint test_access(const char *, int);\n#define access test_access\n",
}
TEST = r"""
#include <assert.h>
#include <stdio.h>
#include "b2l_video_answer.h"
int test_errno; static int access_error;
int test_access(const char *path, int mode) { assert(!strcmp(path, "/dev/hakios-mfc") && mode == F_OK); errno = access_error; return access_error ? -1 : 0; }
const CFDictionaryKeyCallBacks kCFTypeDictionaryKeyCallBacks = { 0 }; const CFDictionaryValueCallBacks kCFTypeDictionaryValueCallBacks = { 0 };
static const int yes = 1; const CFBooleanRef kCFBooleanTrue = &yes;
static struct { const char *id, *name; int hardware; } entry; static int alive, no_memory, refuse;
CFDictionaryRef CFDictionaryCreate(const void *a, const void **k, const void **v, long n, const CFDictionaryKeyCallBacks *kc, const CFDictionaryValueCallBacks *vc) {
 assert(!a && n == 3 && kc == &kCFTypeDictionaryKeyCallBacks && vc == &kCFTypeDictionaryValueCallBacks && !strcmp(k[0], "DecoderID") && !strcmp(k[1], "DecoderName") && !strcmp(k[2], "VTIsHardwareAccelerated"));
 if (no_memory) return NULL; entry.id = v[0]; entry.name = v[1]; entry.hardware = v[2] == kCFBooleanTrue; alive++; return &entry; }
void CFRelease(CFTypeRef d) { assert(d == &entry && alive == 1); alive--; }

/* VideoToolbox: the last one made known is looked at first; software ones for all four from the start */
typedef int (*maker)(uint32_t, const void *, void **);
static int software_made; static int software(uint32_t codec, const void *a, void **out) { (void)codec; (void)a; software_made++; *out = &software_made; return 0; }
static struct { uint32_t codec; int hardware; maker make; } known[8]; static int count;
static int the_enter(uint32_t codec, CFDictionaryRef info, void *make) { assert(info == &entry && entry.hardware && strstr(entry.id, ".exynos-mfc") && strstr(entry.name, "Exynos MFC") && count < 8);
 if (refuse) return -1; known[count].codec = codec; known[count].hardware = 1; known[count++].make = (maker)(uintptr_t)make; return 0; }
static int pick(uint32_t codec, int only_hardware, void **out) {
 int status = -12906; for (int i = count - 1; i >= 0; i--) if (known[i].codec == codec && (known[i].hardware || !only_hardware)) { if (!out) return 0; if ((status = known[i].make(codec, NULL, out)) == 0) return 0; } return status; }
static int toolbox_handle, lacks;
void *dlsym(void *h, const char *name) { assert(h == &toolbox_handle && !strcmp(name, "VTRegisterVideoDecoderWithInfo")); return lacks ? NULL : (void *)(uintptr_t)the_enter; }
#define IS_HARDWARE(codec) (pick(codec, 1, NULL) == 0)
enum { AVC = 0x61766331, HEVC = 0x68766331, VP9 = 0x76703039, AV1 = 0x61763031 };
static void fresh(void) { static const uint32_t all[] = { AVC, HEVC, VP9, AV1 }; count = 0; for (int i = 0; i < 4; i++) { known[count].codec = all[i]; known[count].hardware = 0; known[count++].make = software; }
 access_error = no_memory = refuse = lacks = software_made = 0; assert(!alive); }
static void not_told(const char *args, int answer) { assert(video_answer(args, &toolbox_handle) == answer && !IS_HARDWARE(AVC) && !IS_HARDWARE(HEVC)); fresh(); }
int main(void) {
 void *out = NULL; fresh(); assert(!IS_HARDWARE(HEVC) && !IS_HARDWARE(AVC));               /* build 165 */
 assert(video_answer("debug=0x8 b2l_mfc_enc=0 b2l_mfc_khz=0 -v", &toolbox_handle) == 2 && IS_HARDWARE(AVC) && IS_HARDWARE(HEVC) && !IS_HARDWARE(VP9) && !IS_HARDWARE(AV1));
 assert(pick(HEVC, 0, &out) == 0 && out == &software_made && software_made == 1);                /* made here: the software one */
 out = &alive; assert(video_answer_make(HEVC, NULL, &out) == -12906 && out == NULL && video_answer_make(HEVC, NULL, NULL) == -12906); fresh();
 not_told("b2l_video_answer=0", -1); not_told("-v b2l_mfc=0", -1); access_error = ENOENT; not_told("", -1); lacks = 1; not_told("", 0); refuse = 1; not_told("", 0); no_memory = 1; not_told("", 0);
 assert(video_answer("", NULL) == 0); access_error = EPERM; assert(video_answer("b2l_video_answer=1 b2l_mfc=2", &toolbox_handle) == 2 && IS_HARDWARE(HEVC)); fresh();
 assert(!video_answer_off("xb2l_mfc=0", "b2l_mfc") && !video_answer_off("b2l_mfc_4k=0", "b2l_mfc") && video_answer_off("b2l_mfc_4k=0 b2l_mfc=0", "b2l_mfc"));
 puts("test_video_answer: ok"); return 0; }
"""
# Broken on purpose, one at a time: each must be caught.
MUTANTS = [
    ("the switch not looked at", 'video_answer_off(args, "b2l_video_answer") || ', ""),
    ("a kernel without the block", "&& errno == ENOENT", "&& errno == 99"),
    ("a program that may not look told no", "&& errno == ENOENT", "&& errno != 99"),
    ("a maker that says it is done", "return VIDEO_ANSWER_NOT_HERE;", "return 0;"),
    ("the list's paper left behind", "\t\t\tCFRelease(info);\n", ""),
    ("b2l_mfc_4k=0 taken for b2l_mfc=0", "&& p[n] == '='", "&& (p[n] == '=' || p[n] == '_')"),
]


def run(tmp, name, change=None):
    text = (ROOT / "userspace/b2l_video_answer.h").read_text(encoding="utf-8")
    if change is not None:
        assert text.count(change[1]) == 1, f"{change[0]}: {text.count(change[1])} places"
        text = text.replace(change[1], change[2])
    (tmp / "b2l_video_answer.h").write_text(text, encoding="utf-8")
    for fake, body in FAKES.items():
        (tmp / "fake" / fake).parent.mkdir(parents=True, exist_ok=True)
        (tmp / "fake" / fake).write_text(body)
    (tmp / "t.c").write_text(TEST)
    exe = tmp / name
    subprocess.run(["cc", "-std=gnu11", "-Wall", "-Wextra", "-Werror", "-I", str(tmp), "-I", str(tmp / "fake"), str(tmp / "t.c"), "-o", str(exe)], check=True)
    return subprocess.run([str(exe)], check=False, capture_output=True, text=True)


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as tmp:
        whole = run(Path(tmp), "test_video_answer")
        assert whole.returncode == 0, whole.stdout + whole.stderr
        for i, change in enumerate(MUTANTS):
            assert run(Path(tmp), f"test_video_answer-m{i}", change).returncode != 0, f"not caught: {change[0]}"
        print(f"{whole.stdout.strip()}, and {len(MUTANTS)} variants broken on purpose caught")
