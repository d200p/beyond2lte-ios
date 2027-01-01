#include <CoreGraphics/CGGeometry.h>
/*
 * SPDX-License-Identifier: MIT-0
 *
 * The Galaxy S9's camera for iOS 27's capture stack: a library inserted into cameracaptured (the kernel's boot-arg
 * sweetinject=...;/usr/lib/cam.dylib,cameracaptured, from the root build's record: tools/ios27/fullroot/steps.d/94-camera.sh).
 * It is iOS 16.5's userland/src/inject_media.c brought to iOS 27, for the camera only; the capture device itself is the
 * same source, userland/src/camera_device.c and camera_isp.c, built into this library (tools/ios27/camera/build.sh).
 *
 * Where the camera lives on iOS 27. iOS 16.5 had the capture stack (CMCapture) in mediaserverd; iOS 27 has no
 * mediaserverd: launchd's com.apple.cameracaptured job starts /usr/libexec/cameracaptured (user mobile), which links
 * CMCapture and starts its servers (FigCaptureSessionServerStart, FigCaptureSourceServerStart, FigFlashlightServerStart,
 * the viewfinder's ...) and nothing else. The vendor of capture devices is made once, on first use, by
 * +[BWFigCaptureDeviceVendor sharedCaptureDeviceVendorWithDefaultDeviceCreateFunction:] (+sharedCaptureDeviceVendor
 * calls it with none), which takes, when given none, FigCaptureGetCaptureDeviceCreateFunction()'s: that looks in IOKit
 * for Apple's camera driver (fcc_probeCameraDriverService; on an iPhone 11 AppleH10CamIn) and takes the create function
 * of the ISP's plug-in (H10ISPCaptureDeviceCreate of /System/Library/MediaCapture/H10ISP.mediacapture, which on iOS 27 is
 * in the shared cache). The S9 has no such driver, so there is no create function, no device, and no camera. (Read from
 * iOS 27.0.1's CMCapture, 17 November 2026, by disassembly: names only.)
 *
 * What this library does, only in cameracaptured and only where the kernel has made /dev/hakios-camera (boot-arg
 * cam_s9=7, drivers/camera/exynos/hakios.exynos_camera.c); anywhere else it does nothing at all:
 *   - the vendor's class method is given camera_device.c's create function (hakios_camera_device_create) when it is
 *     asked with none, in place of the ISP plug-in's that is not there. iOS 16.5's vendor took it through
 *     -initWithDeviceCreateFunction:, which iOS 27 has renamed (-initWithDefaultDeviceCreateFunction:...); the class
 *     method is the one place every caller goes through.
 *   - the capture device's derived objects: iOS 27's H10ISP device and stream classes have the shape camera_device.c
 *     builds (CMDerivedObjectCreate with FigCaptureDeviceGetClassID's class: the base class version 1; the device class
 *     version 3, its four functions ProcessingSessionCreate, RequestStreams, RelinquishStreams, PerformPearlCalibration;
 *     the stream class version 2, Start, Stop, AddAttachmentsToSampleBuffer: kH10ISPCaptureDeviceVTable and
 *     kH10ISPCaptureStreamVTable as laid out in iOS 27.0.1), and every property name camera_device.c answers is a
 *     string of iOS 27's CMCaptureCore, CMCaptureDevice or CMCapture. The formats are N104's (camera_device.c,
 *     HAKIOS_CAMERA_N104).
 *   - the same refusals as on 16.5, for the same hardware this phone does not have, each on a method whose name and
 *     arguments are as on 16.5 in iOS 27.0.1 (checked here by the number of arguments and the return type before it is
 *     replaced; a method that differs is left alone and said):
 *       +[BWCoreImageFilterRenderer prewarmPortraitFilterVersion:semanticStyleFilters:]  skipped (no portrait here)
 *       -[BWAudioSourceNode start:]                     a 'nope' (no capture audio) taken as started, and the third
 *                                                       -10868 in a row (a format the sound server does not give)
 *       -[FigVideoCaptureConnectionConfiguration videoStabilizationMethod], -videoStabilizationType   0: none (no ISP)
 *       -[FigCaptureStillImageSettings qualityPrioritization]   at most 1 (one frame, no SIS bracket)
 *       -[BWGNRNode renderSampleBuffer:forInput:]       the picture passed on as it came (no noise reduction to do)
 *       -[BWNodeOutput emitSampleBuffer:]               a NULL buffer (the silent audio source's) not passed on
 *     and VCPHEVC.videocodec's software HEVC encoder registered (HEIC photographs), as inject_media.c explains.
 *   - What inject_media.c does with addresses of iOS 16.5's shared cache (the Metal device taken out of the process,
 *     the flashlight's own vendor) is not here: those addresses mean nothing on iOS 27, and the flashlight goes through
 *     this device's back stream anyway (camera_device.c: TorchLevel).
 * Every line it says goes to the console (the kernel's log), prefixed "hakios: camera:" (camera_device.c's) or
 * "SCIONCAM:" (this file's).
 *
 * The trace (cam_trace=1 on the boot line, or the file /private/var/hakios/camera/trace; camera_trace.c): every call the
 * device, its streams and the vendor get, said with its answer, and the program's os_log taken (camera_oslog.c), so that one
 * boot names what stops a session. Also in Camera.app when the root's record inserts this library there too
 * (94-camera.sh, CAMERA_TRACE_APP=1): there only the app's os_log is taken, nothing is replaced. Off: as before.
 *
 * NOT RUN ON A PHONE. Built for iOS 27 and loaded into nothing yet: whether cameracaptured's capture graph asks the
 * device for anything 16.5's did not, and whether Camera.app's session builds, are what the phone test is for
 * (docs/ios27/CAMERA.md).
 */
#include <CoreFoundation/CoreFoundation.h>
#include <dispatch/dispatch.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <mach-o/dyld.h>
#include <objc/message.h>
#include <objc/runtime.h>
#include <pthread.h>
#include <ptrauth.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysctl.h>
#include <unistd.h>
#include "b2l_vtenc_car.h"
#include "camera_films.h"
#include "camera_lenses.h"
#include "camera_moon.h"
#include "camera_live_ios.h"
#include "camera_oslog.h"
#include "camera_trace.h"
#include "hakios.camera.h"
#include "scion_bootline.h"

static void b2l_res_watch(void);
static void b2l_profile_hook(void);
static id b2l_profile_path(id path);
static id b2l_profile_url(id url);
static void b2l_model_name_fix(void);
static IMP b2l_sid_port, b2l_sid_stream;

#define PROGRAM         "cameracaptured"
#define APP             "Camera"        /* Camera.app's executable, where the record names it (the trace only) */
#define CAMERA_NODE     "/dev/hakios-camera"

typedef int (*device_create_fn)(const void *allocator, const void *options, void **out);
extern void hakios_camera_graph_stops(void);    /* camera_device.c */
extern int hakios_camera_device_create(const void *allocator, const void *options, void **out);   /* camera_device.c */

void hakios_camera_say(const char *format, ...) __attribute__((format(printf, 1, 2)));    /* camera_say.c */

static void
say(const char *format, ...)
{
	static int console = -1;
	char line[300];
	va_list ap;
	int n = snprintf(line, sizeof(line), "SCIONCAM[%d]: ", getpid());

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
	line[n - 1] = '\0';
	hakios_camera_say("%s", line);   /* B2L: also the file (/private/var/mobile/tmp/b2l-cam.log): the console drops lines */
}

/* ---- the vendor ---------------------------------------------------------------------------------------------- */

static IMP original_vendor_with_function;

/* +[BWFigCaptureDeviceVendor sharedCaptureDeviceVendorWithDefaultDeviceCreateFunction:] */
static id
vendor_with_function(id self, SEL selector, device_create_fn function)
{
	static bool said;
	id vendor;

	if (function == NULL) {
		function = hakios_camera_device_create;
		if (!said) {
			say("the capture device vendor is made with the S9's camera device (camera_device.c) in place of the ISP "
			    "plug-in's, which this phone has none of");
		}
	}
	vendor = ((id (*)(id, SEL, device_create_fn))original_vendor_with_function)(self, selector, function);
	if (!said) {
		said = true;
		say("the capture device vendor: %s", vendor != nil ? "made" : "NONE (the capture stack refused it)");
	}
	return vendor;
}

/* ---- what the capture stack asks of hardware this phone has none of (inject_media.c's, unchanged) ------------- */

static void
prewarm_portrait_filter(id self, SEL selector, unsigned version, BOOL styles)
{
	(void)self, (void)selector, (void)version, (void)styles;
}

#define ERROR_NO_SUCH_THING     1852797029L     /* 'nope': there is no capture audio at all */
#define ERROR_FORMAT            (-10868L)       /* kAudioUnitErr_FormatNotSupported */
#define FORMAT_TRIES            2
static IMP original_audio_source_start;

