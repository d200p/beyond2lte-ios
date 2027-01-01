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
         'refused', 'emptied', 'classes', 'swap', 'marks', 'spared', 'listed', 'deep', 'sums')
# The driver as it must not be, each found by one case: (name, the case, what is there, what is put there)
BROKEN = (
    ('links', 'sums', '(st.nlink > 1 && (', '(false && ('),
    ('packed', 'sums', 'st.alloced - st.sparse + blocks * 4096', 'st.alloced - st.sparse'),
    ('users', 'mapped', 'VATTR_RETURN(vap, va_clone_refcnt, users);', 'VATTR_RETURN(vap, va_clone_refcnt, 1);'),
    ('none', 'mapped', 'ap->a_data)->filled = 0;\n\t\treturn 0;\n\tcase RW_APFSIOC_PURGEABLE_TAGGED', 'ap->a_data)->filled += 0;\n\t\treturn 0;\n\tcase RW_APFSIOC_PURGEABLE_TAGGED'),
    ('unsent', 'twins', 'if (i == 0 && !rw_push_file(vp)) {', 'if (false) {'),
    ('before', 'twins', 'dl->offset = (off_t)at;', 'dl->offset = (off_t)at - 1;'),
    ('rest', 'ahead', 'now = VQ_IDLE_PURGE_NOTIFY;', 'now = 0;'),
    ('batch', 'sums', 's->next = APFS_COOKIE_FIRST;\n\t\twhile (error == 0 && more) {', 'while (error == 0 && more) {\n\t\t\ts->next = APFS_COOKIE_FIRST;'),
)


def body(broken=None):
    """apfs_rw.c without what only a real kernel can use: its headers, pathconf, the table of operations, statfs, the sysctl."""
    s = (DRIVER / 'apfs_rw.c').read_text(encoding='utf-8')
    s, n = re.subn(r'^#include .*$', '', s, flags=re.M)
    assert n > 10
    if broken:
        assert s.count(broken[2]) == 1, broken[0]
        s = s.replace(broken[2], broken[3])
    for first, after in (('static int\napfs_rw_pathconf(', '/* ---- extended attributes ---- */'),
                         ('#define VOPFUNC ', '/* ---- the mount ---- */'), ('int\napfs_rw_vfs_getattr(', None)):
        at = s.index(first)
        s = s[:at] + (s[s.index(after, at):] if after else '')
    return s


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
    flags = ['-std=gnu11', '-O2', '-g', '-w', '-I', str(shim), '-I', str(DRIVER), '-I', str(ROOT / 'tests')]
    sanitize = ['-fsanitize=address,undefined', '-fno-sanitize-recover=undefined', '-fno-omit-frame-pointer']
    jobs, objects = [], []
    for name in ('node', 'w', 'bt', 'fsw', 'lib', 'zbitmap', 'deflate', 'unpack'):
        objects.append(os.path.join(folder, name + '.o'))
        jobs.append(subprocess.Popen(cc + flags + (['-DAPFS_HOST_UNICODE'] if name == 'lib' else []) +
                                     (sanitize if name != 'deflate' else []) +
                                     ['-c', str(DRIVER / ('apfs_%s.c' % name)), '-o', objects[-1]]))
    if any([j.wait() for j in jobs]):
        raise SystemExit('the driver does not compile here')
    program = os.path.join(folder, 'rwtest')
    subprocess.run(cc + flags + sanitize + [str(ROOT / 'tests/apfs_rw_test.c')] + objects + ['-lz', '-o', program], check=True)
    return program


def run(program, folder, case, blocks, *more):
    work = os.path.join(folder, '-'.join((case,) + more))
    os.mkdir(work)
    d.empty(blocks, work)
    r = subprocess.run([program, os.path.join(work, 'pack.bin'), os.path.join(work, 'map.bin'), str(blocks), case, *more],
                       capture_output=True, text=True)
    assert r.returncode == 0, (case, more, r.returncode, r.stdout, r.stderr[-3000:])
    _m, c, _v = d.open_volume(d.Pack(work))
    wrong, _free = d.blocks_of(c)
    c.close()
    assert not wrong, (case, more, wrong[:10])
    for name in ('pack.bin', 'map.bin'):
        os.unlink(os.path.join(work, name))
    return r.stdout.strip()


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
            for kind in ('random', 'synced', 'cloned'):     # (synced: with programs that keep a database, round 157; cloned: 176)
                print('%s, seed %d: %s: passed' % (kind, seed, run(program, folder, kind, 70000 + seed % 5 * 6000, str(seed), '12')))


if __name__ == '__main__':
    main()
