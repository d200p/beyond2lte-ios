/*
 * SPDX-License-Identifier: MIT-0
 *
 * S10 port, round 148: the photograph's own scaling, so that the shutter gives a picture.
 *
 * Until this round every photograph was lost 45 ms after the press (boots 151 to 156): the sensor's picture reached
 * cameracaptured whole (4032 x 3024), BWStillImageScalerNode cut it to what the viewfinder shows through a
 * VTPixelTransferSession, and VideoToolbox found nobody to do it ("vtPixelTransferSession_BuildChain: Failed", -12902): an
 * iPhone has a scaler for this, and its own code for the processor only copies pictures of one size. The app got
 * AVFoundationErrorDomain -11800 and saved nothing. The preview and the file's small pictures go the same way.
 *
 * Here: VTPixelTransferSessionTransferImage, for the whole of cameracaptured. The JPEG after it is iOS's own: CMPhoto codes on
 * the processor when AppleJPEGDriver is not there.
 *
 * Round 149: the processor goes first. In round 148 iOS did, and this was for what it refused; but boot 157 had two ways to
 * lose a photograph. The first was refused as before. The next two VideoToolbox made with its Metal program, said 0, and gave
 * a picture nothing was ever written to: Y, Cb and Cr all 0, which is a green sheet (the program's textures were all taken for
 * number 0, air_to_nir.c). An answer of 0 is not a picture. What camera_scale.h can do, and whose colours stay as they are, it
 * does; the rest is iOS's, and what iOS refuses is lost as before. (In boot 157 none of this ran at all: camera_entry.h.)
 *
 * Round 151: a film goes in by two other doors, VTPixelRotationSessionRotateImage and ...RotateSubImage (BWPixelTransferNode has
 * a session for turning even when it turns by nothing). They led to the same Metal program: boot 161's film had its six
 * seconds, its 87 frames and not one picture, all green. Both come here now, turned and flipped by the processor too. And a session
 * that is to change the colours' names is no longer iOS's: the picture is made and keeps the names it came with, which is what
 * the file then says, instead of being lost. A quarter of a turn together with a flip: the turn comes first and the flip is made
 * in what it gives, which is the order VideoToolbox puts its own two steps in. What is still iOS's: the clean aperture.
 *
 * Each function's first four instructions are the ones of 24B156 or it is not touched. cam_scale=0 on the boot line leaves
 * VideoToolbox alone, cam_scale=2 the two of round 151.
 */
#include <CoreFoundation/CoreFoundation.h>
#include <CoreGraphics/CGGeometry.h>
#include <CoreVideo/CoreVideo.h>
#include <dispatch/dispatch.h>
#include <dlfcn.h>
#include <libkern/OSCacheControl.h>
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "camera_entry.h"
#include "camera_scale.h"
#include "scion_bootline.h"

void hakios_camera_say(const char *format, ...) __attribute__((format(printf, 1, 2)));    /* camera_say.c */
#define say hakios_camera_say

/* pacibsp; sub sp, sp, #0x150; stp x28, x27, [sp, #0xf0]; stp x26, x25, [sp, #0x100] */
static const uint32_t entry_words[4] = { 0xd503237f, 0xd10543ff, 0xa90f6ffc, 0xa91067fa };
uint64_t b2l_vt_transfer_resume;
/* pacibsp; sub sp, sp, #0xf0; stp d15, d14, [sp, #0x50]; stp d13, d12, [sp, #0x60] */
static const uint32_t rotate_words[4] = { 0xd503237f, 0xd103c3ff, 0x6d053bef, 0x6d0633ed };
uint64_t b2l_vt_rotate_resume;
/* pacibsp; sub sp, sp, #0x190; stp d15, d14, [sp, #0xf0]; stp d13, d12, [sp, #0x100] */
static const uint32_t rotate_part_words[4] = { 0xd503237f, 0xd10643ff, 0x6d0f3bef, 0x6d1033ed };
uint64_t b2l_vt_rotate_part_resume;

/* the four instructions that the branch to transfer_image() took the place of, then the rest of VideoToolbox's function */
__attribute__((naked)) static int
vt_transfer(void *session __attribute__((unused)), CVPixelBufferRef from __attribute__((unused)),
    CVPixelBufferRef to __attribute__((unused)))
{
	__asm__(" pacibsp\n sub sp, sp, #0x150\n stp x28, x27, [sp, #0xf0]\n stp x26, x25, [sp, #0x100]\n"
	    " adrp x16, _b2l_vt_transfer_resume@PAGE\n ldr x16, [x16, _b2l_vt_transfer_resume@PAGEOFF]\n br x16\n");
}

