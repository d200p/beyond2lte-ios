#!/usr/bin/env python3
"""Round 148: the job that starts the same program for ever (xnu-overlay/bsd/kern/b2l_respawn.h)."""
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
SRC = r"""
#include <assert.h>
#include <stdio.h>
#include "b2l_respawn.h"
static struct b2l_respawn r;
int main(void) {
	uint32_t span = 0;
	/* seputil's way: every ten seconds; told at 5, 10, 20, 40 */
	unsigned lines = 0;
	for (unsigned i = 1; i <= 40; i++) {
		const uint32_t n = b2l_respawn_started(&r, "/usr/libexec/seputil", 400 + 10 * i, &span);
		assert(n == (i == 5 || i == 10 || i == 20 || i == 40 ? i : 0));
		if (n) { lines++; assert(span == 10 * (i - 1)); }
		/* others between, none of them often: more than the table holds */
		char other[32];
		snprintf(other, sizeof(other), "/usr/libexec/o%u", i * 7);
		assert(!b2l_respawn_started(&r, other, 400 + 10 * i, &span) && !b2l_respawn_started(&r, other + 1, 401 + 10 * i, &span));
	}
	assert(lines == 4);
	/* round 149: which one stays when it ends: that job's, that program, from the fifth start in a row on */
	assert(b2l_respawn_in_a_row(&r, "/usr/libexec/seputil") == 40 && !b2l_respawn_in_a_row(&r, "/usr/libexec/none"));
	assert(b2l_respawn_stays("/usr/libexec/seputil", "com.apple.prngseedd", 5) && !b2l_respawn_stays("/usr/libexec/seputil", "com.apple.prngseedd", 4));
	assert(!b2l_respawn_stays("/usr/libexec/seputil", NULL, 9) && !b2l_respawn_stays("/usr/libexec/seputil", "com.apple.seputil", 9));
	assert(!b2l_respawn_stays("/usr/sbin/bluetoothd", "com.apple.prngseedd", 9));
	/* round 178: and the one that measures the apps, as its own job and not as the other's */
	static const char sizes[] = "/System/Library/PrivateFrameworks/SpaceAttribution.framework/spaceattributiond";
	assert(b2l_respawn_stays(sizes, "com.apple.spaceattributiond", 5) && !b2l_respawn_stays(sizes, "com.apple.spaceattributiond", 4));
	assert(!b2l_respawn_stays(sizes, "com.apple.prngseedd", 9) && !b2l_respawn_job("/usr/sbin/bluetoothd"));
	/* a pause of more than thirty seconds begins again */
	for (unsigned i = 0; i < 9; i++) assert(!b2l_respawn_started(&r, "/bin/a", 2000 + 31 * i, &span));
	assert(!b2l_respawn_started(&r, "/usr/libexec/seputil", 5000, &span));
	/* so many lines and no more */
	for (unsigned i = 0; i < 400; i++) (void)b2l_respawn_started(&r, i & 1 ? "/bin/x" : "/bin/y", 6000 + i, &span);
	for (unsigned k = 0; k < 40; k++) {
		char other[32];
		snprintf(other, sizeof(other), "/bin/z%u", k);
		for (unsigned i = 0; i < 5; i++) if (b2l_respawn_started(&r, other, 7000 + 10 * k, &span)) lines++;
	}
	assert(r.told == B2L_RESPAWN_TOLD);

	static const char strings[] = "seputil\0--art\0recover\0PATH=/usr/bin\0XPC_SERVICE_NAME=com.example.job\0LAST=1";
	const char *env = strings + 22, *end = strings + sizeof(strings);
	char out[80];
	assert(!strcmp(b2l_respawn_value(env, end, "XPC_SERVICE_NAME="), "com.example.job"));
	assert(!b2l_respawn_value(env, end, "NONE=") && !strcmp(b2l_respawn_value(env, end, "LAST="), "1"));
	assert(!b2l_respawn_value(env, end - 1, "LAST="));              /* a string without its end is not read */
	b2l_respawn_arguments(strings, env, out, sizeof(out));
	assert(!strcmp(out, " --art recover"));
	b2l_respawn_arguments(strings, env, out, 7);
	assert(!strcmp(out, " --art"));
	b2l_respawn_arguments(strings, strings + 8, out, sizeof(out));
	assert(!out[0]);
	puts("the job that starts the same program for ever: found, named, told a few times PASS");
	return 0;
}
"""
# exit() (patch 0098): asleep before anything of the process is taken down, an hour at most, and a signal wakes it
patch = (ROOT / "patches/0098-b2l-kept-program.patch").read_text(encoding="utf-8")
added = [l[1:] for l in patch.splitlines() if l.startswith("+") and not l.startswith("+++")]
assert not [l for l in patch.splitlines() if l.startswith("-") and not l.startswith("---")]
body = "\n".join(added)
assert "tsleep(&b2l_respawn_kept_pid, PWAIT | PCATCH, \"b2l_respawn\", 3600 * hz)" in body
assert body.index("proc_getpid(p) ==") < body.index("tsleep(") and "p->p_xhighbits" in patch[patch.index("tsleep("):]
with tempfile.TemporaryDirectory() as td:
    d = Path(td)
    (d / "t.c").write_text(SRC)
    subprocess.run(["clang", "-std=c11", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                    "-I" + str(ROOT / "xnu-overlay/bsd/kern"), str(d / "t.c"), "-o", str(d / "t")], check=True)
    subprocess.run([str(d / "t")], check=True)
