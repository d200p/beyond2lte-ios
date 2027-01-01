/* SPDX-License-Identifier: BSD-2-Clause */
/* Built-in development policy for the explicitly unsigned B2L port.
 * This registers the name queried by libsystem_sandbox; it does not implement
 * production profile enforcement. Round 154: the apps the owner installs are
 * kept from the owner's files (b2l_sandbox_fence.h). Container paths are reported, not enforced
 * (b2l_sandbox_container.h, b2l_sandbox_identity.h). Private development
 * extension capabilities have separate bounded lifetime bookkeeping. */
#if defined(ARM64_BOARD_CONFIG_B2L) && CONFIG_MACF
struct componentname; struct vnode_attr;    /* mac_policy.h only names them, inside its prototypes */
#include <sys/types.h>
#include <sys/systm.h>
#include <sys/errno.h>
#include <sys/kauth.h>
#include <sys/proc.h>
#include <sys/proc_private.h>
#include <sys/random.h>
#include <kern/locks.h>
#include <sys/priv.h>
#include <sys/codesign.h>
#include <security/mac_policy.h>
#include <os/atomic_private.h>
#include <os/refcnt.h>
#include <kern/kalloc.h>
#include <libkern/crypto/sha2.h>
#include <kern/mach_filter.h>
#include <arm64/b2l_arm64e_compat.h>
#include <arm64/b2l_diag.h>
#include <sys/proc_internal.h>
#include <sys/resourcevar.h>
#include <kern/clock.h>
#include <mach/mach_time.h>
#include <pexpert/pexpert.h>
#include <sys/vnode.h>
#include <sys/fcntl.h>
#include <sys/unistd.h>
#include <sys/file.h>
#include <sys/namei.h>
#include <mach/mach_types.h>
#include "b2l_amfi.h"
#include "b2l_fence_rules.h"

void b2l_sandbox_register(void);

static _Atomic uint64_t b2l_sandbox_seen[2];
static _Atomic uint32_t b2l_sandbox_other_seen;
static _Atomic uint64_t b2l_sandbox_priv_seen[2]; /* refused, granted */
static _Atomic uint32_t b2l_sandbox_other_priv_seen;
static bool b2l_sandbox_registered; /* only written by the BSD init thread */
static mac_policy_handle_t b2l_sandbox_handle;

static bool
b2l_sandbox_development_enabled(void)
{
    return b2l_arm64e_compat_enabled() && !cs_process_global_enforcement();
}

static bool b2l_fence_may_hand_on(proc_t process, const char *path, bool write);
#define B2L_EXT_MAY_ISSUE(process, path, write) b2l_fence_may_hand_on(process, path, write)
#include "b2l_sandbox_extensions.h"
static LCK_GRP_DECLARE(b2l_sandbox_container_group, "b2l_sandbox_container");
static LCK_SPIN_DECLARE(b2l_sandbox_container_lock, &b2l_sandbox_container_group);
#define B2L_SANDBOX_CONTAINER_LOCK() lck_spin_lock(&b2l_sandbox_container_lock)
#define B2L_SANDBOX_CONTAINER_UNLOCK() lck_spin_unlock(&b2l_sandbox_container_lock)
#include "b2l_sandbox_container.h"
/* At most 32 container lines per boot: sizes and sources only, never paths. */
static _Atomic uint32_t b2l_sandbox_container_traces;
#define B2L_SANDBOX_TRACE(...) do { \
    if (os_atomic_inc_orig(&b2l_sandbox_container_traces, relaxed) < 32) printf(__VA_ARGS__); \
} while (0)
#define B2L_PROC_UNIQUEID(p) proc_uniqueid(p)
#define B2L_PROC_ARGSLEN(p) ((size_t)(p)->p_argslen)
#define B2L_PROC_USER_STACK(p) ((p)->user_stack)
#include "b2l_sandbox_identity.h"
#include "b2l_sandbox_fence.h"
#include "b2l_sandbox_priv.h"
#include "b2l_mach_filter.h"

/* At most129 operation and 136 privilege lines per boot, regardless of callers.
 * Only numeric API identifiers are logged; no task names, IDs or user data. */
