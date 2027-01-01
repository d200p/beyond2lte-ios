/*
 * apfs, read-write: a volume written in place of the memory filesystem that held the data volume of iOS.
 *
 * From oosexgang/hakios-xnu-kernel at af2c289 (fs/apfs), APSL 2.0.  What this tree changed says "S10 port".
 *
 * The format is apfs_fsw.c's (a volume's files) over apfs_bt.c (its trees) over apfs_w.c (the container's
 * transaction); this file is the vnode layer over them, its shape the memory filesystem's (bsd/miscfs/ramfs), whose
 * operations iOS has been living on: names, links, renames and swaps, clones, extended attributes, document IDs and
 * write generations, protection classes, sockets, mappings.
 *
 * Metadata. One transaction at a time, in memory (apfs_w): every operation changes the trees there, under the
 * mount's one lock (rm_lock), and reads go through the same trees, so what has been done is what is seen. A commit
 * writes the transaction and makes it live with one block (the container superblock); a crash, a panic or the
 * power going takes the volume back to the last commit, whole. Commits come from a thread of the mount's once
 * the transaction has had changes for APFS_RW_COMMIT_AGE_MS, from fsync(2), F_FULLFSYNC and F_BARRIERFSYNC
 * (sqlite's and cfprefsd's way of saying "keep this", after every change they make), from sync(2), from the end of
 * a run (loader_return, apfs_rw_sync_all) and at unmount; and sooner when the transaction grows past what the free
 * queues or memory should hold. The flash's write cache is flushed before the superblock is written and after.
 *
 * S10 port (round 157): a commit writes the space manager, the bitmaps and every tree block it touched, some 130 KB, however
 * little changed, and iOS asked for 12 a second (boot 169: 9799 commits for 10452 fsyncs in 13 minutes). Most were sqlite's,
 * writing its log over the same blocks again. So a file knows the last transaction that changed anything of it but the time
 * and count of a write (n_xid). When that one is out already, where its bytes lie is on the device as it is now: fsync(2)
 * of it sends the bytes and flushes the flash's cache, without a commit. The time follows with the next commit, within its
 * age, as on a file nobody synced. Whatever is not a plain file is committed as before. Boot-arg b2l_apfs_spare=0: all are.
 *
 * The age is apfs.kext's (iOS 27.2, apfs_transaction_flusher): for a container on media that can go at any moment
 * (its IOMedia Removable or Ejectable) it wakes every second and flushes a transaction open longer than one; on an
 * iPhone's own flash it waits up to ten seconds for a reason. A run here can end as suddenly as a card pulled out
 * (a panic, the watchdog): the first rule, so that what was done a second ago is on the flash.
 *
 * File contents. Through the page cache: read(2) and write(2) are cluster_read and cluster_write, page-ins and
 * page-outs cluster_pagein and cluster_pageout, and all of them ask VNOP_BLOCKMAP where a file's bytes are. Blocks
 * are allocated there, for a write, as they are first written (a file grown by ftruncate is a hole until then);
 * VNOP_STRATEGY sends the I/O to the device. Data is written where it lies (it is not copied on write); the extents
 * that say where it lies are metadata, and committed as such.
 *
 * Names gone while open. A file whose last name goes while it has a vnode is an orphan (apfs_fsw.h): its data stays
 * until the vnode goes (vnop_inactive with nothing open, or vnop_reclaim), and then it is purged. A crash leaves the
 * orphans in the private directory; the next mount purges them.
 *
 * What goes wrong in the middle of an operation -- the device failing, memory or space running out where the
 * operation could not have known -- may leave the transaction half changed. Nothing of such a transaction is ever
 * committed: the mount says so in the log and refuses every change from then on (rm_broken); the volume stays as
 * the last commit had it. Errors an operation finds before it changes anything (no such name, not empty, exists)
 * are only returned. S10 port: which of the two it was the transaction itself says (apfs_w's CHANGES), not the error's
 * number: a name that is not UTF-8 had stopped the volume until the next start.
 *
 * Space (S10 port). A change looks first at what is free, and what is asked of it depends on what it does: the most
 * from one that adds, less from one that gives blocks to bytes write(2) has taken already, the least from one that
 * removes, which must be possible when nothing else is. write(2) promises the blocks of its pages (rm_promised) and is
 * refused with ENOSPC when they are not there: it is the only one a program hears it from. What is dirty and has no
 * room after all (a mapping's pages) stays in memory, and is tried again at every commit.
 *
 * Locking: rm_lock is never held while user memory is touched (a fault there can come back to this filesystem as a
 * page-in) -- data moves through bounce buffers -- nor across a call into the page cache or the vnode layer that can
 * call back into it. The page-out path (VNOP_PAGEOUT, VNOP_BLOCKMAP under it) takes it; the pageout daemon only
 * tries, and leaves the pages dirty for another round when it is held, as ramfs does. S10 port: a file's length has a
 * lock of its own (n_size), as HFS+'s truncate lock: exclusive for what moves it, shared for the writes within it.
 * It is taken before everything else and never by the paths a page-out goes through, nor by a vnode's end.
 */

#include <kern/assert.h>
#include <kern/kalloc.h>
#include <kern/locks.h>
#include <kern/thread.h>
#include <libkern/libkern.h>
#include <libkern/OSAtomic.h>
#include <os/atomic_private.h>
#include <mach/vm_param.h>
#include <sys/attr.h>
#include <sys/buf.h>
#include <sys/content_protection.h>
#include <sys/dirent.h>
#include <sys/disk.h>
#include <sys/errno.h>
#include <sys/fcntl.h>
#include <sys/fsctl.h>
#include <sys/kauth.h>
#include <sys/mman.h>
#include <sys/mount_internal.h>
#include <sys/namei.h>
#include <sys/proc.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <sys/systm.h>
#include <sys/time.h>
#include <sys/ubc.h>
#include <sys/uio.h>
#include <sys/unistd.h>
#include <sys/vnode_internal.h>
#include <sys/xattr.h>
#include <vfs/vfs_support.h>
#include <miscfs/apfs/apfs_fsw.h>
#include <miscfs/apfs/apfs_rw.h>
#include <miscfs/apfs/apfs_unpack.h>
#include <pexpert/pexpert.h>    /* S10 port: boot-arg b2l_apfs_commit_ms */
#include <sys/random.h>
#include <dev/b2l_vault.h>
#ifdef KERNEL
#include <arm64/b2l_diag.h>     /* b2l_miss(): what is asked for and not done here */
extern void thread_set_thread_name(thread_t, const char *);
#endif

#define APFS_RW_HASH            4096u           /* chains of the node table, a power of two */
/*
 * A transaction with changes is committed once this old.
 * S10 port: five seconds, where this was one, and boot-arg b2l_apfs_commit_ms says another age.  Every commit first
 * writes out the pages of every file that has some; this is a phone's own flash, for which Apple's waits up to ten.  What a program says must not be lost it says with fsync(2), and that does not wait for the age.
 */
static uint32_t apfs_rw_commit_age_ms = 5000;
static uint32_t apfs_rw_spare = 1;      /* round 157: no commit for a file that needs none (rw_commit_for) */
static uint32_t apfs_rw_share = 1;      /* round 176: clones that share their blocks, on a volume that has them; 0: none, and those there are taken apart */
static uint32_t apfs_rw_clone_map = 1;  /* round 178: the volume says that it can tell a clone (apfs_fs_clone); 0: it does not, and nobody measures the apps */
static uint32_t apfs_rw_sums = 1;       /* round 177: how much is in a directory is counted when asked (rw_dir_stats); 0: zeroes */
static uint32_t apfs_rw_marks = 1;      /* round 161: only the files that may have pages to write are asked for them (rw_push_all) */
#define APFS_RW_WALK_SECS       300             /* ...and all of them this often, should one have been missed */
#define APFS_RW_COMMIT_AGE_MS   ((uint64_t)apfs_rw_commit_age_ms)
#define APFS_RW_IDLE_SECS       10              /* the committer's sleep with nothing to commit */
#define APFS_RW_KEEP_BLOCKS     16384           /* metadata blocks kept in memory between transactions (64 MB) */
#define APFS_RW_DIRTY_MAX       4096            /* blocks a transaction may have changed before it is committed */
#define APFS_RW_RESERVE         512             /* blocks an operation must find free (its metadata's worst case) */
#define APFS_RW_RESERVE_DATA    256             /* S10 port: ...one that gives blocks to bytes already written */
#define APFS_RW_RESERVE_FREE    128             /* S10 port: ...one that removes */
#define APFS_RW_CUT             4096            /* extents given back in one step (S10 port) */
#define APFS_RW_CLONE_STEP      1024            /* blocks of a clone copied in one (S10 port): 4 MB */
#define APFS_RW_SHARE_STEP      96              /* runs of blocks given to a clone in one (round 176): each may move a leaf of a tree */
#define APFS_RW_PART_STEP       2048            /* blocks two files shared given back to each in one: 8 MB */
#define APFS_RW_WIDEN_FROM      16384           /* with so many blocks free more is copied than is written (stream_own) */
#define APFS_RW_SETTLE_US       50000           /* no write for so long: nobody is in the middle of one (rw_clone_hold) */
#define APFS_RW_SETTLE_MOST_US  500000          /* ...and a clone waits no longer than this for it */
#define APFS_RW_SETTLE_FROM     (1u << 20)      /* a file smaller than this is cloned as it is: iOS's own settings and notes */
#define APFS_RW_MAX_XATTR       (16u << 20)
#define APFS_RW_IO_MAX          (1u << 20)      /* one device request */

static LCK_GRP_DECLARE(apfs_rw_grp, "apfs-rw");

struct apfs_rwnode;

/* Round 179: files sealed under the owner's unlock code (docs/vault.md), and the thread that seals those from before */
#define RW_VAULT_GRAVES 32u
struct rw_vault {
	bool                  there, seal, key;  /* as apfs_wvol has them, which a commit opens anew; written with the mount's lock held */
	struct b2l_vault_head head;
	struct {
		uint64_t      id, since;
	}                     grave[RW_VAULT_GRAVES];    /* orphans with the blocks that files have left: a read may be on its way there */
	uint32_t              graves;
	/* the thread's, and under rm_wake whether there is one, whether it is to go, and whether it was asked for */
	bool                  runs, stop, ask;
	uint32_t              users;                     /* who uses the mount and has neither a file of it nor the list's lock */
	uint64_t              at, began, wiped;          /* where in the tree it is; since when, and of the free blocks */
	uint32_t              found, left, rest;         /* of this pass: files not as they should be, and still not; how long it rested last */
	uint64_t              files, blocks;             /* made so since the start */
	int                   why;                       /* ...and what was in the way of the last it left */
};

struct apfs_rwmount {
	mount_t              rm_mp;
	vnode_t              rm_devvp;
	uint32_t             rm_devblock;       /* the device's block size: what buffers are counted in */
	/*
	 * The lock: shared by what only reads the trees (a name looked up, an inode's attributes, a directory listed,
	 * where a file's blocks are), exclusive for what changes them. A commit takes it exclusive to close the
	 * transaction and again to say its writes are out, not while they go out.
	 */
	lck_rw_t             rm_lock;
	lck_mtx_t            rm_nlock;          /* the node table (rm_hash), and a node's n_vp, n_vid, n_state */
	lck_mtx_t            rm_cmtx;           /* one commit at a time, its writes included */
	lck_mtx_t            rm_clock;          /* the writer's table of blocks (apfs_w's cache_lock) */
	lck_mtx_t            rm_wake;           /* the committer's sleep */
	lck_spin_t           rm_map_spin;       /* the nodes' n_map */
	lck_spin_t           rm_mark_spin;      /* the files that may have pages to write (round 161): the list and the nodes' part of it */
	struct apfs_rwnode  *rm_marked, **rm_marked_end;
	uint64_t             rm_mark_order;     /* of the last one that came into it */
	uint32_t             rm_nmarked;
	struct apfs_dev      rm_dev;
	struct apfs_w        rm_w;
	struct apfs_wvol     rm_v;
	int                  rm_volume;
	bool                 rm_dirty;          /* the transaction has changes */
	uint64_t             rm_dirty_at;       /* since (mach_absolute_time): the first of them */
	bool                 rm_commit_now;     /* it has grown too big to wait for its age */
	bool                 rm_broken;         /* half of an operation is in it: never committed */
	const char          *rm_broken_why;
	uint64_t             rm_before;         /* the writer's CHANGES when the operation began (S10 port) */
	uint64_t             rm_promised;       /* blocks write(2) has taken bytes for (the nodes' n_promised, S10 port) */
	uint64_t             rm_full_at;        /* when the log last said there is no room */
	bool                 rm_written;        /* files' bytes are at the device that it has not been told to keep */
	/* how many free blocks are little room (round 153): very little, little, soon little, and enough again; what was said of it */
	uint32_t             rm_room[4];
	uint32_t             rm_room_said;
	bool                 rm_stopping;
	bool                 rm_committer_on;
	struct apfs_rwnode **rm_hash;
	uint32_t             rm_mount_time, rm_last_mtime;
	uint64_t             rm_commits, rm_commit_us, rm_commit_us_max, rm_ops, rm_fsyncs, rm_purged;
	uint64_t             rm_wrote;          /* bytes of the commits' own: what is not a file's (round 158) */
	uint64_t             rm_spared;         /* fsyncs that needed no commit, though there was one to make (round 157) */
	/* where the time goes (microseconds, counts): kern.apfs_rw */
	uint64_t             rm_t_dread, rm_n_dread, rm_t_dwrite, rm_n_dwrite, rm_t_flush, rm_n_flush;
	uint64_t             rm_t_make, rm_n_make, rm_t_vcreate, rm_n_vcreate, rm_t_remove, rm_n_remove;
	uint64_t             rm_t_map, rm_n_map, rm_t_wmeta, rm_n_wmeta, rm_t_cwrite, rm_t_push, rm_n_push, rm_t_purge;
	uint64_t             rm_t_lock, rm_n_lock, rm_t_strategy, rm_n_strategy, rm_t_slock, rm_n_slock;
	uint64_t             rm_t_unpack, rm_n_unpack;  /* pieces of compressed files unpacked (S10 port) */
	uint32_t             rm_n_bad_pieces;
	uint32_t             rm_n_settled;      /* clones that waited for a writer (round 172) */
	uint32_t             rm_clones;         /* how often a file was given to a clone, blocks and all (round 176, rw_vget) */
	/* every file's pages to the device (round 161): how often, from the list and from all there are; and what the list had missed */
	uint64_t             rm_t_all, rm_n_all, rm_n_asked, rm_t_walk, rm_n_walk, rm_walk_at, rm_walk_ops;
	uint32_t             rm_missed;
	/* how long the lock is held, by where it was taken (under the lock) */
#define HOLD_SITES 24
	struct {
		const char *name;
		uint64_t    n, us, max;
	}                    rm_hold[HOLD_SITES];
	const char          *rm_hold_site;
	uint64_t             rm_hold_t0;
	struct rw_vault      rm_vault;
	struct apfs_rwmount *rm_next;
};

/* Blocks of a file that lie together */
struct apfs_rwrun {
	uint64_t lblk, pblk, len;
};

struct apfs_rwnode {
	struct apfs_rwnode  *n_next;            /* the hash chain */
	struct apfs_rwmount *n_mount;
	uint64_t             n_id;
	enum vtype           n_type;
	vnode_t              n_vp;
	uint32_t             n_vid;
	uint32_t             n_state;
	bool                 n_orphan;          /* its last name gone while it had this vnode: purged when that goes */
	bool                 n_gone;            /* no inode any more */
	bool                 n_late;            /* pages of it could not be written: a later fsync asks for all (S10 port) */
	bool                 n_written;         /* bytes of it went to the device since it was last pushed (S10 port) */
	bool                 n_shut;            /* round 179: compressed, and how is sealed: not known before the code is entered */
	bool                 n_swap_sealed;     /* ...the kernel's swap file, sealed with a key of this start */
	uint32_t             n_attrs;           /* ...how often an attribute of it was changed (under the lock) */
	uint64_t             n_xid;             /* the last transaction that changed more of it than a write's time (round 157) */
	/*
	 * Where its blocks are, the last few runs VNOP_BLOCKMAP found (pblk 0: a hole), under rm_map_spin: the page
	 * cache's I/O finds them without the mount's lock. Dropped whenever the extents change other than by a
	 * blockmap's own allocation (truncation, purging).
	 */
#define N_MAPS 8
	struct {
		uint64_t lblk, pblk, len;
		bool     ours;
	}                    n_map[N_MAPS];
	uint32_t             n_nmap, n_map_next;
	/*
	 * Round 176: blocks of it may be another file's too (it is a clone, or has one; under the lock). A run that was only looked
	 * for to be read is then not OURS: who writes there asks again, and gets a copy.
	 */
	bool                 n_cloned;
	/*
	 * S10 port: all of its runs, under rm_map_spin, for the kernel's swap file and nothing else (rw_fix); NULL: not known.
	 */
	struct apfs_rwrun   *n_fixed;
	uint32_t             n_nfixed;
	lck_rw_t             n_size;            /* the file's length (S10 port: see the top) */
	/* blocks promised to write(2) and not known to be on the device yet; of them, those of the writes going on now */
	uint64_t             n_promised, n_writing;
	uint64_t             n_wrote_at;        /* when the last write(2) of it ended (0: none), under n_size */
	/* under rm_mark_spin (round 161): in the list since, how often it was put there, and written through a mapping */
	struct apfs_rwnode  *n_mark_next;
	uint64_t             n_mark_order;
	uint32_t             n_marks;
	bool                 n_marked, n_mapped;
	struct rw_packed    *n_packed;          /* kept compressed (S10 port: below); looked into under the mount's lock */
};
#define N_CREATING      0x1
#define N_WANTED        0x2

#define RM(mp)  ((struct apfs_rwmount *)vfs_fsprivate(mp))
#define NODE(vp) ((struct apfs_rwnode *)vnode_fsnode(vp))
#define VSBW(rm) ((struct apfs_superblock *)(void *)(rm)->rm_v.vsb)

int(**apfs_rw_vnodeop_p)(void *);

static LCK_MTX_DECLARE(apfs_rw_list_lock, &apfs_rw_grp);
static struct apfs_rwmount *apfs_rw_mounts;

/* Round 176: clones made with the blocks of what they are clones of, and those blocks; made as copies, and theirs */
static uint64_t apfs_rw_n_share, apfs_rw_share_blocks, apfs_rw_n_copy, apfs_rw_copy_blocks;

extern bool hakios_vm_privileged(void);

static uint64_t
rw_us(uint64_t t0)
{
	uint64_t ns;

	absolutetime_to_nanoseconds(mach_absolute_time() - t0, &ns);
	return ns / 1000;
}

/* ---- the device ---- */

/* (SEAL: with which of the disk's keys, b2l_vault.h; 0: as it is) */
static int
rw_dev_io(struct apfs_rwmount *rm, bool write, uint32_t seal, uint64_t off, void *buf, size_t len)
{
	uint8_t *p = buf;

	if (off % rm->rm_devblock != 0 || len % rm->rm_devblock != 0) {
		return EINVAL;
	}
	while (len > 0) {
		size_t n = len < APFS_RW_IO_MAX ? len : APFS_RW_IO_MAX;
		buf_t bp = buf_alloc(rm->rm_devvp);
		int error;

		if (bp == NULL) {
			return ENOMEM;
		}
		buf_reset(bp, write ? B_WRITE : B_READ);
		buf_setblkno(bp, (daddr64_t)(off / rm->rm_devblock));
		buf_setlblkno(bp, (daddr64_t)(off / rm->rm_devblock));
		buf_setcount(bp, (uint32_t)n);
		buf_setdataptr(bp, (uintptr_t)p);
		if (seal != 0) {
			bufattr_setcpoff(buf_attr(bp), B2L_SEAL_MARK ^ seal);
		}
		if (write) {
			vnode_startwrite(rm->rm_devvp);     /* (what buf_biodone's vnode_writedone takes off) */
		}
		error = VNOP_STRATEGY(bp);
		if (error == 0) {
			error = (int)buf_biowait(bp);
		}
		if (error == 0 && (buf_resid(bp) != 0 || buf_count(bp) != n)) {
			error = EIO;
		}
		buf_free(bp);
		if (error) {
			printf("apfs-rw: the device %s %llu bytes at %llu: %d\n", write ? "wrote" : "read", (unsigned long long)n,
			    (unsigned long long)off, error);
			return error;
		}
		p += n;
		off += n;
		len -= n;
	}
	return 0;
}

static int
rw_dev_read(void *ctx, uint64_t off, void *buf, size_t len)
{
	struct apfs_rwmount *rm = ctx;
	uint64_t t0 = mach_absolute_time();
	int error = rw_dev_io(ctx, false, 0, off, buf, len);

	rm->rm_t_dread += rw_us(t0);
	rm->rm_n_dread++;
	return error;
}

static int
rw_dev_write(void *ctx, uint64_t off, const void *buf, size_t len)
{
	struct apfs_rwmount *rm = ctx;
	uint64_t t0 = mach_absolute_time();
	int error = rw_dev_io(ctx, true, 0, off, __DECONST(void *, buf), len);

	rm->rm_t_dwrite += rw_us(t0);
	rm->rm_n_dwrite++;
	rm->rm_wrote += len;
	return error;
}

/* Round 179: a file's sealed blocks (struct apfs_dev) */
static int
rw_dev_sealed(void *ctx, bool write, uint64_t off, void *buf, size_t len)
{
	struct apfs_rwmount *rm = ctx;

	return rm->rm_vault.key ? rw_dev_io(rm, write, B2L_SEAL_FILES, off, buf, len) : EPERM;
}

static int
rw_dev_flush(void *ctx)
{
	struct apfs_rwmount *rm = ctx;
	uint64_t t0 = mach_absolute_time();
	int error = VNOP_IOCTL(rm->rm_devvp, DKIOCSYNCHRONIZE, NULL, FWRITE, vfs_context_kernel());

	rm->rm_t_flush += rw_us(t0);
	rm->rm_n_flush++;
	return error;
}

/* ---- the lock, and the transaction ---- */

/* The lock taken: where, and since when (for kern.apfs_rw's table of holders) */
static void
rw_hold_begin(struct apfs_rwmount *rm, const char *site)
{
	rm->rm_hold_site = site;
	rm->rm_hold_t0 = mach_absolute_time();
}

/* ...and about to be let go of: the time it was held, to its taker's line */
static void
rw_hold_end(struct apfs_rwmount *rm)
{
	uint64_t us = rw_us(rm->rm_hold_t0);
	int i;

	for (i = 0; i < HOLD_SITES && rm->rm_hold[i].name != NULL && rm->rm_hold[i].name != rm->rm_hold_site; i++) {
	}
	if (i < HOLD_SITES) {
		rm->rm_hold[i].name = rm->rm_hold_site;
		rm->rm_hold[i].n++;
		rm->rm_hold[i].us += us;
		if (us > rm->rm_hold[i].max) {
			rm->rm_hold[i].max = us;
		}
	}
}

static void
rw_lock_at(struct apfs_rwmount *rm, const char *site)
{
	uint64_t t0 = mach_absolute_time();

	lck_rw_lock_exclusive(&rm->rm_lock);
	rm->rm_t_lock += rw_us(t0);
	rm->rm_n_lock++;
	rw_hold_begin(rm, site);
}
#define rw_lock(rm) rw_lock_at((rm), __func__)

static void
rw_unlock(struct apfs_rwmount *rm)
{
	rw_hold_end(rm);
	lck_rw_unlock_exclusive(&rm->rm_lock);
}

/* (what only reads; several at once; none while the trees change) */
static void
rw_lock_shared(struct apfs_rwmount *rm)
{
	uint64_t t0 = mach_absolute_time();

	lck_rw_lock_shared(&rm->rm_lock);
	os_atomic_add(&rm->rm_t_slock, rw_us(t0), relaxed);
	os_atomic_inc(&rm->rm_n_slock, relaxed);
}

static void
rw_unlock_shared(struct apfs_rwmount *rm)
{
	lck_rw_unlock_shared(&rm->rm_lock);
}

static void
rw_cache_lock(void *ctx)
{
	lck_mtx_lock((lck_mtx_t *)ctx);
}

static void
rw_cache_unlock(void *ctx)
{
	lck_mtx_unlock((lck_mtx_t *)ctx);
}

/* An operation begins: the clock for the times it writes (the lock is held) */
static void
rw_begin(struct apfs_rwmount *rm)
{
	struct timespec now;

	nanotime(&now);
	rm->rm_v.now = (uint64_t)now.tv_sec * 1000000000ull + (uint64_t)now.tv_nsec;
	rm->rm_last_mtime = (uint32_t)now.tv_sec;
	rm->rm_before = rm->rm_w.changes;
}

/* The transaction has changes (the lock held): the committer told when it is the first, to count the age from it */
static void
rw_mark_dirty(struct apfs_rwmount *rm)
{
	if (!rm->rm_dirty) {
		lck_mtx_lock(&rm->rm_wake);
		rm->rm_dirty_at = mach_absolute_time();
		rm->rm_dirty = true;
		wakeup(&rm->rm_dirty);
		lck_mtx_unlock(&rm->rm_wake);
	}
}

/*
 * The committer told to commit now, whatever the age. (S10 port: under its own lock. It was told without: between the
 * committer's look at the flag and its sleep nobody heard it, and the commit waited for its age.)
 */
static void
rw_kick(struct apfs_rwmount *rm)
{
	if (!rm->rm_commit_now) {
		lck_mtx_lock(&rm->rm_wake);
		rm->rm_commit_now = true;
		wakeup(&rm->rm_dirty);
		lck_mtx_unlock(&rm->rm_wake);
	}
}

/* NODE is not as the last commit has it: fsync(2) of it needs one (the lock held, exclusive) */
static void
rw_touched(struct apfs_rwmount *rm, struct apfs_rwnode *node)
{
	node->n_xid = rm->rm_w.xid;
}

/*
 * A changing operation's end (the lock held since rw_begin): the transaction has changes, or is broken. NODE: the file it
 * changed (round 157), or NULL: one that has no node, whose node when it comes is taken for changed (rw_vget), or only the
 * time of a write.
 */
static int
rw_changed(struct apfs_rwmount *rm, struct apfs_rwnode *node, int error, const char *what)
{
	if (node != NULL) {
		rw_touched(rm, node);           /* (refused too: it may have been changed in part) */
	}
	if (error == 0) {
		rw_mark_dirty(rm);
		rm->rm_ops++;
	} else if (rm->rm_w.changes != rm->rm_before && !rm->rm_broken) {
		rm->rm_broken = true;
		rm->rm_broken_why = what;
		printf("apfs-rw: %s failed half-way (%d, %s): nothing more is written to this volume; it stays as the last "
		    "commit left it\n", what, error, rm->rm_w.why != NULL ? rm->rm_w.why : "");
	}
	if (error == 0 && (rm->rm_w.ndirty > APFS_RW_DIRTY_MAX || apfs_w_queues_full(&rm->rm_w))) {
		rw_kick(rm);
	}
	return error;
}

/* The volume opened in its container, which has just been, or has closed a transaction (the lock held) */
static int
rw_volume_open(struct apfs_rwmount *rm)
{
	const int error = apfs_wvol_open(&rm->rm_w, (uint32_t)rm->rm_volume, &rm->rm_v);

	if (error == 0) {
		rm->rm_vault.there = rm->rm_v.vault;
		rm->rm_v.seal = rm->rm_vault.seal;
		rm->rm_v.key = rm->rm_vault.key;
	}
	return error;
}

static int rw_commit(struct apfs_rwmount *rm, bool push);
static int rw_commit_for(struct apfs_rwmount *rm, bool push, const struct apfs_rwnode *node);
static void rw_push_all(struct apfs_rwmount *rm, bool every);
static int rw_late(vnode_t vp);

/* Fewer than RESERVE blocks free, with BLOCKS of new data besides (and, for those, what write(2) was promised)? */
static bool
rw_short(struct apfs_rwmount *rm, uint64_t reserve, uint64_t blocks)
{
	/* (promised data in the smallest pieces takes a leaf every sixty blocks or so) */
	const uint64_t promised = blocks != 0 ? rm->rm_promised + rm->rm_promised / 64 : 0;

	return apfs_w_space(&rm->rm_w) < reserve + blocks + promised;
}

/*
 * May an operation change the volume now, that must find RESERVE blocks free, with BLOCKS of data besides? Called with
 * the lock held exclusive, returns with it so; when the transaction must be committed first (to give back what it freed,
 * or because it has grown), the lock is let go of meanwhile -- but not by the pageout daemon, which must not wait: EAGAIN.
 */
static int
rw_may_change_with(struct apfs_rwmount *rm, uint64_t reserve, uint64_t blocks)
{
	for (int tries = 0;; tries++) {
		const bool no_room = rw_short(rm, reserve, blocks);
		const char *site = rm->rm_hold_site;
		int error;

		if (rm->rm_broken) {
			return EROFS;
		}
		if (!no_room && !apfs_w_queues_full(&rm->rm_w) && rm->rm_w.ndirty <= 2 * APFS_RW_DIRTY_MAX) {
			return 0;
		}
		/* (four: what a big delete freed comes back so many chunks a transaction) */
		if (tries == 4 || (no_room && !rm->rm_dirty && rm->rm_w.fq[APFS_SFQ_MAIN].count == 0)) {
			return no_room ? ENOSPC : 0;
		}
		rw_mark_dirty(rm);              /* (blocks freed and not back yet: a transaction for them if there is no other) */
		if (hakios_vm_privileged()) {
			rw_kick(rm);
			return EAGAIN;
		}
		rw_unlock(rm);
		error = rw_commit(rm, false);
		rw_lock_at(rm, site);
		if (error != 0) {
			return error;
		}
	}
}

static int
rw_may_change(struct apfs_rwmount *rm, uint64_t blocks)
{
	return rw_may_change_with(rm, APFS_RW_RESERVE, blocks);
}

/*
 * S10 port: inode ID's blocks past SIZE given back in steps, the transaction committed between two when it must be; the
 * last of them (few) are left to the truncation or the purge that follows. The lock held, let go of at times. NODE: its
 * node, NULL when nobody will ask for it again.
 */
static int
rw_cut(struct apfs_rwmount *rm, struct apfs_rwnode *node, uint64_t id, uint64_t size)
{
	bool more = true;
	int error = 0;

	while (more && error == 0 && (error = rw_may_change_with(rm, APFS_RW_RESERVE_FREE, 0)) == 0) {
		/* (an extent given back can move a leaf of each tree, and what is above them: near the end, few at a time) */
		const uint64_t most = MIN((apfs_w_space(&rm->rm_w) - APFS_RW_RESERVE_FREE / 2) / 4, apfs_w_queue_room(&rm->rm_w));

		rw_begin(rm);
		error = rw_changed(rm, node, apfs_fs_cut(&rm->rm_v, id, size, (uint32_t)MIN(most, (uint64_t)APFS_RW_CUT), &more),
		    "giving blocks back");
	}
	return error;
}

/* Orphan ID purged (the lock held, let go of at times) */
static int
rw_purge_id(struct apfs_rwmount *rm, uint64_t id)
{
	int error = rw_cut(rm, NULL, id, 0);

	if (error == 0 && (error = rw_may_change_with(rm, APFS_RW_RESERVE_FREE, 0)) == 0) {
		rw_begin(rm);
		if ((error = rw_changed(rm, NULL, apfs_fs_purge(&rm->rm_v, id), "purging an orphan")) == 0) {
			rm->rm_purged++;
		}
	}
	return error;
}

/*
 * The transaction committed and made live, no lock held. In two steps: under the lock (exclusive) the transaction is
 * closed and its writes gathered (apfs_w deferred), and the next one begins; then, the lock let go of, the writes go
 * out -- the flash's cache flushed, the superblock, flushed again -- so that what iOS does meanwhile waits for none of
 * it; and the lock taken again to say they are out. One commit at a time, its writes included (rm_cmtx); the blocks a
 * transaction freed are used again only after its writes are out (apfs_w's DURABLE). PUSH: every file's dirty pages
 * to the device first, for the extents committed to say what is there.
 */
static int
rw_commit(struct apfs_rwmount *rm, bool push)
{
	return rw_commit_for(rm, push, NULL);
}

/*
 * ...or what fsync(2) of NODE, a plain file whose bytes are at the device, needs of it (round 157): with RM_CMTX held every
 * transaction before the open one is out, so when the open one has nothing of NODE there is nothing to commit for it. NULL:
 * all there is.
 */
