/*
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * S10 port, round 177: iOS's own night mode, whose photographs camera_device.c takes (camera_night.h).
 *
 * The Camera app shows its moon when three things are so (read from iOS 27.2.1's CameraUI, AVFCapture and CMCapture, in our words):
 * the model has a night mode (b2l-camera-app.h writes that), the camera's format says DigitalFlashSupported (camera27.c writes it into
 * the session's list of formats), and cameracaptured says of the scene that it is one, by a notice with the state and the seconds a
 * photograph takes. iOS finds the last out from what Apple's ISP says of each frame, and takes the photograph with a network that this
 * phone has no hardware for. Here camera_device.c says what the scene is, and takes the photograph itself. So, in cameracaptured alone:
 *
 *   the photograph's wish    (-[FigCaptureStillImageSettings digitalFlashMode], and a held shutter's) is kept for hakios_camera_night_asked(),
 *                            and CMCapture is told 0: one plain picture, which is what it gets;
 *   the sink's               (-[FigCaptureIrisSinkConfiguration digitalFlashCaptureEnabled]) is NO: no graph for the network is built;
 *   the scene's state        (-[BWFigVideoCaptureDevice digitalFlashStatus], digitalFlashExposureTimes, and the notice) is ours,
 *                            when somebody asks for it: an app that never heard of a night mode is not told;
 *   the picture's time       (the "photoProcessingTimeRange" by which the app counts down) is the one the sensor will take.
 *
 * The formats' own answers inside cameracaptured stay NO (camera_stills.c). cam_night=0 on the boot line: none of this.
 */
#include <CoreFoundation/CoreFoundation.h>
#include <dispatch/dispatch.h>
#include <objc/message.h>
#include <objc/runtime.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "camera_moon.h"
#include "scion_bootline.h"

void hakios_camera_say(const char *format, ...) __attribute__((format(printf, 1, 2)));    /* camera_say.c */
#define say hakios_camera_say

/* (the runtime's, in libobjc and in no header) */
id objc_storeWeak(id *location, id object);
id objc_loadWeakRetained(id *location);
void objc_release(id object);
id objc_autorelease(id object);

IMP moon_original_wish, moon_original_moment, moon_original_ready, moon_original_status, moon_original_times, moon_original_monitor,
    moon_original_post, moon_original_ranges, moon_original_stream;

static struct {
	pthread_mutex_t lock;
	int     says;
	double  least, most;            /* seconds */
	int     asked;                  /* the last photograph's wish */
	int     monitored;              /* somebody wants to know */
	id      device;                 /* weak: whom he asked */
} moon = { .lock = PTHREAD_MUTEX_INITIALIZER };

long
hakios_camera_night(void)
{
	static long asked = -1;

	if (asked < 0) {
		const long n = (long)scion_boot_arg_number("cam_night", 1);

		asked = n < 0 || n > 2 || scion_boot_arg_number("cam_whole", 1) == 0 ? 0 : n;
	}
	return asked;
}

int
hakios_camera_night_asked(void)
{
	pthread_mutex_lock(&moon.lock);
	const int asked = moon.asked, says = moon.says;
	pthread_mutex_unlock(&moon.lock);
	return says == 0 ? 0 : hakios_camera_night() == 2 && says == 2 && asked == 0 ? 1 : asked;
}

/* the state, as iOS writes it: { Status, ExposureTimes: { Min, Max } }, the times empty where there is none */
static CFDictionaryRef
moon_scene(void)
{
	CFStringRef names[2] = { CFSTR("Min"), CFSTR("Max") }, keys[2] = { CFSTR("Status"), CFSTR("ExposureTimes") };

	pthread_mutex_lock(&moon.lock);
	const int says = moon.monitored != 0 ? moon.says : 0;
	const double least = moon.least, most = moon.most;
	pthread_mutex_unlock(&moon.lock);

	CFNumberRef of[2] = { CFNumberCreate(NULL, kCFNumberDoubleType, &least), CFNumberCreate(NULL, kCFNumberDoubleType, &most) };
	CFDictionaryRef times = CFDictionaryCreate(NULL, (const void **)names, (const void **)of, says != 0 ? 2 : 0, &kCFTypeDictionaryKeyCallBacks,
	    &kCFTypeDictionaryValueCallBacks);
	CFNumberRef status = CFNumberCreate(NULL, kCFNumberIntType, &says);
	const void *values[2] = { status, times };
	CFDictionaryRef scene = CFDictionaryCreate(NULL, (const void **)keys, values, 2, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);

	CFRelease(of[0]);
	CFRelease(of[1]);
	CFRelease(status);
	CFRelease(times);
	return scene;
}