static void
b2l_sandbox_log_operation(int operation)
{
    if (operation >= 0 && operation < 128) {
        unsigned index = (unsigned)operation / 64u;
        uint64_t bit = UINT64_C(1) << ((unsigned)operation % 64u);
        if (!(os_atomic_or_orig(&b2l_sandbox_seen[index], bit, relaxed) & bit)) {
            printf("B2L Sandbox: operation %d\n", operation);
        }
    } else if (!os_atomic_xchg(&b2l_sandbox_other_seen, 1u, relaxed)) {
        printf("B2L Sandbox: unrecognized operation range\n");
    }
}

/* Verified iOS26 op0x43 is two pointers to64-bit outputs. Keep the successful
 * zero-output contract, rather than the older A5 ENOENT behavior for this op.
 * A later copyout failure may follow an already completed earlier copyout,
 * matching normal copyio semantics; no fabricated nonzero outputs are used. */
static int
b2l_sandbox_container_expected(user_addr_t argument)
{
    struct { user64_addr_t expected; user64_addr_t restricted; } outputs;
    const uint64_t none = 0;
    int error = copyin(argument, &outputs, sizeof(outputs));
    if (error) return error;
    if (outputs.expected) {
        error = copyout(&none, outputs.expected, sizeof(none));
        if (error) return error;
    }
    if (outputs.restricted) {
        error = copyout(&none, outputs.restricted, sizeof(none));
    }
    return error;
}

static int
b2l_sandbox_syscall(struct proc *process, int operation, user_addr_t argument)
{
    /* Also gate callbacks, so an enforcement transition cannot leave this
     * provider permissive after its boot-time registration decision. */
    if (!b2l_sandbox_development_enabled() || !proc_is64bit(process)) {
        return ENOPOLICY;
    }
    b2l_sandbox_log_operation(operation);
    switch (operation) {
    case 2: /* sandbox_check: identity only for sandbox-entitled processes */
        return b2l_sandbox_check_query(process, argument);
    case 4: /* container path: the caller's spawn container, else HOME if entitled */
        return b2l_sandbox_container_path(process, argument);
    case 5: case 6: case 7: case 0x50:
        return b2l_extension_syscall(process, operation, argument);
    case 0x43:
        return b2l_sandbox_container_expected(argument);
    default:
        /* Explicit unconfined development behavior, matching the A5 port. */
        return 0;
    }
}

/* Round 122: the caller's own entitlement decides (b2l_sandbox_priv.h). Called
 * with the credential the kernel checks, which the caller keeps alive.
 * b2l_priv=0 in the boot-args goes back to the work interval alone. */
static int
b2l_sandbox_priv_grant(kauth_cred_t credential, int privilege)
{
    if (!b2l_sandbox_development_enabled()) return EPERM;
    if (privilege == PRIV_WORK_INTERVAL) return 0;
    static uint32_t enabled = UINT32_MAX;
    if (enabled == UINT32_MAX) {
        uint32_t value = 1;
        (void)PE_parse_boot_argn("b2l_priv", &value, sizeof(value));
        enabled = value != 0;
    }
    const int index = b2l_priv_index(privilege);
    if (index < 0) {
        if (os_atomic_inc_orig(&b2l_sandbox_other_priv_seen, relaxed) < 8) {
            printf("B2L Sandbox: privilege %d unknown, not granted\n", privilege);
        }
        return EPERM;
    }
    const bool granted = enabled && b2l_amfi_cred_bool(credential, b2l_priv_entitlements[index].entitlement);
    const uint64_t bit = UINT64_C(1) << (unsigned)index;
    if (!(os_atomic_load(&b2l_sandbox_priv_seen[granted], relaxed) & bit) &&
        !(os_atomic_or_orig(&b2l_sandbox_priv_seen[granted], bit, relaxed) & bit)) {
        printf("B2L Sandbox: privilege %d %s (%s)\n", privilege, granted ? "granted" : "not granted",
            b2l_priv_entitlements[index].entitlement);
    }
    return granted ? 0 : EPERM;
}

/* Record the container launchd passed in the Sandbox spawn attributes.
 * Never refuses a launch. */