/*
 * S10 port, round 144. Whether a start that failed is taken as started.
 * 'nope': at once, as before. -10868: not in this phone's logs so far, but on a Galaxy S9 (scion-kernel 75fa9d9b1) it came at
 * every start, and iOS ended the session and began it again every second and a half, for ever: no photographs either. It
 * may also come once, while the sound's route is not settled, and iOS's own new try is then the real cure. So the error
 * is passed on twice, and only the third in a row is taken. What that costs: iOS's file writer begins a video when every
 * input has given something, and this source then gives nothing, not even silence. Photographs work, a video does not
 * begin. Every start still asks iOS's own code first, so the sound is back as soon as it can be.
 */
static bool
audio_source_go_on(BOOL started, long code)
{
	static unsigned in_a_row;

	if (started) {
		__atomic_store_n(&in_a_row, 0, __ATOMIC_RELAXED);
		return false;
	}
	return code == ERROR_NO_SUCH_THING ||
	       (code == ERROR_FORMAT && __atomic_fetch_add(&in_a_row, 1, __ATOMIC_RELAXED) >= FORMAT_TRIES);
}

static void film_sound_was(bool started);

static BOOL
audio_source_start(id self, SEL selector, id *error)
{
	BOOL started = ((BOOL (*)(id, SEL, id *))original_audio_source_start)(self, selector, error);
	id made = error != NULL ? *error : nil;
	long code = started || made == nil ? 0 : ((long (*)(id, SEL))objc_msgSend)(made, sel_registerName("code"));
	film_sound_was(started);
	bool go_on = audio_source_go_on(started, code);
	static unsigned said;

	if (!started && __atomic_fetch_add(&said, 1, __ATOMIC_RELAXED) < 10) {
		say("the session's audio source did not start (error %ld): %s", code, go_on ?
		    "taken as started: photographs go on, a video waits for a sound that does not come" : "iOS is told");
	}
	if (!go_on) {
		return started;
	}
	*error = nil;
	return YES;
}

static int
no_stabilization(id self, SEL selector)
{
	(void)self, (void)selector;
	return 0;
}

/*
 * S10 port, round 177: a film held steady. iOS's own way of it needs Apple's ISP and the gyroscope's every value; CMCapture goes on being told that
 * nobody asks for it. But who does is remembered: the pictures are held by camera_device.c then (camera_steady.h), for all of that graph's outputs as
 * there is one picture for them all. A program that asks for none (ARKit, which reckons with where the lens looks) gets them as they are.
 * cam_steady=0 on the boot line: not offered, and never done.
 */
static IMP original_stabilization_method;
static bool stabilization_wanted, stabilization_told;

static bool
steady_offered(void)
{
	return scion_boot_arg_number("cam_steady", 1) != 0;
}

static int
stabilization_method(id self, SEL selector)
{
	const int asked = ((int (*)(id, SEL))original_stabilization_method)(self, selector);

	if (asked != 0 && steady_offered()) {
		__atomic_store_n(&stabilization_wanted, true, __ATOMIC_RELAXED);
	}
	__atomic_store_n(&stabilization_told, true, __ATOMIC_RELAXED);
	return 0;
}

/* a graph begins: what was asked while it was made; a stream begun again without a new one goes on as it was */
bool
hakios_camera_steady_asked(void)
{
	static bool is;

	if (__atomic_exchange_n(&stabilization_told, false, __ATOMIC_RELAXED)) {
		const bool now = __atomic_exchange_n(&stabilization_wanted, false, __ATOMIC_RELAXED);

		if (now != is) {
			say("a film held steady is %s", now ? "asked for: the picture a tenth smaller, and it goes with the hand" : "not asked for any more");
		}
		is = now;
	}
	return is;
}

void hakios_camera_raw_says(void *photograph);          /* camera_device.c */

static IMP original_quality_prioritization;

static int
quality_prioritization(id self, SEL selector)
{
	int asked = ((int (*)(id, SEL))original_quality_prioritization)(self, selector);
	static bool said;

	if (asked > 1 && !said) {
		said = true;
		say("a photograph's quality prioritization %d taken as 1 (speed): one frame, no SIS bracket", asked);
	}
	return asked > 1 ? 1 : asked;
}

static void
gnr_render(id self, SEL selector, void *sample_buffer, id input)
{
	id output = ((id (*)(id, SEL))objc_msgSend)(self, sel_registerName("output"));
	static bool said;

	(void)selector, (void)input;
	if (!said) {
		said = true;
		say("a photograph goes past the noise reduction, which has nothing to do it with here");
	}
	hakios_camera_raw_says(sample_buffer);
	if (output != nil) {
		((void (*)(id, SEL, void *))objc_msgSend)(output, sel_registerName("emitSampleBuffer:"), sample_buffer);
	}
}

static IMP original_emit_sample_buffer;

static void
emit_sample_buffer(id self, SEL selector, void *sample_buffer)
{
	static bool said;

	if (sample_buffer == NULL) {
		if (!said) {
			said = true;
			say("a node's output was given no sample buffer (the silent audio source's): not passed on");
		}
		return;
	}
	scioncam_flow_emit(self, sample_buffer);
	((void (*)(id, SEL, void *))original_emit_sample_buffer)(self, selector, sample_buffer);
}

/* b2l-vtenc-car.c's lines */
void
b2l_car_say(const char *line)
{
	say("%s", line);
}

static void
register_hevc_encoder(void)
{
	void *codec = dlopen("/System/Library/VideoCodecs/VCPHEVC.videocodec", RTLD_NOW | RTLD_LOCAL);
	void *vt = dlopen("/System/Library/Frameworks/VideoToolbox.framework/VideoToolbox", RTLD_NOW | RTLD_GLOBAL);
	void *create = codec != NULL ? dlsym(codec, "HEVCVideoEncoder_CreateInstance") : NULL;
	int (*register_encoder)(uint32_t, CFDictionaryRef, void *) = vt != NULL ? dlsym(vt, "VTRegisterVideoEncoderWithInfo") : NULL;
	CFStringRef *id_key = vt != NULL ? dlsym(vt, "kVTVideoEncoderList_EncoderID") : NULL;
	CFStringRef *name_key = vt != NULL ? dlsym(vt, "kVTVideoEncoderList_EncoderName") : NULL;
	CFStringRef *hardware_key = vt != NULL ? dlsym(vt, "kVTVideoEncoderList_IsHardwareAccelerated") : NULL;

	if (create == NULL || register_encoder == NULL || id_key == NULL || name_key == NULL || hardware_key == NULL) {
		say("no software HEVC encoder to register (%s): photographs in HEIC will fail", codec == NULL ?
		    "no VCPHEVC.videocodec" : create == NULL ? "no HEVCVideoEncoder_CreateInstance" : "VideoToolbox without it");
		return;
	}
	const void *keys[] = { *id_key, *name_key, *hardware_key };
	const void *values[] = { CFSTR("com.apple.videotoolbox.videoencoder.hevc.vcp"), CFSTR("HEVC (VCPHEVC, software)"),
		kCFBooleanFalse };
	CFDictionaryRef info = CFDictionaryCreate(NULL, keys, values, 3, &kCFTypeDictionaryKeyCallBacks,
	    &kCFTypeDictionaryValueCallBacks);
	int status = register_encoder('hvc1', info, create);

	CFRelease(info);
	say("the software HEVC encoder of VCPHEVC.videocodec registered for 'hvc1' (%d)", status);
}

/*
 * S10 port, round 145: how far a picture may be scaled. FigM2MController reads it from the capabilities of the iPhone's scaler
 * ("AppleM2ScalerCSCDriver"), which this kernel has none of: it answers 0 x 0, and the preview stitcher divides by it. Its
 * rectangles came out empty and the viewfinder would stay black with every other part working. 16 is what camera_transfer.c's
 * own transfer does; an answer that is not 0 is passed on.
 */
#define SCALE_MOST      16
static IMP original_max_upscale, original_max_downscale;

static CGSize
scale_most(IMP original, id self, SEL selector, const char *what)
{
	CGSize most = ((CGSize (*)(id, SEL))original)(self, selector);
	static unsigned said;

	if (most.width > 0 && most.height > 0) {
		return most;
	}
	if (__atomic_fetch_add(&said, 1, __ATOMIC_RELAXED) < 2) {
		say("the scaler's %s is %g x %g (no scaler here): %d taken", what, most.width, most.height, SCALE_MOST);
	}
	return CGSizeMake(SCALE_MOST, SCALE_MOST);
}

static CGSize
max_upscale(id self, SEL selector)
{
	return scale_most(original_max_upscale, self, selector, "greatest enlargement");
}

static CGSize
max_downscale(id self, SEL selector)
{
	return scale_most(original_max_downscale, self, selector, "greatest reduction");
}

/* ---- the methods replaced, each when its class is there ------------------------------------------------------ */

