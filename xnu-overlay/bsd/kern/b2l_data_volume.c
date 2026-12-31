/* SPDX-License-Identifier: MIT
 * iOS's data on APFS (round 142).
 *
 * /private/var may be a volume of its own, whatever the root is on, in the
 * parts of USERDATA described by b2l_data_volume.h, kept by hakios' APFS
 * (bsd/miscfs/apfs). It is mounted here, after the root and /dev and before
 * anything is written to /private/var: launchd and all of iOS find it there.
 *
 * When there is none, or it does not mount, /private/var is the root's own
 * folder, which still has what it had on the day of the move: iOS starts, with
 * the data of then. b2l_data_apfs=0 among the boot arguments asks for that.
 */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/kernel.h>
#include <sys/mount_internal.h>
#include <sys/vnode_internal.h>
#include <sys/disk.h>
#include <sys/fcntl.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <mach/mach_time.h>
#include <pexpert/pexpert.h>
#include <vm/vm_protos.h>
#include "../dev/b2l_ufs_disk.h"
#include "b2l_data_volume.h"
#include "../dev/b2l_data_volume.h"
#include "b2l_timed_pair.h"

#define B2L_DATA_MOUNT_AT "/private/var"
#define B2L_DATA_DEVICE   "/dev/disk1s2,rw"
/*
 * What the kernel puts out of memory stays on the root: writing memory out must
 * not wait for memory, and the data volume's trees may need some. HFS+ does it
 * since the first day; a root on APFS (round 152) keeps in memory where all of
 * the file's blocks are (rw_fix, apfs_rw.c).
 */
#define B2L_DATA_SWAP     "/private/b2l-swapfile"

extern vnode_t rootvnode;
/* iokit/Kernel/arm/B2LStorage.cpp */
extern void B2LStoragePublish(unsigned long long bytes, unsigned block, int major, int minor, int systemVolume, int dataVolume);
static mount_t b2l_data_mount;

bool
b2l_on_system_volumes(vnode_t vp)
{
	const mount_t mp = vnode_mount(vp);
	return mp == vnode_mount(rootvnode) || (b2l_data_mount != NULL && mp == b2l_data_mount);
}

/* Asked by apfs_rw.c: is this one of the threads that make memory free, for whom waiting is a risk? */
bool hakios_vm_privileged(void);
bool
hakios_vm_privileged(void)
{
	const boolean_t privileged = set_vm_privilege(TRUE);

	if (!privileged) {
		(void)set_vm_privilege(FALSE);
	}
	return privileged;
}

/*
 * apfs_vnops.c, the read-only volumes' layer, shares out the time a long wait took with what hakios' scheduler counts
 * for a thread. This kernel does not count it, and mounts no volume read-only: nothing ran, nothing was runnable.
 */
void thread_runnable_and_run_self(uint64_t *runnable, uint64_t *run);
void
thread_runnable_and_run_self(uint64_t *runnable, uint64_t *run)
{
	*runnable = *run = 0;
}

/*
 * Round 145. timed keeps on the disk the last date it was sure of next to what its clock said then, and that clock
 * starts again with the phone. A pair older than the start is "RTC reset likely. Cache invalid.", and timed then takes
 * the date the file was written for the time: boot 152 started with the right date from the PMIC, and 16 s in iOS put
 * it back by 464 s, to stay so until there was a network. (It also told the PMIC.) With the file empty timed says
 * "Cache is empty." and leaves the time alone, as after an erase; it writes the file again at its first good date.
 *
 * Only when the PMIC had a date: without one the file's is the better of the two. No program has started yet.
 *
 * Round 149: and only when the pair is not of the count this start goes on with (b2l_timed_pair.h).
 */
#define B2L_TIMED_CACHE   B2L_DATA_MOUNT_AT "/db/timed/com.apple.timed.plist"
#define B2L_CLOCK_MOVED   "/usr/local/lib/.b2l-clock-moved"      /* one byte: the PMIC's clock was set after this start's reading */
extern bool b2l_clock_date_known(void);         /* B2LPlatformExpert.cpp */
extern bool b2l_clock_kept(void);
extern uint64_t b2l_monotonic_usecs(uint64_t continuous);

