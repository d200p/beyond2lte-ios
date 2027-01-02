// SPDX-License-Identifier: BSD-2-Clause
/*
 * S10, round 148: the Camera app is told which cameras this phone has. Part of userspace/b2l-kbd.c, which is in every
 * app; it does something only in a program that has CameraUI from its start, and not in SpringBoard.
 *
 * CameraUI does not look for the cameras: -[CAMCaptureCapabilities initWithHostProcess:] asks AVGestalt some hundred
 * questions about the model, once a process, and keeps the answers in 448 instance variables. This phone tells MobileGestalt
 * no model (/product has no unique-model), so all were "no": no back camera, no front one, zoom 1 to 1. The viewfinder
 * worked, because nobody asks before starting the camera, but every change of mode was "with an unsupported device" (300 to
 * 600 times a boot, boots 150 to 156) and there was no zoom control at all.
 *
 * What is written here after Apple's own code is what the kernel offers (kern.b2l_camera_lenses, a bit a sensor) and
 * nothing else: which of the four cameras there are, the zoom at which the app goes from one to the next (the lenses are
 * 13, 26 and 52 mm: 0.5, 1 and 2), and how far it goes on with the last one. The lenses stay cameras of their own: there is
 * no "triple camera" that glides from one to another by itself, which would need the frames of two at a time. That is a case
 * CameraUI has ready, for an iPhone with a broken lens: it makes the same row of buttons and changes the camera itself
 * (+[CAMZoomControlUtilities shouldEmulateTripleCameraZoomForMode:...]). Its zoom control is shown where a camera of more
 * lenses is, and so -zoomControlSupported answers yes here too.
 *
 * Night mode is "yes" since round 177 (cam_night=0 on the boot line: "no"), and Live Photo where cameracaptured offers it (cam_live, and
 * userspace/camera27/camera_live.c, which says so in a notice's state). Its film is of 1440x1080, and not of the 1920x1440 of the newest
 * models: the viewfinder's own frames are 1572x1178, and would all be made larger for it. Flash, HDR, bursts, Portrait and the rest stay "no":
 * they need what is not made. Films of sixty frames a second are offered of the wide lens and the ultra-wide, where cameracaptured has them (cam_sixty):
 * the app asks for each camera, and the telephoto has none. Video (mode 1) is offered
 * since round 149: 1920x1080 at 30 a second (camera27.c), encoded by iOS's own software encoders (H264SW, and VCPHEVC,
 * which camera27.c registers). Whether a recording is kept nobody has seen yet. b2l_camera_app: 3 as here, 1 without Video,
 * 0 nothing of this.
 *
 * Films in HDR (round 179, cam_hdr_film): where cameracaptured offers them, of every camera. Apple's own answer for who has never touched "HDR Video"
 * in Settings is yes; here it is no, until the phone has shown that it can (cam_hdr_film=2: as Apple's). The switch is in Settings, Camera, Record
 * Video; that page brings CameraUI into Settings long after its start, so there the answers are written when it comes. Should cameracaptured take the
 * offer back (round 180), an app that is open hears of it and has none from then on.
 *
 * Should the app end within 15 s of its start three times in a row, it is given Apple's own answers for the rest of that boot.
 */
#ifndef B2L_CAMERA_APP_H
#define B2L_CAMERA_APP_H
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define CAMERA_WIDE  (1u << 1)          /* the kernel's sensors (userspace/camera27/hakios.camera.h) */
#define CAMERA_FRONT (1u << 2)
#define CAMERA_ULTRA (1u << 3)
#define CAMERA_TELE  (1u << 4)
#define CAMERA_STILLS (1u << 8)         /* not a sensor: photographs only, no recording */
#define CAMERA_NIGHT (1u << 9)          /* nor this: photographs of longer frames (userspace/camera27/camera_moon.c) */
#define CAMERA_LIVE (1u << 10)          /* nor this: Live Photos (userspace/camera27/camera_live.c) */
#define CAMERA_LIVE_NOTICE "org.hakios.camera.live"     /* its LIVE_NOTICE */
#define CAMERA_SIXTY (1u << 11)         /* nor this: films of sixty frames a second (userspace/camera27/camera_sixty.h) */
#define CAMERA_SIXTY_NOTICE "org.hakios.camera.sixty"   /* its SIXTY_NOTICE: which of the sensors */
#define CAMERA_HDR (1u << 12)           /* nor this: films in HDR (userspace/camera27/camera_films.h) */
#define CAMERA_FILMS_NOTICE "org.hakios.camera.films"   /* its FILMS_NOTICE: which of the sensors ... */
#define CAMERA_FILMS_UNASKED (1u << 16) /* ... and its FILMS_UNASKED */
#define CAMERA_SENSORS (CAMERA_WIDE | CAMERA_FRONT | CAMERA_ULTRA | CAMERA_TELE)
#define CAMERA_APP_TRIES 3u
#define CAMERA_APP_SECONDS 15
#define CAMERA_DIGITAL 5.0              /* how much of a lens's picture the app may cut: the middle fifth */