static struct replacement {
	const char *class_name, *selector;
	bool instance;
	unsigned arguments;             /* method_getNumberOfArguments(): self and _cmd included */
	char returns;                   /* the first character of its return type's encoding */
	IMP replacement, *original;
	bool done;
} replacements[] = {
	{ "BWFigCaptureDeviceVendor", "sharedCaptureDeviceVendorWithDefaultDeviceCreateFunction:", false, 3, '@',
	  (IMP)vendor_with_function, &original_vendor_with_function, false },
	{ "BWCoreImageFilterRenderer", "prewarmPortraitFilterVersion:semanticStyleFilters:", false, 4, 'v',
	  (IMP)prewarm_portrait_filter, NULL, false },
	{ "BWAudioSourceNode", "start:", true, 3, 'B', (IMP)audio_source_start, &original_audio_source_start, false },
	{ "FigVideoCaptureConnectionConfiguration", "videoStabilizationMethod", true, 2, 'i', (IMP)stabilization_method, &original_stabilization_method, false },
	{ "FigVideoCaptureConnectionConfiguration", "videoStabilizationType", true, 2, 'i', (IMP)no_stabilization, NULL, false },
	{ "FigCaptureStillImageSettings", "qualityPrioritization", true, 2, 'i', (IMP)quality_prioritization,
	  &original_quality_prioritization, false },
	{ "BWGNRNode", "renderSampleBuffer:forInput:", true, 4, 'v', (IMP)gnr_render, NULL, false },
	{ "BWNodeOutput", "emitSampleBuffer:", true, 3, 'v', (IMP)emit_sample_buffer, &original_emit_sample_buffer, false },
	{ "FigM2MController", "maxUpscale", false, 2, '{', (IMP)max_upscale, &original_max_upscale, false },
	{ "FigM2MController", "maxDownscale", false, 2, '{', (IMP)max_downscale, &original_max_downscale, false },
	/* round 177: photographs at night (camera_moon.c) */
	{ "FigCaptureStillImageSettings", "digitalFlashMode", true, 2, 'i', (IMP)moon_wish, &moon_original_wish, false },
	{ "FigMomentCaptureSettings", "digitalFlashMode", true, 2, 'i', (IMP)moon_moment, &moon_original_moment, false },
	{ "FigCaptureIrisSinkConfiguration", "digitalFlashCaptureEnabled", true, 2, 'B', (IMP)moon_ready, &moon_original_ready, false },
	{ "BWFigVideoCaptureDevice", "digitalFlashStatus", true, 2, 'i', (IMP)moon_status, &moon_original_status, false },
	{ "BWFigVideoCaptureDevice", "digitalFlashExposureTimes", true, 2, '@', (IMP)moon_times, &moon_original_times, false },
	{ "BWFigVideoCaptureDevice", "setStillImageSceneMonitoringFlashMode:hdrMode:qualityPrioritization:digitalFlashMode:", true, 6, 'i',
	  (IMP)moon_monitor, &moon_original_monitor, false },
	{ "BWFigVideoCaptureDevice", "_postNotificationWithPayload:notificationPayload:", true, 4, 'v', (IMP)moon_post, &moon_original_post, false },
	{ "BWFigVideoCaptureDevice", "setStreamingDigitalFlashMode:", true, 3, 'v', (IMP)moon_stream, &moon_original_stream, false },
	{ "FigCaptureSourceCommonSettings", "photoProcessingTimeRangesInMS", true, 2, '@', (IMP)moon_ranges, &moon_original_ranges, false },
	/* and the frames that wait for a Live Photo (camera_live.c) */
	{ "BWIntermediateJPEGCompressor", "newJPEGSampleBufferFromUncompressedSampleBuffer:", true, 3, '^', (IMP)live_squeeze, &live_original_squeeze, false },
	{ "BWPhotoDecompressor", "newUncompressedSampleBufferFromSampleBuffer:", true, 3, '^', (IMP)live_open, &live_original_open, false },
};
#define REPLACEMENTS (sizeof(replacements) / sizeof(replacements[0]))

static pthread_mutex_t replace_lock = PTHREAD_MUTEX_INITIALIZER;

static void
replace_methods(void)
{
	pthread_mutex_lock(&replace_lock);
	for (size_t i = 0; i < REPLACEMENTS; i++) {
		struct replacement *r = &replacements[i];
		Class cls;
		Method m;
		char type[8] = "";

		if (r->done || (cls = objc_getClass(r->class_name)) == Nil) {
			continue;
		}
		r->done = true;
		m = r->instance ? class_getInstanceMethod(cls, sel_registerName(r->selector)) :
		    class_getClassMethod(cls, sel_registerName(r->selector));
		if (m != NULL) {
			method_getReturnType(m, type, sizeof(type));
		}
		if (m == NULL || method_getNumberOfArguments(m) != r->arguments || type[0] != r->returns) {
			say("%c[%s %s] is not as on iOS 27.0.1 (%s): left alone", r->instance ? '-' : '+', r->class_name, r->selector,
			    m == NULL ? "not there" : "other arguments or return type");
			continue;
		}
		if (r->original != NULL) {
			*r->original = method_getImplementation(m);
		}
		method_setImplementation(m, r->replacement);
		say("%c[%s %s] replaced", r->instance ? '-' : '+', r->class_name, r->selector);
	}
	pthread_mutex_unlock(&replace_lock);
}

/* every image, those already there and each one after (CMCapture is linked by cameracaptured, so it is there) */
static int trace_level;

static void
image_added(const struct mach_header *header, intptr_t slide)
{
	(void)header, (void)slide;
	replace_methods();
	scioncam_layout_fallback();
	scioncam_no_thumbnails();
	scioncam_colour_info();
	scioncam_transfer();            /* camera_transfer.c */
	scioncam_scale();               /* camera_scale.c */
	if (trace_level > 0) {
		scioncam_trace_vendor();
		scioncam_trace_state();
		scioncam_trace_flow();
		scioncam_trace_metal();         /* camera_metal.c */
		scioncam_trace_stitch();        /* camera_stitchtrace.c */
	}
}

/* in Camera.app, with the trace: AVFoundation's cameras said (camera_apptrace.c) once AVFCapture is there */
static void
app_image_added(const struct mach_header *header, intptr_t slide)
{
	(void)header, (void)slide;
	scioncam_trace_app();
}

/* in SpringBoard, with the trace: FrontBoardServices' layout publisher said (camera_sbtrace.c) */
static void
sb_image_added(const struct mach_header *header, intptr_t slide)
{
	(void)header, (void)slide;
	scioncam_trace_layout_publisher();
}

/* the trace's start in this program: its os_log taken, and said */
static void
trace_start(const char *name)
{
	int hooked = scioncam_oslog_start(name, trace_level);

	say("in %s: the trace is on (cam_trace=%d): every call of the camera's device, streams and vendor said; os_log to the "
	    "console and /private/var/local/oslog/%s.log (%d of 4 entry points%s)", name, trace_level, name, hooked % 10,
	    hooked >= 10 ? ", info and debug on" : "");
}

static void live_decide(void);

__attribute__((constructor))
static void
scion_camera_init(void)
{
	const char *name = getprogname();

	if (name != NULL && strcmp(name, "SpringBoard") == 0) {
		/* only with the trace, where the record names it (94-camera.sh, CAMERA_TRACE_SB=1): the layout publisher traced */
		if ((trace_level = scioncam_trace_level()) > 0) {
			say("in SpringBoard: the trace is on (cam_trace=%d): FrontBoard's display layout publisher said", trace_level);
			_dyld_register_func_for_add_image(sb_image_added);
		}
		return;
	}
	if (name != NULL && strcmp(name, APP) == 0) {
		if ((trace_level = scioncam_trace_level()) > 0) {
			trace_start(name);
			_dyld_register_func_for_add_image(app_image_added);
		}
		return;
	}
	if (name == NULL || strcmp(name, PROGRAM) != 0) {
		return;
	}
	if (access(CAMERA_NODE, F_OK) != 0) {
		say("in %s: the kernel has no camera (" CAMERA_NODE "; boot-arg cam_s9=7): nothing replaced, the capture "
		    "stack is as it was", name);
		return;
	}
	say("in %s: the kernel has a camera (" CAMERA_NODE "): the capture stack gets the S9's camera device", name);
	/* B2L: the capture stack's name for this model, before it makes it itself, and off the loader's lock. In every start read,
	 * boots 127 to 161, it was this that set it: without it cameracaptured aborts (b2l_model_name_fix). */
	dispatch_after(dispatch_time(DISPATCH_TIME_NOW, NSEC_PER_SEC / 2), dispatch_get_global_queue(0, 0), ^{
		b2l_model_name_fix();
	});
	if ((trace_level = scioncam_trace_level()) > 0) {
		hakios_camera_trace = 1;
		trace_start(name);
	}
	b2l_res_watch();
	b2l_profile_hook();
	register_hevc_encoder();
	live_decide();                          /* (before the hooks below, which ask) */
	{
		/* round 151: films to the phone's video block, iOS's software encoder behind it (b2l-vtenc-car.c) */
		const char *missing = NULL;
		const int status = b2l_car_register(B2L_CAR_AVC1, &missing);

		say("the encoder with the phone's video block for films ('avc1'): %d (0 is done)%s%s", status, missing != NULL ? ": " : "",
		    missing != NULL ? missing : "");
		/* round 177: and in HEVC, which is what the Camera app asks for */
		missing = NULL;
		const int hevc = b2l_car_register(B2L_CAR_HVC1, &missing);

		say("the encoder with the phone's video block for films ('hvc1'): %d (0 is done)%s%s", hevc, missing != NULL ? ": " : "",
		    missing != NULL ? missing : "");
	}
	scioncam_metal_client();                /* camera_metal.c: cam_metal=1 only */
	_dyld_register_func_for_add_image(image_added);
}

