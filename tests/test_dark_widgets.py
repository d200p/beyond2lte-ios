#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 170: what a widget draws in the dark does not keep the radios awake; what may be a car's screen does (b2l_dark_widgets.h)."""
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
ARM = ROOT / "xnu-overlay/iokit/Kernel/arm"
HEADER = (ARM / "b2l_dark_widgets.h").read_text(encoding="utf-8")
TEST = r"""
#include <stdio.h>
#include <stdlib.h>
#include "b2l_dark_widgets.h"
#define NEED(x) do { if (!(x)) { printf("%d: %s\n", __LINE__, #x); exit(1); } } while (0)
static const char *const names[] = { "kernel_task", "backboardd", "chronod", "WidgetRenderer_Default", "Maps", "iconservicesagent", "SpringBoard", "" };
static unsigned asked;
static void name_of(int pid, char *name, int size) { asked++; snprintf(name, (size_t)size, "%s", names[pid % 8]); }
int main(void)
{
	NEED(b2l_dark_for_later("WidgetRenderer_Default") && b2l_dark_for_later("WidgetRenderer") && b2l_dark_for_later("chronod"));
	NEED(b2l_dark_for_later("iconservicesagent") && b2l_dark_for_later("iconservicesagen"));
	NEED(!b2l_dark_for_later("backboardd") && !b2l_dark_for_later("CarPlay") && !b2l_dark_for_later("Maps") && !b2l_dark_for_later("") && !b2l_dark_for_later("chronodx"));
	struct b2l_dark_known k = { { { 0, false } }, 0 };
	for (unsigned round = 0; round < 50; round++) { NEED(b2l_dark_pid_for_later(&k, 3, name_of) && !b2l_dark_pid_for_later(&k, 1, name_of) && b2l_dark_pid_for_later(&k, 2, name_of)); }
	NEED(asked == 3);                                       /* a name is looked for once */
	NEED(!b2l_dark_pid_for_later(&k, 0, name_of) && !b2l_dark_pid_for_later(&k, 0, name_of) && asked == 5);         /* one nobody knows counts, and is not kept */
	for (int pid = 1; pid < 400; pid++) { NEED(b2l_dark_pid_for_later(&k, pid, name_of) == (pid % 8 == 2 || pid % 8 == 3 || pid % 8 == 5)); }
	puts("widgets in the dark: ok"); return 0;
}
"""


def run(header):
    with tempfile.TemporaryDirectory() as d:
        d = Path(d)
        (d / "b2l_dark_widgets.h").write_text(header, encoding="utf-8")
        (d / "t.c").write_text(TEST, encoding="utf-8")
        subprocess.run(["cc", "-std=gnu11", "-O1", "-Wall", "-Wextra", "-I", str(d), str(d / "t.c"), "-o", str(d / "t")], check=True)
        return subprocess.run([str(d / "t")], capture_output=True, text=True, timeout=30)


r = run(HEADER)
assert r.returncode == 0, r.stdout + r.stderr
for was, now in (('strcmp(name, "chronod") == 0', 'strncmp(name, "ch", 2) == 0'), ("&& pid != 0", ""), ("return later;", "return true;"),
                 ("k->who[k->next % 4].pid = pid;", "k->who[0].pid = pid;")):
    assert HEADER.count(was) == 1, was
    assert run(HEADER.replace(was, now)).returncode != 0, "not noticed: " + was
DRIVER = (ARM / "B2LMali.cpp").read_text(encoding="utf-8")
assert "if (drawing.on && __atomic_load_n(&gB2LDarkScreenNS, __ATOMIC_RELAXED) >= looked) {" in DRIVER
assert "if (b2l_fb_display_is_off() && !b2l_dark_pid_for_later(&known, jobPid, proc_name)) {" in DRIVER
assert "python3 tests/test_dark_widgets.py" in (ROOT / "scripts/ci/host-tests.sh").read_text(encoding="utf-8")
print(r.stdout.strip())
