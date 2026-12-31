/*
 * Built-in IOSurface for B2L.
 *
 * Apple's IOSurface kext is closed. IOSurface.framework (iOS 26.6.2) finds
 * IOServiceNameMatching("IOCoreSurfaceRoot"), opens it with type 0 and
 * talks to the user client below:
 *
 *   sel 13  limits: struct out 0x28, u16 at +0x22 must be 1 (ABI version),
 *           +0 offset alignment mask, +4 bytes-per-row alignment mask,
 *           +8 max bytes-per-row, +0x10 max width, +0x18 max height (u64)
 *   sel 0   create: scalar [parent id], struct in = serialized property
 *           dictionary (binary or XML), struct out = lock result (0xc68)
 *   sel 4   lookup by id: scalar [id], struct out = lock result
 *   sel 34  lookup by mach port: scalar [port name], struct out = lock result
 *   sel 35  create mach port: scalars [id, options], scalar out [port name]
 *   traps   0/1 use count +/- (id, category), 2 lock / 3 unlock
 *           (id, options, &seed), 4/5 release (id)
 *
 * The lock result tells the library where the surface lives in the
 * caller's address space: +0 pixels, +8 shared state page (registry id,
 * seed at +0xc), +0x10 timestamps, then id, sizes and geometry (layout in
 * b2l_surface_fill_result). Every surface is wired kernel memory mapped
 * into each task that creates or looks it up; mappings are counted per
 * client and dropped on release or close.
 *
 * Selectors 5, 9, 10 and 27 implement matrix, nonbulk property and bulk
 * attachment updates/readback. Selector 20 (SetPurgeable) records the
 * requested state and reports the previous one; wired surfaces are never
 * reclaimed (b2l_surface_purgeable.h). Selector 54 (SetCoreVideoBridgedKeys)
 * is accepted. Multi-plane surfaces are created, with their planes in the
 * lock result. Selector 43 keeps the detach mode code and 44 is accepted as
 * 21 is (round 126, from iOS 27's own kernel: docs/ios27-real-kernel.md).
 * Selectors 36 and 38 to 41 and traps 6 and 7 are IOSurfaceSharedEvent (round
 * 143, further down). Unsupported accelerator and memory-pool selectors return
 * kIOReturnUnsupported (logged once).
 */
#include "B2LSurface.h"
#include "b2l_surface_purgeable.h"
#include "b2l_surface_ref.h"
#include "b2l_surface_event.h"

#if defined(B2L)
#include <IOKit/IOService.h>
#include <arm64/b2l_diag.h>
#include <IOKit/IOUserClient.h>
#include <IOKit/IOKitKeys.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/system.h>
#include <libkern/c++/OSArray.h>
#include <libkern/c++/OSCollectionIterator.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
#include <libkern/c++/OSSerialize.h>
#include <libkern/c++/OSUnserialize.h>
#include <pexpert/pexpert.h>
#include <sys/proc.h>
#include <kern/clock.h>

#include "B2LMemoryIO.h"
#include <sys/errno.h>
#include "../../../bsd/dev/mfc/b2l_mfc.h"      /* round 136: a surface as a frame of the video codec block */

enum {
	kB2LSurfaceCreate             = 0,
	kB2LSurfaceLookup             = 4,
	kB2LSurfaceSetYCbCrMatrix     = 5,
	kB2LSurfaceSetValue           = 9,
	kB2LSurfaceCopyValues         = 10,
	kB2LSurfaceRemoveValue        = 11,     /* IOSurfaceRemoveValue */
	kB2LSurfaceSetOwnership       = 21,     /* IOSurfaceSetOwnershipIdentity */
	kB2LSurfaceSetBulkAttachments = 27,
	kB2LSurfaceSetPurgeable       = 20,
	kB2LSurfaceLimits             = 13,
	kB2LSurfaceLookupFromPort     = 34,
	kB2LSurfaceCreatePort         = 35,
	kB2LSurfaceEventCreate        = 36,     /* -[IOSurfaceSharedEvent initWithOptions:] */
	kB2LSurfaceEventInfo          = 38,     /* ...and -initWithMachPort: */
	kB2LSurfaceEventNotify        = 39,     /* -[IOSurfaceSharedEvent notifyListener:atValue:block:] */
	kB2LSurfaceListenerAdd        = 40,     /* -[IOSurfaceSharedEventListener initWithDispatchQueue:] */
	kB2LSurfaceListenerRemove     = 41,     /* ...and its -dealloc */
	kB2LSurfaceDetachModeCode     = 43,     /* IOSurfaceClientInitDetachModeCode, ...SetDetachModeCode */
	kB2LSurfaceSetOwnershipId     = 44,     /* IOSurfaceClientSetOwnershipIdentity */
	kB2LSurfaceSetCVBridgedKeys   = 54,     /* kIOSurfaceMethodSetCoreVideoBridgedKeys */
	kB2LSurfaceQueryTransactions  = 58,     /* IOSurfaceQueryTransactionList */
};

enum {
	kB2LSurfaceTrapIncrementUse   = 0,
	kB2LSurfaceTrapDecrementUse   = 1,
	kB2LSurfaceTrapLock           = 2,
	kB2LSurfaceTrapUnlock         = 3,
	kB2LSurfaceTrapRelease        = 4,
	kB2LSurfaceTrapReleaseEnd     = 5,
	kB2LSurfaceTrapEventWait      = 6,      /* -[IOSurfaceSharedEvent waitUntilSignaledValue:timeoutMS:] */
	kB2LSurfaceTrapEventSignal    = 7,      /* -[IOSurfaceSharedEvent setSignaledValue:] */
	kB2LSurfaceTrapRemoveCVValues = 8,      /* kIOSurfaceTrapRemoveCoreVideoBridgedValues */
	kB2LSurfaceTrapRemoveBulk     = 9,      /* kIOSurfaceTrapRemoveBulkAttachments */
	kB2LSurfaceTrapAppendEvent    = 10,     /* an event a surface's readers wait for: refused, see below */
};

#define B2L_SURFACE_RESULT_SIZE       0xc68
#define B2L_SURFACE_MAX_ID            4096
#define B2L_SURFACE_MAX_DIM           16384
#define B2L_SURFACE_MAX_ALLOC         (256u << 20)
#define B2L_SURFACE_MAX_PROPS         (64u << 10)
#define B2L_SURFACE_ROW_ALIGN         64
#define B2L_SURFACE_TIMESTAMPS        0x800   /* offset in the state page */
#define B2L_SURFACE_DETACH_TIME       0x10    /* u64 in the timestamps block */
#define B2L_SURFACE_DETACH_CODE       0x28    /* u64 in the timestamps block */
#define B2L_SURFACE_STATE_SEED        0xc     /* u32 in the state page */
#define B2L_SURFACE_STATE_USE         0x18    /* u64: IOSurfaceClientIsInUse reads it (boot 101) */
#define kIOSurfaceLockReadOnly          0x1

static IOLock       *b2l_surface_lock;
static B2LSurface *b2l_surface_table[B2L_SURFACE_MAX_ID];
static uint32_t      b2l_surface_users[B2L_SURFACE_MAX_ID];
static uint32_t      b2l_surface_next_id = 1;
static uint32_t      b2l_surface_creates_logged;
static void b2l_surface_learn_cv_keys(IOExternalMethodArguments *args);
static uint64_t      b2l_surface_wired;       /* bytes of buffer surfaces */
/*
 * Round 117 (boot 116): with Safari playing a video the 512 MB were reached;
 * WebKit's GPU process could not make its 1179x1536 surfaces (the page drew
 * with pieces missing) and SpringBoard's screenshot surface was refused, which
 * SpringBoard does not survive (a null pointer in its screenshot path). The
 * phone has 8 GB; 1 GB now, and a census when it runs short.
 * Round 157 (boot 167): a few pages open in Safari filled that one too, 78
 * refusals in seven minutes. A page refused a surface draws into ordinary
 * memory instead, so nothing is saved and the GPU is not used. What iOS marks
 * as volatile is not given back here, as an iPhone would: the census says how
 * much that is.
 */
#define B2L_SURFACE_WIRED_MAX         (1536ull << 20)

OSDefineMetaClassAndStructors(B2LSurface, OSObject);

void
B2LSurface::free()
{
	if (OSDynamicCast(IOBufferMemoryDescriptor, memory) != NULL) {
		OSAddAtomic64(-(SInt64)allocSize, (volatile SInt64 *)&b2l_surface_wired);
	}
	OSSafeReleaseNULL(properties);
	OSSafeReleaseNULL(serializedProperties);
	OSSafeReleaseNULL(kernelMap);
	OSSafeReleaseNULL(memory);
	OSSafeReleaseNULL(state);
	OSObject::free();
}

uintptr_t
B2LSurface::kernelAddress()
{
	IOBufferMemoryDescriptor *buffer = OSDynamicCast(IOBufferMemoryDescriptor, memory);
	if (buffer != NULL) {
		return (uintptr_t)buffer->getBytesNoCopy();
	}
	IOLockLock(b2l_surface_lock);
	if (kernelMap == NULL && memory != NULL) {
		kernelMap = memory->map(kIOMapWriteCombineCache);
	}
	IOLockUnlock(b2l_surface_lock);
	return kernelMap != NULL ? (uintptr_t)kernelMap->getVirtualAddress() : 0;
}

static uint32_t *
b2l_surface_seed(B2LSurface *s)
{
	return (uint32_t *)((uint8_t *)s->state->getBytesNoCopy() + B2L_SURFACE_STATE_SEED);
}

/*
 * Give the surface an id and a table slot; the table holds one retain and a
 * user count (creators, client mappings, kernel holders). Lock held.
 */
static bool
b2l_surface_insert_locked(B2LSurface *s)
{
	for (uint32_t n = 0; n < B2L_SURFACE_MAX_ID - 1; n++) {
		uint32_t id = b2l_surface_next_id;
		b2l_surface_next_id = id + 1 < B2L_SURFACE_MAX_ID ? id + 1 : 1;
		if (b2l_surface_table[id] == NULL) {
			s->id = id;
			s->retain();
			b2l_surface_table[id] = s;
			b2l_surface_users[id] = 1;
			*(uint64_t *)s->state->getBytesNoCopy() = id;   /* registry id */
			return true;
		}
	}
	return false;
}

/* Add a user to a surface that may have left the table (port lookups). */
static bool
b2l_surface_get(B2LSurface *s)
{
	bool ok = true;
	IOLockLock(b2l_surface_lock);
	if (b2l_surface_table[s->id] == s) {
		b2l_surface_users[s->id]++;
	} else if (b2l_surface_table[s->id] == NULL) {
		s->retain();
		b2l_surface_table[s->id] = s;
		b2l_surface_users[s->id] = 1;
	} else {
		ok = false;
	}
	IOLockUnlock(b2l_surface_lock);
	return ok;
}

/* Drop a user; the last one removes the surface from the table. */
static void
b2l_surface_put(B2LSurface *s)
{
	bool drop = false;
	IOLockLock(b2l_surface_lock);
	if (b2l_surface_table[s->id] == s && --b2l_surface_users[s->id] == 0) {
		b2l_surface_table[s->id] = NULL;
		drop = true;
	}
	IOLockUnlock(b2l_surface_lock);
	if (drop) {
		s->release();
	}
}

/*
 * Round 117 (boot 116): what holds the surfaces' memory. The table's surfaces
 * (some process holds them) grouped by creator, size and format, with how many
 * a process says it uses (IOSurfaceIncrementUseCount), how many the GPU has
 * imported, and the age of the oldest; and the memory of surfaces no process
 * holds any more, kept alive by the GPU's imports or the kernel (a leak shows
 * there). At the first refusal and every 100th, and when the memory passes
 * 384 MB and every 128 MB after.
 */
#define B2L_CENSUS_GROUPS 48
static struct b2l_census_group {
	char creator[17];
	char other[17];
	uint32_t width, height, format, count, used, imported, own, others;
	uint64_t bytes, oldest;
} b2l_census[B2L_CENSUS_GROUPS];
static volatile UInt32 b2l_census_busy;

static void
b2l_surface_census(const char *why)
{
	static volatile SInt32 said;
	if (b2l_surface_lock == NULL || OSIncrementAtomic(&said) >= 32 ||
	    !OSCompareAndSwap(0, 1, &b2l_census_busy)) {
		return;
	}
	unsigned groups = 0, surfaces = 0, used = 0, imported = 0;
	uint64_t held = 0, other = 0, loose = 0;
	const uint64_t now = mach_absolute_time();
	IOLockLock(b2l_surface_lock);
	for (uint32_t id = 1; id < B2L_SURFACE_MAX_ID; id++) {
		B2LSurface *s = b2l_surface_table[id];
		if (s == NULL || OSDynamicCast(IOBufferMemoryDescriptor, s->memory) == NULL) {
			continue;
		}
		surfaces++;
		held += s->allocSize;
		used += s->useCount > 0;
		imported += s->gpuImports > 0;
		if (__atomic_load_n(&s->purgeState, __ATOMIC_RELAXED) != kB2LSurfacePurgeNonVolatile) {
			loose += s->allocSize;
		}
		unsigned g = 0;
		while (g < groups && !(b2l_census[g].width == s->width && b2l_census[g].height == s->height &&
		    b2l_census[g].format == s->pixelFormat && strncmp(b2l_census[g].creator, s->creator, 16) == 0)) {
			g++;
		}
		if (g == groups) {
			if (groups == B2L_CENSUS_GROUPS) {
				other += s->allocSize;
				continue;
			}
			bzero(&b2l_census[g], sizeof(b2l_census[g]));
			strlcpy(b2l_census[g].creator, s->creator, sizeof(b2l_census[g].creator));
			b2l_census[g].width = s->width;
			b2l_census[g].height = s->height;
			b2l_census[g].format = s->pixelFormat;
			b2l_census[g].oldest = s->born;
			groups++;
		}
		b2l_census[g].count++;
		b2l_census[g].bytes += s->allocSize;
		b2l_census[g].used += s->useCount > 0;
		b2l_census[g].imported += s->gpuImports > 0;
		b2l_census[g].own += s->refsOwn > 0;
		if (s->refsOther > 0) {
			b2l_census[g].others++;
			strlcpy(b2l_census[g].other, s->other, sizeof(b2l_census[g].other));
		}
		if (s->born < b2l_census[g].oldest) {
			b2l_census[g].oldest = s->born;
		}
	}
	IOLockUnlock(b2l_surface_lock);
	const uint64_t wired = (uint64_t)b2l_surface_wired;
	IOLog("B2L SURF CENSUS (%s): %llu MB of %llu MB; %u surfaces some process holds, %llu MB (%u in use, %u imported "
	    "by the GPU, %llu MB past %u groups, %llu MB iOS could do without); %llu MB in surfaces no process holds\n", why, wired >> 20,
	    B2L_SURFACE_WIRED_MAX >> 20, surfaces, held >> 20, used, imported, other >> 20, (unsigned)B2L_CENSUS_GROUPS,
	    loose >> 20,
	    wired > held ? (wired - held) >> 20 : 0);
	for (unsigned shown = 0; shown < 10 && shown < groups; shown++) {
		unsigned best = shown;
		for (unsigned g = shown + 1; g < groups; g++) {
			if (b2l_census[g].bytes > b2l_census[best].bytes) {
				best = g;
			}
		}
		struct b2l_census_group t = b2l_census[shown];
		b2l_census[shown] = b2l_census[best];
		b2l_census[best] = t;
		uint64_t ns = 0;
		absolutetime_to_nanoseconds(now - b2l_census[shown].oldest, &ns);
		IOLog("B2L SURF CENSUS: %s %ux%u fmt 0x%x: %u surfaces, %llu MB, %u in use, %u imported by the GPU, oldest %llu s; "
		    "%u held by who made them, %u by others%s%s\n",
		    b2l_census[shown].creator[0] ? b2l_census[shown].creator : "?", b2l_census[shown].width,
		    b2l_census[shown].height, b2l_census[shown].format, b2l_census[shown].count,
		    b2l_census[shown].bytes >> 20, b2l_census[shown].used, b2l_census[shown].imported, ns / 1000000000ull,
		    b2l_census[shown].own, b2l_census[shown].others, b2l_census[shown].others ? ", " : "", b2l_census[shown].other);
	}
	OSCompareAndSwap(1, 0, &b2l_census_busy);
}

