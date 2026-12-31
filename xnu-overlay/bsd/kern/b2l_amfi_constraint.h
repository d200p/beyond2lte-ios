/* SPDX-License-Identifier: BSD-2-Clause */
/* Operation 0x66: does the process that an audit token names satisfy a code
 * requirement? Answered from its metadata (b2l_lwcr_eval.h); what that does not
 * understand retains the unavailable response. No trust is granted.
 * Operation 90 answers dyld's amfi_check_dyld_policy_self (see below). */
#ifndef B2L_AMFI_CONSTRAINT_H
#define B2L_AMFI_CONSTRAINT_H
#include "b2l_lwcr_eval.h"
#define B2L_AMFI_CONSTRAINT_MAX 0x4000u
#define B2L_AMFI_CONSTRAINT_RESULT_SIZE 0x404u
/* Observed stock AMFI result for unsupported running-process constraints. */
#define B2L_AMFI_CONSTRAINT_UNSUPPORTED 3u
struct b2l_amfi_constraint_args {
    uint32_t audit_token[8];
    user64_addr_t constraint;
    uint32_t constraint_size;
    uint32_t reserved0;
    user64_addr_t result;
    uint32_t result_size;
    uint32_t reserved1;
};
struct b2l_amfi_constraint_result {
    uint32_t error_code;
    char description[1024];
};
_Static_assert(sizeof(struct b2l_amfi_constraint_args) == 64, "AMFI argument ABI");
_Static_assert(__builtin_offsetof(struct b2l_amfi_constraint_args, constraint) == 0x20, "AMFI constraint ABI");
_Static_assert(__builtin_offsetof(struct b2l_amfi_constraint_args, result) == 0x30, "AMFI result pointer ABI");
_Static_assert(sizeof(struct b2l_amfi_constraint_result) == B2L_AMFI_CONSTRAINT_RESULT_SIZE, "AMFI result ABI");

/* The stock syscall copies its diagnostic result on input/evaluation errors
 * once a valid result pointer/capacity is known. Preserve that dual contract. */
static int
b2l_amfi_constraint_reply(user64_addr_t output, uint32_t code,
    const char *description, int status)
{
    struct b2l_amfi_constraint_result result;
    bzero(&result, sizeof(result));
    result.error_code = code;
    strlcpy(result.description, description, sizeof(result.description));
    int error = copyout(&result, output, sizeof(result));
    return error ? error : status;
}

/* dyld's amfi_check_dyld_policy_self(input, &output): {u64 input flags, u64 output
 * pointer}. Without an answer dyld uses its most restrictive policy and refuses
 * @rpath/@loader_path, so apps with embedded frameworks (MomentsUIService on
 * 0105) die at launch with "security policy does not allow @ path expansion".
 * Grant @-path expansion as release iOS does, except to set-user/group-ID
 * processes. DYLD_* variables, insertion and interposing stay disallowed. */
#define B2L_AMFI_SYSCALL_DYLD_POLICY_SELF 90
#define B2L_AMFI_DYLD_OUTPUT_ALLOW_AT_PATH (1ull << 0)
#define B2L_AMFI_DYLD_OUTPUT_ALLOW_PATH_VARS (1ull << 1)
#define B2L_AMFI_DYLD_OUTPUT_ALLOW_FAILED_INSERTION (1ull << 5)
#define B2L_AMFI_DYLD_OUTPUT_ALLOW_LIBRARY_INTERPOSING (1ull << 6)
struct b2l_amfi_dyld_policy_args {
    uint64_t input_flags;
    user64_addr_t output;
};
_Static_assert(sizeof(struct b2l_amfi_dyld_policy_args) == 16, "AMFI dyld policy ABI");
/* Only backboardd may honour DYLD_INSERT_LIBRARIES, for the GPU translation
 * layer, and a library that fails to load must not stop it. */
extern int b2l_gpu_ui_is_ready(void);
/* S10 port: and every app, for the keyboard relief library (b2l-kbd.c,
 * b2l_kbd_paths.h). */