static void
moon_tell(void *context)
{
	id device;

	(void)context;
	pthread_mutex_lock(&moon.lock);
	device = objc_loadWeakRetained(&moon.device);
	pthread_mutex_unlock(&moon.lock);
	if (device == NULL) {
		return;
	}
	/* (no flash that is lit by itself, no scene for several frames of iOS's: as every notice of this phone's has said) */
	CFStringRef keys[4] = { CFSTR("FlashScene"), CFSTR("HDRScene"), CFSTR("SISScene"), CFSTR("DigitalFlashScene") };
	CFDictionaryRef scene = moon_scene();
	const void *values[4] = { kCFBooleanFalse, kCFBooleanFalse, kCFBooleanFalse, scene };
	CFDictionaryRef payload = CFDictionaryCreate(NULL, (const void **)keys, values, 4, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);

	((void (*)(id, SEL, id, id))objc_msgSend)(device, sel_registerName("_postNotificationWithPayload:notificationPayload:"),
	    (id)CFSTR("StillImageSceneChanged"), (id)payload);
	CFRelease(payload);
	CFRelease(scene);
	objc_release(device);
}

/* (not from the frames' own thread: the last who holds a device ends its streams, and waits for that thread) */
static void
moon_tell_soon(void)
{
	dispatch_async_f(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), NULL, moon_tell);
}

void
hakios_camera_night_says(int says, double least, double most)
{
	static unsigned told;

	pthread_mutex_lock(&moon.lock);
	const bool changed = says != moon.says || (says != 0 && (least != moon.least || most != moon.most)), monitored = moon.monitored != 0;

	moon.says = says;
	moon.least = least;
	moon.most = most;
	pthread_mutex_unlock(&moon.lock);
	if (changed && hakios_camera_night() != 0) {
		if (told++ < 12) {
			say("the night: %s; %.1f to %.1f s%s", says == 2 ? "the moon by itself" : says == 1 ? "it could be" : "no", least, most,
			    monitored ? "" : " (nobody asks)");
		}
		if (monitored) {
			moon_tell_soon();
		}
	}
}

/* ---- the methods ------------------------------------------------------------------------------------------------ */

static int
moon_wished(IMP original, id self, SEL selector)
{
	const int asked = ((int (*)(id, SEL))original)(self, selector);

	if (hakios_camera_night() == 0) {
		return asked;
	}
	pthread_mutex_lock(&moon.lock);
	moon.asked = asked < 0 || asked > 2 ? 0 : asked;
	pthread_mutex_unlock(&moon.lock);
	return 0;
}

int
moon_wish(id self, SEL selector)
{
	return moon_wished(moon_original_wish, self, selector);
}

int
moon_moment(id self, SEL selector)
{
	return moon_wished(moon_original_moment, self, selector);
}

bool
moon_ready(id self, SEL selector)
{
	return hakios_camera_night() == 0 && ((bool (*)(id, SEL))moon_original_ready)(self, selector);
}

int
moon_status(id self, SEL selector)
{
	if (hakios_camera_night() == 0) {
		return ((int (*)(id, SEL))moon_original_status)(self, selector);
	}
	pthread_mutex_lock(&moon.lock);
	const int says = moon.says;
	pthread_mutex_unlock(&moon.lock);
	return says;
}

