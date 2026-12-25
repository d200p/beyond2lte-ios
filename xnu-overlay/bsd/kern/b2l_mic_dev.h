/* SPDX-License-Identifier: BSD-2-Clause */
/* /dev/hakios-mic2: the microphones, as the audio plug-in (userspace/hakios-audio) reads them. Included after
 * b2l_hakios_dev.h, whose b2l_hakios_seed() makes the device; the hardware is iokit/Kernel/arm/B2LMic.h's.
 *
 * What read() gives are HakiOS's whole frames, s16 at 48 kHz, as many as were asked for, or none and no error when they
 * have not come yet (the plug-in puts silence there and counts it); but two samples each, the main microphone and the top
 * one, so the name is another than its /dev/hakios-mic (mono): a plug-in of an earlier kernel hears nothing, not noise. read() never waits. Opening it
 * switches the microphone on, the last close switches it off.
 *
 * WHO MAY LISTEN. iOS asks the owner before an app may use the microphone, and it asks in audiomxd: what reads this
 * device has passed that question or gone round it. So only audiomxd may open it (0666 all the same, for it does not
 * run as root), and root, for a look from the console. Anybody else gets EPERM and a line in the log. One at a time.
 *
 * Round 151: a second node, /dev/hakios-headset (minor 1): the microphone of the headset in the jack, the same way, its
 * sample twice. One listener to each; the hardware listens to whichever was opened last (B2LMic.h).
 *
 * Boot argument b2l_mic=0: no device; the plug-in then records silence, as before round 144. */
#ifndef B2L_MIC_DEV_H
#define B2L_MIC_DEV_H
#include "../dev/mfc/b2l_mfc_mark.h"

/* iokit/Kernel/arm/B2LMic.h, all five; the first is given the two that keep the mark, for that file is in kernels
 * without this one too */
extern int b2l_mic_prepare(char (*mark_read)(void), int (*mark_write)(char state));
extern int b2l_mic_open(uint32_t kind);         /* 0 the phone's microphones, 1 the headset's */
extern void b2l_mic_close(uint32_t kind);
extern uint32_t b2l_mic_ready(uint32_t want, uint32_t kind);
extern uint32_t b2l_mic_take(int16_t *out, uint32_t n, uint32_t kind);
extern void b2l_sha256(const void *, size_t, uint8_t[32]);

#define B2L_HMIC_MOST 4096u     /* frames a read; the plug-in asks for no more */

static int
b2l_hmic_may_open(const char *what)
{
	static unsigned refused;
	char who[33];
	who[0] = 0;
	proc_selfname(who, sizeof(who));
	if (strncmp(who, "audiomxd", sizeof(who)) == 0 || kauth_cred_issuser(kauth_cred_get())) return 1;
	if (refused++ < 16) printf("B2L MIC: %s may not listen: only iOS's sound server opens /dev/%s\n", who, what);
	return 0;
}
static int
b2l_hmic_open(dev_t dev, int flags, __unused int devtype, __unused struct proc *p)
{
	static unsigned refused;
	if (!b2l_hmic_may_open(minor(dev) ? "hakios-headset" : "hakios-mic2") || (flags & FWRITE)) return EPERM;
	int e = b2l_mic_open((uint32_t)minor(dev));
	if (e && refused++ < 16) printf("B2L MIC: iOS opens %s: error %d\n", minor(dev) ? "the headset's" : "the phone's", e);
	return e;
}
static int
b2l_hmic_close(dev_t dev, __unused int flags, __unused int devtype, __unused struct proc *p)
{
	b2l_mic_close((uint32_t)minor(dev));    /* the kernel calls this at the last close only */
	return 0;
}
static int
b2l_hmic_read(dev_t dev, struct uio *uio, __unused int ioflag)
{
	int16_t buf[2 * 128];
	const user_ssize_t room = uio_resid(uio) / 4;
	const uint32_t kind = (uint32_t)minor(dev);
	uint32_t left = b2l_mic_ready(room > (user_ssize_t)B2L_HMIC_MOST ? B2L_HMIC_MOST : (uint32_t)room, kind);
	while (left > 0) {
		const uint32_t got = b2l_mic_take(buf, left < 128 ? left : 128, kind);
		if (got == 0) break;    /* it was switched off meanwhile */
		int e = uiomove((caddr_t)buf, (int)(got * 4), uio);
		if (e) return e;
		left -= got;
	}
	return 0;
}
static const struct cdevsw b2l_hmic_cdevsw = {
	.d_open = b2l_hmic_open, .d_close = b2l_hmic_close, .d_read = b2l_hmic_read,
	.d_write = eno_rdwrt, .d_ioctl = eno_ioctl, .d_stop = eno_stop,
	.d_reset = eno_reset, .d_ttys = NULL, .d_select = eno_select,
	.d_mmap = eno_mmap, .d_strategy = eno_strat, .d_reserved_1 = eno_getc,
	.d_reserved_2 = eno_putc, .d_type = 0,
};

