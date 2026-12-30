/* SPDX-License-Identifier: BSD-2-Clause
 * Round 154: the fence around the apps the phone's owner installs, by b2l_fence_rules.h.
 *
 * Who is inside: a program of installd's folder, by the mark b2l_amfi.c puts on its credential at the exec (a child of it has
 * the same). An app's files are looked at when they are opened, made, moved, deleted, cloned or changed; it starts no other
 * program, signals and reads no other one's memory, and hands on to others only what it may touch itself. A service that asks
 * the kernel about the app (sandbox_check) hears the same.
 *
 * What it is not: Apple's sandbox. The drivers an app opens and the services it calls are written in the log for now, the
 * network is not looked at, and iOS's own programs are not inside. But for WebKit's pages: they run what strangers wrote, and
 * the services beside them (network, video, the windows) do for them what touches files. Watched from round 154 on, in 26 starts
 * they read nothing of the owner's; since round 168 they are inside, and other apps' folders are shut to them too.
 *
 * Boot-args: b2l_fence 0 off, 1 everything is only written, 2 (without it) the fence; b2l_fence_web=0 leaves the pages watched.
 *
 * Included by b2l_sandbox.c.
 */
#ifndef B2L_SANDBOX_FENCE_H
#define B2L_SANDBOX_FENCE_H

struct b2l_fence_who {
    uint64_t owner;                 /* the process' unique ID; 0 = free */
    char home[B2L_FENCE_ROOM], bundle[B2L_FENCE_ROOM];
};
#define B2L_FENCE_APPS 64u          /* those that run at the same time; one more is looked up each time */
static struct b2l_fence_who b2l_fence_apps[B2L_FENCE_APPS];
static LCK_GRP_DECLARE(b2l_fence_group, "b2l_fence");
static LCK_SPIN_DECLARE(b2l_fence_lock, &b2l_fence_group);

static unsigned
b2l_fence_mode(void)
{
    static uint32_t mode = UINT32_MAX;
    if (mode == UINT32_MAX) {
        uint32_t value = 2;
        (void)PE_parse_boot_argn("b2l_fence", &value, sizeof(value));
        mode = value > 2 ? 2 : value;
    }
    return mode;
}

static bool
b2l_fence_web(void)
{
    static uint32_t web = UINT32_MAX;
    if (web == UINT32_MAX) {
        uint32_t value = 1;
        (void)PE_parse_boot_argn("b2l_fence_web", &value, sizeof(value));
        web = value != 0;
    }
    return web != 0;
}

/* Which kind of program has CREDENTIAL. */
static enum b2l_fence_kind
b2l_fence_kind_of(kauth_cred_t credential)
{
    const unsigned mode = b2l_fence_mode();
    if (mode == 0 || !b2l_sandbox_development_enabled()) return B2L_FENCE_NONE;
    const enum b2l_fence_kind kind = (enum b2l_fence_kind)b2l_amfi_cred_fence(credential);
    if (mode == 1) return kind == B2L_FENCE_APP ? B2L_FENCE_WATCHED : kind;
    return kind == B2L_FENCE_WATCHED && b2l_fence_web() ? B2L_FENCE_WEB : kind;
}

static bool
b2l_fence_holds(proc_t target)
{
    kauth_cred_t credential = kauth_cred_proc_ref(target);
    const enum b2l_fence_kind kind = b2l_fence_kind_of(credential);
    kauth_cred_unref(&credential);
    return b2l_fence_inside(kind);
}