B2LSurface *
b2l_surface_copy(uint32_t id)
{
	B2LSurface *s = NULL;
	if (id == 0 || id >= B2L_SURFACE_MAX_ID || b2l_surface_lock == NULL) {
		return NULL;
	}
	IOLockLock(b2l_surface_lock);
	s = b2l_surface_table[id];
	if (s != NULL) {
		s->retain();
	}
	IOLockUnlock(b2l_surface_lock);
	return s;
}

uint32_t
b2l_surface_current_seed(B2LSurface *s)
{
	return *b2l_surface_seed(s);
}

extern "C" bool b2l_fb_page_size(uint32_t width, uint32_t height);      /* B2LPages.h */
extern "C" IOBufferMemoryDescriptor *b2l_fb_page_memory(uint32_t bytes);
extern "C" void flush_dcache64(addr64_t addr, unsigned count, int phys);

/*
 * Round 136: a client's surface as a frame the video codec block decodes into (bsd/dev/b2l_mfc_dec.c). The block has
 * address tables of its own (bsd/dev/mfc/b2l_sysmmu.h), so any surface of two planes will do, whatever pages it has.
 * The surface is retained and its memory wired until b2l_mfc_frame_done(). Its caches are the caller's affair.
 */
extern "C" int
b2l_mfc_frame(uint32_t surface, struct b2l_mfc_frame *frame)
{
	B2LSurface *s = b2l_surface_copy(surface);
	if (s == NULL) {
		return ENOENT;
	}
	IOBufferMemoryDescriptor *memory = OSDynamicCast(IOBufferMemoryDescriptor, s->memory);
	if (memory == NULL || s->planeCount != 2 || memory->getLength() < s->allocSize) {
		s->release();
		return EINVAL;
	}
	const struct b2l_surface_plane *y = &s->planes[0], *uv = &s->planes[1];
	/* the planes one after the other, each inside the surface: a frame's room is what lies between a plane's start and the next thing */
	if (y->offset >= uv->offset || uv->offset >= s->allocSize) {
		s->release();
		return EINVAL;
	}
	if (memory->prepare() != kIOReturnSuccess) {
		s->release();
		return ENOMEM;
	}
	bzero(frame, sizeof(*frame));
	frame->hold = s;                /* b2l_surface_copy's reference */
	frame->descriptor = memory;
	frame->memory = (uint8_t *)memory->getBytesNoCopy();
	frame->bytes = s->allocSize;
	frame->y_offset = y->offset;
	frame->uv_offset = uv->offset;
	frame->y_room = uv->offset - y->offset;
	frame->uv_room = s->allocSize - uv->offset;
	frame->y_stride = y->bytesPerRow;
	frame->uv_stride = uv->bytesPerRow;
	frame->width = s->width;
	frame->height = s->height;
	frame->format = s->pixelFormat;
	return 0;
}

/* the block wrote a picture: the seed moves, as after a CPU lock for writing, and whoever keeps a copy by it makes a new one */
extern "C" void
b2l_mfc_frame_written(void *hold)
{
	OSIncrementAtomic((volatile SInt32 *)b2l_surface_seed((B2LSurface *)hold));
}

extern "C" void
b2l_mfc_frame_done(void *hold)
{
	B2LSurface *s = (B2LSurface *)hold;
	s->memory->complete();
	s->release();
}

extern "C" void *
b2l_mfc_memory(uint32_t bytes, uint8_t **memory)
{
	IOBufferMemoryDescriptor *m = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task,
	    kIODirectionInOut | kIOMemoryKernelUserShared, round_page(bytes), page_size);
	if (m == NULL) {
		return NULL;
	}
	if (m->prepare() != kIOReturnSuccess) {
		m->release();
		return NULL;
	}
	*memory = (uint8_t *)m->getBytesNoCopy();       /* zeroed by IOKit */
	return m;
}

extern "C" void
b2l_mfc_memory_free(void *descriptor)
{
	IOMemoryDescriptor *m = (IOMemoryDescriptor *)descriptor;
	m->complete();
	m->release();
}

extern "C" uint64_t
b2l_mfc_memory_pa(void *descriptor, uint32_t at)
{
	IOByteCount length = 0;
	return ((IOMemoryDescriptor *)descriptor)->getPhysicalSegment(at, &length, kIOMemoryMapperNone);
}

/*
 * Boot 57: the GPU driver cleaned every imported surface whole after every
 * job: 1.3 s of every 500 jobs against 70-130 ms of GPU work (24 MB a job,
 * the two display buffers). Now it only marks them, and a CPU reader drops
 * the stale lines before it reads (clean + invalidate, once per GPU write).
 */
void
b2l_surface_gpu_wrote(B2LSurface *s)
{
	OSAddAtomic(1, (volatile SInt32 *)&s->gpuWrites);
}

/*
 * Round 144: the lines are dropped before it is said that they are. A mark
 * was taken off first, and a second reader that came while the first was
 * still at it (a screen's worth takes a millisecond) found nothing to do and
 * read the old lines. Now it drops them too.
 */
void
b2l_surface_cpu_access(B2LSurface *s)
{
	if (s == NULL) {
		return;
	}
	const UInt32 wrote = __atomic_load_n(&s->gpuWrites, __ATOMIC_ACQUIRE);
	UInt32 dropped = __atomic_load_n(&s->gpuDropped, __ATOMIC_ACQUIRE);
	if (wrote == dropped) {
		return;
	}
	uintptr_t address = s->kernelAddress();
	if (address == 0) {
		return;
	}
	flush_dcache64((addr64_t)address, s->usedBytes, FALSE);
	/* Never back: whoever began after a later job says more than this. */
	while ((SInt32)(wrote - dropped) > 0 && !OSCompareAndSwap(dropped, wrote, &s->gpuDropped)) {
		dropped = __atomic_load_n(&s->gpuDropped, __ATOMIC_ACQUIRE);
	}
}

/* The table lock; the framebuffer may publish a surface before the root starts. */
static void
b2l_surface_init_lock(void)
{
	if (b2l_surface_lock == NULL) {
		IOLock *lock = IOLockAlloc();
		if (!OSCompareAndSwapPtr(NULL, lock, &b2l_surface_lock)) {
			IOLockFree(lock);
		}
	}
}

static B2LSurface *
b2l_surface_alloc(void)
{
	b2l_surface_init_lock();
	B2LSurface *s = OSTypeAlloc(B2LSurface);
	if (s == NULL || !s->init()) {
		OSSafeReleaseNULL(s);
		return NULL;
	}
	s->state = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task,
	    kIODirectionInOut | kIOMemoryKernelUserShared, page_size, page_size);
	if (s->state == NULL) {
		s->release();
		return NULL;
	}
	bzero(s->state->getBytesNoCopy(), page_size);
	return s;
}

static bool
b2l_surface_publish(B2LSurface *s)
{
	bool ok;
	IOLockLock(b2l_surface_lock);
	ok = b2l_surface_insert_locked(s);
	IOLockUnlock(b2l_surface_lock);
	return ok;
}

B2LSurface *
b2l_surface_create_physical(uint64_t phys, uint32_t width, uint32_t height,
    uint32_t bytesPerRow, uint32_t pixelFormat)
{
	B2LSurface *s = b2l_surface_alloc();
	if (s == NULL) {
		return NULL;
	}
	s->width = width;
	s->height = height;
	s->bytesPerRow = bytesPerRow;
	s->bytesPerElement = 4;
	s->elementWidth = s->elementHeight = 1;
	s->pixelFormat = pixelFormat;
	s->usedBytes = bytesPerRow * height;
	s->allocSize = (uint32_t)round_page(bytesPerRow * height);
	s->memory = IOMemoryDescriptor::withPhysicalAddress(phys, s->allocSize, kIODirectionInOut);
	s->mapCache = kIOMapWriteCombineCache;
	if (s->memory == NULL || !b2l_surface_publish(s)) {
		s->release();
		return NULL;
	}
	return s;
}

mach_port_name_t
b2l_surface_port_in_task(B2LSurface *s, task_t task)
{
	mach_port_name_t name = 0;
	IOUserClient::copyPortNameForObjectInTask(task, s, &name);
	return name;
}

static uint32_t
b2l_dict_u32(OSDictionary *dict, const char *key, uint32_t def)
{
	OSNumber *n = OSDynamicCast(OSNumber, dict->getObject(key));
	return n != NULL ? n->unsigned32BitValue() : def;
}

static uint32_t
b2l_div_up(uint32_t a, uint32_t b)
{
	return b > 1 ? (a + b - 1) / b : a;
}

static uint32_t
b2l_row_bytes(uint32_t width, uint32_t ew, uint32_t bpe)
{
	uint64_t row = (uint64_t)b2l_div_up(width, ew) * bpe;
	return (uint32_t)((row + B2L_SURFACE_ROW_ALIGN - 1) & ~(uint64_t)(B2L_SURFACE_ROW_ALIGN - 1));
}

/*
 * Round 148: a plane's extended pixels, the room round a picture that a decoder writes and nobody shows. Pictures are
 * coded in whole blocks, so a 240x312 thumbnail is decoded as 240x320; who makes the buffer says so with four numbers in
 * the plane's description, and another process reads them back from the plane's record. They were dropped here, so
 * videocodecd's decoder found "0/0 edge" and refused (boots 153 and 154, thirty times each: "Pixel buffer needs to be at
 * least 240x320, but got 240x312"), and every HEIC with a side that is no multiple of its block stayed empty: the
 * wallpapers' thumbnails, a photo cut to size.
 *
 * The numbers are the maker's and a process with more rights writes by them: they are passed on only when the whole
 * extended plane lies in its rows and in the surface's memory, else the plane has none, as before. All in 64 bits from
 * numbers of 32. Returns where the extended plane ends, counted from the start of the memory, or 0.
 * (Found in Scion's kernel, 24 December 2026, MIT-0; where the numbers lie read from iOS 27.2.1's own library.)
 */
static uint64_t
b2l_surface_extend(struct b2l_surface_plane *p, OSDictionary *from, uint64_t alloc)
{
	const uint64_t right = b2l_dict_u32(from, "IOSurfacePlaneExtendedPixelsOnRight", 0);
	const uint64_t below = b2l_dict_u32(from, "IOSurfacePlaneExtendedPixelsOnBottom", 0);
	const uint64_t left = b2l_dict_u32(from, "IOSurfacePlaneExtendedPixelsOnLeft", 0);
	const uint64_t above = b2l_dict_u32(from, "IOSurfacePlaneExtendedPixelsOnTop", 0);
	const uint64_t ew = p->elementWidth, eh = p->elementHeight, row = p->bytesPerRow;
	const uint64_t before = (left + ew - 1) / ew * p->bytesPerElement;
	const uint64_t after = (p->width + right + ew - 1) / ew * p->bytesPerElement;
	const uint64_t rowsAbove = (above + eh - 1) / eh, rows = (p->height + below + eh - 1) / eh;

	bzero(p->extended, sizeof(p->extended));
	if ((right | below | left | above) == 0 || row == 0 || rows == 0 || before + after > row ||
	    rowsAbove * row + before > p->offset || p->offset + (rows - 1) * row + after > alloc) {
		return 0;
	}
	p->extended[0] = (uint32_t)right;
	p->extended[1] = (uint32_t)below;
	p->extended[2] = (uint32_t)left;
	p->extended[3] = (uint32_t)above;
	return p->offset + (rows - 1) * row + after;
}

