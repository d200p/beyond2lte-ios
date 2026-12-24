/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * S10 port, round 146: CarPlay's picture, tried without a car.
 *
 * In the first CarPlay session that stayed up (boot 153) the car showed one picture for each time CarPlay was entered,
 * and the lowest quarter of it had no detail (docs/carplay-wireless.md). Both come from the encoder, and both can be
 * seen on the phone alone: this encodes a few moving pictures of the car's size exactly as iOS's virtual display does
 * (the same call, options and limits, read in its log), decodes them again and says for each encoder how many it threw
 * away and what is left of each quarter of the last picture.
 *
 * Round 147: it said GOOD in boot 155 and the car showed nothing. It had asked the session for pictures two programs can
 * share (IOSurfaces), which the virtual display does not ask for and needs all the same. So it asks for nothing of its
 * own any more, takes the car's encoder itself (b2l-vtenc-car.c, registered here for a codec of nobody's) and counts the
 * pictures that can be shared; the plain encoder alone is there to compare with. It is run once after the boot, in videocodecd, some
 * seconds after its start and only in the first quarter of an hour of the phone; b2l_vtenc=0 leaves it out with the
 * rest of the library. It changes nothing and keeps nothing: its result is in the log ("b2l-vtenc").
 *
 * Round 148, boot 156: the car's encoder ended videocodecd at the first picture (b2l-vtenc-car.c), and since every new
 * videocodecd tried it again, three of them. It is tried once in a boot now, whatever becomes of it: B2L_CHECK_MARKER holds
 * the boot's name, and a videocodecd that finds it there leaves the try out and says so.
 *
 * Round 149, boot 158: GOOD again, and nothing in the car. It gave its fifteen pictures one after the other and then asked for
 * all of them; the virtual display does not give a third while two have not come back, and the encoder was waiting for it. So
 * the pictures inside the encoder are counted before each new one, and as many as the display allows is NOT GOOD.
 *
 * With B2L_H264_CHECK_MAIN it is a program of its own for a Mac: the same encoder is there (tests/test_h264_check.py).
 */
#include <CoreFoundation/CoreFoundation.h>
#include <CoreMedia/CoreMedia.h>
#include <CoreVideo/CoreVideo.h>
#include <VideoToolbox/VideoToolbox.h>
#include <dispatch/dispatch.h>
#include <dlfcn.h>
#include <mach/mach_time.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#ifndef B2L_H264_CHECK_MAIN
#include <os/log.h>
#include <sys/sysctl.h>
#endif
#include "b2l_h264_check.h"
#include "b2l_vtenc_car.h"

#define WIDTH  1920u
#define HEIGHT 640u
#define COUNT  15u

/* as the virtual display opens its session; not in the public headers */
typedef OSStatus (*create_with_options_fn)(CFAllocatorRef, int32_t, int32_t, CMVideoCodecType, CFDictionaryRef, CFDictionaryRef,
    CFAllocatorRef, VTCompressionOutputCallback, void *, CFDictionaryRef, VTCompressionSessionRef *);

struct one {
	const char *name;
	CMVideoCodecType codec;
	int average;                    /* 0: not set here (the car's encoder has one from its making) */
};
static const struct one all[] = {
	{ "as the car gets it", B2L_CAR_TRY, 0 },
	{ "the plain encoder alone", 'avc1', B2L_CAR_AVERAGE },
};

struct run {
	struct b2l_h264_result r;
	VTDecompressionSessionRef decoder;
	unsigned back;                  /* pictures the encoder has answered for, well or not */
};

static void say(const char *format, ...) __attribute__((format(printf, 1, 2)));
static void
say(const char *format, ...)
{
	char line[640];
	va_list ap;
	va_start(ap, format);
	vsnprintf(line, sizeof(line), format, ap);
	va_end(ap);
#ifdef B2L_H264_CHECK_MAIN
	puts(line);
	fflush(stdout);
#else
	os_log(OS_LOG_DEFAULT, "%{public}s", line);
#endif
}

static CFNumberRef
number(int value)
{
	return CFNumberCreate(NULL, kCFNumberIntType, &value);
}

static OSStatus
set_int(VTSessionRef session, CFStringRef key, int value)
{
	CFNumberRef n = number(value);
	OSStatus status = VTSessionSetProperty(session, key, n);
	CFRelease(n);
	return status;
}

