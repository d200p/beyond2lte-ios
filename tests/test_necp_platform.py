#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 133: the system's programs are platform binaries for the kernel's network rules (patch 0082).

Boot 133, the third try with a car: the phone joined the car's network, found the car's service, and the car never
called back, because nothing of the phone's own Bonjour went out: the kernel's network rules (NECP) dropped 219
multicast packets of the system's own resolver in that boot, at home as in the car, and refused a session for
network policies to every daemon that asked (33 times; one of them stops on that at every boot). Both tests there
ask for a platform binary whose signature is valid, and on this port no signature is checked, so no process is
ever marked valid.

The patch is one function. Its new text is taken out of the patch and run on the host with the three answers it
depends on: with the board's development policy standing in for the signature check a platform binary is one for
the network rules too, a program that is not one stays under the rules for apps, and with that policy off (or
without the board) the function is the one XNU has. Then the patch's shape and its place in the sequence.
"""
from pathlib import Path
import subprocess, tempfile
ROOT = Path(__file__).resolve().parents[1]
patch = (ROOT / "patches/0082-b2l-necp-platform-binaries.patch").read_text()
lines = patch.splitlines()
# one file, one hunk, and the hunk's counts are the lines it has
assert lines[0] == "--- a/bsd/net/necp.c" and lines[1] == "+++ b/bsd/net/necp.c"
assert sum(1 for l in lines if l.startswith("--- ")) == 1 and sum(1 for l in lines if l.startswith("@@")) == 1
head = lines[2]
old_n, new_n = (int(part.split(",")[1]) for part in head.split("@@")[1].split())
body = lines[3:]
assert all(l[:1] in " +" for l in body), "nothing of XNU's is taken away"
assert sum(1 for l in body if l[:1] == " ") == old_n and len(body) == new_n
# XNU's own test stays as it was, after the board's
new_text = "\n".join(l[1:] for l in body)
function = new_text[new_text.index("static inline int\nnecp_is_platform_binary(proc_t proc)\n{"):]
function = function[:function.index("\n}\n") + 3]
assert function.count("return (proc != NULL) ? (csproc_get_platform_binary(proc) && cs_valid(proc)) : 0;") == 1
assert function.index("#if defined(ARM64_BOARD_CONFIG_B2L)") < function.index("#endif") < function.index("return (proc != NULL) ?")
assert "proc != NULL && b2l_amfi_active() && csproc_get_platform_binary(proc)" in function
assert "extern bool b2l_amfi_active(void);" in new_text
# what stands in for the signature check is the policy that says which programs are platform binaries
amfi = (ROOT / "xnu-overlay/bsd/kern/b2l_amfi.h").read_text()
assert "bool b2l_amfi_active(void);" in amfi
identity = (ROOT / "patches/0017-b2l-development-amfi-metadata.patch").read_text()
assert " csproc_get_platform_binary(struct proc *p)\n {\n+#if defined(ARM64_BOARD_CONFIG_B2L)\n+\tif (b2l_amfi_is_platform(p)) return 1;" in identity
# the log line says nothing of any process
said = function[function.index("printf("):]
said = said[:said.index(";")]
assert "%" not in said and "B2L NECP:" in said
# its place: after 0081
prepare = (ROOT / "scripts/prepare-xnu.sh").read_text()
assert prepare.index("patches/0081-b2l-miss-census.patch\" \\\n") < prepare.index("patches/0082-b2l-necp-platform-binaries.patch\" \\\n")
assert prepare.count("0082-b2l-necp-platform-binaries.patch") == 1
# round 134: one later patch is on the same file (0083), and it leaves this function as it is here
later = [p for p in (ROOT / "patches").glob("*.patch") if p.name != "0082-b2l-necp-platform-binaries.patch" and "bsd/net/necp.c" in p.read_text()]
assert [p.name for p in later] == ["0083-b2l-necp-signing-identifier.patch"]
assert not [l for l in later[0].read_text().splitlines() if l[:1] in "+-" and ("csproc_get_platform_binary" in l or "cs_valid(" in l)]
assert "python3 tests/test_necp_platform.py" in (ROOT / "scripts/ci/host-tests.sh").read_text()
SRC = r'''
#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
struct proc { int platform, valid; };
typedef struct proc *proc_t;
static int active, asked_platform, asked_valid;
static int csproc_get_platform_binary(proc_t p) { asked_platform++; return p->platform; }
static int cs_valid(proc_t p) { asked_valid++; return p->valid; }
bool b2l_amfi_active(void);
bool b2l_amfi_active(void) { return active != 0; }
extern bool b2l_amfi_active(void);
@FUNCTION@
int main(void)
{
	struct proc system = { .platform = 1, .valid = 0 }, app = { .platform = 0, .valid = 0 };
	struct proc signed_system = { .platform = 1, .valid = 1 }, signed_app = { .platform = 0, .valid = 1 };

	assert(necp_is_platform_binary(NULL) == 0);
#ifdef ARM64_BOARD_CONFIG_B2L
	/* signatures enforced (the policy is not what decides): as XNU has it */
	active = 0;
	assert(necp_is_platform_binary(&system) == 0 && necp_is_platform_binary(&app) == 0);
	assert(necp_is_platform_binary(&signed_system) == 1 && necp_is_platform_binary(&signed_app) == 0);
	/* this port as it runs: no process is marked valid, and a platform binary is one all the same */
	active = 1;
	assert(necp_is_platform_binary(&system) == 1 && necp_is_platform_binary(&signed_system) == 1);
	/* a program that is not one stays an app: the rule for multicast and the refusal of a session still hold */
	assert(necp_is_platform_binary(&app) == 0 && necp_is_platform_binary(&signed_app) == 0);
	assert(necp_is_platform_binary(NULL) == 0);
	assert(necp_is_platform_binary(&system) == 1);         /* (and the line in the log is said once) */
	printf("necp platform, board: PASS\n");
#else
	active = 1;
	assert(necp_is_platform_binary(&system) == 0 && necp_is_platform_binary(&app) == 0);
	assert(necp_is_platform_binary(&signed_system) == 1 && necp_is_platform_binary(&signed_app) == 0);
	printf("necp platform, no board: PASS\n");
#endif
	assert(asked_platform > 0 && asked_valid >= 0);
	return 0;
}
'''.replace("@FUNCTION@", function)
with tempfile.TemporaryDirectory() as tmp:
    tmp = Path(tmp)
    (tmp / "t.c").write_text(SRC)
    for define in (["-DARM64_BOARD_CONFIG_B2L=1"], []):
        exe = tmp / ("t" + str(len(define)))
        subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-O1", "-g", "-fsanitize=address,undefined",
                        "-fno-omit-frame-pointer", *define, str(tmp / "t.c"), "-o", str(exe)], check=True)
        out = subprocess.run([str(exe)], check=True, capture_output=True, text=True).stdout
        assert out.count("B2L NECP:") == (1 if define else 0), out
        print(out.splitlines()[-1])
