#!/usr/bin/env python3
"""A film's pictures a second and what an HEVC stream says of its light (userspace/b2l_video_facts.h), then that header broken on purpose."""
from pathlib import Path
import subprocess, sys, tempfile
ROOT = Path(__file__).resolve().parents[1]
HEADER = (ROOT / "userspace/b2l_video_facts.h").read_text(encoding="utf-8")
MUTANTS = [
    ("the step between two pictures as they are decoded", "time_us > p->last ? time_us - p->last : p->last - time_us", "time_us - p->last"),
    ("a step of any length", "step >= 3500 && ", ""),
    ("said before it can be known", "if (++p->n < PACE_WINDOW / 2) {", "if (++p->n < 2) {"),
    ("an export at the film's own pace", "(asked > fps && each * fps * 3 < 2000000)", "0"),
    ("a player's jitter taken for a quicker film", "each * fps * 3 < 2000000", "1"),
    ("down at the first slower picture", "p->lower >= 2 * PACE_WINDOW", "p->lower >= 1"),
    ("the bytes put into a unit left in", "if (zeros >= 2 && unit[i] == 3) {", "if (0) {"),
    ("a message longer than what is there", "if (size > n - at) {", "if (0) {"),
    ("a message of the wrong length", "type == 144 && size == sizeof(l->content)", "type == 144"),
    ("any unit taken for a message", "|| ((unit[0] >> 1) & 63) != 39", ""),
]


def run(tmp, text, quiet):
    (tmp / "b2l_video_facts.h").write_text(text, encoding="utf-8", newline="\n")
    exe = tmp / "video_facts_test"
    subprocess.run(["cc", "-std=gnu11", "-O1", "-Wall", "-Wextra", "-Werror", "-Wno-unused-variable", "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
                    "-I", str(tmp), str(ROOT / "tests/video_facts_test.c"), "-o", str(exe)], check=True)
    return subprocess.run([str(exe)], capture_output=quiet).returncode


with tempfile.TemporaryDirectory() as tmp:
    if run(Path(tmp), HEADER, False) != 0:
        sys.exit("a film's pace and its light: the test failed")
    for what, old, new in MUTANTS:
        assert HEADER.count(old) == 1, (what, HEADER.count(old))
        if run(Path(tmp), HEADER.replace(old, new), True) == 0:
            sys.exit(f"not caught: {what}")
print(f"a film's pace and its light, and {len(MUTANTS)} variants broken on purpose caught: PASS")
