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
 * Round 146, airplayd: the encoder of CarPlay's picture. Boot 153, the first
 * CarPlay session that stayed up: the car showed one picture for each time
 * CarPlay was entered and nothing after it. iOS's log: every frame after the
 * first came back from the encoder marked as thrown away, 30 a second. The
 * virtual display (MediaToolbox) asks for the codec 'ftvc', which is not a
 * format but a choice of encoder: VideoProcessing's for FaceTime, made for
 * Apple's hardware encoder, which it opens itself. Here it finds only the
 * software one, which refuses a dozen of the things it asks for (long-term
 * references, its own table of frames, maps of the quality), and then lets
 * nothing through. What it sends when it works is plain H.264.
 * VideoToolbox takes the encoder with the highest rating among those of a
 * codec. So in airplayd one more is registered for 'ftvc', with a higher one:
 * it makes, through VideoToolbox's own function, the encoder iOS has for plain
 * H.264 (H264SW.videocodec), without FaceTime's in between. The virtual display
 * handles both codecs the same way. The encoder is told the average rate, which
 * CarPlay does not give. FaceTime's stays registered behind it: it is taken if
 * the plain one cannot be made.
 * There is no hardware encoder on this phone yet: the block that decodes
 * (userspace/mfc27) can encode too, and would take its place here.
 * videocodecd, which starts at every boot, tries both on a few pictures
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

static struct b2l_vtenc_car car;

/* VideoToolbox's kind of function that makes an encoder. An error sends it on to the next one, FaceTime's. */
static int
b2l_vtenc_make_plain(uint32_t codec, const void *allocator, void **out)
{
	(void)codec;
	int status = car.select(B2L_VTENC_AVC1, allocator, NULL, out), average = -1;
	if (status == 0 && *out != NULL && car.base_object != NULL && car.set_int != NULL) {
		average = car.set_int(car.base_object(*out), CFSTR("AverageBitRate"), B2L_VTENC_CAR_AVERAGE);
	}
	b2l_vtenc_say("b2l-vtenc: in airplayd: the car's picture goes to iOS's plain H.264 encoder: made %d, average rate"
	    " set %d (0 is done)", status, average);
	return status;
}

static void
b2l_vtenc_carplay(void)
{
	void *vt = dlopen(B2L_VTENC_TOOLBOX, RTLD_NOW | RTLD_GLOBAL);
	void *media = dlopen(B2L_VTENC_MEDIA, RTLD_NOW | RTLD_GLOBAL);
	car.toolbox_loaded = vt != NULL;
	car.media_loaded = media != NULL;
	if (vt != NULL) {
		car.register_encoder = (int (*)(uint32_t, const void *, void *))dlsym(vt, "VTRegisterVideoEncoderWithInfo");
		car.select = (int (*)(uint32_t, const void *, const void *, void **))dlsym(vt, "VTSelectAndCreateVideoEncoderInstance");
		car.rating_key = (const void **)dlsym(vt, "kVTVideoEncoder_Rating");
		car.base_object = (void *(*)(void *))dlsym(vt, "VTVideoEncoderGetCMBaseObject");
	}
	if (media != NULL) {
		car.set_int = (int (*)(void *, const void *, int32_t))dlsym(media, "CMBaseObjectSetSInt32Property");
	}
	const char *missing = b2l_vtenc_car_missing(&car);
	if (missing != NULL) {
		b2l_vtenc_say("b2l-vtenc: in airplayd: the car's picture stays with FaceTime's encoder: %s", missing);
		return;
	}
	const int rating_value = B2L_VTENC_CAR_RATING;
	CFNumberRef rating = CFNumberCreate(NULL, kCFNumberIntType, &rating_value);
	/* the identifier's key by its value, as VideoProcessing's own registrations have it */
	const void *keys[] = { *car.rating_key, CFSTR("CMClassImplementationID"), CFSTR("VTEncoderName") };
	const void *values[] = { rating, CFSTR(B2L_VTENC_CAR_ID), CFSTR(B2L_VTENC_CAR_NAME) };
	CFDictionaryRef info = rating == NULL ? NULL : CFDictionaryCreate(NULL, keys, values, 3, &kCFTypeDictionaryKeyCallBacks,
	    &kCFTypeDictionaryValueCallBacks);
	int status = info == NULL ? -1 : car.register_encoder(B2L_VTENC_FTVC, info, (void *)(uintptr_t)b2l_vtenc_make_plain);
	if (info != NULL) {
		CFRelease(info);
	}
	if (rating != NULL) {
		CFRelease(rating);
	}
	b2l_vtenc_say("b2l-vtenc: in airplayd: iOS's plain H.264 encoder registered for the car's picture, status %d (0 is"
	    " done)", status);
}

B2L_VTENC_ENTRY
b2l_vtenc_init(void)
{
	struct b2l_vtenc_host host;
	int status = 0;

	if (!strcmp(getprogname(), "airplayd")) {
		b2l_vtenc_carplay();
		return;
	}
	if (strcmp(getprogname(), "videocodecd")) {
		return;
	}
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
