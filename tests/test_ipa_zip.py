#!/usr/bin/env python3
"""The installer of .ipa files (userspace/ipa27/ipa_zip.h): archives of Python's own zipfile, and archives made to do harm.

The names, kinds, modes and bytes are compared with Python's; then every byte of a small archive is changed in turn, and its end cut
off anywhere: whatever comes of it, nothing is read outside the file (the sanitizers watch, where there are any).
"""
import io
import stat
import subprocess
import tempfile
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
DRIVER = r'''
#include <stdio.h>
#include <stdlib.h>
#include "ipa_zip.h"
/* RFC 1951, the short way, for the test alone (the phone has libz) */
struct bits { const uint8_t *in; size_t size, at; uint32_t hold; int have; bool bad; };
static uint32_t take(struct bits *b, int n) {
 while (b->have < n) { if (b->at >= b->size) { b->bad = true; return 0; } b->hold |= (uint32_t)b->in[b->at++] << b->have; b->have += 8; }
 const uint32_t v = b->hold & ((1u << n) - 1); b->hold >>= n; b->have -= n; return v;
}
struct code { uint16_t count[16], symbol[288]; };
static void make(struct code *c, const uint8_t *length, int n) {
 uint16_t from[16] = { 0 }; memset(c, 0, sizeof *c);
 for (int i = 0; i < n; i++) c->count[length[i]]++;
 for (int i = 1; i < 15; i++) from[i + 1] = (uint16_t)(from[i] + c->count[i]);
 for (int i = 0; i < n; i++) if (length[i] != 0) c->symbol[from[length[i]]++] = (uint16_t)i;
}
static int symbol(struct bits *b, const struct code *c) {
 int code = 0, first = 0, index = 0;
 for (int i = 1; i < 16; i++) { code |= (int)take(b, 1); if (b->bad) return -1; const int n = c->count[i];
  if (code - n < first) return c->symbol[index + (code - first)]; index += n; first = (first + n) << 1; code <<= 1; }
 return -1;
}
bool ipa_inflate(const uint8_t *in, size_t in_size, uint8_t *out, size_t out_size) {
 static const uint16_t base[29] = { 3,4,5,6,7,8,9,10,11,13,15,17,19,23,27,31,35,43,51,59,67,83,99,115,131,163,195,227,258 };
 static const uint8_t more[29] = { 0,0,0,0,0,0,0,0,1,1,1,1,2,2,2,2,3,3,3,3,4,4,4,4,5,5,5,5,0 }, order[19] = { 16,17,18,0,8,7,9,6,10,5,11,4,12,3,13,2,14,1,15 };
 static const uint16_t far[30] = { 1,2,3,4,5,7,9,13,17,25,33,49,65,97,129,193,257,385,513,769,1025,1537,2049,3073,4097,6145,8193,12289,16385,24577 };
 struct bits b = { .in = in, .size = in_size }; size_t n = 0; uint32_t last;
 do {
  last = take(&b, 1); const uint32_t kind = take(&b, 2); struct code l, d; uint8_t length[320] = { 0 };
  if (b.bad || kind == 3) return false;
  if (kind == 0) {
   b.hold = 0; b.have = 0; if (b.size - b.at < 4) return false;
   const size_t size = ipa_z16(in + b.at); b.at += 4; if (size > b.size - b.at || size > out_size - n) return false;
   memcpy(out + n, in + b.at, size); n += size; b.at += size; continue;
  }
  if (kind == 1) { for (int i = 0; i < 288; i++) length[i] = i < 144 ? 8 : i < 256 ? 9 : i < 280 ? 7 : 8; make(&l, length, 288); memset(length, 5, 30); make(&d, length, 30); }
  else {
   const int nl = (int)take(&b, 5) + 257, nd = (int)take(&b, 5) + 1, nc = (int)take(&b, 4) + 4; struct code c;
   if (b.bad || nl > 286 || nd > 30) return false;
   for (int i = 0; i < nc; i++) length[order[i]] = (uint8_t)take(&b, 3);
   make(&c, length, 19); memset(length, 0, sizeof length);
   for (int i = 0; i < nl + nd;) { const int s = symbol(&b, &c); if (s < 0) return false; if (s < 16) { length[i++] = (uint8_t)s; continue; }
    int times = s == 16 ? 3 + (int)take(&b, 2) : s == 17 ? 3 + (int)take(&b, 3) : 11 + (int)take(&b, 7); uint8_t v = 0;
    if (s == 16) { if (i == 0) return false; v = length[i - 1]; } if (i + times > nl + nd) return false; while (times-- > 0) length[i++] = v; }
   make(&l, length, nl); make(&d, length + nl, nd);
  }
  for (;;) {
   int s = symbol(&b, &l); if (s < 0 || s > 285) return false; if (s == 256) break;
   if (s < 256) { if (n >= out_size) return false; out[n++] = (uint8_t)s; continue; }
   s -= 257; size_t size = base[s] + take(&b, more[s]); const int f = symbol(&b, &d); if (f < 0 || f > 29) return false;
   const size_t back = far[f] + take(&b, f < 4 ? 0 : (f - 2) / 2); if (b.bad || back > n || size > out_size - n) return false;
   for (; size > 0; size--, n++) out[n] = out[n - back];
  }
 } while (!last);
 return !b.bad && n == out_size;
}
@DATA@
static int all(const uint8_t *d, size_t size, bool tell) {
 struct ipa_zip z; struct ipa_entry e; int r, n = 0;
 if (!ipa_zip_open(&z, d, size)) return -2;
 while ((r = ipa_zip_next(&z, &e)) > 0) {
  uint8_t *out = e.size < 1 << 22 ? malloc((size_t)e.size + 1) : NULL; const bool good = out != NULL && ipa_unpack(&e, out);
  if (tell) { printf("entry %d %d %d %d %d %u %u ", n, good, e.folder, e.link, ipa_name_stays(e.name, e.name_size), e.mode, good ? ipa_sum(out, (size_t)e.size) : 0);
   for (unsigned i = 0; i < e.name_size; i++) printf("%02x", e.name[i]); printf(" end %d\n", n); }
  free(out); n++;
 }
 return r < 0 ? -1 : n;
}
int main(void) {
 for (unsigned i = 0; i < sizeof cases / sizeof cases[0]; i++) printf("archive %u gives %d\n", i, all(cases[i].at, cases[i].size, i < 1));
 for (unsigned i = 0; i < sizeof cases / sizeof cases[0]; i++) printf("cut %u %d\n", i, ipa_zip_is_cut(cases[i].at, cases[i].size));
 struct ipa_zip z; struct ipa_entry e; const unsigned dotted = sizeof cases / sizeof cases[0] - 1;
 if (!ipa_zip_open(&z, cases[dotted].at, cases[dotted].size)) return 5;
 while (ipa_zip_next(&z, &e) > 0) { printf("plain "); for (unsigned i = 0; i < e.name_size; i++) printf("%02x", e.name[i]); printf(" %d %d\n", ipa_name_stays(e.name, e.name_size), e.folder); }
 /* harm: one byte at a time, and cut short; a copy of just the size, for the sanitizers to see its end */
 long whole = 0, tries = 0;
 for (size_t i = 0; i < cases[1].size; i++) for (int k = 0; k < 3; k++) {
  uint8_t *copy = malloc(cases[1].size); memcpy(copy, cases[1].at, cases[1].size); copy[i] = k == 0 ? 0xff : k == 1 ? 0 : (uint8_t)(copy[i] ^ 0x81);
  whole += all(copy, cases[1].size, false) >= 0; tries++; free(copy);
 }
 for (size_t size = 0; size < cases[1].size; size++) { uint8_t *copy = malloc(size + 1); memcpy(copy, cases[1].at, size); if (all(copy, size, false) >= 0) return 2; tries++; free(copy); }
 printf("harmed %d times, %d still archives\n", (int)tries, (int)whole);
 static const struct { const char *name; bool good; } names[] = { { "Payload/A.app/A", true }, { "Payload/", true }, { "a", true }, { "/a", false }, { "a//b", false },
  { "../a", false }, { "a/../b", false }, { "a/..", false }, { "a/./b", false }, { "a\\b", false }, { "a\nb", false }, { "a/...", true }, { "a/..b", true }, { "", false } };
 for (unsigned i = 0; i < sizeof names / sizeof names[0]; i++) if (ipa_name_stays((const uint8_t *)names[i].name, strlen(names[i].name)) != names[i].good) { printf("name %u wrong\n", i); return 3; }
 static const struct { const char *to; int depth; bool good; } links[] = { { "Versions/A", 1, true }, { "../x", 1, true }, { "../../x", 1, false }, { "/etc", 5, false }, { "a/../../b", 1, true },
  { "a/../../../b", 1, false }, { ".", 0, true }, { "..", 0, false }, { "", 3, false } };
 for (unsigned i = 0; i < sizeof links / sizeof links[0]; i++) if (ipa_link_stays((const uint8_t *)links[i].to, strlen(links[i].to), links[i].depth) != links[i].good) { printf("link %u wrong\n", i); return 4; }
 printf("names and links %d\n", 1);
 return 0;
}
'''


