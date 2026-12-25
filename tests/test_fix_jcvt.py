#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""FJCVTZS made of ARMv8.0 (scripts/fix-jcvt.py): the words against the assembler, what they do against the definition on
60 000 numbers, a made-up cache changed, and variants broken on purpose.  On an ARM Mac also against the real instruction."""
import importlib.util
import math
import os
import pathlib
import platform
import random
import struct
import subprocess
import tempfile

ROOT = pathlib.Path(__file__).resolve().parent.parent


def load(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    m = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(m)
    return m


fix = load('fix_jcvt', ROOT / 'scripts/fix-jcvt.py')
expected = load('fjcvtzs_test', ROOT / 'tests/test_fjcvtzs.py').expected
M64 = (1 << 64) - 1
AT, BACK = 0x100000, 0x40004
TEXT = '''sub sp, sp, #144
str q{t}, [sp]
fcvtzs x{d}, d{n}
cmp x{d}, #1
ccmn x{d}, #1, #1, vc
b.vs 9f
mov w{d}, w{d}
scvtf d{t}, w{d}
fcmp d{t}, d{n}
ccmn wzr, wzr, #0, eq
ldr q{t}, [sp]
add sp, sp, #144
cbz w{d}, 8f
b {back}
8: fmov x{d}, d{n}
cmp x{d}, #0
mov w{d}, #0
ccmn wzr, wzr, #0, eq
b {back}
9: ldr q{t}, [sp]
add sp, sp, #144
{js}
b {back}
'''


def number(bits):
    return struct.unpack('<d', struct.pack('<Q', bits))[0]


class Trap(Exception):
    pass


def run(words, rd, rn, bits, stats):
    """The few instructions the stub is made of, on a made-up core.  (x, v, flags, where it went on)"""
    x = [0x1111111111111111 * (i % 15 + 1) & M64 for i in range(31)]
    v = [(i + 1) << 64 | 0x7FF8000000000000 | i for i in range(32)]
    v[rn] = v[rn] >> 64 << 64 | bits
    x0, v0, sp, sp0, mem, f, pc = list(x), list(v), 0x8000, 0x8000, {}, [1, 0, 1, 1], AT
    while AT <= pc < AT + 4 * len(words):
        w = words[(pc - AT) // 4]
        d, n = w & 31, w >> 5 & 31
        stats[0] += 1
        step = 4
        if w & 0xFFC003FF in (0xD10003FF, 0x910003FF):
            sp += (w >> 10 & 0xFFF) * (-1 if w >> 30 & 1 else 1)
        elif w & 0xFFFFFFE0 == 0x3D8003E0:
            assert sp + 16 <= sp0 - 128 and sp % 16 == 0, 'the 128 bytes under the stack pointer are the function\'s'
            mem[sp] = v[d]
        elif w & 0xFFFFFFE0 == 0x3DC003E0:
            v[d] = mem[sp]
        elif w & 0xFFFFFC00 == 0x9E780000:
            a = number(v[n] & M64)
            i = 0 if math.isnan(a) else (1 << 63) - 1 if a >= 2.0 ** 63 else -(1 << 63) if a < -2.0 ** 63 else math.trunc(a)
            x[d] = i & M64
        elif w & 0xFFC0001F == 0xF100001F:
            k = w >> 10 & 0xFFF
            a = x[n] - (x[n] >> 63 << 64)
            r = a - k
            f = [r >> 63 & 1, int(r & M64 == 0), int(x[n] >= k), int(not -(1 << 63) <= r < 1 << 63)]
        elif w & 0xFFE00C10 == 0xBA400800:
            assert w >> 12 & 15 == 7
            if f[3] == 0:
                k = w >> 16 & 31
                a = x[n] - (x[n] >> 63 << 64)
                r = a + k
                f = [r >> 63 & 1, int(r & M64 == 0), int(x[n] + k > M64), int(not -(1 << 63) <= r < 1 << 63)]
            else:
                f = [w >> 3 & 1, w >> 2 & 1, w >> 1 & 1, w & 1]
        elif w & 0xFFFF0FF0 == 0x3A5F03E0:
            f = [0, 1, 0, 0] if (f[1] == 1) == (w >> 12 & 15 == 0) else [w >> 3 & 1, w >> 2 & 1, w >> 1 & 1, w & 1]
        elif w & 0xFF00001F == 0x54000006:
            step = (w >> 5 & 0x7FFFF) * 4 if f[3] else 4
        elif w & 0xFFE0FFE0 == 0x2A0003E0:
            x[d] = x[w >> 16 & 31] & 0xFFFFFFFF
        elif w & 0xFFFFFC00 == 0x1E620000:
            i = x[n] & 0xFFFFFFFF
            v[d] = struct.unpack('<Q', struct.pack('<d', float(i - (i >> 31 << 32))))[0]
        elif w & 0xFFE0FC1F == 0x1E602000:
            a, b = number(v[n] & M64), number(v[w >> 16 & 31] & M64)
            f = [0, 0, 1, 1] if math.isnan(a) or math.isnan(b) else [0, 1, 1, 0] if a == b else [1, 0, 0, 0] if a < b else [0, 0, 1, 0]
        elif w & 0xFF000000 == 0x34000000:
            step = (w >> 5 & 0x7FFFF) * 4 if x[d] & 0xFFFFFFFF == 0 else 4
        elif w & 0xFFFFFC00 == 0x9E660000:
            x[d] = v[n] & M64
        elif w & 0xFFFFFFE0 == 0x52800000:
            x[d] = 0
        elif w & fix.MASK == fix.FJCVTZS:
            stats[1] += 1
            x[d], z = expected(v[n] & M64)
            f = [0, z, 0, 0]
        elif w & 0xFC000000 == 0x14000000:
            step = ((w & 0x3FFFFFF) - (w >> 25 & 1) * (1 << 26)) * 4
        else:
            raise Trap(hex(w))
        pc += step
    assert sp == sp0 and v == v0, 'the stack pointer or a register of numbers is not as it was'
    assert all(a == b for i, (a, b) in enumerate(zip(x, x0)) if i != rd), 'another register changed'
    return x[rd], f, pc


def numbers():
    rng = random.Random(0x9820)
    some = [struct.unpack('<Q', struct.pack('<d', s * (a + b)))[0] for s in (1, -1) for b in (0.0, 0.5, 1.0, -1.0) for a in
            (0.0, 1.0, 2.0 ** 31, 2.0 ** 32, 2.0 ** 52, 2.0 ** 53, 2.0 ** 62, 2.0 ** 63, 2.0 ** 64, 2.0 ** 84, 1e300, 5e-324, 4e9)]
    some += [struct.unpack('<Q', struct.pack('<d', a))[0] for a in (float('inf'), -float('inf'), float('nan'), -0.0,
             math.nextafter(2.0 ** 63, 0), math.nextafter(-2.0 ** 63, 0), math.nextafter(2.0 ** 31, 0), math.nextafter(1.0, 0))]
    some += [rng.getrandbits(64) for _ in range(15000)]
    some += [rng.getrandbits(1) << 63 | rng.randrange(1000, 1100) << 52 | rng.getrandbits(52) for _ in range(30000)]
    some += [struct.unpack('<Q', struct.pack('<d', float(rng.randrange(-1 << 33, 1 << 33))))[0] for _ in range(15000)]
    return some


def right(words, rd, rn, cases, stats):
    for bits in cases:
        value, z = expected(bits)
        try:
            got = run(words, rd, rn, bits, stats)
        except (AssertionError, Trap, KeyError, IndexError):
            return False
        if got != (value, [0, z, 0, 0], BACK):
            return False
    return True


def assembled(work, text):
    (work / 's.s').write_text('.text\n.p2align 2\n' + text)
    r = subprocess.run([os.environ.get('CLANG_ARM', 'clang'), '-target', 'arm64-apple-macos12', '-c', '-o', str(work / 's.o'), str(work / 's.s')],
                       capture_output=True, text=True)
    assert r.returncode == 0, r.stderr[-800:]
    return (work / 's.o').read_bytes()


def made_up_cache(folder):
    """One file with an image of two sections, code with four places (one of them for its flags only), then room."""
    text, base = [0xD503201F] * 4096, 0x180000000
    code = 0x4000
    for k, w in ((10, 0x1E7E0128), (11, 0x1E7E03E0), (4000, 0x1E7E0017), (12, 0x1E7E001F)):
        text[k] = w
    image, size = bytearray(0x4000), 0x40000
    head = struct.pack('<IIIIIIII', 0xFEEDFACF, 0x100000C, 2, 6, 1, 72 + 160, 0, 0)
    head += struct.pack('<II16sQQQQIIII', 0x19, 72 + 160, b'__TEXT', base, size, 0, size, 5, 5, 2, 0)
    head += struct.pack('<16s16sQQIIIIIIII', b'__text', b'__TEXT', base + code, 4 * len(text), 0, 0, 0, 0, 0, 0, 0, 0)
    head += struct.pack('<16s16sQQIIIIIIII', b'__const', b'__TEXT', base + 0x20000, 0x100, 0, 0, 0, 0, 0, 0, 0, 0)
    image[0x1000:0x1000 + len(head)] = head
    image[:7] = b'dyld_v1'
    struct.pack_into('<II', image, 0x10, 0x200, 1)
    struct.pack_into('<QQQII', image, 0x200, base, size, 0, 5, 5)
    struct.pack_into('<II', image, 0x1C0, 0x300, 1)
    struct.pack_into('<QQQII', image, 0x300, base + 0x1000, 0, 0, 0x400, 0)
    image[0x400:0x420] = b'/System/x/JavaScriptCore\0'.ljust(32, b'\0')
    data = image + struct.pack(f'<{len(text)}I', *text)
    data = data.ljust(0x20000, b'\0') + b'\x11' * 0x100
    (folder / fix.NAME).write_bytes(data.ljust(size, b'\0'))
    return base, code


def main():
    cases, stats = numbers(), [0, 0]
    pairs = [(8, 9), (0, 0), (30, 31), (29, 30), (23, 1), (17, 31)]
    with tempfile.TemporaryDirectory() as work:
        work = pathlib.Path(work)
        for rd, rn in pairs:                            # the words are the instructions meant
            text = TEXT.format(d=rd, n=rn, t=30 if rn == 31 else 31, back='.', js=f'.long {fix.FJCVTZS | rn << 5 | rd:#x}')
            words = fix.stub(rd, rn, AT, BACK)
            mine = [w if w >> 26 != 5 else 0x14000000 for w in words]
            assert struct.pack(f'<{len(mine)}I', *mine) in assembled(work, text), (rd, rn)
        for i, (rd, rn) in enumerate(pairs):
            assert right(fix.stub(rd, rn, AT, BACK), rd, rn, cases[i % 7::1 if i == 0 else 7], stats), (rd, rn)
        assert 0 < stats[1] < stats[0] / 50, stats       # the kernel only for what does not fit in 64 bits
        words, caught = fix.stub(8, 9, AT, BACK), 0
        for k in range(len(words)):                     # any one of them left out is noticed
            broken = list(words)
            broken[k] = 0xD503201F if k else 0xD10203FF | 0x10 << 10 & 0
            caught += not right(broken, 8, 9, cases[::9], [0, 0])
        assert caught == len(words), caught
        folder = work / 'cache'
        folder.mkdir()
        base, code = made_up_cache(folder)
        pages, said = fix.plan(str(folder))
        assert said['places'] == {'JavaScriptCore': 3} and said['left to the kernel'] == 1, said
        data = bytearray((folder / fix.NAME).read_bytes())
        was = bytes(data)
        for name, off, words in pages:
            assert name == fix.NAME and off % 4096 == 0
            for at, old, new in words:
                assert struct.unpack_from('<I', data, off + at)[0] == old
                struct.pack_into('<I', data, off + at, new)
        assert data[0x20000:0x20100] == b'\x11' * 0x100 and data[:code] == was[:code]
        for k in (10, 11, 4000):
            w = struct.unpack_from('<I', data, code + 4 * k)[0]
            to = code + 4 * k + ((w & 0x3FFFFFF) - (w >> 25 & 1) * (1 << 26)) * 4
            assert w >> 26 == 5 and (code + 4 * 4096 <= to < 0x20000 or to >= 0x20100)
            old = struct.unpack_from('<I', was, code + 4 * k)[0]
            assert struct.unpack_from('<23I', data, to) == tuple(fix.stub(old & 31, old >> 5 & 31, to, code + 4 * k + 4))
        assert struct.unpack_from('<I', data, code + 48)[0] == 0x1E7E001F
        changed = sum(data[i:i + 4] != was[i:i + 4] for i in range(0, len(data), 4))
        assert changed == 3 * 24, changed
        real = ''
        if platform.system() == 'Darwin' and platform.machine() == 'arm64':
            body = TEXT.format(d=0, n=0, t=31, back='7f', js='.long 0x1e7e0000') + '7: mrs x1, nzcv\norr x0, x0, x1\nret\n'
            (work / 'n.s').write_text('.globl _mine\n.p2align 2\n_mine:\n' + body +
                                      '.globl _real\n.p2align 2\n_real:\n.long 0x1e7e0000\nmrs x1, nzcv\norr x0, x0, x1, lsl #1\nret\n')
            (work / 'n.s').write_text((work / 'n.s').read_text().replace('orr x0, x0, x1\n', 'orr x0, x0, x1, lsl #1\n'))
            (work / 'n.c').write_text('#include <stdio.h>\n#include <string.h>\n#include <stdint.h>\nuint64_t mine(double), real(double);\n'
                                      'int main(void){uint64_t b;while(fread(&b,8,1,stdin)==1){double d;memcpy(&d,&b,8);'
                                      'if(mine(d)!=real(d)){printf("%llx\\n",(unsigned long long)b);return 1;}}return 0;}\n')
            subprocess.run(['clang', '-arch', 'arm64', '-march=armv8.3-a', '-o', str(work / 'n'), str(work / 'n.c'), str(work / 'n.s')],
                           check=True)
            r = subprocess.run([str(work / 'n')], input=struct.pack(f'<{len(cases)}Q', *cases), capture_output=True)
            assert r.returncode == 0, r.stdout
            real = ', and the same as this Mac\'s own instruction'
    print(f'FJCVTZS of ARMv8.0: {len(cases)} numbers right, {stats[0] / (stats[0] and sum(1 for _ in cases)):.0f} steps, '
          f'{caught} variants broken on purpose caught{real}: PASS')


if __name__ == '__main__':
    main()
