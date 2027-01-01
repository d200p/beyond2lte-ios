/*
 * SPDX-License-Identifier: MIT-0
 *
 * The formats the S9's streams offer on iOS 27 (cam.dylib, HAKIOS_CAMERA_N104), in place of camera_device.c's two.
 *
 * Why: on iOS 27 the capture stack makes the cameras' AVCaptureDevice formats, and from them the session presets, out of
 * CMCapture's N104/AVCaptureSession.plist (the iPhone 11's). Each AVCaptureDeviceFormat there names a stream format of
 * the plist's FigCaptureStreamFormats ("12MP" names "Photo", "1080p30" names "Video-FullSensor-FES-30", ...), and the
 * named format is looked for in the stream's SupportedFormatsArray. An AVCaptureDeviceFormat whose stream format is not
 * found is dropped; a preset whose format is dropped is not supported. iOS 27.0.1's CMCapture (24A446's shared cache,
 * csu_resolveFormatIndexForNamedStreamFormat, read 17 November 2026: its logic only) takes the first entry of
 * SupportedFormatsArray, Experimental ones left out, for which all of these hold:
 *   SensorWidth and SensorHeight are the plist's;
 *   VideoIsBinned is the plist's Binned; SensorHDRMode > 0 is its HDR;
 *   FrontEndScalerOutputWidth and ...Height are both > 0 exactly when the plist says FES, and then are its FESWidth and
 *   FESHeight;
 *   SIFREnabled is the plist's (and, both on, SIFRBinningFactor the same, 0 counting as 1);
 *   VideoMaxFrameRate is the plist's MaxFrameRate where it names one;
 *   QuadraBinningFactor, OptimizedForMidFrameSynchronization and SensorSigningEnabled as the plist's (none of them here).
 * The companion formats a named format lists (NonSIFRCompanionFormat, FESCompanionFormats, DepthCompanionFormat) are
 * looked for the same way; one not found is only left out.
 *
 * camera_device.c's formats had no SIFREnabled, while N104's "Photo", "Video-60" (back) and "Video-30" (front) say
 * SIFREnabled: so none of them was found, the cameras had no formats, and Camera.app said "unsupported session preset
 * AVCaptureSessionPresetPhoto" and could not add the camera to its session (phone 1, 17 November 2026, front and back).
 *
 * The entries below are N104's stream formats of the app's Photo mode and of 4K video, front and back. The formats behind
 * a front-end scaler (FES: "Video-FullSensor-FES-30", which 1080p30, 720p30 and 1920 x 1440 name) are not offered: with
 * one, Camera.app's Photo mode took 1920 x 1440 and cameracaptured threw an exception sizing an output buffer
 * (-[BWMultiStreamCameraSourceNode _bytesPerOutputBufferForOutputConfiguration:outputID:], FigCapturePixelFormat-
 * BytesPerPixel: a pixel format it does not know; phone 1, 17 November 22:49). So 1080p video has no format yet. The sizes and rates are the plist's: the S9's sensors give 1632 x 1224 (front) and
 * 2016 x 1512 (rear) at 30 frames a second, and every picture is scaled from that to what an output asks for, as before
 * (camera_device.c, camera_isp.c). A rate above 30 is only what a format may be asked for: the frames still come at 30.
 * SIFR ("secondary image frame readout") is the iPhone's sensor interleaving a second, shorter exposure; the S9 has none
 * and no such frames are made. The front camera also offers "Photo"'s NonSIFRCompanionFormat (the same size without
 * SIFR), which the stack takes when it does not want SIFR. Formats at 120 and 240 frames a second, binned ones and the
 * back camera's non-SIFR companion (4224 x 3176 at 120) are not offered. NOT RUN ON A PHONE.
 */
#include <CoreFoundation/CoreFoundation.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include "camera_films.h"
#include "camera_formats.h"
#include "camera_lenses.h"

void hakios_camera_say(const char *format, ...) __attribute__((format(printf, 1, 2)));    /* camera_say.c */
extern int hakios_camera_trace;                                                         /* camera_say.c */