__attribute__((naked)) static int
vt_rotate(void *session __attribute__((unused)), CVPixelBufferRef from __attribute__((unused)),
    CVPixelBufferRef to __attribute__((unused)))
{
	__asm__(" pacibsp\n sub sp, sp, #0xf0\n stp d15, d14, [sp, #0x50]\n stp d13, d12, [sp, #0x60]\n"
	    " adrp x16, _b2l_vt_rotate_resume@PAGE\n ldr x16, [x16, _b2l_vt_rotate_resume@PAGEOFF]\n br x16\n");
}

__attribute__((naked)) static int
vt_rotate_part(void *session __attribute__((unused)), CVPixelBufferRef from __attribute__((unused)),
    CVPixelBufferRef to __attribute__((unused)), CGRect part __attribute__((unused)), CGRect where __attribute__((unused)))
{
	__asm__(" pacibsp\n sub sp, sp, #0x190\n stp d15, d14, [sp, #0xf0]\n stp d13, d12, [sp, #0x100]\n"
	    " adrp x16, _b2l_vt_rotate_part_resume@PAGE\n ldr x16, [x16, _b2l_vt_rotate_part_resume@PAGEOFF]\n br x16\n");
}

/* a session and the function that reads its properties; its two rectangles when the caller said them, not the session */
typedef int (*copy_fn)(void *, CFStringRef, CFAllocatorRef, void *);
struct asked { void *session; copy_fn copy; const CGRect *part, *where; };
static copy_fn copy_property, copy_rotation_property;

/* a rectangle the session was given; false when it was given none */
static bool
session_rect(const struct asked *a, CFStringRef name, double out[4])
{
	CFTypeRef v = NULL;
	CGRect r;
	bool ok;

	if (a->copy == NULL || a->copy(a->session, name, kCFAllocatorDefault, &v) != 0 || v == NULL) {
		return false;
	}
	ok = CFGetTypeID(v) == CFDictionaryGetTypeID() && CGRectMakeWithDictionaryRepresentation((CFDictionaryRef)v, &r) &&
	    r.size.width > 0 && r.size.height > 0;
	CFRelease(v);
	if (ok) {
		out[0] = r.origin.x;
		out[1] = r.origin.y;
		out[2] = r.size.width;
		out[3] = r.size.height;
	}
	return ok;
}

/* does the session's property say WANTED? ABSENT when it has none */
static bool
session_says(const struct asked *a, CFStringRef name, CFTypeRef wanted, bool absent)
{
	CFTypeRef v = NULL;
	bool yes = absent;

	if (a->copy != NULL && a->copy(a->session, name, kCFAllocatorDefault, &v) == 0 && v != NULL) {
		yes = CFEqual(v, wanted);
		CFRelease(v);
	}
	return yes;
}

static bool
planes_of(CVPixelBufferRef pb, struct m2m_image *im)
{
	const size_t planes = CVPixelBufferGetPlaneCount(pb);

	memset(im, 0, sizeof(*im));
	im->format = CVPixelBufferGetPixelFormatType(pb);
	im->width = (uint32_t)CVPixelBufferGetWidth(pb);
	im->height = (uint32_t)CVPixelBufferGetHeight(pb);
	if (im->format == CS_FMT_BGRA && planes == 0) {
		const uint32_t row = (uint32_t)CVPixelBufferGetBytesPerRow(pb);

		im->plane[0] = (struct m2m_plane){ CVPixelBufferGetBaseAddress(pb), (uint64_t)row * im->height, row, im->width,
			im->height };
		return im->plane[0].base != NULL;
	}
	for (size_t p = 0; p < 2 && planes == 2; p++) {
		const uint32_t row = (uint32_t)CVPixelBufferGetBytesPerRowOfPlane(pb, p);
		const uint32_t rows = (uint32_t)CVPixelBufferGetHeightOfPlane(pb, p);

		im->plane[p] = (struct m2m_plane){ CVPixelBufferGetBaseAddressOfPlane(pb, p), (uint64_t)row * rows, row,
			(uint32_t)CVPixelBufferGetWidthOfPlane(pb, p), rows };
		if (im->plane[p].base == NULL) {
			return false;
		}
	}
	return planes == 2;
}

static void
parts_at_once(size_t parts, void *context, void (*part)(void *, size_t))
{
	dispatch_apply_f(parts, dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), context, part);
}

/*
 * Which of the colours' names is the session to change (a bit each, as below)? Its destination's names are there only when
 * somebody set them; one that is the source's own already changes nothing.
 */
