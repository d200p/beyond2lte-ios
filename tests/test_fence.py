#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""The fence round the apps the owner installs: the real b2l_fence_rules.h and b2l_sandbox_fence.h, with a pretended kernel."""
import pathlib
import re
import subprocess
import tempfile

ROOT = pathlib.Path(__file__).resolve().parents[1]
KERN = ROOT / 'xnu-overlay/bsd/kern'

PROGRAM = r'''
#include <assert.h>
#include <errno.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define __unused __attribute__((unused))
struct timespec_ { long tv_sec, tv_nsec; };
#define timespec timespec_
#include "b2l_fence_rules.h"

/* ---- the kernel, pretended ---- */
#define MAXPATHLEN 1024
#ifndef NAME_MAX
#define NAME_MAX 255
#endif
#define Z_WAITOK 1
#define Z_ZERO 2
#define NULLVP ((vnode_t)0)
#define NOCRED ((kauth_cred_t)0)
#define FREAD 1
#define FWRITE 2
#undef O_TRUNC
#define O_TRUNC 0x400
/* sys/unistd.h's */
#undef X_OK
#undef W_OK
#undef R_OK
#define X_OK 1
#define W_OK 2
#define R_OK 4
#define _READ_OK (1 << 9)
#define _WRITE_OK (1 << 10)
#define _DELETE_OK (1 << 12)
#define _APPEND_OK (1 << 13)
#define _RMFILE_OK (1 << 14)
#define _WATTR_OK (1 << 16)
#define _REXT_OK (1 << 17)
#define _WEXT_OK (1 << 18)
#define _WPERM_OK (1 << 20)
#define _CHOWN_OK (1 << 21)
#define TASK_FLAVOR_CONTROL 0
#define TASK_FLAVOR_NAME 3
#define LCK_GRP_DECLARE(a, b) int a __unused
#define LCK_SPIN_DECLARE(a, b) int a
static int locked;
static void lck_spin_lock(int *l) { (void)l; assert(!locked); locked = 1; }
static void lck_spin_unlock(int *l) { (void)l; assert(locked); locked = 0; }
typedef uint64_t user_addr_t, user64_addr_t;
typedef unsigned int u_int;
typedef unsigned long u_long;
typedef unsigned mode_t_, uid_t_, gid_t_;
#define mode_t mode_t_
#define uid_t uid_t_
#define gid_t gid_t_
typedef const void *io_object_t;
typedef int mach_task_flavor_t;
typedef void *socket_t;
struct ucred { uint8_t fence; };
typedef struct ucred *kauth_cred_t;
struct vnode { const char *path; int uses; };
typedef struct vnode *vnode_t;
struct proc { int pid; uint64_t unique; struct ucred cred; struct vnode *program; const char *home, *container, *identity; };
typedef struct proc *proc_t;
struct proc_ident { uint64_t p_uniqueid; };
typedef struct proc_ident *proc_ident_t;
struct componentname { char *cn_nameptr; int cn_namelen; };
struct label; struct vnode_attr; struct attrlist; struct kauth_acl; struct uio;
struct b2l_sandbox_check_args { user64_addr_t result; int64_t pid; user64_addr_t operation; uint64_t filter_type, filter_arg, flags; };
static int allocations, credentials, boot_arg = -1, web_arg = -1;
static bool memory_is_out;
static void *kalloc_data(size_t n, int f) { (void)f; assert(!locked); if (memory_is_out) return NULL; allocations++; return calloc(1, n); }
static void kfree_data(void *p, size_t n) { (void)n; assert(allocations > 0); allocations--; free(p); }
static bool PE_parse_boot_argn(const char *n, void *p, int s) { const int v = !strcmp(n, "b2l_fence_web") ? web_arg : boot_arg; assert(!strncmp(n, "b2l_fence", 9) && s == 4); if (v < 0) return false; memcpy(p, &v, 4); return true; }
static bool b2l_sandbox_development_enabled(void) { return true; }
static proc_t now;
static proc_t current_proc(void) { return now; }
static uint64_t proc_uniqueid(proc_t p) { return p->unique; }
static int proc_pid(proc_t p) { return p->pid; }
static kauth_cred_t kauth_cred_proc_ref(proc_t p) { credentials++; return &p->cred; }
static void kauth_cred_unref(kauth_cred_t *c) { assert(*c && credentials > 0); credentials--; *c = NULL; }
static uint8_t b2l_amfi_cred_fence(kauth_cred_t c) { return c ? c->fence : 0; }
static int vn_getpath(vnode_t v, char *out, int *n) { assert(!locked); if (!v->path) return ENOENT; strcpy(out, v->path); *n = (int)strlen(out) + 1; return 0; }
static vnode_t proc_getexecutablevnode(proc_t p) { if (p->program) p->program->uses++; return p->program; }
static void vnode_put(vnode_t v) { v->uses--; }
static unsigned lookups;
static size_t b2l_sandbox_container_lookup(uint64_t owner, char *out) { lookups++; if (now->unique != owner || !now->container) return 0; strcpy(out, now->container); return strlen(out); }
static int b2l_sandbox_home_copy(proc_t p, char *out) { if (!p->home) return ENOENT; strcpy(out, p->home); return 0; }
static struct { uint64_t owner; const char *path; bool write; } token;
static bool b2l_ext_reaches(uint64_t owner, const char *path, bool write) { return token.path && token.owner == owner && (token.write || !write) && b2l_fence_given(path, token.path); }
static bool b2l_ext_canonical(const char *p) { return p[0] == '/' && p[1] && !strstr(p, "/../") && !strstr(p, "/./"); }
static void b2l_ext_tidy(char *p) { size_t n = strlen(p); while (n > 1 && p[n - 1] == '/') p[--n] = 0; }
static int copyinstr(user_addr_t a, void *out, size_t n, size_t *done) { if (!a) return EFAULT; const char *s = (const char *)(uintptr_t)a; if (strlen(s) >= n) return ENAMETOOLONG; strcpy(out, s); *done = strlen(s) + 1; return 0; }
static int b2l_amfi_proc_copy_identity(proc_t p, void **out, size_t *n) { if (!p->identity) return ENOENT; *n = strlen(p->identity) + 1; *out = kalloc_data(*n, 0); strcpy(*out, p->identity); return 0; }
static const char *b2l_object_class(const void *o) { return o; }
static char logged[65536]; static unsigned lines;
static int say(const char *f, ...) { va_list a; va_start(a, f); size_t n = strlen(logged); vsnprintf(logged + n, sizeof(logged) - n, f, a); va_end(a); lines++; return 0; }
#ifndef __APPLE__
static size_t strlcpy_(char *d, const char *s, size_t n) { snprintf(d, n, "%s", s); return strlen(s); }
#define strlcpy strlcpy_
#endif
#define printf say
#include "b2l_sandbox_fence.h"
#undef printf

/* ---- the rules ---- */
#define A "11111111-2222-3333-4444-55555555AAAA"
#define B "99999999-2222-3333-4444-55555555BBBB"
#define HOME "/var/mobile/Containers/Data/Application/" A
#define BUNDLE "/var/containers/Bundle/Application/" B
static enum b2l_fence_verdict r(const char *p) { return b2l_fence_rule(p, false, HOME, BUNDLE); }
static enum b2l_fence_verdict w(const char *p) { return b2l_fence_rule(p, true, HOME, BUNDLE); }

static void
rules(void)
{
    char out[B2L_FENCE_ROOM];
    assert(b2l_fence_home_of("/private" HOME, out) && !strcmp(out, HOME));
    assert(b2l_fence_home_of("/var/mobile/Containers/Data/PluginKitPlugin/" A, out));
    /* a launcher's word about a folder that is no app's container is not believed */
    static const char *const no_home[] = { "/var/mobile", "/private/var/mobile/Containers/Data/Application", HOME "/Documents", HOME "x",
        "/var/mobile/Containers/Data/Application/../../../../mobile/Media/AAAA", "/var/mobile/Containers/Shared/AppGroup/" A, "", "relative" };
    for (unsigned i = 0; i < sizeof(no_home) / sizeof(*no_home); i++) assert(!b2l_fence_home_of(no_home[i], out));
    assert(b2l_fence_bundle_of("/private" BUNDLE "/X.app/PlugIns/Y.appex/Y", out) && !strcmp(out, BUNDLE));
    assert(!b2l_fence_bundle_of("/private/var/mobile/x", out) && !b2l_fence_bundle_of("/Applications/Notes.app/Notes", out));

    /* its own */
    assert(r("/private" HOME) == B2L_FENCE_OPEN && r(HOME "/Documents/a") == B2L_FENCE_OPEN && w("/private" HOME "/Library/x") == B2L_FENCE_OPEN);
    assert(w(HOME) == B2L_FENCE_SHUT);
    assert(w(HOME "/.com.apple.mobile_container_manager.metadata.plist") == B2L_FENCE_SHUT);
    assert(r(HOME "/.com.apple.mobile_container_manager.metadata.plist") == B2L_FENCE_OPEN);
    assert(r(BUNDLE "/X.app/Info.plist") == B2L_FENCE_OPEN && w(BUNDLE "/X.app/X") == B2L_FENCE_SHUT);
    /* the owner's, and a neighbour's: neither read nor written */
    static const char *const shut[] = {
        "/private/var/mobile", "/private/var/mobile/Media/DCIM/100APPLE/IMG_0001.HEIC", "/private/var/mobile/Media/PhotoData/Photos.sqlite",
        "/private/var/mobile/Library/SMS/sms.db", "/private/var/mobile/Library/AddressBook/AddressBook.sqlitedb",
        "/private/var/mobile/Library/Safari/History.db", "/private/var/mobile/Library/Cookies/Cookies.binarycookies",
        "/private/var/mobile/Library/Preferences/com.apple.springboard.plist", "/private/var/mobile/Library/Keyboard/dynamic.lm",
        "/private/var/mobile/Containers/Data/Application/" B "/Documents", "/private/var/mobile/Containers/Data/Application/" A "x",
        "/private/var/mobile/Containers/Shared/AppGroup/" A "/x", "/private/var/mobile/Containers/Data/Application",
        "/private/var/containers/Bundle/Application/" A "/Y.app/Y", "/private/var/containers/Data/System/" A,
        "/private/var/Keychains/keychain-2.db", "/private/var/root/x", "/private/var/preferences/SystemConfiguration/x",
        "/private/var/tmp/x", "/private/var/db/diagnostics/Persist/1.tracev3", "/private/var/.b2l-system-volume", "/private/var/logs/x",
        "/dev/hakios-camera", "/dev/hakios-mic2", "/dev/hakios-headset", "/dev/hakios-gnss", "/dev/rdisk0", "/dev/bpf0", "/dev/nullx",
    };
    for (unsigned i = 0; i < sizeof(shut) / sizeof(*shut); i++) assert(r(shut[i]) == B2L_FENCE_SHUT && w(shut[i]) == B2L_FENCE_SHUT);
    /* what every app reads, and none writes */
    static const char *const shown[] = {
        "/private/var/mobile/Library/Preferences/.GlobalPreferences.plist", "/private/var/MobileAsset/AssetsV2/x/font.ttf",
        "/private/var/db/timezone/zoneinfo/Europe/Rome", "/private/var/mobile/Library/Caches/b2l-mesa-cache/ab/cd",
        "/private/var/containers/Shared/SystemGroup/systemgroup.com.apple.mobilegestaltcache/Library/Caches/com.apple.MobileGestalt.plist",
        "/private/var/run/mDNSResponder",
    };
    for (unsigned i = 0; i < sizeof(shown) / sizeof(*shown); i++) assert(r(shown[i]) == B2L_FENCE_OPEN && w(shown[i]) == B2L_FENCE_SHUT);
    /* the system's volume, and the devices all may have */
    assert(r("/System/Library/x") == B2L_FENCE_OPEN && w("/usr/lib/x") == B2L_FENCE_OPEN && r("/variable") == B2L_FENCE_OPEN);
    assert(w("/dev/null") == B2L_FENCE_OPEN && r("/dev/urandom") == B2L_FENCE_OPEN && w("/dev/ttys003") == B2L_FENCE_OPEN && r("/dev/fd/3") == B2L_FENCE_OPEN);
    /* not known: said, not refused; written, never */
    assert(r("/private/var/something/new") == B2L_FENCE_NOTED && w("/private/var/something/new") == B2L_FENCE_SHUT);
    /* nobody told its folder: an app's container passes, the owner's things do not */
    assert(b2l_fence_rule("/private" HOME "/x", true, "", "") == B2L_FENCE_NOTED);
    assert(b2l_fence_rule("/private/var/mobile/Media/x", false, "", "") == B2L_FENCE_SHUT);
    assert(b2l_fence_rule("/private/var/containers/Bundle/Application/" B "/x", false, "", "") == B2L_FENCE_SHUT);

    assert(b2l_fence_given("/private/var/mobile/Media/a/b", "/var/mobile/Media/a") && b2l_fence_given("/var/x", "/private/var/x"));
    assert(!b2l_fence_given("/private/var/mobile/Media/ab", "/var/mobile/Media/a") && !b2l_fence_given("/private/var/x", "/") && !b2l_fence_given("/x", ""));

    /* what the log says has no file of the owner's and no identifier */
    char said[128];
    b2l_fence_said("/private/var/mobile/Documents/secret letter.pdf", said, sizeof(said)); assert(!strcmp(said, "/var/mobile/Documents"));
    b2l_fence_said("/private/var/mobile/Media/DCIM/100APPLE/IMG_1.JPG", said, sizeof(said)); assert(!strcmp(said, "/var/mobile/Media"));
    b2l_fence_said("/private/var/mobile/Library/Caches/com.apple.x/a/b", said, sizeof(said)); assert(!strcmp(said, "/var/mobile/Library/Caches/com.apple.x"));
    b2l_fence_said("/private/var/mobile/Containers/Data/Application/" A "/x", said, sizeof(said)); assert(!strstr(said, "1111"));
    b2l_fence_said("/private/var/containers/" A "/x", said, sizeof(said)); assert(!strcmp(said, "/var/containers/<>"));
    char tiny[8]; b2l_fence_said("/private/var/mobile/Media", tiny, sizeof(tiny)); assert(!strcmp(tiny, "/var"));

    bool wr;
    assert(b2l_fence_file_question("file-read-data", &wr) && !wr && b2l_fence_file_question("file-write-create", &wr) && wr);
    assert(b2l_fence_file_question("file-read*", &wr) && !wr && !b2l_fence_file_question("file-read-metadata", &wr) && !b2l_fence_file_question("mach-lookup", &wr));
    assert(b2l_fence_own_domain("dev.x.app", "dev.x.app") && b2l_fence_own_domain("dev.x.app.widget", "dev.x.app") && b2l_fence_own_domain("group.dev.x", "dev.x.app"));
    assert(!b2l_fence_own_domain("com.apple.springboard", "dev.x.app") && !b2l_fence_own_domain("dev.x.application", "dev.x.app") && !b2l_fence_own_domain("anything", ""));
}

/* ---- the hooks ---- */
static struct vnode program = { "/private" BUNDLE "/X.app/X", 0 }, notes_program = { "/Applications/Notes.app/Notes", 0 };
static struct proc app = { 300, 3000, { B2L_FENCE_APP }, &program, NULL, "/private" HOME, "dev.x.app" };
static struct proc service = { 40, 400, { B2L_FENCE_NONE }, &notes_program, "/var/mobile", NULL, "com.apple.service" };
static struct proc page = { 50, 500, { B2L_FENCE_WATCHED }, &notes_program, "/var/mobile", NULL, "com.apple.WebKit.WebContent" };
static struct vnode *file(const char *path) { static struct vnode v[8]; static unsigned i; struct vnode *f = &v[i++ & 7]; f->path = path; f->uses = 0; return f; }
static bool asked(proc_t p, const char *op, uint64_t filter, const char *about) {
    struct b2l_sandbox_check_args a = { 1, p->pid, (user64_addr_t)(uintptr_t)op, filter, (uint64_t)(uintptr_t)about, 0 };
    return b2l_fence_refuses(p, &a);
}

int
main(void)
{
    rules();
    struct componentname name = { "note.txt/and more", 8 }, link = { "link", 4 };
    now = &app;
    /* its own folder is made, opened, moved; the owner's is not */
    assert(!b2l_fence_create(&app.cred, file("/private" HOME "/Documents"), NULL, &name, NULL));
    assert(!b2l_fence_open(&app.cred, file("/private" HOME "/Documents/note.txt"), NULL, FREAD | FWRITE));
    assert(!b2l_fence_rename(&app.cred, NULL, NULL, file("/private" HOME "/a"), NULL, NULL, file("/private" HOME), NULL, NULL, NULL, &name));
    assert(lookups == 1);                                                   /* its folders are found once */
    assert(b2l_fence_open(&app.cred, file("/private/var/mobile/Media/DCIM"), NULL, FREAD) == EPERM);
    assert(b2l_fence_create(&app.cred, file("/private/var/mobile/Library"), NULL, &name, NULL) == EPERM);
    assert(b2l_fence_unlink(&app.cred, NULL, NULL, file("/private/var/mobile/Media/x"), NULL, NULL) == EPERM);
    /* moved out, moved in, a second name, a copy: each of the two ends counts */
    assert(b2l_fence_rename(&app.cred, NULL, NULL, file("/private" HOME "/a"), NULL, NULL, file("/private/var/mobile/Media"), NULL, NULL, NULL, &name) == EPERM);
    assert(b2l_fence_rename(&app.cred, NULL, NULL, file("/private/var/mobile/Media/a"), NULL, NULL, file("/private" HOME), NULL, NULL, NULL, &name) == EPERM);
    assert(b2l_fence_link(&app.cred, file("/private" HOME), NULL, file("/private/var/mobile/Library/SMS/sms.db"), NULL, &link) == EPERM);
    assert(b2l_fence_clone(&app.cred, file("/private" HOME), NULL, file("/private/var/mobile/Library/SMS/sms.db"), NULL, &link) == EPERM);
    assert(!b2l_fence_clone(&app.cred, file("/private" HOME), NULL, file("/private" BUNDLE "/X.app/default.db"), NULL, &link));
    assert(b2l_fence_link(&app.cred, file("/private" HOME), NULL, file("/private" BUNDLE "/X.app/default.db"), NULL, &link) == EPERM);
    assert(b2l_fence_exchange(&app.cred, file("/private" HOME "/a"), NULL, file("/private/var/mobile/Media/a"), NULL) == EPERM);
    /* the camera, the microphone */
    assert(b2l_fence_open(&app.cred, file("/dev/hakios-camera"), NULL, FREAD | FWRITE) == EPERM && b2l_fence_open(&app.cred, file("/dev/hakios-mic2"), NULL, FREAD) == EPERM);
    /* access() tells the same as open(); whether a file is there is no secret */
    assert(b2l_fence_access(&app.cred, file("/private/var/mobile/Media"), NULL, R_OK) == EPERM && !b2l_fence_access(&app.cred, file("/private/var/mobile/Media"), NULL, 0));
    assert(b2l_fence_access(&app.cred, file("/private/var/mobile/Media"), NULL, _READ_OK) == EPERM && !b2l_fence_access(&app.cred, file("/private/var/mobile/Media"), NULL, X_OK));
    assert(b2l_fence_access(&app.cred, file("/private/var/mobile/Library/Caches/b2l-mesa-cache"), NULL, W_OK) == EPERM);
    assert(!b2l_fence_access(&app.cred, file("/private/var/mobile/Library/Caches/b2l-mesa-cache"), NULL, R_OK));
    /* a file that has lost its name: not opened (it was asked for by number), but one already open is made shorter */
    assert(b2l_fence_open(&app.cred, file(NULL), NULL, FREAD) == EPERM && !b2l_fence_setmode(&app.cred, file(NULL), NULL, 0));
    assert(!b2l_fence_truncate(&app.cred, &app.cred, file("/private/var/mobile/Media/x"), NULL) && b2l_fence_truncate(&app.cred, NOCRED, file("/private/var/mobile/Media/x"), NULL) == EPERM);
    /* an extension opens what it names, and to read only when it says so */
    token.owner = app.unique; token.path = "/var/mobile/Media/DCIM/100APPLE/IMG_1.JPG"; token.write = false;
    assert(!b2l_fence_open(&app.cred, file("/private/var/mobile/Media/DCIM/100APPLE/IMG_1.JPG"), NULL, FREAD));
    assert(b2l_fence_open(&app.cred, file("/private/var/mobile/Media/DCIM/100APPLE/IMG_1.JPG"), NULL, FWRITE) == EPERM);
    assert(b2l_fence_open(&app.cred, file("/private/var/mobile/Media/DCIM/100APPLE/IMG_2.JPG"), NULL, FREAD) == EPERM);
    assert(b2l_fence_may_hand_on(&app, "/var/mobile/Media/DCIM/100APPLE/IMG_1.JPG", false) && !b2l_fence_may_hand_on(&app, "/var/mobile/Media/DCIM/100APPLE/IMG_1.JPG", true));
    token.path = NULL;
    assert(!b2l_fence_may_hand_on(&app, "/private/var/mobile/Media", false) && b2l_fence_may_hand_on(&app, HOME "/Documents/x", true) && b2l_fence_may_hand_on(&service, "/private/var/mobile/Media", true));
    /* programs, signals, others' memory and arguments */
    struct proc_ident me = { app.unique }, them = { service.unique };
    assert(b2l_fence_fork(&app.cred, &app) == EPERM && !b2l_fence_fork(&service.cred, &service));
    assert(b2l_fence_exec(&app.cred, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, 0) == EPERM && !b2l_fence_exec(&service.cred, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, 0));
    assert(!b2l_fence_signal(&app.cred, &me, &me, 6) && b2l_fence_signal(&app.cred, &me, &them, 9) == EPERM && !b2l_fence_signal(&app.cred, &me, NULL, 9));
    assert(!b2l_fence_task(&app.cred, &me, TASK_FLAVOR_CONTROL) && b2l_fence_task(&app.cred, &them, TASK_FLAVOR_CONTROL) == EPERM && !b2l_fence_task(&app.cred, &them, TASK_FLAVOR_NAME));
    assert(b2l_fence_debug(&app.cred, &them) == EPERM && !b2l_fence_debug(&app.cred, &me));
    assert(!b2l_fence_proc_info(&app.cred, &app, 2, 3) && b2l_fence_proc_info(&app.cred, &service, 2, 3) == EPERM && !b2l_fence_proc_info(&app.cred, NULL, 1, 0));
    int mine[3] = { 1, 49, 300 }, others[3] = { 1, 49, 40 };
    assert(!b2l_fence_sysctl(&app.cred, "kern.procargs2", mine, 3, 0, 0, 0, 0) && b2l_fence_sysctl(&app.cred, "kern.procargs2", others, 3, 0, 0, 0, 0) == EPERM);
    assert(b2l_fence_sysctl(&app.cred, "kern.procargs2", mine, 2, 0, 0, 0, 0) == EPERM && !b2l_fence_sysctl(&app.cred, "hw.ncpu", others, 2, 0, 0, 0, 0));
    assert(b2l_fence_searchfs(&app.cred, NULL, NULL, NULL, NULL) == EPERM && !b2l_fence_driver(&app.cred, "IOSurfaceRootUserClient", 0));
    /* the services hear the same */
    now = &service;
    assert(b2l_fence_holds(&app) && !b2l_fence_holds(&service) && b2l_fence_holds(&page));
    assert(asked(&app, "file-read-data", 1, "/var/mobile/Library/SMS/sms.db") && !asked(&app, "file-read-metadata", 1, "/var/mobile/Library/SMS/sms.db"));
    assert(!asked(&app, "file-read-data", 1, HOME "/Documents/a") && !asked(&app, "file-write-data", 1, HOME "/Documents/a/") && !asked(&app, "file-read-data", 1, "/"));
    assert(asked(&app, "file-read-data", 1, HOME "/../../../../Media/x") && asked(&app, "file-read-data", 1, NULL));
    assert(!asked(&app, "mach-lookup", 6, "com.apple.photos.service") && !asked(&app, "user-preference-read", 0x1c, "com.apple.springboard"));
    assert(asked(&app, "user-preference-write", 0x1c, "com.apple.springboard") && !asked(&app, "user-preference-write", 0x1c, "dev.x.app"));
    assert(!asked(&service, "file-read-data", 1, "/var/mobile/Library/SMS/sms.db") && asked(&page, "file-read-data", 1, "/var/mobile/Library/SMS/sms.db"));
    /* everybody else is where they were */
    assert(!b2l_fence_open(&service.cred, file("/private/var/mobile/Media/DCIM"), NULL, FREAD | FWRITE) && !b2l_fence_open(NULL, file("/x"), NULL, FREAD));
    /* a web page: nothing of the owner's, no app's folder although nobody told its own; what iOS shows everybody, and what it is handed */
    now = &page;
    assert(b2l_fence_open(&page.cred, file("/private/var/mobile/Library/Safari/History.db"), NULL, FREAD) == EPERM && strstr(logged, "a web page, reads /var/mobile/Library/Safari/History.db: REFUSED"));
    assert(b2l_fence_open(&page.cred, file("/private" HOME "/Documents/a"), NULL, FREAD) == EPERM && b2l_fence_open(&page.cred, file("/private" HOME "/Documents/a"), NULL, FWRITE) == EPERM);
    assert(b2l_fence_fork(&page.cred, &page) == EPERM && b2l_fence_signal(&page.cred, NULL, &them, 9) == EPERM);
    assert(!b2l_fence_open(&page.cred, file("/private/var/mobile/Library/Preferences/com.apple.Accessibility.plist"), NULL, FREAD));
    assert(!b2l_fence_open(&page.cred, file("/private/var/mobile/Library/Caches/b2l-mesa-cache/x"), NULL, FREAD) && !b2l_fence_open(&page.cred, file("/System/Library/Fonts/x"), NULL, FREAD));
    token.owner = page.unique; token.path = HOME "/tmp/upload"; token.write = false;
    assert(!b2l_fence_open(&page.cred, file("/private" HOME "/tmp/upload/photo.jpg"), NULL, FREAD) && !asked(&page, "file-read-data", 1, HOME "/tmp/upload/photo.jpg"));
    token.path = NULL;
    /* a thing is said once, and nothing personal */
    const unsigned before = lines;
    now = &app;
    for (int i = 0; i < 50; i++) assert(b2l_fence_open(&app.cred, file("/private/var/mobile/Media/DCIM"), NULL, FREAD) == EPERM);
    assert(lines == before && strstr(logged, "an app, reads /var/mobile/Media: REFUSED") && !strstr(logged, "IMG_"));
    char many[64];
    for (int i = 0; i < 500; i++) { snprintf(many, sizeof(many), "com.example.%d", i); (void)asked(&app, "mach-lookup", 6, many); }
    assert(lines <= before + 96);
    /* no memory is no way in */
    memory_is_out = true; assert(b2l_fence_open(&app.cred, file("/private/var/mobile/Media/DCIM"), NULL, FREAD) == ENOMEM); memory_is_out = false;

    /* launchd did not say: HOME, once it is there; until then nothing is kept */
    b2l_fence_forget(app.unique);
    app.container = NULL; app.home = NULL;
    assert(!b2l_fence_open(&app.cred, file("/private" HOME "/a"), NULL, FWRITE) && b2l_fence_open(&app.cred, file("/private/var/mobile/Media/a"), NULL, FREAD) == EPERM);
    app.home = HOME;
    assert(!b2l_fence_open(&app.cred, file("/private" HOME "/a"), NULL, FWRITE));
    assert(b2l_fence_open(&app.cred, file("/private/var/mobile/Containers/Data/Application/" B "/a"), NULL, FREAD) == EPERM);
    app.home = "/var/mobile/Containers/Data/Application/" B;                /* rewritten by the app: too late */
    assert(b2l_fence_open(&app.cred, file("/private/var/mobile/Containers/Data/Application/" B "/a"), NULL, FREAD) == EPERM);
    /* more apps than there are places: looked up each time, never let out */
    for (unsigned i = 0; i < B2L_FENCE_APPS + 4; i++) {
        struct proc many_apps = app; many_apps.unique = 9000 + i; many_apps.container = "/private" HOME; now = &many_apps;
        assert(!b2l_fence_open(&many_apps.cred, file("/private" HOME "/a"), NULL, FWRITE) && b2l_fence_open(&many_apps.cred, file("/private/var/mobile/Media/a"), NULL, FREAD) == EPERM);
    }
    now = &app;
    b2l_fence_forget(9000); b2l_fence_launched(&app, true); b2l_fence_launched(&service, true);
    assert(strstr(logged, "told by launchd: inside the fence"));
    assert(!allocations && !credentials && !locked && !program.uses);
    puts("fence: the rules, both ends of a move, extensions, devices, programs, signals, services' questions, the log PASS");
    return 0;
}
'''

