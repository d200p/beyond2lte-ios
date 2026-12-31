/*
 * SPDX-License-Identifier: MIT-0
 *
 * tools/ios27/video/mfc27.c: the Galaxy S9's hardware H.264 and HEVC decoders for iOS 27's VideoToolbox: a library inserted into
 * videocodecd (the kernel's boot-arg sweetinject=...;/usr/lib/mfc27.dylib,videocodecd, from the root build's record:
 * tools/ios27/fullroot/steps.d/95-video.sh). It is iOS 16.5's userland/src/mfc_decoder.c brought to iOS 27, for the
 * frames-in-the-client's-surfaces path only (iOS 16.5 decoded in mediaserverd; iOS 27 has no mediaserverd and decodes
 * in videocodecd). The kernel's side is the fork's bsd/dev/starlte_mfc_dec.c, /dev/hakios-mfc
 * (drivers/media/mfc/hakios.mfc_dev.h), which is there when the kernel's one switch is on (docs/ios27/VIDEO.md).
 *
 * What it is to VideoToolbox: one more video decoder for 'avc1' and one for 'hvc1', registered in the process with the
 * call the camera's library uses for its encoder's twin (VTRegisterVideoDecoderWithInfo), under their own names
 * ("org.scion.videodecoder.avc.exynos-mfc", "H.264 (Exynos MFC)", and ".hevc."/"HEVC": not stand-ins for Apple's
 * hardware decoder, whose name they do not take) and marked hardware accelerated, which is what puts them before the
 * software decoders in VideoToolbox's order. The software decoders stay registered behind them, untouched. HEVC is
 * 4:2:0 only, 8 bits (Main) or 10 (round 177 below): the alpha layer and what is not 4:2:0 stay in software.
 * An HEVC stream joined at a CRA or BLA picture (a session's start, a seek) has its RASL pictures dropped here, as the
 * standard has a decoder do (drivers/media/mfc/hakios.mfc_nal.h).
 *
 * Take it or leave it to software, decided before the first frame. Every reason the hardware cannot do a stream is
 * found when the session starts, and answered with "could not find a decoder", on which VideoToolbox goes on to the
 * next decoder in its order, the software one:
 *   - the device is not there (the switch is off), the block could not be started or failed its self-test, it has its
 *     one client already, or it has stopped answering;
 *   - the kernel's reader of the parameter sets leaves the stream (more bits than it takes, not 4:2:0, fields, a crop at the
 *     top or left, too large for the block's memory or for the frames' allowance): its verdict is said;
 *   - the firmware and the reader disagree about the picture, or the picture is not the size the format says;
 *   - the pixel-buffer pool's surfaces are not frames the block can write to (the kernel looks at one: memory in one
 *     piece below 4 GB, rows of the firmware's length, planes large enough).
 * After the first frame there is no going back within a session, so nothing that can be known before is left for later.
 * What can only happen later (the firmware refuses an access unit, flags a picture, stops answering) never shows a
 * broken picture: the kernel marks every frame that is or leans on a damaged one, and such a frame is given to
 * VideoToolbox as dropped, with no picture, until the next IDR picture; a block that stops answering fails the session
 * (VideoToolbox's client makes another, which the dead device then leaves to software).
 *
 * The private interface is the one mfc_decoder.c documents (read from the decoders of iOS 16.5); iOS 27.0.1's
 * VideoToolbox has the same class layout and the same functions (read 12 December 2026, by disassembly: names and
 * behaviour only). Every function is looked up by name; when one is missing nothing is registered.
 *
 * H.264: run on phone 2 on 13 Dec 2026. HEVC: NOT run on a phone on this line. docs/ios27/VIDEO.md has the tests.
 *
 * S10 port, round 136 (Scion-Project/scion-kernel at b5d1759, tools/ios27/video/mfc27.c, MIT-0): built into this tree's
 * library for videocodecd (scripts/build-gpu-library.py, beside userspace/b2l-vtenc.c), which the kernel puts there. The
 * kernel's side is bsd/dev/b2l_mfc.c and b2l_mfc_dec.c, whose device is there unless b2l_mfc=0 or the image has no
 * firmware. What differs: rows are a multiple of 64 bytes, as this phone's GPU reads them (a frame whose rows are not the
 * firmware's is refused by the kernel, and the stream is software's), and a frame's memory may be any.
 * Round 162: H.264 of more than eight bits a sample, or 4:2:2, is decoded here in software (userspace/b2l_h264.h): the block
 * takes neither, and iOS's own decoder in software cannot give such pictures at all. The device is not asked for it.
 * Round 177: HEVC of ten bits a sample (Main 10), in CoreVideo's 'x420' or 'xf20', which is how the block writes them; the
 * colours go on as the stream's description has them (HDR10, HLG), and what only the stream itself says of its light is read
 * here (userspace/b2l_video_facts.h). The kernel is told how many pictures a second the film has, for the block's clock, and
 * says how many shown frames to keep: up to 20 (Scion's PR 1128: with six, the pool of a small film gave a frame out again
 * before the player had shown it).
 * And in mediaplaybackd the two names are made known without the decoders, so that films on the network in HEVC are not taken
 * for ones to decode in software (userspace/b2l_video_answer.h).
 */
#include <CoreFoundation/CoreFoundation.h>
#include <CoreMedia/CoreMedia.h>
#include <CoreVideo/CoreVideo.h>
#include <IOSurface/IOSurfaceRef.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/sysctl.h>
#include <time.h>
#include <unistd.h>

#include "hakios.mfc_dev.h"
#include "hakios.mfc_nal.h"
#include "b2l_h264.h"
#include "b2l_h264_two.h"
#include "b2l_video_answer.h"
#include "b2l_video_facts.h"

