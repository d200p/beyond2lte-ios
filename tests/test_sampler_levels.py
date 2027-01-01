#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 179: a sampler given to an encoder with other levels than its own (userspace/b2l-metal.c, as it is).

ANGLE gives every WebGL texture's sampler so. Held to: the encoder gets a sampler with these levels and everything else as the
sampler was made; the same one for the same levels; the sampler itself when they are its own; no more than a few kept,
and every one given back, those a command buffer still holds by the command buffer."""
from pathlib import Path
import os
import re
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
m = (ROOT / "userspace/b2l-metal.c").read_text(encoding="utf-8")
h = (ROOT / "scripts/mesa/b2l-target/b2l_mtl.h").read_text(encoding="utf-8")


def fn(name):
    at = m.index("static " + re.search(r"static ([^\n]*)\n" + name + r"\([^;{]*\)\n\{", m)[1] + "\n" + name + "(")
    return m[at:m.index("\n}\n", at) + 3]


desc = h[h.index("struct b2l_mtl_sampler_desc {"):]
desc = desc[:desc.index("\n};\n") + 4]
state = m[m.index("#define SAMPLER_CLAMPED"):m.index("static pthread_mutex_t sampler_lock")]
SRC = r"""#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef void *id;
typedef const char *SEL;
typedef struct { long location, length; } CFRange;
typedef long CFIndex;
struct base { int none; };
""" + desc + state + r"""
struct b2l_mtl_sampler { struct b2l_mtl_sampler_desc d; int refs; };
struct b2l_mtl_cmdbuf { int none; };
static struct b2l_mtl_cmdbuf *const commands = &(struct b2l_mtl_cmdbuf){ 0 };
static int alive, made, refuse, locked;
static struct { uint32_t stage, index; struct b2l_mtl_sampler *s; } bound[4096];
static unsigned nbound;
static struct b2l_mtl_sampler *new_sampler(void *dev, const struct b2l_mtl_sampler_desc *d)
{ (void)dev; if (refuse) return NULL; struct b2l_mtl_sampler *s = calloc(1, sizeof(*s)); s->d = *d; s->refs = 1; alive++; made++; return s; }
static void release(struct b2l_mtl_sampler *s) { assert(s->refs > 0); if (--s->refs == 0) { alive--; free(s); } }
static void bind(struct b2l_mtl_cmdbuf *c, uint32_t stage, uint32_t index, struct b2l_mtl_sampler *s)
{ assert(c != NULL); if (s != NULL) { assert(s->refs > 0 && locked); s->refs++; } bound[nbound].stage = stage; bound[nbound].index = index; bound[nbound++].s = s; }
static const struct { struct b2l_mtl_sampler *(*sampler_new)(void *, const struct b2l_mtl_sampler_desc *); void (*sampler_release)(struct b2l_mtl_sampler *);
    void (*cmdbuf_set_sampler)(struct b2l_mtl_cmdbuf *, uint32_t, uint32_t, struct b2l_mtl_sampler *); } *const mtl = &(__typeof__(*mtl)){ new_sampler, release, bind };
