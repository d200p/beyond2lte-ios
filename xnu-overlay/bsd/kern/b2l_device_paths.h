/* SPDX-License-Identifier: BSD-2-Clause */
/* The system programs that are given one of our libraries for a device of the
 * phone, by their exact path. Shared by the exec hook (b2l_exec_devices.h),
 * the dyld policy (b2l_amfi_constraint.h) and their host tests. */
#ifndef B2L_DEVICE_PATHS_H
#define B2L_DEVICE_PATHS_H
enum {
	B2L_DEVICE_NONE = 0,
	B2L_DEVICE_BLUETOOTHD,   /* talks H4 to B2LBluetooth's kernel control */
	B2L_DEVICE_BLUETOOL,     /* Apple's chip bring-up tool: our stand-in answers in its place */
	B2L_DEVICE_CAMERA,       /* cameracaptured: the camera device and the flashlight */
	B2L_DEVICE_VIDEOCODEC,   /* round 130: videocodecd, told of iOS's software HEVC encoder (userspace/b2l-vtenc.c) */
	B2L_DEVICE_LOCATION,     /* round 144: locationd, told of the motion sensors (userspace/b2l-motion.h) */
	B2L_DEVICE_AIRPLAY,      /* round 146: airplayd, given an encoder for CarPlay's picture (userspace/b2l-vtenc.c) */
	B2L_DEVICE_GPSD,         /* round 144: locationd's satellite service: our stand-in in its place (userspace/gnss27) */
	B2L_DEVICE_PLAYBACK,     /* round 177: mediaplaybackd, told that films are decoded by hardware (userspace/b2l_video_answer.h) */
	B2L_DEVICE_INSTALLD,     /* round 153: installd, told that signatures are not enforced here (userspace/ipa27) */
	B2L_DEVICE_NFCD,         /* round 177: nfcd, whose driver of the NFC chip is ours (userspace/nfc27) */
};
static inline int
b2l_device_path(const char *path)
{
	if (!strcmp(path, "/usr/sbin/bluetoothd")) return B2L_DEVICE_BLUETOOTHD;
	if (!strcmp(path, "/usr/sbin/BlueTool")) return B2L_DEVICE_BLUETOOL;
	if (!strcmp(path, "/usr/libexec/cameracaptured")) return B2L_DEVICE_CAMERA;
	if (!strcmp(path, "/usr/libexec/videocodecd")) return B2L_DEVICE_VIDEOCODEC;
	if (!strcmp(path, "/usr/libexec/airplayd")) return B2L_DEVICE_AIRPLAY;
	if (!strcmp(path, "/usr/libexec/mediaplaybackd")) return B2L_DEVICE_PLAYBACK;
	if (!strcmp(path, "/usr/libexec/locationd")) return B2L_DEVICE_LOCATION;
	if (!strcmp(path, "/usr/libexec/gpsd")) return B2L_DEVICE_GPSD;
	if (!strcmp(path, "/usr/libexec/installd")) return B2L_DEVICE_INSTALLD;
	if (!strcmp(path, "/usr/libexec/nfcd")) return B2L_DEVICE_NFCD;
	return B2L_DEVICE_NONE;
}

/* A program that ends right after it was given a library, again and again, is
 * left as it was for the rest of the boot: B2L_DEVICE_QUICK_MAX starts in a
 * row, each less than B2L_DEVICE_QUICK_S after the one before. (cameracaptured
 * runs without the camera library, boot 126; with it, it must not be worse.) */
#define B2L_DEVICE_QUICK_S 30u
#define B2L_DEVICE_QUICK_MAX 4u
struct b2l_device_guard { uint64_t last_s; uint32_t quick, off; };
static inline int
b2l_device_guard_allows(struct b2l_device_guard *g, uint64_t now_s)
{
	if (g->off) return 0;
	if (g->last_s != 0 && now_s - g->last_s < B2L_DEVICE_QUICK_S) {
		if (++g->quick >= B2L_DEVICE_QUICK_MAX) {
			g->off = 1;
			return 0;
		}
	} else {
		g->quick = 0;
	}
	g->last_s = now_s ? now_s : 1;
	return 1;
}
#endif
