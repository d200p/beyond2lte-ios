#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""iOS's system moved from the HFS+ root to an APFS volume inside the data volume (round 152, docs/apfs-data-volume.md).

  system-volume.py keep WORK KEEPER COPIER GIB   the phone (TWRP): what it takes to keep a place of so many GiB in the
                                          data volume, by b2l-data-keep; tried here, checked, written nowhere (reads only;
                                          b2l-copy goes into the recovery's memory, to read many places at once)
  system-volume.py keep-write WORK        ... written on the phone
  system-volume.py pull WORK              the phone: the second root's names, attributes, links, and where its files are
                                          (reads only); the files themselves stay there
  system-volume.py make WORK BUILDER      the APFS container as large as the place, in WORK, by b2l-data-image
  system-volume.py verify WORK            every name, attribute, and run of a file in it, against what was pulled
  system-volume.py push WORK COPIER       the phone: the container into its place, the files copied there by b2l-copy and
                                          compared byte by byte; its description last
  system-volume.py check                  the phone: which root starts, and what is there (reads only)
  system-volume.py off | on WORK          the phone: the description taken away (the HFS+ root starts again) or put back
  system-volume.py ls PATH | get PATH OUT ...   the phone: a file of the system volume (reads only)

WORK is a folder; it holds parts of iOS: never in a repository.

The order in which it is safe: nothing of the HFS+ root is written, ever. The place is first a file of the data volume,
made by one transaction of it -- all of it or nothing -- and only then is anything put into it; the kernel looks there
only when the description says so, and that is written when everything has been read back.
"""
import array
import hashlib
import importlib.util
import os
import pickle
import stat
import struct
import subprocess
import sys
import time
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
spec = importlib.util.spec_from_file_location('b2l_data_volume_tool', os.path.join(HERE, 'data-volume.py'))
d = importlib.util.module_from_spec(spec)
spec.loader.exec_module(d)

BS = 4096
SYSTEM_AT = d.SELECTOR + 8192           # xnu-overlay/bsd/dev/b2l_data_volume.h
SYSTEM_PREFIX = b'B2L-ROOT-APFS=1\n'
SYSTEM_FILE = '.b2l-system-volume'
KEPT_FLAGS = 0x28000                    # SF_IMMUTABLE | UF_HIDDEN
PIECES = 4


def left(path, kind):
    """Why a name of the HFS+ root does not come along."""
    if '/' not in path and (path in ('.journal', '.journal_info_block') or 'HFS+ Private D' in path):
        return "what HFS+ keeps for itself"
    if path.startswith('private/var/'):
        return "iOS's data: the data volume has them"
    if path.startswith('private/b2l-swapfile') and kind == 2:
        return 'memory put on the disk by the last run'
    return None


def described(pieces):
    b = bytearray(d.description(pieces))
    b[:16] = SYSTEM_PREFIX
    struct.pack_into('<I', b, 4092, zlib.crc32(b[:4092]))
    return bytes(b)


def pieces_said(block):
    """The pieces a description names, or None"""
    if block[:16] != SYSTEM_PREFIX or zlib.crc32(block[:4092]) != struct.unpack_from('<I', block, 4092)[0]:
        return None
    n, _total = struct.unpack_from('<IQ', block, 20)
    return [struct.unpack_from('<QQ', block, 32 + 16 * i) for i in range(n)]


def joined(runs):
    """(place, count) runs, neighbours made one"""
    out = []
    for at, n in runs:
        if out and out[-1][0] + out[-1][1] == at:
            out[-1][1] += n
        else:
            out.append([at, n])
    return [tuple(r) for r in out]


def in_partition(runs, pieces):
    """Runs of the data volume's container (blocks) as pieces of the partition (bytes); each inside one of the volume's."""
    out = []
    for at, n in runs:
        base = 0
        for off, size in pieces:
            if base <= at * BS and (at + n) * BS <= base + size:
                out.append((off + at * BS - base, n * BS))
                break
            base += size
        else:
            raise SystemExit('a run lies across two pieces of the data volume')
    return out


class Layered:
    """The data volume's container with blocks written over it here, and not there"""
    def __init__(self, below):
        self.below, self.over, self.size, self.path = below, {}, below.size, 'layered'

    def read(self, off, n):
        first, last = off // BS, (off + n + BS - 1) // BS
        if not any(b in self.over for b in range(first, last)):
            return self.below.read(off, n)
        whole = b''.join(self.over[b] if b in self.over else self.below.read(b * BS, BS) for b in range(first, last))
        return whole[off - first * BS:][:n]

    def write(self, off, data):
        assert off % BS == 0 and len(data) % BS == 0
        for i in range(0, len(data), BS):
            self.over[(off + i) // BS] = data[i:i + BS]

    def close(self):
        pass


def ahead(phone, data, m, v):
    """The data volume's trees into the phone's cache in a few large reads: one at a time they would be ten thousand."""
    assert phone.CHUNK == BS and not phone.base

    def gulp(blocks):
        want = sorted({to_partition(b * BS, data.pieces) // BS for b in blocks} - set(phone.cache))
        if want:
            phone.run('push', here(phone, [(at * BS, 0, n * BS) for at, n in joined((c, 1) for c in want)]), '/tmp/b2l-copies.bin')
            got = phone.run('exec-out', '/tmp/b2l-copy gather /tmp/b2l-copies.bin %s 0 0' % phone.node)
            if len(got) != BS * len(want):
                raise SystemExit('short read')
            for k, c in enumerate(want):
                phone.cache[c] = got[k * BS:(k + 1) * BS]

    def leaves(tree):
        level = [tree.root]
        while not level[0].is_leaf:
            below = [n.child_oid(i) for n in level for i in range(n.nkeys)]
            gulp(below)
            level = [tree.node(b) for b in below]
        return level

    gulp(struct.unpack_from('<IIq', n.entry(i)[1], 0)[2] for n in leaves(v.omap.tree) for i in range(n.nkeys))
    leaves(m.Btree(v.c.blocks, v.extentref_tree_oid, name='extentref'))
    # and the blocks where the container keeps which of its blocks are taken
    nx = v.c.nx
    for i in range(nx['xp_desc_len'] - 1):
        b = v.c.blocks.get(nx['xp_desc_base'] + (nx['xp_desc_index'] + i) % nx['xp_desc_blocks'])
        for k in range(struct.unpack_from('<I', b, 36)[0]):
            _t, _s, _size, _p, _fs, oid, at = struct.unpack_from('<IIIIQQQ', b, 40 + 40 * k)
            if oid == nx['spaceman_oid']:
                pool = struct.unpack_from('<IIQIIQQ', v.c.blocks.raw(at), 144)
                gulp(range(pool[6], pool[6] + pool[2]))


def here(phone, runs):
    """A list for b2l-copy, as a file"""
    path = os.path.join(phone.work, 'copies-phone.bin')
    with open(path, 'wb') as f:
        for r in runs:
            f.write(struct.pack('<QQQ', *r))
    return path


def copier_there(phone, copier):
    phone.run('push', copier, '/tmp/b2l-copy')
    phone.sh('chmod 755 /tmp/b2l-copy')


def ask_keeper(keeper, image, blocks, start):
    """b2l-data-keep run over image: what it writes, a list for each time it says the flash must have all of it, and runs"""
    p = subprocess.Popen([keeper, SYSTEM_FILE, str(blocks), str(start), str(image.size // BS)], stdin=subprocess.PIPE,
                         stdout=subprocess.PIPE)
    phases, runs, ended = [[]], [], False
    while True:
        line = p.stdout.readline().split()
        if not line:
            break
        what, n = line[0], [int(x) for x in line[1:]]
        if what == b'r':
            p.stdin.write(image.read(*n))
            p.stdin.flush()
        elif what == b'w':
            data = p.stdout.read(n[1])
            assert len(data) == n[1]
            image.write(n[0], data)
            phases[-1].append((n[0], data))
        elif what == b'f':
            phases.append([])
        elif what == b'k':
            runs.append(tuple(n))
        elif what == b'e':
            ended = True
    if p.wait() or not ended:
        raise SystemExit('b2l-data-keep did not end well: nothing is written')
    return [q for q in phases if q], runs


def records(v):
    """Every record of a volume's files, as a set"""
    return {bytes(k) + b'|' + bytes(x) for k, x in v.tree.iter_all()}


def kept(v):
    """The runs (container blocks) of the file that keeps the place; None: there is none"""
    hit = v.lookup(SYSTEM_FILE)
    if hit is None:
        return None
    i = v.inode(hit[0])
    if i.bsd_flags & KEPT_FLAGS != KEPT_FLAGS or stat.S_IFMT(i.mode) != stat.S_IFREG:
        raise SystemExit('the file that keeps the place is not as it was made')
    ext = v.extents(i.private_id)
    at = 0
    for logical, n, phys in ext:
        if logical != at or not phys:
            raise SystemExit('the file that keeps the place has a hole')
        at += n
    if at != i.size:
        raise SystemExit('the file that keeps the place is not whole')
    return joined((phys, n // BS) for _logical, n, phys in ext)


def try_keep(below, keeper, blocks, start):
    """The place kept over image BELOW, and all that can be said against it"""
    image = Layered(below)
    _m, c, v = d.open_volume(image)
    before = records(v)
    if v.lookup(SYSTEM_FILE):
        raise SystemExit('there is a place kept already')
    wrong, free = d.blocks_of(c)
    if wrong:
        raise SystemExit('the data volume is not in order as it is: ' + '; '.join(wrong[:5]))
    phases, runs = ask_keeper(keeper, image, blocks, start)
    _m, c, v = d.open_volume(image)
    wrong, after = d.blocks_of(c)
    if wrong:
        raise SystemExit('the data volume would not be in order: ' + '; '.join(wrong[:5]))
    now = records(v)
    if kept(v) != joined(runs) or sum(n for _, n in runs) != blocks:
        raise SystemExit('the file does not have the blocks it was given')
    gone, new = before - now, now - before
    # (the first folder's inode changed; the file's name, inode, stream and extents)
    if len(gone) != 1 or not 4 <= len(new) <= 4 + 2 * len(runs):
        raise SystemExit('more changed than it should: %d records gone, %d new' % (len(gone), len(new)))
    if len(runs) > PIECES:
        raise SystemExit('the place would be in %d pieces' % len(runs))
    if len(phases) != 2:
        raise SystemExit('a commit of %d parts' % len(phases))
    return phases, runs, free, after


def keep(work, keeper, copier, gib):
    phone = d.Phone()
    phone.CHUNK, phone.work = BS, work
    phone.cache = type('Kept', (dict,), {'clear': lambda self: None})()
    d.check(phone)
    data = d.PhoneData(phone)
    blocks = int(float(gib) * (1 << 30)) // BS // 32768 * 32768
    start = data.pieces[0][1] // BS                 # (from the second piece on: the first is iOS's own mix of files)
    begun = time.time()
    copier_there(phone, copier)
    m, _c, v = d.open_volume(data)
    ahead(phone, data, m, v)
    print('%d MiB of the trees read in %d s' % (len(phone.cache) >> 8, time.time() - begun), flush=True)
    phases, runs, free, after = try_keep(data, keeper, blocks, start)
    place = in_partition(runs, data.pieces)
    with open(os.path.join(work, 'keep.pkl'), 'wb') as f:
        pickle.dump({'phases': phases, 'runs': runs, 'place': place, 'pieces': data.pieces,
                     'live': hashlib.sha256(data.read(0, 64 * BS)).hexdigest()}, f, 4)
    print('a place of %.2f GiB in %d pieces, from %.2f GiB of the partition; %d blocks to write; free in the data volume: '
          '%.2f GiB, then %.2f; every block accounted for, before and after; %d s' % (
              blocks * BS / (1 << 30), len(runs), place[0][0] / (1 << 30), sum(len(x) // BS for q in phases for _, x in q),
              free * BS / (1 << 30), after * BS / (1 << 30), time.time() - begun))


def to_partition(at, pieces):
    base = 0
    for off, size in pieces:
        if base <= at < base + size:
            return off + at - base
        base += size
    raise SystemExit('a block past the end')


def keep_write(work):
    with open(os.path.join(work, 'keep.pkl'), 'rb') as f:
        k = pickle.load(f)
    phone = d.Phone()
    phone.work = work
    d.check(phone)
    data = d.PhoneData(phone)
    if data.pieces != k['pieces'] or hashlib.sha256(data.read(0, 64 * BS)).hexdigest() != k['live']:
        raise SystemExit('the data volume is not the one this was made for: keep again')
    parts = [[(to_partition(at + i, k['pieces']) // BS, x[i:i + BS]) for at, x in phase for i in range(0, len(x), BS)]
             for phase in k['phases']]
    if any(at == 0 for at, _ in parts[0]) or not any(at == 0 for at, _ in parts[-1]):
        raise SystemExit('the superblock is not in the last part')
    with open(os.path.join(work, 'keep-before.pkl'), 'wb') as f:    # (what was there: the way back, while iOS has not run)
        pickle.dump([(at, phone.read(at * BS, BS)) for part in parts for at, _ in part], f, 4)
    for n, blocks in enumerate(parts):
        d.write(phone, work, blocks)
        phone.sh('sync; echo 3 > /proc/sys/vm/drop_caches')
        phone.cache.clear()
        for at, x in blocks:
            if phone.read(at * BS, BS) != x:
                raise SystemExit('part %d is not on the flash as sent%s' % (n, ': the data volume is as before' if n == 0 else ''))
        print('part %d: %d blocks written and read back' % (n, len(blocks)))
    phone = d.Phone()
    _m, _c, v = d.open_volume(d.PhoneData(phone))
    if kept(v) != joined(k['runs']):
        raise SystemExit('the place is not there')
    print('PLACE-KEPT')


# ---------------------------------------------------------------- the system's files

def pull(work):
    dev = d.Phone(d.ROOT2)
    dev.work = work
    begun = time.time()
    volume = d.Hfs(dev)
    if not volume.clean:
        raise SystemExit('the root was not put down cleanly')
    items, dropped = d.scan(volume, '', left)
    print('%d names in %d s' % (len(items), time.time() - begun))
    gather(dev, items, dropped, dev.read(1024, 512), work, d.ROOT2)


def gather(dev, items, dropped, header, work, base):
    """What was scanned, into WORK: the links' targets and the attributes' bytes here, the files' places on the phone"""
    wanted = []
    for it in items:
        if it.kind == 'F' and it.flags & 0x20:
            raise SystemExit('%s: compressed: nothing here is' % it.path)
        if it.kind == 'L':
            wanted += it.pieces
        for _n, _i, _s, p in it.attrs:
            wanted += p or []
    content = os.path.join(work, 'content.bin')
    _end, moved = d.fetch(dev, wanted, content)
    plain = open(content, 'rb')
    for it in items:
        it.attrs = [(n, i, s, None if p is None else moved(p)) for n, i, s, p in it.attrs]
        if it.kind == 'L':
            it.target = b''
            for off, n in moved(it.pieces):
                plain.seek(off)
                it.target += plain.read(n)
            it.target = it.target[:it.size]
        elif it.kind == 'F':
            it.pieces = [(off + base, n) for off, n in it.pieces]
            if any(off % BS for off, _ in it.pieces) or any(n % BS for _, n in it.pieces[:-1]):
                raise SystemExit('%s: its pieces are not of whole blocks' % it.path)
    plain.close()
    d.write_list(items, os.path.join(work, 'tree.bin'))
    with open(os.path.join(work, 'tree.pkl'), 'wb') as f:
        pickle.dump({'header': header, 'items': [tuple(getattr(it, n) for n in d.Item.__slots__) for it in items]}, f, 4)
    d.count(items, dropped)
    for why, (n, b) in dropped.items():
        print('left out: %d names, %d bytes: %s' % (n, b, why))


def make(work, builder, blocks=None):
    if blocks is None:
        with open(os.path.join(work, 'keep.pkl'), 'rb') as f:
            blocks = sum(n for _, n in pickle.load(f)['runs'])
    d.empty(blocks, work, 'System')
    begun = time.time()
    subprocess.run([builder, '-c'] + [os.path.join(work, n) for n in ('copies.bin', 'tree.bin', 'content.bin', 'pack.bin', 'map.bin')] +
                   [str(blocks)], check=True)
    print('made in %d s' % (time.time() - begun))


def copies_of(work):
    a = array.array('Q')
    with open(os.path.join(work, 'copies.bin'), 'rb') as f:
        a.frombytes(f.read())
    return [(a[i], a[i + 1], a[i + 2]) for i in range(0, len(a), 3)]


def verify(work):
    """The container by the independent reader, in one pass over its records, against the list; its extents against the copies"""
    begun = time.time()
    pack = d.Pack(work)
    m, c, v = d.open_volume(pack)
    wrong, free = d.blocks_of(c)
    bad = ['blocks: ' + line for line in wrong]
    if v.volname != 'System' or v.case_insensitive:
        bad.append('the volume is not as it should be')
    for k, x in v.omap.tree.iter_all():             # (all of the object map at once: it is asked for every node)
        v.omap.cache[struct.unpack_from('<Q', k, 0)[0]] = struct.unpack_from('<IIq', x, 0)[2]
    inodes, below, attrs, extents, hashes = {}, {}, {}, {}, 0
    for k, x in v.tree.iter_all():
        n = struct.unpack_from('<Q', k, 0)[0]
        fid, kind = n & m.OBJ_ID_MASK, n >> m.OBJ_TYPE_SHIFT
        if kind == m.TYPE_INODE:
            inodes[fid] = m.Inode(v, fid, bytes(x))
        elif kind == m.TYPE_DIR_REC:
            h = struct.unpack_from('<I', k, 8)[0]
            name = bytes(k[12:12 + (h & 0x3ff)]).split(b'\0', 1)[0].decode('utf-8', 'surrogateescape')
            if h >> 10 != d.name_hash(name):
                bad.append('%r in folder %d: kept by another hash' % (name, fid))
            hashes += 1
            below.setdefault(fid, {})[name] = struct.unpack_from('<Q', x, 0)[0]
        elif kind == m.TYPE_XATTR:
            size = struct.unpack_from('<H', k, 8)[0]
            flags, n = struct.unpack_from('<HH', x, 0)
            attrs.setdefault(fid, {})[bytes(k[10:10 + size]).split(b'\0', 1)[0].decode('utf-8', 'replace')] = (flags, bytes(x[4:4 + n]))
        elif kind == m.TYPE_FILE_EXTENT:
            size, phys = struct.unpack_from('<QQ', x, 0)
            extents.setdefault(fid, []).append((struct.unpack_from('<Q', k, 8)[0], size & m.J_FILE_EXTENT_LEN_MASK, phys))
    with open(os.path.join(work, 'tree.pkl'), 'rb') as f:
        items = [dict(zip(d.Item.__slots__, t)) for t in pickle.load(f)['items']]
    content = open(os.path.join(work, 'content.bin'), 'rb')
    copies, turn, copied = copies_of(work), 0, 0
    made, numbers, names = {}, {}, 0
    for it in items:
        if it['kind'] == 'R':
            fid = m.ROOT_DIR_INO_NUM
        else:
            fid = below.get(numbers.get(it['parent']), {}).pop(it['name'], None)
            names += 1
        path = it['path']
        if fid is None:
            bad.append('%s: not there' % path)
            continue
        if it['kind'] in 'DR':
            numbers[it['id']] = fid
        if made.setdefault(it['id'], fid) != fid:
            bad.append('%s: not the same file as its other name' % path)
        if it['kind'] == 'H':
            continue
        i = inodes[fid]
        got = [i.mode, i.owner, i.group, i.bsd_flags, i.create_time, i.mod_time, i.change_time, i.access_time]
        want = [it['mode'], it['uid'], it['gid'], it['flags']] + list(it['times'])
        if got != want:
            bad.append('%s: %r instead of %r' % (path, got, want))
        size = i._dstream[0] if i._dstream else 0
        if it['kind'] == 'F':
            if size != it['size']:
                bad.append('%s: %d bytes instead of %d' % (path, size, it['size']))
            # what the phone will copy for it, in order: from exactly its pieces, to exactly its extents
            sources, places, done = [], [], 0
            while done < it['size'] and turn < len(copies):
                a, b, n = copies[turn]
                turn += 1
                done += n
                sources.append((a, n))
                places.append((b // BS, (n + BS - 1) // BS))
                if b % BS or a % BS or (n % BS and done != it['size']):
                    bad.append('%s: a copy not of whole blocks' % path)
            copied += done
            ext, at = sorted(extents.pop(i.private_id, [])), 0
            for logical, n, phys in ext:
                if logical != at or not phys:
                    bad.append('%s: a hole' % path)
                at += n
            if done != it['size'] or joined(sources) != joined(it['pieces']) or \
                    joined(places) != joined((phys, n // BS) for _l, n, phys in ext):
                bad.append('%s: its copies are not of its bytes' % path)
        if it['kind'] == 'O' and stat.S_IFMT(it['mode']) in (stat.S_IFCHR, stat.S_IFBLK) and i.rdev != it['rdev']:
            bad.append('%s: another device' % path)
        has = attrs.pop(fid, {})
        if it['kind'] == 'L':
            target = value_of(m, v, has.pop('com.apple.fs.symlink', (m.XATTR_DATA_EMBEDDED, b'')), extents)
            if target.rstrip(b'\0') != it['target'].rstrip(b'\0'):
                bad.append('%s: another target' % path)
        if set(has) != {a[0] for a in it['attrs']}:
            bad.append('%s: attributes %s instead of %s' % (path, sorted(has), sorted(a[0] for a in it['attrs'])))
            continue
        for name, inline, n, where in it['attrs']:
            want = inline
            if want is None:
                want = b''
                for off, k in where:
                    content.seek(off)
                    want += content.read(k)
                want = want[:n]
            if value_of(m, v, has[name], extents) != want:
                bad.append('%s: another %s' % (path, name))
    content.close()
    if turn != len(copies):
        bad.append('%d copies too many' % (len(copies) - turn))
    for fid, rest in below.items():
        if rest and fid != 1:
            bad.append('folder %d has names not in the list: %s' % (fid, sorted(rest)[:5]))
    if extents:
        bad.append('%d streams of nobody' % len(extents))
    for line in bad[:40]:
        print(line)
    print('verify: %d names (%d entries), %d copies of %d bytes, %d differences; %d blocks of %d free; %d s' % (
        names, hashes, len(copies), copied, len(bad), free, c.nx['block_count'], time.time() - begun))
    pack.close()
    return not bad


def value_of(m, v, attr, extents):
    flags, data = attr
    if not flags & m.XATTR_DATA_STREAM:
        return data
    fid, size = struct.unpack_from('<QQ', data, 0)
    extents.pop(fid, None)
    return v.read_stream(fid, size)


# ---------------------------------------------------------------- on the phone

class PhoneSystem(d.PhoneData):
    """The system volume on the phone, read as an image through its description (or the pieces given)."""
    def __init__(self, phone, pieces=None):
        self.pieces = pieces or pieces_said(phone.read(SYSTEM_AT, BS))
        if not self.pieces:
            raise SystemExit('no system volume is described on the phone')
        self.size = sum(n for _, n in self.pieces)
        self.phone, self.path = phone, 'phone'


def check(phone, grown=False):
    """The phone's state; the place kept, in bytes of the partition (None: there is none)"""
    d.check(phone, grown)
    block = phone.read(SYSTEM_AT, BS)
    pieces = pieces_said(block)
    print('system volume: %s' % ('described, %.2f GiB from %.2f GiB: it starts' % (sum(n for _, n in pieces) / (1 << 30),
                                                                                 pieces[0][0] / (1 << 30)) if pieces else
                                 'not described: the HFS+ root starts'))
    data = d.PhoneData(phone)
    _m, _c, v = d.open_volume(data)
    runs = kept(v)
    place = in_partition(runs, data.pieces) if runs else None
    print('place kept in the data volume: %s' % (', '.join('%.2f GiB from %.2f' % (n / (1 << 30), at / (1 << 30)) for at, n in place)
                                                 if place else 'none'))
    if pieces and pieces != place:
        raise SystemExit('the description names a place that is not the one kept')
    return place


def only(place):
    """What may be written of the partition: the place kept, and its description"""
    def may(_phone, at, n):
        return (at * BS == SYSTEM_AT and n == 1) or any(off <= at * BS and (at + n) * BS <= off + size for off, size in place)
    return may


def describe(phone, work, place, block):
    d.write(phone, work, [(SYSTEM_AT // BS, block)], only(place))
    phone.sh('sync; echo 3 > /proc/sys/vm/drop_caches')
    if phone.run('exec-out', 'dd if=%s bs=4096 skip=%d count=1 2>/dev/null' % (phone.node, SYSTEM_AT // BS)) != block:
        raise SystemExit('the description is not as sent')


def push(work, copier):
    phone = d.Phone()
    phone.work = work
    place = check(phone)
    pack = d.Pack(work)
    if not place or pack.size != sum(n for _, n in place) or len(place) > PIECES:
        raise SystemExit('the container is not as large as its place')
    with open(os.path.join(work, 'tree.pkl'), 'rb') as f:
        if pickle.load(f)['header'] != phone.read(d.ROOT2 + 1024, 512):
            raise SystemExit('the HFS+ root is not the one that was pulled: pull again')
    begun = time.time()

    def moved(runs):
        """(from, to in the container, bytes) with to in the partition: a run may go on from one piece of the place to the next"""
        out = []
        for a, b, n in runs:
            while n:
                base = 0
                for off, size in place:
                    if b < base + size:
                        break
                    base += size
                k = min(n, base + size - b)
                out.append((a, off + b - base, k))
                a, b, n = a + k, b + k, n - k
        return out

    def done(what, runs, source=''):
        """b2l-copy over the runs, there; what they hold read again from the flash after it, and compared"""
        lo, hi = min(at for at, _ in place), max(at + n for at, n in place)
        bytes_ = sum(n for _, _, n in runs)
        phone.run('push', here(phone, runs), '/tmp/b2l-copies.bin')
        for how in ('copy', 'compare'):
            phone.sh('sync; echo 3 > /proc/sys/vm/drop_caches')
            said = phone.sh('/tmp/b2l-copy %s /tmp/b2l-copies.bin %s %d %d %s 2>&1; echo "end $?"' % (how, phone.node, lo, hi, source)).split('\n')
            print('%s, %s: %s; %d s' % (what, how, ', '.join(x for x in said if x), time.time() - begun), flush=True)
            if 'end 0' not in said or 'differences: 0' not in said or 'bytes: %d' % bytes_ not in said:
                raise SystemExit('not all there: the system volume is not described, the HFS+ root starts')

    describe(phone, work, place, bytes(BS))     # (whatever was there: from here on the HFS+ root starts)
    copier_there(phone, copier)
    own, runs, at, h = os.path.join(work, 'own.bin'), [], 0, hashlib.sha256()
    with open(own, 'wb') as f:                  # the container's own blocks, in the order they will lie in
        for b, n, from_ in pack.runs():
            x = bytes(n * BS)
            if from_ is not None:
                pack.f.seek(from_ * BS)
                x = pack.f.read(n * BS)
            f.write(x)
            h.update(x)
            if runs and runs[-1][1] + runs[-1][2] == b * BS:
                runs[-1][2] += n * BS
            else:
                runs.append([at, b * BS, n * BS])
            at += n * BS
    phone.run('push', own, '/tmp/b2l-own.bin')
    os.unlink(own)
    if phone.sh('sha256sum /tmp/b2l-own.bin').split()[0] != h.hexdigest():
        raise SystemExit('the container arrived damaged: nothing written')
    print('%d MiB of the container sent; %d s' % (at >> 20, time.time() - begun), flush=True)
    done('the container', moved(runs), '/tmp/b2l-own.bin')
    phone.sh('rm -f /tmp/b2l-own.bin')
    done('the files', moved(copies_of(work)))
    with open(os.path.join(work, 'described.bin'), 'wb') as f:
        f.write(described(place))
    describe(phone, work, place, described(place))
    phone.sh('rm -f /tmp/b2l-part.bin /tmp/b2l-copies.bin /tmp/b2l-copy')
    print('SYSTEM-VOLUME-WRITTEN: %d s' % (time.time() - begun))


def main(a):
    sys.setrecursionlimit(10000)
    sys.stdout.reconfigure(errors='backslashreplace')
    how = {'keep': 4, 'keep-write': 1, 'pull': 1, 'make': 2, 'verify': 1, 'push': 2, 'check': 0, 'off': 1, 'on': 1}
    if not a or (a[0] not in ('ls', 'get') and how.get(a[0]) != len(a) - 1):
        raise SystemExit(__doc__)
    cmd, a = a[0], a[1:]
    if cmd == 'keep':
        keep(*a)
    elif cmd == 'keep-write':
        keep_write(*a)
    elif cmd == 'pull':
        pull(*a)
    elif cmd == 'make':
        make(*a)
    elif cmd == 'verify':
        return 0 if verify(*a) else 1
    elif cmd == 'push':
        push(*a)
    elif cmd == 'check':
        check(d.Phone(), True)
    elif cmd in ('off', 'on'):
        phone = d.Phone()
        phone.work = a[0]
        place = check(phone, cmd == 'on')           # (off: only where there still is an HFS+ root to start)
        if not place:
            raise SystemExit('no place is kept')
        if cmd == 'on':
            _m, _c, v = d.open_volume(PhoneSystem(phone, place))
            if v.lookup('usr/lib/dyld') is None or v.lookup('sbin/launchd') is None:
                raise SystemExit('there is no system in the place')
        describe(phone, a[0], place, described(place) if cmd == 'on' else bytes(BS))
        print('from now on starts %s' % ('the system volume on APFS' if cmd == 'on' else 'the HFS+ root'))
    else:
        _m, _c, v = d.open_volume(PhoneSystem(d.Phone()))
        paths = a if cmd == 'ls' else a[::2]
        found = [v.lookup(p) for p in paths]
        for path, hit in zip(paths, found):
            if hit is None:
                raise SystemExit('%s is not there' % path)
        if cmd == 'ls':
            for name, fid, _dt in sorted(v.dir_entries(found[0][0])):
                i = v.inode(fid)
                print('%o %d %d %d %s' % (i.mode, i.owner, i.group, i.size, name))
        else:
            for (fid, _dt), out in zip(found, a[1::2]):
                with open(out, 'wb') as f:
                    f.write(v.inode(fid).contents())
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
