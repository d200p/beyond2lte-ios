#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""scripts/fix-coreimage.py: which context a program gets, before and after, instruction by instruction; a made-up cache changed; places that
must be left alone; and variants broken on purpose."""
import importlib.util
import pathlib
import struct
import tempfile

ROOT = pathlib.Path(__file__).resolve().parents[1]
SCRIPT = (ROOT / 'scripts/fix-coreimage.py').read_text(encoding='utf-8')
NAME, START, IMAGE = 'dyld_shared_cache_arm64e', 0x180000000, '/System/Library/Frameworks/CoreImage.framework/CoreImage'
NOP, RET, GPU, CPU = 0xD503201F, 0xD65F03C0, 0xD2800020, 0xD2800040     # ... mov x0, #1; mov x0, #2


def load(text, folder):
    path = pathlib.Path(folder, 'fix-coreimage.py')
    path.write_text(text, encoding='utf-8')
    pathlib.Path(folder, 'fix-jcvt.py').write_text((ROOT / 'scripts/fix-jcvt.py').read_text(encoding='utf-8'), encoding='utf-8')
    spec = importlib.util.spec_from_file_location('coreimage', path)
    m = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(m)
    return m


def choice(far=20, near=18):
    """The place in -[CIContext initWithOptions:]: x9 = is this a widget, w8 = the option; the GPU's way next, the processor's at `far`."""
    code = [0x37000009 | far << 5, 0x7100091F, 0x54000000 | near << 5, GPU, RET]
    return code + [NOP] * (20 - len(code)) + [CPU, RET]


def run(code, widget, option):
    at = 0
    while True:
        w, step = code[at], 1
        if w & 0xFFF8001F == 0x37000009:
            step = (w >> 5 & 0x3FFF) if widget & 1 else 1
        elif w == 0x7100091F:
            equal = option == 2
        elif w & 0xFF00001F == 0x54000000:
            step = (w >> 5 & 0x7FFFF) if equal else 1
        elif w & 0xFC000000 == 0x14000000:
            step = w & 0x3FFFFFF
        elif w in (GPU, CPU):
            assert code[at + 1] == RET
            return 'processor' if w == CPU else 'GPU'
        else:
            raise AssertionError(f'unexpected instruction {w:#010x}')
        at += step


def cache(folder, code, image=IMAGE, prot=5):
    """A cache of one file with one image, at the place its tables say."""
    text = struct.pack(f'<{len(code)}I', *code)
    head = bytearray(0x8000)
    head[:8] = b'dyld_v1 '
    struct.pack_into('<II', head, 0x10, 0x200, 1)
    struct.pack_into('<QQQII', head, 0x200, START, 0x10000, 0, prot, prot)
    struct.pack_into('<II', head, 0x1C0, 0x300, 1)
    struct.pack_into('<QQQII', head, 0x300, START + 0x8000, 0, 0, 0x400, 0)
    head[0x400:0x400 + len(image)] = image.encode()
    body = bytearray(0x8000)
    struct.pack_into('<8I', body, 0, 0xFEEDFACF, 0x0100000C, 2, 6, 1, 152, 0, 0)
    struct.pack_into('<II16sQQQQIIII', body, 32, 0x19, 152, b'__TEXT', START + 0x8000, 0x8000, 0, 0x8000, 5, 5, 1, 0)
    struct.pack_into('<16s16sQQ', body, 104, b'__text', b'__TEXT', START + 0x9000, len(text))
    body[0x1000:0x1000 + len(text)] = text
    path = pathlib.Path(folder, NAME)
    path.write_bytes(bytes(head) + bytes(body))
    return path


def refused(call):
    try:
        call()
    except (SystemExit, KeyError):
        return True
    return False


def check(text):
    with tempfile.TemporaryDirectory() as folder:
        m = load(text, folder)
        before, lead = choice(), 0x3F8
        filler = [NOP] * lead
        path = cache(folder, filler + before + [NOP] * 9)
        pages, said = m.plan(folder)
        assert said == {'CoreImage': hex(START + 0x9000 + 4 * lead)}
        assert [(n, off, len(w)) for n, off, w in pages] == [(NAME, 0x9000, 1)]
        data = bytearray(path.read_bytes())
        for _, off, words in pages:
            for at, old, new in words:
                assert struct.unpack_from('<I', data, off + at)[0] == old and at % 4 == 0 and at < m.PAGE
                struct.pack_into('<I', data, off + at, new)
        after = list(struct.unpack_from(f'<{len(before)}I', data, 0x9000 + 4 * lead))
        for widget in (0, 1):
            for option in (0, 1, 2, 3):
                assert run(before, widget, option) == ('processor' if widget or option == 2 else 'GPU')
                assert run(after, widget, option) == 'processor'
        # changed already, twice there, not there, not code: nothing is said to be changed
        for code, prot in ((after, 5), (before + before, 5), (filler, 5), (before, 1)):
            cache(folder, filler[:7] + code + [NOP] * 5, prot=prot)
            assert refused(lambda: m.plan(folder)), (len(code), prot)
        # the same three instructions that go to two different places, and one that goes back: another function's
        for far, near in ((20, 17), (20, 20), (0x3FF0, 0x3FEE)):
            cache(folder, filler[:7] + choice(far, near))
            assert refused(lambda: m.plan(folder)), (far, near)
        for first in (0x36000289, 0x37080289, 0x37000288):              # tbz; another bit; another register: they ask something else
            cache(folder, filler[:7] + [first] + choice()[1:])
            assert refused(lambda: m.plan(folder)), hex(first)
        cache(folder, [0x7100091F] + [NOP] * 4 + [0x7100091F])          # the comparison alone, first and last word of the code
        assert refused(lambda: m.plan(folder))


def main():
    check(SCRIPT)
    broken = (('0x14000000 | far', '0x14000000 | near'), ('at - 4, first', 'at, first'), ('if far == near + 2 and', 'if'),
              (' and far < 0x2000', ''), ('if len(found) != 1:', 'if not found:'), ('if not prot & 4:', 'if False:'),
              ('first & 0xFFF8001F != IS_WIDGET or ', ''), ('off // PAGE * PAGE', 'off'), ("== ('__TEXT', '__text')", "== ('__TEXT', '__stubs')"))
    for old, new in broken:
        assert SCRIPT.count(old) == 1, old
        try:
            check(SCRIPT.replace(old, new))
        except (AssertionError, SystemExit, struct.error, IndexError):
            continue
        raise SystemExit(f'not noticed: {old} -> {new}')
    print(f'CoreImage draws with the processor when nobody says with what: ok, {len(broken)} broken variants noticed')


if __name__ == '__main__':
    main()
