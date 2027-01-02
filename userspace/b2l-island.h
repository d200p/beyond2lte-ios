// SPDX-License-Identifier: BSD-2-Clause
/*
 * Round 177: the Dynamic Island around the camera this phone has: a hole at the right end of the status bar, not a slot in its middle.
 *
 * The device tree says there is an island (/product's island-notch-location, uefi/XnuLoader/DeviceTree.c) and everything else is
 * iOS's own: what is shown, when, the springs, the touches. Seven of its answers are changed, in SpringBoard alone:
 *
 * - how wide the part without glass is (SBUISystemApertureLayoutMetrics sensorRegionSize): 126 points there, a hole here;
 * - where the black shapes go (SBSystemApertureViewController, as it takes the next layout): a small one ends at the right around the
 *   hole and grows to the left, a second one stands at its left and not at its right; one that opens lies below the hole, where iOS
 *   had it from the top edge. iOS's own reckoning is not touched, only what the views are given, so it never sees the difference;
 * - what stands at the right end of a small one (SAUIElementView) moves out of the hole's way;
 * - the black patch over an iPhone's slot (_SBSystemApertureMagiciansCurtainView), there for as long as something is shown, stays out:
 *   here that place is display, and the Wi-Fi and battery icons stood under it (round 182, the user's picture on a white page);
 * - over an app the status bar leaves room for an iPad's window handle (SBNubView: 76 x 54 points in the middle, on an iPhone too, where
 *   the slot hides that it does): none is left. Put together with the island it made a small one look like one that opens, and the icons
 *   stood 33 points to the left in every app, island or not, and half under a small one (round 182, measured on the phone's pictures);
 * - one that shows nothing takes no touch (SBSystemApertureContainerView pointInside:withEvent:). iOS's does, and stretches under the finger; in
 *   the middle of the edge nobody notices, but the pull for Control Centre begins where ours is (round 183, seen by the user). A small one that
 *   shows something takes none at its end around the hole: nothing of it stands there, and the same pull begins there;
 * - the status bar (STUIStatusBar setAvoidanceFrame:...) is laid out as for an island at rest, and Wi-Fi and battery slide to the left
 *   for as long as a small one is there, with the island's own spring. For that their region is one that may be moved
 *   (STUIStatusBarRegion setOffsetable:, what iOS does on an iPad), from its birth.
 *
 * Where the hole is comes from the kernel (kern.b2l_island, bsd/dev/b2l_home_screen.c; "island" on the USB console sets it), in tenths
 * of a point of 393 x 852. b2l_island=0 in the boot arguments leaves all of this out. docs/island.md.
 */
#ifndef B2L_ISLAND_H
#define B2L_ISLAND_H

struct island_set {
	int32_t on;
	int32_t x, y, across;           /* the hole: its middle, its width */
	int32_t sensor;                 /* what iOS is told of its width */
	int32_t clear;                  /* the content at the right end: so much to the left */
	int32_t dot;                    /* the middle of the dot of microphone and camera */
};
struct island_box { double x, y, width, height; };      /* its middle, its size */
struct island_point { double x, y; };
struct island_size { double width, height; };
struct island_iphone { double top; struct island_size sensor; };        /* where iOS has it: from the top edge, and how large */

#define ISLAND_OPENS 8.0                /* so much higher than the hole's part it begins to open, */
#define ISLAND_OPEN 40.0                /* and so much later it is open */
#define ISLAND_BELOW 6.0                /* an open one, below the hole */
#define ISLAND_BESIDE 8.0               /* the icons, beside a small one */
#define ISLAND_CLOCK 72.0               /* the clock ends there: icons that would come closer are left out */

/* 0 a small one, 1 an open one */
static double
island_open(double height, const struct island_iphone *i)
{
	const double t = (height - i->sensor.height - ISLAND_OPENS) / ISLAND_OPEN;

	return t < 0 ? 0 : t > 1 ? 1 : t;
}

/* where a small one ends */
static double
island_end(const struct island_set *s, const struct island_iphone *i)
{
	return s->x / 10.0 + i->sensor.height / 2;
}

