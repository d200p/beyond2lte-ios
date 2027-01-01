/* SPDX-License-Identifier: MIT
 * As much of the kernel as apfs_rw.c asks for, on this computer and in one thread (tests/apfs_rw_test.c).
 *
 * It is not XNU's code but what it does, as bsd/vfs/vfs_cluster.c, bsd/kern/ubc_subr.c and bsd/vfs/vfs_subr.c were read:
 *  - pages of 16 KB in memory, dirty or not, in a cluster (what cluster_push looks for) or not. A page that cannot be
 *    written stays dirty and is in no cluster any more; ubc_msync looks for every dirty one.
 *  - locks that stop the program when a thread would wait for itself.
 *  - a device whose writes are certain only after a flush: crash() keeps some of those since the last, and not others.
 */
#include <errno.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <time.h>

#ifndef ENOATTR
#define ENOATTR 93
#endif
#define EJUSTRETURN (-2)
#define ERECYCLE    (-7)
#undef PAGE_SIZE
#undef PAGE_MASK_64
#define PAGE_SIZE    16384
#define PAGE_MASK_64 16383ull
#define round_page_64(x) (((uint64_t)(x) + PAGE_MASK_64) & ~PAGE_MASK_64)
#define trunc_page_64(x) ((uint64_t)(x) & ~PAGE_MASK_64)
#undef MIN
#undef MAX
#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define MAX(a, b) ((a) > (b) ? (a) : (b))
#define __unused __attribute__((unused))
#define __DECONST(t, p) ((t)(uintptr_t)(p))

static uint32_t seed = 1;

static uint32_t
rnd(uint32_t n)
{
	seed ^= seed << 13;
	seed ^= seed >> 17;
	seed ^= seed << 5;
	return seed % n;
}

#define DIE(...) do { fprintf(stderr, "%s:%d: ", __FILE__, __LINE__); fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); \
	fflush(stderr); abort(); } while (0)
#define CHECK(x) do { if (!(x)) DIE("%s", #x); } while (0)

/* ---- memory, time, printing ---- */

#define Z_WAITOK 1
#define Z_ZERO   2
#define Z_NOFAIL 4
#define kalloc_data(n, f)     calloc(1, (n))
#define kfree_data(p, n)      ((void)(n), free(p))
#define kfree_data_addr(p)    free(p)
#define KALLOC_PICK(a, b, c, d, ...) d
#define KALLOC_ONE(t, f)      ((t *)calloc(1, sizeof(t)))
#define KALLOC_MANY(t, n, f)  ((t *)calloc((n), sizeof(t)))
#define kalloc_type(...)      KALLOC_PICK(__VA_ARGS__, KALLOC_MANY, KALLOC_ONE, 0, 0)(__VA_ARGS__)
#define KFREE_ONE(t, p)       free(p)
#define KFREE_MANY(t, n, p)   free(p)
#define kfree_type(...)       KALLOC_PICK(__VA_ARGS__, KFREE_MANY, KFREE_ONE, 0, 0)(__VA_ARGS__)

#define NSEC_PER_SEC  1000000000ull
#define NSEC_PER_MSEC 1000000ull
#define USEC_PER_SEC  1000000ull
static uint64_t model_now = 1700000000000000000ull;
#define mach_absolute_time() (model_now += 1000)
#define absolutetime_to_nanoseconds(a, out) (*(out) = (a))
#define nanotime(ts) do { (ts)->tv_sec = (time_t)(mach_absolute_time() / NSEC_PER_SEC); (ts)->tv_nsec = \
	(long)(model_now % NSEC_PER_SEC); } while (0)

static int quiet;
static char model_log[65536];

__attribute__((format(printf, 1, 2))) static int
model_printf(const char *f, ...)
{
	char line[1024];
	va_list a;

	va_start(a, f);
	(void)vsnprintf(line, sizeof(line), f, a);
	va_end(a);
	if (strlen(model_log) + strlen(line) < sizeof(model_log)) {
		strcat(model_log, line);
	}
	if (!quiet) {
		fputs(line, stderr);
	}
	return 0;
}

/* ---- locks: one thread, so what would wait never ends ---- */

