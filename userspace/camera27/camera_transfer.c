/*
 * SPDX-License-Identifier: MIT-0
 *
 * S10 port, round 145: the camera's picture carried to the viewfinder also where VideoToolbox cannot carry it.
 *
 * Each picture is transferred twice on its way to the screen (the preview stitcher's, then BWPixelTransferNode's), both times
 * through -[BWPixelBufferTransferRenderer doPixelRotationTransferWithSession:sourceBuffer:sourceRect:destinationBuffer:
 * destinationRect:blackFillUnalignedEdges:], which hands it to VideoToolbox's rotation session: turned, mirrored and
 * scaled in one. An iPhone does that with its scaler. Without one VideoToolbox tries its own Metal programs, then the
 * processor, and the last only when the size stays the same. Nobody looks at the error, so a transfer that is not made is a
 * black viewfinder and nothing in the log.
 *
 * Here: the processor makes it, m2m_core.h, Scion's and ios-b1lte's, two threads at it (m2m_quick.h: 1.2 ms on the PC, 9 before round 151). A picture the core cannot read (a
 * compressed one) stays iOS's. Until round 147 iOS's own way went first, looked at (camera_transfer_check.h) and left where
 * it was not the picture that was asked for: on this phone it was not, for both cameras (boots 153 and 154: not turned), and
 * the first one of a boot took two seconds, its programs being made, with the viewfinder black. cam_transfer=1 on the boot
 * line has that again, cam_transfer=0 leaves everything to iOS.
 *
 * Round 148, the search for codes: a few times a second BWMetadataDetectorGatingNode cuts the picture (1180 x 1574) out of the
 * viewfinder's and hands it to those who look for QR codes, App Clips and text. A plain transfer, no scaling. VideoToolbox
 * did it with its Metal program for everything: 35 to 41 ms of the GPU in one piece (boot 156), and the viewfinder, the zoom
 * wheel and every swipe stood still for three refreshes each time. The session is told not to use the GPU, the way
 * VideoToolbox itself tells it for its software decoders; the processor copies the lines.
 *
 * And no code was ever found in them: 244 pictures looked at in boot 156, 244 errors ("None allowed compute device types").
 * The Camera asks Quagga, iOS's reader of codes, for its algorithm 3, which looks for the codes with a neural network and by
 * default on the neural engine or the GPU only. Algorithm 2 (iOS's of some years ago, still whole in the library) finds and
 * reads them without any network, on the processor. In this process whoever asks for 3 gets 2: cam_codes=0 leaves it alone.
 */
#include <CoreFoundation/CoreFoundation.h>
#include <CoreGraphics/CGGeometry.h>
#include <CoreVideo/CoreVideo.h>
#include <dispatch/dispatch.h>
#include <dlfcn.h>
#include <libkern/OSCacheControl.h>
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <objc/runtime.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "camera_entry.h"
#include "camera_pool.h"
#include "camera_trace.h"
#include "camera_transfer_check.h"
#include "scion_bootline.h"

void hakios_camera_say(const char *format, ...) __attribute__((format(printf, 1, 2)));    /* camera_say.c */
#define say hakios_camera_say

#define PARTS   2               /* round 151: m2m_quick.h makes the viewfinder's in a few milliseconds */

typedef int (*rotate_fn)(id, SEL, void *, CVPixelBufferRef, CGRect, CVPixelBufferRef, CGRect, BOOL);
static rotate_fn o_transfer;

/* one of the two transfers a picture gets: they differ in their sizes, and one may be right where the other is not */
struct way {
	size_t sw, sh, dw, dh;
	unsigned long long n, us, slowest, failed;
	struct ct_choice choice;
};
#define WAYS    4
static struct way ways[WAYS];
static pthread_mutex_t ways_lock = PTHREAD_MUTEX_INITIALIZER;
static int asked = 2;

static struct way *
way_of(CVPixelBufferRef src, CVPixelBufferRef dst)
{
	size_t sw = CVPixelBufferGetWidth(src), sh = CVPixelBufferGetHeight(src), dw = CVPixelBufferGetWidth(dst),
	    dh = CVPixelBufferGetHeight(dst);
	static unsigned made;
	struct way *w = NULL;

	pthread_mutex_lock(&ways_lock);
	for (int i = 0; i < WAYS && w == NULL; i++) {
		w = ways[i].n != 0 && ways[i].sw == sw && ways[i].sh == sh && ways[i].dw == dw && ways[i].dh == dh ? &ways[i] : NULL;
	}
	if (w == NULL) {
		w = &ways[made++ % WAYS];
		*w = (struct way){ .sw = sw, .sh = sh, .dw = dw, .dh = dh };
	}
	w->n++;
	pthread_mutex_unlock(&ways_lock);
	return w;
}

