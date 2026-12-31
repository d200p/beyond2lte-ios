/* SPDX-License-Identifier: BSD-2-Clause */
/* S10 port, round 144: the mark of a try, see b2l_try.h. The file has the form of the video block's. */
#ifdef ARM64_BOARD_CONFIG_B2L
#include <libkern/libkern.h>
#include <string.h>
#include <sys/fcntl.h>
#include <sys/kauth.h>
#include <sys/param.h>
#include <sys/proc.h>
#include <sys/systm.h>
#include <sys/uio.h>
#include <sys/vnode.h>
#include <sys/vnode_if.h>
#include "mfc/b2l_mfc_mark.h"
#include "b2l_try.h"

extern void b2l_sha256(const void *, size_t, uint8_t[32]);

static void
mark_make(char text[B2L_MFC_MARK_BYTES], char state)
{
	uint8_t digest[32];

	b2l_sha256(version, strlen(version), digest);
	b2l_mfc_mark_make(text, state, digest);
}

/* true when it is on the disk itself */
static bool
mark_write(const char *path, char state)
{
	const vfs_context_t ctx = vfs_context_kernel();
	char text[B2L_MFC_MARK_BYTES];
	vnode_t vp = NULLVP;
	int resid = 0;
	bool written = false;

	if (vnode_open(path, FREAD | FWRITE | O_CREAT, 0644, VNODE_LOOKUP_NOFOLLOW, &vp, ctx) != 0) {
		return false;
	}
	mark_make(text, state);
	if (vnode_isreg(vp) && vn_rdwr(UIO_WRITE, vp, text, (int)sizeof(text), 0, UIO_SYSSPACE, IO_SYNC, vfs_context_ucred(ctx),
	    &resid, vfs_context_proc(ctx)) == 0 && resid == 0) {
		written = VNOP_IOCTL(vp, F_FULLFSYNC, NULL, 0, ctx) == 0;
	}
	return vnode_close(vp, FREAD | FWRITE, ctx) == 0 && written;
}

/* the letter this very kernel left there, or '\0'; `any': whichever kernel did */
static char
mark_read(const char *path, bool any)
{
	const vfs_context_t ctx = vfs_context_kernel();
	char text[B2L_MFC_MARK_BYTES], mine[B2L_MFC_MARK_BYTES];
	vnode_t vp = NULLVP;
	int resid = 0;
	char left = '\0';

	if (vnode_open(path, FREAD, 0, VNODE_LOOKUP_NOFOLLOW, &vp, ctx) != 0) {
		return left;
	}
	if (vnode_isreg(vp) && vn_rdwr(UIO_READ, vp, text, (int)sizeof(text), 0, UIO_SYSSPACE, 0, vfs_context_ucred(ctx), &resid,
	    vfs_context_proc(ctx)) == 0 && resid == 0) {
		mark_make(mine, text[0]);
		left = any ? b2l_mfc_mark_letter(text, sizeof(text)) : memcmp(text, mine, sizeof(text)) == 0 ? text[0] : '\0';
	}
	(void)vnode_close(vp, FREAD, ctx);
	return left;
}

/* A mark that cannot be kept is a try that would not be known of: no. */
bool
b2l_try_begin(const char *path)
{
	const char next = b2l_try_next(mark_read(path, false));

	return next != '\0' && mark_write(path, next);
}

void
b2l_try_end(const char *path)
{
	(void)mark_write(path, B2L_TRY_DONE);
}

void
b2l_try_refuse(const char *path)
{
	(void)mark_write(path, B2L_TRY_REFUSED);
}

void
b2l_try_forget(const char *path)
{
	(void)mark_write(path, B2L_TRY_AGAIN);
}

bool
b2l_try_done(const char *path)
{
	return mark_read(path, false) == B2L_TRY_DONE;
}

bool
b2l_try_known(const char *path)
{
	return mark_read(path, true) == B2L_TRY_DONE;
}
#endif /* ARM64_BOARD_CONFIG_B2L */