static unsigned
session_colours(const struct asked *a, CVPixelBufferRef src)
{
	const struct { CFStringRef property, attachment; } names[] = {
		{ CFSTR("DestinationColorPrimaries"), kCVImageBufferColorPrimariesKey },
		{ CFSTR("DestinationTransferFunction"), kCVImageBufferTransferFunctionKey },
		{ CFSTR("DestinationYCbCrMatrix"), kCVImageBufferYCbCrMatrixKey },
		{ CFSTR("DestinationICCProfile"), kCVImageBufferICCProfileKey },
	};
	unsigned change = 0;

	for (unsigned i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
		CFTypeRef has = CVBufferCopyAttachment(src, names[i].attachment, NULL);

		change |= session_says(a, names[i].property, has != NULL ? has : (CFTypeRef)kCFNull, true) ? 0 : 1u << i;
		if (has != NULL) {
			CFRelease(has);
		}
	}
	return change;
}

/* the picture's way up, as the core's bits; false when it is not known how */
static bool
session_turn(const struct asked *a, uint32_t *turn)
{
	uint32_t flips = 0;

	flips |= session_says(a, CFSTR("FlipHorizontalOrientation"), kCFBooleanFalse, true) ? 0 : M2M_XF_FLIP_H;
	flips |= session_says(a, CFSTR("FlipVerticalOrientation"), kCFBooleanFalse, true) ? 0 : M2M_XF_FLIP_V;
	if (session_says(a, CFSTR("Rotation"), CFSTR("Rotation0"), true)) {
		*turn = flips;
		return true;
	}
	if (session_says(a, CFSTR("Rotation"), CFSTR("Rotation180"), false)) {
		*turn = flips ^ (M2M_XF_FLIP_H | M2M_XF_FLIP_V);
		return true;
	}
	if (session_says(a, CFSTR("Rotation"), CFSTR("RotationCW90"), false)) {
		*turn = flips ^ M2M_XF_ROTATE_90;
		return true;
	}
	*turn = flips ^ (M2M_XF_ROTATE_90 | M2M_XF_FLIP_H | M2M_XF_FLIP_V);
	return session_says(a, CFSTR("Rotation"), CFSTR("RotationCCW90"), false);
}