/* NSBundle's own, behind the lookups below: CMCapture asks for its model's lists with no folder here, they are in D94/ */
static IMP b2l_url_for_resource, b2l_path_for_resource;

/*
 * B2L: D94's capture profile cut down to what our cameras make (the method of tiann/iDroid's fwprep, written anew): only
 * the Back and Front Camera, each with one stream format "Photo" (the sensor's size, 30 a second, no SIFR, no front-end
 * scaler) that every device format and preset names, and the Apple ISP and neural features off. The streams offer that
 * same format (camera_formats.c). The cut profile is written to cameracaptured's temporary folder and its URL given out
 * in place of D94/AVCaptureSession.plist's.
 */
static void
b2l_set_num(CFMutableDictionaryRef d, CFStringRef k, int v)
{
	CFNumberRef n = CFNumberCreate(NULL, kCFNumberIntType, &v);
	CFDictionarySetValue(d, k, n);
	CFRelease(n);
}

static CFMutableDictionaryRef
b2l_dict(void)
{
	return CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
}

/* round 151: stereo in films, by steps (film_sound.h) */
#include "film_sound.h"
static bool film_stereo;                /* it was offered in this life of cameracaptured */

static const char *
film_sound_path(void)
{
	static char path[1024];

	if (path[0] == 0) {
		size_t n = confstr(_CS_DARWIN_USER_CACHE_DIR, path, sizeof(path));
		if (n == 0 || n > sizeof(path) - 24) strcpy(path, "/tmp/");
		strlcat(path, "b2l-film-sound-151", sizeof(path));
	}
	return path;
}

static void
live_decide(void)
{
	hakios_camera_live_decide(film_sound_letter(film_sound_path()));
}

/* the sound's libraries in cameracaptured count the iPhone's clock too */
#include "../hakios-audio/b2l_clock26.h"
static void
film_clock_said(const char *library, int corrected, double hertz)
{
	say("B2L film sound: %s: %d constants of a 24 MHz clock %s (%ld Hz)", library, corrected < 0 ? 0 : corrected,
	    corrected < 0 ? "could NOT be written" : "put right", (long)hertz);
}

static void
film_sound_was(bool started)
{
	const char now = film_sound_letter(film_sound_path()), next = film_sound_after(now, film_stereo, started);

	if (next != 0) {
		film_sound_write(film_sound_path(), next);
		say("B2L film sound: %s", next == 'M' ? "one channel works: stereo from cameracaptured's next start" : next == 'S' ?
		    "stereo works" : "the sound did not start with stereo offered: one channel from the next start on");
	}
}

