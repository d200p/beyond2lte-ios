#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""A patch which makes a function of XNU come back while it is still declared noreturn stops the build (round 157).

Build 151 had one: the kernel served a cache instruction of EL0 and then raised the error all the same, because the
compiler had thrown the way back away. It said so, but the kernel is compiled with -w. The compiler wrapper of
scripts/build-kernel.sh, run here with a stand-in for ccache, turns that one warning into an error in the files the
patches touch, and leaves every other file's arguments as they are, so that ccache still knows them."""
import pathlib
import re
import shlex
import shutil
import subprocess
import tempfile

ROOT = pathlib.Path(__file__).resolve().parents[1]
BUILD = (ROOT / 'scripts/build-kernel.sh').read_text(encoding='utf-8')
CODE = '''
extern int served(void);
extern void triage(void);
static void trap(int);
void sync_trap(int c) { if (c == 1) { trap(c); return; } triage(); }
ATTRIBUTE
static void trap(int c) { int unused; (void)c; if (served()) return; triage(); __builtin_unreachable(); }
'''


def main():
    line = re.search(r'^  touched=.*$', BUILD, re.M)[0]
    body = re.search(r"<<'WRAPPER'\n(.*?)\nWRAPPER\n", BUILD, re.S)[1]
    shell = shutil.which('sh')
    assert shell and BUILD.index(line) < BUILD.index('echo "touched=\'$touched\'"') < BUILD.index("<<'WRAPPER'")
    assert r'\|' not in line, 'an alternation which only GNU sed knows'
    names = subprocess.run([shell, '-c', f'repo_root=$1\n{line.strip()}\nprintf %s "$touched"', 'sh', ROOT.as_posix()],
                           capture_output=True, text=True, check=True).stdout
    want = {m for p in (ROOT / 'patches').glob('*.patch')
            for m in re.findall(r'^\+\+\+ b/\S*/(\w+\.(?:c|cpp))$', p.read_text(encoding='utf-8'), re.M)}
    assert names.startswith(' ') and names.endswith(' ') and set(names.split()) == want, set(names.split()) ^ want
    assert {'sleh.c', 'kern_mman.c', 'arm_init.c'} <= want
    with tempfile.TemporaryDirectory() as work:
        work = pathlib.Path(work)

        def given(*arguments):
            script = f"touched='{names}'\nset -- {shlex.join(arguments)}\n{body}\nprintf '%s\\n' \"$@\"\n"
            r = subprocess.run([shell], input=script.encode(), capture_output=True, check=True, cwd=work)
            return r.stdout.decode().splitlines()

        def cached(name):               # round 171: never an assembler file, whose includes ccache does not look at
            script = f"touched='{names}'\nset -- -w -MJ x.json -c {name} -o x.o\n{body}\nprintf '%s' \"$cache\"\n"
            return subprocess.run([shell], input=script.encode(), capture_output=True, check=True, cwd=work).stdout.decode()

        assert [cached(n) for n in ('osfmk/arm64/locore.s', 'a/x.S', 'a/sleh.c', 'a/x.cpp', 'a/bits.c')] == ['', '', 'ccache', 'ccache', 'ccache']
        assert """printf 'exec $cache %s "$@"\\n' "$(xcrun""" in BUILD and 'exec ccache' not in BUILD

        def compiles(name):
            try:
                r = subprocess.run(['cc', *given('-w', '-O2', '-c', (work / name).as_posix(), '-o', (work / 'x.o').as_posix())],
                                   capture_output=True, text=True)
            except subprocess.CalledProcessError:
                return False
            assert '-Wunused' not in (r.stderr or '') and (r.returncode == 0 or 'noreturn' in r.stderr), (name, r.stderr)
            return r.returncode == 0

        assert given('-w', '-O2', '-MJ', 'x.json', '-c', 'a b/sleh.c', '-o', 'sleh.o') == [
            '-O2', '-c', 'a b/sleh.c', '-o', 'sleh.o', '-Wno-everything', '-Werror=invalid-noreturn']
        assert given('-w', '-O2', '-MJ', 'x.json', '-c', 'a/my_sleh.c', '-o', 'x.o') == ['-w', '-O2', '-c', 'a/my_sleh.c', '-o', 'x.o']
        for attribute, name, good in (('__attribute__((noreturn))', 'sleh.c', False), ('', 'sleh.c', True),
                                      ('__attribute__((noreturn))', 'other.c', True)):
            (work / name).write_text(CODE.replace('ATTRIBUTE', attribute))
            assert compiles(name) == good, (attribute, name)
    print(f'functions which come back though declared not to: an error in the {len(want)} files of XNU the patches touch: PASS')


if __name__ == '__main__':
    main()
