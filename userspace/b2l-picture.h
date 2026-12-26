// SPDX-License-Identifier: BSD-2-Clause
/*
 * Round 162: the picture of an app that opens, unpacked on another processor.
 *
 * While an app starts, SpringBoard shows the picture kept from the last time
 * (SBFullscreenZoomView). An iPhone has it in the GPU's own blocks, or as a JPEG
 * that a chip unpacks when the file is read (SplashBoard asks CMPhoto for a surface).
 * Here there is neither: the file was read, and Core Animation unpacked it on the
 * main thread at the end of the same transaction, just before the first picture of
 * the animation went out. Boot 176: 203 ms without a new picture at each start of an
 * app, and the 313 page faults of that time are such a picture (780, where it was a
 * PNG, and 230 to 290 ms).
 *
 * The view asks for its image a good 100 ms before that, with one method that
 * nothing else in SpringBoard calls (its option is 1; the switcher asks another
 * way, on a queue of its own). The answer becomes an image on a surface that is
 * still empty, and another processor draws the picture into it while the main
 * thread makes the window. Just before the transaction is sent ("pre-commit", after
 * the layers are prepared: a surface is passed on, not read) the main thread makes
 * sure that it is done: it waits, or draws it itself when nobody has begun. So a
 * half drawn picture is never shown, and nothing takes longer than before.
 *
 * Whatever is not as expected leaves Apple's image as it is. b2l_sb_picture=0 in
 * the boot arguments turns it off.
 */
#ifndef B2L_PICTURE_H
#define B2L_PICTURE_H

#define PICTURE_LEAST (1u << 18)        /* pixels: below it is not worth it */
#define PICTURE_MOST (1u << 25)
#define PICTURE_BGRA 0x42475241
#define PICTURE_BGRA_CONTEXT 0x2002     /* 32 bits little-endian, alpha first and premultiplied */
#define PICTURE_PRE_COMMIT 1            /* CATransaction's phase */
#define PICTURE_PATIENCE_NS 1000000000ll
#define PICTURE_LINES 12

struct picture_box {
	double x, y, w, h;
};
/* CoreGraphics and IOSurface, which this library does not load: SpringBoard has them */
static struct picture_calls {
	size_t (*width)(void *image);
	size_t (*height)(void *image);
	size_t (*depth)(void *image);
	void *(*space)(void *image);
	int (*model)(void *space);
	void *(*named)(CFStringRef name);
	CFTypeRef (*list)(void *space);
	void *(*context)(void *base, size_t w, size_t h, size_t depth, size_t row, void *space, unsigned kind);
	void (*blend)(void *context, int mode);
	void (*quality)(void *context, int quality);
	void (*color)(void *context, double r, double g, double b, double a);
	void (*fill)(void *context, struct picture_box box);
	void (*draw)(void *context, struct picture_box box, void *image);
	void *(*surface)(CFDictionaryRef of);
	int (*lock)(void *surface, unsigned options, unsigned *seed);
	int (*unlock)(void *surface, unsigned options, unsigned *seed);
	void *(*base)(void *surface);
	size_t (*row)(void *surface);
	void (*set)(void *surface, CFStringRef key, CFTypeRef value);
	id (*autorelease)(id object);
} picture_do;
static const char *const picture_names[] = {
	"CGImageGetWidth", "CGImageGetHeight", "CGImageGetBitsPerComponent", "CGImageGetColorSpace", "CGColorSpaceGetModel",
	"CGColorSpaceCreateWithName", "CGColorSpaceCopyPropertyList", "CGBitmapContextCreate", "CGContextSetBlendMode",
	"CGContextSetInterpolationQuality", "CGContextSetRGBFillColor", "CGContextFillRect", "CGContextDrawImage",
	"IOSurfaceCreate", "IOSurfaceLock", "IOSurfaceUnlock", "IOSurfaceGetBaseAddress", "IOSurfaceGetBytesPerRow",
	"IOSurfaceSetValue", "objc_autorelease",
};
_Static_assert(sizeof(picture_do) == sizeof(picture_names) / sizeof(picture_names[0]) * sizeof(void *), "a name for each");

struct picture {
	int begun;                      /* whoever turns it draws */
	int owners;                     /* the main thread's handler and the queue's job */
	dispatch_semaphore_t done;
	void *image, *surface, *context;
	double w, h;
	bool opaque;
	uint64_t took;
};

typedef id (*picture_fn)(id self, SEL cmd, long orientation, unsigned long options);
static picture_fn picture_original;
static SEL picture_sel_cgimage, picture_sel_scale, picture_sel_turned, picture_sel_opaque, picture_sel_alloc, picture_sel_init, picture_sel_handler;
static Class picture_transaction, picture_uiimage;

/* a method of an object, of type t */
#define PICTURE_ASK(t, object, sel) ((t)class_getMethodImplementation(object_getClass(object), (sel)))

