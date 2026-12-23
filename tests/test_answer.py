#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 141: how the screen answers a finger (xnu-overlay/iokit/Kernel/arm/b2l_answer.h)."""
from pathlib import Path
import subprocess, tempfile
ROOT = Path(__file__).resolve().parents[1]
SRC = r'''
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "b2l_answer.h"
#define MS 1000000ull
#define FRAME 16666667ull
int main(void)
{
	struct b2l_answer a, told;
	uint64_t at = 99, t;

	memset(&a, 0, sizeof(a));
	/* nothing before the first finger left, nor while one is down */
	assert(b2l_answer_picture(&a, 5 * MS, &at) == 0 && a.pictures == 0);
	b2l_answer_finger(&a, 1, 10 * MS);
	assert(b2l_answer_picture(&a, 400 * MS, &at) == 0 && a.from == 0);
	/* a swipe that goes on by itself: a picture at every refresh, no hole */
	t = 1000 * MS;
	b2l_answer_finger(&a, 0, t);
	for (int i = 0; i < 40; i++) {
		t += FRAME;
		assert(b2l_answer_picture(&a, t, &at) == 0);
	}
	assert(a.first == FRAME && a.hole == FRAME && a.pictures == 40);
	/* boot 145's page of the widgets: two pictures, 312 ms of nothing, then the rest */
	b2l_answer_finger(&a, 1, t + 500 * MS);
	assert(a.looked == 1 && a.classes[B2L_ANSWER_SMOOTH] == 1);
	t = 5000 * MS;
	b2l_answer_finger(&a, 0, t);
	assert(b2l_answer_picture(&a, t + 10 * MS, &at) == 0 && b2l_answer_picture(&a, t + 26 * MS, &at) == 0);
	assert(b2l_answer_picture(&a, t + 338 * MS, &at) == 312 * MS && at == 26 * MS);
	assert(b2l_answer_picture(&a, t + 355 * MS, &at) == 0);
	/* how long it has stood still, for whoever looks at SpringBoard meanwhile; never 0 while the second lasts */
	assert(b2l_answer_still(&a, t + 455 * MS) == 100 * MS && b2l_answer_still(&a, t + 355 * MS) == 1 && b2l_answer_still(&a, t) == 1);
	assert(b2l_answer_still(&a, t + 1000 * MS) == 645 * MS && b2l_answer_still(&a, t + 1001 * MS) == 0);
	/* one that comes after the second is over ends it, and is no hole */
	assert(b2l_answer_picture(&a, t + 1700 * MS, &at) == 0 && a.from == 0 && a.looked == 2 && a.classes[B2L_ANSWER_STUCK] == 1);
	assert(b2l_answer_picture(&a, t + 1800 * MS, &at) == 0 && a.pictures == 4);
	/* a tap that changed nothing does not count; a finger back at once ends the look */
	b2l_answer_finger(&a, 0, 9000 * MS);
	b2l_answer_finger(&a, 1, 9100 * MS);
	assert(a.looked == 2 && b2l_answer_still(&a, 9150 * MS) == 0);
	b2l_answer_finger(&a, 0, 9200 * MS);
	assert(b2l_answer_picture(&a, 9260 * MS, &at) == 0);
	b2l_answer_finger(&a, 1, 9300 * MS);
	assert(a.looked == 3 && a.classes[B2L_ANSWER_SHORT] == 1);
	/* a clock that is behind the finger's */
	b2l_answer_finger(&a, 0, 9400 * MS);
	assert(b2l_answer_picture(&a, 9399 * MS, &at) == 0 && a.pictures == 0);
	b2l_answer_tell(&a, &told);
	assert(told.looked == 3 && told.first_worst == 60 * MS && told.first_sum == FRAME + 70 * MS && told.hole_worst == 312 * MS);
	assert(a.looked == 0 && a.first_sum == 0 && a.classes[B2L_ANSWER_SMOOTH] == 0 && a.from == 9400 * MS);
	/* the class of a hole; what the processors did in between */
	assert(b2l_answer_class(41 * MS) == B2L_ANSWER_SMOOTH && b2l_answer_class(42 * MS) == B2L_ANSWER_SHORT);
	assert(b2l_answer_class(B2L_ANSWER_HOLE_NS) == B2L_ANSWER_LONG && b2l_answer_class(250 * MS) == B2L_ANSWER_STUCK);
	assert(b2l_use_ms(1000 * MS, 1312 * MS) == 312 && b2l_use_ms(5, 4) == 0 && b2l_use_ms(0, 499999) == 0 && b2l_use_ms(0, 500000) == 1);
	puts("how the screen answers a finger: the first picture, the holes, what counts and what does not PASS");
	return 0;
}
'''
mali = (ROOT / "xnu-overlay/iokit/Kernel/arm/B2LMali.cpp").read_text()
# the walk of b2l_load_latency goes through every line of its 8 MiB before it meets one twice
assert "(i * 4213u + 2531u) & (lines - 1)" in mali and "#define B2L_MIF_TEST_BYTES     (8u << 20)" in mali
lines, at, seen = (8 << 20) // 64, 0, bytearray((8 << 20) // 64)
for _ in range(lines):
    assert not seen[at]
    seen[at] = 1
    at = (at * 4213 + 2531) % lines
assert at == 0 and all(seen)
# a snapshot is taken before the lock, never under it, and only while a finger's second is looked at
fb = (ROOT / "xnu-overlay/iokit/Kernel/arm/B2LFramebuffer.cpp").read_text()
body = fb[fb.index("b2l_fb_answer_picture(void)"):fb.index("b2l_fb_answer_tell(struct")]
assert body.index("b2l_fb_answer.from") < body.index("b2l_use_snapshot(&use)") < body.index("IOSimpleLockLock")
assert body.index("IOSimpleLockUnlock") < body.index("b2l_diag_record")
# the sampler of round 142: woken and never polling, asked only when the last finger leaves, and sixteen times at most
log = (ROOT / "xnu-overlay/osfmk/arm64/b2l_persistent_log.c").read_text()
thread = log[log.index("static void b2l_launch_thread("):log.index("void b2l_launch_starts(const char *path)\n{")]
assert thread.index("assert_wait(") < thread.index("clear_wait(") < thread.index("thread_block(") < thread.index("b2l_answer_profile();")
assert log.count("thread_wakeup((event_t)&b2l_launch_busy);") == 3
watch = log[log.index("void b2l_answer_watch(void)\n{"):]
assert watch.index("B2L_ANSWER_STACKS_TOLD") < watch.index("&b2l_answer_asked, 1") < watch.index("thread_wakeup")
finger = fb[fb.index("b2l_fb_answer_finger(int down)\n{"):fb.index("b2l_fb_answer_still(void)")]
assert finger.index("IOSimpleLockUnlock") < finger.index("if (!down) {\n\t\tb2l_answer_watch();")
with tempfile.TemporaryDirectory() as tmp:
    tmp = Path(tmp)
    (tmp / "t.c").write_text(SRC)
    subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined", "-I", str(ROOT / "xnu-overlay/iokit/Kernel/arm"),
        str(tmp / "t.c"), "-o", str(tmp / "t")], check=True)
    subprocess.run([str(tmp / "t")], check=True)
print("test_answer: ok")
