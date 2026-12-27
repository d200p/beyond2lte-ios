// SPDX-License-Identifier: BSD-2-Clause
/*
 * Round 170, a diagnosis: four rows of Settings have an empty icon (docs/what-remains.md, "The empty icons"), and iOS's icon
 * service says nothing while it draws them. This says, inside that service and nowhere else, what each icon was made of: the symbol
 * it asked for, the layers of it, the picture at the end, and of each how many of 16 x 16 points have anything on them. Nothing
 * is changed: iOS's own answer is given back as it came. To be taken out when the reason is known.
 *
 * Used by b2l-metal.c, which the service loads for its Metal device; its say() writes to the kernel's log.
 */
#ifndef B2L_ICON_WATCH_H
#define B2L_ICON_WATCH_H

#define ICON_ASK(t, object, name) ((t)class_getMethodImplementation(object_getClass(object), sel_registerName(name)))
#define ICON_GOOD_LINES  60
#define ICON_EMPTY_LINES 160

struct icon_rect { double x, y, width, height; };
typedef id (*icon_id_fn)(id self, SEL cmd);
typedef const void *(*icon_picture_fn)(id self, SEL cmd);
typedef const char *(*icon_text_fn)(id self, SEL cmd);
typedef unsigned long (*icon_number_fn)(id self, SEL cmd);
typedef double (*icon_double_fn)(id self, SEL cmd);
typedef id (*icon_at_fn)(id self, SEL cmd, unsigned long index);
typedef id (*icon_with_fn)(id self, SEL cmd, id object);
typedef id (*icon_whole_fn)(id self, SEL cmd, id *identifiers);

static bool
icon_has(id object, const char *name)
{
	return object != NULL && class_getInstanceMethod(object_getClass(object), sel_registerName(name)) != NULL;
}

/* A string of iOS's, or what an object says of itself. */
static const char *
icon_words(id object, const char *name)
{
	id text = icon_has(object, name) ? ICON_ASK(icon_id_fn, object, name)(object, sel_registerName(name)) : NULL;
	const char *words = icon_has(text, "UTF8String") ? ICON_ASK(icon_text_fn, text, "UTF8String")(text, sel_registerName("UTF8String")) : NULL;

	return words != NULL ? words : "?";
}

/* How many of 256 points of a picture have something on them; -1: no picture, -2: it cannot be looked at. */
static int
icon_covered(const void *picture)
{
	void *(*space_of)(void) = (void *(*)(void))dlsym(RTLD_DEFAULT, "CGColorSpaceCreateDeviceRGB");
	void *(*paper)(void *, size_t, size_t, size_t, size_t, void *, uint32_t) =
	    (void *(*)(void *, size_t, size_t, size_t, size_t, void *, uint32_t))dlsym(RTLD_DEFAULT, "CGBitmapContextCreate");
	void (*draw)(void *, struct icon_rect, const void *) = (void (*)(void *, struct icon_rect, const void *))dlsym(RTLD_DEFAULT, "CGContextDrawImage");
	void (*let_go)(void *) = (void (*)(void *))dlsym(RTLD_DEFAULT, "CFRelease");
	unsigned long (*kind_of)(const void *) = (unsigned long (*)(const void *))dlsym(RTLD_DEFAULT, "CFGetTypeID");
	unsigned long (*picture_kind)(void) = (unsigned long (*)(void))dlsym(RTLD_DEFAULT, "CGImageGetTypeID");
	uint8_t points[16 * 16 * 4] = { 0 };
	int covered = 0;

	if (picture == NULL) {
		return -1;
	}
	if (space_of == NULL || paper == NULL || draw == NULL || let_go == NULL || kind_of == NULL || picture_kind == NULL ||
	    kind_of(picture) != picture_kind()) {   /* another kind of object is not to be drawn */
		return -2;
	}
	void *space = space_of(), *on = space != NULL ? paper(points, 16, 16, 8, 64, space, 1 /* alpha last, multiplied in */) : NULL;
	if (on != NULL) {
		draw(on, (struct icon_rect){ 0, 0, 16, 16 }, picture);
		let_go(on);
	}
	if (space != NULL) {
		let_go(space);
	}
	for (unsigned i = 3; i < sizeof(points); i += 4) {
		covered += points[i] > 8;
	}
	return on != NULL ? covered : -2;
}

static int
icon_covered_of(id object)
{
	const char *name = icon_has(object, "CGImage") ? "CGImage" : "image";

	return icon_has(object, name) ? icon_covered(ICON_ASK(icon_picture_fn, object, name)(object, sel_registerName(name))) : -1;
}