id
moon_times(id self, SEL selector)
{
	CFStringRef keys[2] = { CFSTR("Min"), CFSTR("Max") };

	if (hakios_camera_night() == 0) {
		return ((id (*)(id, SEL))moon_original_times)(self, selector);
	}
	pthread_mutex_lock(&moon.lock);
	const int says = moon.says;
	const double least = moon.least, most = moon.most;
	pthread_mutex_unlock(&moon.lock);

	CFNumberRef of[2] = { CFNumberCreate(NULL, kCFNumberDoubleType, &least), CFNumberCreate(NULL, kCFNumberDoubleType, &most) };
	CFDictionaryRef times = CFDictionaryCreate(NULL, (const void **)keys, (const void **)of, says != 0 ? 2 : 0, &kCFTypeDictionaryKeyCallBacks,
	    &kCFTypeDictionaryValueCallBacks);

	CFRelease(of[0]);
	CFRelease(of[1]);
	return objc_autorelease((id)times);
}

int
moon_monitor(id self, SEL selector, int flash, int hdr, int quality, int night)
{
	if (hakios_camera_night() == 0) {
		return ((int (*)(id, SEL, int, int, int, int))moon_original_monitor)(self, selector, flash, hdr, quality, night);
	}
	pthread_mutex_lock(&moon.lock);
	const bool tell = night != 0 && moon.says != 0;

	moon.monitored = night;
	(void)objc_storeWeak(&moon.device, self);
	pthread_mutex_unlock(&moon.lock);
	/* (the rest is iOS's own business; of the night it hears nothing, or it would look for one in what our frames do not say) */
	const int answer = ((int (*)(id, SEL, int, int, int, int))moon_original_monitor)(self, selector, flash, hdr, quality, 0);

	if (tell) {
		moon_tell_soon();
	}
	return answer;
}

/* a notice of iOS's own about the scene: with our night in it, or the moon would go out with the next change of anything else */
void
moon_post(id self, SEL selector, id name, id payload)
{
	void (*original)(id, SEL, id, id) = (void (*)(id, SEL, id, id))moon_original_post;
	CFTypeRef had;

	if (hakios_camera_night() == 0 || name == NULL || payload == NULL || CFGetTypeID((CFTypeRef)payload) != CFDictionaryGetTypeID() ||
	    CFGetTypeID((CFTypeRef)name) != CFStringGetTypeID() || !CFEqual((CFTypeRef)name, CFSTR("StillImageSceneChanged")) ||
	    (had = CFDictionaryGetValue((CFDictionaryRef)payload, CFSTR("DigitalFlashScene"))) == NULL) {
		original(self, selector, name, payload);
		return;
	}
	CFDictionaryRef scene = moon_scene();
	CFMutableDictionaryRef ours = CFDictionaryCreateMutableCopy(NULL, 0, (CFDictionaryRef)payload);

	CFDictionarySetValue(ours, CFSTR("DigitalFlashScene"), scene);
	original(self, selector, name, (id)ours);
	CFRelease(ours);
	CFRelease(scene);
}

/* how long the picture that is due will take, in ms: asked for once a photograph, as it begins */
id
moon_ranges(id self, SEL selector)
{
	const id own = ((id (*)(id, SEL))moon_original_ranges)(self, selector);
	const int asked = hakios_camera_night() != 0 ? hakios_camera_night_asked() : 0;
	CFStringRef keys[2] = { CFSTR("Min"), CFSTR("Max") }, name = CFSTR("WYSIWYG");

	if (asked == 0) {
		return own;
	}
	pthread_mutex_lock(&moon.lock);
	const int ms = (int)((asked == 2 ? moon.most : moon.least) * 1000 + 0.5);
	pthread_mutex_unlock(&moon.lock);

	CFNumberRef n = CFNumberCreate(NULL, kCFNumberIntType, &ms);
	const void *both[2] = { n, n };
	CFDictionaryRef range = CFDictionaryCreate(NULL, (const void **)keys, both, 2, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
	CFDictionaryRef ranges = CFDictionaryCreate(NULL, (const void **)&name, (const void **)&range, 1, &kCFTypeDictionaryKeyCallBacks,
	    &kCFTypeDictionaryValueCallBacks);

	CFRelease(n);
	CFRelease(range);
	return objc_autorelease((id)ranges);
}

/* the viewfinder stays as it is: thirty frames a second, whatever the moon says */
void
moon_stream(id self, SEL selector, int night)
{
	if (hakios_camera_night() == 0) {
		((void (*)(id, SEL, int))moon_original_stream)(self, selector, night);
	}
}