typedef struct { int excl, shared; } lck_rw_t;
typedef struct { int held; } lck_mtx_t, lck_spin_t;
typedef int lck_grp_t;
#define LCK_ATTR_NULL 0
#define LCK_GRP_DECLARE(n, s) lck_grp_t n = 1
#define LCK_MTX_DECLARE(n, g) lck_mtx_t n
#define LCK_RW_TYPE_EXCLUSIVE 1
#define lck_rw_init(l, g, a)    ((void)(g), memset((l), 0, sizeof(*(l))))
#define lck_rw_destroy(l, g)    CHECK((l)->excl == 0 && (l)->shared == 0)
#define lck_mtx_init(l, g, a)   ((void)(g), (l)->held = 0)
#define lck_mtx_destroy(l, g)   CHECK((l)->held == 0)
#define lck_spin_init           lck_mtx_init
#define lck_spin_destroy        lck_mtx_destroy
#define lck_rw_lock_exclusive(l) do { CHECK((l)->excl == 0 && (l)->shared == 0); (l)->excl = 1; } while (0)
#define lck_rw_unlock_exclusive(l) do { CHECK((l)->excl == 1); (l)->excl = 0; } while (0)
#define lck_rw_lock_shared(l)   do { CHECK((l)->excl == 0); (l)->shared++; } while (0)
#define lck_rw_unlock_shared(l) do { CHECK((l)->shared > 0); (l)->shared--; } while (0)
#define lck_mtx_lock(l)         do { CHECK((l)->held == 0); (l)->held = 1; } while (0)
#define lck_mtx_unlock(l)       do { CHECK((l)->held == 1); (l)->held = 0; } while (0)
#define lck_spin_lock           lck_mtx_lock
#define lck_spin_unlock         lck_mtx_unlock
static int lock_busy;                   /* (somebody else has it: what only tries finds it so) */
static inline bool
lck_rw_try_lock(lck_rw_t *l, int how)
{
	(void)how;
	if (lock_busy || l->excl || l->shared) {
		return false;
	}
	l->excl = 1;
	return true;
}
#define mutex_pause(n) ((void)0)
#define wakeup(p)      ((void)(p))
#define PINOD 1
#define PDROP 2
#define PRIBIO 3
static inline int
model_sleep(const char *what)
{
	DIE("waits for ever: %s", what);
	return 0;
}
#define msleep(p, l, f, what, t) model_sleep(what)
/* (a wait with an end: the clock goes on, and the test does what another thread would meanwhile) */
static void (*model_meanwhile)(const char *what);
static inline int
model_tsleep(const char *what, int ticks)
{
	if (model_meanwhile == NULL) {
		return model_sleep(what);
	}
	model_now += (uint64_t)ticks * 10 * NSEC_PER_MSEC;
	model_meanwhile(what);
	return 0;
}
#define tsleep(p, f, what, t)    model_tsleep(what, t)
#define os_atomic_add(p, v, o)   (*(p) += (v))
#define os_atomic_inc(p, o)      (++*(p))
#define os_atomic_load(p, o)     (*(p))
typedef int wait_result_t;
typedef void *thread_t;
#define KERN_SUCCESS 0
#define kernel_thread_start(f, a, t) ((void)(f), *(t) = NULL, 5)        /* (none: the test commits) */
#define thread_deallocate(t) ((void)(t))
#define thread_set_thread_name(t, name) ((void)(name))

static bool privileged;                 /* the pageout daemon's turn */
bool
hakios_vm_privileged(void)
{
	return privileged;
}

/* ---- the device ---- */

#define DB 4096u
static uint8_t *disk, *stable;
static uint64_t disk_blocks;
struct late { struct late *next; uint64_t block; uint8_t data[DB]; };
static struct late *late, **late_end = &late;
static int fail_writes = -1;            /* so many more device writes go well (-1: all) */
static uint64_t dev_writes;
static uint32_t power_left;             /* so many more device writes and the power goes (0: it does not) */
static bool power_gone;                 /* what is written from here on is not there after the crash() that must follow */

static int
disk_io(bool write, uint64_t off, void *buf, size_t len)
{
	CHECK(off % DB == 0 && len % DB == 0 && off / DB + len / DB <= disk_blocks);
	if (!write) {
		memcpy(buf, disk + off, len);
		return 0;
	}
	if (fail_writes == 0) {
		return EIO;
	}
	fail_writes -= fail_writes > 0;
	dev_writes++;
	memcpy(disk + off, buf, len);
	for (size_t i = 0; stable != NULL && !power_gone && i < len; i += DB) {
		struct late *l = malloc(sizeof(*l));

		l->next = NULL;
		l->block = (off + i) / DB;
		memcpy(l->data, (uint8_t *)buf + i, DB);
		*late_end = l;
		late_end = &l->next;
	}
	if (power_left != 0 && --power_left == 0) {
		power_gone = true;
	}
	return 0;
}

/* What was written since the last flush settled: all of it, or (a crash) as it happens */
static void
disk_settle(bool all)
{
	while (late != NULL) {
		struct late *l = late;

		late = l->next;
		if (all || rnd(2)) {
			memcpy(stable + l->block * DB, l->data, DB);
		}
		free(l);
	}
	late_end = &late;
	if (!all) {
		memcpy(disk, stable, disk_blocks * DB);
		power_gone = false;
		power_left = 0;
	}
}

/* ---- vnodes and their pages ---- */

enum vtype { VNON, VREG, VDIR, VBLK, VCHR, VLNK, VSOCK, VFIFO, VBAD };
#define IFTOVT(m) (((m) & 0170000) == 0100000 ? VREG : ((m) & 0170000) == 0040000 ? VDIR : ((m) & 0170000) == 0120000 ? VLNK : \
	((m) & 0170000) == 0140000 ? VSOCK : VNON)
#define VTTOIF(t) ((t) == VREG ? 0100000 : (t) == VDIR ? 0040000 : (t) == VLNK ? 0120000 : (t) == VSOCK ? 0140000 : 0)
#define ALLPERMS 07777
#ifndef S_ISUID
#define S_ISUID 04000
#define S_ISGID 02000
#endif

struct page {
	struct page *next;
	uint64_t     index;
	bool         dirty, cluster;
	uint8_t      data[PAGE_SIZE];
};

