/* SPDX-License-Identifier: BSD-2-Clause */
/* Included by kern_exec.c after b2l_exec_gpu_ui.h.
 * The iOS side of Bluetooth and of the camera, the way malthiscode/ios-b1lte
 * does it on the same phone (kernel/overlay/bsd/kern/b2l_exec_bluetooth.h and
 * b2l_exec_camera.h, BSD-2-Clause, branch ios-27 at 8063f4d): the settings and
 * their values are theirs, the code is this tree's exec hook.
 * - bluetoothd: BT_HCI_TRANSPORT=H4:POSIX:<kernel control>,<speed> and
 *   BT_BAUDRATE, so that it talks H4 to B2LBluetooth.cpp's kernel control, and
 *   our library (userspace/b2l-bluetool.c), which gives it a chip platform:
 *   MobileGestalt has no product type on this phone and bluetoothd ends on it.
 * - BlueTool: the same library, which answers bluetoothd's requests in the
 *   place of Apple's bring-up scripts (the kernel has brought the chip up).
 * - cameracaptured: the camera library (userspace/camera27).
 * - videocodecd (round 130): the library that registers iOS's software HEVC
 *   encoder (userspace/b2l-vtenc.c); b2l_vtenc=0 publishes none.
 * - airplayd (round 146): the same library, which gives it iOS's plain H.264
 *   encoder for CarPlay's picture in the place of FaceTime's.
 * - mediaplaybackd (round 177): the same library, which tells it there that H.264
 *   and HEVC are decoded by hardware (userspace/b2l_video_answer.h);
 *   b2l_video_answer=0 leaves it as it was.
 * - locationd (round 144): the library of the apps (userspace/b2l-kbd.c), which
 *   does nothing there but say which motion sensors the phone has
 *   (userspace/b2l-motion.h); only while the sensor hub's driver has them
 *   (bsd/dev/b2l_shub.c, b2l_motion=).
 * - gpsd (round 144): the stand-in that answers locationd in the place of
 *   Apple's, which looks for a receiver of Apple's, ends without it and is
 *   started again every minute (userspace/gnss27); b2l_gnss_ios=0 publishes none.
 * - installd (round 153): the library of the installer of .ipa files, which says
 *   there that this kernel enforces no signature (userspace/ipa27); b2l_ipa=0
 *   publishes none, and installd takes nothing but what Apple signed.
 * - nfcd (round 177): the driver of this phone's NFC chip in the place of Apple's
 *   (userspace/nfc27), but with b2l_nfc=0 to 2; without it nfcd says that there is no
 *   radio, as before.
 * Only once the library is published (b2l_userspace_seed.h); a caller's own
 * value of a setting stays; no room leaves the exec as it was.
 * Boot arguments b2l_bt_ios=0 and b2l_cam_ios=0 publish nothing, and nothing
 * is then added here.
 * cameracaptured ran without a library before round 126: when it starts four
 * times in a row within 30 s of each other with the library, the library is
 * left out until the next boot (b2l_device_guard_allows). videocodecd, which
 * decodes every video of the phone, has the same guard, of its own; so have airplayd, mediaplaybackd and locationd.
 * audiomxd (round 136) is given nothing here, only counted by the same guard: iOS's
 * haptic server lives in it, and when it keeps starting again the kernel stops
 * telling iOS of a vibration motor (bsd/dev/b2l_haptic.c), so that the phone
 * keeps its sound. */