static const struct camera_app_field {
	const char *name;
	char type;                      /* the variable's own: B, d or q; anything else and it is left alone */
	unsigned needs;                 /* all of these cameras */
	double value;
} camera_app_fields[] = {
	{ "_backCameraSupported", 'B', CAMERA_WIDE, 1 },
	{ "_frontCameraSupported", 'B', CAMERA_FRONT, 1 },
	{ "_backSuperWideSupported", 'B', CAMERA_WIDE | CAMERA_ULTRA, 1 },
	{ "_backTelephotoSupported", 'B', CAMERA_WIDE | CAMERA_TELE, 1 },
	{ "_zoomPlatterSupported", 'B', CAMERA_WIDE | CAMERA_ULTRA, 1 },        /* the row of buttons, all in sight */
	/* what the buttons say, and the zoom of the shorter lens at which the longer one takes over */
	{ "_superWideDisplayZoomFactor", 'd', CAMERA_WIDE | CAMERA_ULTRA, 0.5 },
	{ "__backWideDualCameraSwitchOverZoomFactor", 'd', CAMERA_WIDE | CAMERA_ULTRA, 2 },
	{ "_wideDisplayZoomFactor", 'd', CAMERA_WIDE, 1 },
	{ "_telephotoDisplayZoomFactor", 'd', CAMERA_WIDE | CAMERA_TELE, 2 },
	{ "__backDualCameraSwitchOverZoomFactor", 'd', CAMERA_WIDE | CAMERA_TELE, 2 },
	/* the most: for one lens alone, then for the row, counted from its shortest lens */
	{ "__backPhotoModeMaximumZoomFactor", 'd', CAMERA_WIDE, CAMERA_DIGITAL },
	{ "__backVideoModeMaximumZoomFactor", 'd', CAMERA_WIDE, CAMERA_DIGITAL },
	{ "__backWideDualPhotoModeMaximumZoomFactor", 'd', CAMERA_WIDE | CAMERA_ULTRA, 2 * CAMERA_DIGITAL },
	{ "__backWideDualVideoModeMaximumZoomFactor", 'd', CAMERA_WIDE | CAMERA_ULTRA, 2 * CAMERA_DIGITAL },
	{ "__backDualPhotoModeMaximumZoomFactor", 'd', CAMERA_WIDE | CAMERA_TELE, 2 * CAMERA_DIGITAL },
	{ "__backDualVideoModeMaximumZoomFactor", 'd', CAMERA_WIDE | CAMERA_TELE, 2 * CAMERA_DIGITAL },
	{ "__backTripleCameraPhotoModeMaximumZoomFactor", 'd', CAMERA_WIDE | CAMERA_ULTRA | CAMERA_TELE, 4 * CAMERA_DIGITAL },
	{ "__backTripleCameraVideoModeMaximumZoomFactor", 'd', CAMERA_WIDE | CAMERA_ULTRA | CAMERA_TELE, 4 * CAMERA_DIGITAL },
	/* the shutter held down starts a recording, from Photo too */
	{ "_longPressVideoCaptureFromPhotoModeSupported", 'B', CAMERA_STILLS, 0 },
	/* round 177: the moon; its longer frames are the photograph's alone */
	{ "_backNightModeSupported", 'B', CAMERA_NIGHT | CAMERA_WIDE, 1 },
	{ "_frontNightModeSupported", 'B', CAMERA_NIGHT | CAMERA_FRONT, 1 },
	{ "__backSuperWideTeleNightModeSupported", 'B', CAMERA_NIGHT | CAMERA_WIDE | CAMERA_ULTRA, 1 },
	{ "_backLivePhotoSupported", 'B', CAMERA_LIVE | CAMERA_WIDE, 1 },
	{ "_frontLivePhotoSupported", 'B', CAMERA_LIVE | CAMERA_FRONT, 1 },
	/* frames a second; which of the cameras, is asked for each (camera_app_sixty()) */
	{ "_back1080pMaxFPS", 'q', CAMERA_SIXTY | CAMERA_WIDE, 60 },
	/* the app asks this once for all its cameras */
	{ "_HDR10BitVideoSupported", 'B', CAMERA_HDR | CAMERA_WIDE, 1 },
	/* millimetres, in the label under the buttons */
	{ "_backSuperWideFocalLengthDisplayValue", 'q', CAMERA_WIDE | CAMERA_ULTRA, 13 },
	{ "_backWideFocalLengthDisplayValue", 'q', CAMERA_WIDE, 26 },
	{ "_backTelephotoFocalLengthDisplayValue", 'q', CAMERA_WIDE | CAMERA_TELE, 52 },
};
#define CAMERA_APP_FIELDS (sizeof(camera_app_fields) / sizeof(camera_app_fields[0]))