/* Geometry from the creation properties (IOSurface.h keys). */
static IOReturn
b2l_surface_layout(B2LSurface *s, OSDictionary *props)
{
	uint64_t end;

	s->width = b2l_dict_u32(props, "IOSurfaceWidth", 0);
	s->height = b2l_dict_u32(props, "IOSurfaceHeight", 0);
	s->bytesPerElement = (uint16_t)b2l_dict_u32(props, "IOSurfaceBytesPerElement", 4);
	s->elementWidth = (uint8_t)b2l_dict_u32(props, "IOSurfaceElementWidth", 1);
	s->elementHeight = (uint8_t)b2l_dict_u32(props, "IOSurfaceElementHeight", 1);
	s->pixelFormat = b2l_dict_u32(props, "IOSurfacePixelFormat", 0);
	s->cacheMode = b2l_dict_u32(props, "IOSurfaceCacheMode", 0);
	s->offset = b2l_dict_u32(props, "IOSurfaceOffset", 0);
	/*
	 * One row of numbers is no picture: CoreML puts its models' tables in such (assistant_cdmd, boot 157: 21504 bytes, refused
	 * eighteen times). It may be as long as a surface may be large; the GPU's textures have their own limit where they are made.
	 */
	const bool row = s->height == 1 && s->elementWidth == 1 && s->elementHeight == 1 && props->getObject("IOSurfacePlaneInfo") == NULL &&
	    (uint64_t)s->width * s->bytesPerElement <= B2L_SURFACE_MAX_ALLOC;
	if ((s->width > B2L_SURFACE_MAX_DIM && !row) || s->height > B2L_SURFACE_MAX_DIM ||
	    s->bytesPerElement > 64 || s->elementWidth == 0 || s->elementHeight == 0) {
		return kIOReturnBadArgument;
	}
	s->bytesPerRow = b2l_dict_u32(props, "IOSurfaceBytesPerRow",
	    b2l_row_bytes(s->width, s->elementWidth, s->bytesPerElement));
	if (s->bytesPerRow < (uint64_t)b2l_div_up(s->width, s->elementWidth) * s->bytesPerElement) {
		return kIOReturnBadArgument;
	}
	end = (uint64_t)s->offset + (uint64_t)s->bytesPerRow * b2l_div_up(s->height, s->elementHeight);

	OSArray *planes = OSDynamicCast(OSArray, props->getObject("IOSurfacePlaneInfo"));
	s->planeCount = 0;
	if (planes != NULL) {
		uint64_t next = s->offset;
		if (planes->getCount() > B2L_SURFACE_MAX_PLANES) {
			return kIOReturnBadArgument;
		}
		for (unsigned int i = 0; i < planes->getCount(); i++) {
			OSDictionary *pd = OSDynamicCast(OSDictionary, planes->getObject(i));
			struct b2l_surface_plane *p = &s->planes[i];
			if (pd == NULL) {
				return kIOReturnBadArgument;
			}
			p->width = b2l_dict_u32(pd, "IOSurfacePlaneWidth", s->width);
			p->height = b2l_dict_u32(pd, "IOSurfacePlaneHeight", s->height);
			p->bytesPerElement = (uint16_t)b2l_dict_u32(pd, "IOSurfacePlaneBytesPerElement", 1);
			p->elementWidth = (uint8_t)b2l_dict_u32(pd, "IOSurfacePlaneElementWidth", 1);
			p->elementHeight = (uint8_t)b2l_dict_u32(pd, "IOSurfacePlaneElementHeight", 1);
			if (p->width > B2L_SURFACE_MAX_DIM || p->height > B2L_SURFACE_MAX_DIM ||
			    p->bytesPerElement > 64 || p->elementWidth == 0 || p->elementHeight == 0) {
				return kIOReturnBadArgument;
			}
			p->bytesPerRow = b2l_dict_u32(pd, "IOSurfacePlaneBytesPerRow",
			    b2l_row_bytes(p->width, p->elementWidth, p->bytesPerElement));
			p->offset = b2l_dict_u32(pd, "IOSurfacePlaneOffset", (uint32_t)next);
			p->size = b2l_dict_u32(pd, "IOSurfacePlaneSize",
			    p->bytesPerRow * b2l_div_up(p->height, p->elementHeight));
			next = round_page((uint64_t)p->offset + p->size);
			if ((uint64_t)p->offset + p->size > end) {
				end = (uint64_t)p->offset + p->size;
			}
		}
		s->planeCount = planes->getCount();
	}

	uint64_t alloc = b2l_dict_u32(props, "IOSurfaceAllocSize", 0);
	if (alloc < end) {
		alloc = end;
	}
	alloc = round_page(alloc);
	if (alloc == 0 || alloc > B2L_SURFACE_MAX_ALLOC) {
		return kIOReturnNoMemory;
	}
	s->allocSize = (uint32_t)alloc;
	for (uint32_t i = 0; i < s->planeCount; i++) {
		uint64_t extended = b2l_surface_extend(&s->planes[i], (OSDictionary *)planes->getObject(i), alloc);
		if (extended > end) {
			end = extended;         /* a decoder writes there too */
		}
	}
	s->usedBytes = (uint32_t)end;   /* alloc is not smaller */
	return kIOReturnSuccess;
}

/*
 * Round 130 (boot 130): YouTube in Safari shows its video at 144p and a black
 * rectangle with sound at anything larger, and no line of that boot says what
 * the larger frames are. The pixel formats surfaces are made with, each said
 * the first time and again when one four times as large as any before comes:
 * a small video and a large one of the same format are two lines, a format
 * only the large one has is its own. Two creations at once may say a line
 * twice or miss one; nothing else depends on the table.
 * Round 131: a surface that was not made is said too, but eight times a
 * format at most (a caller that asks again and again would be the whole log),
 * and its size is no measure for the ones that are made.
 */
static void
b2l_surface_census(const B2LSurface *s, IOReturn ret)
{
	static struct {
		volatile UInt32 format;
		UInt32 count, made, refused;
		uint64_t area;
	} seen[32];
	const UInt32 format = s->pixelFormat != 0 ? s->pixelFormat : 1;
	const uint64_t area = (uint64_t)s->width * s->height;

	for (unsigned i = 0; i < 32; i++) {
		if (seen[i].format == 0 && !OSCompareAndSwap(0, format, &seen[i].format) && seen[i].format != format) {
			continue;
		}
		if (seen[i].format != format) {
			continue;
		}
		UInt32 count = ++seen[i].count, refused = 0;
		if (ret != kIOReturnSuccess) {
			if ((refused = ++seen[i].refused) > 8) {
				return;
			}
		} else if (seen[i].made++ != 0 && (area == 0 || area < seen[i].area * 4)) {
			return;
		} else if (area > seen[i].area) {
			seen[i].area = area;
		}
		char name[5];
		for (unsigned c = 0; c < 4; c++) {
			char ch = (char)(s->pixelFormat >> (24 - 8 * c));
			name[c] = (ch >= 0x20 && ch < 0x7f) ? ch : '.';
		}
		name[4] = 0;
		b2l_diag_record("B2L SURF FORMAT: '%s' (0x%08x) %ux%u, %u planes, %u bytes a row, %u KiB, by %s[%d]; "
		    "%u of this format so far%s\n", name, s->pixelFormat, s->width, s->height, s->planeCount,
		    s->bytesPerRow, s->allocSize >> 10, s->creator, proc_selfpid(), count,
		    ret == kIOReturnSuccess ? "" : refused < 8 ? ": NOT MADE, its description refused" :
		    ": NOT MADE, its description refused (the eighth of this format: no more are said)");
		return;
	}
}

/* Per-client mapping of one surface. */
class B2LSurfaceRef : public OSObject {
	OSDeclareDefaultStructors(B2LSurfaceRef);

public:
	B2LSurface *surface;
	IOMemoryMap  *data;
	IOMemoryMap  *state;
	struct b2l_surface_clients clients;     /* of this process: b2l_surface_ref.h */
	uint32_t      uses[2];      /* this client's use count per category (0 or 1: iOS only calls on 0 <-> 1) */
	bool          foreign;      /* the client is not of the creator's name (b2l_surface_held) */

	bool init() APPLE_KEXT_OVERRIDE { return OSObject::init(); }
	void free() APPLE_KEXT_OVERRIDE;
};

/*
 * Boot 101: IOSurfaceIsInUse is IOSurfaceClientIsInUse, which answers
 * "*(uint64_t *)(state page + 0x18) != 0". The library keeps each process's
 * own count (and calls traps 0 and 1 only when it goes 0 <-> 1, per
 * category); the shared word is the kernel's: here the processes holding
 * the surface, category 0 in the low half, category 1 in the high half.
 *
 * Round 144: each half is added to where it is. The word was made from the
 * two counts and stored whole, and of two processes that let go at the same
 * moment (only a client's own lock is held here) the one that counted first
 * could store last: "in use" with nobody holding it, for as long as the
 * surface lived, and whoever recycles its surfaces makes a new one each time.
 */
static void
b2l_surface_use_add(B2LSurface *s, unsigned category, int delta)
{
	OSAddAtomic(delta, &s->useCategory[category]);
	OSAddAtomic(delta, &s->useCount);
	if (s->state != NULL) {
		OSAddAtomic(delta, (volatile SInt32 *)((uint8_t *)s->state->getBytesNoCopy() + B2L_SURFACE_STATE_USE) + category);
	}
}

/* Round 159: for the census: a process has mapped a surface. Its reference counts it until it goes. */
static void
b2l_surface_held(B2LSurfaceRef *ref)
{
	B2LSurface *s = ref->surface;
	char name[17] = "";

	proc_selfname(name, sizeof(name));
	ref->foreign = strncmp(name, s->creator, sizeof(name)) != 0;
	OSIncrementAtomic(ref->foreign ? &s->refsOther : &s->refsOwn);
	if (ref->foreign) {
		IOLockLock(b2l_surface_lock);
		strlcpy(s->other, name, sizeof(s->other));
		IOLockUnlock(b2l_surface_lock);
	}
}

OSDefineMetaClassAndStructors(B2LSurfaceRef, OSObject);

void
B2LSurfaceRef::free()
{
	OSSafeReleaseNULL(data);
	OSSafeReleaseNULL(state);
	if (surface != NULL) {
		/* a client that goes holds nothing any more */
		for (unsigned c = 0; c < 2; c++) {
			if (uses[c] != 0) {
				b2l_surface_use_add(surface, c, -(int)uses[c]);
				uses[c] = 0;
			}
		}
		OSDecrementAtomic(foreign ? &surface->refsOther : &surface->refsOwn);
		b2l_surface_put(surface);
		surface->release();
		surface = NULL;
	}
	OSObject::free();
}

/*
 * Round 143 (boot 146): IOSurfaceSharedEvent. SpringBoard asks for a listener
 * of them at its start, Core ML (Siri's own models too) for events and
 * listeners, and each was told "unsupported". Read in iOS 27.2.1's
 * IOSurface.framework:
 *
 *   sel 36  in [options], out [port name, address of the value]
 *   sel 38  in [port name], out [-, address of the value, a number, options]
 *   sel 39  in [port name, listener, event, block, value]: tell the listener
 *           (event, block and value go back to it as they are) at that value
 *   sel 40  asynchronous, no arguments: the caller's own word for the listener
 *           is the third of the reference (kIOAsyncCalloutRefconIndex)
 *   sel 41  in [listener]
 *   trap 6  (port name, value, milliseconds); trap 7 (port name, value)
 *
 * The value is read where it is, without a call, so it lives in memory every
 * process that holds an event has read-only. The port is the event: the kernel
 * object goes when nobody has it any more, in any process.
 */
class B2LSurfaceEvent : public OSObject {
	OSDeclareDefaultStructors(B2LSurfaceEvent);

public:
	volatile uint64_t *word;                /* the value; NULL until it has a slot */
	uint64_t           options, number;
	uint32_t           page, slot;

	bool init() APPLE_KEXT_OVERRIDE { return OSObject::init(); }
	void free() APPLE_KEXT_OVERRIDE;
};

OSDefineMetaClassAndStructors(B2LSurfaceEvent, OSObject);

/* A listener of one client: where to send word. */
struct b2l_event_listener {
	struct b2l_event_listener *next;
	const void        *client;
	uint64_t           key;
	OSAsyncReference64 reference;
};

#define B2L_EVENT_PAGES         8u      /* 16384 events at once, in all */
#define B2L_EVENT_LISTENERS     4096u   /* and as many of these, */
#define B2L_EVENT_NOTES         65536u  /* and of what they wait for */

static IOLock                      *b2l_event_lock;     /* all that follows, and every event's value */
static IOBufferMemoryDescriptor    *b2l_event_pages[B2L_EVENT_PAGES];
static struct b2l_event_slots       b2l_event_used[B2L_EVENT_PAGES];
static struct b2l_event_note       *b2l_event_notes;
static struct b2l_event_listener   *b2l_event_listeners;
static uint32_t                     b2l_event_note_count, b2l_event_listener_count;
static uint64_t                     b2l_event_number;

void
B2LSurfaceEvent::free()
{
	if (word != NULL) {
		IOLockLock(b2l_event_lock);
		struct b2l_event_note *note;
		while ((note = b2l_event_note_of(&b2l_event_notes, NULL, this)) != NULL) {
			b2l_event_note_count--;
			IOFreeType(note, struct b2l_event_note);
		}
		*word = 0;
		b2l_event_slot_give(&b2l_event_used[page], slot);
		word = NULL;
		IOLockUnlock(b2l_event_lock);
	}
	OSObject::free();
}

static B2LSurfaceEvent *
b2l_event_create(uint64_t options)
{
	B2LSurfaceEvent *e = OSTypeAlloc(B2LSurfaceEvent);
	if (e == NULL || !e->init()) {
		OSSafeReleaseNULL(e);
		return NULL;
	}
	e->options = options;
	IOLockLock(b2l_event_lock);
	for (uint32_t p = 0; p < B2L_EVENT_PAGES && e->word == NULL; p++) {
		if (b2l_event_pages[p] == NULL) {
			b2l_event_pages[p] = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task,
			    kIODirectionInOut | kIOMemoryKernelUserShared, round_page(B2L_EVENT_SLOTS * sizeof(uint64_t)),
			    page_size);
			if (b2l_event_pages[p] == NULL) {
				break;
			}
			bzero(b2l_event_pages[p]->getBytesNoCopy(), round_page(B2L_EVENT_SLOTS * sizeof(uint64_t)));
		}
		const uint32_t at = b2l_event_slot_take(&b2l_event_used[p]);
		if (at != B2L_EVENT_NONE) {
			e->page = p;
			e->slot = at;
			e->number = ++b2l_event_number;
			e->word = (volatile uint64_t *)b2l_event_pages[p]->getBytesNoCopy() + at;
			*e->word = 0;
		}
	}
	IOLockUnlock(b2l_event_lock);
	if (e->word == NULL) {
		OSSafeReleaseNULL(e);
	}
	return e;
}

