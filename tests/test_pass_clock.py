#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 131: the GPU's time a render pass at a time (scripts/mesa/b2l-target/b2l_pass_clock.h).

Boot 131's kernel lines said that 88% of the GPU's time is fragment jobs over the whole panel and could not say
what they draw. One command buffer in sixteen now waits at the end of each of its passes and the clock keeps what
the pass was. Run here on the host: which command buffers are picked and when the picking stops; the fragment
functions of a pass, the largest kept and the draws of the others counted; the line of a long pass, word for word;
the table, when it is due, its rows by GPU time and the row of the others; and no line longer than its buffer
(the address sanitizer watches a short one). The Metal layer's side is checked as text: it cannot be built here.
"""
from pathlib import Path
import subprocess, tempfile
ROOT = Path(__file__).resolve().parents[1]
SRC = r'''
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "b2l_pass_clock.h"
static int ids[64];
static void same(const char *got, const char *want) { if (strcmp(got, want) != 0) { printf("got:  %s\nwant: %s\n", got, want); abort(); } }
static void pass(struct b2l_pass_clock *c, const char *name, uint32_t instructions, uint32_t w, uint32_t h, uint32_t loads,
    uint64_t gpu_us, uint64_t now)
{
	struct b2l_pass_clock_pass p;
	char line[B2L_PASS_CLOCK_LINE];
	b2l_pass_clock_open(&p, w, h, 1, 32, 1, loads, false);
	if (name != NULL) b2l_pass_clock_draw(&p, name, name, instructions, (uint64_t)w * h);
	b2l_pass_clock_close(c, &p, gpu_us, now, line, sizeof(line));
}
int main(void)
{
	static struct b2l_pass_clock c;
	struct b2l_pass_clock_pass p;
	char line[B2L_PASS_CLOCK_LINE];
	/* one command buffer in sixteen, the sixteenth */
	unsigned picked = 0;
	for (unsigned i = 0; i < 160; i++) { const bool on = b2l_pass_clock_pick(&c, i); picked += on; assert(on == (i % 16 == 15)); }
	assert(picked == 10);
	/* sizes, as the kernel's */
	assert(b2l_pass_clock_size(1179, 2556) == B2L_PASS_CLOCK_PANEL && b2l_pass_clock_size(1000, 2999) == B2L_PASS_CLOCK_MEDIUM);
	assert(b2l_pass_clock_size(1000, 500) == B2L_PASS_CLOCK_MEDIUM && b2l_pass_clock_size(707, 707) == B2L_PASS_CLOCK_SMALL);
	/* a pass's fragment functions: the three largest, the largest first, the others' draws counted */
	b2l_pass_clock_open(&p, 1179, 2556, 1, 192, 3, 3, true);
	b2l_pass_clock_draw(&p, &ids[0], "small", 289, 1179ull * 2556);
	b2l_pass_clock_draw(&p, &ids[1], "blur", 562, 1179ull * 2556);
	b2l_pass_clock_draw(&p, &ids[0], "small", 289, 1179ull * 1278);
	b2l_pass_clock_draw(&p, &ids[2], "huge", 28500, 1179ull * 2556 / 4);
	assert(p.kept == 3 && p.other_draws == 0 && p.draws == 4);
	assert(strcmp(p.fn[0].name, "huge") == 0 && strcmp(p.fn[1].name, "blur") == 0 && strcmp(p.fn[2].name, "small") == 0);
	assert(p.fn[2].draws == 2);
	b2l_pass_clock_draw(&p, &ids[3], "tiny", 40, 100);              /* smaller than all three: not kept */
	b2l_pass_clock_draw(&p, &ids[3], "tiny", 40, 100);
	assert(p.kept == 3 && p.other_draws == 2);
	b2l_pass_clock_draw(&p, &ids[4], "glass", 2857, 0);             /* larger than the smallest kept: takes its place */
	assert(p.kept == 3 && p.other_draws == 4 && strcmp(p.fn[1].name, "glass") == 0 && strcmp(p.fn[2].name, "blur") == 0);
	b2l_pass_clock_draw(&p, &ids[0], "small", 289, 0);              /* the one that lost its place: an other now */
	b2l_pass_clock_draw(&p, NULL, NULL, 0, 0);                      /* a pipeline with no fragment function */
	assert(p.other_draws == 6 && p.draws == 9);
	/* allowed: 1 + 1 + 0.5 + 0.25 targets and two hundred pixels */
	assert(b2l_pass_clock_tenths(&p) == 27);
	/* a short pass says nothing by itself; a long one does, word for word */
	assert(!b2l_pass_clock_close(&c, &p, 24999, 1000, line, sizeof(line)));
	assert(b2l_pass_clock_close(&c, &p, 104700, 2000, line, sizeof(line)));
	same(line, "pass 104 ms: 1179x2556 x1 192b, 3/3 kept, zs, 9 draws in 2.7 targets; huge 28500 x1, glass 2857 x1, blur 562 x1;"
	    " +6 draws");
	assert(c.passes == 2 && c.used == 1 && c.rows[0].passes == 2 && c.rows[0].loads == 2 && c.rows[0].longest_us == 104700);
	assert(c.rows[0].size == B2L_PASS_CLOCK_PANEL && strcmp(c.rows[0].name, "huge") == 0 && c.first_us == 1000);
	/* a pass with no draw, one colour cleared, no depth */
	b2l_pass_clock_open(&p, 64, 64, 4, 32, 1, 0, false);
	assert(b2l_pass_clock_close(&c, &p, 30000, 3000, line, sizeof(line)));
	same(line, "pass 30 ms: 64x64 x4 32b, 0/1 kept, 0 draws in 0.0 targets;");
	assert(c.used == 2 && strcmp(c.rows[1].name, "(no draw)") == 0 && c.rows[1].size == B2L_PASS_CLOCK_SMALL);
	/* three names longer than a line has room for, on the panel with four samples: cut at thirty characters, the line whole */
	b2l_pass_clock_open(&p, 1179, 2556, 4, 192, 3, 3, true);
	for (unsigned i = 0; i < 3; i++) {
		for (unsigned d = 0; d < 120; d++) {
			b2l_pass_clock_draw(&p, &ids[10 + i], "a_fragment_function_with_a_name_longer_than_what_is_kept", 28500 - i, 1179ull * 2556);
		}
	}
	for (unsigned i = 0; i < 100; i++) b2l_pass_clock_draw(&p, &ids[20], "x", 1, 0);
	assert(strlen(p.fn[0].name) == B2L_PASS_CLOCK_NAME - 1);
	assert(b2l_pass_clock_close(&c, &p, 162700, 4000, line, sizeof(line)));
	same(line, "pass 162 ms: 1179x2556 x4 192b, 3/3 kept, zs, 460 draws in 360.0 targets; a_fragment_function_with_a_nam 28500 x120,"
	    " a_fragment_function_with_a_nam 28499 x120, a_fragment_function_with_a_nam 28498 x120; +100 draws");
	assert(strlen(line) < B2L_PASS_CLOCK_LINE - 1);
	/* numbers no pass has: the line is cut where its buffer ends, and a short buffer is not written past */
	b2l_pass_clock_open(&p, 16384, 16384, 16, 1024, 8, 8, true);
	for (unsigned i = 0; i < 3; i++) {
		b2l_pass_clock_draw(&p, &ids[10 + i], "a_fragment_function_with_a_name_longer_than_what_is_kept", 4000000000u - i, ~0ull >> 8);
	}
	for (unsigned i = 0; i < 100000; i++) b2l_pass_clock_draw(&p, &ids[20], "x", 1, 0);
	assert(b2l_pass_clock_close(&c, &p, 99999999999ull, 4000, line, sizeof(line)) && strlen(line) == sizeof(line) - 1);
	char *tight = malloc(24);
	assert(b2l_pass_clock_close(&c, &p, 99999999999ull, 4000, tight, 24) && strlen(tight) == 23);
	free(tight);
	assert(c.longs == 5);
	/* only the first 48 long passes are said; all are counted */
	for (unsigned i = 0; i < 60; i++) {
		b2l_pass_clock_open(&p, 64, 64, 1, 32, 1, 0, false);
		const bool said = b2l_pass_clock_close(&c, &p, 26000, 5000, line, sizeof(line));
		assert(said == (i < 43));
	}
	assert(c.longs == B2L_PASS_CLOCK_LONGS && c.passes == 66);
	/* the table: due at 128 passes, or at sixteen once the first is twenty seconds old */
	assert(!b2l_pass_clock_due(&c, 1000 + 19999999) && b2l_pass_clock_due(&c, 1000 + 20000000));
	memset(&c, 0, sizeof(c));
	for (unsigned i = 0; i < 15; i++) pass(&c, "a", 10, 100, 100, 0, 1000, 50);
	assert(!b2l_pass_clock_due(&c, 50 + 30000000));                 /* too few */
	for (unsigned i = 15; i < 127; i++) pass(&c, "a", 10, 100, 100, 0, 1000, 60);
	assert(!b2l_pass_clock_due(&c, 70));
	pass(&c, "a", 10, 100, 100, 0, 1000, 60);
	assert(b2l_pass_clock_due(&c, 70));
	/* its lines: the sums, then the rows by GPU time, six at most; fifteen kinds here, eleven rows, the rest with the others */
	memset(&c, 0, sizeof(c));
	static const char *const names[14] = { "f0", "f1", "f2", "f3", "f4", "f5", "f6", "f7", "f8", "f9", "f10", "f11", "f12", "f13" };
	pass(&c, "f3", 400, 1000, 1000, 1, 9000000, 10);                /* a function on another size is a row of its own */
	for (unsigned k = 0; k < 14; k++) {
		for (unsigned i = 0; i <= k; i++) pass(&c, names[k], 100 * (k + 1), 1179, 2556, i & 1, 1000 * (k + 1), 10);
	}
	pass(&c, "f13", 1400, 1179, 2556, 0, 500000, 10);
	b2l_pass_clock_between(&c, 18400);
	b2l_pass_clock_buffer(&c, 30000);
	b2l_pass_clock_buffer(&c, 25900);
	assert(c.used == B2L_PASS_CLOCK_ROWS - 1 && c.passes == 107);
	assert(b2l_pass_clock_table(&c, 0, line, sizeof(line)));
	same(line, "107 passes timed in 2 command buffers: GPU 10515 ms in them, 18 ms between them; encoding 55 ms");
	assert(b2l_pass_clock_table(&c, 1, line, sizeof(line)));
	same(line, "0.5 to 3 Mpx, largest f3 (400): 1 passes, 1 kept, GPU 9000 ms (longest 9000), 1 draws, 1.0 targets");
	assert(b2l_pass_clock_table(&c, 2, line, sizeof(line)));
	/* f10 to f13 found no row: 11 + 12 + 13 + 14 passes of 11, 12, 13, 14 ms and the one of 500 ms; 5 + 6 + 6 + 7 kept */
	same(line, "any size, largest (others) (0): 51 passes, 24 kept, GPU 1130 ms (longest 500), 51 draws, 1.0 targets");
	assert(b2l_pass_clock_table(&c, 3, line, sizeof(line)));
	same(line, "whole panel, largest f9 (1000): 10 passes, 5 kept, GPU 100 ms (longest 10), 10 draws, 1.0 targets");
	assert(b2l_pass_clock_table(&c, 4, line, sizeof(line)) && strstr(line, "largest f8 (900): 9 passes") != NULL);
	assert(b2l_pass_clock_table(&c, 5, line, sizeof(line)) && strstr(line, "largest f7 (800): 8 passes") != NULL);
	assert(b2l_pass_clock_table(&c, 6, line, sizeof(line)) && strstr(line, "largest f6 (700): 7 passes") != NULL);
	assert(!b2l_pass_clock_table(&c, 7, line, sizeof(line)));
	b2l_pass_clock_table_done(&c);
	assert(c.tables == 1 && c.passes == 0 && c.used == 0 && c.buffers == 0 && c.gpu_us == 0 && c.rows[11].passes == 0);
	/* a table of one row ends after it */
	pass(&c, "only", 5, 10, 10, 0, 100, 10);
	assert(b2l_pass_clock_table(&c, 0, line, sizeof(line)) && b2l_pass_clock_table(&c, 1, line, sizeof(line)));
	assert(!b2l_pass_clock_table(&c, 2, line, sizeof(line)));
	/* after the sixtieth table nothing is picked any more */
	c.seen = 15;
	for (unsigned t = c.tables; t < B2L_PASS_CLOCK_TABLES; t++) {
		assert(b2l_pass_clock_pick(&c, (t + 1) * B2L_PASS_CLOCK_REST_US));
		c.seen = 15;
		b2l_pass_clock_table_done(&c);
	}
	for (unsigned i = 0; i < 64; i++) assert(!b2l_pass_clock_pick(&c, UINT64_MAX));
	/* round 144: after the first tables, not a frame in sixteen for the rest of the day: 60 command buffers a second
	 * for ten minutes, one in ten seconds picked (and the few that make up sixteen) */
	static struct b2l_pass_clock r;
	picked = 0;
	for (r.tables = B2L_PASS_CLOCK_OFTEN - 1; picked < 100;) picked += b2l_pass_clock_pick(&r, 1000);
	assert(r.seen == 1600);
	r.tables++;
	picked = 0;
	for (unsigned i = 0; i < 36000; i++) picked += b2l_pass_clock_pick(&r, 1000 + i * 16667ull);
	assert(picked >= 55 && picked <= 60);
	printf("pass clock: picking, a pass's functions, the long pass's line, the table and its end PASS\n");
	return 0;
}
'''
mtl = (ROOT / "scripts/mesa/b2l-target/b2l_mtl.c").read_text()
execute = mtl[mtl.index("\ncmdbuf_submit(struct b2l_mtl_cmdbuf *cb"):mtl.index("\ncmdbuf_release(struct b2l_mtl_cmdbuf *cb")]
assert '#include "b2l_pass_clock.h"' in mtl
assert "timing.on = b2l_drm_talks() && b2l_pass_clock_pick(&pass_clock, now_us());" in execute   # round 174: only when asked for
# the wait before a pass comes before its clears, the pass's own wait after its resolves
begin = execute.index("case OP_PASS_BEGIN:")
assert execute.index("pass_timing_before(dev, &timing);", begin) < execute.index("exec_pass_begin(cb, st,", begin) \
    < execute.index("pass_timing_begin(&timing, st, pass);", begin) < execute.index("case OP_PASS_END:")
end = execute.index("case OP_PASS_END:")
assert execute.index("exec_pass_end(dev, pass);", end) < execute.index("pass_timing_end(dev, &timing);", end) \
    < execute.index("pass = NULL;", end)
assert execute.index("exec_draws(dev, st, &op->u.draw, first, sizeof(first));") < execute.index("pass_timing_draw(&timing, st);")
# the summary of every 600 command buffers still tells encoding from waiting
assert "execute_summary(dev, t_wait - t0 - timing.waited_us, now_us() - t_wait + timing.waited_us," in execute
assert "pass_timing_done(&timing, t_wait - t0 - timing.waited_us);" in execute
# an untimed command buffer waits nowhere new: every wait made here is behind the clock's choice
glue = mtl[mtl.index("static struct b2l_pass_clock pass_clock;"):mtl.index("\ncmdbuf_submit(struct b2l_mtl_cmdbuf *cb")]
assert glue.count("settle(dev);") == 1 and glue.count("pass_timing_wait(dev, t)") == 2
assert "if (t->on && dev->pending) {" in glue and "if (!t->open) {" in glue
assert '"$repo/scripts/mesa/b2l-target/b2l_pass_clock.h"' in (ROOT / "scripts/mesa/build-panfrost-ios.sh").read_text()
assert "python3 tests/test_pass_clock.py" in (ROOT / "scripts/ci/host-tests.sh").read_text()
with tempfile.TemporaryDirectory() as tmp:
    tmp = Path(tmp)
    (tmp / "t.c").write_text(SRC)
    exe = tmp / "t"
    subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-O1", "-g", "-fsanitize=address,undefined",
                    "-fno-omit-frame-pointer", "-I", str(ROOT / "scripts/mesa/b2l-target"), str(tmp / "t.c"), "-o", str(exe)], check=True)
    print(subprocess.run([str(exe)], check=True, capture_output=True, text=True).stdout, end="")