#include "b2l_kbd_paths.h"
extern int b2l_kbd_is_ready(void);
static bool
b2l_amfi_gpu_ui_process(struct proc *process)
{
    char path[256];
    int length = sizeof(path);
    if (!b2l_gpu_ui_is_ready()) return false;
    vnode_t vnode = proc_getexecutablevnode(process);
    if (vnode == NULLVP) return false;
    int error = vn_getpath(vnode, path, &length);
    vnode_put(vnode);
    return !error && (!strcmp(path, "/usr/libexec/backboardd") ||
        (b2l_kbd_is_ready() && b2l_kbd_app_path(path)));
}

/* Round 126: and the programs of the phone's devices (b2l_device_paths.h):
 * bluetoothd and BlueTool for Bluetooth, cameracaptured for the camera. Their
 * libraries replace calls of theirs (dyld's interposing), which backboardd's
 * and the apps' do not, so only these get that right as well. */
#include "b2l_device_paths.h"
extern int b2l_bt_tool_is_ready(void);
extern int b2l_cam_is_ready(void);
/* Round 130: videocodecd too, for the library that registers the software HEVC
 * encoder (userspace/b2l-vtenc.c). That one replaces no call, so videocodecd
 * gets the insertion and not the interposing; nor do airplayd (round 146, the
 * same library), mediaplaybackd (round 177, the same), locationd (round 144,
 * userspace/b2l-motion.h) and gpsd (round 144, userspace/gnss27). nfcd (round 177,
 * userspace/nfc27) gets both: its library stands before the functions of Apple's NFC
 * driver. The program of the process, or
 * B2L_DEVICE_NONE when it is none of the list or its library is not there. */
extern int b2l_vtenc_is_ready(void);
extern int b2l_shub_tells_locationd(void);
extern int b2l_gnss_is_ready(void);
extern int b2l_ipa_is_ready(void);     /* round 153: installd (userspace/ipa27), the insertion alone */
extern int b2l_nfc_is_ready(void);
static int
b2l_amfi_device_which(struct proc *process)
{
    char path[64];
    int length = sizeof(path);
    if (!b2l_bt_tool_is_ready() && !b2l_cam_is_ready() && !b2l_vtenc_is_ready() &&
        !b2l_shub_tells_locationd() && !b2l_gnss_is_ready() && !b2l_ipa_is_ready() && !b2l_nfc_is_ready()) return B2L_DEVICE_NONE;
    vnode_t vnode = proc_getexecutablevnode(process);
    if (vnode == NULLVP) return B2L_DEVICE_NONE;
    int error = vn_getpath(vnode, path, &length);
    vnode_put(vnode);
    if (error) return B2L_DEVICE_NONE;
    int which = b2l_device_path(path);
    int ready = which == B2L_DEVICE_CAMERA ? b2l_cam_is_ready() : which == B2L_DEVICE_VIDEOCODEC || which == B2L_DEVICE_AIRPLAY ||
        which == B2L_DEVICE_PLAYBACK ? b2l_vtenc_is_ready() :
        which == B2L_DEVICE_LOCATION ? b2l_kbd_is_ready() && b2l_shub_tells_locationd() :
        which == B2L_DEVICE_GPSD ? b2l_gnss_is_ready() : which == B2L_DEVICE_INSTALLD ? b2l_ipa_is_ready() :
        which == B2L_DEVICE_NFCD ? b2l_nfc_is_ready() : which != B2L_DEVICE_NONE && b2l_bt_tool_is_ready();
    return ready ? which : B2L_DEVICE_NONE;
}

static int
b2l_amfi_dyld_policy(struct proc *process, user_addr_t argument)
{
    struct b2l_amfi_dyld_policy_args args;
    int error = copyin(argument, &args, sizeof(args));
    if (error) return error;
    if (!args.output) return EINVAL;
    uint64_t flags = proc_issetugid(process) ? 0 : B2L_AMFI_DYLD_OUTPUT_ALLOW_AT_PATH;
    if (flags && b2l_amfi_gpu_ui_process(process)) {
        flags |= B2L_AMFI_DYLD_OUTPUT_ALLOW_PATH_VARS | B2L_AMFI_DYLD_OUTPUT_ALLOW_FAILED_INSERTION;
    } else if (flags) {
        int which = b2l_amfi_device_which(process);
        if (which != B2L_DEVICE_NONE) {
            flags |= B2L_AMFI_DYLD_OUTPUT_ALLOW_PATH_VARS | B2L_AMFI_DYLD_OUTPUT_ALLOW_FAILED_INSERTION;
            if (which != B2L_DEVICE_VIDEOCODEC && which != B2L_DEVICE_AIRPLAY && which != B2L_DEVICE_LOCATION && which != B2L_DEVICE_GPSD &&
                which != B2L_DEVICE_INSTALLD && which != B2L_DEVICE_PLAYBACK)
                flags |= B2L_AMFI_DYLD_OUTPUT_ALLOW_LIBRARY_INTERPOSING;
        }
    }
    return copyout(&flags, args.output, sizeof(flags));
}