def archive(entries, comment=b''):
    out = io.BytesIO()
    with zipfile.ZipFile(out, 'w') as z:
        for name, data, mode, kind in entries:
            info = zipfile.ZipInfo(name)
            info.create_system, info.external_attr, info.compress_type = 3, mode << 16, kind
            z.writestr(info, data)
        z.comment = comment
    return out.getvalue()


def main():
    stored, packed = zipfile.ZIP_STORED, zipfile.ZIP_DEFLATED
    text = b'words and more words, ' * 900 + bytes(range(256)) * 20
    entries = [('Payload/', b'', stat.S_IFDIR | 0o755, stored), ('Payload/A.app/', b'', stat.S_IFDIR | 0o755, stored),
               ('Payload/A.app/A', text, stat.S_IFREG | 0o755, packed), ('Payload/A.app/Info.plist', b'<plist/>', stat.S_IFREG | 0o644, stored),
               ('Payload/A.app/b.png', bytes((i * i >> 3) & 255 for i in range(5000)), stat.S_IFREG | 0o644, packed), ('Payload/A.app/empty', b'', stat.S_IFREG | 0o644, packed),
               ('Payload/A.app/Frameworks/F', b'Versions/A/F', stat.S_IFLNK | 0o755, stored), ('Payload/A.app/\u00e8 qui.txt', b'!', stat.S_IFREG | 0o600, packed),
               ('Payload/../../../etc/x', b'out', stat.S_IFREG | 0o644, stored), ('/etc/y', b'out', stat.S_IFREG | 0o644, stored)]
    first = archive(entries, b'a comment, PK\x05\x06 in it')
    small = archive([('Payload/A.app/A', b'abcabcabcabc' * 5, stat.S_IFREG | 0o755, packed), ('b', b'xyz', stat.S_IFREG | 0o644, stored)])
    locked = bytearray(small)
    where = locked.index(b'PK\x01\x02')
    locked[where + 8] |= 1
    cases = [first, small, bytes(locked), b'', b'PK\x05\x06' + bytes(18), b'not an archive at all, but long enough to look', b'junk in front' + small]
    # 64-bit: the same archive with its sizes and places where only a big one has them
    wide = io.BytesIO()
    with zipfile.ZipFile(wide, 'w', allowZip64=True) as z:
        with z.open(zipfile.ZipInfo('Payload/A.app/A'), 'w', force_zip64=True) as f:
            f.write(b'big' * 100)
    cases.append(wide.getvalue())
    expected = [len(entries), 2, -1, -2, 0, -2, -2, 1]
    # round 172: bytes behind the end; names that begin with "./"; an archive inside that is not the archive; the end cut off
    inside = archive([('Payload/A.app/inner.zip', small, stat.S_IFREG | 0o644, stored), ('Payload/A.app/z', bytes(100), stat.S_IFREG | 0o644, stored)])
    cases += [small + b'\r\n', small + bytes(3000), inside, inside[:inside.index(b'PK\x05\x06') + 60], first[:len(first) - 40]]
    expected += [2, 2, 2, -2, -2]
    dotted = archive([('./Payload/A.app/A', b'x', stat.S_IFREG | 0o755, stored), ('./Payload/A.app/', b'', stat.S_IFDIR | 0o755, stored)])
    cases.append(dotted)
    expected.append(2)
    arrays = ''.join('static const uint8_t c%d[] = {%s};\n' % (i, ','.join(map(str, d or b'\0'))) for i, d in enumerate(cases))
    arrays += 'static const struct { const uint8_t *at; size_t size; } cases[] = {%s};\n' % ','.join('{c%d,%d}' % (i, len(d)) for i, d in enumerate(cases))
    with tempfile.TemporaryDirectory() as folder:
        c, exe = Path(folder) / 't.c', Path(folder) / 't'
        c.write_text(DRIVER.replace('@DATA@', arrays))
        subprocess.run(['cc', '-std=gnu11', '-O1', '-g', '-fsanitize=address,undefined', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function',
                        '-I', str(ROOT / 'userspace/ipa27'), str(c), '-o', str(exe)], check=True)
        ran = subprocess.run([str(exe)], stdout=subprocess.PIPE)
        out = ran.stdout.decode('utf-8')
        assert ran.returncode == 0, (ran.returncode, out[-300:])
    lines = out.splitlines()
    got = [line.split(' ', 8) for line in lines if line.startswith('entry ')]
    assert len(got) == len(entries), got
    for words, (name, data, mode, _) in zip(got, entries):
        assert words[2] == '1' and bytes.fromhex(words[8].split()[0]).decode('utf-8') == name and int(words[6]) == mode and int(words[7]) == zipfile.crc32(data), words
        assert (words[3], words[4]) == (str(int(stat.S_ISDIR(mode))), str(int(stat.S_ISLNK(mode)))), words
        assert words[5] == ('0' if '..' in name or name[0] == '/' else '1'), words
    assert [int(line.split()[-1]) for line in lines if line.startswith('archive ')] == expected, lines[-12:]
    assert any(line.startswith('names and links 1') for line in lines)
    assert [line.split()[1:] for line in lines if line.startswith('plain ')] == [[b'Payload/A.app/A'.hex(), '1', '0'], [b'Payload/A.app/'.hex(), '1', '1']], lines[-6:]
    cut = [int(line.split()[-1]) for line in lines if line.startswith('cut ')]
    assert cut == [int(d[:4] == b'PK\x03\x04') for d in cases], cut
    print('ipa archives:', next(line for line in lines if line.startswith('harmed')) + ': passed')


if __name__ == '__main__':
    main()