static void
picture_put(struct picture *p)
{
	if (__atomic_sub_fetch(&p->owners, 1, __ATOMIC_ACQ_REL) == 0) {
		dispatch_release(p->done);
		CFRelease(p->surface);
		free(p);
	}
}

static void
picture_draw(struct picture *p)
{
	const struct picture_box all = { 0, 0, p->w, p->h };
	const uint64_t began = now_ns();

	if (p->opaque) {                /* as the view does, which puts black behind it */
		picture_do.color(p->context, 0, 0, 0, 1);
		picture_do.fill(p->context, all);
	} else {
		picture_do.blend(p->context, 17);       /* copy */
	}
	picture_do.quality(p->context, 1);              /* pixel by pixel */
	picture_do.draw(p->context, all, p->image);
	CFRelease(p->context);
	picture_do.unlock(p->surface, 0, NULL);
	CFRelease(p->image);
	p->took = now_ns() - began;
}

static void
picture_job(void *context)
{
	struct picture *p = (struct picture *)context;

	if (__atomic_exchange_n(&p->begun, 1, __ATOMIC_ACQ_REL) == 0) {
		picture_draw(p);
		dispatch_semaphore_signal(p->done);
	}
	picture_put(p);
}

/* The main thread, just before the picture goes out. */
static void
picture_ready(struct picture *p)
{
	static unsigned told;
	const uint64_t from = now_ns();
	const bool alone = __atomic_exchange_n(&p->begun, 1, __ATOMIC_ACQ_REL) == 0;
	bool late = false;

	if (alone) {
		picture_draw(p);
	} else {
		late = dispatch_semaphore_wait(p->done, dispatch_time(DISPATCH_TIME_NOW, PICTURE_PATIENCE_NS)) != 0;
	}
	if (told < PICTURE_LINES || late) {
		char line[200];

		told++;
		snprintf(line, sizeof(line), "B2L SB PICTURE: an app's picture of %ux%u %s in %llu us, SpringBoard's main thread %s %llu us\n",
		    (unsigned)p->w, (unsigned)p->h, late ? "is not unpacked" : "unpacked", late ? 0 : (unsigned long long)(p->took / 1000),
		    alone ? "did it itself:" : "waited for it", (unsigned long long)((now_ns() - from) / 1000));
		console_line(line);
	}
	picture_put(p);
}

