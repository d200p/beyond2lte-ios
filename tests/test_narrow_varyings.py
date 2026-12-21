#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 132: a varying narrower than 32 bits, and a texture written from a value narrower than 32 bits
(scripts/mesa/b2l-target/b2l_mtl.c).

Boot 132: Maps in its light style drew land and sea black, the labels' halos pure blue, the borders with no green.
Panfrost's compiler for Bifrost (the S10's Mali-G76) writes a vertex stage's varying from 32-bit registers whatever
the value is: its own source says "we require 32-bit", in an assert a release build does not have. Metal's half
varyings came through as 16-bit stores, so four halves in two registers were read as four floats.

Run here on the host: what that reading makes of a colour (the first part: numbers, no GPU), which is what the
screenshots of boot 132 show. The Metal layer's side is checked as text: it cannot be built here.
"""
from pathlib import Path
import re
import struct

ROOT = Path(__file__).resolve().parents[1]


def half(value):
    return struct.unpack('<H', struct.pack('<e', value))[0]


def as_floats(halves):
    """Four halves in two 32-bit registers, read as four floats: the last two are what the next registers held."""
    low, high = halves[0] | halves[1] << 16, halves[2] | halves[3] << 16
    return [struct.unpack('<f', struct.pack('<I', word))[0] for word in (low, high)]


def srgb(linear):
    return round(255 * (12.92 * linear if linear <= 0.0031308 else 1.055 * linear ** (1 / 2.4) - 0.055))


def test_model():
    # Maps' label text, bytes 0x33 0x29 0x24 0xff in the vertex buffer (boot 132's lines): red comes out zero and
    # green a few steps above it, with blue left to chance: the screenshots' letters are #0016ff
    text = [half(c / 255) for c in (0x33, 0x29, 0x24, 0xff)]
    red, green = as_floats(text)
    assert srgb(red) == 0 and 0x10 <= srgb(green) <= 0x1c, (red, green)
    # the halo, a light grey 0xef 0xef 0xeb at alpha 0xcc: nearly black in red and green too
    red, green = as_floats([half(c / 255) for c in (0xef, 0xef, 0xeb, 0xcc)])
    assert srgb(red) <= 0x10 and srgb(green) <= 0x10, (red, green)
    # and so for every colour there is: a pair of halves between 1/255 and 1 is a float below 1/64
    worst = max(as_floats([half(a / 255), half(b / 255), 0, 0])[0] for a in range(1, 256) for b in range(1, 256))
    assert worst < 1 / 64, worst
    # (a value above 1, such as a ground's light, is not small that way: from 2 up its pair reads as 2 or more.
    # Either way it is not the value.)
    assert as_floats([half(0.5), half(2.5), 0, 0])[0] >= 2 and as_floats([half(1.0), half(1.0), 0, 0])[0] < 1 / 64


def function(text, name):
    at = re.search(r'^%s\(' % re.escape(name), text, re.M)
    assert at, name
    return text[at.start():text.index('\n}\n', at.start())]


def test_metal_layer():
    text = (ROOT / 'scripts/mesa/b2l-target/b2l_mtl.c').read_text(encoding='utf-8')
    # every kind of narrow value, not only halves, and no longer only the noperspective ones
    narrow = function(text, 'is_narrow_value')
    for kind in ('GLSL_TYPE_FLOAT16', 'GLSL_TYPE_INT16', 'GLSL_TYPE_UINT16', 'GLSL_TYPE_INT8', 'GLSL_TYPE_UINT8'):
        assert 'case %s:' % kind in narrow, kind
    assert 'widen_noperspective' not in text
    stage = function(text, 'widen_stage_varyings')
    assert 'INTERP_MODE' not in stage and 'is_narrow_value(var->type)' in stage and 'wide_type(var->type)' in stage
    # a vertex function's outputs always, a fragment function's inputs when there is one
    both = function(text, 'widen_varyings')
    assert 'widen_stage_varyings(vs, nir_var_shader_out)' in both
    assert 'fs != NULL ? widen_stage_varyings(fs, nir_var_shader_in) : 0' in both
    # a load gives 32 bits and is narrowed after it, a store's value is widened before it, each by its own kind
    derefs = function(text, 'widen_derefs')
    assert 'in->def.bit_size = 32;' in derefs and 'nir_f2fN(&b, &in->def, bits)' in derefs
    assert 'nir_u2uN(&b, &in->def, bits)' in derefs
    assert 'nir_f2f32(&b, value)' in derefs and 'nir_u2u32(&b, value)' in derefs and 'nir_i2i32(&b, value)' in derefs
    assert derefs.index('nir_after_instr(instr)') < derefs.index('nir_before_instr(instr)')
    # the pipeline: the tests' control label still skips it, and a missing fragment function no longer does
    assert 'if (strstr(desc->label, "b2l:narrow") == NULL) {' in text
    assert 'fs != NULL && strstr(desc->label, "b2l:narrow")' not in text
    call = text.index('const unsigned widened = widen_varyings(vs, fs);')
    assert text.index('link_varyings(fs, &desc->vertex->info') < call < text.index('\tprepare_for_gallium(vs);')
    # a texture written from a narrow value: widened by its kind, the store typed 32-bit, in every stage
    store = function(text, 'widen_image_store')
    assert 'in->intrinsic != nir_intrinsic_image_store || in->src[3].ssa->bit_size >= 32' in store
    assert 'nir_f2f32(b, value)' in store and 'nir_i2i32(b, value)' in store and 'nir_u2u32(b, value)' in store
    assert 'nir_intrinsic_set_src_type(in,' in store and '| 32));' in store
    prepare = function(text, 'prepare_for_gallium')
    assert 'nir_shader_intrinsics_pass(nir, widen_image_store, nir_metadata_control_flow, &stores);' in prepare
    assert prepare.index('widen_image_store') < prepare.index('nir_shader_gather_info')
    assert text.index('\nwiden_image_store(') < text.index('\nprepare_for_gallium(')
    assert len(re.findall(r'\tprepare_for_gallium\((?:vs|fs|nir)\);', text)) == 3
    # the lines say counts and function names, nothing of what a function draws
    assert 'varyings narrower than 32 bits made 32-bit in both stages' in text
    assert 'writes of a texture narrower than 32 bits made 32-bit' in text
    # the host tests run this
    assert 'python3 tests/test_narrow_varyings.py' in (ROOT / 'scripts/ci/host-tests.sh').read_text(encoding='utf-8')


if __name__ == '__main__':
    test_model()
    test_metal_layer()
    print('narrow varyings: what four halves read as floats draw, every narrow varying and texture write made '
          '32-bit: PASS')