static int
b2l_sandbox_launch(proc_t process, pid_t parent __unused, pid_t responsible __unused,
    void *attr, size_t length, launch_constraint_data_t constraints __unused,
    char **failure __unused, size_t *failure_length __unused)
{
    if (!b2l_sandbox_development_enabled() || process == NULL) return 0;
    b2l_sandbox_container_record(proc_uniqueid(process), attr, length);
    b2l_fence_launched(process, attr != NULL);
    if (attr != NULL) {
        const char *path;
        size_t len = b2l_sandbox_spawn_container(attr, length, &path);
        B2L_SANDBOX_TRACE("B2L Sandbox: spawn attributes %zu bytes, container %s (%zu bytes)\n",
            length, len ? "recorded" : "absent", len ? len + 1 : 0);
    }
    return 0;
}

/* Round 115 (B2LBacklight.h): the brightness service goes when backboardd ends
 * soon after its start (round 121), so it is told how long backboardd lived. */
extern void b2l_backlight_backboardd_ended(uint64_t lived);
/* round 144: so does the proximity sensor (B2LHIDSensors.h) */
extern void b2l_hid_sensors_backboardd_ended(void);

static uint64_t
b2l_sandbox_seconds_lived(proc_t process)
{
    uint64_t ns = 0;
    const uint64_t start = process->p_stats != NULL ? process->p_stats->ps_start : 0, now = mach_absolute_time();
    if (start != 0 && now > start) {
        absolutetime_to_nanoseconds(now - start, &ns);
    }
    return ns / NSEC_PER_SEC;
}

/* Which processes proc_iterate() below looks at. Chosen here, with the list locked, no other one is waited for: proc_find()
 * waits for a process in the middle of its exec, sixteen seconds of the start's rush in boots 161 and 162. */
static int
b2l_launchd_named(proc_t process, void *name)
{
    return proc_ppid(process) == 1 && strcmp(proc_best_name(process), name) == 0;
}

/* Round 144, bsd/dev/b2l_shub.c: how long launchd's SpringBoard has lived, in seconds; 0 when there is none. */
static int
b2l_home_screen_one(proc_t process, void *seconds)
{
    if (proc_ppid(process) == 1 && strncmp(proc_best_name(process), "SpringBoard", sizeof("SpringBoard")) == 0) {
        *(uint64_t *)seconds = b2l_sandbox_seconds_lived(process);
        return PROC_RETURNED_DONE;
    }
    return PROC_RETURNED;
}

extern uint64_t b2l_home_screen_seconds(void);
uint64_t
b2l_home_screen_seconds(void)
{
    uint64_t seconds = 0;
    proc_iterate(PROC_ALLPROCLIST, b2l_home_screen_one, &seconds, b2l_launchd_named, __DECONST(void *, "SpringBoard"));
    return seconds;
}

/* Also for it: launchd's locationd is ended once, when the Home Screen has long been there, and launchd starts it again
 * with the library that tells it of the motion sensors. How many there were. */
static int
b2l_locationd_end_one(proc_t process, void *count)
{
    if (proc_ppid(process) == 1 && strncmp(proc_best_name(process), "locationd", sizeof("locationd")) == 0) {
        psignal(process, SIGKILL);
        *(int *)count += 1;
    }
    return PROC_RETURNED;
}

extern int b2l_locationd_end(void);
int
b2l_locationd_end(void)
{
    int count = 0;
    proc_iterate(PROC_ALLPROCLIST, b2l_locationd_end_one, &count, b2l_launchd_named, __DECONST(void *, "locationd"));
    return count;
}

extern int b2l_respawn_kept_pid;        /* b2l_exec_gpu_ui.h */

static void
b2l_sandbox_process_exit(proc_t process)
{
    /* the program that stays is gone (round 174): whoever gets its number next is to end as any other */
    int kept = proc_pid(process);
    (void)__atomic_compare_exchange_n(&b2l_respawn_kept_pid, &kept, 0, false, __ATOMIC_RELEASE, __ATOMIC_RELAXED);
    b2l_sandbox_container_forget(proc_uniqueid(process));
    b2l_fence_forget(proc_uniqueid(process));
    /* launchd's own one: the Metal tests start children of the same name (userspace/b2l-gpu.c) */
    if (proc_ppid(process) == 1 && strncmp(proc_best_name(process), "backboardd", sizeof("backboardd")) == 0) {
        b2l_backlight_backboardd_ended(b2l_sandbox_seconds_lived(process));
        b2l_hid_sensors_backboardd_ended();
    }
    b2l_extension_process_exit(process);
}