/* The mark that keeps a microphone that stops the kernel from doing it at every recording, as the sensor hub's
 * (bsd/dev/b2l_shub.c): one letter and this kernel's fingerprint. Written by the microphone's own thread. */
#define B2L_MIC_MARK_PATH "/usr/local/lib/.b2l-mic-start"
static void
b2l_mic_mark_text(char out[B2L_MFC_MARK_BYTES], char state)
{
	static uint8_t digest[32];
	static bool have;
	if (!have) {
		b2l_sha256(version, strlen(version), digest);
		have = true;
	}
	b2l_mfc_mark_make(out, state, digest);
}
/* 1: the whole mark is written. A disk that is full or read only says so here, and the microphones then do not start (they
 * ask again every few seconds: an error is said once). The flush's own answer is not asked for more than that: the write
 * was already a synchronous one. */
static int
b2l_mic_mark_write(char state)
{
	static int told;
	const vfs_context_t ctx = vfs_context_kernel();
	char text[B2L_MFC_MARK_BYTES];
	vnode_t vp = NULLVP;
	int resid = 0;
	int e = vnode_open(B2L_MIC_MARK_PATH, FREAD | FWRITE | O_CREAT, 0644, VNODE_LOOKUP_NOFOLLOW, &vp, ctx);
	if (e == 0) {
		b2l_mic_mark_text(text, state);
		if (!vnode_isreg(vp)) {
			e = EINVAL;
		} else {
			e = vn_rdwr(UIO_WRITE, vp, text, (int)sizeof(text), 0, UIO_SYSSPACE, IO_SYNC, vfs_context_ucred(ctx), &resid,
			    vfs_context_proc(ctx));
			if (e == 0 && resid != 0) e = ENOSPC;
		}
		if (e == 0) (void)VNOP_IOCTL(vp, F_FULLFSYNC, NULL, 0, ctx);
		(void)vnode_close(vp, FREAD | FWRITE, ctx);
	}
	if (e != 0 && e != told) printf("B2L MIC: the mark %s could not be written: error %d\n", B2L_MIC_MARK_PATH, e);
	told = e;
	return e == 0;
}
/* the letter this kernel left, or 0 */
static char
b2l_mic_mark_read(void)
{
	const vfs_context_t ctx = vfs_context_kernel();
	char text[B2L_MFC_MARK_BYTES], mine[B2L_MFC_MARK_BYTES], left = 0;
	vnode_t vp = NULLVP;
	int resid = 0;
	if (vnode_open(B2L_MIC_MARK_PATH, FREAD, 0, VNODE_LOOKUP_NOFOLLOW, &vp, ctx) != 0) return 0;
	if (vnode_isreg(vp) && vn_rdwr(UIO_READ, vp, text, (int)sizeof(text), 0, UIO_SYSSPACE, 0, vfs_context_ucred(ctx),
	    &resid, vfs_context_proc(ctx)) == 0 && resid == 0) {
		b2l_mic_mark_text(mine, text[0]);
		left = memcmp(text, mine, sizeof(text)) == 0 ? text[0] : 0;
	}
	(void)vnode_close(vp, FREAD, ctx);
	return left;
}

#include "b2l_jack_dev.h"

/* called by b2l_hakios_seed(), before audiomxd runs; touches no hardware */
void
b2l_mic_dev_init(void)
{
	if (!b2l_mic_prepare(b2l_mic_mark_read, b2l_mic_mark_write)) return;
	int major = cdevsw_add(-1, &b2l_hmic_cdevsw);
	void *node = major < 0 ? NULL : devfs_make_node(makedev(major, 0), DEVFS_CHAR, UID_ROOT, GID_WHEEL, 0666, "hakios-mic2");
	printf("B2L MIC: /dev/hakios-mic2 major=%d node=%d: off until iOS listens\n", major, node != NULL);
	b2l_jack_dev_init(major);
}
#endif
