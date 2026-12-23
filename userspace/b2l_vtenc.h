/* SPDX-License-Identifier: BSD-2-Clause */
/* What b2l-vtenc.c needs of the process it is in, and what is missing when it
 * cannot register the encoder. Plain C, so that tests/test_vtenc.py runs it
 * on a computer with a VideoToolbox of its own making. */
#ifndef B2L_VTENC_H
#define B2L_VTENC_H
#include <stddef.h>
#include <stdint.h>

#define B2L_VTENC_CODEC   "/System/Library/VideoCodecs/VCPHEVC.videocodec"
#define B2L_VTENC_TOOLBOX "/System/Library/Frameworks/VideoToolbox.framework/VideoToolbox"
/* The encoder's own identifier (the one it has where Apple registers it). */
#define B2L_VTENC_ID      "com.apple.videotoolbox.videoencoder.hevc.vcp"
#define B2L_VTENC_NAME    "HEVC (VCPHEVC, software)"
#define B2L_VTENC_HVC1    0x68766331u   /* 'hvc1' */

/* Round 146, for CarPlay's picture (b2l-vtenc.c says why). */
#define B2L_VTENC_MEDIA    "/System/Library/Frameworks/CoreMedia.framework/CoreMedia"
#define B2L_VTENC_FTVC     0x66747663u  /* 'ftvc', what the virtual display asks for */
#define B2L_VTENC_AVC1     0x61766331u  /* 'avc1', plain H.264 */
#define B2L_VTENC_CAR_ID   "com.b2l.videotoolbox.videoencoder.h264.carplay"
#define B2L_VTENC_CAR_NAME "H.264 (iOS's software encoder)"
/* VideoToolbox takes the highest rating first; the one of VideoProcessing's 'ftvc' is 1000. */
#define B2L_VTENC_CAR_RATING 2000
/* CarPlay gives limits (6 Mbit/s in any second) and no average: without one the encoder aims at 12 Mbit/s for the
 * car's 1920 x 640, twice what it may send. */
#define B2L_VTENC_CAR_AVERAGE 5000000

struct b2l_vtenc_host {
	int codec_loaded, toolbox_loaded;
	void *create;                                              /* the codec's function that makes an encoder */
	int (*register_encoder)(uint32_t, const void *, void *);  /* VideoToolbox's, with an info dictionary */
	const void **id_key, **name_key, **hardware_key;           /* VideoToolbox's three keys of that dictionary */
};

/* NULL when everything is there; else what is not, for the log. A key that is
 * there but holds nothing counts as missing: it would go into a dictionary. */
static inline const char *
b2l_vtenc_missing(const struct b2l_vtenc_host *h)
{
	if (!h->codec_loaded) {
		return "VCPHEVC.videocodec does not load";
	}
	if (h->create == NULL) {
		return "VCPHEVC.videocodec has no function that makes an encoder";
	}
	if (!h->toolbox_loaded) {
		return "VideoToolbox does not load";
	}
	if (h->register_encoder == NULL) {
		return "VideoToolbox has no registration with an info dictionary";
	}
	if (h->id_key == NULL || h->name_key == NULL || h->hardware_key == NULL ||
	    *h->id_key == NULL || *h->name_key == NULL || *h->hardware_key == NULL) {
		return "VideoToolbox lacks a key of the encoder list";
	}
	return NULL;
}

/* The same for CarPlay's: what is looked up in airplayd. */
struct b2l_vtenc_car {
	int toolbox_loaded, media_loaded;
	int (*register_encoder)(uint32_t, const void *, void *);
	int (*select)(uint32_t, const void *, const void *, void **);  /* makes the best encoder for a codec */
	const void **rating_key;
	void *(*base_object)(void *);                              /* the two an option is set with; without them it is not */
	int (*set_int)(void *, const void *, int32_t);
};
static inline const char *
b2l_vtenc_car_missing(const struct b2l_vtenc_car *c)
{
	if (!c->toolbox_loaded) {
		return "VideoToolbox does not load";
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
	return NULL;
}
#endif
