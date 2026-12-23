/* SPDX-License-Identifier: MIT */
/*
 * S10 port, round 146: where the pixels of a surface's plane begin.
 *
 * The first CarPlay session that stayed up (boot 153) showed in the car a picture whose brightness lay 512 pixels to the
 * left of its colours, the left edge come round on the right. The picture for the encoder is '420v' or '420f': brightness
 * in plane 0, colours in plane 1. A texture of plane 1 began where the surface says it does; for plane 0, and for a surface
 * without planes, the start was taken to be 0. That surface says 512 for its plane 0, so the GPU wrote the brightness 512
 * bytes before the place the encoder reads it from.
 *
 * Two numbers must not be mixed: the GPU is given the surface's whole memory, so it wants the distance from its first byte;
 * IOSurfaceGetBaseAddress is that byte plus the surface's own IOSurfaceOffset. So a start is always the distance from the
 * first byte (IOSurfaceGetOffsetOfPlane, which for a surface without planes answers its own offset), and the processor's
 * pointer is b2l_surface_start plus it. Without that function (it is not in the public headers) the difference of the two
 * public addresses is taken: right for every surface whose own offset is 0.
 */
#ifndef B2L_SURFACE_AT_H
#define B2L_SURFACE_AT_H

typedef size_t (*b2l_offset_of_plane_fn)(IOSurfaceRef, size_t);

static inline b2l_offset_of_plane_fn
b2l_offset_of_plane(void)
{
	static b2l_offset_of_plane_fn fn;
	static bool looked;
	if (!__atomic_load_n(&looked, __ATOMIC_ACQUIRE)) {
		__atomic_store_n(&fn, (b2l_offset_of_plane_fn)dlsym(RTLD_DEFAULT, "IOSurfaceGetOffsetOfPlane"), __ATOMIC_RELAXED);
		__atomic_store_n(&looked, true, __ATOMIC_RELEASE);
	}
	return __atomic_load_n(&fn, __ATOMIC_RELAXED);
}

/* the processor's pointer to the first byte of the surface's memory; NULL: it has no pixels a processor can read */
static inline const uint8_t *
b2l_surface_start(IOSurfaceRef surface)
{
	const b2l_offset_of_plane_fn at = b2l_offset_of_plane();
	const uint8_t *first = at != NULL ? IOSurfaceGetBaseAddressOfPlane(surface, 0) : NULL;
	return first != NULL ? first - at(surface, 0) : (const uint8_t *)IOSurfaceGetBaseAddress(surface);
}

/* from that byte to the plane's first pixel; `plane` is below the count of planes, or 0 where there are none */
static inline size_t
b2l_plane_at(IOSurfaceRef surface, uint32_t plane)
{
	const b2l_offset_of_plane_fn at = b2l_offset_of_plane();
	if (at != NULL && IOSurfaceGetBaseAddressOfPlane(surface, 0) != NULL) {
		return at(surface, plane);
	}
	const uint8_t *start = IOSurfaceGetBaseAddress(surface);
	const uint8_t *pixels = IOSurfaceGetPlaneCount(surface) != 0 ? IOSurfaceGetBaseAddressOfPlane(surface, plane) : start;
	return pixels != NULL && pixels >= start ? (size_t)(pixels - start) : 0;
}

#endif
