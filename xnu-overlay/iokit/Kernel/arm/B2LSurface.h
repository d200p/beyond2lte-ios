/*
 * Built-in IOSurface for B2L (see B2LSurface.cpp).
 *
 * Shared with B2LFramebuffer.cpp: the framebuffer looks surfaces up by
 * id when a swap names them and publishes the panel memory itself as the
 * default framebuffer surface.
 */
#ifndef _B2L_SURFACE_H
#define _B2L_SURFACE_H

#include <pexpert/arm64/board_config.h>

#if defined(B2L)
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <libkern/c++/OSObject.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSSerialize.h>
#include <mach/mach_types.h>

#define B2L_SURFACE_MAX_PLANES        20

struct b2l_surface_plane {
	uint32_t width, height, bytesPerRow, offset, size;
	uint16_t bytesPerElement;
	uint8_t  elementWidth, elementHeight;
	uint32_t extended[4];   /* round 148: pixels to the right, below, to the left and above that may be written, never shown */
};

class B2LSurface : public OSObject {
	OSDeclareDefaultStructors(B2LSurface);

public:
	uint32_t id;
	uint32_t width, height, bytesPerRow, offset, pixelFormat, allocSize;
	uint16_t bytesPerElement;
	uint8_t  elementWidth, elementHeight;
	uint32_t cacheMode, planeCount, parentID;
	uint32_t purgeState;    /* last requested purgeable state; never reclaimed */
	struct b2l_surface_plane planes[B2L_SURFACE_MAX_PLANES];
	/* Round 137: where the pixels end, counted from the start of the memory, every plane included: what a cache
	 * clean covers. Rows times height was not it: planes may lie past it, and with elements more than a pixel high
	 * (compressed blocks) it went past the end of the memory. */
	uint32_t usedBytes;

	IOMemoryDescriptor       *memory;       /* pixels (buffer or physical) */
	IOOptionBits              mapCache;     /* cache mode for user mappings */
	IOBufferMemoryDescriptor *state;        /* shared state page, read-only for users */
	OSDictionary             *properties;   /* protected by the surface lock */
	OSSerialize              *serializedProperties; /* immutable readback snapshot */
	IOMemoryMap              *kernelMap;    /* lazily created for kernel copies */
	volatile UInt32           gpuWrites;    /* counted up after every GPU job that may have written it */
	volatile UInt32           gpuDropped;   /* round 144: up to which of them the stale CPU lines are dropped */
	volatile SInt32           gpuImports;   /* buffer objects Mesa made of it to draw into (B2LMali::boImport) that are alive */
	/* IOSurfaceIncrementUseCount/DecrementUseCount (traps 0, 1): processes
	 * holding the surface, per category (0, 1). Boot 101: iOS's library
	 * answers IOSurfaceIsInUse from the state page's u64 at +0x18, which
	 * the kernel now keeps (b2l_surface_use_add). */
	volatile SInt32           useCount;
	volatile SInt32           useCategory[2];
	/* Round 117 (boot 116): who made it and when, for the census (b2l_surface_census). */
	char                      creator[17];
	uint64_t                  born;         /* mach_absolute_time */
	/* Round 159 (boot 175: 41 whole-screen ones of backboardd's, 486 MB, none in use; whose?): the processes that have it
	 * mapped, those of the creator's name and the others, and the last of these. */
	volatile SInt32           refsOwn, refsOther;
	char                      other[17];    /* under b2l_surface_lock */

	bool init() APPLE_KEXT_OVERRIDE { return OSObject::init(); }
	void free() APPLE_KEXT_OVERRIDE;

	/* Kernel address of the pixels (mapped on first use), or 0. */
	uintptr_t kernelAddress();
};

/* Retained surface for an id, or NULL. */
B2LSurface *b2l_surface_copy(uint32_t id);

/* Modification seed: changes each time a client unlocks after writing. */
uint32_t b2l_surface_current_seed(B2LSurface *s);

/*
 * The GPU driver marks a surface it may have written (after a job); whoever
 * then reads it with the CPU (a client's lock, the framebuffer's CPU copies)
 * calls b2l_surface_cpu_access first, which drops its stale CPU lines once.
 */
void b2l_surface_gpu_wrote(B2LSurface *s);
void b2l_surface_cpu_access(B2LSurface *s);

/*
 * Round 115: every GPU job chain queued until now is done, waited for at most
 * this long (B2LMali.cpp). *waitedNS: 0 when there was nothing to wait for.
 */
bool b2l_mali_queue_idle(uint64_t milliseconds, uint64_t *waitedNS);

/*
 * Publish physical memory (the panel framebuffer) as a surface. Returns a
 * retained surface that stays in the id table until released by the caller
 * and every user.
 */
B2LSurface *b2l_surface_create_physical(uint64_t phys, uint32_t width,
    uint32_t height, uint32_t bytesPerRow, uint32_t pixelFormat);

/* Send right for the surface in task (IOSurfaceLookupFromMachPort). */
mach_port_name_t b2l_surface_port_in_task(B2LSurface *surface, task_t task);

#endif /* B2L */
#endif /* _B2L_SURFACE_H */