static CFURLRef
b2l_cut_profile(CFURLRef original)
{
	static CFURLRef cut;
	static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
	pthread_mutex_lock(&lock);
	if (cut != NULL) {
		pthread_mutex_unlock(&lock);
		return cut;
	}
	CFReadStreamRef rs = CFReadStreamCreateWithFile(NULL, original);
	CFMutableDictionaryRef p = NULL;
	if (rs != NULL && CFReadStreamOpen(rs)) {
		p = (CFMutableDictionaryRef)CFPropertyListCreateWithStream(NULL, rs, 0, kCFPropertyListMutableContainers, NULL, NULL);
		CFReadStreamClose(rs);
	}
	if (rs != NULL) CFRelease(rs);
	if (p == NULL || CFGetTypeID(p) != CFDictionaryGetTypeID()) {
		say("B2L profile: D94's AVCaptureSession.plist could not be read: the original is used");
		pthread_mutex_unlock(&lock);
		return NULL;
	}
	/* (lens: only where iOS is given that lens as a camera of its own, camera_lenses.c; 0: always) */
	static const struct { const char *name; int w, h; uint32_t lens; } cams[] = { { "Back Camera", 4224, 3024, 0 },
	    { "Front Camera", 4032, 3024, 0 }, { "Back Ultra Wide Camera", 4224, 3024, HAKIOS_CAMERA_SENSOR_ULTRA },
	    { "Back Telephoto Camera", 4224, 3024, HAKIOS_CAMERA_SENSOR_TELE } };
	CFArrayRef devs = CFDictionaryGetValue(p, CFSTR("AVCaptureDevices"));
	CFMutableArrayRef keep = CFArrayCreateMutable(NULL, 0, &kCFTypeArrayCallBacks);
	for (CFIndex i = 0; devs != NULL && i < CFArrayGetCount(devs); i++) {
		CFMutableDictionaryRef dev = (CFMutableDictionaryRef)CFArrayGetValueAtIndex(devs, i);
		CFStringRef un = CFDictionaryGetValue(dev, CFSTR("uniqueName"));
		for (size_t c = 0; un != NULL && c < sizeof(cams) / sizeof(cams[0]); c++) {
			if (cams[c].lens != 0 && !hakios_camera_lens(cams[c].lens)) continue;
			CFStringRef want = CFStringCreateWithCString(NULL, cams[c].name, kCFStringEncodingUTF8);
			bool same = CFEqual(un, want);
			CFRelease(want);
			if (!same) continue;
			CFMutableDictionaryRef sf = b2l_dict(), photo = b2l_dict(), df = b2l_dict(), pre = b2l_dict(), ms = b2l_dict();
			b2l_set_num(photo, CFSTR("SensorWidth"), cams[c].w);
			b2l_set_num(photo, CFSTR("SensorHeight"), cams[c].h);
			b2l_set_num(photo, CFSTR("MaxFrameRate"), 30);
			CFDictionarySetValue(sf, CFSTR("Photo"), photo);
			CFMutableDictionaryRef common = b2l_dict(), mp = b2l_dict(), hd = b2l_dict(), full = b2l_dict();
			CFDictionarySetValue(df, CFSTR("Common"), common);
			b2l_set_num(mp, CFSTR("Width"), 4032);
			b2l_set_num(mp, CFSTR("Height"), 3024);
			CFDictionarySetValue(mp, CFSTR("CaptureStreamFormat"), CFSTR("Photo"));
			b2l_set_num(mp, CFSTR("MaxFrameRateOverride"), 30);
			/* round 177: the Camera app's moon; what the graph is told is NO (camera_stills.c), the photograph is ours (camera_moon.c) */
			if (hakios_camera_night() != 0) CFDictionarySetValue(mp, CFSTR("DigitalFlashSupported"), kCFBooleanTrue);
			/* the same round: Live Photos (camera_live.c); no steadying of their film, which there is none of */
			if (hakios_camera_live()) CFDictionarySetValue(mp, CFSTR("IrisSupported"), kCFBooleanTrue);
			/* and RAW ones (camera_raw.h), for programs that ask for them */
			int raw_size[2];
			const uint32_t raw = hakios_camera_raw(cams[c].lens != 0 ? cams[c].lens : c == 1 ? 2 : 1, raw_size);
			if (raw != 0) {
				b2l_set_num(mp, CFSTR("SupportedRawPixelFormat"), (int)raw);
				b2l_set_num(mp, CFSTR("SushiRawOutputWidth"), raw_size[0]);
				b2l_set_num(mp, CFSTR("SushiRawOutputHeight"), raw_size[1]);
			}
			CFDictionarySetValue(df, CFSTR("12MP"), mp);
			b2l_set_num(hd, CFSTR("Width"), 1280);
			b2l_set_num(hd, CFSTR("Height"), 720);
			CFDictionarySetValue(hd, CFSTR("CaptureStreamFormat"), CFSTR("Photo"));
			b2l_set_num(hd, CFSTR("MaxFrameRateOverride"), 30);
			CFDictionarySetValue(df, CFSTR("720p30"), hd);
			/* round 149: 1920x1080, for the Camera app's Video mode. Cut and scaled from the same frames as 720p; the
			 * original's own goes through the sensor's scaler, which ends cameracaptured (camera_formats.c) */
			b2l_set_num(full, CFSTR("Width"), 1920);
			b2l_set_num(full, CFSTR("Height"), 1080);
			CFDictionarySetValue(full, CFSTR("CaptureStreamFormat"), CFSTR("Photo"));
			b2l_set_num(full, CFSTR("MaxFrameRateOverride"), 30);
			CFDictionarySetValue(df, CFSTR("1080p30"), full);
			/* round 177: AVFoundation's "standard" steadying, and no other, for films */
			if (steady_offered()) {
				CFDictionarySetValue(hd, CFSTR("VideoStabilizationSupported"), kCFBooleanTrue);
				CFDictionarySetValue(full, CFSTR("VideoStabilizationSupported"), kCFBooleanTrue);
			}
			/* the same round: 1920x1080 at sixty a second, for who picks that format; no preset names it. Not steadied: that has not been
			 * measured yet, and a frame has half the time here */
			if ((hakios_camera_sixty() >> (cams[c].lens != 0 ? cams[c].lens : c == 1 ? 2 : 1) & 1) != 0) {
				CFMutableDictionaryRef video = b2l_dict(), sixty = b2l_dict();

				b2l_set_num(video, CFSTR("SensorWidth"), cams[c].w);
				b2l_set_num(video, CFSTR("SensorHeight"), cams[c].h);
				b2l_set_num(video, CFSTR("MaxFrameRate"), 60);
				CFDictionarySetValue(sf, CFSTR("Video-60"), video);
				b2l_set_num(sixty, CFSTR("Width"), 1920);
				b2l_set_num(sixty, CFSTR("Height"), 1080);
				CFDictionarySetValue(sixty, CFSTR("CaptureStreamFormat"), CFSTR("Video-60"));
				b2l_set_num(sixty, CFSTR("MaxFrameRateOverride"), 60);
				CFDictionarySetValue(df, CFSTR("1080p60"), sixty);
				CFRelease(video);
				CFRelease(sixty);
			}
			/* round 179: 1920x1080 in HDR, ten bits a sample, for who picks that format; no preset names it. Steadied as the other is */
			if ((hakios_camera_hdr() >> (cams[c].lens != 0 ? cams[c].lens : c == 1 ? 2 : 1) & 1) != 0) {
				CFMutableDictionaryRef video = b2l_dict(), hdr = b2l_dict();

				b2l_set_num(video, CFSTR("SensorWidth"), cams[c].w);
				b2l_set_num(video, CFSTR("SensorHeight"), cams[c].h);
				b2l_set_num(video, CFSTR("MaxFrameRate"), FILMS_HDR_FPS);
				CFDictionarySetValue(sf, CFSTR("Video-HDR"), video);
				b2l_set_num(hdr, CFSTR("Width"), 1920);
				b2l_set_num(hdr, CFSTR("Height"), 1080);
				CFDictionarySetValue(hdr, CFSTR("CaptureStreamFormat"), CFSTR("Video-HDR"));
				b2l_set_num(hdr, CFSTR("MaxFrameRateOverride"), 30);
				b2l_set_num(hdr, CFSTR("PixelFormatType"), 0x78343230 /* 'x420' */);
				if (steady_offered()) CFDictionarySetValue(hdr, CFSTR("VideoStabilizationSupported"), kCFBooleanTrue);
				CFDictionarySetValue(df, CFSTR("1080p30HDR"), hdr);
				CFRelease(video);
				CFRelease(hdr);
			}
			/* the presets the original has (the back camera's; the front one has none: the back camera's names) */
			CFDictionaryRef oms = CFDictionaryGetValue(dev, CFSTR("MultiStream"));
			CFDictionaryRef opre = oms ? CFDictionaryGetValue(oms, CFSTR("AVCaptureSessionPresets")) : NULL;
			const char *names[] = { "AVCaptureSessionPresetPhoto", "AVCaptureSessionPresetHigh", "AVCaptureSessionPresetMedium",
			    "AVCaptureSessionPresetLow", "AVCaptureSessionPreset1280x720", "AVCaptureSessionPreset640x480",
			    "AVCaptureSessionPreset352x288", "AVCaptureSessionPreset1920x1080" };
			(void)opre;
			for (size_t k = 0; k < sizeof(names) / sizeof(names[0]); k++) {
				CFMutableDictionaryRef e = b2l_dict();
				const bool most = k == 1 || k == 7;             /* High, 1920x1080 */
				CFDictionarySetValue(e, CFSTR("DeviceFormat"), k == 0 ? CFSTR("12MP") : most ? CFSTR("1080p30") : CFSTR("720p30"));
				b2l_set_num(e, CFSTR("MinFrameRate"), 15);
				b2l_set_num(e, CFSTR("MaxFrameRate"), 30);
				CFStringRef pk = CFStringCreateWithCString(NULL, names[k], kCFStringEncodingUTF8);
				CFDictionarySetValue(pre, pk, e);
				CFRelease(pk);
				CFRelease(e);
			}
			CFDictionarySetValue(pre, CFSTR("Common"), common);
			CFDictionarySetValue(ms, CFSTR("FigCaptureStreamFormats"), sf);
			CFDictionarySetValue(ms, CFSTR("AVCaptureDeviceFormats"), df);
			CFDictionarySetValue(ms, CFSTR("AVCaptureSessionPresets"), pre);
			CFDictionarySetValue(dev, CFSTR("MultiStream"), ms);
			CFDictionaryRemoveValue(dev, CFSTR("deviceInfoBase"));   /* the front camera's base would add its formats back */
			b2l_set_num(dev, CFSTR("stillImageNoiseReductionAndFusionScheme"), 0);
			if (cams[c].lens == HAKIOS_CAMERA_SENSOR_ULTRA) {
				/* no lens motor, which the back camera's entry it is based on has; and nobody here straightens its edges */
				CFDictionarySetValue(dev, CFSTR("hasAutoFocus"), kCFBooleanFalse);
				CFDictionarySetValue(dev, CFSTR("smoothAutoFocusSupported"), kCFBooleanFalse);
				CFDictionarySetValue(dev, CFSTR("geometricDistortionCorrection"), kCFBooleanFalse);
			}
			CFDictionaryRemoveValue(dev, CFSTR("SensorThermalLevelsByTemperature"));        /* (no such temperatures) */
			CFArrayAppendValue(keep, dev);
			CFRelease(sf); CFRelease(photo); CFRelease(df); CFRelease(pre); CFRelease(ms);
			CFRelease(common); CFRelease(mp); CFRelease(hd); CFRelease(full);
		}
	}
	/*
	 * Round 151: and the microphone, which this list has as a device of its own ("Microphone", 'soun'). It was left out with
	 * the lenses this phone has not, so AVFoundation had no audio device to give ("Creating an AVCaptureDeviceInput for the
	 * audio device () failed", boot 161) and a film had no sound. Without what needs the iPhone's four microphones and its sound
	 * processor: spatial sound, the wind taken out. Stereo by steps (film_sound.h). cam_mic=0 on the boot line leaves it out as
	 * before.
	 */
	const uint64_t mic_mode = scion_boot_arg_number("cam_mic", 1);
	for (CFIndex i = 0; devs != NULL && mic_mode != 0 && i < CFArrayGetCount(devs); i++) {
		CFMutableDictionaryRef dev = (CFMutableDictionaryRef)CFArrayGetValueAtIndex(devs, i);
		CFStringRef kind = CFDictionaryGetValue(dev, CFSTR("mediaType"));

		if (kind != NULL && CFEqual(kind, CFSTR("soun"))) {
			static const char *const sound[] = { "/CoreAudio", "/AudioToolbox", "/AudioToolboxCore", "/caulk", "/AVFAudio" };
			b2l_clock_correct(sound, sizeof(sound) / sizeof(sound[0]), film_clock_said);
			film_stereo = film_sound_offered(mic_mode, film_sound_letter(film_sound_path()));
			if (!film_stereo) CFDictionarySetValue(dev, CFSTR("stereoAudioCaptureSupported"), kCFBooleanFalse);
			CFDictionarySetValue(dev, CFSTR("cinematicAudioCaptureSupported"), kCFBooleanFalse);
			CFDictionarySetValue(dev, CFSTR("windNoiseRemovalSupported"), kCFBooleanFalse);
			CFArrayAppendValue(keep, dev);
			say("B2L profile: the microphone is kept, %s", film_stereo ? "stereo offered" : "one channel");
		}
	}
	CFDictionarySetValue(p, CFSTR("AVCaptureDevices"), keep);
	CFMutableDictionaryRef cs = (CFMutableDictionaryRef)CFDictionaryGetValue(p, CFSTR("AVCaptureDeviceCommonSettings"));
	if (cs != NULL) {
		const char *off[] = { "BackgroundBlurSupported", "BackgroundReplacementSupported", "ReactionEffectsSupported",
		    "StudioLightingSupported", "smartCameraSupported", "softISPSupported", "livePhotoVitalityScoringSupported",
		    "objectDetectionSupported", "faceTrackingSupported", "realtimeFSDNetSupported", "LensSmudgeDetectionSupported",
		    "ProResSupported", "DICOMCaptureSupported" };
		for (size_t k = 0; k < sizeof(off) / sizeof(off[0]); k++) {
			CFStringRef key = CFStringCreateWithCString(NULL, off[k], kCFStringEncodingUTF8);
			if (CFDictionaryContainsKey(cs, key)) CFDictionarySetValue(cs, key, kCFBooleanFalse);
			CFRelease(key);
		}
		if (CFDictionaryContainsKey(cs, CFSTR("SemanticRenderingVersion"))) b2l_set_num(cs, CFSTR("SemanticRenderingVersion"), 0);
		CFDictionaryRemoveValue(cs, CFSTR("SupportedSemanticSegmentationMatteURNs"));
		if (CFDictionaryContainsKey(cs, CFSTR("initialMemoryPoolSizeDistributionsMB"))) {
			CFMutableDictionaryRef pools = b2l_dict();
			b2l_set_num(pools, CFSTR("Default"), 8);
			b2l_set_num(pools, CFSTR("RealTime"), 24);
			b2l_set_num(pools, CFSTR("WriteCombine"), 4);
			CFDictionarySetValue(cs, CFSTR("initialMemoryPoolSizeDistributionsMB"), pools);
			CFRelease(pools);
		}
	}
	char path[1024];
	size_t n = confstr(_CS_DARWIN_USER_TEMP_DIR, path, sizeof(path));
	if (n == 0 || n > sizeof(path) - 40) strcpy(path, "/tmp/");
	strlcat(path, "b2l-D94-AVCaptureSession.plist", sizeof(path));
	CFDataRef data = CFPropertyListCreateData(NULL, p, kCFPropertyListBinaryFormat_v1_0, 0, NULL);
	int fd = data != NULL ? open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644) : -1;
	bool ok = fd >= 0 && write(fd, CFDataGetBytePtr(data), (size_t)CFDataGetLength(data)) == CFDataGetLength(data);
	if (fd >= 0) close(fd);
	if (data != NULL) CFRelease(data);
	say("B2L profile: D94's cut to %ld devices with one 30-a-second format each: %s (%s)", (long)CFArrayGetCount(keep), path,
	    ok ? "written" : "NOT written, the original is used");
	CFRelease(keep);
	CFRelease(p);
	if (ok) cut = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)path, (CFIndex)strlen(path), false);
	pthread_mutex_unlock(&lock);
	return cut;
}

