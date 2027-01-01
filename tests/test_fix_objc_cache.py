#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""scripts/fix-objc-cache.py: a method looked up before and after, instruction by instruction, while another processor is half way through writing the
pair; a made-up cache with two copies changed; places that must be left alone; and variants broken on purpose."""
import importlib.util
import pathlib
import struct
import tempfile

ROOT = pathlib.Path(__file__).resolve().parents[1]
SCRIPT = (ROOT / 'scripts/fix-objc-cache.py').read_text(encoding='utf-8')
NAME, START = 'dyld_shared_cache_arm64e', 0x180000000
LDP, CMP, NE, EOR1, EOR2 = 0xA8FF25B1, 0xEB01013F, 0x54000001, 0xCA01014A, 0xCA10014A
BR, BACK, NOP, RET = 0xD61F0220, 0xD65F03C0, 0xD503201F, 0xD65F03C0     # br x17; ret: the address is in x17, as objc_msgLookup gives it
CMP_FIRST, HS, LAST, STOP, CMP_ZERO, CCMP, HI = 0xEB0A01BF, 0x54000002, 0x8B0B114D, 0x8B0C114C, 0xF100013F, 0xFA4C11A0, 0x54000008
SLOW = 24


def jump(base, step, bits=19):
    return base | (step & (1 << bits) - 1) << 5


def look(end=BR, slow=SLOW, miss=0xB4000009):
    """The search of a method in the table, as the runtime has it: back from its place to the first, then from the last down to its place."""
    code = [LDP, CMP, jump(NE, 4), EOR1, EOR2, end, jump(miss, slow - 6), CMP_FIRST, jump(HS, -8), LAST, STOP,
            LDP, CMP, jump(0x54000000, -10), CMP_ZERO, CCMP, jump(HI, -5), 0x14000000 | slow - 17]
    return code + [NOP] * (SLOW - len(code)) + [NOP, RET]


def asks_itself():
    """cache_getImp: the address is the answer, and zero is "not here" already."""
    return [LDP, CMP, jump(NE, 6), 0xAA1103E0, jump(0xB4000000, 3), EOR1, EOR2, RET, jump(0xB4000009, 4), NOP, NOP, NOP, RET]


def run(code, name, seen, mask=3):
    """Where the search ends: an address, or 'slow'. seen(i, pair) is what this processor reads of pair i."""
    at, x, steps = 0, {13: (name ^ name >> 7) & mask, 12: (name ^ name >> 7) & mask, 11: mask, 10: 0, 9: 0, 17: 0}, 0
    eq = hs = hi = False
    while True:
        steps += 1
        assert steps < 200, 'it never ends'
        w, step = code[at], 1
        to = lambda: (w >> 5 & 0x7FFFF) - ((w >> 5 & 0x40000) << 1)
        if at >= SLOW:
            return 'slow'
        if w == LDP:
            (x[17], x[9]), x[13] = seen(x[13]), x[13] - 1
        elif w == CMP:
            eq = x[9] == name
        elif w == CMP_FIRST:
            hs = x[13] >= x[10]
        elif w == CMP_ZERO:
            eq = x[9] == 0
        elif w == CCMP:
            hi = False if eq else x[13] > x[12]
        elif w == LAST:
            x[13] = x[11]
        elif w == STOP or w in (EOR1, EOR2, NOP):
            pass
        elif w in (BR, BACK):
            return x[17]
        elif w & 0xFC000000 == 0x14000000:
            step = w & 0x3FFFFFF
        elif w & 0xFF00001F in (0x54000000, NE, HS, HI):
            step = to() if {0x54000000: eq, NE: not eq, HS: hs, HI: hi}[w & 0xFF00001F] else 1
        elif w & 0xFF000000 == 0xB4000000:
            step = to() if x[w & 31] == 0 else 1
        else:
            raise AssertionError(f'unexpected instruction {w:#010x}')
        at += step


def tables(name):
    """Tables of four places with the method in each place it can have, alone and behind others; and the one without it."""
    begin = (name ^ name >> 7) & 3
    others = [(0x7000 + 16 * i, 0x900 + i) for i in range(4)]
    for behind in range(3):                     # one place is always empty
        table = [(0, 0)] * 4
        for k in range(behind):
            table[(begin - k) % 4] = others[k]
        yield table, None
        table = list(table)
        table[(begin - behind) % 4] = (0x5550, name)
        yield table, (begin - behind) % 4


def cache(folder, codes, prot=5, names=('/usr/lib/objc/libobjcMsgSend.dylib', '/usr/lib/objc/libobjcMsgSend1.dylib'), section=b'__text'):
    """A cache of one file with an image for each code, 0x4000 apart."""
    size = 0x8000 + 0x4000 * len(codes)
    data = bytearray(size)
    data[:8] = b'dyld_v1 '
    struct.pack_into('<II', data, 0x10, 0x200, 1)
    struct.pack_into('<QQQII', data, 0x200, START, size, 0, prot, prot)
    struct.pack_into('<II', data, 0x1C0, 0x300, len(codes))
    for k, code in enumerate(codes):
        at, text = 0x8000 + 0x4000 * k, struct.pack(f'<{len(code)}I', *code)
        struct.pack_into('<QQQII', data, 0x300 + 32 * k, START + at, 0, 0, 0x400 + 64 * k, 0)
        data[0x400 + 64 * k:0x400 + 64 * k + len(names[k])] = names[k].encode()
        struct.pack_into('<8I', data, at, 0xFEEDFACF, 0x0100000C, 2, 6, 1, 152, 0, 0)
        struct.pack_into('<II16sQQQQIIII', data, at + 32, 0x19, 152, b'__TEXT', START + at, 0x4000, 0, 0x4000, 5, 5, 1, 0)
        struct.pack_into('<16s16sQQ', data, at + 104, section, b'__TEXT', START + at + 0x800, len(text))
        data[at + 0x800:at + 0x800 + len(text)] = text
    path = pathlib.Path(folder, NAME)
    path.write_bytes(data)
    return path


def refused(call):
    try:
        call()
    except (SystemExit, KeyError):
        return True
    return False


def load(text, folder):
    path = pathlib.Path(folder, 'fix-objc-cache.py')
    path.write_text(text, encoding='utf-8')
    pathlib.Path(folder, 'fix-jcvt.py').write_text((ROOT / 'scripts/fix-jcvt.py').read_text(encoding='utf-8'), encoding='utf-8')
    spec = importlib.util.spec_from_file_location('objc_cache', path)
    m = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(m)
    return m


def check(text):
    with tempfile.TemporaryDirectory() as folder:
        m = load(text, folder)
        whole = look() + look(BACK) + look() + look(BACK)
        lead = [NOP] * 500                      # the copy goes on into a second page
        copy = lead + whole + asks_itself()
        path = cache(folder, [copy, copy])
        pages, said = m.plan(folder)
        assert said == {'copies of objc_msgSend': 2} and sum(len(w) for _, _, w in pages) == 8
        assert all(n == NAME and off % m.PAGE == 0 for n, off, _ in pages) and len({off for _, off, _ in pages}) == len(pages)
        data = bytearray(path.read_bytes())
        for _, off, words in pages:
            for at, old, new in words:
                assert struct.unpack_from('<I', data, off + at)[0] == old == EOR1 and at % 4 == 0 and at < m.PAGE
                struct.pack_into('<I', data, off + at, new)
        for k in range(2):
            after = list(struct.unpack_from(f'<{len(copy)}I', data, 0x8000 + 0x4000 * k + 0x800))[len(lead):]
            assert after[len(whole):] == asks_itself()
            size, crashed = len(look()), 0
            for n in range(4):
                was, now = whole[n * size:(n + 1) * size], after[n * size:(n + 1) * size]
                assert [i for i in range(size) if was[i] != now[i]] == [3]
                for name in range(0x200, 0x240):
                    for table, place in tables(name):
                        whole_pair = lambda i: table[i]
                        assert run(was, name, whole_pair) == run(now, name, whole_pair) == (0x5550 if place is not None else 'slow')
                        for half in ((0, name), (0x5550, 0)) if place is not None else ():
                            part = lambda i: half if i == place else table[i]
                            crashed += run(was, name, part) == 0
                            assert run(now, name, part) == 'slow', (half, name)
            assert crashed                      # and before, it did jump to zero
        # changed already; three, five; a copy of another shape; not code; no copy at all: nothing is said to be changed
        path.write_bytes(data)
        assert refused(lambda: m.plan(folder))
        for codes, prot in (([whole[:3 * len(look())]], 5), ([whole + look()], 5), ([copy, lead], 5), ([copy], 1)):
            cache(folder, codes, prot=prot)
            assert refused(lambda: m.plan(folder)), (len(codes), prot)
        cache(folder, [copy], names=('/usr/lib/libobjc.A.dylib',))
        assert refused(lambda: m.plan(folder))
        # the slow way is the one of a name that is not there; something else there, or a way out of the code, is another function's
        for odd in (look(miss=0xB5000009), look(miss=0xB4000008), look()[:6], [jump(0xB4000009, 4), LDP, CMP, jump(NE, -3), EOR1, EOR2, BR], [LDP, CMP, jump(NE, 90), EOR1, EOR2, BR]):
            assert m.places(odd) == [], odd
        assert m.places(look()) == [(3, EOR1, jump(0xB4000011, SLOW - 3))]


def main():
    check(SCRIPT)
    broken = (('0xB4000011  ', '0xB4000010  '), ('slow - (i + 3)', 'slow - i'), ('(i + 3, words[i + 3]', '(i + 4, words[i + 4]'), (' or list(words[i + 3:i + 5]) != KEY', ''),
              (' or words[past] & 0xFF00001F != MISS', ''), ('if not i + 5 < past < len(words)', 'if not past < len(words)'), ('if len(found) != 4:', 'if len(found) < 4:'),
              ('if len(found) != 4:', 'if not found:'), ('if not prot & 4:', 'if False:'), ('if not copies:', 'if False:'), ('off // PAGE * PAGE', 'off'))
    for old, new in broken:
        assert SCRIPT.count(old) == 1, old
        try:
            check(SCRIPT.replace(old, new))
        except (AssertionError, SystemExit, struct.error, LookupError):
            continue
        raise SystemExit(f'not noticed: {old} -> {new}')
    print(f'a method half written is looked up the slow way: ok, {len(broken)} broken variants noticed')


if __name__ == '__main__':
    main()
