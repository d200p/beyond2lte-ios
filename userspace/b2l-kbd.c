// SPDX-License-Identifier: BSD-2-Clause
/*
 * S10: keyboard relief, loaded into every app and SpringBoard (the kernel adds
 * it with DYLD_INSERT_LIBRARIES, bsd/kern/b2l_exec_gpu_ui.h and
 * b2l_kbd_paths.h). Builds 37-39 had it in MobileNotes only, where it fixed typing;
 * the system keyboard runs inside each app, so every app needs it.
 *
 * Boots 35-37: Notes' main thread spent its time in one chain.
 * AFNetworkAvailability reports every network-state change to the dictation
 * connection, which forwards each one unfiltered
 * (-[AFDictationConnection networkAvailability:isAvailable:] ->
 * _availabilityChanged -> _tellSpeechDelegateAvailabilityChanged). From there
 * -[UIDictationController dictationConnnectionDidChangeAvailability:] makes
 * the keyboard dock rebuild its glyphs, and UIKit looks those glyphs up by
 * scanning the bundle on disk. Typing lagged by seconds. Neither the language
 * list nor turning dictation off stopped it.
 *
 * This lets one such notice through at most every 2 s; the last one of an
 * interval is delivered at its end, so the dock still follows a real change.
 * How many arrive is logged ("dev.b2l.kbd") every 30 s.
 *
 * Round 122: the same library also keeps the status bar clear of the S10's
 * camera hole (hole_install, below) and finds the images iOS has for a
 * wide-color display only (gamut_install). Round 139: in SpringBoard it also
 * raises the frame rates the Home Screen asks for (rate_install). Round 144: the
 * apps are told which motion sensors the phone has (b2l-motion.h), and so is
 * locationd, which gets the library for that and nothing else of it. Round 148: the
 * Camera app is told which cameras there are (b2l-camera-app.h). Round 159:
 * SpringBoard keeps the pictures of the apps as JPEG (snapshot_install). Round
 * 161: and gives their windows the display's own corners (corner_install; round
 * 166: every program, screen_install). Round
 * 162: and has the picture of an app that opens unpacked on another processor
 * (b2l-picture.h).
 */
#include <CoreFoundation/CoreFoundation.h>
#include <dispatch/dispatch.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <mach/mach_time.h>
#include <notify.h>
#include <objc/runtime.h>
#include <os/log.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysctl.h>
#include <unistd.h>

#include "b2l-motion.h"

#define B2L_KBD_INTERVAL_NS 2000000000ull

typedef void (*notice_fn)(id self, SEL cmd, id connection);
static notice_fn original;
static uint64_t last_ns, window_ns;
static unsigned received, forwarded;
static int pending;
static os_log_t log_handle;

static uint64_t
now_ns(void)
{
	static mach_timebase_info_data_t tb;
	if (tb.denom == 0) {
		mach_timebase_info(&tb);
	}
	return mach_absolute_time() * tb.numer / tb.denom;
}

static void
deliver(id self, SEL cmd, id connection)
{
	last_ns = now_ns();
	forwarded++;
	original(self, cmd, connection);
}

/* Runs on the main queue, where UIKit delivers the notice. */
static void
throttled(id self, SEL cmd, id connection)
{
	uint64_t now = now_ns();
	received++;
	if (now - window_ns >= 30000000000ull) {
		os_log(log_handle, "dictation availability notices: %u received, %u forwarded in 30 s", received, forwarded);
		received = forwarded = 0;
		window_ns = now;
	}
	if (now - last_ns >= B2L_KBD_INTERVAL_NS) {
		deliver(self, cmd, connection);
		return;
	}
	if (pending) {
		return;
	}
	pending = 1;
	CFRetain((CFTypeRef)self);
	if (connection != NULL) {
		CFRetain((CFTypeRef)connection);
	}
	dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(B2L_KBD_INTERVAL_NS - (now - last_ns))),
	    dispatch_get_main_queue(), ^{
		pending = 0;
		deliver(self, cmd, connection);
		if (connection != NULL) {
			CFRelease((CFTypeRef)connection);
		}
		CFRelease((CFTypeRef)self);
	});
}

static void
install(void)
{
	Class controller = objc_getClass("UIDictationController");
	SEL name = sel_registerName("dictationConnnectionDidChangeAvailability:");
	Method method = controller != NULL ? class_getInstanceMethod(controller, name) : NULL;
	if (method == NULL) {
		os_log(log_handle, "UIDictationController notice method not found; nothing changed");
		return;
	}
	original = (notice_fn)method_getImplementation(method);
	method_setImplementation(method, (IMP)throttled);
	window_ns = now_ns();
	os_log(log_handle, "dictation availability notices limited to one per 2 s");
}