class IOCoreSurfaceRoot : public IOService {
	OSDeclareDefaultStructors(IOCoreSurfaceRoot);

public:
	bool start(IOService *provider) APPLE_KEXT_OVERRIDE;
};

OSDefineMetaClassAndStructors(IOCoreSurfaceRoot, IOService);

bool
IOCoreSurfaceRoot::start(IOService *provider)
{
	if (!IOService::start(provider)) {
		return false;
	}
	b2l_surface_init_lock();
	if (b2l_event_lock == NULL) {
		b2l_event_lock = IOLockAlloc();
	}
	setProperty(kIOUserClientClassKey, "IOSurfaceRootUserClient");
	registerService();
	IOLog("B2L SURF: IOCoreSurfaceRoot registered\n");
	return true;
}

class IOSurfaceRootUserClient : public IOUserClient {
	OSDeclareDefaultStructors(IOSurfaceRootUserClient);

	task_t   fTask;
	IOLock  *fLock;
	OSArray *fRefs;
	IOMemoryMap *fEventMaps[B2L_EVENT_PAGES];       /* the pages of events' values this client can read */

	B2LSurfaceEvent *copyEvent(uint64_t port);
	IOReturn eventAddress(B2LSurfaceEvent *e, uint64_t *address);
	IOReturn eventMethod(uint32_t selector, IOExternalMethodArguments *args);
	void dropListeners(const uint64_t *key);
	static void eventSignal(B2LSurfaceEvent *e, uint64_t value);
	B2LSurfaceRef *findRef(uint32_t id, unsigned int *index);
	IOReturn addRef(B2LSurface *s, B2LSurfaceRef **refOut, bool cachedLookup, bool *counted);
	IOReturn returnSurface(B2LSurface *s, IOExternalMethodArguments *args, bool cachedLookup = false);
	IOReturn create(IOExternalMethodArguments *args);
	IOReturn metadata(uint32_t selector, IOExternalMethodArguments *args);

public:
	bool initWithTask(task_t owningTask, void *securityID, UInt32 type) APPLE_KEXT_OVERRIDE;
	void free() APPLE_KEXT_OVERRIDE;
	IOReturn clientClose(void) APPLE_KEXT_OVERRIDE;
	IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *args,
	    IOExternalMethodDispatch *dispatch, OSObject *target,
	    void *reference) APPLE_KEXT_OVERRIDE;
	IOExternalTrap *getTargetAndTrapForIndex(IOService **targetP, UInt32 index) APPLE_KEXT_OVERRIDE;

	IOReturn trapUseCount(void *id, void *category, void *, void *, void *, void *);
	IOReturn trapUseDown(void *id, void *category, void *, void *, void *, void *);
	IOReturn trapEventWait(void *port, void *value, void *ms, void *, void *, void *);
	IOReturn trapEventSignal(void *port, void *value, void *, void *, void *, void *);
	IOReturn trapRefused(void *, void *, void *, void *, void *, void *);
	IOReturn trapRemoveCVValues(void *id, void *seed, void *, void *, void *, void *);
	IOReturn trapRemoveBulk(void *id, void *mask, void *, void *, void *, void *);
	IOReturn useChange(uint32_t id, uintptr_t category, int delta);
	IOReturn trapLock(void *id, void *options, void *seedOut, void *, void *, void *);
	IOReturn trapUnlock(void *id, void *options, void *seedOut, void *, void *, void *);
	IOReturn trapRelease(void *id, void *, void *, void *, void *, void *);
	IOReturn trapReleaseEnd(void *id, void *, void *, void *, void *, void *);
};

OSDefineMetaClassAndStructors(IOSurfaceRootUserClient, IOUserClient);

/*
 * What has been logged already. Round 144: selectors, those not served and traps had one word between them, 48 bits
 * apart: selector 54 hid trap 6, and a selector that was not served was not named if it had been logged before.
 */
static uint64_t b2l_surf_logged[3][2];

static void
b2l_surf_log_once(const char *what, uint32_t n)
{
	uint64_t *const words = b2l_surf_logged[what[0] == 't' ? 2 : what[0] == 'u' ? 1 : 0];
	if (n >= 128 || (words[n / 64] & (1ULL << (n % 64)))) {
		return;
	}
	words[n / 64] |= 1ULL << (n % 64);
	char name[32];
	proc_selfname(name, sizeof(name));
	IOLog("B2L SURF: %s %s %u\n", name, what, n);
}

bool
IOSurfaceRootUserClient::initWithTask(task_t owningTask, void *securityID, UInt32 type)
{
    b2l_diag_record("B2L SURF OPEN: pid=%d type=%u\n",proc_selfpid(),type);
	if (!IOUserClient::initWithTask(owningTask, securityID, type)) {
		return false;
	}
	setProperty(kIOUserClientDefaultLockingKey,kOSBooleanTrue);
	fTask = owningTask;
	fLock = IOLockAlloc();
	fRefs = OSArray::withCapacity(16);
	return fLock != NULL && fRefs != NULL;
}

void
IOSurfaceRootUserClient::free()
{
	OSSafeReleaseNULL(fRefs);
	dropListeners(NULL);
	for (unsigned int i = 0; i < B2L_EVENT_PAGES; i++) {
		OSSafeReleaseNULL(fEventMaps[i]);
	}
	if (fLock != NULL) {
		IOLockFree(fLock);
		fLock = NULL;
	}
	IOUserClient::free();
}

IOReturn
IOSurfaceRootUserClient::clientClose(void)
{
	IOLockLock(fLock);
	fRefs->flushCollection();
	IOLockUnlock(fLock);
	dropListeners(NULL);
	terminate();
	return kIOReturnSuccess;
}

/* Lock held. */
B2LSurfaceRef *
IOSurfaceRootUserClient::findRef(uint32_t id, unsigned int *index)
{
	for (unsigned int i = 0; i < fRefs->getCount(); i++) {
		B2LSurfaceRef *ref = (B2LSurfaceRef *)fRefs->getObject(i);
		if (ref->surface->id == id && b2l_surface_clients_live(&ref->clients)) {
			if (index != NULL) {
				*index = i;
			}
			return ref;
		}
	}
	return NULL;
}

/*
 * Count one more create/lookup of s by this client, mapping it into the
 * task the first time. Takes over the caller's user count on s.
 */
IOReturn
IOSurfaceRootUserClient::addRef(B2LSurface *s, B2LSurfaceRef **refOut, bool cachedLookup, bool *counted)
{
	*counted = false;
	IOLockLock(fLock);
	B2LSurfaceRef *ref = findRef(s->id, NULL);
	if (ref != NULL && ref->surface == s) {
		if (!cachedLookup) { ref->clients.count++; *counted = true; }
		ref->retain(); /* protect it before dropping the client lock */
		IOLockUnlock(fLock);
		b2l_surface_put(s);
		*refOut = ref;
		return kIOReturnSuccess;
	}
	IOLockUnlock(fLock);

	ref = OSTypeAlloc(B2LSurfaceRef);
	if (ref == NULL || !ref->init()) {
		OSSafeReleaseNULL(ref);
		b2l_surface_put(s);
		return kIOReturnNoMemory;
	}
	s->retain();
	ref->surface = s;
	ref->clients.count = 1;
	ref->clients.going = 0;
	b2l_surface_held(ref);
	ref->data = s->memory->createMappingInTask(fTask, 0, kIOMapAnywhere | s->mapCache);
	ref->state = s->state->createMappingInTask(fTask, 0, kIOMapAnywhere | kIOMapReadOnly);
	if (ref->data == NULL || ref->state == NULL) {
		ref->release();
		return kIOReturnVMError;
	}
	IOLockLock(fLock);
	B2LSurfaceRef *raced = findRef(s->id, NULL);
	if (raced != NULL && raced->surface == s) {
		/* Another thread mapped it meanwhile: use its cached mapping. */
		if (!cachedLookup) { raced->clients.count++; *counted = true; }
		raced->retain();
		IOLockUnlock(fLock);
		ref->release();
		*refOut = raced;
		return kIOReturnSuccess;
	}
	if (!fRefs->setObject(ref)) {
		IOLockUnlock(fLock);
		ref->release();
		return kIOReturnNoMemory;
	}
	*counted = true;
	IOLockUnlock(fLock);
	/* Transfer our retain to returnSurface; fRefs owns its own. */
	*refOut = ref;
	return kIOReturnSuccess;
}

static void
put32(uint8_t *p, uint32_t off, uint32_t v)
{
	memcpy(p + off, &v, 4);
}

static void
put64(uint8_t *p, uint32_t off, uint64_t v)
{
	memcpy(p + off, &v, 8);
}

/*
 * IOSurface.framework's lock result (copied to IOSurfaceClient + 0x70).
 *
 * Planes (boot 58: chronod's 'xf20' surfaces, YUV 4:2:0 10-bit in two
 * planes, were refused, and the clock and calendar icons never drew, in
 * software mode too): the plane count at +0x58, then one 0x98-byte record a
 * plane from +0x88, as iOS 26's IOSurfaceGet*OfPlane read them (client +
 * 0xc8 and client + 0xf8 + plane * 0x98): +0x00 width, +0x08 height, +0x18
 * offset of the plane in the pixels, +0x20 bytes per row, +0x28 size (u64);
 * +0x30 bytes per element (u16), +0x32 element width, +0x33 element height;
 * round 148: +0x88 the extended pixels to the right, below, to the left and
 * above (u32 each, IOSurfaceClientGetExtendedPixelsOfPlane).
 * The other fields describe compression and tiling and stay 0 (linear).
 */
static void
b2l_surface_fill_result(B2LSurface *s, B2LSurfaceRef *ref, uint8_t *out)
{
    bzero(out, B2L_SURFACE_RESULT_SIZE);
    put64(out,0x00,ref->data->getAddress());
    put64(out,0x08,ref->state->getAddress());
    put64(out,0x10,ref->state->getAddress()+B2L_SURFACE_TIMESTAMPS);
    put32(out,0x18,s->id);
    put64(out,0x20,s->allocSize);put64(out,0x28,s->width);
    put64(out,0x30,s->height);put64(out,0x38,s->bytesPerRow);
    put64(out,0x40,s->offset);put32(out,0x48,s->pixelFormat);
    put64(out,0x50,s->allocSize);put32(out,0x58,s->planeCount);
    memcpy(out+0x60,&s->bytesPerElement,2);out[0x62]=s->elementWidth;out[0x63]=s->elementHeight;
    put32(out,0x64,s->cacheMode);put32(out,0x70,s->parentID);
    for (uint32_t i = 0; i < s->planeCount && i < B2L_SURFACE_MAX_PLANES; i++) {
        const struct b2l_surface_plane *p = &s->planes[i];
        uint32_t at = 0x88 + i * 0x98;
        put64(out, at + 0x00, p->width);
        put64(out, at + 0x08, p->height);
        put64(out, at + 0x18, p->offset);
        put64(out, at + 0x20, p->bytesPerRow);
        put64(out, at + 0x28, p->size);
        memcpy(out + at + 0x30, &p->bytesPerElement, 2);
        out[at + 0x32] = p->elementWidth;
        out[at + 0x33] = p->elementHeight;
        memcpy(out + at + 0x88, p->extended, sizeof(p->extended));
    }
}

static IOReturn
b2l_struct_out(IOExternalMethodArguments *args, const void *buf, uint32_t len)
{
	if (args->structureOutputDescriptor != NULL) {
		if (len > args->structureOutputDescriptor->getLength()) {
			return kIOReturnNoSpace;
		}
		if (b2l_descriptor_write(args->structureOutputDescriptor, 0, buf, len) != len) {
			return kIOReturnVMError;
		}
		args->structureOutputDescriptorSize = len;
		return kIOReturnSuccess;
	}
	if (args->structureOutput == NULL || len > args->structureOutputSize) {
		return kIOReturnNoSpace;
	}
	memcpy(args->structureOutput, buf, len);
	args->structureOutputSize = len;
	return kIOReturnSuccess;
}

/* Map s for this client and answer with its lock result. Takes s's user count. */
IOReturn
IOSurfaceRootUserClient::returnSurface(B2LSurface *s, IOExternalMethodArguments *args, bool cachedLookup)
{
	B2LSurfaceRef *ref = NULL;
	bool counted = false;
	IOReturn ret = addRef(s, &ref, cachedLookup, &counted);
	if (ret != kIOReturnSuccess) {
		return ret;
	}
	uint8_t *out = (uint8_t *)IOMallocZeroData(B2L_SURFACE_RESULT_SIZE);
	if (out == NULL) {
		ret = kIOReturnNoMemory;
	} else {
		b2l_surface_fill_result(s, ref, out);
		/* Selector 34 tells the framework to reuse its cached client object.
		 * Its userspace retain does not require another kernel mapping count. */
		if (cachedLookup && !counted) put64(out, 0, UINT64_MAX);
		ret = b2l_struct_out(args, out, B2L_SURFACE_RESULT_SIZE);
		IOFreeData(out, B2L_SURFACE_RESULT_SIZE);
	}
	ref->release();
	if (ret != kIOReturnSuccess && counted) {
		/* Undo only the count added by this request, never a cached mapping. Both steps: no client was made that would send the second. */
		if (trapRelease((void *)(uintptr_t)s->id, NULL, NULL, NULL, NULL, NULL) == kIOReturnSuccess) {
			trapReleaseEnd((void *)(uintptr_t)s->id, NULL, NULL, NULL, NULL, NULL);
		}
	}
	return ret;
}