#define PROGRAM                 "videocodecd"
#define PLAYER                  "mediaplaybackd"
#define ERR_COULD_NOT_FIND      (-12906)        /* kVTCouldNotFindVideoDecoderErr */
#define ERR_BAD_DATA            (-12909)        /* kVTVideoDecoderBadDataErr */
#define ERR_MALFUNCTION         (-12911)        /* kVTVideoDecoderMalfunctionErr */
#define INFO_ASYNCHRONOUS       1u              /* kVTDecodeInfo_Asynchronous */
#define INFO_DROPPED            2u              /* kVTDecodeInfo_FrameDropped */
#define PENDING_MAX             64
#define RECENT_FRAMES           20              /* the most; how many of them, the kernel says (o.recent) */
#define SLOTS                   32

/* VideoToolbox's and CoreMedia's private functions: looked up, none of them is in the SDK's stubs (mfc27_register) */
static CFTypeID (*VTVideoDecoderGetClassID_)(void);
static void *(*VTVideoDecoderGetCMBaseObject_)(void *decoder);
static OSStatus (*VTDecoderSessionSetPixelBufferAttributes_)(void *session, CFDictionaryRef attributes);
static CVPixelBufferPoolRef (*VTDecoderSessionGetPixelBufferPool_)(void *session);
static OSStatus (*VTDecoderSessionEmitDecodedFrame_)(void *session, void *frame, OSStatus status, uint32_t infoFlags, CVImageBufferRef image);
static OSStatus (*VTRegisterVideoDecoderWithInfo_)(uint32_t codec, CFDictionaryRef info, OSStatus (*create)(uint32_t, CFAllocatorRef, void **));
static OSStatus (*CMDerivedObjectCreate_)(CFAllocatorRef allocator, const void *vtable, CFTypeID classID, void **out);
static void *(*CMBaseObjectGetDerivedStorage_)(void *object);

struct mfc_decoder {
	int fd;                         /* -1 until the session starts */
	uint32_t codec;                 /* HAKIOS_MFC_CODEC_H264 or _HEVC, from the decoder VideoToolbox made */
	struct mfc_au_gate gate;        /* which HEVC RASL pictures are withheld from the block (hakios.mfc_nal.h) */
	void *session;
	int length_size;
	uint8_t *header;                /* the parameter sets, Annex B */
	size_t header_bytes;
	bool opened;                    /* the kernel has a session */
	bool drained;                   /* the block has finished it: the next IDR picture opens another */
	bool checked;                   /* one of the pool's surfaces has been shown to the kernel, and will do */
	bool failed;                    /* the session cannot go on: every frame from here is an error */
	int32_t width, height;
	uint32_t stream_room;
	CVPixelBufferRef slot[SLOTS];   /* the frames the block holds, by the kernel's slot: ours to keep from the pool until it lets go */
	CFTypeRef matrix, primaries, transfer;
	CVPixelBufferRef recent[RECENT_FRAMES]; /* the last frames emitted, kept a little (see emit) */
	unsigned recent_at, recent_most;
	struct video_pace pace;
	uint32_t fps;
	struct video_light light;       /* of the stream's own messages; `lit`: which of them the format says already */
	uint32_t lit;
	CVPixelBufferRef spare;         /* a frame from the pool that nothing was decoded into */
	uint32_t next_tag;
	void *pending[PENDING_MAX];     /* frameRefCons not yet shown, by tag % PENDING_MAX */
	bool pending_set[PENDING_MAX];
	uint8_t *stream;
	size_t stream_bytes;
	uint32_t n_in, n_out, n_dropped;
	struct h264_dec *soft;          /* what the block cannot read, read here */
	struct h264_two two;
	uint64_t soft_ns, soft_most;
};

/*
 * A pool whose surfaces would not do was found only at a first frame (VideoToolbox gave no pool when the session
 * started): that session failed, and so that the next does not fail the same way, no more are taken in this process.
 */
static bool no_more;

static void say(const char *format, ...) __attribute__((format(printf, 1, 2)));

static void
say(const char *format, ...)
{
	static int console = -1;
	char line[300];
	va_list ap;
	int n = snprintf(line, sizeof(line), "B2LMFC[%d]: ", getpid());

	va_start(ap, format);
	n += vsnprintf(line + n, sizeof(line) - (size_t)n, format, ap);
	va_end(ap);
	if (n > (int)sizeof(line) - 2) {
		n = sizeof(line) - 2;
	}
	line[n++] = '\n';
	if (console < 0) {
		console = open("/dev/console", O_WRONLY | O_NOCTTY | O_NONBLOCK);
	}
	(void)write(console >= 0 ? console : 2, line, (size_t)n);
}

static struct mfc_decoder *
storage(void *decoder)
{
	return CMBaseObjectGetDerivedStorage_(VTVideoDecoderGetCMBaseObject_(decoder));
}

/* one NAL unit after an Annex B start code; false when there is no memory for it (the buffer is then gone) */
static bool
append(uint8_t **to, size_t *at, size_t *room, const uint8_t *from, size_t bytes)
{
	static const uint8_t start[4] = { 0, 0, 0, 1 };

	if (*at + bytes + 4 > *room) {
		*room = (*at + bytes + 4) * 2;
		*to = reallocf(*to, *room);
		if (*to == NULL) {
			*room = 0;
			return false;
		}
	}
	memcpy(*to + *at, start, 4);
	memcpy(*to + *at + 4, from, bytes);
	*at += bytes + 4;
	return true;
}

static void
slots_free(struct mfc_decoder *d, uint32_t keep)
{
	for (unsigned i = 0; i < SLOTS; i++) {
		if (d->slot[i] != NULL && !(keep & (1u << i))) {
			CVPixelBufferRelease(d->slot[i]);
			d->slot[i] = NULL;
		}
	}
}