/* Every empty one, and enough of the others to compare with. */
static bool
icon_worth(bool empty)
{
	static atomic_uint said[2];

	return atomic_fetch_add(&said[empty], 1) < (empty ? ICON_EMPTY_LINES : ICON_GOOD_LINES);
}

static icon_with_fn icon_symbol_was, icon_layers_was;
static icon_whole_fn icon_whole_was;

static unsigned long
icon_way(id descriptor)
{
	return icon_has(descriptor, "renderingMode") ? ICON_ASK(icon_number_fn, descriptor, "renderingMode")(descriptor, sel_registerName("renderingMode")) : 99;
}

static id
icon_symbol(id self, SEL cmd, id descriptor)
{
	id image = icon_symbol_was(self, cmd, descriptor);
	const int covered = icon_covered_of(image);

	if (icon_worth(covered <= 0)) {
		say("ICONS: symbol %.60s, way %lu: %s, %d of 256 points", icon_words(self, "name"), icon_way(descriptor),
		    image != NULL ? class_getName(object_getClass(image)) : "none", covered);
	}
	return image;
}

static id
icon_layers(id self, SEL cmd, id descriptor)
{
	id stack = icon_layers_was(self, cmd, descriptor);
	id layers = icon_has(stack, "layers") ? ICON_ASK(icon_id_fn, stack, "layers")(stack, sel_registerName("layers")) : NULL;
	const unsigned long count = icon_has(layers, "count") ? ICON_ASK(icon_number_fn, layers, "count")(layers, sel_registerName("count")) : 0;
	char text[160] = "";
	bool empty = count == 0;

	for (unsigned long i = 0; i < count && i < 5; i++) {
		id layer = ICON_ASK(icon_at_fn, layers, "objectAtIndex:")(layers, sel_registerName("objectAtIndex:"), i);
		const double seen = icon_has(layer, "opacity") ? ICON_ASK(icon_double_fn, layer, "opacity")(layer, sel_registerName("opacity")) : -1;
		const int covered = icon_covered_of(layer);
		const size_t used = strlen(text);

		empty = empty || covered <= 0 || seen == 0;
		snprintf(text + used, sizeof(text) - used, " %.24s %d (%d%%)", class_getName(object_getClass(layer)), covered, (int)(100 * seen));
	}
	if (icon_worth(empty)) {
		say("ICONS: symbol %.60s, way %lu, in %lu layers:%s", icon_words(self, "name"), icon_way(descriptor), count, text);
	}
	return stack;
}

static id
icon_whole(id self, SEL cmd, id *identifiers)
{
	id icon = icon_has(self, "icon") ? ICON_ASK(icon_id_fn, self, "icon")(self, sel_registerName("icon")) : NULL;
	id image = icon_whole_was(self, cmd, identifiers);
	const int covered = icon_covered_of(image);

	if (icon_worth(covered <= 0)) {
		say("ICONS: drawn, %d of 256 points: %.140s", covered, icon_words(icon, "description"));
	}
	return image;
}

/* Once, in the service. */
static void
icon_watch(void)
{
	static const struct {
		const char *class_name, *method;
		IMP with;
		IMP *was;
	} places[] = {
		{ "IFSymbol", "imageForGraphicSymbolDescriptor:", (IMP)icon_symbol, (IMP *)&icon_symbol_was },
		{ "IFSymbol", "_iconStackForGraphicSymbolDescriptor:", (IMP)icon_layers, (IMP *)&icon_layers_was },
		{ "ISGenerationRequest", "generateImageReturningRecordIdentifiers:", (IMP)icon_whole, (IMP *)&icon_whole_was },
	};
	static atomic_flag begun = ATOMIC_FLAG_INIT;
	unsigned found = 0;

	if (atomic_flag_test_and_set(&begun)) {
		return;
	}
	for (unsigned i = 0; i < sizeof(places) / sizeof(places[0]); i++) {
		Class c = objc_lookUpClass(places[i].class_name);
		Method m = c != Nil ? class_getInstanceMethod(c, sel_registerName(places[i].method)) : NULL;

		if (m == NULL || m == class_getInstanceMethod(class_getSuperclass(c), sel_registerName(places[i].method))) {
			continue;
		}
		*places[i].was = method_getImplementation(m);
		method_setImplementation(m, places[i].with);
		found++;
	}
	say("ICONS: what each icon is made of is said from here on (%u of 3 places)", found);
}
#endif /* B2L_ICON_WATCH_H */
