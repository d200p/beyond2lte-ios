#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 147: the host tests dealt out to several Macs (scripts/ci/host-tests.sh, TEST_PART).

The parts together are the whole list, no test in two of them; the workflow asks for every part; no part has much more to
do than another; every test there is a file of the repository."""
from pathlib import Path
import os, re, shutil, subprocess, sys
ROOT = Path(__file__).resolve().parents[1]
text = (ROOT / "scripts/ci/host-tests.sh").read_text(encoding="utf-8")
workflow = (ROOT / ".github/workflows/kernel-diagnostic.yml").read_text(encoding="utf-8")
whole = [re.sub(r" *#\d+$", "", line) for line in text[text.index("<<'TESTS'\n") + 10:text.index("\nTESTS\n")].split("\n")]
assert len(whole) == len(set(whole)) > 150
for line in whole:
    assert (ROOT / line.split()[1]).is_file(), line
assert sum("tests/test_ufs_queue.py" in line for line in whole) == 16
parts = re.search(r"part: \[(.*)\]", workflow)[1].replace("'", "").split(", ")
assert parts == [f"{i}/{len(parts)}" for i in range(1, len(parts) + 1)]
assert "TEST_PART=kernel bash scripts/ci/host-tests.sh" in workflow and "needs.tests.result == 'success'" in workflow
bash = shutil.which("bash")
if bash is None or os.name == "nt":
    print("test_host_tests: the lists ok (the parts need a bash)")
    sys.exit()


def dealt(part):
    r = subprocess.run([bash, str(ROOT / "scripts/ci/host-tests.sh"), "--list"], env={**os.environ, "TEST_PART": part},
                       capture_output=True, text=True)
    return r.stdout.split("\n")[:-1] if r.returncode == 0 else None


each = [dealt(part) for part in ("kernel", *parts)]
assert dealt("") == whole and dealt("4/3") is None and dealt("0/3") is None and dealt("x") is None
assert sorted(sum(each, [])) == sorted(whole), "the parts are not the whole"
assert all(" xnu" in line for line in each[0]) and not any(re.search(r" xnu( |$)", line) for part in each[1:] for line in part)
seconds = {re.sub(r" *#\d+$", "", line): int(line.rsplit("#", 1)[1]) for line in text.split("\n") if re.search(r"\.(py|sh).* #\d+$", line)}
work = [sum(seconds.get(line, 3) for line in part) for part in each[1:]]
assert max(work) < 1.3 * min(work), work
print(f"test_host_tests: {len(whole)} tests in {len(parts)} parts of about {work} s, and {len(each[0])} beside the compilation: ok")
