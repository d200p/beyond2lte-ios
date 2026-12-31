/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * S10 port, round 172: where a file from the PC is written, see b2l_usb_send.h. The installer (userspace/ipa27/ipa_install.m) makes the
 * folder when SpringBoard has started, and watches it: "file" has the bytes, and "ready" is written once all of them are there and
 * right; it has the name, and a line's end after it. The installer takes both away.
 *
 * Both are root's, and so they say where they come from: nothing else that can write in that folder can make a file of root's, and
 * the installer, which asks nobody about what comes from here (the owner's key was the answer), looks at that first.
 *
 * Round 177: a pack of weights for iOS's neural networks (b2l_weights.h) is not the installer's: it is unpacked here, before the PC is
 * told that it is there. What is made of it has UF_NODUMP, which nothing in iOS's system has or asks about: that is how it is known.
 */
#ifdef ARM64_BOARD_CONFIG_B2L
#include <kern/kalloc.h>
#include <kern/sched_prim.h>
#include <kern/thread.h>
#include <libkern/crc.h>
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <mach/thread_act.h>
#include <string.h>
#include <sys/errno.h>
#include <sys/fcntl.h>
#include <sys/kauth.h>
#include <sys/mount.h>
#include <sys/param.h>
#include <sys/proc.h>
#include <sys/stat.h>
#include <sys/systm.h>
#include <sys/uio.h>
#include <sys/vnode.h>
#include <sys/vnode_if.h>
#include <sys/vnode_internal.h>
#include "b2l_usb_send.h"
#include "b2l_weights.h"

int unlink1(vfs_context_t, vnode_t, user_addr_t, enum uio_seg, int);    /* bsd/vfs/vfs_syscalls.c */

#define SEND_FOLDER     "/private/var/mobile/Library/Caches/dev.b2l.send"
#define SEND_SPARE      (1ull << 30)            /* what is left free besides */

static vnode_t send_vp;

/* a file there made, or emptied; open for writing. No link is followed, wherever in the path. */
static int
send_file(const char *path, vnode_t *vpp)
{
	const vfs_context_t ctx = vfs_context_kernel();
	struct vnode_attr va;
	int error = vnode_open(path, FREAD | FWRITE | O_CREAT, 0644, VNODE_LOOKUP_NOFOLLOW_ANY, vpp, ctx);

	if (error != 0) {
		return error;
	}
	VATTR_INIT(&va);
	VATTR_SET(&va, va_data_size, 0);
	VATTR_SET(&va, va_uid, 0);
	VATTR_SET(&va, va_gid, 0);
	VATTR_SET(&va, va_mode, 0644);
	error = vnode_isreg(*vpp) ? vnode_setattr(*vpp, &va, ctx) : EINVAL;
	if (error != 0) {
		(void)vnode_close(*vpp, FREAD | FWRITE, ctx);
		*vpp = NULLVP;
	}
	return error;
}

static int
send_bytes(vnode_t vp, uint64_t at, const void *bytes, uint32_t n)
{
	const vfs_context_t ctx = vfs_context_kernel();
	int resid = 0;
	const int error = vn_rdwr(UIO_WRITE, vp, __DECONST(caddr_t, bytes), (int)n, (off_t)at, UIO_SYSSPACE, 0, vfs_context_ucred(ctx),
	    &resid, vfs_context_proc(ctx));

	return error != 0 ? error : resid != 0 ? EIO : 0;
}

int
b2l_send_open(uint64_t size)
{
	vnode_t before = NULLVP;
	int error;

	if (vnode_lookup(SEND_FOLDER "/ready", VNODE_LOOKUP_NOFOLLOW_ANY, &before, vfs_context_kernel()) == 0) {
		vnode_put(before);
		return EBUSY;                   /* the one before was not taken yet: its bytes stay as they are */
	}
	error = send_file(SEND_FOLDER "/file", &send_vp);
	if (error == 0) {
		const struct vfsstatfs *st = vfs_statfs(vnode_mount(send_vp));

		if (st->f_bavail * st->f_bsize < size + SEND_SPARE) {
			error = ENOSPC;
			(void)vnode_close(send_vp, FREAD | FWRITE, vfs_context_kernel());
			send_vp = NULLVP;
		}
	}
	return error;
}

int
b2l_send_write(uint64_t at, const void *bytes, uint32_t n)
{
	return send_vp == NULLVP ? EBADF : send_bytes(send_vp, at, bytes, n);
}

/* ---- a pack of weights (b2l_weights.h) ---- */

static vnode_t weights_vp;

static int
weights_read(uint64_t at, void *to, uint32_t n)
{
	const vfs_context_t ctx = vfs_context_kernel();
	int resid = 0;
	const int error = vn_rdwr(UIO_READ, send_vp, (caddr_t)to, (int)n, (off_t)at, UIO_SYSSPACE, 0, vfs_context_ucred(ctx), &resid, vfs_context_proc(ctx));

	return error != 0 ? error : resid != 0 ? EIO : 0;
}

static int
weights_look(const char *path, uint64_t *bytes)
{
	const vfs_context_t ctx = vfs_context_kernel();
	struct vnode_attr va;
	vnode_t vp = NULLVP;
	int error = vnode_lookup(path, VNODE_LOOKUP_NOFOLLOW_ANY, &vp, ctx);

	if (error != 0) {
		return error == ENOENT ? B2L_WEIGHTS_NOTHING : B2L_WEIGHTS_UNKNOWN;
	}
	VATTR_INIT(&va);
	VATTR_WANTED(&va, va_flags);
	VATTR_WANTED(&va, va_mode);
	VATTR_WANTED(&va, va_data_size);
	error = vnode_isreg(vp) && vnode_mount(vp) == vnode_mount(rootvnode) ? vnode_getattr(vp, &va, ctx) : EINVAL;
	vnode_put(vp);
	if (error != 0 || !VATTR_IS_SUPPORTED(&va, va_flags) || !VATTR_IS_SUPPORTED(&va, va_mode) || !VATTR_IS_SUPPORTED(&va, va_data_size)) {
		return B2L_WEIGHTS_UNKNOWN;
	}
	*bytes = va.va_data_size;
	return (va.va_flags & UF_NODUMP) == 0 ? B2L_WEIGHTS_THEIRS : (va.va_mode & ACCESSPERMS) == 0 ? B2L_WEIGHTS_PART : B2L_WEIGHTS_WHOLE;
}

static uint64_t
weights_room(void)
{
	const struct vfsstatfs *const st = vfs_statfs(vnode_mount(rootvnode));

	return vfs_isrdonly(vnode_mount(rootvnode)) ? 0 : st->f_bavail * st->f_bsize;
}

static int
weights_begin(const char *path)
{
	const vfs_context_t ctx = vfs_context_kernel();
	struct vnode_attr va;
	int error = vnode_open(path, FREAD | FWRITE | O_CREAT, 0, VNODE_LOOKUP_NOFOLLOW_ANY, &weights_vp, ctx);

	if (error != 0) {
		weights_vp = NULLVP;
		return error;
	}
	/* (the mark first: whatever happens after it, the file is known as ours) */
	VATTR_INIT(&va);
	VATTR_SET(&va, va_flags, UF_NODUMP);
	VATTR_SET(&va, va_mode, 0);
	VATTR_SET(&va, va_uid, 0);
	VATTR_SET(&va, va_gid, 0);
	error = vnode_isreg(weights_vp) ? vnode_setattr(weights_vp, &va, ctx) : EINVAL;
	if (error == 0) {
		VATTR_INIT(&va);
		VATTR_SET(&va, va_data_size, 0);
		error = vnode_setattr(weights_vp, &va, ctx);
	}
	if (error != 0) {
		(void)vnode_close(weights_vp, FREAD | FWRITE, ctx);
		weights_vp = NULLVP;
	}
	return error;
}

static int
weights_write(uint64_t at, const void *from, uint32_t n)
{
	return send_bytes(weights_vp, at, from, n);
}

static int
weights_end(bool whole)
{
	const vfs_context_t ctx = vfs_context_kernel();
	int error = 0;

	if (whole && (error = VNOP_FSYNC(weights_vp, MNT_WAIT, ctx)) == 0) {
		struct vnode_attr va;

		VATTR_INIT(&va);
		VATTR_SET(&va, va_mode, 0644);
		error = vnode_setattr(weights_vp, &va, ctx);
	}
	const int closed = vnode_close(weights_vp, FREAD | FWRITE, ctx);

	weights_vp = NULLVP;
	return error != 0 ? error : closed;
}

static int
weights_remove(const char *path)
{
	return unlink1(vfs_context_kernel(), NULLVP, CAST_USER_ADDR_T(path), UIO_SYSSPACE, VNODE_REMOVE_NODELETEBUSY);
}

/* The pack is in `send_vp'. An error for the PC, 0: all of it is where it belongs. */
static int
weights_unpack(void)
{
	static const struct b2l_weights_ops ops = {
		.read = weights_read, .look = weights_look, .room = weights_room, .begin = weights_begin, .write = weights_write, .end = weights_end,
		.remove = weights_remove,
	};
	const vfs_context_t ctx = vfs_context_kernel();
	struct vnode_attr va;
	uint8_t *piece;
	int error;

	VATTR_INIT(&va);
	VATTR_WANTED(&va, va_data_size);
	if ((error = vnode_getattr(send_vp, &va, ctx)) != 0) {
		return error;
	}
	if ((piece = kalloc_data(B2L_SEND_PIECE, Z_WAITOK)) == NULL) {
		return ENOMEM;
	}
	const struct b2l_weights_said said = b2l_weights_run(&ops, va.va_data_size, piece, B2L_SEND_PIECE);

	kfree_data(piece, B2L_SEND_PIECE);
	if (said.made != 0 || said.gone != 0) {
		(void)VFS_SYNC(vnode_mount(rootvnode), MNT_WAIT, ctx);
	}
	if (said.wrong != NULL) {
		printf("B2L WEIGHTS: NOT done: the pack %s (file %u of %u, error %d); %u made, %u gone\n", said.wrong, said.at, said.files, said.error, said.made, said.gone);
		return said.error > 0 ? said.error : EINVAL;
	}
	printf("B2L WEIGHTS: done: %u made (%llu MB), %u were there, %u gone\n", said.made, said.bytes / 1000000, said.there, said.gone);
	return 0;
}

/* NAME NULL: it is not all there, and its bytes go. */
int
b2l_send_close(const char *name, uint32_t name_bytes)
{
	const vfs_context_t ctx = vfs_context_kernel();
	const bool weights = name != NULL && name_bytes == strlen(B2L_WEIGHTS_NAME) && memcmp(name, B2L_WEIGHTS_NAME, name_bytes) == 0;
	vnode_t ready = NULLVP;
	int error = 0, closed;

	if (send_vp == NULLVP) {
		return EBADF;
	}
	if (weights) {
		error = weights_unpack();
		name = NULL;                    /* nobody else is told of it, and its bytes go */
	}
	if (name == NULL) {
		struct vnode_attr va;

		VATTR_INIT(&va);
		VATTR_SET(&va, va_data_size, 0);
		closed = vnode_setattr(send_vp, &va, ctx);
		error = error != 0 ? error : closed;
	}
	closed = vnode_close(send_vp, FREAD | FWRITE, ctx);
	send_vp = NULLVP;
	if (name == NULL || closed != 0) {
		return error != 0 ? error : closed;
	}
	if ((error = send_file(SEND_FOLDER "/ready", &ready)) != 0) {
		return error;
	}
	if ((error = send_bytes(ready, 0, name, name_bytes)) == 0) {
		error = send_bytes(ready, name_bytes, "\n", 1);         /* (last: without it the name may be half there) */
	}
	closed = vnode_close(ready, FREAD | FWRITE, ctx);
	return error != 0 ? error : closed;
}

static void
send_thread(void *arg, __unused wait_result_t w)
{
	struct b2l_send *const s = arg;
	int r;

	while ((r = b2l_send_step(s)) != B2L_SEND_END) {
		if (r == B2L_SEND_WAIT) {
			/* (a wake-up that came just before is not lost for long) */
			(void)assert_wait_timeout((event_t)s, THREAD_UNINT, 10, NSEC_PER_MSEC);
			(void)thread_block(THREAD_CONTINUE_NULL);
		}
	}
	thread_terminate(current_thread());
}

int
b2l_send_begin(struct b2l_send *s)
{
	thread_t thread;

	if (kernel_thread_start(send_thread, s, &thread) != KERN_SUCCESS) {
		return ENOMEM;
	}
	thread_deallocate(thread);
	return 0;
}

void
b2l_send_wake(struct b2l_send *s)
{
	thread_wakeup((event_t)s);
}
#endif /* ARM64_BOARD_CONFIG_B2L */