static const struct n104_format {
	uint32_t        sensor;                 /* the kernel's: 1 the back camera, 2 the front one, 3 the ultra-wide, 4 the telephoto */
	const char      *name;                  /* N104's FigCaptureStreamFormats name, for the trace */
	int             width, height, fps;     /* SensorWidth, SensorHeight, VideoMaxFrameRate */
	bool            sifr;                   /* SIFREnabled */
	int             fes_width, fes_height;  /* FrontEndScalerOutputWidth, ...Height (0: no front-end scaler) */
	int             sifr_binning;           /* SIFRBinningFactor (0: not given) */
} n104[] = {
	/* D94's own (CMCapture.framework/D94/AVCaptureSession.plist, 24B119, FigCaptureStreamFormats) */
	{ 1, "Photo", 4224, 3024, 60, true, 0, 0, 0 },                          /* 12MP, 8MP: AVCaptureSessionPresetPhoto */
	{ 1, "Video-30", 4224, 2640, 30, true, 0, 0, 2 },
	{ 1, "Video-60", 4224, 2640, 60, true, 0, 0, 2 },
	/* the front camera's: D94/FrontCamera-DeviceInfoBase.plist, which its AVCaptureSession.plist entry inherits */
	{ 2, "Photo", 4032, 3024, 30, true, 0, 0, 0 },                          /* 12MP: AVCaptureSessionPresetPhoto */
	{ 2, "Video-30", 4032, 2528, 30, true, 0, 0, 0 },                       /* UHD30 */
	{ 2, "Video-60", 4032, 2528, 60, false, 0, 0, 0 },
	/* the one format of camera27.c's cut D94 profile (b2l_cut_profile): the sensor's size, 30 a second, no SIFR */
	{ 1, "Photo (cut profile)", 4224, 3024, 30, false, 0, 0, 0 },
	{ 2, "Photo (cut profile)", 4032, 3024, 30, false, 0, 0, 0 },
	/* the same for the ultra-wide and the telephoto, whose cut entries name the back camera's size (round 148) */
	{ 3, "Photo (cut profile)", 4224, 3024, 30, false, 0, 0, 0 },
	{ 4, "Photo (cut profile)", 4224, 3024, 30, false, 0, 0, 0 },
	/* round 177: sixty a second for films, of the sensors the kernel has it from (camera_sixty.h) */
	{ 1, "Video-60 (cut profile)", 4224, 3024, 60, false, 0, 0, 0 },
	{ 3, "Video-60 (cut profile)", 4224, 3024, 60, false, 0, 0, 0 },
	/* round 179: of ten bits a sample, for films in HDR (camera_films.h) */
	{ 1, "Video-HDR (cut profile)", 4224, 3024, FILMS_HDR_FPS, false, 0, 0, 0 },
	{ 2, "Video-HDR (cut profile)", 4032, 3024, FILMS_HDR_FPS, false, 0, 0, 0 },
	{ 3, "Video-HDR (cut profile)", 4224, 3024, FILMS_HDR_FPS, false, 0, 0, 0 },
	{ 4, "Video-HDR (cut profile)", 4224, 3024, FILMS_HDR_FPS, false, 0, 0, 0 },
};

static void
put_number(CFMutableDictionaryRef d, const char *key, int value)
{
	CFStringRef k = CFStringCreateWithCString(NULL, key, kCFStringEncodingUTF8);
	CFNumberRef n = CFNumberCreate(NULL, kCFNumberIntType, &value);

	CFDictionarySetValue(d, k, n);
	CFRelease(n);
	CFRelease(k);
}

/*
 * The IntermediateTap output, listed so that iOS 27's graph can weigh it: BWMultiStreamCameraSourceNode compares the
 * bandwidth of PrimaryScaler with IntermediateTap (for video) and of IntermediateTap with SecondaryScaler (for the
 * preview) from each output's SupportedPixelFormats (_bytesPerOutputBufferForOutputConfiguration:outputID:). With no
 * IntermediateTap there the list is empty, its pixel format 0, and cameracaptured aborts: "Unknown pixel format ()"
 * (phone 1, 17 November 23:05, at the shutter-less first configuration). It is offered in BGRA only, at the sensor's
 * size: four bytes a pixel against the scalers' one and a half, so the graph keeps the scalers, which camera_device.c
 * feeds; no frame is made for it. (`kind': 'BGRA'; of a format of ten bits only what has ten bits is looked at, and the sensor's size alone is more.)
 */
