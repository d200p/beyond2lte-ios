#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 144: a texture operation the translator does not know is refused, never taken for a read.

calculate_clamped_lod and calculate_unclamped_lod were taken apart as "lod" and went through the last branch of
texture_op, which is read's: the shader got a texel where it had asked for a level. The function that takes the names
apart runs here as it is (scripts/mesa/air/air_intrinsics.c); every operation it can answer has to be one texture_op
names.
"""
from pathlib import Path
import re
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
t = (ROOT / "scripts/mesa/air/air_intrinsics.c").read_text(encoding="utf-8")


def cut(start, end="\n}\n"):
    at = t.index(start)
    return t[at:t.index(end, at) + len(end)]


parse = cut("static bool\nparse_tex_name(")
op = cut("static bool\ntexture_op(")
known = set(re.findall(r't\.op = "(\w+)"', parse.replace("t->op", "t.op")))
assert known == {"sample", "gather", "read", "write", "get", "lod"}
refused = op.index('if (!strcmp(t.op, "lod"))\n      return air_error(c, "intrinsic: air.%s (the level a sample would take')
assert refused < op.index("tex_handle(c, in, 1, AIR_PTR_TEXTURE, &tex)")        # before an operand is looked at
for name in ("get", "write", "sample", "gather", "read"):
    assert f'!strcmp(t.op, "{name}")' in op, name
src = """#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
enum glsl_sampler_dim { GLSL_SAMPLER_DIM_1D, GLSL_SAMPLER_DIM_2D, GLSL_SAMPLER_DIM_3D, GLSL_SAMPLER_DIM_CUBE,
   GLSL_SAMPLER_DIM_BUF, GLSL_SAMPLER_DIM_MS };
""" + cut("struct air_tex_name {", "\n};\n") + cut("static bool\neat(") + parse + """
static const char *op(const char *name)
{
   struct air_tex_name t;
   return parse_tex_name(name, &t) ? t.op : "";
}
int main(void)
{
   static const char *const shapes[] = { "texture_2d", "texture_2d_array", "texture_3d", "texture_cube", "depth_2d", "depth_cube" };
   char name[96];
   for (unsigned i = 0; i < ARRAY_SIZE(shapes); i++) {
      snprintf(name, sizeof(name), "calculate_clamped_lod_%s", shapes[i]);
      assert(!strcmp(op(name), "lod"));
      snprintf(name, sizeof(name), "calculate_unclamped_lod_%s", shapes[i]);
      assert(!strcmp(op(name), "lod"));
      snprintf(name, sizeof(name), "read_%s", shapes[i]);
      assert(!strcmp(op(name), "read"));
      snprintf(name, sizeof(name), "sample_%s", shapes[i]);
      assert(!strcmp(op(name), "sample"));
   }
   assert(!strcmp(op("calculate_lod_texture_2d"), ""));
   puts("air lod: ok");
   return 0;
}
"""
with tempfile.TemporaryDirectory() as d:
    c = Path(d) / "t.c"
    c.write_text(src, encoding="utf-8", newline="\n")
    subprocess.run(["cc", "-std=gnu11", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined", str(c), "-o",
                    str(Path(d) / "t")], check=True)
    subprocess.run([str(Path(d) / "t")], check=True)