/* One variable, `at` its place. Whether it was written. */
static int
camera_app_write(const struct camera_app_field *f, unsigned lenses, const char *type, void *at)
{
	if ((lenses & f->needs) != f->needs || type == NULL || type[0] != f->type || type[1] != 0) {
		return 0;
	}
	switch (f->type) {
	case 'B':
		*(volatile unsigned char *)at = f->value != 0;
		return 1;
	case 'd':
		*(volatile double *)at = f->value;
		return 1;
	case 'q':
		*(volatile int64_t *)at = (int64_t)f->value;
		return 1;
	default:
		return 0;
	}
}

/* Has this camera of the app's films of sixty? 0 the back one it likes, 1 the front, 2 the wide, 3 the telephoto, 5 the ultra-wide; the rest are of more lenses. */
static int
camera_app_sixty(unsigned sensors, long device)
{
	return device == 0 || device == 2 ? (sensors & CAMERA_WIDE) != 0 : device == 5 && (sensors & CAMERA_ULTRA) != 0;
}

/* Films in HDR: the app knows them of every camera or of none. `state': the notice's. */
static int
camera_app_hdr(unsigned lenses, uint64_t state)
{
	return (lenses & CAMERA_WIDE) != 0 && (lenses & CAMERA_SENSORS & ~(unsigned)state) == 0;
}

/* Is the next film to be one? Apple's own answer, but not for who has never chosen (`chosen') unless it is so wanted, and not without the offer. */
static int
camera_app_hdr_next(unsigned lenses, int chosen, uint64_t state, int apples)
{
	return camera_app_hdr(lenses, state) && (chosen || (state & CAMERA_FILMS_UNASKED) != 0) && apples;
}

/* The mark in the app's own folder: this boot, a space, how many starts have not lived long enough (a digit). */
static unsigned
camera_app_tries(const char *text, const char *boot)
{
	const size_t n = strlen(boot);

	return n != 0 && strncmp(text, boot, n) == 0 && text[n] == ' ' && text[n + 1] >= '0' && text[n + 1] <= '9' ?
	    (unsigned)(text[n + 1] - '0') : 0;
}

#ifndef B2L_CAMERA_APP_HOST
#include <objc/message.h>
typedef id (*camera_init_fn)(id self, SEL cmd, long host);
typedef signed char (*camera_mode_fn)(id self, SEL cmd, long mode, long device);
typedef signed char (*camera_flag_fn)(id self, SEL cmd);
typedef signed char (*camera_hdr_fn)(id self, SEL cmd, signed char hevc, id capabilities);
static camera_init_fn camera_init_original;
static camera_mode_fn camera_mode_original;
static camera_flag_fn camera_zoom_original;
static camera_hdr_fn camera_hdr_original;
static unsigned camera_app_lenses, camera_app_sixties;
static uint64_t camera_app_films;

/* the answers, in the app's own object; which were written, a bit each */
static unsigned
camera_fill(id made)
{
	unsigned written = 0;

	for (unsigned i = 0; i < CAMERA_APP_FIELDS; i++) {
		const Ivar v = class_getInstanceVariable(object_getClass(made), camera_app_fields[i].name);

		if (v != NULL && camera_app_write(&camera_app_fields[i], camera_app_lenses, ivar_getTypeEncoding(v),
		    (char *)made + ivar_getOffset(v))) {
			written |= 1u << i;
		}
	}
	return written;
}

