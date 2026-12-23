#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Round 142: iOS's data as an APFS volume -- the driver's writer (xnu-overlay/bsd/miscfs/apfs) and the move
(scripts/data-volume), on this computer.

1. A volume as large as the phone's (62 GiB) filled, emptied in patches and filled again, with the commits done at once
   and as the kernel does them (apfs_volume_test.c): few transactions, and every block accounted for afterwards.
2. A small HFS volume made here, with what makes a move hard (names of other alphabets, a slash, hard links, attributes
   small and large, a compressed file, a file in more than eight pieces, a device, a socket), moved and compared.
3. On a Mac: the same from a volume macOS made, and Apple's own word on the result: fsck_apfs, and a mount.
   What Apple's tools say is printed (APPLE: ...), to be read before anything is written to a phone.
"""
import hashlib
import importlib.util
import os
from pathlib import Path
import re
import shlex
import shutil
import struct
import subprocess
import sys
import tempfile
import time
import zlib

ROOT = Path(__file__).resolve().parent.parent
TOOLS = ROOT / 'scripts/data-volume'
DRIVER = ROOT / 'xnu-overlay/bsd/miscfs/apfs'
BLOCKS = 16238592                       # the phone's: 0 to 32 GiB, and what follows 81 GiB, of 29083648 blocks
spec = importlib.util.spec_from_file_location('b2l_data_volume', TOOLS / 'data-volume.py')
d = importlib.util.module_from_spec(spec)
spec.loader.exec_module(d)


def build(folder):
    """The two programs; the driver's plain C once."""
    if os.environ.get('B2L_APFS_PROGRAMS'):         # (built beforehand, where cc is not a whole compiler)
        return [os.path.join(os.environ['B2L_APFS_PROGRAMS'], n) for n in ('dataimage.exe', 'voltest.exe')]
    cc = shlex.split(os.environ.get('CC', 'cc'))
    # What the driver includes outside a kernel and a Mac does not have by that name; libdeflate's code for this processor
    # is not in the tree (the phone has another), it does without.
    shim = Path(folder, 'shim')
    (shim / 'openssl').mkdir(parents=True)
    (shim / 'x86').mkdir()
    (shim / 'openssl/sha.h').write_text('#include <CommonCrypto/CommonDigest.h>\n#define SHA256(d, n, out) CC_SHA256(d, (CC_LONG)(n), out)\n')
    for name in ('adler32_impl.h', 'decompress_impl.h', 'cpu_features.h'):
        (shim / 'x86' / name).write_text('/* none here */\n')
    flags = ['-std=gnu11', '-O2', '-g', '-I', str(shim), '-I', str(DRIVER)]
    ours = flags + ['-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter']
    sanitize = ['-fsanitize=address,undefined', '-fno-omit-frame-pointer']
    out, jobs, objects = [], [], []
    for name in ('node', 'w', 'bt', 'fsw', 'lib', 'zbitmap', 'deflate'):
        objects.append(os.path.join(folder, name + '.o'))
        jobs.append(subprocess.Popen(cc + flags + ['-w'] + (sanitize if name != 'deflate' else []) +
                                     ['-c', str(DRIVER / ('apfs_%s.c' % name)), '-o', objects[-1]]))
    if any([j.wait() for j in jobs]):
        raise SystemExit('the driver does not compile here')
    for source in (TOOLS / 'b2l-data-image.c', ROOT / 'tests/apfs_volume_test.c'):
        out.append(os.path.join(folder, source.stem))
        jobs.append(subprocess.Popen(cc + ours + sanitize + [str(source)] + objects + ['-lz', '-o', out[-1]]))
    if any([j.wait() for j in jobs]):
        raise SystemExit('a program does not compile here')
    return out