IOReturn
IOSurfaceRootUserClient::create(IOExternalMethodArguments *args)
{
	const char *buf = (const char *)args->structureInput;
	uint32_t len = args->structureInputSize;
	char *copy = NULL;
	IOReturn ret;

	if (args->structureInputDescriptor != NULL) {
		len = (uint32_t)args->structureInputDescriptor->getLength();
		if (len == 0 || len > B2L_SURFACE_MAX_PROPS) {
			return kIOReturnBadArgument;
		}
		copy = (char *)IOMallocData(len);
		if (copy == NULL) {
			return kIOReturnNoMemory;
		}
		if(b2l_descriptor_read(args->structureInputDescriptor, 0,copy,len)!=len){IOFreeData(copy,len);return kIOReturnNoSpace;}
		buf = copy;
	}
	OSObject *obj = (buf != NULL && len > 0 && len <= B2L_SURFACE_MAX_PROPS) ? OSUnserializeXML(buf, len) : NULL;
	if (copy != NULL) {
		IOFreeData(copy, len);
	}
	OSDictionary *props = OSDynamicCast(OSDictionary, obj);
	if (props == NULL) {
		OSSafeReleaseNULL(obj);
		IOLog("B2L SURF: create: bad property dictionary (%u bytes)\n", len);
		return kIOReturnBadArgument;
	}

	B2LSurface *s = b2l_surface_alloc();
	if (s == NULL) {
		props->release();
		return kIOReturnNoMemory;
	}
	s->parentID = args->scalarInputCount > 0 ? (uint32_t)args->scalarInput[0] : 0;
	proc_selfname(s->creator, sizeof(s->creator));
	s->born = mach_absolute_time();
	ret = b2l_surface_layout(s, props);  /* planes too: their records are in the lock result */
	b2l_surface_census(s, ret);
	if (ret == kIOReturnSuccess) {
		IOBufferMemoryDescriptor *mem = NULL;
		if ((uint64_t)OSAddAtomic64(s->allocSize, (volatile SInt64 *)&b2l_surface_wired) +
		    s->allocSize <= B2L_SURFACE_WIRED_MAX) {
			/* Panel-sized BGRA surfaces get contiguous memory under 4 GB, so the
			 * display controller can scan them out (B2LFramebuffer); the first
			 * few only, and an ordinary allocation if that fails. Round 176: the
			 * window server's own pages, whatever the size it draws in (B2LPages.h). Round 177: for these there are pieces put
			 * by. It has other surfaces of this size, by other names, that never go to the panel: those do not take one away. */
			static int scanout_candidates;
			if (s->pixelFormat == 0x42475241 /* 'BGRA', as B2LFramebuffer */ && s->bytesPerElement == 4 && s->planeCount == 0 &&
			    strcmp(s->creator, "backboardd") == 0 && b2l_fb_page_size(s->width, s->height) &&
			    OSIncrementAtomic(&scanout_candidates) < 12) {
				const uint64_t asked = mach_absolute_time();
				OSString *const name = OSDynamicCast(OSString, props->getObject("IOSurfaceName"));
				if (name == NULL || name->isEqualTo("CA Framebuffer")) {
					mem = b2l_fb_page_memory(s->allocSize);
				}
				const bool kept = mem != NULL;
				if (mem == NULL) {
					mem = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task,
					    kIODirectionInOut | kIOMemoryKernelUserShared | kIOMemoryPhysicallyContiguous,
					    s->allocSize, 0x00000000FFFFF000ULL);
				}
				uint64_t ns = 0;
				absolutetime_to_nanoseconds(mach_absolute_time() - asked, &ns);
				b2l_diag_record("B2L SURF: the window server's page %d, \"%.24s\", %ux%u, %s after %llu us\n", (int)scanout_candidates,
				    name != NULL ? name->getCStringNoCopy() : "", s->width, s->height, kept ? "in a piece put by" :
				    mem != NULL ? "in one piece" : "NOT to be had in one piece", ns / 1000);
			}
			if (mem == NULL) {
				mem = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task,
				    kIODirectionInOut | kIOMemoryKernelUserShared, s->allocSize, page_size);
			}
		}
		if (mem == NULL) {
			OSAddAtomic64(-(SInt64)s->allocSize, (volatile SInt64 *)&b2l_surface_wired);
			ret = kIOReturnNoMemory;
			static volatile SInt32 refused;
			const SInt32 n = OSIncrementAtomic(&refused) + 1;
			if (n == 1 || n % 100 == 0) {
				char why[64];
				snprintf(why, sizeof(why), "%s's %ux%u refused, %d so far", s->creator, s->width, s->height, (int)n);
				b2l_surface_census(why);
			}
		} else {
			s->memory = mem;        /* (both kinds of memory above come zeroed: IOKit asks for it) */
			static volatile SInt64 next_mark = 384ll << 20;
			const SInt64 mark = next_mark;
			if ((SInt64)b2l_surface_wired >= mark && OSCompareAndSwap64((UInt64)mark, (UInt64)(mark + (128ll << 20)),
			    (volatile UInt64 *)&next_mark)) {
				char why[48];
				snprintf(why, sizeof(why), "past %lld MB", (long long)(mark >> 20));
				b2l_surface_census(why);
			}
			s->mapCache = kIOMapDefaultCache;
			if (!b2l_surface_publish(s)) {
				ret = kIOReturnNoResources;
			}
		}
	}
	if (ret != kIOReturnSuccess || b2l_surface_creates_logged < 64) {
		char name[32];
		proc_selfname(name, sizeof(name));
		b2l_surface_creates_logged++;
		IOLog("B2L SURF: %s create id %u %ux%u fmt 0x%x bpe %u bpr %u planes %u size %u keys %u -> 0x%x\n",
		    name, s->id, s->width, s->height, s->pixelFormat, s->bytesPerElement,
		    s->bytesPerRow, s->planeCount, s->allocSize, props->getCount(), ret);
	}
	props->release();
	if (ret != kIOReturnSuccess) {
		s->release();
		return ret;
	}
	ret = returnSurface(s, args);   /* takes the creator's user count */
	s->release();
	return ret;
}

IOReturn
IOSurfaceRootUserClient::externalMethod(uint32_t selector, IOExternalMethodArguments *args,
    __unused IOExternalMethodDispatch *dispatch, __unused OSObject *target,
    __unused void *reference)
{
	if(!args || (args->scalarInputCount && !args->scalarInput))return kIOReturnBadArgument;
    uint64_t arg0 = args->scalarInputCount > 0 ? args->scalarInput[0] : 0;

	switch (selector) {
	case kB2LSurfaceLimits: {
		if (args->scalarInputCount != 0 || args->scalarOutputCount != 0 ||
		    args->structureInputSize != 0 || args->structureInputDescriptor != NULL) {
			return kIOReturnBadArgument;
		}
		uint8_t limits[0x28] = { 0 };
		put32(limits, 0x0, B2L_SURFACE_ROW_ALIGN - 1);
		put32(limits, 0x4, B2L_SURFACE_ROW_ALIGN - 1);
		/* iOS 26 IOSurfaceClientGetPropertyMaximum reads these u64 fields.
		 * CI::SWContext caches the width as its input/output/texture limit;
		 * zero rejects every nonempty image. Keep the advertised dimensions
		 * tied to layout validation, with the existing per-allocation ceiling
		 * as the largest possible single row. Aggregate wiring is unchanged. */
		put64(limits, 0x08, B2L_SURFACE_MAX_ALLOC);
		put64(limits, 0x10, B2L_SURFACE_MAX_DIM);
		put64(limits, 0x18, B2L_SURFACE_MAX_DIM);
		limits[0x22] = 1;
		IOReturn result = b2l_struct_out(args, limits, sizeof(limits));
		static unsigned logged;
		if (result == kIOReturnSuccess &&
		    __atomic_fetch_add(&logged, 1, __ATOMIC_RELAXED) == 0) {
			b2l_diag_record("B2L SURF LIMITS: width=%u height=%u row=%u abi=1\n",
			    B2L_SURFACE_MAX_DIM, B2L_SURFACE_MAX_DIM, B2L_SURFACE_MAX_ALLOC);
		}
		return result;
	}
	case kB2LSurfaceSetYCbCrMatrix:
	case kB2LSurfaceSetValue:
	case kB2LSurfaceCopyValues:
	case kB2LSurfaceRemoveValue:
	case kB2LSurfaceSetBulkAttachments:
		return metadata(selector, args);
	case kB2LSurfaceCreate:
		return create(args);
	case kB2LSurfaceEventCreate:
	case kB2LSurfaceEventInfo:
	case kB2LSurfaceEventNotify:
	case kB2LSurfaceListenerAdd:
	case kB2LSurfaceListenerRemove:
		b2l_surf_log_once("sel", selector);
		return eventMethod(selector, args);
	case kB2LSurfaceDetachModeCode: {
		/*
		 * Round 126 (boot 126: backboardd asked for it and was refused). Read in
		 * iOS 27.2.1's own kernel (xnu-13432.42.3) and in its IOSurface.framework:
		 * in [id, mask, value, time]. The surface's second shared block (the one
		 * the lock result gives at +0x10, here the state page's timestamps) has a
		 * 64-bit "detach mode code" at +0x28, which Core Animation keeps and
		 * IOSurfaceGetDetachModeCode reads in any process: code = (code & ~mask) |
		 * (value & mask), and a time other than 0 is stored at +0x10. A process
		 * that has the block writable does the same without the kernel.
		 */
		if (args->scalarInputCount != 4 || arg0 > UINT32_MAX) return kIOReturnBadArgument;
		B2LSurface *s = b2l_surface_copy((uint32_t)arg0);
		if (s == NULL) return kIOReturnBadArgument;         /* the real one answers 0xe00002c2 */
		if (s->state != NULL) {
			uint8_t *block = (uint8_t *)s->state->getBytesNoCopy() + B2L_SURFACE_TIMESTAMPS;
			const uint64_t mask = args->scalarInput[1], value = args->scalarInput[2], when = args->scalarInput[3];
			volatile uint64_t *code = (volatile uint64_t *)(block + B2L_SURFACE_DETACH_CODE);
			if (when != 0) {
				__atomic_store_n((volatile uint64_t *)(block + B2L_SURFACE_DETACH_TIME), when, __ATOMIC_RELAXED);
			}
			uint64_t old = __atomic_load_n(code, __ATOMIC_RELAXED);
			while (!__atomic_compare_exchange_n(code, &old, (old & ~mask) | (value & mask), false, __ATOMIC_RELEASE,
			    __ATOMIC_RELAXED)) {
			}
		}
		s->release();
		b2l_surf_log_once("sel", selector);
		return kIOReturnSuccess;
	}
	case kB2LSurfaceSetOwnershipId:
		/*
		 * Round 126 (boot 126: WebKit's GPU process, at the start of a video).
		 * iOS 27's kernel: in [id, the port name of a task identity token, ledger
		 * tag, options]; it moves the surface's memory to that task's footprint,
		 * as 21 does with a task. Handled as 21 below.
		 */
	case kB2LSurfaceSetOwnership: {
		/*
		 * Boot 59: chronod called selector 21 after each create and got
		 * kIOReturnUnsupported. IOSurfaceSetOwnershipIdentity: in [id, task
		 * identity token, ledger tag, options], nothing out; it moves the
		 * surface's memory to another task's footprint. Nothing here
		 * accounts surface memory per task, so a known surface is accepted.
		 */
		if (args->scalarInputCount != 4 || arg0 > UINT32_MAX) return kIOReturnBadArgument;
		B2LSurface *s = b2l_surface_copy((uint32_t)arg0);
		if (s == NULL) return kIOReturnNotFound;
		s->release();
		b2l_surf_log_once("sel", selector);
		return kIOReturnSuccess;
	}
	case kB2LSurfaceSetCVBridgedKeys:
		/*
		 * Boot 58: chronod called selector 54 and got kIOReturnUnsupported.
		 * IOSurface.framework sends it once a process: a 12-byte header and
		 * serialized data naming the CoreVideo attachment keys the kernel
		 * should carry as surface values ("kIOSurfaceMethodSetCoreVideoBridgedKeys
		 * failed" is all it does on error). Attachments here are kept as
		 * values already (selectors 9, 10, 27); round 122 keeps the list for
		 * trap 8, which forgets those values.
		 */
		if (args->scalarInputCount != 0 ||
		    (args->structureInputDescriptor == NULL && args->structureInputSize == 0) ||
		    (args->structureInputDescriptor != NULL ? args->structureInputDescriptor->getLength() :
		    args->structureInputSize) > B2L_SURFACE_MAX_PROPS) {
			return kIOReturnBadArgument;
		}
		b2l_surface_learn_cv_keys(args);
		b2l_surf_log_once("sel", selector);
		return kIOReturnSuccess;
	case kB2LSurfaceLookup: {
		B2LSurface *s = b2l_surface_copy((uint32_t)arg0);
		IOReturn ret = kIOReturnNotFound;
		if (s != NULL) {
			ret = b2l_surface_get(s) ? returnSurface(s, args) : kIOReturnNotFound;
			s->release();
		}
		b2l_surf_log_once("sel", selector);
		return ret;
	}
	case kB2LSurfaceLookupFromPort: {
		OSObject *obj = NULL;
		IOReturn ret = IOUserClient::copyObjectForPortNameInTask(fTask, (mach_port_name_t)arg0, &obj);
		B2LSurface *s = OSDynamicCast(B2LSurface, obj);
		if (ret == kIOReturnSuccess) {
			ret = (s != NULL && b2l_surface_get(s)) ? returnSurface(s, args, true) : kIOReturnBadArgument;
		}
		OSSafeReleaseNULL(obj);
		b2l_surf_log_once("sel", selector);
		return ret;
	}
	case kB2LSurfaceSetPurgeable: {
		/* IOSurfaceClientSetPurgeable: in [id, new state], out [old state]. */
		if (args->scalarInputCount != 2 || args->scalarOutputCount < 1) return kIOReturnBadArgument;
		B2LSurface *s = b2l_surface_copy((uint32_t)arg0);
		if (s == NULL) return kIOReturnNotFound;
		uint64_t old = 0;
		IOReturn ret = b2l_surface_purgeable(&s->purgeState, args->scalarInput[1], &old) == 0 ?
		    kIOReturnSuccess : kIOReturnBadArgument;
		static uint32_t unknown;
		if (ret != kIOReturnSuccess && OSIncrementAtomic((SInt32 *)&unknown) < 4) {
			IOLog("B2L SURF: a surface is to become 0x%llx, which is no state known here\n", args->scalarInput[1]);
		}
		if (ret == kIOReturnSuccess) {
			args->scalarOutput[0] = old;
			args->scalarOutputCount = 1;
		}
		s->release();
		b2l_surf_log_once("sel", selector);
		return ret;
	}
	case kB2LSurfaceCreatePort: {
		B2LSurface *s = b2l_surface_copy((uint32_t)arg0);
		if (s == NULL || args->scalarOutputCount < 1) {
			OSSafeReleaseNULL(s);
			return kIOReturnNotFound;
		}
		args->scalarOutput[0] = b2l_surface_port_in_task(s, fTask);
		args->scalarOutputCount = 1;
		s->release();
		b2l_surf_log_once("sel", selector);
		return kIOReturnSuccess;
	}
	case kB2LSurfaceQueryTransactions: {
		/*
		 * Round 122 (boot 121): backboardd asked this 5100 times in one
		 * evening, and each refusal cost it a fault in the log. In: the
		 * surface, the caller's buffer and how many entries it holds, two
		 * options; out: entries written, the whole list's length, the
		 * selected ones. The list holds the shared events a surface's readers
		 * wait for; nothing can append one here, so it is always empty.
		 */
		if (args->scalarInputCount != 5 || args->scalarOutputCount < 3 || arg0 > UINT32_MAX) return kIOReturnBadArgument;
		B2LSurface *s = b2l_surface_copy((uint32_t)arg0);
		if (s == NULL) return kIOReturnNotFound;
		s->release();
		for (unsigned int i = 0; i < 3; i++) args->scalarOutput[i] = 0;
		args->scalarOutputCount = 3;
		b2l_surf_log_once("sel", selector);
		return kIOReturnSuccess;
	}
    default:
        b2l_surf_log_once("unsupported",selector);
        {
            /* Round 126 (boot 126): and what was asked, once for each method. The
             * first 64 calls of a boot have their shape in the log (B2L SURF
             * CALL); WebKit's GPU process asked for 44 at the start of a video,
             * seven minutes in, and only the number was left. */
            static uint64_t shaped;
            if (selector < 64 && !(__atomic_fetch_or(&shaped, 1ull << selector, __ATOMIC_RELAXED) & (1ull << selector))) {
                b2l_diag_record("B2L SURF: unsupported %u from pid %d: %u scalars in, %u bytes in, %u scalars out, "
                    "%u bytes out, first scalar 0x%llx\n", selector, proc_selfpid(),
                    args ? args->scalarInputCount : 0, args ? args->structureInputSize : 0,
                    args ? args->scalarOutputCount : 0, args ? args->structureOutputSize : 0,
                    args && args->scalarInputCount ? args->scalarInput[0] : 0ull);
            }
        }
        return kIOReturnUnsupported;
	}
}

