// SPDX-License-Identifier: MIT
/*
 * S10 port: libdrm for Mesa's Panfrost on iOS, over the B2LMali user client
 * (type 1, buffer objects). Newly written; it implements the libdrm calls and
 * DRM ioctls Panfrost makes (the list the Mesa build prints) and nothing else.
 *
 * - The "DRM fd" is a pipe: a real descriptor Mesa can dup and close, which
 *   fstat identifies (same pipe, same inode). One B2LMali connection serves
 *   every such fd of the process.
 * - Buffer objects are the kernel's (kB2LMaliBoCreate/Free); MMAP_BO hands out
 *   handle << 32 as the offset, and Mesa's os_mmap/os_munmap (patched by the
 *   build script) come here to map them with IOConnectMapMemory64. They are
 *   write-combined, as on non-coherent Linux: no cache maintenance anywhere.
 * - Jobs are synchronous in the kernel: when SUBMIT returns the chain is done,
 *   so every sync object is signaled at once and waits return immediately.
 *   Boot 97: unless the kernel queues them (b2l_gpu_async, asked at open with
 *   kB2LMaliJobWait). Then SUBMIT returns a sequence number at once, a sync
 *   object a submit signals is PENDING on that number until the kernel says it
 *   is done, waits sleep in the kernel without the lock, and WAIT_BO waits for
 *   every chain submitted so far (Panfrost asks before the CPU touches a buffer
 *   the GPU may still use, and before it reuses one from its cache). Nothing
 *   may say "done" before it is: the Scion port saw GPU faults from exactly
 *   that, a query answering "reached" while chains were still queued.
 *   B2L_DRM_SYNC=1 keeps a process synchronous.
 */
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <time.h>
#include <unistd.h>
#include <mach/mach.h>
#include <CoreFoundation/CoreFoundation.h>
#include "xf86drm.h"
#include "drm-uapi/panfrost_drm.h"
#include "b2l_mali_uapi.h"
#include "b2l_drm.h"

typedef mach_port_t io_object_t, io_service_t, io_connect_t;
extern const mach_port_t kIOMainPortDefault;
extern CFMutableDictionaryRef IOServiceMatching(const char *name);
extern io_service_t IOServiceGetMatchingService(mach_port_t port, CFDictionaryRef matching);
extern kern_return_t IOServiceOpen(io_service_t service, task_port_t task, uint32_t type, io_connect_t *connect);
extern kern_return_t IOServiceClose(io_connect_t connect);
extern kern_return_t IOObjectRelease(io_object_t object);
extern kern_return_t IOConnectCallMethod(io_connect_t c, uint32_t selector, const uint64_t *in, uint32_t in_count,
    const void *struct_in, size_t struct_in_size, uint64_t *out, uint32_t *out_count, void *struct_out,
    size_t *struct_out_size);
extern kern_return_t IOConnectMapMemory64(io_connect_t c, uint32_t type, task_port_t task,
    mach_vm_address_t *address, mach_vm_size_t *size, uint32_t options);
extern kern_return_t IOConnectUnmapMemory64(io_connect_t c, uint32_t type, task_port_t task,
    mach_vm_address_t address);

#define MAP_OPTIONS     0x401u          /* kIOMapAnywhere | kIOMapWriteCombineCache */
#define SYNC_FREE       0
#define SYNC_UNSIGNALED 1
#define SYNC_SIGNALED   2
#define SYNC_PENDING    3               /* boot 97: signaled when chain sync_seq[h] is done */
#define MAX_LOGGED      16

struct bo {
	uint64_t va, size;
	uint32_t flags, maps;
	uint8_t *cpu;
	int live;
	uint32_t surface;               /* imported IOSurface id, 0 for our own */
	int read_only;                  /* round 139: imported to be sampled only */
	uint64_t last_seq;              /* boot 98: the last queued chain whose submit named it */
	uint32_t next_mapped;           /* round 124: the next one in its drm.mapped list, or 0 */
};

/* Round 124: the mapped objects by address, so that an unmap finds its own. */
#define MAPPED_LISTS 1024u
#define MAPPED_LIST(p) ((uint32_t)((uintptr_t)(p) >> 14) & (MAPPED_LISTS - 1))
#define CLOSE_LATER 256u                /* objects closed while the GPU works (bo_close) */

/* Fds standing for IOSurfaces (b2l_drm_surface_fd), found again by fstat. */
#define SURFACE_FDS 64
static struct {
	pthread_mutex_t lock;
	struct { int fd; dev_t dev; ino_t ino; uint32_t id; int read_only; } e[SURFACE_FDS];
} surface_fds = { .lock = PTHREAD_MUTEX_INITIALIZER };

static struct {
	pthread_mutex_t lock;
	io_connect_t connection;
	int anchor;                     /* read end of the pipe; every DRM fd is a dup */
	dev_t dev;
	ino_t ino;
	struct b2l_mali_props props;
	struct bo bos[B2L_MALI_MAX_BOS + 1];
	uint32_t mapped[MAPPED_LISTS];  /* handles, by MAPPED_LIST of their address */
	uint32_t later[CLOSE_LATER], later_count;
	uint32_t top;                   /* the highest handle there has been */
	uint8_t *syncs;
	uint64_t *sync_seq;             /* boot 97: the chain a PENDING sync object waits for */
	uint32_t sync_capacity;
	uint64_t jobs, faults;
	bool async;                     /* boot 97: the kernel queues chains */
	uint64_t last_seq, done_seq;    /* the last chain submitted; the last known done */
	uint64_t waits, wait_us;        /* kernel waits made, and how long they slept */
	uint64_t aside, aside_us;       /* round 148: those of b2l_drm_wait_chain, which keep no drawing waiting */
	bool ahead;                     /* the kernel's last answer (B2L_MALI_AHEAD), without the lock */
	bool beside;                    /* round 170: the chains say what may run beside what */
} drm = { .lock = PTHREAD_MUTEX_INITIALIZER, .anchor = -1 };

/* One line in the kernel log, "B2L GPU UI: ..." (B2LMali log selector). */
void
b2l_drm_note(const char *format, ...)
{
	char text[B2L_MALI_MAX_LOG - 1];
	va_list ap;
	va_start(ap, format);
	int n = vsnprintf(text, sizeof(text), format, ap);
	va_end(ap);
	if (drm.connection != MACH_PORT_NULL && n > 0) {
		IOConnectCallMethod(drm.connection, kB2LMaliLog, NULL, 0, text,
		    (size_t)n < sizeof(text) ? (size_t)n : sizeof(text) - 1, NULL, NULL, NULL, NULL);
	}
}

bool
b2l_drm_talks(void)
{
	static int talks = -1;
	if (talks < 0) {
		char args[2048];
		size_t size = sizeof(args) - 1;
		const char *word = NULL;
		if (sysctlbyname("kern.bootargs", args, &size, NULL, 0) == 0) {
			args[size < sizeof(args) ? size : sizeof(args) - 1] = 0;
			word = strstr(args, "b2l_mtl_trace=1");
		}
		talks = word != NULL && (word == args || word[-1] == ' ');
	}
	return talks > 0;
}

static int
fail(int error)
{
	errno = error;
	return -1;
}

static int
ours(int fd)
{
	struct stat st;
	return drm.anchor >= 0 && fd >= 0 && fstat(fd, &st) == 0 && S_ISFIFO(st.st_mode) &&
	    st.st_dev == drm.dev && st.st_ino == drm.ino;
}

