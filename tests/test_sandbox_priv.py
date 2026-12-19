#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""The privilege answers of xnu-overlay/bsd/kern/b2l_sandbox.c: the entitlement
of the caller decides, an unlisted privilege is refused, the log is bounded."""
import pathlib, re, shutil, subprocess, tempfile, os

root = pathlib.Path(__file__).resolve().parents[1]
kern = root / 'xnu-overlay/bsd/kern'
source = (kern / 'b2l_sandbox.c').read_text(encoding='utf-8')
grant = source[source.index('static int\nb2l_sandbox_priv_grant('):]
grant = grant[:grant.index('\n}\n') + 3]
seen = ''.join(re.findall(r'^static _Atomic uint\d+_t b2l_sandbox(?:_other)?_priv_seen[^\n]*\n', source, re.M))
assert seen.count('\n') == 2
names = re.findall(r'\{ (PRIV_\w+), "((?:com\.apple\.|vm-)[\w.\-]+)" \}', (kern / 'b2l_sandbox_priv.h').read_text(encoding='utf-8'))
# bsd/sys/priv.h of the pinned XNU
numbers = {n: int(v) for v, n in (line.split() for line in '''
1000 PRIV_ADJTIME
1001 PRIV_PROC_UUID_POLICY
1002 PRIV_GLOBAL_PROC_INFO
1003 PRIV_SYSTEM_OVERRIDE
1004 PRIV_HW_DEBUG_DATA
1005 PRIV_SELECTIVE_FORCED_IDLE
1007 PRIV_DARKBOOT
1008 PRIV_WORK_INTERVAL
1010 PRIV_AUDIO_LATENCY
1011 PRIV_KTRACE_BACKGROUND
1012 PRIV_SETPRIORITY_DARWIN_ROLE
1013 PRIV_PACKAGE_EXTENSIONS
1015 PRIV_PROC_CPUMON_OVERRIDE
6000 PRIV_VM_PRESSURE
6001 PRIV_VM_JETSAM
10000 PRIV_NET_PRIVILEGED_TRAFFIC_CLASS
10001 PRIV_NET_PRIVILEGED_SOCKET_DELEGATE
10002 PRIV_NET_INTERFACE_CONTROL
10003 PRIV_NET_PRIVILEGED_NETWORK_STATISTICS
10004 PRIV_NET_PRIVILEGED_NECP_POLICIES
10005 PRIV_NET_RESTRICTED_AWDL
10006 PRIV_NET_PRIVILEGED_NECP_MATCH
10007 PRIV_NET_QOSMARKING_POLICY_OVERRIDE
10008 PRIV_NET_RESTRICTED_INTCOPROC
10010 PRIV_NET_RESTRICTED_MULTIPATH_EXTENDED
10011 PRIV_NET_RESTRICTED_ROUTE_NC_READ
10014 PRIV_NET_VALIDATED_RESOLVER
10015 PRIV_NET_CUSTOM_PROTOCOL
10016 PRIV_NET_PRIVILEGED_NECP_DROP_ALL_BYPASS
10017 PRIV_NET_PRIVILEGED_IPSEC_WAKE_PACKET
10018 PRIV_NET_RESTRICTED_MANAGEMENT_DATA
11000 PRIV_NETINET_RESERVEDPORT
11001 PRIV_NETINET_TCP_KA_OFFLOAD
12000 PRIV_SKYWALK_REGISTER_USER_PIPE
12001 PRIV_SKYWALK_REGISTER_KERNEL_PIPE
12002 PRIV_SKYWALK_REGISTER_NET_IF
12003 PRIV_SKYWALK_REGISTER_FLOW_SWITCH
12010 PRIV_SKYWALK_OBSERVE_ALL
12011 PRIV_SKYWALK_OBSERVE_STATS
14000 PRIV_VFS_OPEN_BY_ID
14001 PRIV_VFS_MOVE_DATA_EXTENTS
14002 PRIV_VFS_SNAPSHOT
14004 PRIV_VFS_DATALESS_RESOLVER
14006 PRIV_VFS_SETSIZE
'''.split('\n') if line)}
assert len({n for n, _ in names}) == len(names) == len({e for _, e in names})
assert {n for n, _ in names} == set(numbers) - {'PRIV_WORK_INTERVAL'}
body = r'''
#include <assert.h>
#include <errno.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#define os_atomic_or_orig(p,v,m) atomic_fetch_or_explicit((p),(v),memory_order_##m)
#define os_atomic_load(p,m) atomic_load_explicit((p),memory_order_##m)
#define os_atomic_inc_orig(p,m) atomic_fetch_add_explicit((p),1,memory_order_##m)
struct ucred { const char *entitlement; };
typedef struct ucred *kauth_cred_t;
static bool active = true;
static bool b2l_sandbox_development_enabled(void) { return active; }
static uint32_t boot_value = 1;
static int PE_parse_boot_argn(const char *name, void *value, int size)
{ assert(!strcmp(name, "b2l_priv") && size == 4); memcpy(value, &boot_value, 4); return 1; }
static bool b2l_amfi_cred_bool(struct ucred *c, const char *name)
{ return c && c->entitlement && !strcmp(c->entitlement, name); }
static unsigned lines; static char last[160];
static int test_printf(const char *format, ...)
{ va_list a; va_start(a, format); vsnprintf(last, sizeof(last), format, a); va_end(a); lines++; return 0; }
''' + ''.join(f'#define {n} {v}\n' for n, v in numbers.items()) + seen + \
    f'#include "{(kern / "b2l_sandbox_priv.h").as_posix()}"\n#define printf test_printf\n' + grant + r'''
#undef printf
int main(void)
{
    struct ucred none = { 0 }, delegate = { "com.apple.private.network.socket-delegate" };
    if (OFF) {
        boot_value = 0;
        assert(!b2l_sandbox_priv_grant(&none, PRIV_WORK_INTERVAL));
        assert(b2l_sandbox_priv_grant(&delegate, 10001) == EPERM);
        puts("b2l_priv=0 keeps the work interval alone");
        return 0;
    }
    assert(!b2l_sandbox_priv_grant(&none, PRIV_WORK_INTERVAL) && !lines);
    assert(!b2l_sandbox_priv_grant(&delegate, 10001) && lines == 1 && strstr(last, "10001 granted"));
    assert(b2l_sandbox_priv_grant(&none, 10001) == EPERM && lines == 2 && strstr(last, "not granted"));
    assert(b2l_sandbox_priv_grant(NULL, 10001) == EPERM && lines == 2);
    assert(b2l_sandbox_priv_grant(&delegate, 10004) == EPERM && lines == 3);
    for (unsigned i = 0; i < B2L_PRIV_COUNT; i++) {
        struct ucred right = { b2l_priv_entitlements[i].entitlement };
        for (unsigned j = 0; j < B2L_PRIV_COUNT; j++) {
            assert((b2l_sandbox_priv_grant(&right, b2l_priv_entitlements[j].privilege) == 0) == (i == j));
        }
    }
    const unsigned all = lines;
    assert(all == 2 * B2L_PRIV_COUNT);
    for (int p = -100; p < 20000; p++) {
        if (p != PRIV_WORK_INTERVAL) assert(b2l_sandbox_priv_grant(&none, p) == EPERM);
    }
    assert(lines == all + 8);
    active = false;
    assert(b2l_sandbox_priv_grant(&delegate, 10001) == EPERM && b2l_sandbox_priv_grant(&none, PRIV_WORK_INTERVAL) == EPERM);
    puts("sandbox privileges: entitlement decides, unknown ones refused, bounded log passed");
    return 0;
}
'''
with tempfile.TemporaryDirectory(prefix='b2l-priv-') as td:
    d = pathlib.Path(td)
    compiler = os.getenv('CLANG') or shutil.which('clang')
    assert compiler, 'clang required'
    for off in (0, 1):
        (d / 'test.c').write_text(body.replace('if (OFF)', f'if ({off})'))
        subprocess.run([compiler, '-std=c11', '-Wall', '-Wextra', '-Werror', '-g', '-fsanitize=address,undefined',
                        str(d / 'test.c'), '-o', str(d / 'test')], check=True)
        subprocess.run([str(d / 'test')], check=True)