/* Each thing is said once, and only so many of each sort: what an app is refused, or lets the log know it uses. */
enum { B2L_FENCE_FILES, B2L_FENCE_SERVICES, B2L_FENCE_DRIVERS, B2L_FENCE_OTHERS, B2L_FENCE_SORTS };
static void
b2l_fence_say(unsigned sort, enum b2l_fence_kind kind, const char *what, const char *which, const char *answer)
{
    enum { room = 96 };
    static uint32_t said[B2L_FENCE_SORTS][room];
    static unsigned count[B2L_FENCE_SORTS];
    uint32_t hash = 2166136261u ^ (uint32_t)kind;
    for (const char *p = what; *p; p++) hash = (hash ^ (uint8_t)*p) * 16777619u;
    hash = (hash ^ '|') * 16777619u;
    for (const char *p = which; *p; p++) hash = (hash ^ (uint8_t)*p) * 16777619u;
    for (const char *p = answer; *p; p++) hash = (hash ^ (uint8_t)*p) * 16777619u;
    lck_spin_lock(&b2l_fence_lock);
    bool news = count[sort] < room;
    for (unsigned i = 0; news && i < count[sort]; i++) news = said[sort][i] != hash;
    if (news) said[sort][count[sort]++] = hash;
    lck_spin_unlock(&b2l_fence_lock);
    if (news) {
        printf("B2L FENCE: %s, %s %s: %s\n", kind == B2L_FENCE_APP ? "an app" : kind == B2L_FENCE_WEB ? "a web page" : "a watched one", what, which, answer);
    }
}

/* PROCESS' own folders. Its program's is where the kernel loaded it from. Its container's launchd was told; else HOME, which
 * whoever started it wrote and dyld's first files make us read before the app's own code runs. Not kept until it is known. */
static void
b2l_fence_who_is(proc_t process, struct b2l_fence_who *who)
{
    const uint64_t owner = proc_uniqueid(process);
    bool known = false;
    lck_spin_lock(&b2l_fence_lock);
    for (unsigned i = 0; i < B2L_FENCE_APPS && !known; i++) {
        if (b2l_fence_apps[i].owner == owner) {
            *who = b2l_fence_apps[i];
            known = true;
        }
    }
    lck_spin_unlock(&b2l_fence_lock);
    if (known) return;

    memset(who, 0, sizeof(*who));
    who->owner = owner;
    char *path = kalloc_data(MAXPATHLEN, Z_WAITOK | Z_ZERO);
    if (path == NULL) return;
    if (b2l_sandbox_container_lookup(owner, path) == 0 || !b2l_fence_home_of(path, who->home)) {
        if (process == current_proc() && b2l_sandbox_home_copy(process, path) == 0) (void)b2l_fence_home_of(path, who->home);
    }
    vnode_t program = proc_getexecutablevnode(process);
    if (program != NULLVP) {
        int length = MAXPATHLEN;
        if (vn_getpath(program, path, &length) == 0) (void)b2l_fence_bundle_of(path, who->bundle);
        vnode_put(program);
    }
    kfree_data(path, MAXPATHLEN);
    if (who->home[0] == '\0') return;
    lck_spin_lock(&b2l_fence_lock);
    struct b2l_fence_who *slot = NULL;
    for (unsigned i = 0; i < B2L_FENCE_APPS; i++) {
        if (b2l_fence_apps[i].owner == owner) { slot = NULL; break; }
        if (slot == NULL && b2l_fence_apps[i].owner == 0) slot = &b2l_fence_apps[i];
    }
    if (slot != NULL) *slot = *who;
    lck_spin_unlock(&b2l_fence_lock);
}

static void
b2l_fence_forget(uint64_t owner)
{
    lck_spin_lock(&b2l_fence_lock);
    for (unsigned i = 0; i < B2L_FENCE_APPS; i++) {
        if (b2l_fence_apps[i].owner == owner) memset(&b2l_fence_apps[i], 0, sizeof(b2l_fence_apps[i]));
    }
    lck_spin_unlock(&b2l_fence_lock);
}

/* The rule for PATH, and what the system has handed to PROCESS. */
static enum b2l_fence_verdict
b2l_fence_path(proc_t process, enum b2l_fence_kind kind, const char *path, bool write)
{
    struct b2l_fence_who who;
    b2l_fence_who_is(process, &who);
    /* an app whose folder nobody told may be in its own; a page that has none has none among the apps' */
    const char *home = who.home[0] == '\0' && kind != B2L_FENCE_APP ? "/var/empty" : who.home;
    enum b2l_fence_verdict verdict = b2l_fence_rule(path, write, home, who.bundle);
    if (verdict == B2L_FENCE_SHUT && b2l_ext_reaches(who.owner, path, write)) verdict = B2L_FENCE_OPEN;
    return verdict;
}

