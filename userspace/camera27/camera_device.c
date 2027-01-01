/*
 * The phone's cameras as Darwin's capture stack wants them: a FigCaptureDevice with two FigCaptureStreams,
 * the wide camera as the back camera and the front one as the front camera (and the
 * telephoto and the ultra-wide as cameras of their own, where the kernel offers them: camera_lenses.c), made for mediaserverd's
 * BWFigCaptureDeviceVendor in place of the device Apple's H10ISP.mediacapture makes of the iPhone's ISP
 * (part of libhakios.media.dylib; inject_media.c gives the vendor our device's create function when
 * the kernel has a camera: cam=5).
 *
 * Both are CoreMedia "derived objects" (CMDerivedObjectCreate): a table of functions for the base
 * class (properties) and one for the device or stream class, as H10ISP's are laid out in Darwin userland 16.5:
 *   device  RequestStreams, RelinquishStreams (and a processing session and Pearl calibration, not here)
 *   stream  Start, Stop, AddAttachmentsToSampleBuffer
 * A stream's frames go to the capture graph through the blocks it is given in its property
 * "VideoOutputHandlers" ({ output: { PixelBufferHandler: ^(CVPixelBufferRef, CMTime) } }), for the
 * outputs "VideoOutputConfigurations" describes (the graph's own buffer pools) and "VideoOutputsEnabled"
 * switches on. A frame: read from the kernel's /dev/hakios-camera (RAW10), made into a picture by
 * camera_isp.c (exposure, white balance kept to the sensor's reference lights, the colour matrix and
 * lens shading of the camera's own tuning, gamma, zoom), one pixel buffer for each output, with the
 * metadata the graph keeps its frame statistics and its zoom by. The kernel gives one sensor's frames
 * at a time: a stream that starts stops the other's frames and has the kernel change sensors.
 *
 * The formats the streams offer are named as the iPhone X's cameras' are in CMCapture's
 * D22/AVCaptureSession.plist (FigCaptureStreamFormats, by the sensor sizes and frame rates the plist
 * matches them by), so that their AVCaptureDevice formats and session presets resolve: the pictures
 * are scaled from the sensor's frames to whatever size is asked for.
 *
 * The shutter: StillImageCaptureNow asks for one frame of the whole sensor on the StillImage output
 * (the time machine's TimeMachineSuspendNow/ResumeNow are taken and ignored). Focus, where there is
 * a lens motor (the wide camera's): by contrast, continuous, and on the window a tap gives (af_frame()).
 *
 * On iOS 27 the same device is made in cameracaptured, which has the capture stack there (iOS 27 has no mediaserverd):
 * tools/ios27/camera/camera27.c and build.sh (cam.dylib), with the iPhone 11's formats (HAKIOS_CAMERA_N104) and its lines
 * to the console (HAKIOS_CAMERA_CONSOLE); docs/ios27/CAMERA.md.
 *
 * S10 port, round 144 (the kernel's frames are the S10's own sensors' now, bsd/dev/b2l_camera.c): on iOS 27 the kernel is
 * asked for frames only once the graph starts a stream (device_request_streams()); the sensor wanted is named before the
 * first read, so that no other is powered up for nothing; the frames say whether there is a telephoto, and one that fails
 * gives way to the wide camera instead of ending the picture (worker()).
 *
 * S10 port, round 148: the ultra-wide and the telephoto are streams of their own where the kernel offers them and they have not
 * brought cameracaptured down before (camera_lenses.c). A lens whose frames do not come has the wide one's stand in. The
 * silent change to the telephoto at 2x is then left out: the Camera app has a button for it.
 *
 * S10 port, round 153: a photograph is made of every pixel the sensor has (camera_whole.h), not of the viewfinder's frames.
 *
 * Everything asked of the device and the streams that is not answered here is said in mediaserverd's
 * log ("hakios: camera: ..."), once per property.
 */
#include <CoreFoundation/CoreFoundation.h>
#include <CoreGraphics/CGGeometry.h>
#include <CoreMedia/CoreMedia.h>
#include <CoreVideo/CoreVideo.h>
#include <IOSurface/IOSurfaceRef.h>
#include <dispatch/dispatch.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <mach/mach_time.h>
#include <math.h>
#include <notify.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysctl.h>
#include <time.h>
#include <unistd.h>
#include "camera_exif.h"        /* what the photographs' files say of how they were taken */
#include "camera_films.h"       /* films in HDR */
#include "camera_graphs.h"      /* graphs that come to nothing */
#include "camera_isp.h"
#include "camera_lenses.h"
#include "camera_moon.h"
#include "camera_live_ios.h"
#include "camera_say.h"
#include "scion_bootline.h"
#ifdef HAKIOS_CAMERA_N104
#include "camera_formats.h"     /* tools/ios27/camera: the streams' formats on iOS 27 */
#endif

#define say hakios_camera_say
#define say_value hakios_camera_say_value
#define say_once hakios_camera_say_once
#include "camera_af.h"          /* the focus, by contrast; it uses say() */
#define CAMERA_POOL_BODY
#include "camera_pool.h"        /* the pieces of a picture on every processor */
#include "camera_stage.h"       /* a frame's pictures on a thread of their own */
#include "camera_whole.h"       /* photographs of every pixel */
#include "camera_steady.h"      /* films held steady */
#include "camera_raw.h"         /* RAW photographs */
#include "camera_shade.h"       /* the lenses' own shades */
#include "camera_sixty.h"       /* films of sixty frames a second */

/* ---- CoreMedia's derived objects, as Darwin userland 16.5 lays them out ---------------------------------------- */

typedef struct OpaqueCMBaseObject *CMBaseObjectRef;
typedef const void *CMBaseClassID;

struct base_class {
	uint64_t        version;
	uint64_t        storage_size;
	Boolean         (*equal)(CMBaseObjectRef, CMBaseObjectRef);
	OSStatus        (*invalidate)(CMBaseObjectRef);
	void            (*finalize)(CMBaseObjectRef);
	CFStringRef     (*copy_debug_description)(CMBaseObjectRef);
	OSStatus        (*copy_property)(CMBaseObjectRef, CFStringRef, CFAllocatorRef, void *);
	OSStatus        (*set_property)(CMBaseObjectRef, CFStringRef, CFTypeRef);
	OSStatus        (*notification_barrier)(CMBaseObjectRef);
	const void *    protocols;
	const void *    reserved;
};
struct device_class {
	uint64_t        version;                /* 3 */
	void *          processing_session_create;
	OSStatus        (*request_streams)(CMBaseObjectRef, CFArrayRef, CFDictionaryRef);
	OSStatus        (*relinquish_streams)(CMBaseObjectRef, CFArrayRef, CFDictionaryRef);
	void *          pearl_calibration;
};
struct stream_class {
	uint64_t        version;                /* 2 */
	OSStatus        (*start)(CMBaseObjectRef);
	OSStatus        (*stop)(CMBaseObjectRef);
	OSStatus        (*add_attachments)(CMBaseObjectRef, CMSampleBufferRef, CFDictionaryRef);
};
struct vtable {
	const void *    reserved;
	const struct base_class *base;
	const void *    derived;
};

#define ERR_PARAM               (-12780)
#define ERR_NOT_AVAILABLE       (-12783)
#define ERR_UNSUPPORTED         (-12782)

static OSStatus (*derived_create)(CFAllocatorRef, const struct vtable *, CMBaseClassID, CMBaseObjectRef *);
static void *(*derived_storage)(CMBaseObjectRef);
static CMBaseClassID (*device_class_id)(void);
static CMBaseClassID (*stream_class_id)(void);
static CFStringRef port_back;           /* kFigCapturePortType_BackFacingCamera */
static CFStringRef port_front;          /* kFigCapturePortType_FrontFacingCamera */
static CFStringRef port_tele;           /* kFigCapturePortType_BackFacingTelephotoCamera (none: no telephoto stream) */
static CFStringRef port_ultra;          /* kFigCapturePortType_BackFacingSuperWideCamera (the same) */

/*
 * The frames' metadata: what H10ISP's stream attaches to every frame (a dictionary under
 * kFigCaptureSampleBufferAttachmentKey_MetadataDictionary, through the stream's
 * AddAttachmentsToSampleBuffer when the graph defers it), and what the capture device keeps its frame
 * statistics of. -[BWFrameStatisticsByPortType updateWithFrameMetadata:updateFocusDistance:] counts
 * a frame only for a buffer that has it, and -[BWFigVideoCaptureDevice
 * _stillImageCaptureInProgressSubstateForFrameStatisticsByPortType:...] puts a standard photograph
 * off until more than four frames have been counted (then only while AFStatus is 2, a coarse focus
 * scan): without it the shutter's capture was put off on every frame (the retry in
 * _updateStateUsingVideoSampleBuffer:fromCaptureStream:), for ever, and StillImageCaptureNow never
 * came. The dictionary goes on the pixel buffer too, and mutable, as the ISP's does: FigImageControl_Focus
 * (the device's camera controls, on every frame once the sample buffer has metadata) reads it from
 * the pixel buffer with no check that it is there -- CFDictionaryGetValue(NULL, ...): mediaserverd
 * died of SIGSEGV -- and adds its own keys to it. The keys are CoreMedia's; the values come from the
 * frame's header and our ISP's levels, in Apple's units where they are known (the exposure in seconds,
 * gains with 256 for 1x); lux and SNR are rough.
 */
enum {
	MD_PORT, MD_PTS, MD_EXPOSURE, MD_AGC, MD_ISP_DGAIN, MD_SENSOR_DGAIN, MD_ISO_BASE, MD_FRAME_RATE, MD_LUX, MD_SNR,
	MD_AF_STATUS, MD_FOCUSING, MD_AE_STABLE, MD_AE_LOCKED, MD_AWB_STABLE, MD_AWB_LOCKED, MD_AF_LOCKED, MD_ZOOM, MD_FNUMBER,
	MD_AF_STABLE, MD_FOCUS_PEAKS, MD_FOCUS_COMMAND, MD_AE_LIMITS, MD_BIAS, MD_BIAS_COMMAND, MD_MOTION, MD_LENS,
	MD_ISO, MD_MILLIMETRES, MD_ON_35MM, MD_BRIGHTNESS, MD_APERTURE, MD_KEYS
};
static const char *const md_names[MD_KEYS] = {
	"kFigCaptureStreamMetadata_PortType", "kFigCaptureSampleBufferAttachmentKey_OriginalPresentationTimeStamp",
	"kFigCaptureStreamMetadata_ExposureTime", "kFigCaptureStreamMetadata_AGC", "kFigCaptureStreamMetadata_ispDGain",
	"kFigCaptureStreamMetadata_sensorDGain", "kFigCaptureStreamMetadata_ISOBase", "kFigCaptureStreamMetadata_CurrentFrameRate",
	"kFigCaptureStreamMetadata_LuxLevel", "kFigCaptureStreamMetadata_NormalizedSNR", "kFigCaptureStreamMetadata_AFStatus",
	"kFigCaptureStreamMetadata_FocusingMethod", "kFigCaptureStreamMetadata_AEStable", "kFigCaptureStreamMetadata_AELocked",
	"kFigCaptureStreamMetadata_AWBStable", "kFigCaptureStreamMetadata_AWBLocked", "kFigCaptureStreamMetadata_AFLocked",
	"kFigCaptureStreamMetadata_ZoomFactor", "kFigCaptureStreamMetadata_TargetFNumber",
	"kFigCaptureStreamMetadata_AFStable", "kFigCaptureStreamMetadata_FocusPeakSumArray", "kFigCaptureStreamMetadata_FocusNowCommandID",
	"kFigCaptureStreamMetadata_AELimitsReached", "kFigCaptureStreamMetadata_ExposureBias", "kFigCaptureStreamMetadata_ExposureBiasCommandID",
	"kFigCaptureStreamMetadata_ISPMotionData", "kFigCaptureStreamMetadata_CurrentFocusPosition",
	"kFigCaptureStreamMetadata_ISOSpeedRating", "kFigCaptureStreamMetadata_FocalLength", "kFigCaptureStreamMetadata_FocalLenIn35mmFilm",
	"kFigCaptureStreamMetadata_BrightnessValue", "Fnumber",      /* (the key itself: CoreMedia gives no name for it) */
};
static CFStringRef md_key[MD_KEYS];
static CFStringRef md_attachment;       /* kFigCaptureSampleBufferAttachmentKey_MetadataDictionary */

static bool
find_functions(void)
{
	CFStringRef *port;

	derived_create = dlsym(RTLD_DEFAULT, "CMDerivedObjectCreate");
	derived_storage = dlsym(RTLD_DEFAULT, "CMBaseObjectGetDerivedStorage");
	device_class_id = dlsym(RTLD_DEFAULT, "FigCaptureDeviceGetClassID");
	stream_class_id = dlsym(RTLD_DEFAULT, "FigCaptureStreamGetClassID");
	port = dlsym(RTLD_DEFAULT, "kFigCapturePortType_BackFacingCamera");
	port_back = port != NULL ? *port : NULL;
	port = dlsym(RTLD_DEFAULT, "kFigCapturePortType_FrontFacingCamera");
	port_front = port != NULL ? *port : NULL;
	port = dlsym(RTLD_DEFAULT, "kFigCapturePortType_BackFacingTelephotoCamera");
	port_tele = port != NULL ? *port : NULL;
	port = dlsym(RTLD_DEFAULT, "kFigCapturePortType_BackFacingSuperWideCamera");
	port_ultra = port != NULL ? *port : NULL;
	port = dlsym(RTLD_DEFAULT, "kFigCaptureSampleBufferAttachmentKey_MetadataDictionary");
	md_attachment = port != NULL ? *port : NULL;
	for (int i = 0; i < MD_KEYS; i++) {
		port = md_names[i][0] == 'k' ? dlsym(RTLD_DEFAULT, md_names[i]) : NULL;
		md_key[i] = port != NULL ? *port : md_names[i][0] != 'k' ? CFStringCreateWithCString(NULL, md_names[i], kCFStringEncodingUTF8) : NULL;
		if (md_key[i] == NULL) {
			say("%s is not there: the frames' metadata go without it", md_names[i]);
		}
	}
	if (md_attachment == NULL || md_key[MD_PORT] == NULL) {
		say("kFigCaptureSampleBufferAttachmentKey_MetadataDictionary or the port's key is not there: frames without "
		    "metadata, and the shutter will wait for ever");
		md_attachment = NULL;
	}
	if (derived_create == NULL || derived_storage == NULL || device_class_id == NULL || stream_class_id == NULL || port_back == NULL ||
	    port_front == NULL) {
		say("CoreMedia's or CMCapture's functions are not there: no camera");
		return false;
	}
	return true;
}

/* ---- numbers and dictionaries ---------------------------------------------------------------------- */

static CFNumberRef
number_i(int64_t v)
{
	return CFNumberCreate(NULL, kCFNumberSInt64Type, &v);
}

static CFNumberRef
number_f(double v)
{
	return CFNumberCreate(NULL, kCFNumberDoubleType, &v);
}

/* some numbers in a row; given away with it */
CFArrayRef hakios_camera_numbers(const int *n, size_t count);

CFArrayRef
hakios_camera_numbers(const int *n, size_t count)
{
	CFMutableArrayRef a = CFArrayCreateMutable(NULL, (CFIndex)count, &kCFTypeArrayCallBacks);

	for (size_t i = 0; i < count; i++) {
		CFNumberRef one = number_i(n[i]);

		CFArrayAppendValue(a, one);
		CFRelease(one);
	}
	return a;
}

static void
put(CFMutableDictionaryRef d, const char *key, CFTypeRef value)
{
	CFStringRef k = CFStringCreateWithCString(NULL, key, kCFStringEncodingUTF8);

	CFDictionarySetValue(d, k, value);
	CFRelease(k);
	CFRelease(value);
}

static CFDictionaryRef
new_dict(void)
{
	return CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
}

static bool
key_is(CFStringRef key, const char *name)
{
	char buffer[128];

	return CFStringGetCString(key, buffer, sizeof(buffer), kCFStringEncodingUTF8) && strcmp(buffer, name) == 0;
}

/* ---- what the device and the stream say they have ---------------------------------------------------- */

/*
 * The capture stack asks only for the properties an object lists in its "SupportedPropertiesDictionary"
 * ({ name: { PropertyType, ReadWriteStatus } }). Listed here: what is answered, and what is taken
 * (and, for now, mostly not acted on) without failing the graph that sets it.
 */
struct prop {
	const char *name, *type, *access;
};

static const struct prop stream_props[] = {
	{ "PortType", "String", "ReadOnly" }, { "UniqueID", "String", "ReadOnly" }, { "NonLocalizedName", "String", "ReadOnly" },
	{ "ModuleInfo", "Collection", "ReadOnly" },             /* B2L: D94's sensor IDs (module_info()) */
	{ "SupportedFormatsArray", "Collection", "ReadOnly" }, { "FocalLength", "Number", "ReadOnly" },
	{ "LensFNumber", "Number", "ReadOnly" }, { "PixelSize", "Number", "ReadOnly" },
	{ "MaxZoomFactor", "Number", "ReadOnly" }, { "SupportedColorSpaces", "Collection", "ReadOnly" },
	{ "HasAutoFocusPositionSensor", "Boolean", "ReadOnly" }, { "Clock", "Clock", "ReadOnly" },
	{ "FormatIndex", "Number", "ReadWrite" }, { "MinimumFrameRate", "Number", "ReadWrite" }, { "MaximumFrameRate", "Number", "ReadWrite" },
	{ "MaximumAllowedFrameRate", "Number", "ReadWrite" }, { "VideoOutputConfigurations", "Collection", "ReadWrite" },
	{ "VideoOutputsEnabled", "Collection", "ReadWrite" }, { "VideoOutputHandlers", "Collection", "WriteOnly" },
	{ "DeferAdditionOfAttachments", "Boolean", "ReadWrite" }, { "TorchLevel", "Number", "ReadWrite" },
	{ "HighCurrentTorchEnabled", "Boolean", "ReadWrite" }, { "ColorSpace", "Number", "ReadWrite" }, { "ZoomFactor", "Number", "ReadWrite" },
	{ "ExposureBias", "Number", "ReadWrite" }, { "DeviceOrientation", "Number", "ReadWrite" }, { "FlashMode", "Number", "ReadWrite" },
	{ "StillImageCaptureNow", "Collection", "WriteOnly" }, { "LockAENow", "Boolean", "WriteOnly" }, { "UnlockAENow", "Boolean", "WriteOnly" },
	{ "LockAWBNow", "Boolean", "WriteOnly" }, { "UnlockAWBNow", "Boolean", "WriteOnly" }, { "MaxIntegrationTime", "Number", "ReadWrite" },
	{ "AEMaxGain", "Number", "ReadWrite" }, { "AEMinGain", "Number", "ReadWrite" }, { "FaceDetectionEnabled", "Boolean", "ReadWrite" },
	{ "VideoRecordingInProgress", "Boolean", "ReadWrite" }, { "MemoryPoolID", "Number", "ReadWrite" },
	{ "ChromaNoiseReductionEnabled", "Boolean", "ReadWrite" }, { "TemporalNoiseReductionEnabled", "Boolean", "ReadWrite" },
	{ "MultipleOutputSupportEnabled", "Boolean", "ReadWrite" }, { "VideoOutputsColorInfo", "Collection", "ReadWrite" },
	{ "RegionOfInterestForCameraControls", "Collection", "ReadWrite" }, { "AEMeteringMode", "Number", "ReadWrite" },
	{ "MaxFrameCoalescingDuration", "Number", "ReadWrite" }, { "LimitAERange", "Boolean", "ReadWrite" },
	{ "TimeMachineSuspendNow", "Boolean", "WriteOnly" }, { "TimeMachineResumeNow", "Boolean", "WriteOnly" },
	/* focus (the wide camera's lens motor; see af_frame()) */
	{ "AutoFocusNow", "Collection", "WriteOnly" }, { "ContinuousAutoFocusNow", "Collection", "WriteOnly" },
	{ "FocusNow", "Collection", "WriteOnly" }, { "PeakTrackingFocusNow", "Collection", "WriteOnly" },
	{ "LockAFNow", "Boolean", "WriteOnly" }, { "ManualFocusNow", "Collection", "WriteOnly" },
	{ "AFWindowParams", "Collection", "ReadWrite" }, { "AutoFocusMode", "Number", "ReadWrite" },
	/* exposure window: set on every frame by the autofocus processor; unlisted, each set failed (-12787) */
	{ "AEWindowParams", "Collection", "ReadWrite" }, { "Apply3AWindowSettings", "Number", "WriteOnly" },
}, device_props[] = {
	{ "StreamArray", "Collection", "ReadOnly" }, { "Clock", "Clock", "ReadOnly" }, { "ClientIsActive", "Boolean", "ReadWrite" },
	{ "SupportedSynchronizedStreamsGroups", "Collection", "ReadOnly" }, { "MemoryPoolID", "Number", "ReadWrite" },
};

static CFDictionaryRef
supported(const struct prop *p, size_t n)
{
	CFMutableDictionaryRef all = (CFMutableDictionaryRef)new_dict();

	for (size_t i = 0; i < n; i++) {
		CFMutableDictionaryRef one = (CFMutableDictionaryRef)new_dict();

		put(one, "PropertyType", CFStringCreateWithCString(NULL, p[i].type, kCFStringEncodingUTF8));
		put(one, "ReadWriteStatus", CFStringCreateWithCString(NULL, p[i].access, kCFStringEncodingUTF8));
		put(all, p[i].name, one);
	}
	return all;
}

/* ---- the formats ----------------------------------------------------------------------------------- */

#define PF_420F         0x34323066      /* '420f' */
#define PF_420V         0x34323076      /* '420v' */
#define PF_BGRA         0x42475241      /* 'BGRA' */
#define PF_XF20         0x78663230      /* 'xf20': iOS 27's 10-bit still image pool (camera_tenbit.c) */
#define PF_X420         0x78343230      /* 'x420': the scalers' of a film in HDR (camera_films.h) */

static CFDictionaryRef
output_info(int width, int height)
{
	CFMutableDictionaryRef o = (CFMutableDictionaryRef)new_dict();
	CFNumberRef pf[3] = { number_i(PF_420F), number_i(PF_420V), number_i(PF_BGRA) };
	CFArrayRef pfs = CFArrayCreate(NULL, (const void **)pf, 3, &kCFTypeArrayCallBacks);

	for (int i = 0; i < 3; i++) {
		CFRelease(pf[i]);
	}
	put(o, "SupportedPixelFormats", pfs);
	put(o, "NativeWidth", number_i(width));
	put(o, "NativeHeight", number_i(height));
	put(o, "MaxDownscaleFactor", number_f(32));
	put(o, "MaxScaleFactor", number_f(1));
	put(o, "MinScaleFactor", number_f(1.0 / 32));
	put(o, "OutputWidthAlignmentRequirement", number_i(16));
	return o;
}

