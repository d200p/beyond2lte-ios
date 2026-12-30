#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 148: a command buffer left to the GPU (userspace/b2l-metal.c, as it is; xnu-overlay/iokit/Kernel/arm/b2l_ahead.h).

In the process that shows the pictures -commit comes back with the GPU at work, and a thread of its own does the rest when the
GPU is done. Here thousands of command buffers are committed, some left to the GPU, some done when they come back, some with an
error; that thread and the completion queue get on whenever the dice say so. Held to: the completed handlers in the order of the
commits, each once and only when the GPU is done with that buffer, the events it signals told before them; the scheduled ones
before them, and without waiting for the GPU; never more than eight at once; every reference given back; and without the thread,
or where nothing is left to the GPU, all as it was. (The waits: tests/test_metal_wait.py.)

Round 163: the handlers given after the commit, as Core Animation gives the scheduled ones when -commitAndWaitUntilSubmitted
does not say yes: each called once, the scheduled at once, the completed in their turn; and that commit does say yes."""
from pathlib import Path
import re
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
m = (ROOT / "userspace/b2l-metal.c").read_text(encoding="utf-8")


def fn(name):
    at = m.index("static " + re.search(r"static ([^\n]*)\n" + name + r"\([^;{]*\)\n\{", m)[1] + "\n" + name + "(")
    return m[at:m.index("\n}\n", at) + 3]


left = m[m.index("#define LEFT_MOST 8"):m.index("static void\ncmdbuf_commit(")]
# nobody is told that an event is not signalled yet while a buffer that may signal it is still on its way
assert "__atomic_load_n(&left_count, __ATOMIC_RELAXED) == 0" in m[m.index("event_value(event, _cmd) < value"):][:200]
# what the layer below leaves to the GPU, and what it does not: whatever the processor must look at afterwards
mtl = (ROOT / "scripts/mesa/b2l-target/b2l_mtl.c").read_text(encoding="utf-8")
leave = mtl[mtl.index("\nwork_leave("):]
leave = leave[:leave.index("\n}\n")]
for x in ("!b2l_drm_ahead()", "dev->wrote != NULL || dev->gpu_wrote_since", "writes_linear", "timed", "failed"):
    assert x in leave
assert "flush(dev->pipe, NULL, 0)" in leave             # a fence would wait for the GPU (panfrost_fence_create)
submit = mtl[mtl.index("\ncmdbuf_submit("):]
submit = submit[:submit.index("\n}\n")]
assert submit.index("turned_write(cb, st") < submit.index("*left = work_leave(") < submit.index("settle(dev);\n\t}\n\t/* round 131") < \
    submit.index("buffers_give_back(dev)")
wait = mtl[mtl.index("\nwork_wait("):]
assert "lock" not in wait[:wait.index("\n}\n")].replace("block", "")

SRC = r"""#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
/* one thread here: what the locks are told is looked at, and a wait lets the others go on */
#define pthread_mutex_t         lock_t
#define pthread_cond_t          cond_t
#define pthread_t               thread_id
#define pthread_attr_t          attributes_t
#define pthread_once_t          once_t
#define pthread_mutex_lock(l)   (assert(!(l)->held), (l)->held = true)
#define pthread_mutex_unlock(l) (assert((l)->held), (l)->held = false)
#define pthread_cond_signal(c)  ((c)->told++)
#define pthread_cond_broadcast(c) ((c)->told++)
#define pthread_cond_wait       wait_on
#define pthread_once(o, f)      ((o)->done ? (void)0 : ((o)->done = true, f()))
#define pthread_create          create
#define pthread_setname_np(n)   ((void)(n))
#define pthread_attr_init(a)    ((a)->flags = 0)
#define pthread_attr_destroy(a) ((void)(a))
#define pthread_attr_setdetachstate(a, s) ((a)->flags |= (s))
#define pthread_attr_set_qos_class_np(a, q, r) ((a)->flags |= (q) << 8)
#undef PTHREAD_MUTEX_INITIALIZER
#undef PTHREAD_COND_INITIALIZER
#undef PTHREAD_ONCE_INIT
#undef PTHREAD_CREATE_DETACHED
#define PTHREAD_MUTEX_INITIALIZER { false }
#define PTHREAD_COND_INITIALIZER { 0 }
#define PTHREAD_ONCE_INIT       { false }
#define PTHREAD_CREATE_DETACHED 2
#define QOS_CLASS_USER_INTERACTIVE 0x21
typedef struct { bool held; } lock_t;
typedef struct { unsigned told; } cond_t;
typedef struct { int flags; } attributes_t;
typedef struct { bool done; } once_t;
typedef int thread_id;
typedef struct object *id;
typedef const char *SEL;
typedef void (*block)(id);
typedef struct { unsigned number; bool scheduled; } *handler_t;         /* a block of the program's */
struct growing { void *at; unsigned count, room; };
struct signal { id event; uint64_t value; };
struct cmdbuf_state {
	void *mc; struct growing completed, scheduled; bool handled, sent, over, told; unsigned long status; id error; bool committed;
	double gpu_start, gpu_end; struct growing signals; id probe_texture; unsigned long number; id probe_more[2]; unsigned num_present;
};
struct object { int refs; struct cmdbuf_state s; };
enum { CB_NOT_ENQUEUED, CB_ENQUEUED, CB_COMMITTED, CB_SCHEDULED, CB_COMPLETED, CB_ERROR };
#define nil NULL
static struct cmdbuf_state *state_of(id o) { return &o->s; }
static id objc_retain(id o) { assert(o->refs > 0); o->refs++; return o; }
static void objc_release(id o) { assert(o->refs > 0); o->refs--; }
static int pools;
static void *objc_autoreleasePoolPush(void) { pools++; return &pools; }
static void objc_autoreleasePoolPop(void *p) { assert(p == &pools); pools--; }
static struct object an_error = { .refs = 1 };
static id make_error(const char *domain, long code, const char *why) { assert(domain && code == 1 && !strcmp(why, "the reason")); return &an_error; }
static id msg(id o, const char *what) { assert(o->refs > 0 && !strcmp(what, "label")); return nil; }
typedef const void *CFStringRef;
enum { kCFStringEncodingUTF8 };
static bool CFStringGetCString(CFStringRef s, char *to, long n, int e) { (void)s; (void)to; (void)n; (void)e; return false; }
static unsigned said;
static char line[300];
#define say(...) (said++, (void)snprintf(line, sizeof(line), __VA_ARGS__))
static bool trace_wanted(void) { return true; }
static void probe_pixels(id o, id t, unsigned long n, unsigned i) { (void)o; (void)t; (void)n; (void)i; abort(); }
static void watch_dump(struct cmdbuf_state *s, const char *when) { assert(s->status == CB_COMMITTED && when); }
static void cmdbuf_show(id o, const struct cmdbuf_state *s) { (void)o; (void)s; abort(); }
static void cmdbuf_let_go(struct cmdbuf_state *s) { assert(s->handled); }
static uint64_t clock_us = 5000000;
static uint64_t now_us(void) { return clock_us; }
static uint32_t dice = 148;
static uint32_t roll(uint32_t n) { dice = dice * 1103515245u + 12345u; return (dice >> 16) % n; }