/* From iOS's places to this phone's. The widest of the small ones has the hole; whatever iOS puts at its right goes to its left. */
static void
island_place(const struct island_set *s, const struct island_iphone *i, struct island_box *b, unsigned n)
{
	const double end = island_end(s, i), small = s->y / 10.0 - i->sensor.height / 2, open = s->y / 10.0 + s->across / 20.0 + ISLAND_BELOW;
	unsigned first = n;
	double was = 0, is = 0;

	for (unsigned k = 0; k < n; k++) {
		if (island_open(b[k].height, i) < 1 && (first == n || b[k].width > b[first].width)) {
			first = k;
		}
	}
	if (first < n) {
		was = b[first].x;
		is = end - b[first].width / 2;
	}
	for (unsigned k = 0; k < n; k++) {
		const double t = island_open(b[k].height, i);

		if (first < n) {
			b[k].x = (is - (b[k].x - was)) * (1 - t) + b[k].x * t;
		}
		b[k].y += small * (1 - t) + open * t - i->top;
	}
}

/* Whether a place of a shape so high is the end around the hole, where nothing of it stands. Told by where it is and not by which shape it
 * is: a small one around the hole ends at island_end() however wide it is, and a second one ends before that part begins. */
static bool
island_at_hole(const struct island_set *s, const struct island_iphone *i, double height, double x)
{
	return island_open(height, i) == 0 && x >= island_end(s, i) - s->sensor / 10.0;
}

/* How far the icons go to the left for an island as wide and as high as this, and whether there is room for them at all. */
static double
island_icons(const struct island_set *s, const struct island_iphone *i, const struct island_size *shown, double icons_from, double icons_to, bool *room)
{
	const double left = island_end(s, i) - shown->width - ISLAND_BESIDE;
	double by = 0;

	if (s->on && shown->width > s->sensor / 10.0 + 1 && left < icons_to) {
		by = (icons_to - left) * (1 - island_open(shown->height, i));
	}
	*room = icons_from - by >= ISLAND_CLOCK;
	return by;
}

static bool
island_set_is_well(const struct island_set *s)
{
	return s->x > 0 && s->x < 3930 && s->y > 0 && s->y < 1000 && s->across > 50 && s->across < 800 && s->sensor >= 200 && s->sensor <= 1300 &&
	    s->clear >= 0 && s->clear <= 1000 && s->dot > 0 && s->dot < 3930;
}

/* ---- SpringBoard ---- */

struct island_rect { double x, y, width, height; };
struct island_offset { double across, down; };
typedef void (^island_block)(void);
typedef void (^island_change)(id mutator);

typedef struct island_size (*island_size_fn)(id self, SEL cmd);
typedef void (*island_containers_fn)(id self, SEL cmd, id preferences, id controllers, id context);
typedef void (*island_provided_fn)(id self, SEL cmd, id view, id around, struct island_rect frame, bool animated);
typedef void (*island_avoid_fn)(id self, SEL cmd, struct island_rect frame, id settings, unsigned long options);
typedef id (*island_region_fn)(id self, SEL cmd, id name);
/* SBSystemApertureContainerRenderingConfiguration, as -[_SBSystemApertureGainMapView setRenderingConfiguration:] takes it: style 0 is the plain
 * black shape ("gainBorderRenderFill"), 1 no layer of its own ("none") and a black view only with the flag, 2 and 3 more of them. So nothing
 * is drawn with 1, 0, false, which is what iOS gives a view it puts away; all 0 is black (build 169: a black patch for ever). */
struct island_drawn { long style, cloning; bool flag; };
typedef void (*island_curtain_fn)(id self, SEL cmd, struct island_drawn how);
typedef struct island_rect (*island_handle_fn)(id self, SEL cmd, long role, id layout);
typedef bool (*island_touch_fn)(id self, SEL cmd, struct island_point at, id event);
typedef struct island_point (*island_point_fn)(id self, SEL cmd, struct island_point at, id view);

static island_size_fn island_sensor_original;
static island_containers_fn island_containers_original;
static island_provided_fn island_provided_original;
static island_avoid_fn island_avoid_original;
static island_region_fn island_region_original;
static island_curtain_fn island_curtain_original;
static island_handle_fn island_handle_original;
static island_touch_fn island_touch_original;
static Class island_curtain_class;              /* the patch: the method is its parent's, which the island itself is drawn by too */
static struct island_iphone island_iphone;      /* as iOS says it for the model this phone is to it */
static ptrdiff_t island_finished;               /* in SBSAPreferences: that nothing of them changes any more (island_preferences()) */

