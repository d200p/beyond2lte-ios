/* SPDX-License-Identifier: MIT */
/*
 * S10 port: the B2LMali libdrm's own entry points. b2l_drm_open gives a DRM fd
 * for panfrost_create_screen; Mesa's os_mmap/os_munmap are redirected to the
 * other two by the build script (src/util/os_mman.h), so that mapping a buffer
 * object at its MMAP_BO offset maps the kernel's memory for it.
 */
#ifndef B2L_DRM_H
#define B2L_DRM_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

int b2l_drm_open(void);
void *b2l_drm_mmap(void *addr, size_t length, int prot, int flags, int fd, int64_t offset);
int b2l_drm_munmap(void *addr, size_t length);
void b2l_drm_note(const char *format, ...) __attribute__((format(printf, 1, 2)));

/*
 * Round 151: what went well, said only with b2l_mtl_trace=1 among the boot arguments (userspace/b2l-metal.c's word for
 * its traces). Two lines in five of boot 161's kernel log were of this library: every shader translated, every pipeline
 * with what it binds, each with a call into the kernel. What fails, and the figures of 600 command buffers, are still said.
 */
bool b2l_drm_talks(void);
#define b2l_drm_detail(...) do { if (b2l_drm_talks()) { b2l_drm_note(__VA_ARGS__); } } while (0)
/*
 * An IOSurface as a dma-buf for Mesa (resource_from_handle with
 * WINSYS_HANDLE_TYPE_FD): an fd whose size (lseek to the end) is bytes, which
 * drmPrimeFDToHandle turns into a buffer object mapping the surface. The fd
 * belongs to the caller; b2l_drm_surface_fd_close closes it. -1 on failure.
 */
int b2l_drm_surface_fd(uint32_t surface_id, uint64_t bytes);
/* Round 139: the same for a surface that is only sampled: the kernel neither marks it as drawn after each job nor has
 * the CPU's next lock of it wait for the GPU (B2L_MALI_IMPORT_READ). */
int b2l_drm_surface_fd_read(uint32_t surface_id, uint64_t bytes);
void b2l_drm_surface_fd_close(int fd);
/* Round 144: job chains this process has submitted. */
uint64_t b2l_drm_chains(void);
/*
 * Round 148 (b2l_ahead.h): may this process go on while the GPU draws what it submitted? The kernel says so to the one
 * that shows the pictures. The last chain submitted (0: they are run inside each submit), and the wait for one, for a
 * thread that has nothing else to do; what was closed meanwhile goes there too.
 */
bool b2l_drm_ahead(void);
uint64_t b2l_drm_last_chain(void);
void b2l_drm_wait_chain(uint64_t seq);
/*
 * Round 170 (patch_pan_beside.py): does this process say of its chains what may run beside what? Only backboardd, whose
 * passes are few triangles and many, and only when the kernel knows the marks. b2l_drm_heap_part gives a pass's geometry the next
 * part of the tiler heap, 1 to B2L_MALI_HEAP_PARTS, and where in the heap it is; 0, and nothing else touched: the whole heap.
 */
bool b2l_drm_beside(void);
unsigned b2l_drm_heap_part(uint64_t *from, uint64_t *bytes);

#ifdef __cplusplus
}
#endif

#endif
