// SPDX-License-Identifier: BSD-2-Clause
/*
 * Round 167: the date and the time on a display that is off.
 *
 * iOS's own always-on display needs Apple's display processor (iokit/Kernel/arm/b2l_always_on.h), so SpringBoard is not told that
 * this phone has one. A thread in it waits for the kernel to want a picture, half a second after the display went off and once a
 * minute from then on, and draws what an iPhone shows there without the wallpaper: the date and the time in the system's font,
 * white on black, thin. Nothing is drawn, and the display stays dark, while the phone is not locked (the display off because of
 * a face at it), in Low Power Mode, or when the user has turned it off.
 *
 * Which they do where iOS has the switch, in Settings, Display & Brightness, Always On Display: Settings is shown the row, and
 * of its page the switch alone, since the wallpaper and the notifications are not drawn here. It is iOS's own setting,
 * SBEnableAlwaysOn. b2l_always_on=0 in the boot arguments: no row and no picture.
 */
#ifndef B2L_ALWAYS_ON_USER_H
#define B2L_ALWAYS_ON_USER_H
#include <errno.h>

#define AON_NAME        "kern.b2l_always_on"
#define AON_ROWS        460             /* of the picture; see aon_draw() for what stands where */
#define AON_TOP         300             /* where it begins on the panel, below the camera's band */
#define AON_WIDTH_MOST  4096
#define AON_LINES       6               /* said to the log, in the whole life of SpringBoard */

extern void *objc_autoreleasePoolPush(void);
extern void objc_autoreleasePoolPop(void *pool);

/* iokit/Kernel/arm/b2l_always_on.h's */
struct aon_ask {
	uint32_t number, width;
	int32_t move_x, move_y;
};
struct aon_answer {
	uint32_t number, width, rows, top;
};

/* CoreGraphics and CoreText, which this library does not load: SpringBoard has them */
static struct aon_calls {
	void *(*grey)(void);
	void *(*context)(void *base, size_t w, size_t h, size_t depth, size_t row, void *space, unsigned kind);
	void (*fill)(void *context, double grey, double alpha);
	void (*position)(void *context, double x, double y);
	void *(*font)(uint32_t kind, double size, CFStringRef language);
	void *(*descriptor)(CFDictionaryRef attributes);
	void *(*with)(void *font, double size, const void *matrix, void *descriptor);
	void *(*line)(CFTypeRef string);
	double (*bounds)(void *line, double *ascent, double *descent, double *leading);
	void (*draw)(void *line, void *context);
	CFStringRef *k_font, *k_color, *k_traits, *k_weight;
} aon_do;
static const char *const aon_names[] = {
	"CGColorSpaceCreateDeviceGray", "CGBitmapContextCreate", "CGContextSetGrayFillColor", "CGContextSetTextPosition",
	"CTFontCreateUIFontForLanguage", "CTFontDescriptorCreateWithAttributes", "CTFontCreateCopyWithAttributes",
	"CTLineCreateWithAttributedString", "CTLineGetTypographicBounds", "CTLineDraw",
	"kCTFontAttributeName", "kCTForegroundColorFromContextAttributeName", "kCTFontTraitsAttribute", "kCTFontWeightTrait",
};
_Static_assert(sizeof(aon_do) == sizeof(aon_names) / sizeof(aon_names[0]) * sizeof(void *), "a name for each");

static bool
aon_find(void)
{
	void **at = (void **)&aon_do;

	for (unsigned i = 0; i < sizeof(aon_names) / sizeof(aon_names[0]); i++) {
		if ((at[i] = dlsym(RTLD_DEFAULT, aon_names[i])) == NULL) {
			os_log(log_handle, "always on: no %{public}s", aon_names[i]);
			return false;
		}
	}
	return true;
}