#define ISLAND_ASK(t, object, name) ((t)class_getMethodImplementation(object_getClass(object), sel_registerName(name)))
#define ISLAND_GET(type, object, name) (ISLAND_ASK(type (*)(id, SEL), object, name)(object, sel_registerName(name)))

/* The kernel's word, looked at again after a second: it may be changed over the cable. */
static const struct island_set *
island_now(void)
{
	static struct island_set now;
	static uint64_t looked;
	const uint64_t t = now_ns();

	if (looked == 0 || t - looked >= 1000000000ull) {
		struct island_set new_one = { 0 };
		size_t size = sizeof(new_one);

		looked = t;
		if (sysctlbyname("kern.b2l_island", &new_one, &size, NULL, 0) == 0 && size == sizeof(new_one) && island_set_is_well(&new_one)) {
			now = new_one;
		} else {
			now.on = 0;
		}
	}
	return &now;
}

/* The iPhone's own measures, once SpringBoard's own object for them is there. */
static bool
island_known(void)
{
	if (island_iphone.sensor.height <= 0) {
		const Class c = objc_lookUpClass("SBUISystemApertureLayoutMetrics");
		const SEL shared = sel_registerName("sharedInstanceForEmbeddedDisplay");
		const id metrics = c != Nil && class_getInstanceMethod(object_getClass((id)c), shared) != NULL ?
		    ISLAND_GET(id, (id)c, "sharedInstanceForEmbeddedDisplay") : NULL;

		if (metrics != NULL) {
			struct island_iphone i;

			i.top = ISLAND_GET(struct insets, metrics, "minimumScreenEdgeInsets").top;
			i.sensor = island_sensor_original(metrics, sel_registerName("sensorRegionSize"));
			if (i.top > 0 && i.top < 60 && i.sensor.height > 20 && i.sensor.height < 60 && i.sensor.width > 60 && i.sensor.width < 200) {
				island_iphone = i;
			}
		}
	}
	return island_iphone.sensor.height > 0;
}

static struct island_size
island_sensor(id self, SEL cmd)
{
	struct island_size size = island_sensor_original(self, cmd);
	const struct island_set *s = island_now();

	if (s->on && size.width > s->sensor / 10.0) {
		size.width = s->sensor / 10.0;
	}
	return size;
}

/* A middle that puts both edges of something so long on the display's pixels, three a point, as iOS has done with its own places by now. */
static double
island_on_pixels(double middle, double length)
{
	const double edge = (middle - length / 2) * 3;

	return (double)(long)(edge < 0 ? edge - 0.5 : edge + 0.5) / 3 + length / 2;
}

/* A description with another middle. As the caller of a "copy": to be released. */
static id
island_moved(id description, struct island_point middle)
{
	return ISLAND_ASK(id (*)(id, SEL, island_change), description, "copyWithBlock:")(description, sel_registerName("copyWithBlock:"), ^(id mutator) {
		ISLAND_ASK(void (*)(id, SEL, struct island_point), mutator, "setCenter:")(mutator, sel_registerName("setCenter:"), middle);
	});
}

#define ISLAND_SHAPES 8

static void
island_say(const struct island_box *was, const struct island_box *is, unsigned n)
{
	static unsigned said;
	static struct island_box last;
	char line[200];
	int at;

	if (said >= 24 || n == 0 || (was[0].width == last.width && was[0].height == last.height)) {
		return;
	}
	said++;
	last = was[0];
	at = snprintf(line, sizeof(line), "B2L SB ISLAND:");
	for (unsigned k = 0; k < n && k < 3 && at > 0 && at < (int)sizeof(line); k++) {
		at += snprintf(line + at, sizeof(line) - (size_t)at, " %d x %d at %d,%d -> %d,%d;", (int)was[k].width, (int)was[k].height,
		    (int)was[k].x, (int)was[k].y, (int)is[k].x, (int)is[k].y);
	}
	if (at > 0 && at < (int)sizeof(line) - 1) {
		snprintf(line + at, sizeof(line) - (size_t)at, "\n");
		console_line(line);
	}
}