def large(program, folder, deferred):
    work = os.path.join(folder, 'large-%d' % deferred)
    os.mkdir(work)
    d.empty(BLOCKS, work)
    r = subprocess.run([program, os.path.join(work, 'pack.bin'), os.path.join(work, 'map.bin'), str(BLOCKS), str(deferred)],
                       capture_output=True, text=True)
    assert r.returncode == 0, (r.returncode, r.stdout, r.stderr)
    _m, c, _v = d.open_volume(d.Pack(work))
    wrong, free = d.blocks_of(c)
    c.close()
    assert not wrong, wrong[:10]
    assert free > BLOCKS / 3
    print('62 GiB, commits %s: %s, every block accounted for: passed' % ('as in the kernel' if deferred else 'at once',
                                                                        r.stdout.strip()))


# ---------------------------------------------------------------- an HFS volume, small and made here

class Small:
    """Just enough of HFSX for a reader: a header, leaves of the three trees, the files' forks."""
    NODE = 8192

    def __init__(self):
        self.image = bytearray(4 << 20)
        self.next, self.id = 16, 100
        self.catalog, self.attributes, self.overflow = [], [], []

    def fork(self, data, fid=0, kind=0, pieces=1):
        """data put in the volume in so many pieces, each away from the one before; its fork."""
        n, extents = -(-len(data) // 4096), []
        for i in range(pieces if n else 0):
            k = n // pieces + (i < n % pieces)
            at, self.next = self.next, self.next + k + 1
            if len(self.image) < self.next * 4096:
                self.image += bytes(4 << 20)
            part, data = data[:k * 4096], data[k * 4096:]
            self.image[at * 4096:at * 4096 + len(part)] = part
            extents.append((at, k))
        size = min(len(part) + sum(k for _, k in extents[:-1]) * 4096, n * 4096) if n else 0
        for i in range(8, len(extents), 8):
            more = extents[i:i + 8] + [(0, 0)] * 8
            self.overflow.append((struct.pack('>BBII', 0xff if kind else 0, 0, fid, sum(k for _, k in extents[:i])),
                                  b''.join(struct.pack('>II', *e) for e in more[:8])))
        return struct.pack('>QII', size, 0, n) + b''.join(struct.pack('>II', *e) for e in (extents + [(0, 0)] * 8)[:8])

    @staticmethod
    def key(parent, name):
        n = name.encode('utf-16-be')
        return struct.pack('>IH', parent, len(n) // 2) + n

    def item(self, parent, name, mode, data=b'', resource=b'', attrs=(), uid=501, gid=501, flags=0, special=0, finder=b'',
             times=(1, 2, 3, 4), pieces=1):
        self.id += 1
        fid, folder = self.id, mode >> 12 == 4
        rec = struct.pack('>HHII', 1 if folder else 2, 0, 0, fid) + struct.pack('>5I', *[2082844800 + 1700000000 + t for t in times], 0)
        rec += struct.pack('>IIBBHI', uid, gid, flags >> 16, flags & 0xff, mode, special) + finder.ljust(32, b'\0') + bytes(8)
        if not folder:
            rec += self.fork(data, fid, 0, pieces) + self.fork(resource, fid, 1)
        self.catalog.append((self.key(parent, name), rec))
        for n, value, how in attrs:
            k = lambda at: struct.pack('>HIIH', 0, fid, at, len(n)) + n.encode('utf-16-be')
            if how == 'inline':
                self.attributes.append((k(0), struct.pack('>IIII', 0x10, 0, 0, len(value)) + value))
            else:
                f = self.fork(value, 0, 0, how)
                f, rest = f, []
                self.attributes.append((k(0), struct.pack('>II', 0x20, 0) + f))
                if how > 8:                         # (the later pieces are in the tree of attributes itself)
                    rest = self.overflow[-((how - 1) // 8):]
                    del self.overflow[-((how - 1) // 8):]
                for key_, ext in rest:
                    self.attributes.append((k(struct.unpack('>I', key_[6:])[0]), struct.pack('>II', 0x30, 0) + ext))
        return fid

    def tree(self, records):
        nodes, node, offs = [], bytearray(14), []
        for key, val in sorted(records):
            rec = struct.pack('>H', len(key)) + key
            rec += bytes(len(rec) & 1) + val
            if len(node) + len(rec) + 2 * len(offs) + 8 > self.NODE:
                nodes.append((node, offs))
                node, offs = bytearray(14), []
            offs.append(len(node))
            node += rec
        nodes.append((node, offs))
        head = bytearray(self.NODE)
        struct.pack_into('>IIbBH', head, 0, 0, 0, 1, 0, 3)
        struct.pack_into('>HIIIIH', head, 14, 1, 1, len(records), 1, len(nodes), self.NODE)
        out = [bytes(head)]
        for i, (node, offs) in enumerate(nodes):
            b = node.ljust(self.NODE, b'\0')
            struct.pack_into('>IIbBH', b, 0, i + 2 if i + 1 < len(nodes) else 0, i, -1, 1, len(offs))
            for k, o in enumerate(offs):
                struct.pack_into('>H', b, self.NODE - 2 * (k + 1), o)
            out.append(bytes(b))
        return b''.join(out)

    def finish(self, path, clean=True):
        # (the trees' own forks are in one piece, and not in the overflow)
        overflow = self.tree(self.overflow) if self.overflow else b''
        forks = [self.fork(t) for t in (overflow, self.tree(self.catalog), self.tree(self.attributes))]
        h = bytearray(512)
        struct.pack_into('>2sHI', h, 0, b'HX', 5, 0x80000000 | (0x100 if clean else 0))
        struct.pack_into('>II', h, 40, 4096, len(self.image) // 4096)
        for at, f in zip((192, 272, 352), forks):
            h[at:at + 80] = f
        self.image[1024:1536] = h
        with open(path, 'wb') as f:
            f.write(self.image)


def noise(seed, n):
    out, h = bytearray(), hashlib.sha256(seed.encode()).digest()
    while len(out) < n:
        h = hashlib.sha256(h).digest()
        out += h
    return bytes(out[:n])


def small(path, clean=True):
    s = Small()
    private = s.item(2, 'private', 0o40755, uid=0, gid=0)
    var = s.item(private, 'var', 0o40755, uid=0, gid=0, attrs=[('com.apple.top', b'x', 'inline')])
    s.item(2, 'elsewhere', 0o100644, noise('not to come', 9000))
    hidden = s.item(2, '\0\0\0\0HFS+ Private Data', 0o40755)
    link = s.item(hidden, 'iNode77', 0o100600, noise('linked', 20000), attrs=[('both', b'names', 'inline')])
    assert link
    db = s.item(var, 'db', 0o40750, uid=0, gid=80, flags=0x80000)
    for i in range(3):
        s.item((var, var, db)[i], 'name %d' % i, 0o100600, special=77, finder=b'hlnkhfs+')
    s.item(var, 'cafe\u0301 \u65e5\u672c \U0001f600', 0o100644, noise('names', 5000))
    s.item(var, 'a/b', 0o100644, b'the slash of the old Finder')
    s.item(var, 'empty', 0o100400, flags=0x2)
    s.item(var, 'pieces', 0o100644, noise('pieces', 4096 * 40 + 17), pieces=21)
    s.item(var, 'attributes', 0o100644, b'x', resource=noise('resource', 70000), attrs=[
        ('com.apple.metadata:one', noise('one', 3000), 'inline'), ('large', noise('large', 200000), 1),
        ('scattered', noise('scattered', 4096 * 30), 19), ('none', b'', 'inline')])
    s.item(var, 'link', 0o120755, b'db/name 2', uid=0)
    s.item(var, 'null', 0o20666, special=0x03000002, uid=0)
    s.item(var, 'pipe', 0o10644, special=1)     # (HFS keeps a number there that is no device: a Mac's mkfifo)
    s.item(var, 'socket', 0o140777)
    plain = noise('packed', 1000) * 200
    parts = [zlib.compress(plain[i:i + 65536]) for i in range(0, len(plain), 65536)]
    table, at = struct.pack('<I', len(parts)), 4 + 8 * len(parts)
    for p in parts:
        table += struct.pack('<II', at, len(p))
        at += len(p)
    body = table + b''.join(parts)
    fork = struct.pack('>IIII', 256, 256 + 4 + len(body), 4 + len(body), 50).ljust(256, b'\0') + struct.pack('>I', len(body)) + body + bytes(50)
    s.item(var, 'packed', 0o100755, resource=fork, flags=0x20, attrs=[
        ('com.apple.decmpfs', struct.pack('<IIQ', 0x636d7066, 4, len(plain)), 'inline')])
    logs = s.item(db, 'diagnostics', 0o40755)
    s.item(logs, 'log.tracev3', 0o100644, noise('log', 50000))
    many = s.item(var, 'many', 0o40700)
    for i in range(1500):
        s.item(many, 'f%04d' % i, 0o100600, noise(str(i), i % 700))
    s.finish(path, clean)
    return plain


def quiet(work, *command):
    """data-volume.py, its words kept for when it fails."""
    r = subprocess.run([sys.executable, str(TOOLS / 'data-volume.py'), *command], capture_output=True, encoding='utf-8', errors='replace', env=dict(os.environ, PYTHONIOENCODING='utf-8'))
    return r.returncode, r.stdout + r.stderr


def moved(builder, folder):
    image, work = os.path.join(folder, 'small.img'), os.path.join(folder, 'small')
    os.mkdir(work)
    small(image, clean=False)
    code, said = quiet(work, 'take', work, image, 'private/var')
    assert code and 'not put down cleanly' in said, said
    plain = small(image)
    code, said = quiet(work, 'take', work, image, 'private/var')
    assert not code and '1 files, 50000 bytes: the system log' in said and '1 files unpacked' in said, said
    assert '2 further names' in said, said
    code, said = quiet(work, 'make', work, builder, str(BLOCKS))
    assert not code, said
    code, said = quiet(work, 'verify', work)
    assert not code and ' 0 differences' in said, said
    _m, c, v = d.open_volume(d.Pack(work))
    read = lambda p: v.inode(v.lookup(p)[0])
    assert v.volname == 'Data' and not v.case_insensitive
    assert read('packed').contents() == plain and read('packed').bsd_flags == 0 and read('packed').mode == 0o100755
    assert read('a:b').contents() == b'the slash of the old Finder'
    assert read('pieces').contents() == noise('pieces', 4096 * 40 + 17)
    assert read('name 1').obj_id == read('db/name 2').obj_id and read('name 0').nlink == 3
    assert read('link').contents() == b'db/name 2' and read('null').rdev == 0x03000002
    assert read('db').mode == 0o40750 and read('db').group == 80 and read('db').mod_time == 1700000002 * 10**9
    a = read('attributes')
    assert v.xattr_bytes(a.obj_id, 'scattered') == noise('scattered', 4096 * 30)
    assert v.xattr_bytes(a.obj_id, 'com.apple.ResourceFork') == noise('resource', 70000)
    assert v.lookup('db/diagnostics') and not v.lookup('db/diagnostics/log.tracev3') and not v.lookup('elsewhere')
    c.close()
    # The comparison sees one byte that is not what it should be, and a name.
    pack = os.path.join(work, 'pack.bin')
    keep = Path(pack).read_bytes()
    at = keep.index(noise('names', 5000)[:64])
    Path(pack).write_bytes(keep[:at + 9] + bytes([keep[at + 9] ^ 1]) + keep[at + 10:])
    code, said = quiet(work, 'verify', work)
    assert code and 'other bytes' in said and ' 1 differences' in said, said
    # What Apple's fsck_apfs expects of this name (round 143), composed or not.
    assert d.name_hash('cafe\u0301 \u65e5\u672c') == d.name_hash('caf\u00e9 \u65e5\u672c') == 0x261b5e
    Path(pack).write_bytes(keep)
    tree = Path(work, 'tree.json').read_text(encoding='utf-8')
    Path(work, 'tree.json').write_text(tree.replace('"many/f0009", ', '"many/f0009x", '), encoding='utf-8')
    code, said = quiet(work, 'verify', work)
    assert code and 'not there' in said and 'not in the list' in said, said
    Path(work, 'tree.json').write_text(tree, encoding='utf-8')
    print('a small HFS volume moved: names, links, attributes, a compressed file, times, blocks: passed')
    return work


def places():
    """Where push would write: the two pieces, their description, and nothing else."""
    size = 29083648 * 4096
    pieces = d.pieces_of(size)
    assert pieces == [(0, 32 << 30), (81 << 30, 7849984 * 4096)] and sum(n for _, n in pieces) == BLOCKS * 4096
    text = d.description(pieces)
    assert text[:16] == b'B2L-DATA-APFS=1\n' and struct.unpack_from('<IIQ', text, 16) == (1, 2, BLOCKS * 4096)
    assert zlib.crc32(text[:4092]) == struct.unpack_from('<I', text, 4092)[0]

    class Nobody:
        def __init__(self):
            self.size = size
            self.said = []

        def run(self, *a, data=None):
            self.said.append(a)
            raise KeyError

    for at, n in ((32 << 30, 1), ((32 << 30) - 4096, 2), ((32 << 30) + 4096, 2), (33 << 30, 1), ((81 << 30) - 4096, 1),
                  (size - 4096, 2)):
        phone = Nobody()
        try:
            d.send(phone, 'x', [(at // 4096, n)], '')
        except SystemExit as e:
            assert 'out of its place' in str(e) and not phone.said
        else:
            raise AssertionError((at, n))
    for at, n in ((0, 1), ((32 << 30) - 4096, 1), ((32 << 30) + 4096, 1), (81 << 30, 1), (size - 4096, 1)):
        try:
            d.send(Nobody(), 'x', [(at // 4096, n)], '')
        except KeyError:
            pass
    print('the places written to: passed')


def apple(builder, folder):
    """A volume macOS made, moved; then Apple's own tools on what came out."""
    run = lambda *c: subprocess.run(c, capture_output=True, text=True)
    mount, image = os.path.join(folder, 'hfs'), os.path.join(folder, 'hfs.dmg')
    r = run('hdiutil', 'create', '-size', '120m', '-layout', 'NONE', '-fs', 'Case-sensitive Journaled HFS+', '-volname', 'B2L', image)
    if r.returncode:
        print('APPLE: no HFS volume could be made here: ' + r.stderr.strip())
        return
    os.mkdir(mount)
    r = run('hdiutil', 'attach', '-owners', 'on', '-nobrowse', '-mountpoint', mount, image)
    assert not r.returncode, r.stderr
    try:
        var = os.path.join(mount, 'private/var')
        os.makedirs(os.path.join(var, 'deep/er'))
        for i in range(300):
            Path(var, 'deep/er/f%d' % i).write_bytes(noise(str(i), i * 37))
        big = Path(var, 'big')
        big.write_bytes(noise('big', 3 << 20))
        os.link(big, os.path.join(var, 'deep/other name'))
        os.symlink('deep/er/f7', os.path.join(var, 'link'))
        os.mkfifo(os.path.join(var, 'fifo'))
        Path(var, 'cafe\u0301 \u65e5\u672c').write_bytes(b'name')
        for name, n in (('small', 40), ('large', 90000)):
            subprocess.run(['xattr', '-wx', name, noise(name, n).hex(), str(big)], check=n < 1000)
        Path(var, 'packme').write_bytes(b'again and again ' * 20000)
        run('ditto', '--hfsCompression', os.path.join(var, 'packme'), os.path.join(var, 'packed'))
        run('chmod', '+a', 'everyone deny delete', str(big))
        os.chmod(os.path.join(var, 'deep'), 0o711)
    finally:
        run('sync')
        r = run('hdiutil', 'detach', mount)
        assert not r.returncode, r.stderr
    work = os.path.join(folder, 'apple')
    os.mkdir(work)
    for command in (('take', work, image, 'private/var'), ('make', work, builder, str(BLOCKS)), ('verify', work)):
        code, said = quiet(work, *command)
        print('  ' + said.strip().replace('\n', '\n  '))
        assert not code, command
    out = os.path.join(folder, 'data.img')
    code, said = quiet(work, 'expand', work, out)
    assert not code, said
    r = run('hdiutil', 'attach', '-nomount', '-readonly', '-imagekey', 'diskimage-class=CRawDiskImage', out)
    print('APPLE: hdiutil: %d %s %s' % (r.returncode, ' '.join(r.stdout.split()), r.stderr.strip()))
    if r.returncode:
        return
    disks = [line.split()[0] for line in r.stdout.splitlines() if line.startswith('/dev/')]
    try:
        r = run('fsck_apfs', '-n', disks[0].replace('/dev/', '/dev/r'))
        print('APPLE: fsck_apfs says %d:\n  %s' % (r.returncode, (r.stdout + r.stderr).strip().replace('\n', '\n  ')))
        # The volume's own device, which the driver makes after the container's.
        volume, parent = None, disks[-1].replace('/dev/', '')
        for _ in range(20):
            volume = next((line for line in run('ls', '/dev').stdout.split() if re.fullmatch(parent + r's\d+', line)), None)
            if volume:
                volume = '/dev/' + volume
                break
            time.sleep(0.5)
        r = run('diskutil', 'apfs', 'list')
        said = r.stdout[max(r.stdout.find(parent) - 200, 0):] if parent in r.stdout else 'not in the list'
        print('APPLE: diskutil: %s' % said[:1800].strip().replace('\n', '\n  '))
        if not volume:
            r = run('log', 'show', '--last', '2m', '--style', 'compact', '--predicate', 'process == "kernel" AND eventMessage CONTAINS "apfs"')
            print('APPLE: no volume; the kernel says:\n  %s' % '\n  '.join(r.stdout.strip().splitlines()[-40:]))
        at = os.path.join(folder, 'mounted')
        os.mkdir(at)
        r = run('mount_apfs', '-o', 'rdonly,nobrowse', volume or disks[-1], at)
        print('APPLE: mount_apfs %s says %d: %s' % (volume, r.returncode, (r.stdout + r.stderr).strip()))
        if not r.returncode:
            try:
                same = Path(at, 'big').read_bytes() == noise('big', 3 << 20) and os.readlink(os.path.join(at, 'link')) == 'deep/er/f7'
                same = same and all(Path(at, 'deep/er/f%d' % i).read_bytes() == noise(str(i), i * 37) for i in range(300))
                same = same and Path(at, 'packed').read_bytes() == b'again and again ' * 20000
                same = same and os.stat(os.path.join(at, 'big')).st_ino == os.stat(os.path.join(at, 'deep/other name')).st_ino
                x = run('xattr', '-px', 'large', os.path.join(at, 'big')).stdout
                print('APPLE: read back through apfs.kext: %s; the large attribute %s; %s' % (
                    'the same' if same else 'NOT THE SAME', 'the same' if bytes.fromhex(''.join(x.split())) == noise('large', 90000)
                    else 'other (%d bytes)' % (len(x.split())), run('ls', '-le', os.path.join(at, 'big')).stdout.strip().replace('\n', ' | ')))
            finally:
                run('umount', at)
    finally:
        run('hdiutil', 'detach', disks[0])


def main():
    with tempfile.TemporaryDirectory() as folder:
        builder, stress = build(folder)
        for deferred in (0, 1):
            large(stress, folder, deferred)
        moved(builder, folder)
        places()
        if shutil.which('hdiutil') and shutil.which('fsck_apfs'):
            apple(builder, folder)


if __name__ == '__main__':
    main()
