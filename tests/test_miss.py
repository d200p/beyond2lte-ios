#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 126: the count of what iOS asks and the kernel does not have (xnu-overlay/bsd/kern/b2l_miss.h).

The table is run on the host: one slot for each different request, a line at the 1st, 10th, 100th, 1000th and
10000th time and at no other (a property: the 1st and the 100th), properties kept apart from the rest so that
neither can fill the other's part or take its lines, one notice when a part has no room or no line left, and two
requests that differ in any of their four parts counted apart.
"""
from pathlib import Path
import subprocess, tempfile
ROOT = Path(__file__).resolve().parents[1]
SRC = r'''
#include <assert.h>
#include <stdio.h>
#include "b2l_miss.h"
static unsigned lines, notices;
static void ask(const char *kind, const char *what, const char *detail, uint64_t a)
{
	uint32_t count; bool dropped;
	if (b2l_miss_note(kind, what, detail, a, &count, &dropped)) lines++;
	if (dropped) notices++;
}
int main(void)
{
	/* a request is said the 1st, 10th, 100th, 1000th, 10000th time */
	for (unsigned i = 0; i < 20000; i++) ask("method", "IOSurfaceRootUserClient", NULL, 44);
	assert(lines == 5 && notices == 0);
	/* any part that differs is another request */
	lines = 0;
	ask("method", "IOSurfaceRootUserClient", NULL, 43);
	ask("method-bad-argument", "IOSurfaceRootUserClient", NULL, 44);
	ask("method", "IOSurfaceRootUserClien", "t", 44);
	ask("method", "AppleKeyStoreUserClient", NULL, 44);
	ask("service", "ab", "c", 0);
	ask("service", "a", "bc", 0);
	ask("sysctl", NULL, NULL, 0);
	ask("sysctl", "", "", 0);                       /* no text and empty text: the same request */
	assert(lines == 7);
	/* the same request again: counted, not said */
	ask("service", "ab", "c", 0);
	assert(lines == 7);
	assert(b2l_miss_key("a", "b", "c", 1) != b2l_miss_key("a", "b", "c", 2));
	assert(b2l_miss_key("a", "b", "c", 1) == b2l_miss_key("a", "b", "c", 1));
	assert(b2l_miss_key("a", "b", "c", 1) != 0);
	/* a property is said the 1st and the 100th time only */
	lines = 0;
	for (unsigned i = 0; i < 20000; i++) ask("property", "IOService", "one", 0);
	assert(lines == 2 && notices == 0);
	/* properties fill their own part and leave the rest alone */
	lines = 0;
	char name[32];
	unsigned said = 0;
	for (unsigned i = 0; i < 3 * B2L_MISS_SLOTS; i++) {
		snprintf(name, sizeof(name), "property-%u", i);
		unsigned before = lines;
		ask("property", "IOService", name, 0);
		said += lines - before;
	}
	assert(said == B2L_MISS_PROPERTY_LINES - 2);    /* the lines the log gives them, the two above counted */
	assert(notices == 1);                           /* said once, however many were dropped */
	lines = 0;
	ask("open", "AppleM2ScalerCSCDriver", NULL, 0); /* the other part still has room */
	assert(lines == 1 && notices == 1);
	unsigned common = 0;
	for (unsigned i = 0; i < 3 * B2L_MISS_COMMON; i++) {
		snprintf(name, sizeof(name), "service-%u", i);
		unsigned before = lines;
		ask("service", name, NULL, 0);
		common += lines - before;
	}
	assert(common > B2L_MISS_COMMON * 8 / 10 && common < B2L_MISS_COMMON);
	assert(notices == 2);
	/* a slot that is held keeps counting when the table is full */
	lines = 0;
	for (unsigned i = 0; i < 9; i++) ask("open", "AppleM2ScalerCSCDriver", NULL, 0);
	assert(lines == 1);                             /* its 10th time */
	puts("miss table tests passed");
	return 0;
}
'''
with tempfile.TemporaryDirectory() as tmp:
    tmp = Path(tmp)
    (tmp / "t.c").write_text(SRC)
    exe = tmp / "t"
    subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-O1", "-I", str(ROOT / "xnu-overlay/bsd/kern"),
                    str(tmp / "t.c"), "-o", str(exe)], check=True)
    print(subprocess.run([str(exe)], check=True, capture_output=True, text=True).stdout, end="")
