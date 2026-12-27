// SPDX-License-Identifier: BSD-2-Clause
/*
 * Round 167: two taps on an empty place of the Home Screen or of the lock screen turn the display off, as on the phone's own
 * system. (Two taps on the dark glass turn it on: the kernel, xnu-overlay/iokit/Kernel/arm/b2l_touch_tap.h.)
 *
 * iOS has nothing of the kind to be switched on. A recognizer of UIKit's is put on the view of the Home Screen's controller and
 * on the cover sheet's; it takes no touch away from anybody (nothing is cancelled, nothing held back, others may recognize at
 * the same time). Not for a touch that lands on something: an icon, a widget, a notification, a button, the search, an open
 * folder; and not while the icons are being arranged. What it does is the side button: SpringBoard asks the kernel to press it
 * (kern.b2l_side_key, bsd/dev/b2l_home_screen.c, where nobody else is heard), so that everything that follows is iOS's own.
 *
 * b2l_tap_sleep=0 in the boot arguments leaves it out.
 */
#ifndef B2L_TWO_TAPS_H
#define B2L_TWO_TAPS_H

/* a method of an object, of type t */
#define TAPS_ASK(t, object, name) ((t)class_getMethodImplementation(object_getClass(object), sel_registerName(name)))

typedef void (*taps_void_fn)(id self, SEL cmd);
typedef id (*taps_id_fn)(id self, SEL cmd);
typedef bool (*taps_bool_fn)(id self, SEL cmd);
typedef void (*taps_set_fn)(id self, SEL cmd, bool yes);

static struct taps_place {
	const char *controller, *method;        /* after which its view is there */
	taps_void_fn original;
	id on;                                  /* the view that has a recognizer: never looked into, only compared */
} taps_places[] = {
	{ "SBHomeScreenViewController", "viewDidLayoutSubviews", NULL, NULL },
	{ "CSCoverSheetViewController", "viewDidLayoutSubviews", NULL, NULL },
};
#define TAPS_PLACES (sizeof(taps_places) / sizeof(taps_places[0]))
static id taps_target;

/* What is on the wallpaper, by what is in the name of a class around the touch: only as long as it is no larger than half of
 * what the recognizer is on. The pages, the lists of icons and of notifications, and whatever holds them, have such names too
 * and are as large as the display (round 169: by their names alone every place was taken, boot 179). */
struct taps_rect { double x, y, width, height; };
typedef struct taps_rect (*taps_rect_fn)(id self, SEL cmd);

static bool
taps_named(const char *class_name, const char *const *names, unsigned n)
{
	for (unsigned i = 0; i < n; i++) {
		if (strstr(class_name, names[i]) != NULL) {
			return true;
		}
	}
	return false;
}

static bool
taps_on_something(const char *class_name, double height, double whole)
{
	static const char *const things[] = { "Icon", "Widget", "Platter", "Notification", "Button", "Media", "Activity", "Complication",
	    "Floaty", "Quick", "Control", "Player" };
	static const char *const rooms[] = { "Search", "Spotlight", "Library", "Passcode", "Today" };        /* of any size */

	return taps_named(class_name, rooms, sizeof(rooms) / sizeof(rooms[0])) ||
	    (height * 2 < whole && taps_named(class_name, things, sizeof(things) / sizeof(things[0])));
}

/* The first few that were in the way are said, so that a wrong one is found. */
static unsigned taps_said;

static bool
taps_in_the_way(const char *class_name)
{
	char line[160];

	if (taps_said < 6) {
		taps_said++;
		snprintf(line, sizeof(line), "B2L SB TAPS: a finger on %.80s: not an empty place\n", class_name);
		console_line(line);
	}
	return false;
}

/* gestureRecognizer:shouldReceiveTouch: */
static bool
taps_receive(id self, SEL cmd, id recognizer, id touch)
{
	const SEL bounds = sel_registerName("bounds"), editing = sel_registerName("isEditing");
	const id last = TAPS_ASK(taps_id_fn, recognizer, "view")(recognizer, sel_registerName("view"));
	id view = TAPS_ASK(taps_id_fn, touch, "view")(touch, sel_registerName("view"));
	const Class control = objc_lookUpClass("UIControl");
	const double whole = last != NULL ? TAPS_ASK(taps_rect_fn, last, "bounds")(last, bounds).height : 0;

	(void)self;
	(void)cmd;
	for (unsigned depth = 0; view != NULL && depth < 64; depth++) {
		const Class c = object_getClass(view);

		if (view == last) {
			return true;
		}
		for (Class up = c; control != Nil && up != Nil; up = class_getSuperclass(up)) {
			if (up == control) {
				return taps_in_the_way(class_getName(c));
			}
		}
		if (taps_on_something(class_getName(c), TAPS_ASK(taps_rect_fn, view, "bounds")(view, bounds).height, whole) ||
		    (class_getInstanceMethod(c, editing) != NULL && TAPS_ASK(taps_bool_fn, view, "isEditing")(view, editing))) {
			return taps_in_the_way(class_getName(c));
		}
		view = TAPS_ASK(taps_id_fn, view, "superview")(view, sel_registerName("superview"));
	}
	return false;                           /* not from below its own view: from nowhere known */
}

