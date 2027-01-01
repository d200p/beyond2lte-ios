/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * S10 port, round 151: H.264 by the phone's video codec block (/dev/b2l-mfc-enc0 and 1, bsd/dev/b2l_mfc_enc.c), given to
 * VideoToolbox as iOS's own encoder gives it. The object in front of that encoder (b2l-vtenc-car.c) asks here first: for
 * CarPlay's picture in airplayd, for films in cameracaptured, for an app's in videocodecd.
 *
 * What the client set (rate, limits, profile, key pictures' interval, colours) is read from the plain encoder, which keeps
 * it and answers for it all the same. What the block does not do is not taken: other formats than 8-bit 4:2:0, every picture
 * a key one, two passes, B pictures' order (none are made: allowed by "may"). One picture goes in and comes out in one call.
 *
 * How a picture is given (read in H264SW.videocodec, iOS 27.2.1): its time to VTEncoderSessionEnqueuePresentationTimeStamp,
 * the time to decode it from VTEncoderSessionDequeueDecodeTimeStamp, a sample buffer with the session's own description of
 * the format ('avc1', with "avcC"), the marks of a key or a dependent picture, VTEncoderSessionEmitEncodedFrame.
 *
 * Round 177: HEVC ('hvc1', with "hvcC") the same way, for films only: a photograph (HEIC) wants its picture as good as it was
 * asked and its key pictures only, which iOS's encoder does. For H.264 nothing is asked, said or given otherwise than before.
 *
 * Round 179: HEVC of ten bits, for films in HDR, when both the picture and the profile are. The colours (BT.2020, HLG) go into the header as
 * any others; the description's own come from VideoToolbox, which adds those of the pictures to what it is given.
 */
#include <CoreFoundation/CoreFoundation.h>
#include <CoreMedia/CMBlockBuffer.h>
#include <CoreMedia/CMFormatDescription.h>
#include <CoreMedia/CMSampleBuffer.h>
#include <CoreMedia/CMTime.h>
#include <CoreVideo/CVPixelBuffer.h>
#include <CoreVideo/CVPixelBufferIOSurface.h>
#include <IOSurface/IOSurfaceRef.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include "b2l_mfc_enc_dev.h"
#include "b2l_vtenc_hw.h"

#define TOOLBOX "/System/Library/Frameworks/VideoToolbox.framework/VideoToolbox"

struct settings {
	uint32_t rate, constant, fps;
	uint32_t key_pictures;          /* a key picture after so many; 0: no such interval */
	double key_seconds;             /* or after so long */
};

struct b2l_hw {
	void *session;
	b2l_hw_property ask;
	void *from;
	int device;
	int width, height;
	bool hevc;
	uint32_t room;
	uint8_t *stream;
	CMFormatDescriptionRef format;
	struct settings set;
	bool any;                       /* a picture has been made */
	CMTime last, key;               /* the time of the last picture and of the last key one */
	uint32_t since_key;
};

static struct {
	int (*enqueue)(void *, CMTime);
	int (*dequeue)(void *, CMTime *);
	int (*emit)(void *, void *, int, uint32_t, CMSampleBufferRef);
	int (*describe)(void *, uint32_t, int32_t, int32_t, CFDictionaryRef, CMFormatDescriptionRef *);
} vt;

static bool
toolbox(void)
{
	if (vt.emit == NULL) {
		void *image = dlopen(TOOLBOX, RTLD_NOW | RTLD_GLOBAL);

		if (image == NULL) {
			return false;
		}
		vt.enqueue = (int (*)(void *, CMTime))dlsym(image, "VTEncoderSessionEnqueuePresentationTimeStamp");
		vt.dequeue = (int (*)(void *, CMTime *))dlsym(image, "VTEncoderSessionDequeueDecodeTimeStamp");
		vt.describe = (int (*)(void *, uint32_t, int32_t, int32_t, CFDictionaryRef, CMFormatDescriptionRef *))
		    dlsym(image, "VTEncoderSessionCreateVideoFormatDescription");
		vt.emit = (int (*)(void *, void *, int, uint32_t, CMSampleBufferRef))dlsym(image, "VTEncoderSessionEmitEncodedFrame");
	}
	return vt.enqueue != NULL && vt.dequeue != NULL && vt.describe != NULL && vt.emit != NULL;
}

/* ---- the client's settings ---- */

static CFTypeRef
asked(b2l_hw_property ask, void *from, CFStringRef key)
{
	CFTypeRef value = NULL;

	return ask(from, key, &value) == 0 ? value : NULL;
}

static double
number(CFTypeRef value)
{
	double d = 0;

	return value != NULL && CFGetTypeID(value) == CFNumberGetTypeID() && CFNumberGetValue(value, kCFNumberDoubleType, &d) ? d : 0;
}

static double
asked_number(b2l_hw_property ask, void *from, CFStringRef key)
{
	CFTypeRef value = asked(ask, from, key);
	const double d = number(value);

	if (value != NULL) {
		CFRelease(value);
	}
	return d;
}

static void
text_of(CFTypeRef value, char *text, size_t room)
{
	text[0] = 0;
	if (value != NULL && CFGetTypeID(value) == CFStringGetTypeID() && !CFStringGetCString(value, text, (CFIndex)room, kCFStringEncodingUTF8)) {
		text[0] = 0;
	}
}

static void
asked_text(b2l_hw_property ask, void *from, CFStringRef key, char *text, size_t room)
{
	CFTypeRef value = asked(ask, from, key);

	text_of(value, text, room);
	if (value != NULL) {
		CFRelease(value);
	}
}

static struct settings
settings_of(b2l_hw_property ask, void *from, int width, int height)
{
	struct settings s = { 0 };
	double average = asked_number(ask, from, CFSTR("AverageBitRate")), limit = 0, fps = asked_number(ask, from, CFSTR("ExpectedFrameRate"));
	const double constant = asked_number(ask, from, CFSTR("ConstantBitRate"));
	CFTypeRef limits = asked(ask, from, CFSTR("DataRateLimits"));

	if (limits != NULL && CFGetTypeID(limits) == CFArrayGetTypeID()) {      /* bytes, seconds, bytes, seconds */
		for (CFIndex i = 0; i + 1 < CFArrayGetCount(limits); i += 2) {
			const double bytes = number(CFArrayGetValueAtIndex(limits, i)), seconds = number(CFArrayGetValueAtIndex(limits, i + 1));

			if (bytes > 0 && seconds > 0 && (limit == 0 || bytes * 8 / seconds < limit)) {
				limit = bytes * 8 / seconds;
			}
		}
	}
	if (limits != NULL) {
		CFRelease(limits);
	}
	if (constant > 0) {
		average = constant;
	}
	s.rate = b2l_hw_rate(average, limit, (uint32_t)width, (uint32_t)height, fps);
	s.constant = limit > 0 || constant > 0;
	s.fps = fps >= 1 && fps <= 240 ? (uint32_t)(fps + 0.5) : 30;
	const double pictures = asked_number(ask, from, CFSTR("MaxKeyFrameInterval"));
	s.key_pictures = pictures >= 1 && pictures < 1e9 ? (uint32_t)pictures : 0;
	const double seconds = asked_number(ask, from, CFSTR("MaxKeyFrameIntervalDuration"));
	s.key_seconds = seconds > 0 ? seconds : 0;
	return s;
}

/* a colour the client named, or the picture's own; 0: not known */
static uint32_t
colour(int which, CFStringRef key, CFStringRef mark, void *picture, b2l_hw_property ask, void *from)
{
	char name[64];

	asked_text(ask, from, key, name, sizeof(name));
	if (name[0] == 0) {
		CFTypeRef value = CVBufferCopyAttachment(picture, mark, NULL);

		text_of(value, name, sizeof(name));
		if (value != NULL) {
			CFRelease(value);
		}
	}
	return b2l_hw_colour(which, name);
}

/* ---- the session ---- */

static CMFormatDescriptionRef
format_of(void *session, int width, int height, const uint8_t *header, uint32_t bytes, bool hevc)
{
	uint8_t avcc[B2L_MFC_ENC_HEADER_MAX + 40];
	const uint32_t n = hevc ? b2l_hvcc(header, bytes, avcc, sizeof(avcc)) : b2l_avcc(header, bytes, avcc, sizeof(avcc));
	CFDataRef data = n != 0 ? CFDataCreate(NULL, avcc, (CFIndex)n) : NULL;
	CFDictionaryRef atoms = NULL, extensions = NULL;
	CMFormatDescriptionRef format = NULL;

	if (data != NULL) {
		const void *key[] = { hevc ? CFSTR("hvcC") : CFSTR("avcC") }, *value[] = { data };

		atoms = CFDictionaryCreate(NULL, key, value, 1, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
		CFRelease(data);
	}
	if (atoms != NULL) {
		const void *keys[] = { CFSTR("SampleDescriptionExtensionAtoms"), CFSTR("FormatName") }, *values[] = { atoms, hevc ? CFSTR("HEVC") : CFSTR("H.264") };

		extensions = CFDictionaryCreate(NULL, keys, values, 2, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
		CFRelease(atoms);
	}
	if (extensions != NULL) {
		if (vt.describe(session, hevc ? 0x68766331u /* 'hvc1' */ : 0x61766331u /* 'avc1' */, width, height, extensions, &format) != 0) {
			format = NULL;
		}
		CFRelease(extensions);
	}
	return format;
}

/* What of HEVC the block is not given: `why` says it, or is empty. */
static void
hevc_refused(b2l_hw_property ask, void *from, const char *profile, bool ten, char *why, size_t room)
{
	CFTypeRef limits;

	if (!b2l_hw_hevc_main(profile, ten)) {
		snprintf(why, room, "profile %s is asked for%s", profile, ten ? ", of pictures of ten bits" : "");
	} else if (asked_number(ask, from, CFSTR("Quality")) > 0 && asked_number(ask, from, CFSTR("AverageBitRate")) <= 0 &&
	    asked_number(ask, from, CFSTR("ConstantBitRate")) <= 0) {
		limits = asked(ask, from, CFSTR("DataRateLimits"));
		if (limits == NULL || CFGetTypeID(limits) != CFArrayGetTypeID() || CFArrayGetCount(limits) == 0) {
			snprintf(why, room, "a quality is asked for and no rate");
		}
		if (limits != NULL) {
			CFRelease(limits);
		}
	}
}

static struct b2l_hw *
open_for(bool hevc, void *session, int width, int height, void *picture, b2l_hw_property ask, void *from, char *why, size_t room)
{
	struct b2l_mfc_enc_open o = { .abi = B2L_MFC_ENC_ABI, .width = (uint32_t)width, .height = (uint32_t)height };
	IOSurfaceRef surface = picture != NULL ? CVPixelBufferGetIOSurface(picture) : NULL;
	char name[64], entropy[32];
	struct b2l_hw *hw;
	bool ten = false;
	CFTypeRef value;
	int error = ENOENT;

	why[0] = 0;
	if (session == NULL || width <= 0 || height <= 0 || surface == NULL) {
		snprintf(why, room, "its pictures are not surfaces");
		return NULL;
	}
	if (!toolbox()) {
		snprintf(why, room, "VideoToolbox lacks a function a picture is given with");
		return NULL;
	}
	value = asked(ask, from, CFSTR("AllowTemporalCompression"));
	if (value != NULL) {
		const bool never = CFGetTypeID(value) == CFBooleanGetTypeID() && !CFBooleanGetValue(value);

		CFRelease(value);
		if (never) {
			snprintf(why, room, "every picture is to be a key one");
			return NULL;
		}
	}
	value = asked(ask, from, CFSTR("MultiPassStorage"));
	if (value != NULL) {
		CFRelease(value);
		snprintf(why, room, "two passes are asked for");
		return NULL;
	}
	asked_text(ask, from, CFSTR("ProfileLevel"), name, sizeof(name));
	asked_text(ask, from, CFSTR("H264EntropyMode"), entropy, sizeof(entropy));
	o.profile = hevc ? B2L_MFC_ENC_HEVC : b2l_hw_profile(name);
	o.level = b2l_hw_level(name);
	if (hevc) {
		const uint32_t kind = CVPixelBufferGetPixelFormatType(picture);

		ten = kind == B2L_HW_X420 || kind == B2L_HW_XF20;
		hevc_refused(ask, from, name, ten, why, room);
		if (why[0] != 0) {
			return NULL;
		}
		if (ten) {
			o.profile = B2L_MFC_ENC_HEVC10;
		}
	} else if (strcmp(entropy, "CAVLC") == 0 && o.profile != 3) {
		snprintf(why, room, "CAVLC is asked for in profile %s", name);
		return NULL;
	}
	if ((hw = calloc(1, sizeof(*hw))) == NULL) {
		snprintf(why, room, "no memory");
		return NULL;
	}
	*hw = (struct b2l_hw){ .session = session, .ask = ask, .from = from, .device = -1, .width = width, .height = height, .hevc = hevc };
	hw->set = settings_of(ask, from, width, height);
	o.bitrate = hw->set.rate;
	o.constant = hw->set.constant;
	o.fps = hw->set.fps;
	o.primaries = colour(0, CFSTR("ColorPrimaries"), CFSTR("CVImageBufferColorPrimaries"), picture, ask, from);
	o.transfer = colour(1, CFSTR("TransferFunction"), CFSTR("CVImageBufferTransferFunction"), picture, ask, from);
	o.matrix = colour(2, CFSTR("YCbCrMatrix"), CFSTR("CVImageBufferYCbCrMatrix"), picture, ask, from);
	o.surface = IOSurfaceGetID(surface);
	for (unsigned i = 0; i < B2L_MFC_ENC_CLIENTS && hw->device < 0; i++) {
		snprintf(name, sizeof(name), "/dev/" B2L_MFC_ENC_NODE "%u", i);
		hw->device = open(name, O_RDWR | O_CLOEXEC);
		error = hw->device < 0 ? errno : 0;
	}
	if (hw->device < 0) {
		if (error == EBUSY) {
			snprintf(why, room, "both of the block's encoders are taken");
		} else {
			snprintf(why, room, "the block does not encode here (%d)", error);
		}
		b2l_hw_close(hw);
		return NULL;
	}
	if (ioctl(hw->device, B2L_MFC_ENC_OPEN, &o) != 0) {
		snprintf(why, room, "the block does not take them (%d)", errno);
		b2l_hw_close(hw);
		return NULL;
	}
	hw->room = o.stream_room;
	hw->stream = malloc(o.stream_room);
	hw->format = o.header_bytes <= sizeof(o.header) ? format_of(session, width, height, o.header, o.header_bytes, hevc) : NULL;
	if (hw->stream == NULL || hw->format == NULL) {
		snprintf(why, room, "%s", hw->stream == NULL ? "no memory" : "the header has no description");
		b2l_hw_close(hw);
		return NULL;
	}
	snprintf(why, room, "%s, level %u, %u kbit/s (%s), %u a second, a key picture every %u or %u ms, colours %u %u %u",
	    ten ? "HEVC of ten bits" : hevc ? "HEVC" : o.profile == 2 ? "high" : o.profile == 1 ? "main" : "baseline", o.header_bytes > 7 && !hevc ? o.header[7] : o.level, hw->set.rate / 1000,
	    hw->set.constant ? "a limit" : "an average", hw->set.fps, hw->set.key_pictures, (uint32_t)(hw->set.key_seconds * 1000), o.primaries, o.transfer,
	    o.matrix);
	return hw;
}

struct b2l_hw *
b2l_hw_open(void *session, int width, int height, void *picture, b2l_hw_property ask, void *from, char *why, size_t room)
{
	return open_for(false, session, width, height, picture, ask, from, why, room);
}

struct b2l_hw *
b2l_hw_open_hevc(void *session, int width, int height, void *picture, b2l_hw_property ask, void *from, char *why, size_t room)
{
	return open_for(true, session, width, height, picture, ask, from, why, room);
}

void
b2l_hw_close(struct b2l_hw *hw)
{
	if (hw->device >= 0) {
		close(hw->device);              /* the kernel ends the session */
	}
	if (hw->format != NULL) {
		CFRelease(hw->format);
	}
	free(hw->stream);
	free(hw);
}

/* ---- a picture ---- */

static bool
wants_key(const void *options)
{
	/* VideoToolbox's own name for the encoders, and the clients' */
	for (int i = 0; options != NULL && i < 2; i++) {
		CFTypeRef value = CFDictionaryGetValue(options, i == 0 ? CFSTR("EncoderForceKeyframe") : CFSTR("ForceKeyFrame"));

		if (value != NULL && CFGetTypeID(value) == CFBooleanGetTypeID() && CFBooleanGetValue(value)) {
			return true;
		}
	}
	return false;
}

/* seconds from one time to another; 0 when either is none */
static double
between(CMTime from, CMTime to)
{
	return (from.flags & 1) && (to.flags & 1) && from.timescale > 0 && to.timescale > 0 ?
	    (double)to.value / to.timescale - (double)from.value / from.timescale : 0;
}

static void
marks(CMSampleBufferRef sample, bool key)
{
	CFArrayRef all = CMSampleBufferGetSampleAttachmentsArray(sample, true);
	CFMutableDictionaryRef one = all != NULL && CFArrayGetCount(all) > 0 ? (CFMutableDictionaryRef)(uintptr_t)CFArrayGetValueAtIndex(all, 0) : NULL;

	if (one == NULL) {
		return;
	}
	if (!key) {
		CFDictionarySetValue(one, kCMSampleAttachmentKey_NotSync, kCFBooleanTrue);
	}
	CFDictionarySetValue(one, kCMSampleAttachmentKey_DependsOnOthers, key ? kCFBooleanFalse : kCFBooleanTrue);
	CFDictionarySetValue(one, kCMSampleAttachmentKey_EarlierDisplayTimesAllowed, kCFBooleanFalse);
}

int
b2l_hw_frame(struct b2l_hw *hw, void *frame, void *picture, CMTime time, CMTime duration, const void *options, uint32_t *flags,
    bool again, char *why, size_t room)
{
	IOSurfaceRef surface = picture != NULL ? CVPixelBufferGetIOSurface(picture) : NULL;
	struct b2l_mfc_enc_frame f = { .stream = (uint64_t)(uintptr_t)hw->stream };
	CMSampleTimingInfo timing = { .duration = duration, .presentationTimeStamp = time };
	CMBlockBufferRef block = NULL;
	CMSampleBufferRef sample = NULL;
	double passed;
	char *to = NULL;
	uint32_t bytes;
	size_t size;
	int status;

	if (surface == NULL) {
		snprintf(why, room, "a picture is not a surface");
		return B2L_HW_NOT;
	}
	if (again) {
		const uint32_t rate = hw->set.rate;

		hw->set = settings_of(hw->ask, hw->from, hw->width, hw->height);
		f.bitrate = hw->set.rate != rate ? hw->set.rate : 0;
	}
	passed = hw->any ? between(hw->last, time) : 0;
	f.ms = passed > 0 && passed < 1 ? (uint32_t)(passed * 1000 + 0.5) : passed >= 1 ? 1000 : 0;
	f.key = !hw->any || wants_key(options) || (hw->set.key_pictures != 0 && hw->since_key >= hw->set.key_pictures) ||
	    (hw->set.key_seconds > 0 && between(hw->key, time) >= hw->set.key_seconds - 0.001);
	f.surface = IOSurfaceGetID(surface);
	/* held as whoever reads a picture holds it: what is drawn in it is finished */
	const bool locked = IOSurfaceLock(surface, kIOSurfaceLockReadOnly, NULL) == 0;
	status = ioctl(hw->device, B2L_MFC_ENC_FRAME, &f) != 0 ? errno : 0;
	if (locked) {
		IOSurfaceUnlock(surface, kIOSurfaceLockReadOnly, NULL);
	}
	if (status != 0) {
		snprintf(why, room, "a picture was not encoded (%d, the firmware's error %u)", status, f.error_code);
		return B2L_HW_NOT;
	}
	uint32_t (*const lengths)(const uint8_t *, uint32_t, uint8_t *) = hw->hevc ? b2l_hevc_lengths : b2l_nal_lengths;

	bytes = f.bytes <= hw->room ? lengths(hw->stream, f.bytes, NULL) : 0;
	if (bytes == 0 || (f.key && !f.is_key)) {
		snprintf(why, room, "%s (%u bytes)", bytes == 0 ? "there is no picture in what came" : "a key picture was asked for and is none", f.bytes);
		return B2L_HW_NOT;
	}
	if (CMBlockBufferCreateWithMemoryBlock(NULL, NULL, bytes, NULL, NULL, 0, bytes, kCMBlockBufferAssureMemoryNowFlag, &block) != 0 ||
	    CMBlockBufferGetDataPointer(block, 0, NULL, NULL, &to) != 0 || to == NULL) {
		if (block != NULL) {
			CFRelease(block);
		}
		snprintf(why, room, "no memory for a picture");
		return B2L_HW_NOT;
	}
	(void)lengths(hw->stream, f.bytes, (uint8_t *)to);

	/* from here on the session counts the picture: there is no way back to the plain encoder for it */
	size = bytes;
	timing.decodeTimeStamp = kCMTimeInvalid;        /* the same as the other time */
	if (vt.enqueue(hw->session, time) == 0) {
		CMTime decode = kCMTimeInvalid;

		if (vt.dequeue(hw->session, &decode) == 0 && (decode.flags & 1) && between(decode, time) >= 0) {
			timing.decodeTimeStamp = decode;
		}
	}
	status = CMSampleBufferCreate(NULL, block, true, NULL, NULL, hw->format, 1, 1, &timing, 1, &size, &sample);
	CFRelease(block);
	if (status == 0) {
		marks(sample, f.is_key);
		status = vt.emit(hw->session, frame, 0, 0, sample);
		CFRelease(sample);
	}
	if (flags != NULL) {
		*flags = 0;
	}
	hw->any = true;
	hw->last = time;
	if (f.is_key) {
		hw->key = time;
		hw->since_key = 0;
	}
	hw->since_key++;
	return status == B2L_HW_NOT ? -1 : status;
}