static id
camera_init(id self, SEL cmd, long host)
{
	const id made = camera_init_original(self, cmd, host);

	if (made == NULL) {
		return made;
	}
	const unsigned written = camera_fill(made);
	char line[128];
	snprintf(line, sizeof(line), "B2L CAMERA APP: cameras 0x%x, answers written 0x%x of 0x%x\n", camera_app_lenses, written,
	    (1u << CAMERA_APP_FIELDS) - 1);
	console_line(line);
	return made;
}

static signed char
camera_zoom(id self, SEL cmd)
{
	return (camera_app_lenses & (CAMERA_ULTRA | CAMERA_TELE)) != 0 ? 1 : camera_zoom_original(self, cmd);
}

static signed char
camera_mode(id self, SEL cmd, long mode, long device)
{
	return mode == 1 ? 0 : camera_mode_original(self, cmd, mode, device);
}

static signed char
camera_sixty(id self, SEL cmd, long device)
{
	(void)self, (void)cmd;
	return (signed char)camera_app_sixty(camera_app_sixties, device);
}

/* +[CAMUserPreferences shouldEnableHDR10BitVideoForHEVCEnabled:capabilities:] */
static signed char
camera_hdr(id self, SEL cmd, signed char hevc, id capabilities)
{
	const CFTypeRef choice = CFPreferencesCopyAppValue(CFSTR("CAMUserPreferenceHDR10BitVideoEnabled"), CFSTR("com.apple.camera"));
	const int chosen = choice != NULL;

	if (choice != NULL) {
		CFRelease(choice);
	}
	return (signed char)camera_app_hdr_next(camera_app_lenses, chosen, camera_app_films, camera_hdr_original(self, cmd, hevc, capabilities));
}

struct camera_size {
	int32_t width, height;
};

/* +[AVCapturePhotoOutput maxLivePhotoMovieDimensions] */
static struct camera_size
camera_live_size(id self, SEL cmd)
{
	(void)self, (void)cmd;
	return (struct camera_size){ 1440, 1080 };
}

/* What cameracaptured says it offers, in a notice's state; 0: nothing */
static uint64_t
camera_offered(const char *notice)
{
	uint64_t state = 0;
	int token = 0;

	if (notify_register_check(notice, &token) != NOTIFY_STATUS_OK) {
		return 0;
	}
	const uint32_t got = notify_get_state(token, &state);
	(void)notify_cancel(token);
	return got == NOTIFY_STATUS_OK ? state : 0;
}

/* The offer is another one: in the object that is there, and for the next question */
static void
camera_films_changed(void)
{
	const Class c = objc_lookUpClass("CAMCaptureCapabilities");
	const Ivar v = c != Nil ? class_getInstanceVariable(c, "_HDR10BitVideoSupported") : NULL;
	const char *type = v != NULL ? ivar_getTypeEncoding(v) : NULL;
	const uint64_t state = camera_offered(CAMERA_FILMS_NOTICE);

	if (type == NULL || strcmp(type, "B") != 0 || class_getClassMethod(c, sel_registerName("capabilities")) == NULL) {
		return;
	}
	const id made = ((id (*)(id, SEL))objc_msgSend)((id)c, sel_registerName("capabilities"));

	camera_app_films = state;
	camera_app_lenses = (camera_app_lenses & ~CAMERA_HDR) | (camera_app_hdr(camera_app_lenses, state) ? CAMERA_HDR : 0);
	if (made != NULL) {
		*(volatile unsigned char *)((char *)made + ivar_getOffset(v)) = camera_app_hdr(camera_app_lenses, state) != 0;
	}
	console_line(camera_app_hdr(camera_app_lenses, state) ? "B2L CAMERA APP: films in HDR are offered\n" :
	    "B2L CAMERA APP: films in HDR are not offered any more\n");
}

static char camera_mark_path[1088];

static void
camera_mark_away(void *context)
{
	(void)context;
	unlink(camera_mark_path);
}