static void
add_intermediate_tap(CFMutableDictionaryRef format, int width, int height, int kind)
{
	CFDictionaryRef outputs = CFDictionaryGetValue(format, CFSTR("SupportedOutputs"));
	CFMutableDictionaryRef all = outputs != NULL ? CFDictionaryCreateMutableCopy(NULL, 0, outputs) :
	    CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
	CFMutableDictionaryRef tap = CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks,
	    &kCFTypeDictionaryValueCallBacks);
	CFNumberRef pf = CFNumberCreate(NULL, kCFNumberIntType, &kind);
	CFArrayRef pfs = CFArrayCreate(NULL, (const void **)&pf, 1, &kCFTypeArrayCallBacks);

	CFDictionarySetValue(tap, CFSTR("SupportedPixelFormats"), pfs);
	put_number(tap, "NativeWidth", width);
	put_number(tap, "NativeHeight", height);
	CFDictionarySetValue(all, CFSTR("IntermediateTap"), tap);
	CFDictionarySetValue(format, CFSTR("SupportedOutputs"), all);
	CFRelease(pfs);
	CFRelease(pf);
	CFRelease(tap);
	CFRelease(all);
}

/* round 179: what the scalers of a format of ten bits give, and nothing else: 'x420' */
#define KIND_X420       0x78343230
#define KIND_BGRA       0x42475241
static void
only_tenbit(CFMutableDictionaryRef format)
{
	CFDictionaryRef outputs = CFDictionaryGetValue(format, CFSTR("SupportedOutputs"));
	const CFStringRef names[] = { CFSTR("PrimaryScaler"), CFSTR("SecondaryScaler") };
	const int kind = KIND_X420;

	if (outputs == NULL) {
		return;
	}
	CFMutableDictionaryRef all = CFDictionaryCreateMutableCopy(NULL, 0, outputs);
	CFNumberRef n = CFNumberCreate(NULL, kCFNumberIntType, &kind);
	CFArrayRef kinds = CFArrayCreate(NULL, (const void **)&n, 1, &kCFTypeArrayCallBacks);

	for (int i = 0; i < 2; i++) {
		CFDictionaryRef had = CFDictionaryGetValue(all, names[i]);

		if (had != NULL) {
			CFMutableDictionaryRef one = CFDictionaryCreateMutableCopy(NULL, 0, had);

			CFDictionarySetValue(one, CFSTR("SupportedPixelFormats"), kinds);
			CFDictionarySetValue(all, names[i], one);
			CFRelease(one);
		}
	}
	CFDictionarySetValue(format, CFSTR("SupportedOutputs"), all);
	CFRelease(kinds);
	CFRelease(n);
	CFRelease(all);
}

/*
 * The StillImage output also offers 'xf20' (10-bit full range, biplanar 4:2:0): N104's photo formats say
 * UsesPacked10BitFirmwareStillImageOutputPixelFormat, and with it the source node keeps only 10-bit full-range formats for
 * the still image output (camera_tenbit.c, which draws it). camera_refuse.c answers that key NO, so a session normally
 * takes 420f; this is what one that still asks for 10 bits finds.
 */
static void
add_still_tenbit(CFMutableDictionaryRef format)
{
	CFDictionaryRef outputs = CFDictionaryGetValue(format, CFSTR("SupportedOutputs"));
	CFDictionaryRef still = outputs != NULL ? CFDictionaryGetValue(outputs, CFSTR("StillImage")) : NULL;
	CFArrayRef pfs = still != NULL ? CFDictionaryGetValue(still, CFSTR("SupportedPixelFormats")) : NULL;
	int xf20 = 0x78663230;  /* 'xf20' */

	if (pfs == NULL) {
		return;
	}
	CFMutableDictionaryRef all = CFDictionaryCreateMutableCopy(NULL, 0, outputs), one = CFDictionaryCreateMutableCopy(NULL, 0, still);
	CFMutableArrayRef more = CFArrayCreateMutableCopy(NULL, 0, pfs);
	CFNumberRef n = CFNumberCreate(NULL, kCFNumberIntType, &xf20);

	CFArrayAppendValue(more, n);
	CFDictionarySetValue(one, CFSTR("SupportedPixelFormats"), more);
	CFDictionarySetValue(all, CFSTR("StillImage"), one);
	CFDictionarySetValue(format, CFSTR("SupportedOutputs"), all);
	CFRelease(n);
	CFRelease(more);
	CFRelease(one);
	CFRelease(all);
}

