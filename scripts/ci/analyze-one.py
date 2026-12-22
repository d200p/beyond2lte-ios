#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""analyze-one.py CLANG ARGUMENT...: called by the compiler wrapper of build-kernel.sh, beside the
real compilation, when B2L_ANALYZE names a folder. The kernel is compiled without warnings and most
drivers of the port only compile with XNU's own headers: here each of them goes once through clang's
static analyzer and once through the warnings that find real mistakes. The report of a file goes to
B2L_ANALYZE/NAME.txt; the build does not depend on what it says."""
import os
import re
import subprocess
import sys
from pathlib import Path

CHECKS = ("core,unix,cplusplus,security.FloatLoopCounter,security.insecureAPI.UncheckedReturn,security.ArrayBound,"
          "alpha.unix.cstring.OutOfBounds,alpha.core.SizeofPtr")
WARNINGS = ["uninitialized", "sometimes-uninitialized", "conditional-uninitialized", "return-type", "format", "int-conversion",
            "incompatible-pointer-types", "implicit-function-declaration", "implicit-fallthrough", "sizeof-pointer-memaccess",
            "sizeof-array-argument", "sizeof-array-div", "tautological-compare", "tautological-overlap-compare",
            "tautological-unsigned-zero-compare", "constant-conversion", "shift-overflow", "shift-count-overflow",
            "shift-count-negative", "array-bounds", "logical-op-parentheses", "logical-not-parentheses", "parentheses", "self-assign",
            "unsequenced", "unused-value", "unused-result", "dangling", "return-stack-address", "delete-non-virtual-dtor",
            "delete-abstract-non-virtual-dtor", "infinite-recursion", "memset-transposed-args", "string-compare", "enum-compare",
            "sign-compare", "shorten-64-to-32", "frame-larger-than=6144"]


def ours(name):
    return re.match(r"(b2l_|B2L|hakios)[A-Za-z0-9_.]*\.(c|cpp)$", name) is not None


def main():
    clang, given = sys.argv[1], sys.argv[2:]
    sources = [a for a in given if ours(os.path.basename(a))]
    if len(sources) != 1:
        return
    kept, skip = [], False
    for a in given:
        if skip:
            skip = False
        elif a in ("-o", "-MF", "-MT", "-MQ", "-MJ"):
            skip = True
        elif a in ("-c", "-w", "-MD", "-MMD", "-MP") or a.startswith(("-W", "-flto", "-Rpass")):
            pass
        else:
            kept.append(a)
    report = ""
    for title, more in (
            ("analyzer", ["--analyze", "-Wno-everything", "-Xclang", "-analyzer-output=text", "-Xclang", "-analyzer-checker=" + CHECKS]),
            ("warnings", ["-fsyntax-only", "-ferror-limit=0", "-Wno-everything", *("-W" + w for w in WARNINGS)])):
        try:
            done = subprocess.run([clang, *kept, *more], capture_output=True, text=True, errors="replace", timeout=400)
            report += "== %s: exit %d\n%s\n" % (title, done.returncode, done.stderr)
        except (subprocess.TimeoutExpired, OSError) as e:
            report += "== %s: %s\n" % (title, type(e).__name__)
    folder = Path(os.environ["B2L_ANALYZE"])
    folder.mkdir(parents=True, exist_ok=True)
    (folder / (os.path.basename(sources[0]) + ".txt")).write_text(report, encoding="utf-8")


if __name__ == "__main__":
    main()
