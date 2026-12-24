/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * S10 port, round 130: the software HEVC encoder, registered in iOS's video
 * codec service.
 *
 * Boot 130: 135 times videocodecd answered a request for an 'hvc1' encoder
 * with "no such encoder" (VTVideoEncoderSelection -12908, then -12782 to the
 * caller). The caller was chronod, the widgets' service, saving its pictures
 * as HEIC; anything else that writes HEIC, or asks for HEVC video, ends the
 * same way.
 *
 * Why there is none (read in iOS 27.2.1's libraries; said in this tree's own
 * words, docs/carplay-wireless.md):
 *  - VideoToolbox takes its encoders from a list of plug-ins, each with a
 *    function that registers it. For HEVC they are Apple's hardware encoder,
 *    which registers only on Apple's own driver, and the software one in
 *    VCPHEVC.videocodec, whose registering function is empty on iOS (it is one
 *    instruction, a return). The function that makes an encoder is still
 *    there and exported.
 *  - The software H.264 encoder (H264SW.videocodec) does register, for
 *    'avc1': nothing to do for it.
 * So the encoder exists on the phone and nobody tells VideoToolbox. This
 * library does, in videocodecd, where the encodes of other processes run.
 * The same is done in cameracaptured by the camera library (userspace/
 * camera27/camera27.c, Scion's, where the way was found); there it returned 0
 * in boot 130.
 *
 * It is registered as what it is: Apple's software encoder under its own
 * identifier, not hardware. A client that requires hardware still finds none.
 *
 * Given to /usr/libexec/videocodecd by the kernel's exec hook (bsd/kern/
 * b2l_exec_devices.h); a videocodecd that keeps starting again loses it until
 * the next boot, and b2l_vtenc=0 leaves it out. It adds nothing else to the
 * process: no call is replaced.
 *
 * Rounds 146 and 147, airplayd: the encoder of CarPlay's picture, which b2l-vtenc-car.c makes and explains.
 * videocodecd, which starts at every boot, registers the same one for a codec of nobody's and tries it on a few pictures
 * (b2l-h264-check.c), so that what CarPlay would show is known without a car.
 */
#include <CoreFoundation/CoreFoundation.h>
#include <dlfcn.h>
#include <os/log.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "b2l_vtenc.h"
#include "b2l_vtenc_car.h"

/* tests/test_vtenc.py runs this very function on a computer, in a process of
 * its own making: there it is called by the test, under the name it gives. */
#ifdef B2L_VTENC_HOST_TEST
#define B2L_VTENC_ENTRY void
const char *b2l_vtenc_test_progname(void);
#define getprogname b2l_vtenc_test_progname
#else
#define B2L_VTENC_ENTRY __attribute__((constructor)) static void
#endif

void b2l_h264_check_later(void) __attribute__((visibility("hidden")));    /* b2l-h264-check.c */

/* iOS keeps a log line as its format's place in the program and its values; this library is in no list of formats the
 * computer has, so its lines came out as a number (boot 153). The whole text is one value now. */
static void __attribute__((format(printf, 1, 2)))
b2l_vtenc_say(const char *format, ...)
{
	char line[400];
	va_list arguments;
	va_start(arguments, format);
	vsnprintf(line, sizeof(line), format, arguments);
	va_end(arguments);
	os_log(OS_LOG_DEFAULT, "%{public}s", line);
}

void
b2l_car_say(const char *line)
{
	b2l_vtenc_say("b2l-vtenc: in %s: %s", getprogname(), line);
}

static void
b2l_vtenc_carplay(uint32_t codec, const char *what)
{
	const char *missing = NULL;
	int status = b2l_car_register(codec, &missing);

	if (missing != NULL) {
		b2l_vtenc_say("b2l-vtenc: in %s: %s stays with FaceTime's encoder: %s", getprogname(), what, missing);
		return;
	}
	b2l_vtenc_say("b2l-vtenc: in %s: iOS's plain H.264 encoder registered for %s, status %d (0 is done)", getprogname(), what, status);
}

B2L_VTENC_ENTRY
b2l_vtenc_init(void)
{
	struct b2l_vtenc_host host;
	int status = 0;

	if (!strcmp(getprogname(), "airplayd")) {
		b2l_vtenc_carplay(B2L_CAR_FTVC, "the car's picture");
		return;
	}
	if (strcmp(getprogname(), "videocodecd")) {
		return;
	}
	b2l_vtenc_carplay(B2L_CAR_TRY, "the try-out of the car's picture");
	b2l_h264_check_later();
	memset(&host, 0, sizeof(host));
	void *codec = dlopen(B2L_VTENC_CODEC, RTLD_NOW | RTLD_LOCAL);
	void *vt = dlopen(B2L_VTENC_TOOLBOX, RTLD_NOW | RTLD_GLOBAL);
	host.codec_loaded = codec != NULL;
	host.toolbox_loaded = vt != NULL;
	if (codec != NULL) {
		host.create = dlsym(codec, "HEVCVideoEncoder_CreateInstance");
	}
	if (vt != NULL) {
		host.register_encoder = (int (*)(uint32_t, const void *, void *))dlsym(vt, "VTRegisterVideoEncoderWithInfo");
		host.id_key = (const void **)dlsym(vt, "kVTVideoEncoderList_EncoderID");
		host.name_key = (const void **)dlsym(vt, "kVTVideoEncoderList_EncoderName");
		host.hardware_key = (const void **)dlsym(vt, "kVTVideoEncoderList_IsHardwareAccelerated");
	}
	const char *missing = b2l_vtenc_missing(&host);
	if (missing != NULL) {
		b2l_vtenc_say("b2l-vtenc: in videocodecd: no software HEVC encoder registered: %s", missing);
		return;
	}
	const void *keys[] = { *host.id_key, *host.name_key, *host.hardware_key };
	const void *values[] = { CFSTR(B2L_VTENC_ID), CFSTR(B2L_VTENC_NAME), kCFBooleanFalse };
	CFDictionaryRef info = CFDictionaryCreate(NULL, keys, values, 3, &kCFTypeDictionaryKeyCallBacks,
	    &kCFTypeDictionaryValueCallBacks);
	if (info == NULL) {
		b2l_vtenc_say("b2l-vtenc: in videocodecd: no software HEVC encoder registered: no dictionary");
		return;
	}
	status = host.register_encoder(B2L_VTENC_HVC1, info, host.create);
	CFRelease(info);
	b2l_vtenc_say("b2l-vtenc: in videocodecd: iOS's software HEVC encoder registered for 'hvc1', status %d (0 is"
	    " done); it is software and says so", status);
}
