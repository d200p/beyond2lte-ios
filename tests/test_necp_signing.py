#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 134: a network rule that names a program by its signing identifier alone (patch 0083).

Boot 134, the fourth try with a car: the phone joined the car's network, took an address and saw the car's
service, and nothing of its own went to the local network -- no Bonjour, no router solicitation, at home as in the
car -- while the kernel told the system that the local network was denied to the system's own daemons. iOS 27
writes the rules of Local Network privacy with a rule that tests nothing but a signing identifier (a placeholder
that is no program's) and sends whatever matches to the rules that deny; XNU 12377, the kernel of iOS 26's
generation that this port builds, looks at a rule's signing identifier only when the rule also names an
application, so that rule matched every program, ahead of the rule that lets platform binaries pass.

The patch's own text is taken out of the patch and run on a host inside a small model of the kernel's search
through the rules (rules in order, a skip jumps ahead in its session, the first rule that matches and is not a
skip decides), with the rules as iOS 27 makes them. With the board: the system's daemons reach the local network,
an app with no permission does not, an app named by its identifier alone is found by it. Without the board the
same rules deny the daemon: boot 134. Then the rule that hides another, the lines for the log, and the patch's
shape and place.
"""
from pathlib import Path
import re, subprocess, tempfile
ROOT = Path(__file__).resolve().parents[1]
NAME = "0083-b2l-necp-signing-identifier.patch"
patch = (ROOT / "patches" / NAME).read_text()
lines = patch.splitlines()
assert lines[0] == "--- a/bsd/net/necp.c" and lines[1] == "+++ b/bsd/net/necp.c"
assert sum(1 for l in lines if l.startswith("--- ")) == 1, "one file"
hunks, body = [], None
for l in lines[2:]:
    m = re.match(r"@@ -(\d+),(\d+) \+(\d+),(\d+) @@", l)
    if m:
        body = []
        hunks.append((int(m[2]), int(m[4]), body))
    else:
        body.append(l)
assert len(hunks) == 6
for old_n, new_n, body in hunks:
    assert all(l[:1] in " +" for l in body), "nothing of XNU's is taken away or changed"
    assert sum(1 for l in body if l[:1] == " ") == old_n and len(body) == new_n
added = "\n".join(l[1:] for l in lines[2:] if l.startswith("+"))
blocks = re.findall(r"#if defined\(ARM64_BOARD_CONFIG_B2L\)\n.*?\n#endif", added, flags=re.S)
assert len(blocks) == 6 and added.count("#if defined(ARM64_BOARD_CONFIG_B2L)") == 6 == added.count("#endif")
# everything the patch adds is inside the board's conditionals (blank lines apart)
outside = added
for b in blocks:
    outside = outside.replace(b, "")
assert outside.strip() == "", outside
head, refused_condition, refused_result, not_hidden, alone, dropped = blocks
assert '#include "b2l_necp_rules.h"' in head and "static unsigned int b2l_necp_refusals_said, b2l_necp_drops_said;" in head
# where each piece goes: XNU's own lines right after it
def after(block):
    text = "\n".join(l[1:] for l in lines[2:] if l[:1] in " +")
    rest = text[text.index(block) + len(block):].lstrip("\n")
    return rest.splitlines()[0].strip()
assert after(refused_condition) == "if (necp_debug) {"
assert after(refused_result) == "response_error = NECP_ERROR_POLICY_RESULT_INVALID;"
assert after(not_hidden) == "if (compared_policy->condition_mask & NECP_KERNEL_CONDITION_APP_ID &&"
assert after(alone) == "if (kernel_policy->condition_mask & NECP_KERNEL_CONDITION_REAL_APP_ID) {"
assert after(dropped) == "if (matched_policy->result == NECP_KERNEL_POLICY_RESULT_DROP ||"
# the comparison is the one XNU makes for a rule that names an application, on the same program
assert "cs_identity_get(proc ? proc : current_proc())" in alone and "kernel_policy->cond_signing_identifier) == 0" in alone
# the log: numbers only
for said in re.findall(r"printf\((.*?)\);", added, flags=re.S):
    assert "%s" not in said and "B2L NECP:" in said, said
assert added.count("printf(") == 3
header = (ROOT / "xnu-overlay/bsd/net/b2l_necp_rules.h").read_text()
for name in ("b2l_necp_signing_is_alone", "b2l_necp_signing_matches", "b2l_necp_say"):
    assert header.count("\n" + name + "(") == 1 and name + "(" in added
# its place: after round 133's patch, and the only other one on that file (round 136's 0084 to 0087 are on others)
prepare = (ROOT / "scripts/prepare-xnu.sh").read_text()
assert prepare.index('patches/0082-b2l-necp-platform-binaries.patch" \\\n') < prepare.index('patches/' + NAME + '"')
assert prepare.count(NAME) == 1
assert sorted(p.name for p in (ROOT / "patches").glob("*.patch") if p.name > NAME) == ["0084-b2l-device-interrupts.patch", "0085-b2l-video-codec.patch",
    "0086-b2l-vibration-motor.patch", "0087-b2l-sensor-hub.patch",
    "0088-b2l-work-interval-turns.patch", "0089-b2l-static-branch-cache.patch", "0090-b2l-apfs-data-volume.patch",
    "0091-b2l-memory-and-names.patch", "0092-b2l-cameras.patch", "0093-b2l-ios27-network-statistics.patch",
    "0094-b2l-platform-validation-category.patch", "0095-b2l-copy-window-faults.patch", "0096-b2l-connect-before-address.patch", "0097-b2l-processors-down.patch",
    "0098-b2l-kept-program.patch", "0100-b2l-try-mark.patch", "0101-b2l-sensors-and-reports.patch", "0102-b2l-wait-without-power.patch",
    "0103-b2l-video-encoder.patch",
    "0104-b2l-nfc.patch", "0105-b2l-apfs-root.patch", "0106-b2l-webkit-jit.patch",
    "0107-b2l-kernel-room.patch", "0108-b2l-home-screen.patch",
    "0109-b2l-clock24.patch", "0110-b2l-as-an-iphone.patch", "0111-b2l-whose-memory.patch",
        "0112-b2l-usb-send.patch",
        "0113-b2l-memory-answers.patch", "0114-b2l-after-scion.patch",
        "0115-b2l-prese.patch", "0116-b2l-ripetuti.patch", "0117-b2l-consumi.patch", "0118-b2l-no-snapshots.patch", "0119-b2l-read-ahead-pieces.patch",
            "0120-b2l-volume-folders.patch", "0121-b2l-dirlseek.patch"]
assert sorted(p.name for p in (ROOT / "patches").glob("*.patch") if "bsd/net/necp.c" in p.read_text()) == [
    "0082-b2l-necp-platform-binaries.patch", NAME]
assert "python3 tests/test_necp_signing.py" in (ROOT / "scripts/ci/host-tests.sh").read_text()
SRC = r'''
#include <assert.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#define __null_terminated
#define FALSE 0
#define TRUE 1
typedef uint8_t u_int8_t;
typedef uint32_t u_int32_t;
enum { APP = 1, ALL = 2, UID = 4, LOCAL = 8, SIGNING = 16, PLATFORM = 32 };
#define NECP_KERNEL_CONDITION_APP_ID APP
#define NECP_KERNEL_CONDITION_SIGNING_IDENTIFIER SIGNING
enum { SKIP = 1, NECP_KERNEL_POLICY_RESULT_DROP = 2, PASS = 3 };
struct policy {
	unsigned order, session_order;
	uint64_t condition_mask, condition_negated_mask;
	uint32_t cond_app_id, cond_uid;
	const char *cond_signing_identifier;
	int result;
	struct { unsigned skip_order, drop_flags; } result_parameter;
};
struct proc { const char *identity; int platform; uint32_t uid, app_id; };
typedef struct proc *proc_t;
static proc_t running;
static proc_t current_proc(void) { return running; }
static const char *cs_identity_get(proc_t p) { return p->identity; }
static unsigned said_n;
static char said_last[256];
static int said(const char *format, ...) __attribute__((format(printf, 1, 2)));
static int said(const char *format, ...)
{
	va_list ap;

	va_start(ap, format);
	vsnprintf(said_last, sizeof(said_last), format, ap);
	va_end(ap);
	said_n++;
	return 0;
}
#define printf said
@HEAD@

/* One rule against one program, as XNU 12377 tests it, with the patch's lines where the patch puts them. */
static int
check(struct policy *kernel_policy, proc_t proc, int local)
{
	if (kernel_policy->condition_mask & NECP_KERNEL_CONDITION_APP_ID) {
		proc_t p = proc ? proc : current_proc();

		if (p->app_id != kernel_policy->cond_app_id) {
			return FALSE;
		}
		/* (XNU: the signing identifier only after the application matched) */
		if (kernel_policy->condition_mask & NECP_KERNEL_CONDITION_SIGNING_IDENTIFIER) {
			const char *id = cs_identity_get(p);

			if (id == NULL || strcmp(id, kernel_policy->cond_signing_identifier) != 0) {
				return FALSE;
			}
		}
	}

@ALONE@

	proc = proc ? proc : current_proc();
	if ((kernel_policy->condition_mask & PLATFORM) && !proc->platform) {
		return FALSE;
	}
	if ((kernel_policy->condition_mask & UID) && proc->uid != kernel_policy->cond_uid) {
		return FALSE;
	}
	if ((kernel_policy->condition_mask & LOCAL) && !local) {
		return FALSE;
	}
	return TRUE;
}

/* The search: in order; a skip jumps to its order; the first other rule that matches decides. 1: dropped. */
static int
denied(struct policy *rules, unsigned count, proc_t proc, int local)
{
	unsigned skip = 0;

	for (unsigned i = 0; i < count; i++) {
		if (skip != 0) {
			if (rules[i].order < skip) {
				continue;
			}
			skip = 0;
		}
		if (check(&rules[i], proc, local)) {
			if (rules[i].result == SKIP) {
				skip = rules[i].result_parameter.skip_order;
				continue;
			}
			return rules[i].result == NECP_KERNEL_POLICY_RESULT_DROP;
		}
	}
	return 0;
}

/* A rule an earlier, more general one makes useless: XNU's comparison of the two, with the patch's lines. */
static int
hidden(struct policy *policy, struct policy **policy_array, int valid_indices)
{
	for (int i = 0; i < valid_indices; i++) {
		struct policy *compared_policy = policy_array[i];

		if ((policy->condition_mask & compared_policy->condition_mask) != compared_policy->condition_mask) {
			continue;
		}
@NOT_HIDDEN@
		if (compared_policy->condition_mask & NECP_KERNEL_CONDITION_APP_ID &&
		    compared_policy->cond_app_id != policy->cond_app_id) {
			continue;
		}
		return TRUE;
	}
	return FALSE;
}

static u_int8_t necp_policy_result_get_type_from_buffer(const u_int8_t *b, u_int32_t n) __attribute__((unused));
static u_int8_t necp_policy_result_get_type_from_buffer(const u_int8_t *b, u_int32_t n) { return n ? b[0] : 0; }
static void
condition_checked(int validated, u_int8_t type, u_int32_t condition_length, u_int8_t policy_result_type)
{
	(void)type; (void)condition_length; (void)policy_result_type; (void)validated;
@REFUSED_CONDITION@
}
static void
result_refused(const u_int8_t *policy_result, u_int32_t policy_result_size)
{
	(void)policy_result; (void)policy_result_size;
@REFUSED_RESULT@
}
static void
decided(struct policy *matched_policy, int pid)
{
	struct { int pid; } info = { pid };

	(void)info; (void)matched_policy;
@DROPPED@
}

int main(void)
{
	/* the rules of Local Network privacy as iOS 27's daemon makes them, one session */
	static struct policy rules[] = {
		{ .order = 18070, .condition_mask = SIGNING | ALL, .cond_signing_identifier = "NoProgramAtAll",
		  .result = SKIP, .result_parameter = { .skip_order = 18080 } },       /* the default, a placeholder */
		{ .order = 18070, .condition_mask = APP | SIGNING | ALL, .cond_app_id = 7,
		  .cond_signing_identifier = "com.example.allowed", .result = SKIP, .result_parameter = { .skip_order = 18120 } },
		{ .order = 18070, .condition_mask = SIGNING | ALL, .cond_signing_identifier = "com.example.byname",
		  .result = SKIP, .result_parameter = { .skip_order = 18120 } },       /* an app known by identifier only */
		{ .order = 18072, .condition_mask = ALL | PLATFORM, .result = SKIP, .result_parameter = { .skip_order = 18120 } },
		{ .order = 18074, .condition_mask = ALL | UID, .cond_uid = 501, .result = SKIP,
		  .result_parameter = { .skip_order = 18080 } },
		{ .order = 18075, .condition_mask = ALL, .result = SKIP, .result_parameter = { .skip_order = 18120 } },
		{ .order = 18090, .condition_mask = ALL | LOCAL, .result = NECP_KERNEL_POLICY_RESULT_DROP,
		  .result_parameter = { .drop_flags = 9 } },
	};
	const unsigned n = sizeof(rules) / sizeof(rules[0]);
	struct proc configd = { "com.apple.configd", 1, 0, 0 }, resolver = { "com.apple.mDNSResponder", 1, 65, 0 };
	struct proc stranger = { "com.example.other", 0, 501, 3 }, allowed = { "com.example.allowed", 0, 501, 7 };
	struct proc byname = { "com.example.byname", 0, 501, 0 }, unsigned_app = { NULL, 0, 501, 0 };
	struct proc root_tool = { NULL, 0, 0, 0 };

	(void)allowed;
	running = &configd;
	/* nobody is kept from the rest of the network */
	assert(!denied(rules, n, &configd, 0) && !denied(rules, n, &stranger, 0) && !denied(rules, n, &unsigned_app, 0));
#ifdef ARM64_BOARD_CONFIG_B2L
	/* the system's own programs reach the local network: the rule for platform binaries is the one they meet */
	assert(!denied(rules, n, &configd, 1) && !denied(rules, n, &resolver, 1));
	assert(!denied(rules, n, NULL, 1));                     /* (no program given: the one running) */
	/* an app with no permission does not, signed or not; one with permission does, by application or by name */
	assert(denied(rules, n, &stranger, 1) && denied(rules, n, &unsigned_app, 1));
	assert(!denied(rules, n, &allowed, 1) && !denied(rules, n, &byname, 1));
	/* (a program that is neither the user's nor a platform binary falls to the rule that lets the rest pass) */
	assert(!denied(rules, n, &root_tool, 1));
	/* "any identifier but this one": the program with that identifier is the one left out, one with none is not */
	struct policy but = { .order = 1, .condition_mask = SIGNING | ALL, .condition_negated_mask = SIGNING,
		              .cond_signing_identifier = "com.example.other", .result = NECP_KERNEL_POLICY_RESULT_DROP };
	assert(!check(&but, &stranger, 1) && check(&but, &configd, 1) && check(&but, &unsigned_app, 1));
	/* a rule that names an application too is XNU's to test, as before */
	struct policy both = { .order = 1, .condition_mask = APP | SIGNING | ALL, .cond_app_id = 7,
		               .cond_signing_identifier = "com.example.allowed", .result = PASS };
	struct proc same_app_other_id = { "com.example.fake", 0, 501, 7 };
	assert(check(&both, &allowed, 1) && !check(&both, &same_app_other_id, 1) && !check(&both, &stranger, 1));
	/* rules that name different identifiers do not hide one another; the same identifier does */
	struct policy *first[] = { &rules[0] };
	assert(!hidden(&rules[2], first, 1));
	struct policy again = rules[0];
	assert(hidden(&again, first, 1));
	/* (and a rule that names an application is not hidden by the placeholder's either) */
	assert(!hidden(&rules[1], first, 1));
	printf("necp signing identifier, board: PASS\n");
#else
	/* XNU 12377 as it is, boot 134: the placeholder's rule matches every program, the daemons are denied */
	assert(denied(rules, n, &configd, 1) && denied(rules, n, &resolver, 1) && denied(rules, n, &root_tool, 1));
	assert(denied(rules, n, &stranger, 1) && denied(rules, n, &byname, 1));
	struct policy *first[] = { &rules[0] };
	assert(hidden(&rules[2], first, 1));            /* ... and the rule of an app known by name is thrown out */
	printf("necp signing identifier, no board: PASS\n");
#endif
	assert(said_n == 1);
	said_n = 0;
	/* the log: the first 16 refusals (conditions and results together), the first 24 drops, as numbers */
	static const u_int8_t result[4] = { 9, 0, 0, 0 };
	for (unsigned i = 0; i < 40; i++) {
		condition_checked(1, 3, 16, 2);                 /* a condition taken says nothing */
		condition_checked(0, 77, 4, 2);
		result_refused(result, 4);
	}
#ifdef ARM64_BOARD_CONFIG_B2L
	assert(said_n == 16 && strstr(said_last, "B2L NECP: a rule is refused: result type 9 with 4 bytes"));
	said_n = 0;
	struct policy pass = { .order = 5, .result = PASS };
	for (unsigned i = 0; i < 40; i++) {
		decided(&pass, 100);                            /* a rule that lets a packet through says nothing */
		decided(&rules[n - 1], 126);
	}
	assert(said_n == 24);
	assert(!strcmp(said_last, "B2L NECP: a rule drops a packet of process 126: order 18090 in session 0, conditions 0xa "
	    "(negated 0), drop flags 0x9\n"));
#else
	assert(said_n == 0);
	decided(&rules[n - 1], 126);
	assert(said_n == 0);
#endif
	return 0;
}
'''
SRC = (SRC.replace("@HEAD@", head).replace("@ALONE@", alone).replace("@NOT_HIDDEN@", not_hidden)
       .replace("@REFUSED_CONDITION@", refused_condition).replace("@REFUSED_RESULT@", refused_result)
       .replace("@DROPPED@", dropped))
with tempfile.TemporaryDirectory() as tmp:
    tmp = Path(tmp)
    (tmp / "t.c").write_text(SRC)
    for define in (["-DARM64_BOARD_CONFIG_B2L=1"], []):
        exe = tmp / ("t" + str(len(define)))
        subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-O1", "-g", "-fsanitize=address,undefined",
                        "-fno-omit-frame-pointer", "-I", str(ROOT / "xnu-overlay/bsd/net"), *define, str(tmp / "t.c"),
                        "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)       # (the program's own lines go to its count, not to the terminal)
        print("necp signing identifier, board: PASS" if define else "necp signing identifier, no board: PASS")