int
b2l_drm_open(void)
{
	int fd = -1;

	pthread_mutex_lock(&drm.lock);
	if (drm.connection == MACH_PORT_NULL) {
		io_service_t service = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("B2LMali"));
		io_connect_t connection = MACH_PORT_NULL;
		kern_return_t kr = service != MACH_PORT_NULL ?
		    IOServiceOpen(service, mach_task_self(), B2L_MALI_CLIENT_BO, &connection) : KERN_FAILURE;
		if (service != MACH_PORT_NULL) {
			IOObjectRelease(service);
		}
		size_t size = sizeof(drm.props);
		if (kr == KERN_SUCCESS) {
			kr = IOConnectCallMethod(connection, kB2LMaliProps, NULL, 0, NULL, 0, NULL, NULL, &drm.props, &size);
		}
		if (kr != KERN_SUCCESS || size != sizeof(drm.props)) {
			if (connection != MACH_PORT_NULL) {
				IOServiceClose(connection);
			}
			pthread_mutex_unlock(&drm.lock);
			return fail(ENODEV);
		}
		drm.connection = connection;
		/* Boot 97: does the kernel queue chains? (seq 0, no wait: out[2]) */
		const char *sync_only = getenv("B2L_DRM_SYNC");
		uint64_t probe_in[2] = { 0, 0 }, probe_out[3] = { 0, 0, 0 };
		uint32_t probe_count = 3;
		drm.async = (sync_only == NULL || sync_only[0] != '1') &&
		    IOConnectCallMethod(connection, kB2LMaliJobWait, probe_in, 2, NULL, 0, probe_out, &probe_count, NULL,
		    NULL) == KERN_SUCCESS && probe_count == 3 && probe_out[2] != 0;
		drm.beside = drm.async && (probe_out[2] & B2L_MALI_BESIDE) && strcmp(getprogname(), "backboardd") == 0;
		drm.done_seq = probe_out[0];
		drm.last_seq = probe_out[0];
	}
	if (drm.anchor < 0) {
		int p[2];
		struct stat st;
		if (pipe(p) != 0) {
			pthread_mutex_unlock(&drm.lock);
			return -1;
		}
		close(p[1]);
		fcntl(p[0], F_SETFD, FD_CLOEXEC);
		if (fstat(p[0], &st) != 0) {
			close(p[0]);
			pthread_mutex_unlock(&drm.lock);
			return -1;
		}
		drm.anchor = p[0];
		drm.dev = st.st_dev;
		drm.ino = st.st_ino;
		b2l_drm_detail("libdrm: panfrost device open in pid %d, gpu 0x%x; job chains %s", getpid(), drm.props.gpu_id,
		    drm.async ? "queued by the kernel (asynchronous)" : "run inside each submit");
	}
	fd = fcntl(drm.anchor, F_DUPFD_CLOEXEC, 0);
	pthread_mutex_unlock(&drm.lock);
	return fd;
}

/* Device identity: Panfrost on a platform bus. */

int
drmOpenWithType(const char *name, const char *busid, int type)
{
	(void)busid;
	(void)type;
	if (name != NULL && strcmp(name, "panfrost") != 0) {
		return fail(ENODEV);
	}
	return b2l_drm_open();
}

int
drmClose(int fd)
{
	return close(fd);
}

drmVersionPtr
drmGetVersion(int fd)
{
	if (!ours(fd)) {
		errno = ENODEV;
		return NULL;
	}
	drmVersionPtr v = calloc(1, sizeof(*v));
	if (v == NULL) {
		return NULL;
	}
	/* 1.2: HEAP/NOEXEC objects, MADVISE, AFBC_FEATURES; nothing newer. */
	v->version_major = 1;
	v->version_minor = 2;
	v->name = strdup("panfrost");
	v->name_len = 8;
	v->date = strdup("20251113");
	v->date_len = 8;
	v->desc = strdup("panfrost DRM over B2LMali");
	v->desc_len = (int)strlen("panfrost DRM over B2LMali");
	return v;
}

void
drmFreeVersion(drmVersionPtr v)
{
	if (v != NULL) {
		free(v->name);
		free(v->date);
		free(v->desc);
		free(v);
	}
}

int
drmGetCap(int fd, uint64_t capability, uint64_t *value)
{
	if (!ours(fd)) {
		return fail(EBADF);
	}
	*value = capability == DRM_CAP_SYNCOBJ;
	return 0;
}

int
drmSetClientCap(int fd, uint64_t capability, uint64_t value)
{
	(void)capability;
	(void)value;
	return ours(fd) ? 0 : fail(EBADF);
}

int
drmGetNodeTypeFromFd(int fd)
{
	return ours(fd) ? DRM_NODE_RENDER : fail(EBADF);
}

char *
drmGetDeviceNameFromFd2(int fd)
{
	return ours(fd) ? strdup("/dev/dri/renderD128") : NULL;
}

char *
drmGetRenderDeviceNameFromFd(int fd)
{
	return drmGetDeviceNameFromFd2(fd);
}

static drmDevicePtr
new_device(void)
{
	drmDevicePtr d = calloc(1, sizeof(*d));
	char **nodes = calloc(DRM_NODE_MAX, sizeof(char *));
	drmPlatformBusInfoPtr bus = calloc(1, sizeof(*bus));
	drmPlatformDeviceInfoPtr info = calloc(1, sizeof(*info));
	char **compatible = calloc(2, sizeof(char *));
	if (d == NULL || nodes == NULL || bus == NULL || info == NULL || compatible == NULL) {
		free(d);
		free(nodes);
		free(bus);
		free(info);
		free(compatible);
		return NULL;
	}
	nodes[DRM_NODE_RENDER] = strdup("/dev/dri/renderD128");
	compatible[0] = strdup("arm,mali-bifrost");
	snprintf(bus->fullname, sizeof(bus->fullname), "/gpu@18500000");
	info->compatible = compatible;
	d->nodes = nodes;
	d->available_nodes = 1 << DRM_NODE_RENDER;
	d->bustype = DRM_BUS_PLATFORM;
	d->businfo.platform = bus;
	d->deviceinfo.platform = info;
	return d;
}

int
drmGetDevice2(int fd, uint32_t flags, drmDevicePtr *device)
{
	(void)flags;
	if (!ours(fd)) {
		return -ENODEV;
	}
	*device = new_device();
	return *device != NULL ? 0 : -ENOMEM;
}

void
drmFreeDevice(drmDevicePtr *device)
{
	if (device == NULL || *device == NULL) {
		return;
	}
	drmDevicePtr d = *device;
	for (int i = 0; i < DRM_NODE_MAX; i++) {
		free(d->nodes[i]);
	}
	free(d->nodes);
	if (d->deviceinfo.platform != NULL) {
		for (char **c = d->deviceinfo.platform->compatible; c != NULL && *c != NULL; c++) {
			free(*c);
		}
		free(d->deviceinfo.platform->compatible);
	}
	free(d->deviceinfo.platform);
	free(d->businfo.platform);
	free(d);
	*device = NULL;
}

int
drmGetDevices2(uint32_t flags, drmDevicePtr devices[], int max_devices)
{
	(void)flags;
	if (devices == NULL || max_devices < 1) {
		return 1;
	}
	devices[0] = new_device();
	return devices[0] != NULL ? 1 : -ENOMEM;
}

