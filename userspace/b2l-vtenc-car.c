/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * S10 port, rounds 146 and 147: the encoder of CarPlay's picture.
 *
 * Boot 153, the first CarPlay session that stayed up: the car showed one picture for each time CarPlay was entered and
 * nothing after it. iOS's log: every frame after the first came back from the encoder marked as thrown away, 30 a second.
 * AirPlay's virtual display (MediaToolbox) asks for the codec 'ftvc', which is not a format but a choice of encoder:
 * VideoProcessing's for FaceTime, made for Apple's hardware encoder, which it opens itself. Here it finds only the software
 * one, which refuses a dozen of the things it asks for (long-term references, its own table of frames, maps of the
 * quality), and then lets nothing through. What it sends when it works is plain H.264.
 *
 * VideoToolbox takes the encoder with the highest rating among those of a codec. So in airplayd one more is registered for
 * 'ftvc', with a higher one: it makes, through VideoToolbox's own function, the encoder iOS has for plain H.264
 * (H264SW.videocodec), without FaceTime's in between, and tells it the average rate, which CarPlay does not give.
 * FaceTime's stays registered behind it and is taken if this one cannot be made.
 *
 * Round 147, boot 155: with that alone the car showed nothing at all. The virtual display does not bring its own pictures:
 * it takes them from the compression session's pool, gives each to backboardd to draw in, and gets it back to encode. For
 * that a picture must be an IOSurface, memory two programs can share. What the pool makes follows from two lists put
 * together, the client's (here only the pixel format) and the encoder's. FaceTime's encoder asks for IOSurfaces; the plain
 * one asks for a format, a size and a border and says nothing of them, so its pictures were plain memory. MediaToolbox
 * looks for the IOSurface in each, finds none and answers backboardd with an error: 1241 times in boot 155, "submitted 0
 * frames" at the end of every session.
 *
 * So what VideoToolbox is given is an object of this file's in front of the plain encoder: every call goes on to it
 * unchanged, and when a session starts, the same list the plain encoder has just given is given again with IOSurfaces
 * asked for. The last list given counts (VideoToolbox makes the pool again when it changes).
 *
 * Round 148, boot 156: the first picture given to it ended the process, three times in videocodecd, where it is tried. The
 * function that takes a picture was written here with the session as its second argument, as the one that starts has it. It
 * has none: VideoToolbox calls it with (encoder, frame, picture, time, duration, options, flags), and so does the plain
 * encoder read it (both read in iOS 27.2.1). One place further on, the options, none, were read as the duration.
 *
 * Round 149, boot 158: every call right, every picture one that can be shared, and the car still showed nothing. The plain
 * encoder looks ahead: it gives the first picture back when it has seen some of the next ones. The virtual display lets two
 * pictures be inside the encoder and throws the third away ("number of encoder pending frames (2) is at the limit (2)"), so
 * each waited for the other: 2 encoded, 0 sent, in both sessions. None of the encoder's properties takes the looking ahead
 * away (RealTime is only its threads' priority), but its own function that ends a stream gives back all it holds and goes on
 * with the next picture as before. It is called after every picture: one goes in, one comes out.
 *
 * Round 151: CarPlay runs, and the plain encoder takes two and a half to three of the processor's cores for it. The block
 * that decodes encodes too now (bsd/dev/b2l_mfc_enc.c), and the pictures go there (b2l-vtenc-hw.c). The plain encoder is made
 * and started all the same: it keeps the client's settings, answers for them, and takes the pictures over, with a key one
 * first, as soon as the block refuses one. Films go the same way: the same object is registered for 'avc1' in cameracaptured
 * and videocodecd, in front of the plain encoder that is registered for it there. The one that is made behind it is found by
 * asking for 'avc1' again, so while this thread is making one it does not offer itself. CarPlay's two needs (an average rate,
 * each picture given back at once) are CarPlay's alone: an app's film is left as the app and iOS have it.
 *
 * Round 177: and for 'hvc1', in front of iOS's software HEVC encoder, in the same two programs: the camera's films are HEVC. The
 * list that asks for pictures is left as that encoder gives it (it takes ten bits and one plane too, which the block does not):
 * a picture that is no IOSurface is then its own (an app's come from a pool VideoToolbox makes of IOSurfaces). Photographs come
 * to it by other functions of its table (tiles), or as pictures that are all key ones, and go through here untouched.
 */
#include <CoreFoundation/CoreFoundation.h>
#include <CoreMedia/CMTime.h>
#include <dlfcn.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/sysctl.h>
#include "b2l_vtenc_car.h"
#include "b2l_vtenc_hw.h"

struct b2l_car_state b2l_car_state = { -1, -1, -1, 0, -1 };

static struct b2l_car_calls car;
static pthread_key_t making;                    /* set in a thread that is making an encoder */
static bool making_made;

/* the object's own part: the plain encoder behind it, and that one's functions */
struct front {
	void *plain;
	const struct b2l_car_base *base;
	const struct b2l_car_class *own;
	void *session;
	struct b2l_hw *hw;                      /* the block's session, while it takes the pictures */
	int width, height;
	bool tried;                             /* the block was asked */
	bool changed;                           /* atomic: a setting was given since the last picture */
	const void *unknown;                    /* atomic, held: the first setting that the plain encoder has not (set_property) */
	bool carplay, hevc;
};

static inline struct front *
front(void *encoder)
{
	return car.storage(encoder);
}

/* an address out of a table iOS made: where they are signed the signature is left off, as every call of this library is a
 * plain one */
static inline uintptr_t
bare(const void *address)
{
#ifdef __arm64__
	return (uintptr_t)address & 0x00007fffffffffffull;
#else
	return (uintptr_t)address;
#endif
}

/* The list of the plain encoder (H264SW.videocodec, iOS 27.2.1) and IOSurfaces. NULL: no memory for it. */
struct dimensions { int32_t width, height; };
static CFDictionaryRef
attributes(struct dimensions size)
{
	static const int32_t formats[3] = { 0x34323076, 0x34323066, 0x79757632 };      /* '420v', '420f', 'yuv2' */
	const int32_t sizes[4] = { size.width, size.height, -size.width & 15, -size.height & 15 };
	CFNumberRef format[3] = { NULL, NULL, NULL };
	CFArrayRef list = NULL;
	CFDictionaryRef none = NULL, all = NULL;
	const void *values[6] = { NULL, NULL, NULL, NULL, NULL, NULL };
	const void *keys[6] = { CFSTR("PixelFormatType"), CFSTR("IOSurfaceProperties"), CFSTR("Width"), CFSTR("Height"),
	    CFSTR("ExtendedPixelsRight"), CFSTR("ExtendedPixelsBottom") };
	int whole = 1;

	for (int i = 0; i < 3; i++) {
		format[i] = CFNumberCreate(NULL, kCFNumberSInt32Type, &formats[i]);
		whole = whole && format[i] != NULL;
	}
	if (whole) {
		list = CFArrayCreate(NULL, (const void **)format, 3, &kCFTypeArrayCallBacks);
	}
	none = CFDictionaryCreate(NULL, NULL, NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
	values[0] = list;
	values[1] = none;
	for (int i = 0; i < 4; i++) {
		values[2 + i] = CFNumberCreate(NULL, kCFNumberSInt32Type, &sizes[i]);
	}
	for (int i = 0; i < 6; i++) {
		whole = whole && values[i] != NULL;
	}
	if (whole) {
		all = CFDictionaryCreate(NULL, keys, values, 6, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
	}
	for (int i = 0; i < 6; i++) {
		if (values[i] != NULL) {
			CFRelease(values[i]);
		}
	}
	for (int i = 0; i < 3; i++) {
		if (format[i] != NULL) {
			CFRelease(format[i]);
		}
	}
	return all;
}

/* ---- the block ---- */

static int
plain_property(void *from, CFStringRef key, void *value)
{
	const struct front *f = from;

	return f->base->copy_property == NULL ? -1 :
	    ((int (*)(void *, const void *, const void *, void *))bare(f->base->copy_property))(f->plain, key, NULL, value);
}

static void
block_over(struct front *f)
{
	if (f->hw != NULL) {
		b2l_hw_close(f->hw);
		f->hw = NULL;
	}
}

/* at the first picture: every setting is there by now */
static void
block_asked(struct front *f, void *picture)
{
	char why[200], line[300];

	f->tried = true;
	__atomic_store_n(&f->changed, false, __ATOMIC_RELEASE);
	f->hw = (f->hevc ? b2l_hw_open_hevc : b2l_hw_open)(f->session, f->width, f->height, picture, plain_property, f, why, sizeof(why));
	b2l_car_state.block = f->hw != NULL;
	snprintf(line, sizeof(line), "%s, %d x %d, %s: %s", f->carplay ? "the car's picture" : f->hevc ? "a film (HEVC)" : "a film", f->width, f->height,
	    f->hw != NULL ? "goes to the phone's video block" : "stays with iOS's encoder", why);
	b2l_car_say(line);
}

/* ---- the encoder's own functions ---- */

static int
start(void *encoder, void *session, struct dimensions size, const void *options)
{
	struct front *f = front(encoder);
	int status = ((int (*)(void *, void *, struct dimensions, const void *))bare(f->own->slot[B2L_CAR_START]))
	    (f->plain, session, size, options);
	int shared = -1;
	char line[200];

	if (status == 0 && !f->hevc) {
		CFDictionaryRef list = attributes(size);
		if (list != NULL) {
			shared = car.set_attributes(session, list);
			CFRelease(list);
		}
	}
	b2l_car_state.shared = shared;
	block_over(f);
	f->session = session;
	f->width = size.width;
	f->height = size.height;
	f->tried = status != 0;
	snprintf(line, sizeof(line), "the encoder starts, %d x %d: %d; its pictures asked for as IOSurfaces: %d (0 is done)",
	    (int)size.width, (int)size.height, status, shared);
	b2l_car_say(line);
	return status;
}

/* the two with a time in them, which not every processor passes in registers */
static int
frame(void *encoder, void *which, void *picture, CMTime time, CMTime duration, const void *options, uint32_t *flags)
{
	struct front *f = front(encoder);
	int status;

	if (!f->tried) {
		block_asked(f, picture);
	}
	if (f->hw != NULL) {
		char why[200], line[300];

		status = b2l_hw_frame(f->hw, which, picture, time, duration, options, flags,
		    __atomic_exchange_n(&f->changed, false, __ATOMIC_ACQ_REL), why, sizeof(why));
		if (status != B2L_HW_NOT) {
			return status;
		}
		block_over(f);
		b2l_car_state.block = 0;
		snprintf(line, sizeof(line), "the phone's video block gives up, iOS's encoder goes on: %s", why);
		b2l_car_say(line);
	}
	status = ((int (*)(void *, void *, void *, CMTime, CMTime, const void *, uint32_t *))
	    bare(f->own->slot[B2L_CAR_FRAME]))(f->plain, which, picture, time, duration, options, flags);

	if (status == 0 && f->carplay) {
		/* and out again at once; when that fails the picture is still in there, as it was before this */
		int kept = ((int (*)(void *, CMTime))bare(f->own->slot[B2L_CAR_END]))(f->plain, time);
		if (kept != 0 && b2l_car_state.kept == 0) {
			char line[120];
			b2l_car_state.kept = kept;
			snprintf(line, sizeof(line), "the car's encoder does not give a picture back at once: %d", kept);
			b2l_car_say(line);
		}
	}
	return status;
}

static int
end(void *encoder, CMTime until)
{
	struct front *f = front(encoder);

	if (f->hw != NULL) {
		return 0;                       /* the block keeps no picture, and the plain encoder has none */
	}
	return ((int (*)(void *, CMTime))bare(f->own->slot[B2L_CAR_END]))(f->plain, until);
}

/* the others as they come: eight registers of whole numbers and addresses (none has more, none has a fraction) */
#define WORDS uintptr_t b, uintptr_t c, uintptr_t d, uintptr_t e, uintptr_t g, uintptr_t h, uintptr_t i
typedef uintptr_t (*any_fn)(void *, WORDS);
#define PASS(n) \
	static uintptr_t \
	pass##n(void *encoder, WORDS) \
	{ \
		struct front *f = front(encoder); \
		__atomic_store_n(&f->changed, true, __ATOMIC_RELEASE); \
		return ((any_fn)bare(f->own->slot[n]))(f->plain, b, c, d, e, g, h, i); \
	}
PASS(3) PASS(4) PASS(5) PASS(6) PASS(7) PASS(8) PASS(9) PASS(10) PASS(11) PASS(12) PASS(13) PASS(14) PASS(15) PASS(16)
PASS(17) PASS(18) PASS(19)
static void *const passes[B2L_CAR_SLOTS] = {
	(void *)start, (void *)frame, (void *)end, (void *)pass3, (void *)pass4, (void *)pass5, (void *)pass6, (void *)pass7,
	(void *)pass8, (void *)pass9, (void *)pass10, (void *)pass11, (void *)pass12, (void *)pass13, (void *)pass14,
	(void *)pass15, (void *)pass16, (void *)pass17, (void *)pass18, (void *)pass19,
};

/* ---- and those every object of CoreMedia's has ---- */

static int
invalidate(void *encoder)
{
	struct front *f = front(encoder);
	block_over(f);
	f->tried = true;
	return f->plain == NULL ? 0 : ((int (*)(void *))bare(f->base->invalidate))(f->plain);
}

static void
finalize(void *encoder)
{
	struct front *f = front(encoder);
	block_over(f);
	if (f->plain != NULL) {
		CFRelease(f->plain);
		f->plain = NULL;
	}
	if (f->unknown != NULL) {
		CFRelease(f->unknown);
		f->unknown = NULL;
	}
}

static CFStringRef
copy_description(void *encoder)
{
	return CFRetain(front(encoder)->hevc ? CFSTR(B2L_HEVC_NAME) : CFSTR(B2L_CAR_NAME));
}

static int
copy_property(void *encoder, const void *key, const void *allocator, void *value)
{
	struct front *f = front(encoder);
	return ((int (*)(void *, const void *, const void *, void *))bare(f->base->copy_property))(f->plain, key, allocator, value);
}

/*
 * Round 174 (boot 187): all through a trip AirPlay gives, ten times a second, a setting which iOS's encoder does not have. It was refused with
 * an error in the log, and then every setting was read again, one of them with an error of its own: 12,827 lines in twenty minutes. What was
 * refused changed nothing, and one that is not there (-12900, kVTPropertyNotSupportedErr) is refused here from the second time on.
 */
static int
set_property(void *encoder, const void *key, const void *value)
{
	struct front *f = front(encoder);
	const void *none = NULL;

	if (key != NULL && key == __atomic_load_n(&f->unknown, __ATOMIC_ACQUIRE)) {
		return -12900;
	}
	const int status = ((int (*)(void *, const void *, const void *))bare(f->base->set_property))(f->plain, key, value);

	if (status == 0) {
		__atomic_store_n(&f->changed, true, __ATOMIC_RELEASE);
	} else if (status == -12900 && key != NULL) {
		CFRetain(key);                  /* (its address stays its own) */
		if (!__atomic_compare_exchange_n(&f->unknown, &none, key, false, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
			CFRelease(key);
		}
	}
	return status;
}

/* The object's vtable is made from the plain encoder's: a function that one does not have is not offered, or VideoToolbox
 * would not do without it as it does today. One process makes one kind of encoder for H.264 and one for HEVC, so writing its
 * own again changes nothing. */
static struct b2l_car_base base_class[2];
static struct b2l_car_class encoder_class[2];
static const struct b2l_car_vtable vtable[2] = { { NULL, &base_class[0], &encoder_class[0] }, { NULL, &base_class[1], &encoder_class[1] } };

static int
offer(const struct b2l_car_vtable *its, struct front *behind)
{
	if (its == NULL) {
		return -1;
	}
	const struct b2l_car_base *base = (const void *)bare(its->base);
	const struct b2l_car_class *own = (const void *)bare(its->encoder);
#ifdef B2L_CAR_PACKED
	if (base != NULL && own != NULL) {      /* a Mac: are both packed as thought? The log of the build says how they begin. */
		uint32_t b[6], c[6];
		char line[240];
		memcpy(b, base, sizeof(b));
		memcpy(c, own, sizeof(c));
		snprintf(line, sizeof(line), "a Mac's classes: %x %x %x %x %x %x and %x %x %x %x %x %x", b[0], b[1], b[2], b[3], b[4], b[5],
		    c[0], c[1], c[2], c[3], c[4], c[5]);
		b2l_car_say(line);
		if (c[1] == 0) {
			return -1;                      /* room after the version: the encoder's is not packed */
		}
	}
#endif
	if (base == NULL || own == NULL || own->slot[B2L_CAR_START] == NULL || own->slot[B2L_CAR_FRAME] == NULL ||
	    own->slot[B2L_CAR_END] == NULL) {
		return -1;
	}
	behind->base = base;
	behind->own = own;
	base_class[behind->hevc] = (struct b2l_car_base){
		.version = 1, .storage = sizeof(struct front),
		.invalidate = base->invalidate != NULL ? (void *)invalidate : NULL,
		.finalize = (void *)finalize, .copy_description = (void *)copy_description,
		.copy_property = base->copy_property != NULL ? (void *)copy_property : NULL,
		.set_property = base->set_property != NULL ? (void *)set_property : NULL,
	};
	encoder_class[behind->hevc].version = own->version;
	for (int i = 0; i < B2L_CAR_SLOTS; i++) {
		encoder_class[behind->hevc].slot[i] = own->slot[i] != NULL ? passes[i] : NULL;
	}
	return 0;
}

/* VideoToolbox's kind of function that makes an encoder. An error sends it on to the next one: FaceTime's, or for 'avc1' and
 * 'hvc1' the plain one, which is how the plain one is found from inside here. */
static int
make(uint32_t codec, const void *allocator, void **out)
{
	const bool hevc = codec == B2L_CAR_HVC1;
	void *plain = NULL, *object = NULL;
	char line[200];
	int status, average = -1;

	if (pthread_getspecific(making) != NULL) {
		return B2L_CAR_NONE;
	}
	pthread_setspecific(making, &car);
	status = car.select(hevc ? B2L_CAR_HVC1 : B2L_CAR_AVC1, allocator, NULL, &plain);
	pthread_setspecific(making, NULL);

	if (status == 0 && plain == NULL) {
		status = -1;
	}
	if (status == 0) {
		struct front behind = { .plain = plain, .carplay = codec == B2L_CAR_FTVC, .hevc = hevc };
		status = offer(car.vtable(plain), &behind);
		if (status == 0) {
			status = car.create(allocator, &vtable[hevc], car.class_id(), &object);
		}
		if (status == 0 && object != NULL) {
			*front(object) = behind;
			if (behind.carplay && car.base_object != NULL && car.set_int != NULL) {
				average = car.set_int(car.base_object(plain), CFSTR("AverageBitRate"), B2L_CAR_AVERAGE);
			}
			*out = object;
		} else {
			CFRelease(plain);
			status = status != 0 ? status : -1;
		}
	}
	b2l_car_state = (struct b2l_car_state){ .made = status, .average = average, .shared = -1, .block = -1 };
	if (codec == B2L_CAR_FTVC) {
		snprintf(line, sizeof(line), "the car's picture has iOS's plain H.264 encoder behind it: made %d, average rate set %d (0 is done)",
		    status, average);
	} else {
		snprintf(line, sizeof(line), "a film%s has iOS's %s encoder behind it: made %d (0 is done)", hevc ? " (HEVC)" : "",
		    hevc ? "software HEVC" : "plain H.264", status);
	}
	b2l_car_say(line);
	return status;
}

/* b2l_mfc_enc_hevc=0 among the boot arguments: the kernel refuses HEVC, and nothing stands in front of iOS's encoder */
static bool
hevc_off(void)
{
	char args[2048];
	size_t size = sizeof(args) - 1;

	if (sysctlbyname("kern.bootargs", args, &size, NULL, 0) != 0) {
		return false;
	}
	args[size < sizeof(args) ? size : sizeof(args) - 1] = 0;
	return strstr(args, "b2l_mfc_enc_hevc=0") != NULL;
}

int
b2l_car_register(uint32_t codec, const char **why)
{
	if (codec == B2L_CAR_HVC1 && hevc_off()) {
		*why = "b2l_mfc_enc_hevc=0";
		return -1;
	}
	void *vt = dlopen(B2L_CAR_TOOLBOX, RTLD_NOW | RTLD_GLOBAL);
	void *media = dlopen(B2L_CAR_MEDIA, RTLD_NOW | RTLD_GLOBAL);

	car = (struct b2l_car_calls){ .toolbox_loaded = vt != NULL, .media_loaded = media != NULL };
	if (vt != NULL) {
		car.register_encoder = (int (*)(uint32_t, const void *, void *))dlsym(vt, "VTRegisterVideoEncoderWithInfo");
		car.select = (int (*)(uint32_t, const void *, const void *, void **))dlsym(vt, "VTSelectAndCreateVideoEncoderInstance");
		car.rating_key = (const void **)dlsym(vt, "kVTVideoEncoder_Rating");
		car.set_attributes = (int (*)(void *, const void *))dlsym(vt, "VTEncoderSessionSetPixelBufferAttributes");
		car.class_id = (uintptr_t (*)(void))dlsym(vt, "VTVideoEncoderGetClassID");
		car.base_object = (void *(*)(void *))dlsym(vt, "VTVideoEncoderGetCMBaseObject");
	}
	if (media != NULL) {
		car.create = (int (*)(const void *, const void *, uintptr_t, void **))dlsym(media, "CMDerivedObjectCreate");
		car.storage = (void *(*)(void *))dlsym(media, "CMBaseObjectGetDerivedStorage");
		car.vtable = (const struct b2l_car_vtable *(*)(void *))dlsym(media, "CMBaseObjectGetVTable");
		car.set_int = (int (*)(void *, const void *, int32_t))dlsym(media, "CMBaseObjectSetSInt32Property");
	}
	*why = b2l_car_missing(&car);
	if (*why == NULL && !making_made && pthread_key_create(&making, NULL) != 0) {
		*why = "no key for a thread's own mark";
	}
	if (*why != NULL) {
		return -1;
	}
	making_made = true;
	const bool hevc = codec == B2L_CAR_HVC1;
	const int rating_value = B2L_CAR_RATING;
	CFNumberRef rating = CFNumberCreate(NULL, kCFNumberIntType, &rating_value);
	/* the identifier's key by its value, as VideoProcessing's own registrations have it */
	const void *keys[] = { *car.rating_key, CFSTR("CMClassImplementationID"), CFSTR("VTEncoderName") };
	const void *values[] = { rating, codec == B2L_CAR_FTVC ? CFSTR(B2L_CAR_ID) : hevc ? CFSTR(B2L_HEVC_ID) : CFSTR(B2L_FILM_ID),
	    hevc ? CFSTR(B2L_HEVC_NAME) : CFSTR(B2L_CAR_NAME) };
	CFDictionaryRef info = rating == NULL ? NULL : CFDictionaryCreate(NULL, keys, values, 3, &kCFTypeDictionaryKeyCallBacks,
	    &kCFTypeDictionaryValueCallBacks);
	int status = info == NULL ? -1 : car.register_encoder(codec, info, (void *)(uintptr_t)make);
	if (info != NULL) {
		CFRelease(info);
	}
	if (rating != NULL) {
		CFRelease(rating);
	}
	return status;
}
