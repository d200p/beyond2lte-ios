#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 154: a shader is made with all the constants its caller gives (userspace/b2l-metal.c, constants_of).

Boot 164: the pictures of Photos' grid were one flat green, as the film of boot 161. VideoToolbox's scaler is given
about 240 constants, by index and in order; the driver had room for 96 and left out the rest without a word. Among
those was the one that says to multiply a colour between 0 and 1 before it is written as a whole number, so every
number written was 0.

The function as it is, over a stand-in for Metal's object that holds them:
- 243 given by index and 300 by name, a long name among them: every one comes out, in order, with its own bytes;
- none, an object without the two getters, a type this driver does not read: only what is readable, no more;
- no memory: a refusal, not a function with some of its constants;
- the arrays are given back every time.
And then what the lost constant did, in numbers.
"""
from pathlib import Path
import re
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
m = (ROOT / "userspace/b2l-metal.c").read_text(encoding="utf-8")
h = (ROOT / "scripts/mesa/b2l-target/b2l_mtl.h").read_text(encoding="utf-8")


def cut(text, start, end="\n}\n"):
    at = text.index(start)
    return text[at:text.index(end, at) + len(end)]


# nothing else bounds them, and the caller refuses when there was no room
assert "MAX_CONSTANTS" not in m
user = cut(m, "static id\nlibrary_function(id self, id name, id values, id specialized, id *error)")
assert user.index("if (!constants_of(values, &constants, &count)) {") < user.index("return nil;\n\t}\n\tchar why") < \
    user.index("mtl->function_new(")
assert user.count("free(constants);") == 1 and user.index("mtl->function_new(") < user.index("free(constants);")

src = r"""#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
struct value { unsigned long type, index; const char *name; unsigned char data[16]; };
struct array { struct value *values; unsigned long count; int held; };
typedef struct object { struct array *by_index, *by_name; } *id;
typedef const char *SEL;
#define nil NULL
#define S(x) (x)
static int arrays_out;
static bool responds(id o, const char *what)
{ return strcmp(what, "newIndexedConstantArray") == 0 ? o->by_index != NULL : o->by_name != NULL; }
static id msg(id o, const char *what)
{
	if (strcmp(what, "newIndexedConstantArray") == 0) { arrays_out++; return (id)o->by_index; }
	if (strcmp(what, "newNamedConstantArray") == 0) { arrays_out++; return (id)o->by_name; }
	assert(strcmp(what, "name") == 0);
	return (id)(void *)(uintptr_t)((struct value *)o)->name;
}
static unsigned long msg_u(id o, const char *what)
{
	return strcmp(what, "count") == 0 ? ((struct array *)o)->count : strcmp(what, "dataType") == 0 ?
	    ((struct value *)o)->type : ((struct value *)o)->index;
}
static id msg_at(id o, unsigned long i) { struct array *a = (struct array *)o; assert(i < a->count); return (id)&a->values[i]; }
static const void *constant_bytes(id v) { return ((struct value *)v)->data; }
static void cstring(id s, char *into, size_t room) { snprintf(into, room, "%s", (const char *)s); }
static void objc_release(id o) { (void)o; arrays_out--; }
static const char *object_getClass(id o) { (void)o; return "x"; }
static const char *class_getName(const char *c) { return c; }
static unsigned said;
static bool first_time(SEL s) { (void)s; return true; }
static bool trace_wanted(void) { return true; }
#define say(...) (said++, (void)snprintf(NULL, 0, __VA_ARGS__))
static bool no_memory;
static size_t asked;
static void *test_calloc(size_t n, size_t size) { asked = n * size; return no_memory ? NULL : (calloc)(n, size); }
""" + cut(h, "struct b2l_mtl_constant {", "\n};\n") + cut(m, "static unsigned long\ndata_type_size(unsigned long type)") + \
    "#define calloc(n, size) test_calloc(n, size)\n" + re.search(r"#define CONSTANT_NAME \d+\n", m)[0] + \
    cut(m, "static bool\nconstants_of(id values, struct b2l_mtl_constant **out, unsigned *out_count)") + r"""
