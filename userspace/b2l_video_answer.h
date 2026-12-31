/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * S10 port, round 177: is H.264, is HEVC decoded by hardware here? Yes, by the phone's video block, in videocodecd.
 *
 * VTIsHardwareDecodeSupported() looks among the decoders of the process that asks for one marked as hardware. Ours are made
 * known in videocodecd alone, where they are, so every other program was told "no". That is not only a word: MediaToolbox, in
 * mediaplaybackd, asks it of HEVC when a film on the network comes in several versions, and an app chooses by it what to ask its
 * server for. So the two names are made known there as well, with a maker that says "not found", on which VideoToolbox goes on
 * to the next decoder: a program that decodes by itself has the software one, as before, and the others' films go to videocodecd,
 * which was never decided by this list.
 *
 * Included by userspace/mfc27/mfc27.c (mediaplaybackd) and userspace/b2l-kbd.c (the apps). b2l_video_answer=0: as before.
 */
#ifndef B2L_VIDEO_ANSWER_H
#define B2L_VIDEO_ANSWER_H
#include <CoreFoundation/CoreFoundation.h>
#include <dlfcn.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>

#define VIDEO_ANSWER_TOOLBOX    "/System/Library/Frameworks/VideoToolbox.framework/VideoToolbox"
#define VIDEO_ANSWER_DEVICE     "/dev/hakios-mfc"
#define VIDEO_ANSWER_NOT_HERE   (-12906)        /* kVTCouldNotFindVideoDecoderErr */

static int
video_answer_make(uint32_t codec, const void *allocator, void **out)
{
	(void)codec;
	(void)allocator;
	if (out != NULL) {
		*out = NULL;
	}
	return VIDEO_ANSWER_NOT_HERE;
}

/* NAME=0 among them */
static bool
video_answer_off(const char *args, const char *name)
{
	const size_t n = strlen(name);

	for (const char *p = strstr(args, name); p != NULL; p = strstr(p + 1, name)) {
		if ((p == args || p[-1] == ' ') && p[n] == '=') {
			return p[n + 1] == '0' && (p[n + 2] == 0 || p[n + 2] == ' ');
		}
	}
	return false;
}

/*
 * `args`: the kernel's boot arguments; `toolbox`: VideoToolbox, already in this process. How many of the two are known now; -1:
 * switched off, or a kernel without the block (a program that may not look at the device goes by the boot arguments).
 */
static int
video_answer(const char *args, void *toolbox)
{
	const struct { uint32_t codec; CFStringRef id, name; } decoders[] = {
		{ 0x61766331u /* 'avc1' */, CFSTR("org.scion.videodecoder.avc.exynos-mfc"), CFSTR("H.264 (Exynos MFC)") },
		{ 0x68766331u /* 'hvc1' */, CFSTR("org.scion.videodecoder.hevc.exynos-mfc"), CFSTR("HEVC (Exynos MFC)") },
	};
	const void *keys[] = { CFSTR("DecoderID"), CFSTR("DecoderName"), CFSTR("VTIsHardwareAccelerated") };
	int (*enter)(uint32_t, CFDictionaryRef, void *) = NULL;
	int known = 0;

	if (video_answer_off(args, "b2l_video_answer") || video_answer_off(args, "b2l_mfc") ||
	    (access(VIDEO_ANSWER_DEVICE, F_OK) != 0 && errno == ENOENT)) {
		return -1;
	}
	if (toolbox != NULL) {
		enter = (int (*)(uint32_t, CFDictionaryRef, void *))dlsym(toolbox, "VTRegisterVideoDecoderWithInfo");
	}
	for (unsigned i = 0; i < 2 && enter != NULL; i++) {
		const void *values[] = { decoders[i].id, decoders[i].name, kCFBooleanTrue };
		CFDictionaryRef info = CFDictionaryCreate(NULL, keys, values, 3, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);

		if (info != NULL) {
			known += enter(decoders[i].codec, info, (void *)(uintptr_t)video_answer_make) == 0;
			CFRelease(info);
		}
	}
	return known;
}
#endif