#ifndef B2L_EXEC_DEVICES_H
#define B2L_EXEC_DEVICES_H
#include "b2l_device_paths.h"
extern int b2l_bt_tool_is_ready(void);
extern const char b2l_bt_tool_setting[];
extern int b2l_cam_is_ready(void);
extern const char b2l_cam_setting[];
extern int b2l_vtenc_is_ready(void);
extern const char b2l_vtenc_setting[];
extern int b2l_kbd_is_ready(void);
extern const char b2l_kbd_setting[];
extern int b2l_shub_tells_locationd(void);
extern void b2l_shub_locationd_started(void);
extern int b2l_gnss_is_ready(void);
extern const char b2l_gnss_setting[];
extern int b2l_ipa_is_ready(void);
extern const char b2l_ipa_setting[];
extern int b2l_nfc_is_ready(void);
extern const char b2l_nfc_setting[];
extern void b2l_haptic_audio_restarts(void);
#define B2L_BT_TRANSPORT "BT_HCI_TRANSPORT=H4:POSIX:com.b2l.bluetooth,115200"
#define B2L_BT_BAUDRATE  "BT_BAUDRATE=115200"
#ifndef B2L_EXEC_DEVICES_HOST
#include <kern/clock.h>
static uint64_t
b2l_exec_devices_seconds(void)
{
	clock_sec_t seconds = 0;
	clock_usec_t micro = 0;
	clock_get_system_microtime(&seconds, &micro);
	return (uint64_t)seconds;
}
#endif

static int
b2l_exec_devices_add(struct image_params *imgp, int pointer_size, const char *setting)
{
	const char *equals = strchr(setting, '=');
	if (equals == NULL) return 0;
	size_t key = (size_t)(equals - setting) + 1, bytes = strlen(setting) + 1;
	const char *cursor = imgp->ip_endargv;
	while (cursor < imgp->ip_strendp) {
		size_t available = (size_t)(imgp->ip_strendp - cursor);
		size_t length = strnlen(cursor, available);
		if (length == available) return 0;
		if (length >= key && memcmp(cursor, setting, key) == 0) return 0;
		cursor += length + 1;
	}
	if (imgp->ip_argspace < (int)(bytes + 3 * pointer_size) || imgp->ip_strspace < (int)bytes) return 0;
	int error = exec_add_user_string(imgp, CAST_USER_ADDR_T(setting), UIO_SYSSPACE, TRUE);
	if (error) return error;
	imgp->ip_argspace -= pointer_size;
	imgp->ip_envc++;
	return 0;
}