static CFDictionaryRef
format(int sensor_width, int sensor_height, int max_fps, bool binned, double fov)
{
	CFMutableDictionaryRef f = (CFMutableDictionaryRef)new_dict(), outputs = (CFMutableDictionaryRef)new_dict();
	CMVideoFormatDescriptionRef fd = NULL;

	CMVideoFormatDescriptionCreate(NULL, PF_420F, sensor_width, sensor_height, NULL, &fd);
	if (fd != NULL) {
		put(f, "FormatDescription", fd);
	}
	put(f, "VideoMinFrameRate", number_f(2));
	put(f, "VideoMaxFrameRate", number_f(max_fps));
	put(f, "VideoIsBinned", CFRetain(binned ? kCFBooleanTrue : kCFBooleanFalse));
	put(f, "VideoBinningFactorHorizontal", number_i(binned ? 2 : 1));
	put(f, "VideoBinningFactorVertical", number_i(binned ? 2 : 1));
	put(f, "VideoFieldOfView", number_f(fov));
	put(f, "VideoMinIntegrationTime", number_i(100));
	put(f, "VideoMaxIntegrationTime", number_i(1000000 / 15));
	put(f, "VideoRawBitDepth", number_i(10));
	put(f, "VideoMaxWidth", number_i(sensor_width));
	put(f, "VideoMaxHeight", number_i(sensor_height));
	put(f, "Experimental", CFRetain(kCFBooleanFalse));
	put(f, "SensorWidth", number_i(sensor_width));
	put(f, "SensorHeight", number_i(sensor_height));
	put(f, "ISOBase", number_f(32));
	put(f, "DefaultAEMaxGain", number_f(64));

	/*
	 * The sensor crop geometry the capture-graph builder reads off this format to resolve non-zero
	 * output dimensions (confirmed by a hook: -[FigCaptureSourceVideoFormat sensorCropDimensions] /
	 * postGDCCropDimensions] return these). Everything spans the full sensor: no GDC crop.
	 */
	put(f, "SensorCropWidth", number_i(sensor_width));
	put(f, "SensorCropHeight", number_i(sensor_height));
	put(f, "PreGDCSensorCropWidth", number_i(sensor_width));
	put(f, "PreGDCSensorCropHeight", number_i(sensor_height));
	put(f, "PostGDCCropWidth", number_i(sensor_width));
	put(f, "PostGDCCropHeight", number_i(sensor_height));
	put(f, "GeometricDistortionCorrectedNativeWidth", number_i(sensor_width));
	put(f, "GeometricDistortionCorrectedNativeHeight", number_i(sensor_height));

	put(outputs, "PrimaryScaler", output_info(sensor_width, sensor_height));
	put(outputs, "SecondaryScaler", output_info(sensor_width, sensor_height));
	put(outputs, "StillImage", output_info(sensor_width, sensor_height));
	put(f, "SupportedOutputs", outputs);
	return f;
}

/* ---- the stream ------------------------------------------------------------------------------------- */

#define PHOTO_PATIENCE 20       /* frames, two thirds of a second, that a photograph waits for the focus */
#define HELD    3               /* the moving pictures kept from the pool after they are given (see deliver) */

struct output {
	const char *    name;
	CFDictionaryRef config;                 /* from VideoOutputConfigurations */
	bool            enabled;
	void *          handler;                /* a block: ^(CVPixelBufferRef, CMTime) */
	bool            said_shape;
	uint64_t        delivered, refused;
	CVPixelBufferRef held[HELD];            /* the pictures given last, kept from the pool (see deliver) */
	unsigned        held_next;
	bool            said_pool;
	uint32_t        width, height;          /* the last picture's */
	const void *volatile on_its_way;        /* the photograph given last, until the graph takes it out of its queue */
};

static void let_go(struct output *out);

bool hakios_camera_steady_asked(void);                  /* camera27.c: the graph that begins is one for a film held steady */

CFDictionaryRef (*hakios_camera_colour_info)(int space);        /* VideoOutputsColorInfo the graph has not set (NULL: empty); space: s->colour_space */
CFDictionaryRef hakios_camera_frame_colour;             /* iOS 27: every picture's colour attachments (camera_colour.c) */
CFDictionaryRef (*hakios_camera_colours_of)(int properties);    /* iOS's attachments for its number of them (the same) */
extern bool hakios_camera_hdr_way;      /* the way iOS takes to HLG is as it is known (the same) */
volatile int hakios_camera_still_colours = COLOURS_SRGB_601;    /* what a photograph's are to be (the same; camera_films.h) */

#ifdef HAKIOS_CAMERA_N104     /* iOS 27's graph also configures IntermediateTap, and reads every configuration back */
#define OUTPUTS 4
static const char *const output_names[OUTPUTS] = { "PrimaryScaler", "SecondaryScaler", "StillImage", "IntermediateTap" };
#else
#define OUTPUTS 3
static const char *const output_names[OUTPUTS] = { "PrimaryScaler", "SecondaryScaler", "StillImage" };
#endif

#define LENS_GOOD       30              /* pictures given: a lens's start went well (camera_lenses.c) */
#define MAX_ZOOM        16              /* (the most the iPhone X's wide camera zooms digitally) */

/*
 * The device's cameras, a stream each, as the iPhone X's are in CMCapture's D22/AVCaptureSession.plist
 * (its devices' uniqueIDs, and the stream formats its formats and presets are matched to by sensor size
 * and frame rate): the wide camera as the back camera, the front one as the front camera. The kernel
 * gives one sensor's frames at a time; a stream's frames start with its own sensor's (see worker()).
 */
static const struct camera {
	uint32_t        sensor;         /* the kernel's (the frames' sensor, HAKIOS_CAMERA_SENSOR) */
	const char      *name, *unique_id;
	int             module;         /* the sensor CMCapture's D94/CameraSetup.plist has for this place (DefaultSensorIDs) */
	double          focal_length, f_number, pixel_size, fov;
	int             formats[2][3];  /* sensor width, height, frames a second of "Photo" and of a video format */
	uint32_t        fallback;       /* the sensor whose frames stand in when the kernel's is gone (0: none) ... */
	float           fallback_zoom;  /* ... zoomed this much more, so that the picture is the same part of the scene */
} cameras[4] = {
#ifdef HAKIOS_CAMERA_N104
	/* iOS 27 (N104's plist): the streams offer tools/ios27/camera/camera_formats.c's formats; the lenses are the iPhone X's */
	{ 1, "Back Camera", "com.apple.avfoundation.avcapturedevice.built-in_video:0", 0x0903, 4.0, 1.8, 1.22, 65.0,
	  { { 4224, 3168, 60 }, { 4224, 2384, 60 } }, 0, 1 },  /* "Photo", "Video-60" */
	{ 2, "Front Camera", "com.apple.avfoundation.avcapturedevice.built-in_video:1", 0x0714, 2.87, 2.2, 1.0, 70.0,
	  { { 4032, 3024, 30 }, { 4032, 2272, 30 } }, 0, 1 },  /* "Photo", "Video-30" */
#else
	{ 1, "Back Camera", "com.apple.avfoundation.avcapturedevice.built-in_video:0", 0x0903, 4.0, 1.8, 1.22, 65.0,
	  { { 4032, 3024, 30 }, { 4224, 2376, 60 } }, 0, 1 },  /* "Photo", "Video-60" */
	{ 2, "Front Camera", "com.apple.avfoundation.avcapturedevice.built-in_video:1", 0x0714, 2.87, 2.2, 1.0, 70.0,
	  { { 3088, 2320, 30 }, { 3840, 2160, 30 } }, 0, 1 },  /* "Photo", "Video-30" */
#endif
	/*
	 * Star2's telephoto (the kernel's sensor 4, S5K3M3 on CSIS2) as D22's "Back Telephoto Camera" (built-in_video:2,
	 * whose baseCaptureDeviceUniqueID is the back camera's: its formats are named from the back camera's
	 * FigCaptureStreamFormats, so they are the back camera's here too). The iPhone X's telephoto: 6 mm, f/2.4, 1.0 um.
	 * If the kernel's telephoto fails, the wide camera's frames at twice the zoom.
	 */
	{ HAKIOS_CAMERA_SENSOR_TELE, "Back Telephoto Camera", "com.apple.avfoundation.avcapturedevice.built-in_video:2", 0x0913,
	  6.0, 2.4, 1.0, 35.0, { { 4032, 3024, 30 }, { 4224, 2376, 60 } }, 1, 2 },
	/* the S10's ultra-wide (S5K3P9: 1.8 mm, f/2.2, 1.0 um, 123 degrees from corner to corner, no lens motor); without its
	 * frames the wide camera's as they are: nothing shows more than it sees */
	{ HAKIOS_CAMERA_SENSOR_ULTRA, "Back Ultra Wide Camera", "com.apple.avfoundation.avcapturedevice.built-in_video:5", 0x0972,
	  1.8, 2.2, 1.0, 111.0, { { 4224, 3024, 30 }, { 4224, 2376, 60 } }, 1, 1 },
};
#define CAMERAS (sizeof(cameras) / sizeof(cameras[0]))

/*
 * The sensors that lie the other way up in the phone from the iPhone's, whose pictures are turned half round. iOS turns every
 * camera's picture the same quarter round, as an iPhone's sensors all lie the same way; in the S10 the front one lies half a
 * turn from the back one (Samsung's kernel has 270 degrees for it and 90 for the back), and its picture was upside down in boot
 * 154. The other two of the back have not been seen: cam_turned=MASK, bit n for sensor n (4 by itself), says otherwise.
 */
static bool
sensor_turned(uint32_t sensor)
{
	static long mask = -1;

	if (mask < 0) {
		mask = scion_boot_arg_number("cam_turned", 1 << 2) & 0x1f;
	}
	return (mask >> (sensor & 31) & 1) != 0;
}

/*
 * The back camera zoomed to 2x and more takes the telephoto's frames (twice the focal length: the S9+'s 26 and
 * 52 mm), its zoom halved, as D22's Dual Camera switches over -- Camera.app's 2x, Portrait and pinch zoom
 * all set the back camera's ZoomFactor, as there is no Dual Camera device here. Only with the telephoto there and not a camera
 * of its own (tele_now()); back to the wide camera below 1.9x (no flapping at 2x).
 * HAKIOS_CAMERA_NO_TELE_ZOOM in mediaserverd's environment: the wide camera's frames, zoomed, as before.
 */
#define TELE_ZOOM_ON    2.0f
#define TELE_ZOOM_OFF   1.9f
#define TELE_LENS_ZOOM  2.0f

static bool
tele_for_zoom(const struct camera *c, float zoom, bool on_tele, uint32_t tele)
{
	if (c->sensor != 1 || tele < 2 || getenv("HAKIOS_CAMERA_NO_TELE_ZOOM") != NULL) {
		return false;
	}
	return zoom >= (on_tele ? TELE_ZOOM_OFF : TELE_ZOOM_ON);
}

/* the sensor whose frames a camera's stream takes now: its own, or, its own gone in the kernel or FAILED, its stand-in's */
static uint32_t
wanted_sensor(const struct camera *c, uint32_t lenses, bool failed)
{
	return c->fallback != 0 && (failed || (lenses != 0 && (lenses >> c->sensor & 1) == 0)) ? c->fallback : c->sensor;
}

/*
 * The telephoto for tele_for_zoom(): the frames say which sensors there are (`lenses', the S10's kernel). Not where it is a
 * camera of its own, and not again for a worker it has failed.
 */
static uint32_t
tele_now(uint32_t lenses, bool failed)
{
	return !failed && (lenses >> HAKIOS_CAMERA_SENSOR_TELE & 1) != 0 && !hakios_camera_lens(HAKIOS_CAMERA_SENSOR_TELE) ? 2 : 0;
}

/* the kernel's next frames from the sensor `which' */
static void
ask_sensor(int device, uint32_t which)
{
	struct hakios_camera_command c = { .command = HAKIOS_CAMERA_SENSOR, .a = which, .b = ~0u };

	(void)write(device, &c, sizeof(c));
}

struct stream {
	CFArrayRef      formats;
	CFDictionaryRef supported;
	CFDictionaryRef colour_info;    /* from VideoOutputsColorInfo */
	CFDictionaryRef metadata;       /* the last frame's (frame_metadata()), for a buffer that has none of its own */
	pthread_mutex_t metadata_lock;  /* (not `lock': AddAttachmentsToSampleBuffer may come while a frame is given out) */
	unsigned        stills_wanted;  /* photographs asked for by StillImageCaptureNow, not yet given */
	uint32_t        stills_raw;     /* and which of them with a RAW (camera_raw.h, raw_asked()) */
	/*
	 * The frames before the one at hand, the newest first (S10, round 149): a photograph is made of them all (camera_merge.h).
	 * Nothing is copied for it: the next frame is read into the oldest one's place. The worker's alone.
	 */
	struct past {
		uint8_t         *frame[ISP_MERGE_MOST - 1];
		unsigned        frames;
		uint8_t         *dark;  /* and one with less light, taken for the photograph asked for (struct bracket) */
	} past;
	int             format_index;
	int             colour_space;   /* ColorSpace as it was set: 3 and 4 are HDR's */
	struct isp_hlg  hlg;            /* a film in HDR: its curve and colours (the pictures' thread alone) */
	struct gate     hdr_gate;       /* and whether the processor keeps up with it (camera_films.h) */
	bool            hdr_chosen;     /* the format is one for films in HDR */
	bool            hdr_drawn;      /* a picture of ten bits is among this frame's */
	double          min_fps, max_fps;
	float           zoom;           /* ZoomFactor: the picture is the middle 1/zoom of the sensor each way */
	const struct camera *camera;
	CFStringRef     port;
	bool            af_now;         /* a focus asked for (AutoFocusNow and the like): a search at the next frame */
	bool            af_locked;      /* LockAFNow: no search but one asked for */
	bool            af_resume;      /* ContinuousAutoFocusNow: what a tap focused on need not be kept any more */
	bool            af_after;       /* FocusNow's LockAfterFocus */
	int64_t         af_command;     /* FocusNow's CommandID, which the frames say back (-1: none) */
	float           af_window[4];   /* AFWindowParams: where to focus, as fractions of the picture (x0, y0, x1, y1) */
	float           ae_window[4];   /* AEWindowParams: what is to be well lit, the same */
	bool            ae_locked;      /* LockAENow, until UnlockAENow */
	int             ae_bias;        /* ExposureBias: 256 times two to the stops asked for */
	int64_t         ae_bias_command;        /* its CommandID (-1: none) */
	struct output   out[OUTPUTS];
	CFMutableDictionaryRef other_configs;   /* configurations of outputs not drawn (Depth ...), given back as set */
	pthread_mutex_t lock;
	pthread_t       worker;
	volatile bool   running;
	volatile bool   graph_running;  /* the capture graph has started this stream: frames may be given out */
	volatile bool   ending;         /* it is about to stop, and waits for a photograph (hakios_camera_graph_stops()) */
	bool            worker_started;
	struct graph    graph;          /* the one that is being made, or runs (camera_graphs.h; under graphs_lock) */
	bool            steady;         /* the graph that runs was asked for a film held steady (camera_steady.h) */
	bool            recording;      /* VideoRecordingInProgress: the frames are a film's, and are not to stand still for a photograph */
	struct photos   photos;         /* photographs of every pixel, being made */
	int             torch;
	float           torch_level;    /* TorchLevel as last taken by the kernel (0 to 1) */
	uint64_t        frames, stills_given;
};

/* what the graphs came to since this cameracaptured started (camera_graphs.h); the lock is taken last */
static struct graphs graphs;
static pthread_mutex_t graphs_lock = PTHREAD_MUTEX_INITIALIZER;

static struct stream *
stream_of(CMBaseObjectRef o)
{
	return derived_storage(o);
}

static int
output_index(CFStringRef name)
{
	for (int i = 0; i < OUTPUTS; i++) {
		if (key_is(name, output_names[i])) {
			return i;
		}
	}
	return -1;
}

static void
copy_entry(const void *key, const void *value, void *to)
{
	CFDictionarySetValue(to, key, value);
}

static OSStatus
stream_copy_property(CMBaseObjectRef o, CFStringRef key, CFAllocatorRef allocator, void *out)
{
	struct stream *s = stream_of(o);
	CFTypeRef value = NULL;

	(void)allocator;
	say_once("stream: asked for", key, NULL);       /* (once each: what FigFlashlight and the graph read) */
	if (key_is(key, "PortType")) {
		value = CFRetain(s->port);
	} else if (key_is(key, "ModuleInfo")) {
		/*
		 * B2L (after oosexgang/hakios-xnu-kernel components/camera): cameracaptured looks the camera's sensor up in
		 * CMCapture.framework/D94/CameraSetup.plist (TuningParameters, DefaultSensorIDs); without it +[FigCaptureCameraParameters sharedInstance] put nil in a dictionary and
		 * cameracaptured aborted. The motion processing then asks the module's lens, actuator and integrator.
		 */
		CFMutableDictionaryRef info = CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks,
		    &kCFTypeDictionaryValueCallBacks);
		/*
		 * FigMotionGetCameraCharacterizationData (24B119): with ModuleFocusID and ModuleActuatorID both non-zero it
		 * reads D94's FocalLengthCharacterization the new way (ModuleIDSchemeVersion, LensCoefficients); otherwise
		 * the old way, by ModuleLensID and LensCoefficient, which D94's tuning has not (-12783).
		 */
		const struct { CFStringRef k; int v; } kv[] = { { CFSTR("sensorID"), s->camera->module }, { CFSTR("ModuleLensID"), 0 },
		    { CFSTR("ModuleFocusID"), 1 }, { CFSTR("ModuleActuatorID"), 1 }, { CFSTR("ModuleIntegratorID"), 0 },
		    { CFSTR("ModuleIDSchemeVersion"), 1 } };
		for (size_t i = 0; i < sizeof(kv) / sizeof(kv[0]); i++) {
			CFNumberRef n = CFNumberCreate(NULL, kCFNumberIntType, &kv[i].v);
			CFDictionarySetValue(info, kv[i].k, n);
			CFRelease(n);
		}
		value = info;
	} else if (key_is(key, "UniqueID") || key_is(key, "ModelID")) {
		value = CFStringCreateWithCString(NULL, s->camera->unique_id, kCFStringEncodingUTF8);
	} else if (key_is(key, "NonLocalizedName") || key_is(key, "LocalizedName")) {
		value = CFStringCreateWithCString(NULL, s->camera->name, kCFStringEncodingUTF8);
	} else if (key_is(key, "Manufacturer")) {
		value = CFRetain(CFSTR("Apple Inc."));
	} else if (key_is(key, "SupportedFormatsArray")) {
		value = CFRetain(s->formats);
		static int told;
		if (told++ < 4) {
			CFIndex n = s->formats ? CFArrayGetCount(s->formats) : -1;
			say("B2L formats: SupportedFormatsArray asked: %ld formats", (long)n);
			for (CFIndex i = 0; i < n && i < 8; i++) {
				CFDictionaryRef f = CFArrayGetValueAtIndex(s->formats, i);
				int w = 0, h = 0, b = 0;
				double fps = 0;
				CFNumberRef x;
				if ((x = CFDictionaryGetValue(f, CFSTR("SensorWidth")))) CFNumberGetValue(x, kCFNumberIntType, &w);
				if ((x = CFDictionaryGetValue(f, CFSTR("SensorHeight")))) CFNumberGetValue(x, kCFNumberIntType, &h);
				if ((x = CFDictionaryGetValue(f, CFSTR("VideoMaxFrameRate")))) CFNumberGetValue(x, kCFNumberDoubleType, &fps);
				if ((x = CFDictionaryGetValue(f, CFSTR("SIFRBinningFactor")))) CFNumberGetValue(x, kCFNumberIntType, &b);
				CFBooleanRef sifr = CFDictionaryGetValue(f, CFSTR("SIFREnabled"));
				say("B2L formats:  %ld: %dx%d at %.0f, SIFR %s, binning %d, %ld keys", (long)i, w, h, fps,
				    sifr == kCFBooleanTrue ? "on" : sifr ? "off" : "none", b, (long)CFDictionaryGetCount(f));
			}
		}
	} else if (key_is(key, "FormatIndex")) {
		value = number_i(s->format_index);
	} else if (key_is(key, "MinimumFrameRate")) {
		value = number_f(s->min_fps);
	} else if (key_is(key, "MaximumFrameRate")) {
		value = number_f(s->max_fps);
	} else if (key_is(key, "Clock")) {
		value = CFRetain(CMClockGetHostTimeClock());
	} else if (key_is(key, "TorchLevel")) {
		value = number_f(s->torch_level);
	} else if (key_is(key, "ExposureBias")) {
		value = number_f(0);
	} else if (key_is(key, "VideoOutputConfigurations") || key_is(key, "VideoOutputsEnabled")) {
		/*
		 * ReadWrite, but the capture-graph builder READS these back while it builds the graph
		 * (BWMultiStreamCameraSourceNode's _updateOutputsStorage does a getProperty: for
		 * VideoOutputConfigurations, not IfSupported:), and a failed read tears the graph down. Return
		 * what each output holds now.
		 */
		bool configs = key_is(key, "VideoOutputConfigurations");
		CFMutableDictionaryRef d = (CFMutableDictionaryRef)new_dict();

		pthread_mutex_lock(&s->lock);
		for (int i = 0; i < OUTPUTS; i++) {
			CFStringRef name = CFStringCreateWithCString(NULL, output_names[i], kCFStringEncodingUTF8);

			if (configs) {
				if (s->out[i].config != NULL) {
#ifdef HAKIOS_CAMERA_N104
					CFDictionaryRef c = scioncam_config_read_back(s->camera->name, name, s->out[i].config);

					CFDictionarySetValue(d, name, c);
					CFRelease(c);
#else
					CFDictionarySetValue(d, name, s->out[i].config);
#endif
				}
			} else {
				CFDictionarySetValue(d, name, s->out[i].enabled ? kCFBooleanTrue : kCFBooleanFalse);
			}
			CFRelease(name);
		}
		if (configs && s->other_configs != NULL) {
			CFDictionaryApplyFunction(s->other_configs, copy_entry, d);
		}
		pthread_mutex_unlock(&s->lock);
		value = d;
	} else if (key_is(key, "VideoOutputsColorInfo")) {
		/*
		 * ReadWrite, and the capture graph READS it before it starts the session:
		 * -[BWMultiStreamCameraSourceNode _verifyColorSpacePropertiesForAllOutputs] does a
		 * getProperty:error: for it, and an error there fails the session's transition to running
		 * and tears the whole graph down again. What it holds matters only for an output whose
		 * colour space is not sRGB (_verifyColorSpacePropertiesForOutputID: returns at once when
		 * the output's colour space is 0), and sRGB is the only one this stream offers, so what
		 * the graph set is given back as it is.
		 */
		pthread_mutex_lock(&s->lock);
		value = s->colour_info != NULL ? CFRetain(s->colour_info) :     /* iOS 27: the node's own (camera_colour.c) */
		    hakios_camera_colour_info != NULL ? hakios_camera_colour_info(s->hdr_chosen ? s->colour_space : 0) : new_dict();
		pthread_mutex_unlock(&s->lock);
	} else if (key_is(key, "SupportedPropertiesDictionary")) {
		value = CFRetain(s->supported);
	} else if (key_is(key, "FocalLength")) {
		value = number_f(s->camera->focal_length);     /* (the iPhone X's cameras', in millimetres) */
	} else if (key_is(key, "LensFNumber")) {
		value = number_f(s->camera->f_number);
	} else if (key_is(key, "PixelSize")) {
		/*
		 * The capture-graph builder REQUIRES this of the stream: -[BWFigVideoCaptureStream
		 * initWithCaptureStream:...] does a getProperty: (not IfSupported:) for it, and without it the
		 * init fails, so FigVideoCaptureSourcesActivateAndCreateDevices errors and the graph is never
		 * built. The sensor's pixel pitch in micrometres (the iPhone X cameras'); any value in
		 * (0, 100) is accepted.
		 */
		value = number_f(s->camera->pixel_size);
	} else if (key_is(key, "MaxZoomFactor")) {
		value = number_f(MAX_ZOOM);
	} else if (key_is(key, "ZoomFactor")) {
		value = number_f(s->zoom);
	} else if (key_is(key, "SupportedColorSpaces")) {
		/* (sRGB alone, whatever films are offered: with a second entry iOS wants every graph in P3; camera_films.h) */
		value = hakios_camera_numbers(films_spaces, sizeof(films_spaces) / sizeof(films_spaces[0]));
	} else if (key_is(key, "ColorSpace")) {
		value = number_i(s->hdr_chosen ? s->colour_space : 0);
	} else if (key_is(key, "DeviceOrientation") || key_is(key, "FlashMode")) {
		value = number_i(0);
	} else if (key_is(key, "HasAutoFocusPositionSensor") || key_is(key, "HighCurrentTorchEnabled") ||
	    key_is(key, "DeferAdditionOfAttachments")) {
		value = CFRetain(kCFBooleanFalse);
	} else {
		say_once("stream: no answer for", key, NULL);
		return ERR_NOT_AVAILABLE;
	}
	hakios_camera_trace_named("stream: answered", s->camera->name, key, value);
	*(CFTypeRef *)out = value;
	return 0;
}