/* gestureRecognizer:shouldRecognizeSimultaneouslyWithGestureRecognizer: */
static bool
taps_together(id self, SEL cmd, id recognizer, id other)
{
	(void)self;
	(void)cmd;
	(void)recognizer;
	(void)other;
	return true;
}

static void
taps_done(id self, SEL cmd, id recognizer)
{
	int key = 1;

	(void)self;
	(void)cmd;
	(void)recognizer;
	if (sysctlbyname("kern.b2l_side_key", NULL, NULL, &key, sizeof(key)) != 0) {
		console_line("B2L SB TAPS: the kernel does not press the side button for SpringBoard\n");
	}
}

static void
taps_put_on(id view)
{
	const Class c = objc_lookUpClass("UITapGestureRecognizer");
	id tap = c != Nil ? TAPS_ASK(taps_id_fn, (id)c, "alloc")((id)c, sel_registerName("alloc")) : NULL;

	if (tap != NULL) {
		tap = TAPS_ASK(id (*)(id, SEL, id, SEL), tap, "initWithTarget:action:")(tap, sel_registerName("initWithTarget:action:"),
		    taps_target, sel_registerName("b2lTwoTaps:"));
	}
	if (tap == NULL) {
		return;
	}
	TAPS_ASK(void (*)(id, SEL, unsigned long), tap, "setNumberOfTapsRequired:")(tap, sel_registerName("setNumberOfTapsRequired:"), 2);
	TAPS_ASK(taps_set_fn, tap, "setCancelsTouchesInView:")(tap, sel_registerName("setCancelsTouchesInView:"), false);
	TAPS_ASK(taps_set_fn, tap, "setDelaysTouchesBegan:")(tap, sel_registerName("setDelaysTouchesBegan:"), false);
	TAPS_ASK(taps_set_fn, tap, "setDelaysTouchesEnded:")(tap, sel_registerName("setDelaysTouchesEnded:"), false);
	TAPS_ASK(void (*)(id, SEL, id), tap, "setDelegate:")(tap, sel_registerName("setDelegate:"), taps_target);
	TAPS_ASK(void (*)(id, SEL, id), view, "addGestureRecognizer:")(view, sel_registerName("addGestureRecognizer:"), tap);
	TAPS_ASK(taps_void_fn, tap, "release")(tap, sel_registerName("release"));       /* the view keeps it */
}

static void
taps_laid_out(id self, SEL cmd)
{
	struct taps_place *place = NULL;

	for (Class c = object_getClass(self); c != Nil && place == NULL; c = class_getSuperclass(c)) {
		for (unsigned i = 0; i < TAPS_PLACES; i++) {
			if (taps_places[i].original != NULL && strcmp(class_getName(c), taps_places[i].controller) == 0) {
				place = &taps_places[i];
			}
		}
	}
	if (place == NULL) {
		return;                         /* (it is only put into these two) */
	}
	place->original(self, cmd);
	const id view = TAPS_ASK(taps_id_fn, self, "view")(self, sel_registerName("view"));
	if (view != NULL && view != place->on) {
		place->on = view;
		taps_put_on(view);
	}
}

static void
taps_install(const char *args)
{
	unsigned known = 0;

	if (strcmp(getprogname(), "SpringBoard") != 0 || boot_number(args, "b2l_tap_sleep", 1) != 1) {
		return;
	}
	const Class base = objc_lookUpClass("NSObject");
	Class c = base != Nil ? objc_allocateClassPair(base, "B2LTwoTaps", 0) : Nil;
	if (c == Nil) {
		return;
	}
	class_addMethod(c, sel_registerName("gestureRecognizer:shouldReceiveTouch:"), (IMP)taps_receive, "B32@0:8@16@24");
	class_addMethod(c, sel_registerName("gestureRecognizer:shouldRecognizeSimultaneouslyWithGestureRecognizer:"), (IMP)taps_together,
	    "B32@0:8@16@24");
	class_addMethod(c, sel_registerName("b2lTwoTaps:"), (IMP)taps_done, "v24@0:8@16");
	objc_registerClassPair(c);
	taps_target = class_createInstance(c, 0);
	for (unsigned i = 0; taps_target != NULL && i < TAPS_PLACES; i++) {
		const Class at = objc_lookUpClass(taps_places[i].controller);
		const SEL sel = sel_registerName(taps_places[i].method);
		const Method m = at != Nil ? class_getInstanceMethod(at, sel) : NULL;
		const char *types = m != NULL ? method_getTypeEncoding(m) : NULL;

		if (types == NULL || strcmp(types, "v16@0:8") != 0) {
			continue;
		}
		taps_places[i].original = (taps_void_fn)method_getImplementation(m);
		/* its own, or one that it has from UIViewController and that is everybody's: then a new one in it alone */
		if (!class_addMethod(at, sel, (IMP)taps_laid_out, types)) {
			method_setImplementation(m, (IMP)taps_laid_out);
		}
		known++;
	}
	console_line(known == TAPS_PLACES ? "B2L SB TAPS: two taps on an empty place turn the display off: Home Screen and lock screen\n" :
	    known != 0 ? "B2L SB TAPS: two taps turn the display off on one of the two, the other is not as known\n" :
	    "B2L SB TAPS: neither the Home Screen nor the lock screen is as known: two taps do nothing\n");
}
#endif