static const char *
verdict_text(uint32_t verdict)
{
	/* enum mfc_verdict of drivers/media/mfc/hakios.mfc_stream.h, in its order */
	static const char *const text[] = { "taken", "more bits a sample than the block is given (ten, in HEVC)", "not 4:2:0", "too large a picture",
		"a session does not fit the block's memory", "a crop at the top or left", "fields may follow",
		"its frames would take too much memory" };

	return verdict < sizeof(text) / sizeof(text[0]) ? text[verdict] : "a verdict this library does not know";
}

/* a session in the kernel for the header: true with *o filled; false with the reason said (the stream is software's) */
static bool
open_block(struct mfc_decoder *d, struct hakios_mfc27_open *o)
{
	slots_free(d, 0);
	if (d->opened) {
		(void)ioctl(d->fd, HAKIOS_MFC27_CLOSE);
		d->opened = false;
	}
	memset(o, 0, sizeof(*o));
	o->abi = HAKIOS_MFC_ABI;
	o->codec = d->codec;
	o->header = (uint64_t)(uintptr_t)d->header;
	o->header_bytes = (uint32_t)d->header_bytes;
	if (ioctl(d->fd, HAKIOS_MFC27_OPEN, o) != 0) {
		say("the block does not take the stream (errno %d): software", errno);
		return false;
	}
	if (o->verdict != 0) {
		say("the stream is left to software: %s", verdict_text(o->verdict));
		return false;
	}
	d->opened = true;
	d->drained = false;
	d->stream_room = o->stream_room;
	d->recent_most = o->recent < 1 ? 1 : o->recent > RECENT_FRAMES ? RECENT_FRAMES : o->recent;
	mfc_au_gate_start(&d->gate);
	return true;
}

static void
close_block(struct mfc_decoder *d)
{
	slots_free(d, 0);
	if (d->spare != NULL) {
		CVPixelBufferRelease(d->spare);
		d->spare = NULL;
	}
	if (d->fd >= 0) {
		close(d->fd);           /* the kernel ends the session and lets go of every frame */
		d->fd = -1;
	}
	d->opened = false;
}

/* a frame from the session's pool (the spare one first); NULL when there is none to be had */
static CVPixelBufferRef
frame_from_pool(struct mfc_decoder *d)
{
	CVPixelBufferRef image = d->spare;
	CVPixelBufferPoolRef pool;

	d->spare = NULL;
	if (image != NULL) {
		return image;
	}
	pool = VTDecoderSessionGetPixelBufferPool_(d->session);
	if (pool == NULL || CVPixelBufferPoolCreatePixelBuffer(NULL, pool, &image) != kCVReturnSuccess) {
		return NULL;
	}
	return image;
}

/* would the kernel take this frame's surface? said when not */
static bool
frame_will_do(struct mfc_decoder *d, CVPixelBufferRef image)
{
	static const char *const why[] = { "", "the kernel finds no such surface",
		"it is not two planes of 4:2:0 with the stream's bits a sample",
		"its memory could not be held", "its rows or planes are not the firmware's shape" };
	IOSurfaceRef surface = CVPixelBufferGetIOSurface(image);
	struct hakios_mfc27_check check = { .surface = surface != NULL ? IOSurfaceGetID(surface) : 0, .why = 0 };

	if (surface == NULL) {
		say("the pool's frames have no surface: software");
		return false;
	}
	if (ioctl(d->fd, HAKIOS_MFC27_CHECK, &check) != 0) {
		say("the kernel would not look at a frame (errno %d): software", errno);
		return false;
	}
	if (check.why != HAKIOS_MFC_WHY_OK) {
		say("a frame of the pool will not do: %s (%zu bytes a row): software", check.why < sizeof(why) / sizeof(why[0]) ? why[check.why] :
		    "for a reason this library does not know", CVPixelBufferGetBytesPerRowOfPlane(image, 0));
		return false;
	}
	return true;
}

static CFNumberRef
number(int32_t value)
{
	return CFNumberCreate(NULL, kCFNumberSInt32Type, &value);
}

/*
 * The pool's frames, as VideoToolbox is asked for them: rows of the length the kernel asks the firmware for (the width up to 64),
 * planes on 256 bytes, and below the picture the rows the firmware may write past it (BELOW). BLOCK: for the block to write.
 */