static void torch_set(struct stream *s, CFTypeRef value);
static void raw_tried(bool begins);

static double
dict_number(CFDictionaryRef d, const char *name, double otherwise)
{
	CFStringRef k = CFStringCreateWithCString(NULL, name, kCFStringEncodingUTF8);
	CFTypeRef v = CFDictionaryGetValue(d, k);
	double n = otherwise;

	CFRelease(k);
	if (v != NULL && CFGetTypeID(v) == CFNumberGetTypeID()) {
		CFNumberGetValue(v, kCFNumberDoubleType, &n);
	}
	return n;
}

/* a window of iOS's, in thousandths of the picture, as fractions of it; false: not one */
static bool
window_from(CFDictionaryRef w, float out[4])
{
	double x0, y0, width, height;

	if (w == NULL || CFGetTypeID(w) != CFDictionaryGetTypeID() || (width = dict_number(w, "width", 0)) <= 0 ||
	    (height = dict_number(w, "height", 0)) <= 0) {
		return false;
	}
	x0 = dict_number(w, "hStart", 0) / 1000;
	y0 = dict_number(w, "vStart", 0) / 1000;
	width /= 1000;
	height /= 1000;
	/* (at least a tenth of the frame each way, about the middle of what was asked) */
	if (width < 0.1) {
		x0 -= (0.1 - width) / 2;
		width = 0.1;
	}
	if (height < 0.1) {
		y0 -= (0.1 - height) / 2;
		height = 0.1;
	}
	x0 = x0 < 0 ? 0 : x0 + width > 1 ? 1 - width : x0;
	y0 = y0 < 0 ? 0 : y0 + height > 1 ? 1 - height : y0;
	out[0] = (float)x0;
	out[1] = (float)y0;
	out[2] = (float)(x0 + width);
	out[3] = (float)(y0 + height);
	return true;
}

/* AFWindowParams: the first window; none (or not one) is the middle */
static void
af_window(struct stream *s, CFTypeRef value)
{
	CFDictionaryRef w = NULL;

	if (value != NULL && CFGetTypeID(value) == CFArrayGetTypeID() && CFArrayGetCount(value) > 0) {
		w = CFArrayGetValueAtIndex(value, 0);
	}
	if (!window_from(w, s->af_window)) {
		s->af_window[0] = s->af_window[1] = 0.3f;
		s->af_window[2] = s->af_window[3] = 0.7f;
	}
}

static OSStatus
stream_set_property(CMBaseObjectRef o, CFStringRef key, CFTypeRef value)
{
	struct stream *s = stream_of(o);
	static unsigned told_bias;

	hakios_camera_trace_named("stream: set", s->camera->name, key, value);
	if (key_is(key, "FormatIndex")) {
		int64_t i = 0;

		raw_tried(true);        /* (a graph is being built: its outputs come after this) */

		if (value != NULL && CFGetTypeID(value) == CFNumberGetTypeID()) {
			CFNumberGetValue(value, kCFNumberSInt64Type, &i);
		}
		if (i < 0 || i >= CFArrayGetCount(s->formats)) {
			return ERR_PARAM;
		}
		s->format_index = (int)i;
		s->hdr_chosen = dict_number(CFArrayGetValueAtIndex(s->formats, (CFIndex)i), "VideoMaxFrameRate", 0) == FILMS_HDR_FPS;
		pthread_mutex_lock(&graphs_lock);
		graph_asked(&s->graph, s->hdr_chosen);
		const bool quiet = graphs.row >= GRAPH_QUIET;
		pthread_mutex_unlock(&graphs_lock);
		if (!quiet) {
			say("stream: format %lld", (long long)i);
		}
		if (s->hdr_chosen) {
			hakios_camera_try(HAKIOS_CAMERA_TRY_HDR, true);         /* (until its first picture is given) */
		}
		return 0;
	}
	if (key_is(key, "ZoomFactor")) {
		/*
		 * The zoom: the camera's pictures -- moving and still alike -- made of the middle of the sensor
		 * (src/camera_isp.c, crop()), as the iPhone's ISP crops for it. Digital: no more detail than
		 * that part of the sensor has.
		 */
		double zoom = 1;

		if (value != NULL && CFGetTypeID(value) == CFNumberGetTypeID()) {
			CFNumberGetValue(value, kCFNumberDoubleType, &zoom);
		}
		zoom = zoom < 1 ? 1 : zoom > MAX_ZOOM ? MAX_ZOOM : zoom;
		if (fabs(zoom - s->zoom) >= 0.25 || (zoom == 1) != (s->zoom == 1)) {
			say("stream: zoom %.2fx", zoom);
		}
		s->zoom = (float)zoom;
		return 0;
	}
	if (key_is(key, "MinimumFrameRate") || key_is(key, "MaximumFrameRate")) {
		double fps = 0;

		if (value != NULL && CFGetTypeID(value) == CFNumberGetTypeID()) {
			CFNumberGetValue(value, kCFNumberDoubleType, &fps);
		}
		*(key_is(key, "MinimumFrameRate") ? &s->min_fps : &s->max_fps) = fps;
		say_once("stream: set", key, value);
		return 0;
	}
	if (key_is(key, "VideoOutputConfigurations") || key_is(key, "VideoOutputsEnabled") || key_is(key, "VideoOutputHandlers")) {
		bool configs = key_is(key, "VideoOutputConfigurations"), enabled = key_is(key, "VideoOutputsEnabled");

		say_once("stream: set", key, value);
		if (value == NULL || CFGetTypeID(value) != CFDictionaryGetTypeID()) {
			return 0;
		}
#ifdef HAKIOS_CAMERA_N104
		if (graphs.row < GRAPH_QUIET) {
			scioncam_say_outputs(s->camera->name, key, value);
		}
#endif
		pthread_mutex_lock(&s->lock);
		CFIndex n = CFDictionaryGetCount(value);
		const void **keys = calloc((size_t)n + 1, sizeof(void *)), **values = calloc((size_t)n + 1, sizeof(void *));

		CFDictionaryGetKeysAndValues(value, keys, values);
		for (CFIndex i = 0; i < n; i++) {
			int k = CFGetTypeID(keys[i]) == CFStringGetTypeID() ? output_index(keys[i]) : -1;
			struct output *out;

			if (k < 0) {
				say_once("stream: an output not here:", keys[i], NULL);
#ifdef HAKIOS_CAMERA_N104
				if (configs && CFGetTypeID(keys[i]) == CFStringGetTypeID()) {
					if (s->other_configs == NULL) {
						s->other_configs = (CFMutableDictionaryRef)new_dict();
					}
					CFDictionarySetValue(s->other_configs, keys[i], values[i]);
				}
#endif
				continue;
			}
			out = &s->out[k];
			if (configs) {
				CFDictionaryRef c = CFGetTypeID(values[i]) == CFDictionaryGetTypeID() ? CFRetain(values[i]) : NULL;

				/*
				 * Round 177: before a photograph with a RAW, or of more pictures than the last one, only what is new is written (24B156,
				 * -[BWMultiStreamCameraSourceNode prepareForStillImageCaptureWith...]): the rest stays, the pool above all.
				 */
				if (c != NULL && out->config != NULL && CFDictionaryGetValue(c, CFSTR("BufferPool")) == NULL &&
				    (CFDictionaryGetValue(c, CFSTR("RetainedBufferCount")) != NULL ||
				    CFDictionaryGetValue(c, CFSTR("StillImage_SushiRawAttachmentOptionEnabled")) != NULL) && CFDictionaryGetCount(c) <= 2) {
					CFMutableDictionaryRef both = CFDictionaryCreateMutableCopy(NULL, 0, out->config);

					CFDictionaryApplyFunction(c, copy_entry, both);
					CFRelease(c);
					c = both;
				}
				if (out->config != NULL) {
					CFRelease(out->config);
				}
				let_go(out);
				out->config = c;
			} else if (enabled) {
				int64_t on = 1;

				if (CFGetTypeID(values[i]) == CFBooleanGetTypeID()) {
					on = CFBooleanGetValue(values[i]);
				} else if (CFGetTypeID(values[i]) == CFNumberGetTypeID()) {
					CFNumberGetValue(values[i], kCFNumberSInt64Type, &on);
				}
				out->enabled = on != 0;
				if (out->enabled) {
					pthread_mutex_lock(&graphs_lock);
					s->graph.on = true;
					pthread_mutex_unlock(&graphs_lock);
				}
			} else {
				CFTypeRef h = CFGetTypeID(values[i]) == CFDictionaryGetTypeID() ?
				    CFDictionaryGetValue(values[i], CFSTR("PixelBufferHandler")) : NULL;

				if (out->handler != NULL) {
					CFRelease(out->handler);
				}
				out->handler = h != NULL ? (void *)CFRetain(h) : NULL;
			}
		}
		free(keys);
		free(values);
		pthread_mutex_unlock(&s->lock);
		return 0;
	}
	if (key_is(key, "StillImageCaptureNow")) {
		/*
		 * The shutter: the capture graph's still image coordinator asks for a photograph by writing
		 * this, with what it wants of it (how many pictures, the flash, the settings' number by which
		 * it will know the frames again). One frame of the sensor goes to the StillImage output for
		 * each ask.
		 */
		const bool raw = value != NULL && CFGetTypeID(value) == CFDictionaryGetTypeID() &&
		    (CFDictionaryGetValue(value, CFSTR("AttachSushiRaw")) == kCFBooleanTrue || dict_number(value, "AttachSushiRaw", 0) != 0);

		pthread_mutex_lock(&s->lock);
		s->stills_raw = raw_asked(s->stills_raw, s->stills_wanted, raw);
		s->stills_wanted++;
		pthread_mutex_unlock(&s->lock);
		say_once("stream: a photograph asked for", key, value);
		return 0;
	}
	if (key_is(key, "ColorSpace")) {
		int64_t space = 0;

		if (value != NULL && CFGetTypeID(value) == CFNumberGetTypeID()) {
			CFNumberGetValue(value, kCFNumberSInt64Type, &space);
		}
		if (s->colour_space != (int)space) {
			say("stream: colour space %lld (3 and 4 are HDR's)", (long long)space);
		}
		s->colour_space = (int)space;
		return 0;
	}
	if (key_is(key, "VideoOutputsColorInfo")) {
		pthread_mutex_lock(&s->lock);
		if (s->colour_info != NULL) {
			CFRelease(s->colour_info);
		}
		s->colour_info = value != NULL && CFGetTypeID(value) == CFDictionaryGetTypeID() ? CFRetain(value) : NULL;
		pthread_mutex_unlock(&s->lock);
		return 0;
	}
	if (key_is(key, "TorchLevel")) {
		torch_set(s, value);
		return 0;
	}
	if (key_is(key, "AutoFocusNow") || key_is(key, "ContinuousAutoFocusNow") || key_is(key, "FocusNow") ||
	    key_is(key, "PeakTrackingFocusNow") || key_is(key, "LockAFNow") || key_is(key, "ManualFocusNow") ||
	    key_is(key, "AFWindowParams") || key_is(key, "AutoFocusMode")) {
		/*
		 * Camera.app's tap: AutoFocusMode "AutoFocusModeWeightedSum", AFWindowParams an array of
		 * { hStart, vStart, width, height, weight } in thousandths of the frame (the first window is
		 * the one taken here; an empty value is the middle), then AutoFocusNow (true). LockAFNow
		 * keeps the lens where it is until focus is asked for again.
		 */
		if (!key_is(key, "AFWindowParams") || (value != NULL && CFGetTypeID(value) == CFArrayGetTypeID() &&
		    CFArrayGetCount(value) > 0)) {
			say_value("stream: focus:", key, value);        /* (an empty window, the middle: often, unsaid) */
		}
		if (key_is(key, "AFWindowParams")) {
			af_window(s, value);
		} else if (key_is(key, "LockAFNow")) {
			s->af_locked = true;
		} else if (key_is(key, "AutoFocusNow") || key_is(key, "ContinuousAutoFocusNow") || key_is(key, "FocusNow") ||
		    key_is(key, "PeakTrackingFocusNow")) {
			CFDictionaryRef how = value != NULL && CFGetTypeID(value) == CFDictionaryGetTypeID() ? value : NULL;

			s->af_command = how != NULL ? (int64_t)dict_number(how, "CommandID", -1) : -1;
			s->af_after = how != NULL && dict_number(how, "LockAfterFocus", 0) != 0;
			s->af_locked = false;
			*(key_is(key, "ContinuousAutoFocusNow") ? &s->af_resume : &s->af_now) = true;
		}
		return 0;
	}
	if (key_is(key, "ExposureBias")) {
		/* the sun beside the square, and the stops in the app's bar: a number, or one in a dictionary with a CommandID */
		int64_t bias = 256;

		if (value != NULL && CFGetTypeID(value) == CFDictionaryGetTypeID()) {
			bias = (int64_t)dict_number(value, "ExposureBias", 256);
			s->ae_bias_command = (int64_t)dict_number(value, "CommandID", -1);
		} else if (value != NULL && CFGetTypeID(value) == CFNumberGetTypeID()) {
			CFNumberGetValue(value, kCFNumberSInt64Type, &bias);
		}
		bias = bias < 8 ? 8 : bias > 256 * 32 ? 256 * 32 : bias;
		if (told_bias++ < 40) {
			say("stream: brightness %+.2f stops", log2((double)bias / 256));
		}
		s->ae_bias = (int)bias;
		return 0;
	}
	if (key_is(key, "VideoRecordingInProgress")) {
		s->recording = value != NULL && CFGetTypeID(value) == CFBooleanGetTypeID() ? CFBooleanGetValue(value) : false;
		say("stream: a film %s", s->recording ? "begins" : "has ended");
		return 0;
	}
	if (key_is(key, "LockAENow") || key_is(key, "UnlockAENow")) {
		say_once("stream: set", key, value);
		s->ae_locked = key_is(key, "LockAENow");
		return 0;
	}
	if (key_is(key, "AEWindowParams")) {
		if (value != NULL && CFGetTypeID(value) == CFArrayGetTypeID() && CFArrayGetCount(value) > 0) {
			value = CFArrayGetValueAtIndex(value, 0);
		}
		if (!window_from(value, s->ae_window)) {
			s->ae_window[0] = s->ae_window[1] = 0;
			s->ae_window[2] = s->ae_window[3] = 1;
		}
		return 0;
	}
	say_once("stream: set (not used)", key, value);
	return 0;
}

/* the flashlight: TorchLevel (0 to 1) as thousandths to the kernel's /dev/hakios-torch (torch=3) */
static void
torch_set(struct stream *s, CFTypeRef value)
{
	float level = 0;
	uint32_t thousandths;

	if (value != NULL && CFGetTypeID(value) == CFNumberGetTypeID()) {
		CFNumberGetValue(value, kCFNumberFloatType, &level);
	}
	level = level < 0 ? 0 : level > 1 ? 1 : level;
	thousandths = (uint32_t)(level * 1000 + 0.5f);
	if (s->torch < 0) {
		s->torch = open("/dev/hakios-torch", O_WRONLY);
	}
	if (s->torch < 0 || write(s->torch, &thousandths, sizeof(thousandths)) != (ssize_t)sizeof(thousandths)) {
		say("the flashlight at %u of 1000 NOT TAKEN (%s)", thousandths, s->torch < 0 ? "no /dev/hakios-torch" :
		    strerror(errno));
		s->torch_level = 0;
	} else {
		say("the flashlight at %u of 1000", thousandths);
		s->torch_level = level;
	}
}

/* ---- the frames ------------------------------------------------------------------------------------- */

struct render_job {
	const struct isp *isp;
	const struct hakios_camera_frame *f;
	const uint8_t *raw;
	CVPixelBufferRef pb;
	uint32_t format, width, height, pieces;
	const struct isp_hlg *hlg;              /* of a picture of ten bits */
};

static void
past_drop(struct past *p)
{
	while (p->frames != 0) {
		free(p->frame[--p->frames]);
	}
	free(p->dark);
	p->dark = NULL;
}

static uint64_t camera_now_us(void);

/* `frame' becomes the newest of the past; what is given back is for the next one */
static uint8_t *
past_next(struct past *p, uint8_t *frame, size_t bytes)
{
	const unsigned most = sizeof(p->frame) / sizeof(p->frame[0]);
	uint8_t *place = p->frames < most ? malloc(bytes) : NULL;

	if (place == NULL) {
		if (p->frames == 0) {
			return frame;
		}
		place = p->frame[--p->frames];
	}
	memmove(p->frame + 1, p->frame, sizeof(p->frame[0]) * p->frames);
	p->frame[0] = frame;
	p->frames++;
	return place;
}

/* what the viewfinder waits for (camera_pool.h; cam_pool=N on the boot line: so many threads beside the one that asks, 0 dispatch's) */
static struct pool pool;

static void
pool_once(void)
{
	const long helpers = scion_boot_arg_number("cam_pool", 7);

	pool_begin(&pool, helpers < 0 ? 0 : (unsigned)helpers);
	say("the viewfinder's pieces: %u threads of ours, at %d", pool.helpers, CAMERA_THREAD_PLACE);
}

void
hakios_camera_at_once(size_t n, void *context, void (*work)(void *context, size_t i))
{
	static pthread_once_t once = PTHREAD_ONCE_INIT;

	pthread_once(&once, pool_once);
	if (pool.helpers == 0) {
		dispatch_apply_f(n, dispatch_get_global_queue(QOS_CLASS_USER_INTERACTIVE, 0), context, work);
	} else {
		pool_apply(&pool, n, context, work);
	}
}

/* (a photograph beside the viewfinder: whose pictures go first) */
static void
in_time(size_t n, void *context, void (*work)(void *context, size_t i))
{
	dispatch_apply_f(n, dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), context, work);
}

#define FILM_APART_US   4000            /* between the frames given for a Live Photo's film after its photograph (camera_whole.h) */

/* how many frames for a photograph: in good light there is little noise to take off, and less for a moving hand to blur. cam_merge=N: at most */
static unsigned
frames_for(const struct hakios_camera_frame *f)
{
	const long asked = scion_boot_arg_number("cam_merge", ISP_MERGE_MOST);
	const unsigned most = f->gain < 2 * f->gain_unity ? 4 : ISP_MERGE_MOST;

	return asked < 1 ? 1 : asked < (long)most ? (unsigned)asked : most;
}

/*
 * The photograph's frames, each with its bytes after it, made one, and which of them it looks like (*f, *raw: until then the first).
 * NULL: one frame's photograph.
 */
static struct isp_merged *
merged_frames(uint8_t *const *frame, unsigned n, const uint8_t *dark, isp_apply *run, const struct hakios_camera_frame **f, const uint8_t **raw)
{
	const struct hakios_camera_frame *header[ISP_MERGE_MOST];
	const uint8_t *bytes[ISP_MERGE_MOST];
	const uint64_t from = camera_now_us();
	unsigned first = 0;

	for (unsigned i = 0; i < n; i++) {
		header[i] = (const void *)frame[i];
		bytes[i] = frame[i] + sizeof(**f);
	}
	*f = header[0];
	*raw = bytes[0];

	struct isp_merged *merged = n < 2 ? NULL : isp_merge(header, bytes, n, (const void *)dark, dark != NULL ? dark + sizeof(**f) : NULL, run, &first);

	if (merged == NULL) {
		say("the photograph is of one frame (%u at hand)", n);
		return NULL;
	}
	say("%u of %u frames made one in %.0f ms, like number %u: the noise's square is %.0f%% of one frame's, measured %.2f times what "
	    "was reckoned; moved %d sites; the lights by a frame %.2f times darker (1: none)", merged->frames, n, (double)(camera_now_us() - from) / 1000, first, merged->mean * 100, merged->noise,
	    merged->moved, merged->times);
	*f = header[first];
	*raw = bytes[first];
	return merged;
}

static void
render_piece(void *context, size_t i)
{
	struct render_job *j = context;
	uint32_t rows = (j->height + j->pieces - 1) / j->pieces, first = (uint32_t)i * rows, end = first + rows;

	first &= ~1u;
	end = i + 1 == j->pieces ? j->height : end & ~1u;
	if (j->format == PF_X420 || j->format == PF_XF20) {
		(void)isp_render_hlg(j->isp, j->hlg, j->f, j->raw, CVPixelBufferGetBaseAddressOfPlane(j->pb, 0), CVPixelBufferGetBytesPerRowOfPlane(j->pb, 0),
		    CVPixelBufferGetBaseAddressOfPlane(j->pb, 1), CVPixelBufferGetBytesPerRowOfPlane(j->pb, 1), j->width, j->height, first, end);
	} else if (j->format == PF_BGRA) {
		isp_render_bgra(j->isp, j->f, j->raw, CVPixelBufferGetBaseAddress(j->pb), CVPixelBufferGetBytesPerRow(j->pb), j->width,
		    j->height, first, end);
	} else {
		isp_render_nv12(j->isp, j->f, j->raw, CVPixelBufferGetBaseAddressOfPlane(j->pb, 0), CVPixelBufferGetBytesPerRowOfPlane(j->pb, 0),
		    CVPixelBufferGetBaseAddressOfPlane(j->pb, 1), CVPixelBufferGetBytesPerRowOfPlane(j->pb, 1), j->width, j->height, first, end,
		    j->format == PF_420V);
	}
}