/* NAME in the folder VP, or VP itself when there is none. BY_NAME: found by a name, so one without any is nobody's to open;
 * what is done to a file already open is let through (a temporary file is deleted first and made shorter then). */
static int
b2l_fence_file(kauth_cred_t credential, struct vnode *vp, const struct componentname *name, bool write, bool by_name)
{
    const enum b2l_fence_kind kind = b2l_fence_kind_of(credential);
    if (kind == B2L_FENCE_NONE || vp == NULLVP) return 0;
    enum { room = MAXPATHLEN + NAME_MAX + 2 };
    char *path = kalloc_data(room, Z_WAITOK | Z_ZERO);
    if (path == NULL) return ENOMEM;
    int length = MAXPATHLEN;
    enum b2l_fence_verdict verdict;
    if (vn_getpath(vp, path, &length) != 0) {
        strlcpy(path, "a file without a name", room);
        verdict = by_name ? B2L_FENCE_SHUT : B2L_FENCE_OPEN;
    } else {
        if (name != NULL && name->cn_nameptr != NULL && name->cn_namelen > 0 && name->cn_namelen <= NAME_MAX) {
            size_t n = strnlen(path, MAXPATHLEN);
            if (n != 0 && path[n - 1] != '/') path[n++] = '/';
            memcpy(path + n, name->cn_nameptr, (size_t)name->cn_namelen);
            path[n + (size_t)name->cn_namelen] = '\0';
        }
        verdict = b2l_fence_path(current_proc(), kind, path, write);
    }
    if (verdict != B2L_FENCE_OPEN) {
        char said[128];
        b2l_fence_said(path, said, sizeof(said));
        b2l_fence_say(B2L_FENCE_FILES, kind, write ? "writes" : "reads", said,
            verdict == B2L_FENCE_NOTED ? "let through" : b2l_fence_inside(kind) ? "REFUSED" : "would be refused");
    }
    kfree_data(path, room);
    return verdict == B2L_FENCE_SHUT && b2l_fence_inside(kind) ? EPERM : 0;
}

