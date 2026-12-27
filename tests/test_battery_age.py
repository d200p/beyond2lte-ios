#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""userspace/b2l-aging.c (round 154): backboardd says that the phone is not slowed down because of the battery's age, which
Settings waits for before it shows the battery's health. The file itself runs here against a made-up notifyd that keeps a
name's state only while somebody is registered for it, as iOS's does."""
import re
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
source = (ROOT / "userspace/b2l-aging.c").read_text(encoding="utf-8")
assert "userspace/b2l-aging.c" in (ROOT / "scripts/build-gpu-library.py").read_text(encoding="utf-8"), "not in backboardd's library"
assert "notify_cancel" not in source, "a cancelled registration takes the state away"
peak = (ROOT / "userspace/b2l-peak.h").read_text(encoding="utf-8")
assert "notify_cancel" not in peak and '"WeightedRa", s->milliohms' in (ROOT / "xnu-overlay/iokit/Kernel/arm/B2LBattery.cpp").read_text(encoding="utf-8")
assert "b2l_peak_say()" in (ROOT / "userspace/b2l-kbd.c").read_text(encoding="utf-8"), "root's locationd does not say the limit"
source = source.replace('#include "b2l-peak.h"\n', peak)
code = re.sub(r"^#include .*\n", "", source, flags=re.M)
# called by main() for each scene, and not by the loader before it
code = code.replace("__attribute__((constructor))", "", 1)

HARNESS = r"""
#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#define NOTIFY_STATUS_OK 0
typedef int thread_of_the_test;
#define pthread_t thread_of_the_test
static const char *program = "/usr/libexec/backboardd", *variable;
static bool no_daemon, no_state;
static int registered, posted, threads, slept;
static uint64_t state, limit;
static bool is_root;
static char said[200], peak_said[200];
static unsigned getuid_(void) { return is_root ? 0 : 501; }
#define getuid getuid_
static const char *getenv_(const char *name) { return variable && !strcmp(variable, name) ? "1" : NULL; }
#define getenv getenv_
static int getpid_(void) { return 65; }
#define getpid getpid_
static unsigned sleep_(unsigned s) { slept += (int)s; return 0; }
#define sleep sleep_
static int pthread_setname(const char *name) { assert(strlen(name) < 64); return 0; }
#define pthread_setname_np pthread_setname
static uint32_t notify_register_check(const char *name, int *token)
{
	if (no_daemon) return 9;
	if (!strcmp(name, "com.apple.system.batteryHealth.p0Threshold")) { *token = 8; return 0; }
	assert(!strcmp(name, "com.apple.thermalmonitor.ageAwareMitigationState"));
	*token = 7;
	registered++;
	return 0;
}
static uint32_t notify_set_state(int token, uint64_t to) { if (token == 8) { if (!is_root) return 2; limit = to; return 0; } assert(token == 7 && registered); if (no_state) return 5; state = to; return 0; }
static uint32_t notify_get_state(int token, uint64_t *to) { assert(token == 7 && registered); *to = state; return 0; }
/* (whoever is told reads the state at once: it must be there already) */
static uint32_t notify_post(const char *name) { if (strstr(name, "p0Threshold")) { assert(limit == 130); return 0; } assert(strstr(name, "ageAware") && state == 2); posted++; return 0; }
static int thread_create(pthread_t *t, const void *a, void *(*body)(void *), void *arg) { (void)a; *t = 1; threads++; body(arg); return 0; }
#define pthread_create thread_create
static int pthread_detach_(pthread_t t) { (void)t; return 0; }
#define pthread_detach pthread_detach_
#define proc_pidpath made_up_pidpath
#define b2l_gpu_log made_up_log
%s
int proc_pidpath(int pid, void *path, uint32_t size)
{
	(void)pid;
	if (size < 1024 || size > 4096 || !program) return 0;       /* iOS's own limits */
	snprintf(path, size, "%%s", program);
	return (int)strlen(path);
}
/* the library's connection to the kernel opens after the third try */
bool b2l_gpu_log(const char *line) { if (slept < 3) return false; snprintf(strstr(line, "peak") ? peak_said : said, 200, "%%s", line); return true; }
int main(int argc, char **argv)
{
	assert(argc == 2);
	switch (argv[1][0]) {
	case 'g': aging_start(); assert(state == 2 && posted == 1 && registered == 1 && strstr(said, "said to iOS"));
		assert(!limit && strstr(peak_said, "not for this program to say (status 2, user 501)")); return 0;
	case 'r': is_root = true; aging_start(); assert(limit == 130 && state == 2 && strstr(peak_said, "130 mOhm said to powerd (status 0, user 0)")); return 0;
	case 'h': variable = "B2L_MTL_TEST"; break;
	case 's': variable = "B2L_MTL_SWEEP"; break;
	case 'o': program = "/usr/libexec/other"; break;
	case 'p': program = NULL; break;
	case 'n': no_daemon = true; aging_start(); assert(!posted && strstr(said, "NOT SAID (status 9")); return 0;
	case 't': no_state = true; aging_start(); assert(!posted && strstr(said, "NOT SAID (status 5")); return 0;
	default: assert(0);
	}
	aging_start();
	assert(!threads && !registered && !said[0]);
	return 0;
}
"""


def build(folder, text):
    folder.mkdir()
    c, exe = folder / "t.c", folder / "t"
    c.write_text(HARNESS % text, encoding="utf-8", newline="\n")
    subprocess.run(["cc", "-std=gnu11", "-Wall", "-Wextra", "-Werror", "-Wno-unused-parameter", str(c), "-o", str(exe)], check=True)
    return exe


def broken(old, new):
    assert code.count(old) == 1, old
    return code.replace(old, new)


with tempfile.TemporaryDirectory() as tmp:
    good = build(Path(tmp) / "good", code)
    for scene in "grhsopnt":
        assert subprocess.run([str(good), scene], capture_output=True).returncode == 0, "scene " + scene
    for i, (scene, text) in enumerate((("g", broken("#define NOT_SLOWED_DOWN 2", "#define NOT_SLOWED_DOWN 1")),
                                       ("g", broken("#define PATH_ROOM       4096", "#define PATH_ROOM       256")),
                                       ("s", broken('getenv("B2L_MTL_SWEEP") != NULL', "false")))):
        assert subprocess.run([str(build(Path(tmp) / str(i), text)), scene], capture_output=True).returncode != 0, "broken variant %d" % i
print("battery's age: said once by backboardd alone, before it is announced, and said in the log when it cannot be: PASS")
