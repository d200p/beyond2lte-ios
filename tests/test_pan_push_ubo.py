#!/usr/bin/env python3
"""Round 127 (boot 127): Metal's buffer 0 is not taken for OpenGL's uniforms.

Panfrost copies uniform buffer 0 on the CPU when a draw is made; given a real
buffer it handed the GPU no table of buffers at all, and the widgets and Maps
stayed black. Checks the edit of pan_shader.c (on the lines as they are in
Mesa 25.0.7), that the build makes it, and that the Metal library leaves the
bit clear that decides it.
"""
from pathlib import Path
import re
import sys

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "scripts/mesa/b2l-drm"))
import patch_pan_push_ubo as p  # noqa: E402

SOURCE = """    * we can relax this. */
   assert(s->info.first_ubo_is_default_ubo);
   inputs.pushable_ubos = BITFIELD_BIT(0);

   if (out->sysvals.sysval_count != 0) {
      unsigned sysval_ubo = s->info.num_ubos - 1;
      inputs.pushable_ubos |= BITFIELD_BIT(sysval_ubo);
   }
"""
out = p.patch(SOURCE)
assert "s->info.first_ubo_is_default_ubo ? BITFIELD_BIT(0) : 0;" in out and "assert(" not in out
assert "inputs.pushable_ubos |= BITFIELD_BIT(sysval_ubo);" in out       # the system values still are
assert p.patch(out) is None
try:
    p.patch("something else")
except SystemExit:
    pass
else:
    raise AssertionError("a source without the lines must stop the build")

build = (ROOT / "scripts/mesa/build-panfrost-ios.sh").read_text(encoding="utf-8")
assert re.search(r'patch_pan_push_ubo\.py" "\$src/src/gallium/drivers/panfrost/pan_shader\.c"', build)
assert build.index("patch_pan_push_ubo.py") < build.index("cache_id=$(")
mtl = (ROOT / "scripts/mesa/b2l-target/b2l_mtl.c").read_text(encoding="utf-8")
assert re.findall(r"first_ubo_is_default_ubo = (\w+);", mtl) == ["false"]
print("test_pan_push_ubo: ok")