void
drmFreeDevices(drmDevicePtr devices[], int count)
{
	for (int i = 0; devices != NULL && i < count; i++) {
		drmFreeDevice(&devices[i]);
	}
}

int
drmDevicesEqual(drmDevicePtr a, drmDevicePtr b)
{
	return a != NULL && b != NULL && a->bustype == b->bustype;
}

/* Buffer objects. */

static struct bo *
bo_get(uint32_t handle)
{
	return handle != 0 && handle <= B2L_MALI_MAX_BOS && drm.bos[handle].live ? &drm.bos[handle] : NULL;
}

static void close_the_later_ones(void);

static int
bo_create(struct drm_panfrost_create_bo *args)
{
	/* M4 (boots 87-88): backboardd died twice writing a descriptor 0x6c bytes
	 * past the end of a CPU mapping, across a 16 KB page (pan_preload_fb_part,
	 * str w8, [x0, #0x108]). Every object the CPU can map gets one more 16 KB
	 * page from the kernel, so that a write that runs over by less lands in it;
	 * b2l_drm_mmap says when a mapping is shorter than the object. Without
	 * room for the page, the object is made as asked. */
	/* Boot 90: a page on every object ran Metal's 768 MiB out; only
	 * Panfrost's 64 KiB pool slabs, where descriptors are packed, get it. */
	const bool pad = !(args->flags & PANFROST_BO_HEAP) && args->size == 65536;
	uint64_t in[2] = { args->size + (pad ? 16384u : 0u), args->flags }, out[2] = { 0, 0 };
	uint32_t count = 2;
	kern_return_t kr = IOConnectCallMethod(drm.connection, kB2LMaliBoCreate, in, 2, NULL, 0, out, &count, NULL,
	    NULL);
	if (pad && (kr != KERN_SUCCESS || out[0] == 0)) {
		in[0] = args->size;
		count = 2;
		kr = IOConnectCallMethod(drm.connection, kB2LMaliBoCreate, in, 2, NULL, 0, out, &count, NULL, NULL);
	}
	if ((kr != KERN_SUCCESS || out[0] == 0) && drm.later_count != 0) {
		close_the_later_ones();         /* their memory may be what is missing */
		in[0] = args->size;
		count = 2;
		kr = IOConnectCallMethod(drm.connection, kB2LMaliBoCreate, in, 2, NULL, 0, out, &count, NULL, NULL);
	}
	if (kr != KERN_SUCCESS || out[0] == 0 || out[0] > B2L_MALI_MAX_BOS) {
		return fail(ENOMEM);
	}
	if (out[0] > drm.top) {
		drm.top = (uint32_t)out[0];
	}
	struct bo *bo = &drm.bos[out[0]];
	memset(bo, 0, sizeof(*bo));
	bo->va = out[1];
	bo->size = args->size;
	bo->flags = args->flags;
	bo->live = 1;
	args->handle = (uint32_t)out[0];
	args->offset = out[1];
	return 0;
}

/* The object mapped at this address, or around it; NULL: none of ours. */
static struct bo *
mapped_at(const void *p)
{
	for (uint32_t h = drm.mapped[MAPPED_LIST(p)]; h != 0; h = drm.bos[h].next_mapped) {
		if (drm.bos[h].cpu == p) {
			return &drm.bos[h];
		}
	}
	for (uint32_t h = 1; h <= drm.top; h++) {
		const uint8_t *cpu = drm.bos[h].cpu;
		if (cpu != NULL && (const uint8_t *)p >= cpu && (const uint8_t *)p < cpu + drm.bos[h].size) {
			return &drm.bos[h];
		}
	}
	return NULL;
}

static void
mapped_forget(struct bo *bo)
{
	const uint32_t handle = (uint32_t)(bo - drm.bos);
	for (uint32_t *h = &drm.mapped[MAPPED_LIST(bo->cpu)]; *h != 0; h = &drm.bos[*h].next_mapped) {
		if (*h == handle) {
			*h = bo->next_mapped;
			bo->next_mapped = 0;
			return;
		}
	}
}

/* The object leaves this process and the GPU; `last` is the last chain queued before it was closed. */
static kern_return_t
bo_free(uint32_t handle, const uint8_t *cpu, uint64_t last)
{
	if (cpu != NULL) {
		IOConnectUnmapMemory64(drm.connection, B2L_MALI_BO_MEMORY(handle), mach_task_self(), (mach_vm_address_t)cpu);
	}
	uint64_t in[2] = { handle, last };
	uint32_t none = 0;
	return IOConnectCallMethod(drm.connection, kB2LMaliBoFree, in, 2, NULL, 0, NULL, &none, NULL, NULL);
}

static int
bo_close_now(uint32_t handle)
{
	struct bo *bo = &drm.bos[handle];
	if (bo->cpu != NULL) {
		mapped_forget(bo);
	}
	kern_return_t kr = bo_free(handle, bo->cpu, drm.last_seq);
	memset(bo, 0, sizeof(*bo));
	return kr == KERN_SUCCESS ? 0 : fail(EINVAL);
}

static void
close_the_later_ones(void)
{
	while (drm.later_count != 0) {
		bo_close_now(drm.later[--drm.later_count]);
	}
}

/*
 * Round 148: with the next picture's chains queued before this one's are done there is no moment without any. Those
 * closed before a chain that is done go here, on the thread that waits for the pictures: the kernel comes to a free between two
 * chains, and neither that nor the lock is to keep the drawing thread. The handle is the kernel's again with the call.
 */
static void
close_those_done(void)
{
	for (uint32_t i = 0; i < drm.later_count;) {
		const uint32_t handle = drm.later[i];
		struct bo gone = drm.bos[handle];
		if (gone.last_seq > drm.done_seq) {
			i++;
			continue;
		}
		drm.later[i] = drm.later[--drm.later_count];
		if (gone.cpu != NULL) {
			mapped_forget(&drm.bos[handle]);
		}
		memset(&drm.bos[handle], 0, sizeof(gone));
		pthread_mutex_unlock(&drm.lock);
		bo_free(handle, gone.cpu, gone.last_seq);
		pthread_mutex_lock(&drm.lock);
		i = 0;                  /* the list may be another one */
	}
}

/*
 * Round 124: closed while chains of ours are queued, an object waits for the
 * next moment none is (chain_wait), at the latest the end of the command buffer.
 * The kernel lets every queued chain finish before it frees one, and Panfrost
 * closes what its cache has not used for two seconds in the middle of a frame.
 */
static int
bo_close(uint32_t handle)
{
	struct bo *bo = bo_get(handle);
	if (bo == NULL) {
		return fail(EINVAL);
	}
	if (drm.async && drm.done_seq < drm.last_seq && drm.later_count < CLOSE_LATER) {
		bo->live = 0;
		bo->last_seq = drm.last_seq;    /* no chain after this one can name it */
		drm.later[drm.later_count++] = handle;
		return 0;
	}
	close_the_later_ones();
	return bo_close_now(handle);
}

int
drmCloseBufferHandle(int fd, uint32_t handle)
{
	if (!ours(fd)) {
		return fail(EBADF);
	}
	pthread_mutex_lock(&drm.lock);
	int ret = bo_close(handle);
	pthread_mutex_unlock(&drm.lock);
	return ret;
}