struct vfsstatfs {
	uint64_t f_bsize, f_iosize, f_blocks, f_bfree, f_bavail, f_bused, f_files, f_ffree;
	struct { int val[2]; } f_fsid;
	char f_mntfromname[1024], f_mntonname[1024];
};
struct mount { void *fs; struct vfsstatfs st; };
typedef struct mount *mount_t;
#define PAGE_CHAINS 64
struct vnode {
	struct vnode *next;
	enum vtype    type;
	void         *node;
	mount_t       mp;
	uint32_t      vid;
	int           io, use, hold, v_writecount;
	bool          recycle, leaving, swap, mapped;
	uint64_t      size;
	struct page  *pages[PAGE_CHAINS];
};
typedef struct vnode *vnode_t;
typedef void *upl_t;
typedef uint32_t upl_size_t;
typedef int64_t daddr64_t;
typedef void *vfs_context_t;
typedef uint64_t ino64_t;
typedef char *caddr_t;
typedef int64_t user_ssize_t;
typedef int errno_t;
#define NULLVP ((vnode_t)NULL)
#define vfs_context_kernel() NULL
#define vnode_getname(vp) ((const char *)((vp) != NULL ? "a file" : NULL))
#define vnode_putname(name) ((void)(name))
#define vfs_context_issuser(c) 1
#define vfs_context_pid(c) ((c) == NULL ? 0 : 1)        /* (the kernel's own context, or a program's) */
#define vfs_fsprivate(mp) ((mp)->fs)
#define vfs_setfsprivate(mp, p) ((mp)->fs = (p))
#define vfs_setlocklocal(mp) ((void)0)
#define vfs_setextendedsecurity(mp) ((void)0)
#define vnode_specrdev(vp) ((void)(vp), 0x0e000002)
#define vfs_typenum(mp) ((void)(mp), 0x61706673)
#define vfs_statfs(mp) (&(mp)->st)
#define vfs_init_io_attributes(d, mp) 0
#define vnode_fsnode(vp) ((vp)->node)
#define vnode_clearfsnode(vp) ((vp)->node = NULL)
#define vnode_mount(vp) ((vp)->mp)
#define vnode_vid(vp) ((vp)->vid)
#define vnode_vtype(vp) ((vp)->type)
#define vnode_isreg(vp) ((vp)->type == VREG)
#define vnode_isdir(vp) ((vp)->type == VDIR)
#define vnode_isswap(vp) ((vp)->swap)
#define vnode_isinuse(vp, n) ((vp)->use > (n))
#define vnode_isrecycled(vp) ((vp)->leaving)
#define vnode_recycle(vp) ((vp)->recycle = true)
#define vnode_update_identity(...) ((void)0)
#define vnode_startwrite(vp) ((void)0)
#define vnode_waitforwrites(vp, n, flag, time, what) ((void)(vp), 0)    /* (one thread: none is on its way) */
#define VNODE_UPDATE_PARENT 1
#define VNODE_UPDATE_NAME 2
#define ubc_getsize(vp) ((int64_t)(vp)->size)

static vnode_t vnodes;
static uint32_t vids = 1;

struct uio { uint8_t *p; int64_t off, resid; bool write; };
typedef struct uio *uio_t;
#define uio_offset(u) ((u)->off)
#define uio_resid(u) ((u)->resid)
#define uio_setoffset(u, o) ((u)->off = (o))
static void (*copying)(void);           /* (what another thread does while bytes are copied) */
static int
uiomove(void *kernel, int n, uio_t u)
{
	n = (int)MIN((int64_t)n, u->resid);
	if (copying != NULL) {
		copying();
	}
	memcpy(u->write ? kernel : u->p, u->write ? u->p : kernel, (size_t)n);
	u->p += n;
	u->off += n;
	u->resid -= n;
	return 0;
}

struct componentname {
	uint32_t cn_nameiop, cn_flags;
	char *cn_pnbuf;
	int cn_pnlen;
	char *cn_nameptr;
	int cn_namelen;
	uint32_t cn_hash;
};
#define CREATE 1
#define RENAME 3
#define ISLASTCN 0x8000
#define ISDOTDOT 0x2000

struct vnode_attr {
	uint64_t active, supported;
	uint64_t va_data_size, va_total_size, va_total_alloc, va_data_alloc, va_fileid, va_linkid, va_parentid, va_nlink, va_filerev;
	int va_vaflags;
	uint32_t va_mode, va_uid, va_gid, va_flags, va_dataprotect_class, va_document_id, va_write_gencount, va_rdev, va_iosize,
	    va_fsid, va_gen, va_clone_refcnt;
	uint64_t va_clone_id;
	enum vtype va_type;
	struct timespec va_create_time, va_modify_time, va_access_time, va_change_time;
	char *va_name;
};
enum {
	Bva_data_size, Bva_total_size, Bva_total_alloc, Bva_data_alloc, Bva_fileid, Bva_linkid, Bva_parentid, Bva_nlink, Bva_filerev,
	Bva_mode, Bva_uid, Bva_gid, Bva_flags, Bva_dataprotect_class, Bva_document_id, Bva_write_gencount, Bva_rdev, Bva_iosize,
	Bva_fsid, Bva_gen, Bva_type, Bva_create_time, Bva_modify_time, Bva_access_time, Bva_change_time, Bva_name, Bva_clone_refcnt, Bva_clone_id
};
#define VATTR_INIT(v) memset((v), 0, sizeof(*(v)))
#define VATTR_IS_ACTIVE(v, a) (((v)->active >> B##a) & 1)
#define VATTR_SET_SUPPORTED(v, a) ((v)->supported |= 1ull << B##a)
#define VATTR_WANTED(v, a) ((v)->active |= 1ull << B##a)
#define VATTR_SET(v, a, x) ((v)->a = (x), VATTR_WANTED(v, a))
#define VATTR_RETURN(v, a, x) ((v)->a = (x), VATTR_SET_SUPPORTED(v, a))
#define PROTECTION_CLASS_C 3
#define PROTECTION_CLASS_D 4
#define UF_NODUMP 0x01
#define UF_COMPRESSED 0x20
#define PROT_WRITE 0x02
#define UF_TRACKED 0x40
#define UF_DATAVAULT 0x80
#define SF_RESTRICTED 0x80000

struct vfs_attr {
	uint64_t f_objcount, f_filecount, f_dircount, f_maxobjcount, f_iosize, f_blocks, f_bfree, f_bavail, f_bused, f_files, f_ffree,
	    f_signature, f_carbon_fsid, f_owner, f_fssubtype, f_quota, f_reserved, f_bsize;
	struct { uint32_t capabilities[4], valid[4]; } f_capabilities;
	struct { int val[2]; } f_fsid;
};