static bool
ask_for_frames(struct mfc_decoder *d, CMVideoFormatDescriptionRef format, CMVideoDimensions size, int32_t below, bool block, bool ten)
{
	d->width = size.width;
	d->height = size.height;

	CFBooleanRef full = CMFormatDescriptionGetExtension(format, kCMFormatDescriptionExtension_FullRangeVideo);
	const bool whole = full != NULL && CFGetTypeID(full) == CFBooleanGetTypeID() && CFBooleanGetValue(full);
	int32_t pixel = ten ? (whole ? kCVPixelFormatType_420YpCbCr10BiPlanarFullRange : kCVPixelFormatType_420YpCbCr10BiPlanarVideoRange) :
	    whole ? kCVPixelFormatType_420YpCbCr8BiPlanarFullRange : kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange;

#define KEEP(to, key) do { CFTypeRef v = CMFormatDescriptionGetExtension(format, key); d->to = v != NULL ? CFRetain(v) : NULL; } while (0)
	KEEP(matrix, kCMFormatDescriptionExtension_YCbCrMatrix);
	KEEP(primaries, kCMFormatDescriptionExtension_ColorPrimaries);
	KEEP(transfer, kCMFormatDescriptionExtension_TransferFunction);
#undef KEEP
	d->lit = (CMFormatDescriptionGetExtension(format, kCMFormatDescriptionExtension_MasteringDisplayColorVolume) != NULL ? LIGHT_MASTERING : 0) |
	    (CMFormatDescriptionGetExtension(format, kCMFormatDescriptionExtension_ContentLightLevelInfo) != NULL ? LIGHT_CONTENT : 0) |
	    (CMFormatDescriptionGetExtension(format, CFSTR("AmbientViewingEnvironment")) != NULL ? LIGHT_AMBIENT : 0);
	CFNumberRef pixel_n = number(pixel), width_n = number(size.width), height_n = number(size.height), one_n = number(1),
	    align_row_n = number(64), align_plane_n = number(256), extra_n = number(below);
	const void *surface_keys[] = { CFSTR(HAKIOS_MFC_FRAME_KEY) };
	const void *surface_values[] = { one_n };
	CFDictionaryRef surface = CFDictionaryCreate(NULL, surface_keys, surface_values, block ? 1 : 0, &kCFTypeDictionaryKeyCallBacks,
	    &kCFTypeDictionaryValueCallBacks);
	const void *keys[] = { kCVPixelBufferPixelFormatTypeKey, kCVPixelBufferWidthKey, kCVPixelBufferHeightKey,
		kCVPixelBufferIOSurfacePropertiesKey, kCVPixelBufferBytesPerRowAlignmentKey, kCVPixelBufferPlaneAlignmentKey,
		kCVPixelBufferExtendedPixelsBottomKey };
	const void *values[] = { pixel_n, width_n, height_n, surface, align_row_n, align_plane_n, extra_n };
	CFDictionaryRef attributes = CFDictionaryCreate(NULL, keys, values, 7, &kCFTypeDictionaryKeyCallBacks,
	    &kCFTypeDictionaryValueCallBacks);
	OSStatus status = VTDecoderSessionSetPixelBufferAttributes_(d->session, attributes);

	CFRelease(attributes);
	CFRelease(surface);
	CFRelease(pixel_n);
	CFRelease(width_n);
	CFRelease(height_n);
	CFRelease(one_n);
	CFRelease(align_row_n);
	CFRelease(align_plane_n);
	CFRelease(extra_n);
	if (status != noErr) {
		say("VideoToolbox does not take the frames' attributes (%d): software", (int)status);
		return false;
	}
	return true;
}

static uint64_t
now_ns(void)
{
	return clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
}

/* A stream the block has no eyes for, begun in software: true when it is ours. False says nothing: the block is asked next. */
static bool
soft_begin(struct mfc_decoder *d, CMVideoFormatDescriptionRef format, CMVideoDimensions size, size_t count)
{
	struct h264_dec *h = h264_new();
	const uint8_t *set;
	size_t bytes;
	pthread_attr_t attributes;
	bool two = false;

	for (size_t i = 0; i < count && h != NULL; i++) {
		if (CMVideoFormatDescriptionGetH264ParameterSetAtIndex(format, i, &set, &bytes, NULL, NULL) != noErr || h264_sets(h, set, bytes) != NULL) {
			h264_free(h);
			return false;
		}
	}
	if (h == NULL || (h->depth == 8 && h->chroma == 1) || h->width != size.width || h->height != size.height || ((h->width | h->height) & 1) ||
	    !h264_ready(h) || !ask_for_frames(d, format, size, 0, false, false)) {
		h264_free(h);
		return false;
	}
	d->soft = h;
	d->recent_most = 6;
	if (pthread_attr_init(&attributes) == 0) {
		(void)pthread_attr_set_qos_class_np(&attributes, QOS_CLASS_USER_INITIATED, 0);
		two = h264_two_begin(&d->two, h, &attributes);
		(void)pthread_attr_destroy(&attributes);
	} else {
		d->two.d = h;
	}
	say("an H.264 session of %dx%d with %d bits a sample, 4:2:%d: the block takes eight and 4:2:0, so it is read here, on %s", size.width,
	    size.height, h->depth, h->chroma == 1 ? 0 : 2, two ? "two threads" : "one thread");
	return true;
}

static OSStatus
start_session(void *decoder, void *session, CMVideoFormatDescriptionRef format)
{
	struct mfc_decoder *d = storage(decoder);
	CMVideoDimensions size = CMVideoFormatDescriptionGetDimensions(format);
	struct hakios_mfc27_open o;
	size_t count = 0, room = 0;
	const uint8_t *set;
	size_t bytes;
	/* the two calls have one shape; HEVC's gives the VPS, the SPS and the PPS (and any SEI the description carries) */
	OSStatus (*const sets)(CMFormatDescriptionRef, size_t, const uint8_t **, size_t *, size_t *, int *) =
	    d->codec == HAKIOS_MFC_CODEC_HEVC ? CMVideoFormatDescriptionGetHEVCParameterSetAtIndex : CMVideoFormatDescriptionGetH264ParameterSetAtIndex;

	d->session = session;
	if (sets(format, 0, NULL, NULL, &count, &d->length_size) != noErr || count == 0 || d->length_size < 1 || d->length_size > 4) {
		say("no parameter sets in the format: software");
		return ERR_COULD_NOT_FIND;
	}
	for (size_t i = 0; i < count; i++) {
		if (sets(format, i, &set, &bytes, NULL, NULL) != noErr || !append(&d->header, &d->header_bytes, &room, set, bytes)) {
			return ERR_COULD_NOT_FIND;
		}
	}
	if (d->codec == HAKIOS_MFC_CODEC_H264 && soft_begin(d, format, size, count)) {
		return noErr;
	}
	d->fd = open(HAKIOS_MFC_DEV, O_RDWR);
	if (d->fd < 0) {
		say("%s: %s: software", HAKIOS_MFC_DEV, errno == EBUSY ? "another session has the block" : errno == ENOENT ?
		    "not there (the kernel's switch is off)" : errno == ENXIO ? "the block could not be started, or failed its self-test" : strerror(errno));
		return ERR_COULD_NOT_FIND;
	}
	if (!open_block(d, &o)) {
		close_block(d);
		return ERR_COULD_NOT_FIND;
	}
	if ((int32_t)o.width != size.width || (int32_t)o.height != size.height || o.rows < o.height || o.rows - o.height > 4096) {
		say("the stream's picture is %ux%u (%u rows a frame), its format says %dx%d: software", o.width, o.height, o.rows, size.width,
		    size.height);
		close_block(d);
		return ERR_COULD_NOT_FIND;
	}
	if (!ask_for_frames(d, format, size, (int32_t)(o.rows - o.height), true, o.depth == 10)) {
		close_block(d);
		return ERR_COULD_NOT_FIND;
	}
	/* one of the pool's frames shown to the kernel now, while the stream can still go to software */
	d->spare = frame_from_pool(d);
	if (d->spare != NULL) {
		if (!frame_will_do(d, d->spare)) {
			close_block(d);
			return ERR_COULD_NOT_FIND;
		}
		d->checked = true;
	}
	say("an %s session of %dx%d on the block: %zu parameter sets, %u slots, frames of %u bytes a row and %u rows, %u shown ones kept%s",
	    d->codec != HAKIOS_MFC_CODEC_HEVC ? "H.264" : o.depth == 10 ? "HEVC 10-bit" : "HEVC", size.width, size.height, count, o.slots, o.stride, o.rows,
	    d->recent_most,
	    d->checked ? "" : " (no pool yet: its frames are looked at with the first one)");
	return noErr;
}

