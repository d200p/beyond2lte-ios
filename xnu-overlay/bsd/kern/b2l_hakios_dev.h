/* SPDX-License-Identifier: BSD-2-Clause */
/* The devices iOS's audio and camera plug-ins write to and read, and the audio
 * plug-in's publication. Included by b2l_userspace_seed.h (kernels with the
 * libraries); b2l_hakios_seed() is called once, before launchd.
 *
 * From malthiscode/ios-b1lte (branch ios-27 at 8063f4d,
 * kernel/overlay/bsd/kern/b2l_audio_seed.h, BSD-2-Clause), the same phone; the
 * devices' names and protocols are HakiOS's and Scion's, whose plug-ins are
 * the ones used (userspace/hakios-audio, userspace/camera27). What is this
 * tree's own:
 * - the audio plug-in comes from the kernel image like the other libraries,
 *   in a bundle whose name carries its hash (this tree never changes a file
 *   it published). The HAL loads every bundle in its folder, so an older
 *   bundle asks which one is current (ioctl 'r' 3) and steps aside;
 * - /dev/hakios-torch goes to this tree's B2LTorch.cpp;
 * - /dev/hakios-camera's frames are the sensors' (bsd/dev/b2l_camera.c, round
 *   144); the test pattern when the image has no register tables or with
 *   b2l_camera=0;
 * - /dev/hakios-mic2 is b2l_mic_dev.h's (round 144), /dev/hakios-haptic
 *   bsd/dev/b2l_haptic.c's (round 136).
 *
 * 1. /dev/hakios-audio, 0666: write() takes whole frames, s16 stereo 48 kHz,
 *    never blocks, and hands them to b2l_audio_sink() (B2LAudio.h, stage A6),
 *    which keeps what fits; ioctl 'r' 1 the volume iOS sets, 'r' 2 a log line
 *    of the plug-in (audiomxd has no console), 'r' 3 the current bundle, 'r' 4
 *    the speakers whose amplifier runs the protection program (round 151).
 * 2. /dev/hakios-torch, 0666: a 32-bit level in thousandths, 0 dark.
 * 3. /dev/hakios-camera, 0666: Scion's protocol (userspace/camera27/
 *    hakios.camera.h). Without the sensors a grey ramp with a moving white band,
 *    RAW10, 30 frames a second, so that iOS's capture path can be checked end to
 *    end.
 * Boot arguments: b2l_audio_ios=0 no audio device and no plug-in;
 * b2l_cam_ios=0 no torch and camera devices (and no camera library).
 * The video decoder's device, /dev/hakios-mfc, is made from here too (round 136; bsd/dev/b2l_mfc.c; b2l_mfc=0 none),
 * and the orientation's, /dev/hakios-orientation (bsd/dev/b2l_shub.c; b2l_shub=0 none). */
#ifndef B2L_HAKIOS_DEV_H
#define B2L_HAKIOS_DEV_H
#include <sys/conf.h>
#include <sys/ioccom.h>
#include <sys/uio.h>
#include <miscfs/devfs/devfs.h>
#include <kern/clock.h>

extern uint32_t b2l_audio_sink(const int16_t *frames, uint32_t count, uint32_t whole);   /* iokit/Kernel/arm/B2LAudio.h */
extern void b2l_audio_volume_set(uint32_t below, uint32_t muted);
extern uint32_t b2l_audio_guarded(void);                                 /* the speakers the protection program looks after */
extern int b2l_torch_set(uint32_t permille);                             /* iokit/Kernel/arm/B2LTorch.cpp */
extern void IOSleep(unsigned milliseconds);
extern void b2l_mfc_init(void);                                          /* bsd/dev/b2l_mfc.c */
extern void b2l_haptic_init(void);                                       /* bsd/dev/b2l_haptic.c */
extern void b2l_nfc_init(void);                                          /* bsd/dev/b2l_nfc.c */
extern void b2l_sd_init(void);                                           /* bsd/dev/b2l_sd.c */
extern void b2l_shub_init(void);                                         /* bsd/dev/b2l_shub.c */
extern void b2l_camera_init(void);                                       /* bsd/dev/b2l_camera.c */
extern int b2l_camera_read(struct uio *uio);                             /* ENODEV: the test pattern is to be given */
extern int b2l_camera_command(uint32_t command, uint32_t a, uint32_t b, uint32_t c);
extern int b2l_camera_open(struct proc *p);
extern void b2l_camera_close(void);
extern void b2l_mic_dev_init(void);                                      /* b2l_mic_dev.h */