#define VNCREATE_FLAVOR 0
#define VCREATESIZE 0
#define VNFS_NOCACHE 1
#define VNFS_CANTCACHE 2
typedef int (**vops_t)(void *);
struct vnode_fsparam {
	mount_t vnfs_mp;
	enum vtype vnfs_vtype;
	const char *vnfs_str;
	vnode_t vnfs_dvp;
	void *vnfs_fsnode;
	vops_t vnfs_vops;
	int vnfs_markroot, vnfs_flags;
	int64_t vnfs_filesize;
	struct componentname *vnfs_cnp;
};

/* ---- the operations' arguments ---- */

#define ARGS(n, ...) struct vnop_##n##_args { __VA_ARGS__ vfs_context_t a_context; }
ARGS(lookup, vnode_t a_dvp; vnode_t *a_vpp; struct componentname *a_cnp;);
ARGS(create, vnode_t a_dvp; vnode_t *a_vpp; struct componentname *a_cnp; struct vnode_attr *a_vap;);
ARGS(mknod, vnode_t a_dvp; vnode_t *a_vpp; struct componentname *a_cnp; struct vnode_attr *a_vap;);
ARGS(mkdir, vnode_t a_dvp; vnode_t *a_vpp; struct componentname *a_cnp; struct vnode_attr *a_vap;);
ARGS(symlink, vnode_t a_dvp; vnode_t *a_vpp; struct componentname *a_cnp; struct vnode_attr *a_vap; char *a_target;);
ARGS(remove, vnode_t a_dvp; vnode_t a_vp; struct componentname *a_cnp; int a_flags;);
ARGS(rmdir, vnode_t a_dvp; vnode_t a_vp; struct componentname *a_cnp;);
ARGS(link, vnode_t a_vp; vnode_t a_tdvp; struct componentname *a_cnp;);
ARGS(rename, vnode_t a_fdvp; vnode_t a_fvp; struct componentname *a_fcnp; vnode_t a_tdvp; vnode_t a_tvp; struct componentname *a_tcnp;);
ARGS(renamex, vnode_t a_fdvp; vnode_t a_fvp; struct componentname *a_fcnp; vnode_t a_tdvp; vnode_t a_tvp;
    struct componentname *a_tcnp; struct vnode_attr *a_vap; uint32_t a_flags;);
ARGS(clonefile, vnode_t a_fvp; vnode_t a_dvp; vnode_t *a_vpp; struct componentname *a_cnp; struct vnode_attr *a_vap; uint32_t a_flags;);
ARGS(open, vnode_t a_vp; int a_mode;);
ARGS(close, vnode_t a_vp; int a_fflag;);
ARGS(getattr, vnode_t a_vp; struct vnode_attr *a_vap;);
ARGS(setattr, vnode_t a_vp; struct vnode_attr *a_vap;);
ARGS(read, vnode_t a_vp; struct uio *a_uio; int a_ioflag;);
ARGS(write, vnode_t a_vp; struct uio *a_uio; int a_ioflag;);
ARGS(blockmap, vnode_t a_vp; int64_t a_foffset; size_t a_size; daddr64_t *a_bpn; size_t *a_run; void *a_poff; int a_flags;);
ARGS(pagein, vnode_t a_vp; upl_t a_pl; upl_size_t a_pl_offset; int64_t a_f_offset; size_t a_size; int a_flags;);
ARGS(pageout, vnode_t a_vp; upl_t a_pl; upl_size_t a_pl_offset; int64_t a_f_offset; size_t a_size; int a_flags;);
ARGS(fsync, vnode_t a_vp; int a_waitfor;);
ARGS(mmap, vnode_t a_vp; int a_fflags;);
ARGS(mnomap, vnode_t a_vp;);
ARGS(readdir, vnode_t a_vp; struct uio *a_uio; int a_flags; int *a_eofflag; int *a_numdirent;);
ARGS(readlink, vnode_t a_vp; struct uio *a_uio;);
ARGS(ioctl, vnode_t a_vp; unsigned long a_command; caddr_t a_data; int a_fflag;);
ARGS(inactive, vnode_t a_vp;);
ARGS(reclaim, vnode_t a_vp;);
ARGS(pathconf, vnode_t a_vp; int a_name; int32_t *a_retval;);
ARGS(getxattr, vnode_t a_vp; const char *a_name; uio_t a_uio; size_t *a_size; int a_options;);
ARGS(setxattr, vnode_t a_vp; const char *a_name; uio_t a_uio; int a_options;);
ARGS(removexattr, vnode_t a_vp; const char *a_name; int a_options;);
ARGS(listxattr, vnode_t a_vp; uio_t a_uio; size_t *a_size; int a_options;);
ARGS(blktooff, vnode_t a_vp; daddr64_t a_lblkno; off_t *a_offset;);
ARGS(offtoblk, vnode_t a_vp; off_t a_offset; daddr64_t *a_lblkno;);