/* what the session was told: how to turn and mirror (VideoToolbox's own names for its properties) */
static uint32_t
transform_of(void *session)
{
	static int (*copy)(void *, CFStringRef, CFAllocatorRef, void *);
	static atomic_bool looked;
	CFTypeRef turn = NULL, h = NULL, v = NULL;
	int degrees = 0;
	uint32_t t;

	if (!atomic_load(&looked)) {
		copy = (int (*)(void *, CFStringRef, CFAllocatorRef, void *))dlsym(RTLD_DEFAULT, "VTSessionCopyProperty");
		atomic_store(&looked, true);
	}
	if (copy == NULL) {
		return 0;
	}
	(void)copy(session, CFSTR("Rotation"), kCFAllocatorDefault, &turn);
	(void)copy(session, CFSTR("FlipHorizontalOrientation"), kCFAllocatorDefault, &h);
	(void)copy(session, CFSTR("FlipVerticalOrientation"), kCFAllocatorDefault, &v);
	if (turn != NULL) {
		degrees = CFEqual(turn, CFSTR("RotationCW90")) ? 90 : CFEqual(turn, CFSTR("Rotation180")) ? 180 :
		    CFEqual(turn, CFSTR("RotationCCW90")) ? 270 : 0;
	}
	t = ct_transform(degrees, h != NULL && CFEqual(h, kCFBooleanTrue), v != NULL && CFEqual(v, kCFBooleanTrue));
	if (turn != NULL) { CFRelease(turn); }
	if (h != NULL) { CFRelease(h); }
	if (v != NULL) { CFRelease(v); }
	return t;
}

/* the picture's two planes; it must be locked */
static bool
image_of(CVPixelBufferRef pb, struct m2m_image *im)
{
	memset(im, 0, sizeof(*im));
	if (CVPixelBufferGetPlaneCount(pb) != 2) {
		return false;
	}
	im->format = CVPixelBufferGetPixelFormatType(pb);
	im->width = (uint32_t)CVPixelBufferGetWidth(pb);
	im->height = (uint32_t)CVPixelBufferGetHeight(pb);
	for (size_t p = 0; p < 2; p++) {
		struct m2m_plane *pl = &im->plane[p];

		pl->base = CVPixelBufferGetBaseAddressOfPlane(pb, p);
		pl->bytes_per_row = (uint32_t)CVPixelBufferGetBytesPerRowOfPlane(pb, p);
		pl->width = (uint32_t)CVPixelBufferGetWidthOfPlane(pb, p);
		pl->height = (uint32_t)CVPixelBufferGetHeightOfPlane(pb, p);
		pl->size = (uint64_t)pl->bytes_per_row * pl->height;
		if (pl->base == NULL) {
			return false;
		}
	}
	return true;
}

static bool
both_locked(CVPixelBufferRef src, CVPixelBufferRef dst, CVPixelBufferLockFlags dst_flags)
{
	if (CVPixelBufferLockBaseAddress(src, kCVPixelBufferLock_ReadOnly) != 0) {
		return false;
	}
	if (CVPixelBufferLockBaseAddress(dst, dst_flags) != 0) {
		CVPixelBufferUnlockBaseAddress(src, kCVPixelBufferLock_ReadOnly);
		return false;
	}
	return true;
}

static void
both_unlocked(CVPixelBufferRef src, CVPixelBufferRef dst, CVPixelBufferLockFlags dst_flags)
{
	CVPixelBufferUnlockBaseAddress(dst, dst_flags);
	CVPixelBufferUnlockBaseAddress(src, kCVPixelBufferLock_ReadOnly);
}

static void
transfer_part(void *job, size_t part)
{
	struct m2m_job j = *(const struct m2m_job *)job;

	j.part = (uint32_t)part;
	m2m_run(&j);
}

