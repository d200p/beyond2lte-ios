#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 177: what the shaders of tests/air give, computed by this processor.

Each has a line "; RESULT": the first words of its buffers after one thread ran, buffer b having held (7k + 13 + 31b) mod 256 in its
byte k. The Mesa workflow runs our translation of them (air2nir --run, scripts/mesa/air/nir_run.h) and compares it with that line:
pointers in locals written by a function that was handed them, chosen between two branches, carried round a loop, read by number;
functions chosen at run time; structs in structs returned by a function. Here the same modules are compiled for this processor, which
knows nothing of our translator, and must give the same words. The ones with textures are computed by the rule written in them."""
import os, pathlib, re, struct, subprocess, tempfile
ROOT = pathlib.Path(__file__).resolve().parents[1]
WORDS = 8


def run(top, name, text):
    """the RESULT of a shader without Metal's target and address spaces: its assembly for this processor inside a C program"""
    top = pathlib.Path(top)
    top.mkdir()
    text = re.sub(r'addrspace\(\d\) ?', '', re.sub(r'(?m)^target .*$', '', text))
    (top / 'shader.ll').write_text(text, encoding='utf-8', newline='\n')
    subprocess.run(['clang', '-x', 'ir', '-S', '-w', '-O0', str(top / 'shader.ll'), '-o', str(top / 'shader.s')], check=True)
    index = [int(x) for x in re.findall(r'"air.location_index", i32 (\d+)', text)]
    # without what belongs to a file and not to a part of one
    lines = [l for l in (top / 'shader.s').read_text(encoding='utf-8').split('\n') if l.strip() and not
             re.match(r'\s*([#;]|\.(def|scl|endef|file|build_version|subsections_via_symbols)\b|\.type\s+\d|"?@feat)', l)]
    main = r"""#include <stdio.h>
#include <string.h>
static unsigned char b[4][4096];
int main(void)
{
   for (int i = 0; i < 4; i++)
      for (int k = 0; k < 4096; k++)
         b[i][k] = (unsigned char)(k * 7 + 13 + i * 31);
   SHADER;
   printf("RESULT");
   for (int i = 0; i < 4; i++) {
      printf(" |");
      for (int k = 0; k < WORDS; k++) {
         unsigned w;
         memcpy(&w, b[i] + 4 * k, 4);
         printf(" %08x", w);
      }
   }
   printf("\n");
   return 0;
}
""".replace('WORDS', str(WORDS)).replace('SHADER', '%s(%s)' % (name, ', '.join('b[%d]' % i for i in index)))
    asm = '__asm__(\n' + '\n'.join('"%s\\n"' % l.replace('\\', '\\\\').replace('"', '\\"').replace('\t', '\\t') for l in lines) + ');\n'
    (top / 'test.c').write_text('void %s(%s);\n' % (name, ', '.join(['void *'] * len(index))) + main + asm, newline='\n')
    subprocess.run(['clang', '-w', '-O0', str(top / 'test.c'), '-o', str(top / 'test')], check=True)
    return subprocess.run([str(top / 'test')], capture_output=True, text=True, check=True).stdout.strip()


shaders, want, textures = {}, {}, {}
for f in sorted((ROOT / 'tests/air').glob('*.ll')):
    text = f.read_text(encoding='utf-8')
    r = re.search(r'(?m)^; (RESULT .*)$', text)
    if r:
        want[f.stem] = r.group(1)
        (textures if re.search(r'"air.texture"|addrspace\(3\)|@air\.', text) else shaders)[f.stem] = text
assert len(shaders) >= 10 and list(textures) == ['bindless', 'chosen_texture', 'image_level', 'program_scope', 'sampler_struct', 'small_floats', 'two_threadgroups']
with tempfile.TemporaryDirectory() as folder:
    for n, name in enumerate(shaders):
        got = run('%s/%d' % (folder, n), name, shaders[name])
        assert got == want[name], (name, got, want[name])
    # a pointer that a loop never moves, a number and a struct's inside that do not come back from a function, a branch's pointer
    # that is not seen: what our translation gave, or refused, until round 177
    broken = {'pointer_phi': ('[ %next, %join ]', '[ %1, %join ]'),
              'local_written': ('store i32 %2, ptr %5', 'store i32 1, ptr %5'),
              'returned_nested': ('extractvalue %outer %4, 1, 0, 1', 'extractvalue %outer %4, 1, 0, 0'),
              'returned_pointer': ('ret ptr addrspace(1) %b', 'ret ptr addrspace(1) %0'),
              'returned_places': ('%places %6, ptr addrspace(1) %12, 0, 0', '%places %6, ptr addrspace(1) %0, 0, 0'),
              'word_bits': ('i32 %w, i32 %v, i32 0)', 'i32 %w, i32 %v, i32 1)'),
              'two_tables': ('i32 1009', 'i32 1008'),
              'local_crossed': ('store ptr addrspace(1) %1, ptr %5', 'store ptr addrspace(1) %2, ptr %5')}
    for n, (name, (right, wrong)) in enumerate(broken.items()):
        assert shaders[name].count(right) == 1, name
        assert run('%s/broken%d' % (folder, n), name, shaders[name].replace(right, wrong)) != want[name], name + ': the broken variant is not told from the good one'