/* The same preferences with the shapes in this phone's places; NULL: as they are. To be released. */
static id
island_preferences(id preferences, const struct island_set *s)
{
	const CFArrayRef shapes = (CFArrayRef)ISLAND_GET(id, preferences, "containerViewDescriptions");
	const id dot = ISLAND_GET(id, preferences, "indicatorContainerViewDescription");
	const CFIndex n = shapes != NULL ? CFArrayGetCount(shapes) : 0;
	struct island_box was[ISLAND_SHAPES], is[ISLAND_SHAPES];
	id moved_dot = NULL, plain, made = NULL;
	CFMutableArrayRef moved;

	if (n <= 0 || n > ISLAND_SHAPES) {
		return NULL;
	}
	for (CFIndex k = 0; k < n; k++) {
		const id one = (id)CFArrayGetValueAtIndex(shapes, k);
		const struct island_point middle = ISLAND_GET(struct island_point, one, "center");
		const struct island_rect bounds = ISLAND_GET(struct island_rect, one, "bounds");

		was[k] = is[k] = (struct island_box){ middle.x, middle.y, bounds.width, bounds.height };
	}
	island_place(s, &island_iphone, is, (unsigned)n);
	island_say(was, is, (unsigned)n);
	moved = CFArrayCreateMutable(NULL, n, &kCFTypeArrayCallBacks);
	if (moved == NULL) {
		return NULL;
	}
	for (CFIndex k = 0; k < n; k++) {
		const id one = island_moved((id)CFArrayGetValueAtIndex(shapes, k), (struct island_point){ island_on_pixels(is[k].x, is[k].width),
		    island_on_pixels(is[k].y, is[k].height) });

		if (one != NULL) {
			CFArrayAppendValue(moved, one);
			CFRelease((CFTypeRef)one);
		}
	}
	if (CFArrayGetCount(moved) != n) {
		CFRelease(moved);
		return NULL;
	}
	if (dot != NULL) {
		const struct island_rect bounds = ISLAND_GET(struct island_rect, dot, "bounds");

		moved_dot = island_moved(dot, (struct island_point){ island_on_pixels(s->dot / 10.0, bounds.width), island_on_pixels(s->y / 10.0, bounds.height) });
	}
	/*
	 * Round 180: what comes here is finished, and iOS ends the program that copies finished preferences with a change (boot 198:
	 * "Attempting to copy/mutate finalized preferences", SpringBoard fell at its first island). A plain copy of them is not finished:
	 * that one may be changed, and is then finished as they were, as iOS applies no others.
	 */
	plain = ISLAND_GET(id, preferences, "copy");
	if (plain != NULL) {
		made = ISLAND_ASK(id (*)(id, SEL, island_change), plain, "copyWithBlock:")(plain, sel_registerName("copyWithBlock:"), ^(id mutator) {
			ISLAND_ASK(void (*)(id, SEL, id), mutator, "setContainerViewDescriptions:")(mutator, sel_registerName("setContainerViewDescriptions:"),
			    (id)moved);
			if (moved_dot != NULL) {
				ISLAND_ASK(void (*)(id, SEL, id), mutator, "setIndicatorContainerViewDescription:")(mutator,
				    sel_registerName("setIndicatorContainerViewDescription:"), moved_dot);
			}
		});
		CFRelease((CFTypeRef)plain);
	}
	if (made != NULL) {
		*((bool *)(void *)made + island_finished) = *((const bool *)(const void *)preferences + island_finished);
	}
	CFRelease(moved);
	if (moved_dot != NULL) {
		CFRelease((CFTypeRef)moved_dot);
	}
	return made;
}

/* _handleContainerAndElementUpdatesFromPreferences:orderedElementViewControllers:context: */
static void
island_containers(id self, SEL cmd, id preferences, id controllers, id context)
{
	const struct island_set *s = island_now();
	const id moved = s->on && preferences != NULL && island_known() ? island_preferences(preferences, s) : NULL;

	island_containers_original(self, cmd, moved != NULL ? moved : preferences, controllers, context);
	if (moved != NULL) {
		CFRelease((CFTypeRef)moved);
	}
}