/* The system's font in a weight: -1 the thinnest, 0 regular, 1 the heaviest. */
static void *
aon_font(double size, double weight)
{
	void *font = aon_do.font(2 /* the system's */, size, NULL), *thin = NULL;
	CFNumberRef number = CFNumberCreate(NULL, kCFNumberDoubleType, &weight);
	const void *trait_key = *aon_do.k_weight, *trait = number, *key = *aon_do.k_traits;
	CFDictionaryRef traits = number != NULL ? CFDictionaryCreate(NULL, &trait_key, &trait, 1, &kCFTypeDictionaryKeyCallBacks,
	    &kCFTypeDictionaryValueCallBacks) : NULL;
	const void *value = traits;
	CFDictionaryRef attributes = traits != NULL ? CFDictionaryCreate(NULL, &key, &value, 1, &kCFTypeDictionaryKeyCallBacks,
	    &kCFTypeDictionaryValueCallBacks) : NULL;
	void *descriptor = attributes != NULL ? aon_do.descriptor(attributes) : NULL;

	if (font != NULL && descriptor != NULL) {
		thin = aon_do.with(font, size, NULL, descriptor);
	}
	if (descriptor != NULL) { CFRelease(descriptor); }
	if (attributes != NULL) { CFRelease(attributes); }
	if (traits != NULL) { CFRelease(traits); }
	if (number != NULL) { CFRelease(number); }
	if (thin != NULL && font != NULL) { CFRelease(font); }
	return thin != NULL ? thin : font;
}

