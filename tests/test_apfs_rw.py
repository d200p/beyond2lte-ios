#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""The data volume's vnode layer (xnu-overlay/bsd/miscfs/apfs/apfs_rw.c) and the writer under it, on this computer: over
a model of the kernel (apfs_kernel_model.h), the cases of apfs_rw_test.c one by one -- each a way in which data were
lost, or the volume stopped -- and then programs at random in a volume that is often full, with crashes between.
Every volume left is read by scripts/data-volume, and each of its blocks accounted for.

  test_apfs_rw.py [FIRST SEED [HOW MANY]]     (other random runs than the usual ones)
  test_apfs_rw.py broken                      (the driver with each of BROKEN's faults: a case must find it)

Where cc is not a whole compiler: B2L_APFS_PROGRAMS is the folder with rwtest.exe in it, built beforehand from what
`test_apfs_rw.py --body FILE` writes.
"""
import importlib.util
import os
from pathlib import Path
import re
import shlex
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parent.parent
TOOLS = ROOT / 'scripts/data-volume'
DRIVER = ROOT / 'xnu-overlay/bsd/miscfs/apfs'
spec = importlib.util.spec_from_file_location('b2l_data_volume', TOOLS / 'data-volume.py')
d = importlib.util.module_from_spec(spec)
spec.loader.exec_module(d)

CASES = ('cycle', 'names', 'full', 'late', 'lengths', 'discarded', 'ahead', 'packed', 'unpacked', 'tails', 'flush', 'races', 'appends', 'pieces', 'orphan', 'clone', 'mapped', 'twins', 'shared', 'apart', 'settled',
         'refused', 'emptied', 'classes', 'vault', 'cuts', 'kinds', 'swap', 'marks', 'spared', 'listed', 'deep', 'sums')
# The driver as it must not be, each found by one case: (name, the case, what is there, what is put there, where if not in apfs_rw.c)
BROKEN = (
    ('links', 'sums', '(st.nlink > 1 && (', '(false && ('),
    ('packed', 'sums', 'st.alloced - st.sparse + blocks * 4096', 'st.alloced - st.sparse'),
    ('users', 'mapped', 'VATTR_RETURN(vap, va_clone_refcnt, users);', 'VATTR_RETURN(vap, va_clone_refcnt, 1);'),
    ('none', 'mapped', 'ap->a_data)->filled = 0;\n\t\treturn 0;\n\tcase RW_APFSIOC_PURGEABLE_TAGGED', 'ap->a_data)->filled += 0;\n\t\treturn 0;\n\tcase RW_APFSIOC_PURGEABLE_TAGGED'),
    ('unsent', 'twins', 'if (i == 0 && !rw_push_file(vp)) {', 'if (false) {'),
    ('before', 'twins', 'dl->offset = (off_t)at;', 'dl->offset = (off_t)at - 1;'),
    ('rest', 'ahead', 'now = VQ_IDLE_PURGE_NOTIFY;', 'now = 0;'),
    ('batch', 'sums', 's->next = APFS_COOKIE_FIRST;\n\t\twhile (error == 0 && more) {', 'while (error == 0 && more) {\n\t\t\ts->next = APFS_COOKIE_FIRST;'),
    # (round 179, files sealed under the unlock code)
    ('in the clear', 'vault', 'bufattr_setcpoff(buf_attr(ap->a_bp), B2L_SEAL_MARK ^ B2L_SEAL_FILES);', ''),
    ('mapped', 'vault', 'if (node->n_mapped || node->n_fixed != NULL) {\n\t\terror = EBUSY;', 'if (false) {\n\t\terror = EBUSY;'),
    ('before the code', 'vault', 'return protects ? rw_class_now(rm, st.pclass) : 0;', 'return 0;'),
    ('what was there', 'vault', 'for (uint32_t i = 0; i < runs && error == 0; i++) {', 'for (uint32_t i = 0; i < 0; i++) {'),
    ('the swap', 'kinds', 'bufattr_setcpoff(buf_attr(ap->a_bp), B2L_SEAL_MARK ^ B2L_SEAL_SWAP);', ''),
    ('compressed, and not known how', 'kinds', 'if (node->n_shut && (error = rw_late(vp)) != 0) {\n\t\t\treturn error;', 'if (false) {\n\t\t\treturn error;'),
    ('attributes', 'cuts', 'for (int swap = 0; swap < 2; swap++) {', 'for (int swap = 0; swap < 0; swap++) {', 'apfs_fsw.c'),
    ('the kind forgotten', 'cuts', 'sealed ? APFS_CRYPTO_B2L : 0 };', '0 };', 'apfs_fsw.c'),
)


def body(broken=None):
    """apfs_rw.c without what only a real kernel can use: its headers, pathconf, the table of operations, statfs, the sysctl."""
    s = (DRIVER / 'apfs_rw.c').read_text(encoding='utf-8')
    s, n = re.subn(r'^#include .*$', '', s, flags=re.M)
    assert n > 10
    if broken and len(broken) == 4:
        assert s.count(broken[2]) == 1, broken[0]
        s = s.replace(broken[2], broken[3])
    for first, after in (('static int\napfs_rw_pathconf(', '/* ---- extended attributes ---- */'),
                         ('#define VOPFUNC ', '/* ---- the mount ---- */'), ('int\napfs_rw_vfs_getattr(', None)):
        at = s.index(first)
        s = s[:at] + (s[s.index(after, at):] if after else '')
    return s


def source(name, broken, folder):
    """Where the driver's file NAME is: in FOLDER if that is the one that is BROKEN."""
    if not broken or len(broken) == 4 or broken[4] != name:
        return str(DRIVER / name)
    s = (DRIVER / name).read_text(encoding='utf-8')
    assert s.count(broken[2]) == 1, broken[0]
    Path(folder, name).write_text(s.replace(broken[2], broken[3]), encoding='utf-8')
    return os.path.join(folder, name)


def build(folder, broken=None):
    if os.environ.get('B2L_APFS_PROGRAMS'):
        return os.path.join(os.environ['B2L_APFS_PROGRAMS'], 'rwtest%s.exe' % ('-' + broken[0] if broken else ''))
    cc = shlex.split(os.environ.get('CC', 'cc'))
    shim = Path(folder, 'shim')
    for sub in ('openssl', 'x86', 'sys', 'vfs'):
        (shim / sub).mkdir(parents=True)
    (shim / 'openssl/sha.h').write_text('#include <CommonCrypto/CommonDigest.h>\n#define SHA256(d, n, out) CC_SHA256(d, (CC_LONG)(n), out)\n')
    for name in ('adler32_impl.h', 'decompress_impl.h', 'cpu_features.h'):
        (shim / 'x86' / name).write_text('/* none here */\n')
    # the kernel's Unicode: the test has a small one of its own
    (shim / 'sys/unicode.h').write_text(
        '#include <stdbool.h>\n#include <stddef.h>\n'
        'int utf8_normalizeOptCaseFoldAndHash(const char *, size_t, bool, void (*)(void *, size_t, void *), void *);\n'
        'int utf8_normalizeOptCaseFoldAndCompare(const char *, size_t, const char *, size_t, bool, bool *);\n')
    (shim / 'apfs_rw_body.h').write_text(body(broken), encoding='utf-8')
    flags = ['-std=gnu11', '-O2', '-g', '-w', '-I', str(shim), '-I', str(DRIVER), '-I', str(ROOT / 'tests'), '-I', str(ROOT / 'xnu-overlay/bsd/dev')]
    sanitize = ['-fsanitize=address,undefined', '-fno-sanitize-recover=undefined', '-fno-omit-frame-pointer']
    jobs, objects = [], []
    for name in ('node', 'w', 'bt', 'fsw', 'lib', 'zbitmap', 'deflate', 'unpack'):
        objects.append(os.path.join(folder, name + '.o'))
        jobs.append(subprocess.Popen(cc + flags + (['-DAPFS_HOST_UNICODE'] if name == 'lib' else []) +
                                     (sanitize if name != 'deflate' else []) +
                                     ['-c', source('apfs_%s.c' % name, broken, folder), '-o', objects[-1]]))
    if any([j.wait() for j in jobs]):
        raise SystemExit('the driver does not compile here')
    program = os.path.join(folder, 'rwtest')
    subprocess.run(cc + flags + sanitize + [str(ROOT / 'tests/apfs_rw_test.c')] + objects + ['-lz', '-o', program], check=True)
    return program


def sealed_files(m, v, case, more):
    """What the computer sees of a volume with sealed files (docs/vault.md): which they are, and never their bytes as if they were
    good. Without a vault nothing may say that there ever was one (None)."""
    shut = clear = 0
    for _path, _name, fid, dt in m.walk(v, m.ROOT_DIR_INO_NUM):
        i = v.inode(fid) if dt == 8 else None
        if i is None:
            continue
        for stream in [i.private_id] + [int.from_bytes(x[:8], 'little') for f, x in i.xattrs.values() if f & m.XATTR_DATA_STREAM]:
            kinds = [int.from_bytes(val[16:24], 'little') for _k, val in v.records(stream, m.TYPE_FILE_EXTENT)]
            if not v.encrypted:
                assert not any(kinds), (case, more, fid, kinds)
                continue
            assert set(kinds) <= {0, m.CRYPTO_B2L}, (case, more, fid, kinds)
            sealed, plain = v.encrypted_blocks(stream)
            assert not (plain if i.protection_class in (1, 2, 3, 7) else sealed), (case, more, fid, 'class %d' % i.protection_class, sealed, plain)
            try:
                v.read_stream(stream, 4096)
                assert not sealed
                clear += 1
            except m.Encrypted:
                assert sealed
                shut += 1
    if not v.encrypted:
        block = v.c.blocks.raw(v.addr, 1)
        assert not any(block[4096 - 256:]), (case, more)
        return None
    return shut, clear


def run(program, folder, case, blocks, *more):
    work = os.path.join(folder, '-'.join((case,) + more))
    os.mkdir(work)
    d.empty(blocks, work)
    r = subprocess.run([program, os.path.join(work, 'pack.bin'), os.path.join(work, 'map.bin'), str(blocks), case, *more],
                       capture_output=True, text=True)
    assert r.returncode == 0, (case, more, r.returncode, r.stdout, r.stderr[-3000:])
    m, c, v = d.open_volume(d.Pack(work))
    wrong, _free = d.blocks_of(c)
    sealed = sealed_files(m, v, case, more)
    c.close()
    assert not wrong, (case, more, wrong[:10])
    assert sealed is None or case == 'sealed', (case, more, sealed)
    for name in ('pack.bin', 'map.bin'):
        os.unlink(os.path.join(work, name))
    return r.stdout.strip() + ('; to the computer %d files and attributes are shut, %d open' % sealed if sealed else '')


def main():
    if sys.argv[1:2] == ['--body']:
        broken = [b for b in BROKEN if b[0] in sys.argv[3:]]
        Path(sys.argv[2]).write_text(body(broken[0] if broken else None), encoding='utf-8')
        return
    if sys.argv[1:2] == ['broken']:
        for broken in BROKEN:
            with tempfile.TemporaryDirectory() as folder:
                try:
                    run(build(folder, broken), folder, broken[1], 70000)
                except AssertionError as e:
                    assert 'apfs_rw_test.c:' in str(e.args[0]), e.args[0]   # (a CHECK that failed, not a program that fell over)
                    print('broken, %s: found by %s (%s)' % (broken[0], broken[1], str(e.args[0][-1]).strip()[-160:]))
                else:
                    raise SystemExit('broken, %s: not found by %s' % broken[:2])
        return
    first, count = [int(a) for a in sys.argv[1:3]] + [1, 6][len(sys.argv[1:3]):]
    with tempfile.TemporaryDirectory() as folder:
        program = build(folder)
        if not os.path.exists(program):
            raise SystemExit('no %s: see the top of this file' % program)
        if len(sys.argv) == 1:
            for case in CASES:
                run(program, folder, case, 90000 if case == 'pieces' else 70000)
                print('%s: passed' % case)
        for seed in range(first, first + count):
            for kind in ('random', 'synced', 'cloned', 'sealed'):   # (synced: with programs that keep a database, round 157; cloned: 176; sealed: 179)
                print('%s, seed %d: %s: passed' % (kind, seed, run(program, folder, kind, 70000 + seed % 5 * 6000, str(seed), '12')))


if __name__ == '__main__':
    main()