def run(program, *defines):
    with tempfile.TemporaryDirectory() as td:
        d = pathlib.Path(td)
        (d / 't.c').write_text(program)
        subprocess.run(['clang', '-std=c11', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function', '-Wno-macro-redefined', '-Wno-string-concatenation',
                        '-fsanitize=address,undefined', *defines, '-I' + str(KERN), str(d / 't.c'), '-o', str(d / 't')], check=True)
        subprocess.run([str(d / 't')], check=True)

run(PROGRAM)
# b2l_fence=1 only writes, 0 does not even look
quiet = PROGRAM[:PROGRAM.index('int\nmain(void)')] + r'''
int
main(void)
{
    boot_arg = MODE; now = &app;
    assert(!b2l_fence_open(&app.cred, file("/private/var/mobile/Media/DCIM"), NULL, FREAD) && !b2l_fence_fork(&app.cred, &app));
    assert(!asked(&app, "file-read-data", 1, "/var/mobile/Library/SMS/sms.db") && b2l_fence_may_hand_on(&app, "/var/mobile/Media", true));
    assert((lines != 0) == (MODE == 1) && !b2l_fence_holds(&app) && !strstr(logged, "REFUSED"));
    (void)rules; (void)page; (void)service;
    return 0;
}
'''
run(quiet, '-DMODE=1')
run(quiet, '-DMODE=0')
# b2l_fence_web=0, or b2l_fence=1: the pages are only written about; the apps inside as before with the first
watched = PROGRAM[:PROGRAM.index('int\nmain(void)')] + r'''
int
main(void)
{
    MODE; now = &page;
    assert(!b2l_fence_open(&page.cred, file("/private/var/mobile/Library/Safari/History.db"), NULL, FREAD) && strstr(logged, "a watched one, reads /var/mobile/Library/Safari/History.db: would be refused"));
    assert(!b2l_fence_fork(&page.cred, &page) && !b2l_fence_holds(&page) && !asked(&page, "file-read-data", 1, "/var/mobile/Library/SMS/sms.db"));
    assert(b2l_fence_holds(&app) == (boot_arg < 0));
    (void)rules; (void)service;
    return 0;
}
'''
run(watched, '-DMODE=web_arg=0')
run(watched, '-DMODE=boot_arg=1')

# The mark comes from b2l_amfi.c, and every hook of the fence is in the policy.
amfi = (KERN / 'b2l_amfi.c').read_text(encoding='utf-8')
assert 'if(b2l_amfi_whose_is(vp)!=B2L_AMFI_SYSTEMS)return B2L_FENCE_APP;' in amfi and 'if(fence==B2L_FENCE_APP&&!e)return ENOMEM;' in amfi
hooks = set(re.findall(r'^(b2l_fence_\w+)\(kauth_cred_t c,', (KERN / 'b2l_sandbox_fence.h').read_text(encoding='utf-8'), re.M))
used = set(re.findall(r'= (b2l_fence_\w+),', (KERN / 'b2l_sandbox.c').read_text(encoding='utf-8')))
assert hooks - {'b2l_fence_other'} == used, (hooks ^ used)
print('fence tests passed')
