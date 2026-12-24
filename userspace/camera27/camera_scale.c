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
 * The function's first four instructions are the ones of 24B156 or nothing is touched. cam_scale=0 on the boot line leaves
 * VideoToolbox alone.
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

/* the four instructions that the branch to transfer_image() took the place of, then the rest of VideoToolbox's function */
__attribute__((naked)) static int
vt_transfer(void *session __attribute__((unused)), CVPixelBufferRef from __attribute__((unused)),
    CVPixelBufferRef to __attribute__((unused)))
{
	__asm__(" pacibsp\n sub sp, sp, #0x150\n stp x28, x27, [sp, #0xf0]\n stp x26, x25, [sp, #0x100]\n"
	    " adrp x16, _b2l_vt_transfer_resume@PAGE\n ldr x16, [x16, _b2l_vt_transfer_resume@PAGEOFF]\n br x16\n");
}

static int (*copy_property)(void *, CFStringRef, CFAllocatorRef, void *);

/* a rectangle the session was given; false when it was given none */
static bool
session_rect(void *session, CFStringRef name, double out[4])
{
	CFTypeRef v = NULL;
	CGRect r;
	bool ok;

	if (copy_property == NULL || copy_property(session, name, kCFAllocatorDefault, &v) != 0 || v == NULL) {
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
session_says(void *session, CFStringRef name, CFTypeRef wanted, bool absent)
{
	CFTypeRef v = NULL;
	bool yes = absent;

	if (copy_property != NULL && copy_property(session, name, kCFAllocatorDefault, &v) == 0 && v != NULL) {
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
 * Is the session to change the colours, or the picture's way up? Its destination's names are there only when somebody set
 * them; one that is the source's own already changes nothing.
 */
static bool
session_converts(void *session, CVPixelBufferRef src)
{
	const struct { CFStringRef property, attachment; } names[] = {
		{ CFSTR("DestinationColorPrimaries"), kCVImageBufferColorPrimariesKey },
		{ CFSTR("DestinationTransferFunction"), kCVImageBufferTransferFunctionKey },
		{ CFSTR("DestinationYCbCrMatrix"), kCVImageBufferYCbCrMatrixKey },
		{ CFSTR("DestinationICCProfile"), kCVImageBufferICCProfileKey },
	};
	bool converts = false;

	for (size_t i = 0; !converts && i < sizeof(names) / sizeof(names[0]); i++) {
		CFTypeRef has = CVBufferCopyAttachment(src, names[i].attachment, NULL);

		converts = !session_says(session, names[i].property, has != NULL ? has : (CFTypeRef)kCFNull, true);
		if (has != NULL) {
			CFRelease(has);
		}
	}
	return converts || !session_says(session, CFSTR("Rotation"), CFSTR("Rotation0"), true) ||
	    !session_says(session, CFSTR("FlipHorizontalOrientation"), kCFBooleanFalse, true) ||
	    !session_says(session, CFSTR("FlipVerticalOrientation"), kCFBooleanFalse, true);
}

/* the processor's: 0, or the reason it was not made (nothing is written then) */
static int
own_scale(void *session, CVPixelBufferRef src, CVPixelBufferRef dst, double sr[4])
{
	const double whole[4] = { 0, 0, (double)CVPixelBufferGetWidth(dst), (double)CVPixelBufferGetHeight(dst) };
	double dr[4] = { whole[0], whole[1], whole[2], whole[3] };
	enum cs_matrix matrix = CS_709;
	struct m2m_image from, to;
	CFTypeRef m;
	int r = M2M_EPLANE;

	sr[0] = sr[1] = 0;
	sr[2] = (double)CVPixelBufferGetWidth(src);
	sr[3] = (double)CVPixelBufferGetHeight(src);
	if (session_converts(session, src)) {
		return M2M_ETRANSFORM;
	}
	(void)session_rect(session, CFSTR("SourceCropRectangle"), sr);
	(void)session_rect(session, CFSTR("DestinationRectangle"), dr);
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
	} else if (session_says(session, CFSTR("ScalingMode"), CFSTR("Letterbox"), false)) {
		cs_letterbox(sr, dr);
	} else if (session_says(session, CFSTR("ScalingMode"), CFSTR("Trim"), false)) {
		cs_trim(sr, dr);
	} else if (!session_says(session, CFSTR("ScalingMode"), CFSTR("Normal"), true)) {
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
			r = cs_transfer(&from, sr, &to, dr, session_says(session, CFSTR("WriteBlackPixelsOutsideDestRect"),
			    kCFBooleanTrue, false), matrix, parts_at_once);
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

static int
transfer_image(void *session, CVPixelBufferRef src, CVPixelBufferRef dst)
{
	static atomic_uint made, left;
	static mach_timebase_info_data_t tb;
	double sr[4] = { 0 };
	uint64_t began;
	unsigned n;
	int status = 0, why;

	if (session == NULL || src == NULL || dst == NULL || CFGetTypeID(src) != CVPixelBufferGetTypeID() ||
	    CFGetTypeID(dst) != CVPixelBufferGetTypeID()) {
		return vt_transfer(session, src, dst);
	}
	began = mach_absolute_time();
	why = own_scale(session, src, dst, sr);
	if (why != M2M_OK) {
		status = vt_transfer(session, src, dst);
	}
	n = atomic_fetch_add(why == M2M_OK ? &made : &left, 1) + 1;
	if (n <= 20 || n % 200 == 0) {
		const uint32_t f = CVPixelBufferGetPixelFormatType(src), g = CVPixelBufferGetPixelFormatType(dst);

		if (tb.denom == 0) {
			(void)mach_timebase_info(&tb);
		}
		say("B2L scale %u: %zux%zu '%c%c%c%c' %g,%g %gx%g -> %zux%zu '%c%c%c%c': %s (%d), %llu ms", n,
		    CVPixelBufferGetWidth(src), CVPixelBufferGetHeight(src), f >> 24, f >> 16 & 255, f >> 8 & 255, f & 255, sr[0],
		    sr[1], sr[2], sr[3], CVPixelBufferGetWidth(dst), CVPixelBufferGetHeight(dst), g >> 24, g >> 16 & 255,
		    g >> 8 & 255, g & 255, why == M2M_OK ? "by the processor" : status == 0 ? "left to iOS, which says it did" :
		    "left to iOS, which could NOT", why == M2M_OK ? 0 : status != 0 ? status : why,
		    (unsigned long long)((mach_absolute_time() - began) * tb.numer / (tb.denom ? tb.denom : 1) / 1000000));
	}
	return status;
}

/* cameracaptured, always, once VideoToolbox is there (idempotent; camera_transfer.c calls it) */
void
scioncam_scale(void)
{
	static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
	static bool done;
	struct { uint32_t ldr, br; uint64_t to; } jump = { 0x58000050, 0xd61f0200, (uint64_t)transfer_image };
	vm_address_t at, page;
	kern_return_t kr;

	pthread_mutex_lock(&lock);
	at = done ? 0 : (vm_address_t)dlsym(RTLD_DEFAULT, "VTPixelTransferSessionTransferImage") & 0x0000007fffffffffULL;
	if (at != 0) {
		done = true;
		copy_property = (int (*)(void *, CFStringRef, CFAllocatorRef, void *))dlsym(RTLD_DEFAULT, "VTSessionCopyProperty");
		page = at & ~(vm_address_t)(vm_page_size - 1);
		if (scion_boot_arg_number("cam_scale", 1) == 0) {
			say("B2L scale: left to iOS (cam_scale=0): no photographs");
		} else if (at + sizeof(jump) > page + vm_page_size || !camera_entry_is((const uint32_t *)at, entry_words)) {
			say("B2L scale: VideoToolbox is not 24B156's (%08x %08x): left alone, no photographs",
			    ((const uint32_t *)at)[0], ((const uint32_t *)at)[1]);
		} else if ((kr = vm_protect(mach_task_self(), page, vm_page_size, FALSE,
		    VM_PROT_READ | VM_PROT_WRITE | VM_PROT_COPY)) != KERN_SUCCESS) {
			say("B2L scale: VideoToolbox cannot be written (%d): no photographs", kr);
		} else {
			b2l_vt_transfer_resume = at + sizeof(jump);
			memcpy((void *)at, &jump, sizeof(jump));
			(void)vm_protect(mach_task_self(), page, vm_page_size, FALSE, VM_PROT_READ | VM_PROT_EXECUTE);
			sys_icache_invalidate((void *)at, sizeof(jump));
			say("B2L scale: the processor cuts and scales the photographs, VideoToolbox what it cannot");
		}
	}
	pthread_mutex_unlock(&lock);
}