void *
b2l_drm_mmap(void *addr, size_t length, int prot, int flags, int fd, int64_t offset)
{
	if (!ours(fd)) {
		return mmap(addr, length, prot, flags, fd, (off_t)offset);
	}
	uint32_t handle = (uint32_t)((uint64_t)offset >> 32);
	uint64_t within = (uint64_t)offset & 0xffffffffull;
	void *result = MAP_FAILED;

	pthread_mutex_lock(&drm.lock);
	struct bo *bo = bo_get(handle);
	if (bo != NULL && within + length <= bo->size && !(bo->flags & PANFROST_BO_HEAP)) {
		if (bo->cpu == NULL) {
			mach_vm_address_t address = 0;
			mach_vm_size_t size = 0;
			/* An IOSurface keeps its own (cacheable) mode, like every other
			 * mapping of it; the kernel cleans it around each job. */
			uint32_t options = bo->surface != 0 ? 0x1u /* kIOMapAnywhere */ : MAP_OPTIONS;
			if (IOConnectMapMemory64(drm.connection, B2L_MALI_BO_MEMORY(handle), mach_task_self(),
			    &address, &size, options) == KERN_SUCCESS) {
				bo->cpu = (uint8_t *)address;
				bo->next_mapped = drm.mapped[MAPPED_LIST(bo->cpu)];
				drm.mapped[MAPPED_LIST(bo->cpu)] = handle;
				static unsigned short_maps;
				if (size < bo->size && short_maps++ < 16) {
					b2l_drm_note("libdrm: BO %u mapped %llu bytes of %llu (flags 0x%x)", handle,
					    (unsigned long long)size, (unsigned long long)bo->size, bo->flags);
				}
			}
		}
		if (bo->cpu != NULL) {
			bo->maps++;
			result = bo->cpu + within;
		}
	}
	pthread_mutex_unlock(&drm.lock);
	if (result == MAP_FAILED) {
		errno = EINVAL;
	}
	return result;
}

/*
 * Round 124: an object stays mapped until it is closed. Panfrost unmaps every
 * buffer it gives back to its cache and maps it again when it takes it out, for
 * each batch. The kernel's side of an unmap takes the lock that the chain now
 * running holds, so the thread that draws the screen sat out every chain there:
 * 82 % of its time in Mesa in boot 123 (b2l_drm_munmap, under
 * panfrost_batch_cleanup). The memory was never freed by it, only its addresses.
 */
int
b2l_drm_munmap(void *addr, size_t length)
{
	pthread_mutex_lock(&drm.lock);
	struct bo *bo = drm.connection != MACH_PORT_NULL ? mapped_at(addr) : NULL;
	if (bo != NULL && bo->maps > 0) {
		bo->maps--;
	}
	pthread_mutex_unlock(&drm.lock);
	return bo != NULL ? 0 : munmap(addr, length);
}

static int64_t
monotonic_ns(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (int64_t)ts.tv_sec * 1000000000ll + ts.tv_nsec;
}

/* Sync objects: binary, signaled by every (synchronous) submit. */

static uint8_t *
sync_get(uint32_t handle)
{
	return handle != 0 && handle < drm.sync_capacity && drm.syncs[handle] != SYNC_FREE ? &drm.syncs[handle] : NULL;
}

static int
sync_new(uint8_t state, uint32_t *handle)
{
	for (uint32_t h = 1; h < drm.sync_capacity; h++) {
		if (drm.syncs[h] == SYNC_FREE) {
			drm.syncs[h] = state;
			drm.sync_seq[h] = 0;
			*handle = h;
			return 0;
		}
	}
	uint32_t capacity = drm.sync_capacity ? drm.sync_capacity * 2 : 256;
	uint64_t *seqs = realloc(drm.sync_seq, capacity * sizeof(uint64_t));
	if (seqs == NULL) {
		return fail(ENOMEM);
	}
	drm.sync_seq = seqs;
	uint8_t *grown = realloc(drm.syncs, capacity);
	if (grown == NULL) {
		return fail(ENOMEM);
	}
	memset(grown + drm.sync_capacity, SYNC_FREE, capacity - drm.sync_capacity);
	memset(seqs + drm.sync_capacity, 0, (capacity - drm.sync_capacity) * sizeof(uint64_t));
	uint32_t h = drm.sync_capacity ? drm.sync_capacity : 1;
	drm.syncs = grown;
	drm.sync_capacity = capacity;
	drm.syncs[h] = state;
	*handle = h;
	return 0;
}

static int
sync_set(const uint32_t *handles, uint32_t count, uint8_t state)
{
	for (uint32_t i = 0; i < count; i++) {
		if (sync_get(handles[i]) == NULL) {
			return fail(ENOENT);
		}
	}
	for (uint32_t i = 0; i < count; i++) {
		drm.syncs[handles[i]] = state;
		drm.sync_seq[handles[i]] = 0;
	}
	return 0;
}

/* Boot 97: the kernel's answer for chain `seq` after waiting at most timeout_us
 * (0: just ask). Called WITHOUT the lock when it may sleep. */
static uint64_t
job_wait(uint64_t seq, uint64_t timeout_us)
{
	uint64_t in[2] = { seq, timeout_us }, out[3] = { 0, 0, 0 };
	uint32_t count = 3;
	if (IOConnectCallMethod(drm.connection, kB2LMaliJobWait, in, 2, NULL, 0, out, &count, NULL, NULL) != KERN_SUCCESS ||
	    count != 3) {
		return 0;
	}
	__atomic_store_n(&drm.ahead, (out[2] & B2L_MALI_AHEAD) != 0, __ATOMIC_RELAXED);
	return out[0];
}

/* With the lock: whether sync object h is signaled, a PENDING one by what is known done. */
static bool
sync_done(uint32_t h)
{
	if (drm.syncs[h] == SYNC_SIGNALED) {
		return true;
	}
	if (drm.syncs[h] == SYNC_PENDING && drm.sync_seq[h] <= drm.done_seq) {
		drm.syncs[h] = SYNC_SIGNALED;
		return true;
	}
	return false;
}

/* With the lock, which it drops while the kernel waits: chain `target` done by
 * the absolute monotonic deadline (or now, when it has passed)? */
static bool
chain_wait_as(uint64_t target, int64_t deadline, uint64_t *waits, uint64_t *wait_us)
{
	for (;;) {
		if (target <= drm.done_seq) {
			return true;
		}
		int64_t now = monotonic_ns();
		uint64_t us = deadline <= now ? 0 : (uint64_t)((deadline - now) / 1000) + 1;
		if (us > 60000000u) {
			us = 60000000u;
		}
		pthread_mutex_unlock(&drm.lock);
		int64_t began = monotonic_ns();
		uint64_t done = job_wait(target, us);
		int64_t slept = monotonic_ns() - began;
		pthread_mutex_lock(&drm.lock);
		++*waits;
		*wait_us += (uint64_t)(slept / 1000);
		if (done > drm.done_seq) {
			drm.done_seq = done;
		}
		if (drm.later_count != 0 && drm.done_seq >= drm.last_seq) {
			close_the_later_ones();
		}
		if (target <= drm.done_seq) {
			return true;
		}
		if (us == 0 || monotonic_ns() >= deadline) {
			return false;
		}
	}
}

static bool
chain_wait(uint64_t target, int64_t deadline)
{
	return chain_wait_as(target, deadline, &drm.waits, &drm.wait_us);
}

bool
b2l_drm_beside(void)
{
	return drm.beside;      /* settled when the device was opened */
}

