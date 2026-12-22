/*
 * SPDX-License-Identifier: MIT-0
 *
 * S10 port, round 136: the phone's orientation for iOS, in backboardd (part of the library that goes there, b2l-gpu.c;
 * scripts/build-gpu-library.py). After Scion-Project/scion-kernel (main at b5d1759), tools/ios27/sensors/orientation.c,
 * MIT-0, whose finding this is: iOS asks Apple's motion coprocessor for the orientation, on a phone that has none, so
 * backboardd, which passes on what CoreMotion's CMDeviceOrientationManager says, never hears of a turn. Four of that
 * class's methods are replaced here and answer from the sensor hub.
 *
 * Theirs works the orientation out from the accelerometer's samples; here the kernel does (bsd/dev/b2l_shub.c) and
 * /dev/hakios-orientation gives a number, UIDeviceOrientation's, each time it changes: this thread sleeps until the
 * phone is turned. Without the device (no hub, b2l_shub=0) nothing is replaced and iOS stays upright, as before.
 */
#include <Block.h>
#include <CoreFoundation/CoreFoundation.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <objc/message.h>
#include <objc/runtime.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define DEVICE          "/dev/hakios-orientation"
#define COREMOTION      "/System/Library/Frameworks/CoreMotion.framework/CoreMotion"

/* The kernel refuses a buffer shorter than MAXPATHLEN (ENOMEM), and the answer is then no path at all: round 136 gave it
 * 256 bytes, and in build 129 nothing below ever started. */
#define PATH_ROOM       4096
extern int proc_pidpath(int pid, void *buffer, uint32_t size);
/* b2l-gpu.c: a line to the kernel's log, false while the library's connection to the kernel is not open yet */
bool b2l_gpu_log(const char *line) __attribute__((visibility("hidden")));

static int device = -1;
static int orientation;                         /* 0 unknown, 1 to 6; with the rest under the lock */
static id turn_queue;                           /* the manager's handler and the queue it wants it run on */
static void (^turn_handler)(id, id);
static pthread_mutex_t turn_lock = PTHREAD_MUTEX_INITIALIZER;

static id
make_orientation(int value)
{
	Class cls = objc_getClass("CMDeviceOrientation");
	id object = cls ? ((id (*)(id, SEL))objc_msgSend)((id)cls, sel_registerName("alloc")) : nil;

	if (object == nil) {
		return nil;
	}
	return ((id (*)(id, SEL, int, double))objc_msgSend)(object, sel_registerName("initWithOrientation:andTimestamp:"), value,
	    CFAbsoluteTimeGetCurrent());
}

/* the orientation to backboardd, on the queue it gave */
static void
tell(int value)
{
	id queue;
	void (^handler)(id, id);

	pthread_mutex_lock(&turn_lock);
	orientation = value;
	queue = turn_queue ? ((id (*)(id, SEL))objc_msgSend)(turn_queue, sel_registerName("retain")) : nil;
	handler = turn_handler ? Block_copy(turn_handler) : NULL;
	pthread_mutex_unlock(&turn_lock);
	if (handler != NULL && queue != nil) {
		((void (*)(id, SEL, void (^)(void)))objc_msgSend)(queue, sel_registerName("addOperationWithBlock:"), ^{
			id o = make_orientation(value);

			if (o != nil) {
				handler(o, nil);
				((void (*)(id, SEL))objc_msgSend)(o, sel_registerName("release"));
			}
		});
	}
	if (handler != NULL) {
		Block_release(handler);                 /* the operation holds its own */
	}
	if (queue != nil) {
		((void (*)(id, SEL))objc_msgSend)(queue, sel_registerName("release"));
	}
}

static void
drop_locked(void)
{
	if (turn_handler != NULL) {
		Block_release(turn_handler);
		turn_handler = NULL;
	}
	if (turn_queue != nil) {
		((void (*)(id, SEL))objc_msgSend)(turn_queue, sel_registerName("release"));
		turn_queue = nil;
	}
}

static void
my_start(id self, SEL selector, id queue, void (^handler)(id, id))
{
	int now;

	(void)self;
	(void)selector;
	pthread_mutex_lock(&turn_lock);
	drop_locked();
	turn_handler = handler ? Block_copy(handler) : NULL;
	turn_queue = queue ? ((id (*)(id, SEL))objc_msgSend)(queue, sel_registerName("retain")) : nil;
	now = orientation;
	pthread_mutex_unlock(&turn_lock);
	if (now != 0) {
		tell(now);
	}
}