/* the processor's: 0, or the reason it was not made (nothing is written then) */
static int
own_scale(const struct asked *a, CVPixelBufferRef src, CVPixelBufferRef dst, double sr[4])
{
	const double whole[4] = { 0, 0, (double)CVPixelBufferGetWidth(dst), (double)CVPixelBufferGetHeight(dst) };
	double dr[4] = { whole[0], whole[1], whole[2], whole[3] };
	enum cs_matrix matrix = CS_709;
	struct m2m_image from, to;
	uint32_t turn = 0;
	unsigned colours;
	CFTypeRef m;
	int r = M2M_EPLANE;

	sr[0] = sr[1] = 0;
	sr[2] = (double)CVPixelBufferGetWidth(src);
	sr[3] = (double)CVPixelBufferGetHeight(src);
	if (!session_turn(a, &turn)) {
		return M2M_ETRANSFORM;
	}
	colours = session_colours(a, src);
	if (colours != 0) {
		static atomic_uint kept;

		if (atomic_fetch_add(&kept, 1) < 4) {
			say("B2L scale: the session names other colours (%#x: 1 primaries, 2 curve, 4 matrix, 8 profile): the picture keeps "
			    "its own", colours);
		}
	}
	if (a->part != NULL && a->where != NULL) {
		sr[0] = a->part->origin.x;
		sr[1] = a->part->origin.y;
		sr[2] = a->part->size.width;
		sr[3] = a->part->size.height;
		dr[0] = a->where->origin.x;
		dr[1] = a->where->origin.y;
		dr[2] = a->where->size.width;
		dr[3] = a->where->size.height;
	} else {
		(void)session_rect(a, CFSTR("SourceCropRectangle"), sr);
		(void)session_rect(a, CFSTR("DestinationRectangle"), dr);
	}
	if (!cs_inside(sr, (double)CVPixelBufferGetWidth(src), (double)CVPixelBufferGetHeight(src))) {
		static atomic_uint outside;

		if (atomic_fetch_add(&outside, 1) < 8) {
			say("B2L scale: %g,%g %gx%g is asked of a picture of %zux%zu: the middle of it is given instead", sr[0], sr[1],
			    sr[2], sr[3], CVPixelBufferGetWidth(src), CVPixelBufferGetHeight(src));
		}
		sr[0] = sr[1] = 0;
		sr[2] = (double)CVPixelBufferGetWidth(src);
		sr[3] = (double)CVPixelBufferGetHeight(src);
		cs_trim(sr, dr);
	} else if (turn & M2M_XF_ROTATE_90) {
		;                               /* the whole of one into the whole of the other */
	} else if (session_says(a, CFSTR("ScalingMode"), CFSTR("Letterbox"), false)) {
		cs_letterbox(sr, dr);
	} else if (session_says(a, CFSTR("ScalingMode"), CFSTR("Trim"), false)) {
		cs_trim(sr, dr);
	} else if (!session_says(a, CFSTR("ScalingMode"), CFSTR("Normal"), true)) {
		return M2M_ETRANSFORM;          /* the clean aperture: nobody has asked for it yet */
	}
	m = CVBufferCopyAttachment(src, kCVImageBufferYCbCrMatrixKey, NULL);
	if (m != NULL) {
		matrix = CFEqual(m, kCVImageBufferYCbCrMatrix_ITU_R_601_4) ? CS_601 :
		    CFEqual(m, kCVImageBufferYCbCrMatrix_ITU_R_2020) ? CS_2020 : CS_709;
		CFRelease(m);
	}
	if (CVPixelBufferLockBaseAddress(src, kCVPixelBufferLock_ReadOnly) != 0) {
		return r;
	}
	if (CVPixelBufferLockBaseAddress(dst, 0) == 0) {
		if (planes_of(src, &from) && planes_of(dst, &to)) {
			r = cs_transfer(&from, sr, &to, dr, session_says(a, CFSTR("WriteBlackPixelsOutsideDestRect"),
			    kCFBooleanTrue, false), matrix, turn, parts_at_once);
		}
		CVPixelBufferUnlockBaseAddress(dst, 0);
	}
	CVPixelBufferUnlockBaseAddress(src, kCVPixelBufferLock_ReadOnly);
	if (r == M2M_OK) {
		CVBufferPropagateAttachments(src, dst);         /* the colours' names, as VideoToolbox passes them on */
		CVBufferRemoveAttachment(dst, kCVImageBufferCleanApertureKey);          /* the source's, in its own pixels */
		if (CVPixelBufferGetPixelFormatType(dst) == CS_FMT_BGRA) {
			CVBufferRemoveAttachment(dst, kCVImageBufferYCbCrMatrixKey);
			CVBufferRemoveAttachment(dst, kCVImageBufferChromaLocationTopFieldKey);
			CVBufferRemoveAttachment(dst, kCVImageBufferChromaLocationBottomFieldKey);
		}
	}
	return r;
}

/* which of VideoToolbox's three functions was called */
enum door { DOOR_TRANSFER, DOOR_ROTATE, DOOR_ROTATE_PART, DOORS };

static int
theirs(enum door door, const struct asked *a, CVPixelBufferRef src, CVPixelBufferRef dst)
{
	return door == DOOR_TRANSFER ? vt_transfer(a->session, src, dst) :
	       door == DOOR_ROTATE ? vt_rotate(a->session, src, dst) : vt_rotate_part(a->session, src, dst, *a->part, *a->where);
}

static int
carry(enum door door, const struct asked *a, CVPixelBufferRef src, CVPixelBufferRef dst)
{
	static const char *const names[DOORS] = { "scale", "turn", "film" };
	static atomic_uint made[DOORS], left[DOORS];
	static mach_timebase_info_data_t tb;
	double sr[4] = { 0 };
	uint64_t began;
	unsigned n;
	int status = 0, why;

	if (a->session == NULL || src == NULL || dst == NULL || CFGetTypeID(src) != CVPixelBufferGetTypeID() ||
	    CFGetTypeID(dst) != CVPixelBufferGetTypeID()) {
		return theirs(door, a, src, dst);
	}
	began = mach_absolute_time();
	why = own_scale(a, src, dst, sr);
	if (why != M2M_OK) {
		status = theirs(door, a, src, dst);
	}
	n = atomic_fetch_add(why == M2M_OK ? &made[door] : &left[door], 1) + 1;
	if (n <= (door == DOOR_TRANSFER ? 20 : 4) || n % 200 == 0) {
		const uint32_t f = CVPixelBufferGetPixelFormatType(src), g = CVPixelBufferGetPixelFormatType(dst);

		if (tb.denom == 0) {
			(void)mach_timebase_info(&tb);
		}
		say("B2L %s %u: %zux%zu '%c%c%c%c' %g,%g %gx%g -> %zux%zu '%c%c%c%c': %s (%d), %llu ms", names[door], n,
		    CVPixelBufferGetWidth(src), CVPixelBufferGetHeight(src), f >> 24, f >> 16 & 255, f >> 8 & 255, f & 255, sr[0],
		    sr[1], sr[2], sr[3], CVPixelBufferGetWidth(dst), CVPixelBufferGetHeight(dst), g >> 24, g >> 16 & 255,
		    g >> 8 & 255, g & 255, why == M2M_OK ? "by the processor" : status == 0 ? "left to iOS, which says it did" :
		    "left to iOS, which could NOT", why == M2M_OK ? 0 : status != 0 ? status : why,
		    (unsigned long long)((mach_absolute_time() - began) * tb.numer / (tb.denom ? tb.denom : 1) / 1000000));
	}
	return status;
}