/* ---- the GPU: chains by number, each done at its time */
#define MOST 6000
static unsigned chains;
static uint64_t done_at[MOST + 1];
static bool may_leave, fails;
static unsigned waited, left_so_far, done_with[MOST + 1], events;
static int now_submitting = -1;
static int
submit(void *mc, uint64_t *gpu_us, uint64_t *left, char *why, size_t size)
{
	assert(mc == (void *)(uintptr_t)(now_submitting + 1));
	const uint64_t from = clock_us;
	clock_us += 200 + roll(2000);           /* encoding */
	*left = 0;
	if (fails) {
		snprintf(why, size, "the reason");
		*gpu_us = clock_us - from;
		return 1;
	}
	if (may_leave) {
		*left = ++chains;
		left_so_far++;
		done_at[chains] = (chains > 1 && done_at[chains - 1] > clock_us ? done_at[chains - 1] : clock_us) + roll(9000);
	} else {
		clock_us += roll(9000);
	}
	*gpu_us = clock_us - from;
	return 0;
}
static void
work_wait(uint64_t chain)
{
	assert(chain != 0 && chain <= chains && done_with[chain]++ == 0);
	waited++;
	if (clock_us < done_at[chain]) clock_us = done_at[chain];
}
static const struct { int (*cmdbuf_submit)(void *, uint64_t *, uint64_t *, char *, size_t); void (*work_wait)(uint64_t); }
    table = { submit, work_wait }, *mtl = &table;

