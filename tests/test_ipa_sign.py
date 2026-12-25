#!/usr/bin/env python3
"""The installer of .ipa files (userspace/ipa27/ipa_macho.h): what a program is, and the signature it is given.

Programs made here byte by byte -- without a signature, with one, fat, encrypted, 32-bit, a Mac's, broken ones -- go through the
installer's own code; the result is taken apart again in Python and every hash made anew. On a Mac codesign has the last word.
"""
import hashlib
import shutil
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
DRIVER = r'''
#include <stdio.h>
#include "ipa_macho.h"
/* SHA-256, plain, for the test alone */
static uint32_t r(uint32_t x, int n) { return x >> n | x << (32 - n); }
void ipa_sha256(const void *data, size_t length, uint8_t out[32]) {
 static const uint32_t k[64] = { @K@ };
 uint32_t h[8] = { 0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19 };
 const uint8_t *d = data; const size_t blocks = (length + 8) / 64 + 1;
 for (size_t b = 0; b < blocks; b++) {
  uint8_t m[64]; uint32_t w[64], v[8];
  for (size_t i = 0; i < 64; i++) { const size_t at = b * 64 + i; m[i] = at < length ? d[at] : at == length ? 0x80 : 0; }
  if (b == blocks - 1) for (int i = 0; i < 8; i++) m[56 + i] = (uint8_t)((uint64_t)length * 8 >> (56 - 8 * i));
  for (int i = 0; i < 16; i++) w[i] = ipa_be32(m + 4 * i);
  for (int i = 16; i < 64; i++) w[i] = w[i - 16] + (r(w[i - 15], 7) ^ r(w[i - 15], 18) ^ w[i - 15] >> 3) + w[i - 7] + (r(w[i - 2], 17) ^ r(w[i - 2], 19) ^ w[i - 2] >> 10);
  memcpy(v, h, sizeof v);
  for (int i = 0; i < 64; i++) {
   const uint32_t a = v[7] + (r(v[4], 6) ^ r(v[4], 11) ^ r(v[4], 25)) + ((v[4] & v[5]) ^ (~v[4] & v[6])) + k[i] + w[i];
   const uint32_t e = (r(v[0], 2) ^ r(v[0], 13) ^ r(v[0], 22)) + ((v[0] & v[1]) ^ (v[0] & v[2]) ^ (v[1] & v[2]));
   v[7] = v[6]; v[6] = v[5]; v[5] = v[4]; v[4] = v[3] + a; v[3] = v[2]; v[2] = v[1]; v[1] = v[0]; v[0] = a + e;
  }
  for (int i = 0; i < 8; i++) h[i] += v[i];
 }
 for (int i = 0; i < 8; i++) ipa_be_put32(out + 4 * i, h[i]);
}
void *ipa_room(size_t size) { return calloc(1, size); }
@DATA@
int main(void) {
 for (unsigned i = 0; i < sizeof cases / sizeof cases[0]; i++) {
  struct ipa_program p; size_t size = 0; enum ipa_verdict v = ipa_look(cases[i].at, cases[i].size, &p); uint8_t *out = NULL;
  printf("case %u verdict %d store %d", i, (int)v, v == IPA_OK && ipa_store_signed(&p));
  if (v == IPA_OK) {
   struct ipa_facts f = { .identifier = "org.example.app", .info = "<plist/>", .info_size = 8, .resources = "resources", .resources_size = 9 };
   if (cases[i].entitled) { f.entitlements = "<dict/>"; f.entitlements_size = 7; f.der = "\x70\x03\x02\x01\x01"; f.der_size = 5; }
   out = ipa_sign(&p, &f, &size, &v); printf(" signed %d ", (int)v);
   for (size_t b = 0; b < size; b++) printf("%02x", out[b]);
   /* signed again it is what it was */
   struct ipa_program again; size_t other = 0; enum ipa_verdict w;
   if (out != NULL) { uint8_t *twice; if (ipa_look(out, size, &again) != IPA_OK) return 2; twice = ipa_sign(&again, &f, &other, &w);
    if (twice == NULL || other != size || memcmp(twice, out, size) != 0) return 3; free(twice); }
  }
  printf(" end %d\n", (int)v); free(out);          /* (not a bare new line: it would go another way than the rest here) */
 }
 return 0;
}
'''


def segment(name, at, size, file_at, file_size, sections=()):
    body = struct.pack('<16sQQQQIIII', name, at, size, file_at, file_size, 5, 5, len(sections), 0)
    for section, address, length, offset in sections:
        body += struct.pack('<16s16sQQIIIIIIII', section, name, address, length, offset, 2, 0, 0, 0, 0, 0, 0)
    return struct.pack('<II', 0x19, 8 + len(body)) + body