/* _layoutProvidedView:transformView:frame:animated: */
static void
island_provided(id self, SEL cmd, id view, id around, struct island_rect frame, bool animated)
{
	const struct island_set *s = island_now();

	if (s->on && around != NULL && island_known() && around == ISLAND_GET(id, self, "trailingTransformView")) {
		frame.x -= s->clear / 10.0 * (1 - island_open(ISLAND_GET(struct island_rect, self, "bounds").height, &island_iphone));
	}
	island_provided_original(self, cmd, view, around, frame, animated);
}

/* setRenderingConfiguration:, of the two patches over the slot this phone does not have */
static void
island_curtain(id self, SEL cmd, struct island_drawn how)
{
	if (object_getClass(self) == island_curtain_class && island_now()->on) {
		how = (struct island_drawn){ 1, 0, false };
	}
	island_curtain_original(self, cmd, how);
}

/* statusBarAvoidanceFrameForLayoutRole:layoutState:, what an app's status bar leaves free besides the island: nothing, as iOS says it */
static struct island_rect
island_handle(id self, SEL cmd, long role, id layout)
{
	return island_now()->on ? (struct island_rect){ __builtin_inf(), __builtin_inf(), 0, 0 } : island_handle_original(self, cmd, role, layout);
}

/* pointInside:withEvent:, of a black shape: its two gestures (a pull, a long press) ask it as well. iOS gives it nobody's controller when it is
 * empty. What iOS takes for a small one is larger than the shape, above it and at its sides, so this looks at the place and not at the shape:
 * in the view the shapes stand in, which is as large as the display and where island_place() has put them. */
static bool
island_touch(id self, SEL cmd, struct island_point at, id event)
{
	const struct island_set *s = island_now();

	if (s->on && ISLAND_GET(id, self, "elementViewController") == NULL) {
		return false;
	}
	if (s->on && island_known() && island_at_hole(s, &island_iphone, ISLAND_GET(struct island_rect, self, "bounds").height,
	    ISLAND_ASK(island_point_fn, self, "convertPoint:toView:")(self, sel_registerName("convertPoint:toView:"), at, ISLAND_GET(id, self, "superview")).x)) {
		return false;
	}
	return island_touch_original(self, cmd, at, event);
}

/* initWithIdentifier: */
static id
island_region(id self, SEL cmd, id name)
{
	id made = island_region_original(self, cmd, name);

	if (made != NULL && name != NULL && CFGetTypeID((CFTypeRef)name) == CFStringGetTypeID() && CFEqual((CFTypeRef)name, CFSTR("trailing"))) {
		ISLAND_ASK(void (*)(id, SEL, bool), made, "setOffsetable:")(made, sel_registerName("setOffsetable:"), true);
	}
	return made;
}

static void
island_shift(id bar, const struct island_set *s, const struct island_size *shown, id settings, unsigned long options)
{
	static bool ever;                       /* until something was shown there is nothing to put back */
	const id region = ever || shown->width > s->sensor / 10.0 + 1 ? ISLAND_ASK(island_region_fn, bar, "regionWithIdentifier:")(bar,
	    sel_registerName("regionWithIdentifier:"), (id)CFSTR("trailing")) : NULL;
	const id icons = region != NULL && ISLAND_GET(bool, region, "offsetable") ? ISLAND_GET(id, region, "contentView") : NULL;

	if (icons == NULL) {
		return;
	}
	const struct island_rect at = ISLAND_GET(struct island_rect, icons, "frame");
	bool room = true;
	const double by = island_icons(s, &island_iphone, shown, at.x, at.x + at.width, &room);
	const double is = ISLAND_GET(struct island_offset, region, "offset").across, seen = ISLAND_GET(double, icons, "alpha");

	if (is == -by && seen == (room ? 1.0 : 0.0)) {
		return;
	}
	ever = true;
	ISLAND_ASK(void (*)(id, SEL, struct island_offset), region, "setOffset:")(region, sel_registerName("setOffset:"), (struct island_offset){ -by, 0 });
	ISLAND_GET(void, icons, "setNeedsLayout");
	const island_block change = ^{
		ISLAND_ASK(void (*)(id, SEL, double), icons, "setAlpha:")(icons, sel_registerName("setAlpha:"), room ? 1.0 : 0.0);
		ISLAND_GET(void, bar, "layoutIfNeeded");
	};
	const Class animation = objc_lookUpClass("BSAnimationSettings"), view = objc_lookUpClass("UIView");
	if ((options & 2) != 0 || (settings == NULL && view == Nil) || (settings != NULL && animation == Nil)) {
		change();                       /* the caller animates; so does iOS (avoidanceFrameUpdatedFromFrame:...) */
	} else if (settings == NULL) {
		ISLAND_ASK(void (*)(id, SEL, island_block), (id)view, "performWithoutAnimation:")((id)view, sel_registerName("performWithoutAnimation:"), change);
	} else {
		static const char name[] = "tryAnimatingWithSettings:fromCurrentState:actions:completion:";

		ISLAND_ASK(void (*)(id, SEL, id, bool, island_block, id), (id)animation, name)((id)animation, sel_registerName(name), settings, true,
		    change, NULL);
	}
}

