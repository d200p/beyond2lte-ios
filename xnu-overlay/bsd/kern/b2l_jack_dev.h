/* SPDX-License-Identifier: BSD-2-Clause */
/* /dev/hakios-jack and /dev/hakios-phones: the headphone jack, as the audio plug-in (userspace/hakios-audio) sees it.
 * Included after b2l_mic_dev.h; the hardware is iokit/Kernel/arm/B2LJack.h's, and nothing of it is touched before the
 * plug-in opens the first of the two.
 *
 * /dev/hakios-jack: ioctl 'j' 1 waits until what is in the jack is not what the caller knows (`gen`), or `ms` are over, and
 * says how it is. /dev/hakios-phones: s16 stereo at 48 kHz, as /dev/hakios-audio; what is not taken is lost. The headset's
 * own microphone is /dev/hakios-headset (b2l_mic_dev.h). Only iOS's sound server opens them, and root, one at a time. */
#ifndef B2L_JACK_DEV_H
#define B2L_JACK_DEV_H

extern int b2l_jack_prepare(void);
extern int b2l_jack_open(void);
extern uint32_t b2l_jack_state(uint32_t *gen);
extern int b2l_jack_wait(uint32_t gen, uint32_t ms);
extern int b2l_phones_open(void);
extern void b2l_phones_close(void);
extern uint32_t b2l_phones_sink(const int16_t *lr, uint32_t n);

#define B2L_JACK_NODE   0       /* minors */
#define B2L_JACK_PHONES 1
struct b2l_jack_answer { uint32_t gen, ms, state; };    /* state: bit 0 something is in, bit 1 with a microphone */
#define B2L_JACK_WAIT   _IOWR('j', 1, struct b2l_jack_answer)

static int
b2l_hjack_open(dev_t dev, __unused int flags, __unused int devtype, __unused struct proc *p)
{
	if (!b2l_hmic_may_open(minor(dev) == B2L_JACK_PHONES ? "hakios-phones" : "hakios-jack")) return EPERM;
	return minor(dev) == B2L_JACK_PHONES ? b2l_phones_open() : b2l_jack_open();
}
static int
b2l_hjack_close(dev_t dev, __unused int flags, __unused int devtype, __unused struct proc *p)
{
	if (minor(dev) == B2L_JACK_PHONES) b2l_phones_close();
	return 0;
}
static int
b2l_hjack_write(dev_t dev, struct uio *uio, __unused int ioflag)
{
	int16_t buf[512];       /* 256 frames */
	if (minor(dev) != B2L_JACK_PHONES) return ENODEV;
	while (uio_resid(uio) > 0) {
		user_ssize_t n = uio_resid(uio);
		if (n > (user_ssize_t)sizeof(buf)) n = sizeof(buf);
		int e = uiomove((caddr_t)buf, (int)n, uio);
		if (e) return e;
		if (n >= 4) (void)b2l_phones_sink(buf, (uint32_t)(n / 4));
	}
	return 0;
}
static int
b2l_hjack_ioctl(dev_t dev, u_long cmd, caddr_t data, __unused int flag, __unused struct proc *p)
{
	struct b2l_jack_answer *a = (struct b2l_jack_answer *)(void *)data;
	if (minor(dev) != B2L_JACK_NODE || cmd != B2L_JACK_WAIT) return ENOTTY;
	const int e = b2l_jack_wait(a->gen, a->ms > 600000 ? 600000 : a->ms);
	if (e) return e;
	a->state = b2l_jack_state(&a->gen);
	return 0;
}
static const struct cdevsw b2l_hjack_cdevsw = {
	.d_open = b2l_hjack_open, .d_close = b2l_hjack_close, .d_read = eno_rdwrt,
	.d_write = b2l_hjack_write, .d_ioctl = b2l_hjack_ioctl, .d_stop = eno_stop,
	.d_reset = eno_reset, .d_ttys = NULL, .d_select = eno_select,
	.d_mmap = eno_mmap, .d_strategy = eno_strat, .d_reserved_1 = eno_getc,
	.d_reserved_2 = eno_putc, .d_type = 0,
};
/* called by b2l_mic_dev_init(), with the microphones' major */
static void
b2l_jack_dev_init(int mics)
{
	if (!b2l_jack_prepare()) return;
	int major = cdevsw_add(-1, &b2l_hjack_cdevsw);
	if (major < 0) return;
	void *a = devfs_make_node(makedev(major, B2L_JACK_NODE), DEVFS_CHAR, UID_ROOT, GID_WHEEL, 0666, "hakios-jack");
	void *b = devfs_make_node(makedev(major, B2L_JACK_PHONES), DEVFS_CHAR, UID_ROOT, GID_WHEEL, 0666, "hakios-phones");
	void *c = mics < 0 ? NULL : devfs_make_node(makedev(mics, 1), DEVFS_CHAR, UID_ROOT, GID_WHEEL, 0666, "hakios-headset");
	printf("B2L JACK: /dev/hakios-jack major=%d nodes=%d%d%d: untouched until iOS's sound server asks\n", major, a != NULL, b != NULL, c != NULL);
}
#endif