/* Has it ended early too many times? Counts this start. */
static int
camera_app_falls(void)
{
	char boot[64] = "", text[80] = "";
	size_t n = sizeof(boot) - 1;
	const size_t m = confstr(_CS_DARWIN_USER_TEMP_DIR, camera_mark_path, sizeof(camera_mark_path) - 16);

	if (sysctlbyname("kern.bootsessionuuid", boot, &n, NULL, 0) != 0 || boot[0] == 0 || m == 0 || m > sizeof(camera_mark_path) - 16) {
		return 0;               /* nowhere to count: it is not counted */
	}
	strlcat(camera_mark_path, "/b2l-camera", sizeof(camera_mark_path));
	int fd = open(camera_mark_path, O_RDONLY | O_CLOEXEC);
	if (fd >= 0) {
		(void)!read(fd, text, sizeof(text) - 1);
		close(fd);
	}
	const unsigned tries = camera_app_tries(text, boot);
	if (tries >= CAMERA_APP_TRIES) {
		return 1;
	}
	fd = open(camera_mark_path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
	if (fd >= 0) {
		const int l = snprintf(text, sizeof(text), "%s %u\n", boot, tries + 1);
		(void)!write(fd, text, (size_t)l);
		close(fd);
		dispatch_after_f(dispatch_time(DISPATCH_TIME_NOW, CAMERA_APP_SECONDS * (int64_t)NSEC_PER_SEC),
		    dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), NULL, camera_mark_away);
	}
	return 0;
}

static void
camera_app_answers(const char *args, int counts)
{
	const Class c = objc_lookUpClass("CAMCaptureCapabilities");
	const long wanted = boot_number(args, "b2l_camera_app", 3);
	int lenses = 0;
	size_t size = sizeof(lenses);

	if (c == Nil || (wanted & 1) == 0 || strcmp(getprogname(), "SpringBoard") == 0) {
		return;
	}
#ifdef B2L_CAMERA_APP_LENSES            /* tests/test_kbd_library.py, on a Mac */
	lenses = B2L_CAMERA_APP_LENSES;
	(void)size;
#else
	if (sysctlbyname("kern.b2l_camera_lenses", &lenses, &size, NULL, 0) != 0 || size != sizeof(lenses)) {
		return;
	}
#endif
	const Method init = class_getInstanceMethod(c, sel_registerName("initWithHostProcess:"));
	const Method mode = class_getInstanceMethod(c, sel_registerName("isSupportedMode:withDevice:"));
	const Method zoom = class_getInstanceMethod(c, sel_registerName("zoomControlSupported"));
	/* self and the selector count */
	if (lenses <= 0 || init == NULL || mode == NULL || zoom == NULL || method_getNumberOfArguments(init) != 3 ||
	    method_getNumberOfArguments(mode) != 4 || method_getNumberOfArguments(zoom) != 2) {
		return;
	}
	if (counts && camera_app_falls()) {
		console_line("B2L CAMERA APP: ended early three times in this boot: Apple's own answers\n");
		return;
	}
	camera_app_lenses = (unsigned)lenses | ((wanted & 2) == 0 ? CAMERA_STILLS : 0) |
	    (boot_number(args, "cam_night", 1) > 0 && boot_number(args, "cam_whole", 1) != 0 ? CAMERA_NIGHT : 0) |
	    (boot_number(args, "cam_live", 1) > 0 && camera_offered(CAMERA_LIVE_NOTICE) == 1 ? CAMERA_LIVE : 0);
	const Method sixty = class_getInstanceMethod(c, sel_registerName("is1080p60VideoSupportedForDevice:"));
	if (sixty != NULL && method_getNumberOfArguments(sixty) == 3 && boot_number(args, "cam_sixty", 1) > 0) {
		camera_app_sixties = (unsigned)camera_offered(CAMERA_SIXTY_NOTICE) & (unsigned)lenses;
		if ((camera_app_sixties & CAMERA_WIDE) != 0) {
			camera_app_lenses |= CAMERA_SIXTY;
			method_setImplementation(sixty, (IMP)camera_sixty);
		}
	}
	/* (without a way to say "not unless chosen", films would be in HDR unasked: then they are not offered) */
	const Class prefs = objc_lookUpClass("CAMUserPreferences");
	const Method hdr = prefs != Nil ? class_getClassMethod(prefs, sel_registerName("shouldEnableHDR10BitVideoForHEVCEnabled:capabilities:")) : NULL;
	if (hdr != NULL && method_getNumberOfArguments(hdr) == 4 && boot_number(args, "cam_hdr_film", 1) > 0) {
		camera_app_films = camera_offered(CAMERA_FILMS_NOTICE);
		if (camera_app_hdr((unsigned)lenses, camera_app_films)) {
			camera_app_lenses |= CAMERA_HDR;
			camera_hdr_original = (camera_hdr_fn)method_getImplementation(hdr);
			method_setImplementation(hdr, (IMP)camera_hdr);
			static int films;
			(void)notify_register_dispatch(CAMERA_FILMS_NOTICE, &films, dispatch_get_main_queue(), ^(int token) {
				(void)token;
				camera_films_changed();
			});
		}
	}
	/* the originals first: another thread may call a method from the moment it is changed */
	camera_init_original = (camera_init_fn)method_getImplementation(init);
	camera_mode_original = (camera_mode_fn)method_getImplementation(mode);
	camera_zoom_original = (camera_flag_fn)method_getImplementation(zoom);
	if ((wanted & 2) == 0) {
		method_setImplementation(mode, (IMP)camera_mode);
	}
	if ((camera_app_lenses & CAMERA_LIVE) != 0) {
		const Class photos = objc_lookUpClass("AVCapturePhotoOutput");
		const Method size = photos != Nil ? class_getClassMethod(photos, sel_registerName("maxLivePhotoMovieDimensions")) : NULL;
		const char *type = size != NULL ? method_getTypeEncoding(size) : NULL;

		if (type != NULL && strncmp(type, "{?=ii}", 6) == 0) {
			method_setImplementation(size, (IMP)camera_live_size);
		}
	}
	method_setImplementation(zoom, (IMP)camera_zoom);
	method_setImplementation(init, (IMP)camera_init);
}