/* the profile's readers: any NSDictionary read of a .../D94/AVCaptureSession.plist URL gets the cut one */
static IMP b2l_dict_url_cls, b2l_dict_url_err_cls, b2l_dict_url_inst, b2l_dict_url_err_inst;

static id
b2l_profile_url(id url)
{
	if (url == NULL || CFGetTypeID((CFTypeRef)url) != CFURLGetTypeID()) return url;
	CFStringRef path = CFURLCopyFileSystemPath((CFURLRef)url, kCFURLPOSIXPathStyle);
	bool is = path != NULL && CFStringHasSuffix(path, CFSTR("/D94/AVCaptureSession.plist"));
	if (path != NULL) CFRelease(path);
	if (!is) return url;
	CFURLRef cut = b2l_cut_profile((CFURLRef)url);
	return cut != NULL ? (id)cut : url;
}

static id b2l_dcls(id self, SEL sel, id url) { return ((id (*)(id, SEL, id))b2l_dict_url_cls)(self, sel, b2l_profile_url(url)); }
static id b2l_dcls_e(id self, SEL sel, id url, id *e) { return ((id (*)(id, SEL, id, id *))b2l_dict_url_err_cls)(self, sel, b2l_profile_url(url), e); }
static id b2l_dinst(id self, SEL sel, id url) { return ((id (*)(id, SEL, id))b2l_dict_url_inst)(self, sel, b2l_profile_url(url)); }
static id b2l_dinst_e(id self, SEL sel, id url, id *e) { return ((id (*)(id, SEL, id, id *))b2l_dict_url_err_inst)(self, sel, b2l_profile_url(url), e); }

static IMP b2l_dict_file_cls, b2l_dict_file_inst;

static id
b2l_profile_path(id path)
{
	if (path == NULL || CFGetTypeID((CFTypeRef)path) != CFStringGetTypeID() ||
	    !CFStringHasSuffix((CFStringRef)path, CFSTR("/D94/AVCaptureSession.plist"))) return path;
	CFURLRef u = CFURLCreateWithFileSystemPath(NULL, (CFStringRef)path, kCFURLPOSIXPathStyle, false);
	CFURLRef cut = u != NULL ? b2l_cut_profile(u) : NULL;
	if (u != NULL) CFRelease(u);
	if (cut == NULL) return path;
	return (id)CFAutorelease(CFURLCopyFileSystemPath(cut, kCFURLPOSIXPathStyle));
}

static id b2l_fcls(id self, SEL sel, id path) { return ((id (*)(id, SEL, id))b2l_dict_file_cls)(self, sel, b2l_profile_path(path)); }
static id b2l_finst(id self, SEL sel, id path) { return ((id (*)(id, SEL, id))b2l_dict_file_inst)(self, sel, b2l_profile_path(path)); }

static void
b2l_profile_hook(void)
{
	{
		Class d = objc_getClass("NSDictionary");
		Method m;
		if (d != NULL && b2l_dict_file_cls == NULL && (m = class_getClassMethod(d, sel_registerName("dictionaryWithContentsOfFile:"))) != NULL)
			b2l_dict_file_cls = method_setImplementation(m, (IMP)b2l_fcls);
		if (d != NULL && b2l_dict_file_inst == NULL && (m = class_getInstanceMethod(d, sel_registerName("initWithContentsOfFile:"))) != NULL)
			b2l_dict_file_inst = method_setImplementation(m, (IMP)b2l_finst);
	}
	Class d = objc_getClass("NSDictionary");
	if (d == NULL || b2l_dict_url_cls != NULL) return;
	Method m;
	if ((m = class_getClassMethod(d, sel_registerName("dictionaryWithContentsOfURL:"))) != NULL)
		b2l_dict_url_cls = method_setImplementation(m, (IMP)b2l_dcls);
	if ((m = class_getClassMethod(d, sel_registerName("dictionaryWithContentsOfURL:error:"))) != NULL)
		b2l_dict_url_err_cls = method_setImplementation(m, (IMP)b2l_dcls_e);
	if ((m = class_getInstanceMethod(d, sel_registerName("initWithContentsOfURL:"))) != NULL)
		b2l_dict_url_inst = method_setImplementation(m, (IMP)b2l_dinst);
	if ((m = class_getInstanceMethod(d, sel_registerName("initWithContentsOfURL:error:"))) != NULL)
		b2l_dict_url_err_inst = method_setImplementation(m, (IMP)b2l_dinst_e);
	say("B2L profile: NSDictionary's URL readers watched for D94/AVCaptureSession.plist");
}

static id
b2l_url_for(id self, SEL sel, id name, id ext, id dir)
{
	id r = ((id (*)(id, SEL, id, id, id))b2l_url_for_resource)(self, sel, name, ext, dir);
	if (r == NULL && dir == NULL && name != NULL) {
		/* CMCapture asks for its model-specific plists with no folder on this phone: they are in D94/ */
		r = ((id (*)(id, SEL, id, id, id))b2l_url_for_resource)(self, sel, name, ext, (id)CFSTR("D94"));
	}
	if (r != NULL && name != NULL && CFEqual((CFStringRef)name, CFSTR("AVCaptureSession"))) {
		CFURLRef cut = b2l_cut_profile((CFURLRef)r);
		if (cut != NULL) return (id)cut;
	}
	return r;
}

static id
b2l_path_for(id self, SEL sel, id name, id ext, id dir)
{
	id r = ((id (*)(id, SEL, id, id, id))b2l_path_for_resource)(self, sel, name, ext, dir);
	if (r == NULL && dir == NULL && name != NULL) {
		r = ((id (*)(id, SEL, id, id, id))b2l_path_for_resource)(self, sel, name, ext, (id)CFSTR("D94"));
	}
	if (r != NULL) r = b2l_profile_path(r);
	return r;
}

static IMP b2l_url2, b2l_path2;

static id
b2l_url_for2(id self, SEL sel, id name, id ext)
{
	id r = ((id (*)(id, SEL, id, id))b2l_url2)(self, sel, name, ext);
	r = b2l_profile_url(r);
	return r;
}

static id
b2l_path_for2(id self, SEL sel, id name, id ext)
{
	id r = ((id (*)(id, SEL, id, id))b2l_path2)(self, sel, name, ext);
	r = b2l_profile_path(r);
	return r;
}

static IMP b2l_cp_init;

/* B2L: +[FigCaptureCameraParameters sharedInstance] put a nil key (the object's first ivar) in its dictionary */
static id
b2l_cp_init_logged(id self, SEL sel)
{
	id r = ((id (*)(id, SEL))b2l_cp_init)(self, sel);
	unsigned n = 0;
	Ivar *iv = r != NULL ? class_copyIvarList(object_getClass(r), &n) : NULL;
	for (unsigned i = 0; i < n && i < 6; i++) {
		id v = (ptrdiff_t)ivar_getOffset(iv[i]) >= 8 && ivar_getTypeEncoding(iv[i])[0] == '@' ? object_getIvar(r, iv[i]) : NULL;
		char txt[160] = "";
		if (v != NULL) {
			CFStringRef d = CFCopyDescription((CFTypeRef)v);
			if (d != NULL) { CFStringGetCString(d, txt, sizeof(txt), kCFStringEncodingUTF8); CFRelease(d); }
		}
		say("B2L camera parameters: ivar %s (%s) at %td: %s", ivar_getName(iv[i]), ivar_getTypeEncoding(iv[i]),
		    ivar_getOffset(iv[i]), v != NULL ? txt : "nil");
	}
	free(iv);
	return r;
}