/* {rate, 1 s, rate / 5, 0.1 s}: how the virtual display limits CarPlay */
static OSStatus
set_limits(VTSessionRef session, double bytes_s)
{
	const double v[4] = { bytes_s, 1, bytes_s / 5, 0.1 };
	CFMutableArrayRef a = CFArrayCreateMutable(NULL, 0, &kCFTypeArrayCallBacks);
	for (int i = 0; i < 4; i++) {
		CFNumberRef n = CFNumberCreate(NULL, kCFNumberDoubleType, &v[i]);
		CFArrayAppendValue(a, n);
		CFRelease(n);
	}
	OSStatus status = VTSessionSetProperty(session, kVTCompressionPropertyKey_DataRateLimits, a);
	CFRelease(a);
	return status;
}

static void
decoded(void *context, void *frame, OSStatus status, VTDecodeInfoFlags flags, CVImageBufferRef image, CMTime pts, CMTime duration)
{
	struct run *run = context;
	(void)flags; (void)pts; (void)duration;
	if (status != noErr || image == NULL || CVPixelBufferLockBaseAddress(image, kCVPixelBufferLock_ReadOnly) != kCVReturnSuccess) {
		return;
	}
	const uint8_t *pixels = CVPixelBufferGetBaseAddressOfPlane(image, 0);
	if (pixels != NULL && CVPixelBufferGetWidth(image) >= WIDTH && CVPixelBufferGetHeight(image) >= HEIGHT) {
		run->r.decoded++;
		run->r.last = (unsigned)(uintptr_t)frame;
		for (unsigned i = 0; i < 4; i++) {
			b2l_h264_compare(pixels, CVPixelBufferGetBytesPerRowOfPlane(image, 0), WIDTH, HEIGHT / 4 * i, HEIGHT / 4 * (i + 1),
			    run->r.last, &run->r.error[i], &run->r.detail[i]);
		}
	}
	CVPixelBufferUnlockBaseAddress(image, kCVPixelBufferLock_ReadOnly);
}

