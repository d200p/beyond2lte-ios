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
print("test_metal_handlers: ok")
