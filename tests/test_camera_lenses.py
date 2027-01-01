#!/usr/bin/env python3
"""The ultra-wide and the telephoto as cameras of their own (userspace/camera27/camera_lenses.c and who asks it).

Starts of cameracaptured one after the other, each a process of its own, over one temporary folder: what the kernel offers is
offered; a start or a lens's stream that never came to its end twice is not offered again, by this kernel, and only that;
one that went well leaves nothing behind. Then the tables the four cameras are described in, against each other.
"""
from pathlib import Path
import os
import re
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
CAMERA = ROOT / "userspace/camera27"
TEST = r'''
#include <assert.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint32_t kernel_offers; static const char *kernel_is_called; static bool no_sysctl;
static struct { char name[64], text[40]; bool there; } files[8];
static int opened = -1, handles; static size_t at; static char said[2048];
static void (*later)(void *); static unsigned after_s;

static int sysctlbyname(const char *name, void *out, size_t *n, void *in, size_t m) {
 assert(!in && !m);
 if (!strcmp(name, "kern.version")) { size_t l = strlen(kernel_is_called) + 1; assert(*n >= l); memcpy(out, kernel_is_called, l); *n = l; return 0; }
 assert(!strcmp(name, "kern.b2l_camera_lenses") && *n == 4); if (no_sysctl) return -1; memcpy(out, &kernel_offers, 4); return 0; }
#define _CS_DARWIN_USER_TEMP_DIR 65537
#define PATH_MAX 1024
static size_t confstr(int which, char *out, size_t size) { assert(which == _CS_DARWIN_USER_TEMP_DIR && size == PATH_MAX); strcpy(out, "/T/"); return 4; }
#define O_RDONLY 0
#define O_WRONLY 1
#define O_CREAT 0x200
#define O_TRUNC 0x400
static int find(const char *path, bool make) {
 int free_one = -1; for (int i = 0; i < 8; i++) { if (files[i].there && !strcmp(files[i].name, path)) return i; if (!files[i].there && free_one < 0) free_one = i; }
 if (make) { assert(free_one >= 0); strcpy(files[free_one].name, path); files[free_one].there = true; files[free_one].text[0] = 0; return free_one; } return -1; }
static int open(const char *path, int flags, ...) { int i = find(path, (flags & O_CREAT) != 0); assert(opened < 0); if (i < 0) return -1; if (flags & O_TRUNC) files[i].text[0] = 0; opened = i; at = 0; handles++; return i; }
static long read(int fd, void *out, size_t n) { size_t l = strlen(files[fd].text); assert(fd == opened); l = l < n ? l : n; memcpy(out, files[fd].text, l); return (long)l; }
static long write(int fd, const void *in, size_t n) { assert(fd == opened && at + n < 40); memcpy(files[fd].text + at, in, n); at += n; files[fd].text[at] = 0; return (long)n; }
static int fsync(int fd) { assert(fd == opened); return 0; }
static int close(int fd) { assert(fd == opened); opened = -1; handles--; return 0; }
static int unlink(const char *path) { int i = find(path, false); if (i < 0) return -1; files[i].there = false; return 0; }
typedef int pthread_mutex_t; 
#define PTHREAD_MUTEX_INITIALIZER 0
static int pthread_mutex_lock(pthread_mutex_t *m) { assert(!*m); *m = 1; return 0; }
static int pthread_mutex_unlock(pthread_mutex_t *m) { assert(*m); *m = 0; return 0; }
#define DISPATCH_TIME_NOW 0
#define NSEC_PER_SEC 1000000000ull
#define QOS_CLASS_DEFAULT 21
static uint64_t dispatch_time(uint64_t from, int64_t ns) { return from + (uint64_t)ns; }
static int dispatch_get_global_queue(int a, int b) { return a + b; }
static void dispatch_after_f(uint64_t when, int queue, void *context, void (*f)(void *)) { (void)queue; assert(context == NULL); after_s = (unsigned)(when / NSEC_PER_SEC); later = f; }
void hakios_camera_say(const char *format, ...) { va_list a; size_t l = strlen(said); va_start(a, format); vsnprintf(said + l, sizeof said - l, format, a); va_end(a); }
#include "lenses.h"

/* another cameracaptured: nothing of the one before but the files */
static void again(void) { decided = false; given = trying = refused = 0; later = NULL; said[0] = 0; assert(!handles && !lenses_lock); }
static unsigned count(void) { unsigned n = 0; for (int i = 0; i < 8; i++) n += files[i].there; return n; }
static bool both(void) { return hakios_camera_lens(3) && hakios_camera_lens(4); }
static bool none(void) { return !hakios_camera_lens(3) && !hakios_camera_lens(4); }

int main(void) {
 kernel_is_called = "Darwin Kernel 1"; kernel_offers = 0x1e;
 assert(both() && !hakios_camera_lens(1) && !hakios_camera_lens(2) && !hakios_camera_lens(0) && !hakios_camera_lens(77) && after_s == 20 && count() == 1);
 later(NULL); assert(count() == 0 && strstr(said, "the ultra-wide, the telephoto"));
 /* streams that go well leave nothing, however often, and a stop without a start neither */
 for (int i = 0; i < 5; i++) { hakios_camera_lens_try(3, true); hakios_camera_lens_try(3, true); assert(count() == 1); hakios_camera_lens_try(3, false); hakios_camera_lens_try(3, false); hakios_camera_lens_try(4, false); assert(count() == 0); }
 hakios_camera_lens_try(1, true); hakios_camera_lens_try(2, true); hakios_camera_lens_try(99, true); assert(count() == 0);
 /* what the kernel does not offer */
 again(); kernel_offers = 6; assert(none() && later == NULL && count() == 0 && !strstr(said, "telephoto"));
 again(); kernel_offers = 0x16; assert(!hakios_camera_lens(3) && hakios_camera_lens(4)); later(NULL);
 again(); no_sysctl = true; assert(none()); no_sysctl = false; kernel_offers = 0x1e;
 /* two starts that never lasted: two cameras; the kernel after it tries again */
 again(); assert(both()); again(); assert(both()); again(); assert(none() && strstr(said, "two again") && later == NULL);
 again(); assert(none()); kernel_is_called = "Darwin Kernel 2"; again(); assert(both()); later(NULL); again(); assert(both()); later(NULL); assert(count() == 0);
 /* a lens whose stream took cameracaptured down twice goes, the other stays */
 for (int i = 0; i < 2; i++) { again(); assert(both()); later(NULL); hakios_camera_lens_try(4, true); }
 again(); assert(hakios_camera_lens(3) && !hakios_camera_lens(4) && strstr(said, "camera 4 was started 2 times")); later(NULL);
 /* and once is not twice */
 again(); hakios_camera_lens_try(3, true); again(); assert(hakios_camera_lens(3)); later(NULL); hakios_camera_lens_try(3, true); hakios_camera_lens_try(3, false);
 again(); assert(hakios_camera_lens(3)); later(NULL);
 /* a file that says nothing is no try */
 { int i = find("/T//b2l-lens-3", true); strcpy(files[i].text, "x"); again(); assert(hakios_camera_lens(3)); }
 /* Live Photos are counted the same way, and take no lens with them */
 for (unsigned i = 0; i < 3; i++) { again(); assert(hakios_camera_tries(HAKIOS_CAMERA_TRY_LIVE) == i); hakios_camera_try(HAKIOS_CAMERA_TRY_LIVE, true); hakios_camera_try(HAKIOS_CAMERA_TRY_LIVE, true); assert(hakios_camera_lens(3)); later(NULL); }
 hakios_camera_try(HAKIOS_CAMERA_TRY_LIVE, false); assert(hakios_camera_tries(HAKIOS_CAMERA_TRY_LIVE) == 0); hakios_camera_try(40, true); assert(hakios_camera_tries(40) == 0);
 /* what goes but is too slow: kept from the next start on, whatever ends well meanwhile, and no lens with it; another kernel tries anew */
 again(); hakios_camera_try(HAKIOS_CAMERA_TRY_HDR, true); hakios_camera_try(HAKIOS_CAMERA_TRY_HDR, false); assert(hakios_camera_tries(HAKIOS_CAMERA_TRY_HDR) == 0);
 hakios_camera_refused(HAKIOS_CAMERA_TRY_HDR); hakios_camera_try(HAKIOS_CAMERA_TRY_HDR, false); hakios_camera_try(HAKIOS_CAMERA_TRY_HDR, true); hakios_camera_try(HAKIOS_CAMERA_TRY_HDR, false); hakios_camera_refused(40);
 assert(hakios_camera_tries(HAKIOS_CAMERA_TRY_HDR) == HAKIOS_CAMERA_TRIES); again(); assert(hakios_camera_tries(HAKIOS_CAMERA_TRY_HDR) == HAKIOS_CAMERA_TRIES && hakios_camera_lens(3));
 { const char *was = kernel_is_called; kernel_is_called = "another kernel"; again(); assert(hakios_camera_tries(HAKIOS_CAMERA_TRY_HDR) == 0); kernel_is_called = was; }
 puts("the lenses: offered as the kernel says, taken away after two tries that never ended, only what was tried, only for that kernel");
 return 0;
}
'''