static int
transfer_image(void *session, CVPixelBufferRef src, CVPixelBufferRef dst)
{
	return carry(DOOR_TRANSFER, &(struct asked){ session, copy_property, NULL, NULL }, src, dst);
}

static int
rotate_image(void *session, CVPixelBufferRef src, CVPixelBufferRef dst)
{
	return carry(DOOR_ROTATE, &(struct asked){ session, copy_rotation_property, NULL, NULL }, src, dst);
}

static int
rotate_part(void *session, CVPixelBufferRef src, CVPixelBufferRef dst, CGRect part, CGRect where)
{
	return carry(DOOR_ROTATE_PART, &(struct asked){ session, copy_rotation_property, &part, &where }, src, dst);
}

/* a function of VideoToolbox led to TO, when it is the one known here */
static bool
lead(const char *name, const uint32_t words[4], uint64_t to, uint64_t *resume)
{
	struct { uint32_t ldr, br; uint64_t to; } jump = { 0x58000050, 0xd61f0200, to };
	const vm_address_t at = (vm_address_t)dlsym(RTLD_DEFAULT, name) & 0x0000007fffffffffULL;
	const vm_address_t page = at & ~(vm_address_t)(vm_page_size - 1);
	kern_return_t kr;

	if (at == 0) {
		say("B2L scale: VideoToolbox has no %s: left alone", name);
		return false;
	}
	if (at + sizeof(jump) > page + vm_page_size || !camera_entry_is((const uint32_t *)at, words)) {
		say("B2L scale: %s is not 24B156's (%08x %08x): left alone", name, ((const uint32_t *)at)[0], ((const uint32_t *)at)[1]);
		return false;
	}
	kr = vm_protect(mach_task_self(), page, vm_page_size, FALSE, VM_PROT_READ | VM_PROT_WRITE | VM_PROT_COPY);
	if (kr != KERN_SUCCESS) {
		say("B2L scale: %s cannot be written (%d): left alone", name, kr);
		return false;
	}
	*resume = at + sizeof(jump);
	memcpy((void *)at, &jump, sizeof(jump));
	(void)vm_protect(mach_task_self(), page, vm_page_size, FALSE, VM_PROT_READ | VM_PROT_EXECUTE);
	sys_icache_invalidate((void *)at, sizeof(jump));
	return true;
}

/* cameracaptured, always, once VideoToolbox is there (idempotent; camera_transfer.c calls it) */
void
scioncam_scale(void)
{
	static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
	static bool done;
	const long wanted = scion_boot_arg_number("cam_scale", 1);

	pthread_mutex_lock(&lock);
	if (!done && dlsym(RTLD_DEFAULT, "VTPixelTransferSessionTransferImage") != NULL) {
		done = true;
		copy_property = (copy_fn)dlsym(RTLD_DEFAULT, "VTSessionCopyProperty");
		copy_rotation_property = (copy_fn)dlsym(RTLD_DEFAULT, "VTPixelRotationSessionCopyProperty");
		if (wanted == 0) {
			say("B2L scale: left to iOS (cam_scale=0): no photographs");
		} else {
			if (lead("VTPixelTransferSessionTransferImage", entry_words, (uint64_t)transfer_image, &b2l_vt_transfer_resume)) {
				say("B2L scale: the processor cuts and scales the photographs, VideoToolbox what it cannot");
			}
			if (wanted != 2 && copy_rotation_property != NULL) {
				const bool whole = lead("VTPixelRotationSessionRotateImage", rotate_words, (uint64_t)rotate_image,
				    &b2l_vt_rotate_resume);
				const bool part = lead("VTPixelRotationSessionRotateSubImage", rotate_part_words, (uint64_t)rotate_part,
				    &b2l_vt_rotate_part_resume);

				say("B2L film: the pictures of a film are the processor's too (%d %d)", whole, part);
			}
		}
	}
	pthread_mutex_unlock(&lock);
}
