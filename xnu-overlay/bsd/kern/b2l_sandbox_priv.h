/* SPDX-License-Identifier: BSD-2-Clause */
/* Round 122: which entitlement answers which privilege request.
 * A process that is not root asks the MAC policies (priv_check_cred, then
 * mac_priv_grant). Only the work interval was granted before, so a daemon that
 * runs as a user of its own was refused what its entitlement allows: the
 * network requests it makes for an app (socket delegation) failed more than
 * 6000 times in one evening (boot 121), in trustd, geod, mDNSResponder, ...
 * The privilege numbers are XNU's (bsd/sys/priv.h); the entitlement names are
 * the ones the process declares in its own signature. A privilege that is not
 * listed stays refused. */
#ifndef B2L_SANDBOX_PRIV_H
#define B2L_SANDBOX_PRIV_H

struct b2l_priv_entitlement { int privilege; const char *entitlement; };

static const struct b2l_priv_entitlement b2l_priv_entitlements[] = {
    { PRIV_ADJTIME, "com.apple.adjtime" },
    { PRIV_PROC_UUID_POLICY, "com.apple.private.kernel.uuid-policy" },
    { PRIV_GLOBAL_PROC_INFO, "com.apple.private.kernel.global-proc-info" },
    { PRIV_SYSTEM_OVERRIDE, "com.apple.private.kernel.system-override" },
    { PRIV_HW_DEBUG_DATA, "com.apple.private.kernel.hw-debug-data" },
    { PRIV_SELECTIVE_FORCED_IDLE, "com.apple.private.kernel.selective-forced-idle" },
    { PRIV_DARKBOOT, "com.apple.private.kernel.darkboot" },
    { PRIV_AUDIO_LATENCY, "com.apple.private.kernel.audio_latency" },
    { PRIV_KTRACE_BACKGROUND, "com.apple.private.kernel.ktrace-background" },
    { PRIV_SETPRIORITY_DARWIN_ROLE, "com.apple.private.kernel.setpriority-darwin-role" },
    { PRIV_PACKAGE_EXTENSIONS, "com.apple.private.kernel.set-package-extensions" },
    { PRIV_PROC_CPUMON_OVERRIDE, "com.apple.private.kernel.override-cpumon" },
    { PRIV_VM_JETSAM, "com.apple.private.kernel.jetsam" },
    { PRIV_VM_PRESSURE, "vm-pressure-level" },
    { PRIV_NET_PRIVILEGED_TRAFFIC_CLASS, "com.apple.private.network.privileged-traffic-class" },
    { PRIV_NET_PRIVILEGED_SOCKET_DELEGATE, "com.apple.private.network.socket-delegate" },
    { PRIV_NET_INTERFACE_CONTROL, "com.apple.private.network.interface-control" },
    { PRIV_NET_PRIVILEGED_NETWORK_STATISTICS, "com.apple.private.network.statistics" },
    { PRIV_NET_PRIVILEGED_NECP_POLICIES, "com.apple.private.necp.policies" },
    { PRIV_NET_RESTRICTED_AWDL, "com.apple.private.network.awdl.restricted" },
    { PRIV_NET_PRIVILEGED_NECP_MATCH, "com.apple.private.necp.match" },
    { PRIV_NET_QOSMARKING_POLICY_OVERRIDE, "com.apple.private.network.qos-marking-policy-override" },
    { PRIV_NET_RESTRICTED_INTCOPROC, "com.apple.private.network.intcoproc.restricted" },
    { PRIV_NET_RESTRICTED_MULTIPATH_EXTENDED, "com.apple.developer.networking.multipath_extended" },
    { PRIV_NET_RESTRICTED_ROUTE_NC_READ, "com.apple.developer.networking.route_nc_read" },
    { PRIV_NET_VALIDATED_RESOLVER, "com.apple.private.validated-resolver" },
    { PRIV_NET_CUSTOM_PROTOCOL, "com.apple.developer.networking.custom-protocol" },
    { PRIV_NET_PRIVILEGED_NECP_DROP_ALL_BYPASS, "com.apple.private.necp.drop_all_bypass" },
    { PRIV_NET_PRIVILEGED_IPSEC_WAKE_PACKET, "com.apple.private.network.ipsec-wake-packet" },
    { PRIV_NET_RESTRICTED_MANAGEMENT_DATA, "com.apple.private.network.management.data" },
    { PRIV_NETINET_RESERVEDPORT, "com.apple.private.network.reserved-port" },
    { PRIV_NETINET_TCP_KA_OFFLOAD, "com.apple.developer.networking.tcp_ka_offload" },
    { PRIV_SKYWALK_REGISTER_USER_PIPE, "com.apple.private.skywalk.register-user-pipe" },
    { PRIV_SKYWALK_REGISTER_KERNEL_PIPE, "com.apple.private.skywalk.register-kernel-pipe" },
    { PRIV_SKYWALK_REGISTER_NET_IF, "com.apple.private.skywalk.register-net-if" },
    { PRIV_SKYWALK_REGISTER_FLOW_SWITCH, "com.apple.private.skywalk.register-flow-switch" },
    { PRIV_SKYWALK_OBSERVE_ALL, "com.apple.private.skywalk.observe-all" },
    { PRIV_SKYWALK_OBSERVE_STATS, "com.apple.private.skywalk.observe-stats" },
    { PRIV_VFS_OPEN_BY_ID, "com.apple.private.vfs.open-by-id" },
    { PRIV_VFS_MOVE_DATA_EXTENTS, "com.apple.private.vfs.move-data-extents" },
    { PRIV_VFS_SNAPSHOT, "com.apple.private.vfs.snapshot" },
    { PRIV_VFS_DATALESS_RESOLVER, "com.apple.private.vfs.dataless-resolver" },
    { PRIV_VFS_SETSIZE, "com.apple.private.vfs.setsize" },
};
#define B2L_PRIV_COUNT (sizeof(b2l_priv_entitlements) / sizeof(b2l_priv_entitlements[0]))
_Static_assert(B2L_PRIV_COUNT <= 64, "one bit per entry in the log masks");

/* Index of the entry for this privilege, or -1. */
static int
b2l_priv_index(int privilege)
{
    for (unsigned i = 0; i < B2L_PRIV_COUNT; i++) {
        if (b2l_priv_entitlements[i].privilege == privilege) return (int)i;
    }
    return -1;
}
#endif /* B2L_SANDBOX_PRIV_H */
