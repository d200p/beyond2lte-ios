/* SPDX-License-Identifier: BSD-2-Clause
 * The file that the unlock code is kept in (docs/passcode.md): two places of 4 KB, which b2l_code.h fills in turn. No app gets
 * to it (b2l_fence_rules.h: /var/keybags), and it is the system's own, 0600. Part of b2l_persona_seed.c.
 */
#ifndef B2L_CODE_FILE_H
#define B2L_CODE_FILE_H
#define B2L_CODE_FILE       "/private/var/keybags/.b2l-code"
#define B2L_CODE_FILE_PLACE 4096        /* B2L_CODE_PLACE */

/* One place, read or written. 0, ENOENT when there is no file, or another error; written is on the flash. What the file does
 * not have yet reads as zeroes. */
int b2l_code_file(unsigned place, uint8_t *bytes, bool write);
int
b2l_code_file(unsigned place, uint8_t *bytes, bool write)
{
	const vfs_context_t ctx = vfs_context_kernel();
	const int how = write ? FREAD | FWRITE | O_CREAT : FREAD;
	vnode_t vp = NULLVP;
	int resid = 0, closed;
	int error = vnode_open(B2L_CODE_FILE, how, 0600, VNODE_LOOKUP_NOFOLLOW_ANY, &vp, ctx);

	if (error != 0) {
		return error;
	}
	if (!root_type(vp, VREG)) {
		error = EFTYPE;
	} else {
		error = vn_rdwr(write ? UIO_WRITE : UIO_READ, vp, (caddr_t)bytes, B2L_CODE_FILE_PLACE, (off_t)place * B2L_CODE_FILE_PLACE,
		    UIO_SYSSPACE, write ? IO_SYNC : 0, vfs_context_ucred(ctx), &resid, vfs_context_proc(ctx));
	}
	if (error == 0 && write) {
		error = resid != 0 ? EIO : VNOP_IOCTL(vp, F_FULLFSYNC, NULL, 0, ctx);
	} else if (error == 0 && resid > 0) {
		bzero(bytes + B2L_CODE_FILE_PLACE - resid, (size_t)resid);
	}
	closed = vnode_close(vp, write ? FREAD | FWRITE : FREAD, ctx);
	return error != 0 ? error : write ? closed : 0;
}
#endif /* B2L_CODE_FILE_H */