/* ---- images for a wide-color display ---- */

/*
 * This iOS was made for an iPhone with a P3 display, and the asset catalogs of
 * its apps hold some images in their P3 form only. The S10's display is
 * declared sRGB, so nothing is ever drawn in the 10- and 16-bit formats the
 * GPU layer does not have, and the apps ask for sRGB images. CoreUI answers a P3
 * request with the sRGB image when there is no other, but not the reverse:
 * Journal (boot 121) got nil for its "EmptyJournalIcon" and stopped in
 * UIImage(resource:); the widget of Photos missed its icon.
 *
 * Every lookup by name goes through one method of CUICatalog, the same in iOS
 * 26 and 27, and it answers nil when there is no such image. Then, and only
 * then, the lookup is made again for P3, 1: nothing changes for an image that
 * is found today. b2l_gamut=0 in the boot arguments turns it off.
 */
static const char gamut_method[] = "_resolvedRenditionKeyFromThemeRef:withBaseKey:scaleFactor:deviceIdiom:"
    "deviceSubtype:displayGamut:layoutDirection:sizeClassHorizontal:sizeClassVertical:memoryClass:graphicsClass:"
    "graphicsFallBackOrder:deviceSubtypeFallBackOrder:locale:adjustRenditionKeyWithBlock:";
typedef id (*gamut_fn)(id self, SEL cmd, const void *theme, id base, double scale, long idiom, unsigned long subtype,
    long gamut, long direction, long horizontal, long vertical, unsigned long memory, unsigned long graphics,
    id graphics_order, id subtype_order, id locale, id adjust);
static gamut_fn gamut_original;

static id
gamut_either(id self, SEL cmd, const void *theme, id base, double scale, long idiom, unsigned long subtype,
    long gamut, long direction, long horizontal, long vertical, unsigned long memory, unsigned long graphics,
    id graphics_order, id subtype_order, id locale, id adjust)
{
	id key = gamut_original(self, cmd, theme, base, scale, idiom, subtype, gamut, direction, horizontal, vertical,
	    memory, graphics, graphics_order, subtype_order, locale, adjust);
	if (key != NULL || gamut != 0 || base == NULL) {
		return key;
	}
	return gamut_original(self, cmd, theme, base, scale, idiom, subtype, 1, direction, horizontal, vertical,
	    memory, graphics, graphics_order, subtype_order, locale, adjust);
}

static void
gamut_install(void)
{
	Class catalog = objc_lookUpClass("CUICatalog");
	Method m = catalog != Nil ? class_getInstanceMethod(catalog, sel_registerName(gamut_method)) : NULL;
	if (m == NULL) {
		os_log(log_handle, "images for a wide-color display: CoreUI's method not found; nothing changed");
		return;
	}
	gamut_original = (gamut_fn)method_getImplementation(m);
	method_setImplementation(m, (IMP)gamut_either);
}

/* ---- the camera hole ---- */

/*
 * iOS lays the status bar out for an iPhone with a Dynamic Island: clock and
 * battery each centred between the island and their edge. The S10's camera is a
 * hole in the top-right corner, from x 1237 of 1440 and down to row 149, that
 * is from point 337 of iOS's 393. With the Wi-Fi icon beside it the battery
 * reached point 347, half under the camera (the owner, 2026-12-19).
 *
 * SpringBoard draws it, for the apps too, and is the one program that has the
 * class from its start; elsewhere there is nothing to change. (Build 115 waited
 * for the class with objc_addLoadImageFunc, whose callback runs with the runtime
 * locked: looking a class up there ended every app but SpringBoard at its start.)
 *
 * The status bar's class has a method for per-model corrections of its insets,
 * zero for this one. The right inset grows by 44 points here, so the trailing
 * icons are centred between the island and point 338 and never reach the hole.
 *
 * Nothing changes when the framebuffer keeps a black band over the camera (the
 * S10+, b2l_fb_top_inset not 0). The boot argument b2l_hole_points=N gives
 * another number, 0 none.
 */
#define B2L_HOLE_POINTS 44

struct insets {
	double top, left, bottom, right;        /* UIEdgeInsets */
};
typedef struct insets (*insets_fn)(id self, SEL cmd);