first = [100 + 1 + x % 2 + x / 2 + 100 + (0 if x < 6 else 1 + x % 2) for x in range(WORDS)]
assert want['chosen_texture'].split(' | ')[1] == ' '.join('%08x' % struct.unpack('<I', struct.pack('<f', v)) for v in first)
def rule(name, values, kind='<f'):
    got = want[name].split(' | ')
    assert got[1] == ' '.join('%08x' % struct.unpack('<I', struct.pack(kind, v)) for v in values), name
    assert got[2:] == want['chosen_texture'].split(' | ')[2:], name


# round 179: what was written to a level, the next level's unit (they begin after unit 2), how wide the level is, the line's texel
# and its level, which is 0; and two textures and a buffer that are variables of the program
rule('image_level', [3 * x + 200 + 3 + x % 4 + 1 + 1000 * (16 >> x % 4) + 100000 * x + 1 for x in range(WORDS)])
rule('program_scope', [(105 + x + 109) * (7 * 4 * x + 13 + 31 * 2 & 255) for x in range(WORDS)])
rule('two_threadgroups', [3 * x + 1000 * 5 * x + 1000000 * 7 * x for x in range(WORDS)], '<I')
# the word 1 of b1, as two pixel formats; then the answers of a run of one thread
word = int.from_bytes(bytes((7 * (4 + j) + 13 + 31) & 255 for j in range(4)), 'little')
small = [struct.unpack('<f', struct.pack('<f', (word >> 9 * i & 511) * 2.0 ** ((word >> 27) - 24)))[0] for i in range(3)]
small += [struct.unpack('<e', struct.pack('<H', b))[0] for b in ((word & 0x7ff) << 4, (word >> 11 & 0x7ff) << 4, word >> 22 << 5)]
rule('small_floats', [struct.unpack('<I', struct.pack('<f', v))[0] for v in small] + [8 * 8 + 0 + 8, 0xa5 | 3 << 8 | 1 << 16], '<I')
# round 180: texture 1 at n + the last bits of word 4n of b1, and 16 times texture 0 at n + those of word 8 or 9 of b2, both in row 3
bits = lambda b, k: 7 * 4 * k + 13 + 31 * b & 15
rule('sampler_struct', [101 + 1000 * (n + bits(1, 4 * n)) + 300000 + 16 * (100 + 1000 * (n + bits(2, 8 + n % 2)) + 300000) for n in range(WORDS)])
held = [[int.from_bytes(bytes((7 * (4 * i + j) + 13 + 31 * b) & 255 for j in range(4)), 'little') for i in range(WORDS)] for b in range(4)]
one, second, same = (struct.unpack('<I', struct.pack('<f', v))[0] for v in (100, 101, 1))
held[0][:3], held[0][5] = [held[3][2], one, second], same          # word 2 (the instance) of the buffer that got number 3
assert want['bindless'] == 'RESULT' + ''.join(' |' + ''.join(' %08x' % v for v in b) for b in held)
# ... and one that by two ways lies in two places is refused where it is used: no pointer at all would read as undefined
air = (ROOT / 'scripts/mesa/air/air_to_nir.c').read_text(encoding='utf-8')
assert 'if (r->two)\n      return air_val_ptr(c, (struct air_ptr) { .class = AIR_PTR_LOST });' in air
assert len(re.findall(r'switch \(ptr\.class\) \{\n   case AIR_PTR_LOST:\n      return air_error\(', air)) == 2
print('PASS: %d shaders of tests/air give on this processor the words written in them; %d broken ones do not' % (len(shaders), len(broken)))