/* An empty surface as large as the image, in its colors, and a context to draw in it. */
static bool
picture_make(struct picture *p, void *image)
{
	const CFStringRef keys[] = {
		CFSTR("IOSurfaceWidth"), CFSTR("IOSurfaceHeight"), CFSTR("IOSurfaceBytesPerElement"), CFSTR("IOSurfaceBytesPerRow"),
		CFSTR("IOSurfacePixelFormat"),
	};
	const size_t w = picture_do.width(image), h = picture_do.height(image);
	void *space = picture_do.space(image);

	if (w == 0 || h == 0 || w > 16384 || h > 16384 || w * h < PICTURE_LEAST || w * h > PICTURE_MOST || space == NULL ||
	    picture_do.depth(image) > 8) {
		return false;
	}
	const long numbers[] = { (long)w, (long)h, 4, (long)((w * 4 + 63) & ~(size_t)63), PICTURE_BGRA };
	CFMutableDictionaryRef of = CFDictionaryCreateMutable(kCFAllocatorDefault, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
	for (unsigned i = 0; of != NULL && i < sizeof(numbers) / sizeof(numbers[0]); i++) {
		CFNumberRef number = CFNumberCreate(kCFAllocatorDefault, kCFNumberLongType, &numbers[i]);
		if (number != NULL) {
			CFDictionarySetValue(of, keys[i], number);
			CFRelease(number);
		}
	}
	p->surface = of != NULL ? picture_do.surface(of) : NULL;
	if (of != NULL) {
		CFRelease(of);
	}
	if (p->surface == NULL) {
		return false;
	}
	/* gray, or a table of colors: drawn as sRGB */
	void *ours = picture_do.model(space) == 1 ? (void *)CFRetain(space) : picture_do.named(CFSTR("kCGColorSpaceSRGB"));
	CFTypeRef list = ours != NULL ? picture_do.list(ours) : NULL;
	if (list != NULL && picture_do.lock(p->surface, 0, NULL) == 0) {
		void *base = picture_do.base(p->surface);
		const size_t row = picture_do.row(p->surface);

		p->context = base != NULL && row >= w * 4 ? picture_do.context(base, w, h, 8, row, ours, PICTURE_BGRA_CONTEXT) : NULL;
		if (p->context != NULL) {
			picture_do.set(p->surface, CFSTR("IOSurfaceColorSpace"), list);
		} else {
			picture_do.unlock(p->surface, 0, NULL);
		}
	}
	if (list != NULL) {
		CFRelease(list);
	}
	if (ours != NULL) {
		CFRelease(ours);
	}
	if (p->context == NULL) {
		CFRelease(p->surface);
		p->surface = NULL;
		return false;
	}
	p->w = (double)w;
	p->h = (double)h;
	p->image = (void *)CFRetain(image);
	return true;
}

/* The image the view gets in place of `image`; NULL: it stays. */
static id
picture_behind(id snapshot, id image)
{
	void *picture = PICTURE_ASK(void *(*)(id, SEL), image, picture_sel_cgimage)(image, picture_sel_cgimage);
	struct picture *p = picture != NULL ? calloc(1, sizeof(*p)) : NULL;

	if (p == NULL || !picture_make(p, picture)) {
		free(p);
		return NULL;
	}
	const double scale = PICTURE_ASK(double (*)(id, SEL), image, picture_sel_scale)(image, picture_sel_scale);
	const long turned = PICTURE_ASK(long (*)(id, SEL), image, picture_sel_turned)(image, picture_sel_turned);
	p->opaque = PICTURE_ASK(bool (*)(id, SEL), snapshot, picture_sel_opaque)(snapshot, picture_sel_opaque);
	p->done = dispatch_semaphore_create(0);
	p->owners = 2;
	id made = PICTURE_ASK(id (*)(id, SEL), (id)picture_uiimage, picture_sel_alloc)((id)picture_uiimage, picture_sel_alloc);
	if (made != NULL) {
		made = PICTURE_ASK(id (*)(id, SEL, void *, double, long), made, picture_sel_init)(made, picture_sel_init, p->surface, scale, turned);
	}
	if (made == NULL || !PICTURE_ASK(bool (*)(id, SEL, void (^)(void), int), (id)picture_transaction, picture_sel_handler)((id)picture_transaction,
	    picture_sel_handler, ^{
		picture_ready(p);
	}, PICTURE_PRE_COMMIT)) {
		/* nobody will wait for it (or there is no image after all): drawn at once */
		p->begun = 1;
		picture_draw(p);
		picture_put(p);
		picture_put(p);
		return made != NULL ? picture_do.autorelease(made) : NULL;
	}
	dispatch_async_f(dispatch_get_global_queue(QOS_CLASS_USER_INTERACTIVE, 0), p, picture_job);
	return picture_do.autorelease(made);
}

static id
picture_for(id self, SEL cmd, long orientation, unsigned long options)
{
	id image = picture_original(self, cmd, orientation, options);

	if (image != NULL && options == 1 && pthread_main_np() != 0) {
		id ours = picture_behind(self, image);
		image = ours != NULL ? ours : image;
	}
	return image;
}

static bool
picture_known(Method m, const char *types)
{
	const char *are = m != NULL ? method_getTypeEncoding(m) : NULL;
	return are != NULL && strcmp(are, types) == 0;
}

static void
picture_install(const char *args)
{
	if (strcmp(getprogname(), "SpringBoard") != 0 || boot_number(args, "b2l_sb_picture", 1) != 1) {
		return;
	}
	Class snapshot = objc_lookUpClass("XBApplicationSnapshot");
	bool known = true;

	picture_transaction = objc_lookUpClass("CATransaction");
	picture_uiimage = objc_lookUpClass("UIImage");
	picture_sel_cgimage = sel_registerName("CGImage");
	picture_sel_scale = sel_registerName("scale");
	picture_sel_turned = sel_registerName("imageOrientation");
	picture_sel_opaque = sel_registerName("isImageOpaque");
	picture_sel_alloc = sel_registerName("alloc");
	picture_sel_init = sel_registerName("_initWithIOSurface:scale:orientation:");
	picture_sel_handler = sel_registerName("addCommitHandler:forPhase:");
	for (unsigned i = 0; i < sizeof(picture_names) / sizeof(picture_names[0]); i++) {
		void *found = dlsym(RTLD_DEFAULT, picture_names[i]);
		memcpy((char *)&picture_do + i * sizeof(found), &found, sizeof(found));
		known = known && found != NULL;
	}
	Method image = snapshot != Nil ? class_getInstanceMethod(snapshot, sel_registerName("imageForInterfaceOrientation:generationOptions:")) : NULL;
	Method opaque = snapshot != Nil ? class_getInstanceMethod(snapshot, picture_sel_opaque) : NULL;
	Method init = picture_uiimage != Nil ? class_getInstanceMethod(picture_uiimage, picture_sel_init) : NULL;
	Method handler = picture_transaction != Nil ? class_getInstanceMethod(object_getClass((id)picture_transaction), picture_sel_handler) : NULL;
	if (!known || !picture_known(image, "@32@0:8q16Q24") || !picture_known(opaque, "B16@0:8") ||
	    !picture_known(init, "@40@0:8^{__IOSurface=}16d24q32") || !picture_known(handler, "B28@0:8@?16i24")) {
		console_line("B2L SB PICTURE: SpringBoard's methods are not as known: an app's picture is unpacked as before\n");
		return;
	}
	picture_original = (picture_fn)method_getImplementation(image);
	method_setImplementation(image, (IMP)picture_for);
	console_line("B2L SB PICTURE: the picture of an app that opens is unpacked on another processor (b2l_sb_picture)\n");
}

#endif
