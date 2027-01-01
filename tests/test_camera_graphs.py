#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Graphs that come to nothing (userspace/camera27/camera_graphs.h): when the offer of films in HDR is taken back, and how long the next graph waits.

Boot 199 as its log has it: graph after graph with its format set and given back before an output is switched on. Then days that go well, with every kind of
leaving early, and nothing is taken back; a graph in HDR that fails while the others work; a camera that is broken for another reason, which takes the offer
with it once and then is asked no more than once a second. And that the stream calls each of these where it should.
"""
from pathlib import Path
import re
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
CAMERA = ROOT / "userspace/camera27"
TEST = r'''
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "camera_graphs.h"

static struct graphs all; static struct graph g; static uint64_t now = 100000; static bool offered = true;
static void fresh(void) { memset(&all, 0, sizeof all); memset(&g, 0, sizeof g); offered = true; now += 60000; }
enum { REFUSED, LEFT, QUICK, DARK, STILLS, GOOD };      /* given back at its colours; ready and left; started and left; no picture for 3 s; photographs alone; pictures */
static int one(bool hdr, int kind) {
	now += graph_waits(&all, now); graph_asked(&g, hdr); now += 20;
	if (kind == REFUSED) return graph_ends(&g, &all, offered, now);
	g.on = true; if (kind == LEFT) return graph_ends(&g, &all, offered, now);
	graph_starts(&g, kind != STILLS, now); now += kind == QUICK ? 300 : 3000;
	if (kind == GOOD) { graph_gives(&g, &all); graph_gives(&g, &all); }
	return graph_ends(&g, &all, offered, now);
}

int main(void) {
	/* boot 199: taken back at the second, and not a third one at full speed */
	fresh(); assert(one(false, REFUSED) == GRAPH_FAILED && graph_waits(&all, now) == 0); assert(one(false, REFUSED) == GRAPH_TAKE_BACK);
	offered = false; for (int i = 0; i < 6; i++) assert(one(false, REFUSED) == GRAPH_FAILED);
	{ uint64_t from = now; for (int i = 0; i < 60; i++) { assert(one(false, REFUSED) == GRAPH_FAILED); assert(graph_waits(&all, now) == GRAPH_MOST_MS); } assert(now - from >= 60000 && now - from < 62000); }
	/* and once it works again nobody waits */
	assert(one(false, GOOD) == GRAPH_SAYS_NOTHING && graph_waits(&all, now) == 0 && all.row == 0);
	/* one that failed, one that worked, one that failed: no */
	fresh(); assert(one(false, REFUSED) == GRAPH_FAILED); assert(one(false, GOOD) == GRAPH_SAYS_NOTHING); for (int i = 0; i < 5; i++) assert(one(false, REFUSED) == GRAPH_FAILED);
	/* somebody who comes and goes, before anything has worked and after: nothing of this is a failure */
	fresh(); for (int i = 0; i < 20; i++) { assert(one(i & 1, LEFT) == GRAPH_SAYS_NOTHING); assert(one(i & 1, QUICK) == GRAPH_SAYS_NOTHING); assert(one(i & 1, STILLS) == GRAPH_SAYS_NOTHING); } assert(all.failed[0] == 0 && all.failed[1] == 0);
	/* (but it does not go at full speed either) */
	assert(graph_waits(&all, now) == GRAPH_MOST_MS); assert(graph_waits(&all, now + GRAPH_ROW_MS + 1) == 0);
	fresh(); for (int i = 0; i < 20; i++) { assert(one(false, STILLS) == GRAPH_SAYS_NOTHING); assert(graph_waits(&all, now) == 0); }
	/* a graph that runs in the dark: two of them as well */
	fresh(); assert(one(false, DARK) == GRAPH_FAILED); assert(one(false, LEFT) == GRAPH_SAYS_NOTHING); assert(one(false, DARK) == GRAPH_TAKE_BACK);
	/* the others work, HDR does not: HDR's own two, whatever works in between; and the others are as they were */
	fresh(); assert(one(false, GOOD) == 0); assert(one(true, REFUSED) == GRAPH_FAILED); assert(one(false, GOOD) == 0); assert(one(true, DARK) == GRAPH_TAKE_BACK);
	/* HDR has worked: a failure is a failure, and nothing is taken back, of either kind */
	fresh(); assert(one(true, GOOD) == 0); for (int i = 0; i < 5; i++) { assert(one(true, REFUSED) == GRAPH_FAILED); assert(one(false, REFUSED) == GRAPH_FAILED); }
	/* one of each, when nothing has worked: not two of anything yet */
	fresh(); assert(one(true, REFUSED) == GRAPH_FAILED); assert(one(false, REFUSED) == GRAPH_FAILED); assert(one(false, REFUSED) == GRAPH_TAKE_BACK);
	/* not offered: nothing to take back */
	fresh(); offered = false; for (int i = 0; i < 5; i++) assert(one(i & 1, REFUSED) == GRAPH_FAILED);
	/* streams given back that nobody gave a format (iOS's own round at the start), twice ended, or started again without one */
	fresh(); for (int i = 0; i < 9; i++) assert(graph_ends(&g, &all, true, now) == GRAPH_SAYS_NOTHING);
	graph_starts(&g, true, now); now += 9000; assert(graph_ends(&g, &all, true, now) == GRAPH_SAYS_NOTHING && all.row == 0);
	assert(one(false, REFUSED) == GRAPH_FAILED && graph_ends(&g, &all, true, now) == GRAPH_SAYS_NOTHING && all.row == 1);
	/* the wait grows and never by a jump back */
	fresh(); { uint32_t was = 0; for (int i = 0; i < 12; i++) { const uint32_t w = graph_waits(&all, now); assert(w >= was && w <= GRAPH_MOST_MS && (i < 3 ? w == 0 : w >= 50)); was = w; (void)one(false, REFUSED); } assert(was == GRAPH_MOST_MS); }
	puts("graphs: two that failed take the offer back, who leaves early does not, and nobody asks at full speed for ever"); return 0;
}
'''
BROKEN = [
    ("only graphs in HDR counted, as in boot 199", "&& (was.hdr || !all->worked[0])", "&& was.hdr"),
    ("taken back at the first", "#define GRAPH_TWICE     2u", "#define GRAPH_TWICE     1u"),
    ("taken back though others have worked", "&& (was.hdr || !all->worked[0])", ""),
    ("taken back though HDR has worked", "&& !all->worked[1] ", ""),
    ("who leaves at once taken for a failure", "was.started ? now_ms - was.since_ms < GRAPH_RUNS_MS : was.on", "was.started ? false : was.on"),
    ("ready and left taken for a failure", ": was.on) {", ": false) {"),
    ("nobody waits", "all->row >= 8 ? GRAPH_MOST_MS", "all->row >= 8 ? 0"),
    ("the wait goes on after a good one", "	all->row = 0;\n", ""),
    ("photographs without a viewfinder taken for failures", " || (was.started && !was.moving)", ""),
    ("a failure of one kind forgotten when the other works", "all->failed[g->hdr] = 0;", "all->failed[0] = all->failed[1] = 0;"),
    ("streams without a format counted", "if (!was.asked || was.given", "if (was.given"),
]


def called():
    """the stream and the device call it, each where it belongs"""
    text = (CAMERA / "camera_device.c").read_text(encoding="utf-8")

    def body(name):
        at = re.search(rf"^{name}\(.*?^\}}\n", text, flags=re.M | re.S)
        assert at, name
        return at.group(0)

    formats = body("stream_set_property")
    assert formats.index("s->hdr_chosen =") < formats.index("graph_asked(&s->graph, s->hdr_chosen)") and "s->graph.on = true;" in formats
    begin = body("stream_begin")
    assert begin.index("graph_starts(&s->graph, moving") < begin.index("if (running) {")
    stop = body("stream_stop")
    assert stop.index("pthread_join(s->worker") < stop.index("graph_end(s);")
    assert "graph_gives(&s->graph, &graphs);" in body("deliver")
    request, relinquish = body("device_request_streams"), body("device_relinquish_streams")
    assert "graph_waits(&graphs" in request and "usleep(waits * 1000)" in request
    assert "graph.asked && !stream_of(st)->graph.started" in relinquish and "graph_end(stream_of(st));" in relinquish
    back = body("films_back")
    assert back.index("hakios_camera_refused(HAKIOS_CAMERA_TRY_HDR)") < back.index("films.is = 0;") < back.index("hakios_camera_tries(") < back.index("if (again && pthread_create(")


if __name__ == "__main__":
    called()
    header = (CAMERA / "camera_graphs.h").read_text(encoding="utf-8")
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        (tmp / "t.c").write_text(TEST, encoding="utf-8")

        def build(text):
            (tmp / "camera_graphs.h").write_text(text, encoding="utf-8")
            subprocess.run(["cc", "-std=gnu11", "-O1", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined", "-I", str(tmp), str(tmp / "t.c"), "-o", str(tmp / "t")], check=True)
            return subprocess.run([str(tmp / "t")], check=False, capture_output=True, text=True)

        whole = build(header)
        assert whole.returncode == 0, whole.stdout + whole.stderr
        print(whole.stdout, end="")
        for what, old, new in BROKEN:
            assert header.count(old) == 1, (what, header.count(old))
            assert build(header.replace(old, new)).returncode != 0, f"not caught: {what}"
        print(f"{len(BROKEN)} variants broken on purpose caught: PASS")