static const char *const hole_class[] = {
	"STUIStatusBarVisualProvider_DynamicSplit",
	"STUIStatusBarVisualProvider_DynamicSplitSmallIsland",
	"STUIStatusBarVisualProvider_DynamicSplitMediumSmallIsland",
};
#define HOLE_CLASSES (sizeof(hole_class) / sizeof(hole_class[0]))
static insets_fn hole_original[HOLE_CLASSES];
static double hole_points;
static int hole_done;

#define HOLE_INSETS(n) \
static struct insets \
hole_insets_##n(id self, SEL cmd) \
{ \
	struct insets i = hole_original[n](self, cmd); \
	i.right += hole_points; \
	return i; \
}
HOLE_INSETS(0)
HOLE_INSETS(1)
HOLE_INSETS(2)
static const insets_fn hole_insets[HOLE_CLASSES] = { hole_insets_0, hole_insets_1, hole_insets_2 };

/* The decimal value of a boot argument, `otherwise` when it is not given. */
static long
boot_number(const char *args, const char *name, long otherwise)
{
	const size_t n = strlen(name);
	for (const char *p = strstr(args, name); p != NULL; p = strstr(p + 1, name)) {
		if ((p == args || p[-1] == ' ') && p[n] == '=') {
			return strtol(p + n + 1, NULL, 0);
		}
	}
	return otherwise;
}

static void
hole_install(void)
{
	if (hole_done || hole_points <= 0 || objc_lookUpClass(hole_class[0]) == Nil) {
		return;                 /* a program without the status bar's framework */
	}
	hole_done = 1;
	SEL name = sel_registerName("additionalEdgeInsetAdjustments");
	unsigned changed = 0;
	for (unsigned i = 0; i < HOLE_CLASSES; i++) {
		Class c = objc_lookUpClass(hole_class[i]);
		Method m = c != Nil ? class_getInstanceMethod(c, name) : NULL;
		/* only where the class has its own: an inherited one is done already */
		if (m == NULL || m == class_getInstanceMethod(class_getSuperclass(c), name)) {
			continue;
		}
		hole_original[i] = (insets_fn)method_getImplementation(m);
		method_setImplementation(m, (IMP)hole_insets[i]);
		changed++;
	}
	os_log(log_handle, "camera hole: the status bar's right inset grows by %d points (%u classes)", (int)hole_points,
	    changed);
}

static void
hole_start(const char *args)
{
	if (boot_number(args, "b2l_fb_top_inset", 136) != 0) {
		return;
	}
	const long points = boot_number(args, "b2l_hole_points", B2L_HOLE_POINTS);
	if (points <= 0 || points > 100) {
		return;
	}
	hole_points = (double)points;
	hole_install();
}

/* ---- 60 pictures a second ---- */

/*
 * iOS 27's SpringBoard asks Core Animation for fewer pictures than the panel
 * can show for much of its own motion: the Home Screen's display link wants 15
 * to 120 a second and prefers 15 (or 20 to 120 and 30), and some of its spring
 * and fade settings end at 20 or 30. On an iPhone with ProMotion that saves
 * power; on a 60 Hz panel a third of a swipe's pictures are never drawn.
 *
 * Found, measured and first corrected by Scion on a Galaxy S9 with this same
 * build of iOS (tools/ios27/metal/sbfps.m, docs/ios27/PACING.md, MIT; see
 * docs/third-party.md): 44 pictures a second in a swipe as asked, 58 raised, and
 * the phone 1 to 3 degrees warmer. The rule is theirs: a range that ends below
 * 60 ends at 60 and prefers it; one that goes further but prefers less than 60
 * prefers 60; everything else is left as it is. A method whose arguments are not
 * the ones known is not touched. b2l_sb_fps=0 in the boot arguments: as Apple asks.
 */
#define PANEL_HZ 60.0f

struct rate_range {
	float minimum, maximum, preferred;      /* CAFrameRateRange */
};

static struct rate_range
rate_raised(struct rate_range r)
{
	const int ends = r.maximum > 0 && r.maximum < PANEL_HZ;

	if (ends || (r.preferred > 0 && r.preferred < PANEL_HZ)) {
		r.preferred = PANEL_HZ;
		r.maximum = ends ? PANEL_HZ : r.maximum;
	}
	return r;
}