/* The first bytes of a file, read or written; how many, or -1 (no such file, for a read). */
static int
b2l_clock_file(const char *path, void *bytes, int n, bool write, vfs_context_t ctx)
{
	const int mode = write ? FREAD | FWRITE : FREAD;
	vnode_t vp = NULLVP;
	int resid = 0, done = -1;

	if (vnode_open(path, write ? mode | O_CREAT : mode, 0644, VNODE_LOOKUP_NOFOLLOW, &vp, ctx) != 0) {
		return -1;
	}
	if (vnode_isreg(vp) && vn_rdwr(write ? UIO_WRITE : UIO_READ, vp, bytes, n, 0, UIO_SYSSPACE, write ? IO_SYNC : 0,
	    vfs_context_ucred(ctx), &resid, vfs_context_proc(ctx)) == 0 && (!write || VNOP_IOCTL(vp, F_FULLFSYNC, NULL, 0, ctx) == 0)) {
		done = n - resid;
	}
	return vnode_close(vp, mode, ctx) == 0 ? done : -1;
}

/* B2LPlatformExpert.cpp, from settimeofday's caller: the PMIC's clock is about to be set. false: this cannot be kept. */
bool b2l_clock_moves(void);
bool
b2l_clock_moves(void)
{
	char one = '1';

	return b2l_clock_file(B2L_CLOCK_MOVED, &one, 1, true, vfs_context_kernel()) == 1;
}

/* An emptied file: 0, or an error. O_TRUNC is open(2)'s work, not vnode_open's: the size is set here. */
static int
b2l_clock_file_empty(const char *path, vfs_context_t ctx)
{
	struct vnode_attr va;
	vnode_t vp = NULLVP;
	int error = vnode_open(path, FWRITE, 0, VNODE_LOOKUP_NOFOLLOW, &vp, ctx), closed;

	if (error) {
		return error;
	}
	VATTR_INIT(&va);
	VATTR_SET(&va, va_data_size, 0);
	error = vnode_isreg(vp) ? vnode_setattr(vp, &va, ctx) : EINVAL;
	closed = vnode_close(vp, FWRITE, ctx);
	return error ? error : closed;
}

static void
b2l_timed_cache_look(vfs_context_t ctx)
{
	static uint8_t bytes[B2L_TIMED_FILE_MOST];
	char mark = 0;
	uint64_t then = 0, now = 0;
	int error;

	if (!b2l_clock_date_known()) {
		printf("B2L DATA: the PMIC has no date: timed keeps the one of its file\n");
		return;
	}
	const bool moved = b2l_clock_file(B2L_CLOCK_MOVED, &mark, 1, false, ctx) == 1;
	if (b2l_clock_kept() && !moved) {
		const int n = b2l_clock_file(B2L_TIMED_CACHE, bytes, (int)sizeof(bytes), false, ctx);
		then = n > 0 && n < (int)sizeof(bytes) ? b2l_timed_pair_seconds(bytes, (size_t)n) : 0;
		now = b2l_monotonic_usecs(mach_continuous_time()) / USEC_PER_SEC;
		if (b2l_timed_pair_good(then, now)) {
			printf("B2L DATA: timed goes on from its pair of the last start, %llu s ago\n", now - then);
			return;
		}
	}
	error = b2l_clock_file_empty(B2L_TIMED_CACHE, ctx);
	if (moved && (error == 0 || error == ENOENT)) {
		(void)b2l_clock_file_empty(B2L_CLOCK_MOVED, ctx);       /* the pairs from now on are of this start's count */
	}
	printf("B2L DATA: timed's pair of the last start %s%s (error=%d)\n", error ? "not emptied" : "emptied: the PMIC's date stands",
	    moved ? "; its clock was set since" : !b2l_clock_kept() || then == 0 ? "" : "; it is of another count", error);
}

