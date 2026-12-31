/*
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * S10 port, round 177: Live Photos.
 *
 * iOS makes the film of a Live Photo itself: its session keeps the viewfinder's frames and the sound of the last 1.5 s, and when a photograph
 * is taken it writes those and the 1.5 s after into a film with the photograph's own mark (read from iOS 27.2.1's CMCapture, in our words).
 * Two things it needs are not on this phone.
 *
 *   What waits. Every waiting frame is squeezed as a JPEG by Apple's JPEG hardware, and opened again for the film
 *   (-[BWIntermediateJPEGCompressor newJPEGSampleBufferFromUncompressedSampleBuffer:], -[BWPhotoDecompressor
 *   newUncompressedSampleBufferFromSampleBuffer:]). There is no such hardware here, and by the processor thirty a second would be a third of a
 *   core for as long as the camera is open. So a waiting frame is a plain copy in memory of our own: a millisecond, and 2.8 MB each, some 130 MB
 *   for the 1.5 s, given back when the camera closes. (A copy, and not the frame: the graph has a handful of those, and 45 are to wait.)
 *   Opened, it is what it was. The film goes through the phone's own encoder, as every other (b2l-vtenc-car.c).
 *
 *   The middle. See camera_live.h; camera_device.c asks hakios_camera_live_runs() whether anybody waits for those frames.
 *
 * Offered only when a film's sound has worked once (film_sound.h): without a sound iOS's writer waits for it for ever, and the photograph's film
 * with it. An earlier try, on another phone, ended cameracaptured while the graph was built (camera_refuse.c). So it is on trial as the lenses are
 * (camera_lenses.c): counted before it is tried, and after two tries that ended cameracaptured it is not offered any more by this kernel.
 * The Camera app is told by a notice's state (LIVE_NOTICE), which userspace/b2l-camera-app.h reads.
 *
 * cam_live: 1 as above (the default), 2 without waiting for a film with a sound, 0 never.
 */
#include <CoreFoundation/CoreFoundation.h>
#include <CoreMedia/CoreMedia.h>
#include <CoreVideo/CoreVideo.h>
#include <dispatch/dispatch.h>
#include <notify.h>
#include <objc/runtime.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <time.h>
#include "camera_lenses.h"
#include "camera_live.h"
#include "camera_live_ios.h"
#include "scion_bootline.h"

void hakios_camera_say(const char *format, ...) __attribute__((format(printf, 1, 2)));    /* camera_say.c */
#define say hakios_camera_say

IMP live_original_squeeze, live_original_open;

static struct {
	pthread_mutex_t lock;
	bool            decided, offered;
	int             notice;                 /* its token; it is kept, or the state goes */
	bool            asked, lasted, opened;  /* the graph was built with it; its frames have come; a film was made */
	CVPixelBufferPoolRef pool;
	size_t          width, height;          /* the pool's */
	OSType          format;
	uint64_t        kept, refused, us, at_us;       /* frames, and when the last one came */
	struct live_film film;
	uint64_t        film_us;                /* when a frame was last taken out */
} live = { .lock = PTHREAD_MUTEX_INITIALIZER };

static uint64_t
live_now_us(void)
{
	return clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1000;
}

/* once, before the session's list of formats is made */
void
hakios_camera_live_decide(char sound)
{
	pthread_mutex_lock(&live.lock);
	if (!live.decided) {
		const unsigned tries = hakios_camera_tries(HAKIOS_CAMERA_TRY_LIVE);
		const enum live_offer is = live_offer((long)scion_boot_arg_number("cam_live", 1), sound, tries, HAKIOS_CAMERA_TRIES);

		live.decided = true;
		live.offered = is == LIVE_OFFERED;
		if (notify_register_check(LIVE_NOTICE, &live.notice) == NOTIFY_STATUS_OK) {
			(void)notify_set_state(live.notice, live.offered);
		}
		say("live photo: %s", is == LIVE_OFFERED ? "offered" : is == LIVE_OFF ? "not offered (cam_live=0)" : is == LIVE_FELL ?
		    "not offered: cameracaptured ended both times it was tried" :
		    "not offered yet: no film has had its sound (take one, and it is from the next start on)");
	}
	pthread_mutex_unlock(&live.lock);
}

bool
hakios_camera_live(void)
{
	pthread_mutex_lock(&live.lock);
	const bool is = live.offered;
	pthread_mutex_unlock(&live.lock);
	return is;
}

/* a graph with the film's part is about to be built */
void
hakios_camera_live_asked(void)
{
	pthread_mutex_lock(&live.lock);
	const bool first = !live.asked;
	live.asked = true;
	pthread_mutex_unlock(&live.lock);
	if (first) {
		hakios_camera_try(HAKIOS_CAMERA_TRY_LIVE, true);
	}
}

