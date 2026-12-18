#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 120: iOS 27's longer posix_spawn attributes (b2l_spawnattr27.h, patch 0076).

The translation is compiled on the host with the layout of this kernel's struct _posix_spawnattr and run on a structure
written at the offsets iOS 27's libsystem_kernel writes to (24B156: posix_spawnattr_set_kqworklooplimit_ext stores at
188 and 192, set_crash_count_np at 180 and 184, set_use_sec_transition_shims_np at 172). What boot 119 had is checked
too: without the translation the restart throttle is read as the kqworkloop limit. iOS 26's 248 bytes stay untouched.
"""
import re
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
text = (ROOT / 'patches/0076-b2l-spawnattr27.patch').read_text(encoding='utf-8')
prepare = (ROOT / 'scripts/prepare-xnu.sh').read_text(encoding='utf-8')
assert '0075-b2l-darwin27-system-calls.patch" \\\n  "$repo_root/patches/0076-b2l-spawnattr27.patch" \\\n' \
    '  "$repo_root/patches/0077-b2l-metal-apps.patch"\n' in prepare, 'prepare-xnu.sh applies 0075, 0076, then 0077'
assert re.findall(r'^\+\+\+ b/(\S+)', text, re.M) == \
    ['bsd/kern/kern_exec.c', 'bsd/kern/kern_exit.c', 'osfmk/kern/task.c']
call = text.index('b2l_spawnattr27_fix(px_args.attrp, (size_t)px_args.attr_size, &px_sa)')
assert text.index('copyin(px_args.attrp, &px_sa, px_sa_offset)') < call < text.index('imgp->ip_px_sa = &px_sa;'), \
    'translated after the plain copy and before anything uses it'
assert not [l for l in text.splitlines() if l.startswith('-') and not l.startswith('---') and 'slot == 14' not in l], \
    'only the crash filter is replaced'

HOST = r'''
#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef uint64_t user_addr_t;
typedef uint32_t sigset_t;
/* bsd/sys/spawn_internal.h of xnu-12377.121.6: the fields in their order */
struct _posix_spawnattr {
	short psa_flags, flags_padding; sigset_t psa_sigdefault, psa_sigmask; int psa_pgroup, psa_binprefs[4];
	int psa_pcontrol, psa_apptype; uint64_t psa_cpumonitor_percent, psa_cpumonitor_interval, psa_reserved;
	short psa_jetsam_flags, short_padding; int psa_priority, psa_memlimit_active, psa_memlimit_inactive;
	uint64_t psa_qos_clamp; int psa_darwin_role, psa_thread_limit; uint64_t psa_max_addr;
	bool psa_no_smt, psa_4k, psa_tecs; int psa_platform, psa_subcpuprefs[4];
	uint32_t psa_options, psa_port_soft_limit, psa_port_hard_limit, psa_filedesc_soft_limit, psa_filedesc_hard_limit;
	uint32_t psa_crash_behavior; int psa_dataless_iopolicy; uint64_t psa_crash_behavior_deadline;
	uint8_t psa_launch_type; uint16_t psa_sec_flags; uint32_t psa_crash_count, psa_throttle_timeout;
	uint32_t psa_kqworkloop_soft_limit, psa_kqworkloop_hard_limit, psa_conclave_mem_limit;
	void *psa_ports, *psa_mac_extensions, *psa_coalition_info, *psa_persona_info, *psa_posix_cred_info;
	char *psa_subsystem_root_path, *psa_conclave_id;
};
static int copies, refuse, traces;
static int copyin(user_addr_t from, void *to, size_t n)
{
	copies++;
	if (refuse) return 14;
	memcpy(to, (const void *)(uintptr_t)from, n); return 0;
}
static void b2l_early_trace(const char *f, ...) { (void)f; traces++; }
#include "b2l_spawnattr27.h"
static void put32(uint8_t *b, size_t at, uint32_t v) { memcpy(b + at, &v, 4); }
int main(void)
{
	uint8_t user[256]; struct _posix_spawnattr px = {0}, before;
	/* what launchd 27 sets for a daemon: the bytes malloc left in the padding are not zero */
	memset(user, 0, sizeof(user)); memset(user + 169, 0xa5, 3); memset(user + 177, 0xa5, 3);
	put32(user, 92, 64); put32(user, 132, 5000); put32(user, 140, 1000);
	user[168] = 3; put32(user, 172, 0x80000201u); user[176] = 1; put32(user, 180, 7); put32(user, 184, 10);
	put32(user, 188, 500); put32(user, 192, 1000); put32(user, 196, 42);
	memset(user + 200, 0xff, 56);

	copies = 0; assert(copyin((user_addr_t)(uintptr_t)user, &px, offsetof(struct _posix_spawnattr, psa_ports)) == 0);
	/* boot 119: crash count and throttle taken as the limits, padding as security flags */
	assert(px.psa_kqworkloop_soft_limit == 7 && px.psa_kqworkloop_hard_limit == 10 && px.psa_sec_flags == 0xa5a5);
	assert(b2l_spawnattr27_fix((user_addr_t)(uintptr_t)user, 256, &px) == 0 && copies == 2);
	assert(px.psa_kqworkloop_soft_limit == 500 && px.psa_kqworkloop_hard_limit == 1000);
	assert(px.psa_crash_count == 7 && px.psa_throttle_timeout == 10 && px.psa_conclave_mem_limit == 42);
	assert(px.psa_launch_type == 3 && px.psa_sec_flags == 0x201);
	assert(px.psa_thread_limit == 64 && px.psa_port_soft_limit == 5000 && px.psa_filedesc_soft_limit == 1000);
	assert(!px.psa_ports && !px.psa_mac_extensions && !px.psa_coalition_info && !px.psa_conclave_id);

	/* no limits asked: none given */
	memset(user, 0, sizeof(user)); put32(user, 184, 10); memcpy(&px, user, 192);
	assert(b2l_spawnattr27_fix((user_addr_t)(uintptr_t)user, 256, &px) == 0);
	assert(!px.psa_kqworkloop_soft_limit && !px.psa_kqworkloop_hard_limit && px.psa_throttle_timeout == 10);

	/* iOS 26, and any size not known: left as read, nothing more copied */
	static const size_t other[] = { 248, 0, 8, 255, 257, 264, 1u << 20 };
	for (size_t i = 0; i < sizeof(other) / sizeof(other[0]); i++) {
		memset(&px, 0x5a, sizeof(px)); before = px; copies = 0;
		assert(b2l_spawnattr27_fix((user_addr_t)(uintptr_t)user, other[i], &px) == 0);
		assert(!copies && !memcmp(&px, &before, sizeof(px)));
	}
	/* a bad address is reported, and nothing half-done is kept */
	memset(&px, 0x5a, sizeof(px)); before = px; refuse = 1;
	assert(b2l_spawnattr27_fix((user_addr_t)(uintptr_t)user, 256, &px) == 14 && !memcmp(&px, &before, sizeof(px)));
	refuse = 0;
	for (int i = 0; i < 20; i++) assert(b2l_spawnattr27_fix((user_addr_t)(uintptr_t)user, 256, &px) == 0);
	assert(traces == 4);
	puts("iOS 27 spawn attributes: limits, throttle, flags, iOS 26 untouched PASS");
	return 0;
}
'''
with tempfile.TemporaryDirectory(prefix='b2l-spawnattr27-') as td:
    src = Path(td) / 'spawnattr27.c'
    src.write_text(HOST, encoding='utf-8')
    exe = Path(td) / 'spawnattr27'
    subprocess.run(['clang', '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-g', '-I', str(ROOT / 'xnu-overlay/bsd/kern'),
                    str(src), '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
print('patch 0076: iOS 27 posix_spawn attributes PASS')