/* Settings: CameraUI comes with the camera's page. Looked for after every new image, on the main queue and never in dyld's own call (its locks are
 * held there); what the page has made by then is written too. The page is quicker than that (round 182: Record Video was there only the second time
 * it was opened): so it is looked for as well when a page's list is made (PSListController's init), which is after its bundle has come and before
 * it has asked anything. Both on the main thread; the first of the two does it, once. */
typedef id (*camera_page_fn)(id self, SEL cmd);
static camera_page_fn camera_page_original;
static char *camera_late_args;
static int camera_late;                 /* 1: a look is on its way; 2: it has come */

static void
camera_look(void *context)
{
	const Class c = objc_lookUpClass("CAMCaptureCapabilities");

	(void)context;
	if (__atomic_load_n(&camera_late, __ATOMIC_ACQUIRE) == 2) {
		return;                         /* done: a second time would take our own answers for the originals */
	}
	if (c == Nil) {
		__atomic_store_n(&camera_late, 0, __ATOMIC_RELEASE);
		return;
	}
	__atomic_store_n(&camera_late, 2, __ATOMIC_RELEASE);
	camera_app_answers(camera_late_args, 0);
	if (camera_init_original != NULL && class_getClassMethod(c, sel_registerName("capabilities")) != NULL) {
		const id made = ((id (*)(id, SEL))objc_msgSend)((id)c, sel_registerName("capabilities"));

		if (made != NULL) {
			(void)camera_fill(made);
		}
	}
}

static void
camera_image(const struct mach_header *header, intptr_t slide)
{
	int none = 0;

	(void)header, (void)slide;
	if (__atomic_compare_exchange_n(&camera_late, &none, 1, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
		dispatch_async_f(dispatch_get_main_queue(), NULL, camera_look);
	}
}

static id
camera_page(id self, SEL cmd)
{
	if (__atomic_load_n(&camera_late, __ATOMIC_ACQUIRE) != 2 && objc_lookUpClass("CAMCaptureCapabilities") != Nil) {
		camera_look(NULL);
	}
	return camera_page_original(self, cmd);
}

static void
camera_app_install(const char *args)
{
	if (strcmp(getprogname(), "Preferences") == 0 && objc_lookUpClass("CAMCaptureCapabilities") == Nil) {
		if ((boot_number(args, "b2l_camera_app", 3) & 1) != 0 && (camera_late_args = strdup(args)) != NULL) {
			const Class page = objc_lookUpClass("PSListController");
			const Method made = page != Nil ? class_getInstanceMethod(page, sel_registerName("init")) : NULL;

			if (made != NULL && method_getNumberOfArguments(made) == 2) {
				camera_page_original = (camera_page_fn)method_getImplementation(made);
				method_setImplementation(made, (IMP)camera_page);
			}
			_dyld_register_func_for_add_image(camera_image);
		}
		return;
	}
	camera_app_answers(args, 1);
}
#endif
#endif