static CVPixelBufferRef
output_buffer(struct output *out)
{
	CVPixelBufferPoolRef pool = NULL;
	CVPixelBufferRef pb = NULL;
	CFTypeRef value = out->config != NULL ? CFDictionaryGetValue(out->config, CFSTR("BufferPool")) : NULL;

	/*
	 * The graph makes the pool itself and hands it over in the output's configuration
	 * (kFigCaptureStreamVideoOutputConfigurationKey_BufferPool), sized and laid out as the node
	 * behind the output wants it (an IOSurface each, extra rows at the bottom where a scaler wants
	 * them, as few buffers as the node holds at once) -- there is nothing for this side to choose,
	 * and a buffer of our own making is not one the graph would take. The configuration carries no
	 * width or height: the pool's buffers have them.
	 */
	if (value != NULL && CFGetTypeID(value) == CVPixelBufferPoolGetTypeID()) {
		pool = (CVPixelBufferPoolRef)value;
	}
	if (pool == NULL) {
		if (!out->said_shape) {
			out->said_shape = true;
			say("%s: no pool of the graph's in the configuration: no pictures", out->name);
		}
		return NULL;
	}
	for (unsigned i = 0; CVPixelBufferPoolCreatePixelBuffer(NULL, pool, &pb) != kCVReturnSuccess && i < HELD; i++) {
		/* a pool that will not grow that far: the oldest picture kept is the one to have */
		unsigned oldest = (out->held_next + i) % HELD;

		if (out->held[oldest] != NULL) {
			CVPixelBufferRelease(out->held[oldest]);
			out->held[oldest] = NULL;
		}
		if (!out->said_pool) {
			out->said_pool = true;
			say("%s: the graph's pool will not grow by %u: fewer pictures kept", out->name, HELD);
		}
	}
	if (pb == NULL) {
		/*
		 * The preview pool holds one buffer (MinimumBufferCount 1): while the graph still has it,
		 * there is none to be had, and this frame is not given out. Said at most every 300th frame.
		 */
		if (out->refused++ % 300 == 0) {
			say("%s: the graph's pool has no buffer to spare (%llu frames so)", out->name,
			    (unsigned long long)out->refused);
		}
		return NULL;
	}
	return pb;
}

typedef void (^pixel_buffer_handler)(CVPixelBufferRef, CMTime);

static void
let_go(struct output *out)
{
	for (unsigned i = 0; i < HELD; i++) {
		if (out->held[i] != NULL) {
			CVPixelBufferRelease(out->held[i]);
			out->held[i] = NULL;
		}
	}
}

static void
md_put(CFMutableDictionaryRef m, int key, CFTypeRef value)
{
	if (md_key[key] != NULL && value != NULL) {
		CFDictionarySetValue(m, md_key[key], value);
	}
	if (value != NULL) {
		CFRelease(value);
	}
}

/* the frame's metadata, as H10ISP's stream gives them (see md_names) */
static CFDictionaryRef
frame_metadata(const struct isp *isp, const struct hakios_camera_frame *f, const struct isp_stats *st, const struct stream *s,
    const struct af *af, int64_t af_command)
{
	CFMutableDictionaryRef m;
	double exposure = f->exposure_lines * (double)f->line_ns / 1e9, analog = f->gain_unity ? (double)f->gain / f->gain_unity : 1;
	double total = analog * isp->digital, fps = f->frame_lines && f->line_ns ? 1e9 / ((double)f->frame_lines * f->line_ns) : 30;
	/* (green's level for a second at 1x, a quarter of it: a room's 70 or so, daylight's tens of thousands) */
	double lux = exposure > 0 && total > 0 ? st->mean[1] / (exposure * total) / 4 * (f->aperture == 24 ? 2.56 : 1) : 0;

	if (md_attachment == NULL) {
		return NULL;
	}
	m = (CFMutableDictionaryRef)new_dict();
	md_put(m, MD_PORT, CFRetain(s->port));
	md_put(m, MD_PTS, CMTimeCopyAsDictionary(CMClockMakeHostTimeFromSystemUnits(f->time), NULL));
	md_put(m, MD_EXPOSURE, number_f(exposure));
	md_put(m, MD_AGC, number_i((int64_t)(analog * 256 + 0.5)));
	md_put(m, MD_ISP_DGAIN, number_i((int64_t)(isp->digital * 256 + 0.5)));
	md_put(m, MD_SENSOR_DGAIN, number_i(256));
	md_put(m, MD_ISO_BASE, number_f(32));
	md_put(m, MD_FRAME_RATE, number_f(fps));
	md_put(m, MD_LUX, number_i((int64_t)(lux + 0.5)));
	md_put(m, MD_SNR, number_f(40 - 10 * log10(total < 1 ? 1 : total)));
	/*
	 * What the camera app's square waits for (round 147; until then these were booleans, which CMCapture reads as numbers and
	 * so did not get, and a focus asked for was never told to be over). A focus is over when a frame has the CommandID it was
	 * asked with, FocusPeakSumArray, AFStable, and an AFStatus that is not 2; 2, looking for it, is said of one that was asked
	 * for and not of the lens's own searches, as the shutter waits while it is 2.
	 */
	const bool looking = af_searching(af), asked_for = looking && af->asked;
	int64_t peak = (int64_t)(af->last_measured * 1000 + 0.5f);
	CFNumberRef peaks[1] = { number_i(peak) };

	md_put(m, MD_AF_STATUS, number_i(asked_for ? 2 : 4));
	md_put(m, MD_FOCUSING, number_i(0));
	md_put(m, MD_AF_STABLE, number_i(!looking));
	md_put(m, MD_FOCUS_PEAKS, CFArrayCreate(NULL, (const void **)peaks, 1, &kCFTypeArrayCallBacks));
	CFRelease(peaks[0]);
	if (af_command >= 0) {
		md_put(m, MD_FOCUS_COMMAND, number_i(af_command));
	}
	md_put(m, MD_AF_LOCKED, number_i(s->af_locked || (af->asked && s->af_after && !looking)));
	/* (locked as soon as it is said to be stable: said when it is) */
	md_put(m, MD_AE_STABLE, number_i(isp->ae_stable));
	md_put(m, MD_AE_LOCKED, number_i(isp->ae_locked));
	md_put(m, MD_AE_LIMITS, number_i(isp->ae_at_limit));
	md_put(m, MD_BIAS, number_f(exif_stops(s->ae_bias)));
	if (s->ae_bias_command >= 0) {
		md_put(m, MD_BIAS_COMMAND, number_i(s->ae_bias_command));
	}
	md_put(m, MD_AWB_STABLE, number_i(1));
	md_put(m, MD_AWB_LOCKED, number_i(0));
	/*
	 * The zoom the picture was made with: the source node takes it for what the ISP applied
	 * (-[BWMultiStreamCameraSourceNode _ispAppliedZoomFactorFromSampleBufferMetadataDictionary:outputIndex:])
	 * and would make up the rest of what was asked for itself; without it, a zoomed preview stood still.
	 */
	md_put(m, MD_ZOOM, number_f(isp->zoom * (isp->lens_zoom > 0 ? isp->lens_zoom : 1)));
	const struct exif_lens lens = exif_lens(f->sensor, f->aperture);

	md_put(m, MD_FNUMBER, number_f(lens.f_number));
	md_put(m, MD_APERTURE, number_f(lens.f_number));
	md_put(m, MD_ISO, number_f(exif_iso(total)));
	md_put(m, MD_MILLIMETRES, number_f(lens.millimetres));
	md_put(m, MD_ON_35MM, number_i(lens.on_35mm));
	md_put(m, MD_BRIGHTNESS, number_f(exif_brightness(exposure, lens.f_number, exif_iso(total))));
	/*
	 * What the ISP measured with its gyroscope while the frame was taken (an int32 0, how many samples, 40 bytes each): none,
	 * which is an answer. Without it every frame of a lens that moves went without its matrix, five lines of errors each
	 * (boot 163). The matrix wants the lens's place too, 0 to 255.
	 */
	static const uint8_t no_motion[8];
	const uint32_t place = af->at == 0 ? 0 : af->at < 1023 ? af->at : 1023;

	md_put(m, MD_MOTION, CFDataCreate(NULL, no_motion, sizeof(no_motion)));
	md_put(m, MD_LENS, number_i(place * 255 / 1023));
	static int told_zoom;
	if (told_zoom++ < 3) {
		say("B2L stitch: frame metadata ZoomFactor %g (isp zoom %g, lens zoom %g)",
		    isp->zoom * (isp->lens_zoom > 0 ? isp->lens_zoom : 1), isp->zoom, isp->lens_zoom);
	}    /* BWExposureAnalyticsMonitor asserted "targetFNumber != 0" per frame */
	return m;
}

/* what is left of a picture's zoom without the one that was asked for */
static float
still_zoom(float made_with, float asked)
{
	const float left = made_with / (asked > 1 ? asked : 1);

	return left > 1.01f ? left : 1;
}

/* a picture for an output: its buffer, and what it is drawn into */
struct made {
	CVPixelBufferRef pb, draw;
	uint32_t        format, width, height;          /* of what is drawn */
	bool            still, p3;      /* p3: a film in HDR in P3's colours and not in BT.2020's */
};

static bool
picture_begin(struct output *out, struct made *m)
{
	CVPixelBufferRef pb = output_buffer(out);
	const bool still = strcmp(out->name, "StillImage") == 0;
	uint32_t pf, width, height;

	if (pb == NULL) {
		return false;
	}
	pf = CVPixelBufferGetPixelFormatType(pb);
	width = (uint32_t)CVPixelBufferGetWidth(pb);
	height = (uint32_t)CVPixelBufferGetHeight(pb);
	CVPixelBufferRef draw = pb;     /* what is drawn into: pb, or for a 10-bit pool an 8-bit buffer widened after */

#ifdef HAKIOS_CAMERA_N104
	if (still && pf == PF_XF20 && width > 0 && height > 0 && (draw = scioncam_tenbit_scratch(pb)) == NULL) {
		CVPixelBufferRelease(pb);
		return false;
	}
#endif
	const bool ten = !still && (pf == PF_X420 || pf == PF_XF20);    /* a film in HDR's: isp_render_hlg() */

	if (width == 0 || height == 0 || (!ten && pf != PF_420F && pf != PF_420V && pf != PF_BGRA && draw == pb)) {
		if (out->delivered == 0 && out->said_shape == false) {
			out->said_shape = true;
			say("%s: %ux%u %c%c%c%c buffers are not for this ISP", out->name, width, height, pf >> 24, pf >> 16 & 255,
			    pf >> 8 & 255, pf & 255);
		}
		CVPixelBufferRelease(pb);
		return false;
	}
	CVPixelBufferLockBaseAddress(pb, 0);
	CVPixelBufferLockBaseAddress(draw, 0);
	out->width = width;
	out->height = height;
	*m = (struct made){ pb, draw, draw == pb ? pf : PF_420F, width, height, still, false };
	return true;
}

/*
 * A photograph into `m', of `n' frames and one with less light (or NULL), as `isp' has them.
 *
 * It is given whole: iOS takes it that no zoom was applied to the StillImage output, and cuts the middle out itself (-[...
 * _ispAppliedZoomFactorFromSampleBufferMetadataDictionary:outputIndex:] in 24B156: the metadata's zoom is for the moving pictures
 * alone). With the zoom done here too it was done twice: 10x on the screen was 50x in the photograph (boot 162). What stands in
 * for a lens with a longer one's picture stays: isp->zoom is still_zoom()'s.
 */
static void
picture_photograph(const struct made *m, struct isp *isp, uint8_t *const *frame, unsigned n, const uint8_t *dark, isp_apply *run)
{
	struct render_job job = { .isp = isp, .pb = m->draw, .format = m->format, .width = m->width, .height = m->height, .pieces = 12 };
	const bool still = m->format != PF_BGRA;
	struct isp_merged *merged = merged_frames(frame, still ? n : 1, dark, run, &job.f, &job.raw);
	const uint64_t from = camera_now_us();

	if (merged != NULL) {
		/* (what is brighter than the sensor's white in it is drawn into the picture's: isp_tone_range()) */
		const float range = isp_range(isp, merged);

		isp->merged = merged;
		if (scion_boot_arg_number("cam_super", 1) == 0) {
			merged->parts = 0;
		}
		if (range > 1) {
			isp_tone_range(isp, range);
			say("the photograph's white is %.1f times the sensor's", range);
		}
	}
	if (still) {
		int blur = 0, black = 0;
		const uint64_t before = camera_now_us();
		struct isp_look *look = scion_boot_arg_number("cam_look", 1) != 0 ? isp_look(isp, job.f, job.raw, &blur, &black) : NULL;

		isp->look = look;
		say("its edges are %d hundredths of a site wide, its black is at %d thousandths of white: seen in %.0f ms", blur, black,
		    (double)(camera_now_us() - before) / 1000);
		isp_render_still(isp, job.f, job.raw, CVPixelBufferGetBaseAddressOfPlane(m->draw, 0), CVPixelBufferGetBytesPerRowOfPlane(m->draw, 0),
		    CVPixelBufferGetBaseAddressOfPlane(m->draw, 1), CVPixelBufferGetBytesPerRowOfPlane(m->draw, 1), m->width, m->height,
		    m->format == PF_420V, run);
		isp->look = NULL;
		isp_look_free(look);
		if (merged != NULL && merged->parts > 2) {
			const uint32_t *t = merged->tally;

			say("the frames' own sites in place of guesses in %u blocks of %u that have something in them; %u%% of what they had to say was not heard",
			    t[1], t[0], t[0] != 0 ? (unsigned)(100ull * t[2] / ((uint64_t)t[0] * merged->parts)) : 0);
		}
	} else {
		run(job.pieces, &job, render_piece);
	}
	isp->merged = NULL;
	isp_merged_free(merged);
	/* (what a photograph's colours and its sharpness hang on, beside it) */
	say("a photograph of %ux%u made of a sensor's %ux%u in %.0f ms; camera %u, white by %.0f K (red %.2f, blue %.2f), the lens at %d (%u far, %u near)",
	    m->width, m->height, job.f->width, job.f->height, (double)(camera_now_us() - from) / 1000, job.f->sensor, (double)isp_cct(isp), (double)isp->wb[0],
	    (double)isp->wb[2], job.f->focus == HAKIOS_CAMERA_NO_FOCUS ? -1 : (int)(job.f->focus & ~HAKIOS_CAMERA_FOCUS_MOVED), job.f->focus_far, job.f->focus_near);
}

/* ---- a photograph taken while a film is made in HDR: its colours are to be the graph's (camera_colour.c, camera_films.h) ---- */

struct recolour {
	const struct made *m;
	const struct still_colours *to;
	uint32_t        pieces;
};

static void
recolour_piece(void *context, size_t i)
{
	const struct recolour *r = context;
	const struct made *m = r->m;
	const uint32_t rows = (m->height / r->pieces + 2) & ~1u, first = (uint32_t)i * rows, end = first + rows < m->height ? first + rows : m->height;
	const uint8_t *y = CVPixelBufferGetBaseAddressOfPlane(m->draw, 0), *uv = CVPixelBufferGetBaseAddressOfPlane(m->draw, 1);
	uint8_t *to = CVPixelBufferGetBaseAddressOfPlane(m->pb, 0), *to_uv = CVPixelBufferGetBaseAddressOfPlane(m->pb, 1);
	const size_t ys = CVPixelBufferGetBytesPerRowOfPlane(m->draw, 0), us = CVPixelBufferGetBytesPerRowOfPlane(m->draw, 1);
	const size_t yt = CVPixelBufferGetBytesPerRowOfPlane(m->pb, 0), ut = CVPixelBufferGetBytesPerRowOfPlane(m->pb, 1);

	for (uint32_t row = first; row < end; row += 2) {
		const uint32_t next = row + 1 < m->height ? row + 1 : row;

		still_colours_rows(r->to, y + row * ys, y + next * ys, uv + row / 2 * us, to + row * yt, to + next * yt, to_uv + row / 2 * ut, m->width, m->draw != m->pb);
	}
}

static bool
picture_recoloured(const struct made *m, int which)
{
	static struct still_colours to;                 /* (photographs are made one at a time) */
	struct recolour r = { m, &to, 12 };

	if (!m->still || !still_colours_other(which) || m->format != PF_420F) {
		return false;
	}
	still_colours_make(&to, which);
	in_time(r.pieces, &r, recolour_piece);
	return true;
}

/* drawn: the buffer is let go of, and says what it is */
static void
picture_end(const struct made *m, CFDictionaryRef metadata)
{
	CVPixelBufferRef pb = m->pb;
	const int which = hakios_camera_still_colours;
	const bool other = picture_recoloured(m, which);

#ifdef HAKIOS_CAMERA_N104
	if (m->draw != pb && !other) {
		scioncam_tenbit_widen(m->draw, pb);
	}
#endif
	CVPixelBufferUnlockBaseAddress(m->draw, 0);
	CVPixelBufferUnlockBaseAddress(pb, 0);
	CVBufferSetAttachment(pb, kCVImageBufferYCbCrMatrixKey, kCVImageBufferYCbCrMatrix_ITU_R_601_4, kCVAttachmentMode_ShouldPropagate);
	CVBufferSetAttachment(pb, kCVImageBufferColorPrimariesKey, kCVImageBufferColorPrimaries_ITU_R_709_2, kCVAttachmentMode_ShouldPropagate);
	CVBufferSetAttachment(pb, kCVImageBufferTransferFunctionKey, kCVImageBufferTransferFunction_ITU_R_709_2,
	    kCVAttachmentMode_ShouldPropagate);
	if (hakios_camera_frame_colour != NULL) {
		CVBufferSetAttachments(pb, hakios_camera_frame_colour, kCVAttachmentMode_ShouldPropagate);
	}
	if ((other || m->format == PF_X420 || m->format == PF_XF20) && hakios_camera_colours_of != NULL) {
		CFDictionaryRef colours = hakios_camera_colours_of(other ? which : m->p3 ? COLOURS_P3_HLG_709 : COLOURS_2020_HLG);

		if (colours != NULL) {
			CVBufferSetAttachments(pb, colours, kCVAttachmentMode_ShouldPropagate);
		}
	}

	if (metadata != NULL) {
		CFMutableDictionaryRef m = CFDictionaryCreateMutableCopy(NULL, 0, metadata);
		/*
		 * The picture's whole rect as its crop and valid rect: without them the preview stitcher took a 0x0
		 * source rect at the picture's centre (VTPixelRotationSession drew nothing: black viewfinder).
		 *
		 * Round 150: the two are not measured alike. ValidBufferRect is in pixels (CMCapture takes the buffer's
		 * width and height when it is missing), FinalCropRect in parts of the picture (it takes 0,0 1x1 when it
		 * is missing, FigCaptureMetadataUtilitiesGetFinalCropRect). In pixels like the other one, the still image
		 * scaler multiplied it by the size again: in boot 159 it asked for 504*4032,0 3024*4032x3024*3024 of a
		 * picture of 4032x3024, nobody could, and no photograph was saved; the viewfinder's scale came out as
		 * 1/1178. cam_crop_pixels=1: as before.
		 */
		static CFStringRef *final_crop, *valid_rect;
		static bool looked;
		if (!looked) {
			final_crop = dlsym(RTLD_DEFAULT, "kFigCaptureSampleBufferMetadata_FinalCropRect");
			valid_rect = dlsym(RTLD_DEFAULT, "kFigCaptureStreamMetadata_ValidBufferRect");
			looked = true;
		}
		CFDictionaryRef whole = CGRectCreateDictionaryRepresentation(CGRectMake(0, 0, CVPixelBufferGetWidth(pb),
		    CVPixelBufferGetHeight(pb)));
		if (whole != NULL) {
			static long in_pixels = -1;
			CFDictionaryRef all = CGRectCreateDictionaryRepresentation(CGRectMake(0, 0, 1, 1));

			if (in_pixels < 0) {
				in_pixels = scion_boot_arg_number("cam_crop_pixels", 0);
			}
			if (final_crop != NULL && *final_crop != NULL && all != NULL) {
				CFDictionarySetValue(m, *final_crop, in_pixels > 0 ? whole : all);
			}
			if (all != NULL) {
				CFRelease(all);
			}
			if (valid_rect != NULL && *valid_rect != NULL) {
				CFDictionarySetValue(m, *valid_rect, whole);
			}
			CFRelease(whole);
		}

		CVBufferSetAttachment(pb, md_attachment, m, kCVAttachmentMode_ShouldPropagate);
		CFRelease(m);
	}

}

/* and is the graph's */
static void
picture_give(struct output *out, const struct made *m, uint64_t time)
{
	CVPixelBufferRef pb = m->pb;
	const uint32_t pf = CVPixelBufferGetPixelFormatType(pb);

	if (strcmp(out->name, "StillImage") == 0) {
		out->on_its_way = pb;
	}
	((pixel_buffer_handler)out->handler)(pb, CMClockMakeHostTimeFromSystemUnits(time));
	/*
	 * The moving picture's buffers are kept for HELD frames after they are given. The preview's pool
	 * would otherwise hand a buffer straight back -- the graph lets go of it as soon as it has passed
	 * it on -- while it is still on its way to the screen (the preview sink, Camera.app's image queue,
	 * the window server copying it), and the next frame drawn into it showed as bands of two frames,
	 * torn across. Kept, they make the pool take others. (One kept was not enough.)
	 */
	if (strcmp(out->name, "StillImage") != 0) {
		if (out->held[out->held_next] != NULL) {
			CVPixelBufferRelease(out->held[out->held_next]);
		}
		out->held[out->held_next] = pb;
		out->held_next = (out->held_next + 1) % HELD;
	} else {
		CVPixelBufferRelease(pb);
	}
	if (out->delivered++ == 0) {
		say("%s: the first picture given (%ux%u %c%c%c%c)", out->name, m->width, m->height, pf >> 24, pf >> 16 & 255,
		    pf >> 8 & 255, pf & 255);
	}
}