/* The hooks. The arguments are mac_policy.h's. */
static int
b2l_fence_open(kauth_cred_t c, struct vnode *vp, struct label *l __unused, int mode)
{
    return b2l_fence_file(c, vp, NULL, (mode & (FWRITE | O_TRUNC)) != 0, true);
}
static int
b2l_fence_access(kauth_cred_t c, struct vnode *vp, struct label *l __unused, int mode)
{
    /* access()'s own bits, plain and extended (sys/unistd.h); looked for as VREAD and VWRITE until round 174, they were never found */
    const bool write = (mode & (W_OK | _WRITE_OK | _DELETE_OK | _APPEND_OK | _RMFILE_OK | _WATTR_OK | _WEXT_OK | _WPERM_OK | _CHOWN_OK)) != 0;
    if (!write && (mode & (R_OK | _READ_OK | _REXT_OK)) == 0) return 0;
    return b2l_fence_file(c, vp, NULL, write, true);
}
static int
b2l_fence_create(kauth_cred_t c, struct vnode *dvp, struct label *l __unused, struct componentname *cnp,
    struct vnode_attr *a __unused)
{
    return b2l_fence_file(c, dvp, cnp, true, true);
}
static int
b2l_fence_unlink(kauth_cred_t c, struct vnode *dvp __unused, struct label *dl __unused, struct vnode *vp,
    struct label *l __unused, struct componentname *cnp __unused)
{
    return b2l_fence_file(c, vp, NULL, true, true);
}
static int
b2l_fence_rename(kauth_cred_t c, struct vnode *fdvp __unused, struct label *fdl __unused, struct vnode *fvp,
    struct label *fl __unused, struct componentname *fcnp __unused, struct vnode *tdvp, struct label *tdl __unused,
    struct vnode *tvp __unused, struct label *tl __unused, struct componentname *tcnp)
{
    const int error = b2l_fence_file(c, fvp, NULL, true, true);
    return error ? error : b2l_fence_file(c, tdvp, tcnp, true, true);
}
/* a second name for a file, or a copy of it: it has to be readable, and the place its own */
static int
b2l_fence_link(kauth_cred_t c, struct vnode *dvp, struct label *dl __unused, struct vnode *vp, struct label *l __unused,
    struct componentname *cnp)
{
    const int error = b2l_fence_file(c, vp, NULL, true, true);
    return error ? error : b2l_fence_file(c, dvp, cnp, true, true);
}
static int
b2l_fence_clone(kauth_cred_t c, struct vnode *dvp, struct label *dl __unused, struct vnode *vp, struct label *l __unused,
    struct componentname *cnp)
{
    const int error = b2l_fence_file(c, vp, NULL, false, true);
    return error ? error : b2l_fence_file(c, dvp, cnp, true, true);
}
static int
b2l_fence_exchange(kauth_cred_t c, struct vnode *a, struct label *al __unused, struct vnode *b, struct label *bl __unused)
{
    const int error = b2l_fence_file(c, a, NULL, true, true);
    return error ? error : b2l_fence_file(c, b, NULL, true, true);
}
static int
b2l_fence_truncate(kauth_cred_t c, kauth_cred_t file, struct vnode *vp, struct label *l __unused)
{
    return file != NOCRED ? 0 : b2l_fence_file(c, vp, NULL, true, true);    /* (an open file was looked at when it was opened) */
}
static int
b2l_fence_setattrlist(kauth_cred_t c, struct vnode *vp, struct label *l __unused, struct attrlist *a __unused)
{
    return b2l_fence_file(c, vp, NULL, true, false);
}
static int
b2l_fence_setmode(kauth_cred_t c, struct vnode *vp, struct label *l __unused, mode_t m __unused)
{
    return b2l_fence_file(c, vp, NULL, true, false);
}
static int
b2l_fence_setflags(kauth_cred_t c, struct vnode *vp, struct label *l __unused, u_long f __unused)
{
    return b2l_fence_file(c, vp, NULL, true, false);
}
static int
b2l_fence_setowner(kauth_cred_t c, struct vnode *vp, struct label *l __unused, uid_t u __unused, gid_t g __unused)
{
    return b2l_fence_file(c, vp, NULL, true, false);
}
static int
b2l_fence_setutimes(kauth_cred_t c, struct vnode *vp, struct label *l __unused, struct timespec a __unused,
    struct timespec m __unused)
{
    return b2l_fence_file(c, vp, NULL, true, false);
}
static int
b2l_fence_setacl(kauth_cred_t c, struct vnode *vp, struct label *l __unused, struct kauth_acl *a __unused)
{
    return b2l_fence_file(c, vp, NULL, true, false);
}
static int
b2l_fence_setextattr(kauth_cred_t c, struct vnode *vp, struct label *l __unused, const char *n __unused, struct uio *u __unused)
{
    return b2l_fence_file(c, vp, NULL, true, false);
}
static int
b2l_fence_deleteextattr(kauth_cred_t c, struct vnode *vp, struct label *l __unused, const char *n __unused)
{
    return b2l_fence_file(c, vp, NULL, true, false);
}
static int
b2l_fence_getextattr(kauth_cred_t c, struct vnode *vp, struct label *l __unused, const char *n __unused, struct uio *u __unused)
{
    return b2l_fence_file(c, vp, NULL, false, false);
}
static int
b2l_fence_fsgetpath(kauth_cred_t c, struct vnode *vp, struct label *l __unused)
{
    return b2l_fence_file(c, vp, NULL, false, true);
}
static int
b2l_fence_searchfs(kauth_cred_t c, struct vnode *vp __unused, struct label *l __unused, struct attrlist *r __unused,
    struct attrlist *s __unused)
{
    return b2l_fence_inside(b2l_fence_kind_of(c)) ? EPERM : 0;
}
static int
b2l_fence_bind(kauth_cred_t c, struct vnode *dvp, struct label *l __unused, struct componentname *cnp,
    struct vnode_attr *a __unused)
{
    return b2l_fence_file(c, dvp, cnp, true, true);
}
static int
b2l_fence_connect(kauth_cred_t c, struct vnode *vp, struct label *l __unused, socket_t so __unused)
{
    return b2l_fence_file(c, vp, NULL, false, true);
}

