#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""scripts/data-volume/grow-volume.py on this computer: a container the driver has used at random is made larger, by a
little and by as much as on the phone; every block is accounted for, every record is as it was, a power cut between any
two of its parts leaves the container of before, and the driver's writer goes on in the new space. Then the tool is
broken once in each rule: what it checks of itself, or this test, has to notice."""
import array
import importlib.util
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parent.parent
SOURCE = (ROOT / 'scripts/data-volume/grow-volume.py').read_text(encoding='utf-8')


def load(path, name):
    spec = importlib.util.spec_from_file_location(name, path)
    m = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(m)
    return m


g = load(ROOT / 'scripts/data-volume/grow-volume.py', 'b2l_grow')
rw = load(ROOT / 'tests/test_apfs_rw.py', 'b2l_test_rw')
vol = load(ROOT / 'tests/test_apfs_volume.py', 'b2l_test_volume')
d, s = g.d, g.s
BS = 4096


def used(program, folder, name, blocks, *more):
    """A container of BLOCKS the driver has worked in: files of all sizes, clones, freed blocks waiting in both queues"""
    work = os.path.join(folder, name)
    os.mkdir(work)
    d.empty(blocks, work)
    if more:
        r = subprocess.run([program, os.path.join(work, 'pack.bin'), os.path.join(work, 'map.bin'), str(blocks), *more], capture_output=True, text=True)
        assert r.returncode == 0, r.stderr[-2000:]
    return work


def written(below, parts, total, work):
    """The container with all the parts in it, as a pack the driver can open"""
    os.mkdir(work)
    table = array.array('I', [d.ABSENT]) * total
    over = {at + i: x[i * BS:(i + 1) * BS] for part in parts for at, x in part for i in range(len(x) // BS)}
    with open(os.path.join(work, 'pack.bin'), 'wb') as f:
        held = 0
        for b in range(total):
            x = over.get(b)
            if x is None:
                if b >= len(below.map) or below.map[b] == d.ABSENT:
                    continue
                x = below.read(b * BS, BS)
            if x == bytes(BS):
                table[b] = d.ZEROES
            else:
                table[b] = held
                held += 1
                f.write(x)
    with open(os.path.join(work, 'map.bin'), 'wb') as f:
        f.write(table.tobytes())
    return d.Pack(work)


def cuts(m, below, parts, total):
    """A power cut after any block but the last: the container of before, whole, for a reader and for the driver's writer"""
    image = m.Longer(below, total * BS)
    old, seen = below.size // BS, []
    order = [(n, at, x) for n, part in enumerate(parts) for at, x in part]
    for k, (n, at, x) in enumerate(order):
        if k in (0, len(parts[0]), len(order) - 3, len(order) - 2, len(order) - 1):
            # (what the kernel takes for the live superblock: the newest one in the ring; block 0 only says where the ring is)
            head = image.read(0, BS)
            count, base = struct.unpack_from('<I', head, 104)[0], struct.unpack_from('<Q', head, 112)[0]
            ring = [image.read((base + i) * BS, BS) for i in range(count)]
            live = max((x_ for x_ in ring if x_[32:36] == b'NXSB'), key=lambda x_: struct.unpack_from('<Q', x_, 16)[0])
            assert struct.unpack_from('<Q', live, 40)[0] == old, 'grown before its end'
            assert struct.unpack_from('<Q', head, 40)[0] in (old, total)
            seen.append(k)
        image.write(at * BS, x)
    return len(seen)


