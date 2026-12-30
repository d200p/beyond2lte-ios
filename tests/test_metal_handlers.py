#!/usr/bin/env python3
"""Round 127 (boot 127): no handler, signal or listener is dropped.

Core Animation releases the textures of each image it deletes in a block given
to addScheduledHandler:. The Metal library kept 32 of them for a command buffer
and dropped the rest, so the textures stayed. This compiles grow_one(), the
list they are in now, as it is, and checks that nothing in the library still
has a fixed number of them.
"""
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
m = (ROOT / "userspace/b2l-metal.c").read_text(encoding="utf-8")


def cut(start, end="\n}\n"):
    at = m.index(start)
    return m[at:m.index(end, at) + len(end)]


assert "MAX_HANDLERS" not in m and "MAX_LISTENERS" not in m
for name in ("cmdbuf_add_completed", "cmdbuf_add_scheduled"):
    assert "cmdbuf_add_handler(self, _cmd, &s->" in cut(name + "(id self, SEL _cmd, handler_t handler)\n{")
assert "grow_one(&s->signals" in cut("cmdbuf_encode_signal(id self, SEL _cmd, id event, uint64_t value)\n{")
assert "grow_one(&s->listeners" in cut("event_notify(id self, SEL _cmd,")
freed = cut("cmdbuf_free(void *p)\n{")
assert "handlers_free(&s->completed)" in freed and "handlers_free(&s->scheduled)" in freed and "free(signals)" in freed
assert "free(l);" in cut("event_free(void *p)\n{")

src = """#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
""" + cut("struct growing {", "};\n") + "static void *\n" + cut("grow_one(struct growing *g, size_t each)") + """
struct item { uint64_t value; void *one, *two; };
int main(void)
{
	struct growing g = { 0 };
	for (unsigned i = 0; i < 1000; i++) {
		struct item *p = grow_one(&g, sizeof(*p));
		assert(p != NULL && p->value == 0 && p->one == NULL && p->two == NULL);
		p->value = i * 3ull;
		p->one = p->two = &g;
		assert(g.count == i + 1 && g.room >= g.count && g.room < 2 * g.count + 8);
	}
	struct item *all = g.at;
	for (unsigned i = 0; i < 1000; i++) {
		assert(all[i].value == i * 3ull && all[i].one == &g && all[i].two == &g);
	}
	/* as event_signal does: the last one takes the place of one that fired; a new slot is zeroed again */
	all[5] = all[--g.count];
	struct item *p = grow_one(&g, sizeof(*p));
	assert(p == &all[999] && p->value == 0 && p->one == NULL && all[5].value == 999 * 3ull);
	free(g.at);
	puts("1000 kept of 1000");
	return 0;
}
"""
with tempfile.TemporaryDirectory() as d:
    c = Path(d) / "t.c"
    c.write_text(src, encoding="utf-8", newline="\n")
    subprocess.run(["cc", "-std=gnu11", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined", str(c), "-o",
                    str(Path(d) / "t")], check=True)
    subprocess.run([str(Path(d) / "t")], check=True)

# Round 143: -__waitUntilCompletedAsync:, what Swift's "await commandBuffer.completed()" is.  Its block is called once,
# whether it is asked for before the buffer is over, while its handlers run, or after: blocks are functions here.
assert '("__waitUntilCompletedAsync:"), (IMP)cmdbuf_when_completed' in m
over = cut("cmdbuf_handlers(void *context)\n{")
assert over.index("s->scheduled.at") < over.index("cmdbuf_next_completed(s, i)") < over.index("cmdbuf_let_go(s)") < over.index("objc_release(self)")
src = """#include <assert.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
""" + cut("struct growing {", "};\n") + "static void *\n" + cut("grow_one(struct growing *g, size_t each)") + """
typedef struct object *id;
typedef const char *SEL;
typedef void (*handler_t)(id);
struct cmdbuf_state { struct growing completed; bool handled; };
struct object { struct cmdbuf_state s; };
static struct cmdbuf_state *state_of(id o) { return &o->s; }
static int copies;
static handler_t Block_copy(handler_t h) { __atomic_fetch_add(&copies, 1, __ATOMIC_RELAXED); return h; }
static void Block_release(handler_t h) { (void)h; __atomic_fetch_sub(&copies, 1, __ATOMIC_RELAXED); }
static pthread_mutex_t handlers_lock = PTHREAD_MUTEX_INITIALIZER;
static handler_t
""" + cut("cmdbuf_next_completed(struct cmdbuf_state *s, unsigned i)\n{") + "static void\n" + cut(
    "cmdbuf_add_late(id self, struct growing *list, const bool *past, handler_t handler)\n{") + "static void\n" + cut(
    "cmdbuf_when_completed(id self, SEL _cmd, handler_t handler)\n{") + """
static unsigned called[3];
static void late(id self) { (void)self; __atomic_fetch_add(&called[2], 1, __ATOMIC_RELAXED); }
static void second(id self) { called[1]++; cmdbuf_when_completed(self, "", late); }     /* asks while they are called */
static void first(id self) { (void)self; __atomic_fetch_add(&called[0], 1, __ATOMIC_RELAXED); }
static void *over(void *context)
{
	id self = context;
	handler_t h;
	for (unsigned i = 0; (h = cmdbuf_next_completed(&self->s, i)) != NULL; i++) {
		h(self);
	}
	return NULL;
}
int main(void)
{
	struct object o;
	memset(&o, 0, sizeof(o));
	cmdbuf_when_completed(&o, "", first);
	cmdbuf_when_completed(&o, "", second);
	assert(called[0] == 0 && !o.s.handled);
	over(&o);
	assert(called[0] == 1 && called[1] == 1 && called[2] == 1 && o.s.handled && copies == 3);
	cmdbuf_when_completed(&o, "", first);           /* after the end: at once, and nothing kept */
	assert(called[0] == 2 && copies == 3 && o.s.completed.count == 3);
	free(o.s.completed.at);
	for (unsigned round = 0; round < 300; round++) {        /* against the end, on another thread */
		struct object r;
		pthread_t t;
		memset(&r, 0, sizeof(r));
		called[0] = called[2] = 0;
		cmdbuf_when_completed(&r, "", first);
		assert(pthread_create(&t, NULL, over, &r) == 0);
		cmdbuf_when_completed(&r, "", late);
		pthread_join(t, NULL);
		assert(called[0] == 1 && called[2] == 1 && r.s.handled);
		free(r.s.completed.at);
	}
	puts("asked for before, during and after the end, called once each");
	return 0;
}
"""
with tempfile.TemporaryDirectory() as d:
    c = Path(d) / "w.c"
    c.write_text(src, encoding="utf-8", newline="\n")
    subprocess.run(["cc", "-std=gnu11", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined", str(c), "-o",
                    str(Path(d) / "w")], check=True)
    subprocess.run([str(Path(d) / "w")], check=True)
print("test_metal_handlers: ok")