/* ---- the completion queue: one thing after another, whenever it gets to it */
static struct { id o; void (*f)(void *); } queued[4 * MOST];
static unsigned put, taken;
static int handler_queue;
static int copies;
static void *copied(void *h) { copies++; return h; }
#define Block_copy(h)   copied(h)
#define Block_release(h) ((void)(h), copies--)
#define sel_getName(s)  (s)
#define object_getClass(o) (o)
#define class_getName(o) ((o) != nil ? "class" : "?")
static pthread_once_t handler_once = PTHREAD_ONCE_INIT;
static void handler_queue_make(void) {}
static void dispatch_async_f(int q, void *context, void (*f)(void *)) { assert(q == handler_queue && put < 4 * MOST); queued[put].o = context; queued[put++].f = f; }
static void queue_step(void) { if (taken < put) { queued[taken].f(queued[taken].o); taken++; } }

/* ---- what waits for a condition lets the other thread go on */
static bool no_thread;
static unsigned threads, slept_for_room;
static void worker_step(void);
static int create(pthread_t *t, const pthread_attr_t *a, void *(*f)(void *), void *arg);
static int wait_on(pthread_cond_t *c, pthread_mutex_t *l);

static pthread_mutex_t handlers_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t handlers_cond = PTHREAD_COND_INITIALIZER;
static unsigned handlers_waiting;
static unsigned long committed_count;
#define CALL(h, o) called(h, o)
static void called(handler_t h, id o);
static void event_signal(id e, uint64_t value) { assert(e == nil && value == events + 1); events++; }
GROW
NEXT_COMPLETED
TELL
HANDLERS
FINISH
LEFT
COMMIT
SUBMITTED
ADD
LATE
COMPLETED
SCHEDULED
static int create(pthread_t *t, const pthread_attr_t *a, void *(*f)(void *), void *arg)
{
	assert(t != NULL && a->flags == (PTHREAD_CREATE_DETACHED | 0x21 << 8) && f == left_main && arg == NULL);
	threads++;
	return no_thread ? 1 : 0;
}
static int wait_on(pthread_cond_t *c, pthread_mutex_t *l)
{
	assert(c == &left_room && l == &left_lock && left_count == LEFT_MOST);
	slept_for_room++;
	pthread_mutex_unlock(l);
	worker_step();
	pthread_mutex_lock(l);
	return 0;
}
static void worker_step(void)
{
	if (left_first != NULL) left_one(left_first);
}
/* ---- the program */
static struct object buffers[MOST];
static struct { unsigned number; bool scheduled; } blocks[MOST][2];
static handler_t handlers[MOST][2];
static struct signal signals[MOST];
static unsigned scheduled_calls, completed_calls, given_late, asked;
static bool expect_error[MOST];
static void called(handler_t h, id o)
{
	const unsigned n = h->number;
	assert(o == &buffers[n] && o->refs > 0 && pools > 0);
	if (h->scheduled) {
		assert(o->s.sent && !o->s.handled);
		scheduled_calls++;
		return;
	}
	assert(n == completed_calls++);                 /* in the order of the commits */
	assert(o->s.over && o->s.status == (expect_error[n] ? CB_ERROR : CB_COMPLETED) && events >= n + 1);
	assert((o->s.error != nil) == expect_error[n]);
	assert(o->s.gpu_end >= o->s.gpu_start && o->s.gpu_end <= (double)clock_us / 1e6 + 1e-6);
	assert(scheduled_calls >= completed_calls);     /* its own came before */
}
static void commit(unsigned n)
{
	struct cmdbuf_state *s = &buffers[n].s;
	buffers[n].refs = 1;
	*s = (struct cmdbuf_state){ .mc = (void *)(uintptr_t)(n + 1), .status = CB_NOT_ENQUEUED };
	blocks[n][0].number = blocks[n][1].number = n;
	blocks[n][1].scheduled = true;
	handlers[n][0] = (handler_t)&blocks[n][0];
	handlers[n][1] = (handler_t)&blocks[n][1];
	/* round 163: some are given once the buffer has been committed; the others before, as ever */
	const bool late_one = roll(3) == 0, late_other = roll(3) == 0;
	if (!late_one) cmdbuf_add_completed(&buffers[n], "addCompletedHandler:", handlers[n][0]);
	if (!late_other) cmdbuf_add_scheduled(&buffers[n], "addScheduledHandler:", handlers[n][1]);
	assert(s->completed.count == !late_one && s->scheduled.count == !late_other);
	signals[n] = (struct signal){ nil, n + 1 };
	s->signals = (struct growing){ &signals[n], 1, 1 };
	expect_error[n] = fails;
	now_submitting = (int)n;
	const unsigned before = waited, room = slept_for_room;
	const uint64_t from = clock_us;
	if (roll(2)) {
		assert(cmdbuf_commit_submitted(&buffers[n], "commitAndWaitUntilSubmitted"));    /* a no made Core Animation late */
		asked++;
	} else {
		cmdbuf_commit(&buffers[n], "commit");
	}
	cmdbuf_commit(&buffers[n], "commit");           /* a second time: nothing */
	if (late_other) {
		const unsigned called_before = scheduled_calls, copies_before = (unsigned)copies;
		pools++;
		cmdbuf_add_scheduled(&buffers[n], "addScheduledHandler:", handlers[n][1]);
		pools--;
		assert(scheduled_calls == called_before + 1 && (unsigned)copies == copies_before && s->scheduled.count == 0);
		given_late++;
	}
	if (late_one) {
		cmdbuf_add_completed(&buffers[n], "addCompletedHandler:", handlers[n][0]);
		assert(s->completed.count == 1 && !s->handled);
		given_late++;
	}
	assert(s->sent && s->number == n + 1 && s->gpu_start == (double)from / 1e6);
	if (may_leave && !fails && !no_thread) {
		assert(!s->over || slept_for_room > room);
		assert(waited - before == slept_for_room - room || waited - before <= slept_for_room - room);   /* it did not wait for its own */
	}
	assert(left_count <= LEFT_MOST);
}
static void all_done(unsigned n)
{
	while (left_first != NULL) worker_step();
	while (taken < put) queue_step();
	assert(left_count == 0 && left_last == NULL && completed_calls == n && scheduled_calls == n && events == n && pools == 0);
	assert(waited == left_so_far);
	int held = 0;
	for (unsigned i = 0; i < n; i++) {
		assert(buffers[i].refs == 1 && buffers[i].s.over && buffers[i].s.handled);
		held += (int)(buffers[i].s.completed.count + buffers[i].s.scheduled.count);
	}
	assert(held == copies);
}
int main(void)
{
	unsigned n = 0;
	/* where nothing is left to the GPU: no list, no thread; over when commit comes back */
	for (; n < 500; n++) {
		fails = roll(20) == 0;
		commit(n);
		assert(buffers[n].s.over && left_count == 0 && put == n + 1);
		if (roll(2)) queue_step();
	}
	assert(threads == 0);
	all_done(n);
	/* no thread to be had: as before, and the GPU is waited for in the commit */
	no_thread = may_leave = true;
	fails = false;
	for (; n < 600; n++) {
		commit(n);
		assert(buffers[n].s.over && left_count == 0 && waited == left_so_far);
	}
	all_done(n);
	no_thread = false;
	/* mostly left to the GPU, the thread and the queue when they get to it */
	unsigned most = 0;
	for (; n < 5000; n++) {
		may_leave = roll(4) != 0;
		fails = roll(30) == 0;
		commit(n);
		most = left_count > most ? left_count : most;
		for (unsigned k = roll(n % 1000 < 500 ? 4 : 2); k > 0; k--) worker_step();
		for (unsigned k = roll(4); k > 0; k--) queue_step();
		clock_us += roll(8000);
	}
	assert(most == LEFT_MOST && slept_for_room > 100 && left_so_far > 2500);
	all_done(n);
	/* and nothing is left behind for one that comes alone */
	may_leave = true;
	fails = false;
	commit(n);
	assert(!buffers[n].s.over && buffers[n].s.status == CB_SCHEDULED && left_count == 1);
	queue_step();
	assert(scheduled_calls == n + 1 && completed_calls == n);       /* scheduled is said with the GPU at work */
	assert(given_late > 2000 && asked > 2000);
	worker_step();
	assert(buffers[n].s.over && buffers[n].s.gpu_end > buffers[n].s.gpu_start);
	all_done(n + 1);
	/* and one that comes when all is over: at once, and nothing kept */
	const int kept = copies;
	completed_calls = n;
	pools++;
	cmdbuf_add_completed(&buffers[n], "addCompletedHandler:", handlers[n][0]);
	pools--;
	assert(completed_calls == n + 1 && copies == kept);
	for (unsigned i = 0; i <= n; i++) {
		free(buffers[i].s.completed.at);
		free(buffers[i].s.scheduled.at);
	}
	printf("left to the GPU: %u of %u, at most %u at once, %u commits waited for room: order, handlers, references PASS\n",
	    left_so_far, n + 1, most, slept_for_room);
	return 0;
}
"""
for mark, name in (("GROW\n", "grow_one"), ("SUBMITTED\n", "cmdbuf_commit_submitted"), ("ADD\n", "cmdbuf_add_handler"),
                   ("LATE\n", "cmdbuf_add_late"), ("COMPLETED\n", "cmdbuf_add_completed"),
                   ("SCHEDULED\n", "cmdbuf_add_scheduled"), ("NEXT_COMPLETED\n", "cmdbuf_next_completed"), ("TELL\n", "cmdbuf_tell"), ("HANDLERS\n", "cmdbuf_handlers"),
                   ("FINISH\n", "cmdbuf_finish"), ("COMMIT\n", "cmdbuf_commit")):
    SRC = SRC.replace("\n" + mark, "\n" + fn(name).replace("\\", "\\\\").replace("\\\\", "\\"), 1)
SRC = SRC.replace("\nLEFT\n", "\n" + left, 1)
SRC = SRC.replace("\t\t((handler_t *)s->scheduled.at)[i](self);", "\t\tCALL(((handler_t *)s->scheduled.at)[i], self);")
SRC = SRC.replace("\t\thandler(self);", "\t\tCALL(handler, self);")
SRC = SRC.replace("\t\tmine(self);", "\t\tCALL(mine, self);")
assert SRC.count("CALL(") == 5
with tempfile.TemporaryDirectory() as d:
    c = Path(d) / "t.c"
    c.write_text(SRC, encoding="utf-8", newline="\n")
    subprocess.run(["cc", "-std=gnu11", "-Wall", "-Wextra", "-Wno-unused-function", "-Werror", "-fsanitize=address,undefined", str(c),
                    "-o", str(Path(d) / "t")], check=True)
    subprocess.run([str(Path(d) / "t")], check=True)