/* round 177: and the sensor's own values beside the photograph, for a program that asks for them (camera_raw.h) */
static void
add_still_raw(CFMutableDictionaryRef format, uint32_t sensor)
{
	CFDictionaryRef outputs = CFDictionaryGetValue(format, CFSTR("SupportedOutputs"));
	CFDictionaryRef still = outputs != NULL ? CFDictionaryGetValue(outputs, CFSTR("StillImage")) : NULL;
	int size[2];
	const uint32_t raw = still != NULL ? hakios_camera_raw(sensor, size) : 0;

	if (raw == 0) {
		return;
	}
	CFMutableDictionaryRef all = CFDictionaryCreateMutableCopy(NULL, 0, outputs), one = CFDictionaryCreateMutableCopy(NULL, 0, still);

	put_number(one, "SushiRawPixelFormat", (int)raw);
	CFDictionarySetValue(all, CFSTR("StillImage"), one);
	CFDictionarySetValue(format, CFSTR("SupportedOutputs"), all);
	CFRelease(one);
	CFRelease(all);
}

CFArrayRef
scioncam_n104_formats(uint32_t sensor, const char *camera, double fov, scioncam_format_fn make)
{
	CFMutableArrayRef formats = CFArrayCreateMutable(NULL, 0, &kCFTypeArrayCallBacks);

	for (size_t i = 0; i < sizeof(n104) / sizeof(n104[0]); i++) {
		const struct n104_format *e = &n104[i];
		const bool hdr = e->fps == FILMS_HDR_FPS;

		if (hdr && (hakios_camera_hdr() >> sensor & 1) == 0) {
			continue;
		}
		if (e->sensor != sensor || (e->fps == 60 && !e->sifr && e->height == 3024 && (hakios_camera_sixty() >> sensor & 1) == 0)) {
			continue;
		}
		/*
		 * Two entries of one camera may be the same (the back camera's 1080p30 and 1920x1440 stream formats): the first
		 * is found for both. It is offered once.
		 */
		bool same = false;

		for (size_t j = 0; j < i; j++) {
			same |= n104[j].sensor == sensor && n104[j].width == e->width && n104[j].height == e->height &&
			    n104[j].fps == e->fps && n104[j].sifr == e->sifr && n104[j].fes_width == e->fes_width &&
			    n104[j].fes_height == e->fes_height && n104[j].sifr_binning == e->sifr_binning;
		}
		if (same) {
			continue;
		}
		CFDictionaryRef base = make(e->width, e->height, e->fps, false, fov);
		CFMutableDictionaryRef f = CFDictionaryCreateMutableCopy(NULL, 0, base);

		CFRelease(base);
		CFDictionarySetValue(f, CFSTR("SIFREnabled"), e->sifr ? kCFBooleanTrue : kCFBooleanFalse);
		if (e->sifr_binning > 0) {
			put_number(f, "SIFRBinningFactor", e->sifr_binning);
		}
		if (hdr) {
			only_tenbit(f);
		}
		add_intermediate_tap(f, e->width, e->height, hdr ? KIND_X420 : KIND_BGRA);
		add_still_tenbit(f);
		add_still_raw(f, sensor);
		if (e->fes_width > 0) {
			put_number(f, "FrontEndScalerOutputWidth", e->fes_width);
			put_number(f, "FrontEndScalerOutputHeight", e->fes_height);
		}
		{
			hakios_camera_say("stream (%s): format %ld is D94's \"%s\": %d x %d, at most %d a second%s%s", camera,
			    (long)CFArrayGetCount(formats), e->name, e->width, e->height, e->fps, e->sifr ? ", SIFR" : "",
			    e->fes_width > 0 ? ", front-end scaler" : "");
		}
		CFArrayAppendValue(formats, f);
		CFRelease(f);
	}
	if (CFArrayGetCount(formats) == 0) {
		CFRelease(formats);
		return NULL;
	}
	return formats;
}
