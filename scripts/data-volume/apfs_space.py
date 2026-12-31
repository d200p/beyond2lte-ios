# SPDX-License-Identifier: MIT
"""Every block of an APFS container counted: what its trees use against what its space manager says is used.

space(container) (apfs.py's Container) returns a list of what does not agree -- empty when all does -- and the number of
free blocks. Not Apple's fsck_apfs, which tests/test_apfs_volume.py asks too where there is one; this one runs anywhere.
"""
import struct
import sys

B2L_SHARED = 1 << 62            # (apfs_format.h, APFS_INCOMPAT_B2L_SHARED)


def space(c):
    bs, nx = c.block_size, c.nx
    total = nx['block_count']
    used, wrong = bytearray(total), []

    def mark(at, n, what):
        if at < 0 or at + n > total:
            wrong.append('%s: blocks %d+%d past the end' % (what, at, n))
            return
        if used.find(1, at, at + n) >= 0:
            wrong.append('%s: blocks %d+%d are something else\'s too' % (what, at, n))
        used[at:at + n] = b'\1' * n

    def nodes(tree, what):
        mark(tree.root_addr, 1, what)
        todo, count = [tree.root], 1
        while todo:
            node = todo.pop()
            if node.is_leaf:
                continue
            for i in range(node.nkeys):
                child = tree.child(node, i)
                mark(child.addr, 1, what)
                count += 1
                todo.append(child)
        if tree.node_count != count:
            wrong.append('%s: %d nodes, its root says %d' % (what, count, tree.node_count))

    # the live checkpoint: its maps say where the ephemeral objects are
    where = {}
    for i in range(nx['xp_desc_len'] - 1):
        b = c.blocks.get(nx['xp_desc_base'] + (nx['xp_desc_index'] + i) % nx['xp_desc_blocks'])
        for k in range(struct.unpack_from('<I', b, 36)[0]):
            _t, _s, size, _p, _fs, oid, at = struct.unpack_from('<IIIIQQQ', b, 40 + 40 * k)
            where[oid] = (at, size)
    at, size = where[nx['spaceman_oid']]
    sm = c.blocks.raw(at, size // bs)
    blocks, chunks, cibs, cabs, free, cib_at = struct.unpack_from('<QQIIQI', sm, 48)
    _f, _m, ip_blocks, ip_bm_size, ip_ring, ip_bm_base, ip_base = struct.unpack_from('<IIQIIQQ', sm, 144)
    if blocks != total or cabs:
        wrong.append('the space manager is of another container')

    def queue(q):
        count, oid, _oldest, limit = struct.unpack_from('<QQQH', sm, 200 + 40 * q)
        out, seen, todo = [], 0, [oid] if oid else []
        while todo:
            b = c.blocks.get(where[todo.pop()][0])
            seen += 1
            flags, _level, keys = struct.unpack_from('<HHI', b, 32)
            toc, toclen = struct.unpack_from('<HH', b, 40)
            end = bs - (40 if flags & 1 else 0)
            for i in range(keys):
                k, v = struct.unpack_from('<HH', b, 56 + toc + 4 * i)
                xid, pa = struct.unpack_from('<QQ', b, 56 + toc + toclen + k)
                val = 1 if v == 0xffff else struct.unpack_from('<Q', b, end - v)[0]
                if flags & 2:
                    out.append((xid, pa, val))
                else:
                    todo.append(val)
        if sum(n for _, _, n in out) != count:
            wrong.append('free queue %d holds %d blocks, the space manager says %d' % (q, sum(n for _, _, n in out), count))
        if limit and seen > limit:
            wrong.append('free queue %d has %d nodes, it may have %d' % (q, seen, limit))
        return out

    mark(0, 1, 'block 0')
    mark(nx['xp_desc_base'], nx['xp_desc_blocks'], 'the checkpoint descriptors')
    mark(nx['xp_data_base'], nx['xp_data_blocks'], 'the checkpoint data')
    mark(ip_bm_base, ip_ring, 'the internal pool\'s bitmaps')
    mark(ip_base, ip_blocks, 'the internal pool')
    mark(nx['omap_oid'], 1, 'the container\'s object map')
    nodes(c.omap.tree, 'the container\'s object map')
    m = sys.modules[type(c).__module__]
    for v in c.volumes():
        what = 'volume ' + v.volname
        mark(v.addr, 1, what)
        mark(v.omap_oid, 1, what)
        nodes(v.omap.tree, what + ', its object map')
        nodes(v.tree, what + ', its files')
        refs = m.Btree(c.blocks, v.extentref_tree_oid, name='extents')
        nodes(refs, what + ', its extents')
        nodes(m.Btree(c.blocks, v.snap_meta_tree_oid, name='snapshots'), what + ', its snapshots')
        # who names each run of blocks, taken off how many its record says: nothing is left of it anywhere (a clone's blocks
        # are named by two files or more, and counted so: round 176, on a volume that says it has such)
        edges, most = {}, 1
        for k, val in refs.iter_all():
            pa = struct.unpack_from('<Q', k, 0)[0] & m.OBJ_ID_MASK
            n = struct.unpack_from('<Q', val, 0)[0] & m.OBJ_ID_MASK
            count = struct.unpack_from('<i', val, 16)[0]
            if count < 1:
                wrong.append('%s: blocks %d+%d have %d users' % (what, pa, n, count))
            most = max(most, count)
            edges[pa] = edges.get(pa, 0) + count
            edges[pa + n] = edges.get(pa + n, 0) - count
            mark(pa, n, what + ', a file\'s blocks')
        for k, val in v.tree.iter_all():
            if struct.unpack_from('<Q', k, 0)[0] >> m.OBJ_TYPE_SHIFT == m.TYPE_FILE_EXTENT:
                n, pa = struct.unpack_from('<QQ', val, 0)
                if pa:
                    n = (n & m.J_FILE_EXTENT_LEN_MASK) // bs
                    edges[pa] = edges.get(pa, 0) - 1
                    edges[pa + n] = edges.get(pa + n, 0) + 1
        at, off = 0, 0
        for pa in sorted(edges):
            if off:
                wrong.append('%s: blocks %d+%d: %s users counted than files name them' % (
                    what, at, pa - at, '%d %s' % (abs(off), 'more' if off > 0 else 'fewer')))
            at, off = pa, off + edges[pa]
        if most > 1 and not v.incompat & B2L_SHARED:
            wrong.append('%s: files share blocks, and it does not say so' % what)
    for _xid, pa, n in queue(1):
        mark(pa, n, 'the queue of freed blocks')

    # the pool's own bitmap: what the chunks point at, and what its queue holds
    pool = bytearray(ip_blocks)
    seen_free, chunk = 0, 0
    per = bs * 8
    for i in range(cibs):
        at = struct.unpack_from('<Q', sm, cib_at + 8 * i)[0]
        pool[at - ip_base] = 1
        b = c.blocks.get(at)
        for k in range(struct.unpack_from('<I', b, 36)[0]):
            _xid, first, n, nfree, bitmap = struct.unpack_from('<QQIIQ', b, 40 + 32 * k)
            part = used[first:first + n]
            if first != chunk * per:
                wrong.append('chunk %d is not where it should be' % chunk)
            if bitmap:
                if pool[bitmap - ip_base]:
                    wrong.append('chunk %d: its bitmap is another\'s too' % chunk)
                pool[bitmap - ip_base] = 1
                says = c.blocks.raw(bitmap)
            else:
                says = bytes(bs)
            is_ = int(part[::-1].translate(bytes([48, 49]) + bytes(254)).decode() or '0', 2).to_bytes(bs, 'little')
            if is_ != says:
                a, d = int.from_bytes(is_, 'little'), int.from_bytes(says, 'little')
                wrong.append('chunk %d: %d blocks used and said free, %d said used and nobody\'s' % (
                    chunk, bin(a & ~d).count('1'), bin(d & ~a).count('1')))
            if nfree != n - part.count(1):
                wrong.append('chunk %d: %d blocks free, it says %d' % (chunk, n - part.count(1), nfree))
            seen_free += nfree
            chunk += 1
    if chunk != chunks or seen_free != free:
        wrong.append('%d chunks with %d blocks free, the space manager says %d and %d' % (chunk, seen_free, chunks, free))
    for _xid, pa, n in queue(0):
        for a in range(pa, pa + n):
            pool[a - ip_base] = 1
    ip_bits = b''
    bm_at = struct.unpack_from('<HHIII', sm, 320)[3]
    for i in range(ip_bm_size):
        ip_bits += c.blocks.raw(ip_bm_base + struct.unpack_from('<H', sm, bm_at + 2 * i)[0])
    said = bytes((ip_bits[i >> 3] >> (i & 7)) & 1 for i in range(ip_blocks))
    if said != bytes(pool):
        wrong.append('the internal pool: %d blocks used, %d said so' % (pool.count(1), said.count(1)))
    return wrong, free
