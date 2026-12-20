#!/usr/bin/env python3
"""A texture's swizzle: the descriptor's, a view's over its parent's (scripts/mesa/b2l-target/b2l_mtl.h)."""
from pathlib import Path
import re, subprocess, tempfile
ROOT = Path(__file__).resolve().parents[1]
header = (ROOT / "scripts/mesa/b2l-target/b2l_mtl.h").read_text(encoding="utf-8")
part = header[header.index("#define B2L_MTL_SWIZZLE_IDENTITY"):]
part = part[:part.index("\n}\n") + 3]
TEST = r"""
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
""" + part + r"""
#define SW(r, g, b, a) ((uint32_t)(r) | (uint32_t)(g) << 8 | (uint32_t)(b) << 16 | (uint32_t)(a) << 24)
enum { ZERO, ONE, RED, GREEN, BLUE, ALPHA };
int main(void) {
 assert(B2L_MTL_SWIZZLE_IDENTITY == SW(RED, GREEN, BLUE, ALPHA));
 /* none given on either side */
 assert(b2l_mtl_swizzle_over(0, 0) == B2L_MTL_SWIZZLE_IDENTITY);
 assert(b2l_mtl_swizzle_over(B2L_MTL_SWIZZLE_IDENTITY, 0) == B2L_MTL_SWIZZLE_IDENTITY);
 /* a descriptor's own: a one-channel mask read as white with that alpha */
 assert(b2l_mtl_swizzle_over(0, SW(ONE, ONE, ONE, RED)) == SW(ONE, ONE, ONE, RED));
 /* a view without one reads as its parent does */
 assert(b2l_mtl_swizzle_over(SW(ONE, ONE, ONE, RED), 0) == SW(ONE, ONE, ONE, RED));
 assert(b2l_mtl_swizzle_over(SW(BLUE, GREEN, RED, ALPHA), B2L_MTL_SWIZZLE_IDENTITY) == SW(BLUE, GREEN, RED, ALPHA));
 /* a view's over its parent's: each channel the view names is what the parent gives for it */
 assert(b2l_mtl_swizzle_over(SW(ZERO, RED, RED, ONE), SW(ALPHA, BLUE, GREEN, RED)) == SW(ONE, RED, RED, ZERO));
 assert(b2l_mtl_swizzle_over(SW(BLUE, GREEN, RED, ALPHA), SW(BLUE, GREEN, RED, ALPHA)) == B2L_MTL_SWIZZLE_IDENTITY);
 /* zero and one stay what they are */
 assert(b2l_mtl_swizzle_over(SW(BLUE, GREEN, RED, ALPHA), SW(ZERO, ONE, ZERO, ONE)) == SW(ZERO, ONE, ZERO, ONE));
 /* a byte that is no MTLTextureSwizzle: the channel itself */
 assert(b2l_mtl_swizzle_over(0, SW(9, GREEN, 200, ALPHA)) == B2L_MTL_SWIZZLE_IDENTITY);
 assert(b2l_mtl_swizzle_over(SW(77, GREEN, BLUE, ALPHA), SW(RED, RED, BLUE, ALPHA)) == SW(RED, RED, BLUE, ALPHA));
 puts("texture swizzle tests passed");
 return 0;
}
"""
with tempfile.TemporaryDirectory() as tmp:
    tmp = Path(tmp)
    (tmp / "t.c").write_text(TEST)
    exe = tmp / "t"
    subprocess.run(["cc", "-std=gnu11", "-Wall", "-Wextra", "-Werror", str(tmp / "t.c"), "-o", str(exe)], check=True)
    print(subprocess.run([str(exe)], check=True, capture_output=True, text=True).stdout.strip())

mesa = (ROOT / "scripts/mesa/b2l-target/b2l_mtl.c").read_text(encoding="utf-8")
view = mesa[mesa.index("\ntexture_view(struct b2l_mtl_device *dev"):]
view = view[:view.index("\n}\n")]
assert view.index("u_sampler_view_default_template(") < view.index("swizzle_apply(&templ, t->desc.swizzle);") < \
    view.index("create_sampler_view(")                                    # over the format's own, before the view is made
assert "t->desc.swizzle = b2l_mtl_swizzle_over(base->desc.swizzle, swizzle);" in mesa   # a view's over its parent's
apply = mesa[mesa.index("\nswizzle_apply("):mesa.index("\ntexture_view(struct b2l_mtl_device *dev")]
assert "PIPE_SWIZZLE_0" in apply and "PIPE_SWIZZLE_1" in apply and "from[v - 2]" in apply
metal = (ROOT / "userspace/b2l-metal.c").read_text(encoding="utf-8")
desc = metal[metal.index("\ntexture_desc_of("):]
desc = desc[:desc.index("\n}\n")]
assert 'responds(d, "swizzle")' in desc and 'out->swizzle = (uint32_t)msg_u(d, "swizzle");' in desc
assert "not applied yet" not in metal
assert len(re.findall(r"texture_view_make\(self, _cmd, [^;]*, (?:0|swizzle)\);", metal)) == 3
assert "desc.swizzle = b2l_mtl_swizzle_over(s->desc.swizzle, swizzle);" in metal
print("test_texture_swizzle: ok")