struct b2l_haud_volume { uint32_t below, muted; };
#define B2L_HAUD_SET_VOLUME _IOW('r', 1, struct b2l_haud_volume)
#define B2L_HAUD_LOG        _IOW('r', 2, char[200])
#define B2L_HAUD_CURRENT    _IOR('r', 3, char[64])
#define B2L_HAUD_GUARDED    _IOR('r', 4, uint32_t)
static unsigned b2l_haud_log_lines;

static int
b2l_haud_open(__unused dev_t dev, __unused int flags, __unused int devtype, __unused struct proc *p)
{
	return 0;
}
static int
b2l_haud_close(__unused dev_t dev, __unused int flags, __unused int devtype, __unused struct proc *p)
{
	return 0;
}
static int
b2l_haud_write(__unused dev_t dev, struct uio *uio, __unused int ioflag)
{
	int16_t buf[512];   /* 256 frames */
	while (uio_resid(uio) > 0) {
		user_ssize_t n = uio_resid(uio);
		const uint32_t whole = n > UINT32_MAX ? UINT32_MAX / 4 : (uint32_t)(n / 4);
		if (n > (user_ssize_t)sizeof(buf)) n = sizeof(buf);
		int e = uiomove((caddr_t)buf, (int)n, uio);
		if (e) return e;
		if (n >= 4) (void)b2l_audio_sink(buf, (uint32_t)(n / 4), whole);   /* what is not taken is lost, as on HakiOS */
	}
	return 0;
}
static int
b2l_haud_ioctl(__unused dev_t dev, u_long cmd, caddr_t data, __unused int flag, __unused struct proc *p)
{
	if (cmd == B2L_HAUD_SET_VOLUME) {
		const struct b2l_haud_volume *v = (const struct b2l_haud_volume *)data;
		b2l_audio_volume_set(v->below, v->muted);
		printf("B2L AUDIO: ios-volume-set below=%u muted=%u\n", v->below, v->muted);
		return 0;
	}
	if (cmd == B2L_HAUD_LOG) {
		/* the first 1500 plug-in lines of a boot only, so a chatty plug-in cannot fill the log; the
		 * HAL's questions about properties the plug-in lacks are dropped (ios-b1lte 0517) */
		data[199] = 0;
		if (strnstr(data, "what it does not have", 200) == NULL && b2l_haud_log_lines++ < 1500) {
			printf("B2L AUDIO HAL: %s", data);
		}
		return 0;
	}
	if (cmd == B2L_HAUD_CURRENT) {
#ifdef B2L_HAS_HAUD_PAYLOAD
		strlcpy(data, B2L_HAUD_BUNDLE_NAME, 64);
#else
		data[0] = 0;
#endif
		return 0;
	}
	if (cmd == B2L_HAUD_GUARDED) {
		*(uint32_t *)(void *)data = b2l_audio_guarded();
		return 0;
	}
	return ENOTTY;
}
static const struct cdevsw b2l_haud_cdevsw = {
	.d_open = b2l_haud_open, .d_close = b2l_haud_close, .d_read = eno_rdwrt,
	.d_write = b2l_haud_write, .d_ioctl = b2l_haud_ioctl, .d_stop = eno_stop,
	.d_reset = eno_reset, .d_ttys = NULL, .d_select = eno_select,
	.d_mmap = eno_mmap, .d_strategy = eno_strat, .d_reserved_1 = eno_getc,
	.d_reserved_2 = eno_putc, .d_type = 0,
};

/* /dev/hakios-torch: Scion's protocol (camera_device.c's TorchLevel). One writer at a time: the chip is
 * spoken to over I2C, a register at a time. */
static int b2l_htorch_busy;
static unsigned b2l_htorch_said;
static int
b2l_htorch_write(__unused dev_t dev, struct uio *uio, __unused int ioflag)
{
	uint32_t level;
	if (uio_resid(uio) != sizeof(level)) return EINVAL;
	int e = uiomove((caddr_t)&level, sizeof(level), uio);
	if (e) return e;
	if (__atomic_exchange_n(&b2l_htorch_busy, 1, __ATOMIC_ACQUIRE)) return EBUSY;
	int result = b2l_torch_set(level);
	__atomic_store_n(&b2l_htorch_busy, 0, __ATOMIC_RELEASE);
	if (b2l_htorch_said++ < 24) printf("B2L TORCH: iOS asks for %u thousandths: result 0x%x\n", level, result);
	return result == 0 ? 0 : EIO;
}
static const struct cdevsw b2l_htorch_cdevsw = {
	.d_open = b2l_haud_open, .d_close = b2l_haud_close, .d_read = eno_rdwrt,
	.d_write = b2l_htorch_write, .d_ioctl = eno_ioctl, .d_stop = eno_stop,
	.d_reset = eno_reset, .d_ttys = NULL, .d_select = eno_select,
	.d_mmap = eno_mmap, .d_strategy = eno_strat, .d_reserved_1 = eno_getc,
	.d_reserved_2 = eno_putc, .d_type = 0,
};