/* the processor's transfer: 0, or the core's reason not to make it (nothing is written then) */
static int
own_transfer(void *session, CVPixelBufferRef src, CGRect sr, CVPixelBufferRef dst, CGRect dr, bool black)
{
	struct m2m_job job = { .options = black ? M2M_OPT_ZERO_FILL : 0 };
	uint32_t to[4];
	int r = M2M_EPLANE;

	if (!both_locked(src, dst, 0)) {
		return r;
	}
	if (image_of(src, &job.src) && image_of(dst, &job.dst)) {
		if (!ct_rect(dr.origin.x, dr.origin.y, dr.size.width, dr.size.height, job.dst.width, job.dst.height, to) ||
		    !ct_source(sr.origin.x, sr.origin.y, sr.size.width, sr.size.height, &job)) {
			r = M2M_ERECT;
		} else {
			job.dx = to[0];
			job.dy = to[1];
			job.dw = to[2];
			job.dh = to[3];
			job.transform = transform_of(session);
			r = m2m_check(&job);
		}
	}
	if (r == M2M_OK) {
		job.parts = PARTS;
		hakios_camera_at_once(PARTS, &job, transfer_part);
	}
	both_unlocked(src, dst, 0);
	if (r == M2M_OK) {
		CVBufferPropagateAttachments(src, dst);         /* the colours' names, which VideoToolbox passes on too */
	}
	return r;
}

/* what iOS's own transfer left, looked at; false when it cannot be (another format) */
static bool
looked_at(void *session, CVPixelBufferRef src, CGRect sr, CVPixelBufferRef dst, CGRect dr, enum ct_verdict *verdict,
    char *text, size_t cap)
{
	static struct ct_cells a, b;
	static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
	static const char *const words[] = { "too flat a scene to tell", "the picture that was asked for",
		"the picture, lying another way than worked out here", "NOT the picture" };
	struct m2m_image from, to;
	uint32_t s[4], d[4], found = 0, transform = transform_of(session);
	int distance[2] = { 0, 0 };
	bool ok = false;

	if (!both_locked(src, dst, kCVPixelBufferLock_ReadOnly)) {
		return false;
	}
	pthread_mutex_lock(&lock);
	if (image_of(src, &from) && image_of(dst, &to) &&
	    ct_rect(sr.origin.x, sr.origin.y, sr.size.width, sr.size.height, from.width, from.height, s) &&
	    ct_rect(dr.origin.x, dr.origin.y, dr.size.width, dr.size.height, to.width, to.height, d) &&
	    ct_cells(&from, s, &a) && ct_cells(&to, d, &b)) {
		*verdict = ct_compare(&a, &b, transform, &found, distance);
		snprintf(text, cap, "%s (turn %u, found %u; off by %d, colours %d)", words[*verdict], transform, found, distance[0],
		    distance[1]);
		ok = true;
	}
	pthread_mutex_unlock(&lock);
	both_unlocked(src, dst, kCVPixelBufferLock_ReadOnly);
	return ok;
}

static unsigned long long
now_us(void)
{
	static mach_timebase_info_data_t tb;    /* the phone's own rate, 26 MHz: never a fixed one */

	if (tb.denom == 0) {
		(void)mach_timebase_info(&tb);
	}
	return tb.denom == 0 ? 0 : mach_absolute_time() * tb.numer / tb.denom / 1000;
}

static int
w_transfer(id self, SEL _cmd, void *session, CVPixelBufferRef src, CGRect sr, CVPixelBufferRef dst, CGRect dr, BOOL black)
{
	unsigned long long began, took, n;
	enum ct_verdict verdict = CT_FLAT;
	bool own, looked = false, was_settled;
	char text[120] = "not looked at";
	int status = 0, why = 0;
	struct way *w;

	if (session == NULL || src == NULL || dst == NULL || CFGetTypeID(src) != CVPixelBufferGetTypeID() ||
	    CFGetTypeID(dst) != CVPixelBufferGetTypeID()) {
		return o_transfer(self, _cmd, session, src, sr, dst, dr, black);
	}
	w = way_of(src, dst);
	n = w->n;
	was_settled = w->choice.settled;
	own = asked == 2 || w->choice.own;
	began = now_us();
	if (!own) {
		status = o_transfer(self, _cmd, session, src, sr, dst, dr, black);
		looked = status == 0 && ct_look_due(&w->choice, n) && looked_at(session, src, sr, dst, dr, &verdict, text, sizeof(text));
		ct_chosen(&w->choice, status, looked, verdict);
	}
	if (own || status != 0 || (looked && verdict == CT_WRONG)) {
		int theirs = status;

		why = own_transfer(session, src, sr, dst, dr, black);
		if (why == M2M_OK) {
			status = 0;
		} else if (own) {
			status = o_transfer(self, _cmd, session, src, sr, dst, dr, black);
		}
		w->failed += why != M2M_OK;
		if (theirs != 0 && !looked) {
			snprintf(text, sizeof(text), "iOS's own way failed (%d)", theirs);
		}
	}
	took = now_us() - began;
	w->us += took;
	w->slowest = took > w->slowest ? took : w->slowest;
	if (n == 1 || n == 30 || n == 300 || n % 3000 == 0 || w->choice.settled != was_settled) {
		uint32_t f = CVPixelBufferGetPixelFormatType(src), g = CVPixelBufferGetPixelFormatType(dst);

		say("B2L transfer %llu: %zux%zu '%c%c%c%c' %g,%g %gx%g -> %zux%zu '%c%c%c%c' %g,%g %gx%g: %s; by %s%s, status %d, own %d "
		    "(%llu not made); %llu us each, slowest %llu", n, w->sw, w->sh, f >> 24, f >> 16 & 255, f >> 8 & 255, f & 255,
		    sr.origin.x, sr.origin.y, sr.size.width, sr.size.height, w->dw, w->dh, g >> 24, g >> 16 & 255, g >> 8 & 255, g & 255,
		    dr.origin.x, dr.origin.y, dr.size.width, dr.size.height, text, own || w->choice.own ? "the processor" : "iOS",
		    w->choice.settled ? ", settled" : "", status, why, w->failed, w->us / n, w->slowest);
	}
	return status;
}