/* what the stream itself says of its light (video_light_read), on a picture */
static void
light_attach(CVPixelBufferRef image, CFStringRef key, const uint8_t *from, CFIndex bytes, uint32_t has)
{
	CFDataRef data = has != 0 ? CFDataCreate(NULL, from, bytes) : NULL;

	if (data != NULL) {
		CVBufferSetAttachment(image, key, data, kCVAttachmentMode_ShouldPropagate);
		CFRelease(data);
	}
}

/* a frame, or a dropped one (no image), goes back to VideoToolbox: its frameRefCon by its tag */
static void
emit(struct mfc_decoder *d, uint32_t tag, CVPixelBufferRef image)
{
	uint32_t i = tag % PENDING_MAX;

	if (!d->pending_set[i]) {
		return;
	}
	d->pending_set[i] = false;
	if (image == NULL) {
		d->n_dropped++;
		mfc_au_gate_fault(&d->gate);    /* what leans on this one is not sound until the next sync frame */
		VTDecoderSessionEmitDecodedFrame_(d->session, d->pending[i], noErr, INFO_DROPPED, NULL);
		return;
	}
	if (d->matrix != NULL) {
		CVBufferSetAttachment(image, kCVImageBufferYCbCrMatrixKey, d->matrix, kCVAttachmentMode_ShouldPropagate);
	}
	if (d->primaries != NULL) {
		CVBufferSetAttachment(image, kCVImageBufferColorPrimariesKey, d->primaries, kCVAttachmentMode_ShouldPropagate);
	}
	if (d->transfer != NULL) {
		CVBufferSetAttachment(image, kCVImageBufferTransferFunctionKey, d->transfer, kCVAttachmentMode_ShouldPropagate);
	}
	if (d->light.has != 0) {
		light_attach(image, kCVImageBufferMasteringDisplayColorVolumeKey, d->light.mastering, sizeof(d->light.mastering), d->light.has & LIGHT_MASTERING);
		light_attach(image, kCVImageBufferContentLightLevelInfoKey, d->light.content, sizeof(d->light.content), d->light.has & LIGHT_CONTENT);
		light_attach(image, kCVImageBufferAmbientViewingEnvironmentKey, d->light.ambient, sizeof(d->light.ambient), d->light.has & LIGHT_AMBIENT);
	}
	d->n_out++;
	VTDecoderSessionEmitDecodedFrame_(d->session, d->pending[i], noErr, 0, image);
	/*
	 * The frame crosses to the client's process after this returns, and until the client has it nothing says it is in
	 * use: released now, the pool gives it out again and the next picture overwrites it (seen on the phone on iOS 16.5:
	 * frame 0 with frame 1's picture). So the last few stay held.
	 */
	CVPixelBufferRetain(image);
	if (d->recent[d->recent_at] != NULL) {
		CVPixelBufferRelease(d->recent[d->recent_at]);
	}
	d->recent[d->recent_at] = image;
	d->recent_at = (d->recent_at + 1) % d->recent_most;
}

/*
 * One access unit (or, with no stream, one step of a drain) to the block, with a frame of the pool to decode into.
 * noErr; ERR_BAD_DATA (the firmware refuses this access unit: it is dropped, the session goes on); ERR_MALFUNCTION (the
 * session cannot go on).
 */