static int
rw_commit_for(struct apfs_rwmount *rm, bool push, const struct apfs_rwnode *node)
{
	struct apfs_wiolist *l;
	uint64_t t0, ns;
	int error;

	if (push) {
		rw_push_all(rm, false);
	}
	lck_mtx_lock(&rm->rm_cmtx);
	rw_lock(rm);
	if (rm->rm_broken || !rm->rm_dirty || (node != NULL && apfs_rw_spare != 0 && node->n_xid < rm->rm_w.xid)) {
		/*
		 * (for a file always: whether bytes of it are in the flash's cache only RM_WRITTEN says, and the committer, between
		 * a file's mark taken and that one set, is pushing them now. A flush with nothing before it costs nothing: B2LUFS)
		 */
		const bool flush = !rm->rm_broken && (rm->rm_written || node != NULL);

		error = rm->rm_broken ? EIO : 0;
		rm->rm_spared += !rm->rm_broken && rm->rm_dirty;
		rm->rm_written = rm->rm_written && !flush;
		rw_unlock(rm);
		/*
		 * (S10 port: nothing for a transaction, but bytes written over others since the last one was closed: fsync(2)
		 * said they were safe, and they were in the flash's cache)
		 */
		if (flush && (error = rw_dev_flush(rm)) != 0) {
			rm->rm_written = true;
		}
		lck_mtx_unlock(&rm->rm_cmtx);
		return error;
	}
	t0 = mach_absolute_time();
	rw_begin(rm);
	error = apfs_wvol_flush(&rm->rm_v);
	if (error == 0) {
		error = apfs_w_commit(&rm->rm_w);
	}
	if (error == 0) {
		rm->rm_dirty = false;
		apfs_wvol_close(&rm->rm_v);
		if ((error = rw_volume_open(rm)) != 0) {
			printf("apfs-rw: the volume does not open after a commit (%d)\n", error);
		}
	} else {
		printf("apfs-rw: the commit failed (%d, %s): nothing more is written to this volume\n", error,
		    rm->rm_w.why != NULL ? rm->rm_w.why : "");
	}
	if (error != 0) {
		rm->rm_broken = true;
		rm->rm_broken_why = "a commit";
		rw_unlock(rm);
		lck_mtx_unlock(&rm->rm_cmtx);
		return error;
	}
	l = apfs_w_take_io(&rm->rm_w);
	rm->rm_written = rm->rm_written && l == NULL;   /* (its flush is theirs too) */
	rw_unlock(rm);
	/* the writes, without the lock */
	error = l != NULL ? apfs_w_io_write(&rm->rm_dev, rm->rm_w.bs, l) : 0;
	rw_lock_at(rm, "rw_commit (after the writes)");
	apfs_w_io_done(&rm->rm_w, l, error);
	if (error == 0) {
		error = apfs_w_give_back(&rm->rm_w);    /* S10 port: what it freed can be used from now on */
	}
	if (error != 0) {
		rm->rm_broken = true;
		rm->rm_broken_why = "a commit's writes";
		printf("apfs-rw: a commit's writes failed (%d): nothing more is written to this volume; it stays as the last "
		    "commit whose writes went out\n", error);
	} else {
		apfs_w_trim(&rm->rm_w, APFS_RW_KEEP_BLOCKS);
		absolutetime_to_nanoseconds(mach_absolute_time() - t0, &ns);
		rm->rm_commits++;
		rm->rm_commit_us += ns / 1000;
		if (ns / 1000 > rm->rm_commit_us_max) {
			rm->rm_commit_us_max = ns / 1000;
		}
	}
	rw_unlock(rm);
	lck_mtx_unlock(&rm->rm_cmtx);
	return error;
}

/* BLOCKS promised to NODE's writes are so no longer: they are where they go, or there is nothing to write (the lock held) */
static void
rw_unpromise(struct apfs_rwmount *rm, struct apfs_rwnode *node, uint64_t blocks)
{
	blocks = MIN(blocks, node->n_promised);
	node->n_promised -= blocks;
	rm->rm_promised -= MIN(blocks, rm->rm_promised);
}

/*
 * Round 161: the files that may have pages to write.
 *
 * A commit, and sync(2), first want every page a program changed on the device, and asked for them of every file the kernel
 * holds: tens of thousands, nearly all of them only read, each looked through page by page, every five seconds while
 * anything is written. At rest that was launchd's sync(2): 0.8 s of a processor in 30, on both volumes.
 *
 * Pages become dirty in two ways only: write(2) and what comes through it (apfs_rw_write), and a shared mapping that may be
 * written (apfs_rw_mmap: XNU tells the protection the mapping can ever have, not the one it has, so mprotect(2) later
 * changes nothing). Such a file is put in the mount's list, and leaves it once all of it was written and it has not been
 * put there again meanwhile (n_marks); one that is mapped stays until the last mapping is gone. The page a page-out could not
 * write is dirty still, and its file never left. What the list had missed is looked for in all of them now and then
 * (APFS_RW_WALK_SECS), and before the phone goes off, and counted.
 *
 * MAPPED: 1 it is from now on, -1 no longer, 0 as it was. Under a spin lock: nothing here may wait.
 */
static void
rw_mark(struct apfs_rwmount *rm, struct apfs_rwnode *node, int mapped)
{
	lck_spin_lock(&rm->rm_mark_spin);
	node->n_marks++;
	if (mapped != 0) {
		node->n_mapped = mapped > 0;
	}
	if (!node->n_marked) {
		node->n_marked = true;
		node->n_mark_order = ++rm->rm_mark_order;       /* (at the end: the list is in this order) */
		node->n_mark_next = NULL;
		*rm->rm_marked_end = node;
		rm->rm_marked_end = &node->n_mark_next;
		rm->rm_nmarked++;
	}
	lck_spin_unlock(&rm->rm_mark_spin);
}

/* Out of the list (rm_mark_spin held) */
static void
rw_unmark(struct apfs_rwmount *rm, struct apfs_rwnode *node)
{
	struct apfs_rwnode **link = &rm->rm_marked;

	if (!node->n_marked) {
		return;
	}
	while (*link != node) {
		link = &(*link)->n_mark_next;
	}
	*link = node->n_mark_next;
	if (rm->rm_marked_end == &node->n_mark_next) {
		rm->rm_marked_end = link;
	}
	node->n_marked = false;
	rm->rm_nmarked--;
}

/* VP's dirty pages to the device; true: it has none any more, as far as is known (no lock held) */
static bool
rw_push_file(vnode_t vp)
{
	struct apfs_rwnode *node = NODE(vp);
	struct apfs_rwmount *rm = node->n_mount;
	const bool wrote = node->n_written;
	uint64_t kept = 0;
	int error;

	/* (S10 port: the swap file has no pages of its own: what is in it goes there straight from the compressor) */
	if (!vnode_isreg(vp) || ubc_getsize(vp) == 0 || vnode_isswap(vp)) {
		return true;
	}
	node->n_written = false;
	/* (S10 port: what the writes that have ended were promised has its blocks once all of it is out) */
	if (node->n_promised != 0) {
		rw_lock(rm);
		kept = node->n_promised - MIN(node->n_writing, node->n_promised);
		rw_unlock(rm);
	}
	if ((error = ubc_msync(vp, 0, ubc_getsize(vp), NULL, UBC_PUSHDIRTY | UBC_SYNC)) == 0 && kept != 0) {
		rw_lock(rm);
		rw_unpromise(rm, node, kept);
		rw_unlock(rm);
	}
	if (wrote || node->n_written) {
		rm->rm_written = true;
	}
	return error == 0 && !node->n_late;
}

static int
rw_push_cb(vnode_t vp, __unused void *arg)
{
	struct apfs_rwnode *node = NODE(vp);
	const bool listed = node->n_marked;
	const uint32_t marks = node->n_marks;

	/*
	 * (round 165: what rw_push_file has nothing to do for keeps the mark of its last write. All that boot 177 told of were
	 * databases' logs cut to nothing, and the kernel's own memory file: nothing had been missed)
	 */
	if (!vnode_isreg(vp) || ubc_getsize(vp) == 0 || vnode_isswap(vp)) {
		return VNODE_RETURNED;
	}
	(void)rw_push_file(vp);
	/* (a page went out of a file that was not in the list, nor came into it meanwhile) */
	if (apfs_rw_marks != 0 && !listed && node->n_written && node->n_marks == marks && os_atomic_inc(&node->n_mount->rm_missed, relaxed) <= 24) {
		const char *name = vnode_getname(vp);

		/* (round 163, boot 177: 99 on the data volume in half an hour. How often it had been in the list says which way to look) */
		printf("apfs-rw: %s: inode %llu (%s, %lld bytes) had pages to write and was not in the list, where it had been put %u times\n",
		    vfs_statfs(node->n_mount->rm_mp)->f_mntonname, (unsigned long long)node->n_id, name != NULL ? name : "?",
		    (long long)ubc_getsize(vp), marks);
		if (name != NULL) {
			vnode_putname(name);
		}
	}
	return VNODE_RETURNED;
}

/*
 * The files in the list; those that come into it from now on are left for the next time. A node in the list has its vnode
 * (its reclaim takes it out first), and the hold is what keeps that one's memory until its iocount is ours.
 */
static void
rw_push_marked(struct apfs_rwmount *rm)
{
	uint64_t until, done = 0;

	lck_spin_lock(&rm->rm_mark_spin);
	until = rm->rm_mark_order;
	for (;;) {
		struct apfs_rwnode *node = rm->rm_marked;
		uint32_t marks, vid;
		vnode_t vp;
		bool got;

		while (node != NULL && node->n_mark_order <= done) {
			node = node->n_mark_next;
		}
		if (node == NULL || node->n_mark_order > until) {
			break;
		}
		done = node->n_mark_order;
		marks = node->n_marks;
		vp = node->n_vp;
		vid = node->n_vid;
		vnode_hold(vp);
		lck_spin_unlock(&rm->rm_mark_spin);
		got = vnode_getwithvid(vp, vid) == 0;           /* (else on its way out: that writes its pages too) */
		(void)vnode_drop(vp);
		if (got) {
			const bool clean = rw_push_file(vp);

			lck_spin_lock(&rm->rm_mark_spin);
			if (clean && node->n_marks == marks && !node->n_mapped) {
				rw_unmark(rm, node);
			}
			lck_spin_unlock(&rm->rm_mark_spin);
			os_atomic_inc(&rm->rm_n_asked, relaxed);
			(void)vnode_put(vp);
		}
		lck_spin_lock(&rm->rm_mark_spin);
	}
	lck_spin_unlock(&rm->rm_mark_spin);
}

/* Every file's dirty pages to the device: what the extents committed next say is there, is (no lock held) */
static void
rw_push_all(struct apfs_rwmount *rm, bool every)
{
	uint64_t t0 = mach_absolute_time();

	if (apfs_rw_marks != 0) {
		rw_push_marked(rm);
		rm->rm_t_all += rw_us(t0);
		rm->rm_n_all++;
		/* (nothing was changed since the last look at all of them: there is nothing to miss) */
		if (!every && (rm->rm_ops == rm->rm_walk_ops || rw_us(rm->rm_walk_at) < APFS_RW_WALK_SECS * USEC_PER_SEC)) {
			return;
		}
		t0 = mach_absolute_time();
	}
	rm->rm_walk_at = t0;
	rm->rm_walk_ops = rm->rm_ops;
	(void)vnode_iterate(rm->rm_mp, 0, rw_push_cb, NULL);
	rm->rm_t_walk += rw_us(t0);
	rm->rm_n_walk++;
}

/*
 * Round 179: the level between soon little and enough below which iOS clears its caches while nobody uses the phone: 200 MB
 * under enough, as CacheDelete takes it where a volume cannot say; the middle of the two on a small volume.
 */
static uint32_t
rw_room_idle(const struct apfs_rwmount *rm)
{
	const uint32_t soon = rm->rm_room[2], enough = rm->rm_room[3], middle = soon + (enough - soon) / 2;

	return enough > middle + 51200 ? enough - 51200 : middle;
}

/*
 * Round 153: programs told when there is little room on the volume (iOS clears its caches then), as Apple's file systems do:
 * once for every step down, and that it is over only when there is enough again.
 */
static void
rw_say_room(struct apfs_rwmount *rm)
{
	const uint64_t left = apfs_w_space(&rm->rm_w);
	const uint32_t step[3] = { VQ_VERYLOWDISK | VQ_LOWDISK | VQ_NEARLOWDISK, VQ_LOWDISK | VQ_NEARLOWDISK, VQ_NEARLOWDISK };
	uint32_t now = left >= rm->rm_room[3] ? 0 : rm->rm_room_said;

	for (int i = 0; i < 3; i++) {
		if (left < rm->rm_room[i]) {
			now = i == 0 ? step[0] : step[i] | (rm->rm_room_said & ~(uint32_t)(VQ_VERYLOWDISK | VQ_IDLE_PURGE_NOTIFY));
			break;
		}
	}
	if (now == 0 && left < rw_room_idle(rm)) {      /* (the headers: "above nearlowdisk and below desired") */
		now = VQ_IDLE_PURGE_NOTIFY;
	}
	if (now != rm->rm_room_said) {
		rm->rm_room_said = now;
		printf("apfs-rw: volume %d: %llu blocks left (0x%x)\n", rm->rm_volume, left, now);
		vfs_event_signal(&vfs_statfs(rm->rm_mp)->f_fsid, now != 0 ? now : VQ_UPDATE | VQ_DESIRED_DISK, 0);
	}
}

/*
 * The metadata held brought back to APFS_RW_KEEP_BLOCKS where no commit does it: the system's volume has next to none, and
 * whatever was read of its 418 MB of names and places stayed, wired, until there was one. With RM_CMTX: a block whose write
 * is still on its way is not to be read again. A few at a time, who waits for the lock in between.
 */
static void
rw_trim(struct apfs_rwmount *rm)
{
	bool more = true;

	while (more) {
		lck_mtx_lock(&rm->rm_cmtx);
		rw_lock(rm);
		more = !rm->rm_broken && rm->rm_w.nblocks > APFS_RW_KEEP_BLOCKS;
		if (more) {
			const uint64_t held = rm->rm_w.nblocks;

			apfs_w_trim(&rm->rm_w, MAX(held - 1024, (uint64_t)APFS_RW_KEEP_BLOCKS));
			more = rm->rm_w.nblocks < held;
		}
		rw_unlock(rm);
		lck_mtx_unlock(&rm->rm_cmtx);
	}
}

static void
rw_committer(void *arg, __unused wait_result_t wr)
{
	struct apfs_rwmount *rm = arg;

	lck_mtx_lock(&rm->rm_wake);
	while (!rm->rm_stopping) {
		struct timespec ts = { APFS_RW_IDLE_SECS, 0 };

		if (rm->rm_dirty && !rm->rm_broken) {
			uint64_t age_ns, left_ns;

			absolutetime_to_nanoseconds(mach_absolute_time() - rm->rm_dirty_at, &age_ns);
			if (rm->rm_commit_now || age_ns >= APFS_RW_COMMIT_AGE_MS * NSEC_PER_MSEC) {
				rm->rm_commit_now = false;
				lck_mtx_unlock(&rm->rm_wake);
				(void)rw_commit(rm, true);
				rw_say_room(rm);
				lck_mtx_lock(&rm->rm_wake);
				continue;
			}
			left_ns = APFS_RW_COMMIT_AGE_MS * NSEC_PER_MSEC - age_ns;
			ts.tv_sec = (long)(left_ns / NSEC_PER_SEC);
			ts.tv_nsec = (long)(left_ns % NSEC_PER_SEC);     /* (never 0 and 0: that would be no time limit) */
		}
		(void)msleep(&rm->rm_dirty, &rm->rm_wake, PRIBIO, "apfs-rw-commit", &ts);
		if (rm->rm_w.nblocks > APFS_RW_KEEP_BLOCKS) {
			lck_mtx_unlock(&rm->rm_wake);
			rw_trim(rm);
			lck_mtx_lock(&rm->rm_wake);
		}
	}
	rm->rm_committer_on = false;
	wakeup(&rm->rm_committer_on);
	lck_mtx_unlock(&rm->rm_wake);
}

/* ---- nodes ---- */

static struct apfs_rwnode *
node_find(struct apfs_rwmount *rm, uint64_t id)
{
	struct apfs_rwnode *n = rm->rm_hash[id & (APFS_RW_HASH - 1)];

	while (n != NULL && n->n_id != id) {
		n = n->n_next;
	}
	return n;
}

static void
node_unhash(struct apfs_rwmount *rm, struct apfs_rwnode *node)
{
	struct apfs_rwnode **link = &rm->rm_hash[node->n_id & (APFS_RW_HASH - 1)];

	while (*link != NULL && *link != node) {
		link = &(*link)->n_next;
	}
	if (*link == node) {
		*link = node->n_next;
	}
}

/* NODE's run holding LBLK, from its cache: 1 and *PBLK (0: a hole), *LEFT blocks from LBLK on; 0 if not known (WRITE: or not its own) */
static int
map_find(struct apfs_rwmount *rm, struct apfs_rwnode *node, uint64_t lblk, bool write, uint64_t *pblk, uint64_t *left)
{
	int found = 0;

	lck_spin_lock(&rm->rm_map_spin);
	if (node->n_fixed != NULL) {
		uint32_t lo = 0, hi = node->n_nfixed;

		/* (the last run that begins at LBLK or before it) */
		while (hi - lo > 1) {
			const uint32_t mid = lo + (hi - lo) / 2;

			if (node->n_fixed[mid].lblk <= lblk) {
				lo = mid;
			} else {
				hi = mid;
			}
		}
		if (lblk - node->n_fixed[lo].lblk < node->n_fixed[lo].len) {
			*pblk = node->n_fixed[lo].pblk + (lblk - node->n_fixed[lo].lblk);
			*left = node->n_fixed[lo].lblk + node->n_fixed[lo].len - lblk;
			lck_spin_unlock(&rm->rm_map_spin);
			return 1;
		}
	}
	for (uint32_t i = 0; i < node->n_nmap; i++) {
		if (lblk >= node->n_map[i].lblk && lblk < node->n_map[i].lblk + node->n_map[i].len && (node->n_map[i].ours || !write)) {
			*pblk = node->n_map[i].pblk == 0 ? 0 : node->n_map[i].pblk + (lblk - node->n_map[i].lblk);
			*left = node->n_map[i].lblk + node->n_map[i].len - lblk;
			found = 1;
			break;
		}
	}
	lck_spin_unlock(&rm->rm_map_spin);
	return found;
}

static void
map_put(struct apfs_rwmount *rm, struct apfs_rwnode *node, uint64_t lblk, uint64_t pblk, uint64_t len, bool ours)
{
	lck_spin_lock(&rm->rm_map_spin);
	/* (a run that overlaps one known goes: a hole filled is a hole no longer) */
	for (uint32_t i = 0; i < node->n_nmap;) {
		if (lblk < node->n_map[i].lblk + node->n_map[i].len && node->n_map[i].lblk < lblk + len) {
			node->n_map[i] = node->n_map[--node->n_nmap];
		} else {
			i++;
		}
	}
	if (node->n_nmap < N_MAPS) {
		node->n_map[node->n_nmap++] = (typeof(node->n_map[0])){ lblk, pblk, len, ours };
	} else {
		node->n_map[node->n_map_next++ % N_MAPS] = (typeof(node->n_map[0])){ lblk, pblk, len, ours };
	}
	lck_spin_unlock(&rm->rm_map_spin);
}

/* RUNS (COUNT of them, given away; NULL: none) are all of NODE's from now on */
static void
map_fix(struct apfs_rwmount *rm, struct apfs_rwnode *node, struct apfs_rwrun *runs, uint32_t count)
{
	struct apfs_rwrun *old;

	lck_spin_lock(&rm->rm_map_spin);
	old = node->n_fixed;
	node->n_fixed = runs;
	node->n_nfixed = count;
	lck_spin_unlock(&rm->rm_map_spin);
	if (old != NULL) {
		kfree_data_addr(old);
	}
}

static void
map_drop(struct apfs_rwmount *rm, struct apfs_rwnode *node)
{
	lck_spin_lock(&rm->rm_map_spin);
	node->n_nmap = 0;
	lck_spin_unlock(&rm->rm_map_spin);
	if (node->n_fixed != NULL) {
		map_fix(rm, node, NULL, 0);
	}
}

static enum vtype
vtype_of(uint16_t mode)
{
	return IFTOVT((mode_t)mode);
}

/* ---- files kept compressed (S10 port, round 153) ---- */

/*
 * iOS writes the files of what it downloads (Siri's voices, its models) compressed: a head in com.apple.decmpfs, the
 * pieces after it or in the resource fork, and then UF_COMPRESSED with chflags(2). The flag was dropped here and the call
 * said to be done: the file was read as empty, and every such download thrown away and begun again. What a compressed
 * file is to a program is as decmpfs has it on HFS+: its length and bytes are the unpacked ones, the two attributes are
 * hidden from who does not ask for them (XATTR_SHOWCOMPRESSION), and whoever changes it changes a plain file, which it
 * is made first (rw_unpack).
 *
 * The page cache holds the unpacked bytes. VNOP_BLOCKMAP says of such a file that byte N is at a place of its own kind
 * (RW_PACKED_BLK), and VNOP_STRATEGY unpacks what is asked for there: reading, reading ahead and paging in are the
 * cluster layer's, as for any file.
 */
struct rw_packed {
	uint64_t  size;                 /* unpacked */
	uint64_t  count;                /* the resource fork's pieces; 0: all of it is in the attribute, */
	uint32_t  length;               /* which is so long */
	uint32_t  kind;
	uint32_t *at;                   /* where each piece begins, and its length */
};
#define RW_PACKED_BLK   (1ll << 60)
#define RW_SEALED_BLK   (1ll << 59)     /* round 179: what VNOP_BLOCKMAP says of a block that is sealed (docs/vault.md) */
#define RW_PACKED_MOST  (1ull << 20)    /* a file whole in the attribute is no longer than this */

static void
packed_free(struct rw_packed *pk)
{
	if (pk != NULL) {
		if (pk->at != NULL) {
			kfree_data(pk->at, (size_t)pk->count * 8);
		}
		kfree_type(struct rw_packed, pk);
	}
}

/* How inode ID is kept, from its attributes (the lock held, shared is enough): ENOATTR when nothing says that */
static int
packed_get(struct apfs_rwmount *rm, uint64_t id, struct rw_packed **out)
{
	struct apfs_decmpfs_disk_header h;
	struct rw_packed *pk;
	uint64_t got, length;
	int error = apfs_fs_xattr_read(&rm->rm_v, id, APFS_DECMPFS_XATTR_NAME, 0, &h, sizeof(h), &got, &length);

	if (error != 0) {
		return error;
	}
	if (got != sizeof(h) || h.compression_magic != APFS_DECMPFS_MAGIC) {
		return EINVAL;
	}
	if (!apfs_unpack_knows(h.compression_type) || h.uncompressed_size > APFS_FS_SIZE_MAX || length > APFS_RW_MAX_XATTR) {
		return ENOTSUP;
	}
	pk = kalloc_type(struct rw_packed, Z_WAITOK | Z_ZERO | Z_NOFAIL);
	pk->kind = h.compression_type;
	pk->size = h.uncompressed_size;
	pk->length = (uint32_t)length;
	if ((pk->kind & 1) != 0) {
		if (pk->size > RW_PACKED_MOST || (pk->size != 0 && length <= sizeof(h))) {
			error = EINVAL;
		}
	} else if (pk->size != 0) {
		const uint64_t count = (pk->size + APFS_PIECE - 1) / APFS_PIECE;
		size_t room;
		uint8_t *head = NULL;

		/* (where a piece is, is said in 32 bits; and it takes a byte at the least) */
		if (count > UINT32_MAX / 8) {
			packed_free(pk);
			return EINVAL;
		}
		room = apfs_unpack_table(count);
		pk->count = count;
		if ((pk->at = kalloc_data((size_t)count * 8, Z_WAITOK)) == NULL || (head = kalloc_data(room, Z_WAITOK)) == NULL) {
			error = ENOMEM;
		} else if ((error = apfs_fs_xattr_read(&rm->rm_v, id, APFS_RSRC_FORK_XATTR_NAME, 0, head, room, &got, &length)) == 0) {
			error = apfs_unpack_places(pk->kind, head, (size_t)got, length, count, pk->at);
		}
		if (head != NULL) {
			kfree_data(head, room);
		}
	}
	if (error != 0) {
		packed_free(pk);
		return error == ENOATTR ? EINVAL : error;       /* (the head is there: what it speaks of is not) */
	}
	*out = pk;
	return 0;
}

/* LEN bytes at AT of NODE, unpacked, into DST; past the end, zeroes. No lock held. */
static int
rw_unpacked(struct apfs_rwmount *rm, struct apfs_rwnode *node, uint64_t at, uint8_t *dst, size_t len)
{
	const uint64_t t0 = mach_absolute_time();
	int error = 0;

	while (len != 0 && error == 0) {
		uint8_t *src = NULL, *piece = NULL;
		size_t n = 0, gives = 0, in, take;
		uint64_t whole, got = 0, size;
		struct rw_packed *pk;
		uint32_t kind;

		rw_lock_shared(rm);
		if ((pk = node->n_packed) == NULL) {
			/* (made a plain file meanwhile: the same bytes, now its own) */
			error = node->n_gone ? ENOENT : apfs_fs_read(&rm->rm_v, node->n_id, at, dst, len, &got);
			rw_unlock_shared(rm);
			break;
		}
		kind = pk->kind;
		if (at >= pk->size) {
			rw_unlock_shared(rm);
			bzero(dst, len);
			break;
		}
		whole = (kind & 1) != 0 ? pk->size : APFS_PIECE;
		in = (size_t)(at % whole);
		gives = (size_t)MIN(whole, pk->size - (at - in));
		n = (kind & 1) != 0 ? pk->length - sizeof(struct apfs_decmpfs_disk_header) : pk->at[2 * (at / whole) + 1];
		if ((src = kalloc_data(n, Z_WAITOK)) == NULL) {
			error = ENOMEM;
		} else {
			error = (kind & 1) != 0 ? apfs_fs_xattr_read(&rm->rm_v, node->n_id, APFS_DECMPFS_XATTR_NAME,
			    sizeof(struct apfs_decmpfs_disk_header), src, n, &got, &size) :
			    apfs_fs_xattr_read(&rm->rm_v, node->n_id, APFS_RSRC_FORK_XATTR_NAME, pk->at[2 * (at / whole)], src, n, &got, &size);
			if (error == 0 && got != n) {
				error = EIO;
			}
		}
		rw_unlock_shared(rm);
		take = MIN(len, gives - in);
		if (error == 0 && take != gives && (piece = kalloc_data(gives, Z_WAITOK)) == NULL) {
			error = ENOMEM;
		}
		if (error == 0) {
			error = apfs_unpack(kind, src, n, piece != NULL ? piece : dst, gives);
			if (error == EIO && os_atomic_inc(&rm->rm_n_bad_pieces, relaxed) <= 8) {
				printf("apfs-rw: inode %llu: a piece of kind %u at %llu does not unpack\n", (unsigned long long)node->n_id,
				    kind, (unsigned long long)(at - in));
			}
		}
		if (error == 0 && piece != NULL) {
			memcpy(dst, piece + in, take);
		}
		if (piece != NULL) {
			kfree_data(piece, gives);
		}
		if (src != NULL) {
			kfree_data(src, n);
		}
		at += take;
		dst += take;
		len -= take;
		os_atomic_inc(&rm->rm_n_unpack, relaxed);
	}
	os_atomic_add(&rm->rm_t_unpack, rw_us(t0), relaxed);
	return error;
}

/*
 * NODE, kept compressed, made a plain file again: its bytes its own, or (not KEEP: it is about to be cut to nothing)
 * none. The bytes are written first and the flag goes last, with the attributes: whatever stops this before, the file
 * is as it was. n_size held, exclusive; the mount's lock not.
 */
static int
rw_unpack(struct apfs_rwnode *node, bool keep)
{
	struct apfs_rwmount *rm = node->n_mount;
	struct rw_packed *old = NULL;
	struct apfs_fs_inode st;
	struct apfs_fs_attr a;
	uint8_t *piece = NULL;
	uint64_t size;
	int error = 0;

	rw_lock_shared(rm);
	size = node->n_packed != NULL ? node->n_packed->size : 0;
	error = node->n_packed == NULL ? 0 : node->n_gone ? ENOENT : apfs_fs_stat(&rm->rm_v, node->n_id, &st);
	rw_unlock_shared(rm);
	if (node->n_packed == NULL || error != 0) {
		return error;
	}
	if (keep && size != 0 && (piece = kalloc_data(APFS_PIECE, Z_WAITOK)) == NULL) {
		return ENOMEM;
	}
	for (uint64_t at = 0; keep && at < size && error == 0; at += APFS_PIECE) {
		const size_t n = (size_t)MIN((uint64_t)APFS_PIECE, size - at);

		if ((error = rw_unpacked(rm, node, at, piece, n)) != 0) {
			break;
		}
		rw_lock(rm);
		if ((error = rw_may_change(rm, APFS_PIECE / 4096)) == 0) {
			rw_begin(rm);
			error = rw_changed(rm, node, apfs_fs_write(&rm->rm_v, node->n_id, at, piece, n), "unpacking a file");
		}
		rw_unlock(rm);
	}
	if (piece != NULL) {
		kfree_data(piece, APFS_PIECE);
	}
	rw_lock(rm);
	if (error != 0) {
		/* (what was written is nobody's: the file is still the compressed one) */
		if (rw_cut(rm, node, node->n_id, 0) == 0 && rw_may_change_with(rm, APFS_RW_RESERVE_FREE, 0) == 0) {
			rw_begin(rm);
			(void)rw_changed(rm, node, apfs_fs_truncate(&rm->rm_v, node->n_id, 0), "unpacking a file");
		}
	} else if ((error = rw_may_change_with(rm, APFS_RW_RESERVE_FREE, 0)) == 0) {
		bzero(&a, sizeof(a));
		a.bsd_flags = st.bsd_flags & ~(uint32_t)UF_COMPRESSED;
		a.mtime = st.mtime;
		rw_begin(rm);
		error = rw_changed(rm, node, apfs_fs_setattr(&rm->rm_v, node->n_id, APFS_SET_FLAGS | APFS_SET_PACKED | APFS_SET_MTIME, &a),
		    "unpacking a file");
		if (error == 0) {
			static const char *const names[] = { APFS_DECMPFS_XATTR_NAME, APFS_RSRC_FORK_XATTR_NAME };

			old = node->n_packed;
			node->n_packed = NULL;
			for (uint32_t i = 0; i < 2 && !rm->rm_broken; i++) {
				rw_begin(rm);
				(void)rw_changed(rm, node, apfs_fs_removexattr(&rm->rm_v, node->n_id, names[i]), "unpacking a file");
			}
		}
	}
	map_drop(rm, node);
	rw_unlock(rm);
	packed_free(old);
	return error;
}

/*
 * UF_COMPRESSED asked for: VP is what its attributes say from now on, and what it held goes. Without the attribute the
 * flag is not taken and nobody is told, as decmpfs has it; one this driver cannot unpack is refused. n_size held, exclusive.
 */
static int
rw_pack(vnode_t vp)
{
	struct apfs_rwnode *node = NODE(vp);
	struct apfs_rwmount *rm = node->n_mount;
	struct rw_packed *pk = NULL;
	struct apfs_fs_inode st;
	struct apfs_fs_attr a;
	int error;

	rw_lock(rm);
	if ((error = rw_may_change_with(rm, APFS_RW_RESERVE_FREE, 0)) != 0 ||
	    (error = node->n_gone ? ENOENT : apfs_fs_stat(&rm->rm_v, node->n_id, &st)) != 0 ||
	    (error = packed_get(rm, node->n_id, &pk)) != 0) {
		rw_unlock(rm);
		return error == ENOATTR ? 0 : error;
	}
	bzero(&a, sizeof(a));
	a.bsd_flags = st.bsd_flags | UF_COMPRESSED;
	a.packed = true;
	a.unpacked = pk->size;
	rw_begin(rm);
	error = rw_changed(rm, node, apfs_fs_setattr(&rm->rm_v, node->n_id, APFS_SET_FLAGS | APFS_SET_PACKED, &a), "compressing a file");
	rw_unlock(rm);
	if (error != 0) {
		packed_free(pk);
		return error;
	}
	/* (its pages, if it had any, are of the bytes that go) */
	(void)ubc_setsize(vp, 0);
	rw_lock(rm);
	if (rw_cut(rm, node, node->n_id, 0) == 0 && rw_may_change_with(rm, APFS_RW_RESERVE_FREE, 0) == 0) {
		rw_begin(rm);
		(void)rw_changed(rm, node, apfs_fs_truncate(&rm->rm_v, node->n_id, 0), "compressing a file");
	}
	rw_unpromise(rm, node, node->n_promised);
	map_drop(rm, node);
	node->n_packed = pk;
	rw_unlock(rm);
	(void)ubc_setsize(vp, (off_t)a.unpacked);
	return 0;
}

/* A plain file of VP before somebody changes it (no lock held) */
static int
rw_plain(vnode_t vp)
{
	struct apfs_rwnode *node = NODE(vp);
	int error;

	if (node->n_shut && (error = rw_late(vp)) != 0) {
		return error;
	}
	if (node->n_packed == NULL) {
		return 0;
	}
	lck_rw_lock_exclusive(&node->n_size);
	error = rw_unpack(node, true);
	lck_rw_unlock_exclusive(&node->n_size);
	return error;
}

/* Is NAME one of the two attributes a compressed file is kept in, and not to be seen? */
static bool
packed_hides(struct apfs_rwnode *node, const char *name, int options)
{
	return (node->n_packed != NULL || node->n_shut) && !(options & XATTR_SHOWCOMPRESSION) &&
	       (strcmp(name, APFS_DECMPFS_XATTR_NAME) == 0 || strcmp(name, APFS_RSRC_FORK_XATTR_NAME) == 0);
}

static void
node_free(struct apfs_rwnode *node)
{
	packed_free(node->n_packed);
	lck_rw_destroy(&node->n_size, &apfs_rw_grp);
	if (node->n_fixed != NULL) {
		kfree_data_addr(node->n_fixed);
	}
	kfree_type(struct apfs_rwnode, node);
}

/*
 * The vnode of inode ID: the one it has, or a new one (ENOENT: no such inode). No lock held: the node table has its
 * own (rm_nlock), and the inode is looked at under the lock, shared.
 */