unsigned
b2l_drm_heap_part(uint64_t *from, uint64_t *bytes)
{
	static unsigned turn;

	if (!drm.beside) {
		return 0;
	}
	const unsigned part = __atomic_fetch_add(&turn, 1, __ATOMIC_RELAXED) % B2L_MALI_HEAP_PARTS;
	*bytes = B2L_MALI_BO_HEAP_RESIDENT / B2L_MALI_HEAP_PARTS;
	*from = part * *bytes;
	return part + 1;
}

bool
b2l_drm_ahead(void)
{
	return drm.async && __atomic_load_n(&drm.ahead, __ATOMIC_RELAXED);
}

uint64_t
b2l_drm_last_chain(void)
{
	pthread_mutex_lock(&drm.lock);
	const uint64_t seq = drm.async ? drm.last_seq : 0;
	pthread_mutex_unlock(&drm.lock);
	return seq;
}

void
b2l_drm_wait_chain(uint64_t seq)
{
	pthread_mutex_lock(&drm.lock);
	chain_wait_as(seq, INT64_MAX, &drm.aside, &drm.aside_us);
	close_those_done();
	pthread_mutex_unlock(&drm.lock);
}

/* Called with the lock held; drops it while waiting for another thread's submit. */
static int
sync_wait(const uint32_t *handles, unsigned count, int64_t deadline, unsigned flags, uint32_t *first)
{
	for (;;) {
		unsigned done = 0, first_done = count;
		uint64_t need_min = UINT64_MAX, need_max = 0;
		for (unsigned i = 0; i < count; i++) {
			uint8_t *s = sync_get(handles[i]);
			if (s == NULL) {
				return fail(ENOENT);
			}
			if (sync_done(handles[i])) {
				done++;
				first_done = first_done < count ? first_done : i;
			} else if (*s == SYNC_PENDING) {
				uint64_t seq = drm.sync_seq[handles[i]];
				need_min = seq < need_min ? seq : need_min;
				need_max = seq > need_max ? seq : need_max;
			}
		}
		bool all = flags & DRM_SYNCOBJ_WAIT_FLAGS_WAIT_ALL;
		if (all ? done == count : done > 0) {
			if (first != NULL) {
				*first = first_done < count ? first_done : 0;
			}
			return 0;
		}
		/* Boot 97: chains still queued: the kernel says when they are done. */
		if (need_max != 0) {
			if (!chain_wait(all ? need_max : need_min, deadline)) {
				return fail(ETIME);
			}
			continue;
		}
		/* Nothing is ever in flight: only another thread's submit can signal. */
		if (!(flags & DRM_SYNCOBJ_WAIT_FLAGS_WAIT_FOR_SUBMIT)) {
			return fail(EINVAL);
		}
		if (monotonic_ns() >= deadline) {
			return fail(ETIME);
		}
		pthread_mutex_unlock(&drm.lock);
		usleep(200);
		pthread_mutex_lock(&drm.lock);
	}
}

#define SYNC_ENTRY(body) do { \
	if (!ours(fd)) { \
		return fail(EBADF); \
	} \
	pthread_mutex_lock(&drm.lock); \
	int ret_ = (body); \
	pthread_mutex_unlock(&drm.lock); \
	return ret_; \
} while (0)

int
drmSyncobjCreate(int fd, uint32_t flags, uint32_t *handle)
{
	SYNC_ENTRY(sync_new(flags & DRM_SYNCOBJ_CREATE_SIGNALED ? SYNC_SIGNALED : SYNC_UNSIGNALED, handle));
}

int
drmSyncobjDestroy(int fd, uint32_t handle)
{
	SYNC_ENTRY(sync_set(&handle, 1, SYNC_FREE));
}

int
drmSyncobjReset(int fd, const uint32_t *handles, uint32_t handle_count)
{
	SYNC_ENTRY(sync_set(handles, handle_count, SYNC_UNSIGNALED));
}

int
drmSyncobjSignal(int fd, const uint32_t *handles, uint32_t handle_count)
{
	SYNC_ENTRY(sync_set(handles, handle_count, SYNC_SIGNALED));
}

int
drmSyncobjTimelineSignal(int fd, const uint32_t *handles, uint64_t *points, uint32_t handle_count)
{
	(void)points;
	SYNC_ENTRY(sync_set(handles, handle_count, SYNC_SIGNALED));
}

int
drmSyncobjWait(int fd, uint32_t *handles, unsigned num_handles, int64_t timeout_nsec, unsigned flags,
    uint32_t *first_signaled)
{
	SYNC_ENTRY(sync_wait(handles, num_handles, timeout_nsec, flags, first_signaled));
}

int
drmSyncobjTimelineWait(int fd, uint32_t *handles, uint64_t *points, unsigned num_handles, int64_t timeout_nsec,
    unsigned flags, uint32_t *first_signaled)
{
	(void)points;
	SYNC_ENTRY(sync_wait(handles, num_handles, timeout_nsec, flags, first_signaled));
}

static int
sync_query(uint32_t *handles, uint64_t *points, uint32_t count)
{
	for (uint32_t i = 0; i < count; i++) {
		uint8_t *s = sync_get(handles[i]);
		if (s == NULL) {
			return fail(ENOENT);
		}
		if (*s == SYNC_PENDING && !sync_done(handles[i])) {
			uint64_t done = job_wait(0, 0);         /* (no sleep: the lock may stay held) */
			drm.done_seq = done > drm.done_seq ? done : drm.done_seq;
		}
		points[i] = sync_done(handles[i]);
	}
	return 0;
}

int
drmSyncobjQuery(int fd, uint32_t *handles, uint64_t *points, uint32_t handle_count)
{
	SYNC_ENTRY(sync_query(handles, points, handle_count));
}

int
drmSyncobjQuery2(int fd, uint32_t *handles, uint64_t *points, uint32_t handle_count, uint32_t flags)
{
	(void)flags;
	SYNC_ENTRY(sync_query(handles, points, handle_count));
}

static int
sync_transfer(uint32_t dst, uint32_t src)
{
	uint8_t *d = sync_get(dst), *s = sync_get(src);
	if (d == NULL || s == NULL) {
		return fail(ENOENT);
	}
	*d = *s;
	drm.sync_seq[dst] = drm.sync_seq[src];
	return 0;
}

int
drmSyncobjTransfer(int fd, uint32_t dst_handle, uint64_t dst_point, uint32_t src_handle, uint64_t src_point,
    uint32_t flags)
{
	(void)dst_point;
	(void)src_point;
	(void)flags;
	SYNC_ENTRY(sync_transfer(dst_handle, src_handle));
}

/* Sync files and shared sync objects stand for "already signaled": a /dev/null descriptor. */
static int
signaled_fd(void)
{
	return open("/dev/null", O_RDONLY | O_CLOEXEC);
}

int
drmSyncobjExportSyncFile(int fd, uint32_t handle, int *sync_file_fd)
{
	if (!ours(fd)) {
		return fail(EBADF);
	}
	pthread_mutex_lock(&drm.lock);
	int ret = sync_get(handle) != NULL ? 0 : fail(ENOENT);
	/* Boot 97: the file stands for "signaled", so what it stands for must be. */
	if (ret == 0 && !sync_done(handle) && drm.syncs[handle] == SYNC_PENDING &&
	    !chain_wait(drm.sync_seq[handle], INT64_MAX)) {
		ret = fail(ETIME);
	}
	pthread_mutex_unlock(&drm.lock);
	if (ret == 0) {
		*sync_file_fd = signaled_fd();
		ret = *sync_file_fd >= 0 ? 0 : -1;
	}
	return ret;
}