/* One line in the middle of the picture, its feet `up' pixels above the picture's lower edge. */
static bool
aon_line(void *context, CFStringRef text, void *font, double width, double aside, double up, double grey)
{
	const void *keys[2] = { *aon_do.k_font, *aon_do.k_color }, *values[2] = { font, kCFBooleanTrue };
	CFDictionaryRef attributes = CFDictionaryCreate(NULL, keys, values, 2, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
	CFAttributedStringRef string = attributes != NULL ? CFAttributedStringCreate(NULL, text, attributes) : NULL;
	void *line = string != NULL ? aon_do.line(string) : NULL;

	if (line != NULL) {
		double ascent, descent, leading;
		const double wide = aon_do.bounds(line, &ascent, &descent, &leading);

		aon_do.fill(context, grey, 1);
		aon_do.position(context, (width - wide) / 2 + aside, up);
		aon_do.draw(line, context);
		CFRelease(line);
	}
	if (string != NULL) { CFRelease(string); }
	if (attributes != NULL) { CFRelease(attributes); }
	return line != NULL;
}

/* The moment in the words of the phone's language and region: a template's, without "AM" and "PM", as the lock screen has it. */
static CFStringRef
aon_words(CFAbsoluteTime now, CFStringRef template)
{
	CFLocaleRef locale = CFLocaleCopyCurrent();
	CFStringRef format = CFDateFormatterCreateDateFormatFromTemplate(NULL, template, 0, locale), said = NULL;
	CFDateFormatterRef writer = CFDateFormatterCreate(NULL, locale, kCFDateFormatterNoStyle, kCFDateFormatterNoStyle);
	CFMutableStringRef words = NULL;

	if (writer != NULL && format != NULL) {
		CFDateFormatterSetFormat(writer, format);
		CFDateFormatterSetProperty(writer, kCFDateFormatterAMSymbol, CFSTR(""));
		CFDateFormatterSetProperty(writer, kCFDateFormatterPMSymbol, CFSTR(""));
		said = CFDateFormatterCreateStringWithAbsoluteTime(NULL, writer, now);
	}
	if (said != NULL && (words = CFStringCreateMutableCopy(NULL, 0, said)) != NULL) {
		CFStringTrimWhitespace(words);
	}
	if (said != NULL) { CFRelease(said); }
	if (writer != NULL) { CFRelease(writer); }
	if (format != NULL) { CFRelease(format); }
	if (locale != NULL) { CFRelease(locale); }
	return words;
}

/* The picture's bytes, one for a pixel. The date's feet stand 90 rows below its upper edge, the time's 380. */
static bool
aon_draw(uint8_t *pixels, const struct aon_ask *ask)
{
	void *space = aon_do.grey();
	void *context = space != NULL ? aon_do.context(pixels, ask->width, AON_ROWS, 8, ask->width, space, 0) : NULL;
	const CFAbsoluteTime now = CFAbsoluteTimeGetCurrent();
	CFStringRef time = aon_words(now, CFSTR("jmm")), date = aon_words(now, CFSTR("EEEEdMMMM"));
	const double unit = ask->width / 1440.0;
	void *large = aon_font(330 * unit, -0.4), *small = aon_font(78 * unit, 0);
	bool well = context != NULL && time != NULL && date != NULL && large != NULL && small != NULL;

	if (well) {
		well = aon_line(context, date, small, ask->width, ask->move_x, AON_ROWS - 90, 0.65);
		well = aon_line(context, time, large, ask->width, ask->move_x, AON_ROWS - 380, 0.85) && well;
	}
	if (large != NULL) { CFRelease(large); }
	if (small != NULL) { CFRelease(small); }
	if (time != NULL) { CFRelease(time); }
	if (date != NULL) { CFRelease(date); }
	if (context != NULL) { CFRelease(context); }
	if (space != NULL) { CFRelease(space); }
	return well;
}

/* What the switch in Settings says; on when nobody has touched it, as on an iPhone. */
static bool
aon_switch(void)
{
	bool on = true;

	(void)CFPreferencesAppSynchronize(CFSTR("com.apple.springboard"));
	CFTypeRef value = CFPreferencesCopyAppValue(CFSTR("SBEnableAlwaysOn"), CFSTR("com.apple.springboard"));
	if (value != NULL) {
		on = CFGetTypeID(value) != CFBooleanGetTypeID() || CFBooleanGetValue((CFBooleanRef)value);
		CFRelease(value);
	}
	return on;
}

/* On the main thread: 1 when the phone is locked and not saving power. */
static void
aon_look(void *context)
{
	const Class app = objc_lookUpClass("UIApplication"), info = objc_lookUpClass("NSProcessInfo");
	const SEL shared = sel_registerName("sharedApplication"), locked = sel_registerName("isLocked");
	const SEL process = sel_registerName("processInfo"), saving = sel_registerName("isLowPowerModeEnabled");
	const id board = app != Nil ? TAPS_ASK(taps_id_fn, (id)app, "sharedApplication")((id)app, shared) : NULL;
	const id self = info != Nil ? TAPS_ASK(taps_id_fn, (id)info, "processInfo")((id)info, process) : NULL;

	*(int *)context = board != NULL && class_getInstanceMethod(object_getClass(board), locked) != NULL &&
	    TAPS_ASK(taps_bool_fn, board, "isLocked")(board, locked) &&
	    !(self != NULL && class_getInstanceMethod(object_getClass(self), saving) != NULL &&
	    TAPS_ASK(taps_bool_fn, self, "isLowPowerModeEnabled")(self, saving));
}

/* One question answered: a picture, or rows 0, "dark". 0, or errno. */
static int
aon_answer(const struct aon_ask *ask)
{
	const size_t pixels = (size_t)ask->width * AON_ROWS;
	int may = 0;

	if (ask->width == 0 || ask->width > AON_WIDTH_MOST) {
		return EINVAL;
	}
	if (aon_switch()) {
		dispatch_sync_f(dispatch_get_main_queue(), &may, aon_look);
	}
	struct aon_answer *answer = calloc(1, sizeof(*answer) + (may ? pixels : 0));
	if (answer == NULL) {
		return ENOMEM;
	}
	*answer = (struct aon_answer){ ask->number, ask->width, 0, 0 };
	if (may && aon_draw((uint8_t *)(answer + 1), ask)) {
		answer->rows = AON_ROWS;
		answer->top = (uint32_t)(AON_TOP + ask->move_y);
	}
	const int error = sysctlbyname(AON_NAME, NULL, NULL, answer, sizeof(*answer) + (answer->rows ? pixels : 0)) == 0 ? 0 : errno;
	free(answer);
	return error;
}

static void *
aon_main(void *unused)
{
	(void)unused;
	pthread_setname_np("b2l always on");
	if (!aon_find()) {
		return NULL;
	}
	for (unsigned said = 0;;) {
		struct aon_ask ask = { 0, 0, 0, 0 };
		size_t size = sizeof(ask);
		int error = 0;

		if (sysctlbyname(AON_NAME, &ask, &size, NULL, 0) != 0) {
			if (errno == EINTR) {
				continue;
			}
			os_log(log_handle, "always on: the kernel does not ask: %{public}d", errno);
			return NULL;
		}
		if (size == sizeof(ask) && ask.number != 0) {
			void *pool = objc_autoreleasePoolPush();
			error = aon_answer(&ask);
			objc_autoreleasePoolPop(pool);
		}
		if (error != 0 && error != ESTALE && said < AON_LINES) {        /* (stale: the display came on meanwhile) */
			said++;
			os_log(log_handle, "always on: question %{public}u not answered: %{public}d", ask.number, error);
		}
	}
}

/* ---- Settings ---- */

typedef id (*aon_updates_fn)(id self, SEL cmd, id specifiers, bool on, bool animated);
typedef id (*aon_row_fn)(id self, SEL cmd, id name);
static aon_updates_fn aon_updates_original;
static aon_row_fn aon_row_original;

static bool
aon_yes(id self, SEL cmd)
{
	(void)self;
	(void)cmd;
	return true;
}

/* The row in Display & Brightness asks for a phone whose display does it by itself: not that one. */
static id
aon_row(id self, SEL cmd, id name)
{
	const id row = aon_row_original(self, cmd, name);
	const SEL remove = sel_registerName("removePropertyForKey:");

	if (row != NULL && class_getInstanceMethod(object_getClass(row), remove) != NULL) {
		((void (*)(id, SEL, CFStringRef))class_getMethodImplementation(object_getClass(row), remove))(row, remove, CFSTR("requiredCapabilities"));
	}
	return row;
}

/* The page's other three rows are there while the switch is on: here never. */
static id
aon_updates(id self, SEL cmd, id specifiers, bool on, bool animated)
{
	(void)on;
	return aon_updates_original(self, cmd, specifiers, false, animated);
}

static Method
aon_method(Class c, const char *name, const char *types)
{
	Method m = c != Nil ? class_getInstanceMethod(c, sel_registerName(name)) : NULL;
	const char *has = m != NULL ? method_getTypeEncoding(m) : NULL;

	return has != NULL && strcmp(has, types) == 0 ? m : NULL;
}

static void
aon_settings(void *unused)
{
	(void)unused;
	if (dlopen("/System/Library/PrivateFrameworks/Settings/DisplayAndBrightnessSettings.framework/DisplayAndBrightnessSettings",
	    RTLD_NOW) == NULL) {
		return;
	}
	const Class page = objc_lookUpClass("DBSAlwaysOnViewController");
	Method show = aon_method(objc_lookUpClass("DBSSettingsController"), "shouldShowAlwaysOn", "B16@0:8");
	Method first = aon_method(page != Nil ? object_getClass((id)page) : Nil, "isAlwaysOnEnabledByDefault", "B16@0:8");
	Method rows = aon_method(page, "_updatesForSpecifiers:isAlwaysOnEnabled:animated:", "@32@0:8@16B24B28");

	Method row = aon_method(page != Nil ? object_getClass((id)page) : Nil, "alwaysOnSpecifierNamed:", "@24@0:8@16");

	if (show == NULL || first == NULL || rows == NULL || row == NULL) {
		os_log(log_handle, "always on: Settings' page is not as known (%{public}d %{public}d %{public}d %{public}d)", show != NULL, first != NULL,
		    rows != NULL, row != NULL);
		return;
	}
	aon_updates_original = (aon_updates_fn)method_getImplementation(rows);
	aon_row_original = (aon_row_fn)method_getImplementation(row);
	method_setImplementation(rows, (IMP)aon_updates);
	method_setImplementation(row, (IMP)aon_row);
	method_setImplementation(first, (IMP)aon_yes);
	method_setImplementation(show, (IMP)aon_yes);
}

static void
aon_install(const char *args)
{
	pthread_t thread;

	if (boot_number(args, "b2l_always_on", 1) != 1) {
		return;
	}
	if (strcmp(getprogname(), "Preferences") == 0) {
		dispatch_async_f(dispatch_get_main_queue(), NULL, aon_settings);
	} else if (strcmp(getprogname(), "SpringBoard") == 0 && pthread_create(&thread, NULL, aon_main, NULL) == 0) {
		pthread_detach(thread);
	}
}
#endif