/*
 * B2L: CMCapture's own model name (24B119: a once-made string at 0x1ee76f250, its once token at 0x1ee76f258, made by
 * the block at 0x1b05e6cf0 from the identity, "AP" or "DEV" taken off) is what it looks its D94/ plists up by, and the
 * key +[FigCaptureCameraParameters sharedInstance] files its parameters under. Here it came out nil: the plists were
 * asked for with no folder and sharedInstance put a nil key in its dictionary (cameracaptured aborted). Before it is
 * made, it is set to "D94". The cache's slide is taken from +[FigCaptureCameraParameters sharedInstance]
 * (0x1b0653868 in 24B119); any other build is left alone.
 * S10 port: iOS 27.2.1 (24B156, cache 8FEBF8F6) has CMCapture at the same addresses: +[FigCaptureCameraParameters
 * sharedInstance] at 0x1b0653868 and the block's "adrp x8, 0x1ee76f000; str x0, [x8, #592]" at 0x1b05e6d90, read in
 * that cache on 19 December 2026. So the fix below acts there unchanged.
 */
static void
b2l_model_name_fix(void)
{
	Class cp = objc_getClass("FigCaptureCameraParameters");
	IMP imp = cp ? method_getImplementation(class_getClassMethod(cp, sel_registerName("sharedInstance"))) : NULL;
	if (imp == NULL) {
		say("B2L model name: FigCaptureCameraParameters not found, left alone");
		return;
	}
	uintptr_t slide = (uintptr_t)ptrauth_strip((void *)imp, ptrauth_key_asia) - 0x1b0653868;
	uint32_t *code = (uint32_t *)(0x1b05e6d90 + slide);
	/* the block's "adrp x8, page of the name; str x0, [x8, #592]" (24B119): checked before anything is written */
	if (((uintptr_t)code & 0xfff) != (0x1b05e6d90 & 0xfff) || (code[1] & 0xffc003ff) != 0xf9000100 ||
	    ((code[1] >> 10) & 0xfff) != 592 / 8) {
		say("B2L model name: not 24B119's CMCapture (%08x %08x), left alone", code[0], code[1]);
		return;
	}
	CFStringRef *name = (CFStringRef *)(0x1ee76f250 + slide);
	long *once = (long *)(0x1ee76f258 + slide);
	char was[32] = "nil";
	if (*name != NULL) CFStringGetCString(*name, was, sizeof(was), kCFStringEncodingUTF8);
	if (*once == 0 && *name == NULL) {
		*name = CFSTR("D94");
		*once = -1;
		say("B2L model name: CMCapture's set to D94 before it was made");
	} else {
		say("B2L model name: CMCapture's already made: %s (once %ld)", was, *once);
	}
}

/*
 * B2L: D94's FocalLengthCharacterization entries (CameraSetup.plist) give LensID and ActuatorID but no IntegratorID,
 * which FigMotionProcessingUtilities reads as a number (assert at line 1860, -12783: the camera source pipeline never
 * ran). The sensor's dictionaries CMCapture hands out get IntegratorID [0] in each entry that has none.
 */

static id
b2l_sid_fix(id d)
{
	if (d == NULL || CFGetTypeID((CFTypeRef)d) != CFDictionaryGetTypeID()) return d;
	CFArrayRef flc = CFDictionaryGetValue((CFDictionaryRef)d, CFSTR("FocalLengthCharacterization"));
	if (flc == NULL || CFGetTypeID(flc) != CFArrayGetTypeID() || CFArrayGetCount(flc) == 0) return d;
	CFDictionaryRef e0 = CFArrayGetValueAtIndex(flc, 0);
	if (CFGetTypeID(e0) != CFDictionaryGetTypeID() || CFDictionaryContainsKey(e0, CFSTR("IntegratorID"))) return d;
	static CFMutableDictionaryRef made;     /* the fixed copy of each dictionary, kept: they are asked for again */
	static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
	pthread_mutex_lock(&lock);
	if (made == NULL) made = CFDictionaryCreateMutable(NULL, 0, NULL, &kCFTypeDictionaryValueCallBacks);
	CFTypeRef fixed = CFDictionaryGetValue(made, d);
	if (fixed == NULL) {
		CFMutableDictionaryRef copy = (CFMutableDictionaryRef)CFPropertyListCreateDeepCopy(NULL, (CFDictionaryRef)d,
		    kCFPropertyListMutableContainers);
		CFMutableArrayRef arr = (CFMutableArrayRef)CFDictionaryGetValue(copy, CFSTR("FocalLengthCharacterization"));
		int zero = 0;
		CFNumberRef z = CFNumberCreate(NULL, kCFNumberIntType, &zero);
		CFArrayRef one = CFArrayCreate(NULL, (const void **)&z, 1, &kCFTypeArrayCallBacks);
		for (CFIndex i = 0; i < CFArrayGetCount(arr); i++) {
			CFMutableDictionaryRef e = (CFMutableDictionaryRef)CFArrayGetValueAtIndex(arr, i);
			if (CFGetTypeID(e) == CFDictionaryGetTypeID() && !CFDictionaryContainsKey(e, CFSTR("IntegratorID"))) {
				CFDictionarySetValue(e, CFSTR("IntegratorID"), one);
			}
		}
		CFRelease(one);
		CFRelease(z);
		CFDictionarySetValue(made, d, copy);   /* (d is kept alive by CMCapture's parameters, which live on) */
		CFRelease(copy);
		fixed = copy;
		say("B2L camera parameters: IntegratorID [0] added to a sensor's FocalLengthCharacterization");
	}
	pthread_mutex_unlock(&lock);
	return (id)fixed;
}

static id
b2l_sid_for_port(id self, SEL sel, id port, id sensor)
{
	return b2l_sid_fix(((id (*)(id, SEL, id, id))b2l_sid_port)(self, sel, port, sensor));
}

static id
b2l_sid_for_stream(id self, SEL sel, id stream)
{
	return b2l_sid_fix(((id (*)(id, SEL, id))b2l_sid_stream)(self, sel, stream));
}

/* B2L: no segmentation masks here (BWMultiStreamCameraSourceNode.m:5351 asserts on a mask type the stream can't make) */
static id
b2l_no_mattes(id self, SEL sel)
{
	return (id)CFAutorelease(CFArrayCreate(NULL, NULL, 0, &kCFTypeArrayCallBacks));
}

static bool
b2l_no_masks(id self, SEL sel)
{
	return false;
}

/* where the source node takes each frame's motion from: our frames carry no ISP motion data */
static IMP b2l_motion_src_orig;
static int
b2l_motion_src(id self, SEL sel)
{
	int v = ((int (*)(id, SEL))b2l_motion_src_orig)(self, sel);
	static int told;
	if (!told++) {
		say("B2L motion: the source node's motion attachments source was %d, made 0", v);
	}
	return 0;
}

/* B2L: the preview stitcher's source rect came out 0x0 at the picture's centre: its zoom inputs, said */
static IMP b2l_bzf_orig;
static double
b2l_bzf_d(id self, SEL sel)
{
	double v = ((double (*)(id, SEL))b2l_bzf_orig)(self, sel);
	static int told;
	if (told++ < 6) {
		say("B2L stitch: -[BWPreviewStitcherCameraInfo baseZoomFactor] %g", v);
	}
	return v;
}
static float
b2l_bzf_f(id self, SEL sel)
{
	float v = ((float (*)(id, SEL))b2l_bzf_orig)(self, sel);
	static int told;
	if (told++ < 6) {
		say("B2L stitch: -[BWPreviewStitcherCameraInfo baseZoomFactor] %g (float)", v);
	}
	return v;
}
static IMP b2l_sfa_orig;
static float
b2l_sfa(id self, SEL sel, void *pb, CGRect used, double aspect, CFDictionaryRef md)
{
	float v = ((float (*)(id, SEL, void *, CGRect, double, CFDictionaryRef))b2l_sfa_orig)(self, sel, pb, used, aspect, md);
	static int told;
	if (told++ < 4) {
		CFStringRef *fk = dlsym(RTLD_DEFAULT, "kFigCaptureSampleBufferMetadata_FinalCropRect");
		CFTypeRef fc = md != NULL && fk != NULL && *fk != NULL ? CFDictionaryGetValue(md, *fk) : NULL;
		CGRect r = CGRectZero;
		if (fc != NULL && CFGetTypeID(fc) == CFDictionaryGetTypeID()) {
			CGRectMakeWithDictionaryRepresentation(fc, &r);
		}
		say("B2L stitch: scaleFactorApplied: used rect %g,%g %gx%g, aspect %g, metadata %s (%ld keys), FinalCropRect %s %g,%g %gx%g -> %g",
		    used.origin.x, used.origin.y, used.size.width, used.size.height, aspect, md ? "there" : "none",
		    md ? (long)CFDictionaryGetCount(md) : 0L, fc ? "there" : "none", r.origin.x, r.origin.y, r.size.width, r.size.height, v);
	}
	return v;
}

