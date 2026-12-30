"""No name of the kernel's is made twice by our patches and files. The compiler reads one file at a time and does not see it; the linker does,
sixteen minutes into the build (round 174: a node of sysctls made by patch 0091 in one file and by 0113 in another)."""
import re
from collections import defaultdict
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
NODE = re.compile(r"\s*(?:SYSCTL|STATIC_SYSCTL)_(?!DECL)[A-Z0-9_]+\(\s*(_\w+)\s*,\s*\w+\s*,\s*(\w+)\s*,")
WORD = re.compile(r"(?:const |volatile |unsigned |struct |_Atomic )*\w+ \**(b2l_\w+)(?:\[[^]]*\])?(?: = .*|, .*)?;")


def names(lines):
    """the names a list of lines makes, seen by the whole kernel"""
    for line in lines:
        node = NODE.match(line)
        if node:
            yield "sysctl_%s_%s" % node.groups()
        word = WORD.match(line)
        if word and not line.startswith(("extern", "static", "typedef", "return", "goto")):
            yield word.group(1)


def twice(patches, files):
    made = defaultdict(list)
    for name, text in patches:
        added, gone = ([line[1:] for line in text.splitlines() if line[:1] == sign and line[:3] != sign * 3] for sign in "+-")
        for one in names(added):
            made[one].append(name)
        for one in names(gone):
            if made.get(one):
                made[one].pop()
    for name, text in files:
        for one in set(names(text.splitlines())):       # (one file may choose between two with an #if)
            made[one].append(name)
    return {one: where for one, where in made.items() if len(where) > 1}


PATCHES = [(p.name, p.read_text(encoding="utf-8")) for p in sorted((ROOT / "patches").glob("*.patch"))]
FILES = [(str(p.relative_to(ROOT)), p.read_text(encoding="utf-8"))
         for p in sorted((ROOT / "xnu-overlay").rglob("*")) if p.suffix in (".c", ".cpp")]
assert len(PATCHES) > 100 and len(FILES) > 50
assert sum(1 for _, text in PATCHES for _ in names(line[1:] for line in text.splitlines() if line[:1] == "+")) > 12
assert sum(len(set(names(text.splitlines()))) for _, text in FILES) > 20
found = twice(PATCHES, FILES)
assert not found, found

# the one that stopped the build is noticed, and so is a plain number made twice
again = [(name, text.replace("+SYSCTL_DECL(_vm_compressor_swapper_wakeups);",
                             "+SYSCTL_NODE(_vm_compressor_swapper, OID_AUTO, wakeups, CTLFLAG_RD, 0, \"\");")) for name, text in PATCHES]
assert again != PATCHES and list(twice(again, FILES)) == ["sysctl__vm_compressor_swapper_wakeups"]
assert twice(PATCHES, FILES + [("one.c", "uint32_t b2l_twice;\n"), ("two.c", "uint32_t b2l_twice = 3;\n")]) == {"b2l_twice": ["one.c", "two.c"]}
print("patch names: ok")