typedef void (*range_fn)(id self, SEL cmd, struct rate_range r);
typedef void (*reason_fn)(id self, SEL cmd, struct rate_range r, unsigned reason);
typedef void (*fps_fn)(id self, SEL cmd, long fps);
static range_fn link_range_original, animation_range_original;
static reason_fn fluid_range_original, settings_range_original;
static fps_fn link_fps_original;

static void
link_range(id self, SEL cmd, struct rate_range r)
{
	link_range_original(self, cmd, rate_raised(r));
}

static void
animation_range(id self, SEL cmd, struct rate_range r)
{
	animation_range_original(self, cmd, rate_raised(r));
}

static void
fluid_range(id self, SEL cmd, struct rate_range r, unsigned reason)
{
	fluid_range_original(self, cmd, rate_raised(r), reason);
}

static void
settings_range(id self, SEL cmd, struct rate_range r, unsigned reason)
{
	settings_range_original(self, cmd, rate_raised(r), reason);
}

static void
link_fps(id self, SEL cmd, long fps)
{
	if (fps > 0 && fps < (long)PANEL_HZ) {
		fps = (long)PANEL_HZ;
	}
	link_fps_original(self, cmd, fps);
}

#define RANGE_TYPES "v28@0:8{CAFrameRateRange=fff}16"
#define REASON_TYPES "v32@0:8{CAFrameRateRange=fff}16I28"
static const struct {
	const char *class, *method, *types;
	IMP with;
	void *original;
} rate_methods[] = {
	{ "CADisplayLink", "setPreferredFrameRateRange:", RANGE_TYPES, (IMP)link_range, &link_range_original },
	{ "CADisplayLink", "setPreferredFramesPerSecond:", "v24@0:8q16", (IMP)link_fps, &link_fps_original },
	{ "CAAnimation", "setPreferredFrameRateRange:", RANGE_TYPES, (IMP)animation_range, &animation_range_original },
	{ "SBFFluidBehaviorSettings", "setFrameRateRange:highFrameRateReason:", REASON_TYPES, (IMP)fluid_range,
	    &fluid_range_original },
	{ "SBFAnimationSettings", "setFrameRateRange:highFrameRateReason:", REASON_TYPES, (IMP)settings_range,
	    &settings_range_original },
};
#define RATE_METHODS (sizeof(rate_methods) / sizeof(rate_methods[0]))

/* A line on the kernel's console, where the USB log shows it. */
static void
console_line(const char *line)
{
	const int fd = open("/dev/console", O_WRONLY | O_NOCTTY | O_NONBLOCK);
	if (fd >= 0) {
		(void)!write(fd, line, strlen(line));
		close(fd);
	}
	os_log(log_handle, "%{public}s", line);
}

static void
rate_install(const char *args)
{
	if (strcmp(getprogname(), "SpringBoard") != 0) {
		return;
	}
	if (boot_number(args, "b2l_sb_fps", 60) != 60) {
		console_line("B2L SB FPS: the Home Screen's frame rates as Apple asks for them (b2l_sb_fps)\n");
		return;
	}
	unsigned raised = 0;
	for (unsigned i = 0; i < RATE_METHODS; i++) {
		Class c = objc_lookUpClass(rate_methods[i].class);
		Method m = c != Nil ? class_getInstanceMethod(c, sel_registerName(rate_methods[i].method)) : NULL;
		const char *types = m != NULL ? method_getTypeEncoding(m) : NULL;
		if (types == NULL || strcmp(types, rate_methods[i].types) != 0) {
			continue;
		}
		/* the original first: another thread may call the method from the moment it is changed */
		const IMP original = method_getImplementation(m);
		memcpy(rate_methods[i].original, &original, sizeof(original));
		method_setImplementation(m, rate_methods[i].with);
		raised |= 1u << i;
	}
	char line[160];
	snprintf(line, sizeof(line), "B2L SB FPS: the Home Screen asks for 60 pictures a second at least (b2l_sb_fps): methods 0x%x of 0x%x\n",
	    raised, (1u << RATE_METHODS) - 1);
	console_line(line);
}

/* ---- the pictures SpringBoard keeps of the apps ---- */

