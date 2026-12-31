#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""The data volume's vnode layer (xnu-overlay/bsd/miscfs/apfs/apfs_rw.c) and the writer under it, on this computer: over
a model of the kernel (apfs_kernel_model.h), the cases of apfs_rw_test.c one by one -- each a way in which data were
lost, or the volume stopped -- and then programs at random in a volume that is often full, with crashes between.
Every volume left is read by scripts/data-volume, and each of its blocks accounted for.

  test_apfs_rw.py [FIRST SEED [HOW MANY]]     (other random runs than the usual ones)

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

CASES = ('cycle', 'names', 'full', 'late', 'lengths', 'discarded', 'ahead', 'packed', 'unpacked', 'tails', 'flush', 'races', 'appends', 'pieces', 'orphan', 'clone', 'shared', 'apart', 'settled',
         'refused', 'emptied', 'classes', 'swap', 'marks', 'spared', 'listed', 'deep')


def body():
    """apfs_rw.c without what only a real kernel can use: its headers, pathconf, the table of operations, statfs, the sysctl."""
    s = (DRIVER / 'apfs_rw.c').read_text(encoding='utf-8')
    s, n = re.subn(r'^#include .*$', '', s, flags=re.M)
    assert n > 10
    for first, after in (('static int\napfs_rw_pathconf(', '/* ---- extended attributes ---- */'),
                         ('#define VOPFUNC ', '/* ---- the mount ---- */'), ('int\napfs_rw_vfs_getattr(', None)):
        at = s.index(first)
        s = s[:at] + (s[s.index(after, at):] if after else '')
    return s


def build(folder):
    if os.environ.get('B2L_APFS_PROGRAMS'):
        return os.path.join(os.environ['B2L_APFS_PROGRAMS'], 'rwtest.exe')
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
    (shim / 'apfs_rw_body.h').write_text(body(), encoding='utf-8')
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
        Path(sys.argv[2]).write_text(body(), encoding='utf-8')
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