/* True: a picture went to the output (no buffer free, or one of a shape this does not draw: false) */
static bool
deliver(struct stream *s, struct output *out, const struct isp *isp, const struct hakios_camera_frame *f, const uint8_t *raw,
    CFDictionaryRef metadata)
{
	struct made m;

	if (!picture_begin(out, &m)) {
		return false;
	}
	if (strcmp(out->name, "StillImage") == 0) {
		/* the frame at hand and those before it */
		uint8_t *frame[ISP_MERGE_MOST] = { (uint8_t *)(uintptr_t)(const void *)f };
		const unsigned most = frames_for(f);
		struct isp made = *isp;
		unsigned n = 1;

		for (; n < most && n <= s->past.frames; n++) {
			frame[n] = s->past.frame[n - 1];
		}
		made.zoom = still_zoom(isp->zoom, s->zoom);
		picture_photograph(&m, &made, frame, n, s->past.dark, hakios_camera_at_once);
	} else {
		/* (16 pieces: each works out some rows around its own as well, and with 32 of them that was a quarter of the work) */
		struct render_job job = { isp, f, raw, m.draw, m.format, m.width, m.height, 16, &s->hlg };

		if (m.format == PF_X420 || m.format == PF_XF20) {
			m.p3 = s->colour_space == 3;
			(void)isp_hlg_make(isp, m.p3, m.format == PF_X420, &s->hlg);
			s->hdr_drawn = true;
			if (out->delivered == 0) {
				say("%s: a film in HDR: ten bits a sample, HLG, %s's colours", out->name, m.p3 ? "P3" : "BT.2020");
			}
			hakios_camera_try(HAKIOS_CAMERA_TRY_HDR, false);
		}

		hakios_camera_at_once(job.pieces, &job, render_piece);
	}
	picture_end(&m, metadata);
	picture_give(out, &m, f->time);
	if (strcmp(out->name, "StillImage") != 0 && !s->graph.given) {
		pthread_mutex_lock(&graphs_lock);
		graph_gives(&s->graph, &graphs);
		pthread_mutex_unlock(&graphs_lock);
	}
	return true;
}

static void picture_raw(const struct made *m, const struct isp *isp, const struct hakios_camera_frame *f, uint32_t promised);

/*
 * A photograph of every pixel (camera_whole.h), on the photographs' own thread: only its beginning and its end keep the viewfinder
 * waiting. A graph that has gone meanwhile gets nothing; one without a buffer to spare is asked again for a while, and then it is
 * as if nothing had been taken for it: the photograph is wanted still.
 */
static void
photo_make(void *context, struct photo *p)
{
	struct stream *s = context;
	struct output *out = &s->out[output_index(CFSTR("StillImage"))];
	const struct hakios_camera_frame *f = (const void *)p->whole.frame[0];
	struct made m;
	bool begun = false, gone = false;

	for (int tries = 0; tries < 100 && !begun && !gone; tries++) {
		if (tries != 0) {
			usleep(20000);
		}
		pthread_mutex_lock(&s->lock);
		gone = !s->graph_running || out->handler == NULL || out->config == NULL;
		begun = !gone && picture_begin(out, &m);
		pthread_mutex_unlock(&s->lock);
	}
	if (begun) {
		picture_photograph(&m, &p->isp, p->whole.frame, p->whole.frames, p->whole.dark, in_time);
		picture_end(&m, p->metadata);
		if (p->raw) {
			picture_raw(&m, &p->isp, f, s->camera->sensor);
		}
	}
	pthread_mutex_lock(&s->lock);
	if (begun && s->graph_running && out->handler != NULL) {
		picture_give(out, &m, f->time);
		say("the photograph is given, of every pixel, %.0f ms after it was asked for (%llu so far)", (double)(camera_now_us() - p->asked_us) / 1000,
		    (unsigned long long)++s->stills_given);
	} else {
		if (begun) {
			CVPixelBufferRelease(m.pb);
		}
		if (!gone && !begun) {
			s->stills_wanted++;
			s->stills_raw = s->stills_raw << 1 | p->raw;
		}
		say("the photograph is not given: %s", begun || gone ? "the graph has stopped" : "no buffer for it");
	}
	pthread_mutex_unlock(&s->lock);
	if (p->metadata != NULL) {
		CFRelease(p->metadata);
	}
}

/* ---- RAW photographs (camera_raw.h) ---- */

/*
 * What is offered: CoreVideo's name for it and its size; 0: none. The same answer for as long as cameracaptured lives. On trial as the lenses are
 * (camera_lenses.c): every graph has a place for it, whether a program wants one or not. cam_raw=0 on the boot line: never.
 */
uint32_t
hakios_camera_raw(uint32_t sensor, int size[2])
{
	static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
	static int is;                  /* 0 not looked yet, 1 offered, -1 not */

	pthread_mutex_lock(&lock);
	if (is == 0) {
		const bool off = scion_boot_arg_number("cam_raw", 1) == 0, fell = hakios_camera_tries(HAKIOS_CAMERA_TRY_RAW) >= HAKIOS_CAMERA_TRIES;

		is = off || fell || scion_boot_arg_number("cam_whole", 1) == 0 ? -1 : 1;
		say("RAW photographs: %s", is > 0 ? "offered" : off ? "not offered (cam_raw=0)" : fell ? "not offered: cameracaptured ended both times they were tried" :
		    "not offered: there is not every pixel (cam_whole=0)");
	}
	const bool offered = is > 0 && sensor < sizeof(raw_sizes) / sizeof(raw_sizes[0]) && raw_sizes[sensor][0] != 0;
	pthread_mutex_unlock(&lock);
	if (!offered) {
		return 0;
	}
	size[0] = raw_sizes[sensor][0];
	size[1] = raw_sizes[sensor][1];
	/* (the kernel's order, GRBG unless its boot line says otherwise: xnu-overlay/bsd/dev/b2l_camera.c) */
	return raw_format((uint32_t)scion_boot_arg_number("b2l_camera_bayer", 1), sensor_turned(sensor));
}

/* the first graph is being built with it, or gives its pictures */
static void
raw_tried(bool begins)
{
	static bool good;
	int size[2];

	if (!good && hakios_camera_raw(1, size) != 0) {
		good = !begins;
		hakios_camera_try(HAKIOS_CAMERA_TRY_RAW, begins);
	}
}

/* ---- sixty frames a second (camera_sixty.h) ---- */

/*
 * The same answer for as long as cameracaptured lives, and the Camera app is told it by a notice's state. On trial as the lenses are: a film of sixty that
 * never gets to a picture, twice, and they are not offered any more by this kernel. cam_sixty=0 on the boot line: never.
 */
uint32_t
hakios_camera_sixty(void)
{
	static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
	static bool decided;
	static uint32_t is;
	static int notice;

	pthread_mutex_lock(&lock);
	if (!decided) {
		const bool off = scion_boot_arg_number("cam_sixty", 1) == 0, fell = hakios_camera_tries(HAKIOS_CAMERA_TRY_SIXTY) >= HAKIOS_CAMERA_TRIES;
		uint32_t can = 0;
		size_t n = sizeof(can);

		decided = true;
		if (sysctlbyname("kern.b2l_camera_fast", &can, &n, NULL, 0) != 0 || n != sizeof(can)) {
			can = 0;
		}
		is = off || fell ? 0 : can;
		if (notify_register_check(SIXTY_NOTICE, &notice) == NOTIFY_STATUS_OK) {
			(void)notify_set_state(notice, is);
		}
		say("sixty frames a second: %s%s", is != 0 ? "offered" : off ? "not offered (cam_sixty=0)" : fell ?
		    "not offered: cameracaptured ended both times it was tried" : "not offered: the kernel has none", (is >> 3 & 1) != 0 ? ", by the ultra-wide too" : "");
	}
	const uint32_t answer = is;
	pthread_mutex_unlock(&lock);
	return answer;
}

/* ---- films in HDR (camera_films.h) ---- */

/*
 * The same kind of answer: every camera there is, or none. On trial, and by measure: a graph in HDR that never gets to a picture, twice, or pictures that
 * take too long, and this kernel does not offer it any more; nor after two graphs of any kind that failed when nothing had worked yet (camera_graphs.h).
 * Not without the video block's encoder of ten bits: iOS's own would have to do it, and that is the processor again. cam_hdr_film: 0 never; 1, as here,
 * for who chooses "HDR Video" in Settings; 2 for who has not chosen anything too.
 */
static struct {
	pthread_mutex_t lock;
	bool            decided;
	uint32_t        is;             /* the sensors, a bit each */
} films = { PTHREAD_MUTEX_INITIALIZER, false, 0 };

/* the Camera app hears of it, one that is open too (films.lock is held) */
static void
films_tell(uint32_t state)
{
	static int notice = -1;

	if (notice < 0 && notify_register_check(FILMS_NOTICE, &notice) != NOTIFY_STATUS_OK) {
		notice = -1;
		return;
	}
	(void)notify_set_state(notice, state);
	(void)notify_post(FILMS_NOTICE);
}

uint32_t
hakios_camera_hdr(void)
{
	pthread_mutex_lock(&films.lock);
	if (!films.decided) {
		const long wanted = scion_boot_arg_number("cam_hdr_film", 1);
		const bool block = scion_boot_arg_number("b2l_mfc_enc", 1) != 0 && scion_boot_arg_number("b2l_mfc_enc_hevc", 1) != 0 &&
		    scion_boot_arg_number("b2l_mfc_enc_ten", 1) != 0 && scion_boot_arg_number("b2l_mfc_10bit", 1) != 0, fell = hakios_camera_tries(HAKIOS_CAMERA_TRY_HDR) >= HAKIOS_CAMERA_TRIES;

		films.decided = true;
		films.is = wanted > 0 && block && hakios_camera_hdr_way && !fell ? 0x1e : 0;
		films_tell(films.is | (films.is != 0 && wanted == 2 ? FILMS_UNASKED : 0));
		say("films in HDR: %s", films.is != 0 ? "offered, 1920x1080 at 30" : wanted <= 0 ? "not offered (cam_hdr_film=0)" : !block ?
		    "not offered: the video block is not to encode ten bits" : !hakios_camera_hdr_way ? "not offered: iOS makes its graphs in another way" :
		    "not offered: this kernel has tried it: no camera with it, or too slow");
	}
	const uint32_t answer = films.is;
	pthread_mutex_unlock(&films.lock);
	return answer;
}

static void *
films_go(void *none)
{
	(void)none;
	usleep(300000);         /* (the line above gets out, and the stream that is given back) */
	_exit(0);
}

/*
 * The offer is taken back. What iOS was told at cameracaptured's start -- a format more for each camera -- is with every program by now: launchd starts
 * cameracaptured again, and that one does not offer it. Once: only if the mark that says so can be read back.
 */
static void
films_back(const char *why)
{
	pthread_t going;

	hakios_camera_refused(HAKIOS_CAMERA_TRY_HDR);
	pthread_mutex_lock(&films.lock);
	films.is = 0;
	films_tell(0);
	pthread_mutex_unlock(&films.lock);
	const bool again = hakios_camera_tries(HAKIOS_CAMERA_TRY_HDR) >= HAKIOS_CAMERA_TRIES;

	say("films in HDR: TAKEN BACK for this kernel: %s; cameracaptured %s", why, again ? "starts again without them" : "goes on: no mark can be written");
	if (again && pthread_create(&going, NULL, films_go, NULL) == 0) {
		(void)pthread_detach(going);
	}
}

/* ---- graphs that come to nothing (camera_graphs.h) ---- */

static uint64_t camera_now_ms(void);

static void
graph_end(struct stream *s)
{
	const bool offered = hakios_camera_hdr() != 0;

	pthread_mutex_lock(&graphs_lock);
	const struct graph was = s->graph;
	const int end = graph_ends(&s->graph, &graphs, offered, camera_now_ms());
	const unsigned row = graphs.row;
	pthread_mutex_unlock(&graphs_lock);

	if (end == GRAPH_SAYS_NOTHING) {
		if (was.asked && was.hdr) {
			hakios_camera_try(HAKIOS_CAMERA_TRY_HDR, false);
		}
		return;
	}
	if (row < GRAPH_QUIET || row % 100 == 0) {
		say("a graph came to nothing (format %d%s): %s; %u without a picture one after the other", s->format_index, was.hdr ? ", HDR" : "",
		    was.started ? "it ran, and no picture could be given" : "it was given back before its outputs were switched on", row);
	}
	if (end == GRAPH_TAKE_BACK) {
		films_back(was.hdr ? "two graphs in HDR failed" : "two graphs failed and none has worked");
	}
}

/* so many numbers in a row; given away with it */
static CFArrayRef
raw_numbers(const float *v, unsigned n)
{
	CFMutableArrayRef a = CFArrayCreateMutable(NULL, n, &kCFTypeArrayCallBacks);

	for (unsigned i = 0; i < n; i++) {
		CFNumberRef number = number_f((double)v[i]);

		CFArrayAppendValue(a, number);
		CFRelease(number);
	}
	return a;
}

/* what the file is to say of the values: ImageIO's names for DNG's tags (raw_facts()) */
static CFDictionaryRef
raw_dictionary(const struct raw_facts *r)
{
	CFMutableDictionaryRef d = (CFMutableDictionaryRef)new_dict();
	const float size[2] = { (float)r->width, (float)r->height }, nothing[2] = { 0, 0 }, area[4] = { 0, 0, (float)r->height, (float)r->width };

	put(d, "UniqueCameraModel", CFStringCreateWithCString(NULL, r->name, kCFStringEncodingUTF8));
	put(d, "WhiteLevel", number_i(RAW_WHITE));
	put(d, "BlackLevel", number_i(r->black));
	put(d, "AsShotNeutral", raw_numbers(r->neutral, 3));
	put(d, "CalibrationIlluminant1", number_i(17));         /* (EXIF's: a filament lamp, standard A) */
	put(d, "CalibrationIlluminant2", number_i(21));         /* (D65) */
	put(d, "ColorMatrix1", raw_numbers(r->from_xyz[0], 9));
	put(d, "ColorMatrix2", raw_numbers(r->from_xyz[1], 9));
	put(d, "BaselineExposure", number_f((double)r->exposure));
	put(d, "ActiveArea", raw_numbers(area, 4));
	put(d, "DefaultCropOrigin", raw_numbers(nothing, 2));
	put(d, "DefaultCropSize", raw_numbers(size, 2));
	put(d, "FixVignetteRadial", raw_numbers(r->vignette, 7));
	return d;
}

struct raw_job {
	const struct hakios_camera_frame *f;
	uint8_t         *to;
	size_t          stride;
	bool            turned;
};

static void
raw_piece(void *context, size_t i)
{
	const struct raw_job *j = context;

	raw_rows(j->f, (const uint8_t *)j->f + sizeof(*j->f), j->to, j->stride, j->turned, (uint32_t)(j->f->height * i / 8), (uint32_t)(j->f->height * (i + 1) / 8));
}

/* the frame's own values with the photograph `m': CMCapture takes them from the picture's attachment of that name */
static void
picture_raw(const struct made *m, const struct isp *isp, const struct hakios_camera_frame *f, uint32_t promised)
{
	const uint64_t from = camera_now_us();
	const bool turned = sensor_turned(f->sensor);
	int size[2] = { 0, 0 };
	const uint32_t name = hakios_camera_raw(promised, size);
	struct raw_facts facts;
	CVPixelBufferRef pb = NULL;

	/* (another lens's stands in for this one's: not what the matrices are for) */
	if (name == 0 || f->sensor != promised || !raw_fits(f) || raw_format(f->bayer, turned) != name || !raw_facts(&facts, f, isp)) {
		say("no RAW with this photograph: camera %u's %ux%u, where camera %u's %dx%d was promised", f->sensor, f->width, f->height, promised, size[0], size[1]);
		return;
	}
	CFMutableDictionaryRef how = (CFMutableDictionaryRef)new_dict();

	put(how, "IOSurfaceProperties", new_dict());
	if (CVPixelBufferCreate(NULL, f->width, f->height, name, how, &pb) != kCVReturnSuccess) {
		pb = NULL;
	}
	CFRelease(how);
	if (pb == NULL) {
		say("no RAW with this photograph: no buffer for it");
		return;
	}
	CVPixelBufferLockBaseAddress(pb, 0);
	struct raw_job job = { f, CVPixelBufferGetBaseAddress(pb), CVPixelBufferGetBytesPerRow(pb), turned };
	const bool fits = job.to != NULL && job.stride >= (size_t)f->width * 2;

	if (fits) {
		in_time(8, &job, raw_piece);
	}
	CVPixelBufferUnlockBaseAddress(pb, 0);
	if (fits) {
		CFDictionaryRef d = raw_dictionary(&facts);

		CVBufferSetAttachment(pb, CFSTR("HakiosDNG"), d, kCVAttachmentMode_ShouldNotPropagate);
		CVBufferSetAttachment(m->pb, CFSTR("SushiRaw"), pb, kCVAttachmentMode_ShouldPropagate);
		CFRelease(d);
	}
	say("a RAW %s the photograph: %ux%u, %.1f MB, black at %d of %d, %+.1f stops, in %.0f ms", fits ? "with" : "could not go with", f->width, f->height,
	    (double)job.stride * f->height / 1e6, facts.black, RAW_WHITE, (double)facts.exposure, (double)(camera_now_us() - from) / 1000);
	CVPixelBufferRelease(pb);
}

/*
 * The photograph on its way through the graph (camera27.c, gnr_render()): on the iPhone whose lists these are the node that lays the frames
 * over one another writes the file's facts to the RAW beside it, and that node is not in our graph. The session looks for them there.
 */
void
hakios_camera_raw_says(CMSampleBufferRef photograph)
{
	CFTypeRef beside = photograph != NULL ? CMGetAttachment(photograph, CFSTR("AttachedMedia"), NULL) : NULL;
	CMSampleBufferRef raw = beside != NULL && CFGetTypeID(beside) == CFDictionaryGetTypeID() ?
	    (CMSampleBufferRef)CFDictionaryGetValue(beside, CFSTR("SushiRaw")) : NULL;
	CVPixelBufferRef pb = raw != NULL && CFGetTypeID(raw) == CMSampleBufferGetTypeID() ? CMSampleBufferGetImageBuffer(raw) : NULL;
	CFTypeRef d = pb != NULL ? CVBufferCopyAttachment(pb, CFSTR("HakiosDNG"), NULL) : NULL;

	if (d != NULL) {
		CMSetAttachment(raw, CFSTR("RawDNGDictionary"), d, kCMAttachmentMode_ShouldPropagate);
		CFRelease(d);
	}
}

/* the width of the photographs the graph has room for (0: none) */
static uint32_t
still_wide(struct stream *s)
{
	struct output *out = &s->out[output_index(CFSTR("StillImage"))];
	int64_t width = 0;

	pthread_mutex_lock(&s->lock);
	CFTypeRef pool = out->config != NULL && out->handler != NULL ? CFDictionaryGetValue(out->config, CFSTR("BufferPool")) : NULL;

	if (pool != NULL && CFGetTypeID(pool) == CVPixelBufferPoolGetTypeID()) {
		CFDictionaryRef of = CVPixelBufferPoolGetPixelBufferAttributes((CVPixelBufferPoolRef)pool);
		CFTypeRef w = of != NULL ? CFDictionaryGetValue(of, kCVPixelBufferWidthKey) : NULL;

		if (w != NULL && CFGetTypeID(w) == CFNumberGetTypeID()) {
			CFNumberGetValue(w, kCFNumberSInt64Type, &width);
		}
	}
	pthread_mutex_unlock(&s->lock);
	return width > 0 && width < 65536 ? (uint32_t)width : 0;
}

/*
 * Is the photograph that is wanted to be made of every pixel? `failed': the sensors that did not give them. cam_whole=0: never (as
 * before round 153); 2: also when there is hardly any light.
 */
static bool
whole_now(struct stream *s, const struct hakios_camera_frame *f, uint32_t failed)
{
	const long asked = scion_boot_arg_number("cam_whole", 1);

	return asked != 0 && f->whole == 1 && !s->recording && (failed >> (f->sensor & 31) & 1) == 0 &&
	    (asked == 2 || f->gain <= WHOLE_GAIN * f->gain_unity) && still_wide(s) > f->width + f->width / 4;
}

/*
 * The scene's light as the cameras' tuning measures it (Qualcomm's lux index, higher is darker): about
 * 46 a doubling of exposure times gain, 197 at a 33 ms exposure and 1x -- the black level's ranges in
 * the tuning of the wide camera pair lux indexes with gains, 195-200 with 1-1.1x and 380-385 with
 * 15.9-16x, at the longest exposure a frame at 30 a second allows.
 */
static float
lux_index(const struct isp *isp, const struct hakios_camera_frame *f)
{
	double exposure = f->exposure_lines * (double)f->line_ns / 1e9 * f->gain / f->gain_unity * isp->digital;

	exposure = f->aperture == 24 ? exposure / 2.56 : exposure;      /* (the same scene at f/2.4 takes that much more) */
	return (float)(197 + 46 * log2(exposure > 1e-6 ? exposure / 0.0333 : 1e-6 / 0.0333));
}

/*
 * The light's colour temperature: where the white balance is on the line of the tuning's reference
 * lights; without them, guessed from how much more the blue is raised than the red, by what is typical of a phone's sensor --
 * blue's gain over red's about 0.8 in daylight (6500 K), 1.3 under a fluorescent tube (4000 K), 2 under
 * a filament lamp (2850 K) -- between those on the logarithm of the ratio, and no further.
 */
static float
colour_temperature(const struct isp *isp)
{
	static const float ratio[3] = { 0.8f, 1.3f, 2.0f }, kelvin[3] = { 6500, 4000, 2850 };
	float r = isp->wb[0] > 0 ? isp->wb[2] / isp->wb[0] : 1, cct = isp_cct(isp);

	if (cct > 0) {
		return cct;     /* (by the tuning's reference lights) */
	}

	if (r <= ratio[0]) {
		return kelvin[0];
	}
	for (int i = 1; i < 3; i++) {
		if (r <= ratio[i]) {
			float t = logf(r / ratio[i - 1]) / logf(ratio[i] / ratio[i - 1]);

			return kelvin[i - 1] + t * (kelvin[i] - kelvin[i - 1]);
		}
	}
	return kelvin[2];
}

/*
 * the sensor's colour tuning, when the image has one (fw/camera-<sensor>.isp, tools/camtuning.py): /redwood/fw on iOS 16.5,
 * HAKIOS_CAMERA_FW where the build says (iOS 27: tools/ios27/camera/build.sh)
 */
#ifndef HAKIOS_CAMERA_FW
#define HAKIOS_CAMERA_FW "/redwood/fw"
#endif
/*
 * A lens's shade by its maker's measurement (camera_shade.h), read once in cameracaptured's life. NULL: there is none that can be believed.
 */