static bool
b2l_amfi_constraint_has_entitlement(const void *entitlements, const char *key)
{
    void *value = b2l_ent_copy_object(entitlements, key);
    b2l_ent_release(value);
    return value != NULL;
}

/* What was asked and not understood, whole: it holds only names of facts,
 * services and entitlements. Each line stays below the console's limit. */
static void
b2l_amfi_constraint_trace(struct proc *process, int error, const uint8_t *bytes, size_t length)
{
    static unsigned counts[2];
    unsigned *lines = &counts[error != 0];
    const char *what = !error ? "no match" : error == EINVAL ? "malformed" : "not understood";
    /* (round 136: sixteen lines for the constraints that did not match, 64 as before for the ones not understood) */
    const unsigned most = error ? 64u : 16u;
    if (__atomic_load_n(lines, __ATOMIC_RELAXED) >= most) return;
    if (length > 384) length = 384;
    for (size_t done = 0; done < length; done += 48) {
        char text[97];
        size_t take = length - done < 48 ? length - done : 48;
        for (size_t i = 0; i < take; i++) snprintf(text + 2 * i, 3, "%02x", bytes[done + i]);
        if (__atomic_fetch_add(lines, 1, __ATOMIC_RELAXED) >= most) return;
        printf("B2L LWCR: pid=%d %s +%lu: %s\n", proc_pid(process), what, (unsigned long)done, text);
    }
}