/*
 * When an app is left, SpringBoard writes its last picture to a file, and shows
 * that file while the app opens again and in the application switcher. Which
 * kind of file it is SplashBoard decides by the model, once
 * (+[XBApplicationSnapshotManifestImpl _outputFormatForSnapshot:]): the GPU's
 * own blocks where the display has wide color; on an iPhone without it JPEG
 * (3), 0.97 good, for a scene's picture with nothing to see through; and PNG
 * (0) where the GPU reads no ASTC, which no iPhone of today is. This phone tells
 * MobileGestalt no kind of GPU, so it got PNG, and unpacking one of the whole
 * display on the main thread was most of the 212 to 222 ms without a new
 * picture that every start of an app began with (boot 175).
 *
 * So PNG becomes what an iPhone with an sRGB display has, on Apple's own two
 * conditions; anything else stays as Apple answers it, and files already there
 * are read as before. b2l_sb_jpeg=0 in the boot arguments turns it off.
 */
#define SNAPSHOT_PNG 0
#define SNAPSHOT_JPEG 3
typedef long (*snapshot_fn)(id self, SEL cmd, id snapshot);
typedef long (*snapshot_long_fn)(id self, SEL cmd);
typedef signed char (*snapshot_bool_fn)(id self, SEL cmd);
static snapshot_fn snapshot_original;
static snapshot_long_fn snapshot_content;
static snapshot_bool_fn snapshot_opaque;
static SEL snapshot_content_sel, snapshot_opaque_sel;
static Class snapshot_class;

static long
snapshot_format(id self, SEL cmd, id snapshot)
{
	const long format = snapshot_original(self, cmd, snapshot);

	if (format != SNAPSHOT_PNG || snapshot == NULL || object_getClass(snapshot) != snapshot_class ||
	    snapshot_content(snapshot, snapshot_content_sel) != 0 || !snapshot_opaque(snapshot, snapshot_opaque_sel)) {
		return format;
	}
	return SNAPSHOT_JPEG;
}

/* a method without arguments but `more`, which answers a number of 8 bytes or a yes or no */
static Method
snapshot_method(Class c, const char *name, char answer, const char *more)
{
	Method m = c != Nil ? class_getInstanceMethod(c, sel_registerName(name)) : NULL;
	const char *types = m != NULL ? method_getTypeEncoding(m) : NULL;

	if (types == NULL || !(answer == 'q' ? types[0] == 'q' || types[0] == 'Q' : types[0] == 'B' || types[0] == 'c') ||
	    strcmp(types + 1, more) != 0) {
		return NULL;
	}
	return m;
}

static void
snapshot_install(const char *args)
{
	if (strcmp(getprogname(), "SpringBoard") != 0 || boot_number(args, "b2l_sb_jpeg", 1) != 1) {
		return;
	}
	Class manifest = objc_lookUpClass("XBApplicationSnapshotManifestImpl");
	Method format = snapshot_method(manifest != Nil ? object_getClass((id)manifest) : Nil, "_outputFormatForSnapshot:", 'q', "24@0:8@16");
	snapshot_class = objc_lookUpClass("XBApplicationSnapshot");
	Method content = snapshot_method(snapshot_class, "contentType", 'q', "16@0:8");
	Method opaque = snapshot_method(snapshot_class, "isImageOpaque", 'B', "16@0:8");
	if (format == NULL || content == NULL || opaque == NULL) {
		console_line("B2L SB SNAPSHOT: SplashBoard's methods are not as known: the apps' pictures stay PNG\n");
		return;
	}
	snapshot_content_sel = sel_registerName("contentType");
	snapshot_opaque_sel = sel_registerName("isImageOpaque");
	snapshot_content = (snapshot_long_fn)method_getImplementation(content);
	snapshot_opaque = (snapshot_bool_fn)method_getImplementation(opaque);
	snapshot_original = (snapshot_fn)method_getImplementation(format);
	method_setImplementation(format, (IMP)snapshot_format);
	console_line("B2L SB SNAPSHOT: the apps' pictures are kept as JPEG, not PNG (b2l_sb_jpeg)\n");
}

/* ---- the corners of a window that opens ---- */

/*
 * SpringBoard tells every app how round the corners of its window are, and the
 * app cuts its own picture with them while the window moves. For the main window
 * it takes the number from a table by the screen's size in points
 * (SpringBoardHome): 55 for 393 by 852, the iPhones of that size. The window
 * itself SpringBoard cuts with the display's own radius, MobileGestalt's
 * DeviceCornerRadius, which is 30 here (uefi/XnuLoader/DeviceTree.c). So an app
 * that had just opened filled the display for a tenth of a second with corners
 * of 55 points on a glass of 30, the wallpaper showing in between, and then they
 * jumped to nothing (boot 176).
 *
 * All five users of the table make a BSCornerRadiusConfiguration of it with one
 * method, and no window is rounder than the glass: what is more than the display's
 * radius becomes it, anything less stays. b2l_sb_corner=0 turns it off.
 */