/*
 * Boot 100: the use counts were not kept (traps 0 and 1 answered success and
 * did nothing), so every surface looked free to the process that draws it.
 * Core Animation reuses a backing store's buffer that is not in use, and the
 * status bar's clock glitched whenever the Control Center opened or closed.
 * The counts are kept now and logged; how iOS's library reads "in use" is
 * measured by b2l-metal's surface probe in the same boot.
 */
static B2LSurface *b2l_surface_held(IOLock *lock, OSArray *refs, uint32_t id);
static unsigned b2l_surface_use_logs, b2l_surface_unknown_logs;

IOReturn
IOSurfaceRootUserClient::useChange(uint32_t id, uintptr_t category, int delta)
{
	if (category > 1) {
		return kIOReturnBadArgument;    /* the library refuses categories from 2 on as well */
	}
	IOLockLock(fLock);
	B2LSurfaceRef *ref = findRef(id, NULL);
	if (ref == NULL) {
		IOLockUnlock(fLock);
		return kIOReturnNotFound;
	}
	B2LSurface *s = ref->surface;
	bool changed = true;
	if (delta > 0) {
		ref->uses[category]++;
		b2l_surface_use_add(s, (unsigned)category, +1);
	} else if (ref->uses[category] > 0) {
		ref->uses[category]--;
		b2l_surface_use_add(s, (unsigned)category, -1);
	} else {
		changed = false;                /* a decrement this client never made: ignored */
	}
	const int now = (int)s->useCategory[category];
	const uint32_t width = s->width, height = s->height;
	IOLockUnlock(fLock);
	/* (round 136: only the decrements nobody made are said, the first sixteen; the changes that went well filled
	 * sixty lines a boot) */
	static unsigned unmatched;
	if (!changed && unmatched < 16 && ++unmatched) {
		char name[32];
		proc_selfname(name, sizeof(name));
		IOLog("B2L SURF USE: %s %s id %u category %lu: %d holding (%ux%u)%s; %u changes so far\n", name,
		    delta > 0 ? "+1" : "-1", id, (unsigned long)category, now, width, height,
		    changed ? "" : " (a decrement not matched: ignored)", b2l_surface_use_logs + 1);
	}
	b2l_surface_use_logs++;
	return kIOReturnSuccess;
}

IOReturn
IOSurfaceRootUserClient::trapUseCount(void *id, void *category, void *, void *, void *, void *)
{
	return useChange((uint32_t)(uintptr_t)id, (uintptr_t)category, +1);
}

IOReturn
IOSurfaceRootUserClient::trapUseDown(void *id, void *category, void *, void *, void *, void *)
{
	return useChange((uint32_t)(uintptr_t)id, (uintptr_t)category, -1);
}

/*
 * Boot 100: traps nobody knows are said, and refused. Round 143: a trap that is
 * not in the table (from 10 on) has to be refused here: without one, XNU's
 * iokit_user_client_trap answers that all went well. The tenth adds an event to
 * what a surface's readers wait for (IOSurfaceAppendSharedEvent...). Core
 * Animation does it for a Metal drawable shown "on finish": told it went well,
 * it waits for the GPU's driver to signal the event, which b2l-metal does not
 * do; refused, it shows the drawable at once, and the GPU has always finished
 * by then (the commit returns when it has).
 */
IOReturn
IOSurfaceRootUserClient::trapRefused(void *a, void *b, void *c, void *d, void *, void *)
{
	if (b2l_surface_unknown_logs < 8) {
		b2l_surface_unknown_logs++;
		char name[32];
		proc_selfname(name, sizeof(name));
		IOLog("B2L SURF TRAP: %s trap 10 or more, args %#llx %#llx %#llx %#llx: refused\n", name,
		    (unsigned long long)(uintptr_t)a, (unsigned long long)(uintptr_t)b, (unsigned long long)(uintptr_t)c,
		    (unsigned long long)(uintptr_t)d);
	}
	return kIOReturnUnsupported;
}

/* ---- IOSurfaceSharedEvent (see B2LSurfaceEvent) ---- */

/* The event a port of this task is, retained; NULL when it is none. */
B2LSurfaceEvent *
IOSurfaceRootUserClient::copyEvent(uint64_t port)
{
	OSObject *object = NULL;
	if (port == 0 || port >= UINT32_MAX ||
	    IOUserClient::copyObjectForPortNameInTask(fTask, (mach_port_name_t)port, &object) != kIOReturnSuccess) {
		return NULL;
	}
	B2LSurfaceEvent *e = OSDynamicCast(B2LSurfaceEvent, object);
	if (e == NULL) {
		OSSafeReleaseNULL(object);
	}
	return e;
}

/* Where this client reads E's value: its page is mapped the first time, and stays. */
IOReturn
IOSurfaceRootUserClient::eventAddress(B2LSurfaceEvent *e, uint64_t *address)
{
	IOLockLock(fLock);
	if (fEventMaps[e->page] == NULL) {
		fEventMaps[e->page] = b2l_event_pages[e->page]->createMappingInTask(fTask, 0,
		    kIOMapAnywhere | kIOMapReadOnly);
	}
	IOMemoryMap *map = fEventMaps[e->page];
	IOLockUnlock(fLock);
	if (map == NULL) {
		return kIOReturnVMError;
	}
	*address = map->getAddress() + e->slot * sizeof(uint64_t);
	return kIOReturnSuccess;
}

/* A new value: who waits for it wakes up, who left word is told. */
void
IOSurfaceRootUserClient::eventSignal(B2LSurfaceEvent *e, uint64_t value)
{
	IOLockLock(b2l_event_lock);
	if (b2l_event_moves(*e->word, value, e->options)) {
		__atomic_store_n(e->word, value, __ATOMIC_RELEASE);
		struct b2l_event_note *note;
		while ((note = b2l_event_note_due(&b2l_event_notes, e, value)) != NULL) {
			struct b2l_event_listener *l = (struct b2l_event_listener *)note->listener;
			io_user_reference_t said[3] = { note->block, note->object, value };
			b2l_event_note_count--;
			IOFreeType(note, struct b2l_event_note);
			/* (the kernel's own messages are queued, never waited for) */
			sendAsyncResult64(l->reference, kIOReturnSuccess, said, 3);
		}
		IOLockWakeup(b2l_event_lock, e, false);
	}
	IOLockUnlock(b2l_event_lock);
}

/* This client's listener KEY, or all of them, with what they wait for. */
void
IOSurfaceRootUserClient::dropListeners(const uint64_t *key)
{
	if (b2l_event_lock == NULL) {
		return;
	}
	IOLockLock(b2l_event_lock);
	for (struct b2l_event_listener **at = &b2l_event_listeners; *at != NULL;) {
		struct b2l_event_listener *l = *at;
		if (l->client != this || (key != NULL && l->key != *key)) {
			at = &l->next;
			continue;
		}
		*at = l->next;
		b2l_event_listener_count--;
		struct b2l_event_note *note;
		while ((note = b2l_event_note_of(&b2l_event_notes, l, NULL)) != NULL) {
			b2l_event_note_count--;
			IOFreeType(note, struct b2l_event_note);
		}
		releaseAsyncReference64(l->reference);
		IOFreeType(l, struct b2l_event_listener);
	}
	IOLockUnlock(b2l_event_lock);
}

IOReturn
IOSurfaceRootUserClient::eventMethod(uint32_t selector, IOExternalMethodArguments *args)
{
	const uint64_t *in = args->scalarInput;
	if (b2l_event_lock == NULL) {
		return kIOReturnNotReady;
	}
	switch (selector) {
	case kB2LSurfaceEventCreate: {
		if (args->scalarInputCount != 1 || args->scalarOutputCount < 2) return kIOReturnBadArgument;
		B2LSurfaceEvent *e = b2l_event_create(in[0]);
		if (e == NULL) return kIOReturnNoMemory;
		uint64_t address = 0;
		mach_port_name_t name = 0;
		IOReturn ret = eventAddress(e, &address);
		if (ret == kIOReturnSuccess) {
			ret = IOUserClient::copyPortNameForObjectInTask(fTask, e, &name);
			if (ret == kIOReturnSuccess && (name == 0 || name == (mach_port_name_t)-1)) ret = kIOReturnNoResources;
		}
		e->release();                   /* the port holds it now */
		if (ret == kIOReturnSuccess) {
			args->scalarOutput[0] = name;
			args->scalarOutput[1] = address;
			args->scalarOutputCount = 2;
		}
		return ret;
	}
	case kB2LSurfaceEventInfo: {
		if (args->scalarInputCount != 1 || args->scalarOutputCount < 4) return kIOReturnBadArgument;
		B2LSurfaceEvent *e = copyEvent(in[0]);
		if (e == NULL) return kIOReturnBadArgument;
		uint64_t address = 0;
		IOReturn ret = eventAddress(e, &address);
		if (ret == kIOReturnSuccess) {
			args->scalarOutput[0] = in[0];
			args->scalarOutput[1] = address;
			args->scalarOutput[2] = e->number;
			args->scalarOutput[3] = e->options;
			args->scalarOutputCount = 4;
		}
		e->release();
		return ret;
	}
	case kB2LSurfaceEventNotify: {
		if (args->scalarInputCount != 5) return kIOReturnBadArgument;
		B2LSurfaceEvent *e = copyEvent(in[0]);
		if (e == NULL) return kIOReturnBadArgument;
		struct b2l_event_note *note = IOMallocType(struct b2l_event_note);
		IOReturn ret = kIOReturnNotFound;
		IOLockLock(b2l_event_lock);
		for (struct b2l_event_listener *l = b2l_event_listeners; l != NULL; l = l->next) {
			if (l->client != this || l->key != in[1]) continue;
			if (*e->word >= in[4]) {        /* there already */
				io_user_reference_t said[3] = { in[3], in[2], *e->word };
				ret = sendAsyncResult64(l->reference, kIOReturnSuccess, said, 3);
			} else if (b2l_event_note_count >= B2L_EVENT_NOTES) {
				ret = kIOReturnNoResources;
			} else {
				*note = (struct b2l_event_note){ NULL, e, l, in[4], in[2], in[3] };
				b2l_event_note_add(&b2l_event_notes, note);
				b2l_event_note_count++;
				note = NULL;
				ret = kIOReturnSuccess;
			}
			break;
		}
		IOLockUnlock(b2l_event_lock);
		if (note != NULL) IOFreeType(note, struct b2l_event_note);
		e->release();
		return ret;
	}
	case kB2LSurfaceListenerAdd: {
		if (args->asyncWakePort == MACH_PORT_NULL || args->asyncReference == NULL ||
		    args->asyncReferenceCount <= kIOAsyncCalloutRefconIndex) {
			return kIOReturnBadArgument;
		}
		struct b2l_event_listener *l = IOMallocType(struct b2l_event_listener);
		bzero(l, sizeof(*l));
		l->client = this;
		l->key = args->asyncReference[kIOAsyncCalloutRefconIndex];
		for (uint32_t i = 0; i < args->asyncReferenceCount && i < kOSAsyncRef64Count; i++) {
			l->reference[i] = args->asyncReference[i];
		}
		IOLockLock(b2l_event_lock);
		const bool room = b2l_event_listener_count < B2L_EVENT_LISTENERS;
		if (room) {
			l->next = b2l_event_listeners;
			b2l_event_listeners = l;
			b2l_event_listener_count++;
		}
		IOLockUnlock(b2l_event_lock);
		if (!room) IOFreeType(l, struct b2l_event_listener);
		return room ? kIOReturnSuccess : kIOReturnNoResources;
	}
	default:                                /* kB2LSurfaceListenerRemove */
		if (args->scalarInputCount != 1) return kIOReturnBadArgument;
		dropListeners(&in[0]);
		return kIOReturnSuccess;
	}
}

IOReturn
IOSurfaceRootUserClient::trapEventSignal(void *port, void *value, void *, void *, void *, void *)
{
	B2LSurfaceEvent *e = copyEvent((uintptr_t)port);
	if (e == NULL) {
		return kIOReturnBadArgument;
	}
	eventSignal(e, (uint64_t)(uintptr_t)value);
	e->release();
	return kIOReturnSuccess;
}

