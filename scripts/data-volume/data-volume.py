#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""iOS's data moved from the HFS root to an APFS volume of its own (round 142, docs/apfs-data-volume.md).

  data-volume.py pull WORK                       the phone (TWRP): /private/var of the second root, into WORK (reads only)
  data-volume.py take WORK IMAGE FOLDER          the same from a raw HFS volume on this computer
  data-volume.py make WORK BUILDER BLOCKS        the APFS container, in WORK, by b2l-data-image
  data-volume.py verify WORK                     every name, attribute and byte of it against what was pulled, by apfs.py
  data-volume.py expand WORK IMAGE               the container as a raw image (a sparse file)
  data-volume.py check                           the phone: what is where, and what push would write over (reads only)
  data-volume.py push WORK                       the phone: the container into its pieces, read back; the description last
  data-volume.py ls PATH | get PATH OUT ...      the phone: a file of the data volume (reads only)

WORK is a folder: tree.bin (the list the builder reads), content.bin (the files' bytes), pack.bin and map.bin (the
container's blocks, b2l-data-image.c) and tree.json (what verify needs). It holds the user's data: never in a repository.

What iOS makes again by itself is left out (LEFT_OUT): the folders stay, their files do not come along.
"""
import array
import bisect
import hashlib
import importlib.util
import json
import os
import re
import stat
import struct
import subprocess
import sys
import time
import unicodedata
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
BS = 4096
GIB = 1 << 30
ROOT2 = 33 * GIB                        # xnu-overlay/bsd/dev/b2l_root_slot.h
ROOT2_END = 81 * GIB
SELECTOR = 32 * GIB
DATA_AT = SELECTOR + 4096               # xnu-overlay/bsd/dev/b2l_data_volume.h
NODE = '/dev/block/by-name/userdata'
VAR = 'private/var'
ABSENT, ZEROES = 0xffffffff, 0xfffffffe
SHELL = 'TMPDIR=/tmp\n'                 # (the recovery's shell keeps what follows << in a file, by itself in a folder that is not there)

LEFT_OUT = (                            # (relative to /private/var, why it is not missed)
    ('db/diagnostics/', 'the system log'),
    ('db/uuidtext/', 'the texts of the system log'),
    ('vm/swapfile', 'memory put on the disk by the last run'),
    ('root/Library/Caches/com.apple.coresymbolicationd/', 'names of functions for crash reports, looked up again'),
    ('mobile/tmp/', 'temporary files, which iOS empties at every start where it can'),
    ('dirs_cleaner/', 'temporary files on their way out'),
    ('mobile/Library/Logs/CrashReporter/', 'crash reports'),
)


def left_out(path):
    return next((why for start, why in LEFT_OUT if path.startswith(start)), None)


# ---------------------------------------------------------------- where the bytes come from

class ImageFile:
    def __init__(self, path):
        self.f = open(path, 'rb')

    def read(self, off, n):
        self.f.seek(off)
        d = self.f.read(n)
        if len(d) != n:
            raise SystemExit('the image is too short')
        return d

    def copy(self, ranges, out):
        for off, n in ranges:
            while n:
                d = self.read(off, min(n, 1 << 22))
                out.write(d)
                off += len(d)
                n -= len(d)


class Phone:
    """The userdata partition of the phone in recovery, from base on."""
    CHUNK = 1 << 22

    def __init__(self, base=0):
        self.adb = os.environ.get('ADB', 'adb')
        self.base = base
        self.cache = {}
        if self.run('get-state').strip() != b'recovery':
            raise SystemExit('the phone is not in recovery')
        if self.sh('getprop ro.product.device').strip() != 'beyond1lte':
            raise SystemExit('this is not the phone')
        self.node = self.sh('readlink -f ' + NODE).strip()
        if not self.node.startswith('/dev/block/'):
            raise SystemExit('no userdata')
        self.size = int(self.sh('blockdev --getsize64 ' + self.node))

    def run(self, *args, data=None):
        r = subprocess.run([self.adb, *args], input=data, capture_output=True)
        if r.returncode:
            raise SystemExit('adb %s: %s' % (args[0], r.stderr.decode(errors='replace').strip()[:200]))
        return r.stdout

    def sh(self, script):
        return self.run('shell', '-T', script).decode(errors='replace').replace('\r', '')

    def chunk(self, i):
        if i not in self.cache:
            if len(self.cache) > 64:
                self.cache.clear()
            d = self.run('exec-out', 'dd if=%s bs=%d skip=%d count=1 2>/dev/null' % (self.node, self.CHUNK, i))
            if len(d) != min(self.CHUNK, self.size - i * self.CHUNK):
                raise SystemExit('short read')
            self.cache[i] = d
        return self.cache[i]

    def read(self, off, n):
        off += self.base
        if n > 2 * self.CHUNK:                  # much at once: one stream, in whole chunks
            first, last = off // self.CHUNK, (off + n - 1) // self.CHUNK
            d = self.run('exec-out', 'dd if=%s bs=%d skip=%d count=%d 2>/dev/null' % (self.node, self.CHUNK, first,
                                                                                      last - first + 1))
            d = d[off - first * self.CHUNK:][:n]
            if len(d) != n:
                raise SystemExit('short read')
            return d
        out = []
        while n:
            i, at = divmod(off, self.CHUNK)
            d = self.chunk(i)[at:at + n]
            out.append(d)
            off += len(d)
            n -= len(d)
        return b''.join(out)

    @staticmethod
    def script(node, ranges):
        """A script that writes the ranges (in blocks) one after another."""
        return (SHELL + 'while read s c; do dd if=%s bs=4096 skip=$s count=$c 2>/dev/null; done <<EOF\n' % node +
                ''.join('%d %d\n' % r for r in ranges) + 'EOF\n')

    def copy(self, ranges, out):
        """The ranges to out, a part at a time; then the same read again on the phone and only its sum sent."""
        parts, part, held = [], [], 0
        for off, n in ranges:
            off = (off + self.base) // BS
            n //= BS
            while n:
                k = min(n, (256 << 20) // BS - held)
                part.append((off, k))
                off, n, held = off + k, n - k, held + k
                if held == (256 << 20) // BS or len(part) == 2000:
                    parts.append((part, held))
                    part, held = [], 0
        if part:
            parts.append((part, held))
        begun = time.time()
        for i, (part, held) in enumerate(parts):
            self.run('push', self.temporary(self.script(self.node, part)), '/tmp/b2l-ranges.sh')
            h, got = hashlib.sha256(), 0
            p = subprocess.Popen([self.adb, 'exec-out', 'sh /tmp/b2l-ranges.sh'], stdout=subprocess.PIPE)
            while True:
                d = p.stdout.read(1 << 20)
                if not d:
                    break
                h.update(d)
                out.write(d)
                got += len(d)
            if p.wait() or got != held * BS:
                raise SystemExit('part %d: %d bytes instead of %d' % (i, got, held * BS))
            if self.sh('sh /tmp/b2l-ranges.sh | sha256sum').split()[0] != h.hexdigest():
                raise SystemExit('part %d is not what the phone has' % i)
            sys.stderr.write('\r%d of %d parts, %d s ' % (i + 1, len(parts), time.time() - begun))
        sys.stderr.write('\n')
        self.sh('rm -f /tmp/b2l-ranges.sh')

    def temporary(self, text):
        path = os.path.join(self.work, 'script.sh')
        with open(path, 'w', newline='\n') as f:
            f.write(text)
        return path


# ---------------------------------------------------------------- HFS

class Hfs:
    def __init__(self, dev):
        self.dev = dev
        h = dev.read(1024, 512)
        if h[:2] not in (b'H+', b'HX'):
            raise SystemExit('not an HFS volume')
        self.block = struct.unpack_from('>I', h, 40)[0]
        attributes = struct.unpack_from('>I', h, 4)[0]
        self.clean = bool(attributes & 0x100)
        self.journaled = bool(attributes & 0x2000)
        if self.journaled and not self.clean:
            at = struct.unpack_from('>I', h, 12)[0] * self.block
            flags, = struct.unpack_from('>I', dev.read(at, 4))
            off, _size = struct.unpack_from('>QQ', dev.read(at, 52), 36)
            j = dev.read(off, 4096)
            e = '<' if j[:4] == b'xLNJ' else '>'
            start, end_ = struct.unpack_from(e + 'QQ', j, 8)
            self.clean = bool(flags & 1) and j[:4] in (b'xLNJ', b'JNLx') and start == end_
        self.more = {}
        extents = self.fork_of(h, 192)
        if extents[0]:
            for kind, fid, start, b, at in self.overflow(self.bytes(extents)):
                self.more.setdefault((fid, kind), []).append((start, self.extents(b, at)))
        self.more = {k: [e for _, es in sorted(v) for e in es] for k, v in self.more.items()}
        self.catalog = self.bytes(self.fork_of(h, 272), 4)
        attrs = self.fork_of(h, 352)
        self.attributes = self.bytes(attrs, 8) if attrs[0] else b''

    @staticmethod
    def extents(b, at):
        return [e for e in (struct.unpack_from('>II', b, at + 8 * i) for i in range(8)) if e[1]]

    def fork_of(self, b, at):
        return struct.unpack_from('>Q', b, at)[0], self.extents(b, at + 16)

    def pieces(self, fork, fid=0, kind=0):
        """(place in the volume, bytes) of a fork's contents, neighbours joined."""
        size, extents = fork
        if sum(n for _, n in extents) * self.block < size:
            extents = extents + self.more.get((fid, kind), [])
        out, left = [], size
        for start, n in extents:
            if left <= 0:
                break
            k = min(left, n * self.block)
            if out and out[-1][0] + out[-1][1] == start * self.block:
                out[-1][1] += k
            else:
                out.append([start * self.block, k])
            left -= k
        if left > 0:
            raise SystemExit('file %d: %d bytes without a place' % (fid, left))
        return out

    def bytes(self, fork, fid=0, kind=0):
        return b''.join(self.dev.read(at, n) for at, n in self.pieces(fork, fid, kind))

    @staticmethod
    def leaves(tree):
        """(node, offset of the key) of every record of a tree, in order."""
        size = struct.unpack_from('>H', tree, 14 + 18)[0]
        n = struct.unpack_from('>I', tree, 14 + 10)[0]
        while n:
            node = tree[n * size:(n + 1) * size]
            n, _back, kind, _height, count = struct.unpack_from('>IIbBH', node, 0)
            if kind != -1:
                raise SystemExit('a tree is damaged')
            for off in struct.unpack_from('>%dH' % count, node, size - 2 * count)[::-1]:
                yield node, off

    def overflow(self, tree):
        for node, off in self.leaves(tree):
            klen, kind, _pad, fid, start = struct.unpack_from('>HBBII', node, off)
            yield (1 if kind == 0xff else 0), fid, start, node, off + 2 + klen

    def entries(self):
        """parent's number -> [(name, kind, record)] for the whole volume; the record is what follows the key."""
        out = {}
        for node, off in self.leaves(self.catalog):
            klen, parent, n = struct.unpack_from('>HIH', node, off)
            at = off + 2 + klen
            at += at & 1
            kind = struct.unpack_from('>h', node, at)[0]
            if kind in (1, 2):
                out.setdefault(parent, []).append((node[off + 8:off + 8 + 2 * n], kind, node[at:at + (88 if kind == 1 else 248)]))
        return out

    def attributes_of(self, wanted):
        """number -> [(name, inline bytes, or None and the fork)]"""
        out, more = {}, {}
        if not self.attributes:
            return out
        for node, off in self.leaves(self.attributes):
            klen, _pad, fid, start, n = struct.unpack_from('>HHIIH', node, off)
            if fid not in wanted:
                continue
            name = node[off + 14:off + 14 + 2 * n].decode('utf-16-be')
            at = off + 2 + klen
            at += at & 1
            kind = struct.unpack_from('>I', node, at)[0]
            if kind == 0x10:
                size = struct.unpack_from('>I', node, at + 12)[0]
                out.setdefault(fid, []).append([name, node[at + 16:at + 16 + size], None])
            elif kind == 0x20:
                out.setdefault(fid, []).append([name, None, self.fork_of(node, at + 8)])
            elif kind == 0x30:
                more.setdefault((fid, name), []).append((start, self.extents(node, at + 8)))
        for (fid, name), es in more.items():
            a = next(a for a in out[fid] if a[0] == name)
            a[2] = (a[2][0], a[2][1] + [e for _, x in sorted(es) for e in x])
        return out


def name_of(raw):
    return raw.decode('utf-16-be').replace('/', ':')


def when(seconds):
    return max(seconds - 2082844800, 0) * 1000000000


class Item:
    """One name: kind D F L O (H: another name of a file that has one), its attributes, where its bytes are."""
    __slots__ = ('kind', 'parent', 'id', 'name', 'path', 'mode', 'uid', 'gid', 'flags', 'rdev', 'times', 'size', 'pieces',
                 'attrs', 'target')


def scan(volume, folder, left=lambda path, kind: left_out(path) if kind == 2 else None):
    """Every name below folder ('' is the whole volume) but those left(path, 1 for a folder or 2) gives a reason for."""
    entries = volume.entries()

    def child(parent, want):
        for raw, kind, rec in entries.get(parent, ()):
            if name_of(raw) == want:
                return kind, rec
        raise SystemExit('%s is not there' % want)

    private = {}
    for raw, kind, rec in entries.get(2, ()):
        if kind == 1 and name_of(raw).endswith('HFS+ Private Data'):
            private = {name_of(r): x for r, k, x in entries.get(struct.unpack_from('>I', rec, 8)[0], ()) if k == 2}
    at, rec = 2, None
    if not folder.strip('/'):                   # (the first folder, under the volume's own name)
        rec = entries[1][0][2]
    for part in filter(None, folder.strip('/').split('/')):
        kind, rec = child(at, part)
        at = struct.unpack_from('>I', rec, 8)[0]
    items, dropped, seen = [], {}, set()

    def describe(it, kind, rec):
        it.id = struct.unpack_from('>I', rec, 8)[0]
        made, changed, status, used = struct.unpack_from('>IIII', rec, 12)
        it.times = (when(made), when(changed), when(status), when(used))
        it.uid, it.gid, admin, owner, it.mode, it.rdev = struct.unpack_from('>IIBBHI', rec, 32)
        it.flags = admin << 16 | owner
        it.size, it.pieces, it.attrs, it.target = 0, [], [], None
        if it.mode == 0:                        # (made by something that knows no modes)
            it.mode = 0o40755 if kind == 1 else 0o100644
        t = stat.S_IFMT(it.mode)
        it.kind = 'D' if kind == 1 else 'F' if t == stat.S_IFREG else 'L' if t == stat.S_IFLNK else 'O'
        if t not in (stat.S_IFCHR, stat.S_IFBLK):       # (a pipe has some other number there)
            it.rdev = 0
        if kind == 2:
            data = volume.fork_of(rec, 88)
            if it.kind in 'FL':
                it.size, it.pieces = data[0], volume.pieces(data, it.id, 0)
            resource = volume.fork_of(rec, 168)
            if resource[0] and it.kind == 'F':
                it.attrs.append(('com.apple.ResourceFork', None, resource[0], volume.pieces(resource, it.id, 1)))

    def walk(parent, base):
        for raw, kind, rec in entries.get(parent, ()):
            it = Item()
            it.name = name_of(raw)
            it.path = base + it.name
            it.parent = parent
            why = left(it.path, kind)
            if why:
                size = struct.unpack_from('>Q', rec, 88)[0] if kind == 2 else 0
                n, b = dropped.get(why, (0, 0))
                dropped[why] = (n + 1, b + size)
                continue
            if kind == 2 and rec[48:56] == b'hlnkhfs+':
                rec = private['iNode%d' % struct.unpack_from('>I', rec, 44)[0]]
                describe(it, 2, rec)
                if it.id in seen:
                    it.kind = 'H'
                seen.add(it.id)
            else:
                describe(it, kind, rec)
            items.append(it)
            if kind == 1:
                walk(it.id, it.path + '/')

    top = Item()
    top.name, top.path, top.parent = '', '', 0
    describe(top, 1, rec)
    top.kind = 'R'
    items.append(top)
    walk(top.id, '')
    found = volume.attributes_of({i.id for i in items})
    for it in items:
        if it.kind == 'H':
            continue
        for name, inline, fork in found.get(it.id, ()):
            if inline is not None:
                it.attrs.append((name, inline, len(inline), None))
            else:
                it.attrs.append((name, None, fork[0], volume.pieces(fork)))
    return items, dropped


# ---------------------------------------------------------------- the list, and the bytes it names

def beside(name):
    spec = importlib.util.spec_from_file_location('b2l_' + name, os.path.join(HERE, name + '.py'))
    m = importlib.util.module_from_spec(spec)
    sys.modules['b2l_' + name] = m              # (apfs_space.py asks for b2l_apfs by name)
    spec.loader.exec_module(m)
    return m


def apfs_reader():
    return beside('apfs')


def fetch(dev, wanted, content):
    """The bytes at the places wanted, whole blocks, into the file content: how many, and what finds a place in it."""
    ranges = []                                 # whole blocks, near ones joined: fewer, longer reads
    for off, n in sorted(wanted):
        lo, hi = off // BS * BS, (off + n + BS - 1) // BS * BS
        if ranges and lo <= ranges[-1][1] + 65536:
            ranges[-1][1] = max(ranges[-1][1], hi)
        else:
            ranges.append([lo, hi])
    starts, places, at = [r[0] for r in ranges], [], 0
    for lo, hi in ranges:
        places.append(at)
        at += hi - lo
    print('%d bytes to read in %d pieces' % (at, len(ranges)))
    with open(content, 'wb') as out:
        dev.copy([(lo, hi - lo) for lo, hi in ranges], out)

    def moved(pieces):
        out = []
        for off, n in pieces:
            i = bisect.bisect_right(starts, off) - 1
            out.append((places[i] + off - starts[i], n))
        return out

    return at, moved


def collect(dev, volume, folder, work):
    if not volume.clean:
        raise SystemExit('the root was not put down cleanly: start iOS and switch it off, or go to TWRP with the volume keys')
    items, dropped = scan(volume, folder)
    print('%d names' % len(items))
    wanted = []
    for it in items:
        wanted += it.pieces
        for _name, _inline, _size, pieces in it.attrs:
            wanted += pieces or []
    content = os.path.join(work, 'content.bin')
    _end, moved = fetch(dev, wanted, content)
    plain = open(content, 'r+b')

    def bytes_at(pieces, size):
        out = []
        for off, n in pieces:
            plain.seek(off)
            out.append(plain.read(n))
        return b''.join(out)[:size]

    unpacker, unpacked, kinds = beside('unpack'), 0, {}
    for it in items:
        it.pieces = moved(it.pieces)
        it.attrs = [(n, i, s, None if p is None else moved(p)) for n, i, s, p in it.attrs]
        if it.kind == 'L':
            it.target = bytes_at(it.pieces, it.size)
        if it.kind == 'F' and it.flags & 0x20:  # compressed: the volume on the phone keeps files as they are
            a = {n: i if i is not None else bytes_at(p, s) for n, i, s, p in it.attrs}
            head = a.get('com.apple.decmpfs')
            if head is None or it.size:
                raise SystemExit('%s: compressed, and not as it should be' % it.path)
            _magic, kind, size = struct.unpack_from('<IIQ', head, 0)
            try:
                d = unpacker.contents(kind, head[16:], a.get('com.apple.ResourceFork'), size)
            except unpacker.Bad as e:
                raise SystemExit('%s: does not decompress: %s' % (it.path, e))
            kinds[kind] = kinds.get(kind, 0) + 1
            plain.seek(0, 2)
            it.size, it.pieces = size, [(plain.tell(), size)] if size else []
            plain.write(d)
            it.attrs = [x for x in it.attrs if x[0] not in ('com.apple.decmpfs', 'com.apple.ResourceFork')]
            it.flags &= ~0x20
            unpacked += 1
    plain.close()
    write_list(items, os.path.join(work, 'tree.bin'))
    with open(os.path.join(work, 'tree.json'), 'w', encoding='utf-8') as f:
        json.dump([[it.kind, it.path, it.id, it.mode, it.uid, it.gid, it.flags, it.rdev, it.times, it.size, it.pieces,
                    it.target.hex() if it.target is not None else None,
                    [[n, i.hex() if i is not None else None, s, p] for n, i, s, p in it.attrs]] for it in items], f)
    count(items, dropped, '; %d files unpacked%s' % (unpacked, ''.join(' (kind %d: %d)' % k for k in sorted(kinds.items()))))


def write_list(items, path):
    """The list b2l-data-image reads."""
    out = bytearray(b'B2LTREE1' + struct.pack('<QQQ', max(i.id for i in items) + 1, int(time.time()) * 1000000000, 0))

    def text(b):
        out.extend(struct.pack('<H', len(b)) + b)

    def places_of(pieces):
        out.extend(struct.pack('<I', len(pieces)))
        for p in pieces:
            out.extend(struct.pack('<QQ', *p))

    for it in items:
        out.extend(it.kind.encode() + struct.pack('<II', it.parent, it.id))
        text(it.name.encode('utf-8'))
        if it.kind == 'H':
            continue
        out.extend(struct.pack('<HIIII4Q', it.mode, it.uid, it.gid, it.flags, it.rdev, *it.times))
        if it.kind == 'L':
            text(it.target)
        if it.kind == 'F':
            out.extend(struct.pack('<Q', it.size))
            places_of(it.pieces)
        out.extend(struct.pack('<H', len(it.attrs)))
        for name, inline, size, pieces in it.attrs:
            text(name.encode('utf-8'))
            out.extend(struct.pack('<IB', size, inline is None))
            if inline is None:
                places_of(pieces)
            else:
                out.extend(inline)
    out.extend(b'E')
    with open(path, 'wb') as f:
        f.write(out)


def count(items, dropped, more=''):
    print('%d folders, %d files, %d links, %d further names, %d others; %d attributes%s; %d bytes of files'
          % (sum(i.kind in 'DR' for i in items), sum(i.kind == 'F' for i in items), sum(i.kind == 'L' for i in items),
             sum(i.kind == 'H' for i in items), sum(i.kind == 'O' for i in items), sum(len(i.attrs) for i in items), more,
             sum(i.size for i in items if i.kind == 'F')))
    for why, (n, b) in dropped.items():
        print('left out: %d files, %d bytes: %s' % (n, b, why))


# ---------------------------------------------------------------- the container

class Pack:
    """The container of WORK, read as an image."""
    def __init__(self, work):
        self.f = open(os.path.join(work, 'pack.bin'), 'rb')
        self.map = array.array('I')
        with open(os.path.join(work, 'map.bin'), 'rb') as f:
            self.map.frombytes(f.read())
        assert self.map.itemsize == 4 and sys.byteorder == 'little'
        self.size = len(self.map) * BS
        self.path = work

    def read(self, off, n):
        out, first, last = [], off // BS, (off + n + BS - 1) // BS
        for b in range(first, last):
            at = self.map[b]
            if at >= ZEROES:
                out.append(bytes(BS))
            else:
                self.f.seek(at * BS)
                out.append(self.f.read(BS))
        return b''.join(out)[off - first * BS:][:n]

    def runs(self):
        """(first block, blocks, place in the pack or None for zeroes) of all that was written."""
        out, m, b, end_ = [], self.map, 0, len(self.map)
        raw = m.tobytes()
        nothing = b'\xff' * (1 << 16)
        while b < end_:
            if b % 16384 == 0 and raw[b * 4:b * 4 + (1 << 16)] == nothing[:len(raw) - b * 4]:
                b += 16384
                continue
            at = m[b]
            if at == ABSENT:
                b += 1
                continue
            n = 1
            while b + n < end_ and (m[b + n] == at if at == ZEROES else m[b + n] == at + n):
                n += 1
            out.append((b, n, None if at == ZEROES else at))
            b += n
        return out

    def close(self):
        self.f.close()


class Capture:
    """What mkapfs.py writes, kept as a pack instead of a file as long as the container."""
    def __init__(self, blocks):
        self.blocks, self.at = {}, 0
        self.count = blocks

    def __enter__(self):
        return self

    def __exit__(self, *a):
        pass

    def truncate(self, n):
        assert n == self.count * BS

    def seek(self, at):
        self.at = at

    def write(self, data):
        assert self.at % BS == 0 and len(data) % BS == 0
        for i in range(0, len(data), BS):
            self.blocks[(self.at + i) // BS] = data[i:i + BS]
        self.at += len(data)


def empty(blocks, work, name='Data'):
    spec = importlib.util.spec_from_file_location('b2l_mkapfs', os.path.join(HERE, 'mkapfs.py'))
    m = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(m)
    top = m.Node('', 0o40755)
    volume = m.Volume(0, name, top, False, int(time.time()) * 1000000000, None, [])
    c = m.Container([volume], 0, 'b2l-%s-%d' % (name.lower(), time.time_ns()))
    volume.collect()
    if c._layout(blocks) + 65536 > blocks:
        raise SystemExit('too small')
    c.block_count = blocks
    out = Capture(blocks)
    m.open = lambda *_a, **_k: out
    c.write('')
    # The areas the checkpoints go round in are read before they are written: nothing of what was there may be found.
    for b in range(c.desc_base, c.desc_base + c.desc_blocks):
        out.blocks.setdefault(b, bytes(BS))
    table = array.array('I', [ABSENT]) * blocks
    with open(os.path.join(work, 'pack.bin'), 'wb') as f:
        held = 0
        for b in sorted(out.blocks):
            if out.blocks[b] == bytes(BS):
                table[b] = ZEROES
            else:
                table[b] = held
                held += 1
                f.write(out.blocks[b])
    with open(os.path.join(work, 'map.bin'), 'wb') as f:
        f.write(table.tobytes())


def make(work, builder, blocks):
    empty(blocks, work)
    begun = time.time()
    subprocess.run([builder] + [os.path.join(work, n) for n in ('tree.bin', 'content.bin', 'pack.bin', 'map.bin')] +
                   [str(blocks)], check=True)
    print('made in %d s' % (time.time() - begun))


def blocks_of(c):
    spec = importlib.util.spec_from_file_location('b2l_apfs_space', os.path.join(HERE, 'apfs_space.py'))
    m = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(m)
    return m.space(c)


def open_volume(image):
    m = apfs_reader()
    m.open_image = lambda _path: image
    c = m.Container(getattr(image, 'path', ''))
    return m, c, m.pick_volume(c, None)


CRC32C = []
for _i in range(256):
    for _ in range(8):
        _i = _i >> 1 ^ (0x82f63b78 if _i & 1 else 0)
    CRC32C.append(_i)


def name_hash(name):
    """The 22 bits APFS keeps with a name on a volume that tells capitals apart."""
    crc = 0xffffffff
    for b in unicodedata.normalize('NFD', name).encode('utf-32-le', 'surrogatepass'):
        crc = CRC32C[(crc ^ b) & 255] ^ crc >> 8
    return crc & 0x3fffff


def verify(work):
    """What the independent reader finds in the container, against the list and the bytes pulled."""
    pack = Pack(work)
    m, c, v = open_volume(pack)
    wrong, free = blocks_of(c)
    with open(os.path.join(work, 'tree.json'), encoding='utf-8') as f:
        items = json.load(f)
    content = open(os.path.join(work, 'content.bin'), 'rb')
    bad = ['blocks: ' + line for line in wrong]

    def pulled(pieces, size):
        left = size
        for off, n in pieces:
            n = min(n, left)
            left -= n
            content.seek(off)
            while n:
                d = content.read(min(n, 1 << 20))
                yield d
                n -= len(d)

    def same(path, stream, size, pieces):
        at, run = 0, []
        for d in pulled(pieces, size):
            run.append(d)
        want = hashlib.sha256(b''.join(run)).digest() if size < (64 << 20) else None
        got = v.read_stream(stream, size)
        if (hashlib.sha256(got).digest() != want) if want else got != b''.join(run):
            bad.append('%s: other bytes' % path)

    found, folders = {}, [m.ROOT_DIR_INO_NUM]
    for path, _name, fid, dt in m.walk(v, m.ROOT_DIR_INO_NUM):
        found[path.strip('/')] = fid
        if dt == 4:
            folders.append(fid)
    # A name with another hash is there for who lists the folder and not for who asks for it; ls would show it all.
    for folder in folders:
        for key, _value in v.records(folder, m.TYPE_DIR_REC):
            kept, name = struct.unpack_from('<I', key, 8)[0] >> 10, key[12:].split(b'\0', 1)[0].decode('utf-8', 'surrogateescape')
            if kept != name_hash(name):
                bad.append('%r in folder %d: kept by %#x and not by %#x' % (name, folder, kept, name_hash(name)))
    made = {}
    for kind, path, number, mode, uid, gid, flags, rdev, times, size, pieces, target, attrs in items:
        fid = m.ROOT_DIR_INO_NUM if kind == 'R' else found.pop(path, None)
        if fid is None:
            bad.append('%s: not there' % path)
            continue
        if made.setdefault(number, fid) != fid:
            bad.append('%s: not the same file as its other name' % path)
        if kind == 'H':
            continue
        i = v.inode(fid)
        got = [i.mode, i.owner, i.group, i.bsd_flags, i.create_time, i.mod_time, i.change_time, i.access_time]
        if got != [mode, uid, gid, flags] + list(times):
            bad.append('%s: %r instead of %r' % (path, got, [mode, uid, gid, flags] + list(times)))
        if kind == 'F':
            if i.size != size:
                bad.append('%s: %d bytes instead of %d' % (path, i.size, size))
            elif size:
                same(path, i.private_id, size, pieces)
        # (only a device has a number: what HFS keeps there for a socket is something else, and the volume leaves it out)
        if kind == 'O' and stat.S_IFMT(mode) in (stat.S_IFCHR, stat.S_IFBLK) and i.rdev != rdev:
            bad.append('%s: another device' % path)
        if kind == 'L' and i.symlink_target_bytes().rstrip(b'\0') != bytes.fromhex(target).rstrip(b'\0'):
            bad.append('%s: another target' % path)
        has = v.xattrs(fid)
        names = {n for n in has if n != 'com.apple.fs.symlink'}
        if names != {a[0] for a in attrs}:
            bad.append('%s: attributes %s instead of %s' % (path, sorted(names), sorted(a[0] for a in attrs)))
            continue
        for name, inline, n, where in attrs:
            want = bytes.fromhex(inline) if inline is not None else b''.join(pulled(where, n))
            if v.xattr_bytes(fid, name) != want:
                bad.append('%s: another %s' % (path, name))
    bad += ['%s: not in the list' % p for p in found]
    for line in bad[:40]:
        print(line)
    print('verify: %d names, %d differences; %d blocks of %d free' % (len(items), len(bad), free, c.nx['block_count']))
    return not bad


def expand(work, out):
    pack = Pack(work)
    with open(out, 'wb') as f:
        f.truncate(pack.size)
        for b, n, at in pack.runs():
            if at is None:
                continue
            f.seek(b * BS)
            pack.f.seek(at * BS)
            while n:
                k = min(n, 1024)
                f.write(pack.f.read(k * BS))
                n -= k


# ---------------------------------------------------------------- on the phone

def pieces_of(size):
    """The parts of a partition of size bytes that are the disk: where the first root was, and what follows the second."""
    return [(0, SELECTOR), (ROOT2_END, (size - ROOT2_END) // (16 * BS) * (16 * BS))]


def description(pieces, slot=1):
    d = bytearray(4096)
    d[0:16] = b'B2L-DATA-APFS=%d\n' % slot
    struct.pack_into('<IIQ', d, 16, 1, len(pieces), sum(n for _, n in pieces))
    for i, p in enumerate(pieces):
        struct.pack_into('<QQ', d, 32 + 16 * i, *p)
    struct.pack_into('<I', d, 4092, zlib.crc32(d[:4092]))
    return bytes(d)


class PhoneData:
    """The data volume on the phone, read as an image through its description."""
    def __init__(self, phone):
        d = phone.read(DATA_AT, 4096)
        if d[:14] != b'B2L-DATA-APFS=' or zlib.crc32(d[:4092]) != struct.unpack_from('<I', d, 4092)[0]:
            raise SystemExit('no data volume is described on the phone')
        n, self.size = struct.unpack_from('<IQ', d, 20)
        self.pieces = [struct.unpack_from('<QQ', d, 32 + 16 * i) for i in range(n)]
        self.phone, self.path = phone, 'phone'

    def read(self, off, n):
        out = []
        for at, size in self.pieces:
            if n and off < size:
                k = min(n, size - off)
                out.append(self.phone.read(at + off, k))
                off, n = 0, n - k
            else:
                off = max(off - size, 0)
        return b''.join(out)

    def close(self):
        pass


def hfs_size(h):
    return struct.unpack_from('>II', h, 40)[0] * struct.unpack_from('>II', h, 40)[1] if h[:2] in (b'H+', b'HX') else 0


def check(phone, grown=False):
    """Which root starts. GROWN: for who only reads, a second root made small (grow-volume.py) will do"""
    selector = phone.read(SELECTOR, 16)
    first, second = hfs_size(phone.read(1024, 512)), hfs_size(phone.read(ROOT2 + 1024, 512))
    print('userdata: %.1f GiB; starts root %s' % (phone.size / GIB, selector[14:15].decode(errors='replace')))
    print('first root (0 to 32 GiB): %s' % ('an HFS volume of %.1f GiB' % (first / GIB) if first else 'none'))
    print('second root (33 to 81 GiB): %s' % ('an HFS volume of %.1f GiB' % (second / GIB) if second else 'none'))
    d = phone.read(DATA_AT, 4096)
    print('data volume: %s' % ('described' if d[:14] == b'B2L-DATA-APFS=' else 'none'))
    if second == 4 << 20:
        print('(its room is the data volume\'s now: there is no HFS+ root to go back to)')
    if selector != b'B2L-ROOT-SLOT=1\n' or not (second == ROOT2_END - ROOT2 or grown and second == 4 << 20):
        raise SystemExit('the second root is not the one that starts, or is not of 48 GiB: nothing may be moved')
    return first


def push(phone, work):
    pack = Pack(work)
    pieces = pieces_of(phone.size)
    if pack.size != sum(n for _, n in pieces):
        raise SystemExit('the container is of %d bytes, its place of %d' % (pack.size, sum(n for _, n in pieces)))
    check(phone)
    runs = []                                   # (block of the partition, blocks, place in the pack)
    for b, n, at in pack.runs():
        base = 0
        for off, size in pieces:
            size //= BS
            lo, hi = max(b, base), min(b + n, base + size)
            if lo < hi:
                runs.append((off // BS + lo - base, hi - lo, None if at is None else at + lo - b))
            base += size
    total = sum(n for _, n, _ in runs)
    print('%d blocks (%d bytes) in %d runs' % (total, total * BS, len(runs)))
    # From here the data volume is not one until the end: no description, whatever was there.
    write(phone, work, [(DATA_AT // BS, bytes(4096))])
    print(give_up(phone, pieces))
    part, held, done, begun = [], 0, 0, time.time()
    limit = (256 << 20) // BS
    for at, n, place in runs:
        while n:
            k = min(n, limit - held)
            part.append((at, k, place))
            at, n, held, place = at + k, n - k, held + k, None if place is None else place + k
            if held == limit or len(part) == 2000:
                write_part(phone, work, pack, part)
                done += held
                part, held = [], 0
                sys.stderr.write('\r%d of %d MiB, %d s ' % (done >> 8, total >> 8, time.time() - begun))
    if part:
        write_part(phone, work, pack, part)
    sys.stderr.write('\n')
    phone.sh('sync; echo 3 > /proc/sys/vm/drop_caches')
    # All of it once more from the flash, against the file here.
    for i in range(0, len(runs), 2000):
        h = hashlib.sha256()
        for _at, n, place in runs[i:i + 2000]:
            if place is None:
                h.update(bytes(n * BS))
                continue
            pack.f.seek(place * BS)
            while n:
                d = pack.f.read(min(n, 1024) * BS)
                h.update(d)
                n -= len(d) // BS
        phone.run('push', phone.temporary(phone.script(phone.node, [(a, n) for a, n, _ in runs[i:i + 2000]])), '/tmp/b2l-ranges.sh')
        if phone.sh('sh /tmp/b2l-ranges.sh | sha256sum').split()[0] != h.hexdigest():
            raise SystemExit('the phone does not hold what was sent: the data volume is not described, iOS keeps its folder')
    write(phone, work, [(DATA_AT // BS, description(pieces))])
    phone.sh('sync; echo 3 > /proc/sys/vm/drop_caches; rm -f /tmp/b2l-ranges.sh /tmp/b2l-part.bin')
    if phone.run('exec-out', 'dd if=%s bs=4096 skip=%d count=1 2>/dev/null' % (phone.node, DATA_AT // BS)) != description(pieces):
        raise SystemExit('the description is not there')
    print('DATA-VOLUME-WRITTEN: %d s' % (time.time() - begun))


def in_place(phone, at, n):
    """May n blocks from block at be written? Never the selector, the second root, or past the end."""
    end_ = (at + n) * BS
    return end_ <= SELECTOR or (at * BS == DATA_AT and n == 1) or (at * BS >= ROOT2_END and end_ <= phone.size)


def give_up(phone, pieces):
    """Tell the flash that nothing of the old contents is wanted. Only for speed and wear: every block the volume has is
    written anyway, so a recovery without the command (TWRP has none; B2L_BLKDISCARD names one to send) does not stop it."""
    for at, n in pieces:                        # never the selector, the second root, or past the end
        if not (0 <= at and n > 0 and (at + n <= SELECTOR or (at >= ROOT2_END and at + n <= phone.size))):
            raise SystemExit('a piece out of its place: nothing given up')
    command = 'blkdiscard'
    if os.environ.get('B2L_BLKDISCARD'):
        command = '/tmp/b2l-blkdiscard'
        phone.run('push', os.environ['B2L_BLKDISCARD'], command)
        phone.sh('chmod 755 ' + command)
    elif not phone.sh('which blkdiscard || true').strip():
        return 'the recovery has no blkdiscard: the old contents stay in the blocks the volume does not use'
    for at, n in pieces:
        said = phone.sh('%s -o %d -l %d %s 2>&1; echo "end $?"' % (command, at, n, phone.node)).split('\n')
        if 'end 0' not in said:
            return 'the old contents could not be given up (%s)' % ' '.join(said).strip()[:80]
    return 'the old contents given up'


def write_part(phone, work, pack, part, may=in_place):
    path = os.path.join(work, 'part.bin')
    h = hashlib.sha256()
    with open(path, 'wb') as f:
        for _at, n, place in part:
            d = bytes(n * BS)
            if place is not None:
                pack.f.seek(place * BS)
                d = pack.f.read(n * BS)
            h.update(d)
            f.write(d)
    send(phone, path, [(a, n) for a, n, _ in part], h.hexdigest(), may)
    os.unlink(path)


def write(phone, work, blocks, may=in_place):
    path = os.path.join(work, 'part.bin')
    with open(path, 'wb') as f:
        for _at, d in blocks:
            f.write(d)
    send(phone, path, [(a, len(d) // BS) for a, d in blocks], hashlib.sha256(b''.join(d for _, d in blocks)).hexdigest(), may)
    os.unlink(path)


def send(phone, path, places, digest, may=in_place):
    for at, n in places:
        if not may(phone, at, n):
            raise SystemExit('a block out of its place: nothing written')
    phone.run('push', path, '/tmp/b2l-part.bin')
    if phone.sh('sha256sum /tmp/b2l-part.bin').split()[0] != digest:
        raise SystemExit('a part arrived damaged')
    script = SHELL + 'k=0\nwhile read s c; do dd if=/tmp/b2l-part.bin of=%s bs=4096 skip=$k seek=$s count=$c conv=notrunc 2>/dev/null || exit 1; k=$((k + c)); done <<EOF\n' % phone.node
    script += ''.join('%d %d\n' % p for p in places) + 'EOF\necho written\n'
    phone.run('push', phone.temporary(script), '/tmp/b2l-write.sh')
    if phone.sh('sh /tmp/b2l-write.sh; rm -f /tmp/b2l-write.sh /tmp/b2l-part.bin').strip() != 'written':
        raise SystemExit('a write failed')


def main(a):
    sys.setrecursionlimit(10000)
    sys.stdout.reconfigure(errors='backslashreplace')   # (a file's name may be in any alphabet)
    if not a or a[0] not in ('pull', 'take', 'make', 'verify', 'expand', 'check', 'push', 'ls', 'get'):
        raise SystemExit(__doc__)
    cmd, a = a[0], a[1:]
    if cmd == 'take':
        dev = ImageFile(a[1])
        collect(dev, Hfs(dev), a[2], a[0])
    elif cmd == 'pull':
        dev = Phone(ROOT2)
        dev.work = a[0]
        collect(dev, Hfs(dev), VAR, a[0])
    elif cmd == 'make':
        make(a[0], a[1], int(a[2]))
    elif cmd == 'verify':
        return 0 if verify(a[0]) else 1
    elif cmd == 'expand':
        expand(*a)
    elif cmd == 'check':
        phone = Phone()
        first = check(phone)
        print('push would write over %s, and what follows the second root' % ('the first root' if first else 'nothing in the first 32 GiB'))
        print('container: %d blocks' % (sum(n for _, n in pieces_of(phone.size)) // BS))
    elif cmd == 'push':
        phone = Phone()
        phone.work = a[0]
        push(phone, a[0])
    else:
        m, _c, v = open_volume(PhoneData(Phone()))
        paths = a if cmd == 'ls' else a[::2]
        found = [v.lookup(p) for p in paths]
        for path, hit in zip(paths, found):
            if hit is None:
                raise SystemExit('%s is not there' % path)
        if cmd == 'ls':
            for name, fid, _dt in sorted(v.dir_entries(found[0][0])):
                i = v.inode(fid)
                print('%o %d %d %d %s%s' % (i.mode, i.owner, i.group, i.size, name, ' (encrypted)' if v.encrypted and v.encrypted_blocks(i.private_id)[0] else ''))
        else:
            shut = 0
            for path, (fid, _dt), out in zip(paths, found, a[1::2]):
                try:
                    content = v.inode(fid).contents()
                except m.Encrypted as e:
                    print('%s: %s; nothing written to %s' % (path, e, out))
                    shut += 1
                    continue
                with open(out, 'wb') as f:
                    f.write(content)
            return 1 if shut else 0
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