struct buf { bool write; uint64_t blkno; uint32_t count; void *data; int error; vnode_t file; uint64_t mark; };
typedef struct buf *buf_t;
ARGS(strategy, buf_t a_bp;);
#define B_READ 1
#define B_WRITE 0
#define buf_alloc(vp) ((buf_t)calloc(1, sizeof(struct buf)))
#define buf_free(b) free(b)
#define buf_reset(b, f) ((b)->write = (f) == B_WRITE)
#define buf_setblkno(b, n) ((b)->blkno = (uint64_t)(n))
#define buf_setlblkno(b, n) ((void)0)
#define buf_setcount(b, n) ((b)->count = (n))
#define buf_setdataptr(b, p) ((b)->data = (void *)(p))
#define buf_count(b) ((b)->count)
#define buf_resid(b) 0
#define buf_biowait(b) ((b)->error)
#define buf_vnode(b) ((b)->file)
#define buf_flags(b) ((b)->write ? B_WRITE : B_READ)
#define buf_blkno(b) ((daddr64_t)(b)->blkno)
#define buf_map(b, p) (*(p) = (caddr_t)(b)->data, 0)
#define buf_unmap(b) 0
#define buf_seterror(b, e) ((b)->error = (e))
#define buf_setresid(b, n) ((void)(n))
#define buf_biodone(b) ((void)0)
#define buf_strategy(vp, ap) ((void)(vp), VNOP_STRATEGY((ap)->a_bp))
#define VNOP_STRATEGY(b) ((b)->error = disk_buf(b), 0)
#define buf_attr(b) (b)
#define bufattr_setcpoff(b, n) ((b)->mark = (n))

/* Round 179: sealed blocks, as the disk's driver has them (b2l_ufs_disk.c): its own code, over this disk */
#define LCK_RW_DECLARE(n, g) lck_rw_t n
#define B2L_UFS_MAX_IO_BYTES 524288u
#define LCK_SLEEP_DEFAULT 0
#define THREAD_UNINT 0
typedef void *event_t;
#define lck_mtx_sleep(l, a, e, i) ((void)(e), model_sleep("a buffer of the disk's"))
#define thread_wakeup_one(e) ((void)(e))
static bool processor_has_aes = true;
static bool dead_seal;                  /* (what a request asks for is lost on its way to the disk) */
#define b2l_xts_here() processor_has_aes
#include "b2l_ufs_seal.h"

static int
disk_seal_io(const void *view, uint64_t offset, size_t count, int write, void *data, size_t *done)
{
	const int error = disk_io(write != 0, offset, data, count);

	(void)view;
	*done = error == 0 ? count : 0;
	return error;
}

static int
disk_buf(buf_t b)
{
	size_t done = 0;
	int error;

	if (b->mark == 0) {
		return disk_io(b->write, b->blkno * DB, b->data, b->count);
	}
	if (dead_seal) {
		return disk_io(b->write, b->blkno * DB, b->data, b->count);
	}
	error = b2l_seal_request(disk_seal_io, NULL, b->mark, b->blkno * DB, b->count, b->write, b->data, &done);
	return error == 0 && done != b->count ? EIO : error;
}

static void
read_random(void *p, uint32_t n)
{
	for (uint32_t i = 0; i < n; i++) {
		((uint8_t *)p)[i] = (uint8_t)rnd(256);
	}
}
#define proc_selfname(s, n) ((void)snprintf((s), (size_t)(n), "a program"))
#ifndef S_IFREG
#define S_IFREG 0100000
#endif
#define DKIOCGETBLOCKSIZE 1
#define DKIOCSYNCHRONIZE 2
#define FREAD 1
#define FWRITE 2
#define VNOP_OPEN(vp, f, c) 0
#define VNOP_CLOSE(vp, f, c) 0
static int
VNOP_IOCTL(vnode_t vp, int cmd, caddr_t data, int flags, vfs_context_t ctx)
{
	(void)vp;
	(void)flags;
	(void)ctx;
	if (cmd == DKIOCGETBLOCKSIZE) {
		*(uint32_t *)(void *)data = DB;
	} else if (stable != NULL && !power_gone) {
		disk_settle(true);
	}
	return 0;
}

/* ---- the page cache ---- */

#define VNODE_READ 1
#define VNODE_WRITE 2
#define UPL_NOCOMMIT 1
#define UPL_ABORT_ERROR 1
#define UPL_ABORT_FREE_ON_EMPTY 2
#define UBC_PUSHDIRTY 1
#define UBC_SYNC 2
#define IO_SYNC 0x04
#define IO_APPEND 0x02
#define IO_HEADZEROFILL 0x80
#define IO_TAILZEROFILL 0x100
#define IO_NOZEROVALID 0x400
#define IO_NOZEROFILL 0x20
#define IO_NOZERODIRTY 0x800
#define ubc_upl_abort_range(u, o, n, f) ((void)(u))

static int apfs_rw_blockmap(struct vnop_blockmap_args *);
static int apfs_rw_pageout(struct vnop_pageout_args *);
static int apfs_rw_strategy(struct vnop_strategy_args *);

static struct page **
page_slot(vnode_t vp, uint64_t index)
{
	struct page **pp = &vp->pages[index % PAGE_CHAINS];

	while (*pp != NULL && (*pp)->index != index) {
		pp = &(*pp)->next;
	}
	return pp;
}

