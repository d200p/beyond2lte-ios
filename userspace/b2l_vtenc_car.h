/* SPDX-License-Identifier: BSD-2-Clause */
/* The encoder of CarPlay's picture: b2l-vtenc-car.c. Plain C, so that tests/test_vtenc_car.py runs it on a computer
 * with a VideoToolbox of its own making. */
#ifndef B2L_VTENC_CAR_H
#define B2L_VTENC_CAR_H
#include <stddef.h>
#include <stdint.h>

#define B2L_CAR_TOOLBOX "/System/Library/Frameworks/VideoToolbox.framework/VideoToolbox"
#define B2L_CAR_MEDIA   "/System/Library/Frameworks/CoreMedia.framework/CoreMedia"
#define B2L_CAR_FTVC    0x66747663u  /* 'ftvc', what the virtual display asks for */
#define B2L_CAR_TRY     0x62326c63u  /* 'b2lc', nobody's: the same encoder for b2l-h264-check.c */
#define B2L_CAR_AVC1    0x61766331u  /* 'avc1', plain H.264 */
#define B2L_CAR_ID      "com.b2l.videotoolbox.videoencoder.h264.carplay"
#define B2L_CAR_NAME    "H.264 (iOS's software encoder)"
/* VideoToolbox takes the highest rating first; the one of VideoProcessing's 'ftvc' is 1000. */
#define B2L_CAR_RATING  2000
/* CarPlay gives limits (6 Mbit/s in any second) and no average: without one the encoder aims at 12 Mbit/s for the
 * car's 1920 x 640, twice what it may send. */
#define B2L_CAR_AVERAGE 5000000

/* A class of CoreMedia's objects: a version, then functions (the base class has a size between the two). An encoder's own
 * table is this long at the most (version 2, iOS 27.2.1: 16 functions and room behind them). */
#define B2L_CAR_SLOTS 20
#define B2L_CAR_START 0     /* (encoder, session, width and height, options) */
#define B2L_CAR_FRAME 1     /* (encoder, frame, picture, time, duration, options, flags): no session */
#define B2L_CAR_END   2     /* (encoder, time) */
#if defined(B2L_H264_CHECK_MAIN) && defined(__x86_64__)
/* The Mac this is tried on before the phone gets it (tests/test_h264_check.py): there these tables are packed to 4 bytes.
 * Read as ours, one asked for 103 GB of zeros and stood there. */
#pragma pack(push, 4)
typedef uint32_t b2l_car_version;
#define B2L_CAR_PACKED 1
#else
typedef uint64_t b2l_car_version;
#endif
struct b2l_car_base {
	b2l_car_version version;
	size_t storage;
	void *equal, *invalidate, *finalize, *copy_description, *copy_property, *set_property, *later[4];
};
struct b2l_car_class {
	b2l_car_version version;
	void *slot[B2L_CAR_SLOTS];
};
#ifdef B2L_CAR_PACKED
#pragma pack(pop)
_Static_assert(offsetof(struct b2l_car_base, storage) == 4 && offsetof(struct b2l_car_base, equal) == 12, "a Mac's");
#else
_Static_assert(offsetof(struct b2l_car_base, storage) == 8 && offsetof(struct b2l_car_class, slot) == 8, "iOS's");
#endif
struct b2l_car_vtable {
	const void *zero;
	const struct b2l_car_base *base;
	const struct b2l_car_class *encoder;
};

struct b2l_car_calls {
	int toolbox_loaded, media_loaded;
	int (*register_encoder)(uint32_t, const void *, void *);       /* VideoToolbox's, with an info dictionary */
	int (*select)(uint32_t, const void *, const void *, void **);  /* makes the best encoder for a codec */
	const void **rating_key;
	int (*set_attributes)(void *, const void *);                   /* what an encoder asks of its session's pictures */
	uintptr_t (*class_id)(void);
	int (*create)(const void *, const void *, uintptr_t, void **); /* a CoreMedia object, from its vtable */
	void *(*storage)(void *);
	const struct b2l_car_vtable *(*vtable)(void *);
	void *(*base_object)(void *);                                  /* the two an option is set with; without them it is not */
	int (*set_int)(void *, const void *, int32_t);
};

/* NULL when everything needed is there; else what is not, for the log */
static inline const char *
b2l_car_missing(const struct b2l_car_calls *c)
{
	if (!c->toolbox_loaded) {
		return "VideoToolbox does not load";
	}
	if (!c->media_loaded) {
		return "CoreMedia does not load";
	}
	if (c->register_encoder == NULL) {
		return "VideoToolbox has no registration with an info dictionary";
	}
	if (c->select == NULL) {
		return "VideoToolbox has no function that chooses an encoder";
	}
	if (c->rating_key == NULL || *c->rating_key == NULL) {
		return "VideoToolbox lacks the key of an encoder's rating";
	}
	if (c->set_attributes == NULL || c->class_id == NULL) {
		return "VideoToolbox lacks a function an encoder is made with";
	}
	if (c->create == NULL || c->storage == NULL || c->vtable == NULL) {
		return "CoreMedia lacks a function an object is made with";
	}
	return NULL;
}

/* Registers it for `codec` in this process. 0: done; *why says what is missing when it is not VideoToolbox that refused. */
int b2l_car_register(uint32_t codec, const char **why) __attribute__((visibility("hidden")));
/* What the last encoder made said: its status, the average rate's, and the pictures' (each 0 when done; -1: not come to it);
 * and the first error of giving a picture back at once (0: none). */
struct b2l_car_state { int made, average, shared, kept; };
extern struct b2l_car_state b2l_car_state __attribute__((visibility("hidden")));
/* A line for the log: the program this is in writes it. */
void b2l_car_say(const char *line) __attribute__((visibility("hidden")));
#endif
