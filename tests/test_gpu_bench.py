#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 136: the fill bench and the scratch stores no load reads. Neither can run off the phone, so this
holds their wiring: the boot argument, the one process that runs the bench, the bench alone leaving the
long test out, and the store pass keeping every store whenever a load could read anything."""
import pathlib
import re

ROOT = pathlib.Path(__file__).resolve().parents[1]
loader = (ROOT / 'uefi/XnuLoader/XnuLoader.c').read_text(encoding='utf-8')
gpu = (ROOT / 'userspace/b2l-gpu.c').read_text(encoding='utf-8')
test = (ROOT / 'userspace/b2l-mtltest.c').read_text(encoding='utf-8')
mtl = (ROOT / 'scripts/mesa/b2l-target/b2l_mtl.c').read_text(encoding='utf-8')

# The boot argument is on, and the long test's own is still off: the bench runs alone.
assert loader.count('"b2l_gpu_bench=1 "') == 1 and 'b2l_mtl_test=' not in loader
assert 'envp[envc] = boot_arg_int("b2l_mtl_test=") < 1 ? "B2L_MTL_TEST=bench" : "B2L_MTL_TEST=1";' in gpu
assert ('if (boot_arg_int("b2l_metal=") < 1 || (boot_arg_int("b2l_mtl_test=") < 1 && boot_arg_int("b2l_gpu_bench=") < 1)) {'
        in gpu)

# The bench alone: its own early return, before anything of the long test.
run = test[test.index('\nb2l_mtl_test_run(void)\n{'):]
alone = run[run.index('const char *mode = getenv("B2L_MTL_TEST");'):]
alone = alone[:alone.index('say("bench done");\n\t\treturn;') + 40]
assert 'strcmp(mode, "bench") == 0' in alone and alone.index('fill_bench(') < alone.index('say("bench done");')
assert alone.count('fill_bench(') == 1 and run.count('fill_bench(') == 2
# The panel the bench fills is the one iOS draws (the loader's render size).
width, height = (int(re.search(rf'b2l_fb_render_{k}=(\d+)', loader).group(1)) for k in ('width', 'height'))
assert re.search(rf'#define\s+BENCH_W\s+{width}\b', test) and re.search(rf'#define\s+BENCH_H\s+{height}\b', test)
# Every line of it is told apart from the test's verdicts.
bench = test[test.index('fill_bench(id device'):test.index('\nb2l_mtl_test_run(void)\n{')]
assert 'bench: ' in bench and 'verdict(' not in bench and 'FAILED' not in bench
# Round 166: the three ways a texture may lie in memory, with pictures that change; no pass that failed is averaged.
kept = test[test.index('bench_kept(id device'):test.index('static void\nfill_bench(id device')]
assert '{ 80, 5, "' in kept and '{ 70, 5, "' in kept and '{ 80, 7, "' in kept and 'S("setStorageMode:"), 2)' in kept
assert 'made = us != 0;' in kept and 'b.texture = t[1 + turn % 2];' in kept and 'bench_once(&b, turn < 10 ? 1 : 4, true)' in kept
assert bench.count('bench_kept(device, queue, image, b.sampler);') == 1 and 'FAILED' not in kept and 'verdict(' not in kept

# The store pass: only with loads left, never past a load that could read anything, never a narrow value.
drop = mtl[mtl.index('drop_unread_scratch_stores(nir_shader *nir, unsigned size)'):]
drop = drop[:drop.index('\n}\n')]
assert 'bool wild = false;' in drop and 'if (!wild) {' in drop
assert re.search(r'if \(in->def\.bit_size < 8 \|\| !scratch_offset\(in->src\[0\], size, bytes, &off\)\) \{\s*wild = true;', drop)
assert re.search(r'if \(v->bit_size < 8 \|\| !scratch_offset\(in->src\[1\], size, bytes, &off\)\) \{\s*continue;', drop)
assert 'used = read[off + k] != 0;' in drop and drop.index('if (!used) {') < drop.index('nir_instr_remove(instr);')
assert drop.count('nir_instr_remove(') == 1 and 'free(read);' in drop
call = mtl[mtl.index('r->stores_dropped = drop_unread_scratch_stores(nir, size);') - 200:]
assert 'if (count_intrinsics(nir, nir_intrinsic_load_scratch) != 0) {' in call[:200]
assert mtl.count('drop_unread_scratch_stores(') == 2
print('GPU bench and scratch stores: boot argument, the bench alone, the panel iOS draws, stores kept past any wild load PASS')
