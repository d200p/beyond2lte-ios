#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 141: which of a development kernel's checks the loader takes out (docs/kernel-checks.md), and patch 0089."""
from pathlib import Path
import re
ROOT = Path(__file__).resolve().parents[1]
# osfmk/kern/debug.h, kf_override_flag_t
FLAGS = {"mappings": 0x4, "compressor": 0x20, "interrupts masked": 0x40, "device accesses": 0x100, "counters": 0x400, "assertions": 0x800,
    "freed pages": 0x1000, "preemption off": 0x10000, "holds of a process": 0x20000}
SERIAL, STACKSHOT, IO_TIMEOUT = 0x2, 0x10, 0x8000
loader = (ROOT / "uefi/XnuLoader/XnuLoader.c").read_text()
begin = loader.index("AsciiStrCpyS(Args->command_line")
text = re.sub(r"/\*.*?\*/", "", loader[begin:loader.index(");", loader.index("validation_disables="))], flags=re.S)
line = "".join(re.findall(r'"((?:[^"\\]|\\.)*)"', text))
masks = re.findall(r"validation_disables=(0x[0-9a-f]+)", line)
assert len(masks) == 1
mask = int(masks[0], 16)
assert mask == sum(FLAGS.values()), hex(mask)
# the console, the stackshots of a panic and the limits on a device that does not answer stay
assert not mask & (SERIAL | STACKSHOT | IO_TIMEOUT)
# a boot argument is read by static_if_boot_arg_uint64 too: small letters or digits, a space after it
assert re.search(r"validation_disables=0x[0-9a-f]+ ", line)
assert len(line) < 1024 - 1, len(line)
assert "%#x" % (mask - FLAGS["assertions"]) in loader, "the comment's other value keeps the assertions only"
doc = (ROOT / "docs/kernel-checks.md").read_text()
assert masks[0] in doc
for value in FLAGS.values():
    assert "`%#x`" % value in doc, hex(value)
# the instruction written over reaches the point of unification before its line is dropped from the instruction cache
patch = (ROOT / "patches/0089-b2l-static-branch-cache.patch").read_text()
order = [patch.index(x) for x in ("str     %w1", "dc      cvau", "dsb     ish", "ic      ivau")]
assert order == sorted(order) and patch.count("+++ b/") == 1 and "+++ b/osfmk/arm64/static_if.c" in patch
prepare = (ROOT / "scripts/prepare-xnu.sh").read_text()
assert prepare.count("0089-b2l-static-branch-cache.patch") == 1
# no assertion of ours does something that would be missed: with the assertions out, their conditions are not run
side = re.compile(r"\bassert\s*\(([^;]*)\);")
for path in sorted((ROOT / "xnu-overlay").rglob("*")):
    if path.suffix not in (".c", ".cpp", ".h"):
        continue
    for condition in side.findall(path.read_text(errors="replace")):
        assert not re.search(r"\+\+|--|(?<![=!<>])=(?!=)", condition), (path.name, condition)
print("a development kernel's checks: the mask, its place in the boot arguments, the caches, our own assertions PASS")
