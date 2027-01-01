#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""The phone's unlock code as iOS uses it (tests/test-code-engine.c): set, changed, removed, wrong ones and their waits, the
power cut in every write, damaged records, the way out, many at once; and that a phone without one answers as it did before."""
from pathlib import Path
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
ARM = ROOT / 'xnu-overlay/iokit/Kernel/arm'
FILES = ('b2l_aks_core.h', 'b2l_aks_core.c', 'b2l_code_aks.h', 'b2l_code.h', 'b2l_code_board.h', 'b2l_code_crypto.h', 'b2l_acm.h')
# 200,000 calls of what a phone without a code answers, given to b2l_aks_core.c as it was before there was a code (commit fd04f97)
DIGEST = 'dcf55ac6e01e3b1a8f8931fdb390069766719935b74ec070997e20fb0674cce8'


def run(work, change=None):
    for name in FILES:
        text = (ARM / name).read_text()
        if change and name == change[0]:
            assert text.count(change[1]) >= 1, change[1]
            text = text.replace(change[1], change[2], 1)
        (work / name).write_text(text)
    (work / 'test.c').write_text((ROOT / 'tests/test-code-engine.c').read_text())
    subprocess.run(['clang', '-std=c11', '-O2', '-Wall', '-Wextra', '-Wno-error' if change else '-Werror', '-Wno-unused-function', '-fsanitize=address,undefined',
                    '-I' + str(work), str(work / 'test.c'), '-lpthread', '-o', str(work / 'test')], check=True)
    return subprocess.run([str(work / 'test')], capture_output=True, text=True, timeout=300)


with tempfile.TemporaryDirectory() as temporary:
    work = Path(temporary)
    done = run(work)
    assert done.returncode == 0, done.stdout + done.stderr
    lines = done.stdout.split()
    assert lines == [DIGEST, DIGEST, 'done'], lines
    broken = [
        ('a wrong code that is counted after it was looked at', 'b2l_code.h', 'r->wrong = r->wrong < 1000 ? r->wrong + 1 : r->wrong;', ''),
        ('a start that ends the wait', 'b2l_code.h', 's->wait_until = board->seconds(board->ctx) + b2l_code_delay(s->now.wrong);', ''),
        ('the new record over the good one', 'b2l_code.h', 's->next = place ^ 1;', 's->next = place;'),
        ('the older of two records', 'b2l_code.h', 'r->number > s->now.number', 'r->number < s->now.number'),
        ('a lock that keeps the keys', 'b2l_code.h', 's->have[i] = false;', ''),
        ('an old code that is not asked for', 'b2l_code.h', 'answer = b2l_code_try(s, old, old_n, s->then_key);', 'answer = old != 0 && old_n < 999 ? B2L_CODE_DONE : B2L_CODE_BAD;'),
        ('an old item that no longer opens', 'b2l_code_aks.h', 'if (!b2l_code_wrapped(in, c->structure_input_size)) {', 'if (false) {'),
        ('a shut class that is said to be lost', 'b2l_code.h', 'if (number != 0 && number != of) {', 'if (!there) {'),
        ('a hold for who has not unlocked', 'b2l_code.h', 'yes = !s->locked;', 'yes = true;'),
        ('a context that has every code', 'b2l_code_aks.h', 'if (result == B2L_AKS_SUCCESS && named', 'if (named'),
        ('an app that tries codes', 'b2l_code_aks.h', 'if (!who->may) {                /*', 'if (false) {                /*'),
        ('a context that waits for who only looked it up', 'b2l_acm.h', '\t\tb2l_acm_end(a, c);\n\t\tbreak;', '\t\tif (c->lent[0] == 0) b2l_acm_end(a, c);\n\t\tbreak;'),
        ('a context that goes with its maker', 'b2l_acm.h', 'if (had && c->maker == 0 && !left) {', 'if (had && c->maker == 0) {'),
        ('the place of one whose maker is there', 'b2l_acm.h', 'if (c->maker == 0 && (oldest', 'if ((oldest'),
        ('the newest first', 'b2l_acm.h', 'c->made < oldest->made', 'c->made > oldest->made'),
        ('the files\' key by a class that needs no code', 'b2l_code_aks.h', '#define B2L_VAULT_CLASS 7u', '#define B2L_VAULT_CLASS 8u'),
        ('the way out that keeps the lock', 'b2l_code.h', 'b2l_code_fresh(s, r, false);', 'b2l_code_fresh(s, r, true);'),
    ]
    for what, name, old, new in broken:
        if run(work, (name, old, new)).returncode == 0:
            sys.exit('NOT CAUGHT: ' + what)
print('the unlock code: set, changed, removed, wrong ones, power cuts, damage, contexts, many at once; without one as before; '
      '%d broken ones caught: PASS' % len(broken))