struct corner_radii {
	double top_left, bottom_left, bottom_right, top_right;
};
typedef id (*corner_fn)(id self, SEL cmd, struct corner_radii r);
static corner_fn corner_original;
static double corner_glass = -1;                /* not asked for yet; 0: not known */

static double
corner_of_the_glass(void)
{
	double glass = corner_glass;

	if (glass < 0) {
		CFTypeRef (*answer)(CFStringRef, CFDictionaryRef) =
		    (CFTypeRef (*)(CFStringRef, CFDictionaryRef))dlsym(RTLD_DEFAULT, "MGCopyAnswer");
		CFTypeRef number = answer != NULL ? answer(CFSTR("DeviceCornerRadius"), NULL) : NULL;

		if (number == NULL || CFGetTypeID(number) != CFNumberGetTypeID() ||
		    !CFNumberGetValue((CFNumberRef)number, kCFNumberDoubleType, &glass) || !(glass >= 1 && glass <= 100)) {
			glass = 0;
		}
		if (number != NULL) {
			CFRelease(number);
		}
		corner_glass = glass;
	}
	return glass;
}

static double
corner_within(double radius, double glass)
{
	return glass > 0 && radius > glass ? glass : radius;
}

static id
corner_init(id self, SEL cmd, struct corner_radii r)
{
	const double glass = corner_of_the_glass();

	r.top_left = corner_within(r.top_left, glass);
	r.bottom_left = corner_within(r.bottom_left, glass);
	r.bottom_right = corner_within(r.bottom_right, glass);
	r.top_right = corner_within(r.top_right, glass);
	return corner_original(self, cmd, r);
}

static void
corner_install(const char *args)
{
	static const char before[] = "@48@0:8{", after[] = "=dddd}16";

	if (strcmp(getprogname(), "SpringBoard") != 0 || boot_number(args, "b2l_sb_corner", 1) != 1) {
		return;
	}
	Class c = objc_lookUpClass("BSCornerRadiusConfiguration");
	Method m = c != Nil ? class_getInstanceMethod(c, sel_registerName("sbh_initWithCornerMetrics:")) : NULL;
	const char *types = m != NULL ? method_getTypeEncoding(m) : NULL;
	const size_t length = types != NULL ? strlen(types) : 0;

	/* four numbers of 8 bytes, whatever their structure is called */
	if (length < sizeof(before) + sizeof(after) - 2 || strncmp(types, before, sizeof(before) - 1) != 0 ||
	    strcmp(types + length - (sizeof(after) - 1), after) != 0) {
		console_line("B2L SB CORNER: SpringBoard's method is not as known: the windows' corners stay as its table has them\n");
		return;
	}
	corner_original = (corner_fn)method_getImplementation(m);
	method_setImplementation(m, (IMP)corner_init);
	console_line("B2L SB CORNER: no window is rounder than the display (b2l_sb_corner)\n");
}

/*
 * Round 166. The above changed nothing that anybody could see: in boot 178 the window of an app, the pulled down lock screen
 * and the cards of the switcher all had corners of 55 points still (measured on the phone's own pictures; a card of
 * Settings, 26 in UIKit, measures 26.0 the same way). iOS 27 does not ask MobileGestalt any more. SpringBoard hands each
 * program it starts, and itself, a description of the device (+[UISDeviceContext(SpringBoard) sb_defaultContext]), and the
 * radius in it comes from the same table by the screen's size. UIKit takes MobileGestalt's only when there is none in it.
 *
 * -[UIScreen _displayCornerRadius] is also how UIKit, the status bar and SpringBoard know what kind of screen this is, so
 * it goes on saying 55. Corrected is what comes of it for the eye:
 *  - the trait displayCornerRadius, which everything that cuts a window reads: the screen's traits are the only thing that
 *    asks _traitCollectionDisplayCornerRadius;
 *  - the shape of the screen that sheets and bars put their own corners in the middle of
 *    (_updateCornerProviderWithTraitCollection:), which asks _displayCornerRadius while it runs, on the same thread.
 * In every program with a screen of UIKit's; b2l_sb_corner=0 turns both parts off.
 */
typedef double (*screen_radius_fn)(id self, SEL cmd);
typedef void (*screen_shape_fn)(id self, SEL cmd, id traits);
static screen_radius_fn screen_trait_original, screen_radius_original;
static screen_shape_fn screen_shape_original;
static pthread_t screen_shaping;                /* the thread that makes the screen's shape, NULL: none */

