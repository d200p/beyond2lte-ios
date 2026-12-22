#!/usr/bin/env python3
"""Round 129 (boot 129): two things Panfrost takes from OpenGL that Metal does not give.

1. A sampler count of its own. Panfrost wrote the texture count for both;
   RenderBox's uber_fragment uses 16 samplers on 4 textures and every job of
   the widgets failed (0x5a). Checks the edit of src/panfrost/lib/pan_shader.c
   (on the lines as they are in Mesa 25.0.7), that the build makes it before
   the disk cache's id is taken, and that the AIR frontend fills the set the
   new line reads.
2. Shaders that may meet other partners. Panfrost joins a vertex shader's
   varyings to the first fragment shader it draws with unless nir says the
   shader is a separate one; here one vertex shader serves many pipelines.
   Checks that the Metal library sets the bit on all three kinds of shader it
   makes, before their identity is taken.

And that round 104's test (the widgets' shader without its discards) is off.
"""
from pathlib import Path
import re
import sys

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "scripts/mesa/b2l-drm"))
import patch_pan_sampler_count as p  # noqa: E402

SOURCE = """   info->writes_global = s->info.writes_memory;
   info->ubo_count = s->info.num_ubos;

   info->sampler_count = info->texture_count =
      BITSET_LAST_BIT(s->info.textures_used);

   unsigned execution_mode = s->info.float_controls_execution_mode;
"""
out = p.patch(SOURCE)
assert "info->texture_count = BITSET_LAST_BIT(s->info.textures_used);" in out
assert "MAX2(info->texture_count, BITSET_LAST_BIT(s->info.samplers_used));" in out
assert "info->sampler_count = info->texture_count =" not in out
assert "info->ubo_count = s->info.num_ubos;" in out and "execution_mode" in out   # the lines around stay
assert p.patch(out) is None
try:
    p.patch("something else")
except SystemExit:
    pass
else:
    raise AssertionError("a source without the lines must stop the build")

build = (ROOT / "scripts/mesa/build-panfrost-ios.sh").read_text(encoding="utf-8")
assert re.search(r'patch_pan_sampler_count\.py" "\$src/src/panfrost/lib/pan_shader\.c"', build)
assert build.index("patch_pan_sampler_count.py") < build.index("cache_id=$(")

air = (ROOT / "scripts/mesa/air/air_to_nir.c").read_text(encoding="utf-8")
case = air[air.rindex("case AIR_RESOURCE_SAMPLER:"):]
case = case[:case.index("break;")]
assert "BITSET_SET(c.nir->info.samplers_used, r->index);" in case and "r->index < 32" in case

mtl = (ROOT / "scripts/mesa/b2l-target/b2l_mtl.c").read_text(encoding="utf-8")
assert re.findall(r"(\w+(?:\.shader)?)->info\.separate_shader = (\w+);", mtl) == [
    ("b.shader", "true"), ("vs", "true"), ("fs", "true"),
    ("b.shader", "true"), ("fragment", "true")]     # own_pipeline: this layer's own passes, both their shaders
new = mtl[mtl.index("\nrender_pipeline_new("):]
assert new.index("vs->info.separate_shader = true;") < new.index("shader_key(vs, vs_key)")   # it is in the key
assert new.index("fs->info.separate_shader = true;") < new.index("shader_key(fs, fs_key)")
no_fs = mtl[mtl.index("\nno_fragment("):]
assert no_fs.index("separate_shader = true;") < no_fs.index("create_fs_state")
turn = mtl[mtl.index('"b2l-turn-vertex"'):]
assert turn.index("separate_shader = true;") < turn.index("create_vs_state")
turn = turn[turn.index("create_vs_state"):]
assert turn.index("separate_shader = true;") < turn.index("create_fs_state")
assert mtl.count("create_fs_state(") == 3, "a fragment shader made without the flag"

loader = (ROOT / "uefi/XnuLoader/XnuLoader.c").read_text(encoding="utf-8")
assert not re.search(r'"[^"\n]*b2l_nodemote=', loader), "round 104's test is over"
print("test_pan_sampler_count: ok")