/* PAGES of VP between the page and the device, as far as EOFF: an error leaves them as they were */
static int
page_io(vnode_t vp, struct page *pg, uint64_t eoff, bool write)
{
	const uint64_t from = pg->index * PAGE_SIZE;
	const uint64_t n = eoff <= from ? 0 : (MIN(eoff - from, (uint64_t)PAGE_SIZE) + DB - 1) / DB * DB;

	for (uint64_t at = 0; at < n;) {
		daddr64_t bpn = -5;
		size_t run = 0;
		struct vnop_blockmap_args a = { .a_vp = vp, .a_foffset = (int64_t)(from + at), .a_size = n - at, .a_bpn = &bpn,
			.a_run = &run, .a_flags = write ? VNODE_WRITE : VNODE_READ };
		int error = apfs_rw_blockmap(&a);

		if (error != 0) {
			return error;
		}
		CHECK(run != 0 && run % DB == 0 && run <= n - at);
		if (bpn == -1) {
			CHECK(!write);
			memset(pg->data + at, 0, run);
		} else {
			if (write && eoff < from + at + run) {
				memset(pg->data + (eoff - from), 0, from + at + run - eoff);
			}
			struct buf b = { .write = write, .blkno = (uint64_t)bpn, .count = (uint32_t)run, .data = pg->data + at, .file = vp };
			struct vnop_strategy_args s = { .a_bp = &b };

			if ((error = apfs_rw_strategy(&s)) != 0 || (error = b.error) != 0) {
				return error;
			}
		}
		at += run;
	}
	if (!write) {
		memset(pg->data + MIN((uint64_t)PAGE_SIZE, eoff > from ? eoff - from : 0), 0,
		    PAGE_SIZE - MIN((uint64_t)PAGE_SIZE, eoff > from ? eoff - from : 0));
	}
	return 0;
}

/* The page of VP at INDEX in memory; FRESH: not read, all of it is about to be written or is past the end */
static int
page_get(vnode_t vp, uint64_t index, uint64_t eoff, bool fresh, struct page **out)
{
	struct page **pp = page_slot(vp, index), *pg;
	int error;

	if (*pp == NULL) {
		pg = calloc(1, sizeof(*pg));
		pg->index = index;
		if (!fresh && (error = page_io(vp, pg, eoff, false)) != 0) {
			free(pg);
			return error;
		}
		*(pp = page_slot(vp, index)) = pg;
	}
	*out = *pp;
	return 0;
}

static int
cluster_pageout(vnode_t vp, upl_t upl, upl_size_t uo, int64_t off, int size, int64_t eoff, int flags)
{
	int error = 0;

	(void)upl;
	(void)uo;
	(void)flags;
	for (int64_t at = off; at < off + size && error == 0; at += PAGE_SIZE) {
		struct page *pg = *page_slot(vp, (uint64_t)at / PAGE_SIZE);

		CHECK(pg != NULL);
		if ((error = page_io(vp, pg, (uint64_t)eoff, true)) == 0) {
			pg->dirty = false;
		}
	}
	return error;
}
#define cluster_pagein(...) EIO

static unsigned msyncs;                         /* of whole files: how many were looked through for pages */
static void (*pushed)(vnode_t vp);              /* (what another thread does as soon as a file's pages are out) */
static int
ubc_msync(vnode_t vp, int64_t beg, int64_t end, void *resid, int flags)
{
	int error = 0;

	msyncs += beg == 0 && (uint64_t)end == vp->size;

	(void)resid;
	CHECK(flags == (UBC_PUSHDIRTY | UBC_SYNC));
	if (end <= beg) {
		return EINVAL;
	}
	for (uint64_t i = (uint64_t)beg / PAGE_SIZE; i < round_page_64(end) / PAGE_SIZE; i++) {
		uint64_t n = 0;

		if (vp->size / PAGE_SIZE - i > 4096) {          /* (a file mostly holes: only where there are pages) */
			bool any = false;

			for (int c = 0; c < PAGE_CHAINS && !any; c++) {
				for (struct page *p = vp->pages[c]; p != NULL; p = p->next) {
					any |= p->index / 4096 == i / 4096;
				}
			}
			if (!any) {
				i |= 4095;
				continue;
			}
		}
		while (n < 8 && i + n < round_page_64(end) / PAGE_SIZE && *page_slot(vp, i + n) != NULL && (*page_slot(vp, i + n))->dirty) {
			n++;
		}
		if (n != 0) {
			struct vnop_pageout_args a = { .a_vp = vp, .a_pl = vp, .a_f_offset = (int64_t)(i * PAGE_SIZE), .a_size = n * PAGE_SIZE };
			const int e = apfs_rw_pageout(&a);

			error = error != 0 ? error : e;
			i += n - 1;
		}
	}
	if (pushed != NULL) {
		pushed(vp);
	}
	return error;
}

static int
cluster_push_err(vnode_t vp, int flags, int (*cb)(buf_t, void *), void *arg, int *err)
{
	int count = 0;

	(void)flags;
	(void)cb;
	(void)arg;
	*err = 0;
	for (int c = 0; c < PAGE_CHAINS; c++) {
		for (struct page *pg = vp->pages[c]; pg != NULL; pg = pg->next) {
			if (pg->dirty && pg->cluster) {
				int e = cluster_pageout(vp, NULL, 0, (int64_t)(pg->index * PAGE_SIZE), PAGE_SIZE, (int64_t)vp->size, 0);

				*err = *err != 0 ? *err : e;
				count = 1;
			}
			pg->cluster = false;
		}
	}
	return count;
}

static int
cluster_push(vnode_t vp, int flags)
{
	int error;

	return cluster_push_err(vp, flags, NULL, NULL, &error);
}

static int
cluster_read(vnode_t vp, struct uio *u, int64_t eoff, int flags)
{
	(void)flags;
	while (u->resid > 0 && u->off < eoff) {
		const uint64_t in = (uint64_t)u->off % PAGE_SIZE;
		struct page *pg;
		int error = page_get(vp, (uint64_t)u->off / PAGE_SIZE, (uint64_t)eoff, false, &pg);

		if (error != 0) {
			return error;
		}
		(void)uiomove(pg->data + in, (int)MIN((uint64_t)PAGE_SIZE - in, (uint64_t)(eoff - u->off)), u);
	}
	return 0;
}

