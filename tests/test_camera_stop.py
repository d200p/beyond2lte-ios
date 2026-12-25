#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""A photograph that was asked for before another lens is chosen, or Camera is left (userspace/camera27/camera_device.c,
stop_waits()), in a time made up here.

iOS stops in this order: whoever is asked first (camera27.c's willStopGraph:), a second for what is in flight, the request called
off, the stream stopped. The photograph has to be out of iOS's queue before the request is called off, however long it took, and
nothing may be waited for when there is none, nor for ever.
"""
import os
import re
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
CAMERA = ROOT / "userspace/camera27"
device = (CAMERA / "camera_device.c").read_text(encoding="utf-8")
shim = (CAMERA / "camera27.c").read_text(encoding="utf-8")
WAITS = device[device.index("#define STOP_PHOTOGRAPH_MS"):device.index("void\nhakios_camera_graph_stops(void)")]

TEST = r"""
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#define OUTPUTS 3
#define CFSTR(s) s
struct output { const void *volatile on_its_way; };
struct photos { int left; };
struct stream { struct output out[OUTPUTS]; struct photos photos; volatile bool running, graph_running, ending; unsigned stills_wanted; uint64_t stills_given; };
static struct stream S;
static uint64_t now;
static int read_at, made_at, taken_at, again_at; /* ms from the start of the stop; -1: never */
static bool drew;
static int output_index(const char *name) { (void)name; return 2; }
static uint64_t camera_now_ms(void) { return now; }
static int photos_left(struct photos *p) { return p->left; }
#define say(...) ((void)0)
static void usleep(unsigned us) {
 for (unsigned i = 0; i < us / 1000; i++) {
  now++;
  drew = drew || !S.ending;
  if ((int)now == read_at) { S.photos.left++; S.stills_wanted--; }
  if ((int)now == made_at) { S.photos.left--; S.out[2].on_its_way = &S; S.stills_given++; }
  if ((int)now == taken_at) { S.out[2].on_its_way = NULL; }
  if ((int)now == again_at) { S.graph_running = false; }
 }
}
WAITS
static int stop(unsigned wanted, int left, int read, int made, int taken) {
 S = (struct stream){ .photos = { left }, .running = true, .graph_running = true, .stills_wanted = wanted };
 now = 0; read_at = read; made_at = made; taken_at = taken; again_at = -1; drew = false;
 stop_waits(&S);
 assert(!S.ending && !drew);
 return (int)now;
}
int main(void) {
 int t;
 /* none: at once */
 t = stop(0, 0, -1, -1, -1); assert(t == 0);
 /* being made, for as long as each of boot 165's took, and taken out of the queue late */
 for (int ms = 200; ms < 9000; ms += 350) for (int late = 1; late < 400; late += 57) { t = stop(0, 1, -1, ms, ms + late); assert(S.out[2].on_its_way == NULL && t >= ms + late + 40 && t < ms + late + 120); }
 /* asked for, and its frames still to be read */
 t = stop(1, 0, 700, 4000, 4030); assert(S.stills_given == 1 && S.out[2].on_its_way == NULL && t >= 4070 && t < 4200);
 /* one that never comes, and one nobody takes: not for ever */
 t = stop(0, 1, -1, -1, -1); assert(t >= 10000 && t <= 13000);
 t = stop(1, 0, -1, -1, -1); assert(t >= 1000 && t <= 3000);
 t = stop(0, 1, -1, 3000, -1); assert(t >= 3500 && t <= 4500);
 /* the graph was stopped by somebody else meanwhile */
 S.graph_running = false; now = 0; S.photos.left = 1; stop_waits(&S); assert(now == 0);
 puts("ok");
 return 0;
}
"""
BROKEN = [
    ("given up after four seconds", "STOP_PHOTOGRAPH_MS      12000", "STOP_PHOTOGRAPH_MS      4000"),
    ("answered as soon as it was given", "still->on_its_way != NULL && camera", "false && camera"),
    ("one that is wanted not waited for", "< STOP_WANTED_MS", "< 100"),
    ("waited for ever", "camera_now_ms() - from < STOP_PHOTOGRAPH_MS && ", "camera_now_ms() < 60000 && "),
    ("the viewfinder drawn all the while", "	s->ending = true;", "	(void)0;"),
]

# iOS is asked in the right order, and by the graph that is stopping, before its own second begins
hook = shim[shim.index("\nb2l_will_stop_graph("):]
hook = hook[:hook.index("\n}\n")]
assert hook.index("if (!at_once)") < hook.index("hakios_camera_graph_stops();") < hook.index("b2l_stop_orig)(self, s, at_once)")
assert re.search(r'objc_getClass\("BWStillImageCoordinatorNode"\);\s+Method m = c \? class_getInstanceMethod\(c, sel_registerName\("willStopGraph:"\)\)', shim)
# ... and the stream's own stop, which comes after the request was called off, waits for none
stop = device[device.index("\nstream_stop(CMBaseObjectRef o)"):]
stop = stop[:stop.index("\n}\n")]
assert "photos_left" not in stop and "stop_waits" not in stop and "stills_wanted" not in stop
# the photograph is on its way before iOS has it, and no longer when its attachments are asked for
give = device[device.index("\npicture_give("):]
assert give.index("out->on_its_way = pb;") < give.index("((pixel_buffer_handler)out->handler)(pb")
adds = device[device.index("\nstream_add_attachments("):]
assert adds.index("on_its_way == image") < adds.index("return 0;")
# there is no moment in which a photograph is neither wanted nor being made
take = device[device.index("p->asked_us = from;"):]
assert take.index("photos_give(&s->photos, p);") < take.index("s->stills_wanted -= ")

if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as tmp:
        def run(name, waits):
            source = Path(tmp) / f"{name}.c"
            source.write_text(TEST.replace("WAITS", waits, 1), encoding="utf-8")
            subprocess.run(["cc", "-std=gnu11", "-O1", "-Wall", "-Wextra", "-Werror", "-Wno-unused-variable", str(source), "-o", str(Path(tmp) / name)], check=True)
            return subprocess.run([str(Path(tmp) / name)], capture_output=True, text=True, timeout=20, env={**os.environ})

        good = run("good", WAITS)
        assert good.returncode == 0, good.stderr
        for i, (what, old, new) in enumerate(BROKEN):
            assert WAITS.count(old) == 1, (what, WAITS.count(old))
            assert run(f"broken{i}", WAITS.replace(old, new)).returncode != 0, what
    print(f"camera stop: the photograph is waited for before iOS calls it off; {len(BROKEN)} ways to lose it broken on purpose noticed")