#undef calloc
int main(void)
{
	struct b2l_mtl_constant *c = (void *)1;
	unsigned n = 7;
	assert(constants_of(nil, &c, &n) && c == NULL && n == 0);
	/* VideoToolbox's: 243 by index, whole numbers, booleans and floats */
	static struct value v[243], w[300];
	static char names[300][100];
	for (unsigned i = 0; i < 243; i++) {
		v[i].type = i % 3 == 0 ? 29 : i % 3 == 1 ? 53 : 3;
		v[i].index = i;
		const uint32_t bits = i % 3 == 1 ? i & 1 : 0x01010101u * (i & 0xff);
		memcpy(v[i].data, &bits, sizeof(bits));
	}
	struct array numbered = { v, 243, 0 }, none = { NULL, 0, 0 };
	struct object values = { &numbered, &none };
	assert(constants_of(&values, &c, &n) && n == 243 && arrays_out == 0);
	for (unsigned i = 0; i < n; i++) {
		assert(c[i].index == (int32_t)i && c[i].name == NULL && c[i].data_type == v[i].type);
		assert(c[i].size == (i % 3 == 1 ? 1u : 4u) && memcmp(c[i].bytes, v[i].data, c[i].size) == 0);
	}
	assert(c[105].index == 105 && c[105].bytes[0] == v[105].data[0]);
	free(c);
	/* by name too, and one type that is not read (a pointer's) */
	for (unsigned i = 0; i < 300; i++) {
		w[i].type = i == 150 ? 60 : 6;
		snprintf(names[i], sizeof(names[i]), i == 299 ? "%u_a_name_of_some_eighty_letters_as_a_generated_program_may_well_give_to_its_constants" : "k%u", i);
		w[i].name = names[i];
		memset(w[i].data, (int)(i & 0xff), 16);
	}
	struct array named = { w, 300, 0 };
	values.by_name = &named;
	assert(constants_of(&values, &c, &n) && n == 243 + 299 && arrays_out == 0);
	for (unsigned i = 243, k = 0; i < n; i++, k++) {
		k += k == 150;
		assert(c[i].index == -1 && strcmp(c[i].name, names[k]) == 0 && c[i].size == 16 && memcmp(c[i].bytes, w[k].data, 16) == 0);
	}
	free(c);
	/* without the getters: none, said */
	struct object bare = { NULL, NULL };
	said = 0;
	assert(constants_of(&bare, &c, &n) && c == NULL && n == 0 && said == 2);
	/* no memory: refused, the arrays given back */
	no_memory = true;
	assert(!constants_of(&values, &c, &n) && c == NULL && n == 0 && arrays_out == 0 && asked > 543 * sizeof(*c));
	no_memory = false;
	/* a count nobody can mean is refused before it is asked for */
	struct array wild = { w, ~0ul / 4, 0 };
	values.by_name = &wild;
	asked = 0;
	assert(!constants_of(&values, &c, &n) && c == NULL && asked == 0 && arrays_out == 0);
	puts("function constants: ok");
	return 0;
}
"""
with tempfile.TemporaryDirectory() as d:
    c = Path(d) / "t.c"
    c.write_text(src, encoding="utf-8", newline="\n")
    subprocess.run(["cc", "-std=gnu11", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", "-fsanitize=address,undefined",
                    str(c), "-o", str(Path(d) / "t")], check=True)
    subprocess.run([str(Path(d) / "t")], check=True)


# what the constant that was lost did: the program writes whole numbers into the planes, from colours between 0 and 1
def written(colour, float_to_fixed):
    return int(colour * 255 + 0.5) if float_to_fixed else int(colour)


codes = [written(c / 255, True) for c in range(256)]
assert codes == list(range(256))
assert all(written(c / 255, False) == 0 for c in range(255))
# Y, Cb and Cr all zero, full range, BT.601: the green of the screenshots, (0, 135, 0)
y, cb, cr = 0, 0 - 128, 0 - 128
assert [min(255, max(0, round(v))) for v in (y + 1.402 * cr, y - 0.344136 * cb - 0.714136 * cr, y + 1.772 * cb)] == [0, 135, 0]
print("function constants: all of them reach the shader, and what the lost one did is the green seen: PASS")