/* /dev/hakios-camera: the sensors', and where there are none the test pattern. */
#define B2L_CAM_W 1280u
#define B2L_CAM_H 960u
#define B2L_CAM_STRIDE (B2L_CAM_W * 5u / 4u)
struct b2l_cam_frame {
	char magic[8];
	uint32_t header_bytes, width, height, stride, format, bayer, black;
	uint64_t sequence, time;
	uint32_t exposure_lines, line_ns, gain, gain_unity, gain_max, frame_lines, frame_lines_min, frame_lines_max, margin;
	uint32_t sensor, focus, reserved[7];
};
static uint64_t b2l_cam_seq, b2l_cam_last;
static uint32_t b2l_cam_sensor = 1;
static int
b2l_hcam_read(__unused dev_t dev, struct uio *uio, __unused int ioflag)
{
	struct b2l_cam_frame h;
	const int real = b2l_camera_read(uio);
	if (real != ENODEV) return real;
	if (uio_resid(uio) < (user_ssize_t)sizeof(h)) return EINVAL;
	uint64_t now = mach_absolute_time(), ns = 0;
	absolutetime_to_nanoseconds(now - b2l_cam_last, &ns);
	if (b2l_cam_last && ns < 33333333) IOSleep((unsigned)((33333333 - ns) / 1000000) + 1);
	b2l_cam_last = mach_absolute_time();
	bzero(&h, sizeof(h));
	memcpy(h.magic, "RWFRAME1", 8);
	h.header_bytes = sizeof(h); h.width = B2L_CAM_W; h.height = B2L_CAM_H; h.stride = B2L_CAM_STRIDE;
	h.format = 1; h.bayer = 0; h.black = 64; h.sequence = ++b2l_cam_seq; h.time = b2l_cam_last;
	h.exposure_lines = 1000; h.line_ns = 10000; h.gain = 256; h.gain_unity = 256; h.gain_max = 4096;
	h.frame_lines = 3333; h.frame_lines_min = 3333; h.frame_lines_max = 65535; h.margin = 8;
	h.sensor = b2l_cam_sensor; h.focus = 0xffffffffu;
	int e = uiomove((caddr_t)&h, sizeof(h), uio);
	if (e || uio_resid(uio) <= 0) return e;              /* a header-sized buffer learns the size only */
	static uint8_t line[B2L_CAM_STRIDE];                 /* two readers at once would share it: a test pattern */
	for (uint32_t y = 0; y < B2L_CAM_H && uio_resid(uio) > 0 && !e; y++) {
		for (uint32_t x = 0; x < B2L_CAM_W; x += 4) {
			uint32_t v = 64 + x * 800 / B2L_CAM_W + y * 120 / B2L_CAM_H;
			if (((x + (uint32_t)h.sequence * 8) & 255) < 24) v = 1000;
			uint8_t *o = line + x / 4 * 5;
			o[0] = o[1] = o[2] = o[3] = (uint8_t)(v >> 2);
			o[4] = (uint8_t)((v & 3) * 0x55);
		}
		user_ssize_t n = uio_resid(uio) < (user_ssize_t)B2L_CAM_STRIDE ? uio_resid(uio) : (user_ssize_t)B2L_CAM_STRIDE;
		e = uiomove((caddr_t)line, (int)n, uio);
	}
	return e;
}
static int
b2l_hcam_write(__unused dev_t dev, struct uio *uio, __unused int ioflag)
{
	struct { uint32_t command, bytes, a, b, c, d; } c;
	if (uio_resid(uio) < (user_ssize_t)sizeof(c)) return EINVAL;
	int e = uiomove((caddr_t)&c, sizeof(c), uio);
	if (e) return e;
	e = b2l_camera_command(c.command, c.a, c.b, c.c);
	if (e != ENODEV) {
		if (e == 0) uio_setresid(uio, 0);
		return e;
	}
	if (c.command == 3 && c.a <= 4) b2l_cam_sensor = c.a;  /* HAKIOS_CAMERA_SENSOR: the frames say which was asked */
	uio_setresid(uio, 0);                                 /* exposure, focus, a kept picture: the test pattern has no use for them */
	return 0;
}
static int
b2l_hcam_open(__unused dev_t dev, __unused int flags, __unused int devtype, struct proc *p)
{
	return b2l_camera_open(p);
}
/* the last close: the camera off, also when its program was killed */
static int
b2l_hcam_close(__unused dev_t dev, __unused int flags, __unused int devtype, __unused struct proc *p)
{
	b2l_camera_close();
	return 0;
}
static const struct cdevsw b2l_hcam_cdevsw = {
	.d_open = b2l_hcam_open, .d_close = b2l_hcam_close, .d_read = b2l_hcam_read,
	.d_write = b2l_hcam_write, .d_ioctl = eno_ioctl, .d_stop = eno_stop,
	.d_reset = eno_reset, .d_ttys = NULL, .d_select = eno_select,
	.d_mmap = eno_mmap, .d_strategy = eno_strat, .d_reserved_1 = eno_getc,
	.d_reserved_2 = eno_putc, .d_type = 0,
};

