/* SPDX-License-Identifier: MIT
 * iOS's data on APFS (round 142).
 *
 * The root is HFS and stays so; /private/var may be a volume of its own, in
 * the parts of USERDATA described by b2l_data_volume.h, kept by hakios' APFS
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

#define B2L_DATA_MOUNT_AT "/private/var"
#define B2L_DATA_DEVICE   "/dev/disk1s2,rw"
/*
 * What the kernel puts out of memory stays on the root, whose file system does it
 * since the first day: writing memory out must not wait for memory, and the data
 * volume's trees may need some.
 */
#define B2L_DATA_SWAP     "/private/b2l-swapfile"

extern vnode_t rootvnode;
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
 */
#define B2L_TIMED_CACHE   B2L_DATA_MOUNT_AT "/db/timed/com.apple.timed.plist"
extern bool b2l_clock_date_known(void);         /* B2LPlatformExpert.cpp */

static void
b2l_timed_cache_forget(vfs_context_t ctx)
{
	struct vnode_attr va;
	vnode_t vp = NULLVP;
	int error;

	if (!b2l_clock_date_known()) {
		printf("B2L DATA: the PMIC has no date: timed keeps the one of its file\n");
		return;
	}
	/* O_TRUNC is open(2)'s work, not vnode_open's: the size is set here. */
	error = vnode_open(B2L_TIMED_CACHE, FWRITE, 0, VNODE_LOOKUP_NOFOLLOW, &vp, ctx);
	if (!error) {
		int closed;

		VATTR_INIT(&va);
		VATTR_SET(&va, va_data_size, 0);
		error = vnode_isreg(vp) ? vnode_setattr(vp, &va, ctx) : EINVAL;
		closed = vnode_close(vp, FWRITE, ctx);
		error = error ? error : closed;
	}
	printf("B2L DATA: timed's pair of the last start %s (error=%d)\n", error ? "not emptied" : "emptied: the PMIC's date stands",
	    error);
}

void
b2l_data_volume_mount(void)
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
	strlcpy(swapfilename, B2L_DATA_SWAP, sizeof(swapfilename));
	b2l_timed_cache_forget(ctx);
	printf("B2L DATA: APFS volume of %llu MiB on /private/var in %llu ms; free %llu MiB\n", bytes >> 20, ns / 1000000,
	    (vfs_statfs(b2l_data_mount)->f_bavail * vfs_statfs(b2l_data_mount)->f_bsize) >> 20);
}
