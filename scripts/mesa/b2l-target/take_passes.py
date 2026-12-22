#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""b2l_mtl.c's scratch passes, and the function that holds Mesa's types, as one text.

They are static, in a file that needs iOS's SDK and a GPU; what runs them on a computer (b2l_pass_check.c with the real
Mesa, tests/test_scratch_stores.py with a stand-in) takes them from there, so that it is never a copy that is tested.

Usage: take_passes.py b2l_mtl.c OUTPUT"""
from pathlib import Path
import sys


def function(text, head):
    part = text[text.index(head):]
    return part[:part.index("\n}\n") + 3]


def take(text):
    passes = text[text.index("struct scratch_fold {"):text.index("/*\n * S10 port, M2c (boot 78): with the scratch choice settled")]
    return function(text, "static void\nhold_types(void)") + passes + function(text, "static void\nfold_scratch(nir_shader *nir")


if __name__ == "__main__":
    Path(sys.argv[2]).write_text(take(Path(sys.argv[1]).read_text(encoding="utf-8")), encoding="utf-8")
