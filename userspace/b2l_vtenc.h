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

#endif