static const struct isp_shade *
load_shade(const struct isp *isp, uint32_t sensor)
{
	/* the kernel's tables of each sensor (bsd/dev/camera/b2l_cam_model.h, b2l_cam_shades) */
	static const struct { uint8_t first, tables; } files[5] = { { 0, 0 }, { 0, 2 }, { 4, 1 }, { 3, 1 }, { 2, 1 } };
	static struct isp_shade shades[5];
	static bool looked[5];
	static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
	const long way = scion_boot_arg_number("cam_shade", SHADE_EVEN);

	if (sensor >= 5 || way < SHADE_EVEN || way > SHADE_TURNED) {
		return NULL;
	}
	pthread_mutex_lock(&lock);
	struct isp_shade *o = &shades[sensor];

	for (unsigned i = 0; !looked[sensor] && i < files[sensor].tables; i++) {
		static uint8_t file[SHADE_BYTES + 1];
		const char *why = "it cannot be read";
		char path[] = "/usr/local/lib/.b2l-lens-0";
		float uneven = 0;
		int fd;

		path[sizeof(path) - 2] = (char)('0' + files[sensor].first + i);
		fd = open(path, O_RDONLY | O_NOFOLLOW);
		if (fd >= 0) {
			const ssize_t n = read(fd, file, sizeof(file));

			close(fd);
			why = n > 0 ? shade_read(file, (size_t)n, isp->corner, (enum shade_way)way, o->table[o->tables].gain, &uneven) : why;
		}
		if (why == NULL) {
			shade_corner(o->table[o->tables].gain[1], o->table[o->tables].corner);
			say("camera %u: its lens's shade by its maker, table %u: %.2f times the light in the middle for the corner (the estimate has %.2f); at most %.0f%% uneven",
			    sensor, i, (double)(1 + o->table[o->tables].corner[0] + o->table[o->tables].corner[1]), (double)(1 + isp->corner[0] + isp->corner[1]),
			    (double)uneven * 100);
			o->tables++;
		} else {
			say("camera %u: its lens's shade by its maker, table %u, is not used: %s", sensor, i, fd < 0 ? strerror(errno) : why);
		}
	}
	/* (the one of the larger aperture has more of it, whichever was written first; two that are one have the same) */
	if (!looked[sensor] && o->tables == 2 && o->table[1].corner[0] + o->table[1].corner[1] > o->table[0].corner[0] + o->table[0].corner[1]) {
		struct isp_shade other = *o;

		memcpy(&o->table[0], &other.table[1], sizeof(o->table[0]));
		memcpy(&o->table[1], &other.table[0], sizeof(o->table[1]));
	}
	looked[sensor] = true;
	pthread_mutex_unlock(&lock);
	return o->tables != 0 ? o : NULL;
}

static void
load_tuning(struct isp *isp, uint32_t sensor)
{
	static const char *const names[] = { "ov02b10", "s5khm2sd", "ov16a1q", "s5k4h7", "s5k3m3" };
	/*
	 * The same numbers on the Galaxy S9 / S9+ (hakios.exynos_camera.c: 1 the rear S5K2L3, 2 the front S5K3H1, 4 Star2's
	 * telephoto S5K3M3): their tunings are made from Samsung's own setfiles and RTA (tools/camtuning-exynos.py), tried when
	 * the POCO's name has none.
	 */
	static const char *const s9_names[] = { NULL, "s5k2l3", "s5k3h1", NULL, "s5k3m3" };
	char path[96];

	isp->shade = NULL;
	if (sensor >= sizeof(names) / sizeof(names[0])) {
		return;
	}
	snprintf(path, sizeof(path), HAKIOS_CAMERA_FW "/camera-%s.isp", names[sensor]);
	if (access(path, R_OK) != 0 && s9_names[sensor] != NULL) {
		char s9[96];

		snprintf(s9, sizeof(s9), HAKIOS_CAMERA_FW "/camera-%s.isp", s9_names[sensor]);
		if (access(s9, R_OK) == 0) {
			memcpy(path, s9, sizeof(path));
		}
	}
	if (isp_load_tuning(isp, path)) {
		say("the %s's colour tuning from %s: %u colour matrices' lights, %u lens shadings'", names[sensor], path,
		    isp->tuning->ccm.lights, isp->tuning->lsc.lights);
	} else {
		if (isp_own_tuning(isp, sensor)) {
			say("sensor %u: its own colours, as Samsung publishes them; of its module's white red is %.3f of green, blue %.3f (0: not known)", sensor,
			    (double)isp->module[0], (double)isp->module[1]);
		} else {
			say("no colour tuning for sensor %u: what is typical of a phone's instead", sensor);
		}
		isp->shade = load_shade(isp, sensor);
		isp->lsc.on = false;    /* (isp_general() at the next frame) */
	}
}

/*
 * cam_idle_stop=MS (or the file /private/var/hakios/camera/idle-stop holding MS): the frame worker stops by itself once the
 * capture graph has not run this stream for MS milliseconds. 0, the default, keeps today's worker, which reads and measures
 * every frame from the moment the graph reserves the stream (RequestStreams) until a Stop that, where the graph never
 * started the stream, never comes: the Camera app left with no viewfinder had cameracaptured at 124-151 % of a core for
 * as long as the phone stayed up (GM soak, 28 Nov: read() copying each 6 MB frame out of the write-combined ring, then
 * the exposure, white balance and focus statistics). A later start or reservation makes a new worker (stream_begin()),
 * which settles the exposure again over its first frames. Written 9 December 2026; NOT RUN ON A PHONE.
 */
#define CAMERA_IDLE_STOP_FILE   "/private/var/hakios/camera/idle-stop"

static long
camera_idle_stop_ms(void)
{
	char file[16] = "";
	int fd = open(CAMERA_IDLE_STOP_FILE, O_RDONLY);

	if (fd >= 0) {
		ssize_t got = read(fd, file, sizeof(file) - 1);

		close(fd);
		if (got > 0) {
			file[got] = 0;
			return strtol(file, NULL, 0) > 0 ? strtol(file, NULL, 0) : 0;
		}
	}
	return scion_boot_arg_number("cam_idle_stop", 0) > 0 ? (long)scion_boot_arg_number("cam_idle_stop", 0) : 0;
}

/* mach_absolute_time()'s steps, which the kernel's frames are dated in */
static double
camera_tick_ns(void)
{
	static mach_timebase_info_data_t tb;

	if (tb.denom == 0) {
		mach_timebase_info(&tb);
	}
	return (double)tb.numer / tb.denom;
}

static uint64_t
camera_now_us(void)
{
	static mach_timebase_info_data_t tb;

	if (tb.denom == 0) {
		mach_timebase_info(&tb);
	}
	return mach_absolute_time() * tb.numer / tb.denom / 1000u;
}

/* the calling thread's CPU time, user and system (a read()'s copy is system time), microseconds */
static uint64_t
camera_thread_cpu_us(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
	return (uint64_t)ts.tv_sec * 1000000u + (uint64_t)ts.tv_nsec / 1000u;
}

static uint64_t
camera_now_ms(void)
{
	return camera_now_us() / 1000u;
}

/*
 * cam_pace (10 December 2026; on by default only with cam_metal=1; cam_pace=0 off, cam_pace=1 on with or without it): the
 * pictures given to the graph's moving-picture outputs (the scalers; never the photograph) are thinned out as the phone
 * heats: every frame under 72 C (kern.hakios.temp.max_mc, the hottest zone), every second one (15 a second) from 72 C, every
 * third (10) from 80 C; back a step 4 C under. Every frame is still read and measured (the exposure, white balance and
 * focus go on at 30 a second); only the picture's render (the ISP on eight threads) and what the graph does with it are
 * left out of the frames skipped.
 * Why (phone 1, 10 Dec, image CM, cam_metal=1): with the preview pipeline running, cameracaptured rose to 203-247 % of a
 * core and backboardd to 79-88 %; the GPU was 92-94 % busy on ~2100 chains a second, nearly all backboardd's (drm[57]: 20838
 * in 10 s), 40 ms queued on average; the big cores reached 81-84 C in 15 s. After the Home button SpringBoard stayed at 0 %
 * (12 % after the same press in C1) and the graph never stopped the stream (C0 and C1: "stream: stop" within a second of
 * Home), so the worker went on at 30 a second until the heat rule ended the run. Half or a third of the pictures is half or
 * a third of that GPU and ISP work. NOT RUN ON A PHONE.
 */
struct pace {
	int every;              /* a picture each this many frames: 1, 2 or 3 */
	uint64_t checked_ms;    /* the hottest zone last read */
	uint64_t skipped;       /* frames whose pictures were left out, since the last "frame N" line */
};

static bool
camera_pace_on(void)
{
	long v = scion_boot_arg_number("cam_pace", -1);

	return v >= 0 ? v != 0 : scion_boot_arg_is("cam_metal", "1");
}

/* the hottest zone, millidegrees (kern.hakios.temp.max_mc; -273000 or a failed read: not known) */
static int32_t
camera_hottest_mc(void)
{
	int v = -273000;
	size_t n = sizeof(v);

	return sysctlbyname("kern.hakios.temp.max_mc", &v, &n, NULL, 0) == 0 && n == sizeof(v) ? (int32_t)v : -273000;
}

/* the step for the hottest zone MC from the step EVERY (up at 72 and 80 C, down 4 C under each) */
static int
camera_pace_every(int every, int32_t mc)
{
	if (mc <= -273000) {
		return every;   /* (not known: as it was) */
	}
	if (mc >= 80000) {
		return 3;
	}
	if (mc >= 72000) {
		return every == 3 && mc >= 76000 ? 3 : 2;
	}
	return every >= 2 && mc >= 68000 ? 2 : 1;
}

/*
 * A worker is at its end, also when nobody stopped it (the kernel's camera has had a fault, no memory for a frame): its stream
 * says so, or the graph's next start would find it running, make no worker, and be told that all is well with no frame
 * ever given (stream_begin(), which joins this one first).
 */
static void
worker_ends(struct stream *s)
{
	pthread_mutex_lock(&s->lock);
	s->running = false;
	pthread_mutex_unlock(&s->lock);
}

/* a window of the picture's, in the frame it is made of */
static void
window_turned(const float w[4], bool turned, float out[4])
{
	for (int i = 0; i < 4; i++) {
		out[i] = turned ? 1 - w[i ^ 2] : w[i];
	}
}

/*
 * A frame with less light for the photograph that was asked for (isp_dark(), round 152). Asked for as frame N is here; as N + 1 is,
 * the exposure that was is asked for again, or a second dark one would come; the dark one is N + 2, and the photograph is made with
 * N + 3: a tenth of a second later, of the frames up to then. Meanwhile neither the exposure nor the lens is touched. The dark
 * frame is shown to nobody.
 */
struct bracket {
	enum { BRACKET_NONE, BRACKET_ASKED, BRACKET_WAITS, BRACKET_DONE } step;
	unsigned waited;
	struct hakios_camera_command dark, before;
};

/*
 * The frame is the dark one: kept, and `buffer' another one for the next (NULL: no memory, and the loop begins anew). When none
 * came between -- this thread was busy, and the kernel gives the newest -- the exposure that was is still to be asked for.
 */
static bool
bracket_took(struct bracket *b, struct past *p, int device, uint8_t **buffer, size_t bytes)
{
	const struct hakios_camera_frame *f = (const void *)*buffer;

	if (b->step == BRACKET_NONE || f->exposure_lines != b->dark.a || f->gain != b->dark.b) {
		return false;
	}
	free(p->dark);
	p->dark = *buffer;
	*buffer = malloc(bytes);
	if (b->step == BRACKET_ASKED) {
		(void)write(device, &b->before, sizeof(b->before));
	}
	b->step = BRACKET_DONE;
	return true;
}

/* with each other frame; true: the photograph waits */
static bool
bracket_goes(struct bracket *b, struct past *p, int device, const struct isp *isp, const struct hakios_camera_frame *f,
    const struct isp_stats *st, bool wanted)
{
	switch (b->step) {
	case BRACKET_NONE:
		if (!wanted || scion_boot_arg_number("cam_hdr", 1) == 0 || !isp_dark(isp, f, st, &b->dark)) {
			return false;
		}
		/* (what is on its way to the sensor, if there is something) */
		b->before = (struct hakios_camera_command){ .command = HAKIOS_CAMERA_EXPOSURE, .a = isp->asked ? isp->asked_lines : f->exposure_lines,
			.b = isp->asked ? isp->asked_gain : f->gain, .c = isp->asked ? isp->asked_frame_lines : 0 };
		if (b->before.a == b->dark.a && b->before.b == b->dark.b) {
			return false;
		}
		(void)write(device, &b->dark, sizeof(b->dark));
		b->step = BRACKET_ASKED;
		b->waited = 0;
		return true;
	case BRACKET_ASKED:
		(void)write(device, &b->before, sizeof(b->before));
		b->step = BRACKET_WAITS;
		return true;
	case BRACKET_WAITS:
		if (++b->waited < 5) {
			return true;
		}
		say("no darker frame came: the photograph is made without");
		b->step = BRACKET_DONE;
		return false;
	case BRACKET_DONE:
		if (!wanted) {
			free(p->dark);
			p->dark = NULL;
			b->step = BRACKET_NONE;
		}
		return false;
	}
	return false;
}

/*
 * What is done with a frame that has been read and measured: its pictures, for whoever wants some. On a thread of its own
 * (camera_stage.h); worker() fills this in, and touches neither it nor the frame until it is done.
 */
struct pictures {
	struct stream   *s;
	struct isp      isp;            /* as this frame found it */
	const struct hakios_camera_frame *f;
	CFDictionaryRef metadata;       /* (let go of here) */
	bool            picture;        /* the moving pictures too (cam_pace) */
	bool            still;          /* a photograph may be made with it */
	bool            photographs;    /* told: there is somebody who may ask for one */
	long            idle_stop_ms;   /* 0: never (today's worker) */
	uint64_t        idle_since;     /* when the graph was last seen not running this stream; 0: it is */
	uint64_t        given_before;
	uint64_t        us;             /* told: how long it took */
};

static void
pictures_of(void *context)
{
	struct pictures *w = context;
	struct stream *s = w->s;
	const uint64_t from = camera_now_us();

	w->photographs = false;
	s->hdr_drawn = false;
	pthread_mutex_lock(&s->lock);
	for (int i = 0; s->graph_running && i < OUTPUTS; i++) {
		struct output *out = &s->out[i];

		/*
		 * The scalers' outputs are the moving picture and are given every frame. The still image
		 * output is the whole sensor (4032x3024) and is the photograph: a frame goes to it only
		 * when the graph has asked for one, which is not something to make thirty times a second.
		 */
		bool still = strcmp(out->name, "StillImage") == 0;

		w->photographs = w->photographs || (still && out->config != NULL && out->handler != NULL);
		if (out->handler == NULL || out->config == NULL || !(out->enabled || i == 0)) {
			continue;
		}
		if (still && (!w->still || s->stills_wanted == 0)) {
			continue;
		}
		if (!still && !w->picture) {
			continue;       /* (cam_pace: thinned out while hot; the photograph never is) */
		}
		/* (a photograph is given only when it went: one asked for and dropped -- no buffer free -- is asked for still) */
		if (!deliver(s, out, &w->isp, w->f, (const uint8_t *)w->f + sizeof(*w->f), w->metadata)) {
			still = false;
		}
		if (still) {
			if (s->stills_raw & 1) {
				say("no RAW with this photograph: it is of the viewfinder's frames");
			}
			s->stills_wanted--;
			s->stills_raw >>= 1;
			say("the photograph is given (%llu so far)", (unsigned long long)++s->stills_given);
		}
	}
	/*
	 * cam_idle_stop: decided under the lock stream_begin() sets graph_running under, so a start of the graph either comes
	 * first (and the worker goes on) or finds `running' false and makes a new worker.
	 */
	if (w->idle_stop_ms > 0 && s->graph_running) {
		w->idle_since = 0;
	} else if (w->idle_stop_ms > 0 && w->idle_since == 0) {
		w->idle_since = camera_now_ms();
	} else if (w->idle_stop_ms > 0 && camera_now_ms() - w->idle_since >= (uint64_t)w->idle_stop_ms) {
		say("the frames stop: the graph has not run the %s's stream for %ld ms (cam_idle_stop)", s->camera->name,
		    w->idle_stop_ms);
		s->running = false;
	}
	pthread_mutex_unlock(&s->lock);
	if (w->metadata != NULL) {
		CFRelease(w->metadata);
		w->metadata = NULL;
	}
	if (s->out[0].delivered - w->given_before == LENS_GOOD) {
		raw_tried(false);
		hakios_camera_try(HAKIOS_CAMERA_TRY_SIXTY, false);
		hakios_camera_lens_try(s->camera->sensor, false);
	}
	w->us = camera_now_us() - from;

	uint32_t mean = 0;
	const int passed = s->hdr_drawn ? gate_passed(&s->hdr_gate, w->us, &mean) : 0;

	if (passed != 0) {
		say("a film in HDR: its pictures take %.1f ms a frame: %s", (double)mean / 1000, passed == 1 ? "the processor keeps up" :
		    "TOO LONG; it is not offered any more by this kernel (from the next start on)");
		if (passed == 2) {
			hakios_camera_refused(HAKIOS_CAMERA_TRY_HDR);
		}
	}
}

/*
 * The light, from one lens to the next (S10 port, round 153): each lens is a stream with a worker and a white balance of its own, and
 * a change of lens is another part of the same scene. The front camera looks the other way: only its own. The telephoto has a sixth of
 * the scene before it, and nobody takes its word: it is kept for itself, and only when no wider lens has just said better.
 */
#define LIGHT_KEEPS_US  30000000ull     /* so long is what a lens saw worth something */
#define LIGHT_FRONT     2u              /* (camera_sensors.h) */
#define LIGHT_SETTLES   10              /* frames of a lens before what it says is anybody else's */
/*
 * What is handed on is not the last word of the last lens, but what they have all said (round 158): each frame moves it by so much. The
 * ultra-wide went from 9300 K to 6200 in a few seconds, of a street that the wide camera had at 8400, and the telephoto after it took that.
 */
#define LIGHT_MOVES     (1 / 240.0f)
static struct {
	pthread_mutex_t lock;
	uint32_t        sensor;
	float           cct;
	uint64_t        at;
} light_seen = { PTHREAD_MUTEX_INITIALIZER, 0, 0, 0 };

static void
light_from(struct isp *isp, uint32_t sensor, bool changed)      /* changed: the same stream, another lens (the zoom) */
{
	uint32_t whose;
	float cct;
	uint64_t age;

	if (!changed && (isp->white || isp->guessed)) {
		return;
	}
	pthread_mutex_lock(&light_seen.lock);
	whose = light_seen.sensor;
	cct = light_seen.cct;
	age = camera_now_us() - light_seen.at;
	pthread_mutex_unlock(&light_seen.lock);
	if (cct <= 0 || age > LIGHT_KEEPS_US || (whose != sensor && (whose == LIGHT_FRONT || sensor == LIGHT_FRONT ||
	    whose == HAKIOS_CAMERA_SENSOR_TELE))) {
		return;
	}
	/* (the less of the scene the lens has before it, the less it has to say against it) */
	isp_light(isp, cct, sensor == whose ? 40 : sensor == HAKIOS_CAMERA_SENSOR_TELE ? 15 : 30);
	say("the light another lens has just seen: about %.0f K, camera %u after camera %u", (double)cct, sensor, whose);
}

/* what is known of the light after one more frame: in reciprocals, by which the eye goes. After half a minute, or from the other side of the phone, as if nothing had been */
static float
light_moved(float had, uint32_t whose, uint64_t age, float says, uint32_t sensor)
{
	if (had <= 0 || age > LIGHT_KEEPS_US || (whose == LIGHT_FRONT) != (sensor == LIGHT_FRONT) ||
	    (whose == HAKIOS_CAMERA_SENSOR_TELE && sensor != whose)) {
		return says;
	}
	return 1 / (1 / had + (1 / says - 1 / had) * LIGHT_MOVES);
}

static void
light_for(const struct isp *isp, uint32_t sensor, const struct isp_stats *st, unsigned frames)
{
	if (!isp->white || frames < LIGHT_SETTLES || st->mean[1] < 16) {
		return;
	}
	const float cct = isp_cct(isp);

	pthread_mutex_lock(&light_seen.lock);
	if (sensor != HAKIOS_CAMERA_SENSOR_TELE || light_seen.sensor == sensor || light_seen.cct <= 0 ||
	    camera_now_us() - light_seen.at > LIGHT_KEEPS_US) {
		light_seen.cct = light_moved(light_seen.cct, light_seen.sensor, camera_now_us() - light_seen.at, cct, sensor);
		light_seen.sensor = sensor;
		light_seen.at = camera_now_us();
	}
	pthread_mutex_unlock(&light_seen.lock);
}