int
drmSyncobjImportSyncFile(int fd, uint32_t handle, int sync_file_fd)
{
	(void)sync_file_fd;
	SYNC_ENTRY(sync_set(&handle, 1, SYNC_SIGNALED));
}

int
drmSyncobjHandleToFD(int fd, uint32_t handle, int *obj_fd)
{
	return drmSyncobjExportSyncFile(fd, handle, obj_fd);
}

int
drmSyncobjFDToHandle(int fd, int obj_fd, uint32_t *handle)
{
	(void)obj_fd;
	SYNC_ENTRY(sync_new(SYNC_SIGNALED, handle));
}

/*
 * Buffer sharing: IOSurfaces come in as "prime" fds made by
 * b2l_drm_surface_fd (an unlinked sparse file of the surface's size, so
 * Mesa's lseek finds the size); exporting is not supported.
 *
 * Round 172: an app the owner installed makes no file in /private/var/tmp (the
 * kernel's b2l_sandbox_fence.h, round 154): in its own folder's tmp then, as
 * its shaders (b2l_mesa.c). Until here such an app had no picture to draw into
 * and stayed white (Spotube, boot 184: 4096 refusals in a minute).
 */
static int
surface_file(char *path, size_t room)
{
	static int own;         /* the first place refused once: not asked again */
	int fd = -1;

	if (!__atomic_load_n(&own, __ATOMIC_RELAXED)) {
		snprintf(path, room, "/private/var/tmp/b2l-surface-XXXXXX");
		fd = mkstemp(path);
	}
	const int why = errno;
	const char *home = fd < 0 ? getenv("HOME") : NULL;
	if (home != NULL && strstr(home, "/Containers/Data/") != NULL &&
	    snprintf(path, room, "%s/tmp/b2l-surface-XXXXXX", home) < (int)room) {
		fd = mkstemp(path);
		if (fd >= 0) {
			__atomic_store_n(&own, 1, __ATOMIC_RELAXED);
		} else {
			errno = why;
		}
	}
	return fd;
}

static int
surface_fd(uint32_t surface_id, uint64_t bytes, int read_only)
{
	char path[1024];
	int fd = surface_file(path, sizeof(path));
	if (fd < 0) {
		return -1;
	}
	unlink(path);
	struct stat st;
	if (ftruncate(fd, (off_t)bytes) != 0 || fstat(fd, &st) != 0) {
		close(fd);
		return -1;
	}
	pthread_mutex_lock(&surface_fds.lock);
	unsigned i = 0;
	while (i < SURFACE_FDS && surface_fds.e[i].id != 0) {
		i++;
	}
	if (i < SURFACE_FDS) {
		surface_fds.e[i].fd = fd;
		surface_fds.e[i].dev = st.st_dev;
		surface_fds.e[i].ino = st.st_ino;
		surface_fds.e[i].id = surface_id;
		surface_fds.e[i].read_only = read_only;
	}
	pthread_mutex_unlock(&surface_fds.lock);
	if (i == SURFACE_FDS) {
		close(fd);
		return -1;
	}
	return fd;
}

int
b2l_drm_surface_fd(uint32_t surface_id, uint64_t bytes)
{
	return surface_fd(surface_id, bytes, 0);
}

int
b2l_drm_surface_fd_read(uint32_t surface_id, uint64_t bytes)
{
	return surface_fd(surface_id, bytes, 1);
}

void
b2l_drm_surface_fd_close(int fd)
{
	pthread_mutex_lock(&surface_fds.lock);
	for (unsigned i = 0; i < SURFACE_FDS; i++) {
		if (surface_fds.e[i].id != 0 && surface_fds.e[i].fd == fd) {
			surface_fds.e[i].id = 0;
		}
	}
	pthread_mutex_unlock(&surface_fds.lock);
	close(fd);
}

int
drmPrimeHandleToFD(int fd, uint32_t handle, uint32_t flags, int *prime_fd)
{
	(void)fd;
	(void)handle;
	(void)flags;
	(void)prime_fd;
	return fail(ENOSYS);
}

int
drmPrimeFDToHandle(int fd, int prime_fd, uint32_t *handle)
{
	struct stat st;
	uint32_t id = 0;
	int read_only = 0;
	if (!ours(fd) || fstat(prime_fd, &st) != 0) {
		return fail(EBADF);
	}
	pthread_mutex_lock(&surface_fds.lock);
	for (unsigned i = 0; i < SURFACE_FDS; i++) {
		if (surface_fds.e[i].id != 0 && surface_fds.e[i].dev == st.st_dev && surface_fds.e[i].ino == st.st_ino) {
			id = surface_fds.e[i].id;
			read_only = surface_fds.e[i].read_only;
		}
	}
	pthread_mutex_unlock(&surface_fds.lock);
	if (id == 0) {
		return fail(EBADF);
	}
	uint64_t in[1] = { id | (read_only ? B2L_MALI_IMPORT_READ : 0) }, out[8] = { 0 };
	uint32_t count = 8;
	pthread_mutex_lock(&drm.lock);
	/* As DRM does for one dma-buf: the same handle while it is open
	 * (panfrost_bo_import asks twice, then closes it once). Round 139: one
	 * that may be drawn into does for sampling too, not the other way round. */
	for (uint32_t h = 1; h <= drm.top; h++) {
		if (drm.bos[h].live && drm.bos[h].surface == id && (read_only || !drm.bos[h].read_only)) {
			*handle = h;
			pthread_mutex_unlock(&drm.lock);
			return 0;
		}
	}
	kern_return_t kr = IOConnectCallMethod(drm.connection, kB2LMaliBoImport, in, 1, NULL, 0, out, &count, NULL, NULL);
	if (kr != KERN_SUCCESS || out[0] == 0 || out[0] > B2L_MALI_MAX_BOS) {
		pthread_mutex_unlock(&drm.lock);
		b2l_drm_note("libdrm: surface %u import refused kr=0x%x", id, kr);
		return fail(ENOMEM);
	}
	if (out[0] > drm.top) {
		drm.top = (uint32_t)out[0];
	}
	struct bo *bo = &drm.bos[out[0]];
	memset(bo, 0, sizeof(*bo));
	bo->va = out[1];
	bo->size = out[2];
	bo->flags = PANFROST_BO_NOEXEC;
	bo->live = 1;
	bo->surface = id;
	bo->read_only = read_only;
	*handle = (uint32_t)out[0];
	pthread_mutex_unlock(&drm.lock);
	/* (round 136: a process's first four, not every one: 322 lines in boot 139) */
	static unsigned imported;         /* (a line more or less when two threads meet here) */
	if (imported < 4) {
		imported++;
		b2l_drm_detail("libdrm: surface %u (%llux%llu, %llu bytes a row, format %c%c%c%c) is handle %llu at 0x%llx",
		    id, (unsigned long long)out[4], (unsigned long long)out[5], (unsigned long long)out[3],
		    (char)(out[6] >> 24), (char)(out[6] >> 16), (char)(out[6] >> 8), (char)out[6],
		    (unsigned long long)out[0], (unsigned long long)out[1]);
	}
	return 0;
}

/* The ioctls. */