static void *mdev;
static int sampler_lock;
#define pthread_mutex_lock(l)   (assert(!locked), locked = 1, (void)(l))
#define pthread_mutex_unlock(l) (assert(locked), locked = 0)
#define state_of(x) ((void *)(x))
#define sel_getName(s) (s)
static struct b2l_mtl_cmdbuf *recording(id self) { return self; }
static struct b2l_mtl_sampler *mesa_sampler(id x) { return x != NULL ? ((struct sampler_state *)x)->ms : NULL; }
static unsigned plain;
static void set_sampler(id self, SEL s, uint32_t stage, id sampler, unsigned long index) { (void)self; (void)s; (void)stage; (void)sampler; (void)index; plain++; }
static void say(const char *f, ...) { (void)f; }
enum { B2L_MTL_VERTEX, B2L_MTL_FRAGMENT, B2L_MTL_COMPUTE };
#define KERN_NOT_SUPPORTED 46
FUNCTIONS
static struct sampler_state *sampler(float lo, float hi)
{
    struct b2l_mtl_sampler_desc d;
    memset(&d, 0, sizeof(d));
    d.min_filter = 1; d.mip_filter = 2; d.address[1] = 3; d.lod_min = lo; d.lod_max = hi;
    struct sampler_state *s = calloc(1, sizeof(*s));
    s->ms = new_sampler(NULL, &d);
    s->desc = d;
    return s;
}
static void over(void) { while (nbound > 0) if (bound[--nbound].s != NULL) release(bound[nbound].s); }
int main(void)
{
    struct sampler_state *s = sampler(0, 1000), *t = sampler(1, 4);
    render_fragment_sampler_clamped(commands, "x", s, 0, 1000, 3);
    assert(nbound == 1 && bound[0].s == s->ms && bound[0].stage == B2L_MTL_FRAGMENT && bound[0].index == 3 && made == 2);
    render_fragment_sampler_clamped(commands, "x", s, 2, 5, 4);
    struct b2l_mtl_sampler *c = bound[1].s;
    assert(c != s->ms && c->d.lod_min == 2 && c->d.lod_max == 5 && c->d.min_filter == 1 && c->d.mip_filter == 2 && c->d.address[1] == 3);
    render_fragment_sampler_clamped(commands, "x", s, 2, 5, 4);
    assert(bound[2].s == c && made == 3);
    render_fragment_sampler_clamped(commands, "x", s, 2, 6, 4);
    render_fragment_sampler_clamped(commands, "x", s, 1, 5, 4);
    assert(bound[3].s->d.lod_max == 6 && bound[4].s->d.lod_min == 1 && made == 5);
    /* an animation of many levels: few are kept, and those the command buffer has stay whole */
    for (int i = 0; i < 1000; i++) render_fragment_sampler_clamped(commands, "x", s, (float)i / 64, 900, 0);
    for (int i = 0; i < 1000; i++) assert(bound[5 + i].s->d.lod_min == (float)i / 64);
    over();
    assert(alive == 2 + SAMPLER_CLAMPED);
    /* several in one message */
    const id both[2] = { s, t };
    const float lo[2] = { 0, 3 }, hi[2] = { 1000, 4 };
    render_fragment_samplers_clamped(commands, "x", both, lo, hi, (CFRange){ 5, 2 });
    assert(nbound == 2 && bound[0].s == s->ms && bound[0].index == 5 && bound[1].index == 6 && bound[1].s->d.lod_min == 3 && bound[1].s->d.lod_max == 4);
    render_fragment_samplers_clamped(commands, "x", both, NULL, hi, (CFRange){ 5, 2 });
    assert(nbound == 2);
    /* the same for a vertex function and a kernel */
    render_vertex_sampler_clamped(commands, "x", t, 3, 4, 2);
    compute_sampler_clamped(commands, "x", t, 3, 4, 2);
    render_vertex_samplers_clamped(commands, "x", both, lo, hi, (CFRange){ 0, 1 });
    compute_samplers_clamped(commands, "x", both, lo, hi, (CFRange){ 0, 1 });
    assert(nbound == 6 && bound[2].stage == B2L_MTL_VERTEX && bound[3].stage == B2L_MTL_COMPUTE && bound[2].s == bound[1].s && bound[3].s == bound[1].s);
    assert(bound[4].stage == B2L_MTL_VERTEX && bound[5].stage == B2L_MTL_COMPUTE && bound[4].s == s->ms && bound[5].s == s->ms);
    /* none can be made: the one it was made from, and not nothing */
    refuse = 1;
    render_fragment_sampler_clamped(commands, "x", t, 7, 8, 1);
    assert(bound[6].s == t->ms);
    /* no sampler, no command buffer: as the message without levels */
    render_fragment_sampler_clamped(commands, "x", NULL, 7, 8, 1);
    render_fragment_sampler_clamped(NULL, "x", t, 7, 8, 1);
    assert(plain == 2 && nbound == 7 && object_owner_with_identity(NULL, "x", 5) != 0);
    over();
    sampler_free(s);
    sampler_free(t);
    free(s);
    free(t);
    assert(alive == 0 && !locked);
    return 0;
}
"""
NAMES = ("sampler_free", "sampler_clamped", "set_sampler_clamped", "set_samplers_clamped", "render_fragment_sampler_clamped",
         "render_fragment_samplers_clamped", "render_vertex_sampler_clamped", "render_vertex_samplers_clamped", "compute_sampler_clamped",
         "compute_samplers_clamped", "object_owner_with_identity")
good = "\n".join(fn(n) for n in NAMES)
BROKEN = {"the levels not looked at": ("s->clamped[i].lod_min == lod_min && s->clamped[i].lod_max == lod_max", "true"),
          "a sampler lost": ("\t\tif (s->clamped[i].ms != NULL) {\n\t\t\tmtl->sampler_release(s->clamped[i].ms);\n\t\t}\n\t\ts->", "\t\ts->"),
          "the most levels forgotten": ("\tdesc.lod_max = lod_max;\n", ""),
          "another sampler made of nothing": ("desc = s->desc;", "desc = { 0 };"),
          "nothing in its place": ("ms != NULL ? ms : mesa_sampler(sampler)", "ms")}
with tempfile.TemporaryDirectory(prefix="b2l-levels-") as folder:
    def run(name, text, warn):
        (Path(folder) / (name + ".c")).write_text(SRC.replace("FUNCTIONS", text), encoding="utf-8", newline="\n")
        subprocess.run(["clang", "-std=gnu11", *(["-Wall", "-Wextra", "-Werror", "-Wno-unused-function", "-Wno-unused-variable"] if warn else ["-w"]),
                        str(Path(folder) / (name + ".c")), "-o", str(Path(folder) / name)], check=True)
        return subprocess.run([str(Path(folder) / name)], capture_output=True).returncode == 0

    assert run("good", good, True)
    for n, (what, (right, wrong)) in enumerate(BROKEN.items()):
        assert good.count(right) == 1, what
        assert not run("broken%d" % n, good.replace(right, wrong), False), what + ": not noticed"
for where in ("Vertex", "Fragment", ""):
    assert m.count('S("set%sSamplerState:lodMinClamp:lodMaxClamp:atIndex:")' % where) == 1
    assert m.count('S("set%sSamplerStates:lodMinClamps:lodMaxClamps:withRange:")' % where) == 1
# what cannot be done is not said to be
assert "return KERN_NOT_SUPPORTED;" in fn("object_owner_with_identity") and m.count('S("setOwnerWithIdentity:"), (IMP)object_owner_with_identity, "i@:I"') == 2
print("PASS: a sampler with other levels, kept and given back; %d broken variants noticed" % len(BROKEN))