static OSStatus
decode_unit(struct mfc_decoder *d, const uint8_t *stream, size_t bytes, uint32_t tag, bool sync, bool *finished)
{
	struct hakios_mfc27_decode request;
	CVPixelBufferRef image = frame_from_pool(d);
	IOSurfaceRef surface;

	if (image == NULL) {
		say("the pool gives no frame");
		return ERR_MALFUNCTION;
	}
	if (!d->checked) {
		if (!frame_will_do(d, image)) {
			/* too late for software in this session: it fails, and this process takes no more (see no_more) */
			CVPixelBufferRelease(image);
			no_more = true;
			return ERR_MALFUNCTION;
		}
		d->checked = true;
	}
	surface = CVPixelBufferGetIOSurface(image);
	memset(&request, 0, sizeof(request));
	request.stream = (uint64_t)(uintptr_t)stream;
	request.bytes = (uint32_t)bytes;
	request.tag = tag;
	request.surface = surface != NULL ? IOSurfaceGetID(surface) : 0;
	request.flags = (stream == NULL ? HAKIOS_MFC_DRAIN : 0) | (sync ? HAKIOS_MFC_SYNC : 0) | HAKIOS_MFC_FPS(d->fps);
	if (ioctl(d->fd, HAKIOS_MFC27_DECODE, &request) != 0) {
		int why = errno;

		d->spare = image;       /* not taken: the next access unit's */
		if (why == EBADMSG || why == EFBIG) {
			return ERR_BAD_DATA;    /* the kernel marks what leans on it damaged, until the next IDR picture */
		}
		say("a decode fails (errno %d): the session is over", why);
		return ERR_MALFUNCTION;
	}
	if (finished != NULL) {
		*finished = request.finished != 0;
	}
	if (request.slot >= 0 && request.slot < SLOTS) {
		if (d->slot[request.slot] != NULL) {
			CVPixelBufferRelease(d->slot[request.slot]);
		}
		d->slot[request.slot] = image;
	} else {
		d->spare = image;
	}
	if (request.shown) {
		bool sound = !request.shown_damaged && request.shown_slot >= 0 && request.shown_slot < SLOTS && d->slot[request.shown_slot] != NULL;

		emit(d, request.shown_tag, sound ? d->slot[request.shown_slot] : NULL);
	}
	slots_free(d, request.held);
	return noErr;
}

/* One access unit of a stream that is read here: its picture is given back before this returns (decoding order, as the block's). */
static void
soft_frame(struct mfc_decoder *d, void *frame, const uint8_t *source, size_t bytes)
{
	const uint32_t tag = d->next_tag++ & 0x7FFFFFFF;
	CVPixelBufferRef image = frame_from_pool(d);
	uint64_t ns = now_ns();
	int shown = 0;

	d->pending[tag % PENDING_MAX] = frame;
	d->pending_set[tag % PENDING_MAX] = true;
	d->n_in++;
	if (image != NULL && CVPixelBufferGetPlaneCount(image) == 2 && CVPixelBufferLockBaseAddress(image, 0) == kCVReturnSuccess) {
		shown = h264_two_decode(&d->two, source, bytes, d->length_size, CVPixelBufferGetBaseAddressOfPlane(image, 0),
		    CVPixelBufferGetBytesPerRowOfPlane(image, 0), CVPixelBufferGetBaseAddressOfPlane(image, 1), CVPixelBufferGetBytesPerRowOfPlane(image, 1));
		(void)CVPixelBufferUnlockBaseAddress(image, 0);
	} else if (d->n_dropped == 0) {
		say("no frame to write to (%s): the picture is dropped", image == NULL ? "the pool gives none" : "it cannot be reached");
	}
	ns = now_ns() - ns;
	d->soft_ns += ns;
	d->soft_most = ns > d->soft_most ? ns : d->soft_most;
	emit(d, tag, shown == 1 ? image : NULL);
	if (image != NULL && shown != 1 && d->spare == NULL) {
		d->spare = image;
	} else if (image != NULL) {
		CVPixelBufferRelease(image);
	}
	if (d->n_in == 120) {
		say("the first 120 pictures read here: %u shown, %llu us each, %llu at most", d->n_out, d->soft_ns / d->n_in / 1000, d->soft_most / 1000);
	}
}