static double
screen_trait_radius(id self, SEL cmd)
{
	return corner_within(screen_trait_original(self, cmd), corner_of_the_glass());
}

static double
screen_radius(id self, SEL cmd)
{
	const double radius = screen_radius_original(self, cmd);
	const pthread_t shaping = __atomic_load_n(&screen_shaping, __ATOMIC_RELAXED);

	return shaping != NULL && pthread_equal(shaping, pthread_self()) ? corner_within(radius, corner_of_the_glass()) : radius;
}

static void
screen_shape(id self, SEL cmd, id traits)
{
	pthread_t none = NULL;
	const bool ours = __atomic_compare_exchange_n(&screen_shaping, &none, pthread_self(), false, __ATOMIC_RELAXED, __ATOMIC_RELAXED);

	screen_shape_original(self, cmd, traits);
	if (ours) {
		__atomic_store_n(&screen_shaping, (pthread_t)NULL, __ATOMIC_RELAXED);
	}
}

/* The method of UIScreen with this name, when its arguments are the ones known. */
static Method
screen_method(Class c, const char *name, const char *types)
{
	Method m = class_getInstanceMethod(c, sel_registerName(name));
	const char *has = m != NULL ? method_getTypeEncoding(m) : NULL;

	return has != NULL && strcmp(has, types) == 0 ? m : NULL;
}

static void
screen_install(const char *args)
{
	Class c = objc_lookUpClass("UIScreen");

	if (c == Nil || boot_number(args, "b2l_sb_corner", 1) != 1) {
		return;
	}
	Method trait = screen_method(c, "_traitCollectionDisplayCornerRadius", "d16@0:8");
	Method radius = screen_method(c, "_displayCornerRadius", "d16@0:8");
	Method shape = screen_method(c, "_updateCornerProviderWithTraitCollection:", "v24@0:8@16");
	const int known = (trait != NULL) + (radius != NULL && shape != NULL);

	if (trait != NULL) {
		screen_trait_original = (screen_radius_fn)method_getImplementation(trait);
		method_setImplementation(trait, (IMP)screen_trait_radius);
	}
	if (radius != NULL && shape != NULL) {
		screen_radius_original = (screen_radius_fn)method_getImplementation(radius);
		screen_shape_original = (screen_shape_fn)method_getImplementation(shape);
		method_setImplementation(radius, (IMP)screen_radius);
		method_setImplementation(shape, (IMP)screen_shape);
	}
	if (strcmp(getprogname(), "SpringBoard") == 0) {        /* once in a boot, not once for every program */
		console_line(known == 2 ? "B2L SB CORNER: the screen's own corners are the glass's, for what is cut with them\n" :
		    known == 1 ? "B2L SB CORNER: one of the two ways to the screen's corners is not as known: that one stays Apple's\n" :
		    "B2L SB CORNER: UIKit's screen is not as known: its corners stay as SpringBoard's table has them\n");
	}
}

#include "b2l-picture.h"
#include "b2l-camera-app.h"
#include "b2l-two-taps.h"
#include "b2l-island.h"
#include "b2l-always-on.h"
#include "b2l-low-power.h"
#include "b2l-weak-cell.h"
#include "b2l_video_answer.h"
#include "b2l-code-lock.h"
#include "b2l-raise.h"
#include "b2l-safe-start.h"

/* Does the kernel tell this program the model? The question MobileGestalt asks, through the IOKit locationd has loaded. */
static int
motion_model_told(void)
{
	unsigned (*from_path)(unsigned, const char *) = (unsigned (*)(unsigned, const char *))dlsym(RTLD_DEFAULT, "IORegistryEntryFromPath");
	CFTypeRef (*property)(unsigned, CFStringRef, CFAllocatorRef, unsigned) =
	    (CFTypeRef (*)(unsigned, CFStringRef, CFAllocatorRef, unsigned))dlsym(RTLD_DEFAULT, "IORegistryEntryCreateCFProperty");
	int (*release)(unsigned) = (int (*)(unsigned))dlsym(RTLD_DEFAULT, "IOObjectRelease");

	if (from_path == NULL || property == NULL || release == NULL) {
		return 0;
	}
	const unsigned product = from_path(0, "IODeviceTree:/product");
	if (product == 0) {
		return 0;
	}
	CFTypeRef id = property(product, CFSTR("product-id"), kCFAllocatorDefault, 0);
	release(product);
	if (id == NULL) {
		return 0;
	}
	CFRelease(id);
	return 1;
}