static uint64_t
param(uint32_t which, int *known)
{
	const struct b2l_mali_props *p = &drm.props;
	*known = 1;
	if (which >= DRM_PANFROST_PARAM_TEXTURE_FEATURES0 && which <= DRM_PANFROST_PARAM_TEXTURE_FEATURES3) {
		return p->texture_features[which - DRM_PANFROST_PARAM_TEXTURE_FEATURES0];
	}
	if (which >= DRM_PANFROST_PARAM_JS_FEATURES0 && which <= DRM_PANFROST_PARAM_JS_FEATURES15) {
		return p->js_features[which - DRM_PANFROST_PARAM_JS_FEATURES0];
	}
	switch (which) {
	case DRM_PANFROST_PARAM_GPU_PROD_ID: return p->gpu_id >> 16;
	case DRM_PANFROST_PARAM_GPU_REVISION: return p->gpu_id & 0xffff;
	case DRM_PANFROST_PARAM_SHADER_PRESENT: return p->shader_present;
	case DRM_PANFROST_PARAM_TILER_PRESENT: return p->tiler_present;
	case DRM_PANFROST_PARAM_L2_PRESENT: return p->l2_present;
	case DRM_PANFROST_PARAM_STACK_PRESENT: return p->stack_present;
	case DRM_PANFROST_PARAM_AS_PRESENT: return p->as_present;
	case DRM_PANFROST_PARAM_JS_PRESENT: return p->js_present;
	case DRM_PANFROST_PARAM_L2_FEATURES: return p->l2_features;
	case DRM_PANFROST_PARAM_CORE_FEATURES: return p->core_features;
	case DRM_PANFROST_PARAM_TILER_FEATURES: return p->tiler_features;
	case DRM_PANFROST_PARAM_MEM_FEATURES: return p->mem_features;
	case DRM_PANFROST_PARAM_MMU_FEATURES: return p->mmu_features;
	case DRM_PANFROST_PARAM_THREAD_FEATURES: return p->thread_features;
	case DRM_PANFROST_PARAM_MAX_THREADS: return p->thread_max_threads;
	case DRM_PANFROST_PARAM_THREAD_MAX_WORKGROUP_SZ: return p->thread_max_workgroup;
	case DRM_PANFROST_PARAM_THREAD_MAX_BARRIER_SZ: return p->thread_max_barrier;
	case DRM_PANFROST_PARAM_COHERENCY_FEATURES: return p->coherency_features;
	case DRM_PANFROST_PARAM_NR_CORE_GROUPS: return (uint64_t)__builtin_popcountll(p->l2_present);
	case DRM_PANFROST_PARAM_THREAD_TLS_ALLOC: return p->thread_tls_alloc;
	case DRM_PANFROST_PARAM_AFBC_FEATURES: return p->afbc_features;
	default:
		*known = 0;
		return 0;
	}
}

/* Copy GPU memory at va through the process's mapping of its buffer object. */
static int
bo_read(uint64_t va, void *out, size_t bytes)
{
	for (uint32_t h = 1; h <= drm.top; h++) {
		struct bo *bo = &drm.bos[h];
		if (bo->live && bo->cpu != NULL && va >= bo->va && va + bytes <= bo->va + bo->size) {
			memcpy(out, bo->cpu + (va - bo->va), bytes);
			return 1;
		}
	}
	return 0;
}

/*
 * Boot 39 diagnostic: the jobs of the first submissions as the GPU left them.
 * Each job header starts with the exception status the GPU writes back (1
 * done, 0 never reached) and holds the type, the index and the next job.
 * Round 136: only of the chains that did not end well (they are run one at a
 * time, when b2l_gpu_async is off), the first 300 of them; every process's
 * first 300 chains made some three hundred lines a boot.
 */
#define CHAIN_LOGGED 300
static void
chain_note(const struct drm_panfrost_submit *args, uint64_t status)
{
	char line[200];
	int n = snprintf(line, sizeof(line), "libdrm: sub %llu req=%u st=%llx jc=%llx:", (unsigned long long)drm.jobs,
	    args->requirements, (unsigned long long)status, (unsigned long long)args->jc);
	uint64_t va = args->jc;
	for (unsigned i = 0; i < 12 && va != 0 && n > 0 && n < (int)sizeof(line) - 24; i++) {
		uint32_t h[8];
		if (!bo_read(va, h, sizeof(h))) {
			n += snprintf(line + n, sizeof(line) - n, " ?%llx", (unsigned long long)va);
			break;
		}
		n += snprintf(line + n, sizeof(line) - n, " t%u/%u:%x", (h[4] >> 1) & 0x7f, h[4] >> 16, h[0]);
		va = (uint64_t)h[6] | (uint64_t)h[7] << 32;
	}
	b2l_drm_note("%s", line);
}

/*
 * Boot 42 diagnostic: after every submit, every CPU-mapped buffer object
 * (not the tiler heap, which has no CPU mapping) written to the file named by
 * B2L_DRM_DUMP, 16 bytes a line, all-zero lines left out. Boot 41's trace
 * showed lost and right draws with identical descriptors; this shows the
 * vertex data, the positions the vertex shaders wrote and the targets.
 */
static FILE *dump_file;
static void
dump_bos(const struct drm_panfrost_submit *args, uint64_t status)
{
	const char *path = getenv("B2L_DRM_DUMP");
	if (path == NULL || path[0] != '/') {
		return;
	}
	if (dump_file == NULL && (dump_file = fopen(path, "w")) == NULL) {
		return;
	}
	fprintf(dump_file, "=== submit %llu req=%u jc=%llx status=%llx\n", (unsigned long long)drm.jobs,
	    args->requirements, (unsigned long long)args->jc, (unsigned long long)status);
	for (uint32_t h = 1; h <= drm.top; h++) {
		struct bo *bo = &drm.bos[h];
		if (!bo->live || bo->cpu == NULL || (bo->flags & PANFROST_BO_HEAP)) {
			continue;
		}
		fprintf(dump_file, "bo %u va %llx size %llx flags %x\n", h, (unsigned long long)bo->va,
		    (unsigned long long)bo->size, bo->flags);
		const volatile uint32_t *w = (const volatile uint32_t *)bo->cpu;
		for (uint64_t i = 0; i + 4 <= bo->size / 4; i += 4) {
			uint32_t a = w[i], b = w[i + 1], c = w[i + 2], d = w[i + 3];
			if (a | b | c | d) {
				fprintf(dump_file, "%llx: %08x %08x %08x %08x\n", (unsigned long long)(bo->va + i * 4), a, b, c,
				    d);
			}
		}
	}
	fflush(dump_file);
}

uint64_t
b2l_drm_chains(void)
{
	return __atomic_load_n(&drm.jobs, __ATOMIC_RELAXED);
}

