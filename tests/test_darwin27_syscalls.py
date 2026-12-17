#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 118: Darwin 27's system calls, the 8 GiB shared region and the Lockdown Mode name (patch 0075).

The patch's tables are checked as text: the eight numbers name their handlers with the argument lists iOS 27's
libsystem_kernel uses, and the generated argument structures (makesyscalls.sh: the function's name, "sys_" dropped,
"_args") match the handlers' parameters. The handlers themselves are compiled on the host against small stand-ins of
XNU's file-descriptor, lookup and guard calls, and run: the flags they accept and refuse, the descriptor flags pipe2 and
dup3 set, the guard check of guarded_ftruncate_np, getumask, and what fchflagsat and fsctlat hand on.
"""
import re
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
PATCH = ROOT / 'patches/0075-b2l-darwin27-system-calls.patch'


def files(text):
    out, name = {}, None
    for line in text.splitlines():
        if line.startswith('+++ b/'):
            name = line[6:]
            out[name] = []
        elif name and line.startswith('+') and not line.startswith('+++'):
            out[name].append(line[1:])
    return {k: '\n'.join(v) for k, v in out.items()}


text = PATCH.read_text(encoding='utf-8')
added = files(text)
prepare = (ROOT / 'scripts/prepare-xnu.sh').read_text(encoding='utf-8')
assert '0074-b2l-usb-gadget.patch" \\\n  "$repo_root/patches/0075-b2l-darwin27-system-calls.patch"\n' in prepare, \
    'prepare-xnu.sh applies 0075 last, after 0074'

# The table: number -> handler and its arguments (iOS 27.0.1 / 27.2.1 as measured against xnu-12377).
want = {
    148: ('pipe2', 'user_addr_t fildes, int flags'),
    149: ('sys_dup3', 'u_int from, u_int to, int flags'),
    214: ('fchflagsat', 'int fd, user_addr_t path, int flags, int flag'),
    215: ('getumask', 'void'),
    246: ('aio_readv', 'user_addr_t aiocbp'),
    247: ('aio_writev', 'user_addr_t aiocbp'),
    249: ('fsctlat', 'int fd, const char *path, u_long cmd, caddr_t data, u_int options'),
    352: ('guarded_ftruncate_np', 'int fd, const guardid_t *guard, off_t length'),
}
master = added['bsd/kern/syscalls.master']
rows = {int(m.group(1)): (m.group(2), m.group(3)) for m in
        re.finditer(r'^(\d+)\tAUE_\w+\tALL\t\{ int (\w+)\((.*?)\); \}$', master, re.M)}
assert rows == want, rows
removed = [l for l in text.splitlines() if l.startswith('-') and not l.startswith('---')]
assert sum('nosys' in l for l in removed if 'syscalls.master' not in l) == 8, 'eight nosys rows replaced'

handlers = added['bsd/vfs/vfs_syscalls.c']
for number, (name, _) in want.items():
    alias = (name[4:] if name.startswith('sys_') else name) + '_args'
    assert re.search(r'^%s\([^)]*struct %s \*uap' % (name, alias), handlers, re.M), (number, name, alias)

assert '#define SHARED_REGION_SIZE_ARM64                0x200000000ULL' in added['osfmk/mach/shared_region.h']
assert 'lockdown_mode_state_public' in added['bsd/kern/lockdown_mode.c']
assert 'ARM64_BOARD_CONFIG_B2L' in added['osfmk/mach/shared_region.h'] and 'ARM64_BOARD_CONFIG_B2L' in added['bsd/kern/lockdown_mode.c']

# Run the handlers against stand-ins.
STANDINS = r'''
#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <stdbool.h>
#define __unused __attribute__((unused))
#ifndef EPERM
#define EPERM 1
#endif
#ifndef EBADF
#define EBADF 9
#endif
#ifndef EINVAL
#define EINVAL 22
#endif
#define ENOTSUP 45
#define O_WRONLY 1
typedef uint64_t user_addr_t; typedef uint64_t user_ulong_t; typedef unsigned int u_int; typedef int64_t off_t;
typedef uint64_t guardid_t; typedef int kauth_cred_t; typedef struct vnode *vnode_t; typedef int vfs_context_t;
enum { O_NONBLOCK = 0x4, O_CLOEXEC = 0x01000000, O_CLOFORK = 0x08000000, FNONBLOCK = 0x4,
       FP_CLOEXEC = 1, FP_CLOFORK = 2 };
enum { AT_SYMLINK_NOFOLLOW = 0x20, AT_SYMLINK_NOFOLLOW_ANY = 0x800, AT_RESOLVE_BENEATH = 0x2000, AT_UNIQUE = 0x8000,
       FOLLOW = 0x40, NOFOLLOW = 0, AUDITVNPATH1 = 0x100000, WANTPARENT = 0x20, LOOKUP = 0, OP_SETATTR = 1, OP_FSCTL = 2,
       UIO_USERSPACE = 0, NAMEI_NOFOLLOW_ANY = 1, NAMEI_RESOLVE_BENEATH = 2, NAMEI_UNIQUE = 4,
       FSOPT_NOFOLLOW = 1, FSOPT_NOFOLLOW_ANY = 0x800, FSOPT_UNIQUE = 0x1000, CN_FIRMLINK_NOFOLLOW = 0x200, NOCACHE = 0x400 };
#define FSIOC_FD_ONLY_OPEN_ONCE 0x40046801ul
#define FSIOC_FIRMLINK_CTL 0x40046802ul
#define CONFIG_FILE_LEASES 1
#define CONFIG_MACF 1
struct fileglob { int fg_flag; };
struct fileproc { int fp_flags; struct fileglob *fp_glob; guardid_t guard; bool guarded; };
struct proc { struct fileproc files[16]; struct fileglob globs[16]; bool open[16]; struct { int fd_cmask; } p_fd; int locks; };
typedef struct proc *proc_t;
struct vnode { int id; };
struct nameidata { int op, flags, ni_flag; user_addr_t path; vnode_t ni_vp, ni_dvp; };
#define NDINIT(nd, a, which, fl, seg, where, ctx) do { (nd)->op = (which); (nd)->flags = (fl); (nd)->path = (where); (nd)->ni_flag = 0; } while (0)
#define AUDIT_ARG(...) do { } while (0)
static struct vnode the_vnode = { 7 }, the_dir = { 8 };
static int last_dirfd, last_lookup_flags, last_ni_flag, vnode_puts, last_chflags, last_fsctl_cmd, last_trunc_fd;
static off_t last_trunc_len; static unsigned last_options;
static void proc_fdlock(proc_t p) { p->locks++; }
static void proc_fdunlock(proc_t p) { p->locks--; }
static struct fileproc *fp_get_noref_locked(proc_t p, int fd) { assert(p->locks == 1); return fd >= 0 && fd < 16 && p->open[fd] ? &p->files[fd] : NULL; }
static int lowest_free(proc_t p) { for (int i = 0; i < 16; i++) if (!p->open[i]) return i; return -1; }
static int open_fd(proc_t p) { int fd = lowest_free(p); p->open[fd] = true; p->files[fd] = (struct fileproc){ 0, &p->globs[fd], 0, false }; p->globs[fd].fg_flag = 0; return fd; }
struct pipe_args { int dummy; };
static int pipe(proc_t p, struct pipe_args *uap, int32_t *retval) { assert(uap == NULL); retval[0] = open_fd(p); retval[1] = open_fd(p); return 0; }
static kauth_cred_t current_cached_proc_cred(proc_t p) { (void)p; return 0; }
static int dup2(proc_t p, kauth_cred_t c, int from, int to, int *retval) { (void)c; if (!p->open[from]) return EBADF; p->open[to] = true; p->files[to] = (struct fileproc){ 0, &p->globs[to], 0, false }; *retval = to; return 0; }
static vfs_context_t vfs_context_current(void) { return 0; }
static int nameiat(struct nameidata *nd, int dirfd) { last_dirfd = dirfd; last_lookup_flags = nd->flags; last_ni_flag = nd->ni_flag; nd->ni_vp = &the_vnode; nd->ni_dvp = &the_dir; return 0; }
static void nameidone(struct nameidata *nd) { (void)nd; }
static void vnode_breakdirlease(vnode_t v, bool b, int m) { (void)v; (void)b; (void)m; }
static void vnode_put(vnode_t v) { (void)v; vnode_puts++; }
static int chflags1(vnode_t vp, int flags, vfs_context_t ctx) { (void)ctx; assert(vp == &the_vnode); last_chflags = flags; vnode_put(vp); return 0; }
static void *vnode_mount(vnode_t vp) { return vp; }
static int mac_mount_check_fsctl(vfs_context_t c, void *m, user_ulong_t cmd) { (void)c; (void)m; (void)cmd; return 0; }
static int fsctl_internal(proc_t p, vnode_t *vp, user_ulong_t cmd, user_addr_t data, unsigned long options, vfs_context_t ctx) { (void)p; (void)data; (void)ctx; assert(*vp == &the_vnode); last_fsctl_cmd = (int)cmd; last_options = (unsigned)options; return 0; }
static int copyin(user_addr_t from, void *to, size_t n) { memcpy(to, (void *)(uintptr_t)from, n); return 0; }
static int fp_lookup_guarded(proc_t p, int fd, guardid_t guard, struct fileproc **fpp, int locked) { (void)locked; if (!p->open[fd]) return EBADF; if (!p->files[fd].guarded) return EINVAL; if (p->files[fd].guard != guard) return EPERM; *fpp = &p->files[fd]; return 0; }
static int fp_drop(proc_t p, int fd, struct fileproc *fp, int locked) { (void)p; (void)fd; (void)fp; (void)locked; return 0; }
struct ftruncate_args { int fd; off_t length; };
static int ftruncate(proc_t p, struct ftruncate_args *a, int32_t *retval) { (void)p; (void)retval; last_trunc_fd = a->fd; last_trunc_len = a->length; return 0; }
static void bzero(void *b, size_t n) { memset(b, 0, n); }
struct pipe2_args { user_addr_t fildes; int flags; };
struct dup3_args { u_int from, to; int flags; };
struct fchflagsat_args { int fd; user_addr_t path; int flags; int flag; };
struct getumask_args { int32_t dummy; };
struct aio_readv_args { user_addr_t aiocbp; };
struct aio_writev_args { user_addr_t aiocbp; };
struct fsctlat_args { int fd; user_addr_t path; user_ulong_t cmd; user_addr_t data; u_int options; };
struct guarded_ftruncate_np_args { int fd; user_addr_t guard; off_t length; };
'''

TESTS = r'''
int main(void)
{
	static struct proc pr; proc_t p = &pr; int32_t rv[2];
	open_fd(p); open_fd(p); open_fd(p);   /* 0-2 */

	/* pipe2: flags it does not know are EINVAL; the ones it knows reach both descriptors */
	assert(pipe2(p, &(struct pipe2_args){ 0, 0x40 }, rv) == EINVAL);
	assert(pipe2(p, &(struct pipe2_args){ 0, 0 }, rv) == 0 && rv[0] == 3 && rv[1] == 4);
	assert(pr.files[3].fp_flags == 0 && pr.globs[4].fg_flag == 0);
	assert(pipe2(p, &(struct pipe2_args){ 0, O_CLOEXEC | O_NONBLOCK }, rv) == 0 && rv[0] == 5 && rv[1] == 6);
	assert(pr.files[5].fp_flags == FP_CLOEXEC && pr.files[6].fp_flags == FP_CLOEXEC);
	assert(pr.globs[5].fg_flag == FNONBLOCK && pr.globs[6].fg_flag == FNONBLOCK && pr.locks == 0);
	assert(pipe2(p, &(struct pipe2_args){ 0, O_CLOFORK }, rv) == 0 && pr.files[rv[0]].fp_flags == FP_CLOFORK);

	/* dup3: the same descriptor twice and unknown flags are EINVAL; the flags reach the new descriptor */
	assert(sys_dup3(p, &(struct dup3_args){ 3, 3, 0 }, rv) == EINVAL);
	assert(sys_dup3(p, &(struct dup3_args){ 3, 12, O_NONBLOCK }, rv) == EINVAL);
	assert(sys_dup3(p, &(struct dup3_args){ 3, 12, O_CLOEXEC }, rv) == 0 && rv[0] == 12 && pr.files[12].fp_flags == FP_CLOEXEC);
	assert(sys_dup3(p, &(struct dup3_args){ 3, 13, 0 }, rv) == 0 && pr.files[13].fp_flags == 0);
	assert(sys_dup3(p, &(struct dup3_args){ 15, 14, 0 }, rv) == EBADF);

	/* getumask leaves the mask */
	pr.p_fd.fd_cmask = 022; rv[0] = -1;
	assert(getumask(p, &(struct getumask_args){ 0 }, rv) == 0 && rv[0] == 022 && pr.p_fd.fd_cmask == 022 && pr.locks == 0);

	/* aio_readv / aio_writev: not supported */
	assert(aio_readv(p, &(struct aio_readv_args){ 0 }, rv) == ENOTSUP && aio_writev(p, &(struct aio_writev_args){ 0 }, rv) == ENOTSUP);

	/* fchflagsat: relative to the descriptor, NOFOLLOW honoured, unknown flags EINVAL, the vnode put once */
	assert(fchflagsat(p, &(struct fchflagsat_args){ 3, 0x1000, 0x8000, 0x1 }, rv) == EINVAL);
	vnode_puts = 0;
	assert(fchflagsat(p, &(struct fchflagsat_args){ 5, 0x1000, 0x8000, 0 }, rv) == 0);
	assert(last_dirfd == 5 && (last_lookup_flags & FOLLOW) && last_chflags == 0x8000 && vnode_puts == 2);
	assert(fchflagsat(p, &(struct fchflagsat_args){ -2, 0x1000, 1, AT_SYMLINK_NOFOLLOW_ANY | AT_UNIQUE }, rv) == 0);
	assert(last_dirfd == -2 && !(last_lookup_flags & FOLLOW) && last_ni_flag == (NAMEI_NOFOLLOW_ANY | NAMEI_UNIQUE));

	/* fsctlat: as fsctl, relative to the descriptor */
	assert(fsctlat(p, &(struct fsctlat_args){ 3, 0x1000, FSIOC_FD_ONLY_OPEN_ONCE, 0, 0 }, rv) == EINVAL);
	vnode_puts = 0;
	assert(fsctlat(p, &(struct fsctlat_args){ 4, 0x1000, 0x1234, 0, FSOPT_NOFOLLOW }, rv) == 0);
	assert(last_dirfd == 4 && !(last_lookup_flags & FOLLOW) && last_fsctl_cmd == 0x1234 && last_options == FSOPT_NOFOLLOW && vnode_puts == 1);
	assert(fsctlat(p, &(struct fsctlat_args){ 4, 0x1000, FSIOC_FIRMLINK_CTL, 0, 0 }, rv) == 0 && (last_lookup_flags & NOCACHE));

	/* guarded_ftruncate_np: the guard must match */
	guardid_t good = 0x1122334455667788ull, bad = 1;
	pr.files[13].guarded = true; pr.files[13].guard = good;
	assert(guarded_ftruncate_np(p, &(struct guarded_ftruncate_np_args){ 13, (user_addr_t)(uintptr_t)&bad, 10 }, rv) == EPERM);
	assert(guarded_ftruncate_np(p, &(struct guarded_ftruncate_np_args){ 12, (user_addr_t)(uintptr_t)&good, 10 }, rv) == EINVAL);
	assert(guarded_ftruncate_np(p, &(struct guarded_ftruncate_np_args){ 13, (user_addr_t)(uintptr_t)&good, 4096 }, rv) == 0);
	assert(last_trunc_fd == 13 && last_trunc_len == 4096);
	puts("Darwin 27 system calls: flags, descriptors, lookups and the guard PASS");
	return 0;
}
'''

with tempfile.TemporaryDirectory(prefix='b2l-darwin27-') as td:
    src = Path(td) / 'darwin27.c'
    src.write_text(STANDINS + handlers + '\n' + TESTS, encoding='utf-8')
    exe = Path(td) / 'darwin27'
    subprocess.run(['clang', '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function', '-g',
                    str(src), '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
print('patch 0075: eight Darwin 27 system calls, the 8 GiB shared region and lockdown_mode_state_public PASS')