/* What the images were told, once for every change. Most apps load CoreMotion or CoreLocation long after their start, so
 * it is not said there but whenever dyld brings one; and not in dyld's callback, where its locks are held. */
static void
motion_say(void *context)
{
	static unsigned said;
	const unsigned told = __atomic_load_n(&motion_told, __ATOMIC_RELAXED), refused = __atomic_load_n(&motion_refused, __ATOMIC_RELAXED);
	const unsigned now = told | refused << 8;

	(void)context;
	if (__atomic_exchange_n(&said, now, __ATOMIC_RELAXED) != now) {
		os_log(log_handle, "motion sensors: told to images %{public}#x, refused by %{public}#x (1 CoreMotion, 2 CoreLocation, 4 locationd); providers %{public}#x, steps %{public}#x",
		    told, refused, motion_providers, motion_counts);
	}
}

static void
motion_say_soon(void)
{
	dispatch_async_f(dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), NULL, motion_say);
}

/* the motion sensors: before CoreMotion's own code, or CoreLocation's, first asks what the phone has */
static void
motion_start(void)
{
	int sensors = 0;
	size_t size = sizeof(sensors);

	if (sysctlbyname("kern.b2l_sensors", &sensors, &size, NULL, 0) != 0 || size != sizeof(sensors) ||
	    !motion_wanted(getprogname(), sensors)) {
		return;
	}
	if (strcmp(getprogname(), "locationd") == 0 && motion_model_told()) {
		motion_providers = B2L_MOTION_SOURCES;
	}
	motion_counts = (sensors & B2L_MOTION_STEPS) != 0 ? B2L_MOTION_STEPS_BIT : 0;
	motion_heard = motion_say_soon;
	_dyld_register_func_for_add_image(motion_image_loaded);
}

__attribute__((constructor)) static void
b2l_kbd_start(void)
{
	log_handle = os_log_create("dev.b2l.kbd", "keyboard");
	motion_start();
	if (strcmp(getprogname(), "locationd") == 0) {
		return;                 /* a program without a keyboard */
	}
#ifdef B2L_KBD_BOOT_ARGS        /* tests/test_kbd_library.py, on a Mac */
	const char *args = B2L_KBD_BOOT_ARGS;
	{
#else
	char args[2048] = "";
	size_t size = sizeof(args) - 1;
	if (sysctlbyname("kern.bootargs", args, &size, NULL, 0) == 0) {
#endif
		const int without = safe_start(args);

		if (without > 1) {
			return;
		}
		if (boot_number(args, "b2l_gamut", 1) != 0) {
			gamut_install();
		}
		hole_start(args);
		rate_install(args);
		snapshot_install(args);
		corner_install(args);
		screen_install(args);
		picture_install(args);
		camera_app_install(args);
		taps_install(args);
		if (without == 0) {
			island_install(args);
		}
		aon_install(args);
		lpm_install();
		weak_install(args);
		if (!video_answer_off(args, "b2l_video_answer")) {
			/* round 177: an app that has VideoToolbox is told that films are decoded by hardware (b2l_video_answer.h) */
			char *copy = strdup(args);

			dispatch_async(dispatch_get_main_queue(), ^{
				void *toolbox = copy != NULL ? dlopen(VIDEO_ANSWER_TOOLBOX, RTLD_NOW | RTLD_NOLOAD) : NULL;

				if (toolbox != NULL) {
					(void)video_answer(copy, toolbox);
				}
				free(copy);
			});
		}
		code_install(args);
		raise_install();
#ifdef B2L_IPA_LIBRARY
		/* Round 153: the installer of .ipa files (userspace/ipa27), a library of its own, in SpringBoard alone. */
		if (strcmp(getprogname(), "SpringBoard") == 0 && boot_number(args, "b2l_ipa", 1) == 1) {
			dispatch_async(dispatch_get_main_queue(), ^{
				if (dlopen(B2L_IPA_LIBRARY, RTLD_NOW | RTLD_LOCAL) == NULL) {
					os_log(log_handle, "the installer of .ipa files is not there: %{public}s", dlerror());
				}
			});
		}
#endif
	}
	/* UIKit is up once the main queue runs (UIApplicationMain). */
	dispatch_async(dispatch_get_main_queue(), ^{
		install();
		hole_install();
	});
}