static void
encoded(void *context, void *frame, OSStatus status, VTEncodeInfoFlags flags, CMSampleBufferRef sample)
{
	struct run *run = context;
	if (flags & kVTEncodeInfo_FrameDropped) {
		run->r.dropped++;
		__atomic_add_fetch(&run->back, 1, __ATOMIC_RELEASE);
		return;
	}
	CMBlockBufferRef block = status == noErr && sample != NULL ? CMSampleBufferGetDataBuffer(sample) : NULL;
	size_t bytes = block != NULL ? CMBlockBufferGetDataLength(block) : 0;
	uint8_t *copy = bytes != 0 ? malloc(bytes) : NULL;
	if (copy == NULL || CMBlockBufferCopyDataBytes(block, 0, bytes, copy) != kCMBlockBufferNoErr) {
		run->r.failed++;
		free(copy);
		__atomic_add_fetch(&run->back, 1, __ATOMIC_RELEASE);
		return;
	}
	run->r.whole += (unsigned)b2l_h264_whole(copy, bytes);
	if (run->r.out++ == 0) {
		run->r.first_bytes = (unsigned)bytes;
	} else {
		run->r.later_bytes += (unsigned)bytes;
	}
	run->r.slices = b2l_h264_slices(copy, bytes, &run->r.last_first);
	free(copy);
	if (run->decoder == NULL) {
		/* the software decoder: the phone's block for H.264 is another thing that could go wrong */
		const void *keys[] = { CFSTR("EnableHardwareAcceleratedVideoDecoder") }, *values[] = { kCFBooleanFalse };
		CFDictionaryRef spec = CFDictionaryCreate(NULL, keys, values, 1, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
		CFNumberRef format = number('420f');
		const void *image_keys[] = { kCVPixelBufferPixelFormatTypeKey }, *image_values[] = { format };
		CFDictionaryRef image = CFDictionaryCreate(NULL, image_keys, image_values, 1, &kCFTypeDictionaryKeyCallBacks,
		    &kCFTypeDictionaryValueCallBacks);
		VTDecompressionOutputCallbackRecord back = { decoded, run };
		VTDecompressionSessionCreate(NULL, CMSampleBufferGetFormatDescription(sample), spec, image, &back, &run->decoder);
		CFRelease(image);
		CFRelease(format);
		CFRelease(spec);
	}
	if (run->decoder != NULL) {
		VTDecompressionSessionDecodeFrame(run->decoder, sample, 0, frame, NULL);
	}
	__atomic_add_fetch(&run->back, 1, __ATOMIC_RELEASE);
}

/* The pictures still inside the encoder. As many as the display allows: a tenth of a second for one to come back, as the
 * encoder may answer from another thread. */
static unsigned
inside(const struct run *run)
{
	unsigned n = run->r.given - __atomic_load_n(&run->back, __ATOMIC_ACQUIRE);
	for (int i = 0; i < 100 && n >= B2L_CHECK_INSIDE; i++) {
		usleep(1000);
		n = run->r.given - __atomic_load_n(&run->back, __ATOMIC_ACQUIRE);
	}
	return n;
}

static bool
draw(CVPixelBufferRef buffer, unsigned t)
{
	if (CVPixelBufferLockBaseAddress(buffer, 0) != kCVReturnSuccess) {
		return false;
	}
	uint8_t *luma = CVPixelBufferGetBaseAddressOfPlane(buffer, 0), *colour = CVPixelBufferGetBaseAddressOfPlane(buffer, 1);
	size_t luma_row = CVPixelBufferGetBytesPerRowOfPlane(buffer, 0), colour_row = CVPixelBufferGetBytesPerRowOfPlane(buffer, 1);
	if (luma != NULL && colour != NULL) {
		for (unsigned y = 0; y < HEIGHT; y++) {
			for (unsigned x = 0; x < WIDTH; x++) {
				luma[y * luma_row + x] = b2l_h264_luma(x, y, t);
			}
		}
		for (unsigned y = 0; y < HEIGHT / 2; y++) {
			memset(colour + y * colour_row, 128, WIDTH);
		}
	}
	CVPixelBufferUnlockBaseAddress(buffer, 0);
	return luma != NULL && colour != NULL;
}

static uint64_t
microseconds(void)
{
	static mach_timebase_info_data_t base;
	if (base.denom == 0) {
		mach_timebase_info(&base);
	}
	return mach_absolute_time() * base.numer / base.denom / 1000;
}

static int
try_one(const struct one *one, struct b2l_h264_result *result)
{
	struct run run;
	VTCompressionSessionRef session = NULL;
	OSStatus refused = noErr;
	memset(&run, 0, sizeof(run));

	CFNumberRef format = number('420f');
	/* the format and nothing else, as the virtual display */
	const void *image_keys[] = { kCVPixelBufferPixelFormatTypeKey }, *image_values[] = { format };
	CFDictionaryRef image = CFDictionaryCreate(NULL, image_keys, image_values, 1, &kCFTypeDictionaryKeyCallBacks,
	    &kCFTypeDictionaryValueCallBacks);
	const void *option_keys[] = { CFSTR("AllowClientProcessEncode") }, *option_values[] = { kCFBooleanTrue };
	CFDictionaryRef options = CFDictionaryCreate(NULL, option_keys, option_values, 1, &kCFTypeDictionaryKeyCallBacks,
	    &kCFTypeDictionaryValueCallBacks);
	create_with_options_fn create = (create_with_options_fn)dlsym(RTLD_DEFAULT, "VTCompressionSessionCreateWithOptions");
	OSStatus status = create != NULL ?
	    create(NULL, WIDTH, HEIGHT, one->codec, NULL, image, NULL, encoded, &run, options, &session) :
	    VTCompressionSessionCreate(NULL, WIDTH, HEIGHT, one->codec, NULL, image, NULL, encoded, &run, &session);
	CFRelease(options);
	CFRelease(image);
	CFRelease(format);
	if (status != noErr || session == NULL) {
		say("b2l-vtenc: CarPlay's picture, %s: no session, %d", one->name, (int)status);
		return 0;
	}
	/* in the virtual display's order; it goes on when one is refused, and so does this */
	VTSessionSetProperty(session, kVTCompressionPropertyKey_AllowFrameReordering, kCFBooleanFalse);
	VTSessionSetProperty(session, kVTCompressionPropertyKey_AllowTemporalCompression, kCFBooleanTrue);
	VTSessionSetProperty(session, kVTCompressionPropertyKey_ColorPrimaries, kCVImageBufferColorPrimaries_ITU_R_709_2);
	VTSessionSetProperty(session, kVTCompressionPropertyKey_YCbCrMatrix, kCVImageBufferYCbCrMatrix_ITU_R_601_4);
	OSStatus usage = set_int(session, CFSTR("EncoderUsage"), 38);
	OSStatus limits = set_limits(session, 1000000);
	set_int(session, kVTCompressionPropertyKey_ExpectedFrameRate, 30);
	set_limits(session, 750000);
	if (one->average != 0) {
		refused = set_int(session, kVTCompressionPropertyKey_AverageBitRate, one->average);
	}
	CVPixelBufferPoolRef pool = VTCompressionSessionGetPixelBufferPool(session);
	uint64_t total = 0;
	for (unsigned t = 0; t < COUNT; t++) {
		CVPixelBufferRef buffer = NULL;
		if (pool == NULL || CVPixelBufferPoolCreatePixelBuffer(NULL, pool, &buffer) != kCVReturnSuccess || !draw(buffer, t)) {
			CVPixelBufferRelease(buffer);
			break;
		}
		run.r.shared += CVPixelBufferGetIOSurface(buffer) != NULL;
		uint64_t before = microseconds();
		status = VTCompressionSessionEncodeFrame(session, buffer, CMTimeMake(t, 30), kCMTimeInvalid, NULL, (void *)(uintptr_t)t, NULL);
		uint64_t took = microseconds() - before;
		CVPixelBufferRelease(buffer);
		run.r.given++;
		if (status != noErr) {
			run.r.failed++;
			__atomic_add_fetch(&run.back, 1, __ATOMIC_RELEASE);      /* it does not come back */
		}
		if (run.r.held < B2L_CHECK_INSIDE) {
			unsigned held = inside(&run);
			run.r.held = held > run.r.held ? held : run.r.held;
		}
		total += took;
		if (took > run.r.worst_us) {
			run.r.worst_us = (unsigned)took;
		}
	}
	VTCompressionSessionCompleteFrames(session, kCMTimeInvalid);
	if (run.decoder != NULL) {
		VTDecompressionSessionWaitForAsynchronousFrames(run.decoder);
	}
	VTCompressionSessionInvalidate(session);
	CFRelease(session);
	if (run.decoder != NULL) {
		VTDecompressionSessionInvalidate(run.decoder);
		CFRelease(run.decoder);
	}
	struct b2l_h264_result *r = &run.r;
	r->average_us = r->given ? (unsigned)(total / r->given) : 0;
	int good = b2l_h264_good(r);
	say("b2l-vtenc: CarPlay's picture, %s: %s: %u given, %u of them to be shared, %u out (%u whole), at most %u kept back, %u thrown away, %u failed; first %u bytes, the others %u each; "
	    "%d slices, the last from macroblock %u of %u; %u.%u ms each, %u at worst; decoded %u, of the last one (%u) by quarters detail "
	    "%u%% %u%% %u%% %u%%, error x10 %u %u %u %u; usage %d, limits %d, own settings %d",
	    one->name, good ? "GOOD" : "NOT GOOD", r->given, r->shared, r->out, r->whole, r->held, r->dropped, r->failed, r->first_bytes,
	    r->out > 1 ? r->later_bytes / (r->out - 1) : 0, r->slices, r->last_first, WIDTH / 16 * (HEIGHT / 16), r->average_us / 1000,
	    r->average_us / 100 % 10, r->worst_us / 1000, r->decoded, r->last, r->detail[0], r->detail[1], r->detail[2], r->detail[3],
	    r->error[0], r->error[1], r->error[2], r->error[3], (int)usage, (int)limits, (int)refused);
	*result = *r;
	return good;
}

#ifdef B2L_H264_CHECK_MAIN
void
b2l_car_say(const char *line)
{
	say("%s", line);
}

/* 0: the car's encoder is good here; 1: it is not, for a reason of this system's encoder; 2: its pictures cannot be shared, or
 * 4: it keeps them back, which are ours to answer for; 3: it could not be tried */
int
main(void)
{
	struct b2l_h264_result r[2] = { { 0 } };
	const char *why = NULL;
	int status = b2l_car_register(B2L_CAR_TRY, &why), good;
	say("registered: %d%s%s", status, why != NULL ? ", " : "", why != NULL ? why : "");
	good = try_one(&all[0], &r[0]);
	(void)try_one(&all[1], &r[1]);
	return good ? 0 : status != 0 || r[0].given == 0 ? 3 : r[0].shared != r[0].given ? 2 : r[0].held >= B2L_CHECK_INSIDE ? 4 : 1;
}
#else
void b2l_h264_check_later(void) __attribute__((visibility("hidden")));

static void
check(void *unused)
{
	struct b2l_h264_result result;
	char boot[64] = "";
	size_t bytes = sizeof(boot) - 1;
	(void)unused;
	if (sysctlbyname("kern.bootsessionuuid", boot, &bytes, NULL, 0) != 0) {
		boot[0] = '\0';
	}
	if (!b2l_h264_first_time(B2L_CHECK_MARKER, boot)) {
		say("b2l-vtenc: CarPlay's picture has been tried in this boot already; no line of it above: the try ended videocodecd");
		return;
	}
	for (size_t i = 0; i < sizeof(all) / sizeof(all[0]); i++) {
		(void)try_one(&all[i], &result);
	}
}

/* 20 s after videocodecd's start, when the program that asked for it has been served; not later in the phone's day */
void
b2l_h264_check_later(void)
{
	if (microseconds() / 1000000 > 900) {
		return;
	}
	dispatch_after_f(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(20 * NSEC_PER_SEC)),
	    dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), NULL, check);
}
#endif