static void
b2l_hakios_seed(vfs_context_t ctx)
{
	static int done;
	if (done) return;
	done = 1;
	int cam = 1;
	PE_parse_boot_argn("b2l_cam_ios", &cam, sizeof(cam));
	if (cam == 1) {
		b2l_camera_init();      /* looks at the image's register tables; no sensor is touched before a program reads the device */
		int tmaj = cdevsw_add(-1, &b2l_htorch_cdevsw);
		void *tnode = tmaj < 0 ? NULL : devfs_make_node(makedev(tmaj, 0), DEVFS_CHAR, UID_ROOT, GID_WHEEL, 0666, "hakios-torch");
		int cmaj = cdevsw_add(-1, &b2l_hcam_cdevsw);
		void *cnode = cmaj < 0 ? NULL : devfs_make_node(makedev(cmaj, 0), DEVFS_CHAR, UID_ROOT, GID_WHEEL, 0666, "hakios-camera");
		printf("B2L CAMERA: /dev/hakios-torch major=%d node=%d; /dev/hakios-camera major=%d node=%d\n",
		    tmaj, tnode != NULL, cmaj, cnode != NULL);
	}
	b2l_mfc_init();         /* /dev/hakios-mfc (bsd/dev/b2l_mfc.c): the block itself is not touched before a program opens it */
	b2l_nfc_init();         /* the NFC controller: switched off, and asked who it is once by each build (bsd/dev/b2l_nfc.c) */
	b2l_sd_init();          /* the memory card: its disks, and a thread that looks into the tray a minute later (bsd/dev/b2l_sd.c) */
	b2l_shub_init();        /* /dev/hakios-orientation, and the sensor hub's thread, which starts the hub 40 s later */
	int on = 1;
	PE_parse_boot_argn("b2l_audio_ios", &on, sizeof(on));
	if (on != 1) {
		printf("B2L AUDIO: ios side disabled (b2l_audio_ios=0)\n");
		return;
	}
	b2l_haptic_init();      /* /dev/hakios-haptic: before audiomxd, whose plug-in opens it once; the motor is not touched before iOS plays on it */
	b2l_mic_dev_init();     /* /dev/hakios-mic2: the same; the microphones stay without power until iOS listens */
	int major = cdevsw_add(-1, &b2l_haud_cdevsw);
	void *node = major < 0 ? NULL : devfs_make_node(makedev(major, 0), DEVFS_CHAR, UID_ROOT, GID_WHEEL, 0666, "hakios-audio");
	int e = ENOENT;
#ifdef B2L_HAS_HAUD_PAYLOAD
	e = b2l_apps_directory("/System/Library/Audio", ctx);
	if (!e) e = b2l_apps_directory("/System/Library/Audio/Plug-Ins", ctx);
	if (!e) e = b2l_apps_directory("/System/Library/Audio/Plug-Ins/HAL", ctx);
	if (!e) e = b2l_apps_directory(B2L_HAUD_BUNDLE_DIR, ctx);
	if (!e) e = b2l_apps_publish(B2L_HAUD_BUNDLE_DIR "/Info.plist", B2L_HAUD_BUNDLE_DIR "/.Info.plist",
	    b2l_haud_plist, sizeof(b2l_haud_plist), 0644, ctx);
	if (!e) e = b2l_apps_publish(B2L_HAUD_BUNDLE_DIR "/HakiosAudio", B2L_HAUD_BUNDLE_DIR "/.HakiosAudio",
	    b2l_haud_executable, sizeof(b2l_haud_executable), 0755, ctx);
	if (!e) e = VFS_SYNC(vnode_mount(rootvnode), MNT_WAIT, ctx);
	printf("B2L AUDIO: ios-seed /dev/hakios-audio major=%d node=%d plug-in %s publication error=%d\n",
	    major, node != NULL, B2L_HAUD_BUNDLE_NAME, e);
#else
	(void)ctx;
	printf("B2L AUDIO: ios-seed /dev/hakios-audio major=%d node=%d, no plug-in in this kernel (%d)\n", major, node != NULL, e);
#endif
}
#endif