static const struct mac_policy_ops b2l_sandbox_ops = {
    .mpo_policy_syscall = b2l_sandbox_syscall,
    .mpo_priv_grant = b2l_sandbox_priv_grant,
    .mpo_proc_notify_exit = b2l_sandbox_process_exit,
    .mpo_proc_check_launch_constraints = b2l_sandbox_launch,
    /* the fence */
    .mpo_vnode_check_open = b2l_fence_open,
    .mpo_vnode_check_access = b2l_fence_access,
    .mpo_vnode_check_create = b2l_fence_create,
    .mpo_vnode_check_unlink = b2l_fence_unlink,
    .mpo_vnode_check_rename = b2l_fence_rename,
    .mpo_vnode_check_link = b2l_fence_link,
    .mpo_vnode_check_clone = b2l_fence_clone,
    .mpo_vnode_check_exchangedata = b2l_fence_exchange,
    .mpo_vnode_check_truncate = b2l_fence_truncate,
    .mpo_vnode_check_setattrlist = b2l_fence_setattrlist,
    .mpo_vnode_check_setmode = b2l_fence_setmode,
    .mpo_vnode_check_setflags = b2l_fence_setflags,
    .mpo_vnode_check_setowner = b2l_fence_setowner,
    .mpo_vnode_check_setutimes = b2l_fence_setutimes,
    .mpo_vnode_check_setacl = b2l_fence_setacl,
    .mpo_vnode_check_setextattr = b2l_fence_setextattr,
    .mpo_vnode_check_deleteextattr = b2l_fence_deleteextattr,
    .mpo_vnode_check_getextattr = b2l_fence_getextattr,
    .mpo_vnode_check_fsgetpath = b2l_fence_fsgetpath,
    .mpo_vnode_check_searchfs = b2l_fence_searchfs,
    .mpo_vnode_check_uipc_bind = b2l_fence_bind,
    .mpo_vnode_check_uipc_connect = b2l_fence_connect,
    .mpo_vnode_check_exec = b2l_fence_exec,
    .mpo_proc_check_fork = b2l_fence_fork,
    .mpo_proc_check_signal = b2l_fence_signal,
    .mpo_proc_check_get_task_with_flavor = b2l_fence_task,
    .mpo_proc_check_debug = b2l_fence_debug,
    .mpo_proc_check_proc_info = b2l_fence_proc_info,
    .mpo_system_check_sysctlbyname = b2l_fence_sysctl,
    .mpo_iokit_check_open = b2l_fence_driver,
};

static struct mac_policy_conf b2l_sandbox_conf = {
    .mpc_name = "Sandbox",
    .mpc_fullname = "B2L unsigned development Sandbox policy",
    .mpc_ops = &b2l_sandbox_ops,
};

/* Round 176 (after Scion's e6e83b66f): a request to a driver's socket that only iOS's own services have a reason to make -- the radio
 * off, another network -- and that no policy hook is asked about. True: whoever makes it is inside the fence, and is refused. */
bool b2l_fence_refuses_setting(const char *what);
bool
b2l_fence_refuses_setting(const char *what)
{
    kauth_cred_t credential = kauth_cred_get_with_ref();
    const enum b2l_fence_kind kind = b2l_fence_kind_of(credential);
    kauth_cred_unref(&credential);
    if (!b2l_fence_inside(kind)) return false;
    b2l_fence_say(B2L_FENCE_DRIVERS, kind, "a setting of", what, "refused");
    return true;
}

/* Invoked by mac_policy_init(), before machine_lockdown and userspace exec.
 * No NOTLATE/UNLOADOK flag: it is a permanent built-in development provider.
 * A real preexisting Sandbox policy wins through mac_policy_register EEXIST. */
void
b2l_sandbox_register(void)
{
    if (!b2l_sandbox_development_enabled() || b2l_sandbox_registered) return;
    int error = mac_policy_register(&b2l_sandbox_conf, &b2l_sandbox_handle, NULL);
    if (!error) {
        b2l_sandbox_registered = true;
        kern_return_t filter_error = b2l_mach_filter_register();
        printf("B2L Sandbox: Mach filter v1 provider %s (%d)\n",
            filter_error ? "not registered" : "registered", filter_error);
    }
    printf("B2L Sandbox: development provider %s (%d)\n",
        error ? "not registered" : "registered", error);
}
#endif /* ARM64_BOARD_CONFIG_B2L && CONFIG_MACF */