static int
b2l_amfi_constraint_syscall(struct proc *process, int operation, user_addr_t argument)
{
    if (!b2l_amfi_active() || !proc_is64bit(process)) return ENOPOLICY;
    if (operation == B2L_AMFI_SYSCALL_DYLD_POLICY_SELF) return b2l_amfi_dyld_policy(process, argument);
    if (operation == 0x60) {
        /*
         * Round 126 (boot 126, four times). Read in iOS 27.2.1's own
         * AppleMobileFileIntegrity.framework: amfi_interface_query_bootarg_state()
         * hands the address of one 64-bit word and takes back the state of
         * AMFI's boot arguments. None of them is set here, as on a phone that
         * was not booted with any: 0.
         */
        uint64_t none = 0;
        return copyout(&none, argument, sizeof(none));
    }
    if (operation != 0x66) {
        /* 0x5f is amfi_interface_cdhash_in_trustcache(): there is no trust cache
         * here to look a hash up in, and "not supported" is the true answer. */
        static unsigned unknown;
        if (__atomic_fetch_add(&unknown, 1, __ATOMIC_RELAXED) < 16) {
            char who[33];
            who[0] = 0;
            proc_name(proc_pid(process), who, sizeof(who));
            printf("B2L AMFI: %s[%d] asks operation 0x%x: not supported\n", who, proc_pid(process), operation);
        }
        return ENOTSUP;
    }
    struct b2l_amfi_constraint_args args;
    int error = copyin(argument, &args, sizeof(args));
    if (error) return error;
    if (!args.result || args.result_size != B2L_AMFI_CONSTRAINT_RESULT_SIZE) return EINVAL;
    if (!args.constraint || !args.constraint_size ||
        args.constraint_size > B2L_AMFI_CONSTRAINT_MAX) {
        return b2l_amfi_constraint_reply(args.result, 5,
            "Invalid launch constraint buffer or length; not evaluated", EINVAL);
    }
    if (args.constraint > UINT64_MAX - (args.constraint_size - 1u)) {
        return b2l_amfi_constraint_reply(args.result, 5,
            "Unreadable launch constraint range; not evaluated", EFAULT);
    }
    uint8_t *bytes = kalloc_data(args.constraint_size, Z_WAITOK);
    if (!bytes) return b2l_amfi_constraint_reply(args.result, 5,
        "Constraint allocation failed; not evaluated", ENOMEM);
    error = copyin(args.constraint, bytes, args.constraint_size);
    if (error) {
        kfree_data(bytes, args.constraint_size);
        return b2l_amfi_constraint_reply(args.result, 5,
            "Failed to read launch constraint; not evaluated", error);
    }
    audit_token_t token;
    memcpy(&token, args.audit_token, sizeof(token));
    proc_t target = proc_find_audit_token(token);
    void *entitlements = target ? proc_copy_ent(target) : NULL;
    void *identity = NULL, *der = NULL;
    size_t identity_length = 0, der_length = 0;
    if (entitlements) {
        (void)b2l_ent_copy_identity(entitlements, &identity, &identity_length);
        (void)b2l_ent_copy_der(entitlements, &der, &der_length);
    }
    struct b2l_lwcr_facts facts = {
        .identity = identity,
        .identity_length = identity ? identity_length - 1 : 0, /* ends with its only NUL */
        .category = entitlements && b2l_ent_platform(entitlements) ?
            B2L_LWCR_CATEGORY_PLATFORM : B2L_LWCR_CATEGORY_NONE,
        .init_process = target && proc_pid(target) == 1,
        .der = der, .der_length = der_length,
        .entitlements = entitlements,
        .has_entitlement = b2l_amfi_constraint_has_entitlement,
    };
    bool match = false;
    error = b2l_lwcr_evaluate(bytes, args.constraint_size, &facts, &match);
    /* The facts are the ones of the process that the token names. */
    bool same = target && proc_pidversion(target) == token.val[7];
    if (target) {
        /* (round 136: the constraints that match are not said any more, 48 lines a boot that told nothing) */
        static unsigned verdicts[2];
        if (!error && !match && __atomic_fetch_add(&verdicts[match], 1, __ATOMIC_RELAXED) < 24) {
            printf("B2L LWCR: pid=%d asks about pid=%d (%s, category %lld): %s%s%s\n",
                proc_pid(process), proc_pid(target),
                facts.identity_length ? facts.identity : "no identifier", (long long)facts.category,
                match ? "matches" : "does not match",
                facts.without_value ? "; no value here for " : "", facts.first_without_value);
        }
        if (!error && !match) b2l_amfi_constraint_trace(process, 0, bytes, args.constraint_size);
        proc_rele(target);
    }
    if (error) b2l_amfi_constraint_trace(process, error, bytes, args.constraint_size);
    if (identity) kfree_data(identity, identity_length);
    if (der) kfree_data(der, der_length);
    b2l_ent_release(entitlements);
    kfree_data(bytes, args.constraint_size);
    if (error == EINVAL) return b2l_amfi_constraint_reply(args.result, 5,
        "Malformed launch constraint; not evaluated", EINVAL);
    if (error) return b2l_amfi_constraint_reply(args.result, B2L_AMFI_CONSTRAINT_UNSUPPORTED,
        "Launch constraint matching unavailable in B2L development mode; not evaluated", ENOTSUP);
    if (!target) return b2l_amfi_constraint_reply(args.result, 1,
        "Target process audit identity is no longer available", 0);
    match = match && same;
    return b2l_amfi_constraint_reply(args.result, match ? 0 : 1,
        match ? "" : "The process does not satisfy the requirement", 0);
}
static const struct mac_policy_ops b2l_amfi_constraint_ops = {
    .mpo_policy_syscall = b2l_amfi_constraint_syscall,
};
static struct mac_policy_conf b2l_amfi_constraint_conf = {
    .mpc_name = "AMFI",
    .mpc_fullname = "B2L existence-only launch constraint metadata API",
    .mpc_ops = &b2l_amfi_constraint_ops,
};
static mac_policy_handle_t b2l_amfi_constraint_handle;
static bool b2l_amfi_constraint_registered;
static void
b2l_amfi_constraint_register(void)
{
    if (!b2l_amfi_active() || b2l_amfi_constraint_registered) return;
    int error = mac_policy_register(&b2l_amfi_constraint_conf,
        &b2l_amfi_constraint_handle, NULL);
    if (!error) b2l_amfi_constraint_registered = true;
    printf("B2L AMFI: existence-only constraint metadata API %s (%d)\n",
        error ? "not registered" : "registered", error);
}
#endif /* B2L_AMFI_CONSTRAINT_H */