def program(signature=b'', cryptid=0, platform=2, room=64, kind=2, sub=0, size=0x9000, linkedit=0x130, cpu=0x0100000c):
    """a program of two segments; __LINKEDIT's last bytes are its signature's"""
    extra = struct.pack('<IIIIII', 0x32, 24, platform, 0x000f0000, 0x00110000, 0)
    extra += struct.pack('<IIIIII', 0x2c, 24, 0x4000, 0x1000, cryptid, 0)
    count = 4 + bool(signature)
    first = 32 + len(segment(b'__TEXT', 0, 0, 0, 0, [(b'__text', 0, 1, 1)])) + len(segment(b'__LINKEDIT', 0, 0, 0, 0)) + len(extra) + 16 * bool(signature) + room
    end = size + linkedit
    commands = segment(b'__TEXT', 1 << 32, size, 0, size, [(b'__text', (1 << 32) + first, 64, first)])
    commands += segment(b'__LINKEDIT', (1 << 32) + size, 0x4000, size, linkedit + len(signature)) + extra
    if signature:
        commands += struct.pack('<IIII', 0x1d, 16, end, len(signature))
    data = bytearray(struct.pack('<IIIIIIII', 0xfeedfacf, cpu, sub, kind, count, len(commands), 0x85, 0) + commands)
    data += bytes((i * 7 + i // 251) & 255 for i in range(end - len(data)))
    data[32 + len(commands):first] = bytes(first - 32 - len(commands))
    return bytes(data) + signature


def fat(*slices):
    head, body, at = struct.pack('>II', 0xcafebabe, len(slices)), b'', 0x4000
    for cpu, sub, data in slices:
        head += struct.pack('>IIIII', cpu, sub, at, len(data), 14)
        body += data + bytes(-len(data) % 0x4000)
        at += len(data) + -len(data) % 0x4000
    return head + bytes(0x4000 - len(head)) + body


def look(data, entitled, source):
    """the signature taken apart, each hash made anew"""
    count, commands = struct.unpack_from('<II', data, 16)
    at, where, linkedit = 32, None, None
    for _ in range(count):
        what, length = struct.unpack_from('<II', data, at)
        if what == 0x1d:
            where = struct.unpack_from('<II', data, at + 8)
        if what == 0x19 and data[at + 8:at + 18] == b'__LINKEDIT':
            linkedit = struct.unpack_from('<QQQQ', data, at + 24)
        at += length
    assert at == 32 + commands and where is not None
    code, size = where
    assert code + size == len(data) and code % 16 == 0
    assert linkedit[2] + linkedit[3] == len(data) and linkedit[1] >= linkedit[3] and (linkedit[1] == 0x4000 or linkedit[1] % 0x4000 == 0)
    s = data[code:]
    magic, length, blobs = struct.unpack_from('>III', s, 0)
    assert magic == 0xfade0cc0 and length <= size
    found = {}
    for i in range(blobs):
        kind, offset = struct.unpack_from('>II', s, 12 + 8 * i)
        found[kind] = s[offset:offset + struct.unpack_from('>I', s, offset + 4)[0]]
    assert sorted(found) == ([0, 2, 5, 7, 0x10000] if entitled else [0, 2, 0x10000])
    cd = found[0]
    head = struct.unpack_from('>IIIIIIIII4BI', cd, 0)
    assert head[0] == 0xfade0c02 and head[2] == 0x20400 and head[3] == 2 and head[8] == code and head[9:13] == (32, 2, 0, 12)
    hashes, name, special, pages = head[4], head[5], head[6], head[7]
    assert cd[name:cd.index(b'\0', name)] == b'org.example.app'
    slot = lambda n: cd[hashes + 32 * n:hashes + 32 * n + 32]
    sha = lambda d: hashlib.sha256(d).digest()
    assert pages == (code + 4095) // 4096 and all(slot(i) == sha(data[i * 4096:min(code, i * 4096 + 4096)]) for i in range(pages))
    assert slot(-1) == sha(b'<plist/>') and slot(-2) == sha(found[2]) and slot(-3) == sha(b'resources')
    if entitled:
        assert special == 7 and slot(-5) == sha(found[5]) and slot(-7) == sha(found[7]) and slot(-4) == slot(-6) == bytes(32)
        assert found[5][8:] == b'<dict/>' and found[7][8:] == b'\x70\x03\x02\x01\x01'
    else:
        assert special == 3
    base, limit, flags = struct.unpack_from('>QQQ', cd, 64)
    assert (base, limit) == (0, 0x9000) and flags == (1 if struct.unpack_from('<I', data, 12)[0] == 2 else 0)
    # the program itself is as it was, but for what the load commands say of the signature
    first = 32 + commands
    assert data[first:min(code, len(source))] == source[first:min(code, len(source))]


def main():
    store = b'\xfa\xde\x0c\xc0' + bytes(40) + b'\x13\x23Apple iPhone OS Application Signing' + bytes(200)
    plain, signed, old = program(), program(signature=b'S' * 512, sub=2), program(cpu=12)
    odd = program(linkedit=0x137)
    cases = [
        (plain, True, 0), (signed, True, 0), (odd, False, 0), (program(kind=6), False, 0), (program(signature=store), True, 0),
        (fat((12, 9, b'\xce\xfa\xed\xfe' + bytes(60)), (0x0100000c, 0, plain), (0x0100000c, 2, signed)), True, 0),
        (program(cryptid=1), False, 2), (program(signature=store, cryptid=1), False, 2), (b'\xce\xfa\xed\xfe' + bytes(60), False, 3),
        (fat((12, 9, b'\xce\xfa\xed\xfe' + bytes(60))), False, 3), (program(platform=1), False, 4), (program(platform=7), False, 4),
        (program(cpu=0x01000007), False, 4), (b'#!/bin/sh\n' + bytes(60), False, 1), (b'\xca\xfe\xba\xbe\0\0\0\x34' + bytes(60), False, 1),
        (plain[:200], False, 1), (plain[:0x9080], False, 1), (b'', False, 1),
    ]
    full = program(room=8)
    cases.append((full, False, 5))          # looked at, it is one; signed, it has no room
    broken = bytearray(signed)
    broken[36:40] = struct.pack('<I', 0x7ffffff0)
    cases.append((bytes(broken), False, 1))
    primes, n = [], 2
    while len(primes) < 64:
        if all(n % q for q in primes):
            primes.append(n)
        n += 1

    def cube(q):                            # the first 32 bits after the point of its cube root
        low, high = 0, 8 << 32
        while high - low > 1:
            middle = (low + high) // 2
            low, high = (middle, high) if middle ** 3 <= q << 96 else (low, middle)
        return low & 0xffffffff
    arrays = ''.join('static const uint8_t c%d[] = {%s};\n' % (i, ','.join(map(str, d or b'\0'))) for i, (d, _, _) in enumerate(cases))
    arrays += 'static const struct { const uint8_t *at; size_t size; int entitled; } cases[] = {%s};\n' % ','.join(
        '{c%d,%d,%d}' % (i, len(d), e) for i, (d, e, _) in enumerate(cases))
    with tempfile.TemporaryDirectory() as folder:
        c, exe = Path(folder) / 't.c', Path(folder) / 't'
        c.write_text(DRIVER.replace('@K@', ','.join(hex(cube(q)) for q in primes)).replace('@DATA@', arrays))
        subprocess.run(['cc', '-std=gnu11', '-O1', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function', '-I', str(ROOT / 'userspace/ipa27'),
                        str(c), '-o', str(exe)], check=True)
        ran = subprocess.run([str(exe)], stdout=subprocess.PIPE, text=True)
        lines = ran.stdout.splitlines()
        assert ran.returncode == 0, (ran.returncode, len(lines), ran.stdout[-60:])
        lines = [line.split() for line in lines if line.startswith('case ')]
        assert len(lines) == len(cases), (len(lines), [w[:8] for w in lines], ran.stdout[-80:])
        for i, ((source, entitled, verdict), words) in enumerate(zip(cases, lines)):
            assert int(words[1]) == i
            if verdict == 5:
                assert int(words[3]) == 0 and int(words[7]) == 5, (i, words[:8])
                continue
            assert int(words[3]) == verdict, (i, words[:6], verdict)
            if verdict:
                continue
            assert int(words[5]) == (1 if source[-300:].find(b'Apple iPhone OS') >= 0 else 0) and int(words[7]) == 0, (i, words[:8])
            data = bytes.fromhex(words[8])
            look(data, entitled, plain if source[:4] == b'\xca\xfe\xba\xbe' else source)
            if shutil.which('codesign') and sys.platform == 'darwin' and i in (0, 1, 2):
                (Path(folder) / 'signed').write_bytes(data)
                shown = subprocess.run(['codesign', '-dvvv', str(Path(folder) / 'signed')], capture_output=True, text=True)
                assert 'Identifier=org.example.app' in shown.stderr and 'Signature=adhoc' in shown.stderr, shown.stderr
    print('ipa: %d programs looked at, %d signed and every hash made anew: passed' % (len(cases), sum(v == 0 for _, _, v in cases)))


if __name__ == '__main__':
    main()