/* An app starts no program: another one's identity would be its way out. */
static int
b2l_fence_exec(kauth_cred_t c, struct vnode *vp __unused, struct vnode *s __unused, struct label *vl __unused,
    struct label *sl __unused, struct label *el __unused, struct componentname *cnp __unused, u_int *f __unused,
    void *a __unused, size_t n __unused)
{
    return b2l_fence_inside(b2l_fence_kind_of(c)) ? EPERM : 0;
}
static int
b2l_fence_fork(kauth_cred_t c, struct proc *p __unused)
{
    const enum b2l_fence_kind kind = b2l_fence_kind_of(c);
    if (!b2l_fence_inside(kind)) return 0;
    b2l_fence_say(B2L_FENCE_OTHERS, kind, "starts", "a program", "REFUSED");
    return EPERM;
}
/* Another program, of whom it wants WHAT. */
static int
b2l_fence_other(kauth_cred_t c, uint64_t target, const char *what)
{
    const enum b2l_fence_kind kind = b2l_fence_kind_of(c);
    if (kind == B2L_FENCE_NONE || target == proc_uniqueid(current_proc())) return 0;
    b2l_fence_say(B2L_FENCE_OTHERS, kind, what, "another program", b2l_fence_inside(kind) ? "REFUSED" : "would be refused");
    return b2l_fence_inside(kind) ? EPERM : 0;
}
static int
b2l_fence_signal(kauth_cred_t c, proc_ident_t from __unused, proc_ident_t to, int signal __unused)
{
    return to == NULL ? 0 : b2l_fence_other(c, to->p_uniqueid, "signals");
}
static int
b2l_fence_task(kauth_cred_t c, struct proc_ident *of, mach_task_flavor_t flavor)
{
    return of == NULL || flavor == TASK_FLAVOR_NAME ? 0 : b2l_fence_other(c, of->p_uniqueid, "takes the task of");
}
static int
b2l_fence_debug(kauth_cred_t c, struct proc_ident *of)
{
    return of == NULL ? 0 : b2l_fence_other(c, of->p_uniqueid, "traces");
}
static int
b2l_fence_proc_info(kauth_cred_t c, struct proc *of, int call __unused, int flavor __unused)
{
    return of == NULL ? 0 : b2l_fence_other(c, proc_uniqueid(of), "asks about");
}
/* what another program was started with */
static int
b2l_fence_sysctl(kauth_cred_t c, const char *name, int *mib, size_t n, user_addr_t old __unused, size_t oldlen __unused,
    user_addr_t new __unused, size_t newlen __unused)
{
    if (name == NULL || strncmp(name, "kern.procargs", 13) != 0) return 0;
    if (mib != NULL && n >= 3 && mib[2] == proc_pid(current_proc())) return 0;
    return b2l_fence_other(c, 0, "reads the arguments of");
}
/* Which drivers: only written. */
static int
b2l_fence_driver(kauth_cred_t c, io_object_t client, unsigned int type __unused)
{
    const enum b2l_fence_kind kind = b2l_fence_kind_of(c);
    if (kind != B2L_FENCE_NONE) b2l_fence_say(B2L_FENCE_DRIVERS, kind, "opens", b2l_object_class(client), "let through");
    return 0;
}