/* setAvoidanceFrame:animationSettings:options: */
static void
island_avoid(id self, SEL cmd, struct island_rect frame, id settings, unsigned long options)
{
	const struct island_set *s = island_now();
	const double width = ISLAND_GET(struct island_rect, self, "bounds").width;
	const bool known = island_known();
	struct island_size shown = { 0, 0 };    /* nothing to make room for: the icons go back to their place */

	/* upright only: on its side the display has no status bar beside the hole. (An iOS that has nothing to avoid says so by itself.) */
	if (s->on && known && frame.width > 0 && frame.width < 1000 && frame.height > 0 && width > 300 && width < 500) {
		shown = (struct island_size){ frame.width, frame.height };
		frame = (struct island_rect){ (width - island_iphone.sensor.width) / 2, island_iphone.top, island_iphone.sensor.width,
			                      island_iphone.sensor.height };
	}
	island_avoid_original(self, cmd, frame, settings, options);
	if (known) {
		island_shift(self, s, &shown, settings, options);
	}
}

static void
island_install(const char *args)
{
	static const struct {
		const char *of, *method, *types;
		IMP mine;
		void *original;
	} hooks[] = {
		{ "SBUISystemApertureLayoutMetrics", "sensorRegionSize", "{CGSize=dd}16@0:8", (IMP)island_sensor, &island_sensor_original },
		{ "SBSystemApertureViewController", "_handleContainerAndElementUpdatesFromPreferences:orderedElementViewControllers:context:",
		  "v40@0:8@16@24@32", (IMP)island_containers, &island_containers_original },
		{ "SAUIElementView", "_layoutProvidedView:transformView:frame:animated:", "v68@0:8@16@24{CGRect={CGPoint=dd}{CGSize=dd}}32B64",
		  (IMP)island_provided, &island_provided_original },
		{ "STUIStatusBarRegion", "initWithIdentifier:", "@24@0:8@16", (IMP)island_region, &island_region_original },
		{ "STUIStatusBar", "setAvoidanceFrame:animationSettings:options:", "v64@0:8{CGRect={CGPoint=dd}{CGSize=dd}}16@48Q56", (IMP)island_avoid,
		  &island_avoid_original },
		{ "_SBSystemApertureMagiciansCurtainView", "setRenderingConfiguration:", "v40@0:8{SBSystemApertureContainerRenderingConfiguration=qqB}16",
		  (IMP)island_curtain, &island_curtain_original },
		{ "SBSwitcherController", "statusBarAvoidanceFrameForLayoutRole:layoutState:", "{CGRect={CGPoint=dd}{CGSize=dd}}32@0:8q16@24",
		  (IMP)island_handle, &island_handle_original },
		{ "SBSystemApertureContainerView", "pointInside:withEvent:", "B40@0:8{CGPoint=dd}16@32", (IMP)island_touch, &island_touch_original },
	};
	/* what these ask of others: as they were read, or nothing is changed at all */
	static const struct { const char *of, *method, *types; } asked[] = {
		{ "SBUISystemApertureLayoutMetrics", "minimumScreenEdgeInsets", "{NSDirectionalEdgeInsets=dddd}16@0:8" },
		{ "SBSAPreferences", "containerViewDescriptions", "@16@0:8" },
		{ "SBSAPreferences", "indicatorContainerViewDescription", "@16@0:8" },
		{ "SBSAPreferences", "copyWithBlock:", "@24@0:8@?16" },
		{ "SBSAPreferences", "copy", "@16@0:8" },
		{ "SBSAPreferencesMutator", "setContainerViewDescriptions:", "v24@0:8@16" },
		{ "SBSAPreferencesMutator", "setIndicatorContainerViewDescription:", "v24@0:8@16" },
		{ "SBSAViewDescription", "copyWithBlock:", "@24@0:8@?16" },
		{ "SBSAViewDescription", "center", "{CGPoint=dd}16@0:8" },
		{ "SBSAViewDescription", "bounds", "{CGRect={CGPoint=dd}{CGSize=dd}}16@0:8" },
		{ "SBSAViewDescriptionMutator", "setCenter:", "v32@0:8{CGPoint=dd}16" },
		{ "SAUIElementView", "trailingTransformView", "@16@0:8" },
		{ "SBSystemApertureContainerView", "elementViewController", "@16@0:8" },
		{ "SBSystemApertureContainerView", "superview", "@16@0:8" },
		{ "SBSystemApertureContainerView", "bounds", "{CGRect={CGPoint=dd}{CGSize=dd}}16@0:8" },
		{ "SBSystemApertureContainerView", "convertPoint:toView:", "{CGPoint=dd}40@0:8{CGPoint=dd}16@32" },
		{ "STUIStatusBarRegion", "setOffsetable:", "v20@0:8B16" },
		{ "STUIStatusBarRegion", "offsetable", "B16@0:8" },
		{ "STUIStatusBarRegion", "setOffset:", "v32@0:8{UIOffset=dd}16" },
		{ "STUIStatusBarRegion", "offset", "{UIOffset=dd}16@0:8" },
		{ "STUIStatusBarRegion", "contentView", "@16@0:8" },
		{ "STUIStatusBar", "regionWithIdentifier:", "@24@0:8@16" },
	};
	Method found[sizeof(hooks) / sizeof(hooks[0])];
	char line[200];

	if (strcmp(getprogname(), "SpringBoard") != 0 || boot_number(args, "b2l_island", 1) == 0) {
		return;
	}
	for (unsigned k = 0; k < sizeof(hooks) / sizeof(hooks[0]) + sizeof(asked) / sizeof(asked[0]); k++) {
		const unsigned h = sizeof(hooks) / sizeof(hooks[0]);
		const char *of = k < h ? hooks[k].of : asked[k - h].of, *method = k < h ? hooks[k].method : asked[k - h].method;
		const char *types = k < h ? hooks[k].types : asked[k - h].types;
		const Class c = objc_lookUpClass(of);
		const Method m = c != Nil ? class_getInstanceMethod(c, sel_registerName(method)) : NULL;

		if (m == NULL || method_getTypeEncoding(m) == NULL || strcmp(method_getTypeEncoding(m), types) != 0) {
			snprintf(line, sizeof(line), "B2L SB ISLAND: %.40s %.60s is not as known: the island stays in the middle\n", of, method);
			console_line(line);
			return;
		}
		if (k < h) {
			found[k] = m;
		}
	}
	const Ivar finished = class_getInstanceVariable(objc_lookUpClass("SBSAPreferences"), "_finalizedForApplication");

	if (finished == NULL || ivar_getTypeEncoding(finished) == NULL || strcmp(ivar_getTypeEncoding(finished), "B") != 0 || ivar_getOffset(finished) <= 0) {
		console_line("B2L SB ISLAND: SBSAPreferences do not say as known that they are finished: the island stays in the middle\n");
		return;
	}
	island_finished = ivar_getOffset(finished);
	island_curtain_class = objc_lookUpClass("_SBSystemApertureMagiciansCurtainView");
	for (unsigned k = 0; k < sizeof(hooks) / sizeof(hooks[0]); k++) {
		*(IMP *)hooks[k].original = method_getImplementation(found[k]);
	}
	for (unsigned k = 0; k < sizeof(hooks) / sizeof(hooks[0]); k++) {
		method_setImplementation(found[k], hooks[k].mine);
	}
	console_line("B2L SB ISLAND: around the camera's hole\n");
}
#endif /* B2L_ISLAND_H */
