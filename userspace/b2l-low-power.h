// SPDX-License-Identifier: BSD-2-Clause
/*
 * Round 171: Low Power Mode also slows the chip, as on the phone iOS believes it is on.
 *
 * There a service hears "com.apple.system.lowpowermode" and gives the processors' governor a small budget; here nobody was
 * asked, and the mode only did what iOS does by itself (the display darker and off sooner, less in the background). The same
 * word is heard in SpringBoard, which asks NSProcessInfo what it is now and tells the kernel (kern.b2l_low_power,
 * bsd/dev/b2l_home_screen.c, where nobody else is heard): the two larger kinds of cores and the GPU then stop at lower clocks
 * (iokit/Kernel/arm/B2LMali.cpp). Told again a second after each change, and some time after the start: a value that was not
 * there yet is not missed.
 */
#ifndef B2L_LOW_POWER_H
#define B2L_LOW_POWER_H

#define LPM_WORD        "com.apple.system.lowpowermode"
#define LPM_NAME        "kern.b2l_low_power"

static int lpm_told;                            /* what the kernel knows: off, at its start */

/* On the main thread. */
static void
lpm_tell(void *unused)
{
	const Class info = objc_lookUpClass("NSProcessInfo");
	const SEL process = sel_registerName("processInfo"), saving = sel_registerName("isLowPowerModeEnabled");
	const id self = info != Nil ? TAPS_ASK(taps_id_fn, (id)info, "processInfo")((id)info, process) : NULL;

	(void)unused;
	if (self == NULL || class_getInstanceMethod(object_getClass(self), saving) == NULL) {
		return;
	}
	int on = TAPS_ASK(taps_bool_fn, self, "isLowPowerModeEnabled")(self, saving);
	if (on != lpm_told && sysctlbyname(LPM_NAME, NULL, NULL, &on, sizeof(on)) == 0) {
		lpm_told = on;
	}
}

static void
lpm_changed(CFNotificationCenterRef center, void *observer, CFStringRef name, const void *object, CFDictionaryRef more)
{
	(void)center;
	(void)observer;
	(void)name;
	(void)object;
	(void)more;
	dispatch_async_f(dispatch_get_main_queue(), NULL, lpm_tell);
	dispatch_after_f(dispatch_time(DISPATCH_TIME_NOW, (int64_t)NSEC_PER_SEC), dispatch_get_main_queue(), NULL, lpm_tell);
}

static void
lpm_install(void)
{
	if (strcmp(getprogname(), "SpringBoard") != 0) {
		return;
	}
	CFNotificationCenterAddObserver(CFNotificationCenterGetDarwinNotifyCenter(), &lpm_told, lpm_changed, CFSTR(LPM_WORD), NULL,
	    CFNotificationSuspensionBehaviorDeliverImmediately);
	dispatch_after_f(dispatch_time(DISPATCH_TIME_NOW, 20 * (int64_t)NSEC_PER_SEC), dispatch_get_main_queue(), NULL, lpm_tell);
}
#endif