/* Operation 2 with an operation's name: a service, or launchd for a service's name, asks about TARGET. */
static bool
b2l_fence_refuses(proc_t target, const struct b2l_sandbox_check_args *args)
{
    enum { by_path = 1, by_service = 6, by_local_service = 7, by_domain = 0x1c };     /* libsystem_sandbox's numbers, iOS 27 */
    kauth_cred_t credential = kauth_cred_proc_ref(target);
    const enum b2l_fence_kind kind = b2l_fence_kind_of(credential);
    kauth_cred_unref(&credential);
    if (kind == B2L_FENCE_NONE) return false;
    char operation[48];
    size_t n = 0;
    if (copyinstr(args->operation, operation, sizeof(operation), &n) != 0) return false;
    char *about = kalloc_data(MAXPATHLEN, Z_WAITOK | Z_ZERO);
    if (about == NULL) return true;
    const uint64_t filter = args->filter_type;
    if ((filter == by_path || filter == by_service || filter == by_local_service || filter == by_domain) &&
        (args->filter_arg == 0 || copyinstr(args->filter_arg, about, MAXPATHLEN, &n) != 0)) {
        about[0] = '\0';
    }
    bool refused = false, write = false;
    if (filter == by_path && b2l_fence_file_question(operation, &write)) {
        b2l_ext_tidy(about);
        refused = strcmp(about, "/") != 0 &&
            (!b2l_ext_canonical(about) || b2l_fence_path(target, kind, about, write) == B2L_FENCE_SHUT);
        char said[128];
        b2l_fence_said(about, said, sizeof(said));
        if (refused) b2l_fence_say(B2L_FENCE_FILES, kind, operation, said, "a service is told no");
    } else if (filter == by_domain && strncmp(operation, "user-preference-write", 21) == 0) {
        char *identifier = NULL;
        size_t length = 0;
        if (b2l_amfi_proc_copy_identity(target, (void **)&identifier, &length) == 0 && identifier != NULL) {
            refused = length == 0 || identifier[length - 1] != '\0' || !b2l_fence_own_domain(about, identifier);
            kfree_data(identifier, length);
        } else {
            refused = true;
        }
        b2l_fence_say(B2L_FENCE_OTHERS, kind, "changes the settings", refused ? "of others" : "of its own",
            refused ? "a service is told no" : "let through");
    } else if (filter == by_service || filter == by_local_service) {
        b2l_fence_say(B2L_FENCE_SERVICES, kind, "calls", about, "let through");
    } else {
        b2l_fence_say(B2L_FENCE_OTHERS, kind, "is asked about for", operation, "let through");
    }
    kfree_data(about, MAXPATHLEN);
    return refused && b2l_fence_inside(kind);
}

/* An app hands on (sandbox_extension_issue_file) only what it may touch itself. */
static bool
b2l_fence_may_hand_on(proc_t process, const char *path, bool write)
{
    kauth_cred_t credential = kauth_cred_proc_ref(process);
    const enum b2l_fence_kind kind = b2l_fence_kind_of(credential);
    kauth_cred_unref(&credential);
    if (!b2l_fence_inside(kind) || b2l_fence_path(process, kind, path, write) == B2L_FENCE_OPEN) return true;
    b2l_fence_say(B2L_FENCE_OTHERS, kind, "hands on", write ? "a file to write" : "a file to read", "REFUSED");
    return false;
}

/* The app is inside from its exec; here launchd's word about its folder has just come (b2l_sandbox_launch). */
static void
b2l_fence_launched(proc_t process, bool told)
{
    kauth_cred_t credential = kauth_cred_proc_ref(process);
    const enum b2l_fence_kind kind = b2l_fence_kind_of(credential);
    kauth_cred_unref(&credential);
    if (b2l_fence_inside(kind)) {
        b2l_fence_say(B2L_FENCE_OTHERS, kind, "starts with its folder", told ? "told by launchd" : "NOT told by launchd", "inside the fence");
    }
}
#endif /* B2L_SANDBOX_FENCE_H */
