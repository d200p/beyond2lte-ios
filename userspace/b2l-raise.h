// SPDX-License-Identifier: BSD-2-Clause
/*
 * Round 177: raise to wake (Settings > Display & Brightness), with the gesture the phone's own sensor hub knows.
 *
 * iOS leaves the gesture to Apple's motion coprocessor: CoreMotion's CMWakeGestureManager opens it, SpringBoard starts and stops
 * the manager as the switch says and is told of every raise. There is no such coprocessor here, so the manager says "not on
 * this platform", and Settings has no row. Here, in SpringBoard and in Settings alone, it says what the kernel says
 * (kern.b2l_raise_can: is there a hub that tells it?), and in SpringBoard the one manager there is is ours: started, it tells
 * the kernel (kern.b2l_raise, bsd/dev/b2l_home_screen.c, where nobody else is heard) and one thread of it sleeps there until the
 * phone is raised with its display off. SpringBoard then gets CoreMotion's own event, "raised", and everything that follows is
 * iOS's: not during a call at the ear, not in lost mode, dark again by itself after a few seconds.
 *
 * On an iPhone the switch is on until it is turned off. Here it is off until it is turned on: it is written so, once, if it was
 * never touched.
 *
 * b2l_raise=0 in the boot arguments: the kernel says there is no such thing, and nothing is touched here.
 */
#ifndef B2L_RAISE_H
#define B2L_RAISE_H
#include <errno.h>

#define RAISE_NAME      "kern.b2l_raise"
#define RAISE_CAN       "kern.b2l_raise_can"
#define RAISE_APP       CFSTR("com.apple.springboard")
#define RAISE_KEY       CFSTR("SBSupportLiftToWake")
#define RAISE_LINES     3u

typedef id (*raise_event_fn)(id self, SEL cmd, long long state, long long type, int orientation, double timestamp);
typedef void (*raise_told_fn)(id self, SEL cmd, id manager, id event);

static id raise_manager;                        /* ours, in the place of CoreMotion's */
static id raise_delegate;                       /* SpringBoard's, not kept: as CoreMotion's own does not */
static bool raise_on;                           /* (these three: the main thread's) */
static bool raise_thread;

static int
raise_can(void)
{
	int can = 0;
	size_t size = sizeof(can);

	return sysctlbyname(RAISE_CAN, &can, &size, NULL, 0) == 0 && size == sizeof(can) && can == 1;
}

/* +isWakeGestureAvailable */
static bool
raise_available(id self, SEL cmd)
{
	(void)self;
	(void)cmd;
	return raise_can();
}

static bool
raise_want(int on)
{
	return sysctlbyname(RAISE_NAME, NULL, NULL, &on, sizeof(on)) == 0;
}

/* On the main thread: CoreMotion's event for SpringBoard. State 1 is "raised", type 2 what a phone in the hand gives. */
static void
raise_tell(void *unused)
{
	static unsigned said;
	const Class c = objc_lookUpClass("CMWakeGestureEvent");
	const SEL init = sel_registerName("initWithState:type:orientation:timestamp:");
	const SEL tell = sel_registerName("wakeGestureManager:didUpdateWakeGestureEvent:");

	(void)unused;
	if (!raise_on || raise_delegate == NULL || c == Nil || class_getInstanceMethod(c, init) == NULL ||
	    class_getInstanceMethod(object_getClass(raise_delegate), tell) == NULL) {
		return;
	}
	const id room = class_createInstance(c, 0);
	const id event = room == NULL ? NULL :
	    TAPS_ASK(raise_event_fn, room, "initWithState:type:orientation:timestamp:")(room, init, 1, 2, 0, (double)now_ns() / 1e9);
	if (event == NULL) {
		return;
	}
	if (said < RAISE_LINES) {
		said++;
		console_line("B2L SB RAISE: the phone was raised: SpringBoard is told\n");
	}
	TAPS_ASK(raise_told_fn, raise_delegate, "wakeGestureManager:didUpdateWakeGestureEvent:")(raise_delegate, tell, raise_manager, event);
	CFRelease((CFTypeRef)event);
}

static void *
raise_main(void *unused)
{
	(void)unused;
	pthread_setname_np("b2l raise");
	for (;;) {
		unsigned number = 0;
		size_t size = sizeof(number);

		if (sysctlbyname(RAISE_NAME, &number, &size, NULL, 0) != 0) {
			if (errno == EINTR) {
				continue;
			}
			os_log(log_handle, "raise to wake: the kernel does not say: %{public}d", errno);
			return NULL;
		}
		dispatch_async_f(dispatch_get_main_queue(), NULL, raise_tell);
	}
}

/* ---- the manager ---- */

static void
raise_set_delegate(id self, SEL cmd, id delegate)
{
	(void)self;
	(void)cmd;
	raise_delegate = delegate;
}

static id
raise_get_delegate(id self, SEL cmd)
{
	(void)self;
	(void)cmd;
	return raise_delegate;
}

static void
raise_start(id self, SEL cmd)
{
	pthread_t thread;

	(void)self;
	(void)cmd;
	if (raise_on) {
		return;
	}
	if (!raise_want(1)) {
		console_line("B2L SB RAISE: the kernel does not hear SpringBoard: the phone is not woken when it is raised\n");
		return;
	}
	raise_on = true;
	if (!raise_thread && pthread_create(&thread, NULL, raise_main, NULL) == 0) {
		raise_thread = true;
		pthread_detach(thread);
	}
}

