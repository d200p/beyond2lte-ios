#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 144: -waitUntilCompleted and -waitUntilScheduled wait (userspace/b2l-metal.c, as it is).

They did nothing: the thread that commits comes back with the GPU's work done. Another thread's wait came back in the
middle of that commit, and nobody's waited for the completed handlers, which Metal calls before it. Here the other
threads are what happens while the lock of the wait is let go, and the clock goes on only there.

Round 148: where a commit leaves its work to the GPU, "scheduled" is before "completed" (tests/test_metal_left.py).
"""
from pathlib import Path
import re
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
m = (ROOT / "userspace/b2l-metal.c").read_text(encoding="utf-8")


def cut(start, end="\n}\n"):
    at = m.index(start)
    return m[at:m.index(end, at) + len(end)]


def fn(name):
    return cut("static " + re.search(r"static ([^\n]*)\n" + name + r"\([^;{]*\)\n\{", m)[1] + "\n" + name + "(")


assert 'S("waitUntilCompleted"), (IMP)cmdbuf_wait,' in m and 'S("waitUntilScheduled"), (IMP)cmdbuf_wait_scheduled,' in m
commit, finish = fn("cmdbuf_commit"), fn("cmdbuf_finish")
# over once everything a waiting thread may look at is there; nothing of the buffer is touched once it is given away
assert finish.index("s->status = CB_COMPLETED") < finish.index("event_signal(") < finish.index("s->sent = s->over = true") < \
    finish.index("dispatch_async_f(") and finish.rstrip().endswith("cmdbuf_handlers);\n}")
# Metal's times are in the host's clock (CACurrentMediaTime), not the calendar's
assert "CFAbsoluteTimeGetCurrent" not in m and "const uint64_t from_us = now_us();" in commit and "s->gpu_start = (double)from_us / 1e6;" in commit
handlers = fn("cmdbuf_handlers")
assert handlers.index("cmdbuf_next_completed(s, i)") < handlers.index("cmdbuf_tell();") < handlers.index("objc_release(self)")
assert "dispatch_queue_set_specific(handler_queue, &handler_queue, &handler_queue, NULL)" in fn("handler_queue_make")

src = r"""#include <assert.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef long time_t;
struct time_left { time_t tv_sec; long tv_nsec; };
#define timespec time_left
#define pthread_cond_timedwait_relative_np wait_relative       /* macOS has the real one */
struct growing { void *at; unsigned count, room; };
struct cmdbuf_state { bool committed, sent, over, handled; struct growing completed; };
typedef struct cmdbuf_state *id;
typedef const char *SEL;
#define S(x) (x)
static struct cmdbuf_state *state_of(id o) { return o; }
static unsigned said;
static char line[200];
#define say(...) (said++, (void)snprintf(line, sizeof(line), __VA_ARGS__))
static bool first_time(SEL s) { static bool done[2]; bool *d = &done[strstr(s, "another thread") != NULL]; const bool was = *d; *d = true; return !was; }
static uint64_t clock_us = 5000000;
static uint64_t now_us(void) { return clock_us; }
static int handler_queue;
static bool on_queue;
static void *dispatch_get_specific(const void *key) { return on_queue && key == &handler_queue ? &handler_queue : NULL; }
static unsigned sleeps;
static void (*meanwhile)(void);
static unsigned handlers_waiting;
static pthread_mutex_t handlers_lock = PTHREAD_MUTEX_INITIALIZER;
static int handlers_cond;
static int
pthread_cond_timedwait_relative_np(int *c, pthread_mutex_t *lock, const struct timespec *left)
{
	assert(c == &handlers_cond && lock == &handlers_lock && handlers_waiting == 1);
	const uint64_t us = (uint64_t)left->tv_sec * 1000000 + (uint64_t)left->tv_nsec / 1000;
	assert(us > 0 && us <= 10000000);
	pthread_mutex_unlock(lock);
	sleeps++;
	if (meanwhile != NULL) {
		clock_us += 1000;
		meanwhile();
	} else {
		clock_us += us;         /* nobody told */
	}
	pthread_mutex_lock(lock);
	return 0;
}
""" + fn("cmdbuf_wait_for") + fn("cmdbuf_wait_until") + fn("cmdbuf_wait_scheduled") + fn("cmdbuf_wait") + r"""
static struct cmdbuf_state s;
static unsigned step;
static void other(void)         /* the thread in commit, then the completion queue */
{
	if (++step == 2) {
		s.sent = true;
	} else if (step == 3) {
		s.over = true;
	} else if (step == 5) {
		s.handled = true;
	}
}
static void again(bool committed, bool over, bool handled, unsigned handlers)
{
	s = (struct cmdbuf_state){ .committed = committed, .sent = over, .over = over, .handled = handled, .completed = { NULL, handlers, 0 } };
	step = sleeps = said = 0;
}
int main(void)
{
	meanwhile = other;
	again(false, false, false, 1);          /* another thread commits it after the wait begins (round 159) */
	cmdbuf_wait(&s, "x");
	assert(s.over && s.handled && step == 5 && said == 2);          /* both sayings, each once in a process */
	again(false, false, false, 1);
	cmdbuf_wait_scheduled(&s, "x");
	assert(s.sent && !s.over && step == 2);
	again(true, false, false, 1);           /* another thread is committing it */
	cmdbuf_wait(&s, "x");
	assert(s.over && s.handled && step == 5 && said == 0);
	again(true, false, false, 1);           /* scheduled: not the GPU, not the handlers */
	cmdbuf_wait_scheduled(&s, "x");
	assert(s.sent && !s.over && !s.handled && step == 2);
	again(true, true, false, 0);            /* no handler to wait for: at once */
	cmdbuf_wait(&s, "x");
	assert(sleeps == 0);
	again(true, true, true, 4);             /* called already */
	cmdbuf_wait(&s, "x");
	assert(sleeps == 0);
	on_queue = true;                        /* in a handler: its own queue is not waited for */
	again(true, true, false, 1);
	cmdbuf_wait(&s, "x");
	assert(sleeps == 0 && said == 0);
	on_queue = false;
	meanwhile = NULL;                       /* a handler that never ends: one second, and never again */
	uint64_t t0 = clock_us;
	again(true, true, false, 1);
	cmdbuf_wait(&s, "x");
	assert(clock_us - t0 == 1000000 && said == 1 && strstr(line, "not waited for from now on") != NULL);
	cmdbuf_wait(&s, "x");
	assert(clock_us - t0 == 1000000 && sleeps == 1);
	t0 = clock_us;                          /* a commit that never ends */
	again(true, false, false, 0);
	cmdbuf_wait(&s, "x");
	assert(clock_us - t0 == 10000000 && said == 1 && handlers_waiting == 0);
	t0 = clock_us;                          /* one nobody commits: once, and never again */
	again(false, false, false, 0);
	cmdbuf_wait(&s, "x");
	assert(clock_us - t0 == 10000000 && said == 1 && strstr(line, "not committed") != NULL);
	cmdbuf_wait(&s, "x");
	assert(clock_us - t0 == 10000000 && said == 1 && sleeps == 1);
	meanwhile = other;                      /* the others still wait as they did */
	again(true, false, false, 1);
	cmdbuf_wait(&s, "x");
	assert(s.over && step == 3);            /* (its handlers are not, since the one above that never ended) */
	puts("metal wait: ok");
	return 0;
}
"""
with tempfile.TemporaryDirectory() as d:
    c = Path(d) / "t.c"
    c.write_text(src, encoding="utf-8", newline="\n")
    subprocess.run(["cc", "-std=gnu11", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined", str(c), "-o",
                    str(Path(d) / "t")], check=True)
    subprocess.run([str(Path(d) / "t")], check=True)