static int
submit(struct drm_panfrost_submit *args)
{
	const uint32_t *in_syncs = (const uint32_t *)(uintptr_t)args->in_syncs;
	for (uint32_t i = 0; i < args->in_sync_count; i++) {
		if (sync_get(in_syncs[i]) == NULL) {
			return fail(ENOENT);
		}
	}
	if (args->out_sync != 0 && sync_get(args->out_sync) == NULL) {
		return fail(ENOENT);
	}
	uint64_t in[2] = { args->jc, args->requirements & PANFROST_JD_REQ_FS ? B2L_MALI_REQ_FS : 0 };
	if (drm.beside) {
		in[1] |= (args->requirements >> 8) & B2L_MALI_REQ_MARKS;        /* patch_pan_beside.py */
	}
	/* Experiment (boot 42): the kernel cleans every GPU cache and drops the TLB first. */
	const char *flush = getenv("B2L_DRM_FLUSH");
	if (flush != NULL && flush[0] == '1') {
		in[1] |= B2L_MALI_REQ_FLUSH;
	}
	uint64_t out[2] = { 0, 0 };
	uint32_t count = 2;
	if (drm.async) {
		/* Boot 97: queued; the out sync object waits for its number. */
		count = 1;
		kern_return_t kr = IOConnectCallMethod(drm.connection, kB2LMaliJobQueue, in, 2, NULL, 0, out, &count, NULL,
		    NULL);
		if (kr != KERN_SUCCESS || count != 1) {
			if (drm.faults++ < MAX_LOGGED) {
				b2l_drm_note("libdrm: queueing jc=0x%llx refused kr=0x%x", (unsigned long long)args->jc, kr);
			}
			return fail(EIO);
		}
		drm.jobs++;
		drm.last_seq = out[0];
		/* Boot 98: WAIT_BO waits for the chains that name a buffer, as Linux's
		 * reservation objects do, not for every chain queued (boot 98's draw_vbo
		 * still slept in WAIT_BO for work that had nothing to do with it). */
		const uint32_t *named = (const uint32_t *)(uintptr_t)args->bo_handles;
		for (uint32_t i = 0; named != NULL && i < args->bo_handle_count; i++) {
			struct bo *used = bo_get(named[i]);
			if (used != NULL) {
				used->last_seq = out[0];
			}
		}
		if (args->out_sync != 0) {
			drm.syncs[args->out_sync] = SYNC_PENDING;
			drm.sync_seq[args->out_sync] = out[0];
		}
		if (drm.jobs % 20000 == 0) {
			b2l_drm_note("libdrm: %llu chains queued; %llu waits for them slept %llu ms, %llu more on a thread of their "
			    "own %llu ms", (unsigned long long)drm.jobs, (unsigned long long)drm.waits,
			    (unsigned long long)(drm.wait_us / 1000), (unsigned long long)drm.aside,
			    (unsigned long long)(drm.aside_us / 1000));
		}
		return 0;
	}
	kern_return_t kr = IOConnectCallMethod(drm.connection, kB2LMaliJobSubmit, in, 2, NULL, 0, out, &count, NULL,
	    NULL);
	if (kr != KERN_SUCCESS) {
		if (drm.faults++ < MAX_LOGGED) {
			b2l_drm_note("libdrm: submit jc=0x%llx refused kr=0x%x", (unsigned long long)args->jc, kr);
		}
		return fail(EIO);
	}
	drm.jobs++;
	/* A faulted job is reported like Linux does: through the log, not the ioctl. */
	if (out[0] != B2L_MALI_STATUS_DONE && drm.faults++ < MAX_LOGGED) {
		b2l_drm_note("libdrm: job %llu jc=0x%llx req=%u status=0x%llx", (unsigned long long)drm.jobs,
		    (unsigned long long)args->jc, args->requirements, (unsigned long long)out[0]);
	}
	if (out[0] != B2L_MALI_STATUS_DONE && drm.faults <= CHAIN_LOGGED) {
		chain_note(args, out[0]);
	}
	dump_bos(args, out[0]);
	if (args->out_sync != 0) {
		drm.syncs[args->out_sync] = SYNC_SIGNALED;
	}
	return 0;
}

static int
ioctl_locked(unsigned long request, void *arg)
{
	switch (request) {
	case DRM_IOCTL_PANFROST_GET_PARAM: {
		struct drm_panfrost_get_param *a = arg;
		int known;
		a->value = param(a->param, &known);
		return known ? 0 : fail(EINVAL);
	}
	case DRM_IOCTL_PANFROST_CREATE_BO:
		return bo_create(arg);
	case DRM_IOCTL_PANFROST_MMAP_BO: {
		struct drm_panfrost_mmap_bo *a = arg;
		if (bo_get(a->handle) == NULL) {
			return fail(ENOENT);
		}
		a->offset = (uint64_t)a->handle << 32;
		return 0;
	}
	case DRM_IOCTL_PANFROST_GET_BO_OFFSET: {
		struct drm_panfrost_get_bo_offset *a = arg;
		struct bo *bo = bo_get(a->handle);
		if (bo == NULL) {
			return fail(ENOENT);
		}
		a->offset = bo->va;
		return 0;
	}
	case DRM_IOCTL_PANFROST_SUBMIT:
		return submit(arg);
	case DRM_IOCTL_PANFROST_WAIT_BO: {
		/* Boot 97: every chain submitted so far, by the absolute deadline (0: just ask). */
		struct drm_panfrost_wait_bo *a = arg;
		struct bo *bo = bo_get(a->handle);
		if (bo == NULL) {
			return fail(ENOENT);
		}
		/* Boot 98: the chains that named this buffer; none (0) is done already. */
		if (!drm.async || bo->last_seq <= drm.done_seq) {
			return 0;
		}
		return chain_wait(bo->last_seq, a->timeout_ns) ? 0 : fail(a->timeout_ns <= 0 ? EBUSY : ETIMEDOUT);
	}
	case DRM_IOCTL_PANFROST_MADVISE: {
		struct drm_panfrost_madvise *a = arg;
		if (bo_get(a->handle) == NULL) {
			return fail(ENOENT);
		}
		a->retained = 1;        /* nothing is ever purged */
		return 0;
	}
	case DRM_IOCTL_GEM_CLOSE:
		return bo_close(((struct drm_gem_close *)arg)->handle);
	case DRM_IOCTL_SYNCOBJ_CREATE: {
		struct drm_syncobj_create *a = arg;
		return sync_new(a->flags & DRM_SYNCOBJ_CREATE_SIGNALED ? SYNC_SIGNALED : SYNC_UNSIGNALED, &a->handle);
	}
	case DRM_IOCTL_SYNCOBJ_DESTROY:
		return sync_set(&((struct drm_syncobj_destroy *)arg)->handle, 1, SYNC_FREE);
	case DRM_IOCTL_SYNCOBJ_RESET: {
		struct drm_syncobj_array *a = arg;
		return sync_set((const uint32_t *)(uintptr_t)a->handles, a->count_handles, SYNC_UNSIGNALED);
	}
	case DRM_IOCTL_SYNCOBJ_SIGNAL: {
		struct drm_syncobj_array *a = arg;
		return sync_set((const uint32_t *)(uintptr_t)a->handles, a->count_handles, SYNC_SIGNALED);
	}
	case DRM_IOCTL_SYNCOBJ_WAIT: {
		struct drm_syncobj_wait *a = arg;
		return sync_wait((const uint32_t *)(uintptr_t)a->handles, a->count_handles, a->timeout_nsec, a->flags,
		    &a->first_signaled);
	}
	default:
		return fail(ENOTTY);
	}
}

int
drmIoctl(int fd, unsigned long request, void *arg)
{
	if (!ours(fd)) {
		int ret;
		do {
			ret = ioctl(fd, request, arg);
		} while (ret == -1 && (errno == EINTR || errno == EAGAIN));
		return ret;
	}
	pthread_mutex_lock(&drm.lock);
	int ret = ioctl_locked(request, arg);
	pthread_mutex_unlock(&drm.lock);
	return ret;
}