/* A piece of a file into memory before it is asked for: only the pages that are not there */
static int
advisory_read(vnode_t vp, int64_t eoff, int64_t off, int resid)
{
	int error = 0;

	CHECK(off >= 0 && resid > 0 && off + resid <= eoff);
	for (uint64_t i = (uint64_t)off / PAGE_SIZE; error == 0 && i * PAGE_SIZE < (uint64_t)(off + resid); i++) {
		struct page *pg;

		error = page_get(vp, i, (uint64_t)eoff, false, &pg);
	}
	return error;
}

/* What programs are told of a volume's room */
static uint32_t room_events[16];
static unsigned room_count;

static void
vfs_event_signal(const void *fsid, uint32_t event, intptr_t data)
{
	(void)fsid;
	(void)data;
	CHECK(room_count < 16);
	room_events[room_count++] = event;
}
#define VQ_LOWDISK 0x4
#define VQ_UPDATE 0x100
#define VQ_VERYLOWDISK 0x200
#define VQ_NEARLOWDISK 0x2000
#define VQ_DESIRED_DISK 0x4000
#define VQ_IDLE_PURGE_NOTIFY 0x20000

/* [FROM, TO) of VP: zeroes, or (U) what it brings */
static int
pages_fill(vnode_t vp, uint64_t from, uint64_t to, uint64_t old, struct uio *u)
{
	while (from < to) {
		const uint64_t in = from % PAGE_SIZE, n = MIN((uint64_t)PAGE_SIZE - in, to - from);
		struct page *pg;
		int error = page_get(vp, from / PAGE_SIZE, old, from - in >= old || n == PAGE_SIZE, &pg);

		if (error != 0) {
			return error;
		}
		if (u != NULL) {
			(void)uiomove(pg->data + in, (int)n, u);
		} else {
			memset(pg->data + in, 0, n);
		}
		pg->dirty = pg->cluster = true;
		from += n;
	}
	return 0;
}

/* What may happen between a write's pages and its length: some of them at the device already, a commit, the power gone */
static void (*behind)(vnode_t vp, uint64_t from, uint64_t to);

static int
cluster_write(vnode_t vp, struct uio *u, int64_t old, int64_t new, int64_t head, int64_t tail, int flags)
{
	const uint64_t from = u != NULL ? (uint64_t)u->off : 0;
	int error = 0;

	(void)tail;
	if (u == NULL) {
		CHECK(flags & IO_HEADZEROFILL);
		return pages_fill(vp, (uint64_t)head, (uint64_t)new, (uint64_t)old, NULL);
	}
	if ((flags & IO_HEADZEROFILL) && head < u->off) {
		error = pages_fill(vp, (uint64_t)head, (uint64_t)u->off, (uint64_t)old, NULL);
	}
	if (error == 0) {
		error = pages_fill(vp, (uint64_t)u->off, (uint64_t)(u->off + u->resid), (uint64_t)old, u);
	}
	if (error == 0 && behind != NULL) {
		behind(vp, from, (uint64_t)u->off);
	}
	return error;
}

/* What another thread does as a file is about to be longer: its new pages are in memory, its length does not say so yet */
static void (*lengthened)(vnode_t vp);

static int
ubc_setsize(vnode_t vp, int64_t size)
{
	if ((uint64_t)size > vp->size && lengthened != NULL) {
		lengthened(vp);
	}
	for (int c = 0; c < PAGE_CHAINS; c++) {
		for (struct page **pp = &vp->pages[c]; *pp != NULL;) {
			struct page *pg = *pp;

			if (pg->index * PAGE_SIZE >= (uint64_t)size) {
				*pp = pg->next;
				free(pg);
				continue;
			}
			if ((uint64_t)size < (pg->index + 1) * PAGE_SIZE && (uint64_t)size < vp->size) {
				memset(pg->data + size % PAGE_SIZE, 0, PAGE_SIZE - size % PAGE_SIZE);
			}
			pp = &pg->next;
		}
	}
	vp->size = (uint64_t)size;
	return 1;
}

/* ---- a vnode's life ---- */

static int apfs_rw_inactive(struct vnop_inactive_args *);
static int apfs_rw_reclaim(struct vnop_reclaim_args *);
static int apfs_rw_fsync(struct vnop_fsync_args *);
#define MNT_WAIT 1
#define MNT_NOWAIT 2
#define MNT_FORCE 0x80000
#define FORCECLOSE 2
#define VNODE_RETURNED 0

static void
vnode_end(vnode_t vp)
{
	struct vnop_fsync_args f = { .a_vp = vp, .a_waitfor = MNT_NOWAIT };
	struct vnop_reclaim_args r = { .a_vp = vp };

	vp->leaving = true;
	vp->io++;
	CHECK(vp->hold == 0);
	(void)apfs_rw_fsync(&f);
	if (vp->type == VREG && vp->size != 0) {
		(void)ubc_msync(vp, 0, (int64_t)vp->size, NULL, UBC_PUSHDIRTY | UBC_SYNC);     /* (vclean: a page of a mapping too) */
	}
	CHECK(apfs_rw_reclaim(&r) == 0 && vp->node == NULL);
	(void)ubc_setsize(vp, 0);
	for (vnode_t *pp = &vnodes; *pp != NULL; pp = &(*pp)->next) {
		if (*pp == vp) {
			*pp = vp->next;
			break;
		}
	}
	memset(vp, 0xee, sizeof(*vp));
	free(vp);
}

static int
vnode_put(vnode_t vp)
{
	CHECK(vp->io > 0);
	if (vp->io == 1 && vp->use == 0 && vp->node != NULL) {
		struct vnop_inactive_args a = { .a_vp = vp };

		(void)apfs_rw_inactive(&a);
	}
	if (--vp->io == 0 && vp->use == 0 && vp->recycle) {
		vnode_end(vp);
	}
	return 0;
}
#define vnode_get(vp) ((vp)->io++, 0)