static int
rw_vget(struct apfs_rwmount *rm, uint64_t id, vnode_t dvp, struct componentname *cnp, vnode_t *vpp)
{
	struct vnode_fsparam param;
	struct apfs_fs_inode st;
	struct apfs_rwnode *node, *fresh = NULL;
	uint32_t clones;
	vnode_t vp;
	int error;

	for (;;) {
		lck_mtx_lock(&rm->rm_nlock);
		node = node_find(rm, id);
		if (node != NULL && (node->n_state & N_CREATING)) {
			node->n_state |= N_WANTED;
			msleep(node, &rm->rm_nlock, PINOD | PDROP, "apfs-rw-vget", NULL);
			continue;
		}
		if (node != NULL && node->n_vp != NULLVP) {
			uint32_t vid = node->n_vid;

			vp = node->n_vp;
			lck_mtx_unlock(&rm->rm_nlock);
			if (vnode_getwithvid(vp, vid) == 0) {
				if (fresh != NULL) {
					node_free(fresh);
				}
				*vpp = vp;
				return 0;
			}
			tsleep(rm, PINOD, "apfs-rw-reclaim", 1);        /* (on its way out: a moment) */
			continue;
		}
		lck_mtx_unlock(&rm->rm_nlock);
		/* a vnode to make: what the inode is (and the node, allocated with no lock held) */
		rw_lock_shared(rm);
		clones = rm->rm_clones;
		error = apfs_fs_stat(&rm->rm_v, id, &st);
		rw_unlock_shared(rm);
		if (error != 0) {
			if (fresh != NULL) {
				node_free(fresh);
			}
			return error;
		}
		if (fresh == NULL) {
			fresh = kalloc_type(struct apfs_rwnode, Z_WAITOK | Z_ZERO | Z_NOFAIL);
			lck_rw_init(&fresh->n_size, &apfs_rw_grp, LCK_ATTR_NULL);
		}
		lck_mtx_lock(&rm->rm_nlock);
		if (node_find(rm, id) != NULL) {
			lck_mtx_unlock(&rm->rm_nlock);  /* (another thread got there first) */
			continue;
		}
		node = fresh;
		fresh = NULL;
		node->n_mount = rm;
		node->n_id = id;
		node->n_type = vtype_of(st.mode);
		node->n_xid = rm->rm_w.xid;     /* (what the open transaction did to it before nobody knows any more) */
		node->n_state = N_CREATING;
		node->n_cloned = (st.internal_flags & APFS_INODE_WAS_EVER_CLONED) != 0 || rm->rm_clones != clones;
		node->n_next = rm->rm_hash[id & (APFS_RW_HASH - 1)];
		rm->rm_hash[id & (APFS_RW_HASH - 1)] = node;
		lck_mtx_unlock(&rm->rm_nlock);
		break;
	}

	if (node->n_type == VREG && (st.bsd_flags & UF_COMPRESSED)) {
		rw_lock_shared(rm);
		error = packed_get(rm, id, &node->n_packed);
		rw_unlock_shared(rm);
		if (error == 0) {
			st.size = node->n_packed->size;
		} else if (error == EPERM) {
			node->n_shut = true;            /* (round 179: looked at again when it is opened, rw_late) */
			error = 0;
		} else if (os_atomic_inc(&rm->rm_n_bad_pieces, relaxed) <= 8) {
			printf("apfs-rw: inode %llu says it is compressed, and how cannot be read (%d)\n", (unsigned long long)id, error);
		}
	}
	bzero(&param, sizeof(param));
	param.vnfs_mp = rm->rm_mp;
	param.vnfs_vtype = node->n_type;
	param.vnfs_str = "apfs";
	param.vnfs_dvp = dvp;
	param.vnfs_fsnode = node;
	param.vnfs_vops = apfs_rw_vnodeop_p;
	param.vnfs_markroot = (id == APFS_ROOT_DIR_INO_NUM);
	param.vnfs_filesize = node->n_type == VREG ? (off_t)st.size : 0;
	param.vnfs_cnp = cnp;
	param.vnfs_flags = VNFS_NOCACHE | VNFS_CANTCACHE;
	{
		uint64_t t0 = mach_absolute_time();

		error = vnode_create(VNCREATE_FLAVOR, VCREATESIZE, &param, &vp);
		rm->rm_t_vcreate += rw_us(t0);
		rm->rm_n_vcreate++;
	}

	lck_mtx_lock(&rm->rm_nlock);
	if (!error) {
		node->n_vp = vp;
		node->n_vid = vnode_vid(vp);
	}
	if (node->n_state & N_WANTED) {
		wakeup(node);
	}
	node->n_state &= ~(uint32_t)(N_CREATING | N_WANTED);
	if (error) {
		node_unhash(rm, node);
	}
	lck_mtx_unlock(&rm->rm_nlock);
	if (error) {
		node_free(node);
	} else {
		*vpp = vp;
	}
	return error;
}

/* ---- name lookup ---- */

static int
apfs_rw_lookup(struct vnop_lookup_args *ap)
{
	vnode_t dvp = ap->a_dvp;
	struct componentname *cnp = ap->a_cnp;
	struct apfs_rwnode *dir = NODE(dvp);
	struct apfs_rwmount *rm = dir->n_mount;
	uint64_t id;
	uint8_t dtype;
	int error;

	*ap->a_vpp = NULLVP;
	if (dir->n_type != VDIR) {
		return ENOTDIR;
	}
	if (cnp->cn_namelen == 1 && cnp->cn_nameptr[0] == '.') {
		error = vnode_get(dvp);
		if (!error) {
			*ap->a_vpp = dvp;
		}
		return error;
	}
	if (cnp->cn_flags & ISDOTDOT) {
		struct apfs_fs_inode st;

		rw_lock_shared(rm);
		error = dir->n_gone ? ENOENT : apfs_fs_stat(&rm->rm_v, dir->n_id, &st);
		rw_unlock_shared(rm);
		if (error) {
			return error;
		}
		id = dir->n_id == APFS_ROOT_DIR_INO_NUM ? APFS_ROOT_DIR_INO_NUM : st.parent;
		return rw_vget(rm, id, NULLVP, NULL, ap->a_vpp);
	}
	rw_lock_shared(rm);
	error = dir->n_gone ? ENOENT : apfs_fs_lookup(&rm->rm_v, dir->n_id, cnp->cn_nameptr, (size_t)cnp->cn_namelen,
	    &id, &dtype);
	rw_unlock_shared(rm);
	if (error == ENOENT) {
		if (!dir->n_gone && (cnp->cn_flags & ISLASTCN) && (cnp->cn_nameiop == CREATE || cnp->cn_nameiop == RENAME)) {
			return EJUSTRETURN;
		}
		return ENOENT;
	}
	if (error) {
		return error;
	}
	return rw_vget(rm, id, dvp, cnp, ap->a_vpp);
}

/* ---- making ---- */

/*
 * The class of an inode that has none of its own (0): None, as HFS here has always said, because nothing on this volume is
 * encrypted. S10 port, round 145: files that asked for no class were made C, and read as C, for spotlightknowledged. In
 * boots 151 and 152, the first with the data here, PosterBoard then never had a store: its folder and its database must
 * be None, copyfile() leaves the class out where the mount has no MNT_CPROTECT, and the copy it had just made was C. The
 * store it had was thrown away for the same reason, and the wallpapers and the clock's style with it.
 * spotlightknowledged asks for C when it makes its folder, and what is made in a folder has the folder's class.
 */
#define APFS_RW_NO_CLASS        PROTECTION_CLASS_D

/* What VAP asks of a new inode, into A and the mask (the parent's class, which can be none, when it asks for none) */
static uint32_t
rw_attr_from(struct vnode_attr *vap, enum vtype type, uint32_t dir_pclass, struct apfs_fs_attr *a)
{
	uint32_t mask = APFS_SET_PCLASS;

	bzero(a, sizeof(*a));
	a->mode = (uint16_t)(VTTOIF(type) | (type == VDIR || type == VLNK ? 0755 : 0644));
	a->pclass = dir_pclass;
	if (vap == NULL) {
		return mask;
	}
	if (VATTR_IS_ACTIVE(vap, va_mode)) {
		a->mode = (uint16_t)(VTTOIF(type) | (vap->va_mode & ALLPERMS));
		VATTR_SET_SUPPORTED(vap, va_mode);
	}
	if (VATTR_IS_ACTIVE(vap, va_uid)) {
		a->owner = vap->va_uid;
		mask |= APFS_SET_OWNER;
		VATTR_SET_SUPPORTED(vap, va_uid);
	}
	if (VATTR_IS_ACTIVE(vap, va_gid)) {
		a->group = vap->va_gid;
		mask |= APFS_SET_GROUP;
		VATTR_SET_SUPPORTED(vap, va_gid);
	}
	if (VATTR_IS_ACTIVE(vap, va_flags)) {
		a->bsd_flags = vap->va_flags & ~(uint32_t)UF_COMPRESSED;
		mask |= APFS_SET_FLAGS;
		VATTR_SET_SUPPORTED(vap, va_flags);
	}
	if (VATTR_IS_ACTIVE(vap, va_create_time)) {
		a->btime = (uint64_t)vap->va_create_time.tv_sec * 1000000000ull + (uint64_t)vap->va_create_time.tv_nsec;
		mask |= APFS_SET_BTIME;
		VATTR_SET_SUPPORTED(vap, va_create_time);
	}
	if (VATTR_IS_ACTIVE(vap, va_modify_time)) {
		a->mtime = (uint64_t)vap->va_modify_time.tv_sec * 1000000000ull + (uint64_t)vap->va_modify_time.tv_nsec;
		mask |= APFS_SET_MTIME;
		VATTR_SET_SUPPORTED(vap, va_modify_time);
	}
	if (VATTR_IS_ACTIVE(vap, va_access_time)) {
		a->atime = (uint64_t)vap->va_access_time.tv_sec * 1000000000ull + (uint64_t)vap->va_access_time.tv_nsec;
		mask |= APFS_SET_ATIME;
		VATTR_SET_SUPPORTED(vap, va_access_time);
	}
	if (VATTR_IS_ACTIVE(vap, va_change_time)) {
		a->ctime = (uint64_t)vap->va_change_time.tv_sec * 1000000000ull + (uint64_t)vap->va_change_time.tv_nsec;
		mask |= APFS_SET_CTIME;
		VATTR_SET_SUPPORTED(vap, va_change_time);
	}
	if (VATTR_IS_ACTIVE(vap, va_dataprotect_class)) {
		if (vap->va_dataprotect_class != 0) {
			a->pclass = vap->va_dataprotect_class;
		}
		VATTR_SET_SUPPORTED(vap, va_dataprotect_class);
	}
	VATTR_SET_SUPPORTED(vap, va_type);
	return mask;
}

static uint32_t
rw_new_docid(struct apfs_rwmount *rm)
{
	struct apfs_superblock *vsb = VSBW(rm);

	if (vsb->apfs_next_doc_id < 3) {
		vsb->apfs_next_doc_id = 3;
	}
	return vsb->apfs_next_doc_id++;
}

/*
 * Round 179 (docs/vault.md): a file of a class that is protected, opened, made, cut or cloned: EPERM between the phone's start and the
 * code, as on an iPhone, when such files are sealed. And while a code is awaited, sealed or not, who asks for one is noted: what
 * would be refused is known before anything is sealed. Programs by name, in memory, until the code is entered and after.
 */
bool apfs_rw_early;
static LCK_MTX_DECLARE(apfs_rw_early_lock, &apfs_rw_grp);
static struct {
	char     who[20];
	uint32_t pclass, count;
} apfs_rw_early_who[24];
static uint32_t apfs_rw_early_more;     /* (those there was no room for) */

static int
rw_class_now(struct apfs_rwmount *rm, uint32_t pclass)
{
	if (apfs_rw_early) {
		char who[sizeof(apfs_rw_early_who[0].who)] = "";
		unsigned i = 0;

		proc_selfname(who, (int)sizeof(who));
		lck_mtx_lock(&apfs_rw_early_lock);
		while (i < 24 && apfs_rw_early_who[i].count != 0 &&
		    (apfs_rw_early_who[i].pclass != pclass || strcmp(apfs_rw_early_who[i].who, who) != 0)) {
			i++;
		}
		if (i == 24) {
			apfs_rw_early_more++;
		} else {
			strlcpy(apfs_rw_early_who[i].who, who, sizeof(who));
			apfs_rw_early_who[i].pclass = pclass;
			apfs_rw_early_who[i].count++;
		}
		lck_mtx_unlock(&apfs_rw_early_lock);
	}
	return rm->rm_vault.there && !rm->rm_vault.key ? EPERM : 0;
}

/* The same for a file there is (no lock held) */
static int
rw_shut(struct apfs_rwnode *node)
{
	struct apfs_rwmount *rm = node->n_mount;
	struct apfs_fs_inode st;
	bool protects;

	if (node->n_type != VREG || !(apfs_rw_early || (rm->rm_vault.there && !rm->rm_vault.key))) {
		return 0;
	}
	rw_lock_shared(rm);
	protects = apfs_fs_stat(&rm->rm_v, node->n_id, &st) == 0 && apfs_fs_protects(st.pclass, st.name);
	rw_unlock_shared(rm);
	return protects ? rw_class_now(rm, st.pclass) : 0;
}

/* A compressed file met before the code was entered: how it is kept, now that it can be read (no lock held) */
static int
rw_late(vnode_t vp)
{
	struct apfs_rwnode *node = NODE(vp);
	struct apfs_rwmount *rm = node->n_mount;
	struct rw_packed *pk = NULL;
	int error = 0;

	if (!node->n_shut) {
		return 0;
	}
	if (!rm->rm_vault.key) {
		return EPERM;
	}
	lck_rw_lock_exclusive(&node->n_size);
	if (node->n_shut) {
		rw_lock_shared(rm);
		error = packed_get(rm, node->n_id, &pk);
		rw_unlock_shared(rm);
		if (error == 0) {
			node->n_packed = pk;
			node->n_shut = false;
			(void)ubc_setsize(vp, (off_t)pk->size);
		}
	}
	lck_rw_unlock_exclusive(&node->n_size);
	return error;
}

static int
rw_make(vnode_t dvp, vnode_t *vpp, struct componentname *cnp, struct vnode_attr *vap, enum vtype type, const char *target)
{
	struct apfs_rwnode *dir = NODE(dvp);
	struct apfs_rwmount *rm = dir->n_mount;
	struct apfs_fs_inode pst;
	struct apfs_fs_attr a;
	uint32_t mask;
	uint64_t id = 0;
	int error;

	if (cnp->cn_namelen > 255) {
		return ENAMETOOLONG;
	}
	rw_lock(rm);
	if ((error = rw_may_change(rm, 0)) != 0 || (error = (dir->n_gone ? ENOENT : 0)) != 0 ||
	    (error = apfs_fs_stat(&rm->rm_v, dir->n_id, &pst)) != 0) {
		rw_unlock(rm);
		return error;
	}
	rw_begin(rm);
	mask = rw_attr_from(vap, type, pst.pclass, &a);
	if (type == VREG && apfs_fs_protects(a.pclass, cnp->cn_nameptr) && (error = rw_class_now(rm, a.pclass)) != 0) {
		rw_unlock(rm);
		return error;
	}
	if ((mask & APFS_SET_FLAGS) && (a.bsd_flags & UF_TRACKED)) {
		a.docid = rw_new_docid(rm);
		mask |= APFS_SET_DOCID;
	}
	{
		uint64_t t0 = mach_absolute_time();

		error = apfs_fs_make(&rm->rm_v, dir->n_id, cnp->cn_nameptr, (size_t)cnp->cn_namelen, mask, &a, target, 0, &id);
		rm->rm_t_make += rw_us(t0);
		rm->rm_n_make++;
	}
	error = rw_changed(rm, NULL, error, "making a file");
	rw_unlock(rm);
	if (error) {
		return error;
	}
	return rw_vget(rm, id, dvp, cnp, vpp);
}

static int
apfs_rw_create(struct vnop_create_args *ap)
{
	return rw_make(ap->a_dvp, ap->a_vpp, ap->a_cnp, ap->a_vap, VREG, NULL);
}

static int
apfs_rw_mkdir(struct vnop_mkdir_args *ap)
{
	return rw_make(ap->a_dvp, ap->a_vpp, ap->a_cnp, ap->a_vap, VDIR, NULL);
}

static int
apfs_rw_symlink(struct vnop_symlink_args *ap)
{
	if (strlen(ap->a_target) >= MAXPATHLEN) {
		return ENAMETOOLONG;
	}
	return rw_make(ap->a_dvp, ap->a_vpp, ap->a_cnp, ap->a_vap, VLNK, ap->a_target);
}

/* Only a socket's name (bind): devices live in devfs, and a FIFO would want fifofs's operations */
static int
apfs_rw_mknod(struct vnop_mknod_args *ap)
{
	if (ap->a_vap->va_type != VSOCK) {
		return ENOTSUP;
	}
	return rw_make(ap->a_dvp, ap->a_vpp, ap->a_cnp, ap->a_vap, ap->a_vap->va_type, NULL);
}

/* ---- removing, linking, renaming ---- */

/*
 * S10 port: does the name CNP in DIR still say NODE (NULL: nothing)? MOVED if not. The lookup that found it was made
 * before the lock: a save by renaming may have put another file there since -- the one whose name is taken is then not
 * the one the caller holds, and it is the caller's that would be thrown away when it is closed.
 */
static int
rw_still(struct apfs_rwmount *rm, struct apfs_rwnode *dir, struct componentname *cnp, struct apfs_rwnode *node, int moved)
{
	uint64_t id = 0;
	uint8_t dtype;
	const int error = apfs_fs_lookup(&rm->rm_v, dir->n_id, cnp->cn_nameptr, (size_t)cnp->cn_namelen, &id, &dtype);

	if (error != 0 && error != ENOENT) {
		return error;
	}
	return (node != NULL ? error == 0 && id == node->n_id : error == ENOENT) ? 0 : moved;
}

static int rw_remove_directory(struct apfs_rwnode *dir, struct apfs_rwnode *node, struct componentname *cnp);

static int
apfs_rw_remove(struct vnop_remove_args *ap)
{
	struct apfs_rwnode *dir = NODE(ap->a_dvp), *node = NODE(ap->a_vp);
	struct apfs_rwmount *rm = dir->n_mount;
	bool orphaned = false;
	int error;

	/*
	 * unlinkat(AT_REMOVEDIR | AT_SYSTEM_DISCARDED) comes here and not to VNOP_RMDIR(), which has no flags (rmdirat_internal()): how
	 * iOS throws away directories that nobody needs any more. Refused, those of /private/var/dirs_cleaner stayed for ever, and
	 * deleted_helper went through them every day (boot 163: 3811 refusals in ten seconds).
	 */
	if (node->n_type == VDIR) {
		return (ap->a_flags & VNODE_REMOVE_SYSTEM_DISCARDED) != 0 ? rw_remove_directory(dir, node, ap->a_cnp) : EPERM;
	}
	if ((ap->a_flags & VNODE_REMOVE_NODELETEBUSY) && vnode_isinuse(ap->a_vp, 0)) {
		return EBUSY;
	}
	rw_lock(rm);
	if ((error = rw_may_change_with(rm, APFS_RW_RESERVE_FREE, 0)) == 0 &&
	    (error = rw_still(rm, dir, ap->a_cnp, node, ENOENT)) == 0) {
		rw_begin(rm);
		/* (the last name of a file: an orphan while its vnode lives -- see apfs_rw_inactive) */
		uint64_t t0 = mach_absolute_time();

		error = apfs_fs_remove(&rm->rm_v, dir->n_id, ap->a_cnp->cn_nameptr, (size_t)ap->a_cnp->cn_namelen, true,
		    &orphaned);
		rm->rm_t_remove += rw_us(t0);
		rm->rm_n_remove++;
		error = rw_changed(rm, node, error, "removing a name");
		if (error == 0 && orphaned) {
			node->n_orphan = true;
		}
	}
	rw_unlock(rm);
	return error;
}

static int
rw_remove_directory(struct apfs_rwnode *dir, struct apfs_rwnode *node, struct componentname *cnp)
{
	struct apfs_rwmount *rm = dir->n_mount;
	bool orphaned = false;
	int error;

	rw_lock(rm);
	if ((error = rw_may_change_with(rm, APFS_RW_RESERVE_FREE, 0)) == 0 && (error = rw_still(rm, dir, cnp, node, ENOENT)) == 0) {
		rw_begin(rm);
		error = apfs_fs_remove(&rm->rm_v, dir->n_id, cnp->cn_nameptr, (size_t)cnp->cn_namelen, false, &orphaned);
		error = rw_changed(rm, node, error, "removing a directory");
		if (error == 0) {
			node->n_gone = true;
		}
	}
	rw_unlock(rm);
	return error;
}

static int
apfs_rw_rmdir(struct vnop_rmdir_args *ap)
{
	struct apfs_rwnode *node = NODE(ap->a_vp);

	return node->n_type != VDIR ? ENOTDIR : rw_remove_directory(NODE(ap->a_dvp), node, ap->a_cnp);
}

static int
apfs_rw_link(struct vnop_link_args *ap)
{
	struct apfs_rwnode *node = NODE(ap->a_vp), *dir = NODE(ap->a_tdvp);
	struct apfs_rwmount *rm = dir->n_mount;
	int error;

	if (node->n_type == VDIR) {
		return EPERM;
	}
	if (ap->a_cnp->cn_namelen > 255) {
		return ENAMETOOLONG;
	}
	rw_lock(rm);
	if ((error = rw_may_change(rm, 0)) == 0) {
		rw_begin(rm);
		error = (node->n_orphan || node->n_gone || dir->n_gone) ? ENOENT :
		    apfs_fs_link(&rm->rm_v, node->n_id, dir->n_id, ap->a_cnp->cn_nameptr, (size_t)ap->a_cnp->cn_namelen);
		error = rw_changed(rm, node, error, "linking");
	}
	rw_unlock(rm);
	return error;
}

static int
rw_rename(vnode_t fdvp, vnode_t fvp, struct componentname *fcnp, vnode_t tdvp, vnode_t tvp, struct componentname *tcnp,
    uint32_t flags)
{
	struct apfs_rwnode *fdir = NODE(fdvp), *tdir = NODE(tdvp), *node = NODE(fvp);
	struct apfs_rwmount *rm = node->n_mount;
	uint64_t orphan = 0;
	int error;

	if (tcnp->cn_namelen > 255) {
		return ENAMETOOLONG;
	}
	rw_lock(rm);
	if ((error = rw_may_change_with(rm, APFS_RW_RESERVE_DATA, 0)) == 0) {
		error = (fdir->n_gone || tdir->n_gone) ? ENOENT : 0;
	}
	/* (ERECYCLE: VFS looks both names up again, and asks again: RENAME_EXCL too) */
	if (error == 0 && (error = rw_still(rm, fdir, fcnp, node, ERECYCLE)) == 0 &&
	    (error = rw_still(rm, tdir, tcnp, tvp != NULLVP ? NODE(tvp) : NULL, ERECYCLE)) == 0) {
		rw_begin(rm);
		error = apfs_fs_rename(&rm->rm_v, fdir->n_id, fcnp->cn_nameptr, (size_t)fcnp->cn_namelen, tdir->n_id,
		    tcnp->cn_nameptr, (size_t)tcnp->cn_namelen, flags, true, &orphan);
		error = rw_changed(rm, node, error, "renaming");
		if (tvp != NULLVP) {
			rw_touched(rm, NODE(tvp));      /* (its name went, or is another) */
		}
		if (error == 0 && tvp != NULLVP && !(flags & APFS_RENAME_SWAP) && NODE(tvp) != node) {
			struct apfs_rwnode *t = NODE(tvp);

			if (orphan != 0 && orphan == t->n_id) {
				t->n_orphan = true;
			} else if (t->n_type == VDIR) {
				t->n_gone = true;
			}
		}
	}
	rw_unlock(rm);
	if (!error) {
		vnode_update_identity(fvp, tdvp, tcnp->cn_nameptr, tcnp->cn_namelen, tcnp->cn_hash,
		    VNODE_UPDATE_PARENT | VNODE_UPDATE_NAME);
		if ((flags & APFS_RENAME_SWAP) && tvp != NULLVP) {
			vnode_update_identity(tvp, fdvp, fcnp->cn_nameptr, fcnp->cn_namelen, fcnp->cn_hash,
			    VNODE_UPDATE_PARENT | VNODE_UPDATE_NAME);
		}
	}
	return error;
}

static int
apfs_rw_rename(struct vnop_rename_args *ap)
{
	return rw_rename(ap->a_fdvp, ap->a_fvp, ap->a_fcnp, ap->a_tdvp, ap->a_tvp, ap->a_tcnp, 0);
}

/*
 * renamex_np(2): RENAME_SWAP exchanges two names (iOS saves files "atomically" so -- usermanagerd's sessions among
 * them), RENAME_EXCL refuses an existing target.
 */
static int
apfs_rw_renamex(struct vnop_renamex_args *ap)
{
	if (ap->a_flags & ~(VFS_RENAME_SWAP | VFS_RENAME_EXCL)) {
		return ENOTSUP;
	}
	if (ap->a_flags == VFS_RENAME_EXCL) {
		if (ap->a_tvp != NULLVP) {
			return EEXIST;
		}
		return rw_rename(ap->a_fdvp, ap->a_fvp, ap->a_fcnp, ap->a_tdvp, NULLVP, ap->a_tcnp, 0);
	}
	if (ap->a_flags != VFS_RENAME_SWAP) {
		return EINVAL;
	}
	if (ap->a_tvp == NULLVP) {
		return ENOENT;
	}
	if (NODE(ap->a_fvp) == NODE(ap->a_tvp)) {
		return 0;
	}
	return rw_rename(ap->a_fdvp, ap->a_fvp, ap->a_fcnp, ap->a_tdvp, ap->a_tvp, ap->a_tcnp, APFS_RENAME_SWAP);
}

/* ---- clonefile(2): a copy of a file, a link or a tree, at once (blocks of its own here, not shared) ---- */

static int rw_clone_tree(struct apfs_rwmount *rm, vnode_t svp, vnode_t dvp, uint32_t flags, uid_t uid, gid_t gid);

/*
 * S10 port: regular file SRC copied into a new one, CNP in DIR (the lock held, exclusive). It was one operation: a big
 * file's gigabytes read and written with the volume's lock held, every other program waiting, and an error on the way
 * stopped the volume. Now an orphan is filled a step at a time, the lock let go of between two, and gets its name last:
 * until then nobody sees it, and a crash or an error leaves an orphan, which is purged.
 *
 * Round 176: SHARE: it is given SRC's own blocks, as Apple's clones are, and nothing is read or written. mobileassetd clones its
 * models at every start and every night: 284 MB of bytes that were there already, in two hours that nobody touched the phone.
 */
static int
rw_clone_file(struct apfs_rwmount *rm, uint64_t src, bool share, struct apfs_rwnode *dir, struct componentname *cnp, uint32_t mask,
    const struct apfs_fs_attr *a, bool with_acl, uint64_t xblocks, uint64_t *id)
{
	const char *site = rm->rm_hold_site;
	uint64_t at = 0;
	int error;

	rw_begin(rm);
	if ((error = rw_changed(rm, NULL, apfs_fs_make_orphan(&rm->rm_v, mask, a, id), "cloning")) != 0) {
		return error;
	}
	while (error == 0 && at != UINT64_MAX) {
		if ((error = rw_may_change(rm, share ? 0 : APFS_RW_CLONE_STEP)) == 0 && share && !apfs_fs_shares(&rm->rm_v)) {
			error = EBUSY;          /* (switched off between two steps: apfs_rw_clones) */
		} else if (error == 0) {
			rw_begin(rm);
			error = rw_changed(rm, NULL, share ? apfs_fs_share_data(&rm->rm_v, src, *id, &at, APFS_RW_SHARE_STEP) : apfs_fs_copy_data(&rm->rm_v, src, *id, &at, APFS_RW_CLONE_STEP), "cloning");
		}
		if (error == 0 && at != UINT64_MAX) {
			rw_unlock(rm);
			mutex_pause(2);         /* (a tenth of a millisecond: who waits for the lock gets it before we do) */
			rw_lock_at(rm, site);
		}
	}
	if (error == 0 && (error = rw_may_change(rm, xblocks)) == 0) {
		rw_begin(rm);
		error = rw_changed(rm, NULL, apfs_fs_copy_xattrs(&rm->rm_v, src, *id, with_acl, share), "cloning");
	}
	if (error == 0 && (error = rw_may_change(rm, 0)) == 0) {
		struct apfs_fs_attr last = *a;

		/* (the times again: the bytes that came moved them; and that it is compressed, now that it can be read) */
		last.bsd_flags |= a->packed ? UF_COMPRESSED : 0;
		rw_begin(rm);
		error = rw_changed(rm, NULL, apfs_fs_setattr(&rm->rm_v, *id, (mask & (APFS_SET_MTIME | APFS_SET_ATIME)) |
		    (a->packed ? APFS_SET_FLAGS | APFS_SET_PACKED : 0), &last), "cloning");
	}
	if (error == 0) {
		rw_begin(rm);
		error = rw_changed(rm, NULL, dir->n_gone ? ENOENT : apfs_fs_adopt(&rm->rm_v, *id, dir->n_id, cnp->cn_nameptr,
		    (size_t)cnp->cn_namelen), "cloning");
	}
	if (error != 0 && !rm->rm_broken) {
		(void)rw_purge_id(rm, *id);     /* (if it cannot be now, the next mount does it) */
	}
	return error;
}

/*
 * n_size of the file VP taken, exclusive, to clone it: nobody writes to it while it is copied (S10 port).
 *
 * Round 172: not between two writes of a program that is still at it. Safari's download is handed over by another program, which
 * clones it as soon as every byte has come from the network; the last one or two write(2) are then still to be made, a commit
 * having kept the one before. With Apple's clone, over at once, they are long done. This one copies the bytes, the last writes
 * waited until it was over, and the file in Files was without its end, 76 to 345 KB of it, with nobody told of an error.
 */
static void
rw_clone_hold(vnode_t vp)
{
	struct apfs_rwnode *node = NODE(vp);
	const uint64_t t0 = mach_absolute_time();
	bool waited = false;

	for (;;) {
		lck_rw_lock_exclusive(&node->n_size);
		if (vp->v_writecount <= 0 || node->n_wrote_at == 0 || ubc_getsize(vp) < (off_t)APFS_RW_SETTLE_FROM || rw_us(node->n_wrote_at) >= APFS_RW_SETTLE_US ||
		    rw_us(t0) >= APFS_RW_SETTLE_MOST_US) {
			break;
		}
		lck_rw_unlock_exclusive(&node->n_size);
		waited = true;
		(void)tsleep(&node->n_wrote_at, PRIBIO, "apfs-rw-settle", 1);   /* (10 ms) */
	}
	if (waited && os_atomic_inc(&node->n_mount->rm_n_settled, relaxed) <= 8) {
		printf("apfs-rw: a file was cloned while a program wrote it: %llu us waited for its last write, %lld bytes\n",
		    (unsigned long long)rw_us(t0), (long long)ubc_getsize(vp));
	}
}

