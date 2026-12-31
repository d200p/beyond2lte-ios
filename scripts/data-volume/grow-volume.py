#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""The 48 GiB of the HFS+ root nobody starts any more given to iOS's data volume (round 176, docs/apfs-data-volume.md).

  grow-volume.py try WORK COPIER   the phone (TWRP): the larger container made here over what the phone has, and every
                                   block of it accounted for; nothing is written (b2l-copy goes into its memory, to read
                                   many places at once)
  grow-volume.py push WORK         the phone: what `try` made written there. From the first part on the HFS+ root is lost
  grow-volume.py check             the phone: what is where (reads only)

WORK is a folder; what it holds comes from the user's data volume: never in a repository.

The new space is a third piece after the two there are, so no block of the container changes its number. An APFS container
is as large as its space manager says: a larger one needs more room for the bitmaps of its chunks (the internal pool),
which lies here at the start of the new space, with all the bitmaps copied into it; the old pool becomes free space.

The order in which it is safe, each part on the flash before the next: the new pool, in space no description names yet;
the HFS+ root's header, which then says 4 MiB (its folder of files is what the kernel looks at to believe there are two
roots, b2l_root_slot.h); the description with three pieces, longer than the container it holds, as a kernel allows; the
checkpoint; block 0; the superblock in the ring, which is what makes all of it so. Before that last block the phone starts
with the data volume as it was, after it with the larger one.
"""
import importlib.util
import os
import pickle
import struct
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
spec = importlib.util.spec_from_file_location('b2l_system_volume_tool', os.path.join(HERE, 'system-volume.py'))
s = importlib.util.module_from_spec(spec)
spec.loader.exec_module(s)
d = s.d

BS = 4096
PER_CHUNK = BS * 8
PER_CIB = (BS - 40) // 32
PER_MAP = (BS - 40) // 40
ROOT_LEFT = 4 << 20                     # what the HFS+ header says afterwards
PIECE = (d.ROOT2 + (16 << 20), d.ROOT2_END - d.ROOT2 - (16 << 20))
PHYSICAL, EPHEMERAL = 0x40000000, 0x80000000
T_NX, T_BTREE, T_SPACEMAN, T_CIB, T_FREE_QUEUE, T_CPMAP = 1, 2, 5, 7, 9, 0xc
NONE = 0xffff

mk_ = importlib.util.spec_from_file_location('b2l_mkapfs_', os.path.join(HERE, 'mkapfs.py'))
mk = importlib.util.module_from_spec(mk_)
mk_.loader.exec_module(mk)


def sealed(obj, oid, xid, otype, subtype=0):
    b = bytearray(obj)
    struct.pack_into('<QQII', b, 8, oid, xid, otype, subtype)
    struct.pack_into('<Q', b, 0, mk.fletcher64(b))
    return bytes(b)


def refuse(what):
    raise SystemExit('this container is not grown: ' + what)


def grow(c, total):
    """The container C (apfs.py's) made of TOTAL blocks: parts to write one after the other, each [(block, bytes)]"""
    nx, old = c.nx, c.nx['block_count']
    xid = c.xid + 1
    if c.block_size != BS or total <= old or nx['next_xid'] != xid:
        refuse('a block size, a size or a transaction that was not expected')

    # the live checkpoint's objects, in their order
    objects = []
    for i in range(nx['xp_desc_len'] - 1):
        b = c.blocks.get(nx['xp_desc_base'] + (nx['xp_desc_index'] + i) % nx['xp_desc_blocks'])
        for k in range(struct.unpack_from('<I', b, 36)[0]):
            t, st, size, _p, _fs, oid, at = struct.unpack_from('<IIIIQQQ', b, 40 + 40 * k)
            objects.append((oid, t, st, bytes(c.blocks.raw(at, size // BS))))
    held = {o[0]: o[3] for o in objects}
    if len(held) != len(objects) or nx['spaceman_oid'] not in held:
        refuse('its checkpoint does not read')
    sm = bytearray(held[nx['spaceman_oid']])
    blocks, chunks, cibs, cabs, free, cib_at = struct.unpack_from('<QQIIQI', sm, 48)
    _f, _m, ip_blocks, bm_size, ring, ring_at, pool_at = struct.unpack_from('<IIQIIQQ', sm, 144)
    if blocks != old or cabs or struct.unpack_from('<Q', sm, 96)[0]:
        refuse('its space manager is of a kind not known here')

    # the nodes of the internal pool's own free queue: what it holds are blocks of the old pool
    dropped, todo = set(), [struct.unpack_from('<Q', sm, 208)[0]]
    pool_queue = todo[0]
    while todo:
        o = todo.pop()
        dropped.add(o)
        b = held[o]
        flags, _level, keys = struct.unpack_from('<HHI', b, 32)
        toc, toclen = struct.unpack_from('<HH', b, 40)
        end = BS - (40 if flags & 1 else 0)
        if not flags & 2:
            todo += [struct.unpack_from('<Q', b, end - struct.unpack_from('<HH', b, 56 + toc + 4 * i)[1])[0] for i in range(keys)]

    # its chunks: how many blocks of each are taken
    maps, at_chunk = {}, 0
    for i in range(cibs):
        b = c.blocks.get(struct.unpack_from('<Q', sm, cib_at + 8 * i)[0])
        for k in range(struct.unpack_from('<I', b, 36)[0]):
            _x, first, n, nfree, bitmap = struct.unpack_from('<QQIIQ', b, 40 + 32 * k)
            if first != at_chunk * PER_CHUNK or n != min(PER_CHUNK, old - first):
                refuse('chunk %d is not where it should be' % at_chunk)
            bits = int.from_bytes(c.blocks.raw(bitmap), 'little') if bitmap else 0
            if bits >> n or n - bin(bits).count('1') != nfree:
                refuse('chunk %d does not have the blocks free it says' % at_chunk)
            if bits:
                maps[at_chunk] = bits
            at_chunk += 1
    if at_chunk != chunks:
        refuse('chunks are missing')

    # the new pool and its bitmaps' ring, at the start of what is new
    new_chunks = mk.div_up(total, PER_CHUNK)
    new_cibs = mk.div_up(new_chunks, PER_CIB)
    new_ip = 3 * (new_chunks + new_cibs)
    if mk.div_up(new_ip, PER_CHUNK) != bm_size or bm_size != 1 or ring != 16 or new_cibs > (BS - 40) // 8 or \
            cib_at + 8 * new_cibs > len(sm):
        refuse('its space manager has no room for so many chunks')
    new_ring, new_pool = old, old + ring
    if new_pool + new_ip > total:
        refuse('too little to grow by')

    def mark(at, n, taken):
        while n:
            k, bit = divmod(at, PER_CHUNK)
            run = min(n, PER_CHUNK - bit)
            mask = ((1 << run) - 1) << bit
            if maps.get(k, 0) & mask != (0 if taken else mask):
                refuse('blocks %d+%d are not as they should be' % (at, run))
            maps[k] = maps.get(k, 0) ^ mask
            at, n = at + run, n - run

    mark(new_ring, ring + new_ip, True)
    mark(ring_at, ring, False)
    mark(pool_at, ip_blocks, False)

    space, used, new_free = [], 0, 0
    where = {}
    for k in sorted(maps):
        where[k] = new_pool + used
        space.append((where[k], maps[k].to_bytes(BS, 'little')))
        used += 1
    cib_base = new_pool + used
    for i in range(new_cibs):
        b = bytearray(BS)
        n = min(PER_CIB, new_chunks - i * PER_CIB)
        struct.pack_into('<II', b, 32, i, n)
        for j in range(n):
            k = i * PER_CIB + j
            size = min(PER_CHUNK, total - k * PER_CHUNK)
            nfree = size - bin(maps.get(k, 0)).count('1')
            new_free += nfree
            struct.pack_into('<QQIIQ', b, 40 + 32 * j, xid, k * PER_CHUNK, size, nfree, where.get(k, 0))
        space.append((cib_base + i, sealed(b, cib_base + i, xid, PHYSICAL | T_CIB)))
        used += 1
    if new_free != free + total - old - new_ip + ip_blocks:
        refuse('the free blocks do not add up')
    space.append((new_ring, ((1 << used) - 1).to_bytes(BS, 'little')))
    space += [(new_ring + i, bytes(BS)) for i in range(1, ring)]

    # the space manager
    struct.pack_into('<QQIIQI', sm, 48, total, new_chunks, new_cibs, 0, new_free, cib_at)
    struct.pack_into('<QIIQQ', sm, 152, new_ip, bm_size, ring, new_ring, new_pool)
    struct.pack_into('<QQQH', sm, 200, 0, pool_queue, 0, max(mk.ip_fq_node_limit(new_chunks), struct.unpack_from('<H', sm, 224)[0]))
    struct.pack_into('<H', sm, 264, max(mk.main_fq_node_limit(total), struct.unpack_from('<H', sm, 264)[0]))
    _head, _tail, xid_off, slot_off, next_off = struct.unpack_from('<HHIII', sm, 320)
    struct.pack_into('<HH', sm, 320, 1, ring - 1)
    struct.pack_into('<Q', sm, xid_off, xid)
    struct.pack_into('<H', sm, slot_off, 0)
    for i in range(ring):
        struct.pack_into('<H', sm, next_off + 2 * i, i + 1 if 0 < i < ring - 1 else NONE)
    for i in range(new_cibs):
        struct.pack_into('<Q', sm, cib_at + 8 * i, cib_base + i)

    # the checkpoint: every object again, the pool's queue empty
    empty = bytearray(BS)
    toc = ((BS - 56) // (16 + 8 + 4)) * 4
    struct.pack_into('<HHI', empty, 32, mk.BTNODE_ROOT | mk.BTNODE_LEAF | mk.BTNODE_FIXED, 0, 0)
    struct.pack_into('<HHHHHHHH', empty, 40, 0, toc, 0, BS - 56 - toc - 40, mk.BTOFF_INVALID, 0, mk.BTOFF_INVALID, 0)
    struct.pack_into('<IIIIIIQQ', empty, BS - 40, mk.BTREE_EPHEMERAL | mk.BTREE_ALLOW_GHOSTS, BS, 16, 8, 16, 8, 0, 1)
    out = []
    for oid, t, st, body in objects:
        if oid == pool_queue:
            body = empty
        elif oid in dropped:
            continue
        elif oid == nx['spaceman_oid']:
            body = sm
        out.append((oid, t, st, sealed(body, oid, xid, t, st)))
    if sum(len(o[3]) for o in out) // BS * 2 + nx['xp_data_len'] > nx['xp_data_blocks'] or \
            mk.div_up(len(out), PER_MAP) + 1 + nx['xp_desc_len'] > nx['xp_desc_blocks']:
        refuse('no room in its checkpoints\' rings')
    checkpoint, listed, at, length = [], [], nx['xp_data_next'], 0
    for oid, t, st, body in out:
        n = len(body) // BS
        if at + n > nx['xp_data_blocks']:       # (none is split over the ring's end)
            length += nx['xp_data_blocks'] - at
            at = 0
        checkpoint.append((nx['xp_data_base'] + at, body))
        listed.append((t, st, len(body), oid, nx['xp_data_base'] + at))
        at, length = at + n, length + n
    desc, first = nx['xp_desc_next'], nx['xp_desc_next']
    for i in range(0, len(listed), PER_MAP):
        b, part = bytearray(BS), listed[i:i + PER_MAP]
        struct.pack_into('<II', b, 32, 1 if i + PER_MAP >= len(listed) else 0, len(part))
        for j, (t, st, size, oid, pa) in enumerate(part):
            struct.pack_into('<IIIIQQQ', b, 40 + 40 * j, t, st, size, 0, 0, oid, pa)
        checkpoint.append((nx['xp_desc_base'] + desc, sealed(b, nx['xp_desc_base'] + desc, xid, PHYSICAL | T_CPMAP)))
        desc = (desc + 1) % nx['xp_desc_blocks']
    b = bytearray(c.sb)
    struct.pack_into('<Q', b, 40, total)
    struct.pack_into('<Q', b, 96, xid + 1)
    struct.pack_into('<IIIIII', b, 128, (desc + 1) % nx['xp_desc_blocks'], at % nx['xp_data_blocks'], first,
                     mk.div_up(len(listed), PER_MAP) + 1, nx['xp_data_next'], length)
    b = sealed(b, 1, xid, EPHEMERAL | T_NX)
    return [space, checkpoint, [(0, b)], [(nx['xp_desc_base'] + desc, b)]]


class Longer(s.Layered):
    """A container with room after it that is not there yet: what is read of it unwritten is a mistake"""
    def __init__(self, below, size):
        super().__init__(below)
        self.first, self.size = below.size, size

    def read(self, off, n):
        for b in range(max(off, self.first) // BS, (off + n + BS - 1) // BS):
            assert b in self.over, 'block %d read, and never written' % b
        return super().read(off, n)


def tried(below, total):
    """The container over image BELOW made of TOTAL blocks, and all that can be said against it: the parts, free before, after"""
    _m, c, v = d.open_volume(below)
    wrong, free = d.blocks_of(c)
    if wrong:
        raise SystemExit('the data volume is not in order as it is: ' + '; '.join(wrong[:5]))
    before, place, uuid = s.records(v), s.kept(v), c.nx['uuid']
    parts = grow(c, total)
    old = c.nx['block_count']
    if any(at < old for at, _ in parts[0]):
        raise SystemExit('the first part would write over what is there')
    image = Longer(below, total * BS)
    for n, part in enumerate(parts):
        if n == len(parts) - 2:                 # everything but the superblock: still the container of before
            _m, c, _v = d.open_volume(image)
            if c.nx['block_count'] != old or d.blocks_of(c) != ([], free):
                raise SystemExit('it would not be as before until the end')
        for at, x in part:
            image.write(at * BS, x)
    _m, c, v = d.open_volume(image)
    wrong, after = d.blocks_of(c)
    if wrong:
        raise SystemExit('the data volume would not be in order: ' + '; '.join(wrong[:5]))
    if c.nx['block_count'] != total or c.nx['uuid'] != uuid or s.records(v) != before or s.kept(v) != place:
        raise SystemExit('more changed than it should')
    return parts, free, after


# ---------------------------------------------------------------- on the phone

def small_header(h):
    """The HFS+ volume header H (512 bytes) of a volume of 4 MiB: what else it says stays"""
    size, blocks = struct.unpack_from('>II', h, 40)
    if h[:2] not in (b'H+', b'HX') or ROOT_LEFT % size or size * blocks <= ROOT_LEFT:
        raise SystemExit('the second root is not an HFS+ volume to make small')
    b = bytearray(h)
    struct.pack_into('>II', b, 44, ROOT_LEFT // size, 0)
    return bytes(b)


def there(phone):
    """The data volume and the pieces it will have; the system must start from its APFS volume, or this would remove it"""
    place = s.check(phone)                          # (refuses where the old root is small already)
    data = d.PhoneData(phone)
    said = s.pieces_said(phone.read(s.SYSTEM_AT, BS))
    if not place or said != place or phone.read(d.SELECTOR, 16) != b'B2L-ROOT-SLOT=1\n':
        raise SystemExit('iOS starts from the HFS+ root: it stays')
    pieces = data.pieces + [PIECE]
    if len(pieces) > s.PIECES or data.pieces != d.pieces_of(phone.size):
        raise SystemExit('the data volume is not in the two pieces it was made of')
    return data, pieces


def try_(work, copier):
    phone = d.Phone()
    phone.CHUNK, phone.work = BS, work
    phone.cache = type('Kept', (dict,), {'clear': lambda self: None})()
    data, pieces = there(phone)
    begun = time.time()
    s.copier_there(phone, copier)
    m, c, v = d.open_volume(data)
    s.ahead(phone, data, m, v)
    print('%d MiB of the trees read in %d s' % (len(phone.cache) >> 8, time.time() - begun), flush=True)
    total = sum(n for _, n in pieces) // BS
    parts, free, after = tried(data, total)
    phone.sh('rm -f /tmp/b2l-copy /tmp/b2l-copies.bin')
    with open(os.path.join(work, 'grow.pkl'), 'wb') as f:
        pickle.dump({'parts': parts, 'pieces': data.pieces, 'xid': c.xid, 'header': phone.read(d.ROOT2 + 1024, 512)}, f, 4)
    print('from %.2f to %.2f GiB, free from %.2f to %.2f GiB; %d blocks to write; every block accounted for, before and after; %d s' % (
        data.size / d.GIB, total * BS / d.GIB, free * BS / d.GIB, after * BS / d.GIB, sum(len(x) // BS for p in parts for _, x in p),
        time.time() - begun))


def push(work):
    with open(os.path.join(work, 'grow.pkl'), 'rb') as f:
        g = pickle.load(f)
    phone = d.Phone()
    phone.work = work
    data, pieces = there(phone)
    _m, c, _v = d.open_volume(data)
    header = phone.read(d.ROOT2 + 1024, 512)
    if data.pieces != g['pieces'] or c.xid != g['xid'] or header != g['header']:
        raise SystemExit('iOS has run since: try again')
    own = [(s.to_partition(at * BS + i, pieces) // BS, x[i:i + BS]) for part in g['parts'][:1] for at, x in part for i in range(0, len(x), BS)]
    rest = [[(s.to_partition(at * BS + i, pieces) // BS, x[i:i + BS]) for at, x in part for i in range(0, len(x), BS)] for part in g['parts'][1:]]
    head = bytearray(phone.read(d.ROOT2, BS))
    head[1024:1536] = small_header(header)
    steps = [('the new pool, in the old root', own), ('the old root\'s header', [(d.ROOT2 // BS, bytes(head))]),
             ('the description of three pieces', [(d.DATA_AT // BS, d.description(pieces))]),
             ('the checkpoint', rest[0]), ('block 0', rest[1]), ('the superblock', rest[2])]
    allowed = {at for _w, part in steps for at, _ in part}
    lo, hi = PIECE[0] // BS, (PIECE[0] + PIECE[1]) // BS
    if any(not lo <= at < hi for at, _ in own):
        raise SystemExit('a block of the pool out of its place')
    with open(os.path.join(work, 'grow-before.pkl'), 'wb') as f:
        pickle.dump([(at, phone.read(at * BS, BS)) for _w, part in steps for at, _ in part], f, 4)
    for what, part in steps:
        d.write(phone, work, part, lambda _phone, at, n: all(at + i in allowed for i in range(n)))
        phone.sh('sync; echo 3 > /proc/sys/vm/drop_caches')
        phone.cache.clear()
        for at, x in part:
            if phone.read(at * BS, BS) != x:
                raise SystemExit('%s: not on the flash as sent; the data volume is %s' % (what, 'as it was' if what != 'the superblock' else 'to be looked at'))
        print('%s: %d blocks written and read back' % (what, len(part)), flush=True)
    phone = d.Phone()
    data = d.PhoneData(phone)
    _m, c, v = d.open_volume(data)
    if data.pieces != pieces or c.nx['block_count'] * BS != data.size or not s.kept(v):
        raise SystemExit('the data volume is not as it should be')
    print('VOLUME-GROWN')


def main(a):
    sys.stdout.reconfigure(errors='backslashreplace')
    if a[:1] == ['try'] and len(a) == 3:
        try_(a[1], a[2])
    elif a[:1] == ['push'] and len(a) == 2:
        push(a[1])
    elif a == ['check']:
        s.check(d.Phone(), True)
    else:
        raise SystemExit(__doc__)


if __name__ == '__main__':
    main(sys.argv[1:])