typedef void (*render_fn)(id, SEL, void *, id);
static render_fn o_codes;
static ptrdiff_t codes_session;                 /* where the node keeps its VTPixelTransferSession */

static void
w_codes(id self, SEL _cmd, void *sample, id input)
{
	static char told;
	void *session = *(void **)((char *)self + codes_session);

	/* once a node: it makes its session once, before its first picture or with it, and keeps it */
	if (session != NULL && objc_getAssociatedObject(self, &told) == nil) {
		int (*set)(void *, CFStringRef, CFTypeRef) = (int (*)(void *, CFStringRef, CFTypeRef))dlsym(RTLD_DEFAULT,
		    "VTSessionSetProperty");
		int r = set != NULL ? set(session, CFSTR("EnableGPUAcceleratedTransfer"), kCFBooleanFalse) : -1;

		objc_setAssociatedObject(self, &told, (id)kCFBooleanTrue, OBJC_ASSOCIATION_ASSIGN);
		say("B2L transfer: the pictures for the search of codes are cut out without the GPU (%d)", r);
	}
	o_codes(self, _cmd, sample, input);
}

/* MRCDecoderCreateWithOptions: pacibsp; sub sp, sp, #0x60; stp x24, x23, [sp, #0x20]; stp x22, x21, [sp, #0x30] */
static const uint32_t reader_words[4] = { 0xd503237f, 0xd10183ff, 0xa9025ff8, 0xa90357f6 };
uint64_t b2l_reader_resume;

__attribute__((naked)) static void *
make_reader(CFDictionaryRef options __attribute__((unused)))
{
	__asm__(" pacibsp\n sub sp, sp, #0x60\n stp x24, x23, [sp, #0x20]\n stp x22, x21, [sp, #0x30]\n"
	    " adrp x16, _b2l_reader_resume@PAGE\n ldr x16, [x16, _b2l_reader_resume@PAGEOFF]\n br x16\n");
}

#define ALGORITHM       CFSTR("MRCDecoderOptionAlgorithmVersion")

static void *
w_make_reader(CFDictionaryRef options)
{
	static const int64_t two = 0x20000;     /* major << 16 | minor */
	static atomic_uint times;
	CFMutableDictionaryRef mine = options != NULL ? CFDictionaryCreateMutableCopy(kCFAllocatorDefault, 0, options) :
	    CFDictionaryCreateMutable(kCFAllocatorDefault, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
	CFNumberRef number = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt64Type, &two), was;
	int64_t asked_for = 0;
	void *reader;

	if (mine == NULL || number == NULL) {
		reader = make_reader(options);
	} else {
		was = CFDictionaryGetValue(mine, ALGORITHM);
		if (was != NULL && CFGetTypeID(was) == CFNumberGetTypeID()) {
			(void)CFNumberGetValue(was, kCFNumberSInt64Type, &asked_for);
		}
		if (was == NULL || asked_for >= 0x30000) {
			CFDictionarySetValue(mine, ALGORITHM, number);
		}
		reader = make_reader(mine);
	}
	if (atomic_fetch_add(&times, 1) < 6) {
		say("B2L codes: a reader of codes, algorithm %d.%d asked for, %s (%s)", (int)(asked_for >> 16), (int)(asked_for & 0xffff),
		    asked_for >= 0x30000 || asked_for == 0 ? "2.0 given: no neural network" : "given", reader != NULL ? "made" : "NOT made");
	}
	if (number != NULL) {
		CFRelease(number);
	}
	if (mine != NULL) {
		CFRelease(mine);
	}
	return reader;
}

