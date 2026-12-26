#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 163 (boot 177): what the Metal library's methods (userspace/b2l-metal.c) say they give back is what their functions do.

-commitAndWaitUntilSubmitted answers yes or no in iOS; here it went to a function that answers nothing, and Core Animation
read a no out of a register nobody had written. Every method that class_addMethod is given: the first letter of its type string
against the function's return type, and as many arguments. The four that iOS reads an answer of, by name."""
from pathlib import Path
import re

ROOT = Path(__file__).resolve().parents[1]
m = (ROOT / "userspace/b2l-metal.c").read_text(encoding="utf-8")
bare = re.sub(r"/\*.*?\*/", " ", m, flags=re.S)


def split(t):
    """The types of a type string, without the offsets."""
    out, i = [], 0
    while i < len(t):
        j = i
        while t[j] in "rnNoORVA^":
            j += 1
        if t[j] in "{([":
            depth, close = 0, {"{": "}", "(": ")", "[": "]"}[t[j]]
            first = t[j]
            while True:
                depth += (t[j] == first) - (t[j] == close)
                j += 1
                if depth == 0:
                    break
        else:
            j += 2 if t[j:j + 2] == "@?" else 1
        out.append(t[i:j])
        while j < len(t) and t[j].isdigit():
            j += 1
        i = j
    return out


assert split("v@:r^@Q") == ["v", "@", ":", "r^@", "Q"] and split("{?=QQ}@:@?") == ["{?=QQ}", "@", ":", "@?"]
functions = {}
for f in re.finditer(r"\nstatic ((?:const |unsigned |struct |__unsafe_unretained )*\w+(?: long| \*)*\**)\s*\n(\w+)\(([^;{]*)\)\s*\n\{", bare):
    functions[f[2]] = (re.sub(r"\s+", " ", f[1]).strip(), re.sub(r"\(\^?\w*\)\s*\([^()]*\)", "", f[3]).split(","))
KIND = {"void": "v", "bool": "Bc", "id": "@#", "Class": "#", "double": "d", "float": "f", "SEL": ":"}
rows = re.findall(r'class_addMethod\(\w+, S\("([^"]+)"\),\s*\(IMP\)(\w+),\s*((?:"[^"]*"\s*)+)\)', bare)
assert len(rows) > 330, len(rows)
checked = 0
for name, function, text in rows:
    types = split("".join(re.findall(r'"([^"]*)"', text)))
    assert types[1:3] == ["@", ":"] and len(types) == 3 + name.count(":"), (name, types)
    if function not in functions:
        continue                                        # made by a macro
    back, arguments = functions[function]
    want = KIND.get(back, "QqIiSsCLl" if re.search(r"int|long|unsigned|size_t", back) else "{^r*")
    if name not in ("swizzle", "gpuResourceID"):        # a small struct there, the one register it is in here
        assert types[0].lstrip("rn")[0] in want or types[0][0] in want, (name, function, back, types[0])
    # a struct of three numbers goes by reference and is an argument all the same; fewer in C is one nobody reads
    assert len(arguments) <= len(types), (name, function, len(arguments), types)
    checked += 1
assert checked > 320, checked
for name, letter in (("commitAndWaitUntilSubmitted", "B@:"), ("commitAndWaitUntilSubmittedWithDeadline:", "B@:Q"),
                     ("setGPUPriority:", "B@:Q"), ("setBackgroundGPUPriority:", "B@:Q")):
    row = [r for r in rows if r[0] == name]
    assert len(row) == 1 and row[0][2].strip() == '"%s"' % letter and functions[row[0][1]][0] == "bool", (name, row)
print("test_metal_answers: %d methods, each gives back what it says: ok" % checked)