/* are the viewfinder's frames being put aside? */
bool
hakios_camera_live_runs(void)
{
	return live_now_us() - __atomic_load_n(&live.at_us, __ATOMIC_RELAXED) < 300000 && __atomic_load_n(&live.kept, __ATOMIC_RELAXED) != 0;
}

static CVPixelBufferPoolRef
live_pool(size_t width, size_t height, OSType format)
{
	const int w = (int)width, h = (int)height, f = (int)format;
	CFMutableDictionaryRef d = CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
	CFDictionaryRef none = CFDictionaryCreate(NULL, NULL, NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
	CFNumberRef number[3] = { CFNumberCreate(NULL, kCFNumberIntType, &w), CFNumberCreate(NULL, kCFNumberIntType, &h),
	    CFNumberCreate(NULL, kCFNumberIntType, &f) };
	CVPixelBufferPoolRef pool = NULL;

	if (d != NULL && none != NULL && number[0] != NULL && number[1] != NULL && number[2] != NULL) {
		CFDictionarySetValue(d, kCVPixelBufferWidthKey, number[0]);
		CFDictionarySetValue(d, kCVPixelBufferHeightKey, number[1]);
		CFDictionarySetValue(d, kCVPixelBufferPixelFormatTypeKey, number[2]);
		CFDictionarySetValue(d, kCVPixelBufferIOSurfacePropertiesKey, none);
		(void)CVPixelBufferPoolCreate(NULL, NULL, d, &pool);
	}
	for (int i = 0; i < 3; i++) {
		if (number[i] != NULL) {
			CFRelease(number[i]);
		}
	}
	if (none != NULL) {
		CFRelease(none);
	}
	if (d != NULL) {
		CFRelease(d);
	}
	return pool;
}

/* a buffer of ours like `from'; no more than LIVE_FRAMES of them at once. The lock is held. */
static CVPixelBufferRef
live_buffer(CVPixelBufferRef from)
{
	const size_t width = CVPixelBufferGetWidth(from), height = CVPixelBufferGetHeight(from);
	const OSType format = CVPixelBufferGetPixelFormatType(from);
	static CFDictionaryRef most;
	CVPixelBufferRef pb = NULL;

	if (live.pool == NULL || live.width != width || live.height != height || live.format != format) {
		if (live.pool != NULL) {
			CVPixelBufferPoolRelease(live.pool);
		}
		live.pool = live_pool(width, height, format);
		live.width = width;
		live.height = height;
		live.format = format;
	}
	if (most == NULL) {
		const int n = LIVE_FRAMES;
		CFNumberRef number = CFNumberCreate(NULL, kCFNumberIntType, &n);

		if (number != NULL) {
			most = CFDictionaryCreate(NULL, (const void **)&kCVPixelBufferPoolAllocationThresholdKey, (const void **)&number, 1,
			    &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
			CFRelease(number);
		}
	}
	if (live.pool == NULL || most == NULL ||
	    CVPixelBufferPoolCreatePixelBufferWithAuxAttributes(NULL, live.pool, most, &pb) != kCVReturnSuccess) {
		return NULL;
	}
	return pb;
}

static bool
live_copy(CVPixelBufferRef to, CVPixelBufferRef from)
{
	const size_t planes = CVPixelBufferGetPlaneCount(from);
	bool is = false;

	if (planes != CVPixelBufferGetPlaneCount(to) || CVPixelBufferLockBaseAddress(from, kCVPixelBufferLock_ReadOnly) != kCVReturnSuccess) {
		return false;
	}
	if (CVPixelBufferLockBaseAddress(to, 0) == kCVReturnSuccess) {
		for (size_t i = 0; i < planes; i++) {
			live_plane(CVPixelBufferGetBaseAddressOfPlane(to, i), CVPixelBufferGetBytesPerRowOfPlane(to, i),
			    CVPixelBufferGetBaseAddressOfPlane(from, i), CVPixelBufferGetBytesPerRowOfPlane(from, i), CVPixelBufferGetHeightOfPlane(from, i));
		}
		if (planes == 0) {
			live_plane(CVPixelBufferGetBaseAddress(to), CVPixelBufferGetBytesPerRow(to), CVPixelBufferGetBaseAddress(from),
			    CVPixelBufferGetBytesPerRow(from), CVPixelBufferGetHeight(from));
		}
		CVPixelBufferUnlockBaseAddress(to, 0);
		is = true;
	}
	CVPixelBufferUnlockBaseAddress(from, kCVPixelBufferLock_ReadOnly);
	CVBufferPropagateAttachments(from, to);
	return is;
}

/* what iOS hangs on a frame and changes later is the copy's own, as it is with a squeezed one */
static void
live_own(CMSampleBufferRef frame, CFStringRef key)
{
	CFTypeRef had = CMGetAttachment(frame, key, NULL);

	if (had != NULL && CFGetTypeID(had) == CFDictionaryGetTypeID()) {
		CFMutableDictionaryRef own = CFDictionaryCreateMutableCopy(NULL, 0, had);

		if (own != NULL) {
			CMSetAttachment(frame, key, own, kCMAttachmentMode_ShouldPropagate);
			CFRelease(own);
		}
	}
}

/* a frame is put aside */
CMSampleBufferRef
live_squeeze(id self, SEL selector, CMSampleBufferRef frame)
{
	const uint64_t from_us = live_now_us();
	CVPixelBufferRef from = frame != NULL ? CMSampleBufferGetImageBuffer(frame) : NULL, to;
	CMVideoFormatDescriptionRef format = NULL;
	CMSampleBufferRef made = NULL;
	CMSampleTimingInfo timing;
	struct live_film film = { 0 };
	bool lasted = false, told = false;

	if (from == NULL) {
		return ((CMSampleBufferRef (*)(id, SEL, CMSampleBufferRef))live_original_squeeze)(self, selector, frame);
	}
	pthread_mutex_lock(&live.lock);
	to = live_buffer(from);
	pthread_mutex_unlock(&live.lock);
	if (to != NULL && live_copy(to, from) && CMSampleBufferGetSampleTimingInfo(frame, 0, &timing) == noErr &&
	    CMVideoFormatDescriptionCreateForImageBuffer(NULL, to, &format) == noErr) {
		(void)CMSampleBufferCreateReadyWithImageBuffer(NULL, to, format, &timing, &made);
	}
	if (made != NULL) {
		CMPropagateAttachments(frame, made);
		live_own(made, CFSTR("MetadataDictionary"));
		live_own(made, CFSTR("AttachedMedia"));
	}
	if (format != NULL) {
		CFRelease(format);
	}
	if (to != NULL) {
		CVPixelBufferRelease(to);
	}
	const uint64_t now = live_now_us();

	pthread_mutex_lock(&live.lock);
	if (made != NULL) {
		live.kept++;
		live.us += now - from_us;
		__atomic_store_n(&live.at_us, now, __ATOMIC_RELAXED);
	} else {
		live.refused++;
	}
	if (live.kept == LIVE_LASTS && !live.lasted) {
		live.lasted = lasted = true;
	}
	if (live.film.frames != 0 && now - live.film_us > 1000000) {
		film = live.film;
		live.film = (struct live_film){ 0 };
		told = true;
	}
	const double each_ms = live.kept != 0 ? (double)live.us / 1000 / (double)live.kept : 0;
	const uint64_t refused = live.refused;
	pthread_mutex_unlock(&live.lock);
	if (lasted) {
		hakios_camera_try(HAKIOS_CAMERA_TRY_LIVE, false);
		say("live photo: the frames before a photograph wait: %zux%zu, %.1f MB and %.1f ms each", CVPixelBufferGetWidth(from),
		    CVPixelBufferGetHeight(from), (double)CVPixelBufferGetDataSize(from) / 1e6, each_ms);
	}
	if (told) {
		say("live photo: a film of %u frames, %.2f s, at most %.0f ms between two (%.1f ms to put one aside, %llu found no room)", film.frames,
		    film.last - film.first, film.gap * 1000, each_ms, (unsigned long long)refused);
	}
	return made;
}

static void
live_film_lasted(void *context)
{
	(void)context;
	hakios_camera_try(HAKIOS_CAMERA_TRY_LIVE, false);
}

/* and taken out again, for the film */
CMSampleBufferRef
live_open(id self, SEL selector, CMSampleBufferRef frame)
{
	bool first;

	if (frame == NULL || CMSampleBufferGetImageBuffer(frame) == NULL) {
		return ((CMSampleBufferRef (*)(id, SEL, CMSampleBufferRef))live_original_open)(self, selector, frame);
	}
	pthread_mutex_lock(&live.lock);
	live_film_frame(&live.film, CMTimeGetSeconds(CMSampleBufferGetPresentationTimeStamp(frame)));
	live.film_us = live_now_us();
	first = !live.opened;
	live.opened = true;
	pthread_mutex_unlock(&live.lock);
	if (first) {
		/* (the film's own part, the encoder and the writer, is on trial too) */
		hakios_camera_try(HAKIOS_CAMERA_TRY_LIVE, true);
		dispatch_after_f(dispatch_time(DISPATCH_TIME_NOW, 6 * (int64_t)NSEC_PER_SEC), dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), NULL,
		    live_film_lasted);
	}
	return (CMSampleBufferRef)CFRetain(frame);
}