static void *
worker(void *context)
{
	CMBaseObjectRef o = context;
	struct stream *s = stream_of(o);
	struct hakios_camera_frame head;
	struct isp isp;
	struct isp_stats st;
	uint8_t *buffer = NULL;
	size_t bytes = 0;
	uint32_t tuned_for = ~0u, want = s->camera->sensor, tele = 0, lenses = 0;
	unsigned iris_frames = 0;
	unsigned patience = 0;                          /* frames a photograph has waited for the focus */
	uint32_t whole_failed = 0;                      /* the sensors that were asked for every pixel, and it was not right */
	bool switched = false, on_tele = false, tele_failed = false, own_failed = false, turned;

	float lux = -1, cct = -1;
	unsigned light_frames = 0;
	struct af af = { 0 };
	struct bracket bracket = { 0 };
	struct sixty sixty = { 0 };
	struct steady steady = { 0 };                   /* the hand's shaking taken out of the moving pictures */
	struct night night = { 0 };                     /* whether iOS is told that a photograph of longer frames is to be had */
	int64_t af_command = -1;                        /* the CommandID of the focus being looked for, or found last */
	float window[4];
	int device = open(HAKIOS_CAMERA_DEVICE, O_RDWR), failures = 0;
	bool pacing = camera_pace_on(), moon_wanted = hakios_camera_night() != 0;
	struct pace pace = { .every = 1 };
	/* where a frame's time goes, microseconds summed since the last "frame N" line: read() (this thread's CPU time in it: the
	 * copy out of the kernel's ring, not the wait for the frame), the statistics (exposure, white balance, focus, metadata;
	 * CPU time), the pictures given (the ISP's render on eight threads at once: wall time) */
	uint64_t us_read = 0, us_stats = 0, us_pictures = 0, us_waited = 0, us_frames = 0, t_read = 0;
	struct pictures *w = calloc(1, sizeof(*w));
	struct stage stage;
	uint8_t *other = NULL;                          /* the buffer the pictures are being made from, when nobody keeps it */

	pthread_setname_np("hakios-camera");
	camera_thread_place(CAMERA_THREAD_PLACE);
	if (device < 0 || w == NULL) {
		say("no %s (%s): no frames", HAKIOS_CAMERA_DEVICE, strerror(errno));
		free(w);
		if (device >= 0) {
			close(device);
		}
		worker_ends(s);
		return NULL;
	}
	w->s = s;
	w->idle_stop_ms = camera_idle_stop_ms();
	w->given_before = s->out[0].delivered;
	stage_begin(&stage, pictures_of, w, scion_boot_arg_number("cam_stage", 1) != 0);
	isp_init(&isp);
	isp.beat_ns = 1000.0 * scion_boot_arg_number("cam_beat", 10000);        /* 8333 where the mains have 60 Hz; 0: not minded */
	s->ae_locked = s->af_locked = false;            /* (what a camera left was locked for is not in front of this one) */
	ask_sensor(device, want);
	while (s->running && failures < 5) {
		ssize_t n;

		tele = tele_now(lenses, tele_failed); /* refresh after a telephoto probe or stream failure */

		if (buffer == NULL) {
			stage_wait(&stage);
			past_drop(&s->past);    /* (another sensor's, or another size's) */
			free(other);
			other = NULL;
			bracket.step = BRACKET_NONE;
			n = read(device, &head, sizeof(head));
			if (n != (ssize_t)sizeof(head)) {
				failures += n < 0 && errno == EAGAIN ? 0 : 1;
				if (n < 0 && errno == EIO && on_tele) {
					say("the kernel has no frames of the telephoto: the wide lens's, zoomed");
					tele_failed = true;
					on_tele = false;
					failures = 0;
					switched = false;
					ask_sensor(device, want = wanted_sensor(s->camera, lenses, own_failed));
					continue;
				}
				if (n < 0 && errno == EIO && want == s->camera->sensor && s->camera->fallback != 0) {
					say("the kernel has no frames of the %s's lens: the wide one's stand in", s->camera->name);
					own_failed = true;
					failures = 0;
					switched = false;
					want = s->camera->fallback;
					ask_sensor(device, want);
					continue;
				}
				if (n < 0 && errno == EIO) {
					say("the kernel's camera has had a fault: no frames");
					break;
				}
				continue;
			}
			lenses = head.lenses;
			tele = tele_now(lenses, tele_failed);
			on_tele = tele_for_zoom(s->camera, s->zoom, on_tele, tele);
			want = on_tele ? HAKIOS_CAMERA_SENSOR_TELE : wanted_sensor(s->camera, lenses, own_failed);
			if (head.sensor != want) {
				/* another camera's frames (the kernel's last sensor): changed, and the next ones are this one's */
				if (!switched) {
					switched = true;
					say("the kernel's frames are camera %u's: to %u, the %s%s", head.sensor, want, s->camera->name,
					    want != s->camera->sensor ? " (its own is gone in the kernel: the wide camera's, zoomed, stand in)" :
					    "");
					ask_sensor(device, want);
				}
				continue;
			}
			if (head.header_bytes < sizeof(head) || head.header_bytes > 4096 || head.height == 0 || head.width == 0 ||
			    head.stride < head.width || (uint64_t)head.stride * head.height > (64u << 20)) {
				failures++;
				continue;               /* (a header that no buffer is to be sized from) */
			}
			bytes = head.header_bytes + (size_t)head.stride * head.height;
			buffer = malloc(bytes);
			if (buffer == NULL) {
				say("no memory for a frame of %zu bytes", bytes);
				break;
			}
			say("frames of %ux%u from the kernel (the %s)", head.width, head.height, s->camera->name);
			continue;
		}
		t_read = camera_thread_cpu_us();
		n = read(device, buffer, bytes);

		const struct hakios_camera_frame *f = (const void *)buffer;
		const uint8_t *raw = buffer + sizeof(head);
		struct hakios_camera_command c;

		/*
		 * Every frame is checked against the one the buffer was made for, before its length: the kernel changes sensors
		 * when any stream asks (the other camera's frames are another size), and a frame taken as this one's then had
		 * isp_measure() read past the buffer's end (mediaserverd's SIGSEGV, 12 Nov); a smaller one came short and, five
		 * times over, ended the worker. Another sensor's, or another size: the buffer goes, and the next header says
		 * again what the frames are.
		 */
		if (n >= (ssize_t)sizeof(head) && (f->header_bytes != sizeof(head) || f->sensor != want ||
		    f->width != head.width || f->height != head.height || f->stride != head.stride)) {
			say("the frames changed (sensor %u, %ux%u, now %u, %ux%u): the buffer made again", head.sensor, head.width,
			    head.height, f->sensor, f->width, f->height);
			free(buffer);
			buffer = NULL;
			switched = false;
			continue;
		}
		if (n != (ssize_t)bytes) {
			if (n < 0 && errno == EIO && (on_tele || (want == s->camera->sensor && s->camera->fallback != 0))) {
				free(buffer);
				buffer = NULL;          /* (the header's read finds the same, and has the wide lens instead) */
				continue;
			}
			if (n < 0 && errno == EIO) {
				say("the kernel's camera has had a fault: no more frames");
				break;
			}
			failures += n < 0 && errno == EAGAIN ? 0 : 1;
			continue;
		}
		failures = 0;
		lenses = f->lenses;
		if (tele_for_zoom(s->camera, s->zoom, on_tele, tele) != on_tele) {
			/* zoomed across 2x: the other lens's frames from the next header on (see above) */
			say("zoom %.2fx: the back camera to the %s", s->zoom, on_tele ? "wide lens" : "telephoto");
			free(buffer);
			buffer = NULL;
			switched = false;
			af = (struct af){ .now = true };        /* (another lens: where it is, its first frame says) */
			continue;
		}

		/*
		 * (each frame the shape the buffer was sized for: a sensor or mode changed meanwhile -- another opener's
		 * HAKIOS_CAMERA_SENSOR -- would have the ISP read past the buffer's end. Back to the header, sized anew)
		 */
		if (f->header_bytes != head.header_bytes || f->sensor != head.sensor || f->width != head.width ||
		    f->height != head.height || f->stride != head.stride) {
			say("the kernel's frames changed shape (%ux%u, camera %u): sized again", f->width, f->height, f->sensor);
			free(buffer);
			buffer = NULL;
			continue;
		}

		uint64_t t_stats = camera_thread_cpu_us();

		us_read += t_stats - t_read;
		turned = sensor_turned(f->sensor);
		/* (iOS's windows are the picture's: turned as the picture is, they are the frame's) */
		isp.ae_locked = s->ae_locked;
		isp.bias = (float)s->ae_bias / 256;
		window_turned(s->ae_window, turned, isp.ae_window);
		if (f->sensor != tuned_for) {
			const bool zoomed = tuned_for != ~0u;

			tuned_for = f->sensor;
			isp.module[0] = (float)f->module_red / 4096;
			isp.module[1] = (float)f->module_blue / 4096;
			load_tuning(&isp, f->sensor);   /* (before the white balance: it is the sensor's) */
			isp.light = 0;
			light_frames = 0;
			if (zoomed) {
				light_from(&isp, f->sensor, true);
			}
		}
		/*
		 * (the iris moves, or the exposure that goes with it is not in the frames yet: too bright or too dark by 2.6 times, and
		 * nothing to measure or to show. A tenth of a second; never without an end)
		 */
		if (f->aperture == HAKIOS_CAMERA_APERTURE_MOVES && iris_frames++ < 12) {
			continue;
		}
		iris_frames = 0;
		if (bracket_took(&bracket, &s->past, device, &buffer, bytes)) {
			continue;
		}
		if (f->aperture != isp.aperture && f->aperture != HAKIOS_CAMERA_APERTURE_MOVES) {
			isp.aperture = f->aperture;
			isp.lsc.on = false;     /* (isp_general() makes it anew) */
			stage_wait(&stage);
			past_drop(&s->past);
		}
		isp_measure(&isp, f, raw, &st);
		/* (1300 lux, and four times that: a lit room has a few hundred) */
		isp.daylight = (105 - (lux < 0 ? lux_index(&isp, f) : lux)) / 92;
		light_from(&isp, f->sensor, false);
		isp_awb(&isp, &st);
		light_for(&isp, f->sensor, &st, ++light_frames);
		/*
		 * Slowly, a second or so: the colour temperature is guessed from the white balance, the tuning it
		 * picks changes what the white balance sees, and the colour matrix makes every swing of it plain.
		 */
		lux = lux < 0 ? lux_index(&isp, f) : lux * 0.9f + lux_index(&isp, f) * 0.1f;
		cct = cct < 0 ? colour_temperature(&isp) : cct * 0.97f + colour_temperature(&isp) * 0.03f;
		isp_tune(&isp, lux, cct);
		if (isp.tuning == NULL || isp.tuning->own) {
			isp_general(&isp, f->gain_unity ? (float)f->gain / f->gain_unity : 1);
		}
		isp.zoom = s->zoom;
		isp.lens_zoom = 0;
		if (on_tele) {
			/* the telephoto's frames are already twice the wide camera's zoom */
			isp.lens_zoom = TELE_LENS_ZOOM;
			isp.zoom = s->zoom / TELE_LENS_ZOOM < 1 ? 1 : s->zoom / TELE_LENS_ZOOM;
		} else if (want != s->camera->sensor) {
			/* (the stand-in's frames: the same part of the scene as the telephoto's would be) */
			isp.zoom = s->zoom * s->camera->fallback_zoom > MAX_ZOOM ? MAX_ZOOM : s->zoom * s->camera->fallback_zoom;
			isp.lens_zoom = 1 / s->camera->fallback_zoom;   /* (what iOS is told: the zoom it asked for) */
		}
		isp.turned = turned;
		const bool holds = bracket.step == BRACKET_ASKED || bracket.step == BRACKET_WAITS;

		if (!holds && isp_ae(&isp, f, &st, &c)) {
			(void)write(device, &c, sizeof(c));
		}
		/* (after the exposure, which is as long as this frame's rate lets it be; and never in the middle of a photograph's darker frame) */
		const uint32_t rate = holds ? 0 : sixty_ask(&sixty, s->max_fps, hakios_camera_sixty(), f);

		if (rate != 0) {
			const struct hakios_camera_command r = { .command = HAKIOS_CAMERA_RATE, .a = rate };

			if (rate == 60 && sixty.asked == 1) {
				hakios_camera_try(HAKIOS_CAMERA_TRY_SIXTY, true);
			}
			if (write(device, &r, sizeof(r)) != (ssize_t)sizeof(r) && sixty.asked == SIXTY_TRIES) {
				say("%u frames a second: the kernel does not (%s)", rate, strerror(errno));
			}
		}
		double a_second = 0;
		unsigned missed = 0;

		if (sixty_counts(&sixty, f, camera_tick_ns(), &a_second, &missed)) {
			hakios_camera_try(HAKIOS_CAMERA_TRY_SIXTY, false);
			say("sixty frames a second: the sensor gives %.1f; of %u so far %u came while the one before was still worked on, and are not in the film",
			    a_second, SIXTY_COUNTED + missed, missed);
		}
		if (!holds && isp_iris(&isp, f, &c)) {
			say("the iris to f/%.1f (%.1f ms at %.1fx until now)", c.a / 10.0, f->exposure_lines * (double)f->line_ns / 1e6,
			    f->gain_unity ? (double)f->gain / f->gain_unity : 1);
			(void)write(device, &c, sizeof(c));
		}
		isp_tone(&isp, &st, f->gain_unity ? (float)f->gain / f->gain_unity : 1, lux);
		if (s->af_now) {
			s->af_now = false;
			af_command = s->af_command;
			af_ask(&af);            /* (whatever it was doing: at once, from the next frame) */
		} else if (s->af_resume) {
			s->af_resume = false;
			af_command = s->af_command;
			af.asked = af.asked && af_searching(&af);
		}
		window_turned(s->af_window, turned, window);
		if (!holds) {
			af_frame(device, &af, f, raw, window, s->af_locked);
		}
		s->frames++;

		CFDictionaryRef metadata = frame_metadata(&isp, f, &st, s, &af, af_command);
		uint64_t t_pictures = camera_now_us();

		us_stats += camera_thread_cpu_us() - t_stats;

		/*
		 * Only once the graph has started the stream. Its PixelBufferHandler blocks hand the buffer
		 * to multiStreamCameraSourceNode_sendBufferToBufferServicingThread, which reaches into the
		 * source node's innards: called before the graph is started (or after it has been torn down)
		 * it walks a pointer that is not there yet and mediaserverd dies of SIGSEGV. The frames
		 * before that are read and thrown away, which is also what settles the exposure.
		 */
		if (metadata != NULL) {
			pthread_mutex_lock(&s->metadata_lock);
			if (s->metadata != NULL) {
				CFRelease(s->metadata);
			}
			s->metadata = CFRetain(metadata);
			pthread_mutex_unlock(&s->metadata_lock);
		}
		bool picture = true;            /* (cam_pace: this frame's moving pictures given) */

		if (pacing) {
			uint64_t now_ms = camera_now_ms();

			if (now_ms - pace.checked_ms >= 1000) {
				int32_t mc = camera_hottest_mc();
				int every = camera_pace_every(pace.every, mc);

				pace.checked_ms = now_ms;
				if (every != pace.every) {
					say("pace: a picture each %d frame%s now (%d a second): the hottest zone at %.1f C (cam_pace)", every,
					    every == 1 ? "" : "s", (sixty_is(f) ? 60 : 30) / every, mc / 1000.0);
					pace.every = every;
				}
			}
			picture = pace.every == 1 || s->frames % (uint64_t)pace.every == 0;
			pace.skipped += !picture && s->graph_running;
		}
		picture = picture && !s->ending;        /* (nobody sees them any more: all the processors for the photograph) */
		/* (the frame before this one: its pictures are done) */
		stage_wait(&stage);
		us_waited += camera_now_us() - t_pictures;
		us_pictures += w->us;
		/* (there was somebody who may ask for one, as of that frame: then this one is kept) */
		const bool photographs = w->photographs;

		/* the focus first, as a camera does (round 170): not while the lens goes to and fro, but not for ever either */
		const bool asked = __atomic_load_n(&s->stills_wanted, __ATOMIC_RELAXED) > 0;
		const bool unsharp = asked && af_searching(&af) && !s->ending && patience < PHOTO_PATIENCE;

		patience = !asked ? 0 : patience + unsharp;
		const bool wanted = asked && !unsharp;
		const bool every = wanted && s->graph_running && !holds && whole_now(s, f, whole_failed);
		const bool waits = !every && bracket_goes(&bracket, &s->past, device, &isp, f, &st, s->graph_running && wanted && s->past.frames > 0);

		/* (round 177: with every pixel alone, and not in a film) */
		if (moon_wanted && photographs && f->gain_unity != 0) {
			const double gain = (double)f->gain / f->gain_unity * isp.digital, light = f->exposure_lines * (double)f->line_ns / 1e6 * gain;
			const bool changed = night_frame(&night, whole_now(s, f, whole_failed) ? gain : 0);
			struct night_plan least = { 0 }, most = { 0 };

			if (changed || (night.says != 0 && s->frames % 30 == 0)) {
				if (night.says != 0 && (!night_plan(&least, f->sensor, false, light, isp.lacks, (double)f->gain_max / f->gain_unity) ||
				    !night_plan(&most, f->sensor, true, light, isp.lacks, (double)f->gain_max / f->gain_unity))) {
					night = (struct night){ 0 };
				}
				/* (in tenths of a second, by which it is not another time with every flicker) */
				hakios_camera_night_says(night.says, (int)(least.takes_ms / 100 + 0.5) / 10.0, (int)(most.takes_ms / 100 + 0.5) / 10.0);
			}
		}

		w->isp = isp;
		if (s->steady && s->graph_running) {
			const float across = (float)(f->width / 2), down = (float)(f->height / 2), shown = STEADY_CROP * (isp.zoom > 1 ? isp.zoom : 1);
			const float shape = s->out[0].width != 0 ? (float)s->out[0].height / (float)s->out[0].width : 0.75f;

			/* (what is not shown of the frame, on each side) */
			steady_frame(&steady, f, raw, (across - (across * shape > down ? down / shape : across) / shown) / 2,
			    (down - (across * shape > down ? down : across * shape) / shown) / 2);
			w->isp.cut = STEADY_CROP;
			w->isp.aside[0] = steady.x;
			w->isp.aside[1] = steady.y;
		} else if (steady.w != 0) {
			steady_end(&steady);
		}
		w->f = f;
		w->metadata = metadata;
		w->picture = picture;
		w->still = wanted && !waits && !every;
		if (w->still) {
			photos_wait(&s->photos, 0);     /* (iOS knows them by their order) */
		}
		stage_give(&stage);
		if (w->still) {
			stage_wait(&stage);     /* (it is made of the frames before, too: nothing may change them) */
		}
		if (every) {
			const uint64_t from = camera_now_us();
			struct photo *p = calloc(1, sizeof(*p));
			struct night_plan plan;
			const int moon = night.says != 0 ? hakios_camera_night_asked() : 0;
			const double unity = f->gain_unity != 0 ? f->gain_unity : 1;
			bool dark = scion_boot_arg_number("cam_hdr", 1) != 0;

			photos_wait(&s->photos, WHOLE_WAITING);
			if (p != NULL) {
				p->night = moon != 0 && night_plan(&plan, f->sensor, moon == 2, f->exposure_lines * (double)f->line_ns / 1e6 * f->gain / unity * isp.digital,
				    isp.lacks, f->gain_max / unity);
			}
			if (p != NULL && p->night) {
				c = (struct hakios_camera_command){ .command = HAKIOS_CAMERA_EXPOSURE, .a = (uint32_t)(plan.dark_ms * 1e6 / (f->line_ns != 0 ? f->line_ns : 1)),
				    .b = (uint32_t)(plan.dark_gain * unity) };
			} else {
				dark = dark && isp_dark(&isp, f, &st, &c);
			}
			if (p != NULL && whole_take(device, f, raw, dark ? &c : NULL, frames_for(f), p->night ? &plan : NULL, &p->whole)) {
				const struct hakios_camera_frame *first = (const void *)p->whole.frame[0];
				struct isp_stats seen = st;

				say("every pixel: %u frames of %ux%u%s (%u said to be it were not) in %.0f ms; the viewfinder's levels are %.2f times theirs, %.0f%% apart",
				    p->whole.frames, first->width, first->height, p->whole.dark != NULL ? " and a darker one" : "", p->whole.early,
				    (double)(camera_now_us() - from) / 1000,
				    p->whole.level, p->whole.apart * 100);
				p->isp = isp;
				p->isp.cct = isp_cct(&isp);
				p->isp.tuning = NULL;           /* (this thread's, which another sensor's takes the place of) */
				if (p->night) {
					const double left = plan.light * plan.digital * 1e6 * unity / whole_light(first);

					say("the night: %u frames of %.0f ms at %.1fx, %.1f times over, where the viewfinder has %.0f ms at %.1fx, %.1f times over (%.1f times too dark); "
					    "%.2f s in all, %.2f s told", p->whole.frames, first->exposure_lines * (double)first->line_ns / 1e6, first->gain / unity, left,
					    f->exposure_lines * (double)f->line_ns / 1e6, f->gain / unity, isp.digital, isp.lacks,
					    (double)(camera_now_us() - from) / 1e6, plan.takes_ms / 1000);
					p->isp.digital = left < 1 ? 1 : left > 4 ? 4 : (float)left;
					seen.mean[1] = st.mean[1] * whole_light(first) / whole_light(f);
				}

				struct whole_half film = { .frames = 0 };

				stage_wait(&stage);
				if (!p->night && !s->ending && hakios_camera_live_runs()) {
					whole_half(&film, &p->whole, f, hakios_camera_at_once);
				}

				CFDictionaryRef says = frame_metadata(&p->isp, first, &seen, s, &af, af_command);

				p->isp.digital *= p->whole.level > 1 ? p->whole.level : 1;
				p->isp.zoom = still_zoom(isp.zoom, s->zoom);
				p->metadata = says;
				p->asked_us = from;
				p->raw = (__atomic_load_n(&s->stills_raw, __ATOMIC_RELAXED) & 1) != 0;
				photos_give(&s->photos, p);     /* (first: there is no moment in which nothing says that one is due) */
				pthread_mutex_lock(&s->lock);
				s->stills_wanted -= s->stills_wanted != 0;
				s->stills_raw >>= 1;
				pthread_mutex_unlock(&s->lock);
				past_drop(&s->past);            /* (from before that: too long ago to be of the next one) */
				/* (round 177: while the sensor goes back to the viewfinder's mode, and has none to give) */
				for (unsigned i = 0; i < film.frames; i++) {
					w->f = (const void *)film.frame[i];
					w->isp = isp;
					w->isp.digital *= film.level[i];
					w->metadata = frame_metadata(&isp, w->f, &st, s, &af, af_command);
					w->picture = true;
					w->still = false;
					stage_give(&stage);
					stage_wait(&stage);
					usleep(FILM_APART_US);  /* (the graph has a handful of buffers: it is to get one back) */
				}
				whole_half_drop(&film);
			} else {
				say("camera %u does not give every pixel (%s; the levels %.2f, %.0f%% apart): photographs of the viewfinder's frames", f->sensor,
				    p == NULL ? "no memory" : p->whole.why, p != NULL ? p->whole.level : 0, p != NULL ? p->whole.apart * 100 : 0);
				whole_failed |= 1u << (f->sensor & 31);
				free(p);
			}
		}
		us_frames++;
		if (s->frames == 1 || s->frames % 300 == 0) {
			say("frame %llu: exposure %.1f ms, gain %.1fx, digital %.2fx, green %.0f above black; white balance R %.2f "
			    "B %.2f, lux index %.0f, about %.0f K", f->sequence, f->exposure_lines * (double)f->line_ns / 1e6,
			    (double)f->gain / f->gain_unity, isp.digital, st.mean[1], isp.wb[0], isp.wb[2], lux, cct);
			char paced[64] = "";

			if (pacing) {
				snprintf(paced, sizeof(paced), "; pictures skipped by cam_pace: %llu", (unsigned long long)pace.skipped);
			}
			say("frame %llu: per frame over %llu frames: read() %.1f ms CPU, statistics %.1f ms CPU, pictures %.1f ms%s, waited for %.1f (graph %s%s)",
			    f->sequence, (unsigned long long)us_frames, us_read / 1000.0 / us_frames, us_stats / 1000.0 / us_frames,
			    us_pictures / 1000.0 / us_frames, stage.there ? " beside them" : "", us_waited / 1000.0 / us_frames, s->graph_running ? "running" : "not running", paced);
			if (steady.frames != 0) {
				const double cells = 100.0 / (f->width / 2);

				say("the film is held: of %.2f%% of its width a frame that the hand moved it %.2f%% are left; %u of %u frames had nothing to hold on to, %u were at the edge",
				    steady.shook * cells / steady.frames, steady.left * cells / steady.frames, steady.unknown, steady.frames, steady.edge);
				steady.frames = steady.unknown = steady.edge = 0;
				steady.shook = steady.left = 0;
			}
			us_read = us_stats = us_pictures = us_waited = us_frames = 0;
			pace.skipped = 0;
		}
		/* the frame stays as it is until its pictures are done: with those before it, or by itself */
		if (photographs) {
			uint8_t *next = past_next(&s->past, buffer, bytes);

			if (next == buffer) {
				stage_wait(&stage);     /* (no memory for another) */
			}
			buffer = next;
		} else {
			uint8_t *next = other != NULL ? other : malloc(bytes);

			if (s->past.frames != 0 || next == NULL) {
				stage_wait(&stage);
				past_drop(&s->past);
			}
			if (next != NULL) {
				other = buffer;
				buffer = next;
			}
		}
	}
	stage_end(&stage);
	steady_end(&steady);
	photos_end(&s->photos);
	hakios_camera_night_says(0, 0, 0);
	isp_rest();
	if (isp.tuning != NULL) {
		free(isp.tuning->file);
		free(isp.tuning);
	}
	free(w);
	free(other);
	free(buffer);
	past_drop(&s->past);
	worker_ends(s);         /* before the close, which may take the kernel a while: a start meanwhile waits for this worker */
	close(device);
	say("the frames stopped (%llu)", s->frames);
	return NULL;
}