static void
raise_stop(id self, SEL cmd)
{
	(void)self;
	(void)cmd;
	if (raise_on) {
		raise_on = false;
		raise_want(0);
	}
}

/* what else it can be asked for is the coprocessor's */
static void
raise_nothing(id self, SEL cmd)
{
	(void)self;
	(void)cmd;
}

static void
raise_nothing_of(id self, SEL cmd, long long what)
{
	(void)self;
	(void)cmd;
	(void)what;
}

/* the knock on the table that wakes a phone standing in its charger: that one the hub does not know */
static bool
raise_no_night(id self, SEL cmd, bool on, long long kind)
{
	(void)self;
	(void)cmd;
	(void)on;
	(void)kind;
	return false;
}

/* +sharedManager */
static id
raise_shared(id self, SEL cmd)
{
	(void)self;
	(void)cmd;
	return raise_manager;
}

static id
raise_make_manager(Class apple)
{
	const Class c = objc_allocateClassPair(apple, "B2LWakeGestureManager", 0);

	if (c == Nil) {
		return NULL;
	}
	class_addMethod(c, sel_registerName("setDelegate:"), (IMP)raise_set_delegate, "v24@0:8@16");
	class_addMethod(c, sel_registerName("delegate"), (IMP)raise_get_delegate, "@16@0:8");
	class_addMethod(c, sel_registerName("startWakeGestureUpdates"), (IMP)raise_start, "v16@0:8");
	class_addMethod(c, sel_registerName("stopWakeGestureUpdates"), (IMP)raise_stop, "v16@0:8");
	class_addMethod(c, sel_registerName("startWakeGestureService"), (IMP)raise_nothing, "v16@0:8");
	class_addMethod(c, sel_registerName("stopWakeGestureService"), (IMP)raise_nothing, "v16@0:8");
	class_addMethod(c, sel_registerName("reenableDetectedStateRecognition"), (IMP)raise_nothing, "v16@0:8");
	class_addMethod(c, sel_registerName("forceDetected"), (IMP)raise_nothing, "v16@0:8");
	class_addMethod(c, sel_registerName("setBacklightState:"), (IMP)raise_nothing_of, "v24@0:8q16");
	class_addMethod(c, sel_registerName("setNightStandWakeEnabled:withConfiguration:"), (IMP)raise_no_night, "B28@0:8B16q20");
	objc_registerClassPair(c);
	return class_createInstance(c, 0);      /* (not CoreMotion's init: it looks for the coprocessor) */
}

/* The switch nobody has touched is off. On the main queue: this library starts before Foundation does, and a preference that is
 * written then needs a string of Foundation's, which calls itself for ever (boot 194). */
static void
raise_off_at_first(void *unused)
{
	const CFPropertyListRef is = CFPreferencesCopyValue(RAISE_KEY, RAISE_APP, kCFPreferencesCurrentUser, kCFPreferencesAnyHost);

	(void)unused;
	if (is != NULL) {
		CFRelease(is);
		return;
	}
	CFPreferencesSetValue(RAISE_KEY, kCFBooleanFalse, RAISE_APP, kCFPreferencesCurrentUser, kCFPreferencesAnyHost);
	(void)CFPreferencesSynchronize(RAISE_APP, kCFPreferencesCurrentUser, kCFPreferencesAnyHost);
}

static Method
raise_method(Class c, const char *name, const char *types)
{
	Method m = c != Nil ? class_getClassMethod(c, sel_registerName(name)) : NULL;
	const char *has = m != NULL ? method_getTypeEncoding(m) : NULL;

	return has != NULL && strcmp(has, types) == 0 ? m : NULL;
}

/* Settings, once it runs: it loads CoreMotion only with the page that asks for the gesture (round 178: the class was not there yet) */
static void
raise_settings(void *unused)
{
	(void)unused;
	if (dlopen("/System/Library/Frameworks/CoreMotion.framework/CoreMotion", RTLD_NOW) == NULL) {
		return;
	}
	const Method can = raise_method(objc_lookUpClass("CMWakeGestureManager"), "isWakeGestureAvailable", "B16@0:8");

	if (can != NULL) {
		method_setImplementation(can, (IMP)raise_available);
	}
}

static void
raise_install(void)
{
	const bool board = strcmp(getprogname(), "SpringBoard") == 0;

	if ((!board && strcmp(getprogname(), "Preferences") != 0) || !raise_can()) {
		return;
	}
	if (!board) {
		dispatch_async_f(dispatch_get_main_queue(), NULL, raise_settings);
		return;
	}
	const Class apple = objc_lookUpClass("CMWakeGestureManager");
	const Method can = raise_method(apple, "isWakeGestureAvailable", "B16@0:8");
	const Method shared = raise_method(apple, "sharedManager", "@16@0:8");

	(void)raise_want(0);            /* (a SpringBoard before this one may have left it on) */
	raise_manager = can != NULL && shared != NULL ? raise_make_manager(apple) : NULL;
	if (raise_manager == NULL) {
		console_line("B2L SB RAISE: CoreMotion's manager is not as known: no raise to wake\n");
		return;
	}
	dispatch_async_f(dispatch_get_main_queue(), NULL, raise_off_at_first);
	method_setImplementation(shared, (IMP)raise_shared);
	method_setImplementation(can, (IMP)raise_available);
}
#endif