def headers():
    h = bytearray(512)
    h[0:4], h[16:20], h[104:112] = b'HX\0\5', b'made', b'selector'
    struct.pack_into('>III', h, 40, 4096, (48 << 30) // 4096, 77)
    small = g.small_header(bytes(h))
    assert d.hfs_size(small) == 4 << 20 and small[:40] == h[:40] and small[52:] == h[52:]
    assert struct.unpack_from('>III', small, 40) == (4096, 1024, 0)
    for bad in (small, bytes(512)):
        try:
            g.small_header(bad)
        except SystemExit:
            continue
        raise AssertionError('a header that is not the root\'s was made small')
    # the third piece as the kernel judges it (b2l_disk_read): not in the gap, not in the small root, not in the others
    pieces = d.pieces_of(119_000_000_000 // BS * BS) + [g.PIECE]
    assert g.PIECE[0] >= d.ROOT2 + (4 << 20) and g.PIECE[0] + g.PIECE[1] == d.ROOT2_END and g.PIECE[0] % BS == g.PIECE[1] % BS == 0
    spans = sorted((a, a + n) for a, n in pieces)
    assert all(a[1] <= b[0] for a, b in zip(spans, spans[1:])) and len(d.description(pieces)) == 4096


BROKEN = [      # (what, with what): the tool must refuse, or its check of the whole
    ('    mark(ring_at, ring, False)\n', ''),
    ('    mark(pool_at, ip_blocks, False)\n', ''),
    ('    mark(new_ring, ring + new_ip, True)\n', ''),
    ('new_free != free + total - old - new_ip + ip_blocks', 'False and new_free'),      # (alone it changes nothing: see EQUAL)
    ("((1 << used) - 1).to_bytes(BS, 'little')", "((1 << used + 1) - 1).to_bytes(BS, 'little')"),
    ("struct.pack_into('<QIIQQ', sm, 152, new_ip, bm_size, ring, new_ring, new_pool)", "struct.pack_into('<QIIQQ', sm, 152, new_ip, bm_size, ring, new_ring, pool_at)"),
    ('            body = empty\n', '            pass\n'),
    ("    struct.pack_into('<H', sm, slot_off, 0)\n", "    struct.pack_into('<H', sm, slot_off, 3)\n"),
    ("    struct.pack_into('<Q', b, 40, total)\n", ''),
    ("cib_at + 8 * i, cib_base + i)", "cib_at + 8 * i, cib_base + i + 1)"),
    ('return [space, checkpoint, [(0, b)], [(nx[\'xp_desc_base\'] + desc, b)]]', 'return [checkpoint, space, [(0, b)], [(nx[\'xp_desc_base\'] + desc, b)]]'),
]
EQUAL = {3}


def broken(folder, below, total):
    missed = []
    for i, (old, new) in enumerate(BROKEN):
        assert SOURCE.count(old) == 1, old
        path = os.path.join(ROOT, 'scripts/data-volume', 'grow-broken-%d.py' % os.getpid())     # (it finds its neighbours by its place)
        try:
            Path(path).write_text(SOURCE.replace(old, new), encoding='utf-8')
            m = load(path, 'b2l_grow_broken')
        finally:
            os.unlink(path)
        try:
            m.tried(below, total)
        except (SystemExit, AssertionError, KeyError, struct.error, Exception):
            if i in EQUAL:
                raise
            continue
        if i not in EQUAL:
            missed.append(old)
    assert not missed, missed


def main():
    headers()
    with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as folder:
        program = rw.build(os.path.join(folder, 'a')) if os.environ.get('B2L_APFS_PROGRAMS') else rw.build(folder)
        os.mkdir(os.path.join(folder, 'v'))
        keeper = vol.build(os.path.join(folder, 'v'))[2]
        for seed, kind, blocks, total in ((1, 'random', 70000, 70001 + 16 + 3 * 4 + 3), (2, 'cloned', 76000, 98304), (3, 'random', 98304, 300001),
                                          (4, 'synced', 82000, 5_000_000)):
            work = used(program, folder, '%s-%d' % (kind, seed), blocks, kind, str(seed), '8')
            below = d.Pack(work)
            parts, free, after = g.tried(below, total)
            cut = cuts(g, below, parts, total)
            image = written(below, parts, total, work + '-grown')
            # and the driver's writer in it: a transaction that takes most of what is free, the new space too
            want = min((after - 9000) // 32768 * 32768, 900_000)
            if want > 0:
                phases, runs, _f, _a = s.try_keep(image, keeper, want // 32768 * 32768, 0)
                assert blocks > total - 32768 or any(at + n > blocks for at, n in runs), 'nothing taken of the new space'
            print('%s, seed %d: %d blocks made %d, %d free then %d, %d blocks written, %d cuts looked at: passed' % (
                kind, seed, blocks, total, free, after, sum(len(x) // BS for p in parts for _, x in p), cut), flush=True)
            if seed == 2:
                broken(folder, below, total)
                print('%d variants broken on purpose caught' % (len(BROKEN) - len(EQUAL)), flush=True)
            for f in (below, image):
                f.close()
        # the driver itself in a container that has grown: its random programs, with crashes, from an empty one
        work = used(program, folder, 'empty', 70000)
        below = d.Pack(work)
        image = written(below, g.tried(below, 130000)[0], 130000, work + '-grown')
        image.close()
        below.close()
        r = subprocess.run([program, os.path.join(work + '-grown', 'pack.bin'), os.path.join(work + '-grown', 'map.bin'), '130000', 'random', '5', '12'],
                           capture_output=True, text=True)
        assert r.returncode == 0, r.stderr[-2000:]
        image = d.Pack(work + '-grown')
        _m, c, _v = d.open_volume(image)
        wrong, _free = d.blocks_of(c)
        image.close()
        assert not wrong and c.nx['block_count'] == 130000, wrong[:5]
        print('the driver in a grown container, %s: passed' % r.stdout.strip())


if __name__ == '__main__':
    main()