static int
b2l_exec_devices(struct image_params *imgp, int pointer_size)
{
	static int traced, traced_location, traced_airplay, traced_playback;
	if (pointer_size != 8) return 0;
	const char *path = imgp->ip_strings + strlen(EXECUTABLE_KEY);
	if (!strcmp(path, "/usr/libexec/audiomxd")) {
		static struct b2l_device_guard guard;
		if (!b2l_device_guard_allows(&guard, b2l_exec_devices_seconds()) && guard.off == 1) {
			guard.off = 2;
			b2l_haptic_audio_restarts();
		}
		return 0;
	}
	int which = b2l_device_path(path), error = 0;
	if (which == B2L_DEVICE_BLUETOOTHD || which == B2L_DEVICE_BLUETOOL) {
		if (!b2l_bt_tool_is_ready()) return 0;
		if (which == B2L_DEVICE_BLUETOOTHD) {
			error = b2l_exec_devices_add(imgp, pointer_size, B2L_BT_TRANSPORT);
			if (!error) error = b2l_exec_devices_add(imgp, pointer_size, B2L_BT_BAUDRATE);
		}
		if (!error) error = b2l_exec_devices_add(imgp, pointer_size, b2l_bt_tool_setting);
	} else if (which == B2L_DEVICE_CAMERA) {
		static struct b2l_device_guard guard;
		if (!b2l_cam_is_ready()) return 0;
		if (!b2l_device_guard_allows(&guard, b2l_exec_devices_seconds())) {
			if (guard.off == 1) {
				guard.off = 2;
				b2l_early_trace("B2L DEVICES: %s keeps starting again: no library until the next boot\n", path);
			}
			return 0;
		}
		error = b2l_exec_devices_add(imgp, pointer_size, b2l_cam_setting);
	} else if (which == B2L_DEVICE_VIDEOCODEC) {
		static struct b2l_device_guard guard;
		if (!b2l_vtenc_is_ready()) return 0;
		if (!b2l_device_guard_allows(&guard, b2l_exec_devices_seconds())) {
			if (guard.off == 1) {
				guard.off = 2;
				b2l_early_trace("B2L DEVICES: %s keeps starting again: no library until the next boot\n", path);
			}
			return 0;
		}
		error = b2l_exec_devices_add(imgp, pointer_size, b2l_vtenc_setting);
	} else if (which == B2L_DEVICE_AIRPLAY) {
		static struct b2l_device_guard guard;
		if (!b2l_vtenc_is_ready()) return 0;
		if (!b2l_device_guard_allows(&guard, b2l_exec_devices_seconds())) {
			if (guard.off == 1) {
				guard.off = 2;
				b2l_early_trace("B2L DEVICES: %s keeps starting again: no library until the next boot\n", path);
			}
			return 0;
		}
		error = b2l_exec_devices_add(imgp, pointer_size, b2l_vtenc_setting);
	} else if (which == B2L_DEVICE_PLAYBACK) {
		static struct b2l_device_guard guard;
		int told = 1;
		if (!b2l_vtenc_is_ready()) return 0;
		(void)PE_parse_boot_argn("b2l_video_answer", &told, sizeof(told));
		if (told == 0) return 0;
		if (!b2l_device_guard_allows(&guard, b2l_exec_devices_seconds())) {
			if (guard.off == 1) {
				guard.off = 2;
				b2l_early_trace("B2L DEVICES: %s keeps starting again: no library until the next boot\n", path);
			}
			return 0;
		}
		error = b2l_exec_devices_add(imgp, pointer_size, b2l_vtenc_setting);
	} else if (which == B2L_DEVICE_LOCATION) {
		static struct b2l_device_guard guard;
		if (!b2l_kbd_is_ready() || !b2l_shub_tells_locationd()) return 0;
		if (!b2l_device_guard_allows(&guard, b2l_exec_devices_seconds())) {
			if (guard.off == 1) {
				guard.off = 2;
				b2l_early_trace("B2L DEVICES: %s keeps starting again: no library until the next boot\n", path);
			}
			return 0;
		}
		error = b2l_exec_devices_add(imgp, pointer_size, b2l_kbd_setting);
		if (!error) b2l_shub_locationd_started();
	} else if (which == B2L_DEVICE_GPSD) {
		static struct b2l_device_guard guard;
		if (!b2l_gnss_is_ready()) return 0;
		if (!b2l_device_guard_allows(&guard, b2l_exec_devices_seconds())) {
			if (guard.off == 1) {
				guard.off = 2;
				b2l_early_trace("B2L DEVICES: %s keeps starting again: no library until the next boot\n", path);
			}
			return 0;
		}
		error = b2l_exec_devices_add(imgp, pointer_size, b2l_gnss_setting);
	} else if (which == B2L_DEVICE_INSTALLD) {
		static struct b2l_device_guard guard;
		if (!b2l_ipa_is_ready()) return 0;
		if (!b2l_device_guard_allows(&guard, b2l_exec_devices_seconds())) {
			if (guard.off == 1) {
				guard.off = 2;
				b2l_early_trace("B2L DEVICES: %s keeps starting again: no library until the next boot\n", path);
			}
			return 0;
		}
		error = b2l_exec_devices_add(imgp, pointer_size, b2l_ipa_setting);
	} else if (which == B2L_DEVICE_NFCD) {
		static struct b2l_device_guard guard;
		if (!b2l_nfc_is_ready()) return 0;
		if (!b2l_device_guard_allows(&guard, b2l_exec_devices_seconds())) {
			if (guard.off == 1) {
				guard.off = 2;
				b2l_early_trace("B2L DEVICES: %s keeps starting again: no library until the next boot\n", path);
			}
			return 0;
		}
		error = b2l_exec_devices_add(imgp, pointer_size, b2l_nfc_setting);
	} else {
		return 0;
	}
	/* bluetoothd started 27 times in boot 126: a line each would be the log. The starts of
	 * locationd, airplayd and mediaplaybackd with the library come minutes later than theirs: a few lines of their own. */
	int *lines = which == B2L_DEVICE_LOCATION ? &traced_location : which == B2L_DEVICE_AIRPLAY ? &traced_airplay :
	    which == B2L_DEVICE_PLAYBACK ? &traced_playback : &traced;
	if (!error && (*lines)++ < (lines == &traced ? 12 : 4)) b2l_early_trace("B2L DEVICES: library selected for %s\n", path);
	return error;
}
#endif