def main():
    text = (CAMERA / "camera_lenses.c").read_text(encoding="utf-8")
    header = (ROOT / "userspace/camera27/camera_lenses.h").read_text(encoding="utf-8")
    text = text.replace('#include "camera_lenses.h"\n', "".join(re.findall(r"^#define HAKIOS_CAMERA_.*\n", header, flags=re.M)))
    text = re.sub(r"^#include .*\n", "", text, flags=re.M).replace("void hakios_camera_say(const char *format, ...) __attribute__((format(printf, 1, 2)));    /* camera_say.c */\n", "")
    with tempfile.TemporaryDirectory() as d:
        source, exe = Path(d) / "t.c", Path(d) / "t"
        source.write_text(TEST.replace('#include "lenses.h"\n', text), encoding="utf-8")
        subprocess.run(["cc", "-std=gnu11", "-O1", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", "-fsanitize=address,undefined", str(source), "-o", str(exe)], check=True)
        print(subprocess.run([str(exe)], check=True, capture_output=True, text=True).stdout.strip())

    device = (CAMERA / "camera_device.c").read_text(encoding="utf-8")
    shim = (CAMERA / "camera27.c").read_text(encoding="utf-8")
    formats = (CAMERA / "camera_formats.c").read_text(encoding="utf-8")
    header = (CAMERA / "hakios.camera.h").read_text(encoding="utf-8")
    kernel = (ROOT / "xnu-overlay/bsd/dev/b2l_camera.c").read_text(encoding="utf-8")
    numbers = {n: int(re.search(rf"#define HAKIOS_CAMERA_SENSOR_{n} (\d)u", header)[1]) for n in ("ULTRA", "TELE")}
    assert numbers == {"ULTRA": 3, "TELE": 4}
    # the profile's entry, the stream and its format are of one name and one size, for each of the four
    cut = dict((name, (int(w), int(h), lens)) for name, w, h, lens in re.findall(r'\{ "([\w ]+ Camera)", (\d+), (\d+), (\w+) \}', shim))
    table = device[device.index("} cameras[4] = {"):device.index("#define CAMERAS")]
    table = table.replace(table[table.index("#else"):table.index("#endif")], "")
    streams = re.findall(r'\{ (\w+), "([\w ]+ Camera)", "com\.apple\.avfoundation\.avcapturedevice\.built-in_video:(\d)", (0x\w+),', table)
    assert [(n, i, m) for _, n, i, m in streams] == [("Back Camera", "0", "0x0903"), ("Front Camera", "1", "0x0714"),
                                                    ("Back Telephoto Camera", "2", "0x0913"), ("Back Ultra Wide Camera", "5", "0x0972")]
    assert set(cut) == {n for _, n, _, _ in streams}
    offered = {int(s): (int(w), int(h)) for s, w, h in re.findall(r'\{ (\d), "Photo \(cut profile\)", (\d+), (\d+), 30, false,', formats)}
    for sensor, name, _, _ in streams:
        sensor = numbers.get(sensor.replace("HAKIOS_CAMERA_SENSOR_", ""), int(sensor) if sensor.isdigit() else 0)
        assert offered[sensor] == cut[name][:2], name
        assert (cut[name][2] == "0") == (sensor in (1, 2)), name
    # the stream's try is begun as the graph starts it and ends with a stop or the first pictures of this worker
    assert device.count("hakios_camera_lens_try(s->camera->sensor, true);") == 1 and device.count("hakios_camera_lens_try(s->camera->sensor, false);") == 2
    assert "SYSCTL_PROC(_kern, OID_AUTO, b2l_camera_lenses," in kernel and '"kern.b2l_camera_lenses"' in text


if __name__ == "__main__":
    main()