static OSStatus
decode_frame(void *decoder, void *frame, CMSampleBufferRef sample, uint32_t flags, uint32_t *info)
{
	struct mfc_decoder *d = storage(decoder);
	CMBlockBufferRef block = CMSampleBufferGetDataBuffer(sample);
	size_t total = block != NULL ? CMBlockBufferGetDataLength(block) : 0, at = 0, out = 0, room = d->stream_bytes;
	uint8_t *source = malloc(total + 1);
	bool idr = false, whole = true;
	uint32_t au = 0;
	struct hakios_mfc27_open o;
	OSStatus status;

	(void)flags;
	if (info != NULL) {
		*info = INFO_ASYNCHRONOUS;      /* a frame may come after this returns */
	}
	if (d->failed || source == NULL || block == NULL || CMBlockBufferCopyDataBytes(block, 0, total, source) != kCMBlockBufferNoErr) {
		free(source);
		VTDecoderSessionEmitDecodedFrame_(d->session, frame, d->failed ? ERR_MALFUNCTION : ERR_BAD_DATA, 0, NULL);
		return noErr;
	}
	if (d->soft != NULL) {
		soft_frame(d, frame, source, total);
		free(source);
		return noErr;
	}
	/* length-prefixed NAL units to Annex B; a sync frame's slice (H.264 IDR; HEVC IDR, BLA, CRA) makes the access unit one a session can start at */
	while (at + (size_t)d->length_size <= total) {
		size_t unit = 0;

		for (int i = 0; i < d->length_size; i++) {
			unit = (unit << 8) | source[at + (size_t)i];
		}
		at += (size_t)d->length_size;
		if (unit > total - at) {
			whole = false;
			break;
		}
		if (unit > 0) {
			au |= mfc_nal_flags(d->codec, source[at]);
			if (d->codec == HAKIOS_MFC_CODEC_HEVC) {
				(void)video_light_read(&d->light, source + at, unit);
				d->light.has &= ~d->lit;        /* VideoToolbox gives those on itself */
			}
		}
		if (!append(&d->stream, &out, &room, source + at, unit)) {
			break;
		}
		at += unit;
	}
	d->stream_bytes = room;
	free(source);
	idr = (au & MFC_AU_SYNC) != 0;
	if (d->stream == NULL || out == 0) {
		/* nothing to decode in it (or no memory for it): this one is an error, the session goes on */
		VTDecoderSessionEmitDecodedFrame_(d->session, frame, ERR_BAD_DATA, 0, NULL);
		return noErr;
	}
	if (d->drained) {
		/*
		 * After FinishDelayedFrames (a seek, the end of a loop) the firmware's instance has finished: a new one starts at
		 * a sync frame. What comes before that one has lost its references, and is dropped.
		 */
		if (!idr) {
			d->n_dropped++;
			VTDecoderSessionEmitDecodedFrame_(d->session, frame, noErr, INFO_DROPPED, NULL);
			return noErr;
		}
		if (!open_block(d, &o)) {
			d->failed = true;
			VTDecoderSessionEmitDecodedFrame_(d->session, frame, ERR_MALFUNCTION, 0, NULL);
			return noErr;
		}
	}
	{
		/* the picture's time, by which the gate tells a seek from a stream that goes on (hakios.mfc_nal.h) */
		const CMTime when = CMSampleBufferGetPresentationTimeStamp(sample);
		const bool known = (when.flags & kCMTimeFlags_Valid) != 0 && when.timescale > 0;

		const int64_t at_us = known ? (int64_t)((double)when.value * 1000000.0 / when.timescale) : 0;

		mfc_au_gate_stamp(&d->gate, au, known, at_us);
		d->fps = video_pace_next(&d->pace, known, at_us, now_ns() / 1000);
	}
	if (!mfc_au_gate_take(&d->gate, au)) {
		/* HEVC: a RASL picture after the CRA or BLA picture this session began at or a seek landed on (or after an error): its references are gone */
		d->n_dropped++;
		VTDecoderSessionEmitDecodedFrame_(d->session, frame, noErr, INFO_DROPPED, NULL);
		return noErr;
	}
	uint32_t tag = d->next_tag++ & 0x7FFFFFFF, slot = tag % PENDING_MAX;

	if (d->pending_set[slot]) {
		/* the block shows every frame within its few buffers: this cannot be, but VideoToolbox must hear about each */
		d->n_dropped++;
		VTDecoderSessionEmitDecodedFrame_(d->session, d->pending[slot], noErr, INFO_DROPPED, NULL);
	}
	d->pending[slot] = frame;
	d->pending_set[slot] = true;
	d->n_in++;
	/* an access unit that is not whole, or larger than a raw picture, goes to the kernel all the same: it answers EFBIG or the firmware refuses it, and marks what follows */
	status = decode_unit(d, d->stream, whole ? out : (size_t)d->stream_room + 1, tag, idr, NULL);
	if (status == ERR_MALFUNCTION) {
		d->failed = true;
		d->pending_set[slot] = false;
		VTDecoderSessionEmitDecodedFrame_(d->session, frame, ERR_MALFUNCTION, 0, NULL);
	} else if (status != noErr) {
		emit(d, tag, NULL);     /* dropped: no picture */
	}
	return noErr;
}

static OSStatus
finish_delayed(void *decoder)
{
	struct mfc_decoder *d = storage(decoder);
	bool finished = false, waiting = false;

	/*
	 * The session shows each picture at the call that decoded it (decoding order: the kernel asks the firmware for it),
	 * so as a rule nothing waits here, and nothing is done: AVPlayer asks for the delayed frames after the first picture
	 * of a film, and a drain there would end the firmware's instance and cost every picture up to the next IDR one.
	 * Only when the block did hold something back is it drained.
	 */
	for (int i = 0; i < PENDING_MAX; i++) {
		waiting = waiting || d->pending_set[i];
	}
	if (!waiting) {
		return noErr;
	}
	for (int i = 0; d->opened && !d->drained && !d->failed && !finished && i < PENDING_MAX; i++) {
		if (decode_unit(d, NULL, 0, 0, false, &finished) != noErr) {
			break;
		}
	}
	d->drained = d->opened;
	slots_free(d, 0);
	/* what the block never showed comes back as dropped */
	for (int i = 0; i < PENDING_MAX; i++) {
		if (d->pending_set[i]) {
			d->pending_set[i] = false;
			d->n_dropped++;
			VTDecoderSessionEmitDecodedFrame_(d->session, d->pending[i], noErr, INFO_DROPPED, NULL);
		}
	}
	return noErr;
}

static Boolean
can_accept(void *decoder, CMFormatDescriptionRef format)
{
	(void)decoder, (void)format;
	return false;           /* a new format is a new session (the block's instance is sized for one stream) */
}

