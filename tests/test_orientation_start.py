#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""The start of userspace/b2l-orientation.c (round 137). On boot 140 the screen never turned: the constructor asked
proc_pidpath() for the program's path with less room than PROC_PIDPATHINFO_MAXSIZE's least (1024), got ENOMEM and
returned without a word. Here the constructor itself runs against made-up calls that refuse as iOS's do: it must start
in backboardd and must say why whenever it does not."""
import re
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
source = (ROOT / "userspace/b2l-orientation.c").read_text(encoding="utf-8")
room = re.search(r"^#define PATH_ROOM\s+\d+$", source, re.M)[0]
start = source[source.index("__attribute__((constructor))"):]
# called by main() for each scene, and not by the loader before it
start = start.replace("__attribute__((constructor))", "", 1)
assert start.count("return;") == 1, "a silent return more than the one for b2l-gpu.c's helpers"

HARNESS = r"""
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
%s
#define DEVICE "/dev/hakios-orientation"
#define O_RDONLY 0
#define O_CLOEXEC 1
#undef errno
#define errno 12
typedef int thread_of_the_test;
#define pthread_t thread_of_the_test
static int device = -1;
static const char *program, *said, *variable;
static bool no_device, taken_over, other_coremotion;
static char kept[200];
static const char *getenv_(const char *name) { return variable && !strcmp(variable, name) ? "1" : NULL; }
#define getenv getenv_
static int getpid_(void) { return 65; }
#define getpid getpid_
/* iOS: the room must be from 1024 (four MAXPATHLEN at most), whatever the path's length */
static int proc_pidpath(int pid, char *path, uint32_t size)
{
	(void)pid;
	if (size < 1024 || size > 4096 || !program) return 0;
	snprintf(path, size, "%%s", program);
	return (int)strlen(path);
}
static int open_(const char *path, int flags) { (void)flags; return !no_device && !strcmp(path, DEVICE) ? 5 : -1; }
#define open open_
static int close_(int fd) { assert(fd == 5); return 0; }
#define close close_
static bool take_over(void) { taken_over = !other_coremotion; return taken_over; }
static void *turn_thread(void *arg) { said = arg ? strcpy(kept, arg) : "started"; return NULL; }
static int thread_create(pthread_t *t, const void *a, void *(*body)(void *), void *arg) { (void)a; *t = 1; body(arg); return 0; }
#define pthread_create thread_create
static int pthread_detach_(pthread_t t) { (void)t; return 0; }
#define pthread_detach pthread_detach_
%s
int main(int argc, char **argv)
{
	assert(argc == 2);
	program = "/usr/libexec/backboardd";
	switch (argv[1][0]) {
	case 'g': orientation_start(); assert(said && !strcmp(said, "started") && taken_over && device == 5); break;
	case 'h': variable = "B2L_MTL_TEST"; orientation_start(); assert(!said && !taken_over); break;
	case 'p': program = NULL; orientation_start(); assert(said && strstr(said, "path is not known")); break;
	case 'o': program = "/usr/libexec/other"; orientation_start(); assert(said && strstr(said, "/usr/libexec/other")); break;
	case 'd': no_device = true; orientation_start(); assert(said && strstr(said, "does not open")); break;
	case 'c': other_coremotion = true; orientation_start(); assert(said && strstr(said, "left as it is") && device == -1); break;
	default: assert(0);
	}
	return 0;
}
"""


def build(folder, room_line):
    c, exe = folder / "t.c", folder / "t"
    c.write_text(HARNESS % (room_line, start), encoding="utf-8", newline="\n")
    subprocess.run(["cc", "-std=gnu11", "-Wall", "-Wextra", "-Werror", "-Wno-unused-parameter", str(c), "-o", str(exe)], check=True)
    return exe


with tempfile.TemporaryDirectory() as tmp:
    for name in ("good", "1"):
        (Path(tmp) / name).mkdir()
    good, small = build(Path(tmp) / "good", room), build(Path(tmp) / "1", "#define PATH_ROOM 256")
    for scene in "ghpodc":
        assert subprocess.run([str(good), scene], capture_output=True).returncode == 0, "scene " + scene
    assert subprocess.run([str(small), "g"], capture_output=True).returncode != 0, "build 129's room goes unnoticed"
print("orientation: starts in backboardd, says why when it does not, and build 129's room is caught: PASS")