IOReturn
IOSurfaceRootUserClient::trapEventWait(void *port, void *wanted, void *milliseconds, void *, void *, void *)
{
	const uint64_t value = (uint64_t)(uintptr_t)wanted, ms = (uint64_t)(uintptr_t)milliseconds;
	B2LSurfaceEvent *e = copyEvent((uintptr_t)port);
	if (e == NULL) {
		return kIOReturnBadArgument;
	}
	const uint64_t ns = b2l_event_wait_ns(ms);
	uint64_t span = 0, deadline = 0;
	if (ns != 0) {
		nanoseconds_to_absolutetime(ns, &span);
		clock_absolutetime_interval_to_deadline(span, &deadline);
	}
	IOReturn ret = kIOReturnSuccess;
	IOLockLock(b2l_event_lock);
	while (ret == kIOReturnSuccess && *e->word < value) {
		if (ms == 0) {
			ret = kIOReturnTimeout;
			break;
		}
		const int why = ns != 0 ? IOLockSleepDeadline(b2l_event_lock, e, deadline, THREAD_ABORTSAFE) :
		    IOLockSleep(b2l_event_lock, e, THREAD_ABORTSAFE);
		if (why == THREAD_TIMED_OUT) {
			ret = *e->word < value ? kIOReturnTimeout : kIOReturnSuccess;
			break;
		}
		if (why != THREAD_AWAKENED) {
			ret = kIOReturnAborted;         /* the program is going away */
		}
	}
	IOLockUnlock(b2l_event_lock);
	e->release();
	return ret;
}

static IOReturn
b2l_surface_seed_out(B2LSurface *s, void *seedOut, bool bump)
{
	uint32_t seed = bump ? OSIncrementAtomic((volatile SInt32 *)b2l_surface_seed(s)) + 1 :
	    *b2l_surface_seed(s);
	if (seedOut != NULL && copyout(&seed, (user_addr_t)seedOut, sizeof(seed)) != 0) {
		return kIOReturnBadArgument;
	}
	return kIOReturnSuccess;
}

/* Retained surface this client created or looked up, or NULL. */
static B2LSurface *
b2l_surface_held(IOLock *lock, OSArray *refs, uint32_t id)
{
	B2LSurface *s = NULL;
	IOLockLock(lock);
	for (unsigned int i = 0; i < refs->getCount(); i++) {
		B2LSurfaceRef *ref = (B2LSurfaceRef *)refs->getObject(i);
		if (ref->surface->id == id) {
			s = ref->surface;
			s->retain();
			break;
		}
	}
	IOLockUnlock(lock);
	return s;
}

/* BEGIN B2L SURFACE METADATA: shipped IOSurface.framework selectors 5/9/10/27. */
/* Bound the native deserializer and forbid references to collections: those
 * can form retain cycles. Leaf references from IOCFSerialize remain valid. */
static bool
b2l_surface_serialization_valid(const uint8_t *p, uint32_t size)
{
	if (size < 4 || size > B2L_SURFACE_MAX_PROPS) return false;
	uint32_t signature;
	memcpy(&signature, p, 4);
	if (signature != 0xd3) {
		/* Indexed binary is not emitted by the shipped IOCFSerialize(..., 1). */
		if (p[0] == 0xd4 || p[size - 1] != 0) return false;
		const char *text = (const char *)p;
		if (strnstr(text, "ID=", size) || strnstr(text, "IDREF=", size) ||
		    strnstr(text, "<!DOCTYPE", size) || strnstr(text, "<!ENTITY", size)) return false;
		uint32_t depth = 0;
		for (uint32_t i = 0; i + 1 < size; i++) {
			if (p[i] != '<' || p[i + 1] == '?' || p[i + 1] == '!') continue;
			if (p[i + 1] == '/') { if (depth == 0) return false; depth--; }
			else {
				if (++depth > 32) return false;
				uint32_t j = i + 1;
				while (j < size && p[j] != '>') j++;
				if (j == size) return false;
				/* IDs with whitespace around '=' are references too. */
				for (uint32_t k = i + 1; k + 2 < j; k++) {
					if ((p[k] == ' ' || p[k] == '\t' || p[k] == '\r' || p[k] == '\n') &&
					    p[k + 1] == 'I' && p[k + 2] == 'D') return false;
				}
				if (j > i && p[j - 1] == '/') depth--;
			}
		}
		return depth == 0;
	}
	/* One byte per object, bounded before allocation by the input size. */
	uint8_t *types = (uint8_t *)IOMallocZeroData(size / 4);
	if (types == NULL) return false;
	uint32_t count = 0, pos = 4;
	bool valid = true;
	while (pos < size && valid) {
		if (size - pos < 4 || count >= 4096) { valid = false; break; }
		uint32_t token;
		memcpy(&token, p + pos, 4); pos += 4;
		uint32_t type = (token >> 24) & 0x7f, length = token & 0xffffff;
		uint32_t bytes = 0;
		if (type == 12) { /* reference: never allow a collection target */
			if (length >= count || types[length] <= 3) valid = false;
			continue;
		}
		types[count++] = (uint8_t)type;
		switch (type) {
		case 1: case 2: case 3:
			if (length > 4096) valid = false;
			break;
		case 4:
			if (length != 8 && length != 16 && length != 32 && length != 64 &&
			    length != 31 && length != 63) valid = false;
			bytes = 8; break;
		case 8: case 9: case 10:
			bytes = (length + 3) & ~3u; break;
		case 11:
			if (length > 1) valid = false;
			break;
		default: valid = false; break;
		}
		if (bytes > size - pos) valid = false;
		else pos += bytes;
	}
	IOFreeData(types, size / 4);
	return valid && pos == size;
}

/* Read the descriptor length before narrowing; one owned snapshot is used for
 * validation and parsing, including the direct IOKit input case. */
static IOReturn
b2l_surface_metadata_input(IOExternalMethodArguments *args, uint8_t **copy,
    uint32_t *length)
{
	uint64_t n = args->structureInputDescriptor ?
	    args->structureInputDescriptor->getLength() : args->structureInputSize;
	if (n == 0 || n > B2L_SURFACE_MAX_PROPS + 12) return kIOReturnBadArgument;
	*copy = (uint8_t *)IOMallocData((size_t)n);
	if (*copy == NULL) return kIOReturnNoMemory;
	*length = (uint32_t)n;
	if (args->structureInputDescriptor) {
		if (b2l_descriptor_read(args->structureInputDescriptor, 0, *copy, n) == n) return kIOReturnSuccess;
	} else if (args->structureInput) {
		memcpy(*copy, args->structureInput, n);
		return kIOReturnSuccess;
	}
	IOFreeData(*copy, n); *copy = NULL;
	return kIOReturnBadArgument;
}

struct b2l_surface_attachment_span { uint8_t offset, length; };
static const struct b2l_surface_attachment_span b2l_surface_attachment_spans[] = {
	{0x00,32},{0x20,16},{0x30,8},
	{0x38,1},{0x39,1},{0x3a,1},{0x3b,1},{0x3c,1},{0x3d,1},{0x3e,1},{0x3f,1},
	{0x40,24},{0x58,4},{0x5c,8},{0x64,1},{0x68,8},{0x70,4},
	{0x65,1},{0x66,1},{0x74,12},{0x80,2},{0x82,2}
};

/* Caller holds the surface lock. Validate the whole update before writing. */
static IOReturn
b2l_surface_set_bulk(B2LSurface *s, const uint8_t *input, uint32_t size)
{
	if (size != 160) return kIOReturnBadArgument;
	uint64_t length, mask;
	memcpy(&length, input + 0x88, 8);
	memcpy(&mask, input + 0x90, 8);
	if (length > 132 || (mask & ~0x3fffffULL)) return kIOReturnBadArgument;
	for (unsigned int i = 0; i < 22; i++) {
		const struct b2l_surface_attachment_span *span = &b2l_surface_attachment_spans[i];
		if ((mask & (1ULL << i)) && span->offset + span->length > length)
			return kIOReturnBadArgument;
	}
	uint8_t *state = (uint8_t *)s->state->getBytesNoCopy() + 0x34;
	for (unsigned int i = 0; i < 22; i++) {
		const struct b2l_surface_attachment_span *span = &b2l_surface_attachment_spans[i];
		if (mask & (1ULL << i)) memcpy(state + span->offset, input + span->offset, span->length);
	}
	return kIOReturnSuccess;
}

/* Caller holds the surface lock. */
static void
b2l_surface_clear_bulk(B2LSurface *s, uint64_t mask)
{
	uint8_t *state = (uint8_t *)s->state->getBytesNoCopy() + 0x34;
	for (unsigned int i = 0; i < 22; i++) {
		const struct b2l_surface_attachment_span *span = &b2l_surface_attachment_spans[i];
		if (mask & (1ULL << i)) memset(state + span->offset, 0, span->length);
	}
}

/*
 * Round 122: kIOSurfaceTrapRemoveBulkAttachments, in: the surface and the mask
 * of the attachments to forget. Every widget drawing asked it and was refused,
 * so a surface used again kept the color attachments of its last picture. The
 * library takes an attachment whose bytes are all zero for absent.
 */
IOReturn
IOSurfaceRootUserClient::trapRemoveBulk(void *id, void *mask, void *, void *, void *, void *)
{
	const uint64_t bits = (uint64_t)(uintptr_t)mask;
	if (bits & ~0x3fffffULL) return kIOReturnBadArgument;
	B2LSurface *s = b2l_surface_held(fLock, fRefs, (uint32_t)(uintptr_t)id);
	if (s == NULL) return kIOReturnNotFound;
	IOLockLock(b2l_surface_lock);
	b2l_surface_clear_bulk(s, bits);
	IOLockUnlock(b2l_surface_lock);
	s->release();
	return kIOReturnSuccess;
}

static IOReturn b2l_surface_publish_values(B2LSurface *s, OSDictionary *next, bool ok,
    IOExternalMethodArguments *args);

/* size bytes of text with one NUL, the last; the NUL alone is the empty string. */
static bool
b2l_c_string(const uint8_t *text, uint32_t size)
{
	if (size < 1) return false;
	for (uint32_t i = 0; i + 1 < size; i++) {
		if (text[i] == 0) return false;
	}
	return text[size - 1] == 0;
}

/* Caller holds the surface lock. Publish only after every allocation and the
 * seed reply succeeds. A short output copy leaves dictionary and seed intact. */
static IOReturn
b2l_surface_set_values(B2LSurface *s, OSArray *array, IOExternalMethodArguments *args)
{
	uint32_t count = array->getCount();
	OSDictionary *updates = count == 1 ? OSDynamicCast(OSDictionary, array->getObject(0)) : NULL;
	OSString *key = count == 2 ? OSDynamicCast(OSString, array->getObject(1)) : NULL;
	if ((count != 1 || updates == NULL) && (count != 2 || key == NULL))
		return kIOReturnBadArgument;
	OSDictionary *next = s->properties ? OSDictionary::withDictionary(s->properties) :
	    OSDictionary::withCapacity(updates ? updates->getCount() : 1);
	if (next == NULL) return kIOReturnNoMemory;
	bool ok = updates ? next->merge(updates) : next->setObject(key, array->getObject(0));
	return b2l_surface_publish_values(s, next, ok, args);
}

/*
 * Boot 59: chronod (the clock and calendar icons) called selector 11 and got
 * kIOReturnUnsupported. IOSurface.framework's IOSurfaceRemoveValue sends the
 * surface id, 8 more header bytes and the key as a C string (12 + length + 1
 * bytes) and reads back 4 bytes: the values' seed, which it expects moved on
 * as for a set ((seed | 1) + 2) to keep its own copy of the values.
 * Round 127 (boot 127, chronod, over a hundred times, each refused): an empty
 * key, 13 bytes, is IOSurfaceRemoveAllValues. The framework's own copy then
 * keeps two keys, the surface's name and its creation properties, and so does
 * this one.
 * Caller holds the surface lock.
 */
static IOReturn
b2l_surface_remove_value(B2LSurface *s, const char *key, IOExternalMethodArguments *args)
{
	const bool all = key[0] == 0;
	OSDictionary *next = s->properties && !all ? OSDictionary::withDictionary(s->properties) :
	    OSDictionary::withCapacity(2);
	if (next == NULL) return kIOReturnNoMemory;
	if (!all) {
		next->removeObject(key);
		return b2l_surface_publish_values(s, next, true, args);
	}
	bool ok = true;
	static const char *const kept[] = { "IOSurfaceName", "CreationProperties" };
	for (unsigned i = 0; i < 2; i++) {
		OSObject *value = s->properties ? s->properties->getObject(kept[i]) : NULL;
		ok = ok && (value == NULL || next->setObject(kept[i], value));
	}
	return b2l_surface_publish_values(s, next, ok, args);
}

/* Caller holds the surface lock; consumes next. Publish only after every
 * allocation and the seed reply succeed. */
static IOReturn
b2l_surface_publish_values(B2LSurface *s, OSDictionary *next, bool ok, IOExternalMethodArguments *args)
{
	OSSerialize *serialized = ok ? OSSerialize::binaryWithCapacity(256) : NULL;
	IOReturn ret = kIOReturnNoMemory;
	if (serialized && next->serialize(serialized)) {
		if (serialized->getLength() > B2L_SURFACE_MAX_PROPS) ret = kIOReturnNoSpace;
		else {
			uint8_t *state = (uint8_t *)s->state->getBytesNoCopy();
			uint32_t seed;
			memcpy(&seed, state + 0x20, 4);
			seed = (seed | 1u) + 2u;
			ret = b2l_struct_out(args, &seed, sizeof(seed));
			if (ret == kIOReturnSuccess) {
				OSSafeReleaseNULL(s->properties);
				OSSafeReleaseNULL(s->serializedProperties);
				s->properties = next; next = NULL;
				s->serializedProperties = serialized; serialized = NULL;
				uint32_t bytes = s->serializedProperties->getLength();
				memcpy(state + 0x28, &bytes, 4);
				__atomic_store_n((uint32_t *)(state + 0x20), seed, __ATOMIC_RELEASE);
			}
		}
	}
	OSSafeReleaseNULL(serialized);
	OSSafeReleaseNULL(next);
	return ret;
}