static void
vnode_hold(vnode_t vp)
{
	vp->hold++;
}

static vnode_t
vnode_drop(vnode_t vp)
{
	CHECK(vp->hold-- > 0);
	return vp;
}

static int
vnode_getwithvid(vnode_t vp, uint32_t vid)
{
	CHECK(vp->vid == vid);
	return vnode_get(vp);
}

/* Now and then a vnode nobody uses goes, as when a new one is wanted */
static void
vnodes_reuse(uint32_t chance)
{
	for (vnode_t vp = vnodes, next; vp != NULL; vp = next) {
		next = vp->next;
		if (vp->io == 0 && vp->use == 0 && rnd(100) < chance) {
			vnode_end(vp);
		}
	}
}

static int
vnode_create(int flavor, int size, struct vnode_fsparam *p, vnode_t *out)
{
	vnode_t vp = calloc(1, sizeof(*vp));

	(void)flavor;
	(void)size;
	vnodes_reuse(5);
	vp->type = p->vnfs_vtype;
	vp->node = p->vnfs_fsnode;
	vp->mp = p->vnfs_mp;
	vp->size = (uint64_t)p->vnfs_filesize;
	vp->vid = vids++;
	vp->io = 1;
	vp->next = vnodes;
	vnodes = vp;
	*out = vp;
	return 0;
}

static int
vnode_iterate(mount_t mp, int flags, int (*cb)(vnode_t, void *), void *arg)
{
	(void)mp;
	(void)flags;
	for (vnode_t vp = vnodes, next; vp != NULL; vp = next) {
		vp->io++;
		(void)cb(vp, arg);
		next = vp->next;
		(void)vnode_put(vp);
	}
	return 0;
}

static int
vflush(mount_t mp, vnode_t skip, int flags)
{
	(void)mp;
	(void)skip;
	for (vnode_t vp = vnodes, next; vp != NULL; vp = next) {
		next = vp->next;
		if (vp->io != 0 || (vp->use != 0 && !(flags & FORCECLOSE))) {
			return EBUSY;
		}
		vnode_end(vp);
	}
	return 0;
}

/* ---- the rest it names ---- */

typedef uint8_t uuid_t[16];
#define MAXPATHLEN 1024
#define MAXNAMLEN 1023
#define PIPE_BUF 512
struct dirent { uint64_t d_fileno, d_seekoff; uint16_t d_reclen, d_namlen; uint8_t d_type; char d_name[1024]; };
#define DT_DIR 4
#define DT_REG 8
#define VNODE_READDIR_EXTENDED 1
#define VNODE_READDIR_REQSEEKOFF 2
#define VNODE_REMOVE_NODELETEBUSY 1
#define VNODE_REMOVE_SYSTEM_DISCARDED 0x10
#define VNODE_CLONEFILE_NOOWNERCOPY 2
#define VFS_RENAME_SWAP 2
#define VFS_RENAME_EXCL 4
#define XATTR_CREATE 2
#define XATTR_REPLACE 4
#define XATTR_SHOWCOMPRESSION 0x20
#define XATTR_MAXNAMELEN 127
#undef _IOR
#undef _IOW
#undef _IOWR
#define _IOR(g, n, t) (0x40000000u | (uint32_t)sizeof(t) << 16 | (uint32_t)(g) << 8 | (n))
#define _IOW(g, n, t) (0x80000000u | (uint32_t)sizeof(t) << 16 | (uint32_t)(g) << 8 | (n))
#define _IOWR(g, n, t) (0xc0000000u | (uint32_t)sizeof(t) << 16 | (uint32_t)(g) << 8 | (n))
#undef F_FULLFSYNC
#undef F_BARRIERFSYNC
#define F_FULLFSYNC 51
#define F_BARRIERFSYNC 85
#define F_SETSTATICCONTENT 68      /* fcntl_private.h */
#define F_SET_GREEDY_MODE 81
#define F_SETIOTYPE 82
#undef F_RDADVISE
#undef F_SPECULATIVE_READ
#define F_RDADVISE 44
#define F_SPECULATIVE_READ 101
#define radvisory model_radvisory
#define fspecread_t model_fspecread_t
struct radvisory {
	int64_t ra_offset;
	int ra_count;
};
typedef struct {
	unsigned fsr_flags, reserved;
	int64_t fsr_offset, fsr_length;
} fspecread_t;
struct fsioc_cas_bsdflags { uint32_t expected_flags, new_flags, actual_flags; };
#define FSIOC_CAS_BSDFLAGS _IOWR('A', 20, struct fsioc_cas_bsdflags)
typedef struct { char *nameptr; size_t namelen; unsigned int flags; int64_t offset; } fsioc_dirlseek_t;
#define FSIOC_DIRLSEEK _IOWR('A', 28, fsioc_dirlseek_t)
typedef struct { uint16_t ggi_count, ggi_graft_index; uint8_t ggi_is_in_graft, ggi_padding[3]; uint64_t ggi_buffer; } fsioc_get_graft_info_t;
#define FSIOC_GET_GRAFT_INFO _IOWR('J', 102, fsioc_get_graft_info_t)
#define SPOTLIGHT_IOC_GET_MOUNT_TIME 0x40047802u
#define SPOTLIGHT_IOC_GET_LAST_MTIME 0x40047803u
#define PE_parse_boot_argn(n, p, s) ((void)(p), 0)
#ifndef EINTR
#define EINTR 4
#endif
static bool model_ended;        /* the thread that asks is being ended */
#define current_thread() 0
#define thread_should_abort(t) (model_ended)