static void
reader_attach(void)
{
	struct { uint32_t ldr, br; uint64_t to; } jump = { 0x58000050, 0xd61f0200, (uint64_t)w_make_reader };
	void *quagga = dlopen("/System/Library/PrivateFrameworks/Quagga.framework/Quagga", RTLD_LAZY);
	const vm_address_t at = quagga == NULL ? 0 :
	    (vm_address_t)dlsym(quagga, "MRCDecoderCreateWithOptions") & 0x0000007fffffffffULL;
	const vm_address_t page = at & ~(vm_address_t)(vm_page_size - 1);
	kern_return_t kr;

	if (scion_boot_arg_number("cam_codes", 1) == 0) {
		say("B2L codes: left to iOS (cam_codes=0)");
	} else if (at == 0 || at + sizeof(jump) > page + vm_page_size || !camera_entry_is((const uint32_t *)at, reader_words)) {
		say("B2L codes: Quagga is not 24B156's: left alone");
	} else if ((kr = vm_protect(mach_task_self(), page, vm_page_size, FALSE,
	    VM_PROT_READ | VM_PROT_WRITE | VM_PROT_COPY)) != KERN_SUCCESS) {
		say("B2L codes: Quagga cannot be written (%d)", kr);
	} else {
		b2l_reader_resume = at + sizeof(jump);
		memcpy((void *)at, &jump, sizeof(jump));
		(void)vm_protect(mach_task_self(), page, vm_page_size, FALSE, VM_PROT_READ | VM_PROT_EXECUTE);
		sys_icache_invalidate((void *)at, sizeof(jump));
		say("B2L codes: Quagga's readers are made here first (no neural network)");
	}
}

static void
codes_attach(void)
{
	Class c = objc_getClass("BWMetadataDetectorGatingNode");
	Ivar v = c != Nil ? class_getInstanceVariable(c, "_transferSession") : NULL;
	Method m = c != Nil ? class_getInstanceMethod(c, sel_registerName("renderSampleBuffer:forInput:")) : NULL;
	const char *t = v != NULL ? ivar_getTypeEncoding(v) : NULL;

	if (m == NULL || method_getNumberOfArguments(m) != 4 || t == NULL || t[0] != '^' || ivar_getOffset(v) < 8) {
		say("B2L transfer: BWMetadataDetectorGatingNode is not as on 24B156: left alone");
		return;
	}
	codes_session = ivar_getOffset(v);
	o_codes = (render_fn)method_getImplementation(m);
	/* its own, or its class's above it: added, so that no other node gets it */
	if (!class_addMethod(c, sel_registerName("renderSampleBuffer:forInput:"), (IMP)w_codes, method_getTypeEncoding(m))) {
		method_setImplementation(m, (IMP)w_codes);
	}
}

/* cameracaptured, always, once CMCapture is there (idempotent) */
void
scioncam_transfer(void)
{
	static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
	static bool done;
	Class c = objc_getClass("BWPixelBufferTransferRenderer");

	pthread_mutex_lock(&lock);
	if (!done && c != Nil) {
		Method m = class_getInstanceMethod(c, sel_registerName("doPixelRotationTransferWithSession:sourceBuffer:sourceRect:"
		    "destinationBuffer:destinationRect:blackFillUnalignedEdges:"));
		char t[8] = "";

		done = true;
		asked = (int)scion_boot_arg_number("cam_transfer", 2);
		if (m != NULL) {
			method_getReturnType(m, t, sizeof(t));
		}
		if (asked == 0) {
			say("B2L transfer: left to iOS (cam_transfer=0)");
		} else if (m == NULL || method_getNumberOfArguments(m) != 8 || (t[0] != 'i' && t[0] != 'I')) {
			say("B2L transfer: -[BWPixelBufferTransferRenderer doPixelRotationTransferWithSession:...] is not as on 24B156 "
			    "(%s): left alone", m == NULL ? "not there" : "other arguments or return type");
		} else {
			o_transfer = (rotate_fn)method_getImplementation(m);
			method_setImplementation(m, (IMP)w_transfer);
			say("B2L transfer: the viewfinder's transfers are looked at%s", asked == 2 ? ", all made by the processor" : "");
		}
		if (asked != 0) {
			codes_attach();
			reader_attach();
		}
	}
	pthread_mutex_unlock(&lock);
}
