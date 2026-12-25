#!/usr/bin/env python3
"""Round 151: when a film is offered iOS's stereo (userspace/camera27/film_sound.h), over the lives of cameracaptured: one
channel first; stereo after one that worked; back to one channel, for good, if the sound does not start with it."""
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
camera = (ROOT / "userspace/camera27/camera27.c").read_text(encoding="utf-8")
# What names this model to the capture stack was taken out with the traces around it once (round 151): the cameras need it.
assert camera.count("b2l_model_name_fix();") == 1 and "NSEC_PER_SEC / 2), dispatch_get_global_queue(0, 0), ^{\n\t\tb2l_model_name_fix();" in camera
assert 'if (!film_stereo) CFDictionarySetValue(dev, CFSTR("stereoAudioCaptureSupported"), kCFBooleanFalse);' in camera
assert camera.index("film_sound_was(started);") < camera.index("bool go_on = audio_source_go_on(started, code);")
TEST = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
enum { K_RDONLY = 0, K_WRONLY = 1, K_CREAT = 0x200, K_TRUNC = 0x400 };
#undef O_RDONLY
#undef O_WRONLY
#undef O_CREAT
#undef O_TRUNC
#define O_RDONLY K_RDONLY
#define O_WRONLY K_WRONLY
#define O_CREAT K_CREAT
#define O_TRUNC K_TRUNC
static int file = -1, open_now, writes; static bool full;
static int k_open(const char *path, int flags, ...) { assert(!strcmp(path, "f")); if (flags == O_RDONLY ? file < 0 : full) return -1; if (flags != O_RDONLY) file = 0; open_now++; return 5; }
static int k_close(int fd) { assert(fd == 5); open_now--; return 0; }
static long k_read(int fd, void *p, size_t n) { assert(fd == 5 && n == 1); if (!file) return 0; *(char *)p = (char)file; return 1; }
static long k_write(int fd, const void *p, size_t n) { assert(fd == 5 && n == 1); file = *(const char *)p; writes++; return 1; }
#define open k_open
#define close k_close
#define read k_read
#define write k_write
#include "film_sound.h"
/* one life of cameracaptured: what is offered, then some starts of the sound */
static bool life(uint64_t mode, int starts, bool works) {
 const bool offered = film_sound_offered(mode, film_sound_letter("f"));
 for (int i = 0; i < starts; i++) { const char next = film_sound_after(film_sound_letter("f"), offered, works); if (next) film_sound_write("f", next); }
 assert(!open_now); return offered;
}
int main(void) {
 assert(!life(1, 0, true) && file == -1);                                        /* nothing was recorded: nothing is known */
 assert(!life(1, 3, false) && file == -1);                                       /* the first sound does not even start with one channel */
 assert(!life(1, 3, true) && file == 'M' && writes == 1);
 assert(life(1, 2, true) && file == 'S' && writes == 2);
 assert(life(1, 5, false) && file == 'S');                                       /* it has worked: a failure is something else */
 file = 'M'; assert(life(1, 1, false) && file == 'N' && !life(1, 4, true) && file == 'N' && !life(1, 1, false));
 file = 'x'; assert(!life(1, 1, true) && file == 'M'); file = 0; assert(!life(1, 0, true));
 file = -1; assert(life(2, 1, true) && file == 'S'); file = 'N'; assert(life(2, 1, true) && file == 'S');
 file = 'S'; assert(!life(3, 2, true) && !life(0, 0, true) && file == 'S');
 file = -1; full = true; assert(!life(1, 3, true) && file == -1);
 puts("PASS"); return 0;
}
'''
with tempfile.TemporaryDirectory() as tmp:
    src, exe = Path(tmp) / "film.c", Path(tmp) / "film"
    src.write_text(TEST, encoding="utf-8")
    subprocess.run(["clang", "-std=gnu11", "-g", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", "-I", str(ROOT / "userspace/camera27"),
                    str(src), "-o", str(exe)], check=True)
    run = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
    assert run.returncode == 0 and run.stdout.strip() == "PASS", run.stdout + run.stderr
print("test_film_sound: ok")