/*
 * Round 122: the CoreVideo keys of selector 54, the same in every process: the
 * first list is kept, and only its strings. kIOSurfaceTrapRemoveCoreVideoBridgedValues
 * (in: the surface, where the new seed goes) forgets the values under those keys
 * and the attachments of trap 9: the library calls one trap or the other when a
 * pixel buffer goes back to its pool, and moves its own seed on as for a set.
 */
static OSArray *b2l_surface_cv_keys;

static void
b2l_surface_learn_cv_keys(IOExternalMethodArguments *args)
{
	uint8_t *input = NULL;
	uint32_t size = 0;
	if (b2l_surface_metadata_input(args, &input, &size) != kIOReturnSuccess) return;
	OSObject *object = size > 12 && b2l_surface_serialization_valid(input + 12, size - 12) ?
	    OSUnserializeXML((const char *)input + 12, size - 12) : NULL;
	IOFreeData(input, size);
	OSCollection *list = OSDynamicCast(OSCollection, object);
	OSCollectionIterator *each = list != NULL ? OSCollectionIterator::withCollection(list) : NULL;
	OSArray *keys = each != NULL ? OSArray::withCapacity(32) : NULL;
	if (keys != NULL) {
		while (OSObject *key = each->getNextObject()) {
			if (OSDynamicCast(OSString, key) != NULL && keys->getCount() < 256) (void)keys->setObject(key);
		}
		IOLockLock(b2l_surface_lock);
		if (b2l_surface_cv_keys == NULL && keys->getCount() != 0) {
			b2l_surface_cv_keys = keys;
			keys = NULL;
		}
		IOLockUnlock(b2l_surface_lock);
	}
	OSSafeReleaseNULL(keys);
	OSSafeReleaseNULL(each);
	OSSafeReleaseNULL(object);
}

/* Caller holds the surface lock. */
static IOReturn
b2l_surface_remove_cv_values(B2LSurface *s, uint32_t *seed)
{
	b2l_surface_clear_bulk(s, 0x3fffffULL);
	OSDictionary *next = s->properties ? OSDictionary::withDictionary(s->properties) :
	    OSDictionary::withCapacity(1);
	if (next == NULL) return kIOReturnNoMemory;
	for (unsigned int i = 0; b2l_surface_cv_keys != NULL && i < b2l_surface_cv_keys->getCount(); i++) {
		next->removeObject(((OSString *)b2l_surface_cv_keys->getObject(i))->getCStringNoCopy());
	}
	IOExternalMethodArguments reply;
	memset(&reply, 0, sizeof(reply));
	reply.structureOutput = seed;
	reply.structureOutputSize = sizeof(*seed);
	return b2l_surface_publish_values(s, next, true, &reply);
}

IOReturn
IOSurfaceRootUserClient::trapRemoveCVValues(void *id, void *seedOut, void *, void *, void *, void *)
{
	B2LSurface *s = b2l_surface_held(fLock, fRefs, (uint32_t)(uintptr_t)id);
	if (s == NULL) return kIOReturnNotFound;
	uint32_t seed = 0;
	IOLockLock(b2l_surface_lock);
	IOReturn ret = b2l_surface_remove_cv_values(s, &seed);
	IOLockUnlock(b2l_surface_lock);
	s->release();
	if (ret == kIOReturnSuccess && seedOut != NULL && copyout(&seed, (user_addr_t)seedOut, sizeof(seed)) != 0) {
		return kIOReturnBadArgument;
	}
	return ret;
}

static IOReturn
b2l_surface_copy_values(B2LSurface *s, IOExternalMethodArguments *args)
{
	OSSerialize *serialized = s->serializedProperties;
	if (serialized == NULL) return kIOReturnNotFound;
	uint32_t size = serialized->getLength() + 12;
	uint8_t *out = (uint8_t *)IOMallocZeroData(size);
	if (out == NULL) return kIOReturnNoMemory;
	put32(out, 4, *(uint32_t *)((uint8_t *)s->state->getBytesNoCopy() + 0x20));
	memcpy(out + 12, serialized->text(), size - 12);
	IOReturn ret = b2l_struct_out(args, out, size);
	IOFreeData(out, size);
	return ret;
}

IOReturn
IOSurfaceRootUserClient::metadata(uint32_t selector, IOExternalMethodArguments *args)
{
	uint8_t *input = NULL;
	uint32_t size = 0, id = 0;
	IOReturn ret;
	if (selector == kB2LSurfaceSetYCbCrMatrix) {
		if (args->scalarInputCount != 2 || args->scalarInput[0] > UINT32_MAX ||
		    args->scalarInput[1] > UINT8_MAX) return kIOReturnBadArgument;
		id = (uint32_t)args->scalarInput[0];
	} else {
		ret = b2l_surface_metadata_input(args, &input, &size);
		if (ret != kIOReturnSuccess) return ret;
		if ((selector == kB2LSurfaceSetBulkAttachments && size != 160) ||
		    (selector == kB2LSurfaceCopyValues && size != 13) ||
		    (selector == kB2LSurfaceSetValue && size <= 12) ||
		    (selector == kB2LSurfaceRemoveValue && (size < 13 || !b2l_c_string(input + 12, size - 12)))) {
			IOFreeData(input, size); return kIOReturnBadArgument;
		}
		memcpy(&id, input + (selector == kB2LSurfaceSetBulkAttachments ? 0x98 : 0), 4);
	}
	B2LSurface *s = b2l_surface_held(fLock, fRefs, id);
	if (s == NULL) { if (input) IOFreeData(input, size); return kIOReturnNotFound; }
	OSObject *object = NULL;
	OSArray *array = NULL;
	if (selector == kB2LSurfaceSetValue) {
		if (b2l_surface_serialization_valid(input + 12, size - 12))
			object = OSUnserializeXML((const char *)input + 12, size - 12);
		array = OSDynamicCast(OSArray, object);
		if (array == NULL) {
			OSSafeReleaseNULL(object); s->release(); IOFreeData(input, size);
			return kIOReturnBadArgument;
		}
	}
	IOLockLock(b2l_surface_lock);
	switch (selector) {
	case kB2LSurfaceSetYCbCrMatrix:
		((uint8_t *)s->state->getBytesNoCopy())[0x6e] = (uint8_t)args->scalarInput[1];
		ret = kIOReturnSuccess; break;
	case kB2LSurfaceSetBulkAttachments:
		ret = b2l_surface_set_bulk(s, input, size); break;
	case kB2LSurfaceSetValue:
		ret = b2l_surface_set_values(s, array, args); break;
	case kB2LSurfaceCopyValues:
		ret = b2l_surface_copy_values(s, args); break;
	case kB2LSurfaceRemoveValue:
		ret = b2l_surface_remove_value(s, (const char *)input + 12, args); break;
	default: ret = kIOReturnUnsupported; break;
	}
	IOLockUnlock(b2l_surface_lock);
	OSSafeReleaseNULL(object);
	s->release();
	if (input) IOFreeData(input, size);
	return ret;
}
/* END B2L SURFACE METADATA */

/*
 * Round 115: a lock waits for the GPU, as iOS's own kernel and HakiOS's do
 * (malthiscode/ios-b1lte, fix "IOSurface locks wait for the GPU", B1L-0476:
 * its icons came out striped, rows from two pictures). Since boot 97 a submit
 * returns before its job chain has run, so a process could redraw or read a
 * surface the GPU was still reading or drawing: one candidate for the clock
 * and the status bar that show up in pieces. The queue does not know which
 * surfaces a chain uses, so a surface Mesa has imported waits for all that is
 * queued at this moment; one it has not waits for nothing. Boot argument
 * b2l_surface_wait=0 turns it off, =N caps the wait at N ms (default 100).
 */
static void
b2l_surface_gpu_wait(B2LSurface *s, bool readOnly)
{
	static int limit = -1;
	static uint64_t locks, waits, waitNS, longestNS, lateLocks, readWaits;
	if (s->gpuImports == 0) {
		return;
	}
	if (limit < 0) {
		int ms = 100;
		PE_parse_boot_argn("b2l_surface_wait", &ms, sizeof(ms));
		limit = ms < 0 ? 0 : ms > 1000 ? 1000 : ms;
	}
	if (limit == 0) {
		return;
	}
	uint64_t waited = 0;
	const bool idle = b2l_mali_queue_idle((uint64_t)limit, &waited);
	const uint64_t n = __atomic_add_fetch(&locks, 1, __ATOMIC_RELAXED);
	if (waited != 0) {
		__atomic_fetch_add(&waits, 1, __ATOMIC_RELAXED);
		__atomic_fetch_add(&waitNS, waited, __ATOMIC_RELAXED);
		if (readOnly) {
			__atomic_fetch_add(&readWaits, 1, __ATOMIC_RELAXED);
		}
		if (waited > __atomic_load_n(&longestNS, __ATOMIC_RELAXED)) {
			__atomic_store_n(&longestNS, waited, __ATOMIC_RELAXED);
		}
	}
	if (!idle) {
		__atomic_fetch_add(&lateLocks, 1, __ATOMIC_RELAXED);
	}
	if (n == 1 || n % 2000 == 0) {
		b2l_diag_record("B2L SURF WAIT: %llu locks of surfaces the GPU has: %llu waited for it (%llu to read), "
		    "%llu ms in all, longest %llu us, %llu went on after %d ms\n", n, waits, readWaits, waitNS / 1000000,
		    longestNS / 1000, lateLocks, limit);
	}
}

IOReturn
IOSurfaceRootUserClient::trapLock(void *id, void *options, void *seedOut,
    void *, void *, void *)
{
	B2LSurface *s = b2l_surface_held(fLock, fRefs, (uint32_t)(uintptr_t)id);
	if (s == NULL) {
		return kIOReturnNotFound;
	}
	b2l_surface_gpu_wait(s, ((uintptr_t)options & kIOSurfaceLockReadOnly) != 0);
	b2l_surface_cpu_access(s);      /* the client reads what the GPU wrote */
	IOReturn ret = b2l_surface_seed_out(s, seedOut, false);
	s->release();
	return ret;
}

IOReturn
IOSurfaceRootUserClient::trapUnlock(void *id, void *options, void *seedOut,
    void *, void *, void *)
{
	B2LSurface *s = b2l_surface_held(fLock, fRefs, (uint32_t)(uintptr_t)id);
	if (s == NULL) {
		return kIOReturnNotFound;
	}
	IOReturn ret = b2l_surface_seed_out(s, seedOut,
	    !((uintptr_t)options & kIOSurfaceLockReadOnly));
	s->release();
	return ret;
}

/* The first of a client's two steps out (b2l_surface_ref.h): no lookup finds it from here on, its mapping stays. */
IOReturn
IOSurfaceRootUserClient::trapRelease(void *id, void *, void *, void *, void *, void *)
{
	IOLockLock(fLock);
	B2LSurfaceRef *ref = findRef((uint32_t)(uintptr_t)id, NULL);
	if (ref != NULL) {
		ref->clients.going++;
	}
	IOLockUnlock(fLock);
	return ref != NULL ? kIOReturnSuccess : kIOReturnNotFound;
}

/* The second: the client is gone, and with the last one the mapping. */
IOReturn
IOSurfaceRootUserClient::trapReleaseEnd(void *id, void *, void *, void *, void *, void *)
{
	unsigned int index = 0;
	int best = 0;

	IOLockLock(fLock);
	for (unsigned int i = 0; i < fRefs->getCount(); i++) {
		B2LSurfaceRef *ref = (B2LSurfaceRef *)fRefs->getObject(i);
		const int suits = ref->surface->id == (uint32_t)(uintptr_t)id ? b2l_surface_clients_ends(&ref->clients) : 0;
		if (suits > best) {
			best = suits;
			index = i;
		}
	}
	if (best != 0 && b2l_surface_clients_end(&((B2LSurfaceRef *)fRefs->getObject(index))->clients)) {
		fRefs->removeObject(index);     /* unmaps and drops the user count */
	}
	IOLockUnlock(fLock);
	return best != 0 ? kIOReturnSuccess : kIOReturnNotFound;
}

static IOExternalTrap b2l_surface_traps[] = {
	[kB2LSurfaceTrapIncrementUse]  = { NULL, (IOTrap) & IOSurfaceRootUserClient::trapUseCount },
	[kB2LSurfaceTrapDecrementUse]  = { NULL, (IOTrap) & IOSurfaceRootUserClient::trapUseDown },
	[kB2LSurfaceTrapLock]          = { NULL, (IOTrap) & IOSurfaceRootUserClient::trapLock },
	[kB2LSurfaceTrapUnlock]        = { NULL, (IOTrap) & IOSurfaceRootUserClient::trapUnlock },
	[kB2LSurfaceTrapRelease]       = { NULL, (IOTrap) & IOSurfaceRootUserClient::trapRelease },
	[kB2LSurfaceTrapReleaseEnd]    = { NULL, (IOTrap) & IOSurfaceRootUserClient::trapReleaseEnd },
	[kB2LSurfaceTrapEventWait]     = { NULL, (IOTrap) & IOSurfaceRootUserClient::trapEventWait },
	[kB2LSurfaceTrapEventSignal]   = { NULL, (IOTrap) & IOSurfaceRootUserClient::trapEventSignal },
	[kB2LSurfaceTrapRemoveCVValues] = { NULL, (IOTrap) & IOSurfaceRootUserClient::trapRemoveCVValues },
	[kB2LSurfaceTrapRemoveBulk]    = { NULL, (IOTrap) & IOSurfaceRootUserClient::trapRemoveBulk },
	[kB2LSurfaceTrapAppendEvent]   = { NULL, (IOTrap) & IOSurfaceRootUserClient::trapRefused },
};

IOExternalTrap *
IOSurfaceRootUserClient::getTargetAndTrapForIndex(IOService **targetP, UInt32 index)
{
	b2l_surf_log_once("trap", index);
	if (index >= sizeof(b2l_surface_traps) / sizeof(b2l_surface_traps[0])) {
		index = kB2LSurfaceTrapAppendEvent;     /* refused, in so many words */
	}
	*targetP = this;
	return &b2l_surface_traps[index];
}
#endif /* B2L */