/*
 * Reading frames from the kernel and giving them to the graph are two things: the first begins when
 * the capture graph reserves the stream (`graph` false, from the device's RequestStreams: the sensor
 * takes a moment to settle and the exposure longer), the second only when the graph starts the
 * stream itself (`graph` true, the FigCaptureStream start method).
 */
/*
 * The newest device's streams, back and front. The capture stack makes and frees devices (a prewarm's, the
 * flashlight's, the camera's): a stream that is freed is taken out of here first (stream_finalize), and the table is
 * only read under its lock, or stream_begin() would look at a freed stream's `running' (mediaserverd's SIGSEGV at boot,
 * 12 Nov, once there were two streams).
 */
static CMBaseObjectRef all_streams[CAMERAS];
static pthread_mutex_t all_streams_lock = PTHREAD_MUTEX_INITIALIZER;
static OSStatus stream_stop(CMBaseObjectRef o);

static OSStatus
stream_begin(CMBaseObjectRef o, bool graph)
{
	struct stream *s = stream_of(o);

	bool running, moving = false;

	pthread_mutex_lock(&s->lock);
	if (graph) {
		for (int i = 0; i < OUTPUTS; i++) {
			moving = moving || (strcmp(s->out[i].name, "StillImage") != 0 && s->out[i].handler != NULL && s->out[i].config != NULL &&
			    (s->out[i].enabled || i == 0));
		}
		s->graph_running = true;
		s->steady = hakios_camera_steady_asked();
		s->out[output_index(CFSTR("StillImage"))].on_its_way = NULL;
	}
	running = s->running;
	pthread_mutex_unlock(&s->lock);
	if (graph) {
		say("stream: the graph starts the stream (format %d)", s->format_index);
		hakios_camera_lens_try(s->camera->sensor, true);
		pthread_mutex_lock(&graphs_lock);
		graph_starts(&s->graph, moving, camera_now_ms());
		pthread_mutex_unlock(&graphs_lock);
	}
	if (running) {
		return 0;
	}
	if (s->worker_started) {
		/* a worker that stopped by itself (cam_idle_stop): gone before another is made */
		pthread_join(s->worker, NULL);
		s->worker_started = false;
	}
	/*
	 * one camera at a time: the kernel gives one sensor's frames (the other stream's worker stopped first). The lock is
	 * held through the stop, so that the other stream cannot be freed meanwhile (its worker does not take this lock)
	 */
	pthread_mutex_lock(&all_streams_lock);
	for (unsigned i = 0; i < CAMERAS; i++) {
		if (all_streams[i] != NULL && all_streams[i] != o && stream_of(all_streams[i])->running) {
			say("stream: the %s's frames stop for the %s's", stream_of(all_streams[i])->camera->name, s->camera->name);
			(void)stream_stop(all_streams[i]);
		}
	}
	pthread_mutex_unlock(&all_streams_lock);
	s->running = true;
	s->frames = 0;
	say("stream: frames begin (format %d)", s->format_index);
	if (pthread_create(&s->worker, NULL, worker, o) != 0) {
		s->running = false;
		return ERR_UNSUPPORTED;
	}
	s->worker_started = true;
	return 0;
}

static OSStatus
stream_start(CMBaseObjectRef o)
{
	hakios_camera_trace_callers("stream: Start", stream_of(o)->camera->name);
	return stream_begin(o, true);
}

/*
 * The graph is about to stop: another lens was chosen, or Camera is left. A photograph asked for before that is waited for here.
 *
 * iOS waits for one as well, for a second (-[BWStillImageCoordinatorNode willStopGraph:]): an iPhone's comes in a fraction of that.
 * Then it calls the request off, and only after that it stops the stream. A photograph of every pixel takes three to eight seconds
 * here; three of the four of boot 165 came to a graph that wanted them no more, although stream_stop() waited for them. So camera27.c
 * calls this before that method: the graph runs still, and the photograph goes the way of any other.
 *
 * Given is not taken: a picture is put into a queue of the graph's, and another thread takes it out. When that has asked for its
 * attachments (stream_add_attachments()) it is on its way; a twentieth of a second more for the request to be closed.
 */
#define STOP_PHOTOGRAPH_MS      12000
#define STOP_WANTED_MS          2000    /* one that was asked for and whose frames have not been read yet */
#define STOP_TAKEN_MS           1000

static void
stop_waits(struct stream *s)
{
	const struct output *still = &s->out[output_index(CFSTR("StillImage"))];
	const uint64_t from = camera_now_ms(), given = s->stills_given;

	s->ending = true;
	while (s->running && s->graph_running && camera_now_ms() - from < STOP_PHOTOGRAPH_MS && (photos_left(&s->photos) != 0 ||
	    (camera_now_ms() - from < STOP_WANTED_MS && __atomic_load_n(&s->stills_wanted, __ATOMIC_RELAXED) != 0))) {
		usleep(10000);
	}

	const uint64_t made = camera_now_ms();

	while (s->running && s->graph_running && still->on_its_way != NULL && camera_now_ms() - made < STOP_TAKEN_MS) {
		usleep(5000);
	}
	if (s->stills_given != given) {
		say("stream: the graph's stop waited %.1f s for a photograph, and it has %s", (double)(camera_now_ms() - from) / 1000,
		    still->on_its_way == NULL ? "taken it" : "NOT TAKEN IT");
		usleep(50000);
	}
	s->ending = false;
}

void
hakios_camera_graph_stops(void)
{
	for (unsigned i = 0; i < CAMERAS; i++) {
		CMBaseObjectRef o = NULL;

		/* (kept, not locked: a stream that starts meanwhile takes the lock) */
		pthread_mutex_lock(&all_streams_lock);
		if (all_streams[i] != NULL && stream_of(all_streams[i])->graph_running) {
			o = (CMBaseObjectRef)CFRetain(all_streams[i]);
		}
		pthread_mutex_unlock(&all_streams_lock);
		if (o != NULL) {
			stop_waits(stream_of(o));
			CFRelease(o);
		}
	}
}

static OSStatus
stream_stop(CMBaseObjectRef o)
{
	struct stream *s = stream_of(o);

	hakios_camera_trace_callers("stream: Stop", s->camera->name);
	say("stream: stop (%llu frames, %llu pictures given)", (unsigned long long)s->frames,
	    (unsigned long long)s->out[0].delivered);
	pthread_mutex_lock(&s->lock);
	s->graph_running = false;
	for (int i = 0; i < OUTPUTS; i++) {
		let_go(&s->out[i]);
	}
	pthread_mutex_unlock(&s->lock);
	s->running = false;
	if (s->worker_started) {
		pthread_join(s->worker, NULL);
		s->worker_started = false;
	}
	hakios_camera_lens_try(s->camera->sensor, false);
	if (s->graph.started) {
		graph_end(s);
	}
	if (s->out[0].delivered != 0) {
		raw_tried(false);
		hakios_camera_try(HAKIOS_CAMERA_TRY_SIXTY, false);
	}
	return 0;
}

static void
add_absent(const void *key, const void *value, void *context)
{
	if (!CFDictionaryContainsKey(context, key)) {
		CFDictionarySetValue(context, key, value);
	}
}

/*
 * The frame's metadata into the sample buffer the graph made of our pixel buffer: the pixel buffer's
 * own dictionary (deliver()), the same object, else the last frame's; whatever the graph has put in a
 * dictionary of the sample buffer's already stays as it is.
 */
static OSStatus
stream_add_attachments(CMBaseObjectRef o, CMSampleBufferRef sbuf, CFDictionaryRef options)
{
	struct stream *s = stream_of(o);
	static bool said;
	CVImageBufferRef image = sbuf != NULL ? CMSampleBufferGetImageBuffer(sbuf) : NULL;
	CFTypeRef ours = image != NULL && md_attachment != NULL ? CVBufferGetAttachment(image, md_attachment, NULL) : NULL, theirs;
	CFMutableDictionaryRef m;

	for (int i = 0; i < OUTPUTS; i++) {
		if (image != NULL && s->out[i].on_its_way == image) {
			s->out[i].on_its_way = NULL;    /* (the photograph: out of the graph's queue) */
		}
	}
	if (!said) {
		said = true;
		say("stream: AddAttachmentsToSampleBuffer (options %s): the frames' metadata %s", options ? "given" : "none",
		    md_attachment != NULL ? "attached" : "NOT THERE");
	}
	if (md_attachment == NULL || sbuf == NULL) {
		return 0;
	}
	if (ours != NULL && CFGetTypeID(ours) == CFDictionaryGetTypeID()) {
		CFRetain(ours);
	} else {
		pthread_mutex_lock(&s->metadata_lock);
		ours = s->metadata != NULL ? CFDictionaryCreateMutableCopy(NULL, 0, s->metadata) : NULL;
		pthread_mutex_unlock(&s->metadata_lock);
	}
	if (ours == NULL) {
		return 0;
	}
	theirs = CMGetAttachment(sbuf, md_attachment, NULL);
	if (theirs == ours) {
		CFRelease(ours);
		return 0;
	}
	if (theirs != NULL && CFGetTypeID(theirs) == CFDictionaryGetTypeID()) {
		m = CFDictionaryCreateMutableCopy(NULL, 0, theirs);
		CFDictionaryApplyFunction(ours, add_absent, m);
	} else {
		m = (CFMutableDictionaryRef)CFRetain(ours);
	}
	CMSetAttachment(sbuf, md_attachment, m, kCMAttachmentMode_ShouldPropagate);
	CFRelease(m);
	CFRelease(ours);
	return 0;
}

static OSStatus
stream_invalidate(CMBaseObjectRef o)
{
	hakios_camera_trace_callers("stream: invalidated", stream_of(o)->camera->name);
	(void)stream_stop(o);
	return 0;
}

static void
stream_finalize(CMBaseObjectRef o)
{
	struct stream *s = stream_of(o);

	hakios_camera_trace_callers("stream: freed", s->camera->name);
	pthread_mutex_lock(&all_streams_lock);
	for (unsigned i = 0; i < CAMERAS; i++) {
		if (all_streams[i] == o) {
			all_streams[i] = NULL;
		}
	}
	pthread_mutex_unlock(&all_streams_lock);
	(void)stream_stop(o);
	for (int i = 0; i < OUTPUTS; i++) {
		if (s->out[i].config) {
			CFRelease(s->out[i].config);
		}
		if (s->out[i].handler) {
			CFRelease(s->out[i].handler);
		}
	}
	if (s->formats) {
		CFRelease(s->formats);
	}
	if (s->other_configs) {
		CFRelease(s->other_configs);
	}
	if (s->supported) {
		CFRelease(s->supported);
	}
	if (s->colour_info) {
		CFRelease(s->colour_info);
	}
	if (s->metadata) {
		CFRelease(s->metadata);
	}
	if (s->torch >= 0) {
		close(s->torch);
	}
}

static CFStringRef
stream_description(CMBaseObjectRef o)
{
	(void)o;
	return CFRetain(CFSTR("<HakiosCaptureStream: the wide camera>"));
}

static const struct base_class stream_base = {
	1, sizeof(struct stream), NULL, stream_invalidate, stream_finalize, stream_description, stream_copy_property, stream_set_property,
	NULL, NULL, NULL
};
static const struct stream_class stream_derived = { 2, stream_start, stream_stop, stream_add_attachments };
static const struct vtable stream_vtable = { NULL, &stream_base, &stream_derived };

static CMBaseObjectRef
stream_create(CFAllocatorRef allocator, const struct camera *camera, CFStringRef port)
{
	CMBaseObjectRef o = NULL;
	struct stream *s;

	if (derived_create(allocator, &stream_vtable, stream_class_id(), &o) != 0 || o == NULL) {
		say("the stream cannot be made");
		return NULL;
	}
	s = stream_of(o);
	memset(s, 0, sizeof(*s));
	pthread_mutex_init(&s->lock, NULL);
	pthread_mutex_init(&s->metadata_lock, NULL);
	photos_begin(&s->photos, photo_make, s);
	s->torch = -1;
	s->min_fps = 2;
	s->zoom = 1;
	s->af_window[0] = s->af_window[1] = 0.3f;
	s->af_window[2] = s->af_window[3] = 0.7f;
	s->ae_window[2] = s->ae_window[3] = 1;
	s->ae_bias = 256;
	s->ae_bias_command = s->af_command = -1;
	s->max_fps = 30;
	s->camera = camera;
	s->port = port;
	for (int i = 0; i < OUTPUTS; i++) {
		s->out[i].name = output_names[i];
	}

	CFDictionaryRef f[2] = { format(camera->formats[0][0], camera->formats[0][1], camera->formats[0][2], false, camera->fov),
		format(camera->formats[1][0], camera->formats[1][1], camera->formats[1][2], false, camera->fov) };

#ifdef HAKIOS_CAMERA_N104
	s->formats = scioncam_n104_formats(camera->sensor, camera->name, camera->fov, format);
#endif
	s->formats = s->formats != NULL ? s->formats : CFArrayCreate(NULL, (const void **)f, 2, &kCFTypeArrayCallBacks);
	s->supported = supported(stream_props, sizeof(stream_props) / sizeof(stream_props[0]));
	CFRelease(f[0]), CFRelease(f[1]);
	return o;
}

/* ---- the device ------------------------------------------------------------------------------------- */

struct device {
	CFArrayRef      streams;
	CFDictionaryRef supported;
};

static OSStatus
device_copy_property(CMBaseObjectRef o, CFStringRef key, CFAllocatorRef allocator, void *out)
{
	struct device *d = derived_storage(o);
	CFTypeRef value = NULL;

	(void)allocator;
	if (key_is(key, "StreamArray")) {
		value = CFRetain(d->streams);
	} else if (key_is(key, "Clock")) {
		value = CFRetain(CMClockGetHostTimeClock());
	} else if (key_is(key, "SupportedPropertiesDictionary")) {
		value = CFRetain(d->supported);
	} else if (key_is(key, "SupportedSynchronizedStreamsGroups")) {
		value = CFArrayCreate(NULL, NULL, 0, &kCFTypeArrayCallBacks);
	} else {
		say_once("device: no answer for", key, NULL);
		return ERR_NOT_AVAILABLE;
	}
	hakios_camera_trace_named("device: answered", NULL, key, NULL);
	*(CFTypeRef *)out = value;
	return 0;
}

static OSStatus
device_set_property(CMBaseObjectRef o, CFStringRef key, CFTypeRef value)
{
	(void)o;
	say_once("device: set (not used)", key, value);
	return 0;
}

static unsigned requests, relinquishes;

static OSStatus
device_request_streams(CMBaseObjectRef o, CFArrayRef streams, CFDictionaryRef options)
{
	(void)o;
	hakios_camera_trace_callers("device: RequestStreams", NULL);

	pthread_mutex_lock(&graphs_lock);
	const uint32_t waits = graph_waits(&graphs, camera_now_ms());
	pthread_mutex_unlock(&graphs_lock);
	if (waits != 0) {
		usleep(waits * 1000);           /* (after graphs that came to nothing: not again at once, for ever) */
	}
	if (requests++ < 3 || hakios_camera_trace) {
		say("device: streams asked for (%ld)%s", streams ? (long)CFArrayGetCount(streams) : 0L, options ? ", with options" : "");
		if (options != NULL) {
			say_once("device: the request's options", CFSTR("RequestStreams"), options);
		}
	}
	/*
	 * Requesting a stream is this device's cue to begin producing: mediaserverd's capture graph
	 * configures the stream (it installs the PrimaryScaler PixelBufferHandler) and then reserves the
	 * streams through here, but it never calls the FigCaptureStream start method, so start the stream's
	 * frame worker from the reservation. stream_start is idempotent (it no-ops when already running),
	 * and relinquish does not stop the worker, so the reservation thrash does not tear it down.
	 *
	 * On iOS 27 the graph does start its streams (the S10's log: "the graph starts the stream" whenever a program shows the
	 * camera), and cameracaptured also reserves both at every start of iOS, for nobody: with real sensors that would power
	 * them up one after the other behind the lock screen. So there the start alone begins the frames; cam_early=1 has the
	 * reservation do it as before (the exposure settles a moment earlier).
	 */
#ifdef HAKIOS_CAMERA_N104
	static int early = -1;

	if (early < 0) {
		early = scion_boot_arg_number("cam_early", 0) > 0;
	}
	if (!early) {
		return 0;
	}
#endif
	if (streams != NULL) {
		CFIndex n = CFArrayGetCount(streams);

		for (CFIndex i = 0; i < n; i++) {
			CMBaseObjectRef st = (CMBaseObjectRef)CFArrayGetValueAtIndex(streams, i);

			if (st != NULL) {
				hakios_camera_trace_callers("device: RequestStreams: a stream", stream_of(st)->camera->name);
				(void)stream_begin(st, false);
			}
		}
	}
	return 0;
}

static OSStatus
device_relinquish_streams(CMBaseObjectRef o, CFArrayRef streams, CFDictionaryRef options)
{
	(void)o;
	(void)options;
	hakios_camera_trace_callers("device: RelinquishStreams", NULL);
	if (relinquishes++ < 3 || hakios_camera_trace) {
		say("device: streams given back (%ld)", streams ? (long)CFArrayGetCount(streams) : 0L);
	} else if (relinquishes % 1000 == 0) {
		say("device: streams given back %u times", relinquishes);
	}
	for (CFIndex i = 0; streams != NULL && i < CFArrayGetCount(streams); i++) {
		CMBaseObjectRef st = (CMBaseObjectRef)CFArrayGetValueAtIndex(streams, i);

		if (st != NULL && stream_of(st)->graph.asked && !stream_of(st)->graph.started) {
			graph_end(stream_of(st));
		}
	}
	return 0;
}

static OSStatus
device_invalidate(CMBaseObjectRef o)
{
	(void)o;
	hakios_camera_trace_callers("device: invalidated", NULL);
	return 0;
}

static void
device_finalize(CMBaseObjectRef o)
{
	struct device *d = derived_storage(o);

	hakios_camera_trace_callers("device: freed", NULL);
	if (d->streams) {
		CFRelease(d->streams);
	}
	if (d->supported) {
		CFRelease(d->supported);
	}
}

static CFStringRef
device_description(CMBaseObjectRef o)
{
	(void)o;
	return CFRetain(CFSTR("<HakiosCaptureDevice: the POCO X5 Pro's wide camera>"));
}

static const struct base_class device_base = {
	1, sizeof(struct device), NULL, device_invalidate, device_finalize, device_description, device_copy_property, device_set_property,
	NULL, NULL, NULL
};
static const struct device_class device_derived = { 3, NULL, device_request_streams, device_relinquish_streams, NULL };
static const struct vtable device_vtable = { NULL, &device_base, &device_derived };

/* The vendor's device create function (as H10ISPCaptureDeviceCreate is called). */
OSStatus hakios_camera_device_create(CFAllocatorRef allocator, CFDictionaryRef options, CMBaseObjectRef *out);

OSStatus
hakios_camera_device_create(CFAllocatorRef allocator, CFDictionaryRef options, CMBaseObjectRef *out)
{
	static bool found, usable;
	CMBaseObjectRef device = NULL, stream[CAMERAS] = { NULL };
	struct device *d;
	unsigned count = 2;

	(void)options;
	if (!found) {
		found = true;
		usable = find_functions();
	}
	if (!usable || out == NULL) {
		return ERR_UNSUPPORTED;
	}
	/*
	 * Both streams, the back camera first. The back one is also the flashlight's: with a camera, FigFlashlight
	 * (Control Center's button) asks this device for its back-facing stream and sets that stream's TorchLevel, so
	 * without it there is no flashlight in iOS at all. Its frames are the kernel's sensor 1 (Star2's S5K2L3 with
	 * cam_s9_rear=1); where the kernel has no rear camera it keeps giving the front one's, which this stream does not
	 * show (worker(): another sensor's frames are skipped).
	 */
	if ((stream[0] = stream_create(allocator, &cameras[0], port_back)) == NULL) {
		return ERR_UNSUPPORTED;
	}
	if ((stream[1] = stream_create(allocator, &cameras[1], port_front)) == NULL) {
		CFRelease(stream[0]);
		return ERR_UNSUPPORTED;
	}
	/*
	 * The telephoto and the ultra-wide, only where the kernel offers them (camera_lenses.c): elsewhere, or if one cannot be made,
	 * the device is the two streams it always was. Separate cameras only: the device gives no synchronized streams group, so the
	 * iPhone's "Back Dual Camera" and the like, which switch over by zoom, are not made of them.
	 */
	for (unsigned i = 2; i < CAMERAS; i++) {
		const CFStringRef port = cameras[i].sensor == HAKIOS_CAMERA_SENSOR_TELE ? port_tele : port_ultra;

		if (port == NULL || !hakios_camera_lens(cameras[i].sensor)) {
			continue;
		}
		if ((stream[count] = stream_create(allocator, &cameras[i], port)) != NULL) {
			count++;
		} else {
			say("the %s's stream cannot be made: the device goes without", cameras[i].name);
		}
	}
	if (derived_create(allocator, &device_vtable, device_class_id(), &device) != 0 || device == NULL) {
		for (unsigned i = 0; i < count; i++) {
			CFRelease(stream[i]);
		}
		say("the device cannot be made");
		return ERR_UNSUPPORTED;
	}
	d = derived_storage(device);
	memset(d, 0, sizeof(*d));
	d->streams = CFArrayCreate(NULL, (const void **)stream, count, &kCFTypeArrayCallBacks);
	pthread_mutex_lock(&all_streams_lock);
	for (unsigned i = 0; i < CAMERAS; i++) {
		all_streams[i] = i < count ? stream[i] : NULL;  /* (kept by the device's array; taken out again when freed) */
	}
	pthread_mutex_unlock(&all_streams_lock);
	d->supported = supported(device_props, sizeof(device_props) / sizeof(device_props[0]));
	for (unsigned i = 0; i < count; i++) {
		CFRelease(stream[i]);
	}
	*out = device;
	hakios_camera_trace_callers("device: made", NULL);
	say("the device made: %u streams, the back camera (also the flashlight's) and the front one%s%s%s%s", count,
	    count > 2 ? ", the " : "", count > 2 ? stream_of(stream[2])->camera->name : "", count > 3 ? ", the " : "",
	    count > 3 ? stream_of(stream[3])->camera->name : "");
	return 0;
}
