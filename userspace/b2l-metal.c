// SPDX-License-Identifier: MIT
/*
 * S10 port: B2LMetal.bundle, the Objective-C half of the Metal driver
 * (docs/metal-on-panfrost.md). M1 made the device; M2a gives it objects that
 * hold something, through libb2l-mesa's b2l_mtl_* table (scripts/mesa/b2l-
 * target/b2l_mtl.h, Gallium on Panfrost): buffers, textures (IOSurfaces
 * among them), samplers, depth-stencil states, libraries and functions (with
 * their constants, by index or by name), render pipelines (the shaders
 * compiled by Panfrost when the pipeline is made), command buffers with
 * render passes (load actions, clears) and blits. M2b adds the render
 * encoder's state and its draws (vertex buffers and bytes, constant buffers,
 * textures and samplers per stage, viewport, scissor, cull, winding, fill,
 * depth-stencil state, blend colour), compute pipelines and encoders,
 * texture views, events and shared events, fences, heaps, residency sets and
 * an empty binary archive: what Core Animation's Metal renderer asks for.
 *
 * What Metal does on iOS 26 (read from the 23G90 cache): it matches the
 * IOAcceleratorES services, reads MetalPluginName ("B2LMetal-<hash>", this
 * bundle under /System/Library/Extensions) and MetalPluginClassName
 * ("B2LMetalDevice"), takes that class if it is a subclass of its private
 * _MTLDevice, and sends it -initWithAcceleratorPort:. B2LMali makes that
 * IOAcceleratorES with boot argument b2l_metal=N; the kernel publishes this
 * bundle (b2l_userspace_seed.h).
 *
 * The approach -- classes made at run time, the device on the system's own
 * _MTLDevice with MTLDevice and the private MTLDeviceSPI declared (MTLAddDevice
 * asserts both), every message a class has no method for answered with a zero
 * of the protocol's own return type and logged once -- is HakiOS's
 * (github.com/oosexgang/hakios-metal, plugin/HakiosMetal.m, MIT). This file is
 * written for the S10 port in C on the Objective-C runtime and logs to the
 * kernel log through B2LMali ("B2L GPU UI: mtl M2: ..."). Every object class
 * other than the device and the queue is made on NSObject, not on Metal's
 * private bases, so that nothing of Metal's own implementation runs on state
 * it never initialised; what such a class is not asked yet is logged.
 *
 * Who is shown the device: boot argument b2l_metal=1 shows it only to a
 * process started with B2L_MTL_TEST in its environment (userspace/b2l-gpu.c
 * starts one); b2l_metal=2 (M3) to that process and to backboardd, Core
 * Animation's render server, which draws the lock screen and home screen;
 * b2l_metal=3 to every process. A process not shown it gets no class
 * registered, so Metal finds no device and Core Animation stays on its
 * OpenGL ES path -- which is also the fallback: a backboardd started again in
 * the same boot (after a crash, or the watchdog's kill) is not shown it.
 */
#include <Block.h>
#include <CoreFoundation/CoreFoundation.h>
#include <IOSurface/IOSurfaceRef.h>
#include <dispatch/dispatch.h>
#include <dlfcn.h>
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <objc/message.h>
#include <objc/runtime.h>
#include <pthread.h>
#include <pthread/qos.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <mach-o/dyld.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <sys/time.h>
#include <unistd.h>
#include "b2l_mali_uapi.h"
#include "b2l_mtl.h"
#include "b2l_surface_at.h"
#include "b2l_arg_layout.h"
#include "b2l_constant_type.h"
#include "b2l_reflection.h"
#include "b2l_say_limit.h"
#include "b2l_texture_source.h"

typedef mach_port_t io_object_t, io_service_t, io_connect_t;
extern const mach_port_t kIOMainPortDefault;
extern CFMutableDictionaryRef IOServiceMatching(const char *name);
extern io_service_t IOServiceGetMatchingService(mach_port_t port, CFDictionaryRef matching);
extern kern_return_t IOServiceOpen(io_service_t service, task_port_t task, uint32_t type, io_connect_t *connect);
extern kern_return_t IOObjectRelease(io_object_t object);
extern kern_return_t IOConnectCallMethod(io_connect_t c, uint32_t selector, const uint64_t *in, uint32_t in_count,
    const void *struct_in, size_t struct_in_size, uint64_t *out, uint32_t *out_count, void *struct_out,
    size_t *struct_out_size);

/* libobjc's own entry points (not in the SDK's public headers) */
extern id objc_retain(id object);
extern void objc_release(id object);
extern id objc_autorelease(id object);
extern void *objc_autoreleasePoolPush(void);
extern void objc_autoreleasePoolPop(void *pool);

#define ONE(x) ((x) != 0 ? (x) : 1)

/* ---- the kernel log: a B2LMali client that only ever sends kB2LMaliLog ---- */

static io_connect_t log_connection;
static pthread_once_t log_once = PTHREAD_ONCE_INIT;

static void
log_open(void)
{
	io_service_t service = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("B2LMali"));
	if (service == MACH_PORT_NULL) {
		return;
	}
	/* The runtime behind the client (clientBegin) is reached by no log call. */
	if (IOServiceOpen(service, mach_task_self(), B2L_MALI_CLIENT_BO, &log_connection) != KERN_SUCCESS) {
		log_connection = MACH_PORT_NULL;
	}
	IOObjectRelease(service);
}

static void
say(const char *format, ...)
{
	char text[B2L_MALI_MAX_LOG - 1];
	int head = snprintf(text, sizeof(text), "mtl M2: [%d %s] ", getpid(), getprogname());
	if (head < 0 || (size_t)head >= sizeof(text)) {
		return;
	}
	va_list ap;
	va_start(ap, format);
	int n = vsnprintf(text + head, sizeof(text) - (size_t)head, format, ap);
	va_end(ap);
	if (n < 0) {
		return;
	}
	size_t len = strnlen(text, sizeof(text));
	static struct b2l_said said;
	static pthread_mutex_t said_lock = PTHREAD_MUTEX_INITIALIZER;
	pthread_mutex_lock(&said_lock);
	const uint32_t times = b2l_said(&said, text + head);
	pthread_mutex_unlock(&said_lock);
	if (times == 0) {
		return;
	}
	if (times > B2L_SAID_ALWAYS && len < sizeof(text) - 1) {
		snprintf(text + len, sizeof(text) - len, " (%u times)", times);
		len = strnlen(text, sizeof(text));
	}
	pthread_once(&log_once, log_open);
	if (log_connection != MACH_PORT_NULL) {
		IOConnectCallMethod(log_connection, kB2LMaliLog, NULL, 0, text, len, NULL, NULL, NULL, NULL);
	}
}

static uint64_t
now_us(void)
{
	static mach_timebase_info_data_t tb;
	if (tb.denom == 0) {
		mach_timebase_info(&tb);
	}
	return mach_absolute_time() * tb.numer / tb.denom / 1000;
}

/* ---- who is shown the device ---- */

/* What follows NAME= in kern.bootargs, up to the next space; false when it is not there. */
static bool
boot_arg(const char *name, char *value, size_t bytes)
{
	char args[2048];
	size_t size = sizeof(args) - 1, length = strlen(name);
	if (sysctlbyname("kern.bootargs", args, &size, NULL, 0) != 0) {
		return false;
	}
	args[size < sizeof(args) ? size : sizeof(args) - 1] = 0;
	for (const char *p = args; *p != 0;) {
		while (*p == ' ') {
			p++;
		}
		size_t word = strcspn(p, " ");
		if (word > length && strncmp(p, name, length) == 0 && p[length] == '=') {
			size_t n = word - length - 1;
			n = n < bytes ? n : bytes - 1;
			memcpy(value, p + length + 1, n);
			value[n] = 0;
			return true;
		}
		p += word;
	}
	return false;
}

/*
 * Round 136: the traces of the first calls (the "ca:" lines of boot 71, the pixels read back of boots 100 and 124,
 * the constants of boot 72) are written only with b2l_mtl_trace=1 among the boot arguments. Boot 139 had some nine
 * hundred of these lines, and every pixel read back waits for the GPU; the black frames they were made for are gone.
 */
static bool
trace_wanted(void)
{
	static int wanted = -1;
	if (wanted < 0) {
		char value[4] = "";
		wanted = boot_arg("b2l_mtl_trace", value, sizeof(value)) && value[0] == '1';
	}
	return wanted > 0;
}

/* Round 151: what went well is among those traces too; what is refused or fails is always said. */
#define trace(...) do { if (trace_wanted()) { say(__VA_ARGS__); } } while (0)

static int
metal_level(void)
{
	char value[16];
	return boot_arg("b2l_metal", value, sizeof(value)) ? atoi(value) : 0;
}

/* The programs named on the USB console ("metal Weather,Maps" or "metal all"):
 * the kernel adds b2l_metal_apps= to kern.bootargs, so that an app can be tried
 * with the device without another build; one named with a '-' before it
 * ("metal -com.apple.WebKit.GPU") is tried without. */
static bool
named_on_the_console(const char *name, bool without)
{
	char list[256];
	if (name == NULL || !boot_arg("b2l_metal_apps", list, sizeof(list))) {
		return false;
	}
	size_t length = strlen(name);
	for (const char *p = list; *p != 0;) {
		size_t n = strcspn(p, ",");
		if (without ? n == length + 1 && *p == '-' && strncmp(p + 1, name, length) == 0 :
		    (n == 3 && strncmp(p, "all", 3) == 0) || (n == length && strncmp(p, name, n) == 0)) {
			return true;
		}
		p += n + (p[n] == ',');
	}
	return false;
}

/*
 * S10 port, M3: how many times backboardd started with the device before
 * this start, in this boot, and this start counted. The count lives in a
 * marker in /private/var/tmp written at each start; one older than the boot
 * counts for nothing (as b2l-gpu.c's once_per_boot markers). -1 when the
 * marker cannot be written: then the device is not shown either.
 */
#define BACKBOARDD_MARKER "/private/var/tmp/b2l-metal-backboardd.starts"

static int
backboardd_starts_before(void)
{
	struct timeval boot;
	size_t size = sizeof(boot);
	int mib[2] = { CTL_KERN, KERN_BOOTTIME };
	struct stat st;
	unsigned before = 0;
	if (sysctl(mib, 2, &boot, &size, NULL, 0) != 0) {
		return -1;
	}
	if (stat(BACKBOARDD_MARKER, &st) == 0 && st.st_mtime >= boot.tv_sec) {
		char text[16] = "";
		int fd = open(BACKBOARDD_MARKER, O_RDONLY);
		if (fd >= 0) {
			ssize_t got = read(fd, text, sizeof(text) - 1);
			close(fd);
			text[got > 0 ? got : 0] = 0;
		}
		before = (unsigned)atoi(text);
		if (before == 0) {
			before = 1;     /* a marker of this boot that says nothing: a start all the same */
		}
	}
	char text[16];
	int n = snprintf(text, sizeof(text), "%u\n", before + 1);
	int fd = open(BACKBOARDD_MARKER, O_WRONLY | O_CREAT | O_TRUNC, 0644);
	if (fd < 0 || n <= 0 || write(fd, text, (size_t)n) != n) {
		if (fd >= 0) {
			close(fd);
		}
		return -1;
	}
	close(fd);
	return (int)before;
}

static bool
shown_to_this_process(int level)
{
	if (getenv("B2L_MTL_TEST") != NULL) {
		return level >= 1;
	}
	if (level >= 2 && strcmp(getprogname(), "backboardd") == 0) {
		int before = backboardd_starts_before();
		if (before != 0) {
			say("M3: backboardd %s: not shown the device, Core Animation on OpenGL ES",
			    before < 0 ? "start marker not written" : "started again in this boot");
			return false;
		}
		say("M3: backboardd's first start in this boot: shown the device (b2l_metal=%d)", level);
		return true;
	}
	/* Boot 87: widgets always came out white. They are drawn by
	 * WidgetRenderer_* (and chronod), which were not shown the device: shown
	 * it too, as backboardd is. */
	const char *name = getprogname();
	if (named_on_the_console(name, true)) {
		say("M3: %s not shown the device, as asked on the USB console", name);
		return false;
	}
	if (level >= 2 && name != NULL && (strncmp(name, "WidgetRenderer", 14) == 0 || strcmp(name, "chronod") == 0)) {
		say("M3: %s shown the device too, for widgets (b2l_metal=%d)", name, level);
		return true;
	}
	/* Boot 175: iOS's own icons (the rows of Settings, the page of a file). The service that makes them draws with
	 * RenderBox, and without the device with the processor, as no iPhone does: five of them came out empty each time
	 * (Battery, Passcode, Emergency SOS, small Bluetooth, the unknown file). */
	if (level >= 2 && name != NULL && strcmp(name, "iconservicesagent") == 0) {
		say("M3: %s shown the device too, for the icons (b2l_metal=%d)", name, level);
		return true;
	}
	/* Boot 120, iOS 27: the apps that have nothing to fall back on. Weather goes
	 * on with the nil it gets and ends with a null pointer, Maps never draws its
	 * map (iOS 26's was not shown the device either), Photos stays stuck when a
	 * picture is opened. */
	/* Boot 121: these too ended on the nil they got (Measure, Games, Fitness,
	 * Freeform, Apple Vision Pro) or drew for others without one (SpringBoard's
	 * snapshots and the screenshot editor). One not named here is added by the
	 * kernel when it ends badly (patch 0078): then it is as named on the console. */
	/* Boot 140: the player of the lock screen (MediaRemoteUI) ended on the nil it
	 * got at its first start of every boot with music, and the service that draws
	 * the small maps of other apps refuses each one ("without valid metal device"). */
	/* Boot 143: in Safari YouTube's player had no previous, next, captions and
	 * full screen buttons and no total time: what it draws half transparent or
	 * with a shadow. The process that draws every web page (com.apple.WebKit.GPU)
	 * gives CoreGraphics' drawing to QuartzCore, on the device when there is one
	 * and else on a software renderer that no iPhone ever uses. */
	static const char *const metal_only[] = { "Weather", "Maps", "Photos", "Measure", "Games", "Fitness", "Freeform",
	    "Journal", "MobileNotes", "AppleVisionProApp", "ScreenshotServicesService", "SBRendererService",
	    "MediaRemoteUI", "com.apple.MapKit.SnapshotService", "com.apple.WebKit.GPU" };
	for (size_t i = 0; level >= 2 && name != NULL && i < sizeof(metal_only) / sizeof(metal_only[0]); i++) {
		if (strcmp(name, metal_only[i]) == 0) {
			say("M3: %s shown the device too: it does not work without one (b2l_metal=%d)", name, level);
			return true;
		}
	}
	/* Boot 151: the Camera app stayed black with the sensor giving 30 good pictures
	 * a second. cameracaptured asks for the device when it lays out the way to the
	 * viewfinder; on the nil it gave up that whole branch and went on, telling
	 * nobody. Only with the camera library in the process: after four quick ends
	 * the kernel starts it without (b2l_exec_devices.h), and then without this. */
	if (level >= 2 && name != NULL && strcmp(name, "cameracaptured") == 0 &&
	    dlsym(RTLD_DEFAULT, "hakios_camera_say") != NULL) {
		say("M3: %s shown the device too, for the viewfinder (b2l_metal=%d)", name, level);
		return true;
	}
	/* Boot 123: the wallpapers. Each is an extension that draws itself, and the
	 * one in use was started again every second, ending each time on the nil it
	 * got: a constant load on the phone, and no wallpaper. */
	/* Boot 150: PosterBoard too, which was left out: it draws the preview of the
	 * home screen with a CARenderer on the queue of the device it asks for, and
	 * ended on the nil the first time a wallpaper was chosen. */
	if (level >= 2 && name != NULL && strstr(name, "Poster") != NULL) {
		say("M3: %s shown the device too, for the wallpaper (b2l_metal=%d)", name, level);
		return true;
	}
	if (level >= 1 && named_on_the_console(name, false)) {
		say("M3: %s shown the device too, as asked on the USB console", name);
		return true;
	}
	/* Boot 185: an app the owner installed ended once after every restart of the phone, on the nil it got, and had the
	 * device only from its next start (patch 0078, whose list does not outlive the boot). Theirs are the apps that draw
	 * everything by themselves: they have it from the first. */
	char path[1024];
	uint32_t size = sizeof(path);
	if (level >= 2 && _NSGetExecutablePath(path, &size) == 0 && strstr(path, "/containers/Bundle/Application/") != NULL) {
		say("M3: %s shown the device too: an installed app (b2l_metal=%d)", name, level);
		return true;
	}
	return level >= 3;
}

/* ---- Objective-C from C ---- */

static SEL
S(const char *name)
{
	return sel_registerName(name);
}

static id
msg(id o, const char *sel)
{
	return o != nil ? ((id (*)(id, SEL))objc_msgSend)(o, S(sel)) : nil;
}

static unsigned long
msg_u(id o, const char *sel)
{
	return o != nil ? ((unsigned long (*)(id, SEL))objc_msgSend)(o, S(sel)) : 0;
}

static bool
msg_b(id o, const char *sel)
{
	return o != nil && ((bool (*)(id, SEL))objc_msgSend)(o, S(sel));
}

static float
msg_f(id o, const char *sel)
{
	return o != nil ? ((float (*)(id, SEL))objc_msgSend)(o, S(sel)) : 0.0f;
}

static double
msg_d(id o, const char *sel)
{
	return o != nil ? ((double (*)(id, SEL))objc_msgSend)(o, S(sel)) : 0.0;
}

static id
msg_at(id array, unsigned long index)
{
	return array != nil ? ((id (*)(id, SEL, unsigned long))objc_msgSend)(array, S("objectAtIndexedSubscript:"),
	    index) : nil;
}

static bool
responds(id o, const char *sel)
{
	return o != nil && ((bool (*)(id, SEL, SEL))objc_msgSend)(o, S("respondsToSelector:"), S(sel));
}

/* An NSString's UTF-8, into out. */
static const char *
cstring(id string, char *out, size_t size)
{
	out[0] = 0;
	if (string != nil) {
		CFStringGetCString((CFStringRef)string, out, (CFIndex)size, kCFStringEncodingUTF8);
	}
	return out;
}

static id
nsstring(const char *text)
{
	return (id)CFStringCreateWithCString(NULL, text != NULL ? text : "", kCFStringEncodingUTF8);
}

/* An autoreleased NSError with this description. */
static id
make_error(const char *domain, long code, const char *text)
{
	CFStringRef key = CFSTR("NSLocalizedDescription");
	CFStringRef value = CFStringCreateWithCString(NULL, text, kCFStringEncodingUTF8);
	CFStringRef name = CFStringCreateWithCString(NULL, domain, kCFStringEncodingUTF8);
	CFDictionaryRef info = CFDictionaryCreate(NULL, (const void **)&key, (const void **)&value, 1,
	    &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
	id error = ((id (*)(id, SEL, id, long, id))objc_msgSend)((id)objc_getClass("NSError"),
	    S("errorWithDomain:code:userInfo:"), (id)name, code, (id)info);
	CFRelease(info);
	CFRelease(name);
	CFRelease(value);
	return error;
}

/* *error, when the caller asked for one. */
static void
set_error(id *error, long code, const char *text)
{
	if (error != NULL) {
		*error = make_error("MTLLibraryErrorDomain", code, text);
	}
}

/* ---- classes ---- */

static Class gDeviceBase, gQueueClass;
static Class gBufferClass, gTextureClass, gTextureLayoutClass, gSamplerClass, gDepthStencilClass, gLibraryClass;
static Class gFunctionClass;
static Class gRenderPipelineClass, gCommandBufferClass, gRenderEncoderClass, gBlitEncoderClass, gComputeEncoderClass;
static Class gComputePipelineClass, gEventClass, gSharedEventClass, gFenceClass, gHeapClass, gResidencySetClass;
static Class gBinaryArchiveClass;
static id gDevice;
static unsigned gPort;
static Protocol **gProtocols;           /* the protocols our classes declare: grows while they are registered, only read after */
static unsigned gProtocolCount, gProtocolRoom;

typedef id (*send0_t)(id, SEL);
typedef id (*super0_t)(struct objc_super *, SEL);

/*
 * A class of ours declares a protocol only if it is in the list: what a method we have not made answers is worked out from there
 * (object_signature), and without it the message ends the process. Round 177: the list had 96 places, 48 of them in use, and a
 * protocol past the last would have been declared and not listed.
 */
static void
remember_protocol(Class cls, Protocol *protocol)
{
	bool listed = protocol == NULL;

	for (unsigned i = 0; i < gProtocolCount && !listed; i++) {
		listed = gProtocols[i] == protocol;
	}
	if (!listed && gProtocolCount == gProtocolRoom) {
		const unsigned room = gProtocolRoom != 0 ? gProtocolRoom * 2 : 64;
		Protocol **more = realloc(gProtocols, room * sizeof(*more));
		if (more == NULL) {
			return;
		}
		gProtocols = more;
		gProtocolRoom = room;
	}
	if (!listed) {
		gProtocols[gProtocolCount++] = protocol;
	}
	if (protocol != NULL) {
		class_addProtocol(cls, protocol);
	}
}

/* Every protocol of this process whose name begins with `prefix`: the public
 * one and Metal's private ones of the same family (MTLCommandQueueSPI ...). */
static void
declare_family(Class cls, const char *prefix)
{
	unsigned count = 0;
	Protocol **all = objc_copyProtocolList(&count);
	size_t n = strlen(prefix);
	for (unsigned i = 0; i < count; i++) {
		const char *name = protocol_getName(all[i]);
		if (name != NULL && strncmp(name, prefix, n) == 0) {
			remember_protocol(cls, all[i]);
		}
	}
	free(all);
}

/* Exactly these protocols and their "SPI" twins, where this Metal has them
 * (a family by prefix would take MTLBufferBinding for a buffer). */
static void
declare_exact(Class cls, const char *const *names)
{
	for (unsigned i = 0; names[i] != NULL; i++) {
		char spi[96];
		remember_protocol(cls, objc_getProtocol(names[i]));
		snprintf(spi, sizeof(spi), "%sSPI", names[i]);
		remember_protocol(cls, objc_getProtocol(spi));
	}
}

/* A message the class has no method for, but one of its protocols declares:
 * the signature from the protocol, so the zero below has the right size. */
static id
object_signature(id self, SEL _cmd, SEL selector)
{
	(void)_cmd;
	for (unsigned i = 0; i < gProtocolCount; i++) {
		for (int required = 1; required >= 0; required--) {
			struct objc_method_description d = protocol_getMethodDescription(gProtocols[i], selector, required, true);
			if (d.name != NULL && d.types != NULL) {
				return ((id (*)(id, SEL, const char *))objc_msgSend)((id)objc_getClass("NSMethodSignature"),
				    S("signatureWithObjCTypes:"), d.types);
			}
		}
	}
	struct objc_super sup = { self, class_getSuperclass(object_getClass(self)) };
	return ((id (*)(struct objc_super *, SEL, SEL))objc_msgSendSuper)(&sup, S("methodSignatureForSelector:"),
	    selector);
}

#define SEEN_MAX 512
static SEL seen[SEEN_MAX];
static unsigned seen_count;
static pthread_mutex_t seen_lock = PTHREAD_MUTEX_INITIALIZER;

static bool
first_time(SEL selector)
{
	pthread_mutex_lock(&seen_lock);
	bool first = seen_count < SEEN_MAX;     /* full: nothing more is said, rather than everything each time */
	for (unsigned i = 0; i < seen_count; i++) {
		if (seen[i] == selector) {
			first = false;
			break;
		}
	}
	if (first) {
		seen[seen_count++] = selector;
	}
	pthread_mutex_unlock(&seen_lock);
	return first;
}

static void
object_forward(id self, SEL _cmd, id invocation)
{
	(void)_cmd;
	SEL selector = ((SEL (*)(id, SEL))objc_msgSend)(invocation, S("selector"));
	id signature = msg(invocation, "methodSignature");
	unsigned long length = msg_u(signature, "methodReturnLength");
	if (first_time(selector)) {
		const char *type = ((const char *(*)(id, SEL))objc_msgSend)(signature, S("methodReturnType"));
		say("%s asked -%s, not implemented: zero (%lu bytes, %s)", class_getName(object_getClass(self)),
		    sel_getName(selector), length, type != NULL ? type : "?");
	}
	if (length != 0) {
		void *zero = calloc(1, length);
		if (zero != NULL) {
			((void (*)(id, SEL, void *))objc_msgSend)(invocation, S("setReturnValue:"), zero);
			free(zero);
		}
	}
}

/* ---- per-object state: one ivar, _b2l, pointing at a C structure ---- */

struct base {
	id label;
	id heap;                        /* round 144: the MTLHeap it was made from, retained (heap_charge) */
	_Atomic unsigned long heap_bytes;       /* what it takes of that heap */
};

/*
 * Round 144: every message to an object of ours comes here, some thousands a
 * frame, and class_getInstanceVariable looks the name up under the lock of the
 * whole Objective-C runtime. The classes of ours met so far are kept, each
 * with its ivar's offset in the low 16 bits; others' take the long way.
 */
#define MET_CLASSES 128u
static void **
slot_of(id self)
{
	static _Atomic uint64_t met[MET_CLASSES];
	if (self == nil) {
		return NULL;
	}
	Class cls = object_getClass(self);
	const uint64_t key = (uint64_t)(uintptr_t)cls << 16;
	unsigned at = (unsigned)((uintptr_t)cls >> 4 ^ (uintptr_t)cls >> 11) % MET_CLASSES;
	for (unsigned i = 0; i < MET_CLASSES; i++, at = (at + 1) % MET_CLASSES) {
		const uint64_t entry = atomic_load_explicit(&met[at], memory_order_relaxed);
		if (entry == 0) {
			break;
		}
		if ((entry & ~0xffffull) == key) {
			return (void **)((char *)self + (entry & 0xffff));
		}
	}
	Ivar ivar = class_getInstanceVariable(cls, "_b2l");
	if (ivar == NULL) {
		return NULL;
	}
	const ptrdiff_t offset = ivar_getOffset(ivar);
	if (offset > 0 && offset <= 0xffff && strncmp(class_getName(cls), "B2LMetal", 8) == 0) {
		uint64_t none = 0;      /* taken by another thread meanwhile: the next message tries again */
		atomic_compare_exchange_strong(&met[at], &none, key | (uint64_t)offset);
	}
	return (void **)((char *)self + offset);
}

static void *
state_of(id self)
{
	void **slot = slot_of(self);
	return slot != NULL ? *slot : NULL;
}

/* An object of ours (class_createInstance: +1, no -init) holding `state`. */
static id
make_object(Class cls, void *state)
{
	if (cls == Nil || state == NULL) {
		return nil;
	}
	id o = class_createInstance(cls, 0);
	void **slot = slot_of(o);
	if (o == nil || slot == NULL) {
		return nil;
	}
	*slot = state;
	return o;
}

static id
object_device(id self, SEL _cmd)
{
	(void)self;
	(void)_cmd;
	return gDevice;
}

static id
object_label(id self, SEL _cmd)
{
	(void)_cmd;
	struct base *b = state_of(self);
	return b != NULL ? b->label : nil;
}

static void
object_set_label(id self, SEL _cmd, id label)
{
	(void)_cmd;
	struct base *b = state_of(self);
	if (b == NULL) {
		return;
	}
	id old = b->label;
	b->label = label != nil ? msg(label, "copy") : nil;
	if (old != nil) {
		objc_release(old);
	}
}

static void
object_nothing(id self, SEL _cmd)
{
	(void)self;
	(void)_cmd;
}

static void
object_nothing_id(id self, SEL _cmd, id value)
{
	(void)self;
	(void)_cmd;
	(void)value;
}

static bool
object_no(id self, SEL _cmd)
{
	(void)self;
	(void)_cmd;
	return false;
}

static bool
object_yes(id self, SEL _cmd)
{
	(void)self;
	(void)_cmd;
	return true;
}

static id
object_nil(id self, SEL _cmd)
{
	(void)self;
	(void)_cmd;
	return nil;
}

static id
object_nil_id(id self, SEL _cmd, id value)
{
	(void)self;
	(void)_cmd;
	(void)value;
	return nil;
}

static bool
object_no_id(id self, SEL _cmd, id value)
{
	(void)self;
	(void)_cmd;
	(void)value;
	return false;
}

static unsigned long
object_zero(id self, SEL _cmd)
{
	(void)self;
	(void)_cmd;
	return 0;
}

static unsigned long
object_tracked(id self, SEL _cmd)
{
	(void)self;
	(void)_cmd;
	return 2;                       /* MTLHazardTrackingModeTracked */
}

static unsigned long
object_non_volatile(id self, SEL _cmd, unsigned long state)
{
	(void)self;
	(void)_cmd;
	(void)state;
	return 2;                       /* MTLPurgeableStateNonVolatile */
}

/*
 * Round 179: whose memory it is (WebKit's GPU process, of every texture of a web page: the page's own process is to be charged with
 * it). Our kernel's objects belong to the process that made them and cannot be given to another. ANGLE logs the refusal and
 * goes on; zero, which the missing method answered, says it was done.
 */
static int
object_owner_with_identity(id self, SEL _cmd, unsigned identity)
{
	(void)self;
	(void)_cmd;
	(void)identity;
	return KERN_NOT_SUPPORTED;
}

static uint64_t
object_resource_id(id self, SEL _cmd)
{
	(void)_cmd;
	return (uint64_t)(uintptr_t)state_of(self);
}

/* A class of ours on NSObject with the _b2l slot, the given protocols, the
 * label, device and forwarding methods; the caller adds the rest and
 * registers it. */
static Class
object_class(const char *name, const char *const *protocols)
{
	if (objc_getClass(name) != Nil) {
		return Nil;
	}
	Class cls = objc_allocateClassPair(objc_getClass("NSObject"), name, 0);
	if (cls == Nil) {
		say("could not make the class %s", name);
		return Nil;
	}
	class_addIvar(cls, "_b2l", sizeof(void *), 3, "^v");
	declare_exact(cls, protocols);
	class_addMethod(cls, S("device"), (IMP)object_device, "@@:");
	class_addMethod(cls, S("label"), (IMP)object_label, "@@:");
	class_addMethod(cls, S("setLabel:"), (IMP)object_set_label, "v@:@");
	/* Round 143: who asks for memory or work on another's behalf, for the
	 * account of what each process uses; which copy protection it is under
	 * (none here); its number in a trace: not two alike. */
	class_addMethod(cls, S("setResponsibleProcess:"), (IMP)object_nothing_id, "v@:i");
	class_addMethod(cls, S("protectionOptions"), (IMP)object_zero, "Q@:");
	class_addMethod(cls, S("setProtectionOptions:"), (IMP)object_nothing_id, "v@:Q");
	class_addMethod(cls, S("globalTraceObjectID"), (IMP)object_resource_id, "Q@:");
	class_addMethod(cls, S("methodSignatureForSelector:"), (IMP)object_signature, "@@::");
	class_addMethod(cls, S("forwardInvocation:"), (IMP)object_forward, "v@:@");
	return cls;
}

static void heap_give_back(struct base *b);

/* -dealloc: the state's own parts by `release`, the label, the state, then
 * NSObject's -dealloc. */
static void
dealloc_with(id self, void (*release)(void *))
{
	void **slot = slot_of(self);
	if (slot != NULL && *slot != NULL) {
		struct base *b = *slot;
		if (release != NULL) {
			release(b);
		}
		if (b->label != nil) {
			objc_release(b->label);
		}
		if (b->heap != nil) {
			heap_give_back(b);
			objc_release(b->heap);
		}
		free(b);
		*slot = NULL;
	}
	struct objc_super sup = { self, objc_getClass("NSObject") };
	((void (*)(struct objc_super *, SEL))objc_msgSendSuper)(&sup, S("dealloc"));
}

/* ---- libb2l-mesa ---- */

static const struct b2l_mtl_api *mtl;
static struct b2l_mtl_device *mdev;

/* Round 104: one word of the boot arguments, "name=value" (name with '='). */
static bool
boot_arg_word(const char *name, char *out, size_t size)
{
	char args[2048];
	size_t got = sizeof(args) - 1;
	if (size == 0 || sysctlbyname("kern.bootargs", args, &got, NULL, 0) != 0) {
		return false;
	}
	args[got < sizeof(args) ? got : sizeof(args) - 1] = 0;
	const size_t n = strlen(name);
	for (const char *p = args; *p != 0;) {
		while (*p == ' ') {
			p++;
		}
		if (strncmp(p, name, n) == 0) {
			size_t k = 0;
			for (p += n; *p != 0 && *p != ' ' && k + 1 < size; p++) {
				out[k++] = *p;
			}
			out[k] = 0;
			return k > 0;
		}
		const char *end = strchr(p, ' ');
		if (end == NULL) {
			break;
		}
		p = end;
	}
	return false;
}

static void
mesa_open(void)
{
#ifdef B2L_MESA_LIBRARY
	uint64_t t0 = now_us();
	/* Round 104, a test: b2l_nodemote=FUNCTION keeps that function's
	 * fragments (the translator skips its discards; air_intrinsics.c). */
	char keep[64];
	if (boot_arg_word("b2l_nodemote=", keep, sizeof(keep))) {
		setenv("B2L_AIR_NODEMOTE", keep, 1);
		say("b2l_nodemote: %s is translated without its discards (a test)", keep);
	}
	/* Round 174, two trials, off unless asked for: b2l_idvs=1, positions shaded first and the rest only for what is seen (patch_pan_shader_idvs.py);
	 * b2l_tiler_barrier=0, a tiler job waits for its own vertex job and not for all before it (patch_pan_jm_barrier.py). Both ways were left
	 * at boots 44 and 49 for triangles that got lost; boot 54 found why (the GPU's pages were not shareable) and nobody tried again. */
	if (boot_arg_word("b2l_idvs=", keep, sizeof(keep)) && keep[0] == '1') {
		setenv("B2L_IDVS", "1", 1);
	}
	if (boot_arg_word("b2l_tiler_barrier=", keep, sizeof(keep)) && keep[0] == '0') {
		setenv("B2L_NO_TILER_BARRIER", "1", 1);
	}
	void *mesa = dlopen(B2L_MESA_LIBRARY, RTLD_NOW | RTLD_LOCAL);
	const struct b2l_mtl_api *(*table)(uint32_t) =
	    mesa != NULL ? (const struct b2l_mtl_api *(*)(uint32_t))dlsym(mesa, "b2l_mtl_api") : NULL;
	mtl = table != NULL ? table(B2L_MTL_API_VERSION) : NULL;
	if (mtl == NULL) {
		const char *error = dlerror();
		say("%s: %s; the device has no GPU objects", B2L_MESA_LIBRARY,
		    mesa == NULL ? (error != NULL ? error : "not loaded") :
		    table == NULL ? "no b2l_mtl_api" : "another API version");
		return;
	}
	char why[160] = "";
	mdev = mtl->device_open(why, sizeof(why));
	const uint64_t took = (now_us() - t0) / 1000;
	if (mdev == NULL || took >= 1000 || trace_wanted()) {
		say("libb2l-mesa %s in %llu ms", mdev != NULL ? "opened, Panfrost device ready" : why, (unsigned long long)took);
	}
#else
	say("built without the Mesa library: the device has no GPU objects");
#endif
}

static bool
gpu_ready(const char *what)
{
	if (mtl != NULL && mdev != NULL) {
		return true;
	}
	if (first_time(S(what))) {
		say("%s: no Panfrost device, nil", what);
	}
	return false;
}

/* ---- buffers ---- */

struct buffer_state {
	struct base b;
	struct b2l_mtl_buffer *mb;
	uint64_t length;
	unsigned long options;
};

static void
buffer_free(void *p)
{
	struct buffer_state *s = p;
	if (s->mb != NULL) {
		mtl->buffer_release(s->mb);
	}
}

static void
buffer_dealloc(id self, SEL _cmd)
{
	(void)_cmd;
	dealloc_with(self, buffer_free);
}

/* shared (round 116, API version 6): bytes is the contents, with no GPU copy until the GPU uses it as a buffer. */
static id
buffer_make_as(unsigned long length, const void *bytes, unsigned long options, const char *what, bool shared)
{
	if (!gpu_ready(what)) {
		return nil;
	}
	char why[160] = "";
	struct b2l_mtl_buffer *mb = shared ? mtl->buffer_new_shared(mdev, length, bytes, why, sizeof(why)) :
	    mtl->buffer_new(mdev, length, bytes, why, sizeof(why));
	if (mb == NULL) {
		say("%s %lu bytes: %s", what, length, why);
		return nil;
	}
	struct buffer_state *s = calloc(1, sizeof(*s));
	if (s == NULL) {
		mtl->buffer_release(mb);
		return nil;
	}
	s->mb = mb;
	s->length = length;
	s->options = options;
	id o = make_object(gBufferClass, s);
	if (o == nil) {
		mtl->buffer_release(mb);
		free(s);
	}
	return o;
}

static id
buffer_make(unsigned long length, const void *bytes, unsigned long options, const char *what)
{
	return buffer_make_as(length, bytes, options, what, false);
}

static id
device_new_buffer(id self, SEL _cmd, unsigned long length, unsigned long options)
{
	(void)self;
	(void)_cmd;
	return buffer_make(length, NULL, options, "newBufferWithLength:options:");
}

static id
device_new_buffer_bytes(id self, SEL _cmd, const void *bytes, unsigned long length, unsigned long options)
{
	(void)self;
	(void)_cmd;
	return buffer_make(length, bytes, options, "newBufferWithBytes:length:options:");
}

/* The GPU cannot map the caller's memory here: the bytes are copied, and the
 * deallocator is called when the buffer goes. Boot 99: with libb2l-mesa's API
 * version 5 the caller's memory is the buffer's contents, and the GPU's copy
 * follows it at each command buffer (b2l_mtl.c, buffer_share): Core
 * Animation's images from other processes showed streaks and stale text
 * when only the first copy was ever seen. Round 116 (boot 115): with version 6
 * the GPU copy is made only when the GPU uses the buffer as one; Core
 * Animation's images (a linear texture on each) never are, and their copies
 * held about 200 MB of the GPU's memory when it ran out (buffer_new_shared). */
/* Round 144: the caller's memory is given back when the last user of the
 * buffer is gone (buffer_on_release), not with the object: a texture made on
 * it, or a command buffer in progress, went on reading memory already freed. */
struct nocopy {
	void (^deallocator)(void *, unsigned long);
	void *bytes;
	unsigned long length;
};

static void
nocopy_over(void *context)
{
	struct nocopy *n = context;
	n->deallocator(n->bytes, n->length);
	Block_release(n->deallocator);
	free(n);
}

static id
device_new_buffer_nocopy(id self, SEL _cmd, void *bytes, unsigned long length, unsigned long options,
    void (^deallocator)(void *, unsigned long))
{
	(void)self;
	if (!gpu_ready("newBufferWithBytesNoCopy:length:options:deallocator:")) {
		return nil;
	}
	struct nocopy *over = deallocator != NULL ? calloc(1, sizeof(*over)) : NULL;
	if (deallocator != NULL && over == NULL) {
		return nil;
	}
	const bool shared = mtl->version >= 5, lazy = mtl->version >= 6 && bytes != NULL;
	if (trace_wanted() && first_time(_cmd)) {
		say("newBufferWithBytesNoCopy: %s", lazy ? "the caller's memory is the contents; a GPU copy only when the "
		    "GPU uses it as a buffer" : shared ? "the caller's memory is the contents; the GPU copy follows it "
		    "at each command buffer" : "copied, not shared (libb2l-mesa older than API version 5)");
	}
	id o = buffer_make_as(length, bytes, options, "newBufferWithBytesNoCopy:length:options:deallocator:", lazy);
	struct buffer_state *s = state_of(o);
	if (s != NULL && shared && !lazy && bytes != NULL) {
		mtl->buffer_share(s->mb, bytes);
	}
	if (s != NULL && over != NULL) {
		*over = (struct nocopy){ Block_copy(deallocator), bytes, length };
		mtl->buffer_on_release(s->mb, nocopy_over, over);
	} else {
		free(over);
	}
	return o;
}

/*
 * Round 179: a buffer over an IOSurface's memory, which 25 of iOS's own parts ask for (Core ML's and MPSGraph's pictures, the
 * camera's and the videos' steps) and nobody answered. Its contents are the surface's, from the first byte of it, as Metal's.
 * The GPU gets a copy, as of the memory of newBufferWithBytesNoCopy:; that textures write the same surface is the library's to
 * know (buffer_on_surface).
 */
static void
surface_over(void *surface)
{
	CFRelease(surface);
}

static id
device_new_buffer_iosurface(id self, SEL _cmd, IOSurfaceRef surface)
{
	(void)self;
	if (!gpu_ready("newBufferWithIOSurface:")) {
		return nil;
	}
	const uint8_t *start = surface != NULL ? b2l_surface_start(surface) : NULL;
	const size_t length = surface != NULL ? IOSurfaceGetAllocSize(surface) : 0;
	if (start == NULL || length == 0) {
		say("newBufferWithIOSurface:%u: %s", surface != NULL ? IOSurfaceGetID(surface) : 0,
		    surface != NULL ? "its memory is not in this process" : "no surface");
		return nil;
	}
	id o = buffer_make_as(length, start, 0, "newBufferWithIOSurface:", true);
	struct buffer_state *s = state_of(o);
	if (s != NULL) {
		mtl->buffer_on_surface(s->mb);
		mtl->buffer_on_release(s->mb, surface_over, (void *)CFRetain(surface));
		if (trace_wanted() && first_time(_cmd)) {
			say("newBufferWithIOSurface:%u: %zu bytes", IOSurfaceGetID(surface), length);
		}
	}
	return o;
}

/* MTLBufferDescriptor: one of the four above, by what it holds. A place of its own in the GPU's addresses, or pages that come
 * later, are not to be had here. */
static id
device_new_buffer_descriptor(id self, SEL _cmd, id d)
{
	const unsigned long length = msg_u(d, "length"), options = msg_u(d, "resourceOptions");
	IOSurfaceRef surface = (IOSurfaceRef)(void *)msg(d, "iosurface");
	void *bytes = (void *)msg(d, "contents");
	if (msg_u(d, "pinnedGPUAddress") != 0 || msg_u(d, "parentGPUAddress") != 0 || msg_u(d, "placementSparsePageSize") != 0) {
		say("newBufferWithDescriptor: %lu bytes at an address of the caller's, or sparse: nil", length);
		return nil;
	}
	if (surface != NULL) {
		return device_new_buffer_iosurface(self, _cmd, surface);
	}
	if (bytes == NULL) {
		return device_new_buffer(self, _cmd, length, options);
	}
	if (msg_b(d, "noCopy")) {
		return device_new_buffer_nocopy(self, _cmd, bytes, length, options,
		    (void (^)(void *, unsigned long))(void *)msg(d, "deallocator"));
	}
	return device_new_buffer_bytes(self, _cmd, bytes, length, options);
}

static void *
buffer_contents(id self, SEL _cmd)
{
	(void)_cmd;
	struct buffer_state *s = state_of(self);
	return s != NULL ? mtl->buffer_contents(s->mb) : NULL;
}

static unsigned long
buffer_length(id self, SEL _cmd)
{
	(void)_cmd;
	struct buffer_state *s = state_of(self);
	return s != NULL ? (unsigned long)s->length : 0;
}

static unsigned long
buffer_options(id self, SEL _cmd)
{
	(void)_cmd;
	struct buffer_state *s = state_of(self);
	return s != NULL ? s->options : 0;
}

static unsigned long
buffer_storage_mode(id self, SEL _cmd)
{
	return (buffer_options(self, _cmd) >> 4) & 0xf;
}

static unsigned long
buffer_cache_mode(id self, SEL _cmd)
{
	return buffer_options(self, _cmd) & 0xf;
}

static unsigned long
buffer_hazard_mode(id self, SEL _cmd)
{
	unsigned long mode = (buffer_options(self, _cmd) >> 8) & 0x3;
	return mode != 0 ? mode : 2;    /* MTLHazardTrackingModeTracked */
}

static unsigned long
buffer_allocated_size(id self, SEL _cmd)
{
	return (buffer_length(self, _cmd) + 4095) & ~4095ul;
}

static void
buffer_did_modify(id self, SEL _cmd, CFRange range)
{
	(void)self;
	(void)_cmd;
	(void)range;                    /* the mapping is coherent */
}

static uint64_t
buffer_gpu_address(id self, SEL _cmd)
{
	(void)_cmd;
	struct buffer_state *s = state_of(self);
	return s != NULL && s->mb != NULL ? mtl->buffer_address(s->mb) : 0;
}

static struct b2l_mtl_buffer *
mesa_buffer(id buffer)
{
	return buffer != nil && object_getClass(buffer) == gBufferClass ?
	    ((struct buffer_state *)state_of(buffer))->mb : NULL;
}

/* ---- textures ---- */

/*
 * Round 121 (boot 120): iOS 27's Core Animation keeps hundreds of megabytes of
 * layers it has drawn, as an iPhone has room for, and lets them go when told
 * to. Past MEMORY_HIGH backboardd asks its own render server to (the call
 * Apple's tools use, CARenderServerPurgeServer, 0 = this one), from another
 * thread, at most every 20 seconds, and the log says how much it gave back.
 * Below it nothing changes.
 */
#define MEMORY_HIGH (1408ull << 20)

static void
memory_purge(void *unused)
{
	(void)unused;
	void (*purge)(mach_port_t) = (void (*)(mach_port_t))dlsym(RTLD_DEFAULT, "CARenderServerPurgeServer");
	const uint64_t before = mtl->alive_bytes(), t0 = now_us();
	if (purge != NULL) {
		purge(MACH_PORT_NULL);
	}
	const uint64_t took = now_us() - t0;
	usleep(1000000);
	say("memory: %llu MB of textures and buffers alive; Core Animation %s; %llu MB a second later",
	    (unsigned long long)(before >> 20), purge != NULL ? "asked to let go of what it keeps" :
	    "has no CARenderServerPurgeServer", (unsigned long long)(mtl->alive_bytes() >> 20));
	if (took > 1000000) {
		say("memory: the purge itself took %llu ms", (unsigned long long)(took / 1000));
	}
}

static void
memory_watch(void)
{
	static uint64_t last;
	static int ours = -1;
	if (mtl->version < 7 || mtl->alive_bytes() < MEMORY_HIGH) {
		return;
	}
	if (ours < 0) {
		ours = strcmp(getprogname(), "backboardd") == 0;
	}
	const uint64_t now = now_us();
	uint64_t then = __atomic_load_n(&last, __ATOMIC_RELAXED);
	if (!ours || (then != 0 && now - then < 20000000) ||
	    !__atomic_compare_exchange_n(&last, &then, now, false, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {
		return;
	}
	dispatch_async_f(dispatch_get_global_queue(QOS_CLASS_DEFAULT, 0), NULL, memory_purge);
}

struct texture_state {
	struct base b;
	struct b2l_mtl_texture *mt;
	struct b2l_mtl_texture_desc desc;
	IOSurfaceRef surface;
	uint32_t plane;
	unsigned long options;
	id parent;                      /* a view's texture, retained */
	unsigned long parent_level, parent_slice;
	void (^deallocator)(void *, unsigned long);     /* newTextureWithBytesNoCopy */
	void *nocopy;
	unsigned long nocopy_length;
	id on_buffer;                   /* round 179: the buffer it is a texture on, retained, and where */
	unsigned long buffer_offset, buffer_row;
};

static void
texture_free(void *p)
{
	struct texture_state *s = p;
	if (s->mt != NULL) {
		mtl->texture_release(s->mt);
	}
	if (s->surface != NULL) {
		CFRelease(s->surface);
	}
	if (s->parent != nil) {
		objc_release(s->parent);
	}
	if (s->on_buffer != nil) {
		objc_release(s->on_buffer);
	}
	if (s->deallocator != NULL) {
		s->deallocator(s->nocopy, s->nocopy_length);
		Block_release(s->deallocator);
	}
}

static void
texture_set_label(id self, SEL _cmd, id label)
{
	object_set_label(self, _cmd, label);
	struct texture_state *s = state_of(self);
	if (s != NULL && s->mt != NULL && mtl->version >= 7) {
		char text[256] = "";    /* what does not fit gives an empty string */
		mtl->texture_label(s->mt, cstring(label, text, sizeof(text)));
	}
}

static void
texture_dealloc(id self, SEL _cmd)
{
	(void)_cmd;
	dealloc_with(self, texture_free);
}

static void
texture_desc_of(id d, struct b2l_mtl_texture_desc *out)
{
	memset(out, 0, sizeof(*out));
	out->type = (uint32_t)msg_u(d, "textureType");
	out->pixel_format = (uint32_t)msg_u(d, "pixelFormat");
	out->width = (uint32_t)msg_u(d, "width");
	out->height = (uint32_t)msg_u(d, "height");
	out->depth = (uint32_t)msg_u(d, "depth");
	out->mip_levels = (uint32_t)msg_u(d, "mipmapLevelCount");
	out->array_length = (uint32_t)msg_u(d, "arrayLength");
	out->sample_count = (uint32_t)msg_u(d, "sampleCount");
	out->usage = (uint32_t)msg_u(d, "usage");
	out->storage_mode = (uint32_t)msg_u(d, "storageMode");
	/* Round 136: quarter turns, for a texture over a surface shown on its side (b2l_turn.h). */
	out->rotation = responds(d, "rotation") ? (uint32_t)msg_u(d, "rotation") : 0;
	/* Round 130: the descriptor's swizzle (b2l_mtl.h). Four bytes in a register, red in the lowest. */
	if (responds(d, "swizzle")) {
		out->swizzle = (uint32_t)msg_u(d, "swizzle");
		static unsigned said;
		if (b2l_mtl_swizzle_over(0, out->swizzle) != B2L_MTL_SWIZZLE_IDENTITY &&
		    __atomic_fetch_add(&said, 1, __ATOMIC_RELAXED) < 6) {
			say("texture %ux%u format %u made with a swizzle: red %u green %u blue %u alpha %u (0 zero, 1 one, 2 red ... 5 alpha)",
			    out->width, out->height, out->pixel_format, out->swizzle & 0xff, out->swizzle >> 8 & 0xff,
			    out->swizzle >> 16 & 0xff, out->swizzle >> 24);
		}
	}
}

static id
texture_wrap(struct b2l_mtl_texture *mt, const struct b2l_mtl_texture_desc *desc, IOSurfaceRef surface,
    uint32_t plane, unsigned long options)
{
	struct texture_state *s = calloc(1, sizeof(*s));
	if (s == NULL) {
		mtl->texture_release(mt);
		return nil;
	}
	s->mt = mt;
	s->desc = *desc;
	s->surface = surface != NULL ? (IOSurfaceRef)CFRetain(surface) : NULL;
	s->plane = plane;
	s->options = options;
	id o = make_object(gTextureClass, s);
	if (o == nil) {
		texture_free(s);
		free(s);
	}
	return o;
}

static id
device_new_texture(id self, SEL _cmd, id descriptor)
{
	(void)self;
	(void)_cmd;
	if (!gpu_ready("newTextureWithDescriptor:")) {
		return nil;
	}
	struct b2l_mtl_texture_desc desc;
	texture_desc_of(descriptor, &desc);
	char why[160] = "";
	memory_watch();
	struct b2l_mtl_texture *mt = mtl->texture_new(mdev, &desc, why, sizeof(why));
	if (mt == NULL) {
		say("newTextureWithDescriptor: %ux%u format %u type %u: %s", desc.width, desc.height, desc.pixel_format,
		    desc.type, why);
		return nil;
	}
	return texture_wrap(mt, &desc, NULL, 0, msg_u(descriptor, "resourceOptions"));
}

static id
device_new_texture_iosurface(id self, SEL _cmd, id descriptor, IOSurfaceRef surface, unsigned long plane)
{
	(void)self;
	(void)_cmd;
	if (!gpu_ready("newTextureWithDescriptor:iosurface:plane:")) {
		return nil;
	}
	struct b2l_mtl_texture_desc desc;
	texture_desc_of(descriptor, &desc);
	char why[160] = "";
	struct b2l_mtl_texture *mt = mtl->texture_from_iosurface(mdev, &desc, surface, (uint32_t)plane, why,
	    sizeof(why));
	if (mt == NULL) {
		say("newTextureWithDescriptor:iosurface:%u plane %lu: %s", surface != NULL ? IOSurfaceGetID(surface) : 0,
		    plane, why);
		return nil;
	}
	return texture_wrap(mt, &desc, surface, (uint32_t)plane, msg_u(descriptor, "resourceOptions"));
}

/* Round 179: one of a surface's slices (Core Video's). The base class answers this one with an exception, which ends the
 * program; a surface here has slice 0 alone. */
static id
device_new_texture_iosurface_slice(id self, SEL _cmd, id descriptor, IOSurfaceRef surface, unsigned long plane, unsigned long slice)
{
	if (slice != 0) {
		say("newTextureWithDescriptor:iosurface:%u plane %lu slice %lu: one slice only", surface != NULL ? IOSurfaceGetID(surface) : 0,
		    plane, slice);
		return nil;
	}
	return device_new_texture_iosurface(self, _cmd, descriptor, surface, plane);
}

/* M4 (boot 83): -[MTLBuffer newLinearTextureWithDescriptor:offset:bytesPerRow:
 * bytesPerImage:], which backboardd asked once and was answered nil. The
 * texture is kept in step with the buffer by libb2l-mesa (API version 4). */
static id
buffer_new_linear_texture(id self, SEL _cmd, id descriptor, unsigned long offset, unsigned long bytes_per_row,
    unsigned long bytes_per_image)
{
	(void)bytes_per_image;          /* one 2D level */
	if (!gpu_ready(sel_getName(_cmd))) {
		return nil;
	}
	struct b2l_mtl_texture_desc desc;
	texture_desc_of(descriptor, &desc);
	struct b2l_mtl_buffer *mb = mesa_buffer(self);
	char why[160] = "";
	struct b2l_mtl_texture *mt = mtl->version >= 4 && mb != NULL ?
	    mtl->texture_from_buffer(mb, &desc, offset, bytes_per_row, why, sizeof(why)) : NULL;
	if (mt == NULL) {
		say("newLinearTextureWithDescriptor: %ux%u format %u at %lu, rows of %lu bytes: %s", desc.width, desc.height,
		    desc.pixel_format, offset, bytes_per_row, mtl->version < 4 ? "libb2l-mesa older than API version 4" :
		    mb == NULL ? "not this device's buffer" : why);
		return nil;
	}
	id o = texture_wrap(mt, &desc, NULL, 0, msg_u(descriptor, "resourceOptions"));
	struct texture_state *s = state_of(o);
	if (s != NULL) {
		s->on_buffer = objc_retain(self);
		s->buffer_offset = offset;
		s->buffer_row = bytes_per_row;
	}
	return o;
}

/* The public form, which iOS 27's WidgetRenderer asks for (boot 120: answered nil). */
static id
buffer_new_texture(id self, SEL _cmd, id descriptor, unsigned long offset, unsigned long bytes_per_row)
{
	return buffer_new_linear_texture(self, _cmd, descriptor, offset, bytes_per_row, 0);
}

/* MTLRegion: an MTLOrigin and an MTLSize, NSUIntegers. */
typedef struct {
	unsigned long x, y, z;
} mtl_origin;
typedef struct {
	unsigned long width, height, depth;
} mtl_size;
typedef struct {
	mtl_origin origin;
	mtl_size size;
} mtl_region;

static struct b2l_mtl_region
region_of(mtl_origin o, mtl_size s)
{
	struct b2l_mtl_region r = {
		(uint32_t)o.x, (uint32_t)o.y, (uint32_t)o.z, (uint32_t)s.width, (uint32_t)s.height, (uint32_t)s.depth,
	};
	return r;
}

static void
texture_replace_slice(id self, SEL _cmd, mtl_region region, unsigned long level, unsigned long slice,
    const void *bytes, unsigned long bytes_per_row, unsigned long bytes_per_image)
{
	(void)_cmd;
	struct texture_state *s = state_of(self);
	if (s != NULL) {
		struct b2l_mtl_region r = region_of(region.origin, region.size);
		mtl->texture_replace(s->mt, &r, (uint32_t)level, (uint32_t)slice, bytes, bytes_per_row, bytes_per_image);
	}
}

static void
texture_replace(id self, SEL _cmd, mtl_region region, unsigned long level, const void *bytes,
    unsigned long bytes_per_row)
{
	texture_replace_slice(self, _cmd, region, level, 0, bytes, bytes_per_row, 0);
}

static void
texture_get_slice(id self, SEL _cmd, void *bytes, unsigned long bytes_per_row, unsigned long bytes_per_image,
    mtl_region region, unsigned long level, unsigned long slice)
{
	(void)_cmd;
	struct texture_state *s = state_of(self);
	if (s != NULL) {
		struct b2l_mtl_region r = region_of(region.origin, region.size);
		mtl->texture_get(s->mt, &r, (uint32_t)level, (uint32_t)slice, bytes, bytes_per_row, bytes_per_image);
	}
}

static void
texture_get(id self, SEL _cmd, void *bytes, unsigned long bytes_per_row, mtl_region region, unsigned long level)
{
	texture_get_slice(self, _cmd, bytes, bytes_per_row, 0, region, level, 0);
}

#define TEXTURE_FIELD(fn, field)                                  \
	static unsigned long fn(id self, SEL _cmd)                \
	{                                                         \
		(void)_cmd;                                       \
		struct texture_state *s = state_of(self);         \
		return s != NULL ? (unsigned long)(field) : 0;    \
	}
TEXTURE_FIELD(texture_type, s->desc.type)
TEXTURE_FIELD(texture_pixel_format, s->desc.pixel_format)
TEXTURE_FIELD(texture_width, s->desc.width)
TEXTURE_FIELD(texture_height, ONE(s->desc.height))
TEXTURE_FIELD(texture_depth, ONE(s->desc.depth))
TEXTURE_FIELD(texture_levels, ONE(s->desc.mip_levels))
TEXTURE_FIELD(texture_array_length, ONE(s->desc.array_length))
TEXTURE_FIELD(texture_sample_count, ONE(s->desc.sample_count))
TEXTURE_FIELD(texture_usage, s->desc.usage)
TEXTURE_FIELD(texture_storage_mode, s->desc.storage_mode)
TEXTURE_FIELD(texture_plane, s->plane)
TEXTURE_FIELD(texture_rotation, s->desc.rotation)
TEXTURE_FIELD(texture_options, s->options)
TEXTURE_FIELD(texture_buffer_offset, s->buffer_offset)
TEXTURE_FIELD(texture_buffer_row, s->buffer_row)
TEXTURE_FIELD(texture_allocated_size, mtl->texture_allocated_size(s->mt))

static IOSurfaceRef
texture_iosurface(id self, SEL _cmd)
{
	(void)_cmd;
	struct texture_state *s = state_of(self);
	return s != NULL ? s->surface : NULL;
}

/* MTLTextureSwizzleChannels: red, green, blue, alpha (2, 3, 4, 5) when none was given. */
static uint32_t
texture_swizzle(id self, SEL _cmd)
{
	(void)_cmd;
	struct texture_state *s = state_of(self);
	return b2l_mtl_swizzle_over(0, s != NULL ? s->desc.swizzle : 0);
}

static struct b2l_mtl_texture *
mesa_texture(id texture)
{
	return texture != nil && object_getClass(texture) == gTextureClass ?
	    ((struct texture_state *)state_of(texture))->mt : NULL;
}


/* What an argument buffer keeps of a texture (round 143): the same as the argument encoder writes. */
static uint64_t
texture_resource_id(id self, SEL _cmd)
{
	(void)_cmd;
	struct texture_state *s = state_of(self);
	return s != NULL && s->mt != NULL ? mtl->texture_handle(s->mt) : 0;
}

/* newTextureViewWithPixelFormat:[textureType:levels:slices:[swizzle:]]: the
 * same memory read as another format of the same size per pixel, over a
 * range of levels and slices, with a swizzle (round 130; 0: none given)
 * taken over the texture's own. */
static id
texture_view_make(id self, SEL _cmd, unsigned long format, unsigned long type, CFRange levels, CFRange slices,
    uint32_t swizzle)
{
	struct texture_state *s = state_of(self);
	if (s == NULL) {
		return nil;
	}
	char why[160] = "";
	struct b2l_mtl_texture *mt = mtl->texture_view_new(s->mt, (uint32_t)format, (uint32_t)type,
	    (uint32_t)levels.location, (uint32_t)levels.length, (uint32_t)slices.location, (uint32_t)slices.length,
	    swizzle, why, sizeof(why));
	if (mt == NULL) {
		say("-%s: %s", sel_getName(_cmd), why);
		return nil;
	}
	struct b2l_mtl_texture_desc desc = s->desc;
	desc.pixel_format = (uint32_t)format;
	desc.type = (uint32_t)type;
	desc.mip_levels = (uint32_t)levels.length;
	desc.array_length = (uint32_t)slices.length;
	desc.swizzle = b2l_mtl_swizzle_over(s->desc.swizzle, swizzle);
	id view = texture_wrap(mt, &desc, s->surface, s->plane, s->options);
	struct texture_state *v = state_of(view);
	if (v != NULL) {
		v->parent = objc_retain(self);
		v->parent_level = (unsigned long)levels.location;
		v->parent_slice = (unsigned long)slices.location;
	}
	return view;
}

static id
texture_view_format(id self, SEL _cmd, unsigned long format)
{
	struct texture_state *s = state_of(self);
	if (s == NULL) {
		return nil;
	}
	CFRange levels = { 0, (CFIndex)ONE(s->desc.mip_levels) };
	CFRange slices = { 0, (CFIndex)(s->desc.type == 5 ? 6 : s->desc.type == 6 ? 6 * ONE(s->desc.array_length) :
	    ONE(s->desc.array_length)) };
	return texture_view_make(self, _cmd, format, s->desc.type, levels, slices, 0);
}

static id
texture_view_range(id self, SEL _cmd, unsigned long format, unsigned long type, CFRange levels, CFRange slices)
{
	return texture_view_make(self, _cmd, format, type, levels, slices, 0);
}

static id
texture_view_swizzle(id self, SEL _cmd, unsigned long format, unsigned long type, CFRange levels, CFRange slices,
    uint32_t swizzle)
{
	static unsigned said;
	if (b2l_mtl_swizzle_over(0, swizzle) != B2L_MTL_SWIZZLE_IDENTITY && __atomic_fetch_add(&said, 1, __ATOMIC_RELAXED) < 6) {
		say("texture view of format %lu made with a swizzle: red %u green %u blue %u alpha %u", format, swizzle & 0xff,
		    swizzle >> 8 & 0xff, swizzle >> 16 & 0xff, swizzle >> 24);
	}
	return texture_view_make(self, _cmd, format, type, levels, slices, swizzle);
}

static id
texture_on_buffer(id self, SEL _cmd)
{
	(void)_cmd;
	struct texture_state *s = state_of(self);
	return s != NULL ? s->on_buffer : nil;
}

static id
texture_parent(id self, SEL _cmd)
{
	(void)_cmd;
	struct texture_state *s = state_of(self);
	return s != NULL ? s->parent : nil;
}

static unsigned long
texture_parent_level(id self, SEL _cmd)
{
	(void)_cmd;
	struct texture_state *s = state_of(self);
	return s != NULL ? s->parent_level : 0;
}

static unsigned long
texture_parent_slice(id self, SEL _cmd)
{
	(void)_cmd;
	struct texture_state *s = state_of(self);
	return s != NULL ? s->parent_slice : 0;
}

/*
 * Round 142: a texture as it lies in memory, "texture memory" (MTLTextureLayout).
 *
 * iOS believes this GPU reads ASTC and keeps its big still pictures, the
 * wallpapers and their snapshots first, as files already in the GPU's own order
 * of blocks. The order here is the plainest: the blocks of a row side by side,
 * the rows one after the other with nothing between them, then the next level.
 * It is the order a program that was shown no device leaves in such a file, as
 * it finds nobody to reorder the blocks and stores them as they are; its mark is
 * then zero, and so is ours. So a file made by either is read by both.
 */

/* b2l_texture_memory (tests/test_texture_memory.py) */
struct format_block {
	uint32_t width, height, bytes;
};

/* The block of an MTLPixelFormat; bytes 0 for one not told here. */
static struct format_block
format_block(uint32_t format)
{
	static const uint8_t astc[15][2] = { { 4, 4 }, { 5, 4 }, { 5, 5 }, { 6, 5 }, { 6, 6 }, { 0, 0 }, { 8, 5 }, { 8, 6 },
	    { 8, 8 }, { 10, 5 }, { 10, 6 }, { 10, 8 }, { 10, 10 }, { 12, 10 }, { 12, 12 } };
	const struct format_block none = { 1, 1, 0 };
	/* sRGB from 186, plain from 204, HDR from 222: the same order in each */
	if (format >= 186 && format <= 236 && (format - 186) % 18 < 15) {
		const uint8_t *b = astc[(format - 186) % 18];
		return b[0] != 0 ? (struct format_block){ b[0], b[1], 16 } : none;
	}
	switch (format) {
	case 170: case 172: case 180: case 181: case 182: case 183:             /* EAC R11, ETC2 RGB8 and RGB8A1 */
		return (struct format_block){ 4, 4, 8 };
	case 174: case 176: case 178: case 179:                                 /* EAC RG11 and RGBA8 */
		return (struct format_block){ 4, 4, 16 };
	case 1: case 10: case 11: case 12: case 13: case 14:                    /* A8, R8 */
		return (struct format_block){ 1, 1, 1 };
	case 20: case 22: case 23: case 24: case 25:                            /* R16 */
	case 30: case 31: case 32: case 33: case 34:                            /* RG8 */
	case 40: case 41: case 42: case 43:                                     /* 565, 5551, 4444 */
		return (struct format_block){ 1, 1, 2 };
	case 53: case 54: case 55: case 60: case 62: case 63: case 64: case 65: /* R32, RG16 */
	case 70: case 71: case 72: case 73: case 74: case 80: case 81:          /* RGBA8, BGRA8 */
	case 90: case 91: case 92: case 93: case 94:                            /* 10:10:10:2, 11:11:10, 9:9:9:5 */
		return (struct format_block){ 1, 1, 4 };
	case 103: case 104: case 105: case 110: case 112: case 113: case 114: case 115:         /* RG32, RGBA16 */
		return (struct format_block){ 1, 1, 8 };
	case 123: case 124: case 125:                                           /* RGBA32 */
		return (struct format_block){ 1, 1, 16 };
	default:
		return none;
	}
}

struct texture_memory {
	struct format_block block;
	uint32_t width, height, levels;
};

/* Where a level begins, how long is one of its rows of blocks and how many it
 * has. With level == levels: the length of the whole. */
static uint64_t
texture_memory_level(const struct texture_memory *m, uint32_t level, uint64_t *row, uint64_t *rows)
{
	uint64_t at = 0;
	for (uint32_t i = 0;; i++) {
		const uint64_t w = i < 32 && m->width >> i != 0 ? m->width >> i : 1;
		const uint64_t h = i < 32 && m->height >> i != 0 ? m->height >> i : 1;
		*row = (w + m->block.width - 1) / m->block.width * m->block.bytes;
		*rows = (h + m->block.height - 1) / m->block.height;
		if (i >= level) {
			return at;
		}
		at += *row * *rows;
	}
}

/* The blocks of a region between texture memory and rows of the caller's. What
 * falls outside the level is left alone. Without memory to read from, the rows
 * are set to zero: no ASTC block is that, so a decoder refuses the picture. */
static void
texture_memory_copy(const struct texture_memory *m, uint32_t level, uint64_t x, uint64_t y, uint64_t width,
    uint64_t height, uint8_t *memory, uint8_t *linear, uint64_t bytes_per_row, bool into_memory)
{
	uint64_t row = 0, rows = 0;
	if (level >= m->levels || (memory == NULL && into_memory) || linear == NULL) {
		return;
	}
	const uint64_t at = texture_memory_level(m, level, &row, &rows);
	const uint64_t x0 = x / m->block.width * m->block.bytes, y0 = y / m->block.height;
	if (x0 >= row || y0 >= rows || width == 0 || height == 0) {
		return;
	}
	uint64_t length = (width - 1) / m->block.width * m->block.bytes + m->block.bytes;
	uint64_t count = (height - 1) / m->block.height + 1;
	length = length < row - x0 ? length : row - x0;
	count = count < rows - y0 ? count : rows - y0;
	for (uint64_t i = 0; i < count; i++) {
		uint8_t *theirs = linear + i * bytes_per_row;
		if (memory == NULL) {
			memset(theirs, 0, (size_t)length);
			continue;
		}
		uint8_t *ours = memory + at + (y0 + i) * row + x0;
		memcpy(into_memory ? ours : theirs, into_memory ? theirs : ours, (size_t)length);
	}
}
/* b2l_texture_memory end */

struct layout_state {
	struct base b;
	struct texture_memory memory;
	uint64_t size;
};

/* One plain 2D picture, whose format is told above; else false. */
static bool
texture_memory_of(const struct b2l_mtl_texture_desc *d, struct texture_memory *m, uint64_t *size)
{
	uint64_t row, rows;
	m->block = format_block(d->pixel_format);
	m->width = ONE(d->width);
	m->height = ONE(d->height);
	m->levels = ONE(d->mip_levels);
	if (m->block.bytes == 0 || d->type != 2 || d->array_length > 1 || d->depth > 1 || d->sample_count > 1 ||
	    m->width > 16384 || m->height > 16384 || m->levels > 15) {
		return false;
	}
	*size = texture_memory_level(m, m->levels, &row, &rows);
	return true;
}

static id
device_new_texture_layout(id self, SEL _cmd, id descriptor, bool heap_or_buffer)
{
	(void)self;
	(void)heap_or_buffer;
	struct b2l_mtl_texture_desc d;
	texture_desc_of(descriptor, &d);
	struct layout_state *s = calloc(1, sizeof(*s));
	if (s == NULL || descriptor == nil || !texture_memory_of(&d, &s->memory, &s->size)) {
		if (first_time(_cmd)) {
			say("newTextureLayoutWithDescriptor: %ux%u format %u type %u: none", d.width, d.height,
			    d.pixel_format, d.type);
		}
		free(s);
		return nil;
	}
	id o = make_object(gTextureLayoutClass, s);
	if (o == nil) {
		free(s);
	}
	return o;
}

static void
layout_dealloc(id self, SEL _cmd)
{
	(void)_cmd;
	dealloc_with(self, NULL);
}

static unsigned long
layout_size(id self, SEL _cmd)
{
	(void)_cmd;
	const struct layout_state *s = state_of(self);
	return s != NULL ? (unsigned long)s->size : 0;
}

static unsigned long
layout_alignment(id self, SEL _cmd)
{
	(void)self;
	(void)_cmd;
	return 16384;           /* whole pages: Core Animation hands such memory to another process */
}

typedef struct {
	uint64_t first, second;
} layout_mark;

static layout_mark
layout_watermark(id self, SEL _cmd)
{
	(void)self;
	(void)_cmd;
	return (layout_mark){ 0, 0 };
}

static void
layout_start(id self, SEL _cmd, void *memory)
{
	(void)_cmd;
	const struct layout_state *s = state_of(self);
	if (s != NULL && memory != NULL) {
		memset(memory, 0, (size_t)s->size);
	}
}

static void
layout_finish(id self, SEL _cmd, void *memory)
{
	(void)self;
	(void)_cmd;
	(void)memory;
}

static void
layout_from_linear(id self, SEL _cmd, const void *bytes, unsigned long offset, unsigned long bytes_per_row,
    unsigned long bytes_per_image, void *memory, unsigned long slice, unsigned long level, mtl_region region)
{
	(void)_cmd;
	(void)bytes_per_image;
	const struct layout_state *s = state_of(self);
	if (s != NULL && bytes != NULL && slice == 0) {
		texture_memory_copy(&s->memory, (uint32_t)level, region.origin.x, region.origin.y, region.size.width,
		    region.size.height, memory, (uint8_t *)(uintptr_t)bytes + offset, bytes_per_row, true);
	}
}

/* This process's map, for b2l_texture_source.h. */
static int
map_entry(uint64_t address, struct b2l_map_entry *entry)
{
	vm_address_t start = (vm_address_t)address;
	vm_size_t size = 0;
	vm_region_basic_info_data_64_t info;
	mach_msg_type_number_t count = VM_REGION_BASIC_INFO_COUNT_64;
	mach_port_t object = MACH_PORT_NULL;
	const kern_return_t kr = vm_region_64(mach_task_self(), &start, &size, VM_REGION_BASIC_INFO_64,
	    (vm_region_info_t)&info, &count, &object);
	if (kr != KERN_SUCCESS) {
		return kr == KERN_INVALID_ADDRESS ? 0 : -1;
	}
	*entry = (struct b2l_map_entry){ start, size, info.offset, (info.protection & VM_PROT_READ) != 0 };
	return 1;
}

/* Boot 150: the memory comes without a length, and may be a file that holds no
 * picture (b2l_texture_source.h). What is not all there is not read. */
static void
layout_to_linear(id self, SEL _cmd, const void *memory, unsigned long slice, unsigned long level, mtl_region region,
    void *bytes, unsigned long offset, unsigned long bytes_per_row, unsigned long bytes_per_image)
{
	(void)_cmd;
	(void)bytes_per_image;
	const struct layout_state *s = state_of(self);
	if (s != NULL && bytes != NULL && slice == 0 && level < s->memory.levels) {
		uint64_t row, rows;
		const uint64_t end = texture_memory_level(&s->memory, (uint32_t)level, &row, &rows) + row * rows;
		const uint64_t there = memory == NULL ? 0 :
		    b2l_texture_source_bytes((uint64_t)(uintptr_t)memory, end, map_entry);
		if (there < end) {
			say("texture memory: %ux%u, %llu bytes, only %llu there: no picture", s->memory.width,
			    s->memory.height, (unsigned long long)end, (unsigned long long)there);
			memory = NULL;
		}
		texture_memory_copy(&s->memory, (uint32_t)level, region.origin.x, region.origin.y, region.size.width,
		    region.size.height, (uint8_t *)(uintptr_t)memory, (uint8_t *)bytes + offset, bytes_per_row, false);
	}
}

/* Core Animation's newTextureWithBytesNoCopy:length:descriptor:deallocator:, for
 * a picture that came in texture memory. The GPU cannot use the caller's memory
 * here: every level is copied and the deallocator is called when the texture
 * goes; later CPU writes to that memory do not reach it (logged once).
 *
 * Round 142: the length is the caller's, in whole pages, and was shared out over
 * the picture's lines, though an 8x8 picture has a row for every eight of them:
 * so the wallpaper, 2368 bytes a row, was read in steps of 301. */
static id
device_new_texture_nocopy(id self, SEL _cmd, void *bytes, unsigned long length, id descriptor,
    void (^deallocator)(void *, unsigned long))
{
	if (first_time(_cmd)) {
		say("newTextureWithBytesNoCopy: copied, not shared");
	}
	id t = device_new_texture(self, _cmd, descriptor);
	struct texture_state *s = state_of(t);
	if (s == NULL) {
		return nil;
	}
	struct texture_memory m;
	uint64_t size = 0, row, rows;
	if (bytes == NULL || !texture_memory_of(&s->desc, &m, &size)) {
		say("newTextureWithBytesNoCopy: %ux%u format %u type %u: left empty", s->desc.width, s->desc.height,
		    s->desc.pixel_format, s->desc.type);
		m.levels = 0;
	}
	for (uint32_t level = 0; level < m.levels; level++) {
		const uint64_t at = texture_memory_level(&m, level, &row, &rows);
		if (at + row * rows > length) {
			say("newTextureWithBytesNoCopy: %ux%u format %u: %lu bytes end before level %u", s->desc.width,
			    s->desc.height, s->desc.pixel_format, length, level);
			break;
		}
		const struct b2l_mtl_region r = { 0, 0, 0, ONE(m.width >> level), ONE(m.height >> level), 1 };
		mtl->texture_replace(s->mt, &r, level, 0, (const uint8_t *)bytes + at, row, 0);
	}
	if (deallocator != NULL) {
		s->deallocator = Block_copy(deallocator);
		s->nocopy = bytes;
		s->nocopy_length = length;
	}
	return t;
}

/* ---- samplers and depth-stencil states ---- */

/*
 * Round 179: an encoder may be given a sampler with other levels to stay between (setFragmentSamplerState:lodMinClamp:lodMaxClamp:
 * atIndex:). Every WebGL page's textures come that way (ANGLE), and it was not made: they were drawn with no sampler of their own,
 * whatever filter and edge the page had chosen. Mali's sampler holds the levels, so each pair is a sampler more, and the last few
 * are kept with the one they were made of.
 */
#define SAMPLER_CLAMPED 4
struct sampler_state {
	struct base b;
	struct b2l_mtl_sampler *ms;
	struct b2l_mtl_sampler_desc desc;
	struct {
		struct b2l_mtl_sampler *ms;
		float lod_min, lod_max;
	} clamped[SAMPLER_CLAMPED];                     /* under sampler_lock */
	unsigned next;
};
static pthread_mutex_t sampler_lock = PTHREAD_MUTEX_INITIALIZER;

static void
sampler_free(void *p)
{
	struct sampler_state *s = p;
	if (s->ms != NULL) {
		mtl->sampler_release(s->ms);
	}
	for (unsigned i = 0; i < SAMPLER_CLAMPED; i++) {
		if (s->clamped[i].ms != NULL) {
			mtl->sampler_release(s->clamped[i].ms);
		}
	}
}

/* Under sampler_lock, until the command buffer has its own reference. NULL: none can be made. */
static struct b2l_mtl_sampler *
sampler_clamped(struct sampler_state *s, float lod_min, float lod_max)
{
	if (lod_min == s->desc.lod_min && lod_max == s->desc.lod_max) {
		return s->ms;
	}
	for (unsigned i = 0; i < SAMPLER_CLAMPED; i++) {
		if (s->clamped[i].ms != NULL && s->clamped[i].lod_min == lod_min && s->clamped[i].lod_max == lod_max) {
			return s->clamped[i].ms;
		}
	}
	struct b2l_mtl_sampler_desc desc = s->desc;
	desc.lod_min = lod_min;
	desc.lod_max = lod_max;
	struct b2l_mtl_sampler *ms = mtl->sampler_new(mdev, &desc);
	if (ms != NULL) {
		const unsigned i = s->next++ % SAMPLER_CLAMPED;
		if (s->clamped[i].ms != NULL) {
			mtl->sampler_release(s->clamped[i].ms);
		}
		s->clamped[i].ms = ms;
		s->clamped[i].lod_min = lod_min;
		s->clamped[i].lod_max = lod_max;
	}
	return ms;
}

static uint64_t
sampler_resource_id(id self, SEL _cmd)
{
	(void)_cmd;
	struct sampler_state *s = state_of(self);
	return s != NULL && s->ms != NULL ? mtl->sampler_handle(s->ms) : 0;
}

static void
sampler_dealloc(id self, SEL _cmd)
{
	(void)_cmd;
	dealloc_with(self, sampler_free);
}

static id
device_new_sampler(id self, SEL _cmd, id d)
{
	(void)self;
	(void)_cmd;
	if (!gpu_ready("newSamplerStateWithDescriptor:")) {
		return nil;
	}
	struct b2l_mtl_sampler_desc desc;
	memset(&desc, 0, sizeof(desc));
	desc.min_filter = (uint32_t)msg_u(d, "minFilter");
	desc.mag_filter = (uint32_t)msg_u(d, "magFilter");
	desc.mip_filter = (uint32_t)msg_u(d, "mipFilter");
	desc.address[0] = (uint32_t)msg_u(d, "sAddressMode");
	desc.address[1] = (uint32_t)msg_u(d, "tAddressMode");
	desc.address[2] = (uint32_t)msg_u(d, "rAddressMode");
	desc.compare = (uint32_t)msg_u(d, "compareFunction");
	desc.border = (uint32_t)msg_u(d, "borderColor");
	desc.max_anisotropy = (uint32_t)msg_u(d, "maxAnisotropy");
	desc.normalized = msg_b(d, "normalizedCoordinates");
	desc.lod_min = msg_f(d, "lodMinClamp");
	desc.lod_max = msg_f(d, "lodMaxClamp");
	struct b2l_mtl_sampler *ms = mtl->sampler_new(mdev, &desc);
	struct sampler_state *s = ms != NULL ? calloc(1, sizeof(*s)) : NULL;
	if (s == NULL) {
		say("newSamplerStateWithDescriptor: refused");
		if (ms != NULL) {
			mtl->sampler_release(ms);
		}
		return nil;
	}
	s->ms = ms;
	s->desc = desc;
	return make_object(gSamplerClass, s);
}

struct depth_stencil_state {
	struct base b;
	struct b2l_mtl_depth_stencil *md;
};

static void
depth_stencil_free(void *p)
{
	struct depth_stencil_state *s = p;
	if (s->md != NULL) {
		mtl->depth_stencil_release(s->md);
	}
}

static void
depth_stencil_dealloc(id self, SEL _cmd)
{
	(void)_cmd;
	dealloc_with(self, depth_stencil_free);
}

static void
stencil_of(id d, struct b2l_mtl_stencil_desc *out)
{
	out->compare = (uint32_t)msg_u(d, "stencilCompareFunction");
	out->fail = (uint32_t)msg_u(d, "stencilFailureOperation");
	out->depth_fail = (uint32_t)msg_u(d, "depthFailureOperation");
	out->pass = (uint32_t)msg_u(d, "depthStencilPassOperation");
	out->read_mask = (uint32_t)msg_u(d, "readMask");
	out->write_mask = (uint32_t)msg_u(d, "writeMask");
}

static id
device_new_depth_stencil(id self, SEL _cmd, id d)
{
	(void)self;
	(void)_cmd;
	if (!gpu_ready("newDepthStencilStateWithDescriptor:")) {
		return nil;
	}
	struct b2l_mtl_depth_stencil_desc desc;
	memset(&desc, 0, sizeof(desc));
	desc.depth_compare = (uint32_t)msg_u(d, "depthCompareFunction");
	desc.depth_write = msg_b(d, "isDepthWriteEnabled");
	id front = msg(d, "frontFaceStencil"), back = msg(d, "backFaceStencil");
	desc.stencil = front != nil || back != nil;
	stencil_of(front != nil ? front : back, &desc.front);
	stencil_of(back != nil ? back : front, &desc.back);
	struct b2l_mtl_depth_stencil *md = mtl->depth_stencil_new(mdev, &desc);
	struct depth_stencil_state *s = md != NULL ? calloc(1, sizeof(*s)) : NULL;
	if (s == NULL) {
		say("newDepthStencilStateWithDescriptor: refused");
		if (md != NULL) {
			mtl->depth_stencil_release(md);
		}
		return nil;
	}
	s->md = md;
	return make_object(gDepthStencilClass, s);
}

/* ---- libraries and functions ---- */

struct library_state {
	struct base b;
	struct b2l_mtl_library *ml;
	id names;                       /* NSArray of NSString, made once */
	id front;                       /* the same bytes as a library of Metal's own, once a graph names a function of it (round 177) */
};

struct function_hash { uint8_t bytes[B2L_FUNCTION_HASH]; };

struct function_state {
	struct base b;
	struct b2l_mtl_function *mf;
	id name;
	id library;                     /* retained */
	uint64_t given[4];              /* the constants it was made with, for its hash (round 172); 0: none */
	struct function_hash hash;
	bool hashed;                    /* under hash_lock */
	id values;                      /* of a function others call: its constants, for the front end (round 177) */
	id returns, takes;              /* -returnType, -arguments; under facts_lock, as the next two */
	id reflection;                  /* -reflectionWithOptions: */
	bool described, reflected;
};

static void
library_free(void *p)
{
	struct library_state *s = p;
	if (s->ml != NULL) {
		mtl->library_release(s->ml);
	}
	if (s->names != nil) {
		objc_release(s->names);
	}
	if (s->front != nil) {
		objc_release(s->front);
	}
}

static void
library_dealloc(id self, SEL _cmd)
{
	(void)_cmd;
	dealloc_with(self, library_free);
}

static id
library_wrap(struct b2l_mtl_library *ml, const char *where, uint64_t t0)
{
	struct library_state *s = calloc(1, sizeof(*s));
	if (s == NULL) {
		mtl->library_release(ml);
		return nil;
	}
	s->ml = ml;
	trace("library %s: %u functions in %llu ms", where, mtl->library_count(ml),
	    (unsigned long long)((now_us() - t0) / 1000));
	return make_object(gLibraryClass, s);
}

static id
library_from_path(const char *path, id *error)
{
	if (!gpu_ready("newLibraryWithURL:error:")) {
		set_error(error, 1, "no Panfrost device");
		return nil;
	}
	uint64_t t0 = now_us();
	char why[192] = "";
	struct b2l_mtl_library *ml = mtl->library_open(mdev, path, why, sizeof(why));
	if (ml == NULL) {
		say("library %s: %s", path, why);
		set_error(error, 1, why);
		return nil;
	}
	return library_wrap(ml, path, t0);
}

static id
device_new_library_url(id self, SEL _cmd, id url, id *error)
{
	(void)self;
	(void)_cmd;
	char path[1024];
	cstring(msg(url, "path"), path, sizeof(path));
	return library_from_path(path, error);
}

static id
device_new_library_file(id self, SEL _cmd, id file, id *error)
{
	(void)self;
	(void)_cmd;
	char path[1024];
	cstring(file, path, sizeof(path));
	return library_from_path(path, error);
}

static id
device_new_library_data(id self, SEL _cmd, dispatch_data_t data, id *error)
{
	(void)self;
	(void)_cmd;
	if (!gpu_ready("newLibraryWithData:error:")) {
		set_error(error, 1, "no Panfrost device");
		return nil;
	}
	const void *bytes = NULL;
	size_t size = 0;
	dispatch_data_t map = data != NULL ? dispatch_data_create_map(data, &bytes, &size) : NULL;
	uint64_t t0 = now_us();
	char why[192] = "";
	struct b2l_mtl_library *ml = mtl->library_new_data(mdev, bytes, size, why, sizeof(why));
	if (map != NULL) {
		dispatch_release(map);
	}
	if (ml == NULL) {
		say("newLibraryWithData: %zu bytes: %s", size, why);
		set_error(error, 1, why);
		return nil;
	}
	return library_wrap(ml, "from data", t0);
}

/*
 * Round 172: programs written in the app and compiled as it runs (Spotube 6, whose Skia does it for everything it draws; SceneKit
 * in Measure). Metal's own method has the compiler service make the library, but wraps it in a class of its own, whose functions
 * are not ours: "the vertex function is not one of ours", and a white screen. What the service made is a .metallib as any other,
 * so it is taken out of there and opened as one.
 */
/* `theirs' (let go here) as a library of ours; `what' it is, for the log and for a refusal */
static id
library_of_theirs(id theirs, const char *what, uint64_t t0, uint64_t made, bool tell, id *error)
{
	id data = msg(theirs, "libraryDataContents");           /* ours to release */
	const void *bytes = data != nil ? (const void *)msg(data, "bytes") : NULL;
	const size_t size = data != nil ? msg_u(data, "length") : 0;
	char why[192] = "no data in what the compiler made";
	struct b2l_mtl_library *ml = bytes != NULL && size != 0 ? mtl->library_new_data(mdev, bytes, size, why, sizeof(why)) : NULL;
	if (data != nil) {
		objc_release(data);
	}
	objc_release(theirs);
	if (tell || ml == NULL) {
		say("%s: compiled in %llu ms, %zu bytes, %u functions%s%s", what, (unsigned long long)made / 1000, size,
		    ml != NULL ? mtl->library_count(ml) : 0, ml != NULL ? "" : ": ", ml != NULL ? "" : why);
	}
	if (ml == NULL) {
		set_error(error, 1, why);
		return nil;
	}
	return library_wrap(ml, what, t0);
}

/* what the compiler answered instead of a library, on one line */
static void
library_refused(id theirs_error, const char *what, uint64_t made, bool tell, id *error)
{
	if (error != NULL) {
		*error = theirs_error;
	}
	if (tell) {
		char text[200] = "";
		cstring(msg(theirs_error, "localizedDescription"), text, sizeof(text));
		for (char *c = text; *c != 0; c++) {
			*c = *c == '\n' ? ' ' : *c;
		}
		say("%s: the compiler refused it in %llu ms: %s", what, (unsigned long long)made / 1000, text);
	}
}

static id
device_new_library_source(id self, SEL _cmd, id source, id options, id task, id *error)
{
	(void)_cmd;
	if (!gpu_ready("newLibraryWithSource:options:error:")) {
		set_error(error, 1, "no Panfrost device");
		return nil;
	}
	static _Atomic unsigned told;
	const uint64_t t0 = now_us();
	id theirs_error = nil;
	char what[80];
	snprintf(what, sizeof(what), "a library from its source (%lu characters)", msg_u(source, "length"));
	struct objc_super up = { self, gDeviceBase };
	id theirs = ((id (*)(struct objc_super *, SEL, id, id, id, id *))objc_msgSendSuper)(&up,
	    S("newLibraryWithSource:options:compilerTask:error:"), source, options, task, &theirs_error);
	const uint64_t compiled = now_us() - t0;
	const bool tell = told++ < 16;
	if (theirs == nil) {
		library_refused(theirs_error, what, compiled, tell, error);
		return nil;
	}
	return library_of_theirs(theirs, what, t0, compiled, tell, error);
}

typedef void (^library_handler_t)(id library, id error);
struct source_call {
	id device, source, options, task;
	library_handler_t handler;
};

static void
source_run(void *p)
{
	struct source_call *c = p;
	id error = nil;
	void *pool = objc_autoreleasePoolPush();
	id library = device_new_library_source(c->device, NULL, c->source, c->options, c->task, &error);
	c->handler(library, error);
	if (library != nil) {
		objc_release(library);
	}
	Block_release(c->handler);
	objc_release(c->source);
	if (c->options != nil) {
		objc_release(c->options);
	}
	if (c->task != nil) {
		objc_release(c->task);
	}
	objc_release(c->device);
	free(c);
	objc_autoreleasePoolPop(pool);
}

static void
device_new_library_source_async(id self, SEL _cmd, id source, id options, id task, library_handler_t handler)
{
	(void)_cmd;
	struct source_call *c = handler != NULL ? calloc(1, sizeof(*c)) : NULL;
	if (c == NULL) {
		return;
	}
	c->device = objc_retain(self);
	c->source = msg(source, "copy");
	c->options = options != nil ? msg(options, "copy") : nil;
	c->task = task != nil ? objc_retain(task) : nil;
	c->handler = Block_copy(handler);
	dispatch_async_f(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), c, source_run);
}

static id
device_new_default_library_bundle(id self, SEL _cmd, id bundle, id *error)
{
	(void)self;
	(void)_cmd;
	id url = ((id (*)(id, SEL, id, id))objc_msgSend)(bundle, S("URLForResource:withExtension:"),
	    (id)CFSTR("default"), (id)CFSTR("metallib"));
	if (url == nil) {
		set_error(error, 1, "the bundle has no default.metallib");
		return nil;
	}
	char path[1024];
	cstring(msg(url, "path"), path, sizeof(path));
	return library_from_path(path, error);
}

static id
device_new_default_library(id self, SEL _cmd)
{
	return device_new_default_library_bundle(self, _cmd, msg((id)objc_getClass("NSBundle"), "mainBundle"), NULL);
}

static id
library_function_names(id self, SEL _cmd)
{
	(void)_cmd;
	struct library_state *s = state_of(self);
	if (s == NULL) {
		return nil;
	}
	if (s->names == nil) {
		uint32_t n = mtl->library_count(s->ml);
		CFMutableArrayRef names = CFArrayCreateMutable(NULL, n, &kCFTypeArrayCallBacks);
		for (uint32_t i = 0; i < n; i++) {
			CFStringRef name = CFStringCreateWithCString(NULL, mtl->library_name(s->ml, i), kCFStringEncodingUTF8);
			if (name != NULL) {
				CFArrayAppendValue(names, name);
				CFRelease(name);
			}
		}
		s->names = (id)names;
	}
	return s->names;
}

/* Bytes of an MTLDataType's value (0: not a constant this driver reads). */
static unsigned long
data_type_size(unsigned long type)
{
	switch (type) {
	case 45: case 49: case 53: return 1;                    /* char, uchar, bool */
	case 46: case 50: case 54: case 16: case 37: case 41: case 121: return 2;
	case 47: case 51: case 55: return 3;
	case 48: case 52: case 56: case 3: case 29: case 33: case 17: case 38: case 42: return 4;
	case 18: case 39: case 43: return 6;
	case 4: case 30: case 34: case 19: case 40: case 44: case 81: case 85: return 8;
	case 5: case 31: case 35: return 12;
	case 6: case 32: case 36: return 16;
	default: return 0;
	}
}

/* An MTLIndexedConstantValue / MTLNamedConstantValue's -data: a pointer, or
 * an object with -bytes, as its method's type says. */
static const void *
constant_bytes(id value)
{
	Method m = class_getInstanceMethod(object_getClass(value), S("data"));
	const char *types = m != NULL ? method_getTypeEncoding(m) : NULL;
	if (types == NULL) {
		return NULL;
	}
	while (*types == 'r' || *types == 'n' || *types == 'N' || *types == 'o' || *types == 'O' || *types == 'V') {
		types++;
	}
	if (*types == '@') {
		id data = msg(value, "data");
		return data != nil ? ((const void *(*)(id, SEL))objc_msgSend)(data, S("bytes")) : NULL;
	}
	if (*types == '^') {
		return ((const void *(*)(id, SEL))objc_msgSend)(value, S("data"));
	}
	return NULL;
}

/* The room for one constant's name, with its zero. */
#define CONSTANT_NAME 128

/*
 * The values of an MTLFunctionConstantValues, through Metal's own
 * newIndexedConstantArray / newNamedConstantArray (the class has no public
 * getter; both are in the 23G90 cache), all of them, in memory the caller
 * frees; the names, copied, are in the same piece after the values. False when
 * there is no memory for them: the caller refuses the function then, because
 * one made without some of its constants is another function.
 *
 * Round 154 (boot 164, the green pictures in Photos; boot 161, the green film):
 * there was room for 96, and what was past them was left out without a word.
 * VideoToolbox gives its scaler about 240, by index and in order. The first 96
 * say that the destination is written as whole numbers; the 105th says that the
 * colour, between 0 and 1, is to be multiplied for that first
 * (dstNeedsFloatToFixed). Without it every colour became the whole number 0:
 * Y, Cb and Cr zero, which is that green, and black in a BGRA surface.
 */
static bool
constants_of(id values, struct b2l_mtl_constant **out, unsigned *out_count)
{
	*out = NULL;
	*out_count = 0;
	if (values == nil) {
		return true;
	}
	static const char *const getters[] = { "newIndexedConstantArray", "newNamedConstantArray" };
	id arrays[2] = { nil, nil };
	unsigned long counts[2] = { 0, 0 };
	for (unsigned a = 0; a < 2; a++) {
		if (!responds(values, getters[a])) {
			if (first_time(S(getters[a]))) {
				say("MTLFunctionConstantValues (%s) has no -%s: its constants are not read",
				    class_getName(object_getClass(values)), getters[a]);
			}
			continue;
		}
		arrays[a] = msg(values, getters[a]);
		counts[a] = arrays[a] != nil ? msg_u(arrays[a], "count") : 0;
		/* S10 port: boot 72's Core Animation shaders came out as with no
		 * constants at all; say what each array held. */
		static unsigned array_logs;
		if (trace_wanted() && __atomic_fetch_add(&array_logs, 1, __ATOMIC_RELAXED) < 16) {
			say("constant values %s: -%s gave %s with %lu", class_getName(object_getClass(values)), getters[a],
			    arrays[a] != nil ? class_getName(object_getClass(arrays[a])) : "nil", counts[a]);
		}
	}
	const unsigned long most = counts[0] + counts[1];
	struct b2l_mtl_constant *constants = NULL;
	char (*names)[CONSTANT_NAME] = NULL;
	unsigned n = 0;
	bool all = true;
	if (most != 0) {
		/* (Metal numbers constants with 16 bits: more than both arrays of that is no count) */
		constants = most <= 2 * 65536ul ? calloc(1, most * sizeof(*constants) + counts[1] * sizeof(*names)) : NULL;
		all = constants != NULL;
		names = all ? (char (*)[CONSTANT_NAME])(void *)(constants + most) : NULL;
	}
	for (unsigned a = 0; a < 2; a++) {
		for (unsigned long i = 0; all && i < counts[a]; i++) {
			id v = msg_at(arrays[a], i);
			unsigned long type = msg_u(v, "dataType");
			unsigned long size = data_type_size(type);
			const void *bytes = constant_bytes(v);
			if (size == 0 || bytes == NULL) {
				if (first_time(S("constant type"))) {
					say("a function constant of type %lu (%s) not read", type, class_getName(object_getClass(v)));
				}
				continue;
			}
			struct b2l_mtl_constant *c = &constants[n];
			c->data_type = (uint32_t)type;
			c->size = (uint32_t)(size < sizeof(c->bytes) ? size : sizeof(c->bytes));
			memcpy(c->bytes, bytes, c->size);
			if (a == 0) {
				c->index = (int32_t)msg_u(v, "index");
			} else {
				c->index = -1;
				cstring(msg(v, "name"), names[i], sizeof(names[i]));
				c->name = names[i];
			}
			n++;
		}
		if (arrays[a] != nil) {
			objc_release(arrays[a]);
		}
	}
	*out = constants;
	*out_count = n;
	return all;
}

static void
function_free(void *p)
{
	struct function_state *s = p;
	if (s->mf != NULL) {
		mtl->function_release(s->mf);
	}
	if (s->name != nil) {
		objc_release(s->name);
	}
	if (s->library != nil) {
		objc_release(s->library);
	}
	const id kept[] = { s->values, s->returns, s->takes, s->reflection };
	for (unsigned i = 0; i < sizeof(kept) / sizeof(kept[0]); i++) {
		if (kept[i] != nil) {
			objc_release(kept[i]);
		}
	}
}

static void
function_dealloc(id self, SEL _cmd)
{
	(void)_cmd;
	dealloc_with(self, function_free);
}

/* Which function has this name, -1 none; its first letters for the log. Round 176 (after Scion's 4bda32114): by the whole name. Core Image has
 * some of 365 bytes, for a picture with a wide range of light, and what fitted in 256 was nobody's. */
static int32_t
library_index(struct library_state *s, id name, char *brief, size_t size)
{
	cstring(name, brief, size);
	const CFIndex most = name != nil ? CFStringGetMaximumSizeForEncoding(CFStringGetLength((CFStringRef)name), kCFStringEncodingUTF8) + 1 : 0;
	if (s == NULL || most <= (CFIndex)size) {
		return s != NULL ? mtl->library_find(s->ml, brief) : -1;
	}
	char *whole = malloc((size_t)most);
	if (whole == NULL) {
		return -1;
	}
	cstring(name, whole, (size_t)most);
	const int32_t index = mtl->library_find(s->ml, whole);
	snprintf(brief, size, "%.200s...", whole);
	free(whole);
	return index;
}

/* (specialized: the name the new function is to have, nil: its own; round 159, a pipeline links by it) */
static id
library_function(id self, id name, id values, id specialized, id *error)
{
	struct library_state *s = state_of(self);
	char text[256];
	const int32_t index = library_index(s, name, text, sizeof(text));
	if (index < 0) {
		set_error(error, 5, "no such function");
		return nil;
	}
	struct b2l_mtl_constant *constants = NULL;
	unsigned count = 0;
	if (!constants_of(values, &constants, &count)) {
		say("function %s: no memory for its constants", text);
		set_error(error, 5, "no memory for the function's constants");
		return nil;
	}
	char why[160] = "";
	struct b2l_mtl_function *mf = mtl->function_new(s->ml, (uint32_t)index, constants, count, why, sizeof(why));
	/* S10 port: every function made, with the constants it was given (the
	 * first 40 of a process), and what function_new said about them. */
	static unsigned described;
	if (trace_wanted() && __atomic_fetch_add(&described, 1, __ATOMIC_RELAXED) < 40) {
		/* The summary first: boot 73's one line was cut at 256 bytes in
		 * the middle of 60 constants, before what function_new said. The
		 * constants follow, as many lines as they take. */
		say("function %s: %s, %u constants given; %s", text, values == nil ? "no constant values" :
		    class_getName(object_getClass(values)), count, why[0] != 0 ? why : "-");
		char list[168] = "";
		size_t at = 0;
		unsigned first = 0;
		for (unsigned i = 0; i < count; i++) {
			uint64_t bits = 0;
			memcpy(&bits, constants[i].bytes, constants[i].size < sizeof(bits) ? constants[i].size : sizeof(bits));
			char one[96];
			int n = constants[i].index >= 0 ?
			    snprintf(one, sizeof(one), " #%d=%llx", (int)constants[i].index, (unsigned long long)bits) :
			    snprintf(one, sizeof(one), " %s=%llx", constants[i].name != NULL ? constants[i].name : "?",
			    (unsigned long long)bits);
			if (n <= 0) {
				continue;
			}
			if (at != 0 && at + (size_t)n >= sizeof(list)) {
				say("function %s constants %u-%u:%s", text, first, i - 1, list);
				at = 0;
				first = i;
			}
			at += (size_t)snprintf(list + at, sizeof(list) - at, "%s", one);
			if (at >= sizeof(list)) {
				at = sizeof(list) - 1;
			}
		}
		if (at != 0) {
			say("function %s constants %u-%u:%s", text, first, count - 1, list);
		}
	} else if (strstr(why, "not this function") != NULL) {
		trace("function %s (%u constants given): %s", text, count, why);
	}
	uint64_t given[4] = { 0, 0, 0, 0 };
	for (unsigned i = 0; i < count; i++) {
		const struct b2l_mtl_constant *c = &constants[i];
		const uint32_t what[3] = { (uint32_t)c->index, c->data_type, c->size };
		b2l_function_hash_mix(given, what, sizeof(what));
		if (c->index < 0 && c->name != NULL) {
			b2l_function_hash_mix(given, c->name, strlen(c->name));
		}
		b2l_function_hash_mix(given, c->bytes, c->size);
	}
	free(constants);
	struct function_state *f = mf != NULL ? calloc(1, sizeof(*f)) : NULL;
	if (f == NULL) {
		if (mf != NULL) {
			mtl->function_release(mf);
		}
		set_error(error, 5, why[0] != 0 ? why : "refused");
		return nil;
	}
	f->mf = mf;
	f->name = specialized != nil && msg_u(specialized, "length") != 0 ? msg(specialized, "copy") : msg(name, "copy");
	f->library = objc_retain(self);
	memcpy(f->given, given, sizeof(given));
	if (values != nil && mtl->function_stage(mf) < 0) {             /* no shader of its own: others call it */
		f->values = msg(values, "copy");
	}
	return make_object(gFunctionClass, f);
}

/*
 * Round 172: RenderBox tells functions apart by it, and reads through the answer. The methods we have not made answer 0, and the
 * program that draws the icons ended there twice in boot 184. It stays the function's, as Apple's points into its own.
 */
static const struct function_hash *
function_bitcode_hash(id self, SEL _cmd)
{
	(void)_cmd;
	static const struct function_hash nothing;
	static pthread_mutex_t hash_lock = PTHREAD_MUTEX_INITIALIZER;
	struct function_state *s = state_of(self);
	if (s == NULL) {
		return &nothing;
	}
	pthread_mutex_lock(&hash_lock);
	if (!s->hashed) {
		size_t size = 0;
		const void *library = mtl->function_library(s->mf, &size);
		b2l_function_hash(library, library != NULL ? size : 0, mtl->function_name(s->mf), s->given, s->hash.bytes);
		s->hashed = true;
	}
	pthread_mutex_unlock(&hash_lock);
	return &s->hash;
}

static id
library_new_function(id self, SEL _cmd, id name)
{
	(void)_cmd;
	return library_function(self, name, nil, nil, NULL);
}

static id
library_new_function_constants(id self, SEL _cmd, id name, id values, id *error)
{
	(void)_cmd;
	return library_function(self, name, values, nil, error);
}

/* Round 124: the same question as a pipeline library puts it, with a cache of
 * compiled functions (nothing this device can use) beside the constants. */
static id
library_new_function_cached(id self, SEL _cmd, id name, id values, id cache, id *error)
{
	(void)_cmd;
	(void)cache;
	return library_function(self, name, values, nil, error);
}

static id
library_new_function_cached_named(id self, SEL _cmd, id name, id values, id cache, id specialized, id *error)
{
	(void)_cmd;
	(void)cache;
	return library_function(self, name, values, specialized, error);
}

/* MTLFunctionDescriptor: Core Animation's way (name and constantValues). */
static id
library_new_function_descriptor(id self, SEL _cmd, id descriptor, id *error)
{
	(void)_cmd;
	return library_function(self, msg(descriptor, "name"), msg(descriptor, "constantValues"),
	    msg(descriptor, "specializedName"), error);
}

/* Boot 99: RenderBox (the widgets, the Control Center's controls) asks for its
 * functions with -newFunctionWithDescriptor:completionHandler: and was answered
 * with nothing (the "not implemented" stand-in): the uber pipeline was made,
 * but nothing it needed after came, and every widget stayed white. The
 * handler is called before returning, as Metal allows. */
static void
library_new_function_descriptor_async(id self, SEL _cmd, id descriptor, void (^handler)(id, id))
{
	id error = nil;
	id f = library_new_function_descriptor(self, _cmd, descriptor, &error);
	if (handler != NULL) {
		handler(f, error);
	}
	if (f != nil) {
		objc_release(f);
	}
}

static void
library_new_function_constants_async(id self, SEL _cmd, id name, id values, void (^handler)(id, id))
{
	(void)_cmd;
	id error = nil;
	id f = library_function(self, name, values, nil, &error);
	if (handler != NULL) {
		handler(f, error);
	}
	if (f != nil) {
		objc_release(f);
	}
}

static id
function_name_of(id self, SEL _cmd)
{
	(void)_cmd;
	struct function_state *s = state_of(self);
	return s != NULL ? s->name : nil;
}

static unsigned long
function_type(id self, SEL _cmd)
{
	(void)_cmd;
	struct function_state *s = state_of(self);
	switch (s != NULL ? mtl->function_stage(s->mf) : -1) {
	case 0: return 1;               /* MTLFunctionTypeVertex */
	case 4: return 2;               /* Fragment */
	case 5: return 3;               /* Kernel */
	default: return 5;              /* Visible */
	}
}

/*
 * -functionConstantsDictionary: an MTLFunctionConstant of Metal's own class for each constant the function
 * declares, by name.
 *
 * Round 159 (boot 175, Weather's clouds: grey rectangles). It was always empty here. VFX takes the constants its
 * effect was given and hands a function only those it finds in this dictionary; with nothing in it, it gives none
 * at all, and every choice of the shader was "no": the particles were drawn without their picture, each one a
 * whole white rectangle.
 */
static id
function_constants_dictionary(id self, SEL _cmd)
{
	(void)_cmd;
	struct function_state *s = state_of(self);
	CFMutableDictionaryRef all = CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks,
	    &kCFTypeDictionaryValueCallBacks);
	Class c = objc_getClass("MTLFunctionConstantInternal");
	SEL init = S("initWithName:type:index:required:");
	struct b2l_mtl_constant_decl decl;
	if (all != NULL && s != NULL && c != Nil && class_getInstanceMethod(c, init) != NULL) {
		for (uint32_t i = 0; mtl->function_constant(s->mf, i, &decl); i++) {
			const uint32_t type = b2l_constant_type(decl.type);
			if (decl.name == NULL || type == 0) {
				say("a function constant of type %s is not in -functionConstantsDictionary",
				    decl.type != NULL ? decl.type : "?");
				continue;
			}
			id name = nsstring(decl.name);
			id one = name != nil ? ((id (*)(id, SEL, id, unsigned long, unsigned long, BOOL))objc_msgSend)(
			    class_createInstance(c, 0), init, name, type, decl.index, decl.required) : nil;
			if (one != nil) {
				CFDictionarySetValue(all, (const void *)name, (const void *)one);
				objc_release(one);
			}
			if (name != nil) {
				objc_release(name);
			}
		}
	}
	return objc_autorelease((id)all);
}

static id
function_empty_array(id self, SEL _cmd)
{
	(void)self;
	(void)_cmd;
	return objc_autorelease((id)CFArrayCreate(NULL, NULL, 0, &kCFTypeArrayCallBacks));
}

static struct b2l_mtl_function *
mesa_function(id function)
{
	return function != nil && object_getClass(function) == gFunctionClass ?
	    ((struct function_state *)state_of(function))->mf : NULL;
}

/* ---- what a pipeline says of its functions' arguments (b2l_reflection.h) ---- */

struct reflected {
	id functions[2];                /* held: the vertex function and the fragment's, or a kernel */
	id made;                        /* when it was asked for the first time */
	bool asked;
};

static void
reflected_free(struct reflected *r)
{
	for (unsigned i = 0; i < 2; i++) {
		if (r->functions[i] != nil) {
			objc_release(r->functions[i]);
		}
	}
	if (r->made != nil) {
		objc_release(r->made);
	}
}

/* one function's table, for its constants, behind so many bytes (what a pipeline's class wants there, or none); NULL: no table.
 * *left_out counts what the constants leave out */
static dispatch_data_t
reflected_data(id function, size_t head, unsigned *left_out)
{
	struct b2l_mtl_function *mf = mesa_function(function);
	size_t size = 0;
	const void *library = mf != NULL ? mtl->function_library(mf, &size) : NULL;
	struct b2l_reflection r = library != NULL ? b2l_reflection_find(library, size, mtl->function_name(mf)) :
	    (struct b2l_reflection){ NULL, 0 };
	uint8_t *block = r.bytes != NULL ? malloc(head + r.length) : NULL;
	uint32_t off[B2L_MTL_MOST_ARGUMENTS / 32] = { 0 }, count = 0;

	if (block == NULL) {
		return NULL;
	}
	uint8_t *const copy = block + head;
	if (head != 0) {
		b2l_reflection_head(block, r.length);
	}
	memcpy(copy, r.bytes, r.length);
	if (mtl->function_arguments_off(mf, off, &count) && b2l_reflection_without(copy, r.length, off, count)) {
		for (unsigned i = 0; i < B2L_MTL_MOST_ARGUMENTS / 32; i++) {
			*left_out += (unsigned)__builtin_popcount(off[i]);
		}
	}
	return dispatch_data_create(block, head + r.length, NULL, DISPATCH_DATA_DESTRUCTOR_FREE);
}

static id
reflected_ask(struct reflected *r, bool render, id device, const char *names)
{
	static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
	static unsigned told;
	unsigned left_out = 0;
	const uint64_t from = now_us();

	pthread_mutex_lock(&lock);
	if (!r->asked) {
		Class c = objc_getClass(render ? "MTLRenderPipelineReflectionInternal" : "MTLComputePipelineReflectionInternal");
		SEL with = render ? S("initWithVertexData:vertexDynamicLibraries:fragmentData:fragmentDynamicLibraries:"
		    "serializedVertexDescriptor:device:options:flags:") :
		    S("initWithSerializedData:serializedStageInputDescriptor:device:options:flags:");
		dispatch_data_t one = c != Nil && class_getInstanceMethod(c, with) != NULL ?
		    reflected_data(r->functions[0], B2L_REFLECTION_HEAD, &left_out) : NULL;
		dispatch_data_t two = one != NULL && r->functions[1] != nil ? reflected_data(r->functions[1], B2L_REFLECTION_HEAD, &left_out) : NULL;

		/* (3: the arguments, and what the buffers hold) */
		if (one != NULL && render) {
			r->made = ((id (*)(id, SEL, dispatch_data_t, id, dispatch_data_t, id, id, id, unsigned long, unsigned long))
			    objc_msgSend)(msg((id)c, "alloc"), with, one, nil, two, nil, nil, device, 3, 0);
		} else if (one != NULL) {
			r->made = ((id (*)(id, SEL, dispatch_data_t, id, id, unsigned long, unsigned long))
			    objc_msgSend)(msg((id)c, "alloc"), with, one, nil, device, 3, 0);
		}
		if (one != NULL) {
			dispatch_release(one);
		}
		if (two != NULL) {
			dispatch_release(two);
		}
		r->asked = true;
		if (__atomic_fetch_add(&told, 1, __ATOMIC_RELAXED) < 6) {
			say("reflection of %s: %s in %llu us, %u arguments left out by its constants", names,
			    r->made != nil ? "read" : "NONE", (unsigned long long)(now_us() - from), left_out);
		}
	}
	id made = r->made;
	pthread_mutex_unlock(&lock);
	return made;
}

/* the last argument of -newRenderPipelineState... and -newComputePipelineState...: autoreleased, as Metal's */
static void
reflected_give(id pipeline, id *to)
{
	if (to != NULL && pipeline != nil) {
		id made = msg(pipeline, "reflection");
		*to = made != nil ? objc_autorelease(objc_retain(made)) : nil;
	}
}

/* ---- what a function says of itself (round 177) ---- */

/*
 * SwiftUI's drawing engine asks each function of an app's own shaders (.colorEffect, .layerEffect) what it takes and gives back before
 * it joins them into one; Core Image stops the program when a kernel's function answers nothing. Metal's answers come out of its
 * compiler for the GPU, which there is none of here: what the front end wrote into the module (b2l_mtl.h, function_signature) is made
 * into the same objects, of Metal's own classes, as its reader of the compiler's answer makes them.
 */
static pthread_mutex_t facts_lock = PTHREAD_MUTEX_INITIALIZER;

/* an object without its -init...; nil: this iOS has no such class, or it is not made so */
static id
raw_object(const char *name, SEL init)
{
	Class c = objc_getClass(name);
	return c != Nil && class_getInstanceMethod(c, init) != NULL ? class_createInstance(c, 0) : nil;
}

/* the description of a type, ours to release; nil: none can be made (a sampler has none with Metal either) */
static id
signature_type(const struct b2l_mtl_signature *s, uint32_t which)
{
	const struct b2l_mtl_signature_type *t = which < s->num_types ? &s->types[which] : NULL;
	const struct b2l_mtl_signature_type *of = t != NULL && t->element < s->num_types ? &s->types[t->element] : NULL;
	id made = nil, inside = nil;
	SEL init;

	switch (t != NULL ? t->data_type : 59) {
	case 1: {                                               /* a struct */
		init = S("initWithName:offset:dataType:pixelFormat:aluType:indirectArgumentIndex:render_target:raster_order_group:details:");
		id *members = calloc(t->num_fields + 1, sizeof(id));
		uint32_t n = 0;
		for (; members != NULL && n < t->num_fields; n++) {
			const struct b2l_mtl_signature_field *f = &s->fields[t->first_field + n];
			id details = signature_type(s, f->type), name = nsstring(f->name);
			id one = details != nil ? raw_object("MTLStructMemberInternal", init) : nil;
			if (one != nil) {
				members[n] = ((id (*)(id, SEL, id, unsigned long, unsigned long, unsigned long, unsigned long, unsigned long,
				    unsigned long, unsigned long, id))objc_msgSend)(one, init, name, f->offset, s->types[f->type].data_type,
				    0, 0, 0, 0, 0, details);
			}
			objc_release(name);
			if (details != nil) {
				objc_release(details);
			}
			if (members[n] == nil) {
				break;
			}
		}
		init = S("initWithMembers:count:typeName:");
		made = members != NULL && n == t->num_fields ? raw_object("MTLStructTypeInternal", init) : nil;
		if (made != nil) {
			id name = nsstring(t->name);
			made = ((id (*)(id, SEL, const id *, unsigned long, id))objc_msgSend)(made, init, members, n, name);
			objc_release(name);
		}
		for (uint32_t i = 0; members != NULL && i < n; i++) {
			objc_release(members[i]);
		}
		free(members);
		return made;
	}
	case 2:                                                 /* an array */
		init = S("initWithArrayLength:elementType:stride:pixelFormat:aluType:details:");
		inside = of != NULL ? signature_type(s, t->element) : nil;
		made = inside != nil ? raw_object("MTLArrayTypeInternal", init) : nil;
		if (made != nil) {
			made = ((id (*)(id, SEL, unsigned long, unsigned long, unsigned long, unsigned long, unsigned long, id))objc_msgSend)(
			    made, init, t->count, of->data_type, of->data_type >= 58 && of->data_type <= 60 ? 0 : of->size, 0, 0, inside);
		}
		break;
	case 58:                                                /* a texture */
		init = S("initWithDataType:textureType:access:isDepthTexture:");
		made = of != NULL ? raw_object("MTLTextureReferenceTypeInternal", init) : nil;
		return made == nil ? nil : ((id (*)(id, SEL, unsigned long, unsigned long, unsigned long, BOOL))objc_msgSend)(made, init,
		    of->data_type, t->texture_type, t->access, t->depth != 0);
	case 59:                                                /* a sampler */
		return nil;
	case 60:                                                /* a pointer */
		init = S("initWithElementType:elementTypeDescription:access:alignment:dataSize:elementIsIndirectArgumentBuffer:isConstantBuffer:");
		inside = of != NULL ? signature_type(s, t->element) : nil;
		made = inside != nil ? raw_object("MTLPointerTypeInternal", init) : nil;
		if (made != nil) {
			made = ((id (*)(id, SEL, unsigned long, id, unsigned long, unsigned long, unsigned long, BOOL, BOOL))objc_msgSend)(
			    made, init, of->data_type, inside, 0, of->align, of->size, NO, NO);
		}
		break;
	default:
		init = S("initWithDataType:");
		made = raw_object("MTLTypeInternal", init);
		return made != nil ? ((id (*)(id, SEL, unsigned long))objc_msgSend)(made, init, t->data_type) : nil;
	}
	if (inside != nil) {
		objc_release(inside);
	}
	return made;
}

/* one argument, ours to release: bound to nothing, as Metal answers for a function that only others call */
static id
signature_argument(const struct b2l_mtl_signature *s, const struct b2l_mtl_signature_field *f)
{
	const struct b2l_mtl_signature_type *t = f->type < s->num_types ? &s->types[f->type] : NULL;
	id made = nil, name = nsstring(f->name), type = nil;
	SEL init;

	if (t == NULL) {
		;
	} else if (t->data_type == 58) {
		init = S("initWithName:access:isActive:locationIndex:arraySize:dataType:textureType:isDepthTexture:");
		made = t->element < s->num_types ? raw_object("MTLTextureBindingInternal", init) : nil;
		if (made != nil) {
			made = ((id (*)(id, SEL, id, unsigned long, BOOL, unsigned long, unsigned long, unsigned long, unsigned long, BOOL))
			    objc_msgSend)(made, init, name, t->access, NO, 0, 0, s->types[t->element].data_type, t->texture_type, t->depth != 0);
		}
	} else if (t->data_type == 59) {
		init = S("initWithName:type:access:index:active:arrayLength:");
		made = raw_object("MTLBindingInternal", init);
		if (made != nil) {
			made = ((id (*)(id, SEL, id, unsigned long, unsigned long, unsigned long, BOOL, unsigned long))objc_msgSend)(made, init,
			    name, 3, 0, 0, NO, 0);
		}
	} else if ((type = signature_type(s, f->type)) != nil) {
		init = S("initWithName:type:access:index:active:arrayLength:typeDescription:");
		made = raw_object("MTLBindingInternal", init);
		if (made != nil) {
			/* (Metal's own numbers for them: a struct, a pointer, a value) */
			made = ((id (*)(id, SEL, id, unsigned long, unsigned long, unsigned long, BOOL, unsigned long, id))objc_msgSend)(made,
			    init, name, t->data_type == 1 ? 29 : t->data_type == 60 ? 28 : 18, 0, 0, NO, 0, type);
		}
		objc_release(type);
	}
	objc_release(name);
	return made;
}

/* Under facts_lock. All of it or nothing: a function with an argument missing would be another function. */
static void
function_describe(struct function_state *f)
{
	static unsigned told;
	char why[160] = "", name[64];

	if (f->described) {
		return;
	}
	f->described = true;
	struct b2l_mtl_signature *s = mtl->function_signature(f->mf, why, sizeof(why));
	if (s != NULL) {
		static const struct b2l_mtl_signature_type nothing = { .data_type = 61 };      /* MTLDataTypeVoid's place */
		const struct b2l_mtl_signature none = { .types = (struct b2l_mtl_signature_type *)&nothing, .num_types = 1 };
		id returns = s->returns != B2L_MTL_NO_TYPE ? signature_type(s, s->returns) : signature_type(&none, 0);
		CFMutableArrayRef all = CFArrayCreateMutable(NULL, 0, &kCFTypeArrayCallBacks);
		uint32_t i = 0;
		for (; all != NULL && i < s->num_arguments; i++) {
			id one = signature_argument(s, &s->fields[s->first_argument + i]);
			if (one == nil) {
				snprintf(why, sizeof(why), "argument %u cannot be described", i);
				break;
			}
			CFArrayAppendValue(all, (const void *)one);
			objc_release(one);
		}
		if (returns != nil && all != NULL && i == s->num_arguments) {
			f->returns = returns;
			f->takes = (id)all;
		} else {
			if (why[0] == 0) {
				snprintf(why, sizeof(why), "what it returns cannot be described");
			}
			if (returns != nil) {
				objc_release(returns);
			}
			if (all != NULL) {
				CFRelease(all);
			}
		}
		free(s);
	}
	if ((f->takes != nil || why[0] != 0) && told++ < 12) {
		cstring(f->name, name, sizeof(name));
		say("function %s for others to call: %lu arguments%s%s", name, msg_u(f->takes, "count"), why[0] != 0 ? ": " : "", why);
	}
}

static id
function_returns(id self, SEL _cmd)
{
	(void)_cmd;
	struct function_state *f = state_of(self);
	if (f == NULL) {
		return nil;
	}
	pthread_mutex_lock(&facts_lock);
	function_describe(f);
	pthread_mutex_unlock(&facts_lock);
	return f->returns;
}

static id
function_takes(id self, SEL _cmd)
{
	(void)_cmd;
	(void)function_returns(self, NULL);
	struct function_state *f = state_of(self);
	return f != NULL ? f->takes : nil;
}

/* -reflectionWithOptions:: what the function binds. From the library's own table, read by Metal, as a pipeline's (above). */
static id
function_reflection(id self, SEL _cmd, unsigned long options)
{
	(void)_cmd;
	(void)options;
	struct function_state *f = state_of(self);
	if (f == NULL) {
		return nil;
	}
	pthread_mutex_lock(&facts_lock);
	if (!f->reflected) {
		SEL init = S("initWithDevice:libReflectionData:functionType:");
		unsigned left_out = 0;
		id made = raw_object("MTLFunctionReflectionInternal", init);
		dispatch_data_t data = made != nil ? reflected_data(self, 0, &left_out) : NULL;

		f->reflected = true;
		if (data != NULL) {
			f->reflection = ((id (*)(id, SEL, id, dispatch_data_t, unsigned long))objc_msgSend)(made, init,
			    msg(f->library, "device"), data, msg_u(self, "functionType"));
			dispatch_release(data);
		} else if (made != nil) {
			object_dispose(made);           /* (nothing in it yet) */
		}
	}
	id made = f->reflection;
	pthread_mutex_unlock(&facts_lock);
	return made;
}

static id
function_reflection_with(id self, SEL _cmd, unsigned long options, id where)
{
	(void)_cmd;
	(void)where;            /* archives of compiled functions: none are ours */
	return function_reflection(self, NULL, options);
}

static void
function_reflection_async(id self, SEL _cmd, unsigned long options, void (^handler)(id reflection, id error))
{
	(void)_cmd;
	id error = nil, made = function_reflection(self, NULL, options);
	if (made == nil) {
		set_error(&error, 5, "the library has no table of this function's arguments");
	}
	if (handler != NULL) {
		handler(made, error);
	}
}

/* -vertexAttributes and -stageInputAttributes: SceneKit makes its vertex descriptors of them */
static id
function_attributes_as(id self, const char *class_name)
{
	struct function_state *f = state_of(self);
	struct b2l_attribute list[B2L_MTL_MAX_ATTRIBUTES];
	size_t size = 0;
	const void *library = f != NULL ? mtl->function_library(f->mf, &size) : NULL;
	const int stage = f != NULL ? (int)mtl->function_stage(f->mf) : -1;
	const uint32_t n = library != NULL && (stage == 0 || stage == 5) ?
	    b2l_function_attributes(library, size, mtl->function_name(f->mf), list, B2L_MTL_MAX_ATTRIBUTES) : 0;
	CFMutableArrayRef all = CFArrayCreateMutable(NULL, 0, &kCFTypeArrayCallBacks);
	SEL init = S("initWithName:attributeIndex:attributeType:flags:");

	for (uint32_t i = 0; all != NULL && i < n; i++) {
		id one = raw_object(class_name, init), name = nsstring(list[i].name);
		if (one != nil) {
			one = ((id (*)(id, SEL, id, unsigned long, unsigned long, unsigned long))objc_msgSend)(one, init, name, list[i].index,
			    list[i].type, list[i].flags);
			CFArrayAppendValue(all, (const void *)one);
			objc_release(one);
		}
		objc_release(name);
	}
	return all != NULL ? objc_autorelease((id)all) : nil;
}

static id
function_vertex_attributes(id self, SEL _cmd)
{
	(void)_cmd;
	return function_attributes_as(self, "MTLVertexAttributeInternal");
}

static id
function_stage_attributes(id self, SEL _cmd)
{
	(void)_cmd;
	return function_attributes_as(self, "MTLAttributeInternal");
}

/* ---- functions joined by a graph (round 177) ---- */

/*
 * -newLibraryWithStitchedDescriptor:error:: a graph says which function's result is which argument of the next, and the answer is a
 * library with one function that does it all. SwiftUI's drawing engine makes an app's own effects so, Core Image every filter it draws
 * with the GPU. Metal's front end joins them without knowing the GPU, as it compiles a source, but only functions of its own classes:
 * each of ours is asked of a library of its own over the same bytes. What comes out is taken as in the case of a source.
 */
static id
front_function(id device, id function, char *why, size_t room)
{
	static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
	struct function_state *f = mesa_function(function) != NULL ? state_of(function) : NULL;
	struct library_state *l = f != NULL ? state_of(f->library) : NULL;
	char name[96];
	id error = nil, theirs;

	if (l == NULL) {
		snprintf(why, room, "a function that is not of this device");
		return nil;
	}
	pthread_mutex_lock(&lock);
	if (l->front == nil) {
		size_t size = 0;
		const void *bytes = mtl->function_library(f->mf, &size);
		dispatch_data_t data = bytes != NULL ? dispatch_data_create(bytes, size, NULL, DISPATCH_DATA_DESTRUCTOR_DEFAULT) : NULL;
		struct objc_super up = { device, gDeviceBase };
		if (data != NULL) {
			l->front = ((id (*)(struct objc_super *, SEL, dispatch_data_t, id *))objc_msgSendSuper)(&up,
			    S("newLibraryWithData:error:"), data, &error);
			dispatch_release(data);
		}
	}
	theirs = l->front;
	pthread_mutex_unlock(&lock);
	id asked = nsstring(mtl->function_name(f->mf)), made = nil;
	if (theirs != nil && f->values == nil) {
		made = ((id (*)(id, SEL, id))objc_msgSend)(theirs, S("newFunctionWithName:"), asked);
	} else if (theirs != nil) {
		made = ((id (*)(id, SEL, id, id, id, id, id *))objc_msgSend)(theirs,
		    S("newFunctionWithName:constantValues:functionCache:specializedName:error:"), asked, f->values, nil, f->name, &error);
	}
	objc_release(asked);
	if (made == nil) {
		char text[96] = "";
		cstring(msg(error, "localizedDescription"), text, sizeof(text));
		snprintf(why, room, "the front end has no function %s%s%s", cstring(f->name, name, sizeof(name)), text[0] != 0 ? ": " : "", text);
	}
	return made;
}

static id
device_new_library_stitched(id self, SEL _cmd, id descriptor, id *error)
{
	(void)_cmd;
	if (!gpu_ready("newLibraryWithStitchedDescriptor:error:")) {
		set_error(error, 1, "no Panfrost device");
		return nil;
	}
	char off[4];
	if (boot_arg_word("b2l_stitch=", off, sizeof(off)) && off[0] == '0') {
		set_error(error, 1, "functions are not joined here (b2l_stitch=0)");
		return nil;
	}
	static _Atomic unsigned told;
	const uint64_t t0 = now_us();
	id given = msg(descriptor, "functions"), theirs_error = nil, theirs = nil;
	const unsigned long count = msg_u(given, "count");
	id copy = msg(descriptor, "copy");
	CFMutableArrayRef functions = CFArrayCreateMutable(NULL, 0, &kCFTypeArrayCallBacks);
	CFArrayRef none = CFArrayCreate(NULL, NULL, 0, &kCFTypeArrayCallBacks);
	char why[256] = "no memory", what[96];
	unsigned long i = 0;

	snprintf(what, sizeof(what), "a library of %lu functions joined by %lu graphs", count, msg_u(msg(descriptor, "functionGraphs"), "count"));
	while (copy != nil && functions != NULL && none != NULL && i < count) {
		id one = front_function(self, msg_at(given, i), why, sizeof(why));
		if (one == nil) {
			break;
		}
		CFArrayAppendValue(functions, (const void *)one);
		objc_release(one);
		i++;
	}
	const bool ready = copy != nil && functions != NULL && none != NULL && i == count;
	const bool tell = told++ < 16;
	uint64_t from = now_us();
	if (ready) {
		struct objc_super up = { self, gDeviceBase };
		((void (*)(id, SEL, id))objc_msgSend)(copy, S("setFunctions:"), (id)functions);
		if (responds(copy, "setBinaryArchives:")) {     /* ours hold nothing the front end could use */
			((void (*)(id, SEL, id))objc_msgSend)(copy, S("setBinaryArchives:"), (id)none);
		}
		theirs = ((id (*)(struct objc_super *, SEL, id, id *))objc_msgSendSuper)(&up,
		    S("newLibraryWithStitchedDescriptor:error:"), copy, &theirs_error);
	}
	from = now_us() - from;
	if (copy != nil) {
		objc_release(copy);
	}
	if (functions != NULL) {
		CFRelease(functions);
	}
	if (none != NULL) {
		CFRelease(none);
	}
	if (!ready) {
		say("%s: %s", what, why);
		set_error(error, 1, why);
		return nil;
	}
	if (theirs == nil) {
		library_refused(theirs_error, what, from, tell, error);
		return nil;
	}
	return library_of_theirs(theirs, what, t0, from, tell, error);
}

struct stitched_call {
	id device, descriptor;
	library_handler_t handler;
};

static void
stitched_run(void *p)
{
	struct stitched_call *c = p;
	id error = nil;
	void *pool = objc_autoreleasePoolPush();
	id library = device_new_library_stitched(c->device, NULL, c->descriptor, &error);
	c->handler(library, error);
	if (library != nil) {
		objc_release(library);
	}
	Block_release(c->handler);
	objc_release(c->descriptor);
	objc_release(c->device);
	free(c);
	objc_autoreleasePoolPop(pool);
}

static void
device_new_library_stitched_async(id self, SEL _cmd, id descriptor, library_handler_t handler)
{
	(void)_cmd;
	struct stitched_call *c = handler != NULL ? calloc(1, sizeof(*c)) : NULL;
	if (c == NULL) {
		return;
	}
	c->device = objc_retain(self);
	c->descriptor = msg(descriptor, "copy");
	c->handler = Block_copy(handler);
	dispatch_async_f(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), c, stitched_run);
}

/* ---- render pipelines ---- */

struct pipeline_state {
	struct base b;
	struct b2l_mtl_render_pipeline *mp;
	struct reflected reflected;
	id device;                      /* not held: it is there as long as the process */
	char names[96];                 /* S10 port: "vertex + fragment", for the trace */
};

static void
pipeline_free(void *p)
{
	struct pipeline_state *s = p;
	if (s->mp != NULL) {
		mtl->render_pipeline_release(s->mp);
	}
	reflected_free(&s->reflected);
}

static id
pipeline_reflection(id self, SEL _cmd)
{
	(void)_cmd;
	struct pipeline_state *s = state_of(self);
	return s != NULL ? reflected_ask(&s->reflected, true, s->device, s->names) : nil;
}

static void
pipeline_dealloc(id self, SEL _cmd)
{
	(void)_cmd;
	dealloc_with(self, pipeline_free);
}

/*
 * Round 159: the shader with the functions that the descriptor links to it (MTLLinkedFunctions: `functions` and
 * `privateFunctions`), each under its own name. *made is then the caller's to release; NULL: nothing linked, and the
 * shader is as it was. RenderBox gives an icon's light, glow and masks to its own shader so, one per pipeline.
 */
static struct b2l_mtl_function *
with_linked(id descriptor, const char *which, struct b2l_mtl_function *function, struct b2l_mtl_function **made)
{
	static const char *const lists[] = { "privateFunctions", "functions" };
	struct b2l_mtl_linked linked[B2L_MTL_MOST_LINKED];
	char names[B2L_MTL_MOST_LINKED][96];
	uint32_t count = 0;
	id l = function != NULL && responds(descriptor, which) ? msg(descriptor, which) : nil;

	*made = NULL;
	for (unsigned i = 0; l != nil && i < sizeof(lists) / sizeof(lists[0]); i++) {
		id list = responds(l, lists[i]) ? msg(l, lists[i]) : nil;
		const unsigned long n = list != nil ? msg_u(list, "count") : 0;
		for (unsigned long k = 0; k < n && count < B2L_MTL_MOST_LINKED; k++) {
			id one = msg_at(list, k);
			linked[count].function = mesa_function(one);
			if (linked[count].function != NULL) {
				cstring(msg(one, "name"), names[count], sizeof(names[count]));
				linked[count].name = names[count];
				count++;
			}
		}
	}
	if (count == 0) {
		return function;
	}
	char why[128] = "";
	*made = mtl->function_linked(function, linked, count, why, sizeof(why));
	static unsigned told;
	if (*made == NULL || __atomic_fetch_add(&told, 1, __ATOMIC_RELAXED) < 12) {
		say("%s: %u functions linked, the first %s (%s)%s%s", mtl->function_name(function), count, names[0],
		    mtl->function_name(linked[0].function), *made == NULL ? ": NOT DONE, " : "", why);
	}
	return *made != NULL ? *made : function;
}

static id
device_new_render_pipeline_options(id self, SEL _cmd, id d, unsigned long options, id *reflection, id *error)
{
	(void)_cmd;
	(void)options;
	if (reflection != NULL) {
		*reflection = nil;
	}
	if (!gpu_ready("newRenderPipelineStateWithDescriptor:error:")) {
		set_error(error, 1, "no Panfrost device");
		return nil;
	}
	struct b2l_mtl_render_pipeline_desc desc;
	memset(&desc, 0, sizeof(desc));
	desc.vertex = mesa_function(msg(d, "vertexFunction"));
	desc.fragment = mesa_function(msg(d, "fragmentFunction"));
	id colors = msg(d, "colorAttachments");
	for (unsigned i = 0; i < B2L_MTL_MAX_COLORS; i++) {
		id c = msg_at(colors, i);
		struct b2l_mtl_color_desc *o = &desc.color[i];
		o->pixel_format = (uint32_t)msg_u(c, "pixelFormat");
		o->blend = msg_b(c, "isBlendingEnabled");
		o->rgb_op = (uint32_t)msg_u(c, "rgbBlendOperation");
		o->alpha_op = (uint32_t)msg_u(c, "alphaBlendOperation");
		o->src_rgb = (uint32_t)msg_u(c, "sourceRGBBlendFactor");
		o->dst_rgb = (uint32_t)msg_u(c, "destinationRGBBlendFactor");
		o->src_alpha = (uint32_t)msg_u(c, "sourceAlphaBlendFactor");
		o->dst_alpha = (uint32_t)msg_u(c, "destinationAlphaBlendFactor");
		o->write_mask = (uint32_t)msg_u(c, "writeMask");
	}
	desc.depth_format = (uint32_t)msg_u(d, "depthAttachmentPixelFormat");
	desc.stencil_format = (uint32_t)msg_u(d, "stencilAttachmentPixelFormat");
	desc.sample_count = (uint32_t)msg_u(d, responds(d, "rasterSampleCount") ? "rasterSampleCount" : "sampleCount");
	desc.topology_class = (uint32_t)msg_u(d, "inputPrimitiveTopology");
	desc.alpha_to_coverage = msg_b(d, "isAlphaToCoverageEnabled");
	desc.rasterization = !responds(d, "isRasterizationEnabled") || msg_b(d, "isRasterizationEnabled");
	/* S10 port, M2c: the label, which b2l_mtl.c reads for the tests'
	 * "b2l:keep" and "b2l:no-psiz" probes. */
	cstring(msg(d, "label"), desc.label, sizeof(desc.label));
	id vd = msg(d, "vertexDescriptor");
	if (vd != nil) {
		desc.vertex_descriptor = true;
		id attributes = msg(vd, "attributes"), layouts = msg(vd, "layouts");
		for (unsigned i = 0; i < B2L_MTL_MAX_ATTRIBUTES; i++) {
			id a = msg_at(attributes, i);
			desc.attribute[i].format = (uint32_t)msg_u(a, "format");
			desc.attribute[i].offset = (uint32_t)msg_u(a, "offset");
			desc.attribute[i].buffer = (uint32_t)msg_u(a, "bufferIndex");
		}
		for (unsigned i = 0; i < B2L_MTL_MAX_BUFFERS; i++) {
			id l = msg_at(layouts, i);
			desc.layout[i].stride = (uint32_t)msg_u(l, "stride");
			desc.layout[i].step_function = (uint32_t)msg_u(l, "stepFunction");
			desc.layout[i].step_rate = (uint32_t)msg_u(l, "stepRate");
		}
	}
	char vname[128], fname[128];
	cstring(msg(msg(d, "vertexFunction"), "name"), vname, sizeof(vname));
	cstring(msg(msg(d, "fragmentFunction"), "name"), fname, sizeof(fname));
	if (desc.vertex == NULL) {
		say("render pipeline %s + %s: the vertex function is not one of ours", vname, fname);
		set_error(error, 1, "no vertex function of this device");
		return nil;
	}
	struct b2l_mtl_pipeline_report report;
	char why[192] = "";
	struct b2l_mtl_function *linked[2];
	desc.vertex = with_linked(d, "vertexLinkedFunctions", desc.vertex, &linked[0]);
	desc.fragment = with_linked(d, "fragmentLinkedFunctions", desc.fragment, &linked[1]);
	struct b2l_mtl_render_pipeline *mp = mtl->render_pipeline_new(mdev, &desc, &report, why, sizeof(why));
	for (unsigned i = 0; i < 2; i++) {
		if (linked[i] != NULL) {
			mtl->function_release(linked[i]);       /* (the pipeline holds its own) */
		}
	}
	if (mp == NULL) {
		say("render pipeline %s + %s refused: %s", vname, fname, why);
		set_error(error, 1, why);
		return nil;
	}
	struct pipeline_state *s = calloc(1, sizeof(*s));
	if (s == NULL) {
		mtl->render_pipeline_release(mp);
		return nil;
	}
	s->mp = mp;
	s->device = self;
	id functions[2] = { msg(d, "vertexFunction"), msg(d, "fragmentFunction") };
	for (unsigned i = 0; i < 2; i++) {
		s->reflected.functions[i] = functions[i] != nil ? objc_retain(functions[i]) : nil;
	}
	snprintf(s->names, sizeof(s->names), "%s + %s", vname, fname);
	/* Round 129: the colour attachments after the first, for the first 8
	 * pipelines of a process that have any. RenderBox's uber pipeline writes
	 * three and reads them back, and the line below showed only the first:
	 * whether 1 and 2 have a format and a write mask was never in a log. */
	static unsigned described_more;
	unsigned more_colours = 0;
	for (unsigned i = 1; i < B2L_MTL_MAX_COLORS; i++) {
		more_colours += desc.color[i].pixel_format != 0;
	}
	if (more_colours != 0 && trace_wanted() && __atomic_fetch_add(&described_more, 1, __ATOMIC_RELAXED) < 8) {
		for (unsigned i = 1; i < B2L_MTL_MAX_COLORS; i++) {
			const struct b2l_mtl_color_desc *c = &desc.color[i];
			if (c->pixel_format != 0) {
				say("pipeline %s: colour %u format %u blend %d (rgb %u: %u,%u; alpha %u: %u,%u) write mask 0x%x",
				    s->names, i, c->pixel_format, c->blend, c->rgb_op, c->src_rgb, c->dst_rgb, c->alpha_op,
				    c->src_alpha, c->dst_alpha, c->write_mask);
			}
		}
	}
	/* S10 port: what each pipeline writes (boot 71: Core Animation's left
	 * the target zero); the first 24 of a process. */
	static unsigned described;
	if (trace_wanted() && __atomic_fetch_add(&described, 1, __ATOMIC_RELAXED) < 8) {
		const struct b2l_mtl_color_desc *c0 = &desc.color[0];
		say("pipeline %s: colour 0 format %u blend %d (rgb %u: %u,%u; alpha %u: %u,%u) write mask 0x%x; "
		    "depth %u stencil %u samples %u", s->names, c0->pixel_format, c0->blend, c0->rgb_op, c0->src_rgb,
		    c0->dst_rgb, c0->alpha_op, c0->src_alpha, c0->dst_alpha, c0->write_mask, desc.depth_format,
		    desc.stencil_format, desc.sample_count);
		for (unsigned i = 0; desc.vertex_descriptor && i < B2L_MTL_MAX_ATTRIBUTES; i++) {
			if (desc.attribute[i].format != 0) {
				unsigned b = desc.attribute[i].buffer;
				say("pipeline %s: attribute %u format %u offset %u buffer %u (stride %u, step %u)", s->names, i,
				    desc.attribute[i].format, desc.attribute[i].offset, b,
				    b < B2L_MTL_MAX_BUFFERS ? desc.layout[b].stride : 0,
				    b < B2L_MTL_MAX_BUFFERS ? desc.layout[b].step_function : 0);
			}
		}
	}
	id made = make_object(gRenderPipelineClass, s);
	reflected_give(made, reflection);
	return made;
}

static id
device_new_render_pipeline(id self, SEL _cmd, id d, id *error)
{
	return device_new_render_pipeline_options(self, _cmd, d, 0, NULL, error);
}

/* The serial queue completion handlers and event listeners run on. */
static dispatch_queue_t handler_queue;
static pthread_once_t handler_once = PTHREAD_ONCE_INIT;

static void
handler_queue_make(void)
{
	handler_queue = dispatch_queue_create("dev.b2l.metal.completion", NULL);
	dispatch_queue_set_specific(handler_queue, &handler_queue, &handler_queue, NULL);       /* "am I on it?" */
}

/* ---- events, fences, heaps, residency sets, binary archives (M2b) ---- */

/*
 * MTLEvent / MTLSharedEvent: a value. A command buffer's encodeSignalEvent
 * sets it when the buffer has run (commit, which returns with the GPU's work
 * done); encodeWaitForEvent needs nothing (one queue, run in order).
 * Listeners are called on their own dispatch queue once the value reaches
 * theirs. An event the kernel made (round 143: IOSurfaceSharedEvent, or
 * Metal's own class over one, which a port gives) is told in its own way.
 */
typedef void (^listener_block_t)(id, uint64_t);

/*
 * Round 127: a list that grows. The listeners of an event and the handlers and
 * signals of a command buffer had room for 32, and the 33rd was dropped without
 * a word. iOS 27's QuartzCore releases each image it deletes (up to three
 * textures) in a block of its own given to addScheduledHandler:, so whatever
 * was dropped stayed in the GPU's memory until backboardd ended: in boot 127
 * the purge gave back 67 MB at first and nothing later on.
 */
struct growing {
	void *at;
	unsigned count, room;
};

/* A new element at the end, zeroed; NULL only when there is no memory. */
static void *
grow_one(struct growing *g, size_t each)
{
	if (g->count == g->room) {
		const unsigned room = g->room != 0 ? g->room * 2 : 8;
		void *larger = calloc(room, each);
		if (larger == NULL) {
			return NULL;
		}
		if (g->count != 0) {
			memcpy(larger, g->at, g->count * each);
		}
		free(g->at);
		g->at = larger;
		g->room = room;
	}
	void *slot = (char *)g->at + g->count++ * each;
	memset(slot, 0, each);
	return slot;
}

struct listener {
	uint64_t value;
	id queue;                               /* retained dispatch queue */
	listener_block_t block;
};

struct event_state {
	struct base b;
	pthread_mutex_t lock;
	uint64_t value;
	struct growing listeners;               /* struct listener */
};

struct listener_call {
	listener_block_t block;
	id event;
	uint64_t value;
};

/* S10 port: boot 70's listener was never called; these say where it stops. */
static unsigned listener_logs;

static void
listener_run(void *context)
{
	struct listener_call *c = context;
	if (__atomic_fetch_add(&listener_logs, 1, __ATOMIC_RELAXED) < 16) {
		say("event listener: block runs, value %llu", (unsigned long long)c->value);
	}
	void *pool = objc_autoreleasePoolPush();
	c->block(c->event, c->value);
	objc_autoreleasePoolPop(pool);
	Block_release(c->block);
	objc_release(c->event);
	free(c);
}

static void
listener_fire(id event, id queue, listener_block_t block, uint64_t value)
{
	struct listener_call *c = calloc(1, sizeof(*c));
	if (c == NULL) {
		return;
	}
	c->block = Block_copy(block);
	c->event = objc_retain(event);
	c->value = value;
	if (__atomic_fetch_add(&listener_logs, 1, __ATOMIC_RELAXED) < 16) {
		say("event listener: dispatched for value %llu on %s", (unsigned long long)value,
		    queue != nil ? "the listener's queue" : "the completion queue");
	}
	if (queue != nil) {
		dispatch_async_f((dispatch_queue_t)queue, c, listener_run);
	} else {
		pthread_once(&handler_once, handler_queue_make);
		dispatch_async_f(handler_queue, c, listener_run);
	}
}

static void
event_free(void *p)
{
	struct event_state *s = p;
	struct listener *l = s->listeners.at;
	for (unsigned i = 0; i < s->listeners.count; i++) {
		Block_release(l[i].block);
		if (l[i].queue != nil) {
			objc_release(l[i].queue);
		}
	}
	free(l);
	pthread_mutex_destroy(&s->lock);
}

static void
event_dealloc(id self, SEL _cmd)
{
	(void)_cmd;
	dealloc_with(self, event_free);
}

static id
event_make(Class cls)
{
	struct event_state *s = calloc(1, sizeof(*s));
	if (s == NULL) {
		return nil;
	}
	pthread_mutex_init(&s->lock, NULL);
	id o = make_object(cls, s);
	if (o == nil) {
		event_free(s);
		free(s);
	}
	return o;
}

static id
device_new_event(id self, SEL _cmd)
{
	(void)self;
	(void)_cmd;
	return event_make(gEventClass);
}

static id
device_new_shared_event(id self, SEL _cmd)
{
	(void)self;
	(void)_cmd;
	return event_make(gSharedEventClass);
}

/* iOS 27's QuartzCore asks for its shared events with MTLSharedEventOptions; none change ours. */
static id
device_new_shared_event_options(id self, SEL _cmd, unsigned long options)
{
	(void)options;
	return device_new_shared_event(self, _cmd);
}

/* The value set, and the listeners it reaches called. */
static void
event_signal(id event, uint64_t value)
{
	struct event_state *s = state_of(event);
	if (s == NULL) {
		if (event != nil && responds(event, "setSignaledValue:")) {
			((void (*)(id, SEL, uint64_t))objc_msgSend)(event, S("setSignaledValue:"), value);
		}
		return;
	}
	pthread_mutex_lock(&s->lock);
	s->value = value;
	if (s->listeners.count && __atomic_fetch_add(&listener_logs, 1, __ATOMIC_RELAXED) < 16) {
		say("event: value %llu, %u listeners waiting", (unsigned long long)value, s->listeners.count);
	}
	struct listener *l = s->listeners.at;
	for (unsigned i = 0; i < s->listeners.count;) {
		if (l[i].value <= value) {
			listener_fire(event, l[i].queue, l[i].block, value);
			Block_release(l[i].block);
			if (l[i].queue != nil) {
				objc_release(l[i].queue);
			}
			l[i] = l[--s->listeners.count];
		} else {
			i++;
		}
	}
	pthread_mutex_unlock(&s->lock);
}

static uint64_t
event_value(id self, SEL _cmd)
{
	(void)_cmd;
	struct event_state *s = state_of(self);
	if (s == NULL) {
		return 0;
	}
	pthread_mutex_lock(&s->lock);
	uint64_t v = s->value;
	pthread_mutex_unlock(&s->lock);
	return v;
}

static void
event_set_value(id self, SEL _cmd, uint64_t value)
{
	(void)_cmd;
	event_signal(self, value);
}

static void
event_notify(id self, SEL _cmd, id listener, uint64_t value, listener_block_t block)
{
	(void)_cmd;
	struct event_state *s = state_of(self);
	id queue = listener != nil ? msg(listener, "dispatchQueue") : nil;
	if (__atomic_fetch_add(&listener_logs, 1, __ATOMIC_RELAXED) < 16) {
		say("event listener: %s at value %llu, state %s, block %s, queue %s",
		    listener != nil ? class_getName(object_getClass(listener)) : "nil listener",
		    (unsigned long long)value, s != NULL ? "found" : "MISSING", block != NULL ? "set" : "NULL",
		    queue != nil ? class_getName(object_getClass(queue)) : "nil");
	}
	if (s == NULL || block == NULL) {
		return;
	}
	pthread_mutex_lock(&s->lock);
	if (value <= s->value) {
		uint64_t now = s->value;
		pthread_mutex_unlock(&s->lock);
		listener_fire(self, queue, block, now);
		return;
	}
	struct listener *l = grow_one(&s->listeners, sizeof(*l));
	if (l != NULL) {
		l->value = value;
		l->queue = queue != nil ? objc_retain(queue) : nil;
		l->block = Block_copy(block);
	}
	pthread_mutex_unlock(&s->lock);
}

/* waitUntilSignaledValue:timeoutMS: polled; YES once it is reached. */
static bool
event_wait(id self, SEL _cmd, uint64_t value, uint64_t timeout_ms)
{
	for (uint64_t waited = 0;; waited++) {
		if (event_value(self, _cmd) >= value) {
			return true;
		}
		if (waited >= timeout_ms) {
			return false;
		}
		usleep(1000);
	}
}

static id
fence_make(id self, SEL _cmd)
{
	(void)self;
	(void)_cmd;
	struct base *s = calloc(1, sizeof(*s));
	id o = s != NULL ? make_object(gFenceClass, s) : nil;
	if (o == nil) {
		free(s);
	}
	return o;
}

/* MTLHeap: Metal's sub-allocation; here each resource is a GPU allocation of
 * its own and the heap counts what it has handed out against its size. */
struct heap_state {
	struct base b;
	unsigned long size, options, type;
	_Atomic unsigned long used;
};

/* `resource` takes `bytes` of the heap, until it goes or is made aliasable. */
static void
heap_charge(id heap, id resource, unsigned long bytes)
{
	struct heap_state *s = state_of(heap);
	struct base *b = state_of(resource);
	if (s != NULL && b != NULL) {
		b->heap = objc_retain(heap);
		b->heap_bytes = bytes;
		s->used += bytes;
	}
}

/*
 * Round 144: once for each resource. What was given out was never given back:
 * a heap kept for one frame after another (Metal Performance Shaders' own for
 * its temporary images) was full after a while, and every buffer asked of it
 * nil from then on.
 */
static void
heap_give_back(struct base *b)
{
	struct heap_state *s = state_of(b->heap);
	const unsigned long bytes = atomic_exchange(&b->heap_bytes, 0);
	if (s != NULL) {
		s->used -= bytes;
	}
}

static void
resource_make_aliasable(id self, SEL _cmd)
{
	(void)_cmd;
	struct base *b = state_of(self);
	if (b != NULL && b->heap != nil) {
		heap_give_back(b);
	}
}

static void
heap_dealloc(id self, SEL _cmd)
{
	(void)_cmd;
	dealloc_with(self, NULL);
}

static id
device_new_heap(id self, SEL _cmd, id d)
{
	(void)self;
	(void)_cmd;
	struct heap_state *s = calloc(1, sizeof(*s));
	if (s == NULL) {
		return nil;
	}
	s->size = msg_u(d, "size");
	s->type = msg_u(d, "type");
	s->options = msg_u(d, "storageMode") << 4 | msg_u(d, "cpuCacheMode") | msg_u(d, "hazardTrackingMode") << 8;
	id o = make_object(gHeapClass, s);
	if (o == nil) {
		free(s);
	}
	return o;
}

#define HEAP_FIELD(fn, expr)                                      \
	static unsigned long fn(id self, SEL _cmd)                \
	{                                                         \
		(void)_cmd;                                       \
		struct heap_state *s = state_of(self);            \
		return s != NULL ? (unsigned long)(expr) : 0;     \
	}
HEAP_FIELD(heap_size, s->size)
HEAP_FIELD(heap_used, s->used)
HEAP_FIELD(heap_type, s->type)
HEAP_FIELD(heap_options, s->options)
HEAP_FIELD(heap_storage_mode, (s->options >> 4) & 0xf)
HEAP_FIELD(heap_cache_mode, s->options & 0xf)
HEAP_FIELD(heap_hazard_mode, (s->options >> 8) & 0x3)

static unsigned long
heap_available(id self, SEL _cmd, unsigned long alignment)
{
	(void)alignment;
	struct heap_state *s = state_of(self);
	(void)_cmd;
	const unsigned long used = s != NULL ? s->used : 0;
	return s != NULL && s->size > used ? s->size - used : 0;
}

static id
heap_new_buffer(id self, SEL _cmd, unsigned long length, unsigned long options)
{
	struct heap_state *s = state_of(self);
	if (s == NULL || s->used + length > s->size) {
		if (first_time(_cmd)) {
			say("heap of %lu bytes: no room for a buffer of %lu", s != NULL ? s->size : 0, length);
		}
		return nil;
	}
	id b = buffer_make(length, NULL, options, "-[MTLHeap newBufferWithLength:options:]");
	if (b != nil) {
		heap_charge(self, b, (length + 255) & ~255ul);
	}
	return b;
}

static id
heap_new_buffer_offset(id self, SEL _cmd, unsigned long length, unsigned long options, unsigned long offset)
{
	/* Round 144: in a placement heap (type 1) the caller says where, and may put one over another */
	const struct heap_state *s = state_of(self);
	if (s != NULL && s->type == 1 && length <= s->size && offset <= s->size - length) {
		return buffer_make(length, NULL, options, "-[MTLHeap newBufferWithLength:options:offset:]");
	}
	return heap_new_buffer(self, _cmd, length, options);
}

static id
heap_new_texture(id self, SEL _cmd, id descriptor)
{
	id t = device_new_texture(gDevice, _cmd, descriptor);
	struct texture_state *ts = state_of(t);
	if (ts != NULL) {
		heap_charge(self, t, (mtl->texture_allocated_size(ts->mt) + 4095) & ~4095ul);
	}
	return t;
}

static id
heap_new_texture_offset(id self, SEL _cmd, id descriptor, unsigned long offset)
{
	(void)offset;
	return heap_new_texture(self, _cmd, descriptor);
}

typedef struct {
	unsigned long size, align;
} mtl_size_align;

static mtl_size_align
device_heap_buffer_size(id self, SEL _cmd, unsigned long length, unsigned long options)
{
	(void)self;
	(void)_cmd;
	(void)options;
	mtl_size_align r = { (length + 255) & ~255ul, 256 };
	return r;
}

/* An upper bound: 16 bytes a pixel over every level and slice. */
static mtl_size_align
device_heap_texture_size(id self, SEL _cmd, id d)
{
	(void)self;
	(void)_cmd;
	unsigned long pixels = ONE(msg_u(d, "width")) * ONE(msg_u(d, "height")) * ONE(msg_u(d, "depth")) *
	    ONE(msg_u(d, "arrayLength")) * ONE(msg_u(d, "sampleCount"));
	unsigned long bytes = pixels * 16 * (msg_u(d, "mipmapLevelCount") > 1 ? 2 : 1);
	mtl_size_align r = { (bytes + 4095) & ~4095ul, 4096 };
	return r;
}

/* MTLResidencySet: every allocation here is resident; nothing to track. */
static id
device_new_residency_set(id self, SEL _cmd, id descriptor, id *error)
{
	(void)self;
	(void)_cmd;
	(void)descriptor;
	(void)error;
	struct base *s = calloc(1, sizeof(*s));
	id o = s != NULL ? make_object(gResidencySetClass, s) : nil;
	if (o == nil) {
		free(s);
	}
	return o;
}

static void
object_ignore_pointer_count(id self, SEL _cmd, const void *objects, unsigned long count)
{
	(void)self;
	(void)_cmd;
	(void)objects;
	(void)count;
}

/* MTLBinaryArchive: nothing is kept (Panfrost compiles each pipeline), and
 * adding to it succeeds so that the caller goes on to make its pipeline. */
static id
device_new_binary_archive(id self, SEL _cmd, id descriptor, id *error)
{
	(void)self;
	(void)_cmd;
	(void)descriptor;
	(void)error;
	struct base *s = calloc(1, sizeof(*s));
	id o = s != NULL ? make_object(gBinaryArchiveClass, s) : nil;
	if (o == nil) {
		free(s);
	}
	return o;
}

static bool
archive_add(id self, SEL _cmd, id descriptor, id *error)
{
	(void)self;
	(void)_cmd;
	(void)descriptor;
	if (error != NULL) {
		*error = nil;
	}
	return true;
}

static bool
archive_add_function(id self, SEL _cmd, id descriptor, id library, id *error)
{
	(void)library;
	return archive_add(self, _cmd, descriptor, error);
}

static bool
archive_serialize(id self, SEL _cmd, id url, id *error)
{
	(void)self;
	(void)_cmd;
	(void)url;
	set_error(error, 1, "this device keeps no binary archives");
	return false;
}

/* ---- compute pipelines (M2b) ---- */

struct compute_state {
	struct base b;
	struct b2l_mtl_compute_pipeline *mp;
	struct b2l_mtl_compute_report report;
	struct reflected reflected;
	id device;                      /* not held */
};

static void
compute_free(void *p)
{
	struct compute_state *s = p;
	if (s->mp != NULL) {
		mtl->compute_pipeline_release(s->mp);
	}
	reflected_free(&s->reflected);
}

static id
compute_reflection(id self, SEL _cmd)
{
	(void)_cmd;
	struct compute_state *s = state_of(self);
	return s != NULL ? reflected_ask(&s->reflected, false, s->device,
	    mtl->function_name(mesa_function(s->reflected.functions[0]))) : nil;
}

static void
compute_dealloc(id self, SEL _cmd)
{
	(void)_cmd;
	dealloc_with(self, compute_free);
}

/* (descriptor: nil when only the function was given) */
static id
compute_make(id device, id function, id descriptor, id *reflection, id *error)
{
	if (!gpu_ready("newComputePipelineStateWithFunction:error:")) {
		set_error(error, 1, "no Panfrost device");
		return nil;
	}
	struct b2l_mtl_function *mf = mesa_function(function);
	char name[128];
	cstring(msg(function, "name"), name, sizeof(name));
	if (mf == NULL) {
		say("compute pipeline %s: the function is not one of ours", name);
		set_error(error, 1, "no kernel function of this device");
		return nil;
	}
	struct compute_state *s = calloc(1, sizeof(*s));
	struct b2l_mtl_function *linked = NULL;
	char why[192] = "";
	mf = with_linked(descriptor, "linkedFunctions", mf, &linked);
	if (s != NULL) {
		s->mp = mtl->compute_pipeline_new(mdev, mf, &s->report, why, sizeof(why));
	}
	if (linked != NULL) {
		mtl->function_release(linked);
	}
	if (s == NULL || s->mp == NULL) {
		say("compute pipeline %s refused: %s", name, why);
		set_error(error, 1, why[0] != 0 ? why : "out of memory");
		free(s);
		return nil;
	}
	s->device = device;
	s->reflected.functions[0] = objc_retain(function);
	id o = make_object(gComputePipelineClass, s);
	if (o == nil) {
		compute_free(s);
		free(s);
	}
	reflected_give(o, reflection);
	return o;
}

static id
device_new_compute(id self, SEL _cmd, id function, id *error)
{
	(void)_cmd;
	return compute_make(self, function, nil, NULL, error);
}

static id
device_new_compute_options(id self, SEL _cmd, id function, unsigned long options, id *reflection, id *error)
{
	(void)_cmd;
	(void)options;
	if (reflection != NULL) {
		*reflection = nil;
	}
	return compute_make(self, function, nil, reflection, error);
}

static id
device_new_compute_descriptor(id self, SEL _cmd, id descriptor, id *error)
{
	(void)_cmd;
	return compute_make(self, msg(descriptor, "computeFunction"), descriptor, NULL, error);
}

static id
device_new_compute_descriptor_options(id self, SEL _cmd, id descriptor, unsigned long options, id *reflection,
    id *error)
{
	(void)_cmd;
	(void)options;
	if (reflection != NULL) {
		*reflection = nil;
	}
	return compute_make(self, msg(descriptor, "computeFunction"), descriptor, reflection, error);
}

/* The completion-handler forms: made at once, the handler called before
 * returning (Metal allows either). */
static void
device_new_compute_async(id self, SEL _cmd, id function, void (^handler)(id, id))
{
	(void)_cmd;
	id error = nil;
	id p = compute_make(self, function, nil, NULL, &error);
	if (handler != NULL) {
		handler(p, error);
	}
	if (p != nil) {
		objc_release(p);
	}
}

/* Round 179: the other three. The base class hands them to Apple's compiler, which there is none of here: the message went to
 * nil and the handler was never called, so who waited for it (ComputeGraph, RealityKit, VFX) waited for ever. */
static void
device_new_compute_descriptor_async(id self, SEL _cmd, id descriptor, void (^handler)(id, id))
{
	(void)_cmd;
	id error = nil;
	id p = compute_make(self, msg(descriptor, "computeFunction"), descriptor, NULL, &error);
	if (handler != NULL) {
		handler(p, error);
	}
	if (p != nil) {
		objc_release(p);
	}
}

static void
compute_make_told(id self, id function, id descriptor, unsigned long options, void (^handler)(id, id, id))
{
	id error = nil, reflection = nil;
	id p = compute_make(self, function, descriptor, options != 0 ? &reflection : NULL, &error);
	if (handler != NULL) {
		handler(p, reflection, error);
	}
	if (p != nil) {
		objc_release(p);
	}
}

static void
device_new_compute_options_async(id self, SEL _cmd, id function, unsigned long options, void (^handler)(id, id, id))
{
	(void)_cmd;
	compute_make_told(self, function, nil, options, handler);
}

static void
device_new_compute_descriptor_options_async(id self, SEL _cmd, id descriptor, unsigned long options,
    void (^handler)(id, id, id))
{
	(void)_cmd;
	compute_make_told(self, msg(descriptor, "computeFunction"), descriptor, options, handler);
}

static void
device_new_render_async(id self, SEL _cmd, id descriptor, void (^handler)(id, id))
{
	id error = nil;
	id p = device_new_render_pipeline_options(self, _cmd, descriptor, 0, NULL, &error);
	if (handler != NULL) {
		handler(p, error);
	}
	if (p != nil) {
		objc_release(p);
	}
}

static void
device_new_render_options_async(id self, SEL _cmd, id descriptor, unsigned long options,
    void (^handler)(id, id, id))
{
	id error = nil, reflection = nil;
	id p = device_new_render_pipeline_options(self, _cmd, descriptor, options, options != 0 ? &reflection : NULL, &error);
	if (handler != NULL) {
		handler(p, reflection, error);
	}
	if (p != nil) {
		objc_release(p);
	}
}

#define COMPUTE_FIELD(fn, expr)                                   \
	static unsigned long fn(id self, SEL _cmd)                \
	{                                                         \
		(void)_cmd;                                       \
		struct compute_state *s = state_of(self);         \
		return s != NULL ? (unsigned long)(expr) : 0;     \
	}
COMPUTE_FIELD(compute_max_threads, s->report.max_threads)
COMPUTE_FIELD(compute_simd_width, s->report.simd_width != 0 ? s->report.simd_width : 8)
COMPUTE_FIELD(compute_threadgroup_bytes, s->report.threadgroup_bytes)

static unsigned long
compute_imageblock_length(id self, SEL _cmd, mtl_size dimensions)
{
	(void)self;
	(void)_cmd;
	(void)dimensions;
	return 0;
}

static struct b2l_mtl_compute_pipeline *
mesa_compute(id state)
{
	return state != nil && object_getClass(state) == gComputePipelineClass ?
	    ((struct compute_state *)state_of(state))->mp : NULL;
}


/* ---- command buffers ---- */

enum {
	CB_NOT_ENQUEUED = 0, CB_ENQUEUED = 1, CB_COMMITTED = 2, CB_SCHEDULED = 3, CB_COMPLETED = 4, CB_ERROR = 5,
};

typedef void (^handler_t)(id);

struct signal {
	id event;                               /* retained */
	uint64_t value;
};

#define MAX_PRESENTS 4

struct cmdbuf_state {
	struct base b;
	struct b2l_mtl_cmdbuf *mc;
	id queue;                       /* retained */
	struct growing completed, scheduled;    /* handler_t, copied blocks */
	bool handled;                   /* the completed ones have all been called (handlers_lock) */
	bool sent;                      /* round 148: the GPU has all of it (handlers_lock) */
	bool over;                      /* and is done with it, and so are we (handlers_lock) */
	bool told;                      /* the scheduled ones have been called, before the rest (cmdbuf_leave) */
	unsigned long status;
	id error;                       /* retained NSError */
	bool committed;
	double gpu_start, gpu_end;
	struct growing signals;                 /* struct signal: encodeSignalEvent:value: */
	/* S10 port: the buffers a traced encoder bound (one per stage and
	 * index, the last offset), read again at each draw and at commit: boot
	 * 73's Core Animation uniforms were zero when they were bound. */
	struct watched {
		id buffer;              /* retained */
		unsigned long offset;
		uint32_t stage, index;
	} watch[8];
	unsigned num_watch;
	/* Boot 100: the widgets drew black. A traced command buffer's first
	 * colour targets, read back at a few points once its work is done.
	 * Boot 101: RenderBox's uber_fragment writes three outputs and reads
	 * three back (framebuffer fetch); targets 1 and 2 are read as well. */
	id probe_texture;               /* retained */
	unsigned long number;           /* round 125: which one of this process, from commit on */
	id probe_more[2];               /* retained: colour targets 1 and 2 */
	/* Round 124: -presentDrawable: and its two kin, done when the work is. */
	struct presented {
		id drawable;            /* retained */
		double time;
		enum { PRESENT_NOW, PRESENT_AT, PRESENT_AFTER } when;
	} present[MAX_PRESENTS];
	unsigned num_present;
	_Atomic(id) dictionary;         /* -userDictionary, retained */
};

static void
handlers_free(struct growing *g)
{
	handler_t *h = g->at;
	for (unsigned i = 0; i < g->count; i++) {
		Block_release(h[i]);
	}
	free(h);
	*g = (struct growing){ 0 };
}

static void
cmdbuf_free(void *p)
{
	struct cmdbuf_state *s = p;
	if (s->mc != NULL) {
		mtl->cmdbuf_release(s->mc);
	}
	handlers_free(&s->completed);
	handlers_free(&s->scheduled);
	if (s->queue != nil) {
		objc_release(s->queue);
	}
	if (s->error != nil) {
		objc_release(s->error);
	}
	struct signal *signals = s->signals.at;
	for (unsigned i = 0; i < s->signals.count; i++) {
		objc_release(signals[i].event);
	}
	free(signals);
	for (unsigned i = 0; i < s->num_watch; i++) {
		objc_release(s->watch[i].buffer);
	}
	if (s->probe_texture != nil) {
		objc_release(s->probe_texture);
	}
	for (unsigned i = 0; i < 2; i++) {
		if (s->probe_more[i] != nil) {
			objc_release(s->probe_more[i]);
		}
	}
	for (unsigned i = 0; i < s->num_present; i++) {
		objc_release(s->present[i].drawable);
	}
	if (s->dictionary != nil) {
		objc_release(s->dictionary);
	}
}

/* The first 64 bytes as 32-bit words: floats, matrices, colours. */
static void
bytes_line(const char *what, const void *bytes, unsigned long length, unsigned long index)
{
	char text[16 * 9 + 1] = "";
	const uint8_t *p = bytes;
	for (unsigned long i = 0; p != NULL && i + 4 <= length && i < 64; i += 4) {
		uint32_t w = (uint32_t)p[i] | (uint32_t)p[i + 1] << 8 | (uint32_t)p[i + 2] << 16 | (uint32_t)p[i + 3] << 24;
		size_t at = strlen(text);
		snprintf(text + at, sizeof(text) - at, " %08x", w);
	}
	say("ca: %s bytes %lu: %lu bytes:%s", what, index, length, text);
}

/* What the watched buffers hold now (the first 64 bytes at the offset of
 * each, and 64 more for the uniforms of buffer 2 and up). */
static unsigned watch_lines;

static void
watch_dump(struct cmdbuf_state *c, const char *when)
{
	for (unsigned i = 0; c != NULL && i < c->num_watch; i++) {
		const struct watched *w = &c->watch[i];
		unsigned long length = msg_u(w->buffer, "length");
		const uint8_t *p = ((const uint8_t *(*)(id, SEL))objc_msgSend)(w->buffer, S("contents"));
		if (p == NULL || w->offset >= length) {
			continue;
		}
		unsigned long left = length - w->offset;
		for (unsigned long part = 0; part < (w->index >= 2 ? 2u : 1u) && part * 64 < left; part++) {
			if (__atomic_fetch_add(&watch_lines, 1, __ATOMIC_RELAXED) >= 64) {
				return;
			}
			char what[64];
			snprintf(what, sizeof(what), "%s, %s buffer %u at %lu", when,
			    w->stage == B2L_MTL_VERTEX ? "vertex" : "fragment", w->index, w->offset + part * 64);
			bytes_line(what, p + w->offset + part * 64, left - part * 64 < 64 ? left - part * 64 : 64, w->index);
		}
	}
}

static void
cmdbuf_dealloc(id self, SEL _cmd)
{
	(void)_cmd;
	dealloc_with(self, cmdbuf_free);
}

static id
queue_command_buffer(id self, SEL _cmd)
{
	(void)_cmd;
	if (!gpu_ready("commandBuffer")) {
		return nil;
	}
	struct cmdbuf_state *s = calloc(1, sizeof(*s));
	struct b2l_mtl_cmdbuf *mc = s != NULL ? mtl->cmdbuf_new(mdev) : NULL;
	if (mc == NULL) {
		free(s);
		return nil;
	}
	s->mc = mc;
	s->queue = objc_retain(self);
	id o = make_object(gCommandBufferClass, s);
	if (o == nil) {
		cmdbuf_free(s);
		free(s);
		return nil;
	}
	return objc_autorelease(o);
}

static id
queue_command_buffer_descriptor(id self, SEL _cmd, id descriptor)
{
	(void)descriptor;
	return queue_command_buffer(self, _cmd);
}

static void cmdbuf_show(id self, const struct cmdbuf_state *s);

/* The lists of handlers of every command buffer: any thread may add one. */
static pthread_mutex_t handlers_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t handlers_cond = PTHREAD_COND_INITIALIZER;         /* a command buffer over, or handled */
static unsigned handlers_waiting;                                       /* threads in cmdbuf_wait_for */

/* The I-th completed handler of S; NULL once there is none left, and from then on nobody will look again. */
static handler_t
cmdbuf_next_completed(struct cmdbuf_state *s, unsigned i)
{
	pthread_mutex_lock(&handlers_lock);
	handler_t handler = i < s->completed.count ? ((handler_t *)s->completed.at)[i] : NULL;
	s->handled = handler == NULL;
	pthread_mutex_unlock(&handlers_lock);
	return handler;
}

/* A command buffer is over, or its handlers have been called: whoever waits for it looks again. */
static void
cmdbuf_tell(void)
{
	pthread_mutex_lock(&handlers_lock);
	if (handlers_waiting != 0) {
		pthread_cond_broadcast(&handlers_cond);
	}
	pthread_mutex_unlock(&handlers_lock);
}

/*
 * Round 174: once a command buffer's handlers have been called Metal lets go
 * of them, and of all that its commands used. Kept until the object went, a
 * handler that names its own command buffer (to read its gpuEndTime, say) held
 * it for good, and with it the textures, buffers and drawables of that frame.
 */
static void
cmdbuf_let_go(struct cmdbuf_state *s)
{
	pthread_mutex_lock(&handlers_lock);
	struct growing completed = s->completed, scheduled = s->scheduled;
	s->completed = s->scheduled = (struct growing){ 0 };
	pthread_mutex_unlock(&handlers_lock);
	handlers_free(&completed);
	handlers_free(&scheduled);
	while (s->num_present != 0) {
		objc_release(s->present[--s->num_present].drawable);
	}
	mtl->cmdbuf_release(s->mc);             /* nobody records after commit */
	s->mc = NULL;
}

/* On the completion queue: the drawables, the handlers, then the reference
 * commit took. */
static void
cmdbuf_handlers(void *context)
{
	id self = context;
	struct cmdbuf_state *s = state_of(self);
	void *pool = objc_autoreleasePoolPush();
	if (s != NULL && s->num_present != 0) {
		cmdbuf_show(self, s);
	}
	for (unsigned i = 0; s != NULL && !s->told && i < s->scheduled.count; i++) {
		((handler_t *)s->scheduled.at)[i](self);
	}
	handler_t handler;
	for (unsigned i = 0; s != NULL && (handler = cmdbuf_next_completed(s, i)) != NULL; i++) {
		handler(self);
	}
	cmdbuf_tell();
	if (s != NULL) {
		cmdbuf_let_go(s);
	}
	objc_autoreleasePoolPop(pool);
	objc_release(self);
}

static unsigned long committed_count;

static void texture_get(id self, SEL _cmd, void *bytes, unsigned long bytes_per_row, mtl_region region,
    unsigned long level);

/* Boot 100: what a traced command buffer left in its first colour target:
 * the middle and four points near the corners, for 4-byte formats (eight
 * command buffers a process). */
static unsigned probe_lines;

/* 4-byte colour formats: RGBA8 (70, 71), BGRA8 (80, 81), RG16Float (65), R32 (53-55), RGB10A2 (90). */
static bool
probe_format(unsigned long format)
{
	return format == 70 || format == 71 || format == 80 || format == 81 || format == 65 || format == 53 ||
	    format == 54 || format == 55 || format == 90;
}

static void
probe_pixels(id cmdbuf, id texture, unsigned long n, unsigned target)
{
	const unsigned long w = msg_u(texture, "width"), h = msg_u(texture, "height");
	const unsigned long format = msg_u(texture, "pixelFormat");
	if (w < 4 || h < 4 || !probe_format(format) || __atomic_fetch_add(&probe_lines, 1, __ATOMIC_RELAXED) >= 24) {
		return;
	}
	const unsigned long xs[5] = { w / 2, 1, w - 2, 1, w - 2 }, ys[5] = { h / 2, 1, 1, h - 2, h - 2 };
	uint32_t px[5] = { 0 };
	for (unsigned i = 0; i < 5; i++) {
		mtl_region r = { { xs[i], ys[i], 0 }, { 1, 1, 1 } };
		texture_get(texture, S("getBytes:bytesPerRow:fromRegion:mipmapLevel:"), &px[i], 4, r, 0);
	}
	char label[48] = "";
	cstring(msg(cmdbuf, "label"), label, sizeof(label));
	say("probe: command buffer %lu \"%s\": colour %u %lux%lu format %lu: middle %08x, corners %08x %08x %08x %08x",
	    n, label, target, w, h, format, px[0], px[1], px[2], px[3], px[4]);
}

/* A committed command buffer that the GPU is done with. On the thread that committed it, or left_main. */
static void
cmdbuf_finish(id self, struct cmdbuf_state *s, int result, uint64_t gpu_us, const char *why)
{
	const unsigned long n = s->number;
	s->gpu_end = s->gpu_start + (double)gpu_us / 1e6;
	/* M3: backboardd draws every frame; errors after the first 32 and the
	 * rest are counted, with one line every 600 command buffers. */
	static unsigned long error_count;
	static unsigned long long gpu_total_us;
	__atomic_add_fetch(&gpu_total_us, gpu_us, __ATOMIC_RELAXED);
	if (result != 0) {
		s->status = CB_ERROR;
		/* MTLCommandBufferErrorInternal (1) */
		s->error = objc_retain(make_error("MTLCommandBufferErrorDomain", 1, why));
		if (__atomic_add_fetch(&error_count, 1, __ATOMIC_RELAXED) <= 32) {
			say("command buffer %lu: error: %s", n, why);
		}
	} else {
		s->status = CB_COMPLETED;
		/* S10 port: labelled buffers too (the test labels markers around
		 * CARenderer's frame; Core Animation may label its own). */
		static unsigned labelled_logs;
		if (trace_wanted()) {
			id label = n > 8 ? msg(self, "label") : nil;
			if (n <= 8) {
				say("command buffer %lu: done in %llu us", n, (unsigned long long)gpu_us);
			} else if (label != nil && __atomic_fetch_add(&labelled_logs, 1, __ATOMIC_RELAXED) < 32) {
				char text[64] = "";
				CFStringGetCString((CFStringRef)label, text, sizeof(text), kCFStringEncodingUTF8);
				say("command buffer %lu \"%s\": done in %llu us", n, text, (unsigned long long)gpu_us);
			}
		}
	}
	if (n % 600 == 0) {
		say("command buffers: %lu so far, %lu errors, GPU %llu ms in all", n,
		    __atomic_load_n(&error_count, __ATOMIC_RELAXED),
		    __atomic_load_n(&gpu_total_us, __ATOMIC_RELAXED) / 1000);
	}
	if (s->status == CB_COMPLETED && s->probe_texture != nil) {
		probe_pixels(self, s->probe_texture, n, 0);
		for (unsigned i = 0; i < 2; i++) {
			if (s->probe_more[i] != nil) {
				probe_pixels(self, s->probe_more[i], n, i + 1);
			}
		}
	}
	/* the GPU's work is done: the events this buffer signals take their values */
	const struct signal *signals = s->signals.at;
	for (unsigned i = 0; i < s->signals.count; i++) {
		event_signal(signals[i].event, signals[i].value);
	}
	pthread_mutex_lock(&handlers_lock);
	s->sent = s->over = true;
	pthread_mutex_unlock(&handlers_lock);
	cmdbuf_tell();
	pthread_once(&handler_once, handler_queue_make);
	dispatch_async_f(handler_queue, objc_retain(self), cmdbuf_handlers);
}

/*
 * Round 148 (xnu-overlay/iokit/Kernel/arm/b2l_ahead.h): in the process that
 * shows the pictures a commit comes back with the GPU still at work, as on an
 * iPhone, and what comes after the GPU is done here, by a thread that waits
 * for one command buffer after the other. While any is on the list the next
 * ones go there too, finished or not: Core Animation counts the pictures that
 * are done in their completed handlers, and the count must not go back. A
 * commit with LEFT_MOST before it waits for the first of them.
 */
#define LEFT_MOST 8
struct left_work {
	struct left_work *next;
	id cmdbuf;                      /* retained */
	uint64_t left, from_us, gpu_us; /* left 0: the GPU was done when commit put it here */
	int result;
	char why[192];
};
static pthread_mutex_t left_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t left_more = PTHREAD_COND_INITIALIZER, left_room = PTHREAD_COND_INITIALIZER;
static struct left_work *left_first, *left_last;
static unsigned left_count;             /* on the list, the one in hand included */

static void
left_one(struct left_work *w)
{
	if (w->left != 0) {
		mtl->work_wait(w->left);
		w->gpu_us = now_us() - w->from_us;
	}
	void *pool = objc_autoreleasePoolPush();
	cmdbuf_finish(w->cmdbuf, state_of(w->cmdbuf), w->result, w->gpu_us, w->why);
	objc_autoreleasePoolPop(pool);
	pthread_mutex_lock(&left_lock);
	left_first = w->next;
	left_last = left_first == NULL ? NULL : left_last;
	left_count--;
	pthread_cond_broadcast(&left_room);
	pthread_mutex_unlock(&left_lock);
	objc_release(w->cmdbuf);
	free(w);
}

static void *
left_main(void *unused)
{
	(void)unused;
	pthread_setname_np("b2l-mtl-left");
	for (;;) {
		pthread_mutex_lock(&left_lock);
		while (left_first == NULL) {
			pthread_cond_wait(&left_more, &left_lock);
		}
		struct left_work *w = left_first;
		pthread_mutex_unlock(&left_lock);
		left_one(w);
	}
	return NULL;
}

/* Under left_lock. */
static bool
left_thread(void)
{
	static bool made;
	pthread_attr_t attributes;
	pthread_t thread;
	if (!made && pthread_attr_init(&attributes) == 0) {
		pthread_attr_setdetachstate(&attributes, PTHREAD_CREATE_DETACHED);
		pthread_attr_set_qos_class_np(&attributes, QOS_CLASS_USER_INTERACTIVE, 0);
		made = pthread_create(&thread, &attributes, left_main, NULL) == 0;
		pthread_attr_destroy(&attributes);
		say("commit: from now on a command buffer is left to the GPU%s", made ? ", a thread waits for it" :
		    "; no thread to wait for it: each is waited for");
	}
	return made;
}

static void
cmdbuf_told_scheduled(void *context)
{
	id self = context;
	struct cmdbuf_state *s = state_of(self);
	void *pool = objc_autoreleasePoolPush();
	for (unsigned i = 0; s != NULL && i < s->scheduled.count; i++) {
		((handler_t *)s->scheduled.at)[i](self);
	}
	objc_autoreleasePoolPop(pool);
	objc_release(self);
}

/* The rest of a commit to left_main: false when there is none to leave, and the GPU is done with it. */
static bool
cmdbuf_leave(id self, struct cmdbuf_state *s, uint64_t left, uint64_t from_us, int result, uint64_t gpu_us, const char *why)
{
	pthread_mutex_lock(&left_lock);
	struct left_work *w = (left != 0 || left_count != 0) && left_thread() ? calloc(1, sizeof(*w)) : NULL;
	while (w != NULL && left_count >= LEFT_MOST) {
		pthread_cond_wait(&left_room, &left_lock);
	}
	pthread_mutex_unlock(&left_lock);
	if (w == NULL) {
		if (left != 0) {
			mtl->work_wait(left);
		}
		return false;
	}
	*w = (struct left_work){ .cmdbuf = objc_retain(self), .left = left, .from_us = from_us, .gpu_us = gpu_us, .result = result };
	snprintf(w->why, sizeof(w->why), "%s", why);
	/* scheduled: said now, before anything can say completed */
	s->status = CB_SCHEDULED;
	pthread_mutex_lock(&handlers_lock);
	s->sent = true;
	pthread_mutex_unlock(&handlers_lock);
	cmdbuf_tell();
	s->told = true;
	if (s->scheduled.count != 0) {
		pthread_once(&handler_once, handler_queue_make);
		dispatch_async_f(handler_queue, objc_retain(self), cmdbuf_told_scheduled);
	}
	pthread_mutex_lock(&left_lock);
	if (left_last != NULL) {
		left_last->next = w;
	} else {
		left_first = w;
	}
	left_last = w;
	left_count++;
	pthread_cond_signal(&left_more);
	pthread_mutex_unlock(&left_lock);
	return true;
}

static void
cmdbuf_commit(id self, SEL _cmd)
{
	(void)_cmd;
	struct cmdbuf_state *s = state_of(self);
	if (s == NULL || s->committed) {
		return;
	}
	s->committed = true;
	s->status = CB_COMMITTED;
	watch_dump(s, "at commit");
	uint64_t gpu_us = 0, left = 0;
	char why[192] = "";
	/* Round 144: the host's clock (CACurrentMediaTime), which Metal's times are in, not the calendar's */
	const uint64_t from_us = now_us();
	const int result = mtl->cmdbuf_submit(s->mc, &gpu_us, &left, why, sizeof(why));
	s->gpu_start = (double)from_us / 1e6;
	s->number = __atomic_add_fetch(&committed_count, 1, __ATOMIC_RELAXED);
	if (!cmdbuf_leave(self, s, left, from_us, result, left != 0 ? 0 : gpu_us, why)) {
		cmdbuf_finish(self, s, result, left != 0 ? now_us() - from_us : gpu_us, why);
	}
}

/*
 * Round 163 (boot 177): the two commits that wait for the submission answer
 * whether it took place. They went to -commit, which answers nothing, and Core
 * Animation read what was left in the register, a no. After a no it gives the
 * buffer its scheduled handlers late (cmdbuf_add_scheduled), and those were
 * thrown away: the thread that draws a leaving application's window on a
 * surface of its own waited for one of them for good. The window was black on
 * its way to the Home page and in the switcher, and backboardd kept a picture
 * of the whole screen, 12 MB, each time.
 */
static bool
cmdbuf_commit_submitted(id self, SEL _cmd)
{
	cmdbuf_commit(self, _cmd);
	const struct cmdbuf_state *s = state_of(self);
	return s != NULL && s->sent;
}

static void
cmdbuf_encode_signal(id self, SEL _cmd, id event, uint64_t value)
{
	struct cmdbuf_state *s = state_of(self);
	if (s == NULL || s->committed || event == nil) {
		return;
	}
	const bool ours = state_of(event) != NULL && (object_getClass(event) == gEventClass ||
	    object_getClass(event) == gSharedEventClass);
	if (!ours && (slot_of(event) != NULL || !responds(event, "setSignaledValue:"))) {
		if (first_time(_cmd)) {
			say("-%s: %s is not this device's", sel_getName(_cmd), class_getName(object_getClass(event)));
		}
		return;
	}
	struct signal *signal = grow_one(&s->signals, sizeof(*signal));
	if (signal != NULL) {
		signal->event = objc_retain(event);
		signal->value = value;
	}
}

static void
cmdbuf_encode_signal_agents(id self, SEL _cmd, id event, uint64_t value, uint64_t agents)
{
	(void)agents;
	cmdbuf_encode_signal(self, _cmd, event, value);
}

/* One queue whose buffers run in order at commit: a wait for a value an
 * earlier buffer signals needs nothing; one for a value nothing has
 * signalled yet cannot be honoured (logged once). */
static void
cmdbuf_encode_wait(id self, SEL _cmd, id event, uint64_t value)
{
	(void)self;
	if (event != nil && state_of(event) != NULL && (object_getClass(event) == gEventClass ||
	    object_getClass(event) == gSharedEventClass) && event_value(event, _cmd) < value &&
	    __atomic_load_n(&left_count, __ATOMIC_RELAXED) == 0 /* round 148: else one before it may signal it */ && first_time(_cmd)) {
		say("-%s: value %llu not signalled yet, not waited for", sel_getName(_cmd), (unsigned long long)value);
	}
}

/* Any thread may add a handler; the log says each time a buffer has twice as
 * many as any before it, from 33 on (those past 32 used to be lost). */
static void
cmdbuf_add_handler(id self, SEL _cmd, struct growing *g, handler_t handler)
{
	static unsigned next = 33;
	unsigned count = 0;
	pthread_mutex_lock(&handlers_lock);
	handler_t *slot = grow_one(g, sizeof(*slot));
	if (slot != NULL) {
		*slot = Block_copy(handler);
		if (g->count >= next) {
			count = g->count;
			next = (g->count - 1) * 2 + 1;
		}
	}
	pthread_mutex_unlock(&handlers_lock);
	if (slot == NULL) {
		say("-%s: no memory for a handler of %s", sel_getName(_cmd), class_getName(object_getClass(self)));
	} else if (count != 0) {
		say("-%s: %u handlers in one command buffer (before round 127 those past 32 were lost)",
		    sel_getName(_cmd), count);
	}
}

/*
 * One more handler for a buffer that has been committed. PAST says, under the
 * lock, that nobody will look at LIST again: it is called here and now then.
 */
static void
cmdbuf_add_late(id self, struct growing *list, const bool *past, handler_t handler)
{
	handler_t mine = Block_copy(handler);
	pthread_mutex_lock(&handlers_lock);
	handler_t *slot = *past ? NULL : grow_one(list, sizeof(*slot));
	if (slot != NULL) {
		*slot = mine;
	}
	pthread_mutex_unlock(&handlers_lock);
	if (slot == NULL) {                     /* too late for the list, or no memory: better early than never */
		mine(self);
		Block_release(mine);
	}
}

static void
cmdbuf_add_completed(id self, SEL _cmd, handler_t handler)
{
	struct cmdbuf_state *s = state_of(self);
	if (s == NULL || handler == NULL) {
		return;
	}
	if (s->committed) {
		cmdbuf_add_late(self, &s->completed, &s->handled, handler);
	} else {
		cmdbuf_add_handler(self, _cmd, &s->completed, handler);
	}
}

/*
 * Round 143 (boot 146): -__waitUntilCompletedAsync:, what Swift's "await
 * commandBuffer.completed()" is. The block is called once the buffer is over:
 * after the other handlers, or here and now when that has been already, which
 * is the one difference from -addCompletedHandler: (it comes after commit as a
 * rule). The stand-in for what is missing never called it, and the task of
 * Weather that waited so stayed there for good.
 */
static void
cmdbuf_when_completed(id self, SEL _cmd, handler_t handler)
{
	(void)_cmd;
	struct cmdbuf_state *s = state_of(self);
	if (s != NULL && handler != NULL) {
		cmdbuf_add_late(self, &s->completed, &s->handled, handler);
	}
}

/* And -__waitUntilScheduledAsync:, "await commandBuffer.scheduled()" (round 176, after Scion's 8639ed9a5). */
static void
cmdbuf_when_scheduled(id self, SEL _cmd, handler_t handler)
{
	(void)_cmd;
	struct cmdbuf_state *s = state_of(self);
	if (s != NULL && handler != NULL) {
		cmdbuf_add_late(self, &s->scheduled, &s->sent, handler);
	}
}

/* Metal takes one after the commit too, and Core Animation has some to give then (cmdbuf_commit_submitted). */
static void
cmdbuf_add_scheduled(id self, SEL _cmd, handler_t handler)
{
	struct cmdbuf_state *s = state_of(self);
	if (s == NULL || handler == NULL) {
		return;
	}
	if (s->committed) {
		cmdbuf_add_late(self, &s->scheduled, &s->sent, handler);
	} else {
		cmdbuf_add_handler(self, _cmd, &s->scheduled, handler);
	}
}

/*
 * Round 124: -presentDrawable: was not here at all, and the stand-in for what
 * is missing answers nothing: a program that shows its drawables this way drew
 * every frame and showed none. Metal sends the drawable -present once the
 * buffer is scheduled; here the GPU's work is over by then.
 */
static void
cmdbuf_present_when(id self, id drawable, int when, double time)
{
	struct cmdbuf_state *s = state_of(self);
	if (s == NULL || s->committed || drawable == nil) {
		return;
	}
	if (s->num_present >= MAX_PRESENTS) {
		say("-presentDrawable: more than %u in one command buffer, the rest not shown", MAX_PRESENTS);
		return;
	}
	struct presented *p = &s->present[s->num_present++];
	p->drawable = objc_retain(drawable);
	p->time = time;
	p->when = when;
}

static void
cmdbuf_present(id self, SEL _cmd, id drawable)
{
	(void)_cmd;
	cmdbuf_present_when(self, drawable, PRESENT_NOW, 0);
}

static void
cmdbuf_present_at(id self, SEL _cmd, id drawable, double time)
{
	(void)_cmd;
	cmdbuf_present_when(self, drawable, PRESENT_AT, time);
}

static void
cmdbuf_present_after(id self, SEL _cmd, id drawable, double time)
{
	(void)_cmd;
	cmdbuf_present_when(self, drawable, PRESENT_AFTER, time);
}

static void texture_text(id texture, char *out, size_t size);

static void
cmdbuf_show(id self, const struct cmdbuf_state *s)
{
	static const char *const how[] = { "present", "presentAtTime:", "presentAfterMinimumDuration:" };
	for (unsigned i = 0; i < s->num_present; i++) {
		const struct presented *p = &s->present[i];
		/*
		 * Round 125 (boot 124): Maps' map is still black with its drawables
		 * shown. The first six of a process: what is shown, and what its
		 * texture holds at that moment (drawn black, or drawn and lost on
		 * the way to the screen).
		 */
		static unsigned said;
		if (trace_wanted() && __atomic_fetch_add(&said, 1, __ATOMIC_RELAXED) < 6) {
			id texture = class_respondsToSelector(object_getClass(p->drawable), S("texture")) ?
			    msg(p->drawable, "texture") : nil;
			char text[96];
			texture_text(texture, text, sizeof(text));
			say("command buffer %lu: %s of a %s, texture %s", s->number, how[p->when],
			    class_getName(object_getClass(p->drawable)), text);
			if (texture != nil && mesa_texture(texture) != NULL) {
				probe_pixels(self, texture, s->number, 9);
			}
		}
		if (p->when == PRESENT_NOW) {
			((void (*)(id, SEL))objc_msgSend)(p->drawable, S(how[p->when]));
		} else {
			((void (*)(id, SEL, double))objc_msgSend)(p->drawable, S(how[p->when]), p->time);
		}
	}
}

/*
 * Round 124 (boot 123): -userDictionary. Metal Performance Shaders keeps the
 * list of its encoders in it: puts the list in, lets go of its own hold on it
 * and adds to it. With no dictionary the list was already freed by then, and
 * Weather ended inside objc_msgSend. Made at the first request, as Metal does.
 */
static id
cmdbuf_user_dictionary(id self, SEL _cmd)
{
	(void)_cmd;
	struct cmdbuf_state *s = state_of(self);
	if (s == NULL) {
		return nil;
	}
	if (s->dictionary == nil) {
		id made = ((send0_t)objc_msgSend)((id)objc_getClass("NSMutableDictionary"), S("new"));
		id none = nil;
		if (!atomic_compare_exchange_strong(&s->dictionary, &none, made)) {
			objc_release(made);
		}
	}
	return s->dictionary;
}

static unsigned long
cmdbuf_status(id self, SEL _cmd)
{
	(void)_cmd;
	struct cmdbuf_state *s = state_of(self);
	return s != NULL ? s->status : CB_NOT_ENQUEUED;
}

static id
cmdbuf_error(id self, SEL _cmd)
{
	(void)_cmd;
	struct cmdbuf_state *s = state_of(self);
	return s != NULL ? s->error : nil;
}

static id
cmdbuf_queue(id self, SEL _cmd)
{
	(void)_cmd;
	struct cmdbuf_state *s = state_of(self);
	return s != NULL ? s->queue : nil;
}

static void
cmdbuf_enqueue(id self, SEL _cmd)
{
	(void)_cmd;
	struct cmdbuf_state *s = state_of(self);
	if (s != NULL && s->status == CB_NOT_ENQUEUED) {
		s->status = CB_ENQUEUED;
	}
}

/* Until *flag of a command buffer is set, `us` at most; false: it was not. */
static bool
cmdbuf_wait_for(const bool *flag, uint64_t us)
{
	const uint64_t until = now_us() + us;
	pthread_mutex_lock(&handlers_lock);
	handlers_waiting++;
	for (uint64_t now; !*flag && (now = now_us()) < until;) {
		const struct timespec left = { (time_t)((until - now) / 1000000), (long)((until - now) % 1000000 * 1000) };
		pthread_cond_timedwait_relative_np(&handlers_cond, &handlers_lock, &left);
	}
	handlers_waiting--;
	const bool set = *flag;
	pthread_mutex_unlock(&handlers_lock);
	return set;
}

/*
 * -waitUntilScheduled, -waitUntilCompleted. Where the GPU's work is done when
 * commit returns (everywhere but in the process that shows the pictures, round
 * 148) the thread that committed has nothing to wait for but the handlers.
 * Round 144: another thread has: it went on, and read the result,
 * with the commit still in progress on the first one. And Metal comes back
 * from -waitUntilCompleted after the completed handlers, which often keep what
 * the waiting thread takes next.
 *
 * All handlers are called on one queue here, Metal has one for each command
 * queue: a handler that waits for another buffer's would wait for itself, so
 * on that queue only the work is waited for; and a wait that came to nothing
 * once is not tried again in this process.
 *
 * Round 159 (boot 175): VFX, which draws Weather's sky, waits on one thread for
 * a buffer that another has not committed yet. Metal waits all the same (its
 * two methods look at nothing but "scheduled" and "completed"); here the wait
 * came back at once, with the buffer's work not even sent. A buffer nobody ever
 * commits holds an iPhone for good and this phone 10 s, once in a process.
 */
static bool
cmdbuf_wait_until(id self, bool scheduled)
{
	static bool never;
	struct cmdbuf_state *s = state_of(self);
	if (s == NULL) {
		return false;
	}
	const bool early = !s->committed;
	if (early && __atomic_load_n(&never, __ATOMIC_RELAXED)) {
		return false;
	}
	const uint64_t t0 = now_us();
	if (!cmdbuf_wait_for(scheduled ? &s->sent : &s->over, 10000000)) {
		if (early) {
			__atomic_store_n(&never, true, __ATOMIC_RELAXED);
		}
		say("a command buffer waited for, %s after 10 s", early ? "not committed before the wait and not over" : "not over");
		return false;
	}
	if (early && first_time(S("waitUntilCompleted before commit"))) {
		say("waitUntilCompleted before another thread's commit: %llu us", (unsigned long long)(now_us() - t0));
	}
	const uint64_t us = now_us() - t0;
	if (us >= 1000 && first_time(S("waitUntilCompleted on another thread"))) {
		say("waitUntilCompleted: %llu us, for the GPU or another thread's commit",
		    (unsigned long long)us);
	}
	return true;
}

static void
cmdbuf_wait_scheduled(id self, SEL _cmd)
{
	(void)_cmd;
	cmdbuf_wait_until(self, true);
}

static void
cmdbuf_wait(id self, SEL _cmd)
{
	(void)_cmd;
	static bool never;
	if (!cmdbuf_wait_until(self, false) || __atomic_load_n(&never, __ATOMIC_RELAXED) ||
	    dispatch_get_specific(&handler_queue) != NULL) {
		return;
	}
	struct cmdbuf_state *s = state_of(self);
	pthread_mutex_lock(&handlers_lock);
	const bool any = s->completed.count != 0;
	pthread_mutex_unlock(&handlers_lock);
	if (any && !cmdbuf_wait_for(&s->handled, 1000000)) {
		__atomic_store_n(&never, true, __ATOMIC_RELAXED);
		say("waitUntilCompleted: the completed handlers did not end in 1 s; not waited for from now on");
	}
}

static double
cmdbuf_gpu_start(id self, SEL _cmd)
{
	(void)_cmd;
	struct cmdbuf_state *s = state_of(self);
	return s != NULL ? s->gpu_start : 0;
}

static double
cmdbuf_gpu_end(id self, SEL _cmd)
{
	(void)_cmd;
	struct cmdbuf_state *s = state_of(self);
	return s != NULL ? s->gpu_end : 0;
}

/* ---- encoders ---- */

struct encoder_state {
	struct base b;
	id cmdbuf;                      /* retained */
	bool ended;
	bool trace;                     /* S10 port: Core Animation's, logged ("ca:" lines) */
	id visibility;                  /* the pass's visibilityResultBuffer, retained */
};

static void
encoder_free(void *p)
{
	struct encoder_state *s = p;
	if (s->cmdbuf != nil) {
		objc_release(s->cmdbuf);
	}
	if (s->visibility != nil) {
		objc_release(s->visibility);
	}
}

static void
encoder_dealloc(id self, SEL _cmd)
{
	(void)_cmd;
	dealloc_with(self, encoder_free);
}

/* The command buffer an encoder records into, while it may. */
static struct b2l_mtl_cmdbuf *
recording(id encoder)
{
	struct encoder_state *e = state_of(encoder);
	struct cmdbuf_state *c = e != NULL && !e->ended ? state_of(e->cmdbuf) : NULL;
	return c != NULL && !c->committed ? c->mc : NULL;
}

/*
 * S10 port: boot 71's CARenderer frame ran two draws and a fragment job but
 * left its target zero. The encoders of command buffers labelled
 * com.apple.coreanimation log what they are told ("ca:" lines, 600 of them
 * a process): the pass, pipelines, buffers and bytes, textures, viewport,
 * scissor, raster state and draws.
 */
static unsigned trace_lines;

static bool
tracing(id encoder)
{
	struct encoder_state *e = state_of(encoder);
	return e != NULL && e->trace && __atomic_fetch_add(&trace_lines, 1, __ATOMIC_RELAXED) < 600;
}

/* Boot 100: RenderBox's widgets drew black; its "RBLayer" command buffers
 * are traced as well, their first eight encoders a process.
 * Round 125 (boot 124): and the first sixteen encoders of Maps and of
 * Weather, whatever the label: Maps' map is black with every pipeline made,
 * every command buffer done and its drawables shown. */
static unsigned rb_traced, whole_traced;

static bool
traced_cmdbuf(id cmdbuf)
{
	static int whole = -1;
	if (!trace_wanted()) {
		return false;
	}
	if (whole < 0) {
		whole = strcmp(getprogname(), "Maps") == 0 || strcmp(getprogname(), "Weather") == 0;
	}
	if (whole > 0 && __atomic_fetch_add(&whole_traced, 1, __ATOMIC_RELAXED) < 16) {
		return true;
	}
	char label[64] = "";
	cstring(msg(cmdbuf, "label"), label, sizeof(label));
	if (strncmp(label, "com.apple.coreanimation", 23) == 0) {
		return true;
	}
	return strcmp(label, "RBLayer") == 0 && __atomic_fetch_add(&rb_traced, 1, __ATOMIC_RELAXED) < 8;
}

/* "WxH format F" of a texture, or what it is when it is not ours. */
static void
texture_text(id texture, char *out, size_t size)
{
	if (texture == nil) {
		snprintf(out, size, "nil");
	} else if (mesa_texture(texture) == NULL) {
		snprintf(out, size, "%s (not ours)", class_getName(object_getClass(texture)));
	} else {
		snprintf(out, size, "%p %lux%lu format %lu", (void *)texture, msg_u(texture, "width"),
		    msg_u(texture, "height"), msg_u(texture, "pixelFormat"));
	}
}

static id
encoder_make(Class cls, id cmdbuf)
{
	struct encoder_state *e = calloc(1, sizeof(*e));
	if (e == NULL) {
		return nil;
	}
	e->cmdbuf = objc_retain(cmdbuf);
	id o = make_object(cls, e);
	if (o == nil) {
		encoder_free(e);
		free(e);
		return nil;
	}
	return objc_autorelease(o);
}

static void
attachment_of(id a, struct b2l_mtl_attachment *out)
{
	memset(out, 0, sizeof(*out));
	id texture = msg(a, "texture");
	if (texture == nil) {
		return;
	}
	out->texture = mesa_texture(texture);
	if (out->texture == NULL && first_time(S("foreign attachment"))) {
		say("render pass: an attachment that is not this device's texture (%s)",
		    class_getName(object_getClass(texture)));
	}
	out->level = (uint32_t)msg_u(a, "level");
	out->slice = (uint32_t)msg_u(a, "slice");
	out->depth_plane = (uint32_t)msg_u(a, "depthPlane");
	out->load = (uint32_t)msg_u(a, "loadAction");
	out->store = (uint32_t)msg_u(a, "storeAction");
	id resolve = msg(a, "resolveTexture");
	if (resolve != nil) {
		out->resolve = mesa_texture(resolve);
		out->resolve_level = (uint32_t)msg_u(a, "resolveLevel");
		out->resolve_slice = (uint32_t)msg_u(a, "resolveSlice");
		out->resolve_depth_plane = (uint32_t)msg_u(a, "resolveDepthPlane");
	}
}

typedef struct {
	double red, green, blue, alpha;
} mtl_clear_color;

static id
cmdbuf_render_encoder(id self, SEL _cmd, id pass)
{
	(void)_cmd;
	struct cmdbuf_state *c = state_of(self);
	if (c == NULL || c->committed || gRenderEncoderClass == Nil) {
		return nil;
	}
	struct b2l_mtl_pass_desc desc;
	memset(&desc, 0, sizeof(desc));
	id colors = msg(pass, "colorAttachments");
	for (unsigned i = 0; i < B2L_MTL_MAX_COLORS; i++) {
		id a = msg_at(colors, i);
		attachment_of(a, &desc.color[i]);
		if (desc.color[i].texture != NULL) {
			mtl_clear_color cc = ((mtl_clear_color (*)(id, SEL))objc_msgSend)(a, S("clearColor"));
			desc.color[i].clear[0] = cc.red;
			desc.color[i].clear[1] = cc.green;
			desc.color[i].clear[2] = cc.blue;
			desc.color[i].clear[3] = cc.alpha;
		}
	}
	id depth = msg(pass, "depthAttachment"), stencil = msg(pass, "stencilAttachment");
	attachment_of(depth, &desc.depth);
	desc.depth.clear[0] = msg_d(depth, "clearDepth");
	attachment_of(stencil, &desc.stencil);
	desc.stencil.clear_stencil = (uint32_t)msg_u(stencil, "clearStencil");
	desc.width = (uint32_t)msg_u(pass, "renderTargetWidth");
	desc.height = (uint32_t)msg_u(pass, "renderTargetHeight");
	mtl->cmdbuf_pass_begin(c->mc, &desc);
	id encoder = encoder_make(gRenderEncoderClass, self);
	struct encoder_state *e = encoder != nil ? state_of(encoder) : NULL;
	id seen = msg(pass, "visibilityResultBuffer");
	if (e != NULL && seen != nil) {
		e->visibility = objc_retain(seen);
	}
	if (e != NULL && traced_cmdbuf(self)) {
		e->trace = true;
		id first = msg(msg_at(colors, 0), "texture");
		id resolved = msg(msg_at(colors, 0), "resolveTexture");
		if (resolved != nil && mesa_texture(resolved) != NULL) {
			first = resolved;       /* round 125: what several samples end in, which can be read */
		}
		if (first != nil && c->probe_texture == nil && mesa_texture(first) != NULL) {
			c->probe_texture = objc_retain(first);
			for (unsigned k = 0; k < 2; k++) {
				id more = msg(msg_at(colors, k + 1), "texture");
				if (more != nil && mesa_texture(more) != NULL) {
					c->probe_more[k] = objc_retain(more);
				}
			}
		}
		for (unsigned i = 0; i < B2L_MTL_MAX_COLORS; i++) {
			id a = msg_at(colors, i);
			id t = msg(a, "texture");
			if (t == nil || !tracing(encoder)) {
				continue;
			}
			char text[96], into[96] = "";
			texture_text(t, text, sizeof(text));
			id r = msg(a, "resolveTexture");
			if (r != nil) {
				texture_text(r, into, sizeof(into));
			}
			say("ca: render pass colour %u: %s (%lu samples) level %u slice %u load %u store %u clear %g %g %g %g%s%s",
			    i, text, msg_u(t, "sampleCount"), desc.color[i].level, desc.color[i].slice, desc.color[i].load,
			    desc.color[i].store, desc.color[i].clear[0], desc.color[i].clear[1], desc.color[i].clear[2],
			    desc.color[i].clear[3], r != nil ? ", resolved into " : "", into);
		}
		if (tracing(encoder)) {
			char text[96];
			texture_text(msg(depth, "texture"), text, sizeof(text));
			say("ca: render pass depth %s, target %ux%u", text, desc.width, desc.height);
		}
	}
	return encoder;
}

static id
cmdbuf_blit_encoder(id self, SEL _cmd)
{
	(void)_cmd;
	struct cmdbuf_state *c = state_of(self);
	id encoder = c != NULL && !c->committed ? encoder_make(gBlitEncoderClass, self) : nil;
	struct encoder_state *e = encoder != nil ? state_of(encoder) : NULL;
	if (e != NULL && traced_cmdbuf(self)) {
		e->trace = true;
		if (tracing(encoder)) {
			say("ca: blit encoder");
		}
	}
	return encoder;
}

static id
cmdbuf_blit_encoder_descriptor(id self, SEL _cmd, id descriptor)
{
	(void)descriptor;
	return cmdbuf_blit_encoder(self, _cmd);
}

static id
cmdbuf_compute_encoder(id self, SEL _cmd)
{
	(void)_cmd;
	struct cmdbuf_state *c = state_of(self);
	if (c == NULL || c->committed) {
		return nil;
	}
	mtl->cmdbuf_compute_begin(c->mc);
	id encoder = encoder_make(gComputeEncoderClass, self);
	struct encoder_state *e = encoder != nil ? state_of(encoder) : NULL;
	if (e != NULL && traced_cmdbuf(self)) {
		e->trace = true;
		if (tracing(encoder)) {
			say("ca: compute encoder");
		}
	}
	return encoder;
}

static id
cmdbuf_compute_encoder_type(id self, SEL _cmd, unsigned long type)
{
	(void)type;
	return cmdbuf_compute_encoder(self, _cmd);
}

static id
cmdbuf_blit_like_compute(id self, SEL _cmd, id descriptor)
{
	(void)descriptor;
	return cmdbuf_compute_encoder(self, _cmd);
}

static void
render_end(id self, SEL _cmd)
{
	(void)_cmd;
	struct b2l_mtl_cmdbuf *mc = recording(self);
	if (mc != NULL) {
		if (tracing(self)) {
			say("ca: end of the render pass");
		}
		mtl->cmdbuf_pass_end(mc);
	}
	struct encoder_state *e = state_of(self);
	if (e != NULL) {
		e->ended = true;
	}
}

static void
encoder_end(id self, SEL _cmd)
{
	(void)_cmd;
	struct encoder_state *e = state_of(self);
	if (e != NULL) {
		e->ended = true;
	}
}

static void
encoder_debug_group(id self, SEL _cmd, id name)
{
	(void)self;
	(void)_cmd;
	(void)name;
}

/* ---- the render encoder's state and draws (M2b) ---- */

static struct b2l_mtl_render_pipeline *
mesa_pipeline(id state)
{
	return state != nil && object_getClass(state) == gRenderPipelineClass ?
	    ((struct pipeline_state *)state_of(state))->mp : NULL;
}

static struct b2l_mtl_sampler *
mesa_sampler(id state)
{
	return state != nil && object_getClass(state) == gSamplerClass ?
	    ((struct sampler_state *)state_of(state))->ms : NULL;
}

static struct b2l_mtl_depth_stencil *
mesa_depth_stencil(id state)
{
	return state != nil && object_getClass(state) == gDepthStencilClass ?
	    ((struct depth_stencil_state *)state_of(state))->md : NULL;
}

/* ---- argument buffers (round 143) ---- */

/*
 * Weather's animated sky (boot 146) puts a material's textures, samplers and numbers into argument buffers. Metal has
 * the public half: -newArgumentEncoderWithArguments: and the like make an MTLStructType, ask this device for a layout
 * of it (-newIndirectArgumentBufferLayoutWithStructType:, whose own part Metal keeps in the base class) and then for
 * an encoder of that layout. The set is laid out as the shader has it (b2l_arg_layout.h), a resource is the eight bytes
 * libb2l-mesa gave it, and the draw that uses the set looks them up (b2l_argbuf.h).
 */
struct argument_layout_state {
	struct base base;
	struct b2l_arg_layout l;
};

struct argument_encoder_state {
	struct base base;
	const struct b2l_arg_layout *l;         /* the layout object's, or `own` */
	struct b2l_arg_layout own;
	id layout;                              /* made from an MTLStructType: held */
	id function;                            /* made from a function: held, with where the set is in it */
	uint32_t index, steps, path[4];
	id buffer;                              /* held */
	uint64_t offset;
};

static Class gArgumentLayoutClass, gArgumentEncoderClass;

static uint32_t
arguments_of_member(struct b2l_arg_layout *l, unsigned long type, id from, bool element, uint32_t id_, uint64_t offset,
    int depth);

/* The members of an MTLStructType from [[id(first)]] and byte `offset`: how many ids they take. */
static uint32_t
arguments_of_struct(struct b2l_arg_layout *l, id type, uint32_t first, uint64_t offset, int depth)
{
	id members = msg(type, "members");
	const unsigned long count = msg_u(members, "count");
	uint32_t most = 0;
	for (unsigned long i = 0; i < count && !l->failed; i++) {
		id m = msg_at(members, i);
		const uint32_t at = (uint32_t)msg_u(m, "argumentIndex");
		const uint32_t used = at + arguments_of_member(l, msg_u(m, "dataType"), m, false, first + at,
		    offset + msg_u(m, "offset"), depth + 1);
		most = used > most ? used : most;
	}
	return most;
}

/* One value of a struct (`from` a member of it) or of an array (`from` the array's type). */
static uint32_t
arguments_of_member(struct b2l_arg_layout *l, unsigned long type, id from, bool element, uint32_t id_, uint64_t offset,
    int depth)
{
	if (depth > 8 || l->failed) {
		l->failed = true;
		return 1;
	}
	if (type == 1) {                        /* MTLDataTypeStruct */
		return arguments_of_struct(l, msg(from, element ? "elementStructType" : "structType"), id_, offset, depth);
	}
	uint32_t count = 1;
	uint64_t stride = 0;
	id binding = nil;
	if (type == 2) {                        /* MTLDataTypeArray: each element takes the ids after the one before */
		id array = msg(from, element ? "elementArrayType" : "arrayType");
		type = msg_u(array, "elementType");
		count = (uint32_t)msg_u(array, "arrayLength");
		stride = msg_u(array, "stride");
		if (type == 1 || type == 2) {
			uint32_t used = 0;
			for (uint32_t i = 0; i < count && !l->failed; i++) {
				used += arguments_of_member(l, type, array, true, id_ + used, offset + i * stride, depth + 1);
			}
			return used;
		}
		if (type == 57) {
			binding = msg(array, "elementIndirectArgumentType");
		}
		if (count == 0) {
			return 0;
		}
	} else if (type == 57) {
		binding = msg(from, "indirectArgumentType");
	}
	uint32_t align = 8, size = b2l_data_type_size(type, &align), kind = B2L_MTL_ARGUMENT_OTHER;
	if (type == 57) {                       /* Metal's own: an MTLBinding says what it is */
		const unsigned long what = msg_u(binding, "type");
		kind = what == 0 ? B2L_MTL_ARGUMENT_BUFFER : what == 2 ? B2L_MTL_ARGUMENT_TEXTURE :
		    what == 3 ? B2L_MTL_ARGUMENT_SAMPLER : B2L_MTL_ARGUMENT_OTHER;
		if (what == 4) {                /* a number, with its size */
			kind = B2L_MTL_ARGUMENT_VALUE;
			size = b2l_data_type_size(msg_u(binding, "dataType"), &align);
		}
	} else if (type == 58) {
		kind = B2L_MTL_ARGUMENT_TEXTURE;
	} else if (type == 59) {
		kind = B2L_MTL_ARGUMENT_SAMPLER;
	} else if (type == 60) {
		kind = B2L_MTL_ARGUMENT_BUFFER;
	} else if (size != 0 && !(type >= 78 && type <= 80) && !(type >= 115 && type <= 118) && type < 139) {
		kind = B2L_MTL_ARGUMENT_VALUE;  /* the others: pipelines, tables, acceleration structures, a depth state */
	}
	if (size == 0) {
		size = stride != 0 && stride <= 256 ? (uint32_t)stride : 8;
		align = 1;
	}
	b2l_arg_layout_add(l, kind, id_, count, offset, stride, size, align);
	return count;
}

/* -dealloc of the two classes: the base class' own afterwards. */
static void
argument_dealloc(id self, Class cls, void (*release)(void *))
{
	void **slot = slot_of(self);
	if (slot != NULL && *slot != NULL) {
		struct base *b = *slot;
		release(b);
		if (b->label != nil) {
			objc_release(b->label);
		}
		free(b);
		*slot = NULL;
	}
	struct objc_super sup = { self, class_getSuperclass(cls) };
	((void (*)(struct objc_super *, SEL))objc_msgSendSuper)(&sup, S("dealloc"));
}

static void
argument_layout_free(void *p)
{
	b2l_arg_layout_free(&((struct argument_layout_state *)p)->l);
}

static void
argument_layout_dealloc(id self, SEL _cmd)
{
	(void)_cmd;
	argument_dealloc(self, gArgumentLayoutClass, argument_layout_free);
}

static const struct b2l_arg_layout *
argument_layout(id layout)
{
	return layout != nil && object_getClass(layout) == gArgumentLayoutClass && state_of(layout) != NULL ?
	    &((struct argument_layout_state *)state_of(layout))->l : NULL;
}

static id
device_new_argument_layout(id self, SEL _cmd, id type)
{
	(void)self;
	(void)_cmd;
	struct argument_layout_state *s = calloc(1, sizeof(*s));
	if (s == NULL) {
		return nil;
	}
	arguments_of_struct(&s->l, type, 0, 0, 0);
	if (s->l.failed) {
		say("argument buffer: a struct of %lu members that cannot be laid out", msg_u(msg(type, "members"), "count"));
		b2l_arg_layout_free(&s->l);
		free(s);
		return nil;
	}
	id o = make_object(gArgumentLayoutClass, s);
	if (o == nil) {
		b2l_arg_layout_free(&s->l);
		free(s);
	}
	return o;
}

static unsigned long
argument_layout_length(id self, SEL _cmd)
{
	(void)_cmd;
	const struct b2l_arg_layout *l = argument_layout(self);
	return l != NULL ? (unsigned long)b2l_arg_layout_length(l) : 0;
}

static unsigned long
argument_layout_alignment(id self, SEL _cmd)
{
	(void)_cmd;
	const struct b2l_arg_layout *l = argument_layout(self);
	return l != NULL ? b2l_arg_layout_alignment(l) : 8;
}

static unsigned long
argument_layout_constant(id self, SEL _cmd, unsigned long index)
{
	(void)_cmd;
	const struct b2l_arg_layout *l = argument_layout(self);
	uint64_t offset = 0;
	return l != NULL && b2l_arg_layout_find(l, index, &offset) != NULL ? (unsigned long)offset : 0;
}

/* Where member `index` of the set at `offset` of `buffer` is, if `size` bytes of it are there. */
static void *
argument_place(const struct b2l_arg_layout *l, id buffer, uint64_t offset, unsigned long index, uint32_t size,
    const struct b2l_mtl_argument_member **member)
{
	uint64_t at = 0;
	const struct b2l_mtl_argument_member *m = l != NULL ? b2l_arg_layout_find(l, index, &at) : NULL;
	struct b2l_mtl_buffer *mb = mesa_buffer(buffer);
	if (m == NULL || mb == NULL) {
		return NULL;
	}
	const uint64_t length = mtl->buffer_length(mb);
	char *bytes = mtl->buffer_contents(mb);
	if (bytes == NULL || offset > length || at + size > length - offset) {
		return NULL;
	}
	if (member != NULL) {
		*member = m;
	}
	return bytes + offset + at;
}

/* -virtualAddressForBufferAtIndex:inIndirectArgumentBuffer:atOffset: and the -uniqueIdentifierFor... ones. */
static uint64_t
argument_layout_read(id self, SEL _cmd, unsigned long index, id buffer, unsigned long offset)
{
	(void)_cmd;
	uint64_t value = 0;
	const void *place = argument_place(argument_layout(self), buffer, offset, index, sizeof(value), NULL);
	if (place != NULL) {
		memcpy(&value, place, sizeof(value));
	}
	return value;
}

static void
argument_encoder_free(void *p)
{
	struct argument_encoder_state *s = p;
	b2l_arg_layout_free(&s->own);
	if (s->layout != nil) {
		objc_release(s->layout);
	}
	if (s->function != nil) {
		objc_release(s->function);
	}
	if (s->buffer != nil) {
		objc_release(s->buffer);
	}
}

static void
argument_encoder_dealloc(id self, SEL _cmd)
{
	(void)_cmd;
	argument_dealloc(self, gArgumentEncoderClass, argument_encoder_free);
}

static id
device_new_argument_encoder(id self, SEL _cmd, id layout)
{
	(void)self;
	(void)_cmd;
	const struct b2l_arg_layout *l = argument_layout(layout);
	struct argument_encoder_state *s = l != NULL ? calloc(1, sizeof(*s)) : NULL;
	id o = s != NULL ? make_object(gArgumentEncoderClass, s) : nil;
	if (o == nil) {
		free(s);
		return nil;
	}
	s->l = l;
	s->layout = objc_retain(layout);
	return o;
}

/* The encoder of a set a function takes, or of one inside it: the layout from the shader itself. */
static id
argument_encoder_of_function(id function, uint32_t index, const uint32_t *path, uint32_t steps)
{
	struct b2l_mtl_function *mf = mesa_function(function);
	char why[256] = "";
	uint32_t size = 0;
	int32_t count = mf != NULL && steps <= 4 ?
	    mtl->function_argument_buffer(mf, index, path, steps, NULL, 0, &size, why, sizeof(why)) : -1;
	struct b2l_mtl_argument_member *members = count > 0 ? calloc((size_t)count, sizeof(*members)) : NULL;
	struct argument_encoder_state *s = count >= 0 && (count == 0 || members != NULL) ? calloc(1, sizeof(*s)) : NULL;
	id o = s != NULL ? make_object(gArgumentEncoderClass, s) : nil;
	if (o == nil) {
		say("argument buffer %u of %s: no encoder (%s)", index, mf != NULL ? mtl->function_name(mf) : "no function",
		    why);
		free(members);
		free(s);
		return nil;
	}
	if (count > 0) {
		mtl->function_argument_buffer(mf, index, path, steps, members, (uint32_t)count, &size, why, sizeof(why));
	}
	for (int32_t i = 0; i < count; i++) {
		const struct b2l_mtl_argument_member *m = &members[i];
		b2l_arg_layout_add(&s->own, m->kind, m->id, m->count, m->offset, m->stride, m->size,
		    m->kind != B2L_MTL_ARGUMENT_VALUE ? 8 : m->size >= 16 ? 16 : 1);
	}
	free(members);
	s->own.size = size > s->own.size ? size : s->own.size;
	s->l = &s->own;
	s->function = objc_retain(function);
	s->index = index;
	s->steps = steps;
	for (uint32_t i = 0; i < steps; i++) {
		s->path[i] = path[i];
	}
	return o;
}

static id
function_new_argument_encoder(id self, SEL _cmd, unsigned long index)
{
	(void)_cmd;
	return argument_encoder_of_function(self, (uint32_t)index, NULL, 0);
}

static id
function_new_argument_encoder_reflection(id self, SEL _cmd, unsigned long index, id *reflection)
{
	(void)_cmd;
	if (reflection != NULL) {
		*reflection = nil;
	}
	return argument_encoder_of_function(self, (uint32_t)index, NULL, 0);
}

static id
argument_encoder_layout(id self, SEL _cmd)
{
	(void)_cmd;
	struct argument_encoder_state *s = state_of(self);
	return s != NULL ? s->layout : nil;
}

static unsigned long
argument_encoder_length(id self, SEL _cmd)
{
	(void)_cmd;
	struct argument_encoder_state *s = state_of(self);
	return s != NULL ? (unsigned long)b2l_arg_layout_length(s->l) : 0;
}

static unsigned long
argument_encoder_alignment(id self, SEL _cmd)
{
	(void)_cmd;
	struct argument_encoder_state *s = state_of(self);
	return s != NULL ? b2l_arg_layout_alignment(s->l) : 8;
}

static void
argument_encoder_target(id self, SEL _cmd, id buffer, unsigned long offset)
{
	(void)_cmd;
	struct argument_encoder_state *s = state_of(self);
	if (s == NULL) {
		return;
	}
	if (buffer != s->buffer) {
		id before = s->buffer;
		s->buffer = buffer != nil ? objc_retain(buffer) : nil;
		if (before != nil) {
			objc_release(before);
		}
	}
	s->offset = offset;
}

static void
argument_encoder_target_element(id self, SEL _cmd, id buffer, unsigned long start, unsigned long element)
{
	argument_encoder_target(self, _cmd, buffer, start + element * argument_encoder_length(self, _cmd));
}

/* The eight bytes `value` as member `index`; what the set does not have there is said once per kind. */
static void
argument_encoder_put(id self, unsigned long index, uint32_t kind, uint64_t value)
{
	struct argument_encoder_state *s = state_of(self);
	if (s == NULL || s->buffer == nil) {
		return;
	}
	const struct b2l_mtl_argument_member *m = NULL;
	void *place = argument_place(s->l, s->buffer, s->offset, index, sizeof(value), &m);
	if (place == NULL || !(m->kind == kind || (m->kind == B2L_MTL_ARGUMENT_SET && kind == B2L_MTL_ARGUMENT_BUFFER))) {
		say("argument buffer: %s at [[id(%lu)]], where the set has %s",
		    kind == B2L_MTL_ARGUMENT_BUFFER ? "a buffer" : kind == B2L_MTL_ARGUMENT_TEXTURE ? "a texture" : "a sampler",
		    index, place == NULL ? "nothing, or its buffer ends before" : "something else");
		return;
	}
	memcpy(place, &value, sizeof(value));
}

static void
argument_encoder_buffer(id self, SEL _cmd, id buffer, unsigned long offset, unsigned long index)
{
	(void)_cmd;
	struct b2l_mtl_buffer *mb = mesa_buffer(buffer);
	const uint64_t address = mb != NULL ? mtl->buffer_address(mb) : 0;
	argument_encoder_put(self, index, B2L_MTL_ARGUMENT_BUFFER, address != 0 ? address + offset : 0);
}

static void
argument_encoder_buffers(id self, SEL _cmd, const id *buffers, const unsigned long *offsets, CFRange range)
{
	for (CFIndex i = 0; i < range.length; i++) {
		argument_encoder_buffer(self, _cmd, buffers != NULL ? buffers[i] : nil, offsets != NULL ? offsets[i] : 0,
		    (unsigned long)(range.location + i));
	}
}

static void
argument_encoder_texture(id self, SEL _cmd, id texture, unsigned long index)
{
	(void)_cmd;
	struct b2l_mtl_texture *mt = mesa_texture(texture);
	argument_encoder_put(self, index, B2L_MTL_ARGUMENT_TEXTURE, mt != NULL ? mtl->texture_handle(mt) : 0);
}

static void
argument_encoder_textures(id self, SEL _cmd, const id *textures, CFRange range)
{
	for (CFIndex i = 0; i < range.length; i++) {
		argument_encoder_texture(self, _cmd, textures != NULL ? textures[i] : nil, (unsigned long)(range.location + i));
	}
}

static void
argument_encoder_sampler(id self, SEL _cmd, id sampler, unsigned long index)
{
	(void)_cmd;
	struct b2l_mtl_sampler *ms = mesa_sampler(sampler);
	argument_encoder_put(self, index, B2L_MTL_ARGUMENT_SAMPLER, ms != NULL ? mtl->sampler_handle(ms) : 0);
}

static void
argument_encoder_samplers(id self, SEL _cmd, const id *samplers, CFRange range)
{
	for (CFIndex i = 0; i < range.length; i++) {
		argument_encoder_sampler(self, _cmd, samplers != NULL ? samplers[i] : nil, (unsigned long)(range.location + i));
	}
}

/* Where the program writes a number itself: never NULL, since it writes there without looking. */
static void *
argument_encoder_constant(id self, SEL _cmd, unsigned long index)
{
	(void)_cmd;
	static uint64_t nowhere[32];            /* the largest number is a 4x4 matrix, 64 bytes */
	struct argument_encoder_state *s = state_of(self);
	void *place = s != NULL ? argument_place(s->l, s->buffer, s->offset, index, 1, NULL) : NULL;
	if (place == NULL) {
		say("argument buffer: a number at [[id(%lu)]], where the set has nothing", index);
		return nowhere;
	}
	return place;
}

static id
argument_encoder_inner(id self, SEL _cmd, unsigned long index)
{
	(void)_cmd;
	struct argument_encoder_state *s = state_of(self);
	if (s == NULL) {
		return nil;
	}
	if (s->function != nil) {
		uint32_t path[4];
		if (s->steps >= 4) {
			return nil;
		}
		memcpy(path, s->path, sizeof(path));
		path[s->steps] = (uint32_t)index;
		return argument_encoder_of_function(s->function, s->index, path, s->steps + 1);
	}
	id inner = ((id (*)(id, SEL, unsigned long))objc_msgSend)(s->layout, S("bufferLayoutForResourceAtIndex:"), index);
	return inner != nil ? device_new_argument_encoder(gDevice, _cmd, inner) : nil;
}

/* What Metal can put in a set and this device has none of: pipelines, function tables, acceleration structures. */
static void
argument_encoder_none(id self, SEL _cmd, id object, unsigned long index)
{
	if (object != nil && first_time(_cmd)) {
		say("%s asked -%s (%lu): nothing here makes one", class_getName(object_getClass(self)), sel_getName(_cmd), index);
	}
}

static void
argument_encoder_none_range(id self, SEL _cmd, const id *objects, CFRange range)
{
	(void)self;
	(void)_cmd;
	(void)objects;
	(void)range;
}

static void
register_argument_classes(Class device)
{
	static const char *const encoder[] = { "MTLArgumentEncoder", NULL };
	static const char *const one[] = { "setRenderPipelineState:atIndex:", "setComputePipelineState:atIndex:",
	    "setIndirectCommandBuffer:atIndex:", "setAccelerationStructure:atIndex:", "setVisibleFunctionTable:atIndex:",
	    "setIntersectionFunctionTable:atIndex:", "setDepthStencilState:atIndex:",
	    "setVisibleFunctionTable:atBufferIndex:", "setIntersectionFunctionTable:atBufferIndex:" };
	static const char *const many[] = { "setRenderPipelineStates:withRange:", "setComputePipelineStates:withRange:",
	    "setIndirectCommandBuffers:withRange:", "setVisibleFunctionTables:withRange:",
	    "setIntersectionFunctionTables:withRange:", "setDepthStencilStates:withRange:",
	    "setVisibleFunctionTables:withBufferRange:", "setIntersectionFunctionTables:withBufferRange:" };
	static const char *const read[] = { "virtualAddressForBufferAtIndex:inIndirectArgumentBuffer:atOffset:",
	    "uniqueIdentifierForTextureAtIndex:inIndirectArgumentBuffer:atOffset:",
	    "uniqueIdentifierForSamplerAtIndex:inIndirectArgumentBuffer:atOffset:",
	    "uniqueIdentifierForRenderPipelineAtIndex:inIndirectArgumentBuffer:atOffset:",
	    "uniqueIdentifierForComputePipelineAtIndex:inIndirectArgumentBuffer:atOffset:",
	    "uniqueIdentifierForVisibleFunctionTableAtIndex:inIndirectArgumentBuffer:atOffset:",
	    "uniqueIdentifierForIntersectionFunctionTableAtIndex:inIndirectArgumentBuffer:atOffset:",
	    "uniqueIdentifierForInstanceAccelerationStructureAtIndex:inIndirectArgumentBuffer:atOffset:",
	    "uniqueIdentifierForPrimitiveAccelerationStructureAtIndex:inIndirectArgumentBuffer:atOffset:",
	    "uniqueIdentifierForIndirectCommandBufferAtIndex:inIndirectArgumentBuffer:atOffset:",
	    "uniqueIdentifierForDepthStencilStateAtIndex:inIndirectArgumentBuffer:atOffset:" };
	static const char *const zero[] = { "hashValue", "hashOffset", "hashMask", "hashSignature" };
	Class base = objc_getClass("_MTLIndirectArgumentBufferLayout");
	Class c = base != Nil ? objc_allocateClassPair(base, "B2LMetalArgumentLayout", 0) : Nil;
	if (c == Nil) {
		say("this system has no _MTLIndirectArgumentBufferLayout: no argument buffers");
		return;
	}
	class_addIvar(c, "_b2l", sizeof(void *), 3, "^v");
	class_addMethod(c, S("dealloc"), (IMP)argument_layout_dealloc, "v@:");
	class_addMethod(c, S("encodedLength"), (IMP)argument_layout_length, "Q@:");
	class_addMethod(c, S("alignment"), (IMP)argument_layout_alignment, "Q@:");
	class_addMethod(c, S("bufferLayoutMatchesFrontEndLayout"), (IMP)object_yes, "B@:");
	class_addMethod(c, S("constantOffsetAtIndex:"), (IMP)argument_layout_constant, "Q@:Q");
	for (unsigned i = 0; i < sizeof(read) / sizeof(read[0]); i++) {
		class_addMethod(c, S(read[i]), (IMP)argument_layout_read, "Q@:Q@Q");
	}
	for (unsigned i = 0; i < sizeof(zero) / sizeof(zero[0]); i++) {
		class_addMethod(c, S(zero[i]), (IMP)object_zero, "Q@:");
	}
	objc_registerClassPair(c);
	gArgumentLayoutClass = c;

	if ((c = object_class("B2LMetalArgumentEncoder", encoder)) == Nil) {
		return;
	}
	class_addMethod(c, S("dealloc"), (IMP)argument_encoder_dealloc, "v@:");
	class_addMethod(c, S("layout"), (IMP)argument_encoder_layout, "@@:");
	class_addMethod(c, S("encodedLength"), (IMP)argument_encoder_length, "Q@:");
	class_addMethod(c, S("alignment"), (IMP)argument_encoder_alignment, "Q@:");
	class_addMethod(c, S("setArgumentBuffer:offset:"), (IMP)argument_encoder_target, "v@:@Q");
	class_addMethod(c, S("setIndirectArgumentBuffer:offset:"), (IMP)argument_encoder_target, "v@:@Q");
	class_addMethod(c, S("setArgumentBuffer:startOffset:arrayElement:"), (IMP)argument_encoder_target_element,
	    "v@:@QQ");
	class_addMethod(c, S("setBuffer:offset:atIndex:"), (IMP)argument_encoder_buffer, "v@:@QQ");
	class_addMethod(c, S("setBuffers:offsets:withRange:"), (IMP)argument_encoder_buffers, "v@:r^@r^Q{_NSRange=QQ}");
	class_addMethod(c, S("setTexture:atIndex:"), (IMP)argument_encoder_texture, "v@:@Q");
	class_addMethod(c, S("setTextures:withRange:"), (IMP)argument_encoder_textures, "v@:r^@{_NSRange=QQ}");
	class_addMethod(c, S("setSamplerState:atIndex:"), (IMP)argument_encoder_sampler, "v@:@Q");
	class_addMethod(c, S("setSamplerStates:withRange:"), (IMP)argument_encoder_samplers, "v@:r^@{_NSRange=QQ}");
	class_addMethod(c, S("constantDataAtIndex:"), (IMP)argument_encoder_constant, "^v@:Q");
	class_addMethod(c, S("newArgumentEncoderForBufferAtIndex:"), (IMP)argument_encoder_inner, "@@:Q");
	for (unsigned i = 0; i < sizeof(one) / sizeof(one[0]); i++) {
		class_addMethod(c, S(one[i]), (IMP)argument_encoder_none, "v@:@Q");
	}
	for (unsigned i = 0; i < sizeof(many) / sizeof(many[0]); i++) {
		class_addMethod(c, S(many[i]), (IMP)argument_encoder_none_range, "v@:r^@{_NSRange=QQ}");
	}
	objc_registerClassPair(c);
	gArgumentEncoderClass = c;
	class_addMethod(device, S("newIndirectArgumentBufferLayoutWithStructType:"), (IMP)device_new_argument_layout,
	    "@@:@");
	class_addMethod(device, S("newIndirectArgumentEncoderWithLayout:"), (IMP)device_new_argument_encoder, "@@:@");
}

/* An object of another device's where this encoder needs one of its own:
 * the command buffer's error. */
static void
foreign(struct b2l_mtl_cmdbuf *mc, SEL _cmd, id object)
{
	mtl->cmdbuf_unsupported(mc, sel_getName(_cmd));
	if (first_time(_cmd)) {
		say("-%s: %s is not this device's", sel_getName(_cmd), class_getName(object_getClass(object)));
	}
}

static void
render_set_pipeline(id self, SEL _cmd, id state)
{
	struct b2l_mtl_cmdbuf *mc = recording(self);
	struct b2l_mtl_render_pipeline *mp = mesa_pipeline(state);
	if (mc == NULL) {
		return;
	}
	if (mp == NULL && state != nil) {
		foreign(mc, _cmd, state);
		return;
	}
	if (tracing(self)) {
		say("ca: pipeline %s", state != nil ? ((struct pipeline_state *)state_of(state))->names : "nil");
	}
	mtl->cmdbuf_set_pipeline(mc, mp);
}

static void trace_bytes(id self, const char *stage, const void *bytes, unsigned long length, unsigned long index);
static void watch_buffer(id encoder, uint32_t stage, id buffer, unsigned long offset, unsigned long index);

static void
set_buffer(id self, SEL _cmd, uint32_t stage, id buffer, unsigned long offset, unsigned long index)
{
	struct b2l_mtl_cmdbuf *mc = recording(self);
	struct b2l_mtl_buffer *mb = mesa_buffer(buffer);
	if (mc == NULL) {
		return;
	}
	if (mb == NULL && buffer != nil) {
		foreign(mc, _cmd, buffer);
		return;
	}
	if (tracing(self)) {
		unsigned long length = buffer != nil ? msg_u(buffer, "length") : 0ul;
		say("ca: %s buffer %lu: %p offset %lu of %lu bytes", stage == B2L_MTL_VERTEX ? "vertex" : "fragment", index,
		    (void *)buffer, offset, length);
		watch_buffer(self, stage, buffer, offset, index);
		/* What is there now (Core Animation writes before it encodes). */
		const uint8_t *p = buffer != nil ? ((const uint8_t *(*)(id, SEL))objc_msgSend)(buffer, S("contents")) : NULL;
		if (p != NULL && offset < length) {
			trace_bytes(self, stage == B2L_MTL_VERTEX ? "vertex buffer data" : "fragment buffer data", p + offset,
			    length - offset < 64 ? length - offset : 64, index);
			if (stage == B2L_MTL_VERTEX && length - offset > 64) {
				trace_bytes(self, "vertex buffer data +64", p + offset + 64, length - offset - 64 < 64 ?
				    length - offset - 64 : 64, index);
			}
		}
	}
	mtl->cmdbuf_set_buffer(mc, stage, (uint32_t)index, mb, offset);
}

static void
trace_bytes(id self, const char *stage, const void *bytes, unsigned long length, unsigned long index)
{
	if (tracing(self)) {
		bytes_line(stage, bytes, length, index);
	}
}

/* S10 port: a watched buffer's new offset (setVertexBufferOffset:atIndex:). */
static void
watch_offset(id encoder, uint32_t stage, unsigned long offset, unsigned long index)
{
	struct encoder_state *e = state_of(encoder);
	struct cmdbuf_state *c = e != NULL ? state_of(e->cmdbuf) : NULL;
	for (unsigned i = 0; c != NULL && i < c->num_watch; i++) {
		if (c->watch[i].stage == stage && c->watch[i].index == index) {
			c->watch[i].offset = offset;
		}
	}
}

/* S10 port: remember a traced encoder's buffer for watch_dump. */
static void
watch_buffer(id encoder, uint32_t stage, id buffer, unsigned long offset, unsigned long index)
{
	struct encoder_state *e = state_of(encoder);
	struct cmdbuf_state *c = e != NULL ? state_of(e->cmdbuf) : NULL;
	if (c == NULL || buffer == nil) {
		return;
	}
	unsigned i = 0;
	while (i < c->num_watch && (c->watch[i].stage != stage || c->watch[i].index != index)) {
		i++;
	}
	if (i == c->num_watch) {
		if (i == sizeof(c->watch) / sizeof(c->watch[0])) {
			return;
		}
		c->watch[i].buffer = objc_retain(buffer);
		c->num_watch++;
	} else if (c->watch[i].buffer != buffer) {
		objc_release(c->watch[i].buffer);
		c->watch[i].buffer = objc_retain(buffer);
	}
	c->watch[i].offset = offset;
	c->watch[i].stage = stage;
	c->watch[i].index = (uint32_t)index;
}

static void
render_vertex_buffer(id self, SEL _cmd, id buffer, unsigned long offset, unsigned long index)
{
	set_buffer(self, _cmd, B2L_MTL_VERTEX, buffer, offset, index);
}

static void
render_fragment_buffer(id self, SEL _cmd, id buffer, unsigned long offset, unsigned long index)
{
	set_buffer(self, _cmd, B2L_MTL_FRAGMENT, buffer, offset, index);
}

static void
set_buffers(id self, SEL _cmd, uint32_t stage, const id *buffers, const unsigned long *offsets, CFRange range)
{
	for (CFIndex i = 0; buffers != NULL && i < range.length; i++) {
		set_buffer(self, _cmd, stage, buffers[i], offsets != NULL ? offsets[i] : 0,
		    (unsigned long)(range.location + i));
	}
}

static void
render_vertex_buffers(id self, SEL _cmd, const id *buffers, const unsigned long *offsets, CFRange range)
{
	set_buffers(self, _cmd, B2L_MTL_VERTEX, buffers, offsets, range);
}

static void
render_fragment_buffers(id self, SEL _cmd, const id *buffers, const unsigned long *offsets, CFRange range)
{
	set_buffers(self, _cmd, B2L_MTL_FRAGMENT, buffers, offsets, range);
}

static void
render_vertex_buffer_offset(id self, SEL _cmd, unsigned long offset, unsigned long index)
{
	(void)_cmd;
	struct b2l_mtl_cmdbuf *mc = recording(self);
	if (mc != NULL) {
		if (tracing(self)) {
			say("ca: vertex buffer %lu offset now %lu", index, offset);
			watch_offset(self, B2L_MTL_VERTEX, offset, index);
		}
		mtl->cmdbuf_set_buffer_offset(mc, B2L_MTL_VERTEX, (uint32_t)index, offset);
	}
}

static void
render_fragment_buffer_offset(id self, SEL _cmd, unsigned long offset, unsigned long index)
{
	(void)_cmd;
	struct b2l_mtl_cmdbuf *mc = recording(self);
	if (mc != NULL) {
		if (tracing(self)) {
			say("ca: fragment buffer %lu offset now %lu", index, offset);
			watch_offset(self, B2L_MTL_FRAGMENT, offset, index);
		}
		mtl->cmdbuf_set_buffer_offset(mc, B2L_MTL_FRAGMENT, (uint32_t)index, offset);
	}
}

static void
render_vertex_bytes(id self, SEL _cmd, const void *bytes, unsigned long length, unsigned long index)
{
	(void)_cmd;
	struct b2l_mtl_cmdbuf *mc = recording(self);
	if (mc != NULL) {
		trace_bytes(self, "vertex", bytes, length, index);
		mtl->cmdbuf_set_bytes(mc, B2L_MTL_VERTEX, (uint32_t)index, bytes, length);
	}
}

static void
render_fragment_bytes(id self, SEL _cmd, const void *bytes, unsigned long length, unsigned long index)
{
	(void)_cmd;
	struct b2l_mtl_cmdbuf *mc = recording(self);
	if (mc != NULL) {
		trace_bytes(self, "fragment", bytes, length, index);
		mtl->cmdbuf_set_bytes(mc, B2L_MTL_FRAGMENT, (uint32_t)index, bytes, length);
	}
}

static void
set_texture(id self, SEL _cmd, uint32_t stage, id texture, unsigned long index)
{
	struct b2l_mtl_cmdbuf *mc = recording(self);
	struct b2l_mtl_texture *mt = mesa_texture(texture);
	if (mc == NULL) {
		return;
	}
	if (mt == NULL && texture != nil) {
		foreign(mc, _cmd, texture);
		return;
	}
	if (tracing(self)) {
		char text[96];
		texture_text(texture, text, sizeof(text));
		say("ca: %s texture %lu: %s", stage == B2L_MTL_VERTEX ? "vertex" : "fragment", index, text);
	}
	mtl->cmdbuf_set_texture(mc, stage, (uint32_t)index, mt);
}

static void
set_sampler(id self, SEL _cmd, uint32_t stage, id sampler, unsigned long index)
{
	struct b2l_mtl_cmdbuf *mc = recording(self);
	struct b2l_mtl_sampler *ms = mesa_sampler(sampler);
	if (mc == NULL) {
		return;
	}
	if (ms == NULL && sampler != nil) {
		foreign(mc, _cmd, sampler);
		return;
	}
	mtl->cmdbuf_set_sampler(mc, stage, (uint32_t)index, ms);
}

/* Round 179: with other levels than the sampler was made with (sampler_clamped) */
static void
set_sampler_clamped(id self, SEL _cmd, uint32_t stage, id sampler, float lod_min, float lod_max, unsigned long index)
{
	struct b2l_mtl_cmdbuf *mc = recording(self);
	if (mc == NULL || mesa_sampler(sampler) == NULL) {
		set_sampler(self, _cmd, stage, sampler, index);
		return;
	}
	pthread_mutex_lock(&sampler_lock);
	struct b2l_mtl_sampler *ms = sampler_clamped(state_of(sampler), lod_min, lod_max);
	mtl->cmdbuf_set_sampler(mc, stage, (uint32_t)index, ms != NULL ? ms : mesa_sampler(sampler));
	pthread_mutex_unlock(&sampler_lock);
	static bool said;
	if (ms == NULL && !__atomic_exchange_n(&said, true, __ATOMIC_RELAXED)) {
		say("%s: no sampler for levels %.2f to %.2f: the one it was made from", sel_getName(_cmd), (double)lod_min, (double)lod_max);
	}
}

static void
set_samplers_clamped(id self, SEL _cmd, uint32_t stage, const id *samplers, const float *lod_min, const float *lod_max,
    CFRange range)
{
	for (CFIndex i = 0; samplers != NULL && lod_min != NULL && lod_max != NULL && i < range.length; i++) {
		set_sampler_clamped(self, _cmd, stage, samplers[i], lod_min[i], lod_max[i], (unsigned long)(range.location + i));
	}
}

static void
render_vertex_sampler_clamped(id self, SEL _cmd, id sampler, float lod_min, float lod_max, unsigned long index)
{
	set_sampler_clamped(self, _cmd, B2L_MTL_VERTEX, sampler, lod_min, lod_max, index);
}

static void
render_fragment_sampler_clamped(id self, SEL _cmd, id sampler, float lod_min, float lod_max, unsigned long index)
{
	set_sampler_clamped(self, _cmd, B2L_MTL_FRAGMENT, sampler, lod_min, lod_max, index);
}

static void
compute_sampler_clamped(id self, SEL _cmd, id sampler, float lod_min, float lod_max, unsigned long index)
{
	set_sampler_clamped(self, _cmd, B2L_MTL_COMPUTE, sampler, lod_min, lod_max, index);
}

static void
render_vertex_samplers_clamped(id self, SEL _cmd, const id *samplers, const float *lod_min, const float *lod_max, CFRange range)
{
	set_samplers_clamped(self, _cmd, B2L_MTL_VERTEX, samplers, lod_min, lod_max, range);
}

static void
render_fragment_samplers_clamped(id self, SEL _cmd, const id *samplers, const float *lod_min, const float *lod_max, CFRange range)
{
	set_samplers_clamped(self, _cmd, B2L_MTL_FRAGMENT, samplers, lod_min, lod_max, range);
}

static void
compute_samplers_clamped(id self, SEL _cmd, const id *samplers, const float *lod_min, const float *lod_max, CFRange range)
{
	set_samplers_clamped(self, _cmd, B2L_MTL_COMPUTE, samplers, lod_min, lod_max, range);
}

static void
render_vertex_texture(id self, SEL _cmd, id texture, unsigned long index)
{
	set_texture(self, _cmd, B2L_MTL_VERTEX, texture, index);
}

static void
render_fragment_texture(id self, SEL _cmd, id texture, unsigned long index)
{
	set_texture(self, _cmd, B2L_MTL_FRAGMENT, texture, index);
}

static void
render_vertex_textures(id self, SEL _cmd, const id *textures, CFRange range)
{
	for (CFIndex i = 0; textures != NULL && i < range.length; i++) {
		set_texture(self, _cmd, B2L_MTL_VERTEX, textures[i], (unsigned long)(range.location + i));
	}
}

static void
render_fragment_textures(id self, SEL _cmd, const id *textures, CFRange range)
{
	for (CFIndex i = 0; textures != NULL && i < range.length; i++) {
		set_texture(self, _cmd, B2L_MTL_FRAGMENT, textures[i], (unsigned long)(range.location + i));
	}
}

static void
render_vertex_sampler(id self, SEL _cmd, id sampler, unsigned long index)
{
	set_sampler(self, _cmd, B2L_MTL_VERTEX, sampler, index);
}

static void
render_fragment_sampler(id self, SEL _cmd, id sampler, unsigned long index)
{
	set_sampler(self, _cmd, B2L_MTL_FRAGMENT, sampler, index);
}

static void
render_vertex_samplers(id self, SEL _cmd, const id *samplers, CFRange range)
{
	for (CFIndex i = 0; samplers != NULL && i < range.length; i++) {
		set_sampler(self, _cmd, B2L_MTL_VERTEX, samplers[i], (unsigned long)(range.location + i));
	}
}

static void
render_fragment_samplers(id self, SEL _cmd, const id *samplers, CFRange range)
{
	for (CFIndex i = 0; samplers != NULL && i < range.length; i++) {
		set_sampler(self, _cmd, B2L_MTL_FRAGMENT, samplers[i], (unsigned long)(range.location + i));
	}
}

/* Core Animation's own (MTLRenderCommandEncoderSPI): a texture and a sampler
 * in one message. */
static void
render_fragment_texture_sampler(id self, SEL _cmd, id texture, unsigned long texture_index, id sampler,
    unsigned long sampler_index)
{
	set_texture(self, _cmd, B2L_MTL_FRAGMENT, texture, texture_index);
	set_sampler(self, _cmd, B2L_MTL_FRAGMENT, sampler, sampler_index);
}

typedef struct {
	double x, y, width, height, znear, zfar;
} mtl_viewport;

typedef struct {
	unsigned long x, y, width, height;
} mtl_scissor;

static void
render_viewport(id self, SEL _cmd, mtl_viewport v)
{
	(void)_cmd;
	struct b2l_mtl_cmdbuf *mc = recording(self);
	if (mc != NULL) {
		if (tracing(self)) {
			say("ca: viewport %g %g %g x %g, depth %g..%g", v.x, v.y, v.width, v.height, v.znear, v.zfar);
		}
		struct b2l_mtl_viewport viewport = { v.x, v.y, v.width, v.height, v.znear, v.zfar };
		mtl->cmdbuf_set_viewport(mc, &viewport);
	}
}

/* The first viewport only: the Mali draws to one. */
static void
render_viewports(id self, SEL _cmd, const mtl_viewport *viewports, unsigned long count)
{
	if (viewports != NULL && count != 0) {
		render_viewport(self, _cmd, viewports[0]);
	}
}

static void
render_scissor(id self, SEL _cmd, mtl_scissor r)
{
	(void)_cmd;
	struct b2l_mtl_cmdbuf *mc = recording(self);
	if (mc != NULL) {
		if (tracing(self)) {
			say("ca: scissor %lu %lu %lu x %lu", r.x, r.y, r.width, r.height);
		}
		mtl->cmdbuf_set_scissor(mc, (uint32_t)r.x, (uint32_t)r.y, (uint32_t)r.width, (uint32_t)r.height);
	}
}

/* One rectangle for each viewport: shaders that choose a viewport are refused, so
 * the first is the one that counts (RenderBox and VectorKit set one this way). */
static void
render_scissors(id self, SEL _cmd, const mtl_scissor *rects, unsigned long count)
{
	if (rects != NULL && count != 0) {
		render_scissor(self, _cmd, rects[0]);
	}
}

static void
set_raster(id self, uint32_t which, unsigned long value)
{
	struct b2l_mtl_cmdbuf *mc = recording(self);
	if (mc != NULL) {
		if (tracing(self)) {
			static const char *const names[] = { "cull", "winding", "fill", "depth clip" };
			say("ca: %s %lu", which < 4 ? names[which] : "raster", value);
		}
		mtl->cmdbuf_set_raster(mc, which, (uint32_t)value);
	}
}

static void
render_cull(id self, SEL _cmd, unsigned long mode)
{
	(void)_cmd;
	set_raster(self, B2L_MTL_CULL, mode);
}

static void
render_winding(id self, SEL _cmd, unsigned long winding)
{
	(void)_cmd;
	set_raster(self, B2L_MTL_WINDING, winding);
}

static void
render_fill(id self, SEL _cmd, unsigned long mode)
{
	(void)_cmd;
	set_raster(self, B2L_MTL_FILL, mode);
}

static void
render_depth_clip(id self, SEL _cmd, unsigned long mode)
{
	(void)_cmd;
	set_raster(self, B2L_MTL_DEPTH_CLIP, mode);
}

/* Depth bias, applied since API 8: Core Animation sets it in
 * one place. */
static void
render_depth_bias(id self, SEL _cmd, float bias, float slope, float clamp)
{
	(void)_cmd;
	struct b2l_mtl_cmdbuf *mc = recording(self);
	const float values[3] = { bias, slope, clamp };
	for (uint32_t i = 0; mc != NULL && i < 3; i++) {
		uint32_t bits;
		memcpy(&bits, &values[i], sizeof(bits));
		mtl->cmdbuf_set_raster(mc, B2L_MTL_DEPTH_BIAS + i, bits);
	}
}

static void
render_depth_stencil(id self, SEL _cmd, id state)
{
	struct b2l_mtl_cmdbuf *mc = recording(self);
	struct b2l_mtl_depth_stencil *md = mesa_depth_stencil(state);
	if (mc == NULL) {
		return;
	}
	if (md == NULL && state != nil) {
		foreign(mc, _cmd, state);
		return;
	}
	mtl->cmdbuf_set_depth_stencil(mc, md);
}

static void
render_stencil_refs(id self, SEL _cmd, uint32_t front, uint32_t back)
{
	(void)_cmd;
	struct b2l_mtl_cmdbuf *mc = recording(self);
	if (mc != NULL) {
		mtl->cmdbuf_set_stencil_ref(mc, front, back);
	}
}

static void
render_stencil_ref(id self, SEL _cmd, uint32_t value)
{
	render_stencil_refs(self, _cmd, value, value);
}

static void
render_blend_color(id self, SEL _cmd, float red, float green, float blue, float alpha)
{
	(void)_cmd;
	struct b2l_mtl_cmdbuf *mc = recording(self);
	if (mc != NULL) {
		const float rgba[4] = { red, green, blue, alpha };
		mtl->cmdbuf_set_blend_color(mc, rgba);
	}
}

/*
 * Round 179: setColorStoreAction:atIndex:, setDepthStoreAction:, setStencilStoreAction: and their ...Options:, said at the end of a
 * pass begun with MTLStoreActionUnknown (4). Nothing is left to do: such a pass keeps what it draws and, where its descriptor
 * has a resolveTexture, leaves the average there (exec_resolve), which is every action there is but "don't care", and that
 * one asks for nothing.
 */
static void
render_store_action(id self, SEL _cmd, unsigned long action, unsigned long index)
{
	(void)self;
	(void)_cmd;
	(void)action;
	(void)index;
}

static void
render_store_action_one(id self, SEL _cmd, unsigned long action)
{
	render_store_action(self, _cmd, action, 0);
}

/* useResource:, useHeap:, barriers: nothing to do here (one queue, jobs run
 * to their end). */
static void
render_ignore_id_number(id self, SEL _cmd, id object, unsigned long value)
{
	(void)self;
	(void)_cmd;
	(void)object;
	(void)value;
}

static void
render_ignore_id_number2(id self, SEL _cmd, id object, unsigned long a, unsigned long b)
{
	(void)self;
	(void)_cmd;
	(void)object;
	(void)a;
	(void)b;
}

/* Round 159: -useResources:count:usage:stages:, Weather's (boot 175). */
static void
render_ignore_id_number3(id self, SEL _cmd, id object, unsigned long a, unsigned long b, unsigned long d)
{
	render_ignore_id_number2(self, _cmd, object, a, b);
	(void)d;
}

static void
render_ignore_numbers3(id self, SEL _cmd, unsigned long a, unsigned long b, unsigned long c)
{
	(void)self;
	(void)_cmd;
	(void)a;
	(void)b;
	(void)c;
}

/* Round 178: b2l_mtl.c's seen_set. b2l_visibility=0: passed over, as until then. */
static bool
visibility_wanted(void)
{
	static _Atomic int wanted;      /* 0 not asked yet, 1 yes, -1 no */
	if (wanted == 0) {
		char off[8] = "";
		wanted = boot_arg_word("b2l_visibility=", off, sizeof(off)) && off[0] == '0' ? -1 : 1;
	}
	return wanted > 0;
}

static void
render_visibility(id self, SEL _cmd, unsigned long mode, unsigned long offset)
{
	struct b2l_mtl_cmdbuf *mc = recording(self);
	struct encoder_state *e = state_of(self);
	struct b2l_mtl_buffer *mb = e != NULL ? mesa_buffer(e->visibility) : NULL;
	const bool can = visibility_wanted() && mb != NULL;
	if (mode != 0 && first_time(_cmd)) {
		say("-setVisibilityResultMode:%lu, the first: %s", mode, can ? "asked of the GPU" : mb != NULL ? "passed over (b2l_visibility=0)" :
		    "no buffer of ours for it");
	}
	if (mc != NULL && can) {
		mtl->cmdbuf_set_visibility(mc, mode <= 2 ? mb : NULL, (uint32_t)mode, offset);
	}
}

static void
draw(id self, SEL _cmd, unsigned long type, unsigned long start, unsigned long count, unsigned long instances,
    unsigned long base_instance, id index_buffer, unsigned long index_type, unsigned long index_offset,
    long base_vertex)
{
	struct b2l_mtl_cmdbuf *mc = recording(self);
	if (mc == NULL) {
		return;
	}
	struct b2l_mtl_draw d;
	memset(&d, 0, sizeof(d));
	d.primitive = (uint32_t)type;
	d.start = (uint32_t)start;
	d.count = (uint32_t)count;
	d.instances = (uint32_t)instances;
	d.base_instance = (uint32_t)base_instance;
	d.base_vertex = (int32_t)base_vertex;
	if (index_buffer != nil) {
		d.index_buffer = mesa_buffer(index_buffer);
		if (d.index_buffer == NULL) {
			foreign(mc, _cmd, index_buffer);
			return;
		}
		d.index_type = (uint32_t)index_type;
		d.index_offset = index_offset;
	}
	if (tracing(self)) {
		say("ca: draw primitive %lu start %lu count %lu instances %lu base %lu%s%s", type, start, count, instances,
		    base_instance, index_buffer != nil ? ", indexed" : "", d.index_type ? " (32-bit)" : "");
		const uint8_t *p = index_buffer != nil ?
		    ((const uint8_t *(*)(id, SEL))objc_msgSend)(index_buffer, S("contents")) : NULL;
		unsigned long length = index_buffer != nil ? msg_u(index_buffer, "length") : 0ul;
		if (p != NULL && index_offset < length) {
			unsigned long bytes = count * (d.index_type ? 4u : 2u);
			trace_bytes(self, "index", p + index_offset, bytes < length - index_offset ? bytes : length - index_offset,
			    index_offset);
		}
		struct encoder_state *e = state_of(self);
		watch_dump(e != NULL ? state_of(e->cmdbuf) : NULL, "at draw");
	}
	mtl->cmdbuf_draw(mc, &d);
}

static void
render_draw3(id self, SEL _cmd, unsigned long type, unsigned long start, unsigned long count)
{
	draw(self, _cmd, type, start, count, 1, 0, nil, 0, 0, 0);
}

static void
render_draw4(id self, SEL _cmd, unsigned long type, unsigned long start, unsigned long count,
    unsigned long instances)
{
	draw(self, _cmd, type, start, count, instances, 0, nil, 0, 0, 0);
}

static void
render_draw5(id self, SEL _cmd, unsigned long type, unsigned long start, unsigned long count,
    unsigned long instances, unsigned long base_instance)
{
	draw(self, _cmd, type, start, count, instances, base_instance, nil, 0, 0, 0);
}

static void
render_draw_indexed(id self, SEL _cmd, unsigned long type, unsigned long count, unsigned long index_type,
    id buffer, unsigned long offset)
{
	draw(self, _cmd, type, 0, count, 1, 0, buffer, index_type, offset, 0);
}

static void
render_draw_indexed_instanced(id self, SEL _cmd, unsigned long type, unsigned long count,
    unsigned long index_type, id buffer, unsigned long offset, unsigned long instances)
{
	draw(self, _cmd, type, 0, count, instances, 0, buffer, index_type, offset, 0);
}

static void
render_draw_indexed_base(id self, SEL _cmd, unsigned long type, unsigned long count, unsigned long index_type,
    id buffer, unsigned long offset, unsigned long instances, long base_vertex, unsigned long base_instance)
{
	draw(self, _cmd, type, 0, count, instances, base_instance, buffer, index_type, offset, base_vertex);
}

/*
 * Round 179: the same two with how much they draw in a buffer, that a kernel may have written (games that have the GPU throw away
 * what is not seen). The methods were not made and nothing was drawn.
 */
static bool
indirect_from(struct b2l_mtl_cmdbuf *mc, SEL _cmd, id buffer, unsigned long offset)
{
	struct b2l_mtl_buffer *from = mesa_buffer(buffer);
	if (from == NULL) {
		foreign(mc, _cmd, buffer);
		return false;
	}
	mtl->cmdbuf_indirect(mc, from, offset);
	return true;
}

static void
render_draw_indirect(id self, SEL _cmd, unsigned long type, id from, unsigned long from_offset)
{
	struct b2l_mtl_cmdbuf *mc = recording(self);
	if (mc != NULL && indirect_from(mc, _cmd, from, from_offset)) {
		draw(self, _cmd, type, 0, 0, 0, 0, nil, 0, 0, 0);
	}
}

static void
render_draw_indexed_indirect(id self, SEL _cmd, unsigned long type, unsigned long index_type, id buffer, unsigned long offset,
    id from, unsigned long from_offset)
{
	struct b2l_mtl_cmdbuf *mc = recording(self);
	if (mc != NULL && mesa_buffer(buffer) == NULL) {
		foreign(mc, _cmd, buffer);      /* (before the numbers are said to be for the next draw) */
	} else if (mc != NULL && indirect_from(mc, _cmd, from, from_offset)) {
		draw(self, _cmd, type, 0, 0, 0, 0, buffer, index_type, offset, 0);
	}
}

static void
blit_copy_buffer(id self, SEL _cmd, id from, unsigned long from_offset, id to, unsigned long to_offset,
    unsigned long size)
{
	(void)_cmd;
	struct b2l_mtl_cmdbuf *mc = recording(self);
	struct b2l_mtl_buffer *a = mesa_buffer(from), *b = mesa_buffer(to);
	if (mc == NULL) {
		return;
	}
	if (a == NULL || b == NULL) {
		mtl->cmdbuf_unsupported(mc, "copyFromBuffer: a buffer that is not this device's");
		return;
	}
	mtl->cmdbuf_copy_buffer(mc, a, from_offset, b, to_offset, size);
}

static void
blit_fill(id self, SEL _cmd, id buffer, CFRange range, uint8_t value)
{
	(void)_cmd;
	struct b2l_mtl_cmdbuf *mc = recording(self);
	struct b2l_mtl_buffer *b = mesa_buffer(buffer);
	if (mc == NULL) {
		return;
	}
	if (b == NULL) {
		mtl->cmdbuf_unsupported(mc, "fillBuffer: a buffer that is not this device's");
		return;
	}
	mtl->cmdbuf_fill_buffer(mc, b, (uint64_t)range.location, (uint64_t)range.length, value);
}

static void
blit_copy_texture(id self, SEL _cmd, id from, unsigned long from_slice, unsigned long from_level,
    mtl_origin from_origin, mtl_size size, id to, unsigned long to_slice, unsigned long to_level, mtl_origin to_origin)
{
	(void)_cmd;
	struct b2l_mtl_cmdbuf *mc = recording(self);
	struct b2l_mtl_texture *a = mesa_texture(from), *b = mesa_texture(to);
	if (mc == NULL) {
		return;
	}
	if (a == NULL || b == NULL) {
		mtl->cmdbuf_unsupported(mc, "copyFromTexture: a texture that is not this device's");
		return;
	}
	struct b2l_mtl_region r = region_of(from_origin, size);
	mtl->cmdbuf_copy_texture(mc, a, (uint32_t)from_slice, (uint32_t)from_level, &r, b, (uint32_t)to_slice,
	    (uint32_t)to_level, (uint32_t)to_origin.x, (uint32_t)to_origin.y, (uint32_t)to_origin.z);
}

/* b2l_texture_shape (tests/test_metal_gaps.py) */
static uint32_t
shape_slices(const struct b2l_mtl_texture_desc *d)
{
	const uint32_t n = ONE(d->array_length);
	return d->type == 5 ? 6 : d->type == 6 ? 6 * n : d->type == 7 ? 1 : n;  /* MTLTextureTypeCube, CubeArray, 3D */
}

static mtl_size
shape_level(const struct b2l_mtl_texture_desc *d, uint32_t level)
{
	const uint32_t w = d->width >> level, h = d->height >> level, z = d->type == 7 ? d->depth >> level : 1;
	return (mtl_size){ ONE(w), ONE(h), ONE(z) };
}

/* What copyFromTexture:toTexture: copies: the slices both have, and the levels of one size, from the first that is in both (the
 * smaller texture's largest). Returns how many levels, 0 when no level of one has the other's size. */
static uint32_t
shape_common(const struct b2l_mtl_texture_desc *a, const struct b2l_mtl_texture_desc *b, uint32_t *from, uint32_t *to,
    uint32_t *slices)
{
	const uint32_t la = ONE(a->mip_levels), lb = ONE(b->mip_levels);
	*slices = shape_slices(a) < shape_slices(b) ? shape_slices(a) : shape_slices(b);
	for (uint32_t i = 0; i < la + lb; i++) {
		*from = i < la ? i : 0;
		*to = i < la ? 0 : i - la;
		const mtl_size x = shape_level(a, *from), y = shape_level(b, *to);
		if (x.width == y.width && x.height == y.height && x.depth == y.depth) {
			return la - *from < lb - *to ? la - *from : lb - *to;
		}
	}
	return 0;
}
/* b2l_texture_shape end */

/* Round 179: whole levels of whole slices. */
static void
blit_copy_texture_slices(id self, SEL _cmd, id from, unsigned long from_slice, unsigned long from_level, id to,
    unsigned long to_slice, unsigned long to_level, unsigned long slices, unsigned long levels)
{
	struct b2l_mtl_cmdbuf *mc = recording(self);
	struct texture_state *a = mesa_texture(from) != NULL ? state_of(from) : NULL;
	struct texture_state *b = mesa_texture(to) != NULL ? state_of(to) : NULL;
	if (mc == NULL) {
		return;
	}
	if (a == NULL || b == NULL) {
		mtl->cmdbuf_unsupported(mc, "copyFromTexture: a texture that is not this device's");
		return;
	}
	if (from_slice + slices > shape_slices(&a->desc) || to_slice + slices > shape_slices(&b->desc) ||
	    from_level + levels > ONE(a->desc.mip_levels) || to_level + levels > ONE(b->desc.mip_levels)) {
		mtl->cmdbuf_unsupported(mc, "copyFromTexture: slices or levels that a texture does not have");
		return;
	}
	const mtl_origin zero = { 0, 0, 0 };
	for (unsigned long s = 0; s < slices; s++) {
		for (unsigned long l = 0; l < levels; l++) {
			blit_copy_texture(self, _cmd, from, from_slice + s, from_level + l, zero,
			    shape_level(&a->desc, (uint32_t)(from_level + l)), to, to_slice + s, to_level + l, zero);
		}
	}
}

static void
blit_copy_texture_whole(id self, SEL _cmd, id from, id to)
{
	struct b2l_mtl_cmdbuf *mc = recording(self);
	struct texture_state *a = mesa_texture(from) != NULL ? state_of(from) : NULL;
	struct texture_state *b = mesa_texture(to) != NULL ? state_of(to) : NULL;
	if (mc == NULL) {
		return;
	}
	uint32_t from_level = 0, to_level = 0, slices = 0;
	const uint32_t levels = a != NULL && b != NULL ? shape_common(&a->desc, &b->desc, &from_level, &to_level, &slices) : 0;
	if (levels == 0) {
		mtl->cmdbuf_unsupported(mc, a == NULL || b == NULL ? "copyFromTexture:toTexture: a texture that is not this device's" :
		    "copyFromTexture:toTexture: of two sizes that have no level in common");
		return;
	}
	blit_copy_texture_slices(self, _cmd, from, 0, from_level, to, 0, to_level, slices, levels);
}

static void
blit_buffer_to_texture(id self, SEL _cmd, id from, unsigned long offset, unsigned long bytes_per_row,
    unsigned long bytes_per_image, mtl_size size, id to, unsigned long slice, unsigned long level, mtl_origin origin)
{
	(void)_cmd;
	struct b2l_mtl_cmdbuf *mc = recording(self);
	struct b2l_mtl_buffer *b = mesa_buffer(from);
	struct b2l_mtl_texture *t = mesa_texture(to);
	if (mc == NULL) {
		return;
	}
	if (b == NULL || t == NULL) {
		mtl->cmdbuf_unsupported(mc, "copyFromBuffer:toTexture: an object that is not this device's");
		return;
	}
	struct b2l_mtl_region r = region_of(origin, size);
	mtl->cmdbuf_copy_buffer_to_texture(mc, b, offset, bytes_per_row, bytes_per_image, &r, t, (uint32_t)slice,
	    (uint32_t)level);
}

static void
blit_texture_to_buffer(id self, SEL _cmd, id from, unsigned long slice, unsigned long level, mtl_origin origin,
    mtl_size size, id to, unsigned long offset, unsigned long bytes_per_row, unsigned long bytes_per_image)
{
	(void)_cmd;
	struct b2l_mtl_cmdbuf *mc = recording(self);
	struct b2l_mtl_texture *t = mesa_texture(from);
	struct b2l_mtl_buffer *b = mesa_buffer(to);
	if (mc == NULL) {
		return;
	}
	if (b == NULL || t == NULL) {
		mtl->cmdbuf_unsupported(mc, "copyFromTexture:toBuffer: an object that is not this device's");
		return;
	}
	struct b2l_mtl_region r = region_of(origin, size);
	mtl->cmdbuf_copy_texture_to_buffer(mc, t, (uint32_t)slice, (uint32_t)level, &r, b, offset, bytes_per_row,
	    bytes_per_image);
}

/* Round 179: the two above with MTLBlitOption: 1 and 2, the depth or the stencil of a texture that has both (here none is made
 * with both in one: MTLPixelFormatDepth32Float_Stencil8 goes out as eight bytes, not as one of the two), 4, PVRTC in rows. */
static bool
blit_options_plain(struct b2l_mtl_cmdbuf *mc, id texture, unsigned long options)
{
	struct texture_state *s = mesa_texture(texture) != NULL ? state_of(texture) : NULL;
	const uint32_t format = s != NULL ? s->desc.pixel_format : 0;
	if ((options & 3) != 0 && (format == 255 || format == 260)) {
		mtl->cmdbuf_unsupported(mc, "a copy of the depth or of the stencil alone, of a texture that has both");
		return false;
	}
	return true;
}

static void
blit_buffer_to_texture_options(id self, SEL _cmd, id from, unsigned long offset, unsigned long bytes_per_row,
    unsigned long bytes_per_image, mtl_size size, id to, unsigned long slice, unsigned long level, mtl_origin origin,
    unsigned long options)
{
	struct b2l_mtl_cmdbuf *mc = recording(self);
	if (mc != NULL && blit_options_plain(mc, to, options)) {
		blit_buffer_to_texture(self, _cmd, from, offset, bytes_per_row, bytes_per_image, size, to, slice, level, origin);
	}
}

static void
blit_texture_to_buffer_options(id self, SEL _cmd, id from, unsigned long slice, unsigned long level, mtl_origin origin,
    mtl_size size, id to, unsigned long offset, unsigned long bytes_per_row, unsigned long bytes_per_image, unsigned long options)
{
	struct b2l_mtl_cmdbuf *mc = recording(self);
	if (mc != NULL && blit_options_plain(mc, from, options)) {
		blit_texture_to_buffer(self, _cmd, from, slice, level, origin, size, to, offset, bytes_per_row, bytes_per_image);
	}
}

/* M4 (boot 82): Core Animation's one command buffer error. */
static void
blit_mipmaps(id self, SEL _cmd, id texture)
{
	struct b2l_mtl_cmdbuf *mc = recording(self);
	if (mc == NULL) {
		return;
	}
	struct b2l_mtl_texture *t = mesa_texture(texture);
	if (mtl->version < 3 || t == NULL) {
		mtl->cmdbuf_unsupported(mc, t == NULL ? "generateMipmapsForTexture: a texture that is not this device's" :
		    sel_getName(_cmd));
		return;
	}
	mtl->cmdbuf_generate_mipmaps(mc, t);
}

static void
blit_synchronize_texture(id self, SEL _cmd, id texture, unsigned long slice, unsigned long level)
{
	(void)self;
	(void)_cmd;
	(void)texture;
	(void)slice;
	(void)level;
}

/* ---- the compute encoder (M2b) ---- */

static void
compute_set_pipeline(id self, SEL _cmd, id state)
{
	struct b2l_mtl_cmdbuf *mc = recording(self);
	struct b2l_mtl_compute_pipeline *mp = mesa_compute(state);
	if (mc == NULL) {
		return;
	}
	if (mp == NULL && state != nil) {
		foreign(mc, _cmd, state);
		return;
	}
	mtl->cmdbuf_set_compute_pipeline(mc, mp);
}

static void
compute_buffer(id self, SEL _cmd, id buffer, unsigned long offset, unsigned long index)
{
	set_buffer(self, _cmd, B2L_MTL_COMPUTE, buffer, offset, index);
}

static void
compute_buffers(id self, SEL _cmd, const id *buffers, const unsigned long *offsets, CFRange range)
{
	set_buffers(self, _cmd, B2L_MTL_COMPUTE, buffers, offsets, range);
}

static void
compute_buffer_offset(id self, SEL _cmd, unsigned long offset, unsigned long index)
{
	(void)_cmd;
	struct b2l_mtl_cmdbuf *mc = recording(self);
	if (mc != NULL) {
		mtl->cmdbuf_set_buffer_offset(mc, B2L_MTL_COMPUTE, (uint32_t)index, offset);
	}
}

static void
compute_bytes(id self, SEL _cmd, const void *bytes, unsigned long length, unsigned long index)
{
	(void)_cmd;
	struct b2l_mtl_cmdbuf *mc = recording(self);
	if (mc != NULL) {
		mtl->cmdbuf_set_bytes(mc, B2L_MTL_COMPUTE, (uint32_t)index, bytes, length);
	}
}

static void
compute_texture(id self, SEL _cmd, id texture, unsigned long index)
{
	set_texture(self, _cmd, B2L_MTL_COMPUTE, texture, index);
}

static void
compute_textures(id self, SEL _cmd, const id *textures, CFRange range)
{
	for (CFIndex i = 0; textures != NULL && i < range.length; i++) {
		set_texture(self, _cmd, B2L_MTL_COMPUTE, textures[i], (unsigned long)(range.location + i));
	}
}

static void
compute_sampler(id self, SEL _cmd, id sampler, unsigned long index)
{
	set_sampler(self, _cmd, B2L_MTL_COMPUTE, sampler, index);
}

static void
compute_samplers(id self, SEL _cmd, const id *samplers, CFRange range)
{
	for (CFIndex i = 0; samplers != NULL && i < range.length; i++) {
		set_sampler(self, _cmd, B2L_MTL_COMPUTE, samplers[i], (unsigned long)(range.location + i));
	}
}

static void
compute_threadgroup_memory(id self, SEL _cmd, unsigned long length, unsigned long index)
{
	(void)_cmd;
	struct b2l_mtl_cmdbuf *mc = recording(self);
	if (mc != NULL) {
		mtl->cmdbuf_set_threadgroup_memory(mc, (uint32_t)index, (uint32_t)length);
	}
}

static void
compute_dispatch_groups(id self, SEL _cmd, mtl_size groups, mtl_size threads)
{
	(void)_cmd;
	struct b2l_mtl_cmdbuf *mc = recording(self);
	if (mc != NULL) {
		const uint32_t g[3] = { (uint32_t)groups.width, (uint32_t)groups.height, (uint32_t)groups.depth };
		const uint32_t t[3] = { (uint32_t)threads.width, (uint32_t)threads.height, (uint32_t)threads.depth };
		mtl->cmdbuf_dispatch(mc, g, t);
	}
}

/* Round 179: how many threadgroups is in a buffer (render_draw_indirect) */
static void
compute_dispatch_indirect(id self, SEL _cmd, id from, unsigned long from_offset, mtl_size threads)
{
	struct b2l_mtl_cmdbuf *mc = recording(self);
	if (mc != NULL && indirect_from(mc, _cmd, from, from_offset)) {
		const uint32_t g[3] = { 0, 0, 0 };
		const uint32_t t[3] = { (uint32_t)threads.width, (uint32_t)threads.height, (uint32_t)threads.depth };
		mtl->cmdbuf_dispatch(mc, g, t);
	}
}

/* dispatchThreads: the grid rounded up to whole threadgroups. Metal gives
 * non-uniform threadgroups only to the GPU families that have them (Apple4
 * and later), which this device does not claim, so a kernel run this way
 * checks its own bounds. */
static void
compute_dispatch_threads(id self, SEL _cmd, mtl_size grid, mtl_size threads)
{
	mtl_size groups = {
		threads.width != 0 ? (grid.width + threads.width - 1) / threads.width : 0,
		threads.height != 0 ? (grid.height + threads.height - 1) / threads.height : 0,
		threads.depth != 0 ? (grid.depth + threads.depth - 1) / threads.depth : 0,
	};
	compute_dispatch_groups(self, _cmd, groups, threads);
}

static void
compute_end(id self, SEL _cmd)
{
	(void)_cmd;
	struct b2l_mtl_cmdbuf *mc = recording(self);
	if (mc != NULL) {
		mtl->cmdbuf_compute_end(mc);
	}
	struct encoder_state *e = state_of(self);
	if (e != NULL) {
		e->ended = true;
	}
}

static void
compute_barrier_scope(id self, SEL _cmd, unsigned long scope)
{
	(void)self;
	(void)_cmd;
	(void)scope;                    /* every dispatch is followed by a barrier */
}

static unsigned long
compute_dispatch_type(id self, SEL _cmd)
{
	(void)self;
	(void)_cmd;
	return 0;                       /* MTLDispatchTypeSerial */
}

/* updateFence:, waitForFence: (and the render encoder's stage forms): one
 * queue whose commands run in order, so nothing to do. */
static void
encoder_fence(id self, SEL _cmd, id fence)
{
	(void)self;
	(void)_cmd;
	(void)fence;
}

static void
encoder_fence_stages(id self, SEL _cmd, id fence, unsigned long stages)
{
	(void)self;
	(void)_cmd;
	(void)fence;
	(void)stages;
}

/* ---- the device ---- */

static void plain_layer_formats(void);

static id
device_init(id self, SEL _cmd, unsigned port)
{
	(void)_cmd;
	struct objc_super sup = { self, gDeviceBase };
	self = ((super0_t)objc_msgSendSuper)(&sup, S("init"));
	gPort = port;
	gDevice = self;
	if (self == nil || trace_wanted()) {
		say("device for accelerator port %u: %s", port, self != nil ? "made" : "_MTLDevice's init gave nil");
	}
	if (self != nil) {
		mesa_open();
		plain_layer_formats();
	}
	return self;
}

static id
device_name(id self, SEL _cmd)
{
	(void)self;
	(void)_cmd;
	return (id)CFSTR("Mali-G76 MP12 (Panfrost, S10)");
}

static uint64_t
device_registry_id(id self, SEL _cmd)
{
	(void)self;
	(void)_cmd;
	return gPort != 0 ? gPort : 1;
}

static uint64_t
device_max_buffer_length(id self, SEL _cmd)
{
	(void)self;
	(void)_cmd;
	return 256ull << 20;
}

static unsigned long
device_max_texture_2d(id self, SEL _cmd)
{
	(void)self;
	(void)_cmd;
	return mtl != NULL && mdev != NULL ? mtl->device_max_texture_2d(mdev) : 8192;
}

static unsigned long
device_alignment_for_format(id self, SEL _cmd, unsigned long format)
{
	(void)self;
	(void)_cmd;
	(void)format;
	return 64;                      /* the Mali's row alignment */
}

static unsigned long
device_constant_alignment(id self, SEL _cmd)
{
	(void)self;
	(void)_cmd;
	return 256;
}

/* (Metal Performance Shaders divides its work by it; no protocol declares it, so a zero by forwarding is not possible) */
static unsigned long
device_core_count(id self, SEL _cmd)
{
	(void)self;
	(void)_cmd;
	return 12;                              /* the Mali-G76 MP12 */
}

static unsigned long
device_max_fragment_samplers(id self, SEL _cmd)
{
	(void)self;
	(void)_cmd;
	return 16;
}

/* Whether the caller is one of the two to whom Apple2 means no more than this GPU can do: Metal Performance Shaders, and VectorKit, the
 * drawing part of Maps. Asked of dyld once for each of the last two callers: boot 123 spent two thirds of backboardd's own time there,
 * when every question was looked up. */
static bool
apple2_is_enough_for(const void *caller)
{
	static const void *_Atomic one, *_Atomic other;
	if (caller == one) {
		return true;
	}
	if (caller == other) {
		return false;
	}
	Dl_info info = { 0 };
	const bool yes = dladdr(caller, &info) != 0 && info.dli_fname != NULL &&
	    (strstr(info.dli_fname, "MetalPerformanceShaders") != NULL || strstr(info.dli_fname, "/VectorKit") != NULL);
	if (yes) {
		one = caller;
	} else {
		other = caller;
	}
	return yes;
}

/*
 * Which of Apple's GPU families this one is: what Metal's own class answers for a
 * device with feature profile 0, the lowest, Apple1 and Common1. Metal
 * Performance Shaders also hear Apple2 (A8): they take a device only with one of
 * Apple2 to Apple11, and abort the program without (boot 121: Weather, for its
 * map). Nothing above keeps everyone off the tile shaders and image blocks of
 * Apple4 and later.
 *
 * Round 182: so does VectorKit, which takes Apple2 for one thing alone: that ASTC
 * is read (ggl::Device's constructor; ggl::getPixelFormat then gives the format
 * and not 0). The Mali reads it and b2l_mtl.c has every one of its formats, but
 * the no made format 0 of a landmark's texture, and Maps ended itself: "VectorKit
 * received null texture from Metal" (boot 200, over the Colosseum).
 *
 * Round 122 said no to everyone but MPS here, also to Apple1, and that was the
 * cause of most of what boots 122 and 123 showed. Core Animation takes Apple1 to
 * mean half precision is worth having (new_metal_context: bit 0 goes into the bit
 * for supportsNativeHardwareFP16) and drew with fixed_frag_lph_cpf instead of
 * _cph: the same first frames took 24 ms instead of 2 and every 500 jobs of the
 * GPU 1 to 2 s instead of 0.1. And RenderBox clipped with a Stencil8 texture,
 * never asked for before: black widgets, Photos' share sheet stuck.
 */
static bool
device_supports_family(id self, SEL _cmd, long family)
{
	static Class _Atomic metals;            /* _MTLDevice */
	if (metals == Nil) {
		metals = class_getSuperclass(objc_getClass("B2LMetalDevice"));
	}
	struct objc_super up = { self, metals };
	bool yes = ((bool (*)(struct objc_super *, SEL, long))objc_msgSendSuper)(&up, _cmd, family);
	if (!yes && family == 1002) {
		yes = apple2_is_enough_for(__builtin_return_address(0));
	}
	/* (round 136: the refusals only, eight a process; 24 answers of each process until then) */
	static _Atomic unsigned told;
	if (!yes && told < 8) {
		told++;
		trace("supportsFamily:%ld: no", family);
	}
	return yes;
}

static bool
device_supports_samples(id self, SEL _cmd, unsigned long count)
{
	(void)self;
	(void)_cmd;
	/* Round 142: two as well, drawn with four (b2l_mtl.c, texture_template): iOS's own wallpapers ask for two and drew
	 * nothing at all when the answer was no -- the black lock screen since the first build. */
	return count == 1 || count == 2 || count == 4;
}

static bool
device_one_amplification(id self, SEL _cmd, unsigned long count)
{
	(void)self;
	(void)_cmd;
	return count == 1;
}

static unsigned long
device_allocated(id self, SEL _cmd)
{
	(void)self;
	(void)_cmd;
	return mtl != NULL && mtl->version >= 7 ? (unsigned long)mtl->alive_bytes() : 0;
}

static mtl_size
device_max_threads(id self, SEL _cmd)
{
	(void)self;
	(void)_cmd;
	return (mtl_size){ 256, 256, 256 };     /* and 256 in all, as each pipeline says */
}

static unsigned long
device_threadgroup_memory(id self, SEL _cmd)
{
	(void)self;
	(void)_cmd;
	return 32768;
}

static unsigned long
device_max_layers(id self, SEL _cmd)
{
	(void)self;
	(void)_cmd;
	return 2048;
}

static uint64_t
device_shared_memory(id self, SEL _cmd)
{
	(void)self;
	(void)_cmd;
	uint64_t bytes = 0;
	size_t size = sizeof(bytes);
	return sysctlbyname("hw.memsize", &bytes, &size, NULL, 0) == 0 ? bytes : 0;
}

static uint64_t
device_working_set(id self, SEL _cmd)
{
	(void)self;
	(void)_cmd;
	return 1ull << 30;
}

static id
device_new_queue(id self, SEL _cmd)
{
	(void)_cmd;
	gDevice = self;
	if (gQueueClass == Nil) {
		say("newCommandQueue: no queue class, nil");
		return nil;
	}
	id queue = ((send0_t)objc_msgSend)(((send0_t)objc_msgSend)((id)gQueueClass, S("alloc")), S("init"));
	if (queue == nil || trace_wanted()) {
		say("newCommandQueue: %s", queue != nil ? "made" : "_MTLCommandQueue's init gave nil");
	}
	return queue;
}

static id
device_new_queue_max(id self, SEL _cmd, unsigned long count)
{
	(void)count;
	return device_new_queue(self, _cmd);
}

/* Round 124 (boot 123): the only way RealityKit asks for a queue; _MTLDevice's
 * own answers nil, and the Apple Vision Pro app ended on it. What the
 * descriptor holds (how many buffers, a log) asks nothing of this queue. */
static id
device_new_queue_descriptor(id self, SEL _cmd, id descriptor)
{
	(void)descriptor;
	return device_new_queue(self, _cmd);
}

/*
 * Round 124 (boot 123): what chip this is, for the pipeline libraries. Fitness's
 * rings, PencilKit (Freeform, Journal, Notes), the stickers, the keyboard, Siri
 * and Wallet open theirs with -newPipelineLibraryWithFilePath:error:, a folder
 * with one description (names, states, functions of the bundle's .metallib) and
 * one file of compiled shaders per Apple chip. Metal names that file after
 * -targetDeviceInfo and reads it without looking: _MTLDevice's own answers
 * NULL, and each of those programs ended at address 0x10. The compiled shaders
 * are of no use here, but the file has to be there with the version asked for.
 * The rest comes back to this device: -newLibraryWithFile:error:, the functions
 * by name and -newRenderPipelineStateWithDescriptor:options:reflection:error:.
 *
 * The chip is the A18 Pro's, of the iPhone this port says it is.
 */
struct target_info {
	uint32_t cpu_type, cpu_subtype, version;
	const char *name;
};
_Static_assert(offsetof(struct target_info, version) == 8 && offsetof(struct target_info, name) == 16,
    "as Metal's MTLPipelineLibraryBuilder reads it");

#define TARGET_NAME "g17p"
static struct target_info target = { 0x1000013, 0, 0x30000, TARGET_NAME };

static const struct target_info *
device_target_info(id self, SEL _cmd)
{
	(void)self;
	(void)_cmd;
	return &target;
}

/* The version in the header of a file of compiled shaders ("LPPM", 1, 1, version);
 * -1 when it is no such file. */
static int64_t
pipelines_version(const char *folder)
{
	char path[1100];
	uint32_t head[4] = { 0 };
	snprintf(path, sizeof(path), "%s/pipelines." TARGET_NAME, folder);
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	ssize_t got = fd >= 0 ? read(fd, head, sizeof(head)) : -1;
	if (fd >= 0) {
		close(fd);
	}
	return got == (ssize_t)sizeof(head) && head[0] == 0x4d50504c ? (int64_t)head[3] : -1;
}

static id
device_new_pipeline_library(id self, SEL _cmd, id file, id *error)
{
	char path[1024] = "";
	cstring(file, path, sizeof(path));
	int64_t version = pipelines_version(path);
	if (version >= 0) {
		target.version = (uint32_t)version;
	}
	id theirs = nil;
	struct objc_super up = { self, gDeviceBase };
	id made = ((id (*)(struct objc_super *, SEL, id, id *))objc_msgSendSuper)(&up, _cmd, file,
	    error != NULL ? error : &theirs);
	say("pipeline library %s: version 0x%llx of " TARGET_NAME ", %s", path, (unsigned long long)version,
	    made != nil ? "opened" : "refused");
	return made;
}

/*
 * Round 124 (boot 123): the ten-bit formats with room above white (552 to 555).
 * The Mali has none of them, the device says so (-supportsExtendedXR10Formats),
 * and Core Animation raises an exception when a layer is given one: Weather's
 * moon and the sky of the wallpapers ended there, as they never ask first. Their
 * layers get the eight-bit format of the same kind instead, which is also what
 * libb2l-mesa draws these formats as.
 */
static void (*set_layer_format)(id self, SEL _cmd, unsigned long format);

static void
layer_format(id self, SEL _cmd, unsigned long format)
{
	static _Atomic unsigned told;
	if (format >= 552 && format <= 555) {
		if (told++ < 4) {
			say("a layer's format %lu: %u instead", format, format & 1 ? 81 : 80);
		}
		format = format & 1 ? 81 : 80;
	}
	set_layer_format(self, _cmd, format);
}

static void
plain_layer_formats(void)
{
	static _Atomic bool done;
	Class layer = objc_getClass("CAMetalLayer");
	Method m = layer != Nil ? class_getInstanceMethod(layer, S("setPixelFormat:")) : NULL;
	if (m != NULL && !atomic_exchange(&done, true)) {
		set_layer_format = (void (*)(id, SEL, unsigned long))method_getImplementation(m);
		method_setImplementation(m, (IMP)layer_format);
	}
}

/* ---- the queue ---- */

static id
queue_label(id self, SEL _cmd)
{
	(void)self;
	(void)_cmd;
	return (id)CFSTR("B2LMetalQueue");
}

/* The two priorities of a queue: taken (they answer yes), and one for all here. */
static bool
queue_take_number(id self, SEL _cmd, unsigned long value)
{
	(void)self;
	(void)_cmd;
	(void)value;
	return true;
}

/*
 * -dealloc of the queue: NSObject's, not Metal's. The queue is made with
 * -init, not with Metal's initializer (-initWithDevice:), and
 * _MTLCommandQueue's -dealloc lets go of what that makes (HakiOS:
 * dispatch_release(NULL) faulted on its phone).
 */
static void
queue_dealloc(id self, SEL _cmd)
{
	struct objc_super sup = { self, objc_getClass("NSObject") };
	((void (*)(struct objc_super *, SEL))objc_msgSendSuper)(&sup, _cmd);
}

static void
register_queue_class(void)
{
	Class base = objc_getClass("_MTLCommandQueue");
	if (base == Nil) {
		say("this system has no _MTLCommandQueue: no queue class");
		return;
	}
	Class cls = objc_allocateClassPair(base, "B2LMetalQueue", 0);
	if (cls == Nil) {
		return;
	}
	remember_protocol(cls, objc_getProtocol("MTLCommandQueue"));
	declare_family(cls, "MTLCommandQueue");
	class_addMethod(cls, S("device"), (IMP)object_device, "@@:");
	class_addMethod(cls, S("label"), (IMP)queue_label, "@@:");
	class_addMethod(cls, S("setLabel:"), (IMP)object_nothing_id, "v@:@");
	class_addMethod(cls, S("setCompletionQueue:"), (IMP)object_nothing_id, "v@:@");
	class_addMethod(cls, S("setGPUPriority:"), (IMP)queue_take_number, "B@:Q");
	class_addMethod(cls, S("setBackgroundGPUPriority:"), (IMP)queue_take_number, "B@:Q");
	class_addMethod(cls, S("getGPUPriority"), (IMP)object_zero, "Q@:");
	class_addMethod(cls, S("getBackgroundGPUPriority"), (IMP)object_zero, "Q@:");
	class_addMethod(cls, S("commandBuffer"), (IMP)queue_command_buffer, "@@:");
	class_addMethod(cls, S("commandBufferWithUnretainedReferences"), (IMP)queue_command_buffer, "@@:");
	class_addMethod(cls, S("commandBufferWithDescriptor:"), (IMP)queue_command_buffer_descriptor, "@@:@");
	class_addMethod(cls, S("insertDebugCaptureBoundary"), (IMP)object_nothing, "v@:");
	class_addMethod(cls, S("addResidencySet:"), (IMP)object_nothing_id, "v@:@");
	class_addMethod(cls, S("removeResidencySet:"), (IMP)object_nothing_id, "v@:@");
	class_addMethod(cls, S("addResidencySets:count:"), (IMP)object_ignore_pointer_count, "v@:r^@Q");
	class_addMethod(cls, S("removeResidencySets:count:"), (IMP)object_ignore_pointer_count, "v@:r^@Q");
	class_addMethod(cls, S("dealloc"), (IMP)queue_dealloc, "v@:");
	class_addMethod(cls, S("methodSignatureForSelector:"), (IMP)object_signature, "@@::");
	class_addMethod(cls, S("forwardInvocation:"), (IMP)object_forward, "v@:@");
	objc_registerClassPair(cls);
	gQueueClass = cls;
}

/* ---- the object classes ---- */

#define REGION "{?={?=QQQ}{?=QQQ}}"
#define ORIGIN "{?=QQQ}"
#define SIZE "{?=QQQ}"

static void
register_object_classes(Class device)
{
	static const char *const buffer[] = { "MTLBuffer", "MTLResource", "MTLAllocation", NULL };
	static const char *const texture[] = { "MTLTexture", "MTLResource", "MTLAllocation", NULL };
	static const char *const texture_layout[] = { "MTLTextureLayout", NULL };
	static const char *const sampler[] = { "MTLSamplerState", NULL };
	static const char *const depth[] = { "MTLDepthStencilState", NULL };
	static const char *const library[] = { "MTLLibrary", NULL };
	static const char *const function[] = { "MTLFunction", NULL };
	static const char *const pipeline[] = { "MTLRenderPipelineState", NULL };
	static const char *const cmdbuf[] = { "MTLCommandBuffer", NULL };
	static const char *const render[] = { "MTLRenderCommandEncoder", "MTLCommandEncoder", NULL };
	static const char *const blit[] = { "MTLBlitCommandEncoder", "MTLCommandEncoder", NULL };
	static const char *const compute[] = { "MTLComputeCommandEncoder", "MTLCommandEncoder", NULL };
	static const char *const compute_pipeline[] = { "MTLComputePipelineState", NULL };
	static const char *const event[] = { "MTLEvent", NULL };
	static const char *const shared_event[] = { "MTLSharedEvent", "MTLEvent", NULL };
	static const char *const fence[] = { "MTLFence", NULL };
	static const char *const heap[] = { "MTLHeap", NULL };
	static const char *const residency[] = { "MTLResidencySet", NULL };
	static const char *const archive[] = { "MTLBinaryArchive", NULL };
	Class c;

	if ((c = object_class("B2LMetalBuffer", buffer)) != Nil) {
		class_addMethod(c, S("dealloc"), (IMP)buffer_dealloc, "v@:");
		class_addMethod(c, S("contents"), (IMP)buffer_contents, "^v@:");
		class_addMethod(c, S("length"), (IMP)buffer_length, "Q@:");
		class_addMethod(c, S("resourceOptions"), (IMP)buffer_options, "Q@:");
		class_addMethod(c, S("storageMode"), (IMP)buffer_storage_mode, "Q@:");
		class_addMethod(c, S("cpuCacheMode"), (IMP)buffer_cache_mode, "Q@:");
		class_addMethod(c, S("hazardTrackingMode"), (IMP)buffer_hazard_mode, "Q@:");
		class_addMethod(c, S("allocatedSize"), (IMP)buffer_allocated_size, "Q@:");
		class_addMethod(c, S("didModifyRange:"), (IMP)buffer_did_modify, "v@:{_NSRange=QQ}");
		class_addMethod(c, S("gpuAddress"), (IMP)buffer_gpu_address, "Q@:");
		class_addMethod(c, S("newLinearTextureWithDescriptor:offset:bytesPerRow:bytesPerImage:"),
		    (IMP)buffer_new_linear_texture, "@@:@QQQ");
		class_addMethod(c, S("newTextureWithDescriptor:offset:bytesPerRow:"), (IMP)buffer_new_texture, "@@:@QQ");
		class_addMethod(c, S("setPurgeableState:"), (IMP)object_non_volatile, "Q@:Q");
		class_addMethod(c, S("setOwnerWithIdentity:"), (IMP)object_owner_with_identity, "i@:I");
		class_addMethod(c, S("isAliasable"), (IMP)object_no, "B@:");
		class_addMethod(c, S("makeAliasable"), (IMP)resource_make_aliasable, "v@:");
		class_addMethod(c, S("heap"), (IMP)object_nil, "@@:");
		class_addMethod(c, S("removeAllDebugMarkers"), (IMP)object_nothing, "v@:");
		objc_registerClassPair(c);
		gBufferClass = c;
		class_addMethod(device, S("newBufferWithLength:options:"), (IMP)device_new_buffer, "@@:QQ");
		class_addMethod(device, S("newBufferWithBytes:length:options:"), (IMP)device_new_buffer_bytes, "@@:r^vQQ");
		class_addMethod(device, S("newBufferWithBytesNoCopy:length:options:deallocator:"),
		    (IMP)device_new_buffer_nocopy, "@@:^vQQ@?");
		class_addMethod(device, S("newBufferWithIOSurface:"), (IMP)device_new_buffer_iosurface, "@@:^{__IOSurface=}");
		class_addMethod(device, S("newBufferWithDescriptor:"), (IMP)device_new_buffer_descriptor, "@@:@");
	}
	if ((c = object_class("B2LMetalTexture", texture)) != Nil) {
		class_addMethod(c, S("dealloc"), (IMP)texture_dealloc, "v@:");
		class_addMethod(c, S("textureType"), (IMP)texture_type, "Q@:");
		class_addMethod(c, S("pixelFormat"), (IMP)texture_pixel_format, "Q@:");
		class_addMethod(c, S("width"), (IMP)texture_width, "Q@:");
		class_addMethod(c, S("height"), (IMP)texture_height, "Q@:");
		class_addMethod(c, S("depth"), (IMP)texture_depth, "Q@:");
		class_addMethod(c, S("mipmapLevelCount"), (IMP)texture_levels, "Q@:");
		class_addMethod(c, S("arrayLength"), (IMP)texture_array_length, "Q@:");
		class_addMethod(c, S("sampleCount"), (IMP)texture_sample_count, "Q@:");
		class_addMethod(c, S("usage"), (IMP)texture_usage, "Q@:");
		class_addMethod(c, S("storageMode"), (IMP)texture_storage_mode, "Q@:");
		class_addMethod(c, S("resourceOptions"), (IMP)texture_options, "Q@:");
		class_addMethod(c, S("cpuCacheMode"), (IMP)object_zero, "Q@:");
		class_addMethod(c, S("hazardTrackingMode"), (IMP)object_tracked, "Q@:");
		class_addMethod(c, S("allocatedSize"), (IMP)texture_allocated_size, "Q@:");
		class_addMethod(c, S("iosurface"), (IMP)texture_iosurface, "^{__IOSurface=}@:");
		class_addMethod(c, S("iosurfacePlane"), (IMP)texture_plane, "Q@:");
		class_addMethod(c, S("rotation"), (IMP)texture_rotation, "Q@:");
		class_addMethod(c, S("isFramebufferOnly"), (IMP)object_no, "B@:");
		class_addMethod(c, S("isCompressed"), (IMP)object_no, "B@:");
		class_addMethod(c, S("allowGPUOptimizedContents"), (IMP)object_no, "B@:");
		class_addMethod(c, S("isShareable"), (IMP)object_no, "B@:");
		class_addMethod(c, S("isAliasable"), (IMP)object_no, "B@:");
		class_addMethod(c, S("makeAliasable"), (IMP)resource_make_aliasable, "v@:");
		class_addMethod(c, S("parentTexture"), (IMP)texture_parent, "@@:");
		class_addMethod(c, S("parentRelativeLevel"), (IMP)texture_parent_level, "Q@:");
		class_addMethod(c, S("parentRelativeSlice"), (IMP)texture_parent_slice, "Q@:");
		class_addMethod(c, S("newTextureViewWithPixelFormat:"), (IMP)texture_view_format, "@@:Q");
		class_addMethod(c, S("newTextureViewWithPixelFormat:textureType:levels:slices:"), (IMP)texture_view_range,
		    "@@:QQ{_NSRange=QQ}{_NSRange=QQ}");
		class_addMethod(c, S("newTextureViewWithPixelFormat:textureType:levels:slices:swizzle:"),
		    (IMP)texture_view_swizzle, "@@:QQ{_NSRange=QQ}{_NSRange=QQ}{?=CCCC}");
		class_addMethod(c, S("buffer"), (IMP)texture_on_buffer, "@@:");
		class_addMethod(c, S("bufferOffset"), (IMP)texture_buffer_offset, "Q@:");
		class_addMethod(c, S("bufferBytesPerRow"), (IMP)texture_buffer_row, "Q@:");
		class_addMethod(c, S("heap"), (IMP)object_nil, "@@:");
		class_addMethod(c, S("compressionType"), (IMP)object_zero, "q@:");
		class_addMethod(c, S("swizzle"), (IMP)texture_swizzle, "{?=CCCC}@:");
		class_addMethod(c, S("gpuResourceID"), (IMP)texture_resource_id, "{?=Q}@:");
		class_replaceMethod(c, S("setLabel:"), (IMP)texture_set_label, "v@:@");
		class_addMethod(c, S("setPurgeableState:"), (IMP)object_non_volatile, "Q@:Q");
		class_addMethod(c, S("setOwnerWithIdentity:"), (IMP)object_owner_with_identity, "i@:I");
		class_addMethod(c, S("replaceRegion:mipmapLevel:withBytes:bytesPerRow:"), (IMP)texture_replace,
		    "v@:" REGION "Qr^vQ");
		class_addMethod(c, S("replaceRegion:mipmapLevel:slice:withBytes:bytesPerRow:bytesPerImage:"),
		    (IMP)texture_replace_slice, "v@:" REGION "QQr^vQQ");
		class_addMethod(c, S("getBytes:bytesPerRow:fromRegion:mipmapLevel:"), (IMP)texture_get,
		    "v@:^vQ" REGION "Q");
		class_addMethod(c, S("getBytes:bytesPerRow:bytesPerImage:fromRegion:mipmapLevel:slice:"),
		    (IMP)texture_get_slice, "v@:^vQQ" REGION "QQ");
		objc_registerClassPair(c);
		gTextureClass = c;
		class_addMethod(device, S("newTextureWithDescriptor:"), (IMP)device_new_texture, "@@:@");
		class_addMethod(device, S("newTextureWithDescriptor:iosurface:plane:"), (IMP)device_new_texture_iosurface,
		    "@@:@^{__IOSurface=}Q");
		class_addMethod(device, S("newTextureWithDescriptor:iosurface:plane:slice:"), (IMP)device_new_texture_iosurface_slice,
		    "@@:@^{__IOSurface=}QQ");
		class_addMethod(device, S("newTextureWithBytesNoCopy:length:descriptor:deallocator:"),
		    (IMP)device_new_texture_nocopy, "@@:^vQ@@?");
	}
	if ((c = object_class("B2LMetalTextureLayout", texture_layout)) != Nil) {
		class_addMethod(c, S("dealloc"), (IMP)layout_dealloc, "v@:");
		class_addMethod(c, S("size"), (IMP)layout_size, "Q@:");
		class_addMethod(c, S("alignment"), (IMP)layout_alignment, "Q@:");
		class_addMethod(c, S("watermark"), (IMP)layout_watermark, "{?=QQ}@:");
		class_addMethod(c, S("initializeTextureMemory:"), (IMP)layout_start, "v@:^v");
		class_addMethod(c, S("finalizeTextureMemory:"), (IMP)layout_finish, "v@:^v");
		class_addMethod(c, S("copyFromLinearBytes:linearOffset:linearBytesPerRow:linearBytesPerImage:"
		    "toTextureMemory:textureSlice:textureLevel:textureRegion:"), (IMP)layout_from_linear,
		    "v@:r^vQQQ^vQQ{?={?=QQQ}{?=QQQ}}");
		class_addMethod(c, S("copyFromTextureMemory:textureSlice:textureLevel:textureRegion:"
		    "toLinearBytes:linearOffset:linearBytesPerRow:linearBytesPerImage:"), (IMP)layout_to_linear,
		    "v@:r^vQQ{?={?=QQQ}{?=QQQ}}^vQQQ");
		objc_registerClassPair(c);
		gTextureLayoutClass = c;
		class_addMethod(device, S("newTextureLayoutWithDescriptor:isHeapOrBufferBacked:"),
		    (IMP)device_new_texture_layout, "@@:@B");
	}
	if ((c = object_class("B2LMetalSamplerState", sampler)) != Nil) {
		class_addMethod(c, S("dealloc"), (IMP)sampler_dealloc, "v@:");
		class_addMethod(c, S("gpuResourceID"), (IMP)sampler_resource_id, "{?=Q}@:");
		objc_registerClassPair(c);
		gSamplerClass = c;
		class_addMethod(device, S("newSamplerStateWithDescriptor:"), (IMP)device_new_sampler, "@@:@");
	}
	if ((c = object_class("B2LMetalDepthStencilState", depth)) != Nil) {
		class_addMethod(c, S("dealloc"), (IMP)depth_stencil_dealloc, "v@:");
		class_addMethod(c, S("gpuResourceID"), (IMP)object_resource_id, "{?=Q}@:");
		objc_registerClassPair(c);
		gDepthStencilClass = c;
		class_addMethod(device, S("newDepthStencilStateWithDescriptor:"), (IMP)device_new_depth_stencil, "@@:@");
	}
	if ((c = object_class("B2LMetalFunction", function)) != Nil) {
		class_addMethod(c, S("dealloc"), (IMP)function_dealloc, "v@:");
		class_addMethod(c, S("name"), (IMP)function_name_of, "@@:");
		class_addMethod(c, S("functionType"), (IMP)function_type, "Q@:");
		class_addMethod(c, S("bitCodeHash"), (IMP)function_bitcode_hash, "r^{?=[32C]}@:");
		class_addMethod(c, S("functionConstantsDictionary"), (IMP)function_constants_dictionary, "@@:");
		class_addMethod(c, S("vertexAttributes"), (IMP)function_vertex_attributes, "@@:");
		class_addMethod(c, S("stageInputAttributes"), (IMP)function_stage_attributes, "@@:");
		class_addMethod(c, S("returnType"), (IMP)function_returns, "@@:");
		class_addMethod(c, S("arguments"), (IMP)function_takes, "@@:");
		class_addMethod(c, S("reflectionWithOptions:"), (IMP)function_reflection, "@@:Q");
		class_addMethod(c, S("reflectionWithOptions:binaryArchives:"), (IMP)function_reflection_with, "@@:Q@");
		class_addMethod(c, S("reflectionWithOptions:pipelineLibrary:"), (IMP)function_reflection_with, "@@:Q@");
		class_addMethod(c, S("reflectionWithOptions:completionHandler:"), (IMP)function_reflection_async, "v@:Q@?");
		class_addMethod(c, S("patchType"), (IMP)object_zero, "Q@:");
		class_addMethod(c, S("patchControlPointCount"), (IMP)object_zero, "q@:");
		class_addMethod(c, S("options"), (IMP)object_zero, "Q@:");
		class_addMethod(c, S("newArgumentEncoderWithBufferIndex:"), (IMP)function_new_argument_encoder, "@@:Q");
		class_addMethod(c, S("newArgumentEncoderWithBufferIndex:reflection:"),
		    (IMP)function_new_argument_encoder_reflection, "@@:Q^@");
		objc_registerClassPair(c);
		gFunctionClass = c;
	}
	register_argument_classes(device);
	if ((c = object_class("B2LMetalLibrary", library)) != Nil) {
		class_addMethod(c, S("dealloc"), (IMP)library_dealloc, "v@:");
		class_addMethod(c, S("functionNames"), (IMP)library_function_names, "@@:");
		class_addMethod(c, S("externFunctionNames"), (IMP)function_empty_array, "@@:");
		class_addMethod(c, S("newFunctionWithName:"), (IMP)library_new_function, "@@:@");
		class_addMethod(c, S("newFunctionWithName:constantValues:error:"), (IMP)library_new_function_constants,
		    "@@:@@^@");
		class_addMethod(c, S("newFunctionWithDescriptor:error:"), (IMP)library_new_function_descriptor, "@@:@^@");
		class_addMethod(c, S("newFunctionWithDescriptor:completionHandler:"),
		    (IMP)library_new_function_descriptor_async, "v@:@@?");
		class_addMethod(c, S("newFunctionWithName:constantValues:functionCache:error:"),
		    (IMP)library_new_function_cached, "@@:@@@^@");
		class_addMethod(c, S("newFunctionWithName:constantValues:functionCache:specializedName:error:"),
		    (IMP)library_new_function_cached_named, "@@:@@@@^@");
		class_addMethod(c, S("newFunctionWithName:constantValues:pipelineLibrary:error:"),
		    (IMP)library_new_function_cached, "@@:@@@^@");
		class_addMethod(c, S("newFunctionWithName:constantValues:completionHandler:"),
		    (IMP)library_new_function_constants_async, "v@:@@@?");
		class_addMethod(c, S("type"), (IMP)object_zero, "q@:");        /* MTLLibraryTypeExecutable */
		class_addMethod(c, S("installName"), (IMP)object_nil, "@@:");
		objc_registerClassPair(c);
		gLibraryClass = c;
		class_addMethod(device, S("newLibraryWithURL:error:"), (IMP)device_new_library_url, "@@:@^@");
		class_addMethod(device, S("newLibraryWithFile:error:"), (IMP)device_new_library_file, "@@:@^@");
		class_addMethod(device, S("newLibraryWithData:error:"), (IMP)device_new_library_data, "@@:@^@");
		class_addMethod(device, S("newLibraryWithSource:options:compilerTask:error:"), (IMP)device_new_library_source, "@@:@@@^@");
		class_addMethod(device, S("newLibraryWithSource:options:compilerTask:completionHandler:"),
		    (IMP)device_new_library_source_async, "v@:@@@@?");
		/* (newLibraryWithDescriptor:..., the older name of both, sends these) */
		class_addMethod(device, S("newLibraryWithStitchedDescriptor:error:"), (IMP)device_new_library_stitched, "@@:@^@");
		class_addMethod(device, S("newLibraryWithStitchedDescriptor:completionHandler:"),
		    (IMP)device_new_library_stitched_async, "v@:@@?");
		class_addMethod(device, S("newDefaultLibrary"), (IMP)device_new_default_library, "@@:");
		class_addMethod(device, S("newDefaultLibraryWithBundle:error:"), (IMP)device_new_default_library_bundle,
		    "@@:@^@");
	}
	if ((c = object_class("B2LMetalRenderPipelineState", pipeline)) != Nil) {
		class_addMethod(c, S("dealloc"), (IMP)pipeline_dealloc, "v@:");
		class_addMethod(c, S("reflection"), (IMP)pipeline_reflection, "@@:");
		class_addMethod(c, S("supportIndirectCommandBuffers"), (IMP)object_no, "B@:");
		class_addMethod(c, S("threadgroupSizeMatchesTileSize"), (IMP)object_no, "B@:");
		class_addMethod(c, S("imageblockSampleLength"), (IMP)object_zero, "Q@:");
		class_addMethod(c, S("gpuResourceID"), (IMP)object_resource_id, "{?=Q}@:");
		objc_registerClassPair(c);
		gRenderPipelineClass = c;
		class_addMethod(device, S("newRenderPipelineStateWithDescriptor:error:"), (IMP)device_new_render_pipeline,
		    "@@:@^@");
		class_addMethod(device, S("newRenderPipelineStateWithDescriptor:options:reflection:error:"),
		    (IMP)device_new_render_pipeline_options, "@@:@Q^@^@");
	}
	if ((c = object_class("B2LMetalRenderEncoder", render)) != Nil) {
		class_addMethod(c, S("dealloc"), (IMP)encoder_dealloc, "v@:");
		class_addMethod(c, S("endEncoding"), (IMP)render_end, "v@:");
		class_addMethod(c, S("pushDebugGroup:"), (IMP)encoder_debug_group, "v@:@");
		class_addMethod(c, S("popDebugGroup"), (IMP)object_nothing, "v@:");
		class_addMethod(c, S("insertDebugSignpost:"), (IMP)encoder_debug_group, "v@:@");
		class_addMethod(c, S("setRenderPipelineState:"), (IMP)render_set_pipeline, "v@:@");
		class_addMethod(c, S("setVertexBuffer:offset:atIndex:"), (IMP)render_vertex_buffer, "v@:@QQ");
		class_addMethod(c, S("setFragmentBuffer:offset:atIndex:"), (IMP)render_fragment_buffer, "v@:@QQ");
		class_addMethod(c, S("setVertexBuffers:offsets:withRange:"), (IMP)render_vertex_buffers,
		    "v@:r^@r^Q{_NSRange=QQ}");
		class_addMethod(c, S("setFragmentBuffers:offsets:withRange:"), (IMP)render_fragment_buffers,
		    "v@:r^@r^Q{_NSRange=QQ}");
		class_addMethod(c, S("setVertexBufferOffset:atIndex:"), (IMP)render_vertex_buffer_offset, "v@:QQ");
		class_addMethod(c, S("setFragmentBufferOffset:atIndex:"), (IMP)render_fragment_buffer_offset, "v@:QQ");
		class_addMethod(c, S("setVertexBytes:length:atIndex:"), (IMP)render_vertex_bytes, "v@:r^vQQ");
		class_addMethod(c, S("setFragmentBytes:length:atIndex:"), (IMP)render_fragment_bytes, "v@:r^vQQ");
		class_addMethod(c, S("setVertexTexture:atIndex:"), (IMP)render_vertex_texture, "v@:@Q");
		class_addMethod(c, S("setFragmentTexture:atIndex:"), (IMP)render_fragment_texture, "v@:@Q");
		class_addMethod(c, S("setVertexTextures:withRange:"), (IMP)render_vertex_textures, "v@:r^@{_NSRange=QQ}");
		class_addMethod(c, S("setFragmentTextures:withRange:"), (IMP)render_fragment_textures,
		    "v@:r^@{_NSRange=QQ}");
		class_addMethod(c, S("setVertexSamplerState:atIndex:"), (IMP)render_vertex_sampler, "v@:@Q");
		class_addMethod(c, S("setFragmentSamplerState:atIndex:"), (IMP)render_fragment_sampler, "v@:@Q");
		class_addMethod(c, S("setVertexSamplerState:lodMinClamp:lodMaxClamp:atIndex:"), (IMP)render_vertex_sampler_clamped, "v@:@ffQ");
		class_addMethod(c, S("setFragmentSamplerState:lodMinClamp:lodMaxClamp:atIndex:"), (IMP)render_fragment_sampler_clamped, "v@:@ffQ");
		class_addMethod(c, S("setVertexSamplerStates:lodMinClamps:lodMaxClamps:withRange:"), (IMP)render_vertex_samplers_clamped,
		    "v@:r^@r^fr^f{_NSRange=QQ}");
		class_addMethod(c, S("setFragmentSamplerStates:lodMinClamps:lodMaxClamps:withRange:"), (IMP)render_fragment_samplers_clamped,
		    "v@:r^@r^fr^f{_NSRange=QQ}");
		class_addMethod(c, S("setVertexSamplerStates:withRange:"), (IMP)render_vertex_samplers,
		    "v@:r^@{_NSRange=QQ}");
		class_addMethod(c, S("setFragmentSamplerStates:withRange:"), (IMP)render_fragment_samplers,
		    "v@:r^@{_NSRange=QQ}");
		class_addMethod(c, S("setFragmentTexture:atTextureIndex:samplerState:atSamplerIndex:"),
		    (IMP)render_fragment_texture_sampler, "v@:@Q@Q");
		class_addMethod(c, S("setViewport:"), (IMP)render_viewport, "v@:{?=dddddd}");
		class_addMethod(c, S("setViewports:count:"), (IMP)render_viewports, "v@:r^{?=dddddd}Q");
		class_addMethod(c, S("setScissorRect:"), (IMP)render_scissor, "v@:{?=QQQQ}");
		class_addMethod(c, S("setScissorRects:count:"), (IMP)render_scissors, "v@:r^{?=QQQQ}Q");
		class_addMethod(c, S("setCullMode:"), (IMP)render_cull, "v@:Q");
		class_addMethod(c, S("setFrontFacingWinding:"), (IMP)render_winding, "v@:Q");
		class_addMethod(c, S("setTriangleFillMode:"), (IMP)render_fill, "v@:Q");
		class_addMethod(c, S("setDepthClipMode:"), (IMP)render_depth_clip, "v@:Q");
		class_addMethod(c, S("setDepthBias:slopeScale:clamp:"), (IMP)render_depth_bias, "v@:fff");
		class_addMethod(c, S("setDepthStencilState:"), (IMP)render_depth_stencil, "v@:@");
		class_addMethod(c, S("setStencilReferenceValue:"), (IMP)render_stencil_ref, "v@:I");
		class_addMethod(c, S("setStencilFrontReferenceValue:backReferenceValue:"), (IMP)render_stencil_refs,
		    "v@:II");
		class_addMethod(c, S("setBlendColorRed:green:blue:alpha:"), (IMP)render_blend_color, "v@:ffff");
		class_addMethod(c, S("setVisibilityResultMode:offset:"), (IMP)render_visibility, "v@:QQ");
		class_addMethod(c, S("useResource:usage:"), (IMP)render_ignore_id_number, "v@:@Q");
		class_addMethod(c, S("useResource:usage:stages:"), (IMP)render_ignore_id_number2, "v@:@QQ");
		class_addMethod(c, S("setColorStoreAction:atIndex:"), (IMP)render_store_action, "v@:QQ");
		class_addMethod(c, S("setColorStoreActionOptions:atIndex:"), (IMP)render_store_action, "v@:QQ");
		class_addMethod(c, S("setDepthStoreAction:"), (IMP)render_store_action_one, "v@:Q");
		class_addMethod(c, S("setDepthStoreActionOptions:"), (IMP)render_store_action_one, "v@:Q");
		class_addMethod(c, S("setStencilStoreAction:"), (IMP)render_store_action_one, "v@:Q");
		class_addMethod(c, S("setStencilStoreActionOptions:"), (IMP)render_store_action_one, "v@:Q");
		class_addMethod(c, S("useHeap:"), (IMP)object_nothing_id, "v@:@");
		class_addMethod(c, S("useHeap:stages:"), (IMP)render_ignore_id_number, "v@:@Q");
		class_addMethod(c, S("useResources:count:usage:"), (IMP)render_ignore_id_number2, "v@:r^@QQ");
		class_addMethod(c, S("useResources:count:usage:stages:"), (IMP)render_ignore_id_number3, "v@:r^@QQQ");
		class_addMethod(c, S("useHeaps:count:"), (IMP)object_ignore_pointer_count, "v@:r^@Q");
		class_addMethod(c, S("useHeaps:count:stages:"), (IMP)render_ignore_id_number2, "v@:r^@QQ");
		class_addMethod(c, S("textureBarrier"), (IMP)object_nothing, "v@:");
		class_addMethod(c, S("updateFence:afterStages:"), (IMP)encoder_fence_stages, "v@:@Q");
		class_addMethod(c, S("waitForFence:beforeStages:"), (IMP)encoder_fence_stages, "v@:@Q");
		class_addMethod(c, S("memoryBarrierWithScope:afterStages:beforeStages:"), (IMP)render_ignore_numbers3,
		    "v@:QQQ");
		class_addMethod(c, S("drawPrimitives:vertexStart:vertexCount:"), (IMP)render_draw3, "v@:QQQ");
		class_addMethod(c, S("drawPrimitives:vertexStart:vertexCount:instanceCount:"), (IMP)render_draw4, "v@:QQQQ");
		class_addMethod(c, S("drawPrimitives:vertexStart:vertexCount:instanceCount:baseInstance:"),
		    (IMP)render_draw5, "v@:QQQQQ");
		class_addMethod(c, S("drawPrimitives:indirectBuffer:indirectBufferOffset:"), (IMP)render_draw_indirect, "v@:Q@Q");
		class_addMethod(c, S("drawIndexedPrimitives:indexType:indexBuffer:indexBufferOffset:indirectBuffer:indirectBufferOffset:"),
		    (IMP)render_draw_indexed_indirect, "v@:QQ@Q@Q");
		class_addMethod(c, S("drawIndexedPrimitives:indexCount:indexType:indexBuffer:indexBufferOffset:"),
		    (IMP)render_draw_indexed, "v@:QQQ@Q");
		class_addMethod(c,
		    S("drawIndexedPrimitives:indexCount:indexType:indexBuffer:indexBufferOffset:instanceCount:"),
		    (IMP)render_draw_indexed_instanced, "v@:QQQ@QQ");
		class_addMethod(c,
		    S("drawIndexedPrimitives:indexCount:indexType:indexBuffer:indexBufferOffset:instanceCount:baseVertex:"
		      "baseInstance:"),
		    (IMP)render_draw_indexed_base, "v@:QQQ@QQqQ");
		objc_registerClassPair(c);
		gRenderEncoderClass = c;
	}
	if ((c = object_class("B2LMetalBlitEncoder", blit)) != Nil) {
		class_addMethod(c, S("dealloc"), (IMP)encoder_dealloc, "v@:");
		class_addMethod(c, S("endEncoding"), (IMP)encoder_end, "v@:");
		class_addMethod(c, S("pushDebugGroup:"), (IMP)encoder_debug_group, "v@:@");
		class_addMethod(c, S("popDebugGroup"), (IMP)object_nothing, "v@:");
		class_addMethod(c, S("insertDebugSignpost:"), (IMP)encoder_debug_group, "v@:@");
		class_addMethod(c, S("copyFromBuffer:sourceOffset:toBuffer:destinationOffset:size:"),
		    (IMP)blit_copy_buffer, "v@:@Q@QQ");
		class_addMethod(c, S("fillBuffer:range:value:"), (IMP)blit_fill, "v@:@{_NSRange=QQ}C");
		class_addMethod(c,
		    S("copyFromTexture:sourceSlice:sourceLevel:sourceOrigin:sourceSize:toTexture:destinationSlice:"
		      "destinationLevel:destinationOrigin:"),
		    (IMP)blit_copy_texture, "v@:@QQ" ORIGIN SIZE "@QQ" ORIGIN);
		class_addMethod(c, S("copyFromTexture:toTexture:"), (IMP)blit_copy_texture_whole, "v@:@@");
		class_addMethod(c,
		    S("copyFromTexture:sourceSlice:sourceLevel:toTexture:destinationSlice:destinationLevel:sliceCount:levelCount:"),
		    (IMP)blit_copy_texture_slices, "v@:@QQ@QQQQ");
		class_addMethod(c,
		    S("copyFromBuffer:sourceOffset:sourceBytesPerRow:sourceBytesPerImage:sourceSize:toTexture:"
		      "destinationSlice:destinationLevel:destinationOrigin:"),
		    (IMP)blit_buffer_to_texture, "v@:@QQQ" SIZE "@QQ" ORIGIN);
		class_addMethod(c,
		    S("copyFromBuffer:sourceOffset:sourceBytesPerRow:sourceBytesPerImage:sourceSize:toTexture:"
		      "destinationSlice:destinationLevel:destinationOrigin:options:"),
		    (IMP)blit_buffer_to_texture_options, "v@:@QQQ" SIZE "@QQ" ORIGIN "Q");
		class_addMethod(c,
		    S("copyFromTexture:sourceSlice:sourceLevel:sourceOrigin:sourceSize:toBuffer:destinationOffset:"
		      "destinationBytesPerRow:destinationBytesPerImage:"),
		    (IMP)blit_texture_to_buffer, "v@:@QQ" ORIGIN SIZE "@QQQ");
		class_addMethod(c,
		    S("copyFromTexture:sourceSlice:sourceLevel:sourceOrigin:sourceSize:toBuffer:destinationOffset:"
		      "destinationBytesPerRow:destinationBytesPerImage:options:"),
		    (IMP)blit_texture_to_buffer_options, "v@:@QQ" ORIGIN SIZE "@QQQQ");
		class_addMethod(c, S("generateMipmapsForTexture:"), (IMP)blit_mipmaps, "v@:@");
		class_addMethod(c, S("synchronizeResource:"), (IMP)object_nothing_id, "v@:@");
		class_addMethod(c, S("synchronizeTexture:slice:level:"), (IMP)blit_synchronize_texture, "v@:@QQ");
		class_addMethod(c, S("optimizeContentsForGPUAccess:"), (IMP)object_nothing_id, "v@:@");
		class_addMethod(c, S("optimizeContentsForGPUAccess:slice:level:"), (IMP)blit_synchronize_texture, "v@:@QQ");
		class_addMethod(c, S("optimizeContentsForCPUAccess:"), (IMP)object_nothing_id, "v@:@");
		class_addMethod(c, S("optimizeContentsForCPUAccess:slice:level:"), (IMP)blit_synchronize_texture, "v@:@QQ");
		class_addMethod(c, S("updateFence:"), (IMP)encoder_fence, "v@:@");
		class_addMethod(c, S("waitForFence:"), (IMP)encoder_fence, "v@:@");
		objc_registerClassPair(c);
		gBlitEncoderClass = c;
	}
	if ((c = object_class("B2LMetalComputeEncoder", compute)) != Nil) {
		class_addMethod(c, S("dealloc"), (IMP)encoder_dealloc, "v@:");
		class_addMethod(c, S("endEncoding"), (IMP)compute_end, "v@:");
		class_addMethod(c, S("pushDebugGroup:"), (IMP)encoder_debug_group, "v@:@");
		class_addMethod(c, S("popDebugGroup"), (IMP)object_nothing, "v@:");
		class_addMethod(c, S("insertDebugSignpost:"), (IMP)encoder_debug_group, "v@:@");
		class_addMethod(c, S("setComputePipelineState:"), (IMP)compute_set_pipeline, "v@:@");
		class_addMethod(c, S("setBuffer:offset:atIndex:"), (IMP)compute_buffer, "v@:@QQ");
		class_addMethod(c, S("setBuffers:offsets:withRange:"), (IMP)compute_buffers, "v@:r^@r^Q{_NSRange=QQ}");
		class_addMethod(c, S("setBufferOffset:atIndex:"), (IMP)compute_buffer_offset, "v@:QQ");
		class_addMethod(c, S("setBytes:length:atIndex:"), (IMP)compute_bytes, "v@:r^vQQ");
		class_addMethod(c, S("setTexture:atIndex:"), (IMP)compute_texture, "v@:@Q");
		class_addMethod(c, S("setTextures:withRange:"), (IMP)compute_textures, "v@:r^@{_NSRange=QQ}");
		class_addMethod(c, S("setSamplerState:atIndex:"), (IMP)compute_sampler, "v@:@Q");
		class_addMethod(c, S("setSamplerStates:withRange:"), (IMP)compute_samplers, "v@:r^@{_NSRange=QQ}");
		class_addMethod(c, S("setSamplerState:lodMinClamp:lodMaxClamp:atIndex:"), (IMP)compute_sampler_clamped, "v@:@ffQ");
		class_addMethod(c, S("setSamplerStates:lodMinClamps:lodMaxClamps:withRange:"), (IMP)compute_samplers_clamped,
		    "v@:r^@r^fr^f{_NSRange=QQ}");
		class_addMethod(c, S("setThreadgroupMemoryLength:atIndex:"), (IMP)compute_threadgroup_memory, "v@:QQ");
		class_addMethod(c, S("dispatchThreadgroupsWithIndirectBuffer:indirectBufferOffset:threadsPerThreadgroup:"),
		    (IMP)compute_dispatch_indirect, "v@:@Q" SIZE);
		class_addMethod(c, S("dispatchThreadgroups:threadsPerThreadgroup:"), (IMP)compute_dispatch_groups,
		    "v@:" SIZE SIZE);
		class_addMethod(c, S("dispatchThreads:threadsPerThreadgroup:"), (IMP)compute_dispatch_threads,
		    "v@:" SIZE SIZE);
		class_addMethod(c, S("memoryBarrierWithScope:"), (IMP)compute_barrier_scope, "v@:Q");
		class_addMethod(c, S("memoryBarrierWithResources:count:"), (IMP)object_ignore_pointer_count, "v@:r^@Q");
		class_addMethod(c, S("useResource:usage:"), (IMP)render_ignore_id_number, "v@:@Q");
		class_addMethod(c, S("useResources:count:usage:"), (IMP)render_ignore_id_number2, "v@:r^@QQ");
		class_addMethod(c, S("useHeap:"), (IMP)object_nothing_id, "v@:@");
		class_addMethod(c, S("useHeaps:count:"), (IMP)object_ignore_pointer_count, "v@:r^@Q");
		class_addMethod(c, S("updateFence:"), (IMP)encoder_fence, "v@:@");
		class_addMethod(c, S("waitForFence:"), (IMP)encoder_fence, "v@:@");
		class_addMethod(c, S("dispatchType"), (IMP)compute_dispatch_type, "Q@:");
		objc_registerClassPair(c);
		gComputeEncoderClass = c;
	}
	if ((c = object_class("B2LMetalComputePipelineState", compute_pipeline)) != Nil) {
		class_addMethod(c, S("dealloc"), (IMP)compute_dealloc, "v@:");
		class_addMethod(c, S("reflection"), (IMP)compute_reflection, "@@:");
		class_addMethod(c, S("maxTotalThreadsPerThreadgroup"), (IMP)compute_max_threads, "Q@:");
		class_addMethod(c, S("threadExecutionWidth"), (IMP)compute_simd_width, "Q@:");
		class_addMethod(c, S("staticThreadgroupMemoryLength"), (IMP)compute_threadgroup_bytes, "Q@:");
		class_addMethod(c, S("imageblockMemoryLengthForDimensions:"), (IMP)compute_imageblock_length, "Q@:" SIZE);
		class_addMethod(c, S("supportIndirectCommandBuffers"), (IMP)object_no, "B@:");
		class_addMethod(c, S("gpuResourceID"), (IMP)object_resource_id, "{?=Q}@:");
		objc_registerClassPair(c);
		gComputePipelineClass = c;
		class_addMethod(device, S("newComputePipelineStateWithFunction:error:"), (IMP)device_new_compute, "@@:@^@");
		class_addMethod(device, S("newComputePipelineStateWithFunction:options:reflection:error:"),
		    (IMP)device_new_compute_options, "@@:@Q^@^@");
		class_addMethod(device, S("newComputePipelineStateWithDescriptor:error:"),
		    (IMP)device_new_compute_descriptor, "@@:@^@");
		class_addMethod(device, S("newComputePipelineStateWithDescriptor:options:reflection:error:"),
		    (IMP)device_new_compute_descriptor_options, "@@:@Q^@^@");
		class_addMethod(device, S("newComputePipelineStateWithFunction:completionHandler:"),
		    (IMP)device_new_compute_async, "v@:@@?");
		class_addMethod(device, S("newComputePipelineStateWithFunction:options:completionHandler:"),
		    (IMP)device_new_compute_options_async, "v@:@Q@?");
		class_addMethod(device, S("newComputePipelineStateWithDescriptor:completionHandler:"),
		    (IMP)device_new_compute_descriptor_async, "v@:@@?");
		class_addMethod(device, S("newComputePipelineStateWithDescriptor:options:completionHandler:"),
		    (IMP)device_new_compute_descriptor_options_async, "v@:@Q@?");
		class_addMethod(device, S("newRenderPipelineStateWithDescriptor:completionHandler:"),
		    (IMP)device_new_render_async, "v@:@@?");
		class_addMethod(device, S("newRenderPipelineStateWithDescriptor:options:completionHandler:"),
		    (IMP)device_new_render_options_async, "v@:@Q@?");
	}
	if ((c = object_class("B2LMetalEvent", event)) != Nil) {
		class_addMethod(c, S("dealloc"), (IMP)event_dealloc, "v@:");
		objc_registerClassPair(c);
		gEventClass = c;
		class_addMethod(device, S("newEvent"), (IMP)device_new_event, "@@:");
	}
	if ((c = object_class("B2LMetalSharedEvent", shared_event)) != Nil) {
		class_addMethod(c, S("dealloc"), (IMP)event_dealloc, "v@:");
		class_addMethod(c, S("signaledValue"), (IMP)event_value, "Q@:");
		class_addMethod(c, S("setSignaledValue:"), (IMP)event_set_value, "v@:Q");
		class_addMethod(c, S("notifyListener:atValue:block:"), (IMP)event_notify, "v@:@Q@?");
		class_addMethod(c, S("waitUntilSignaledValue:timeoutMS:"), (IMP)event_wait, "B@:QQ");
		class_addMethod(c, S("newSharedEventHandle"), (IMP)object_nil, "@@:");
		objc_registerClassPair(c);
		gSharedEventClass = c;
		class_addMethod(device, S("newSharedEvent"), (IMP)device_new_shared_event, "@@:");
		class_addMethod(device, S("newSharedEventWithOptions:"), (IMP)device_new_shared_event_options, "@@:Q");
		class_addMethod(device, S("newSharedEventWithHandle:"), (IMP)object_nil_id, "@@:@");
	}
	if ((c = object_class("B2LMetalFence", fence)) != Nil) {
		class_addMethod(c, S("dealloc"), (IMP)heap_dealloc, "v@:");
		objc_registerClassPair(c);
		gFenceClass = c;
		class_addMethod(device, S("newFence"), (IMP)fence_make, "@@:");
	}
	if ((c = object_class("B2LMetalHeap", heap)) != Nil) {
		class_addMethod(c, S("dealloc"), (IMP)heap_dealloc, "v@:");
		class_addMethod(c, S("size"), (IMP)heap_size, "Q@:");
		class_addMethod(c, S("usedSize"), (IMP)heap_used, "Q@:");
		class_addMethod(c, S("currentAllocatedSize"), (IMP)heap_size, "Q@:");
		class_addMethod(c, S("allocatedSize"), (IMP)heap_size, "Q@:");
		class_addMethod(c, S("type"), (IMP)heap_type, "q@:");
		class_addMethod(c, S("resourceOptions"), (IMP)heap_options, "Q@:");
		class_addMethod(c, S("storageMode"), (IMP)heap_storage_mode, "Q@:");
		class_addMethod(c, S("cpuCacheMode"), (IMP)heap_cache_mode, "Q@:");
		class_addMethod(c, S("hazardTrackingMode"), (IMP)heap_hazard_mode, "Q@:");
		class_addMethod(c, S("maxAvailableSizeWithAlignment:"), (IMP)heap_available, "Q@:Q");
		class_addMethod(c, S("setPurgeableState:"), (IMP)object_non_volatile, "Q@:Q");
		class_addMethod(c, S("newBufferWithLength:options:"), (IMP)heap_new_buffer, "@@:QQ");
		class_addMethod(c, S("newBufferWithLength:options:offset:"), (IMP)heap_new_buffer_offset, "@@:QQQ");
		class_addMethod(c, S("newTextureWithDescriptor:"), (IMP)heap_new_texture, "@@:@");
		class_addMethod(c, S("newTextureWithDescriptor:offset:"), (IMP)heap_new_texture_offset, "@@:@Q");
		objc_registerClassPair(c);
		gHeapClass = c;
		class_addMethod(device, S("newHeapWithDescriptor:"), (IMP)device_new_heap, "@@:@");
		class_addMethod(device, S("heapBufferSizeAndAlignWithLength:options:"), (IMP)device_heap_buffer_size,
		    "{?=QQ}@:QQ");
		class_addMethod(device, S("heapTextureSizeAndAlignWithDescriptor:"), (IMP)device_heap_texture_size,
		    "{?=QQ}@:@");
	}
	if ((c = object_class("B2LMetalResidencySet", residency)) != Nil) {
		class_addMethod(c, S("dealloc"), (IMP)heap_dealloc, "v@:");
		class_addMethod(c, S("addAllocation:"), (IMP)object_nothing_id, "v@:@");
		class_addMethod(c, S("removeAllocation:"), (IMP)object_nothing_id, "v@:@");
		class_addMethod(c, S("addAllocations:count:"), (IMP)object_ignore_pointer_count, "v@:r^@Q");
		class_addMethod(c, S("removeAllocations:count:"), (IMP)object_ignore_pointer_count, "v@:r^@Q");
		class_addMethod(c, S("removeAllAllocations"), (IMP)object_nothing, "v@:");
		class_addMethod(c, S("commit"), (IMP)object_nothing, "v@:");
		class_addMethod(c, S("requestResidency"), (IMP)object_nothing, "v@:");
		class_addMethod(c, S("endResidency"), (IMP)object_nothing, "v@:");
		class_addMethod(c, S("containsAllocation:"), (IMP)object_no_id, "B@:@");
		class_addMethod(c, S("allocationCount"), (IMP)object_zero, "Q@:");
		class_addMethod(c, S("allocatedSize"), (IMP)object_zero, "Q@:");
		class_addMethod(c, S("allAllocations"), (IMP)function_empty_array, "@@:");
		objc_registerClassPair(c);
		gResidencySetClass = c;
		class_addMethod(device, S("newResidencySetWithDescriptor:error:"), (IMP)device_new_residency_set,
		    "@@:@^@");
	}
	if ((c = object_class("B2LMetalBinaryArchive", archive)) != Nil) {
		class_addMethod(c, S("dealloc"), (IMP)heap_dealloc, "v@:");
		class_addMethod(c, S("addRenderPipelineFunctionsWithDescriptor:error:"), (IMP)archive_add, "B@:@^@");
		class_addMethod(c, S("addComputePipelineFunctionsWithDescriptor:error:"), (IMP)archive_add, "B@:@^@");
		class_addMethod(c, S("addTileRenderPipelineFunctionsWithDescriptor:error:"), (IMP)archive_add, "B@:@^@");
		class_addMethod(c, S("addFunctionWithDescriptor:library:error:"), (IMP)archive_add_function, "B@:@@^@");
		class_addMethod(c, S("serializeToURL:error:"), (IMP)archive_serialize, "B@:@^@");
		objc_registerClassPair(c);
		gBinaryArchiveClass = c;
		class_addMethod(device, S("newBinaryArchiveWithDescriptor:error:"), (IMP)device_new_binary_archive,
		    "@@:@^@");
	}
	if ((c = object_class("B2LMetalCommandBuffer", cmdbuf)) != Nil) {
		class_addMethod(c, S("dealloc"), (IMP)cmdbuf_dealloc, "v@:");
		class_addMethod(c, S("commit"), (IMP)cmdbuf_commit, "v@:");
		class_addMethod(c, S("commitAndWaitUntilSubmitted"), (IMP)cmdbuf_commit_submitted, "B@:");
		class_addMethod(c, S("commitWithDeadline:"), (IMP)cmdbuf_commit, "v@:Q");
		class_addMethod(c, S("commitAndWaitUntilSubmittedWithDeadline:"), (IMP)cmdbuf_commit_submitted, "B@:Q");
		class_addMethod(c, S("enqueue"), (IMP)cmdbuf_enqueue, "v@:");
		class_addMethod(c, S("waitUntilCompleted"), (IMP)cmdbuf_wait, "v@:");
		class_addMethod(c, S("waitUntilScheduled"), (IMP)cmdbuf_wait_scheduled, "v@:");
		class_addMethod(c, S("addCompletedHandler:"), (IMP)cmdbuf_add_completed, "v@:@?");
		class_addMethod(c, S("__waitUntilCompletedAsync:"), (IMP)cmdbuf_when_completed, "v@:@?");
		class_addMethod(c, S("__waitUntilScheduledAsync:"), (IMP)cmdbuf_when_scheduled, "v@:@?");
		class_addMethod(c, S("setResponsibleTaskIDs:count:"), (IMP)object_ignore_pointer_count, "v@:r^II");
		class_addMethod(c, S("presentDrawable:"), (IMP)cmdbuf_present, "v@:@");
		class_addMethod(c, S("presentDrawable:atTime:"), (IMP)cmdbuf_present_at, "v@:@d");
		class_addMethod(c, S("presentDrawable:afterMinimumDuration:"), (IMP)cmdbuf_present_after, "v@:@d");
		class_addMethod(c, S("userDictionary"), (IMP)cmdbuf_user_dictionary, "@@:");
		class_addMethod(c, S("addScheduledHandler:"), (IMP)cmdbuf_add_scheduled, "v@:@?");
		class_addMethod(c, S("status"), (IMP)cmdbuf_status, "Q@:");
		class_addMethod(c, S("error"), (IMP)cmdbuf_error, "@@:");
		class_addMethod(c, S("commandQueue"), (IMP)cmdbuf_queue, "@@:");
		class_addMethod(c, S("retainedReferences"), (IMP)object_yes, "B@:");
		class_addMethod(c, S("GPUStartTime"), (IMP)cmdbuf_gpu_start, "d@:");
		class_addMethod(c, S("GPUEndTime"), (IMP)cmdbuf_gpu_end, "d@:");
		class_addMethod(c, S("kernelStartTime"), (IMP)cmdbuf_gpu_start, "d@:");
		class_addMethod(c, S("kernelEndTime"), (IMP)cmdbuf_gpu_end, "d@:");
		class_addMethod(c, S("pushDebugGroup:"), (IMP)encoder_debug_group, "v@:@");
		class_addMethod(c, S("popDebugGroup"), (IMP)object_nothing, "v@:");
		class_addMethod(c, S("renderCommandEncoderWithDescriptor:"), (IMP)cmdbuf_render_encoder, "@@:@");
		class_addMethod(c, S("blitCommandEncoder"), (IMP)cmdbuf_blit_encoder, "@@:");
		class_addMethod(c, S("blitCommandEncoderWithDescriptor:"), (IMP)cmdbuf_blit_encoder_descriptor, "@@:@");
		class_addMethod(c, S("computeCommandEncoder"), (IMP)cmdbuf_compute_encoder, "@@:");
		class_addMethod(c, S("computeCommandEncoderWithDispatchType:"), (IMP)cmdbuf_compute_encoder_type, "@@:Q");
		class_addMethod(c, S("computeCommandEncoderWithDescriptor:"), (IMP)cmdbuf_blit_like_compute, "@@:@");
		class_addMethod(c, S("encodeSignalEvent:value:"), (IMP)cmdbuf_encode_signal, "v@:@Q");
		class_addMethod(c, S("encodeSignalEvent:value:agentMask:"), (IMP)cmdbuf_encode_signal_agents, "v@:@QQ");
		class_addMethod(c, S("encodeWaitForEvent:value:"), (IMP)cmdbuf_encode_wait, "v@:@Q");
		class_addMethod(c, S("useResidencySet:"), (IMP)object_nothing_id, "v@:@");
		class_addMethod(c, S("useResidencySets:count:"), (IMP)object_ignore_pointer_count, "v@:r^@Q");
		objc_registerClassPair(c);
		gCommandBufferClass = c;
	}
	class_addMethod(device, S("supportsMemorylessRenderTargets"), (IMP)object_no, "B@:");
	class_addMethod(device, S("hasUnifiedMemory"), (IMP)object_yes, "B@:");
	class_addMethod(device, S("isLowPower"), (IMP)object_no, "B@:");
	class_addMethod(device, S("isHeadless"), (IMP)object_no, "B@:");
	class_addMethod(device, S("isRemovable"), (IMP)object_no, "B@:");
	class_addMethod(device, S("maxTextureWidth2D"), (IMP)device_max_texture_2d, "Q@:");
	class_addMethod(device, S("maxTextureHeight2D"), (IMP)device_max_texture_2d, "Q@:");
	class_addMethod(device, S("minimumLinearTextureAlignmentForPixelFormat:"), (IMP)device_alignment_for_format,
	    "Q@:Q");
	class_addMethod(device, S("minimumTextureBufferAlignmentForPixelFormat:"), (IMP)device_alignment_for_format,
	    "Q@:Q");
	class_addMethod(device, S("minConstantBufferAlignmentBytes"), (IMP)device_constant_alignment, "Q@:");
	class_addMethod(device, S("maxFragmentSamplers"), (IMP)device_max_fragment_samplers, "Q@:");
	class_addMethod(device, S("gpuCoreCount"), (IMP)device_core_count, "Q@:");
	class_addMethod(device, S("recommendedMaxWorkingSetSize"), (IMP)device_working_set, "Q@:");
	/* Round 159 (Measure, boot 175): all the memory is the processor's too, and none is the GPU's alone. */
	class_addMethod(device, S("sharedMemorySize"), (IMP)device_shared_memory, "Q@:");
	class_addMethod(device, S("dedicatedMemorySize"), (IMP)object_zero, "Q@:");
	class_addMethod(device, S("supportsFamily:"), (IMP)device_supports_family, "B@:q");
	class_addMethod(device, S("supportsSampleCount:"), (IMP)device_supports_samples, "B@:Q");
	class_addMethod(device, S("supportsTextureSampleCount:"), (IMP)device_supports_samples, "B@:Q");
	class_addMethod(device, S("supportsVertexAmplificationCount:"), (IMP)device_one_amplification, "B@:Q");
	class_addMethod(device, S("currentAllocatedSize"), (IMP)device_allocated, "Q@:");
	class_addMethod(device, S("maxThreadsPerThreadgroup"), (IMP)device_max_threads, "{?=QQQ}@:");
	class_addMethod(device, S("maxThreadgroupMemoryLength"), (IMP)device_threadgroup_memory, "Q@:");
	class_addMethod(device, S("maxComputeThreadgroupMemory"), (IMP)device_threadgroup_memory, "Q@:");
	class_addMethod(device, S("maxTextureLayers"), (IMP)device_max_layers, "Q@:");
	class_addMethod(device, S("featureProfile"), (IMP)object_zero, "Q@:");
}

/* ---- loading ---- */

__attribute__((constructor)) static void
b2l_metal_load(void)
{
	int level = metal_level();
	if (!shown_to_this_process(level)) {
		trace("not shown the device (b2l_metal=%d: 1 the B2L_MTL_TEST process, 2 also backboardd, 3 everyone)", level);
		return;
	}
	gDeviceBase = objc_getClass("_MTLDevice");
	if (gDeviceBase == Nil) {
		say("this system has no _MTLDevice: no device class");
		return;
	}
	if (objc_getClass("B2LMetalDevice") != Nil) {
		return;
	}
	Class cls = objc_allocateClassPair(gDeviceBase, "B2LMetalDevice", 0);
	if (cls == Nil) {
		say("could not make the class B2LMetalDevice");
		return;
	}
	/* MTLAddDevice asserts that the device conforms to MTLDevice and to the
	 * private MTLDeviceSPI (boot 67: it does, and the device was added). */
	remember_protocol(cls, objc_getProtocol("MTLDevice"));
	Protocol *spi = objc_getProtocol("MTLDeviceSPI");
	if (spi == NULL) {
		say("this Metal has no protocol MTLDeviceSPI");
	}
	remember_protocol(cls, spi);
	class_addMethod(cls, S("initWithAcceleratorPort:"), (IMP)device_init, "@@:I");
	class_addMethod(cls, S("name"), (IMP)device_name, "@@:");
	class_addMethod(cls, S("registryID"), (IMP)device_registry_id, "Q@:");
	class_addMethod(cls, S("maxBufferLength"), (IMP)device_max_buffer_length, "Q@:");
	class_addMethod(cls, S("newCommandQueue"), (IMP)device_new_queue, "@@:");
	class_addMethod(cls, S("newCommandQueueWithMaxCommandBufferCount:"), (IMP)device_new_queue_max, "@@:Q");
	class_addMethod(cls, S("newCommandQueueWithDescriptor:"), (IMP)device_new_queue_descriptor, "@@:@");
	class_addMethod(cls, S("targetDeviceInfo"), (IMP)device_target_info, "^v@:");
	class_addMethod(cls, S("newPipelineLibraryWithFilePath:error:"), (IMP)device_new_pipeline_library, "@@:@^@");
	class_addMethod(cls, S("methodSignatureForSelector:"), (IMP)object_signature, "@@::");
	class_addMethod(cls, S("forwardInvocation:"), (IMP)object_forward, "v@:@");
	/* the object classes and the device's methods for them, before the
	 * device class is registered */
	register_object_classes(cls);
	objc_registerClassPair(cls);
	register_queue_class();
	trace("B2LMetalDevice registered on _MTLDevice (b2l_metal=%d), %u protocols", level, gProtocolCount);
}