static int
rw_clone_node(vnode_t svp, vnode_t dvp, struct componentname *cnp, struct vnode_attr *vap, uint32_t flags, bool with_acl,
    vnode_t *vpp)
{
	struct apfs_rwnode *src = NODE(svp), *dir = NODE(dvp);
	struct apfs_rwmount *rm = src->n_mount;
	struct apfs_fs_inode st;
	struct apfs_fs_attr a;
	char *target = NULL;
	uint32_t mask, tlen = 0;
	uint64_t id = 0, xblocks = 0, blocks;
	bool share;
	int error;

	if (cnp->cn_namelen > 255) {
		return ENAMETOOLONG;
	}
	if ((error = rw_shut(src)) != 0 || (error = src->n_shut ? rw_late(svp) : 0) != 0) {
		return error;
	}
	if (src->n_type == VREG) {
		rw_clone_hold(svp);
	}
	if (src->n_type == VREG && ubc_getsize(svp) != 0 &&
	    (error = ubc_msync(svp, 0, ubc_getsize(svp), NULL, UBC_PUSHDIRTY | UBC_SYNC)) != 0) {
		/* what is in the page cache, onto the device first: the copy is made from there (S10 port: or not at all) */
		lck_rw_unlock_exclusive(&src->n_size);
		return error;
	}
	if (src->n_type == VLNK) {
		target = kalloc_data(MAXPATHLEN, Z_WAITOK | Z_NOFAIL);
	}
	rw_lock(rm);
	if ((error = apfs_fs_stat(&rm->rm_v, src->n_id, &st)) != 0 ||
	    (error = apfs_fs_xattr_blocks(&rm->rm_v, src->n_id, &xblocks)) != 0) {
		goto out;
	}
	/*
	 * (Its pages are on the device, and with n_size held nobody makes more: but through a mapping, which may put one on its way
	 * there at any moment. Such a file is copied, as before.)
	 */
	share = src->n_type == VREG && apfs_rw_share && apfs_fs_shares(&rm->rm_v) && !src->n_mapped && src->n_fixed == NULL;
	blocks = (src->n_type == VREG ? (st.alloced - st.sparse) / 4096 : 0) + xblocks;
	if ((error = rw_may_change(rm, share ? 0 : blocks)) != 0) {
		goto out;
	}
	if (share) {
		rm->rm_clones++;
		src->n_cloned = true;           /* (first of all: from now on who writes to it asks) */
		map_drop(rm, src);
		xblocks = 0;
	}
	if (target != NULL && (error = apfs_fs_readlink(&rm->rm_v, src->n_id, target, MAXPATHLEN - 1, &tlen)) != 0) {
		goto out;
	}
	if (target != NULL) {
		target[tlen] = 0;
	}
	rw_begin(rm);
	mask = rw_attr_from(vap, src->n_type, st.pclass, &a);
	/* the source's class and times; a clone is a new document: no document ID, not tracked */
	a.pclass = st.pclass;
	a.btime = st.btime;
	a.mtime = st.mtime;
	a.atime = st.atime;
	mask |= APFS_SET_PCLASS | APFS_SET_BTIME | APFS_SET_MTIME | APFS_SET_ATIME;
	a.bsd_flags &= ~(uint32_t)UF_TRACKED;
	if ((flags & VNODE_CLONEFILE_NOOWNERCOPY) && src->n_type == VREG) {
		a.mode &= (uint16_t)~(S_ISUID | S_ISGID);
	}
	a.packed = src->n_packed != NULL;       /* (S10 port: a compressed file's clone is one: its attributes come with it) */
	a.unpacked = a.packed ? src->n_packed->size : 0;
	if (src->n_type == VREG) {
		/* (the name first: a gigabyte is not copied to hear that it is taken) */
		uint64_t there;
		uint8_t dtype;

		error = apfs_fs_lookup(&rm->rm_v, dir->n_id, cnp->cn_nameptr, (size_t)cnp->cn_namelen, &there, &dtype) == 0 ?
		    EEXIST : rw_clone_file(rm, src->n_id, share, dir, cnp, mask, &a, with_acl, xblocks, &id);
		if (error == 0) {
			os_atomic_inc(share ? &apfs_rw_n_share : &apfs_rw_n_copy, relaxed);
			os_atomic_add(share ? &apfs_rw_share_blocks : &apfs_rw_copy_blocks, blocks, relaxed);
		}
	} else {
		error = apfs_fs_make(&rm->rm_v, dir->n_id, cnp->cn_nameptr, (size_t)cnp->cn_namelen, mask, &a, target, 0, &id);
		if ((error = rw_changed(rm, NULL, error, "cloning")) == 0) {
			rw_begin(rm);
			error = rw_changed(rm, NULL, apfs_fs_copy_xattrs(&rm->rm_v, src->n_id, id, with_acl, false), "cloning");
			if (error != 0 && !rm->rm_broken) {
				bool orphaned;

				rw_begin(rm);
				(void)rw_changed(rm, NULL, apfs_fs_remove(&rm->rm_v, dir->n_id, cnp->cn_nameptr,
				    (size_t)cnp->cn_namelen, false, &orphaned), "cloning");
			}
		}
	}
out:
	rw_unlock(rm);
	if (src->n_type == VREG) {
		lck_rw_unlock_exclusive(&src->n_size);
	}
	if (target != NULL) {
		kfree_data(target, MAXPATHLEN);
	}
	return error != 0 ? error : rw_vget(rm, id, dvp, cnp, vpp);
}

struct clone_names {
	char   *buf;
	size_t  used, room;
	bool    more;
};

static int
clone_names_cb(void *ctx, const char *name, size_t len, __unused uint64_t id, __unused uint8_t dtype, __unused uint64_t next)
{
	struct clone_names *cn = ctx;

	if (cn->used + len + 1 > cn->room) {
		cn->more = true;
		return 1;
	}
	memcpy(cn->buf + cn->used, name, len);
	cn->buf[cn->used + len] = 0;
	cn->used += len + 1;
	return 0;
}

struct clone_dir {
	struct clone_dir *next;
	vnode_t           src, dst;     /* a directory and its clone, an iocount on each */
};

/* What is in SVP cloned into its new clone DVP, and so on down, a directory at a time (no recursion) */
static int
rw_clone_tree(struct apfs_rwmount *rm, vnode_t svp, vnode_t dvp, uint32_t flags, uid_t uid, gid_t gid)
{
	struct clone_dir *list, *work;
	int error = 0;

	list = kalloc_type(struct clone_dir, Z_WAITOK | Z_ZERO | Z_NOFAIL);
	list->src = svp;
	list->dst = dvp;
	vnode_get(svp);
	vnode_get(dvp);
	while ((work = list) != NULL) {
		struct clone_names cn = { .room = 1u << 20 };

		list = work->next;
		cn.buf = kalloc_data(cn.room, Z_WAITOK | Z_NOFAIL);
		if (error == 0) {
			rw_lock_shared(rm);
			error = apfs_fs_readdir(&rm->rm_v, NODE(work->src)->n_id, APFS_COOKIE_FIRST, clone_names_cb, &cn);
			rw_unlock_shared(rm);
			if (error == 1) {
				error = cn.more ? E2BIG : 0;
			}
		}
		for (size_t at = 0; error == 0 && at < cn.used; at += strlen(cn.buf + at) + 1) {
			char *name = cn.buf + at;
			struct componentname c;
			struct vnode_attr va;
			struct apfs_fs_inode st;
			vnode_t cvp = NULLVP, nvp = NULLVP;
			uint64_t cid;
			uint8_t dtype;

			bzero(&c, sizeof(c));
			c.cn_nameiop = CREATE;
			c.cn_flags = ISLASTCN;
			c.cn_pnbuf = name;
			c.cn_pnlen = (int)strlen(name) + 1;
			c.cn_nameptr = name;
			c.cn_namelen = (int)strlen(name);
			rw_lock_shared(rm);
			error = apfs_fs_lookup(&rm->rm_v, NODE(work->src)->n_id, name, strlen(name), &cid, &dtype);
			if (error == 0) {
				error = apfs_fs_stat(&rm->rm_v, cid, &st);
			}
			rw_unlock_shared(rm);
			if (error) {
				if (error == ENOENT) {
					error = 0;      /* gone meanwhile */
					continue;
				}
				break;
			}
			error = rw_vget(rm, cid, work->src, &c, &cvp);
			if (error) {
				break;
			}
			VATTR_INIT(&va);
			VATTR_SET(&va, va_mode, st.mode & ALLPERMS);
			VATTR_SET(&va, va_flags, st.bsd_flags & ~(uint32_t)(UF_DATAVAULT | SF_RESTRICTED));
			VATTR_SET(&va, va_uid, (flags & VNODE_CLONEFILE_NOOWNERCOPY) ? uid : st.owner);
			VATTR_SET(&va, va_gid, (flags & VNODE_CLONEFILE_NOOWNERCOPY) ? gid : st.group);
			if (vnode_vtype(cvp) == VREG || vnode_vtype(cvp) == VLNK || vnode_vtype(cvp) == VDIR) {
				error = rw_clone_node(cvp, work->dst, &c, &va, flags, true, &nvp);
			} else {
				error = rw_make(work->dst, &nvp, &c, &va, vnode_vtype(cvp), NULL);
			}
			if (error == 0 && vnode_vtype(cvp) == VDIR) {
				struct clone_dir *sub = kalloc_type(struct clone_dir, Z_WAITOK | Z_ZERO | Z_NOFAIL);

				sub->src = cvp;
				sub->dst = nvp;
				sub->next = list;
				list = sub;
			} else {
				vnode_put(cvp);
				if (nvp != NULLVP) {
					vnode_put(nvp);
				}
			}
		}
		kfree_data(cn.buf, cn.room);
		vnode_put(work->src);
		vnode_put(work->dst);
		kfree_type(struct clone_dir, work);
	}
	return error;
}

static int
apfs_rw_clonefile(struct vnop_clonefile_args *ap)
{
	vnode_t fvp = ap->a_fvp, dvp = ap->a_dvp;
	struct apfs_rwnode *src = NODE(fvp);
	struct apfs_rwmount *rm = src->n_mount;
	int error;

	if (ap->a_flags & ~VNODE_CLONEFILE_NOOWNERCOPY) {
		return ENOTSUP;
	}
	if (src->n_type != VREG && src->n_type != VLNK && src->n_type != VDIR) {
		return ENOTSUP;
	}
	if (src->n_type == VDIR) {
		/* not into itself or below itself */
		uint64_t up = NODE(dvp)->n_id;

		rw_lock_shared(rm);
		for (int guard = 0; guard < 1024 && up != APFS_ROOT_DIR_INO_NUM; guard++) {
			struct apfs_fs_inode st;

			if (up == src->n_id) {
				rw_unlock_shared(rm);
				return EINVAL;
			}
			if (apfs_fs_stat(&rm->rm_v, up, &st) != 0) {
				break;
			}
			up = st.parent;
		}
		rw_unlock_shared(rm);
	}
	error = rw_clone_node(fvp, dvp, ap->a_cnp, ap->a_vap, ap->a_flags, false, ap->a_vpp);
	if (error || src->n_type != VDIR) {
		return error;
	}
	{
		struct apfs_fs_inode st;

		rw_lock_shared(rm);
		error = apfs_fs_stat(&rm->rm_v, NODE(*ap->a_vpp)->n_id, &st);
		rw_unlock_shared(rm);
		if (error == 0) {
			error = rw_clone_tree(rm, fvp, *ap->a_vpp, ap->a_flags, st.owner, st.group);
		}
	}
	if (error) {
		vnode_put(*ap->a_vpp);
		*ap->a_vpp = NULLVP;
	}
	return error;
}

/* ---- attributes ---- */

static int
apfs_rw_open(struct vnop_open_args *ap)
{
	const int error = rw_shut(NODE(ap->a_vp));

	return error != 0 ? error : rw_late(ap->a_vp);
}

static int
apfs_rw_close(struct vnop_close_args *ap)
{
	/* (a writer closing: its pages on their way, as other file systems start them at close) */
	if (vnode_isreg(ap->a_vp) && (ap->a_fflag & FWRITE)) {
		struct apfs_rwmount *rm = NODE(ap->a_vp)->n_mount;
		uint64_t t0 = mach_absolute_time();

		(void)cluster_push(ap->a_vp, 0);
		rm->rm_t_push += rw_us(t0);
		rm->rm_n_push++;
	}
	return 0;
}

static struct timespec
ts_of(uint64_t ns)
{
	struct timespec ts = { (time_t)(ns / 1000000000ull), (long)(ns % 1000000000ull) };

	return ts;
}

static int
apfs_rw_getattr(struct vnop_getattr_args *ap)
{
	vnode_t vp = ap->a_vp;
	struct vnode_attr *vap = ap->a_vap;
	struct apfs_rwnode *node = NODE(vp);
	struct apfs_rwmount *rm = node->n_mount;
	struct apfs_fs_inode st;
	uint64_t size, alloc;
	int error;

	if (rm->rm_vault.key) {
		(void)rw_late(vp);              /* (its length) */
	}
	rw_lock_shared(rm);
	error = node->n_gone ? ENOENT : apfs_fs_stat(&rm->rm_v, node->n_id, &st);
	rw_unlock_shared(rm);
	if (error) {
		return error;
	}
	if (node->n_type == VDIR) {
		size = (uint64_t)(st.nlink + 2) * 32;
		alloc = 4096;
	} else if (node->n_type == VREG) {
		/* (the page cache's size: ahead of the inode's for the length of a write) */
		size = MAX(st.size, (uint64_t)ubc_getsize(vp));
		alloc = st.alloced - st.sparse;
		if (node->n_packed != NULL) {
			uint64_t blocks = 0;

			/* (S10 port: a compressed file's bytes are its attributes') */
			size = (uint64_t)ubc_getsize(vp);
			rw_lock_shared(rm);
			if (apfs_fs_xattr_blocks(&rm->rm_v, node->n_id, &blocks) == 0) {
				alloc += blocks * 4096;
			}
			rw_unlock_shared(rm);
		}
	} else {
		size = st.size;
		alloc = st.alloced;
	}
	if (node->n_type == VLNK) {
		char *t = kalloc_data(MAXPATHLEN, Z_WAITOK | Z_NOFAIL);
		uint32_t len = 0;

		rw_lock_shared(rm);
		if (apfs_fs_readlink(&rm->rm_v, node->n_id, t, MAXPATHLEN, &len) == 0) {
			size = len;
		}
		rw_unlock_shared(rm);
		kfree_data(t, MAXPATHLEN);
	}
	VATTR_RETURN(vap, va_rdev, st.rdev);
	VATTR_RETURN(vap, va_nlink, node->n_type == VDIR ? (uint64_t)st.nlink + 2 : (uint64_t)st.nlink);
	VATTR_RETURN(vap, va_total_size, size);
	VATTR_RETURN(vap, va_total_alloc, alloc);
	VATTR_RETURN(vap, va_data_size, size);
	VATTR_RETURN(vap, va_data_alloc, alloc);
	VATTR_RETURN(vap, va_iosize, 131072);
	VATTR_RETURN(vap, va_uid, st.owner);
	VATTR_RETURN(vap, va_gid, st.group);
	VATTR_RETURN(vap, va_mode, st.mode & ALLPERMS);
	VATTR_RETURN(vap, va_flags, st.bsd_flags);
	VATTR_RETURN(vap, va_create_time, ts_of(st.btime));
	VATTR_RETURN(vap, va_access_time, ts_of(st.atime));
	VATTR_RETURN(vap, va_modify_time, ts_of(st.mtime));
	VATTR_RETURN(vap, va_change_time, ts_of(st.ctime));
	VATTR_RETURN(vap, va_fileid, node->n_id);
	VATTR_RETURN(vap, va_linkid, node->n_id);
	VATTR_RETURN(vap, va_fsid, vfs_statfs(vnode_mount(vp))->f_fsid.val[0]);
	VATTR_RETURN(vap, va_filerev, 0);
	VATTR_RETURN(vap, va_gen, 0);
	VATTR_RETURN(vap, va_dataprotect_class, st.pclass != 0 ? st.pclass : APFS_RW_NO_CLASS);
	VATTR_RETURN(vap, va_document_id, st.docid);
	VATTR_RETURN(vap, va_write_gencount, st.gencount != 0 ? st.gencount : 1);
	if (apfs_rw_clone_map != 0 && (VATTR_IS_ACTIVE(vap, va_clone_id) || VATTR_IS_ACTIVE(vap, va_clone_refcnt))) {
		uint64_t clone = node->n_id;
		uint32_t users = 1;

		if (node->n_type == VREG) {
			rw_lock_shared(rm);
			error = apfs_fs_clone(&rm->rm_v, node->n_id, &clone, &users);
			rw_unlock_shared(rm);
			if (error) {
				return error;
			}
		}
		VATTR_RETURN(vap, va_clone_id, clone);
		VATTR_RETURN(vap, va_clone_refcnt, users);
	}
	VATTR_RETURN(vap, va_parentid, node->n_id == APFS_ROOT_DIR_INO_NUM ? APFS_ROOT_DIR_INO_NUM : st.parent);
	if (VATTR_IS_ACTIVE(vap, va_name) && vap->va_name != NULL && node->n_id != APFS_ROOT_DIR_INO_NUM && st.name[0] != 0) {
		/* (the primary link's: what fsgetpath() of a vnode vfs_vget made needs) */
		strlcpy(vap->va_name, st.name, MAXPATHLEN);
		VATTR_SET_SUPPORTED(vap, va_name);
	}
	return 0;
}