static void
my_stop(id self, SEL selector)
{
	(void)self;
	(void)selector;
	pthread_mutex_lock(&turn_lock);
	drop_locked();
	pthread_mutex_unlock(&turn_lock);
}

static id
my_blocking(id self, SEL selector)
{
	int now;
	id o;

	(void)self;
	(void)selector;
	pthread_mutex_lock(&turn_lock);
	now = orientation;
	pthread_mutex_unlock(&turn_lock);
	o = make_orientation(now);
	return o ? ((id (*)(id, SEL))objc_msgSend)(o, sel_registerName("autorelease")) : nil;
}

static BOOL
my_available(id self, SEL selector)
{
	(void)self;
	(void)selector;
	return YES;
}

/* the four methods, all or none: half a manager would be worse than Apple's silent one */
static bool
take_over(void)
{
	static const struct { const char *name; IMP imp; } methods[] = {
		{ "startDeviceOrientationUpdatesToQueue:withHandler:", (IMP)my_start },
		{ "stopDeviceOrientationUpdates", (IMP)my_stop },
		{ "deviceOrientationBlocking", (IMP)my_blocking },
		{ "isDeviceOrientationAvailable", (IMP)my_available },
	};
	Method found[sizeof(methods) / sizeof(methods[0])];
	Class cls = objc_getClass("CMDeviceOrientationManager");
	Class value = objc_getClass("CMDeviceOrientation");

	if (cls == NULL && dlopen(COREMOTION, RTLD_NOW) != NULL) {
		cls = objc_getClass("CMDeviceOrientationManager");
		value = objc_getClass("CMDeviceOrientation");
	}
	if (cls == NULL || value == NULL ||
	    class_getInstanceMethod(value, sel_registerName("initWithOrientation:andTimestamp:")) == NULL) {
		return false;
	}
	for (unsigned i = 0; i < sizeof(methods) / sizeof(methods[0]); i++) {
		found[i] = class_getInstanceMethod(cls, sel_registerName(methods[i].name));
		if (found[i] == NULL) {
			return false;
		}
	}
	for (unsigned i = 0; i < sizeof(methods) / sizeof(methods[0]); i++) {
		method_setImplementation(found[i], methods[i].imp);
	}
	return true;
}

/* The constructor runs before b2l-gpu.c has its connection: the first line waits for it, a minute at most. */
static void
say_first(const char *line)
{
	for (int i = 0; i < 60 && !b2l_gpu_log(line); i++) {
		sleep(1);
	}
}

static void *
turn_thread(void *arg)
{
	unsigned said = 0;
	int32_t now;

	pthread_setname_np("b2l orientation");
	if (arg != NULL) {
		say_first(arg);
		return NULL;
	}
	say_first("orientation: CoreMotion's manager answers from the sensor hub");
	while (read(device, &now, sizeof(now)) == (ssize_t)sizeof(now)) {
		if (now < 1 || now > 6) {
			continue;
		}
		if (said++ < 20) {
			char line[64];

			snprintf(line, sizeof(line), "orientation: %d", (int)now);
			(void)b2l_gpu_log(line);
		}
		tell((int)now);
	}
	say_first("orientation: the device's read ended, no more turns");
	return NULL;
}

/* A constructor of its own. Only in the real backboardd: b2l-gpu.c starts others with work of its own, marked by an
 * environment variable, which exit in its constructor or never ask for an orientation. Whatever stops it is said. */
__attribute__((constructor))
static void
orientation_start(void)
{
	static char path[PATH_ROOM], refused[160];
	pthread_t thread;
	int error;

	if (getenv("B2L_MTL_TEST") != NULL || getenv("B2L_MTL_SWEEP") != NULL) {
		return;
	}
	if (proc_pidpath(getpid(), path, sizeof(path)) <= 0) {
		snprintf(refused, sizeof(refused), "orientation: not started, this program's path is not known (errno %d)", errno);
	} else if (strcmp(path, "/usr/libexec/backboardd") != 0) {
		snprintf(refused, sizeof(refused), "orientation: not started, this is %.80s", path);
	} else if ((device = open(DEVICE, O_RDONLY | O_CLOEXEC)) < 0) {
		snprintf(refused, sizeof(refused), "orientation: not started, " DEVICE " does not open (errno %d)", errno);
	} else if (!take_over()) {
		snprintf(refused, sizeof(refused), "orientation: CoreMotion's manager is not as expected: left as it is");
		close(device);
		device = -1;
	}
	error = pthread_create(&thread, NULL, turn_thread, refused[0] != '\0' ? refused : NULL);
	if (error == 0) {
		pthread_detach(thread);
	}
}