struct b2l_align { int a, b; };
static IMP b2l_tpb_orig;
typedef CGRect (*b2l_tpb_fn)(id, SEL, void *, CGRect, void *, CGRect, BOOL, CGPoint, float, CGRect, struct b2l_align, CGRect *, BOOL);
static CGRect
b2l_tpb(id self, SEL sel, void *src, CGRect sr, void *dst, CGRect dr, BOOL final, CGPoint shift, float scale, CGRect excl,
    struct b2l_align al, CGRect *srcOut, BOOL black)
{
	static int told;
	if (told++ < 6) {
		say("B2L stitch: transfer in: src rect %g,%g %gx%g, dst rect %g,%g %gx%g, final %d, shift %g,%g, scale %g",
		    sr.origin.x, sr.origin.y, sr.size.width, sr.size.height, dr.origin.x, dr.origin.y, dr.size.width, dr.size.height,
		    final, shift.x, shift.y, scale);
	}
	return ((b2l_tpb_fn)b2l_tpb_orig)(self, sel, src, sr, dst, dr, final, shift, scale, excl, al, srcOut, black);
}

static void
b2l_stitch_trace(void)
{
	{
		Class rc0 = objc_getClass("BWPreviewStitcherRenderer");
		static bool said;
		Method mt = rc0 != Nil && !said ? class_getInstanceMethod(rc0, sel_registerName(
		    "_transferPixelBuffer:rect:intoPixelBuffer:rect:isFinalOutput:withInputShift:scale:excludeOutputRect:outputAlignment:inputSourceRectOut:blackFillUnalignedEdges:")) : NULL;
		if (mt != NULL) {
			const char *t = method_getTypeEncoding(mt);
			say("B2L stitch: transferPixelBuffer's type %s", t ? t : "?");
			if (t != NULL && strncmp(t, "{CGRect=", 8) == 0) {
				b2l_tpb_orig = method_setImplementation(mt, (IMP)b2l_tpb);
			}
			said = true;
		}
	}
	{
		Class rc = objc_getClass("BWPreviewStitcherRenderer");
		Method m2 = rc != Nil && b2l_sfa_orig == NULL ?
		    class_getInstanceMethod(rc, sel_registerName("_scaleFactorAppliedForPixelBuffer:usedSourceRect:primaryCaptureRectAspectRatio:metadata:")) : NULL;
		if (m2 != NULL) {
			const char *t = method_getTypeEncoding(m2);
			say("B2L stitch: scaleFactorApplied's type %s", t ? t : "?");
			if (t != NULL && t[0] == 'f') {
				b2l_sfa_orig = method_setImplementation(m2, (IMP)b2l_sfa);
			}
		}
	}
	static bool done;
	Class ci = objc_getClass("BWPreviewStitcherCameraInfo");
	Method m = ci != Nil && !done ? class_getInstanceMethod(ci, sel_registerName("baseZoomFactor")) : NULL;
	if (m == NULL) {
		return;
	}
	const char *t = method_getTypeEncoding(m);
	say("B2L stitch: baseZoomFactor's type %s", t ? t : "?");
	if (t != NULL && t[0] == 'd') {
		b2l_bzf_orig = method_setImplementation(m, (IMP)b2l_bzf_d);
	} else if (t != NULL && t[0] == 'f') {
		b2l_bzf_orig = method_setImplementation(m, (IMP)b2l_bzf_f);
	}
	done = true;
}

/*
 * Round 155: iOS waits a second for a photograph when a graph stops, and then calls it off; ours take longer (camera_device.c,
 * hakios_camera_graph_stops()). `at_once': iOS does not wait either (somebody else needs the camera).
 */
static IMP b2l_stop_orig;

static void
b2l_will_stop_graph(id self, SEL s, signed char at_once)
{
	if (!at_once) {
		hakios_camera_graph_stops();
	}
	((void (*)(id, SEL, signed char))b2l_stop_orig)(self, s, at_once);
}

static void
b2l_cp_hook(const struct mach_header *mh, intptr_t slide)
{
	b2l_stitch_trace();
	{
		static bool mattes;
		Class f = objc_getClass("FigCaptureSourceVideoFormat");
		Method mm = f && !mattes ? class_getInstanceMethod(f, sel_registerName("supportedSemanticSegmentationMatteTypes")) : NULL;
		if (mm != NULL) {
			method_setImplementation(mm, (IMP)b2l_no_mattes);
			mattes = true;
		}
		static bool masks;
		Class nc = objc_getClass("BWMultiStreamCameraSourceNodeConfiguration");
		Method e = nc && !masks ? class_getInstanceMethod(nc, sel_registerName("semanticMasksOutputEnabled")) : NULL;
		Method t = nc && !masks ? class_getInstanceMethod(nc, sel_registerName("enabledSemanticMaskTypes")) : NULL;
		if (e != NULL && t != NULL) {
			method_setImplementation(e, (IMP)b2l_no_masks);
			method_setImplementation(t, (IMP)b2l_no_mattes);
			Method ms = class_getInstanceMethod(nc, sel_registerName("motionAttachmentsSource"));
			if (ms != NULL) {
				b2l_motion_src_orig = method_setImplementation(ms, (IMP)b2l_motion_src);
			}
			masks = true;
		}
	}
	{
		Class c = objc_getClass("FigCaptureCameraParameters");
		Method m = c && b2l_sid_port == NULL ? class_getInstanceMethod(c, sel_registerName("sensorIDDictionaryForPortType:sensorIDString:")) : NULL;
		if (m != NULL) b2l_sid_port = method_setImplementation(m, (IMP)b2l_sid_for_port);
		m = c && b2l_sid_stream == NULL ? class_getInstanceMethod(c, sel_registerName("sensorIDDictionaryForStream:")) : NULL;
		if (m != NULL) b2l_sid_stream = method_setImplementation(m, (IMP)b2l_sid_for_stream);
	}
	if (b2l_stop_orig == NULL) {
		Class c = objc_getClass("BWStillImageCoordinatorNode");
		Method m = c ? class_getInstanceMethod(c, sel_registerName("willStopGraph:")) : NULL;
		if (m != NULL) {
			b2l_stop_orig = method_getImplementation(m);    /* (there before anybody can come through) */
			method_setImplementation(m, (IMP)b2l_will_stop_graph);
			say("B2L stills: the graph's stop waits for a photograph that was asked for");
		}
	}
	(void)mh; (void)slide;
	if (b2l_cp_init != NULL) return;
	Class cp = objc_getClass("FigCaptureCameraParameters");
	Method mi = cp ? class_getInstanceMethod(cp, sel_registerName("init")) : NULL;
	if (mi != NULL) {
		b2l_cp_init = method_setImplementation(mi, (IMP)b2l_cp_init_logged);
		say("B2L camera parameters: init watched");
	}
}

static void
b2l_res_watch(void)
{
	b2l_cp_hook(NULL, 0);
	if (b2l_cp_init == NULL) _dyld_register_func_for_add_image(b2l_cp_hook);
	{
		Class c2 = objc_getClass("NSBundle");
		Method m2 = c2 ? class_getInstanceMethod(c2, sel_registerName("URLForResource:withExtension:")) : NULL;
		if (m2 != NULL) b2l_url2 = method_setImplementation(m2, (IMP)b2l_url_for2);
		m2 = c2 ? class_getInstanceMethod(c2, sel_registerName("pathForResource:ofType:")) : NULL;
		if (m2 != NULL) b2l_path2 = method_setImplementation(m2, (IMP)b2l_path_for2);
	}
	Class c = objc_getClass("NSBundle");
	Method m = c ? class_getInstanceMethod(c, sel_registerName("URLForResource:withExtension:subdirectory:")) : NULL;
	if (m != NULL) b2l_url_for_resource = method_setImplementation(m, (IMP)b2l_url_for);
	m = c ? class_getInstanceMethod(c, sel_registerName("pathForResource:ofType:inDirectory:")) : NULL;
	if (m != NULL) b2l_path_for_resource = method_setImplementation(m, (IMP)b2l_path_for);
	say("B2L resource watch: URL %s, path %s", b2l_url_for_resource ? "on" : "missing", b2l_path_for_resource ? "on" : "missing");
}

/*
 * B2L: cameracaptured's start preloads the capture shaders; with our Metal, the Portrait one (CCPortrait,
 * SDOFRenderingV5) asserts in PrewarmThreadSafeSBPs and cameracaptured aborts ~8 s after each start, so the
 * viewfinder never comes. The main binary imports FigCapturePreloadShaders, so dyld's interposing reaches it.
 * shortcut: no shader is preloaded (each is compiled when first used); a fix of the Portrait shader would undo this.
 */
extern void FigCapturePreloadShaders(void);
static void
b2l_no_preload(void)
{
	say("B2L shaders: FigCapturePreloadShaders skipped (the Portrait shader aborts cameracaptured)");
}
__attribute__((used, section("__DATA,__interpose"))) static const struct { const void *replacement, *original; }
b2l_interpose_preload = { (const void *)b2l_no_preload, (const void *)FigCapturePreloadShaders };