static uint64_t
ns_of(struct timespec ts)
{
	return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static int rw_give(struct apfs_rwmount *rm, struct apfs_rwnode *node, uint64_t lblk, uint64_t want, uint64_t *p,
    uint64_t *run);

/*
 * S10 port (round 152, the system's volume): NODE's first BLOCKS blocks given to it now, and where they all are kept in
 * memory. For the kernel's swap file (vm_swapfile_preallocate): its pages go out when memory is short, from threads that
 * must not wait for this volume's lock -- its holder may be waiting for memory -- and that lose the page's turn when
 * they are told to come back. With this neither the page-out nor the page-in asks the trees anything. What the blocks
 * held before is still in them, which is why only the kernel gets it. No lock held; the file's length is (n_size).
 */
static bool apfs_rw_swap_sealed;        /* round 179: since this start the swap is, with a key nobody will know after it */

static int
rw_fix(struct apfs_rwmount *rm, struct apfs_rwnode *node, uint64_t blocks)
{
	struct apfs_rwrun *runs = NULL;
	uint32_t count = 0, room = 0;
	int error = 0;

	rw_lock(rm);
	for (uint64_t b = 0, tries = 0; b < blocks && error == 0;) {
		uint64_t p = 0, got = 0;

		if (count == room) {
			struct apfs_rwrun *more = kalloc_data((room + 64) * sizeof(*runs), Z_WAITOK);

			if (more == NULL) {
				error = ENOMEM;
				break;
			}
			if (runs != NULL) {
				memcpy(more, runs, count * sizeof(*runs));
				kfree_data_addr(runs);
			}
			runs = more;
			room += 64;
		}
		error = rw_give(rm, node, b, blocks - b, &p, &got);
		if (error == EAGAIN && tries++ < 4) {
			/* (a transaction to commit first, which this thread's kind is not made to wait for: here it can) */
			rw_unlock(rm);
			error = rw_commit(rm, false);
			rw_lock(rm);
			continue;
		}
		if (error == 0 && (p == 0 || got == 0)) {
			error = EIO;
		}
		p &= ~APFS_FS_SEALED;           /* (it has a key of its own) */
		if (error == 0) {
			if (count != 0 && runs[count - 1].pblk + runs[count - 1].len == p) {
				runs[count - 1].len += got;
			} else {
				runs[count++] = (struct apfs_rwrun){ b, p, got };
			}
			b += got;
		}
	}
	rw_unlock(rm);
	if (error == 0) {
		node->n_swap_sealed = apfs_rw_swap_sealed;      /* (before a page of it goes anywhere) */
		map_fix(rm, node, runs, count);
		printf("apfs-rw: %llu MiB set aside in %u pieces for the kernel's memory\n", blocks >> 8, count);
	} else if (runs != NULL) {
		kfree_data_addr(runs);
	}
	return error;
}

static int rw_class_change(vnode_t vp, uint32_t pclass);

static int
apfs_rw_setattr(struct vnop_setattr_args *ap)
{
	vnode_t vp = ap->a_vp;
	struct vnode_attr *vap = ap->a_vap;
	struct apfs_rwnode *node = NODE(vp);
	struct apfs_rwmount *rm = node->n_mount;
	struct apfs_fs_attr a;
	uint32_t mask = 0;
	int error = 0;

	bzero(&a, sizeof(a));
	if (VATTR_IS_ACTIVE(vap, va_data_size)) {
		uint64_t size = (uint64_t)vap->va_data_size, old, reserve;
		bool cut = false;

		if (node->n_type == VDIR) {
			return EISDIR;
		}
		if (node->n_type != VREG) {
			return EINVAL;
		}
		if ((error = rw_shut(node)) != 0 || (error = rw_late(vp)) != 0) {
			return error;
		}
		/*
		 * S10 port: first whether it can be done at all: the pages past the new end were thrown away before that was
		 * asked, and a truncation refused (a full volume) had lost what they held and nothing else had it.
		 */
		lck_rw_lock_exclusive(&node->n_size);
		if ((error = rw_unpack(node, size != 0)) != 0) {
			lck_rw_unlock_exclusive(&node->n_size);
			return error;
		}
		old = (uint64_t)ubc_getsize(vp);
		reserve = size <= old ? APFS_RW_RESERVE_FREE : APFS_RW_RESERVE;
		rw_lock(rm);
		error = node->n_gone ? ENOENT : size > APFS_FS_SIZE_MAX ? EFBIG : rw_may_change_with(rm, reserve, 0);
		rw_unlock(rm);
		if (error == 0 && size != old && MIN(size, old) % 4096 != 0) {
			/*
			 * (S10 port: the block the end falls in is read, its tail zeroed, and written on the device: what its page
			 * holds goes there before, not in between)
			 */
			(void)ubc_msync(vp, trunc_page_64((off_t)MIN(size, old)), MIN(round_page_64((off_t)MIN(size, old)), (off_t)old),
			    NULL, UBC_PUSHDIRTY | UBC_SYNC);
		}
		if (error == 0 && size < old) {
			/* the pages past the new end go first (their blocks are given back below) */
			(void)ubc_setsize(vp, (off_t)size);
			cut = true;
		}
		rw_lock(rm);
		if (error == 0 && (error = rw_cut(rm, node, node->n_id, MIN(size, old))) == 0 &&
		    (error = rw_may_change_with(rm, reserve, 0)) == 0) {
			rw_begin(rm);
			error = rw_changed(rm, node, apfs_fs_truncate(&rm->rm_v, node->n_id, size), "truncating");
		}
		map_drop(rm, node);
		if (error == 0 && size == 0) {
			rw_unpromise(rm, node, node->n_promised);
		}
		if (error != 0 && cut) {
			struct apfs_fs_inode st;

			/* (half way: as long as the file is now) */
			size = apfs_fs_stat(&rm->rm_v, node->n_id, &st) == 0 ? st.size : old;
		}
		rw_unlock(rm);
		if (error == 0 ? size > old : cut) {
			(void)ubc_setsize(vp, (off_t)size);
		}
		if (error == 0 && size != 0 && (vap->va_vaflags & IO_NOZEROFILL) && vfs_context_pid(ap->a_context) == 0) {
			error = rw_fix(rm, node, (size + 4095) / 4096);
		}
		lck_rw_unlock_exclusive(&node->n_size);
		if (error) {
			return error;
		}
		VATTR_SET_SUPPORTED(vap, va_data_size);
	}
	if (VATTR_IS_ACTIVE(vap, va_mode)) {
		a.mode = (uint16_t)(vap->va_mode & ALLPERMS);
		mask |= APFS_SET_MODE;
		VATTR_SET_SUPPORTED(vap, va_mode);
	}
	if (VATTR_IS_ACTIVE(vap, va_uid)) {
		a.owner = vap->va_uid;
		mask |= APFS_SET_OWNER;
		VATTR_SET_SUPPORTED(vap, va_uid);
	}
	if (VATTR_IS_ACTIVE(vap, va_gid)) {
		a.group = vap->va_gid;
		mask |= APFS_SET_GROUP;
		VATTR_SET_SUPPORTED(vap, va_gid);
	}
	if (VATTR_IS_ACTIVE(vap, va_flags)) {
		const bool packed = (vap->va_flags & UF_COMPRESSED) != 0;

		if (node->n_shut && (error = rw_late(vp)) != 0) {
			return error;           /* (without the key it cannot be unpacked, and the flag alone would make it an empty file) */
		}
		if (node->n_type == VREG && packed != (node->n_packed != NULL)) {
			lck_rw_lock_exclusive(&node->n_size);
			error = !packed ? rw_unpack(node, true) : node->n_packed == NULL ? rw_pack(vp) : 0;
			lck_rw_unlock_exclusive(&node->n_size);
			if (error != 0) {
				return error;
			}
		}
		a.bsd_flags = vap->va_flags & ~(uint32_t)UF_COMPRESSED;
		mask |= APFS_SET_FLAGS;
		VATTR_SET_SUPPORTED(vap, va_flags);
	}
	if (VATTR_IS_ACTIVE(vap, va_dataprotect_class)) {
		if (rm->rm_vault.there && (error = rw_class_change(vp, vap->va_dataprotect_class)) != 0) {
			return error;
		}
		a.pclass = vap->va_dataprotect_class;
		mask |= APFS_SET_PCLASS;
		VATTR_SET_SUPPORTED(vap, va_dataprotect_class);
	}
	if (VATTR_IS_ACTIVE(vap, va_create_time)) {
		a.btime = ns_of(vap->va_create_time);
		mask |= APFS_SET_BTIME;
		VATTR_SET_SUPPORTED(vap, va_create_time);
	}
	if (VATTR_IS_ACTIVE(vap, va_access_time)) {
		a.atime = ns_of(vap->va_access_time);
		mask |= APFS_SET_ATIME;
		VATTR_SET_SUPPORTED(vap, va_access_time);
	}
	if (VATTR_IS_ACTIVE(vap, va_modify_time)) {
		a.mtime = ns_of(vap->va_modify_time);
		mask |= APFS_SET_MTIME;
		VATTR_SET_SUPPORTED(vap, va_modify_time);
	}
	if (VATTR_IS_ACTIVE(vap, va_change_time)) {
		a.ctime = ns_of(vap->va_change_time);
		mask |= APFS_SET_CTIME;
		VATTR_SET_SUPPORTED(vap, va_change_time);
	}
	if (mask == 0) {
		return 0;
	}
	rw_lock(rm);
	if ((error = rw_may_change_with(rm, APFS_RW_RESERVE_DATA, 0)) == 0 && (error = (node->n_gone ? ENOENT : 0)) == 0) {
		rw_begin(rm);
		if (node->n_packed != NULL) {
			a.bsd_flags |= UF_COMPRESSED;   /* (S10 port: only with what makes it one) */
		}
		if ((mask & APFS_SET_FLAGS) && (a.bsd_flags & UF_TRACKED)) {
			struct apfs_fs_inode st;

			/* tracked: a document ID for good, if it has none yet */
			if (apfs_fs_stat(&rm->rm_v, node->n_id, &st) == 0 && st.docid == 0) {
				a.docid = rw_new_docid(rm);
				mask |= APFS_SET_DOCID;
			}
		}
		error = rw_changed(rm, node, apfs_fs_setattr(&rm->rm_v, node->n_id, mask, &a), "changing attributes");
	}
	rw_unlock(rm);
	return error;
}

/* ---- contents ---- */

static int
apfs_rw_read(struct vnop_read_args *ap)
{
	vnode_t vp = ap->a_vp;
	int error;

	if (vnode_isdir(vp)) {
		return EISDIR;
	}
	if (!vnode_isreg(vp) || uio_offset(ap->a_uio) < 0) {
		return EINVAL;
	}
	if (NODE(vp)->n_shut && (error = rw_late(vp)) != 0) {
		return error;                   /* (exec reads without opening: refused, and not taken for an empty file) */
	}
	return cluster_read(vp, ap->a_uio, ubc_getsize(vp), ap->a_ioflag);
}

/*
 * S10 port: room for BLOCKS a write is about to make dirty: promised to it, or ENOSPC now, while the program can hear it.
 * (They get their places only when the pages go out: before, a full volume was found out there, the bytes already
 * accepted, and it stopped the volume.) A block written twice is promised twice until the file's pages are out: when
 * that is what fills the volume, everything is pushed out and the count begins again. None: they have their places
 * already, and only the file's time changes.
 */
static int
rw_promise(struct apfs_rwmount *rm, struct apfs_rwnode *node, uint64_t blocks)
{
	const uint64_t reserve = blocks != 0 ? APFS_RW_RESERVE : APFS_RW_RESERVE_FREE;
	int error;

	rw_lock(rm);
	if (rw_short(rm, reserve, blocks) && rm->rm_promised != 0 && !rm->rm_broken) {
		rw_unlock(rm);
		(void)rw_commit(rm, true);
		rw_lock(rm);
	}
	error = rm->rm_broken ? EROFS : node->n_gone ? ENOENT : rw_may_change_with(rm, reserve, blocks);
	if (error == 0) {
		rm->rm_promised += blocks;
		node->n_promised += blocks;
		node->n_writing += blocks;
	}
	rw_unlock(rm);
	return error;
}

/*
 * S10 port: VP's written pages to the device, and whether they got there: a push's error was not looked at, and fsync(2)
 * said it was done. A page that could not go out once is in no cluster any more: then all of the file is asked for.
 */
static int
rw_push(vnode_t vp)
{
	struct apfs_rwnode *node = NODE(vp);
	const bool wrote = node->n_written;
	int error = 0;

	node->n_written = false;        /* (before: what is written from here on is asked for again) */
	(void)cluster_push_err(vp, IO_SYNC, NULL, NULL, &error);
	if (error == 0 && node->n_late && ubc_getsize(vp) != 0) {
		node->n_late = false;
		error = ubc_msync(vp, 0, ubc_getsize(vp), NULL, UBC_PUSHDIRTY | UBC_SYNC);
	}
	if (error != 0) {
		node->n_late = true;
	}
	/* (round 157: and what the pageout daemon or the committer is sending: a push with nothing of its own does not wait for it) */
	(void)vnode_waitforwrites(vp, 0, 0, 0, "apfs-rw-push");
	if (wrote || node->n_written) {
		node->n_mount->rm_written = true;       /* (all of it is there by now: a flush after this keeps it) */
	}
	return error;
}

/*
 * S10 port: blocks NODE has past its end given back, before a write further on makes them the file's: a write puts its
 * bytes on the device before the length moves, and a crash between the two leaves them there.
 */
static int
rw_past_end(struct apfs_rwmount *rm, struct apfs_rwnode *node)
{
	struct apfs_fs_inode st;
	int error;

	rw_lock(rm);
	error = rm->rm_broken ? EROFS : node->n_gone ? ENOENT : apfs_fs_stat(&rm->rm_v, node->n_id, &st);
	if (error == 0 && st.alloced / 4096 > (st.size + 4095) / 4096) {
		if ((error = rw_cut(rm, node, node->n_id, st.size)) == 0 &&
		    (error = rw_may_change_with(rm, APFS_RW_RESERVE_FREE, 0)) == 0) {
			rw_begin(rm);
			error = rw_changed(rm, node, apfs_fs_truncate(&rm->rm_v, node->n_id, st.size), "giving blocks back");
		}
		map_drop(rm, node);
	}
	rw_unlock(rm);
	return error;
}

static int
apfs_rw_write(struct vnop_write_args *ap)
{
	vnode_t vp = ap->a_vp;
	struct uio *uio = ap->a_uio;
	struct apfs_rwnode *node = NODE(vp);
	struct apfs_rwmount *rm = node->n_mount;
	off_t size, off, end;
	uint64_t resid, blocks;
	bool alone, tail = false;
	int lflag, error;

	if (vnode_isdir(vp)) {
		return EISDIR;
	}
	if (!vnode_isreg(vp) || uio_offset(uio) < 0) {
		return EINVAL;
	}
	if (uio_resid(uio) == 0) {
		return 0;
	}
	resid = (uint64_t)uio_resid(uio);
again:
	if ((error = rw_plain(vp)) != 0) {
		return error;
	}
	/*
	 * S10 port: one at a time when the length moves, together otherwise. Two appends, or two threads writing a new
	 * file's pieces, had read the same length: one's bytes were zeroed, or written over, by the other's.
	 */
	alone = (ap->a_ioflag & IO_APPEND) != 0;
	if (!alone) {
		lck_rw_lock_shared(&node->n_size);
		if ((uint64_t)uio_offset(uio) + resid > (uint64_t)ubc_getsize(vp)) {
			lck_rw_unlock_shared(&node->n_size);
			alone = true;
		}
	}
	if (alone) {
		lck_rw_lock_exclusive(&node->n_size);
	}
	if (node->n_packed != NULL) {
		/* (compressed by another thread since it was looked at) */
		if (alone) {
			lck_rw_unlock_exclusive(&node->n_size);
		} else {
			lck_rw_unlock_shared(&node->n_size);
		}
		goto again;
	}
	size = ubc_getsize(vp);
	if (ap->a_ioflag & IO_APPEND) {
		uio_setoffset(uio, size);
	}
	off = uio_offset(uio);
	if ((uint64_t)off > APFS_FS_SIZE_MAX || resid > APFS_FS_SIZE_MAX - (uint64_t)off) {
		error = EFBIG;
		goto out;
	}
	end = off + (off_t)resid;
	lflag = ap->a_ioflag & ~(IO_TAILZEROFILL | IO_HEADZEROFILL | IO_NOZEROVALID | IO_NOZERODIRTY);
	blocks = (uint64_t)(round_page_64(end) - trunc_page_64(off)) / 4096;
	if (off > size && off <= round_page_64(size)) {
		lflag |= IO_HEADZEROFILL;       /* (from the old end to where the write begins: zeroes) */
	} else if (off > size && (size & PAGE_MASK_64) != 0) {
		/*
		 * S10 port: ...but only to the end of that page, when the write begins past it: what lies between stays a
		 * hole. A byte written at 100 GB wrote 100 GB of zeroes. (The write's own first page is zeroed before it.)
		 */
		tail = true;
		blocks += PAGE_SIZE / 4096;
	} else if (end <= size) {
		const uint64_t first = (uint64_t)trunc_page_64(off) / 4096;
		uint64_t p, run;

		/* (over what has its blocks, as far as the node knows: no new ones) */
		blocks = ((uint64_t)MIN(round_page_64(end), size) + 4095) / 4096 - first;
		if (map_find(rm, node, first, true, &p, &run) && p != 0 && run >= blocks) {
			blocks = 0;
		}
	}
	if ((off > round_page_64(size) && (error = rw_past_end(rm, node)) != 0) ||
	    (error = rw_promise(rm, node, blocks)) != 0) {
		goto out;
	}
	{
		uint64_t t0 = mach_absolute_time();

		if (tail) {
			error = cluster_write(vp, NULL, size, round_page_64(size), size, (off_t)0,
			    (lflag & ~IO_SYNC) | IO_HEADZEROFILL);
		}
		if (error == 0) {
			error = cluster_write(vp, uio, size, MAX(size, end), size, (off_t)0, lflag);
		}
		rm->rm_t_cwrite += rw_us(t0);
	}
	end = uio_offset(uio);
	if (end > size) {
		(void)ubc_setsize(vp, end);
	}
	/*
	 * (Whatever became of the rest; now that the pages are, and that the length has them: a commit pushes a file up to its
	 * length, and one that came between the mark and the length took the file off the list with the new pages in memory.)
	 */
	rw_mark(rm, node, 0);
	{
		int e = 0;
		uint64_t t0;

		rw_lock(rm);
		node->n_writing -= blocks;
		t0 = mach_absolute_time();
		if (end > off && (e = rw_may_change_with(rm, APFS_RW_RESERVE_FREE, 0)) == 0) {
			rw_begin(rm);
			e = rw_changed(rm, end > size ? node : NULL, apfs_fs_written(&rm->rm_v, node->n_id, (uint64_t)MAX(size, end)),
			    "a write's length and time");
		}
		rm->rm_t_wmeta += rw_us(t0);
		rm->rm_n_wmeta++;
		rw_unlock(rm);
		if (e != 0 && end > size) {
			(void)ubc_setsize(vp, size);    /* (S10 port: no longer than the file says it is) */
		}
		if (error == 0) {
			error = e;
		}
	}
out:
	node->n_wrote_at = mach_absolute_time();
	if (alone) {
		lck_rw_unlock_exclusive(&node->n_size);
	} else {
		lck_rw_unlock_shared(&node->n_size);
	}
	if (error == 0 && (ap->a_ioflag & IO_SYNC)) {
		/* (S10 port: its error, where the count of what was pushed was taken for one; and the extents with it) */
		if ((error = rw_push(vp)) == 0) {
			error = rw_commit_for(rm, false, node);
		}
	}
	return error;
}

/*
 * S10 port: blocks for what is at LBLK of NODE and has none (the lock held, exclusive; let go of at times): WANT at most,
 * and never the last there are. Nothing is changed when it is refused: the pages stay dirty, and are tried again.
 */
static int
rw_give(struct apfs_rwmount *rm, struct apfs_rwnode *node, uint64_t lblk, uint64_t want, uint64_t *p, uint64_t *run)
{
	int error;

	/*
	 * It may have them: a node knows but N_MAPS runs of its file. Round 157: then nothing is asked of the writer, for which
	 * it was a change of the file, and a transaction, each time.
	 */
	if ((node->n_cloned ? apfs_fs_map_own(&rm->rm_v, node->n_id, lblk, want, p, run) :
	    apfs_fs_map(&rm->rm_v, node->n_id, lblk, want, false, p, run)) == 0 && *p != 0) {
		return 0;
	}
	if (node->n_cloned && hakios_vm_privileged()) {
		/* (round 176: what it shares is read and written once more first: not by who is to make memory free. The committer does) */
		node->n_late = true;
		rw_mark_dirty(rm);
		rw_kick(rm);
		return EAGAIN;
	}
	if ((error = rw_may_change_with(rm, APFS_RW_RESERVE_DATA + 1, 0)) == 0) {
		const uint64_t copied = rm->rm_w.copied;

		want = MIN(want, apfs_w_space(&rm->rm_w) - APFS_RW_RESERVE_DATA);
		rw_begin(rm);
		rm->rm_v.widen = apfs_w_space(&rm->rm_w) > APFS_RW_WIDEN_FROM + rm->rm_promised;
		error = rw_changed(rm, node, apfs_fs_map(&rm->rm_v, node->n_id, lblk, want, true, p, run), "allocating blocks");
		rm->rm_v.widen = false;
		if (rm->rm_w.copied != copied) {
			map_drop(rm, node);     /* (what is around it has moved too: no read goes to where it was) */
		}
	}
	if (error != 0) {
		node->n_late = true;
	}
	if (error == ENOSPC && !rm->rm_broken && (rm->rm_full_at == 0 || rw_us(rm->rm_full_at) > 60 * USEC_PER_SEC)) {
		rm->rm_full_at = mach_absolute_time();
		printf("apfs-rw: no room for what is written: %llu blocks free, %llu promised; it waits in memory\n",
		    (unsigned long long)apfs_w_space(&rm->rm_w), (unsigned long long)rm->rm_promised);
	}
	return error;
}

/*
 * Where the bytes at A_FOFFSET are: from the node's cache when it knows (no lock), else from the tree, under the
 * mount's lock -- a write's blocks allocated there, as they are first written.
 */
static int
rw_map(struct apfs_rwmount *rm, struct apfs_rwnode *node, uint64_t lblk, uint64_t want, bool write, uint64_t *p,
    uint64_t *run)
{
	uint64_t t0;
	int error;

	if (map_find(rm, node, lblk, write, p, run) && (*p != 0 || !write)) {
		*run = MIN(*run, want);
		return 0;
	}
	if (write) {
		if (!hakios_vm_privileged()) {
			rw_lock(rm);
		} else if (lck_rw_try_lock(&rm->rm_lock, LCK_RW_TYPE_EXCLUSIVE)) {
			rw_hold_begin(rm, __func__);
		} else {
			return EAGAIN;  /* (S10 port: here too the pageout daemon only tries: the node knows but so many runs) */
		}
		t0 = mach_absolute_time();
		error = rw_give(rm, node, lblk, want, p, run);
	} else {
		rw_lock_shared(rm);
		t0 = mach_absolute_time();
		error = apfs_fs_map(&rm->rm_v, node->n_id, lblk, want, false, p, run);
	}
	if (error == 0) {
		map_put(rm, node, lblk, *p, *run, write || !node->n_cloned);
	}
	os_atomic_add(&rm->rm_t_map, rw_us(t0), relaxed);
	os_atomic_inc(&rm->rm_n_map, relaxed);
	if (write) {
		rw_unlock(rm);
	} else {
		rw_unlock_shared(rm);
	}
	return error;
}

static int
apfs_rw_blockmap(struct vnop_blockmap_args *ap)
{
	struct apfs_rwnode *node = NODE(ap->a_vp);
	struct apfs_rwmount *rm = node->n_mount;
	const uint32_t bs = 4096;
	uint64_t lblk = (uint64_t)ap->a_foffset / bs, in = (uint64_t)ap->a_foffset % bs, want, p = 0, run = 0;
	int error;

	if (ap->a_poff != NULL) {
		*(int *)ap->a_poff = 0;
	}
	if (ap->a_foffset < 0) {
		return EINVAL;
	}
	if (node->n_packed != NULL) {
		if (ap->a_flags & VNODE_WRITE) {
			return EIO;             /* (who writes has made it a plain file: rw_plain) */
		}
		*ap->a_bpn = (daddr64_t)(RW_PACKED_BLK | (int64_t)((uint64_t)ap->a_foffset / rm->rm_devblock));
		if (ap->a_run != NULL) {
			*ap->a_run = ap->a_size;
		}
		return 0;
	}
	want = (in + ap->a_size + bs - 1) / bs;
	if (want == 0) {
		want = 1;
	}
	if ((error = rw_map(rm, node, lblk, want, (ap->a_flags & VNODE_WRITE) != 0, &p, &run)) != 0) {
		return error;
	}
	*ap->a_bpn = p == 0 ? (daddr64_t)-1 : (daddr64_t)((p & ~APFS_FS_SEALED) * (bs / rm->rm_devblock) + in / rm->rm_devblock);
	if (p & APFS_FS_SEALED) {
		*ap->a_bpn |= RW_SEALED_BLK;    /* (round 179: for VNOP_STRATEGY) */
	}
	if (ap->a_run != NULL) {
		*ap->a_run = (size_t)MIN((uint64_t)ap->a_size, run * bs - in);
	}
	return 0;
}

static int
apfs_rw_strategy(struct vnop_strategy_args *ap)
{
	struct apfs_rwnode *node = NODE(buf_vnode(ap->a_bp));

	/* (buf_strategy takes the arguments, not the buffer: it maps the logical block with VNOP_BLOCKMAP if need be) */
	uint64_t t0 = mach_absolute_time();
	int error;

	if (buf_blkno(ap->a_bp) != -1 && (buf_blkno(ap->a_bp) & RW_PACKED_BLK)) {
		caddr_t to = NULL;

		/* (S10 port: bytes of a compressed file, unpacked into the pages) */
		error = !(buf_flags(ap->a_bp) & B_READ) ? EIO : buf_map(ap->a_bp, &to);
		if (error == 0) {
			error = rw_unpacked(node->n_mount, node, (uint64_t)(buf_blkno(ap->a_bp) & ~RW_PACKED_BLK) * node->n_mount->rm_devblock,
			    (uint8_t *)to, buf_count(ap->a_bp));
			(void)buf_unmap(ap->a_bp);
		}
		if (error != 0) {
			buf_seterror(ap->a_bp, error);
		}
		buf_setresid(ap->a_bp, error != 0 ? buf_count(ap->a_bp) : 0);
		buf_biodone(ap->a_bp);
		return 0;
	}
	if (!(buf_flags(ap->a_bp) & B_READ)) {
		node->n_written = true;
	}
	if (buf_blkno(ap->a_bp) != -1 && (buf_blkno(ap->a_bp) & RW_SEALED_BLK)) {
		/* (and not to buf_strategy with the same number twice, which has it look for the block again: never so of the cluster layer's) */
		buf_setblkno(ap->a_bp, buf_blkno(ap->a_bp) & ~RW_SEALED_BLK);
		bufattr_setcpoff(buf_attr(ap->a_bp), B2L_SEAL_MARK ^ B2L_SEAL_FILES);
	} else if (node->n_swap_sealed && node->n_fixed != NULL) {
		bufattr_setcpoff(buf_attr(ap->a_bp), B2L_SEAL_MARK ^ B2L_SEAL_SWAP);
	}
	error = buf_strategy(node->n_mount->rm_devvp, ap);

	node->n_mount->rm_t_strategy += rw_us(t0);
	node->n_mount->rm_n_strategy++;
	return error;
}

static int
apfs_rw_pagein(struct vnop_pagein_args *ap)
{
	vnode_t vp = ap->a_vp;

	if (!vnode_isreg(vp)) {
		if (!(ap->a_flags & UPL_NOCOMMIT) && ap->a_pl != NULL) {
			ubc_upl_abort_range(ap->a_pl, ap->a_pl_offset, (upl_size_t)ap->a_size, UPL_ABORT_ERROR | UPL_ABORT_FREE_ON_EMPTY);
		}
		return EINVAL;
	}
	return cluster_pagein(vp, ap->a_pl, ap->a_pl_offset, ap->a_f_offset, (int)ap->a_size, ubc_getsize(vp), ap->a_flags);
}

static int
apfs_rw_pageout(struct vnop_pageout_args *ap)
{
	vnode_t vp = ap->a_vp;
	struct apfs_rwnode *node = NODE(vp);
	struct apfs_rwmount *rm = node->n_mount;
	off_t filesize = ubc_getsize(vp);

	if (!vnode_isreg(vp) || ap->a_pl == NULL) {
		if (!(ap->a_flags & UPL_NOCOMMIT) && ap->a_pl != NULL) {
			ubc_upl_abort_range(ap->a_pl, ap->a_pl_offset, (upl_size_t)ap->a_size, UPL_ABORT_FREE_ON_EMPTY);
		}
		return EINVAL;
	}
	/*
	 * The pageout daemon does not wait for the mount's lock: its holder may be waiting for memory. It takes it if it
	 * is free, gives the pages their blocks (into the node's cache, where VNOP_BLOCKMAP under cluster_pageout finds
	 * them), and lets it go before the I/O; if the lock is held the pages stay dirty for another round. Anybody
	 * else just goes on: VNOP_BLOCKMAP takes the lock as it needs it -- never across the I/O.
	 */
	if (node->n_fixed == NULL && hakios_vm_privileged()) {  /* (S10 port: the swap file needs nothing of the lock) */
		const uint64_t bs = 4096;
		uint64_t first = (uint64_t)ap->a_f_offset / bs, end;
		int error = 0;

		end = (uint64_t)MIN((off_t)(ap->a_f_offset + ap->a_size), filesize);
		end = (end + bs - 1) / bs;
		if (!lck_rw_try_lock(&rm->rm_lock, LCK_RW_TYPE_EXCLUSIVE)) {
			if (!(ap->a_flags & UPL_NOCOMMIT)) {
				ubc_upl_abort_range(ap->a_pl, ap->a_pl_offset, (upl_size_t)ap->a_size, UPL_ABORT_FREE_ON_EMPTY);
			}
			return EAGAIN;
		}
		rw_hold_begin(rm, "apfs_rw_pageout");
		for (uint64_t b = first; b < end && error == 0;) {
			uint64_t p, run;

			if ((error = rw_give(rm, node, b, end - b, &p, &run)) == 0) {
				map_put(rm, node, b, p, run, true);
				b += run;
			}
		}
		rw_unlock(rm);
		if (error != 0) {
			if (!(ap->a_flags & UPL_NOCOMMIT)) {
				ubc_upl_abort_range(ap->a_pl, ap->a_pl_offset, (upl_size_t)ap->a_size, UPL_ABORT_FREE_ON_EMPTY);
			}
			return error;
		}
	}
	return cluster_pageout(vp, ap->a_pl, ap->a_pl_offset, ap->a_f_offset, (int)ap->a_size, filesize, ap->a_flags);
}

static int
apfs_rw_fsync(struct vnop_fsync_args *ap)
{
	vnode_t vp = ap->a_vp;
	struct apfs_rwmount *rm = NODE(vp)->n_mount;
	const int error = vnode_isreg(vp) ? rw_push(vp) : 0;

	/*
	 * fsync(2): the transaction committed. Not when the vnode is on its way out -- vclean asks every vnode it
	 * recycles, and a commit for each was a commit for every file removed: its pages are on the device now, its
	 * metadata goes with the next commit.
	 */
	if (ap->a_waitfor == MNT_WAIT && !vnode_isrecycled(vp) && !NODE(vp)->n_gone) {
		const int e = rw_commit_for(rm, false, vnode_isreg(vp) ? NODE(vp) : NULL);

		rm->rm_fsyncs++;
		return error != 0 ? error : e;
	}
	return error;
}

static int
apfs_rw_mmap(struct vnop_mmap_args *ap)
{
	struct apfs_rwnode *node = NODE(ap->a_vp);

	if (!vnode_isreg(ap->a_vp) || !(ap->a_fflags & PROT_WRITE)) {
		return 0;
	}
	/* (first: it is mapped whatever is answered here. Round 176: and not while it is being cloned, rw_clone_node) */
	lck_rw_lock_shared(&node->n_size);
	rw_mark(node->n_mount, node, 1);
	lck_rw_unlock_shared(&node->n_size);
	/* (S10 port: pages that may be written through the mapping are a plain file's) */
	return rw_plain(ap->a_vp);
}

static int
apfs_rw_mnomap(struct vnop_mnomap_args *ap)
{
	struct apfs_rwnode *node = NODE(ap->a_vp);

	if (node->n_mapped) {
		rw_mark(node->n_mount, node, -1);       /* (the last mapping: what was written through it goes out once more) */
	}
	return 0;
}

/* ---- directories, links ---- */

struct rd_out {
	char    *buf;
	size_t   used, room;
	uint64_t next;          /* the cookie after the last entry given */
	int      count;
	bool     full;
};

#define RW_DIRSIZ(namlen)    ((sizeof(struct dirent) - (MAXNAMLEN + 1)) + (((namlen) + 1 + 3) & ~3))

static int
rd_put(struct rd_out *ro, uint64_t ino, uint8_t type, const char *name, size_t len)
{
	struct dirent d;

	bzero(&d, sizeof(d));
	d.d_fileno = (ino_t)ino;
	d.d_type = type;
	d.d_namlen = (uint8_t)len;
	d.d_reclen = (uint16_t)RW_DIRSIZ(len);
	if (ro->used + d.d_reclen > ro->room) {
		ro->full = true;
		return 1;
	}
	memcpy(d.d_name, name, len);
	memcpy(ro->buf + ro->used, &d, d.d_reclen);
	ro->used += d.d_reclen;
	ro->count++;
	return 0;
}

static int
rd_entry(void *ctx, const char *name, size_t len, uint64_t id, uint8_t dtype, uint64_t next)
{
	struct rd_out *ro = ctx;

	if (len > MAXNAMLEN || rd_put(ro, id, dtype, name, len) != 0) {
		return 1;
	}
	ro->next = next;
	return 0;
}

/* Classic directory entries; the offset is a cookie: 0 ".", 1 "..", then where in the tree the next entry is */
static int
apfs_rw_readdir(struct vnop_readdir_args *ap)
{
	vnode_t vp = ap->a_vp;
	struct uio *uio = ap->a_uio;
	struct apfs_rwnode *dir = NODE(vp);
	struct apfs_rwmount *rm = dir->n_mount;
	struct rd_out ro = { .room = (size_t)MIN((user_ssize_t)PAGE_SIZE, uio_resid(uio)) };
	uint64_t cookie = (uint64_t)uio_offset(uio);
	struct apfs_fs_inode st;
	bool eof = false;
	int error = 0;

	if (ap->a_flags & (VNODE_READDIR_EXTENDED | VNODE_READDIR_REQSEEKOFF)) {
		return EINVAL;
	}
	if (dir->n_type != VDIR) {
		return ENOTDIR;
	}
	if (uio_offset(uio) < 0) {
		return EINVAL;
	}
	ro.buf = kalloc_data(PAGE_SIZE, Z_WAITOK | Z_NOFAIL);
	rw_lock_shared(rm);
	error = dir->n_gone ? ENOENT : apfs_fs_stat(&rm->rm_v, dir->n_id, &st);
	if (error == 0 && cookie == 0) {
		if (rd_put(&ro, dir->n_id, DT_DIR, ".", 1) == 0) {
			cookie = 1;
		}
	}
	if (error == 0 && cookie == 1 && !ro.full) {
		if (rd_put(&ro, dir->n_id == APFS_ROOT_DIR_INO_NUM ? dir->n_id : st.parent, DT_DIR, "..", 2) == 0) {
			cookie = APFS_COOKIE_FIRST;
		}
	}
	ro.next = cookie;
	if (error == 0 && !ro.full) {
		error = apfs_fs_readdir(&rm->rm_v, dir->n_id, cookie, rd_entry, &ro);
		if (error == 1) {
			error = 0;
		} else if (error == 0) {
			eof = true;
			ro.next = APFS_COOKIE_END;
		}
	}
	rw_unlock_shared(rm);
	if (error == 0 && ro.used) {
		error = uiomove(ro.buf, (int)ro.used, uio);
	}
	kfree_data(ro.buf, PAGE_SIZE);
	if (!error) {
		uio_setoffset(uio, (off_t)ro.next);
		if (ap->a_eofflag) {
			*ap->a_eofflag = eof;
		}
		if (ap->a_numdirent) {
			*ap->a_numdirent = ro.count;
		}
	}
	return error;
}

static int
apfs_rw_readlink(struct vnop_readlink_args *ap)
{
	struct apfs_rwnode *node = NODE(ap->a_vp);
	struct apfs_rwmount *rm = node->n_mount;
	char *t;
	uint32_t len = 0;
	int error;

	if (node->n_type != VLNK) {
		return EINVAL;
	}
	t = kalloc_data(MAXPATHLEN, Z_WAITOK | Z_NOFAIL);
	rw_lock_shared(rm);
	error = apfs_fs_readlink(&rm->rm_v, node->n_id, t, MAXPATHLEN, &len);
	rw_unlock_shared(rm);
	if (error == 0) {
		error = uiomove(t, (int)len, ap->a_uio);
	}
	kfree_data(t, MAXPATHLEN);
	return error;
}

/* ---- ioctls ---- */

/*
 * APFS's "mark purgeable" (PosterBoard asks it of its whole store and fails without it): taken, nothing done.
 * SPOTLIGHT_IOC_GET_MOUNT_TIME / _GET_LAST_MTIME: fseventsd's. RAMFSIOC_GET/SET_DOCID and _GENCOUNT: a file's
 * document ID and write generation, read and put back by var_store (the memory filesystem's numbers, kept: what
 * moves the data volume from its archive into this volume uses them). F_FULLFSYNC and F_BARRIERFSYNC: a commit.
 * F_SETSTATICCONTENT, F_SET_GREEDY_MODE and F_SETIOTYPE (round 152: what unpacks an update asks the first for
 * every file, 733 refusals in boot 162): what the next writes will be, for a flash that has a place for each kind.
 * This one has none, and the hint is no promise.
 * F_RDADVISE and F_SPECULATIVE_READ (round 153): a piece of a file read into memory before it is wanted. runningboardd asks it
 * for the pages an app was seen to need at its start; HFS did it, and this driver said no.
 * HFSIOC_GET/SET_..._DISK, APFSIOC_GET/SET_NEAR_LOW_DISK: how many free blocks are little room (rw_say_room()).
 * FSIOC_CAS_BSDFLAGS and the two of a directory's statistics (round 154): what FileProvider asks to tell one document from
 * another. Refused, its helper (ResolverService) fell, and Files asked it again for ever: it stood still on a tap.
 */
#define RW_APFSIOC_MARK_PURGEABLE       _IOWR('J', 68, uint64_t)
/*
 * S10 port: the others of APFS's that iOS 26.6.2 and 27.2.1 send whatever the volume is (the numbers are those the
 * HFS root has answered since round 129, scripts/stage-hfs.py).  Nothing is purged here and no count is kept: a mark is
 * taken and forgotten, a question answered by the zeroes VFS cleared its buffer to -- except how much is in a directory
 * (round 177, rw_dir_stats).
 */
#define RW_APFSIOC_DIR_COUNTED          0x40184a03u     /* out 24: is this directory counted */
#define RW_APFSIOC_GET_PURGEABLE        0x40304a6du     /* out 48: is it purgeable, until when */
#define RW_APFSIOC_PURGE_AFTER          0xc0304a6fu     /* mark purgeable, with a date */
#define RW_APFSIOC_COUNT_DIR            0xc1104a71u     /* count this directory, or say its count: struct rw_dir_stats */
#define RW_APFSIOC_KEEP_DIR_STATS       0x80084a02u     /* in 8: keep count of what is in this directory */
#define RW_APFSIOC_DIR_STATS            0xc0284a20u     /* 40: how much is in it; ENOTSUP is iOS's "nobody counts here" */
/*
 * Round 178, what spaceattributiond goes on to ask once the volume says that it can tell a clone (rw_answers_clones): which
 * purgeable files there are (56 and 64 bytes; the answer is how much of the caller's buffer is filled: none of it), how much they
 * take (232 bytes: zeroes), and the files of a group of clones. Nobody keeps a list of those groups here: ENOTSUP, which it has a
 * branch of its own for. And what an app fetched ahead of time, which is not counted either.
 */
#define RW_APFSIOC_PURGEABLE_FILES      0xc0384a74u
#define RW_APFSIOC_PURGEABLE_TAGGED     0xc0404a83u
#define RW_APFSIOC_PURGEABLE_BYTES      0xc0e84a70u
#define RW_APFSIOC_CLONE_GROUP          0xc0684a87u
#define RW_APFSIOC_FETCHED_AHEAD        0xc0f84a7eu
/* deleted, when it starts: "say so when more than this is purgeable" {1, bytes}. Heard: nothing here ever is, so there is never anything to say. */
#define RW_APFSIOC_PURGEABLE_ABOVE      0xc0104a84u
/*
 * Round 179: what iOS 27.2.1 asked in vain from boot 190 to 197, and what its code asks in cases nobody has come to yet.
 *   TWIN        is this file a clone of another, and of which: PhotoLibraryServices calls it "get clone info" in its message.
 *               CacheDelete asks it of each file of an app (a thousand times a day), Settings' sizes, Voice Memos and the archives
 *               use it to take two files for one: so only of a file that shares all it has does this say yes (apfs_fs_twin).
 *   PURGEABLE_FLAGS, UNMARK_BELOW: what may be purged, and no more of that below here: nothing ever is.
 *   SYNC_ROOT, SYNC_ROOT_ABOVE: is this directory the root of something kept in a cloud, and which one above is: none. (To make one
 *               of it is refused as before: nobody here would keep it.)
 *   CREATED     when the volume was made, in seconds: how many days old the phone is, for the times apps take to open.
 */
#define RW_APFSIOC_TWIN                 0x40104a0eu
#define RW_APFSIOC_PURGEABLE_FLAGS      0x40084a47u
#define RW_APFSIOC_UNMARK_BELOW         0xc0204a49u
#define RW_APFSIOC_SYNC_ROOT            0x40044a48u
#define RW_APFSIOC_SYNC_ROOT_ABOVE      0x40084a4au
#define RW_HFSIOC_CREATED               0x40086804u
#define RW_TWIN                         2u      /* what each of them compares the first word with */
struct rw_twin {
	uint64_t flags, number;
};
/* Whoever wants a file while the phone is locked says so first and takes it back after: Health, Mail, the places one goes to, the Journal. Here
 * no file shuts (docs/vault.md: nor with a code), so there is nothing to hold; refused, the Journal and others let their work go. */
#ifndef F_ASSERT_BG_ACCESS
#define F_ASSERT_BG_ACCESS              108
#define F_RELEASE_BG_ACCESS             109
#endif
struct rw_purgeable_above {
	uint64_t what, bytes;
};
struct rw_purgeable_files {
	uint64_t ours_not[5];
	uint32_t zero, filled;          /* (in: how large the buffer is) */
	uint64_t buffer;
};
struct rw_purgeable_tagged {
	uint64_t ours_not[5], next, filled, buffer;
};
_Static_assert(sizeof(struct rw_purgeable_above) == 16 && sizeof(struct rw_purgeable_files) == 56 && sizeof(struct rw_purgeable_tagged) == 64, "the requests iOS 27 sends");
#define RW_HFSIOC_SET_VERY_LOW_DISK     _IOW('h', 20, uint32_t)
#define RW_HFSIOC_SET_LOW_DISK          _IOW('h', 21, uint32_t)
#define RW_HFSIOC_SET_DESIRED_DISK      _IOW('h', 22, uint32_t)
#define RW_HFSIOC_VOLUME_STATUS         _IOR('h', 24, uint32_t)
#define RW_HFSIOC_GET_VERY_LOW_DISK     _IOR('h', 27, uint32_t)
#define RW_HFSIOC_GET_LOW_DISK          _IOR('h', 28, uint32_t)
#define RW_HFSIOC_GET_DESIRED_DISK      _IOR('h', 29, uint32_t)
#define RW_APFSIOC_SET_NEAR_LOW_DISK    _IOW('J', 17, uint32_t)
#define RW_APFSIOC_GET_NEAR_LOW_DISK    _IOR('J', 18, uint32_t)
#define RW_APFSIOC_GET_IDLE_DISK        _IOR('J', 134, uint32_t)        /* CacheDelete's: below what it clears at rest (round 179) */
#define RAMFSIOC_GET_DOCID              _IOR('r', 1, uint32_t)
#define RAMFSIOC_SET_DOCID              _IOW('r', 2, uint32_t)
#define RAMFSIOC_GET_GENCOUNT           _IOR('r', 3, uint32_t)
#define RAMFSIOC_SET_GENCOUNT           _IOW('r', 4, uint32_t)

/* A piece of VP into memory, for a read to come: what is past its end is nobody's, and a piece that begins there no request */
static int
rw_read_ahead(vnode_t vp, int64_t offset, int64_t count)
{
	const int64_t size = vnode_isreg(vp) ? ubc_getsize(vp) : 0;

	if (!vnode_isreg(vp)) {
		return EINVAL;
	}
	if (offset < 0 || count < 0 || offset >= size) {
		return offset < 0 || count < 0 ? EINVAL : EFBIG;
	}
	count = MIN(count, size - offset);
	return count == 0 ? 0 : advisory_read(vp, size, offset, (int)MIN(count, 1 << 30));
}

/*
 * S10 port (round 154): a file's flags, changed only if they are still what the program read; what they were in any case.
 * FileProvider marks a document tracked this way before Files opens it, PosterBoard its wallpapers, and what compresses a
 * file its UF_COMPRESSED. VFS has asked whether the caller may (chflags0).
 */
static int
rw_cas_flags(vnode_t vp, struct fsioc_cas_bsdflags *cas)
{
	struct apfs_rwnode *node = NODE(vp);
	struct apfs_rwmount *rm = node->n_mount;
	const bool file = node->n_type == VREG, packed = (cas->new_flags & UF_COMPRESSED) != 0;
	struct apfs_fs_inode st;
	struct apfs_fs_attr a;
	uint32_t mask = APFS_SET_FLAGS;
	int error;

	if (node->n_shut && (error = rw_late(vp)) != 0) {
		return error;                   /* (see apfs_rw_setattr) */
	}
	if (file) {
		lck_rw_lock_exclusive(&node->n_size);   /* (whether it is a compressed one stays so) */
	}
	rw_lock(rm);
	if ((error = node->n_gone ? ENOENT : apfs_fs_stat(&rm->rm_v, node->n_id, &st)) != 0) {
		goto out;
	}
	cas->actual_flags = st.bsd_flags;
	if (st.bsd_flags != cas->expected_flags) {
		goto out;
	}
	if (file && packed != (node->n_packed != NULL)) {
		rw_unlock(rm);
		error = packed ? rw_pack(vp) : rw_unpack(node, true);
		rw_lock(rm);
		if (error != 0 || (error = node->n_gone ? ENOENT : apfs_fs_stat(&rm->rm_v, node->n_id, &st)) != 0) {
			goto out;
		}
	}
	if ((error = rw_may_change_with(rm, APFS_RW_RESERVE_DATA, 0)) != 0) {
		goto out;
	}
	bzero(&a, sizeof(a));
	a.bsd_flags = (cas->new_flags & ~(uint32_t)UF_COMPRESSED) | (node->n_packed != NULL ? UF_COMPRESSED : 0);
	if ((a.bsd_flags & UF_TRACKED) && st.docid == 0) {
		a.docid = rw_new_docid(rm);     /* (as chflags() gives it one) */
		mask |= APFS_SET_DOCID;
	}
	rw_begin(rm);
	error = rw_changed(rm, node, apfs_fs_setattr(&rm->rm_v, node->n_id, mask, &a), "changing flags");
out:
	rw_unlock(rm);
	if (file) {
		lck_rw_unlock_exclusive(&node->n_size);
	}
	return error;
}

/*
 * S10 port (round 177): how much is in a directory, all that is below it. APFS keeps these sums as files change, and iOS 27
 * believes them: they are the size of each app in Settings (spaceattributiond), of the caches that can go when room is short
 * (CacheDelete), of a container (containermanagerd). Until build 165 the answer here was the buffer's zeroes, and every app was of no
 * bytes. Nothing is kept as files change here either: the tree is walked when somebody asks, RW_SUM_NAMES names at a time
 * with the volume let go of in between, so what is said is what is there. A file of several names counts under the one that is its
 * inode's own, once. What a file shares with a clone counts in each of the two: how much of it is so is not known, and said to be none.
 */
struct rw_dir_stats {           /* (272 bytes; the names are ours) */
	uint32_t version;
	uint32_t op;            /* 0: say, 1: begin to count */
	uint64_t flags;         /* asked: RW_DS_NUMBERS and by what; answered: RW_DS_COUNTED */
	uint64_t counts;        /* answered: RW_DS_KINDS */
	uint64_t origin;        /* the directory's inode, asked with RW_DS_BY_ORIGIN */
	uint64_t key;           /* the count's own number, asked with RW_DS_BY_KEY: here the inode's again */
	uint64_t above;         /* the key of the count this one is part of: none */
	uint64_t generation;
	uint64_t names;         /* files and directories below it */
	uint64_t bytes;         /* what they take on the device */
	uint64_t cloned, purgeable;     /* (of those) */
	uint64_t rest[23];
};
_Static_assert(sizeof(struct rw_dir_stats) == 272, "the request iOS 27 sends");
#define RW_DS_NUMBERS   0x01ull
#define RW_DS_BY_ORIGIN 0x02ull
#define RW_DS_COUNTED   0x04ull
#define RW_DS_BY_KEY    0x20ull
#define RW_DS_KINDS     0x0bull         /* clones and purgeable bytes among them: without these spaceattributiond takes no number */

#define RW_SUM_NAMES    64              /* read at a time */
#define RW_SUM_DEEP     (1u << 17)      /* directories still to read, at most (1 MB) */
#define RW_SUM_MOST     (1u << 23)      /* names in all: more is a tree that leads back into itself, or that changes as fast as it is read */

struct rw_sum {
	struct { uint64_t id; uint32_t name; uint8_t type; } name[RW_SUM_NAMES];
	uint32_t n;
	uint64_t next;
};

static uint32_t
rw_sum_name(const char *name, size_t len)
{
	uint32_t h = 2166136261u;

	while (len-- > 0) {
		h = (h ^ (uint8_t)*name++) * 16777619u;
	}
	return h;
}

static int
rw_sum_entry(void *ctx, const char *name, size_t len, uint64_t id, uint8_t dtype, uint64_t next)
{
	struct rw_sum *s = ctx;

	s->name[s->n].id = id;
	s->name[s->n].name = rw_sum_name(name, len);
	s->name[s->n++].type = dtype;
	s->next = next;
	return s->n == RW_SUM_NAMES;
}

/* The walk: *NAMES and *BYTES of what is below directory TOP. No lock held. */
static int
rw_sum_below(struct apfs_rwmount *rm, uint64_t top, uint64_t *names, uint64_t *bytes)
{
	struct rw_sum *s = kalloc_data(sizeof(*s), Z_WAITOK | Z_NOFAIL);
	uint32_t room = 1024, left = 1;
	uint64_t *todo = kalloc_data(room * sizeof(*todo), Z_WAITOK | Z_NOFAIL);
	int error = 0;

	*names = *bytes = 0;
	todo[0] = top;
	while (error == 0 && left > 0) {
		const uint64_t dir = todo[--left];
		bool more = true;

		s->next = APFS_COOKIE_FIRST;
		while (error == 0 && more) {
			if (left + RW_SUM_NAMES > room) {
				uint64_t *wider = room < RW_SUM_DEEP ? kalloc_data(room * 2 * sizeof(*todo), Z_WAITOK) : NULL;

				if (wider == NULL) {
					error = ENOMEM;
					break;
				}
				memcpy(wider, todo, left * sizeof(*todo));
				kfree_data(todo, room * sizeof(*todo));
				todo = wider;
				room *= 2;
			}
			if (*names > RW_SUM_MOST || thread_should_abort(current_thread())) {
				error = *names > RW_SUM_MOST ? EFBIG : EINTR;   /* (EINTR: whoever asked is being ended) */
				break;
			}
			s->n = 0;
			rw_lock_shared(rm);
			error = apfs_fs_readdir(&rm->rm_v, dir, s->next, rw_sum_entry, s);
			more = error == 1;
			if (error == 1 || error == ENOENT) {
				error = 0;              /* (ENOENT: it went after its name was read) */
			}
			for (uint32_t i = 0; error == 0 && i < s->n; i++) {
				struct apfs_fs_inode st;
				uint64_t blocks = 0;

				(*names)++;
				if (s->name[i].type == DT_DIR) {
					todo[left++] = s->name[i].id;
					continue;
				}
				if (s->name[i].type != DT_REG || (error = apfs_fs_stat(&rm->rm_v, s->name[i].id, &st)) != 0 ||
				    (st.nlink > 1 && (st.parent != dir || rw_sum_name(st.name, strlen(st.name)) != s->name[i].name))) {
					continue;
				}
				if (st.bsd_flags & UF_COMPRESSED) {
					error = apfs_fs_xattr_blocks(&rm->rm_v, st.id, &blocks);        /* (as in getattr) */
				}
				*bytes += st.alloced - st.sparse + blocks * 4096;
			}
			rw_unlock_shared(rm);
		}
	}
	kfree_data(todo, room * sizeof(*todo));
	kfree_data(s, sizeof(*s));
	return error;
}

static int
rw_dir_stats(vnode_t vp, struct rw_dir_stats *ds)
{
	static uint32_t asked;
	static uint64_t spent;
	struct apfs_rwnode *node = NODE(vp);
	uint64_t names, bytes, us, t0 = mach_absolute_time();
	uint32_t n;
	int error;

	if (!apfs_rw_sums || ds->op != 0) {
		return 0;               /* (to begin to count: there is nothing to begin) */
	}
	if (ds->flags & (RW_DS_BY_ORIGIN | RW_DS_BY_KEY)) {
		/* Round 179: of any directory of the volume: whose count is this, and which is its. Here the two are one number. Nobody
		 * who asks so takes the sums, so they are not counted, and the answer does not say that they are there. */
		const uint64_t id = (ds->flags & RW_DS_BY_KEY) ? ds->key : ds->origin;
		struct apfs_fs_inode st;

		rw_lock_shared(node->n_mount);
		error = apfs_fs_stat(&node->n_mount->rm_v, id, &st);
		rw_unlock_shared(node->n_mount);
		if (error != 0 || IFTOVT(st.mode) != VDIR) {
			return error != 0 ? error : ENOTDIR;
		}
		ds->flags = (ds->flags & ~RW_DS_NUMBERS) | RW_DS_COUNTED;
		ds->counts = RW_DS_KINDS;
		ds->origin = ds->key = id;
		ds->above = ds->names = ds->bytes = ds->cloned = ds->purgeable = 0;
		return 0;
	}
	if (node->n_type != VDIR) {
		return ENOTDIR;
	}
	if (ds->flags & RW_DS_NUMBERS) {
		if ((error = rw_sum_below(node->n_mount, node->n_id, &names, &bytes)) != 0) {
			return error;
		}
		ds->names = names;
		ds->bytes = bytes;
		us = rw_us(t0);
		os_atomic_add(&spent, us, relaxed);
		n = os_atomic_inc(&asked, relaxed);
		if (n == 1 || n == 10 || n == 100 || n == 1000 || n % 10000 == 0) {
			printf("B2L APFS: a directory's sum was asked, number %u: %llu names, %llu KiB, counted in %llu us; %llu ms for them all\n", n, names,
			    bytes >> 10, us, os_atomic_load(&spent, relaxed) / 1000);
		}
	}
	ds->flags |= RW_DS_COUNTED;
	ds->counts = RW_DS_KINDS;
	ds->origin = ds->key = node->n_id;
	ds->above = ds->cloned = ds->purgeable = 0;
	return 0;
}

/* One of the levels, set: they stay in their order */
static int
rw_set_room(struct apfs_rwmount *rm, int which, uint32_t blocks, vfs_context_t ctx)
{
	if (!vfs_context_issuser(ctx)) {
		return EPERM;
	}
	if ((which > 0 && blocks <= rm->rm_room[which - 1]) || (which < 3 && blocks >= rm->rm_room[which + 1])) {
		return EINVAL;
	}
	rm->rm_room[which] = blocks;
	return 0;
}

/* When the volume was made: its maker's own date, or its root directory's; of a volume that has neither, when it was mounted */
static struct timespec
rw_made(struct apfs_rwmount *rm)
{
	struct apfs_fs_inode st;
	struct timespec ts = { (time_t)rm->rm_mount_time, 0 };
	int error;

	rw_lock_shared(rm);
	error = apfs_fs_stat(&rm->rm_v, APFS_ROOT_DIR_INO_NUM, &st);
	rw_unlock_shared(rm);
	if (error == 0 && st.btime / NSEC_PER_SEC > 1500000000ull && st.btime / NSEC_PER_SEC <= rm->rm_mount_time) {
		ts = ts_of(st.btime);
	}
	return ts;
}

/* RW_APFSIOC_TWIN. What a program wrote to a clone and is still in memory has no blocks of its own yet: sent out first, and asked again */
static int
rw_twin_of(vnode_t vp, struct rw_twin *t)
{
	struct apfs_rwnode *node = NODE(vp);
	struct apfs_rwmount *rm = node->n_mount;
	uint64_t number = 0;
	int error = 0;

	t->flags = 0;
	t->number = node->n_id;
	if (apfs_rw_clone_map == 0) {
		return ENOTTY;
	}
	if (node->n_type != VREG || vnode_isswap(vp)) {
		return 0;
	}
	for (int i = 0; i < 2; i++) {
		rw_lock_shared(rm);
		error = apfs_fs_twin(&rm->rm_v, node->n_id, &number);
		rw_unlock_shared(rm);
		if (error != 0 || number == 0) {
			return error;
		}
		if (i == 0 && !rw_push_file(vp)) {
			return 0;               /* (something could not go out: what the blocks say is not all) */
		}
	}
	t->flags = RW_TWIN;
	t->number = number;
	return 0;
}

static int
apfs_rw_ioctl(struct vnop_ioctl_args *ap)
{
	struct apfs_rwnode *node = NODE(ap->a_vp);
	struct apfs_rwmount *rm = node->n_mount;
	uint32_t *value = (uint32_t *)(void *)ap->a_data;
	struct apfs_fs_inode st;
	struct apfs_fs_attr a;
	int error;

	switch (ap->a_command) {
	case RW_APFSIOC_MARK_PURGEABLE:
	case RW_APFSIOC_DIR_COUNTED:
	case RW_APFSIOC_GET_PURGEABLE:
	case RW_APFSIOC_PURGE_AFTER:
	case RW_APFSIOC_PURGEABLE_FLAGS:
	case RW_APFSIOC_UNMARK_BELOW:
	case RW_APFSIOC_SYNC_ROOT:
	case RW_APFSIOC_SYNC_ROOT_ABOVE:
	case F_ASSERT_BG_ACCESS:
	case F_RELEASE_BG_ACCESS:
	case F_SETSTATICCONTENT:
	case F_SET_GREEDY_MODE:
	case F_SETIOTYPE:
		return 0;
	case RW_APFSIOC_TWIN:
		return rw_twin_of(ap->a_vp, (struct rw_twin *)(void *)ap->a_data);
	case RW_HFSIOC_CREATED:
		*(uint64_t *)(void *)ap->a_data = (uint64_t)rw_made(rm).tv_sec;
		return 0;
#ifdef FSIOC_GET_GRAFT_INFO
	case FSIOC_GET_GRAFT_INFO: {
		/* (round 179: is this file part of another volume hung in here: LaunchServices asks it of each app. There are none.) */
		fsioc_get_graft_info_t *gi = (fsioc_get_graft_info_t *)(void *)ap->a_data;

		gi->ggi_count = 0;
		gi->ggi_graft_index = 0;
		gi->ggi_is_in_graft = 0;
		return 0;
	}
#endif
#ifdef FSIOC_DIRLSEEK
	case FSIOC_DIRLSEEK: {
		/* (round 179, the kernel's own, for F_DIRLSEEK: Files goes on with a directory after the last name of a page; the offset is
		 * the one that came with that name, d_seekoff) */
		fsioc_dirlseek_t *dl = (fsioc_dirlseek_t *)(void *)ap->a_data;
		uint64_t at = 0;

		if (node->n_type != VDIR) {
			return ENOTDIR;
		}
		if (dl->flags != 0) {
			return EINVAL;
		}
		if (strcmp(dl->nameptr, ".") == 0 || strcmp(dl->nameptr, "..") == 0) {
			dl->offset = (off_t)dl->namelen;
			return 0;
		}
		rw_lock_shared(rm);
		error = apfs_fs_dirseek(&rm->rm_v, node->n_id, dl->nameptr, dl->namelen, &at);
		rw_unlock_shared(rm);
		if (error == 0) {
			dl->offset = (off_t)at;
		}
		return error;
	}
#endif
	case RW_APFSIOC_COUNT_DIR:
		return rw_dir_stats(ap->a_vp, (struct rw_dir_stats *)(void *)ap->a_data);
	case F_RDADVISE: {
		const struct radvisory *ra = (const struct radvisory *)(void *)ap->a_data;

		return rw_read_ahead(ap->a_vp, ra->ra_offset, ra->ra_count);
	}
	case F_SPECULATIVE_READ: {
		const fspecread_t *fs = (const fspecread_t *)(void *)ap->a_data;

		return rw_read_ahead(ap->a_vp, fs->fsr_offset, fs->fsr_length);
	}
	case RW_APFSIOC_KEEP_DIR_STATS:
		return vnode_isdir(ap->a_vp) ? 0 : EINVAL;      /* (what iOS expects of a file; FileProvider goes on with it) */
	case RW_APFSIOC_DIR_STATS:
	case RW_APFSIOC_CLONE_GROUP:
	case RW_APFSIOC_FETCHED_AHEAD:
		return ENOTSUP;
	case RW_APFSIOC_PURGEABLE_FILES:
		((struct rw_purgeable_files *)(void *)ap->a_data)->filled = 0;
		return 0;
	case RW_APFSIOC_PURGEABLE_TAGGED:
		((struct rw_purgeable_tagged *)(void *)ap->a_data)->next = 0;
		((struct rw_purgeable_tagged *)(void *)ap->a_data)->filled = 0;
		return 0;
	case RW_APFSIOC_PURGEABLE_ABOVE:
		return ((struct rw_purgeable_above *)(void *)ap->a_data)->what == 1 ? 0 : ENOTSUP;
	case RW_APFSIOC_PURGEABLE_BYTES:
		bzero(ap->a_data, 232);
		return 0;
	case FSIOC_CAS_BSDFLAGS:
		return rw_cas_flags(ap->a_vp, (struct fsioc_cas_bsdflags *)(void *)ap->a_data);
	case RW_HFSIOC_GET_VERY_LOW_DISK:
		*value = rm->rm_room[0];
		return 0;
	case RW_HFSIOC_GET_LOW_DISK:
		*value = rm->rm_room[1];
		return 0;
	case RW_APFSIOC_GET_NEAR_LOW_DISK:
		*value = rm->rm_room[2];
		return 0;
	case RW_HFSIOC_GET_DESIRED_DISK:
		*value = rm->rm_room[3];
		return 0;
	case RW_APFSIOC_GET_IDLE_DISK:
		*value = rw_room_idle(rm);
		return 0;
	case RW_HFSIOC_SET_VERY_LOW_DISK:
		return rw_set_room(rm, 0, *value, ap->a_context);
	case RW_HFSIOC_SET_LOW_DISK:
		return rw_set_room(rm, 1, *value, ap->a_context);
	case RW_APFSIOC_SET_NEAR_LOW_DISK:
		return rw_set_room(rm, 2, *value, ap->a_context);
	case RW_HFSIOC_SET_DESIRED_DISK:
		return rw_set_room(rm, 3, *value, ap->a_context);
	case RW_HFSIOC_VOLUME_STATUS:
		*value = rm->rm_room_said;
		return 0;
	case SPOTLIGHT_IOC_GET_MOUNT_TIME:
		*value = rm->rm_mount_time;
		return 0;
	case SPOTLIGHT_IOC_GET_LAST_MTIME:
		*value = rm->rm_last_mtime;
		return 0;
	case F_FULLFSYNC:
	case F_BARRIERFSYNC:
		error = vnode_isreg(ap->a_vp) ? rw_push(ap->a_vp) : 0;
		rm->rm_fsyncs++;
		{
			const int e = rw_commit_for(rm, false, vnode_isreg(ap->a_vp) ? node : NULL);

			return error != 0 ? error : e;
		}
	case RAMFSIOC_GET_DOCID:
	case RAMFSIOC_GET_GENCOUNT:
		rw_lock_shared(rm);
		error = apfs_fs_stat(&rm->rm_v, node->n_id, &st);
		rw_unlock_shared(rm);
		if (error == 0) {
			*value = ap->a_command == RAMFSIOC_GET_DOCID ? st.docid : st.gencount;
		}
		return error;
	case RAMFSIOC_SET_DOCID:
	case RAMFSIOC_SET_GENCOUNT:
		if (!vfs_context_issuser(ap->a_context)) {
			return EPERM;
		}
		if (ap->a_command == RAMFSIOC_SET_GENCOUNT && *value == 0) {
			return EINVAL;
		}
		bzero(&a, sizeof(a));
		a.docid = *value;
		a.gencount = *value;
		rw_lock(rm);
		if ((error = rw_may_change(rm, 0)) == 0) {
			rw_begin(rm);
			error = rw_changed(rm, node, apfs_fs_setattr(&rm->rm_v, node->n_id,
			    ap->a_command == RAMFSIOC_SET_DOCID ? APFS_SET_DOCID : APFS_SET_GENCOUNT, &a), "setting a number");
		}
		rw_unlock(rm);
		return error;
	}
#ifdef KERNEL
	b2l_miss("fsctl", "apfs", NULL, ap->a_command, vnode_vtype(ap->a_vp));
#endif
	return ENOTTY;
}

/* ---- the end of a vnode ---- */

/* An orphan purged: its pages gone first (the lock not held) */
static void
rw_purge(vnode_t vp, struct apfs_rwnode *node)
{
	struct apfs_rwmount *rm = node->n_mount;

	if (vnode_isreg(vp)) {
		(void)ubc_setsize(vp, 0);
	}
	rw_lock(rm);
	rw_unpromise(rm, node, node->n_promised);
	if (node->n_orphan && !rm->rm_broken) {
		uint64_t t0 = mach_absolute_time();
		const int error = rw_purge_id(rm, node->n_id);

		rm->rm_t_purge += rw_us(t0);
		if (error != 0 && error != ENOENT && !rm->rm_broken) {
			/* (S10 port: not now -- no room, or the pageout daemon: an orphan still, for the vnode's end or the next mount) */
			map_drop(rm, node);
			rw_unlock(rm);
			return;
		}
	}
	node->n_orphan = false;
	node->n_gone = true;
	map_drop(rm, node);
	rw_unlock(rm);
}

static int
apfs_rw_inactive(struct vnop_inactive_args *ap)
{
	vnode_t vp = ap->a_vp;
	struct apfs_rwnode *node = NODE(vp);

	if (node->n_orphan && !vnode_isinuse(vp, 0)) {
		rw_purge(vp, node);
	}
	if (node->n_gone) {
		vnode_recycle(vp);
	}
	return 0;
}

static int
apfs_rw_reclaim(struct vnop_reclaim_args *ap)
{
	vnode_t vp = ap->a_vp;
	struct apfs_rwnode *node = NODE(vp);
	struct apfs_rwmount *rm = node->n_mount;

	if (node->n_orphan) {
		rw_purge(vp, node);
	}
	if (node->n_promised != 0) {
		rw_lock(rm);
		rw_unpromise(rm, node, node->n_promised);
		rw_unlock(rm);
	}
	lck_spin_lock(&rm->rm_mark_spin);
	rw_unmark(rm, node);
	lck_spin_unlock(&rm->rm_mark_spin);
	lck_mtx_lock(&rm->rm_nlock);
	node->n_vp = NULLVP;
	node->n_vid = 0;
	node_unhash(rm, node);
	lck_mtx_unlock(&rm->rm_nlock);
	node_free(node);
	vnode_clearfsnode(vp);
	return 0;
}

static int
apfs_rw_pathconf(struct vnop_pathconf_args *ap)
{
	struct apfs_rwmount *rm = NODE(ap->a_vp)->n_mount;

	switch (ap->a_name) {
	case _PC_LINK_MAX:
		*ap->a_retval = 65535;
		return 0;
	case _PC_NAME_MAX:
		*ap->a_retval = 255;
		return 0;
	case _PC_PATH_MAX:
		*ap->a_retval = MAXPATHLEN;
		return 0;
	case _PC_PIPE_BUF:
		*ap->a_retval = PIPE_BUF;
		return 0;
	case _PC_CHOWN_RESTRICTED:
	case _PC_NO_TRUNC:
		*ap->a_retval = 200112;
		return 0;
	case _PC_CASE_SENSITIVE:
		*ap->a_retval = rm->rm_v.case_fold ? 0 : 1;
		return 0;
	case _PC_CASE_PRESERVING:
		*ap->a_retval = 1;
		return 0;
	case _PC_FILESIZEBITS:
		*ap->a_retval = 64;
		return 0;
	case _PC_XATTR_SIZE_BITS:
		*ap->a_retval = 25;
		return 0;
	default:
		return EINVAL;
	}
}

/* ---- extended attributes ---- */

/*
 * S10 port: the resource fork is a file of its own to who asks for it with a position (getxattr(2), setxattr(2)): so many
 * bytes from there on, as many as there are; or put there, the rest left as it is. Every write was taken for the whole
 * of it, and of a fork written in parts only the last was kept.
 */
static int
rw_fork_get(struct apfs_rwmount *rm, struct apfs_rwnode *node, struct uio *uio)
{
	const size_t room = (size_t)MIN((uint64_t)uio_resid(uio), 256u << 10);
	uint8_t *part;
	uint64_t got, size;
	int error = 0;

	if (uio_offset(uio) < 0) {
		return EINVAL;
	}
	if (room == 0) {
		return 0;
	}
	if ((part = kalloc_data(room, Z_WAITOK)) == NULL) {
		return ENOMEM;
	}
	while (error == 0 && uio_resid(uio) > 0) {
		rw_lock_shared(rm);
		error = apfs_fs_xattr_read(&rm->rm_v, node->n_id, APFS_RSRC_FORK_XATTR_NAME, (uint64_t)uio_offset(uio), part,
		    MIN((uint64_t)uio_resid(uio), room), &got, &size);
		rw_unlock_shared(rm);
		if (error != 0 || got == 0) {
			break;
		}
		error = uiomove((caddr_t)part, (int)got, uio);
	}
	kfree_data(part, room);
	return error;
}

static int
rw_fork_put(struct apfs_rwmount *rm, struct apfs_rwnode *node, struct uio *uio, int xflags)
{
	const size_t room = (size_t)MIN((uint64_t)uio_resid(uio), 256u << 10);
	uint8_t *part;
	uint64_t got, size;
	int error = 0;

	if (uio_offset(uio) < 0) {
		return EINVAL;
	}
	if ((part = kalloc_data(MAX(room, (size_t)1), Z_WAITOK)) == NULL) {
		return ENOMEM;
	}
	do {
		const uint64_t off = (uint64_t)uio_offset(uio);
		const uint32_t n = (uint32_t)MIN((uint64_t)uio_resid(uio), room);

		if (n != 0 && (error = uiomove((caddr_t)part, (int)n, uio)) != 0) {
			break;
		}
		rw_lock(rm);
		size = 0;
		error = node->n_gone ? ENOENT : apfs_fs_xattr_read(&rm->rm_v, node->n_id, APFS_RSRC_FORK_XATTR_NAME, 0, part, 0, &got, &size);
		if (error == 0 || error == ENOATTR) {
			/* (what is between its end and the position is written too, as zeroes) */
			error = off > size && off - size > APFS_RW_MAX_XATTR ? EFBIG :
			    rw_may_change(rm, (MAX(off + n, size) - size) / 4096 + 2);
		}
		if (error == 0) {
			rw_begin(rm);
			node->n_attrs++;
			error = rw_changed(rm, node, apfs_fs_xattr_write(&rm->rm_v, node->n_id, APFS_RSRC_FORK_XATTR_NAME, off, part, n, xflags),
			    "writing a resource fork");
		}
		rw_unlock(rm);
		xflags = 0;
	} while (error == 0 && uio_resid(uio) > 0);
	kfree_data(part, MAX(room, (size_t)1));
	return error;
}

static int
apfs_rw_getxattr(struct vnop_getxattr_args *ap)
{
	struct apfs_rwnode *node = NODE(ap->a_vp);
	struct apfs_rwmount *rm = node->n_mount;
	uint32_t len = 0, room;
	void *copy = NULL;
	int error;

	if (strcmp(ap->a_name, APFS_SYMLINK_EA_NAME) == 0 || packed_hides(node, ap->a_name, ap->a_options)) {
		return ENOATTR;
	}
	if (ap->a_uio != NULL && strcmp(ap->a_name, APFS_RSRC_FORK_XATTR_NAME) == 0) {
		return rw_fork_get(rm, node, ap->a_uio);
	}
	rw_lock_shared(rm);
	error = apfs_fs_getxattr(&rm->rm_v, node->n_id, ap->a_name, NULL, 0, &len);
	rw_unlock_shared(rm);
	if (error || ap->a_uio == NULL) {
		if (error == 0) {
			*ap->a_size = len;
		}
		return error;
	}
	if ((size_t)uio_resid(ap->a_uio) < len) {
		return ERANGE;
	}
	if (len == 0) {
		return 0;
	}
	room = len;
	if (len > APFS_RW_MAX_XATTR || (copy = kalloc_data(room, Z_WAITOK)) == NULL) {
		return ENOMEM;
	}
	rw_lock_shared(rm);
	error = apfs_fs_getxattr(&rm->rm_v, node->n_id, ap->a_name, copy, room, &len);
	rw_unlock_shared(rm);
	if (error == 0) {
		error = uiomove(copy, (int)MIN(len, room), ap->a_uio);
	}
	kfree_data(copy, room);
	return error;
}

static int
apfs_rw_setxattr(struct vnop_setxattr_args *ap)
{
	struct apfs_rwnode *node = NODE(ap->a_vp);
	struct apfs_rwmount *rm = node->n_mount;
	size_t size = (size_t)uio_resid(ap->a_uio);
	void *data = NULL;
	int error, xflags = 0;

	if (ap->a_options & XATTR_CREATE) {
		xflags |= APFS_XATTR_CREATE;
	}
	if (ap->a_options & XATTR_REPLACE) {
		xflags |= APFS_XATTR_REPLACE;
	}
	if (packed_hides(node, ap->a_name, 0) && (error = rw_plain(ap->a_vp)) != 0) {
		return error;
	}
	if (strcmp(ap->a_name, APFS_RSRC_FORK_XATTR_NAME) == 0) {
		return rw_fork_put(rm, node, ap->a_uio, xflags);
	}
	if (size > APFS_RW_MAX_XATTR || strlen(ap->a_name) > XATTR_MAXNAMELEN) {
		return E2BIG;
	}
	if (strcmp(ap->a_name, APFS_SYMLINK_EA_NAME) == 0) {
		return EPERM;
	}
	if (size != 0) {
		if ((data = kalloc_data(size, Z_WAITOK)) == NULL) {
			return ENOMEM;
		}
		if ((error = uiomove(data, (int)size, ap->a_uio)) != 0) {
			kfree_data(data, size);
			return error;
		}
	}
	rw_lock(rm);
	if ((error = rw_may_change(rm, size / 4096 + 1)) == 0 && (error = node->n_gone ? ENOENT : 0) == 0) {
		rw_begin(rm);
		node->n_attrs++;
		error = rw_changed(rm, node, apfs_fs_setxattr(&rm->rm_v, node->n_id, ap->a_name, data, (uint32_t)size, xflags),
		    "setting an attribute");
	}
	rw_unlock(rm);
	if (data != NULL) {
		kfree_data(data, size);
	}
	return error;
}

static int
apfs_rw_removexattr(struct vnop_removexattr_args *ap)
{
	struct apfs_rwnode *node = NODE(ap->a_vp);
	struct apfs_rwmount *rm = node->n_mount;
	int error;

	if (strcmp(ap->a_name, APFS_SYMLINK_EA_NAME) == 0 || packed_hides(node, ap->a_name, ap->a_options)) {
		return ENOATTR;
	}
	if (packed_hides(node, ap->a_name, 0)) {
		/* (S10 port: a compressed file without it would be nothing: the plain one has neither) */
		return rw_plain(ap->a_vp);
	}
	rw_lock(rm);
	if ((error = rw_may_change_with(rm, APFS_RW_RESERVE_FREE, 0)) == 0) {
		rw_begin(rm);
		node->n_attrs++;
		error = rw_changed(rm, node, apfs_fs_removexattr(&rm->rm_v, node->n_id, ap->a_name), "removing an attribute");
	}
	rw_unlock(rm);
	return error;
}

struct lx_ctx {
	char   *buf;
	size_t  used, room;
	struct apfs_rwnode *node;
	int     options;
};

static int
lx_cb(void *ctx, const char *name, size_t len)
{
	struct lx_ctx *lx = ctx;

	if (packed_hides(lx->node, name, lx->options)) {
		return 0;
	}
	if (lx->buf != NULL && lx->used + len + 1 <= lx->room) {
		memcpy(lx->buf + lx->used, name, len);
		lx->buf[lx->used + len] = 0;
	}
	lx->used += len + 1;
	return 0;
}

static int
apfs_rw_listxattr(struct vnop_listxattr_args *ap)
{
	struct apfs_rwnode *node = NODE(ap->a_vp);
	struct apfs_rwmount *rm = node->n_mount;
	struct lx_ctx lx = { NULL, 0, 0, node, ap->a_options };
	int error;

	for (int tries = 0; tries < 4; tries++) {
		lx.used = 0;
		rw_lock_shared(rm);
		error = apfs_fs_listxattr(&rm->rm_v, node->n_id, lx_cb, &lx);
		rw_unlock_shared(rm);
		if (error || lx.buf != NULL || ap->a_uio == NULL || lx.used == 0) {
			if (error || lx.used <= lx.room || ap->a_uio == NULL || lx.used == 0) {
				break;
			}
			kfree_data(lx.buf, lx.room);
			lx.buf = NULL;
		}
		lx.room = lx.used + 256;
		lx.buf = kalloc_data(lx.room, Z_WAITOK | Z_NOFAIL);
	}
	if (error == 0) {
		if (ap->a_uio == NULL) {
			*ap->a_size = lx.used;
		} else if (lx.used != 0) {
			error = (size_t)uio_resid(ap->a_uio) < lx.used ? ERANGE : uiomove(lx.buf, (int)lx.used, ap->a_uio);
		}
	}
	if (lx.buf != NULL) {
		kfree_data(lx.buf, lx.room);
	}
	return error;
}

static int
apfs_rw_blktooff(struct vnop_blktooff_args *ap)
{
	*ap->a_offset = (off_t)ap->a_lblkno * 4096;
	return 0;
}

static int
apfs_rw_offtoblk(struct vnop_offtoblk_args *ap)
{
	*ap->a_lblkno = (daddr64_t)(ap->a_offset / 4096);
	return 0;
}

#define VOPFUNC int (*)(void *)

static const struct vnodeopv_entry_desc apfs_rw_vnodeop_entries[] = {
	{ .opve_op = &vnop_default_desc, .opve_impl = (VOPFUNC)vn_default_error },
	{ .opve_op = &vnop_lookup_desc, .opve_impl = (VOPFUNC)apfs_rw_lookup },
	{ .opve_op = &vnop_create_desc, .opve_impl = (VOPFUNC)apfs_rw_create },
	{ .opve_op = &vnop_mknod_desc, .opve_impl = (VOPFUNC)apfs_rw_mknod },
	{ .opve_op = &vnop_open_desc, .opve_impl = (VOPFUNC)apfs_rw_open },
	{ .opve_op = &vnop_close_desc, .opve_impl = (VOPFUNC)apfs_rw_close },
	{ .opve_op = &vnop_getattr_desc, .opve_impl = (VOPFUNC)apfs_rw_getattr },
	{ .opve_op = &vnop_setattr_desc, .opve_impl = (VOPFUNC)apfs_rw_setattr },
	{ .opve_op = &vnop_read_desc, .opve_impl = (VOPFUNC)apfs_rw_read },
	{ .opve_op = &vnop_write_desc, .opve_impl = (VOPFUNC)apfs_rw_write },
	{ .opve_op = &vnop_ioctl_desc, .opve_impl = (VOPFUNC)apfs_rw_ioctl },
	{ .opve_op = &vnop_fsync_desc, .opve_impl = (VOPFUNC)apfs_rw_fsync },
	{ .opve_op = &vnop_remove_desc, .opve_impl = (VOPFUNC)apfs_rw_remove },
	{ .opve_op = &vnop_link_desc, .opve_impl = (VOPFUNC)apfs_rw_link },
	{ .opve_op = &vnop_rename_desc, .opve_impl = (VOPFUNC)apfs_rw_rename },
	{ .opve_op = &vnop_renamex_desc, .opve_impl = (VOPFUNC)apfs_rw_renamex },
	{ .opve_op = &vnop_clonefile_desc, .opve_impl = (VOPFUNC)apfs_rw_clonefile },
	{ .opve_op = &vnop_mkdir_desc, .opve_impl = (VOPFUNC)apfs_rw_mkdir },
	{ .opve_op = &vnop_rmdir_desc, .opve_impl = (VOPFUNC)apfs_rw_rmdir },
	{ .opve_op = &vnop_symlink_desc, .opve_impl = (VOPFUNC)apfs_rw_symlink },
	{ .opve_op = &vnop_readdir_desc, .opve_impl = (VOPFUNC)apfs_rw_readdir },
	{ .opve_op = &vnop_readlink_desc, .opve_impl = (VOPFUNC)apfs_rw_readlink },
	{ .opve_op = &vnop_inactive_desc, .opve_impl = (VOPFUNC)apfs_rw_inactive },
	{ .opve_op = &vnop_reclaim_desc, .opve_impl = (VOPFUNC)apfs_rw_reclaim },
	{ .opve_op = &vnop_pathconf_desc, .opve_impl = (VOPFUNC)apfs_rw_pathconf },
	{ .opve_op = &vnop_mmap_desc, .opve_impl = (VOPFUNC)apfs_rw_mmap },
	{ .opve_op = &vnop_mnomap_desc, .opve_impl = (VOPFUNC)apfs_rw_mnomap },
	{ .opve_op = &vnop_pagein_desc, .opve_impl = (VOPFUNC)apfs_rw_pagein },
	{ .opve_op = &vnop_pageout_desc, .opve_impl = (VOPFUNC)apfs_rw_pageout },
	{ .opve_op = &vnop_blockmap_desc, .opve_impl = (VOPFUNC)apfs_rw_blockmap },
	{ .opve_op = &vnop_strategy_desc, .opve_impl = (VOPFUNC)apfs_rw_strategy },
	{ .opve_op = &vnop_getxattr_desc, .opve_impl = (VOPFUNC)apfs_rw_getxattr },
	{ .opve_op = &vnop_setxattr_desc, .opve_impl = (VOPFUNC)apfs_rw_setxattr },
	{ .opve_op = &vnop_removexattr_desc, .opve_impl = (VOPFUNC)apfs_rw_removexattr },
	{ .opve_op = &vnop_listxattr_desc, .opve_impl = (VOPFUNC)apfs_rw_listxattr },
	{ .opve_op = &vnop_blktooff_desc, .opve_impl = (VOPFUNC)apfs_rw_blktooff },
	{ .opve_op = &vnop_offtoblk_desc, .opve_impl = (VOPFUNC)apfs_rw_offtoblk },
	{ .opve_op = (struct vnodeop_desc *)NULL, .opve_impl = (VOPFUNC)NULL }
};

const struct vnodeopv_desc apfs_rw_vnodeop_opv_desc = {
	.opv_desc_vector_p = &apfs_rw_vnodeop_p,
	.opv_desc_ops = apfs_rw_vnodeop_entries
};

/* ---- the mount ---- */

bool
apfs_rw_owns(mount_t mp)
{
	bool owns = false;

	lck_mtx_lock(&apfs_rw_list_lock);
	for (struct apfs_rwmount *rm = apfs_rw_mounts; rm != NULL; rm = rm->rm_next) {
		if (rm->rm_mp == mp) {
			owns = true;
			break;
		}
	}
	lck_mtx_unlock(&apfs_rw_list_lock);
	return owns;
}

/*
 * Round 176, the way back: every file with blocks of its own again, a part at a time, no lock held; and then the volume does not
 * say any more that it has others, which our kernels before this one refuse. Nobody makes such clones meanwhile (apfs_rw_share).
 */
static int
rw_part(struct apfs_rwmount *rm, const char *path)
{
	const uint64_t t0 = mach_absolute_time();
	uint64_t at[2] = { 0, 0 }, left = 0, copied = 0;
	bool more = true;
	int error = 0;

	while (more && error == 0) {
		rw_lock(rm);
		if ((error = rw_may_change(rm, APFS_RW_PART_STEP)) == 0) {
			const uint64_t before = rm->rm_w.copied;

			rw_begin(rm);
			error = rw_changed(rm, NULL, apfs_fs_part(&rm->rm_v, at, APFS_RW_PART_STEP, &more), "taking clones apart");
			copied += rm->rm_w.copied - before;
			/* (whose blocks have moved: looked for again, and the next fsync(2) of it commits) */
			lck_mtx_lock(&rm->rm_nlock);
			for (uint32_t i = 0; i < APFS_RW_HASH && rm->rm_w.copied != before; i++) {
				for (struct apfs_rwnode *node = rm->rm_hash[i]; node != NULL; node = node->n_next) {
					if (node->n_cloned) {
						lck_spin_lock(&rm->rm_map_spin);
						node->n_nmap = 0;
						lck_spin_unlock(&rm->rm_map_spin);
						rw_touched(rm, node);
					}
				}
			}
			lck_mtx_unlock(&rm->rm_nlock);
		}
		if (error == 0 && !more && (error = apfs_fs_shared(&rm->rm_v, &left)) == 0 && left == 0) {
			rw_begin(rm);
			apfs_fs_set_shares(&rm->rm_v, false);
			(void)rw_changed(rm, NULL, 0, "taking clones apart");
		}
		rw_unlock(rm);
	}
	if (error == 0) {
		error = rw_commit(rm, false);
	}
	printf("apfs-rw: %s: its clones have blocks of their own again: %llu MB copied in %llu ms, %llu blocks still shared (%d)\n", path,
	    (unsigned long long)copied >> 8, (unsigned long long)rw_us(t0) / 1000, (unsigned long long)left, error);
	return error != 0 ? error : left != 0 ? EAGAIN : 0;
}

void
apfs_rw_clone_sum(uint64_t sum[4])
{
	sum[0] = os_atomic_load(&apfs_rw_n_share, relaxed);
	sum[1] = os_atomic_load(&apfs_rw_share_blocks, relaxed);
	sum[2] = os_atomic_load(&apfs_rw_n_copy, relaxed);
	sum[3] = os_atomic_load(&apfs_rw_copy_blocks, relaxed);
}

/*
 * The volume at PATH: clones share their blocks from now on (ON 1), no longer, and those there are taken apart (0), or as they
 * are (-1); how it is then: 1, 0, or -1 with no such volume. Said so on the volume: it holds at the next start too. SUM: clones
 * that share and their blocks, copies and theirs, blocks copied when one of two was written, blocks that are shared now.
 */
int
apfs_rw_clones(const char *path, int on, uint64_t sum[6])
{
	int is = -1;

	apfs_rw_clone_sum(sum);
	sum[4] = sum[5] = 0;
	lck_mtx_lock(&apfs_rw_list_lock);
	for (struct apfs_rwmount *rm = apfs_rw_mounts; rm != NULL && is < 0; rm = rm->rm_next) {
		if (strcmp(vfs_statfs(rm->rm_mp)->f_mntonname, path) != 0) {
			continue;
		}
		if (on == 0) {
			apfs_rw_share = 0;
			for (int tries = 0; tries < 3 && rw_part(rm, path) == EAGAIN; tries++) {
			}
		} else if (on > 0) {
			rw_lock(rm);
			apfs_rw_share = 1;
			if (!apfs_fs_shares(&rm->rm_v) && rw_may_change(rm, 0) == 0) {
				rw_begin(rm);
				apfs_fs_set_shares(&rm->rm_v, true);
				(void)rw_changed(rm, NULL, 0, "clones");
			}
			rw_unlock(rm);
			(void)rw_commit(rm, false);
		}
		rw_lock(rm);
		is = !rm->rm_broken && apfs_fs_shares(&rm->rm_v) && apfs_rw_share;
		(void)apfs_fs_shared(&rm->rm_v, &sum[5]);
		sum[4] = rm->rm_w.copied;
		rw_unlock(rm);
	}
	lck_mtx_unlock(&apfs_rw_list_lock);
	return is;
}

/* ---- files sealed under the owner's unlock code (round 179, docs/vault.md) ---- */

/*
 * Nothing of this changes a byte on the volume until the owner says so at the cable's console ("vault on"), with a code set: the
 * volume says then that it has sealed blocks, new files of a protected class are sealed as they are written, and a thread seals
 * those there are, one after the other.
 *
 * A file is sealed, or opened again, whole: its bytes are copied into an orphan, which gets new blocks of the other kind, and
 * then the two change places in one transaction. Until that is on the device the file is what it was, after it is what it is to
 * be, and whatever a crash leaves is an orphan, which the next mount purges. The blocks it had stay the orphan's for
 * half a minute: who looked up where a byte is before the change reads the same byte there.
 */
#define RW_VAULT_LOOK   2000u           /* records of the tree looked through with the lock held */
#define RW_VAULT_STEP   512u            /* blocks copied in one: 2 MB */
#define RW_VAULT_WIPE   4096u           /* free blocks written over in one: 16 MB, */
#define RW_VAULT_RUNS   64u             /* or so many runs of them */
#define RW_VAULT_IO     256u            /* blocks a write */
#define RW_VAULT_KEEP   (64u << 8)      /* 64 MB that stay free whatever is copied */
static uint32_t apfs_rw_vault_on = 1;   /* boot-arg b2l_vault; 0: it is not switched on, and the thread rests. What is sealed is read as ever */
static uint32_t apfs_rw_grave_ms = 30000;

/* ORPHAN has the blocks a file has left: to be purged when nobody can be reading them any more (the lock held; there is room) */
static void
rw_bury(struct apfs_rwmount *rm, uint64_t orphan)
{
	rm->rm_vault.grave[rm->rm_vault.graves].id = orphan;
	rm->rm_vault.grave[rm->rm_vault.graves++].since = mach_absolute_time();
}

static bool
rw_buried(const struct apfs_rwmount *rm, uint64_t id)
{
	uint32_t i = 0;

	while (i < rm->rm_vault.graves && rm->rm_vault.grave[i].id != id) {
		i++;
	}
	return i < rm->rm_vault.graves;
}

/* Those old enough purged (no lock held); how many are left. The thread's, and who sealed a file when it is full */
static uint32_t
rw_graves(struct apfs_rwmount *rm)
{
	uint32_t left;

	rw_lock(rm);
	while (rm->rm_vault.graves != 0 && !rm->rm_broken && rw_us(rm->rm_vault.grave[0].since) >= (uint64_t)apfs_rw_grave_ms * 1000) {
		const uint64_t id = rm->rm_vault.grave[0].id;

		rm->rm_vault.graves--;
		memmove(&rm->rm_vault.grave[0], &rm->rm_vault.grave[1], rm->rm_vault.graves * sizeof(rm->rm_vault.grave[0]));
		if (rw_purge_id(rm, id) != 0) {
			printf("apfs-rw: vault: orphan %llu stays until the next mount (%s)\n", (unsigned long long)id,
			    rm->rm_w.why != NULL ? rm->rm_w.why : "");
		}
	}
	left = rm->rm_vault.graves;
	rw_unlock(rm);
	return left;
}

/*
 * The file VP as one of class PCLASS is to be, sealed or not, and that class with SET (an iocount is the caller's, no lock held). EBUSY: a
 * program has it mapped to write, and a page of it may go out at any moment; EAGAIN: it was changed meanwhile, or too many others
 * were just done; ENOSPC. Then it is as it was.
 */
static int
rw_reseal(vnode_t vp, uint32_t pclass, bool set)
{
	struct apfs_rwnode *node = NODE(vp);
	struct apfs_rwmount *rm = node->n_mount;
	struct apfs_fs_attr a = { .mode = S_IFREG | 0600, .pclass = pclass };
	const char *site = "rw_reseal";
	uint64_t orphan = 0, at = 0, xblocks = 0, blocks = 0, xat = 0;
	struct apfs_fs_inode st;
	uint32_t attrs = 0, which = 0;
	bool made = false;
	int error = 0;

	if (rw_graves(rm) == RW_VAULT_GRAVES) {
		return EAGAIN;
	}
	/* (as for a clone: nobody writes it, cuts it or maps it meanwhile, and what was written is on the device) */
	lck_rw_lock_exclusive(&node->n_size);
	if (node->n_mapped || node->n_fixed != NULL) {
		error = EBUSY;
	} else if (ubc_getsize(vp) != 0 && node->n_packed == NULL) {
		error = ubc_msync(vp, 0, ubc_getsize(vp), NULL, UBC_PUSHDIRTY | UBC_SYNC);
		(void)vnode_waitforwrites(vp, 0, 0, 0, "apfs-rw-reseal");
	}
	rw_lock_at(rm, site);
	if (error == 0 && (error = node->n_gone ? ENOENT : apfs_fs_stat(&rm->rm_v, node->n_id, &st)) == 0 &&
	    (error = apfs_fs_xattr_blocks(&rm->rm_v, node->n_id, &xblocks)) == 0) {
		blocks = (st.alloced - st.sparse) / 4096 + xblocks;
		error = apfs_w_space(&rm->rm_w) < blocks + MIN((uint64_t)RW_VAULT_KEEP, rm->rm_w.block_count / 16) ? ENOSPC : rw_may_change(rm, blocks);
		attrs = node->n_attrs;
	}
	if (error == 0) {
		rw_begin(rm);
		error = rw_changed(rm, NULL, apfs_fs_make_orphan(&rm->rm_v, APFS_SET_PCLASS, &a, &orphan), "sealing a file");
		made = error == 0;
	}
	while (error == 0 && (at != UINT64_MAX || which != UINT32_MAX)) {
		if ((error = rw_may_change(rm, RW_VAULT_STEP)) == 0) {
			rw_begin(rm);
			error = rw_changed(rm, NULL, at != UINT64_MAX ? apfs_fs_copy_data(&rm->rm_v, node->n_id, orphan, &at, RW_VAULT_STEP) :
			    apfs_fs_copy_long(&rm->rm_v, node->n_id, orphan, &which, &xat, RW_VAULT_STEP * 4096), "sealing a file");
		}
		rw_unlock(rm);
		mutex_pause(2);                 /* (who waits for the lock gets it before we do) */
		rw_lock_at(rm, site);
		if (error == 0 && rm->rm_vault.stop) {
			error = EINTR;          /* (the phone goes off: it does not wait for a file of gigabytes) */
		}
	}
	if (error == 0 && (error = rw_may_change(rm, 0)) == 0) {
		if (node->n_gone) {
			error = ENOENT;
		} else if (node->n_attrs != attrs || rm->rm_vault.graves == RW_VAULT_GRAVES) {
			error = EAGAIN;
		}
	}
	if (error == 0) {
		rw_begin(rm);
		if ((error = apfs_fs_swap_data(&rm->rm_v, node->n_id, orphan)) == 0 && set) {
			error = apfs_fs_setattr(&rm->rm_v, node->n_id, APFS_SET_PCLASS, &a);
		}
		error = rw_changed(rm, node, error, "sealing a file");
		map_drop(rm, node);
	}
	if (error == 0) {
		rw_bury(rm, orphan);
		rm->rm_vault.files++;
		rm->rm_vault.blocks += blocks;
	} else if (made && !rm->rm_broken) {
		(void)rw_purge_id(rm, orphan);
	}
	rw_unlock(rm);
	lck_rw_unlock_exclusive(&node->n_size);
	return error;
}

/* The head with STATE, and with what H has if there is one, on the device when this answers 0. STATE NONE: the volume is as it was before it had one */
static int
rw_vault_write(struct apfs_rwmount *rm, uint32_t state, const struct b2l_vault_head *h)
{
	struct b2l_vault_head next;
	int error;

	rw_lock(rm);
	next = h != NULL ? *h : rm->rm_vault.head;
	next.number = rm->rm_vault.head.number;
	next.state = state;
	b2l_vault_close(&next);
	if ((error = rw_may_change(rm, 0)) == 0) {
		rw_begin(rm);
		if ((error = apfs_fs_set_vault_head(&rm->rm_v, state != B2L_VAULT_NONE ? (const uint8_t *)&next : NULL)) == 0) {
			apfs_fs_set_vault(&rm->rm_v, state != B2L_VAULT_NONE);
		}
		if ((error = rw_changed(rm, NULL, error, "the vault's head")) == 0) {
			rm->rm_vault.there = state != B2L_VAULT_NONE;
			if (state != B2L_VAULT_NONE) {
				rm->rm_vault.head = next;
			} else {
				b2l_wipe(&rm->rm_vault.head, sizeof(rm->rm_vault.head));
			}
		}
	}
	rw_unlock(rm);
	return error != 0 ? error : rw_commit(rm, false);
}

/* From now on: are new files sealed, and is the key here? */
static void
rw_vault_says(struct apfs_rwmount *rm, bool seal, bool key)
{
	rw_lock(rm);
	rm->rm_vault.seal = rm->rm_v.seal = seal;
	rm->rm_vault.key = rm->rm_v.key = key;
	rw_unlock(rm);
}

/* Free blocks written over, from where it was on; how long to rest (ms), 0: all were */
static uint32_t
rw_vault_wipe(struct apfs_rwmount *rm)
{
	struct apfs_fs_attr a = { .mode = S_IFREG | 0600, .pclass = APFS_RW_NO_CLASS };
	struct { uint64_t p, n; } *run = kalloc_data(RW_VAULT_RUNS * sizeof(*run), Z_WAITOK | Z_ZERO);
	uint8_t *zero = kalloc_data(RW_VAULT_IO * 4096, Z_WAITOK | Z_ZERO);
	uint32_t runs = 0;
	uint64_t orphan = 0, most = RW_VAULT_WIPE;
	int error = run == NULL || zero == NULL ? ENOMEM : 0, end = 0;

	rw_lock(rm);
	if (error == 0 && (error = rw_may_change(rm, 2 * RW_VAULT_WIPE)) == 0) {
		rw_begin(rm);
		error = rw_changed(rm, NULL, apfs_fs_make_orphan(&rm->rm_v, APFS_SET_PCLASS, &a, &orphan), "writing over free blocks");
	}
	while (error == 0 && end == 0 && most != 0 && runs < RW_VAULT_RUNS) {
		rw_begin(rm);
		end = apfs_fs_take_free(&rm->rm_v, orphan, &rm->rm_vault.at, most, &run[runs].p, &run[runs].n);
		if (end != ENOENT) {
			error = rw_changed(rm, NULL, end, "writing over free blocks");
			most -= error == 0 ? run[runs++].n : 0;
		}
	}
	rw_unlock(rm);
	for (uint32_t i = 0; i < runs && error == 0; i++) {
		for (uint64_t b = 0; b < run[i].n && error == 0; b += RW_VAULT_IO) {
			error = rw_dev_write(rm, (run[i].p + b) * 4096, zero, (size_t)MIN(run[i].n - b, (uint64_t)RW_VAULT_IO) * 4096);
		}
		rm->rm_vault.wiped += run[i].n;
	}
	rw_lock(rm);
	if (orphan != 0 && !rm->rm_broken) {
		(void)rw_purge_id(rm, orphan);
	}
	rw_unlock(rm);
	if (zero != NULL) {
		kfree_data(zero, RW_VAULT_IO * 4096);
	}
	if (run != NULL) {
		kfree_data(run, RW_VAULT_RUNS * sizeof(*run));
	}
	return error != 0 ? 60000 : end == ENOENT ? 0 : 10;
}

/* A pass has found every file as it should be: what comes then; how long to rest (ms), 0: nothing is left to do */
static uint32_t
rw_vault_next(struct apfs_rwmount *rm)
{
	struct rw_vault *va = &rm->rm_vault;
	const uint32_t state = va->head.state;
	uint64_t sealed = 0;
	int error = 0;

	if (state == B2L_VAULT_OPENING) {
		rw_lock(rm);
		error = apfs_fs_seal_count(&rm->rm_v, &sealed);
		rw_unlock(rm);
		if (error == 0 && sealed == 0 && (error = rw_vault_write(rm, B2L_VAULT_NONE, NULL)) == 0) {
			rw_vault_says(rm, false, false);
			(void)b2l_ufs_seal_key(B2L_SEAL_FILES, NULL);
		}
		printf("apfs-rw: vault: %s: %llu files opened (%llu MB) in %llu s, %llu blocks still sealed (%d)\n",
		    error == 0 && sealed == 0 ? "off, every file is in the clear" : "not off yet", (unsigned long long)va->files,
		    (unsigned long long)va->blocks >> 8, (unsigned long long)rw_us(va->began) / USEC_PER_SEC, (unsigned long long)sealed, error);
		return error == 0 && sealed == 0 ? 0 : 600000;
	}
	/* (the blocks the files have left are free once the transactions that say so are out: before they are written over) */
	for (int i = 0; i < 16 && error == 0 && rm->rm_w.fq[APFS_SFQ_MAIN].count != 0; i++) {
		rw_lock(rm);
		rw_mark_dirty(rm);
		rw_unlock(rm);
		error = rw_commit(rm, false);
	}
	if (error == 0) {
		error = rw_vault_write(rm, B2L_VAULT_WIPING, NULL);
	}
	printf("apfs-rw: vault: every file of a protected class is sealed: %llu (%llu MB) in %llu s; now the free blocks are written over (%d)\n",
	    (unsigned long long)va->files, (unsigned long long)va->blocks >> 8, (unsigned long long)rw_us(va->began) / USEC_PER_SEC, error);
	va->at = 0;
	return error == 0 ? 10 : 600000;
}

/* One step of the vault's thread; how long it rests then (ms), 0: there is nothing left to do */
static uint32_t
rw_vault_step(struct apfs_rwmount *rm)
{
	struct rw_vault *va = &rm->rm_vault;
	const uint32_t graves = rw_graves(rm);
	struct apfs_fs_sealed sum;
	int error;

	if (!va->there || !va->key || rm->rm_broken || apfs_rw_vault_on == 0) {
		return graves != 0 && !rm->rm_broken ? 1000 : 0;
	}
	if (va->head.state == B2L_VAULT_ON) {
		return graves != 0 ? 1000 : 0;
	}
	if (va->head.state == B2L_VAULT_WIPING) {
		const uint32_t rest = rw_vault_wipe(rm);

		if (rest != 0) {
			return rest;
		}
		error = rw_vault_write(rm, B2L_VAULT_ON, NULL);
		printf("apfs-rw: vault: on: %llu MB of free blocks written over, %llu s since it began (%d)\n", (unsigned long long)va->wiped >> 8,
		    (unsigned long long)rw_us(va->began) / USEC_PER_SEC, error);
		return error == 0 ? 0 : 600000;
	}
	bzero(&sum, sizeof(sum));
	rw_lock_shared(rm);
	error = apfs_fs_sealed(&rm->rm_v, &va->at, RW_VAULT_LOOK, true, &sum);
	rw_unlock_shared(rm);
	if (error != 0) {
		printf("apfs-rw: vault: the files cannot be looked through (%d, %s)\n", error, rm->rm_w.why != NULL ? rm->rm_w.why : "");
		va->at = 0;
		return 600000;
	}
	if (sum.next != 0 && !rw_buried(rm, sum.next)) {
		struct apfs_fs_inode st;
		vnode_t vp;

		va->found++;
		if ((error = rw_vget(rm, sum.next, NULLVP, NULL, &vp)) == 0) {
			rw_lock_shared(rm);
			error = apfs_fs_stat(&rm->rm_v, sum.next, &st);
			rw_unlock_shared(rm);
			if (error == 0) {
				error = rw_reseal(vp, st.pclass, false);
			}
			(void)vnode_put(vp);
		}
		if (error != 0 && error != ENOENT) {
			va->left++;
			va->why = error;
		}
	}
	if (va->at != 0) {
		return 10;
	}
	/* the end of the tree: again, until there was none to find; later, when some were in use */
	if (va->left != 0) {
		va->rest = MIN(va->rest * 2 + 60000, 3600000u);
		printf("apfs-rw: vault: %llu files done (%llu MB), %u could not be for now (%d); again in %u s\n", (unsigned long long)va->files,
		    (unsigned long long)va->blocks >> 8, va->left, va->why, va->rest / 1000);
		va->found = va->left = 0;
		return va->rest;
	}
	if (va->found != 0 || graves != 0) {
		va->found = 0;
		return graves != 0 ? 1000 : 10;
	}
	return rw_vault_next(rm);
}

static void
rw_vault_thread(void *arg, __unused wait_result_t wr)
{
	struct apfs_rwmount *rm = arg;
	struct rw_vault *va = &rm->rm_vault;

	lck_mtx_lock(&rm->rm_wake);
	while (!va->stop) {
		struct timespec ts;
		uint32_t ms;

		va->ask = false;
		lck_mtx_unlock(&rm->rm_wake);
		ms = rw_vault_step(rm);
		lck_mtx_lock(&rm->rm_wake);
		if (va->ask || va->stop) {
			continue;
		}
		if (ms == 0) {
			break;
		}
		ts.tv_sec = ms / 1000;
		ts.tv_nsec = (long)(ms % 1000) * (long)NSEC_PER_MSEC;
		(void)msleep(&va->ask, &rm->rm_wake, PRIBIO, "apfs-rw-vault", &ts);
	}
	va->runs = false;
	wakeup(&va->runs);
	lck_mtx_unlock(&rm->rm_wake);
}

/* There is something for the thread to do */
static void
rw_vault_ask(struct apfs_rwmount *rm)
{
	struct rw_vault *va = &rm->rm_vault;
	bool make;
	thread_t th;

	lck_mtx_lock(&rm->rm_wake);
	va->ask = true;
	wakeup(&va->ask);
	make = !va->runs && !va->stop;
	if (make) {
		va->runs = true;
		va->at = va->rest = va->found = va->left = 0;
		va->began = mach_absolute_time();
	}
	lck_mtx_unlock(&rm->rm_wake);
	if (make) {
		if (kernel_thread_start(rw_vault_thread, rm, &th) == KERN_SUCCESS) {
			thread_set_thread_name(th, "b2l apfs vault");
			thread_deallocate(th);
		} else {
			va->runs = false;
		}
	}
}

/* ...and it is to end, before the volume goes (no lock held) */
static void
rw_vault_stop(struct apfs_rwmount *rm)
{
	lck_mtx_lock(&rm->rm_wake);
	rm->rm_vault.stop = true;
	wakeup(&rm->rm_vault.ask);
	while (rm->rm_vault.runs || rm->rm_vault.users != 0) {
		msleep(&rm->rm_vault.runs, &rm->rm_wake, PRIBIO, "apfs-rw-vault-stop", NULL);
	}
	lck_mtx_unlock(&rm->rm_wake);
}

/*
 * VP's class is to be PCLASS, on a volume with sealed files: its bytes are made so first, and the two said in one transaction. One
 * that is to be protected and cannot be sealed now gets its class, and the thread comes for it; one that is to be open before the
 * code is entered and cannot be made so is refused.
 */
static int
rw_class_change(vnode_t vp, uint32_t pclass)
{
	struct apfs_rwnode *node = NODE(vp);
	struct apfs_rwmount *rm = node->n_mount;
	struct apfs_fs_inode st;
	bool is, will;
	int error;

	if (node->n_type != VREG) {
		return 0;
	}
	rw_lock_shared(rm);
	error = node->n_gone ? ENOENT : apfs_fs_stat(&rm->rm_v, node->n_id, &st);
	rw_unlock_shared(rm);
	if (error != 0) {
		return error;
	}
	is = apfs_fs_protects(st.pclass, st.name);
	will = apfs_fs_protects(pclass, st.name);
	if (is == will || (will && !rm->rm_vault.seal)) {
		return 0;                       /* (being switched off: what is sealed of a file that is to be open is opened now all the same) */
	}
	if (!rm->rm_vault.key) {
		return rw_class_now(rm, is ? st.pclass : pclass);
	}
	if ((error = rw_reseal(vp, pclass, true)) == 0) {
		rw_vault_ask(rm);               /* (for the blocks it has left) */
		return 0;
	}
	if (!will) {
		return error;
	}
	printf("apfs-rw: vault: inode %llu is to be protected and cannot be sealed now (%d): later\n", (unsigned long long)node->n_id, error);
	if (rm->rm_vault.head.state != B2L_VAULT_SEALING && (error = rw_vault_write(rm, B2L_VAULT_SEALING, NULL)) != 0) {
		return error;
	}
	rw_vault_ask(rm);
	return 0;
}

/* The key from the vault's number, and the disk told of it; the number is the caller's to wipe */
static int
rw_vault_key(struct apfs_rwmount *rm, const uint8_t master[32])
{
	uint8_t keys[64];
	bool good;

	b2l_vault_file_keys(master, keys);
	good = b2l_ufs_seal_key(B2L_SEAL_FILES, keys);
	b2l_wipe(keys, sizeof(keys));
	if (good) {
		rw_vault_says(rm, rm->rm_vault.head.state != B2L_VAULT_OPENING, true);
	}
	return good ? 0 : ENOTSUP;
}

/* The vault of RM opened, by the key store (PAPER NULL) or by the number on paper; then what was begun goes on */
static int
rw_vault_open(struct apfs_rwmount *rm, const uint8_t *paper)
{
	struct b2l_vault_head h;
	uint8_t master[32];
	int error;

	rw_lock_shared(rm);
	h = rm->rm_vault.head;
	rw_unlock_shared(rm);
	if (h.state == B2L_VAULT_NONE) {
		return EIO;
	}
	error = paper == NULL ? b2l_code_vault(false, master, h.code) : b2l_vault_from_paper(&h, paper, master) ? 0 : EACCES;
	if (error == 0 && (error = rw_vault_key(rm, master)) == 0) {
		/* (by paper: the key store's own key is another than it was. From the next unlock on it is the code's again) */
		if (paper != NULL && b2l_code_vault(true, master, h.code) == 0) {
			(void)rw_vault_write(rm, h.state, &h);
		}
		if (h.state != B2L_VAULT_ON) {
			rw_vault_ask(rm);
		}
	}
	b2l_wipe(master, sizeof(master));
	return error;
}

/*
 * The mount with sealed files (PATH NULL), or the one at PATH, which stays until rw_vault_drop: the list's lock is what every
 * question to a mount begins with, and is not held while a tree is walked or a key is opened.
 */
static struct apfs_rwmount *
rw_vault_hold(const char *path)
{
	struct apfs_rwmount *rm;

	lck_mtx_lock(&apfs_rw_list_lock);
	rm = apfs_rw_mounts;
	while (rm != NULL && (path != NULL ? strcmp(vfs_statfs(rm->rm_mp)->f_mntonname, path) != 0 : !rm->rm_vault.there)) {
		rm = rm->rm_next;
	}
	if (rm != NULL) {
		lck_mtx_lock(&rm->rm_wake);
		rm->rm_vault.users++;
		lck_mtx_unlock(&rm->rm_wake);
	}
	lck_mtx_unlock(&apfs_rw_list_lock);
	return rm;
}

static void
rw_vault_drop(struct apfs_rwmount *rm)
{
	if (rm != NULL) {
		lck_mtx_lock(&rm->rm_wake);
		rm->rm_vault.users--;
		wakeup(&rm->rm_vault.runs);
		lck_mtx_unlock(&rm->rm_wake);
	}
}

/* (from the key store, before it tells anybody that the phone is unlocked) */
void
apfs_rw_vault_unlock(void)
{
	struct apfs_rwmount *rm = rw_vault_hold(NULL);

	apfs_rw_early = false;
	if (rm != NULL && !rm->rm_vault.key) {
		const uint64_t t0 = mach_absolute_time();
		const int error = rw_vault_open(rm, NULL);

		if (error == 0) {
			printf("apfs-rw: vault: open, in %llu us\n", (unsigned long long)rw_us(t0));
		} else {
			printf("apfs-rw: vault: SHUT: the key store does not open it (%d)%s. The number on paper does: vault key NUMBER\n", error,
			    error == ESTALE ? ": its keys are new ones" : "");
		}
	}
	rw_vault_drop(rm);
}

/* What the volume has of a vault, when it is mounted (no lock held) */
static void
rw_vault_mounted(struct apfs_rwmount *rm, const char *path)
{
	struct b2l_vault_head h[2];
	uint8_t swap[64];
	bool whole[2];

	if (!rm->rm_vault.there) {
		return;
	}
	rw_lock(rm);
	for (uint32_t i = 0; i < 2; i++) {
		apfs_fs_vault_head(&rm->rm_v, i, (uint8_t *)&h[i]);
		whole[i] = b2l_vault_whole(&h[i]);
	}
	if (whole[0] || whole[1]) {
		rm->rm_vault.head = h[!whole[0] || (whole[1] && h[1].number > h[0].number) ? 1 : 0];
	}
	rm->rm_vault.seal = rm->rm_v.seal = rm->rm_vault.head.state != B2L_VAULT_OPENING;
	rw_unlock(rm);
	/* (whoever finds the phone finds no memory of it on the flash: a key that nobody keeps) */
	read_random(swap, sizeof(swap));
	apfs_rw_swap_sealed = b2l_ufs_seal_key(B2L_SEAL_SWAP, swap);
	b2l_wipe(swap, sizeof(swap));
	printf("apfs-rw: %s: vault: state %u, head %llu (%s%s), shut until the phone is unlocked; the swap is%s sealed\n", path, rm->rm_vault.head.state,
	    (unsigned long long)rm->rm_vault.head.number, whole[0] ? "first whole" : "first DAMAGED", whole[1] ? ", second whole" : ", second DAMAGED",
	    apfs_rw_swap_sealed ? "" : " not");
}

/*
 * Is what is said to be sealed really so on the device, and does it come back? Asked once, before the first file is, of a block of an
 * orphan: written with the key and read without it, and with it. 0; EIO: no.
 */
static int
rw_vault_try(struct apfs_rwmount *rm)
{
	struct apfs_fs_attr a = { .mode = S_IFREG | 0600, .pclass = APFS_RW_NO_CLASS };
	uint8_t *some = kalloc_data(3 * 4096, Z_WAITOK | Z_ZERO);
	uint64_t orphan = 0, p = 0, run = 0;
	int error;

	if (some == NULL) {
		return ENOMEM;
	}
	read_random(some, 4096);
	memcpy(some + 4096, some, 4096);
	rw_lock(rm);
	if ((error = rw_may_change(rm, 1)) == 0) {
		rw_begin(rm);
		if ((error = apfs_fs_make_orphan(&rm->rm_v, APFS_SET_PCLASS, &a, &orphan)) == 0) {
			error = apfs_fs_map(&rm->rm_v, orphan, 0, 1, true, &p, &run);
		}
		error = rw_changed(rm, NULL, error, "trying the vault");
	}
	rw_unlock(rm);
	if (error == 0 && (error = rw_dev_io(rm, true, B2L_SEAL_FILES, p * 4096, some + 4096, 4096)) == 0 &&
	    (error = rw_dev_io(rm, false, 0, p * 4096, some + 4096, 4096)) == 0 &&
	    (error = rw_dev_io(rm, false, B2L_SEAL_FILES, p * 4096, some + 8192, 4096)) == 0 &&
	    (memcmp(some, some + 4096, 4096) == 0 || memcmp(some, some + 8192, 4096) != 0)) {
		error = EIO;
	}
	rw_lock(rm);
	if (orphan != 0 && !rm->rm_broken) {
		(void)rw_purge_id(rm, orphan);
	}
	rw_unlock(rm);
	kfree_data(some, 3 * 4096);
	return error;
}

/* Another number on paper, for the vault there is (HEAD as it is) or for one that is made now */
static int
rw_vault_paper(struct b2l_vault_head *h, const uint8_t master[32], char aside[B2L_VAULT_TEXT])
{
	uint8_t paper[B2L_VAULT_PAPER], back[32];
	bool good;

	read_random(paper, sizeof(paper));
	read_random(h->salt, sizeof(h->salt));
	b2l_vault_to_paper(h, paper, master);
	b2l_vault_text(paper, aside);
	/* (and the way back, from the text on) */
	good = b2l_vault_untext(aside, paper) && b2l_vault_from_paper(h, paper, back) && b2l_same(back, master, 32);
	b2l_wipe(paper, sizeof(paper));
	b2l_wipe(back, sizeof(back));
	return good ? 0 : EIO;
}

static int
rw_vault_begin(struct apfs_rwmount *rm, char aside[B2L_VAULT_TEXT])
{
	struct b2l_vault_head h;
	uint8_t master[32], back[32];
	int error;

	bzero(&h, sizeof(h));
	memcpy(h.magic, b2l_vault_magic, sizeof(h.magic));
	h.version = 1;
	read_random(master, sizeof(master));
	if ((error = rw_vault_paper(&h, master, aside)) == 0 && (error = b2l_code_vault(true, master, h.code)) == 0 &&
	    (error = b2l_code_vault(false, back, h.code)) == 0 && !b2l_same(master, back, 32)) {
		error = EIO;
	}
	/* (the key is the disk's before it is the volume's: nothing asks for it yet) */
	if (error == 0) {
		uint8_t keys[64];

		b2l_vault_file_keys(master, keys);
		error = !b2l_ufs_seal_key(B2L_SEAL_FILES, keys) ? ENOTSUP : rw_vault_try(rm);
		b2l_wipe(keys, sizeof(keys));
		if (error == 0) {
			rw_vault_says(rm, false, true); /* (from the moment the volume has a vault nobody finds it shut) */
			error = rw_vault_write(rm, B2L_VAULT_SEALING, &h);
			rw_vault_says(rm, error == 0, error == 0);
		}
		if (error == 0) {
			rw_vault_ask(rm);
		} else {
			(void)b2l_ufs_seal_key(B2L_SEAL_FILES, NULL);
		}
	}
	b2l_wipe(master, sizeof(master));
	b2l_wipe(back, sizeof(back));
	return error;
}

static const char *
rw_vault_says_state(const struct apfs_rwmount *rm)
{
	static const char *const names[] = { "its head is DAMAGED", "on, and files are being sealed", "on, and free blocks are written over", "on",
		"being switched off, and files are being opened" };

	return !rm->rm_vault.there ? "off" : names[rm->rm_vault.head.state];
}

/* How things are, for the console: what is of which class, sealed or not, and who asked for what before the code was entered */
static size_t
rw_vault_status(struct apfs_rwmount *rm, char *out, size_t room)
{
	struct apfs_fs_sealed *sum = kalloc_data(sizeof(*sum), Z_WAITOK | Z_ZERO);
	const uint64_t t0 = mach_absolute_time();
	uint64_t at = 0;
	size_t n = 0;
	int error = sum == NULL ? ENOMEM : 0;

	do {
		if (error == 0) {
			rw_lock_shared(rm);
			error = apfs_fs_sealed(&rm->rm_v, &at, RW_VAULT_LOOK, false, sum);
			rw_unlock_shared(rm);
		}
	} while (error == 0 && at != 0);
	n += (size_t)snprintf(out + n, room - n, "vault: %s%s\n", rw_vault_says_state(rm), !rm->rm_vault.there ? "" : rm->rm_vault.key ? "; open" : "; SHUT");
	for (uint32_t c = 1; error == 0 && c < 9; c++) {
		static const char *const names[] = { "", "A", "B", "C", "D", "E", "F", "CX", "none" };

		if (sum->files[c] != 0) {
			n += (size_t)snprintf(out + n, room - n, "  class %s%s: %llu files, %llu MB in the clear, %llu MB sealed\n", names[c],
			    apfs_fs_protects(c, "") ? " (protected)" : "", sum->files[c], sum->blocks[c][0] >> 8, sum->blocks[c][1] >> 8);
		}
	}
	n += (size_t)snprintf(out + n, room - n, "  %llu not as they should be; counted in %llu ms (%d); the swap is %s; the processor takes %u us for a MiB\n", error == 0 ? sum->wrong : 0,
	    (unsigned long long)rw_us(t0) / 1000, error, apfs_rw_swap_sealed ? "sealed" : "in the clear", b2l_ufs_seal_speed());
	if (sum != NULL) {
		kfree_data(sum, sizeof(*sum));
	}
	lck_mtx_lock(&apfs_rw_early_lock);
	for (uint32_t i = 0; i < 24 && apfs_rw_early_who[i].count != 0 && n + 80 < room; i++) {
		n += (size_t)snprintf(out + n, room - n, "  before the code: %s, class %u, %u times\n", apfs_rw_early_who[i].who,
		    apfs_rw_early_who[i].pclass, apfs_rw_early_who[i].count);
	}
	if (apfs_rw_early_more != 0 && n + 80 < room) {
		n += (size_t)snprintf(out + n, room - n, "  before the code: others, %u times\n", apfs_rw_early_more);
	}
	lck_mtx_unlock(&apfs_rw_early_lock);
	return n;
}

/* The console's word (b2l_usb_gadget.c): what it did, or why not, into OUT; a number for paper into ASIDE, which goes into no log */
void
apfs_rw_vault(const char *path, const char *verb, const char *arg, char *out, size_t room, char aside[B2L_VAULT_TEXT])
{
	struct apfs_rwmount *rm = rw_vault_hold(path);
	const char *say = NULL;
	int error = 0;

	aside[0] = out[0] = 0;
	if (rm == NULL || rm->rm_broken) {
		say = "there is no such volume that is written to";
	} else if (strcmp(verb, "on") == 0) {
		if (apfs_rw_vault_on == 0) {
			say = "b2l_vault=0: not with this start";
		} else if (rm->rm_vault.there && rm->rm_vault.head.state == B2L_VAULT_OPENING) {
			say = "it is being switched off: first that";
		} else if (rm->rm_vault.there) {
			say = "it is on";
		} else if (!b2l_code_there()) {
			say = "there is no unlock code: first one is set in Settings";
		} else if (b2l_ufs_seal_speed() == 0) {
			say = "this processor has no instructions for it";
		} else if (strcmp(arg, "encrypt") != 0) {
			say = "this seals your files under the unlock code. Without the code AND without the number that is shown then, once, they are lost for "
			    "good. If that is understood: vault on encrypt";
		} else if ((error = rw_vault_begin(rm, aside)) == 0) {
			say = "it is on. Write the number down now, on paper; it is not shown again (vault paper makes another)";
		}
	} else if (strcmp(verb, "off") == 0 || strcmp(verb, "paper") == 0 || strcmp(verb, "key") == 0) {
		uint8_t secret[32];

		if (!rm->rm_vault.there) {
			say = "it is not on";
		} else if (strcmp(verb, "key") == 0) {
			if (rm->rm_vault.key) {
				say = "it is open";
			} else if (!b2l_vault_untext(arg, secret)) {
				say = "that number was not copied right";
			} else if ((error = rw_vault_open(rm, secret)) == 0) {
				say = "open";
			}
		} else if (!rm->rm_vault.key) {
			say = "it is shut: first the phone is unlocked with the code, or vault key NUMBER";
		} else if (strcmp(verb, "paper") == 0) {
			struct b2l_vault_head h = rm->rm_vault.head;

			if ((error = b2l_code_vault(false, secret, h.code)) == 0 && (error = rw_vault_paper(&h, secret, aside)) == 0 &&
			    (error = rw_vault_write(rm, h.state, &h)) == 0) {
				say = "the number on paper is this from now on; the one before opens nothing any more";
			}
		} else if (strcmp(arg, "decrypt") != 0) {
			say = "every file is written in the clear again. If that is understood: vault off decrypt";
		} else if ((error = rw_vault_write(rm, B2L_VAULT_OPENING, NULL)) == 0) {
			rw_vault_says(rm, false, true);
			rw_vault_ask(rm);
			say = "the files are being opened; vault says how far it is";
		}
		b2l_wipe(secret, sizeof(secret));
	} else {
		(void)rw_vault_status(rm, out, room);
	}
	if (error != 0) {
		b2l_wipe(aside, B2L_VAULT_TEXT);
		(void)snprintf(out, room, "vault: refused (%d%s): nothing was changed\n", error, error == EPERM ? ", the phone is locked since its start" : "");
	} else if (say != NULL) {
		(void)snprintf(out, room, "vault: %s\n", say);
	}
	rw_vault_drop(rm);
}

static int
rw_purge_cb(void *ctx, uint64_t id)
{
	return rw_purge_id(ctx, id);
}

/* The container's live checkpoint read, and the volume in it (the lock held) */
static int
rw_open(struct apfs_rwmount *rm)
{
	int error = apfs_w_open(&rm->rm_w, &rm->rm_dev);

	apfs_w_set_deferred(&rm->rm_w, true);
	rm->rm_w.cache_lock = rw_cache_lock;
	rm->rm_w.cache_unlock = rw_cache_unlock;
	rm->rm_w.cache_ctx = &rm->rm_clock;
	return error != 0 ? error : rw_volume_open(rm);
}

static void
rw_free(struct apfs_rwmount *rm)
{
	apfs_wvol_close(&rm->rm_v);
	apfs_w_close(&rm->rm_w);
	if (rm->rm_hash != NULL) {
		kfree_type(struct apfs_rwnode *, APFS_RW_HASH, rm->rm_hash);
	}
	lck_rw_destroy(&rm->rm_lock, &apfs_rw_grp);
	lck_mtx_destroy(&rm->rm_nlock, &apfs_rw_grp);
	lck_mtx_destroy(&rm->rm_cmtx, &apfs_rw_grp);
	lck_mtx_destroy(&rm->rm_clock, &apfs_rw_grp);
	lck_mtx_destroy(&rm->rm_wake, &apfs_rw_grp);
	lck_spin_destroy(&rm->rm_map_spin, &apfs_rw_grp);
	lck_spin_destroy(&rm->rm_mark_spin, &apfs_rw_grp);
	kfree_type(struct apfs_rwmount, rm);
}

/*
 * DEVVP (opened here, its iocount ours from now on: dropped at unmount, or on a failure) mounted read-write: the
 * container's live checkpoint read, VOLUME (the first if -1) opened, the orphans a crash left purged.
 */
int
apfs_rw_mount(mount_t mp, vnode_t devvp, const char *path, int volume, vfs_context_t ctx)
{
	struct apfs_rwmount *rm;
	struct vfsstatfs *sp;
	struct timespec now;
	uint32_t devblock = 0;
	uint32_t age = 0;
	int error;

	if (PE_parse_boot_argn("b2l_apfs_commit_ms", &age, sizeof(age)) && age >= 100 && age <= 60000) {
		apfs_rw_commit_age_ms = age;
	}
	(void)PE_parse_boot_argn("b2l_apfs_spare", &apfs_rw_spare, sizeof(apfs_rw_spare));
	(void)PE_parse_boot_argn("b2l_apfs_marks", &apfs_rw_marks, sizeof(apfs_rw_marks));
	(void)PE_parse_boot_argn("b2l_apfs_share", &apfs_rw_share, sizeof(apfs_rw_share));
	(void)PE_parse_boot_argn("b2l_dir_sums", &apfs_rw_sums, sizeof(apfs_rw_sums));
	(void)PE_parse_boot_argn("b2l_clone_map", &apfs_rw_clone_map, sizeof(apfs_rw_clone_map));
	(void)PE_parse_boot_argn("b2l_vault", &apfs_rw_vault_on, sizeof(apfs_rw_vault_on));
	if ((error = VNOP_OPEN(devvp, FREAD | FWRITE, ctx)) != 0) {
		vnode_put(devvp);
		return error;
	}
	if (VNOP_IOCTL(devvp, DKIOCGETBLOCKSIZE, (caddr_t)&devblock, 0, ctx) != 0 || devblock == 0 || devblock > 4096 ||
	    4096 % devblock != 0) {
		(void)VNOP_CLOSE(devvp, FREAD | FWRITE, ctx);
		vnode_put(devvp);
		return ENXIO;
	}
	rm = kalloc_type(struct apfs_rwmount, Z_WAITOK | Z_ZERO | Z_NOFAIL);
	lck_rw_init(&rm->rm_lock, &apfs_rw_grp, LCK_ATTR_NULL);
	lck_mtx_init(&rm->rm_nlock, &apfs_rw_grp, LCK_ATTR_NULL);
	lck_mtx_init(&rm->rm_cmtx, &apfs_rw_grp, LCK_ATTR_NULL);
	lck_mtx_init(&rm->rm_clock, &apfs_rw_grp, LCK_ATTR_NULL);
	lck_mtx_init(&rm->rm_wake, &apfs_rw_grp, LCK_ATTR_NULL);
	lck_spin_init(&rm->rm_map_spin, &apfs_rw_grp, LCK_ATTR_NULL);
	lck_spin_init(&rm->rm_mark_spin, &apfs_rw_grp, LCK_ATTR_NULL);
	rm->rm_marked_end = &rm->rm_marked;
	rm->rm_walk_at = mach_absolute_time();
	rm->rm_mp = mp;
	rm->rm_devvp = devvp;
	rm->rm_devblock = devblock;
	rm->rm_volume = volume < 0 ? 0 : volume;
	rm->rm_hash = kalloc_type(struct apfs_rwnode *, APFS_RW_HASH, Z_WAITOK | Z_ZERO | Z_NOFAIL);
	rm->rm_dev.ctx = rm;
	rm->rm_dev.read = rw_dev_read;
	rm->rm_dev.read_data = rw_dev_read;
	rm->rm_dev.write = rw_dev_write;
	rm->rm_dev.flush = rw_dev_flush;
	rm->rm_dev.sealed = rw_dev_sealed;
	nanotime(&now);
	rm->rm_mount_time = rm->rm_last_mtime = (uint32_t)now.tv_sec;

	rw_lock(rm);
	if ((error = rw_open(rm)) == 0) {
		int e = apfs_fs_orphans(&rm->rm_v, rw_purge_cb, rm);

		rw_unlock(rm);
		if (e == 0) {
			e = rw_commit(rm, false);
		}
		rw_lock(rm);
		if (e != 0) {
			/*
			 * S10 port: orphans are space not given back and nothing else: a purge that does not come to an end is
			 * no reason to leave iOS without its data at every start. As the last commit left it, then, orphans and all.
			 */
			printf("apfs-rw: %s: the orphans a crash left stay for now (%d, %s)\n", path, e,
			    rm->rm_w.why != NULL ? rm->rm_w.why : "");
			apfs_wvol_close(&rm->rm_v);
			apfs_w_close(&rm->rm_w);
			rm->rm_dirty = rm->rm_broken = rm->rm_commit_now = false;
			error = rw_open(rm);
		}
	}
	rw_unlock(rm);
	if (error == 0 && !apfs_rw_share && apfs_fs_shares(&rm->rm_v)) {
		(void)rw_part(rm, path);        /* (boot-arg b2l_apfs_share=0: before a kernel that does not know of them) */
	}
	if (error == 0) {
		rw_vault_mounted(rm, path);
	}
	if (error != 0) {
		printf("apfs-rw: %s: not mounted read-write (%d, %s)\n", path, error, rm->rm_w.why != NULL ? rm->rm_w.why : "");
		rw_free(rm);
		(void)VNOP_CLOSE(devvp, FREAD | FWRITE, ctx);
		vnode_put(devvp);
		return error;
	}

	/*
	 * S10 port: VFS asks a device what it can do only for the mounts whose device it found itself.  Without this the
	 * page cache takes the volume for a spinning disk, on a disk of its own, that wants 32 pages at a time.
	 */
	if ((error = vfs_init_io_attributes(devvp, mp)) != 0) {
		printf("apfs-rw: %s: its device does not say what it can do (%d); the defaults stay\n", path, error);
	}
	vfs_setfsprivate(mp, rm);
	vfs_setlocklocal(mp);
	vfs_setextendedsecurity(mp);
	sp = vfs_statfs(mp);
	/*
	 * S10 port (round 154): the volume's device, as APFS and HFS have it. vfs_getnewfsid() puts the filesystem's type number
	 * in the top byte, and ours made st_dev negative: FileProvider's helper takes that for a disk that cannot be, and stops.
	 */
	sp->f_fsid.val[0] = (int32_t)vnode_specrdev(devvp);
	sp->f_fsid.val[1] = vfs_typenum(mp);
	sp->f_bsize = 4096;
	sp->f_iosize = 131072;
	sp->f_blocks = rm->rm_w.block_count;
	sp->f_bfree = sp->f_bavail = apfs_w_space(&rm->rm_w);
	sp->f_bused = sp->f_blocks - sp->f_bfree;
	sp->f_files = sp->f_blocks;
	sp->f_ffree = sp->f_bfree;
	/*
	 * The levels iOS 27 takes for a volume that cannot say them (round 179; HFS's until then): 500 MB, 700 MB, 1 GB and
	 * 2 GB, or a hundredth of the volume where that is more; or 1, 2, 10 and 12 % of a small one.
	 */
	rm->rm_room[0] = (uint32_t)MIN(sp->f_blocks / 100, 128000);
	rm->rm_room[1] = (uint32_t)MIN(sp->f_blocks / 50, 179200);
	rm->rm_room[2] = (uint32_t)MIN(sp->f_blocks / 10, 262144);
	rm->rm_room[3] = (uint32_t)MIN(sp->f_blocks * 12 / 100, MAX(sp->f_blocks / 100, 524288));
	/* S10 port: the device's name alone, which iOS's programs take apart (disk1, its volume 2) */
	strlcpy(sp->f_mntfromname, path, MAXPATHLEN);

	lck_mtx_lock(&apfs_rw_list_lock);
	rm->rm_next = apfs_rw_mounts;
	apfs_rw_mounts = rm;
	lck_mtx_unlock(&apfs_rw_list_lock);
	{
		thread_t th;

		rm->rm_committer_on = true;
		if (kernel_thread_start(rw_committer, rm, &th) == KERN_SUCCESS) {
			thread_set_thread_name(th, "b2l apfs commit");
			thread_deallocate(th);
		} else {
			rm->rm_committer_on = false;
		}
	}
	printf("apfs-rw: %s mounted read-write: volume %d \"%s\", %llu blocks, %llu free, transaction %llu; %llu orphans "
	    "purged\n", path, rm->rm_volume, apfs_wvol_name(&rm->rm_v), (unsigned long long)rm->rm_w.block_count,
	    (unsigned long long)apfs_w_space(&rm->rm_w), (unsigned long long)rm->rm_w.xid, (unsigned long long)rm->rm_purged);
	return 0;
}

int
apfs_rw_unmount(mount_t mp, int mntflags, vfs_context_t ctx)
{
	struct apfs_rwmount *rm = RM(mp);
	int error;

	rw_vault_stop(rm);                      /* (it holds a file at a time) */
	if ((error = vflush(mp, NULLVP, (mntflags & MNT_FORCE) ? FORCECLOSE : 0)) != 0) {
		rm->rm_vault.stop = false;
		return error;
	}
	/*
	 * A volume that takes no more writes is let go of all the same when the phone goes off. VFS told of an error keeps the
	 * mount, and asks it again: of RM, freed below (a panic there, and the system's volume after it never closed).
	 */
	if ((error = rw_commit(rm, false)) != 0 && !(mntflags & MNT_FORCE)) {
		return error;
	}
	lck_mtx_lock(&rm->rm_wake);
	rm->rm_stopping = true;
	wakeup(&rm->rm_dirty);
	while (rm->rm_committer_on) {
		msleep(&rm->rm_committer_on, &rm->rm_wake, PRIBIO, "apfs-rw-stop", NULL);
	}
	lck_mtx_unlock(&rm->rm_wake);
	(void)rw_commit(rm, false);
	printf("apfs-rw: unmounted: %llu commits (%llu MB of their own, %llu ms in them, the longest %llu ms), %llu operations, %llu fsyncs, %llu of them without a commit%s\n",
	    (unsigned long long)rm->rm_commits, (unsigned long long)rm->rm_wrote >> 20, (unsigned long long)rm->rm_commit_us / 1000,
	    (unsigned long long)rm->rm_commit_us_max / 1000, (unsigned long long)rm->rm_ops, (unsigned long long)rm->rm_fsyncs,
	    (unsigned long long)rm->rm_spared, rm->rm_broken ? "; BROKEN, the last changes not written" : "");
	lck_mtx_lock(&apfs_rw_list_lock);
	for (struct apfs_rwmount **pp = &apfs_rw_mounts; *pp != NULL; pp = &(*pp)->rm_next) {
		if (*pp == rm) {
			*pp = rm->rm_next;
			break;
		}
	}
	lck_mtx_unlock(&apfs_rw_list_lock);
	(void)VNOP_CLOSE(rm->rm_devvp, FREAD | FWRITE, ctx);
	vnode_put(rm->rm_devvp);
	vfs_setfsprivate(mp, NULL);
	rw_free(rm);
	return 0;
}

int
apfs_rw_root(mount_t mp, vnode_t *vpp, __unused vfs_context_t ctx)
{
	return rw_vget(RM(mp), APFS_ROOT_DIR_INO_NUM, NULLVP, NULL, vpp);
}

int
apfs_rw_vget(mount_t mp, ino64_t ino, vnode_t *vpp, __unused vfs_context_t ctx)
{
	if (ino < APFS_ROOT_DIR_INO_NUM || ino == APFS_PRIV_DIR_INO_NUM) {
		return ENOENT;
	}
	return rw_vget(RM(mp), (uint64_t)ino, NULLVP, NULL, vpp);
}

int
apfs_rw_sync(mount_t mp, __unused int waitfor, __unused vfs_context_t ctx)
{
	return rw_commit(RM(mp), true);
}

void
apfs_rw_sync_all(void)
{
	for (;;) {
		struct apfs_rwmount *rm;
		bool any = false;

		lck_mtx_lock(&apfs_rw_list_lock);
		for (rm = apfs_rw_mounts; rm != NULL; rm = rm->rm_next) {
			if (rm->rm_dirty && !rm->rm_broken) {
				any = true;
				break;
			}
		}
		lck_mtx_unlock(&apfs_rw_list_lock);
		if (!any) {
			return;
		}
		rw_push_all(rm, true);          /* (the phone goes off: of every file, whatever the list says) */
		if (rw_commit(rm, false) != 0) {
			return;
		}
	}
}

int
apfs_rw_vfs_getattr(mount_t mp, struct vfs_attr *fsap, __unused vfs_context_t ctx)
{
	struct apfs_rwmount *rm = RM(mp);
	struct apfs_superblock *vsb;
	uint64_t free, files, dirs, used;
	uuid_t uuid;
	char name[256];

	rw_lock_shared(rm);
	vsb = VSBW(rm);
	free = apfs_w_space(&rm->rm_w);
	files = vsb->apfs_num_files + vsb->apfs_num_symlinks + vsb->apfs_num_other_fsobjects;
	dirs = vsb->apfs_num_directories;
	used = vsb->apfs_fs_alloc_count;        /* (round 180) this volume's own, as Apple's: not all that is not free in its container */
	memcpy(uuid, vsb->apfs_vol_uuid, sizeof(uuid));
	strlcpy(name, apfs_wvol_name(&rm->rm_v), sizeof(name));
	rw_unlock_shared(rm);

	VFSATTR_RETURN(fsap, f_objcount, files + dirs);
	VFSATTR_RETURN(fsap, f_filecount, files);
	VFSATTR_RETURN(fsap, f_dircount, dirs);
	VFSATTR_RETURN(fsap, f_maxobjcount, rm->rm_w.block_count);
	VFSATTR_RETURN(fsap, f_bsize, 4096);
	VFSATTR_RETURN(fsap, f_iosize, 131072);
	VFSATTR_RETURN(fsap, f_blocks, rm->rm_w.block_count);
	VFSATTR_RETURN(fsap, f_bfree, free);
	VFSATTR_RETURN(fsap, f_bavail, free);
	VFSATTR_RETURN(fsap, f_bused, MIN(used, rm->rm_w.block_count));
	VFSATTR_RETURN(fsap, f_files, rm->rm_w.block_count);
	VFSATTR_RETURN(fsap, f_ffree, free);
	if (VFSATTR_IS_ACTIVE(fsap, f_capabilities)) {
		vol_capabilities_attr_t *cap = &fsap->f_capabilities;

		bzero(cap, sizeof(*cap));
		cap->capabilities[VOL_CAPABILITIES_FORMAT] =
		    VOL_CAP_FMT_PERSISTENTOBJECTIDS | VOL_CAP_FMT_SYMBOLICLINKS | VOL_CAP_FMT_HARDLINKS | VOL_CAP_FMT_JOURNAL |
		    VOL_CAP_FMT_JOURNAL_ACTIVE | VOL_CAP_FMT_SPARSE_FILES | VOL_CAP_FMT_ZERO_RUNS |
		    (rm->rm_v.case_fold ? 0 : VOL_CAP_FMT_CASE_SENSITIVE) | VOL_CAP_FMT_CASE_PRESERVING | VOL_CAP_FMT_FAST_STATFS |
		    VOL_CAP_FMT_2TB_FILESIZE | VOL_CAP_FMT_HIDDEN_FILES | VOL_CAP_FMT_PATH_FROM_ID | VOL_CAP_FMT_DOCUMENT_ID |
		    VOL_CAP_FMT_WRITE_GENERATION_COUNT | (apfs_rw_clone_map != 0 ? VOL_CAP_FMT_CLONE_MAPPING : 0);
		cap->capabilities[VOL_CAPABILITIES_INTERFACES] =
		    VOL_CAP_INT_ATTRLIST | VOL_CAP_INT_ADVLOCK | VOL_CAP_INT_FLOCK | VOL_CAP_INT_EXTENDED_SECURITY |
		    VOL_CAP_INT_EXTENDED_ATTR | VOL_CAP_INT_RENAME_SWAP | VOL_CAP_INT_RENAME_EXCL | VOL_CAP_INT_CLONE;
		cap->valid[VOL_CAPABILITIES_FORMAT] =
		    VOL_CAP_FMT_PERSISTENTOBJECTIDS | VOL_CAP_FMT_SYMBOLICLINKS | VOL_CAP_FMT_HARDLINKS | VOL_CAP_FMT_JOURNAL |
		    VOL_CAP_FMT_JOURNAL_ACTIVE | VOL_CAP_FMT_NO_ROOT_TIMES | VOL_CAP_FMT_SPARSE_FILES | VOL_CAP_FMT_ZERO_RUNS |
		    VOL_CAP_FMT_CASE_SENSITIVE | VOL_CAP_FMT_CASE_PRESERVING | VOL_CAP_FMT_FAST_STATFS | VOL_CAP_FMT_2TB_FILESIZE |
		    VOL_CAP_FMT_OPENDENYMODES | VOL_CAP_FMT_HIDDEN_FILES | VOL_CAP_FMT_PATH_FROM_ID | VOL_CAP_FMT_DOCUMENT_ID |
		    VOL_CAP_FMT_WRITE_GENERATION_COUNT | VOL_CAP_FMT_CLONE_MAPPING;
		cap->valid[VOL_CAPABILITIES_INTERFACES] =
		    VOL_CAP_INT_SEARCHFS | VOL_CAP_INT_ATTRLIST | VOL_CAP_INT_NFSEXPORT | VOL_CAP_INT_READDIRATTR |
		    VOL_CAP_INT_EXCHANGEDATA | VOL_CAP_INT_COPYFILE | VOL_CAP_INT_ALLOCATE | VOL_CAP_INT_VOL_RENAME |
		    VOL_CAP_INT_ADVLOCK | VOL_CAP_INT_FLOCK | VOL_CAP_INT_EXTENDED_SECURITY | VOL_CAP_INT_USERACCESS |
		    VOL_CAP_INT_MANLOCK | VOL_CAP_INT_EXTENDED_ATTR | VOL_CAP_INT_NAMEDSTREAMS | VOL_CAP_INT_RENAME_SWAP |
		    VOL_CAP_INT_RENAME_EXCL | VOL_CAP_INT_CLONE;
		VFSATTR_SET_SUPPORTED(fsap, f_capabilities);
	}
	VFSATTR_RETURN(fsap, f_owner, 0);
	VFSATTR_RETURN(fsap, f_fssubtype, 0);
	VFSATTR_RETURN(fsap, f_signature, 0x4244);
	VFSATTR_RETURN(fsap, f_carbon_fsid, 0);
	VFSATTR_RETURN(fsap, f_quota, 0);
	VFSATTR_RETURN(fsap, f_reserved, 0);
	if (VFSATTR_IS_ACTIVE(fsap, f_fsid)) {
		fsap->f_fsid = vfs_statfs(mp)->f_fsid;
		VFSATTR_SET_SUPPORTED(fsap, f_fsid);
	}
	if (VFSATTR_IS_ACTIVE(fsap, f_create_time) || VFSATTR_IS_ACTIVE(fsap, f_modify_time) ||
	    VFSATTR_IS_ACTIVE(fsap, f_access_time) || VFSATTR_IS_ACTIVE(fsap, f_backup_time)) {
		/* (round 179: made when it was made: until here it was as old as the last start) */
		struct timespec t = { (time_t)rm->rm_mount_time, 0 }, made = rw_made(rm), z = { 0, 0 };

		VFSATTR_RETURN(fsap, f_create_time, made);
		VFSATTR_RETURN(fsap, f_modify_time, t);
		VFSATTR_RETURN(fsap, f_access_time, t);
		VFSATTR_RETURN(fsap, f_backup_time, z);
	}
	if (VFSATTR_IS_ACTIVE(fsap, f_uuid)) {
		memcpy(fsap->f_uuid, uuid, sizeof(uuid_t));
		VFSATTR_SET_SUPPORTED(fsap, f_uuid);
	}
	if (VFSATTR_IS_ACTIVE(fsap, f_attributes)) {
		vol_attributes_attr_t *attr = &fsap->f_attributes;

		attr->validattr.commonattr = ATTR_CMN_VALIDMASK;
		attr->validattr.volattr = ATTR_VOL_VALIDMASK;
		attr->validattr.dirattr = ATTR_DIR_VALIDMASK;
		attr->validattr.fileattr = ATTR_FILE_VALIDMASK;
		attr->validattr.forkattr = 0;
		attr->nativeattr = attr->validattr;
		VFSATTR_SET_SUPPORTED(fsap, f_attributes);
	}
	if (VFSATTR_IS_ACTIVE(fsap, f_vol_name)) {
		strlcpy(fsap->f_vol_name, name, MAXPATHLEN);
		VFSATTR_SET_SUPPORTED(fsap, f_vol_name);
	}
	return 0;
}

/* ---- what it has done: sysctl kern.apfs_rw ---- */

static int
apfs_rw_sysctl(__unused struct sysctl_oid *oidp, __unused void *arg1, __unused int arg2, struct sysctl_req *req)
{
	char *buf = kalloc_data(8192, Z_WAITOK | Z_ZERO | Z_NOFAIL);
	size_t used = 0;
	int error;

	lck_mtx_lock(&apfs_rw_list_lock);
	for (struct apfs_rwmount *rm = apfs_rw_mounts; rm != NULL && used < 4000; rm = rm->rm_next) {
		used += (size_t)snprintf(buf + used, 8192 - used,
		    "%s: xid %llu, %llu free of %llu, %llu commits (%llu ms, longest %llu ms), %llu ops, %llu fsyncs (%llu spared), %llu purged, "
		    "%llu blocks held (%llu dirty)%s%s%s\n", vfs_statfs(rm->rm_mp)->f_mntonname, (unsigned long long)rm->rm_w.xid,
		    (unsigned long long)apfs_w_space(&rm->rm_w), (unsigned long long)rm->rm_w.block_count,
		    (unsigned long long)rm->rm_commits, (unsigned long long)rm->rm_commit_us / 1000,
		    (unsigned long long)rm->rm_commit_us_max / 1000, (unsigned long long)rm->rm_ops,
		    (unsigned long long)rm->rm_fsyncs, (unsigned long long)rm->rm_spared, (unsigned long long)rm->rm_purged, (unsigned long long)rm->rm_w.nblocks,
		    (unsigned long long)rm->rm_w.ndirty, rm->rm_broken ? ", BROKEN at " : "",
		    rm->rm_broken ? rm->rm_broken_why : "", rm->rm_dirty ? ", changes not committed yet" : "");
		used += (size_t)snprintf(buf + used, 8192 - used,
		    "  us/count: device reads %llu/%llu, writes %llu/%llu, flushes %llu/%llu; make %llu/%llu, vnode_create %llu/%llu, "
		    "remove %llu/%llu, purge %llu, blockmap %llu/%llu, a write's metadata %llu/%llu, cluster_write %llu, "
		    "push at close %llu/%llu, the lock waited %llu/%llu (shared %llu/%llu), strategy %llu/%llu, unpacking %llu/%llu "
		    "(%u refused)\n",
		    rm->rm_t_dread, rm->rm_n_dread, rm->rm_t_dwrite, rm->rm_n_dwrite, rm->rm_t_flush, rm->rm_n_flush, rm->rm_t_make,
		    rm->rm_n_make, rm->rm_t_vcreate, rm->rm_n_vcreate, rm->rm_t_remove, rm->rm_n_remove, rm->rm_t_purge, rm->rm_t_map,
		    rm->rm_n_map, rm->rm_t_wmeta, rm->rm_n_wmeta, rm->rm_t_cwrite, rm->rm_t_push, rm->rm_n_push, rm->rm_t_lock,
		    rm->rm_n_lock, rm->rm_t_slock, rm->rm_n_slock, rm->rm_t_strategy, rm->rm_n_strategy, rm->rm_t_unpack,
		    rm->rm_n_unpack, rm->rm_n_bad_pieces);
		used += (size_t)snprintf(buf + used, 8192 - used, "  pages of the files that may have some %llu/%llu (%llu files asked, %u in the list now), "
		    "of all files %llu/%llu, missed by the list %u\n", rm->rm_t_all, rm->rm_n_all, rm->rm_n_asked, rm->rm_nmarked, rm->rm_t_walk,
		    rm->rm_n_walk, rm->rm_missed);
		used += (size_t)snprintf(buf + used, 8192 - used, "  the lock held (us: count, all, longest):");
		for (int i = 0; i < HOLD_SITES && rm->rm_hold[i].name != NULL && used < 7800; i++) {
			used += (size_t)snprintf(buf + used, 8192 - used, " %s %llu/%llu/%llu;", rm->rm_hold[i].name,
			    rm->rm_hold[i].n, rm->rm_hold[i].us, rm->rm_hold[i].max);
		}
		used += (size_t)snprintf(buf + used, 8192 - used, "\n");
	}
	lck_mtx_unlock(&apfs_rw_list_lock);
	error = SYSCTL_OUT(req, buf, used + 1);
	kfree_data(buf, 8192);
	return error;
}

SYSCTL_PROC(_kern, OID_AUTO, apfs_rw, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED | CTLFLAG_KERN, NULL, 0, apfs_rw_sysctl, "A",
    "the read-write APFS volumes: transactions, commits, space");

/*
 * S10 port, round 180: is VP one of the folders on which an iPhone has a volume of its own (patch 0120)? Settings adds up what those
 * take and calls it iOS; the volume around one of these has counted it already.
 */
bool b2l_folder_for_volume(vnode_t vp);
bool
b2l_folder_for_volume(vnode_t vp)
{
	static const char *const places[] = { "/private/preboot", "/private/xarts", "/private/var/hardware" };
	char path[32];                  /* (a longer one is none of them: ENOSPC) */
	int size = sizeof(path);

	if (vp == NULLVP || !vnode_isdir(vp) || vn_getpath(vp, path, &size) != 0) {
		return false;
	}
	for (unsigned i = 0; i < sizeof(places) / sizeof(places[0]); i++) {
		if (strncmp(path, places[i], sizeof(path)) == 0) {
			return true;
		}
	}
	return false;
}