static OSStatus
copy_supported(void *decoder, CFDictionaryRef *out)
{
	(void)decoder;
	*out = CFDictionaryCreate(NULL, NULL, NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
	return noErr;
}

static void
finalize(void *object)
{
	struct mfc_decoder *d = CMBaseObjectGetDerivedStorage_(object);

	if (d->fd >= 0) {
		say("the session ends: %u access units in, %u frames out, %u dropped%s", d->n_in, d->n_out, d->n_dropped,
		    d->failed ? "; it had failed" : "");
	}
	if (d->soft != NULL) {
		say("the session read here ends: %u access units in, %u frames out, %u dropped, %llu us each, %llu at most", d->n_in, d->n_out, d->n_dropped,
		    d->n_in > 0 ? d->soft_ns / d->n_in / 1000 : 0, d->soft_most / 1000);
		h264_two_end(&d->two);
		h264_free(d->soft);
	}
	for (unsigned i = 0; i < RECENT_FRAMES; i++) {
		if (d->recent[i] != NULL) {
			CVPixelBufferRelease(d->recent[i]);
		}
	}
	close_block(d);
	free(d->header);
	free(d->stream);
	if (d->matrix != NULL) {
		CFRelease(d->matrix);
	}
	if (d->primaries != NULL) {
		CFRelease(d->primaries);
	}
	if (d->transfer != NULL) {
		CFRelease(d->transfer);
	}
}

static const struct {
	uint64_t version;
	size_t storage;
	void *equal, *invalidate;
	void (*finalize)(void *);
	void *copy_description, *copy_property, *set_property, *barrier, *protocol;
} base_class = { 1, sizeof(struct mfc_decoder), NULL, NULL, finalize, NULL, NULL, NULL, NULL, NULL };

static const struct {
	uint64_t version;
	OSStatus (*start)(void *, void *, CMVideoFormatDescriptionRef);
	OSStatus (*decode)(void *, void *, CMSampleBufferRef, uint32_t, uint32_t *);
	OSStatus (*copy_supported)(void *, CFDictionaryRef *);
	void *set_properties, *copy_serializable;
	Boolean (*can_accept)(void *, CMFormatDescriptionRef);
	OSStatus (*finish)(void *);
	void *later[4];
} decoder_class = { 3, start_session, decode_frame, copy_supported, NULL, NULL, can_accept, finish_delayed, { NULL, NULL, NULL, NULL } };

static const struct { void *zero; const void *base, *derived; } vtable = { NULL, &base_class, &decoder_class };

/* a decoder object, which costs nothing: the device is opened when a session starts, so that a decoder made and never used holds nothing */
static OSStatus
create(uint32_t codec, CFAllocatorRef allocator, void **out)
{
	void *object = NULL;
	OSStatus status;

	if ((codec != 'avc1' && codec != 'hvc1') || no_more) {
		return ERR_COULD_NOT_FIND;      /* VideoToolbox goes on to the software decoder */
	}
	status = CMDerivedObjectCreate_(allocator, &vtable, VTVideoDecoderGetClassID_(), &object);
	if (status != noErr) {
		return status;
	}
	struct mfc_decoder *d = CMBaseObjectGetDerivedStorage_(object);

	memset(d, 0, sizeof(*d));
	d->fd = -1;
	d->codec = codec == 'hvc1' ? HAKIOS_MFC_CODEC_HEVC : HAKIOS_MFC_CODEC_H264;
	*out = object;
	return noErr;
}

/*
 * Is the kernel's video codec block switched on? Then /dev/hakios-mfc is there from boot (the block itself is started
 * when the device is first opened).
 */
static bool
kernel_has_mfc(void)
{
	return access(HAKIOS_MFC_DEV, F_OK) == 0;
}

static void
mfc27_register(void)
{
	void *vt = dlopen("/System/Library/Frameworks/VideoToolbox.framework/VideoToolbox", RTLD_NOW | RTLD_GLOBAL);
	void *cm = dlopen("/System/Library/Frameworks/CoreMedia.framework/CoreMedia", RTLD_NOW | RTLD_GLOBAL);

	if (vt == NULL || cm == NULL) {
		say("no VideoToolbox or CoreMedia: nothing registered");
		return;
	}
#define LOOK(from, name) (name##_ = dlsym(from, #name))
	if (!LOOK(vt, VTVideoDecoderGetClassID) || !LOOK(vt, VTVideoDecoderGetCMBaseObject) || !LOOK(vt, VTDecoderSessionSetPixelBufferAttributes) ||
	    !LOOK(vt, VTDecoderSessionGetPixelBufferPool) || !LOOK(vt, VTDecoderSessionEmitDecodedFrame) || !LOOK(vt, VTRegisterVideoDecoderWithInfo) ||
	    !LOOK(cm, CMDerivedObjectCreate) || !LOOK(cm, CMBaseObjectGetDerivedStorage)) {
		say("something of VideoToolbox's is not where it was: the hardware decoder is not registered, video stays in software");
		return;
	}
#undef LOOK
	/* the keys by their values, as VideoToolbox's own registrations of iOS 27.0.1 have them */
	const void *keys[] = { CFSTR("DecoderID"), CFSTR("DecoderName"), CFSTR("VTIsHardwareAccelerated") };
	static const struct { uint32_t codec; CFStringRef id, name; } decoders[] = {
		{ 'avc1', CFSTR("org.scion.videodecoder.avc.exynos-mfc"), CFSTR("H.264 (Exynos MFC)") },
		{ 'hvc1', CFSTR("org.scion.videodecoder.hevc.exynos-mfc"), CFSTR("HEVC (Exynos MFC)") },
	};
	OSStatus status[2];

	for (unsigned i = 0; i < 2; i++) {
		const void *values[] = { decoders[i].id, decoders[i].name, kCFBooleanTrue };
		CFDictionaryRef info = CFDictionaryCreate(NULL, keys, values, 3, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);

		status[i] = VTRegisterVideoDecoderWithInfo_(decoders[i].codec, info, create);
		CFRelease(info);
	}
	say("the Exynos MFC's decoders registered for 'avc1' (%d) and 'hvc1' (%d); the software decoders stay behind them", (int)status[0],
	    (int)status[1]);
}

__attribute__((constructor))
static void
mfc27_init(void)
{
	const char *name = getprogname();

	if (name != NULL && strcmp(name, PLAYER) == 0) {
		char args[2048];
		size_t size = sizeof(args) - 1;

		if (sysctlbyname("kern.bootargs", args, &size, NULL, 0) != 0) {
			size = 0;
		}
		args[size < sizeof(args) ? size : sizeof(args) - 1] = 0;
		say("in %s: H.264 and HEVC said to be decoded by hardware, in " PROGRAM ": %d of 2 (-1: they are not)", name,
		    video_answer(args, dlopen(VIDEO_ANSWER_TOOLBOX, RTLD_NOW | RTLD_GLOBAL)));
		return;
	}
	if (name == NULL || strcmp(name, PROGRAM) != 0) {
		return;
	}
	if (!kernel_has_mfc()) {
		say("in %s: the kernel's video codec block is off (no " HAKIOS_MFC_DEV "): nothing registered, video is decoded as it was", name);
		return;
	}
	mfc27_register();
}