/*
 * Round 152: the system volume lies inside the data volume, which keeps its blocks as those of a file nobody opens
 * (B2L_SYSTEM_FILE). Is it there, and are they exactly the ones the root was started from? If not, some day the data
 * volume would give them to something else.
 */
static int
b2l_system_kept(vfs_context_t ctx)
{
	static char path[] = B2L_DATA_MOUNT_AT "/" B2L_SYSTEM_FILE;
	uint64_t at, bytes, done = 0;
	vnode_t vp = NULLVP;
	int error = 0;

	if (!b2l_ufs_system_in_data(0, &at, &bytes)) {
		return 0;                       /* the root is the HFS+ one, or its place is not the data volume's */
	}
	if ((error = vnode_lookup(path, VNODE_LOOKUP_NOFOLLOW, &vp, ctx)) != 0) {
		return error;
	}
	for (unsigned n = 0; !error && b2l_ufs_system_in_data(n, &at, &bytes); n++) {
		for (uint64_t k = 0; !error && k < bytes;) {
			const uint64_t want = MIN(bytes - k, 1ULL << 30);
			daddr64_t block = -1;
			size_t run = 0;

			error = VNOP_BLOCKMAP(vp, (off_t)(done + k), (size_t)want, &block, &run, NULL, VNODE_READ, ctx);
			if (!error && (block < 0 || run == 0 || (uint64_t)block * vfs_devblocksize(vnode_mount(vp)) != at + k)) {
				error = ESTALE;
			}
			k += run;
		}
		done += bytes;
	}
	vnode_put(vp);
	return error;
}

static void
b2l_data_volume_look(void)
{
	static char at[] = B2L_DATA_MOUNT_AT, device[] = B2L_DATA_DEVICE;
	vfs_context_t ctx = vfs_context_kernel();
	int wanted = 1;
	uint64_t bytes = 0, ns = 0, begin;
	vnode_t vp = NULLVP;
	int error;

	(void)PE_parse_boot_argn("b2l_data_apfs", &wanted, sizeof(wanted));
	if (!b2l_ufs_data_disk(&bytes)) {
		printf("B2L DATA: no data volume: /private/var is the root's\n");
		return;
	}
	if (!wanted) {
		printf("B2L DATA: data volume of %llu MiB not wanted: /private/var is the root's\n", bytes >> 20);
		return;
	}
	begin = mach_absolute_time();
	error = kernel_mount("apfs", NULLVP, NULLVP, at, device, sizeof(device), 0, KERNEL_MOUNT_NOAUTH, ctx);
	absolutetime_to_nanoseconds(mach_absolute_time() - begin, &ns);
	if (!error) {
		error = vnode_lookup(at, 0, &vp, ctx);
	}
	if (!error) {
		if (vnode_mount(vp) == vnode_mount(rootvnode)) {
			error = ENOENT;
		} else {
			b2l_data_mount = vnode_mount(vp);
		}
		vnode_put(vp);
	}
	if (error) {
		printf("B2L DATA: data volume of %llu MiB not mounted (error=%d): /private/var is the root's\n", bytes >> 20, error);
		return;
	}
	if ((error = b2l_system_kept(ctx)) != 0) {
		panic("B2L DATA: the data volume does not keep the system volume's place (error=%d)", error);
	}
	strlcpy(swapfilename, B2L_DATA_SWAP, sizeof(swapfilename));
	b2l_timed_cache_look(ctx);
	printf("B2L DATA: APFS volume of %llu MiB on /private/var in %llu ms; free %llu MiB\n", bytes >> 20, ns / 1000000,
	    (vfs_statfs(b2l_data_mount)->f_bavail * vfs_statfs(b2l_data_mount)->f_bsize) >> 20);
}

void
b2l_data_volume_mount(void)
{
	uint64_t bytes;
	uint32_t block;
	dev_t dev;

	b2l_data_volume_look();
	/* what is there now, in the registry, before launchd asks (round 177) */
	if (b2l_ufs_flash(&bytes, &block, &dev)) {
		B2LStoragePublish(bytes, block, major(dev), minor(dev), b2l_ufs_is_system(rootdev), b2l_data_mount != NULL);
	}
}
