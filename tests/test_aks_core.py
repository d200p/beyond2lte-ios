#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""The keystore's state answers and the keychain's key wrap (tests/test-aks-core.c), as one file so CI can run it."""
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
ARM = ROOT / 'xnu-overlay/iokit/Kernel/arm'

with tempfile.TemporaryDirectory() as temporary:
    work = Path(temporary)
    source = work / 'aks.c'
    source.write_text((ROOT / 'tests/test-aks-core.c').read_text().replace(
        '#include "b2l_aks_core.h"', (ARM / 'b2l_aks_core.c').read_text().replace(
            '#include "b2l_aks_core.h"', (ARM / 'b2l_aks_core.h').read_text())))
    subprocess.run(['clang', '-std=c11', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined',
                    str(source), '-o', str(work / 'aks')], check=True)
    subprocess.run([str(work / 'aks')], check=True)
print('keystore state, key wrap and unwrap at every length: PASS')
