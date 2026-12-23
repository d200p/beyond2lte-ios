// SPDX-License-Identifier: BSD-2-Clause
/*
 * Core Animation translation layer, loaded into backboardd only.
 *
 * It hooks CA::OGL::SWContext::draw_elements. Draws that can be translated are
 * sampled in shadow mode: the GPU draws into a private copy of the destination,
 * the CPU draws the real pixels, and the two are compared and timed per kind of
 * draw. Only the kinds this has proven, listed in live_kind(), then run on the
 * GPU for real, and only where it beats the CPU. Those kinds keep being sampled,
 * and any failure falls back to the CPU draw.
 *
 * The draw hooks' addresses are for the iOS 26.6.2 (23G90) shared cache; the
 * GLES path's are in gles_builds[], for 23G90 and iOS 27.2.1 (24B156). All are
 * checked by cache UUID and by the bytes being replaced; on any mismatch
 * nothing is patched.
 */
#include <CoreFoundation/CoreFoundation.h>
#include <mach-o/dyld.h>
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <libkern/OSCacheControl.h>
#include <math.h>
#include <pthread.h>
#include <sched.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <pthread/qos.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <time.h>
#include "b2l_flush_rect.h"
#include "b2l_mali_draw.h"
#include "b2l_mali_uapi.h"

typedef mach_port_t io_object_t, io_service_t, io_connect_t;
extern const mach_port_t kIOMainPortDefault;
extern CFMutableDictionaryRef IOServiceMatching(const char *name);
extern io_service_t IOServiceGetMatchingService(mach_port_t port, CFDictionaryRef matching);
extern kern_return_t IOServiceOpen(io_service_t service, task_port_t task, uint32_t type, io_connect_t *connect);
extern kern_return_t IOObjectRelease(io_object_t object);
extern kern_return_t IOConnectCallMethod(io_connect_t c, uint32_t selector, const uint64_t *in, uint32_t in_count,
    const void *struct_in, size_t struct_in_size, uint64_t *out, uint32_t *out_count, void *struct_out, size_t *struct_out_size);
extern kern_return_t IOConnectMapMemory64(io_connect_t c, uint32_t type, task_port_t task, mach_vm_address_t *address,
    mach_vm_size_t *size, uint32_t options);
extern bool _dyld_get_shared_cache_uuid(uuid_t uuid);
extern kern_return_t IOServiceClose(io_connect_t connect);
extern kern_return_t IOConnectUnmapMemory64(io_connect_t c, uint32_t type, task_port_t task, mach_vm_address_t address);
#define B2L_MAP_ANYWHERE        0x001u  /* kIOMapAnywhere */
#define B2L_MAP_WRITE_COMBINE   0x400u  /* kIOMapWriteCombineCache */

#define CACHE_UUID "\xcc\x67\x0b\x30\x8f\xdb\x34\xda\xaf\xab\x7a\xee\x12\x51\x38\x4b"
#define QC_BASE    0x183ed7000ull
#define DRAW_ENTRY 0x18410de88ull
#define PREPARE_DESTINATION 0x183f0e788ull      /* CA::OGL::Context::prepare_destination_() */
#define MARKED_DESTINATION  0x183f07bdcull      /* CA::OGL::Context::marked_destination() */

/* CA::OGL::Context */
#define CX_STATE        0x010   /* current state */
#define CX_SCISSOR      0x020   /* int x, y, w, h */
#define CX_SCISSOR_ON   0x040   /* byte */
#define CX_DEST_FLAGS   0x578   /* u16; bit 9: detached layers pending */
#define CX_DEST_LEVEL   0x2ac
#define CX_DRAW_COUNTS  0x4f8   /* two u32: draws, indices */
#define CX_DEST_LIST    0x2b0   /* differing pointers: destination needs preparing */
#define CX_TRANSFORM    0x568   /* vertices pass through this when set */
/* What the rasterizer draws into: its bounds and the pixel at their corner. */
#define CX_CUR_BASE     0x9a8
#define CX_CUR_PLANE2   0x9b0   /* a separate second plane, unsupported */
#define CX_CUR_STRIDE   0x9b8
#define CX_CUR_BITS     0x9c8
#define CX_CUR_X0       0x9d0
#define CX_CUR_X1       0x9d4
#define CX_CUR_Y0       0x9d8
#define CX_CUR_Y1       0x9dc
/* Current state */
#define ST_KIND    0x10         /* byte: function, selects the texture units */
#define ST_IMAGE   0x11         /* byte per unit: image function */
#define ST_UNIT    0x90         /* u16 per unit: 1, 2 image; 3 surface */
#define ST_BIND    0xb0         /* pointer per unit */
#define ST_BLEND   0x1f0        /* index into SW::Blend */
#define ST_BLENDON 0x1f1        /* bit 0: blending on; SW ignores the others */
/* CA::OGL::Surface, unit type 3 */
#define SF_SIZE    0x38         /* int w, h */
#define SF_STRIDE  0x98         /* signed */
#define SF_DATA    0xa0         /* first row in sampling order */
#define SF_FILTER  0xc0
/* CA::OGL::Image, unit types 1 and 2, and the texture behind it */
#define IM_TEXTURE 0x08
#define IM_VALID   0x70         /* byte: 1 when the texture is usable */
#define TX_SIZE    0x10         /* int w, h */
#define TX_DATA    0x70
#define TX_FORMAT  0xa8         /* byte */
#define TX_STRIDE  0xb0

#define BLEND_COPY  1
#define BLEND_SOVER 3
#define BLEND_ADD 12
#define IMAGE_FORMAT_MASK 9
#define IMAGE_FORMAT_RGBA8 11
#define IMAGE_FORMAT_RGBA16F 13
#define IMAGE_IDENTITY 0
#define UNIT_SURFACE 3
#define VERTEX_WORDS 12         /* position vec4, texture vec4, RGBA half floats */
#define MIN_SHADOW_PIXELS (64 * 64)
#define SHADOW_PER_WINDOW 200   /* compared draws in one 5 s window */
#define SHADOW_PER_KEY 12       /* so one busy kind cannot use them all */
#define WRONG_PER_KEY 3
#define LIVE_MIN_PIXELS 100000  /* below this the CPU is as fast */
#define LIVE_SAMPLES 1          /* live kinds still compared in each 5 s */
#define SHADOW_MAX_W 1440
#define SHADOW_MAX_H 3040
#define SHADOW_BYTES ((uint64_t)SHADOW_MAX_W * 4 * SHADOW_MAX_H)
#define STAGE_BYTES (16ull * 1024 * 1024) /* images whose rows the GPU cannot read in place */
#define MAX_QUADS 48
#define PASS_DRAWS (MAX_QUADS + 1)
#define TOLERANCE 2
#ifndef B2L_GPU_JOIN
#define B2L_GPU_JOIN 0          /* S10: fork build 0148 batch joining, see draw_hook */
#endif
/*
 * S10: row alignment the translator asks of destinations and of textures read
 * in place. 16 (boot 26) made the Mali fault with DATA_INVALID (0x58) on the
 * first shadow pass: 64 is a hardware requirement. Core Animation's own
 * surfaces get 64-byte rows instead (see install_stride64).
 */
#ifndef B2L_GPU_ROW_ALIGN
#define B2L_GPU_ROW_ALIGN 64
#endif
/*
 * S10: hooks into Core Animation (draw_elements, the pre-hooks, the blur entry
 * points) and its 64-byte surface rows. Off: in boot 33 the material glitches
 * stayed with the GPU blur and live draws off, and new striped bars came after
 * the first display off, while all the library still did was hook and change
 * surface rows. With 0 the library only keeps the GPU client open, which the
 * kernel's screen copy on the Mali needs.
 */
#ifndef B2L_GPU_HOOKS
#define B2L_GPU_HOOKS 0
#endif
/*
 * S10: gaussian_blur on the GPU (see gpu_blur). Off for an A/B test: build 31
 * still showed material glitches in Settings (the bar's backdrop unblurred and
 * from an older scroll position, or a dark band), with only kind 1 live and
 * this blur left on the GPU. On the CPU it costs under 1%.
 */
#ifndef B2L_GPU_BLUR
#define B2L_GPU_BLUR 0
#endif
#ifndef B2L_GPU_BATCH
#define B2L_GPU_BATCH 0         /* S10: fork build 0146 open batches, see draw_hook */
#endif
/*
 * S10: draws translated one at a time (shadow compare, then live). 0 leaves
 * every draw to the CPU and only times it for the K lines. Off for the same
 * A/B test as B2L_GPU_BLUR: with both off only the kernel's screen copy is on
 * the GPU. The live draws saved well under 1% of backboardd's CPU.
 */
#ifndef B2L_GPU_DRAWS
#define B2L_GPU_DRAWS 0
#endif
/*
 * S10: one-byte masks (format 9) drawn live. Off: the thin dashed black lines
 * along rectangles came in exactly the boots where these went live (15, 16, 27
 * and 28; 2 in boot 25, which had none), and the draw lock of boot 28 did not
 * remove them. In boot 28 a shadow compare of one caught the GPU reading
 * pixels older than the CPU's, 16 at a time. They stay in shadow mode.
 */
#ifndef B2L_GPU_LIVE_MASKS
#define B2L_GPU_LIVE_MASKS 0
#endif
/*
 * S10: kind 3 drawn live. Off: boot 29 still had the dashed black lines with
 * masks off, and its live draws were kind 3 from surfaces plus kind 1. Kind 3
 * went live in every boot with lines (15, 16, 27, 28, 29: 51 to 1529 draws);
 * boot 25, with 440 kind 1 copies and only 19 kind 3, left none. Kind 3 stays
 * in shadow mode.
 */
#ifndef B2L_GPU_LIVE_KIND3
#define B2L_GPU_LIVE_KIND3 0
#endif
/*
 * S10: the cross-thread draw lock of boot 28 (see draw_read_enter). Off: it
 * did not remove the lines, and while a live pass runs it makes every other
 * render thread wait.
 */
#ifndef B2L_GPU_DRAW_LOCK
#define B2L_GPU_DRAW_LOCK 0
#endif

static const uint32_t ENTRY_WORDS[4] = { 0xd503201f, 0x6db923e9, 0xa9016ffc, 0xa90267fa };

/* Displaced entry instructions, then back into the original body. */
void b2l_draw_original(void *ctx, uint32_t mode, uint32_t count, const uint16_t *indices,
    const void *vertices, uint32_t a, uint32_t b, void *clip);
uint64_t b2l_draw_resume;
__asm__(".text\n.p2align 2\n.globl _b2l_draw_original\n_b2l_draw_original:\n"
    " nop\n stp d9, d8, [sp, #-0x70]!\n stp x28, x27, [sp, #0x10]\n stp x26, x25, [sp, #0x20]\n"
    " adrp x16, _b2l_draw_resume@PAGE\n ldr x16, [x16, _b2l_draw_resume@PAGEOFF]\n br x16\n");

/*
 * S10: Core Animation's CPU Gaussian blur (three box filters per axis), both
 * overloads in the 23G90 cache: (data, rowbytes, width, height, sigma_x,
 * sigma_y, bytes per pixel), which tail-calls the one-sigma form when the two
 * are equal. Each entry jumps to a hook that blurs on the GPU or runs the
 * displaced words here and the original body.
 */
#define BLUR2_ENTRY 0x1840ae1b8ull
#define BLUR1_ENTRY 0x18403cf08ull
static const uint32_t BLUR2_WORDS[4] = { 0xd503201f, 0x6db82beb, 0x6d0123e9, 0xa9026ffc };
static const uint32_t BLUR1_WORDS[4] = { 0xd503201f, 0x6db923e9, 0xa9016ffc, 0xa90267fa };
void b2l_blur2_original(uint8_t *data, long rowbytes, int width, int height, float sx, float sy, unsigned bpp);
void b2l_blur1_original(uint8_t *data, long rowbytes, int width, int height, float sigma, unsigned bpp);
uint64_t b2l_blur2_resume, b2l_blur1_resume;
__asm__(".text\n.p2align 2\n.globl _b2l_blur2_original\n_b2l_blur2_original:\n"
    " nop\n stp d11, d10, [sp, #-0x80]!\n stp d9, d8, [sp, #0x10]\n stp x28, x27, [sp, #0x20]\n"
    " adrp x16, _b2l_blur2_resume@PAGE\n ldr x16, [x16, _b2l_blur2_resume@PAGEOFF]\n br x16\n"
    ".p2align 2\n.globl _b2l_blur1_original\n_b2l_blur1_original:\n"
    " nop\n stp d9, d8, [sp, #-0x70]!\n stp x28, x27, [sp, #0x10]\n stp x26, x25, [sp, #0x20]\n"
    " adrp x16, _b2l_blur1_resume@PAGE\n ldr x16, [x16, _b2l_blur1_resume@PAGEOFF]\n br x16\n");

/*
 * Places where Core Animation reads or writes a destination on the CPU outside
 * draw_elements. Each gets a hook that finishes any pending GPU batch and then
 * runs the displaced entry instructions, as draw_elements does. Every argument
 * register is saved around the call, since the signatures differ.
 */
/*
 * S10: each pre-hook is now a full wrapper, so the function's own time is
 * known: it commits as before, calls the original through its displaced entry
 * words, and records calls and ticks (boot 18: is blur worth the GPU?). The
 * caller's first eight stack slots are copied below the wrapper frame, so
 * arguments passed on the stack sit where the original expects them; x0-x1 and
 * q0-q3 are kept across the timing call on the way out.
 */
#define PREHOOK(name, index, address, w1, w2, w3, i1, i2, i3) \
	uint64_t b2l_resume_##name; \
	void b2l_prehook_##name(void); \
	void b2l_original_##name(void); \
	static const uint32_t name##_WORDS[4] = { 0xd503201f, w1, w2, w3 }; \
	__asm__(".text\n.p2align 2\n.globl _b2l_original_" #name "\n_b2l_original_" #name ":\n" \
	    " nop\n " i1 "\n " i2 "\n " i3 "\n" \
	    " adrp x16, _b2l_resume_" #name "@PAGE\n ldr x16, [x16, _b2l_resume_" #name "@PAGEOFF]\n br x16\n" \
	    ".p2align 2\n.globl _b2l_prehook_" #name "\n_b2l_prehook_" #name ":\n" \
	    " mov x9, sp\n sub sp, sp, #0x130\n stp x29, x30, [sp, #0x40]\n add x29, sp, #0x40\n" \
	    " stp x0, x1, [sp, #0x50]\n stp x2, x3, [sp, #0x60]\n stp x4, x5, [sp, #0x70]\n" \
	    " stp x6, x7, [sp, #0x80]\n str x8, [sp, #0x90]\n" \
	    " stp q0, q1, [sp, #0xa0]\n stp q2, q3, [sp, #0xc0]\n stp q4, q5, [sp, #0xe0]\n stp q6, q7, [sp, #0x100]\n" \
	    " ldp x10, x11, [x9]\n stp x10, x11, [sp]\n ldp x10, x11, [x9, #0x10]\n stp x10, x11, [sp, #0x10]\n" \
	    " ldp x10, x11, [x9, #0x20]\n stp x10, x11, [sp, #0x20]\n ldp x10, x11, [x9, #0x30]\n stp x10, x11, [sp, #0x30]\n" \
	    " mov x0, #" #index "\n bl _b2l_batch_commit_hook\n" \
	    " mov x0, #" #index "\n add x1, sp, #0x50\n add x2, sp, #0xa0\n bl _b2l_hook_enter\n str x0, [sp, #0x120]\n" \
	    " ldp q6, q7, [sp, #0x100]\n ldp q4, q5, [sp, #0xe0]\n ldp q2, q3, [sp, #0xc0]\n ldp q0, q1, [sp, #0xa0]\n" \
	    " ldr x8, [sp, #0x90]\n ldp x6, x7, [sp, #0x80]\n ldp x4, x5, [sp, #0x70]\n ldp x2, x3, [sp, #0x60]\n" \
	    " ldp x0, x1, [sp, #0x50]\n" \
	    " bl _b2l_original_" #name "\n" \
	    " stp x0, x1, [sp, #0x50]\n stp q0, q1, [sp, #0xa0]\n stp q2, q3, [sp, #0xc0]\n" \
	    " mov x0, #" #index "\n ldr x1, [sp, #0x120]\n bl _b2l_hook_timed\n" \
	    " ldp q2, q3, [sp, #0xc0]\n ldp q0, q1, [sp, #0xa0]\n ldp x0, x1, [sp, #0x50]\n" \
	    " ldp x29, x30, [sp, #0x40]\n add sp, sp, #0x130\n ret\n");

uint64_t b2l_hook_enter(uint64_t which, const uint64_t *x, const uint64_t *q);
void b2l_hook_timed(uint64_t which, uint64_t start);

void b2l_batch_commit_hook(uint64_t which);
PREHOOK(clear_region, 5, 0x18410c740ull, 0xd10283ff, 0x6d0423e9, 0xa90567fa,
    "sub sp, sp, #0xa0", "stp d9, d8, [sp, #0x40]", "stp x26, x25, [sp, #0x50]")
PREHOOK(blur_surface, 6, 0x18410c974ull, 0xd10503ff, 0x6d0d2beb, 0x6d0e23e9,
    "sub sp, sp, #0x140", "stp d11, d10, [sp, #0xd0]", "stp d9, d8, [sp, #0xe0]")
PREHOOK(copy_destination, 7, 0x18410d0e4ull, 0xa9bb67fa, 0xa9015ff8, 0xa90257f6,
    "stp x26, x25, [sp, #-0x50]!", "stp x24, x23, [sp, #0x10]", "stp x22, x21, [sp, #0x20]")
PREHOOK(make_buffer_current, 8, 0x18410c420ull, 0xd10243ff, 0xa9055ff8, 0xa90657f6,
    "sub sp, sp, #0x90", "stp x24, x23, [sp, #0x50]", "stp x22, x21, [sp, #0x60]")
PREHOOK(finalize_surface, 9, 0x18410cf60ull, 0xa9be4ff4, 0xa9017bfd, 0x910043fd,
    "stp x20, x19, [sp, #-0x20]!", "stp x29, x30, [sp, #0x10]", "add x29, sp, #0x10")
PREHOOK(swap_begin, 10, 0x183f291fcull, 0xa9be4ff4, 0xa9017bfd, 0x910043fd,
    "stp x20, x19, [sp, #-0x20]!", "stp x29, x30, [sp, #0x10]", "add x29, sp, #0x10")

static const struct {
	const char *name;
	uint64_t address;
	const uint32_t *words;
	void (*stub)(void);
	uint64_t *resume;
} prehooks[] = {
	{ "clear_region", 0x18410c740ull, clear_region_WORDS, b2l_prehook_clear_region, &b2l_resume_clear_region },
	{ "blur_surface", 0x18410c974ull, blur_surface_WORDS, b2l_prehook_blur_surface, &b2l_resume_blur_surface },
	{ "copy_destination", 0x18410d0e4ull, copy_destination_WORDS, b2l_prehook_copy_destination,
	    &b2l_resume_copy_destination },
	{ "make_buffer_current", 0x18410c420ull, make_buffer_current_WORDS, b2l_prehook_make_buffer_current,
	    &b2l_resume_make_buffer_current },
	{ "finalize_surface", 0x18410cf60ull, finalize_surface_WORDS, b2l_prehook_finalize_surface,
	    &b2l_resume_finalize_surface },
	{ "swap_begin", 0x183f291fcull, swap_begin_WORDS, b2l_prehook_swap_begin, &b2l_resume_swap_begin },
};

static io_connect_t connection;

/*
 * S10: a live GPU pass loads whole 16x16 tiles of the destination and writes
 * them back. Core Animation renders on several threads (backboardd used up to
 * 3.7 cores in boot 26), so a CPU draw on another thread could land in those
 * tiles between the load and the write-back and be overwritten with what was
 * there before, often the cleared surface: the thin black, dashed lines along
 * rectangles of boots 15, 16 and 27 (the shadow compare runs on a private copy
 * and never sees it). CPU draws and the pre-hooked functions are readers and
 * run together; a live pass is the writer: it stops new readers and waits for
 * the running ones. A thread already inside a hooked function (depth > 0)
 * never becomes the writer, so the two cannot wait on each other.
 */
static int draw_readers, draw_writer;
static __thread int draw_depth;

static void
draw_read_enter(void)
{
	if (draw_depth++ > 0 || !B2L_GPU_DRAW_LOCK) {
		return;
	}
	for (;;) {
		while (__atomic_load_n(&draw_writer, __ATOMIC_SEQ_CST)) {
			sched_yield();
		}
		__atomic_fetch_add(&draw_readers, 1, __ATOMIC_SEQ_CST);
		if (!__atomic_load_n(&draw_writer, __ATOMIC_SEQ_CST)) {
			return;
		}
		__atomic_fetch_sub(&draw_readers, 1, __ATOMIC_SEQ_CST);
	}
}

static void
draw_read_exit(void)
{
	if (--draw_depth == 0 && B2L_GPU_DRAW_LOCK) {
		__atomic_fetch_sub(&draw_readers, 1, __ATOMIC_SEQ_CST);
	}
}

static void
draw_write_enter(void)
{
	if (!B2L_GPU_DRAW_LOCK) {
		return;
	}
	while (__atomic_exchange_n(&draw_writer, 1, __ATOMIC_SEQ_CST)) {
		sched_yield();
	}
	while (__atomic_load_n(&draw_readers, __ATOMIC_SEQ_CST)) {
		sched_yield();
	}
}

static void
draw_write_exit(void)
{
	if (!B2L_GPU_DRAW_LOCK) {
		return;
	}
	__atomic_store_n(&draw_writer, 0, __ATOMIC_SEQ_CST);
}

/* Per pre-hook (index 5..10): calls, ticks, longest call, for the H line. */
static struct { uint64_t calls, ticks, max; } hook_times[11];
/* S10: GPU and CPU Gaussian blurs per window, for the H line (see gpu_blur). */
static struct { uint64_t gpu, gpu_ticks, cpu, cpu_ticks, failed; } blur_stats;
static unsigned blur_samples;
static void log_line(const char *format, ...);

uint64_t
b2l_hook_enter(uint64_t which, const uint64_t *x, const uint64_t *q)
{
	/* The first blur calls' arguments: registers, and the low lane of each
	 * vector register as a float and a double, to learn the signature. */
	if (which == 6 && __atomic_fetch_add(&blur_samples, 1, __ATOMIC_RELAXED) < 40) {
		float f[4];
		double d[4];
		for (unsigned i = 0; i < 4; i++) {
			memcpy(&f[i], &q[2 * i], sizeof(float));
			memcpy(&d[i], &q[2 * i], sizeof(double));
		}
		log_line("BLUR x0=%llx x1=%llx x2=%llx x3=%llx x4=%llx x5=%llx f=%g,%g,%g,%g d=%g,%g,%g,%g",
		    x[0], x[1], x[2], x[3], x[4], x[5], f[0], f[1], f[2], f[3], d[0], d[1], d[2], d[3]);
	}
	draw_read_enter();
	return mach_absolute_time();
}

void
b2l_hook_timed(uint64_t which, uint64_t start)
{
	if (which >= sizeof(hook_times) / sizeof(hook_times[0])) {
		return;
	}
	uint64_t ticks = mach_absolute_time() - start;
	draw_read_exit();
	__atomic_fetch_add(&hook_times[which].calls, 1, __ATOMIC_RELAXED);
	__atomic_fetch_add(&hook_times[which].ticks, ticks, __ATOMIC_RELAXED);
	uint64_t max = __atomic_load_n(&hook_times[which].max, __ATOMIC_RELAXED);
	while (ticks > max && !__atomic_compare_exchange_n(&hook_times[which].max, &max, ticks, 0,
	    __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {
	}
}

static void
log_line(const char *format, ...)
{
	char text[B2L_MALI_MAX_LOG - 1];
	va_list ap;
	va_start(ap, format);
	int n = vsnprintf(text, sizeof(text), format, ap);
	va_end(ap);
	if (connection != MACH_PORT_NULL && n > 0) {
		IOConnectCallMethod(connection, kB2LMaliLog, NULL, 0, text,
		    (size_t)n < sizeof(text) ? (size_t)n : sizeof(text) - 1, NULL, NULL, NULL, NULL);
	}
}

/* For the orientation's part of this library (b2l-orientation.c); false while there is no connection yet. */
bool b2l_gpu_log(const char *line) __attribute__((visibility("hidden")));
bool
b2l_gpu_log(const char *line)
{
	if (connection == MACH_PORT_NULL) {
		return false;
	}
	log_line("%s", line);
	return true;
}

enum reject {
	R_NONE, R_SHAPE_CALL, R_BLEND, R_ALIGNMENT, R_DETACHED, R_BITS, R_TRANSFORM, R_KIND, R_NOT_QUAD,
	R_GEOMETRY, R_MANY_QUADS, R_FRACTIONAL, R_SMALL, R_TEXTURE, R_TEXTURE_STRIDE, R_TINT, R_ROTATED, R_COUNT
};
static uint32_t rejects[R_COUNT], reject_samples[R_COUNT];

#define MAX_KEYS 96
struct draw_key {
	uint8_t kind, blend, blend_on, image, format, padding;
	uint16_t unit0, unit1;
};
struct draw_stat {
	struct draw_key key;
	uint32_t wrong_logged, why;
	uint32_t draws, compared, exact, close, wrong, failed, live, live_failed;
	uint64_t ticks, gpu_ticks, cpu_ticks, pixels, live_ticks, live_pixels;
};
static struct draw_stat stats[MAX_KEYS];
static unsigned stat_count, compared_in_window;
static uint64_t window_start, ticks_in_draws, draws_total, overflow, thread_busy_us;
static mach_timebase_info_data_t timebase;
static int shadow_ready, shadow_disabled, shadow_busy;
static uint8_t *pass_cpu, *shadow_cpu, *stage_cpu;
static uint64_t pass_va, shadow_va, stage_va, code_va, heap_va;
static uint32_t pass_type, heap_bytes;

#define SHADER_TEXTURED  0x000
#define SHADER_SOLID     0x100
#define SHADER_MODULATED 0x200
#define SHADER_TINTED    0x300

static uint64_t
to_us(uint64_t ticks)
{
	return ticks * timebase.numer / timebase.denom / 1000;
}

static struct draw_stat *
stat_for(const struct draw_key *key)
{
	for (unsigned i = 0; i < stat_count; i++) {
		if (!memcmp(&stats[i].key, key, sizeof(*key))) {
			return &stats[i];
		}
	}
	if (stat_count == MAX_KEYS) {
		overflow++;
		return NULL;
	}
	stats[stat_count].key = *key;
	return &stats[stat_count++];
}

/* Where live draws spend their time, for one report window. */
static struct {
	uint64_t draws, map_ticks, flush_ticks, submit_ticks, drop_ticks, tiler_ns, fragment_ns, commits, commit_ticks;
	/* Why batches ended: cpu draw, other dest, full, self-sample, texture failed, then one per pre-hook. */
	uint64_t why[12];
} live_split;

static void
report(uint64_t now)
{
	/* This thread's CPU time: the draws' share of what the renderer actually did. */
	thread_basic_info_data_t info;
	mach_msg_type_number_t info_count = THREAD_BASIC_INFO_COUNT;
	uint64_t busy_us = 0;
	if (thread_info(mach_thread_self(), THREAD_BASIC_INFO, (thread_info_t)&info, &info_count) == KERN_SUCCESS) {
		busy_us = (uint64_t)info.user_time.seconds * 1000000 + info.user_time.microseconds +
		    (uint64_t)info.system_time.seconds * 1000000 + info.system_time.microseconds;
	}
	log_line("W window_us=%llu draw_us=%llu busy_us=%llu draws=%llu keys=%u overflow=%llu", to_us(now - window_start),
	    to_us(ticks_in_draws), busy_us - thread_busy_us, draws_total, stat_count, overflow);
	thread_busy_us = busy_us;
	if (live_split.draws) {
		log_line("P draws=%llu commits=%llu commit_us=%llu map_us=%llu flush_us=%llu submit_us=%llu drop_us=%llu tiler_us=%llu fragment_us=%llu",
		    live_split.draws, live_split.commits, to_us(live_split.commit_ticks), to_us(live_split.map_ticks),
		    to_us(live_split.flush_ticks), to_us(live_split.submit_ticks), to_us(live_split.drop_ticks),
		    live_split.tiler_ns / 1000, live_split.fragment_ns / 1000);
		log_line("B cpu=%llu dest=%llu full=%llu self=%llu tex=%llu clear=%llu blur=%llu copy=%llu current=%llu finalize=%llu swap=%llu",
		    live_split.why[0], live_split.why[1], live_split.why[2], live_split.why[3], live_split.why[4], live_split.why[5],
		    live_split.why[6], live_split.why[7], live_split.why[8], live_split.why[9], live_split.why[10]);
		memset(&live_split, 0, sizeof(live_split));
	}
	for (unsigned i = 0; i < stat_count; i++) {
		struct draw_stat *s = &stats[i];
		if (s->ticks) {
			log_line("K kind=%u blend=%u/%u image=%u fmt=%u units=%u/%u draws=%u us=%llu cmp=%u exact=%u close=%u wrong=%u fail=%u gpu_us=%llu cpu_us=%llu kpix=%llu why=%u live=%u live_fail=%u live_us=%llu live_kpix=%llu",
			    s->key.kind, s->key.blend, s->key.blend_on, s->key.image, s->key.format, s->key.unit0, s->key.unit1, s->draws,
			    to_us(s->ticks), s->compared, s->exact, s->close, s->wrong, s->failed, to_us(s->gpu_ticks),
			    to_us(s->cpu_ticks), s->pixels / 1000, s->why, s->live, s->live_failed, to_us(s->live_ticks),
			    s->live_pixels / 1000);
		}
		memset(&s->draws, 0, sizeof(*s) - offsetof(struct draw_stat, draws));
	}
	{
		static const char *const names[] = { "clear", "blur", "copy", "current", "finalize", "swap" };
		char line[400];
		int used = snprintf(line, sizeof(line), "H");
		for (unsigned i = 5; i <= 10 && used > 0 && (size_t)used < sizeof(line); i++) {
			uint64_t calls = __atomic_exchange_n(&hook_times[i].calls, 0, __ATOMIC_RELAXED);
			uint64_t ticks = __atomic_exchange_n(&hook_times[i].ticks, 0, __ATOMIC_RELAXED);
			uint64_t max = __atomic_exchange_n(&hook_times[i].max, 0, __ATOMIC_RELAXED);
			used += snprintf(line + used, sizeof(line) - (size_t)used, " %s=%llu/%lluus/max%lluus",
			    names[i - 5], calls, to_us(ticks), to_us(max));
		}
		uint64_t gpu = __atomic_exchange_n(&blur_stats.gpu, 0, __ATOMIC_RELAXED);
		uint64_t gpu_ticks = __atomic_exchange_n(&blur_stats.gpu_ticks, 0, __ATOMIC_RELAXED);
		uint64_t cpu = __atomic_exchange_n(&blur_stats.cpu, 0, __ATOMIC_RELAXED);
		uint64_t cpu_ticks = __atomic_exchange_n(&blur_stats.cpu_ticks, 0, __ATOMIC_RELAXED);
		if (used > 0 && (size_t)used < sizeof(line)) {
			snprintf(line + used, sizeof(line) - (size_t)used, " gblur_gpu=%llu/%lluus gblur_cpu=%llu/%lluus",
			    gpu, to_us(gpu_ticks), cpu, to_us(cpu_ticks));
		}
		log_line("%s", line);
	}
	log_line("R %u %u %u %u %u %u %u %u %u %u %u %u %u %u %u %u", rejects[1], rejects[2], rejects[3], rejects[4], rejects[5],
	    rejects[6], rejects[7], rejects[8], rejects[9], rejects[10], rejects[11], rejects[12], rejects[13], rejects[14],
	    rejects[15], rejects[16]);
	memset(rejects, 0, sizeof(rejects));
	ticks_in_draws = draws_total = 0;
	compared_in_window = 0;
	window_start = now;
}

#define FIELD(base, offset, type) (*(type *)((uintptr_t)(base) + (offset)))

static float
half_to_float(uint16_t h)
{
	return (float)(h >> 15 ? -1 : 1) * ((h & 0x7c00) ? (float)((h & 0x3ff) | 0x400) / 1024.0f *
	    ((h & 0x7c00) >> 10 >= 15 ? (float)(1u << (((h & 0x7c00) >> 10) - 15)) :
	    1.0f / (float)(1u << (15 - ((h & 0x7c00) >> 10)))) : 0.0f);
}

/* An axis-aligned quad as four corners, with one colour. */
struct quad_shape {
	float x0, y0, x1, y1;           /* context coordinates */
	float u[4], v[4];               /* at (x0,y0) (x1,y0) (x0,y1) (x1,y1) */
	uint16_t colour[4];
};

static void (*prepare_destination_function)(void *ctx);
static void (*marked_destination_function)(void *ctx);

static int
read_shape(const uint16_t *indices, const uint32_t *vertices, struct quad_shape *shape)
{
	const float *first = (const float *)(vertices + indices[0] * VERTEX_WORDS);
	float x[4], y[4];
	unsigned i, corner;

	shape->x0 = shape->x1 = first[0];
	shape->y0 = shape->y1 = first[1];
	memcpy(shape->colour, first + 8, sizeof(shape->colour));
	for (i = 0; i < 4; i++) {
		const float *v = (const float *)(vertices + indices[i] * VERTEX_WORDS);
		if (v[2] != 0.0f || v[3] != 1.0f || memcmp(v + 8, shape->colour, sizeof(shape->colour))) {
			return 0;
		}
		x[i] = v[0];
		y[i] = v[1];
		shape->x0 = x[i] < shape->x0 ? x[i] : shape->x0;
		shape->x1 = x[i] > shape->x1 ? x[i] : shape->x1;
		shape->y0 = y[i] < shape->y0 ? y[i] : shape->y0;
		shape->y1 = y[i] > shape->y1 ? y[i] : shape->y1;
	}
	if (shape->x1 <= shape->x0 || shape->y1 <= shape->y0) {
		return 0;
	}
	unsigned seen = 0;
	for (i = 0; i < 4; i++) {
		const float *v = (const float *)(vertices + indices[i] * VERTEX_WORDS);
		if ((x[i] != shape->x0 && x[i] != shape->x1) || (y[i] != shape->y0 && y[i] != shape->y1)) {
			return 0;       /* not axis aligned */
		}
		corner = (x[i] == shape->x1 ? 1u : 0u) | (y[i] == shape->y1 ? 2u : 0u);
		shape->u[corner] = v[4];
		shape->v[corner] = v[5];
		seen |= 1u << corner;
	}
	return seen == 15;
}

/* Clean and invalidate to memory: the GPU is not coherent with the CPU. */
/* A rectangle of a surface to clean and invalidate. */
struct flush_rect {
	const uint8_t *base;
	size_t stride, row_bytes;
	unsigned rows;
};

static void
cache_flush(const struct flush_rect *r)
{
	for (unsigned row = 0; row < r->rows; row++) {
		uintptr_t begin = (uintptr_t)r->base + row * r->stride;
		uintptr_t line = begin & ~(uintptr_t)63, end = begin + r->row_bytes;

		for (; line < end; line += 64) {
			__asm__ volatile ("dc civac, %0" : : "r"(line));
		}
	}
	__asm__ volatile ("dsb sy");
}

static uint64_t
map_range(const void *address, uint64_t bytes)
{
	uint64_t in[2] = { (uint64_t)address, bytes }, va = 0;
	uint32_t count = 1;

	return IOConnectCallMethod(connection, kB2LMaliMapRange, in, 2, NULL, 0, &va, &count, NULL, NULL) ? 0 : va;
}

struct translation {
	struct b2l_mali_quad quads[MAX_QUADS];
	unsigned quad_count;
	const uint8_t *dest;            /* lowest address of the destination */
	uint32_t stride, width, height;
	int dest_bottom_up;
	int x0, y0, x1, y1;             /* covered pixels, memory rows */
	const uint8_t *texture;
	size_t texture_bytes, texture_source_stride;
	int staged;                     /* sampled through stage_cpu, whose rows are aligned */
	unsigned texel_bytes;
	int tinted;                     /* a colour, or a one-channel mask */
	float opacity;
};

/* The texture a draw samples, and what the coordinates need to reach it. */
struct source {
	int surface;
	uint64_t magnitude;
	int64_t stride;
	int width, height, linear, staged;
	unsigned texel_bytes;
	float opacity;
};

/* Exactly the test draw_elements makes before it calls prepare_destination_. */
static void
prepare_destination(void *ctx)
{
	void *top = FIELD(ctx, CX_DEST_LIST, void *), *bound = FIELD(ctx, CX_DEST_LIST + 8, void *);
	uint32_t level = top != NULL ? (FIELD(top, 0x90, uint32_t) >> 1) & 31 : 0;

	if (top != bound || FIELD(ctx, CX_DEST_LEVEL, uint32_t) != level) {
		prepare_destination_function(ctx);
	}
}

/*
 * One quad of the draw, clipped to the rasterizer's bounds. (dx, dy) is the pixel
 * at the destination's first row; rows in memory run the other way if bottom-up.
 */
static enum reject
translate_quad(const uint16_t *indices, const void *vertices, const struct source *src, int solid, int dx, int dy,
    int width, int height, int bottom_up, int cx0, int cy0, int cx1, int cy1, uint16_t *colour,
    struct b2l_mali_quad *g, int *box)
{
	struct quad_shape q;

	if (!read_shape(indices, vertices, &q)) {
		if (reject_samples[R_NOT_QUAD]++ < 4) {
			const uint32_t *v = vertices;
			log_line("Q %u,%u,%u,%u %08x %08x %08x %08x c=%08x %08x / %08x %08x %08x %08x c=%08x %08x", indices[0], indices[1],
			    indices[2], indices[3], v[0], v[1], v[2], v[3], v[8], v[9], v[12], v[13], v[14], v[15], v[20], v[21]);
		}
		return R_NOT_QUAD;
	}
	memcpy(colour, q.colour, sizeof(q.colour));
	/* Only whole pixels translate: partial edges are antialiased on the CPU. */
	int qx0 = (int)q.x0, qx1 = (int)q.x1, qy0 = (int)q.y0, qy1 = (int)q.y1;
	if ((float)qx0 != q.x0 || (float)qx1 != q.x1 || (float)qy0 != q.y0 || (float)qy1 != q.y1) {
		return R_FRACTIONAL;
	}
	int rx0 = qx0 > cx0 ? qx0 : cx0, rx1 = qx1 < cx1 ? qx1 : cx1;
	int ry0 = qy0 > cy0 ? qy0 : cy0, ry1 = qy1 < cy1 ? qy1 : cy1;
	if (rx1 <= rx0 || ry1 <= ry0) {
		g->x0 = g->x1 = 0;      /* fully clipped: nothing to draw */
		return R_NONE;
	}
	int x0 = rx0 - dx, x1 = rx1 - dx, y0 = ry0 - dy, y1 = ry1 - dy;
	float gy0 = bottom_up ? (float)(height - y0) : (float)y0;
	float gy1 = bottom_up ? (float)(height - y1) : (float)y1;
	(void)width;
	g->x0 = b2l_int_float((uint32_t)x0);
	g->x1 = b2l_int_float((uint32_t)x1);
	memcpy(&g->y0, &gy0, 4);
	memcpy(&g->y1, &gy1, 4);
	int my0 = bottom_up ? height - y1 : y0, my1 = bottom_up ? height - y0 : y1;
	box[0] = x0 < box[0] ? x0 : box[0];
	box[1] = my0 < box[1] ? my0 : box[1];
	box[2] = x1 > box[2] ? x1 : box[2];
	box[3] = my1 > box[3] ? my1 : box[3];
	box[4] += (x1 - x0) * (y1 - y0);
	if (solid) {
		return R_NONE;
	}

	/* Coordinates are pixels or normalized; their range tells which. */
	int pixels = 0;
	for (int i = 0; i < 4; i++) {
		pixels |= q.u[i] > 1.001f || q.v[i] > 1.001f;
	}
	float su = pixels ? 1.0f / (float)src->width : 1.0f, sv = pixels ? 1.0f / (float)src->height : 1.0f;
	float cu[4], cv[4];
	for (int i = 0; i < 4; i++) {
		cu[i] = q.u[i] * su;
		cv[i] = q.v[i] * sv;
		if (src->stride < 0) {
			cv[i] = 1.0f - cv[i];
		}
	}
	/* The pass builder takes a rectangle: reject rotated or sheared mappings. */
	if (cu[0] != cu[2] || cu[1] != cu[3] || cv[0] != cv[1] || cv[2] != cv[3]) {
		return R_ROTATED;
	}
	float du = (cu[1] - cu[0]) / (q.x1 - q.x0), dv = (cv[2] - cv[0]) / (q.y1 - q.y0);
	float u0 = cu[0] + du * ((float)rx0 - q.x0), u1 = cu[0] + du * ((float)rx1 - q.x0);
	float v0 = cv[0] + dv * ((float)ry0 - q.y0), v1 = cv[0] + dv * ((float)ry1 - q.y0);
	memcpy(&g->u0, &u0, 4);
	memcpy(&g->u1, &u1, 4);
	memcpy(&g->v0, &v0, 4);
	memcpy(&g->v1, &v1, 4);
	return R_NONE;
}

/* Decide, without changing any pixels, whether this draw can run on the GPU. */
static enum reject
translate(void *ctx, uint32_t mode, uint32_t count, const uint16_t *indices, const void *vertices,
    void *clip, const struct draw_key *key, struct translation *t)
{
	const uint8_t *state = FIELD(ctx, CX_STATE, const uint8_t *);

	if (mode != 0 || count == 0 || (count & 3) || indices == NULL || vertices == NULL || clip != NULL) {
		return R_SHAPE_CALL;
	}
	if (count / 4 > MAX_QUADS) {
		return R_MANY_QUADS;
	}
	if ((key->blend_on & 1) && key->blend != BLEND_SOVER && key->blend != BLEND_COPY && key->blend != BLEND_ADD) {
		return R_BLEND;
	}
	if (FIELD(ctx, CX_DEST_FLAGS, uint16_t) & 0x200) {
		return R_DETACHED;
	}
	int solid = key->kind == 0 && key->unit0 == 0;
	int surface = key->unit0 == UNIT_SURFACE;
	int image = key->unit0 == 1 || key->unit0 == 2;
	int textured = (key->kind == 1 || key->kind == 3 || key->kind == 52) && (surface || image) &&
	    key->image == IMAGE_IDENTITY;
	if (!solid && !textured) {
		return R_KIND;
	}
	prepare_destination(ctx);
	if (FIELD(ctx, CX_CUR_BITS, uint32_t) != 32) {
		return R_BITS;
	}
	if (FIELD(ctx, CX_TRANSFORM, void *) != NULL) {
		if (!reject_samples[R_TRANSFORM]++) {
			const double *m = FIELD(ctx, CX_TRANSFORM, const double *);
			log_line("T %d %d %d %d %d %d %d %d", (int)(m[0] * 1000), (int)(m[1] * 1000), (int)(m[2] * 1000),
			    (int)(m[3] * 1000), (int)(m[4] * 1000), (int)(m[5] * 1000), (int)(m[6] * 1000), (int)(m[7] * 1000));
		}
		return R_TRANSFORM;
	}

	/* The rasterizer's window is the whole destination as far as the GPU goes. */
	const uint8_t *base = FIELD(ctx, CX_CUR_BASE, const uint8_t *);
	const uint8_t *plane2 = FIELD(ctx, CX_CUR_PLANE2, const uint8_t *);
	int64_t stride = FIELD(ctx, CX_CUR_STRIDE, int64_t);
	int dx = FIELD(ctx, CX_CUR_X0, int32_t), dy = FIELD(ctx, CX_CUR_Y0, int32_t);
	int cx1 = FIELD(ctx, CX_CUR_X1, int32_t), cy1 = FIELD(ctx, CX_CUR_Y1, int32_t);
	int cx0 = dx, cy0 = dy, width = cx1 - dx, height = cy1 - dy;
	uint64_t magnitude = stride < 0 ? (uint64_t)-stride : (uint64_t)stride;

	if (base == NULL || width <= 0 || height <= 0 || width > SHADOW_MAX_W || height > SHADOW_MAX_H ||
	    magnitude < (uint64_t)width * 4 || (magnitude & (B2L_GPU_ROW_ALIGN - 1)) || magnitude * (uint64_t)height > SHADOW_BYTES ||
	    (plane2 != NULL && plane2 != base)) {
		if (reject_samples[R_GEOMETRY]++ < 4) {
			log_line("G cur=%p p2=%p stride=%lld bounds=%d,%d-%d,%d", base, plane2, stride, cx0, cy0, cx1, cy1);
		}
		return R_GEOMETRY;
	}
	const uint8_t *lowest = stride < 0 ? base + (int64_t)(height - 1) * stride : base;
	if ((uintptr_t)lowest & 63) {
		return R_ALIGNMENT;
	}
	if (FIELD(ctx, CX_SCISSOR_ON, uint8_t) == 1) {
		int sx = FIELD(ctx, CX_SCISSOR, int32_t), sy = FIELD(ctx, CX_SCISSOR + 4, int32_t);
		int sw = FIELD(ctx, CX_SCISSOR + 8, int32_t), sh = FIELD(ctx, CX_SCISSOR + 12, int32_t);
		cx0 = sx > cx0 ? sx : cx0;
		cy0 = sy > cy0 ? sy : cy0;
		cx1 = sx + sw < cx1 ? sx + sw : cx1;
		cy1 = sy + sh < cy1 ? sy + sh : cy1;
	}

	struct source src;
	const uint8_t *data = NULL;
	memset(&src, 0, sizeof(src));
	if (textured) {
		const uint8_t *unit = FIELD(state, ST_BIND, const uint8_t *);
		if (surface) {
			data = FIELD(unit, SF_DATA, const uint8_t *);
			src.stride = FIELD(unit, SF_STRIDE, int64_t);
			src.width = FIELD(unit, SF_SIZE, int32_t);
			src.height = FIELD(unit, SF_SIZE + 4, int32_t);
			src.linear = FIELD(unit, SF_FILTER, uint8_t) != 0;
		} else {
			const uint8_t *texture = FIELD(unit, IM_TEXTURE, const uint8_t *);
			if (texture == NULL || FIELD(unit, IM_VALID, uint8_t) != 1) {
				return R_TEXTURE;
			}
			data = FIELD(texture, TX_DATA, const uint8_t *);
			src.stride = FIELD(texture, TX_STRIDE, int64_t);
			src.width = FIELD(texture, TX_SIZE, int32_t);
			src.height = FIELD(texture, TX_SIZE + 4, int32_t);
			src.linear = (FIELD(unit, 0x34, uint64_t) & 0xff0000) != 0;
		}
		src.magnitude = src.stride < 0 ? (uint64_t)-src.stride : (uint64_t)src.stride;
		src.texel_bytes = key->format == IMAGE_FORMAT_RGBA16F ? 8 : key->format == IMAGE_FORMAT_MASK ? 1 : 4;
		if (data == NULL || src.width <= 0 || src.height <= 0 || src.width > 16384 || src.height > 16384) {
			return R_TEXTURE;
		}
		if ((src.magnitude & (B2L_GPU_ROW_ALIGN - 1)) || src.magnitude < (uint64_t)src.width * src.texel_bytes) {
			static uint32_t formats_seen;
			reject_samples[R_TEXTURE_STRIDE]++;
			if (key->format < 32 && !(formats_seen & (1u << key->format))) {
				formats_seen |= 1u << key->format;
				log_line("S kind=%u fmt=%u %dx%d stride=%llu", key->kind, key->format, src.width, src.height,
				    src.magnitude);
			}
			uint64_t row = (uint64_t)src.width * src.texel_bytes;
			src.staged = src.magnitude >= row && ((row + 63) & ~63ull) * (uint64_t)src.height <= STAGE_BYTES;
			if (!src.staged) {
				return R_TEXTURE_STRIDE;
			}
		}
	}

	memset(t, 0, sizeof(*t));
	t->stride = (uint32_t)magnitude;
	t->width = (uint32_t)width;
	t->height = (uint32_t)height;
	t->dest_bottom_up = stride < 0;
	t->dest = lowest;
	int box[5] = { width, height, 0, 0, 0 };
	uint16_t colour[4] = { 0, 0, 0, 0 }, first[4];
	unsigned quads = count / 4;
	for (unsigned i = 0; i < quads; i++) {
		enum reject why = translate_quad(indices + i * 4, vertices, &src, solid, dx, dy, width, height, stride < 0,
		    cx0, cy0, cx1, cy1, colour, &t->quads[i], box);
		if (why != R_NONE) {
			return why;
		}
		if (i == 0) {
			memcpy(first, colour, sizeof(first));
		} else if (memcmp(first, colour, sizeof(first))) {
			return R_NOT_QUAD;
		}
	}
	if (box[4] < MIN_SHADOW_PIXELS) {
		return R_SMALL;
	}
	t->x0 = box[0];
	t->y0 = box[1];
	t->x1 = box[2];
	t->y1 = box[3];

	float r = half_to_float(first[0]), green = half_to_float(first[1]);
	float b = half_to_float(first[2]), a = half_to_float(first[3]);
	struct b2l_mali_quad common;
	memset(&common, 0, sizeof(common));
	common.equation = !(key->blend_on & 1) ? B2L_EQ_COPY : key->blend == BLEND_SOVER ? B2L_EQ_SRC_OVER :
	    key->blend == BLEND_ADD ? B2L_EQ_ADD : B2L_EQ_COPY;
	if (solid) {
		float value[4] = { r, green, b, a };
		memcpy(common.colour, value, sizeof(value));
		common.shader_va = code_va + SHADER_SOLID;
		common.fau_slots = 2;
	} else {
		/* Kind 1 samples the texture alone: the CPU ignores vertex colour there. */
		if (key->kind == 1) {
			r = green = b = a = 1.0f;
		}
		int tinted = r != green || green != b || b != a;
		t->texture = src.stride < 0 ? data + (int64_t)(src.height - 1) * src.stride : data;
		t->texture_bytes = (size_t)src.magnitude * (size_t)src.height;
		t->texture_source_stride = (size_t)src.magnitude;
		t->staged = src.staged;
		common.texture_width = (uint32_t)src.width;
		common.texture_height = (uint32_t)src.height;
		common.texture_stride = src.staged ? (uint32_t)(((uint64_t)src.width * src.texel_bytes + 63) & ~63ull) :
		    (uint32_t)src.magnitude;
		common.texture_format = key->format == IMAGE_FORMAT_RGBA16F ? B2L_FORMAT_RGBA16_FLOAT :
		    key->format == IMAGE_FORMAT_RGBA8 ? B2L_FORMAT_RGBA8_UNORM :
		    key->format == IMAGE_FORMAT_MASK ? B2L_FORMAT_R8_UNORM : B2L_FORMAT_BGRA8_UNORM;
		common.texture_mask = key->format == IMAGE_FORMAT_MASK;
		t->texel_bytes = src.texel_bytes;
		common.linear = (uint32_t)src.linear;
		t->opacity = a;
		t->tinted = tinted || common.texture_mask;
		if (tinted) {
			float value[4] = { r, green, b, a };
			memcpy(common.colour, value, sizeof(value));
			common.shader_va = code_va + SHADER_TINTED;
			common.fau_slots = 2;
		} else if (a == 1.0f) {
			common.shader_va = code_va + SHADER_TEXTURED;
			common.first_clause_blends = 1;
		} else {
			float opacity[4] = { a, 0.0f, 0.0f, 0.0f };
			memcpy(common.colour, opacity, sizeof(opacity));
			common.shader_va = code_va + SHADER_MODULATED;
			common.fau_slots = 1;
		}
	}
	for (unsigned i = 0; i < quads; i++) {
		struct b2l_mali_quad *g = &t->quads[i];
		if (g->x0 == 0 && g->x1 == 0) {
			continue;       /* clipped away */
		}
		uint32_t x0 = g->x0, x1 = g->x1, y0 = g->y0, y1 = g->y1;
		uint32_t u0 = g->u0, u1 = g->u1, v0 = g->v0, v1 = g->v1;
		*g = common;
		g->x0 = x0; g->x1 = x1; g->y0 = y0; g->y1 = y1;
		g->u0 = u0; g->u1 = u1; g->v0 = v0; g->v1 = v1;
		t->quad_count = i + 1;
	}
	return R_NONE;
}

/* Stage, clean and map the texture a translation samples; 0 if it cannot be. */
static int
prepare_texture(struct translation *t)
{
	if (t->texture != NULL) {
		uint32_t tx0 = t->quads[0].texture_width, tx1 = 0, ty0 = t->quads[0].texture_height, ty1 = 0;
		for (unsigned i = 0; i < t->quad_count; i++) {
			const struct b2l_mali_quad *q = &t->quads[i];
			if (q->shader_va != 0 && !(q->x0 == 0 && q->x1 == 0)) {
				float u0, u1, v0, v1;
				memcpy(&u0, &q->u0, 4);
				memcpy(&u1, &q->u1, 4);
				memcpy(&v0, &q->v0, 4);
				memcpy(&v1, &q->v1, 4);
				b2l_flush_span(u0, u1, q->texture_width, &tx0, &tx1);
				b2l_flush_span(v0, v1, q->texture_height, &ty0, &ty1);
			}
		}
		size_t stride = t->quads[0].texture_stride;
		const uint8_t *sampled_base = t->staged ? stage_cpu : t->texture;
		if (t->staged) {
			for (uint32_t y = ty0; y < ty1; y++) {
				memcpy(stage_cpu + y * stride + (size_t)tx0 * t->texel_bytes,
				    t->texture + y * t->texture_source_stride + (size_t)tx0 * t->texel_bytes,
				    (size_t)(tx1 - tx0) * t->texel_bytes);
			}
		}
		if (tx1 > tx0 && ty1 > ty0) {
			struct flush_rect sampled = { sampled_base + ty0 * stride + (size_t)tx0 * t->texel_bytes, stride,
				(size_t)(tx1 - tx0) * t->texel_bytes, ty1 - ty0 };
			cache_flush(&sampled);
		}
		uint64_t texture_va = t->staged ? stage_va : map_range(t->texture, t->texture_bytes);
		if (texture_va == 0) {
			return 0;
		}
		for (unsigned i = 0; i < t->quad_count; i++) {
			t->quads[i].texture_va = texture_va;
		}
	}
	return 1;
}

/*
 * Consecutive live draws into one destination form a batch: one GPU pass, one
 * clean of the destination before and one invalidate after, instead of a pass per
 * draw. The batch ends when a draw cannot join it, when anything else touches a
 * destination on the CPU (the pre-hooks above), or when the pass is full. While a
 * batch is open, nothing on the CPU reads or writes its destination or any
 * surface it samples: every path that could does so through draw_elements or a
 * hooked function, and both commit first.
 */
static struct {
	int active;
	const uint8_t *dest;
	uint8_t *target;
	uint64_t target_va;
	uint32_t stride, width, height;
	int bx0, by0, bx1, by1;
	struct b2l_mali_pass pass;
	const void *textures[PASS_DRAWS];
	unsigned texture_count, draws;
} batch;

static void
batch_keep(void)
{
	float u0 = (float)batch.bx0 / (float)batch.width, u1 = (float)batch.bx1 / (float)batch.width;
	float v0 = (float)batch.by0 / (float)batch.height, v1 = (float)batch.by1 / (float)batch.height;
	struct b2l_mali_quad keep = {
		b2l_int_float((uint32_t)batch.bx0), b2l_int_float((uint32_t)batch.by0), b2l_int_float((uint32_t)batch.bx1),
		b2l_int_float((uint32_t)batch.by1), 0, 0, 0, 0, { 0, 0, 0, 0 }, code_va + SHADER_TEXTURED, batch.target_va,
		batch.width, batch.height, batch.stride, B2L_FORMAT_BGRA8_UNORM, B2L_EQ_COPY, 0, 1, 0, 0,
	};
	memcpy(&keep.u0, &u0, 4);
	memcpy(&keep.u1, &u1, 4);
	memcpy(&keep.v0, &v0, 4);
	memcpy(&keep.v1, &v1, 4);
	/* Slot 0 again, with the final bounds; then the link to slot 1 it zeroed. */
	unsigned draws = batch.pass.draws;
	batch.pass.draws = 0;
	b2l_mali_pass_add(&batch.pass, &keep);
	batch.pass.draws = draws;
	if (draws > 1) {
		b2l_put64((uint32_t *)(batch.pass.cpu + B2L_MALI_PASS_DRAWS) + 6, batch.pass.va + B2L_MALI_PASS_DRAWS + B2L_MALI_DRAW_BYTES);
	}
}

/* Run the open batch, if any, noting why. Caller holds shadow_busy. */
static void
batch_commit_why(unsigned why)
{
	if (!batch.active) {
		return;
	}
	live_split.why[why < 12 ? why : 11]++;
	uint64_t begin = mach_absolute_time();
	batch.active = 0;
	batch_keep();
	b2l_mali_pass_bounds(&batch.pass, (uint32_t)batch.bx0, (uint32_t)batch.by0, (uint32_t)batch.bx1, (uint32_t)batch.by1);
	struct flush_rect drawn = { batch.target + (size_t)batch.by0 * batch.stride + (size_t)batch.bx0 * 4, batch.stride,
		(size_t)(batch.bx1 - batch.bx0) * 4, (unsigned)(batch.by1 - batch.by0) };
	uint64_t mapped = mach_absolute_time();
	cache_flush(&drawn);
	struct b2l_mali_submit request = { batch.pass.va + B2L_MALI_PASS_DRAWS, batch.pass.va + B2L_MALI_PASS_FRAGMENT,
		pass_type, B2L_MALI_PASS_BYTES(batch.pass.draws), 0, 0, { 0 } };
	uint64_t result[3] = { 0, 0, 0 };
	uint32_t out_count = 3;
	uint64_t submitted = mach_absolute_time();
	kern_return_t kr = IOConnectCallMethod(connection, kB2LMaliSubmit, NULL, 0, &request, sizeof(request),
	    result, &out_count, NULL, NULL);
	uint64_t returned = mach_absolute_time();
	cache_flush(&drawn);
	uint64_t end = mach_absolute_time();
	live_split.map_ticks += mapped - begin;
	live_split.flush_ticks += submitted - mapped;
	live_split.submit_ticks += returned - submitted;
	live_split.drop_ticks += end - returned;
	live_split.tiler_ns += result[1];
	live_split.fragment_ns += result[2];
	live_split.commits++;
	live_split.commit_ticks += end - begin;
	ticks_in_draws += end - begin;
	if (kr || result[0] != B2L_MALI_STATUS_DONE) {
		log_line("gpu: batch kr=0x%x status=%llu draws=%u, stopping", kr, result[0], batch.draws);
		shadow_disabled = 1;
	}
}

#define batch_commit() batch_commit_why(0)

/* From the pre-hooks: any thread, no lock held. */
void
b2l_batch_commit_hook(uint64_t which)
{
	if (!__atomic_load_n(&batch.active, __ATOMIC_ACQUIRE)) {
		return;
	}
	while (__atomic_exchange_n(&shadow_busy, 1, __ATOMIC_ACQUIRE)) {
	}
	batch_commit_why((unsigned)which);
	__atomic_store_n(&shadow_busy, 0, __ATOMIC_RELEASE);
}

/* Add a live draw to the batch, opening one for its destination if needed. */
static uint64_t
batch_append(struct translation *t)
{
	int bx0 = t->x0 & ~15, by0 = t->y0 & ~15;
	int bx1 = (t->x1 + 15) & ~15, by1 = (t->y1 + 15) & ~15;
	bx1 = bx1 > (int)t->width ? (int)t->width : bx1;
	by1 = by1 > (int)t->height ? (int)t->height : by1;
	uint64_t begin = mach_absolute_time();

	if (batch.active) {
		if (batch.dest != t->dest || batch.stride != t->stride || batch.width != t->width || batch.height != t->height) {
			batch_commit_why(1);
		} else if (batch.pass.draws + t->quad_count >= PASS_DRAWS) {
			batch_commit_why(2);
		} else if (t->texture == t->dest) {
			batch_commit_why(3);
		}
	}
	if (!batch.active) {
		uint64_t target_va = map_range(t->dest, (uint64_t)t->stride * t->height);
		if (target_va == 0 || (target_va & 63)) {
			return 0;
		}
		batch.dest = t->dest;
		batch.target = (uint8_t *)(uintptr_t)t->dest;
		batch.target_va = target_va;
		batch.stride = t->stride;
		batch.width = t->width;
		batch.height = t->height;
		batch.bx0 = bx0; batch.by0 = by0; batch.bx1 = bx1; batch.by1 = by1;
		batch.texture_count = 0;
		batch.draws = 0;
		struct b2l_mali_target rt = { target_va, t->width, t->height, t->stride, 0, B2L_RT_BGRA, heap_va, heap_bytes };
		b2l_mali_pass_begin(&batch.pass, pass_cpu, pass_va, &rt);
		struct b2l_mali_quad placeholder;
		memset(&placeholder, 0, sizeof(placeholder));
		placeholder.shader_va = code_va + SHADER_TEXTURED;
		b2l_mali_pass_add(&batch.pass, &placeholder);
		batch.active = 1;
	}
	if (!prepare_texture(t)) {
		batch_commit_why(4);
		return 0;
	}
	batch.bx0 = bx0 < batch.bx0 ? bx0 : batch.bx0;
	batch.by0 = by0 < batch.by0 ? by0 : batch.by0;
	batch.bx1 = bx1 > batch.bx1 ? bx1 : batch.bx1;
	batch.by1 = by1 > batch.by1 ? by1 : batch.by1;
	for (unsigned i = 0; i < t->quad_count; i++) {
		if (t->quads[i].shader_va != 0 && !(t->quads[i].x0 == 0 && t->quads[i].x1 == 0)) {
			b2l_mali_pass_add(&batch.pass, &t->quads[i]);
		}
	}
	if (t->texture != NULL && batch.texture_count < PASS_DRAWS) {
		batch.textures[batch.texture_count++] = t->texture;
	}
	batch.draws++;
	live_split.draws++;
	return mach_absolute_time() - begin + 1;
}

/*
 * Run the draw on the GPU, into the real destination or the shadow copy of it.
 * A tile starts empty, so a first draw brings back what the quads do not cover.
 * Returns the time taken, or 0 if nothing was drawn.
 */
static uint64_t
gpu_draw(struct translation *t, int live)
{
	int bx0 = t->x0 & ~15, by0 = t->y0 & ~15;
	int bx1 = (t->x1 + 15) & ~15, by1 = (t->y1 + 15) & ~15;
	bx1 = bx1 > (int)t->width ? (int)t->width : bx1;
	by1 = by1 > (int)t->height ? (int)t->height : by1;
	uint64_t begin = mach_absolute_time();
	uint8_t *target = live ? (uint8_t *)(uintptr_t)t->dest : shadow_cpu;
	uint64_t target_va = live ? map_range(t->dest, (uint64_t)t->stride * t->height) : shadow_va;

	if (target_va == 0 || (target_va & 63)) {
		return 0;
	}
	if (!live) {
		for (int y = by0; y < by1; y++) {
			memcpy(shadow_cpu + (size_t)y * t->stride + (size_t)bx0 * 4,
			    t->dest + (size_t)y * t->stride + (size_t)bx0 * 4, (size_t)(bx1 - bx0) * 4);
		}
		begin = mach_absolute_time();
	}
	struct flush_rect drawn = { target + (size_t)by0 * t->stride + (size_t)bx0 * 4, t->stride,
		(size_t)(bx1 - bx0) * 4, (unsigned)(by1 - by0) };
	uint64_t mapped = mach_absolute_time();
	cache_flush(&drawn);

	if (!prepare_texture(t)) {
		return 0;
	}

	struct b2l_mali_target rt = { target_va, t->width, t->height, t->stride, 0, B2L_RT_BGRA, heap_va, heap_bytes };
	struct b2l_mali_pass pass;
	b2l_mali_pass_begin(&pass, pass_cpu, pass_va, &rt);
	b2l_mali_pass_bounds(&pass, (uint32_t)bx0, (uint32_t)by0, (uint32_t)bx1, (uint32_t)by1);

	float u0 = (float)bx0 / (float)t->width, u1 = (float)bx1 / (float)t->width;
	float v0 = (float)by0 / (float)t->height, v1 = (float)by1 / (float)t->height;
	struct b2l_mali_quad keep = {
		b2l_int_float((uint32_t)bx0), b2l_int_float((uint32_t)by0), b2l_int_float((uint32_t)bx1),
		b2l_int_float((uint32_t)by1), 0, 0, 0, 0, { 0, 0, 0, 0 }, code_va + SHADER_TEXTURED, target_va,
		t->width, t->height, t->stride, B2L_FORMAT_BGRA8_UNORM, B2L_EQ_COPY, 0, 1, 0, 0,
	};
	memcpy(&keep.u0, &u0, 4);
	memcpy(&keep.u1, &u1, 4);
	memcpy(&keep.v0, &v0, 4);
	memcpy(&keep.v1, &v1, 4);
	b2l_mali_pass_add(&pass, &keep);
	for (unsigned i = 0; i < t->quad_count; i++) {
		if (t->quads[i].shader_va != 0 && !(t->quads[i].x0 == 0 && t->quads[i].x1 == 0)) {
			b2l_mali_pass_add(&pass, &t->quads[i]);
		}
	}

	struct b2l_mali_submit request = { pass_va + B2L_MALI_PASS_DRAWS, pass_va + B2L_MALI_PASS_FRAGMENT,
		pass_type, B2L_MALI_PASS_BYTES(pass.draws), 0, 0, { 0 } };
	uint64_t result[3] = { 0, 0, 0 };
	uint32_t out_count = 3;
	uint64_t submitted = mach_absolute_time();
	kern_return_t kr = IOConnectCallMethod(connection, kB2LMaliSubmit, NULL, 0, &request, sizeof(request),
	    result, &out_count, NULL, NULL);
	uint64_t returned = mach_absolute_time();
	cache_flush(&drawn);                    /* drop lines from before the GPU wrote */
	if (live) {
		live_split.draws++;
		live_split.map_ticks += mapped - begin;
		live_split.flush_ticks += submitted - mapped;
		live_split.submit_ticks += returned - submitted;
		live_split.drop_ticks += mach_absolute_time() - returned;
		live_split.tiler_ns += result[1];
		live_split.fragment_ns += result[2];
	}
	if (kr || result[0] != B2L_MALI_STATUS_DONE) {
		log_line("gpu: submit kr=0x%x status=%llu live=%d, stopping", kr, result[0], live);
		shadow_disabled = 1;
		return 0;
	}
	return mach_absolute_time() - begin + 1;
}

/*
 * Kinds shadow mode has shown to match. Across 0130 and 0131: kind 3 Sover, 97
 * of 97 within tolerance. Kind 1 Sover and Copy, 1 of 62 and 1 of 104 over by a
 * single level, in filtered pixels. Plain copies and fills are not here: the
 * CPU does those faster.
 */
static int
live_kind(const struct draw_key *key)
{
	/* Image formats 1, 11, 13: no wrong pixels in 0143. Format 9 masks: 65 of 66 in 0144. */
	int image = (key->unit0 == 1 || key->unit0 == 2) && (key->format == 1 || key->format == IMAGE_FORMAT_RGBA8 ||
	    key->format == IMAGE_FORMAT_RGBA16F || (B2L_GPU_LIVE_MASKS && key->format == IMAGE_FORMAT_MASK));
	int source = key->unit0 == UNIT_SURFACE || image;
	if (!source || key->unit1 != 0 || key->image != IMAGE_IDENTITY) {
		return 0;
	}
	if (((B2L_GPU_LIVE_KIND3 && key->kind == 3) || key->kind == 1) && key->blend == BLEND_SOVER && (key->blend_on & 1)) {
		return 1;
	}
	if (key->kind == 1 && key->blend == BLEND_COPY && !(key->blend_on & 1)) {
		return 1;
	}
	/* Masks arrive with the Sover blend and other flag bits set. */
	return B2L_GPU_LIVE_MASKS && key->format == IMAGE_FORMAT_MASK && key->blend == BLEND_SOVER && (key->blend_on & 1);
}

/* A plain copy is only worth the GPU when it has to filter. */
static int
live_worthwhile(const struct draw_key *key, const struct translation *t)
{
	return (key->blend_on & 1) || t->quads[0].linear;
}

/* Every pixel of the covered tiles, so anything drawn out of bounds shows too. */
static void
compare(const struct translation *t, struct draw_stat *stat)
{
	size_t differs = 0, far = 0, outside = 0;
	int bad_x = 0, bad_y = 0;
	uint32_t got = 0, want = 0;
	int bx0 = t->x0 & ~15, by0 = t->y0 & ~15;
	int bx1 = (t->x1 + 15) & ~15, by1 = (t->y1 + 15) & ~15;
	bx1 = bx1 > (int)t->width ? (int)t->width : bx1;
	by1 = by1 > (int)t->height ? (int)t->height : by1;

	for (int y = by0; y < by1; y++) {
		const uint32_t *gpu = (const uint32_t *)(shadow_cpu + (size_t)y * t->stride);
		const uint32_t *cpu = (const uint32_t *)(t->dest + (size_t)y * t->stride);
		for (int x = bx0; x < bx1; x++) {
			if (gpu[x] == cpu[x]) {
				continue;
			}
			differs++;
			for (int shift = 0; shift < 32; shift += 8) {
				int a = (int)((gpu[x] >> shift) & 255), b = (int)((cpu[x] >> shift) & 255);
				if (a - b > TOLERANCE || b - a > TOLERANCE) {
					if (x < t->x0 || x >= t->x1 || y < t->y0 || y >= t->y1) {
						outside++;
					}
					if (!far++) {
						bad_x = x; bad_y = y; got = gpu[x]; want = cpu[x];
					}
					break;
				}
			}
		}
	}
	if (far) {
		stat->wrong++;
		if (stat->wrong_logged < WRONG_PER_KEY) {
			stat->wrong_logged++;
			float u0, v0, u1, v1;
			memcpy(&u0, &t->quads[0].u0, 4);
			memcpy(&v0, &t->quads[0].v0, 4);
			memcpy(&u1, &t->quads[0].u1, 4);
			memcpy(&v1, &t->quads[0].v1, 4);
			log_line("X kind=%u blend=%u/%u fmt=%u quads=%u rect=%d,%d-%d,%d of %ux%u up=%d tex=%ux%u stride=%u lin=%u uv=%d,%d-%d,%d op=%d self=%d off=%zu/%d out=%zu at %d,%d gpu=%08x cpu=%08x",
			    stat->key.kind, stat->key.blend, stat->key.blend_on, stat->key.format, t->quad_count, t->x0, t->y0, t->x1, t->y1,
			    t->width, t->height, t->dest_bottom_up, t->quads[0].texture_width, t->quads[0].texture_height,
			    t->quads[0].texture_stride, t->quads[0].linear, (int)(u0 * 1000), (int)(v0 * 1000),
			    (int)(u1 * 1000), (int)(v1 * 1000), (int)(t->opacity * 100), t->texture == t->dest, far,
			    (t->x1 - t->x0) * (t->y1 - t->y0), outside, bad_x, bad_y, got, want);
		}
	} else if (differs) {
		stat->close++;
	} else {
		stat->exact++;
	}
}

static void
draw_hook(void *ctx, uint32_t mode, uint32_t count, const uint16_t *indices, const void *vertices,
    uint32_t a, uint32_t b, void *clip)
{
	const uint8_t *state = FIELD(ctx, CX_STATE, const uint8_t *);
	struct draw_key key = { state[ST_KIND], state[ST_BLEND], state[ST_BLENDON], state[ST_IMAGE], 0, 0,
		FIELD(state, ST_UNIT, uint16_t), FIELD(state, ST_UNIT + 2, uint16_t) };
	if (key.unit0 == 1 || key.unit0 == 2) {
		const uint8_t *unit = FIELD(state, ST_BIND, const uint8_t *);
		const uint8_t *texture = unit != NULL ? FIELD(unit, IM_TEXTURE, const uint8_t *) : NULL;
		key.format = texture != NULL ? FIELD(texture, TX_FORMAT, uint8_t) : 255;
	}
	struct draw_stat *stat = stat_for(&key);
	struct translation t;
	uint64_t gpu = 0;
	int sampled = 0, owner = 0;

	/* Render threads share the pass and shadow buffers: one at a time. */
	int want_shadow = B2L_GPU_DRAWS && stat != NULL && compared_in_window < SHADOW_PER_WINDOW &&
	    stat->compared < SHADOW_PER_KEY;
	int may_go_live = B2L_GPU_DRAWS && stat != NULL && live_kind(&key) && stat->compared >= LIVE_SAMPLES && stat->wrong == 0 &&
	    draw_depth == 0;
	int pending = __atomic_load_n(&batch.active, __ATOMIC_ACQUIRE);
	if (pending) {
		/* A batch is open: this draw either joins it or ends it before it touches memory. */
		while (__atomic_exchange_n(&shadow_busy, 1, __ATOMIC_ACQUIRE)) {
		}
		owner = 1;
	}
	/*
	 * In 0147, 445 of 523 batches ended at a CPU draw between two GPU draws. A
	 * draw that is exact on the GPU but cheaper on the CPU alone, a solid fill or a
	 * small draw, still joins an open batch to its own destination: inside a pass
	 * it costs no flush, and it keeps the batch alive.
	 */
	/* S10: off by default. On the S10 (boot 15, 0148 library) joined batches
	 * left black one-pixel outlines around rectangles in Phone, Notes and the
	 * keyboard. Build with -DB2L_GPU_JOIN=1 to try it again. */
	int may_join = B2L_GPU_JOIN && pending && stat != NULL && stat->compared >= LIVE_SAMPLES && stat->wrong == 0 &&
	    (live_kind(&key) || (key.kind == 0 && key.unit0 == 0 && key.blend == BLEND_SOVER));
	if (shadow_ready && !shadow_disabled && (want_shadow || may_go_live || may_join) &&
	    (owner || !__atomic_exchange_n(&shadow_busy, 1, __ATOMIC_ACQUIRE))) {
		owner = 1;
		enum reject why = translate(ctx, mode, count, indices, vertices, clip, &key, &t);
		int joins = may_join && why == R_NONE && batch.active && batch.dest == t.dest && batch.stride == t.stride &&
		    batch.width == t.width && batch.height == t.height && t.texture != t.dest &&
		    batch.pass.draws + t.quad_count < PASS_DRAWS;
		if (why != R_NONE) {
			rejects[why]++;
			stat->why = why;
			batch_commit();
		} else if (joins || (may_go_live && (t.x1 - t.x0) * (t.y1 - t.y0) >= LIVE_MIN_PIXELS && live_worthwhile(&key, &t))) {
			draw_write_enter();
			uint64_t ticks = batch_append(&t);
#if !B2L_GPU_BATCH
			if (ticks) {
				/* S10: run the pass now, one draw per pass as in fork build 0145.
				 * With batches left open (0146+) the S10 showed thin black and
				 * dashed lines along rectangles: the stale-pixel case 0146
				 * describes, a CPU read of an open batch's destination. */
				uint64_t committing = mach_absolute_time();
				batch_commit();
				ticks += mach_absolute_time() - committing;
			}
#endif
			draw_write_exit();
			if (ticks) {
				/* What the CPU path does after drawing. */
				marked_destination_function(ctx);
				FIELD(ctx, CX_DRAW_COUNTS, uint32_t) += 1;
				FIELD(ctx, CX_DRAW_COUNTS + 4, uint32_t) += count;
				stat->live++;
				stat->live_ticks += ticks;
				stat->live_pixels += (uint64_t)(t.x1 - t.x0) * (uint64_t)(t.y1 - t.y0);
				stat->draws++;
				ticks_in_draws += ticks;
				draws_total++;
				stat->ticks += ticks;
				__atomic_store_n(&shadow_busy, 0, __ATOMIC_RELEASE);
				return;
			}
			stat->live_failed++;
			batch_commit();
		} else {
			batch_commit();
			if (want_shadow) {
				sampled = 1;
				gpu = gpu_draw(&t, 0);
			}
		}
	} else if (owner) {
		batch_commit();
	}
	uint64_t begin = mach_absolute_time();
	draw_read_enter();
	b2l_draw_original(ctx, mode, count, indices, vertices, a, b, clip);
	draw_read_exit();
	uint64_t end = mach_absolute_time();
	ticks_in_draws += end - begin;
	draws_total++;
	if (stat != NULL) {
		stat->draws++;
		stat->ticks += end - begin;
		if (sampled) {
			compared_in_window++;
			if (gpu) {
				stat->compared++;
				stat->gpu_ticks += gpu;
				stat->cpu_ticks += end - begin;
				stat->pixels += (uint64_t)(t.x1 - t.x0) * (uint64_t)(t.y1 - t.y0);
				compare(&t, stat);
			} else {
				stat->failed++;
			}
		}
	}
	if (owner) {
		__atomic_store_n(&shadow_busy, 0, __ATOMIC_RELEASE);
	}
	if (end - window_start > 5ull * 1000000000ull * timebase.denom / timebase.numer) {
		report(mach_absolute_time());
	}
}

/*
 * S10: the blur on the GPU, for 4-byte pixels. The image is copied into an
 * aligned scratch level, halved `levels` times with bilinear filtering, then
 * doubled back the same way into level 0 and copied home: one textured copy
 * pass per step. Not bit-identical to the CPU's box filters, the same kind of
 * soft blur. One-byte masks, odd sizes or any GPU failure run the original
 * on the CPU, on data the GPU path has not touched.
 */
static int create_buffer(uint64_t bytes, uint64_t flags, uint64_t *va, uint32_t *type, uint8_t **cpu);
#define BLUR_SCRATCH_BYTES (24u << 20)
#define BLUR_MAX_LEVELS 6
static uint64_t blur_va;
static uint8_t *blur_cpu;
static int blur_state;                  /* 0 untried, 1 ready, -1 no scratch */
static unsigned blur_logged;

static int
blur_pass(uint64_t target_va, uint32_t tw, uint32_t th, uint32_t tstride,
    uint64_t texture_va, uint32_t sw, uint32_t sh, uint32_t sstride)
{
	struct b2l_mali_target rt = { target_va, tw, th, tstride, 0, B2L_RT_BGRA, heap_va, heap_bytes };
	struct b2l_mali_pass pass;
	b2l_mali_pass_begin(&pass, pass_cpu, pass_va, &rt);
	b2l_mali_pass_bounds(&pass, 0, 0, tw, th);
	float zero = 0.0f, one = 1.0f;
	struct b2l_mali_quad q = {
		b2l_int_float(0), b2l_int_float(0), b2l_int_float(tw), b2l_int_float(th), 0, 0, 0, 0, { 0, 0, 0, 0 },
		code_va + SHADER_TEXTURED, texture_va, sw, sh, sstride, B2L_FORMAT_BGRA8_UNORM, B2L_EQ_COPY, 0, 1, 1, 0,
	};
	memcpy(&q.u0, &zero, 4);
	memcpy(&q.v0, &zero, 4);
	memcpy(&q.u1, &one, 4);
	memcpy(&q.v1, &one, 4);
	b2l_mali_pass_add(&pass, &q);
	struct b2l_mali_submit request = { pass_va + B2L_MALI_PASS_DRAWS, pass_va + B2L_MALI_PASS_FRAGMENT,
		pass_type, B2L_MALI_PASS_BYTES(pass.draws), 0, 0, { 0 } };
	uint64_t result[3] = { 0, 0, 0 };
	uint32_t out_count = 3;
	kern_return_t kr = IOConnectCallMethod(connection, kB2LMaliSubmit, NULL, 0, &request, sizeof(request),
	    result, &out_count, NULL, NULL);
	if (kr || result[0] != B2L_MALI_STATUS_DONE) {
		log_line("gpu: blur pass kr=0x%x status=%llu %ux%u, stopping", kr, result[0], tw, th);
		shadow_disabled = 1;
		return 0;
	}
	return 1;
}

static int
gpu_blur(uint8_t *data, long rowbytes, int width, int height, float sx, float sy, unsigned bpp, int *levels_out)
{
	float sigma = sx > sy ? sx : sy;
	if (bpp != 4 || width < 16 || height < 16 || width > 4096 || height > 4096 || rowbytes < (long)width * 4 ||
	    !(sigma >= 1.0f) || sigma > 4096.0f || !shadow_ready || shadow_disabled || connection == MACH_PORT_NULL) {
		return 0;
	}
	/* Each halving and doubling widens the blur about twofold. */
	int levels = (int)lroundf(log2f(sigma / 0.6f));
	levels = levels < 1 ? 1 : levels > BLUR_MAX_LEVELS ? BLUR_MAX_LEVELS : levels;
	while (levels > 1 && ((width >> levels) < 2 || (height >> levels) < 2)) {
		levels--;
	}
	uint64_t offset[BLUR_MAX_LEVELS + 1], at = 0;
	uint32_t lw[BLUR_MAX_LEVELS + 1], lh[BLUR_MAX_LEVELS + 1], ls[BLUR_MAX_LEVELS + 1];
	for (int i = 0; i <= levels; i++) {
		lw[i] = (uint32_t)((width + (1 << i) - 1) >> i);
		lh[i] = (uint32_t)((height + (1 << i) - 1) >> i);
		ls[i] = (lw[i] * 4 + 63) & ~63u;
		offset[i] = at;
		at = (at + (uint64_t)ls[i] * lh[i] + 63) & ~63ull;
	}
	if (at > BLUR_SCRATCH_BYTES) {
		return 0;
	}
	*levels_out = levels;
	/* Inside blur_surface, a reader: waiting here could wait on a writer that
	 * waits on us. Busy means the CPU blurs this one. */
	if (__atomic_exchange_n(&shadow_busy, 1, __ATOMIC_ACQUIRE)) {
		return 0;
	}
	int ok = 0;
	if (blur_state == 0) {
		uint32_t type;
		blur_state = create_buffer(BLUR_SCRATCH_BYTES, 0, &blur_va, &type, &blur_cpu) ? 1 : -1;
		log_line("blur: scratch %s", blur_state == 1 ? "ready" : "failed");
	}
	if (blur_state == 1 && !shadow_disabled) {
		batch_commit();
		for (int y = 0; y < height; y++) {
			memcpy(blur_cpu + offset[0] + (size_t)y * ls[0], data + (size_t)y * (size_t)rowbytes, (size_t)width * 4);
		}
		struct flush_rect level0 = { blur_cpu + offset[0], ls[0], (size_t)width * 4, (unsigned)height };
		cache_flush(&level0);
		ok = 1;
		for (int i = 1; ok && i <= levels; i++) {
			ok = blur_pass(blur_va + offset[i], lw[i], lh[i], ls[i], blur_va + offset[i - 1], lw[i - 1], lh[i - 1], ls[i - 1]);
		}
		for (int i = levels - 1; ok && i >= 0; i--) {
			ok = blur_pass(blur_va + offset[i], lw[i], lh[i], ls[i], blur_va + offset[i + 1], lw[i + 1], lh[i + 1], ls[i + 1]);
		}
		if (ok) {
			cache_flush(&level0);   /* drop lines from before the GPU wrote */
			for (int y = 0; y < height; y++) {
				memcpy(data + (size_t)y * (size_t)rowbytes, blur_cpu + offset[0] + (size_t)y * ls[0], (size_t)width * 4);
			}
		}
	}
	__atomic_store_n(&shadow_busy, 0, __ATOMIC_RELEASE);
	return ok;
}

static void
blur_note(int width, int height, long rowbytes, float sx, float sy, unsigned bpp, int gpu, int levels, uint64_t ticks)
{
	if (gpu) {
		__atomic_fetch_add(&blur_stats.gpu, 1, __ATOMIC_RELAXED);
		__atomic_fetch_add(&blur_stats.gpu_ticks, ticks, __ATOMIC_RELAXED);
	} else {
		__atomic_fetch_add(&blur_stats.cpu, 1, __ATOMIC_RELAXED);
		__atomic_fetch_add(&blur_stats.cpu_ticks, ticks, __ATOMIC_RELAXED);
	}
	if (__atomic_fetch_add(&blur_logged, 1, __ATOMIC_RELAXED) < 24) {
		log_line("GB %dx%d rb=%ld sigma=%g,%g bpp=%u gpu=%d levels=%d us=%llu", width, height, rowbytes, sx, sy, bpp,
		    gpu, levels, to_us(ticks));
	}
}

static void
blur2_hook(uint8_t *data, long rowbytes, int width, int height, float sx, float sy, unsigned bpp)
{
	uint64_t start = mach_absolute_time();
	int levels = 0;
	if (B2L_GPU_BLUR && gpu_blur(data, rowbytes, width, height, sx, sy, bpp, &levels)) {
		blur_note(width, height, rowbytes, sx, sy, bpp, 1, levels, mach_absolute_time() - start);
		return;
	}
	if (sx == sy) {
		b2l_blur1_original(data, rowbytes, width, height, sx, bpp);
	} else {
		b2l_blur2_original(data, rowbytes, width, height, sx, sy, bpp);
	}
	blur_note(width, height, rowbytes, sx, sy, bpp, 0, 0, mach_absolute_time() - start);
}

static void
blur1_hook(uint8_t *data, long rowbytes, int width, int height, float sigma, unsigned bpp)
{
	uint64_t start = mach_absolute_time();
	int levels = 0;
	if (B2L_GPU_BLUR && gpu_blur(data, rowbytes, width, height, sigma, sigma, bpp, &levels)) {
		blur_note(width, height, rowbytes, sigma, sigma, bpp, 1, levels, mach_absolute_time() - start);
		return;
	}
	b2l_blur1_original(data, rowbytes, width, height, sigma, bpp);
	blur_note(width, height, rowbytes, sigma, sigma, bpp, 0, 0, mach_absolute_time() - start);
}

/*
 * S10: CA::OGL::SWContext::create_surface_with_properties rounds a software
 * surface's rows to 16 bytes (add #0xf; and #0x3fff0) and stores the result
 * as the surface stride (+0x98), which also sizes its allocation. At 1179 wide
 * the full-screen surfaces get 4720-byte rows, which the Mali cannot render
 * to (64-byte rows), so boot 25 rejected 54k draws. The two instructions
 * become add #0x3f; and #0x3ffc0: 64-byte rows, at most 48 bytes more per row.
 * Checked word for word; a mismatch leaves Core Animation untouched.
 */
#define STRIDE_ROUND 0x18410d55cull
static void
install_stride64(uint64_t slide)
{
	static const uint32_t before[2] = { 0x11003d29, 0x121c3537 };   /* add w9,w9,#0xf; and w23,w9,#0x3fff0 */
	static const uint32_t after[2] = { 0x1100fd29, 0x121a2d37 };    /* add w9,w9,#0x3f; and w23,w9,#0x3ffc0 */
	uint32_t *at = (uint32_t *)(STRIDE_ROUND + slide);
	if (memcmp(at, before, sizeof(before))) {
		log_line("hook: surface stride words differ %08x %08x", at[0], at[1]);
		return;
	}
	vm_address_t p = (vm_address_t)at & ~(vm_address_t)(vm_page_size - 1);
	if (vm_protect(mach_task_self(), p, vm_page_size, FALSE, VM_PROT_READ | VM_PROT_WRITE | VM_PROT_COPY)) {
		log_line("hook: surface stride not writable");
		return;
	}
	memcpy(at, after, sizeof(after));
	sys_icache_invalidate(at, sizeof(after));
	vm_protect(mach_task_self(), p, vm_page_size, FALSE, VM_PROT_READ | VM_PROT_EXECUTE);
	log_line("hook: software surfaces get 64-byte rows");
}

/* Patch one blur entry; a mismatch leaves it alone. */
static void
install_blur_hook(uint64_t slide, uint64_t address, const uint32_t *words, uint64_t *resume, void *hook, const char *name)
{
	uint32_t *at = (uint32_t *)(address + slide);
	if (memcmp(at, words, 16)) {
		log_line("hook: %s entry bytes differ %08x %08x", name, at[0], at[1]);
		return;
	}
	vm_address_t p = (vm_address_t)at & ~(vm_address_t)(vm_page_size - 1);
	*resume = (uint64_t)(at + 4);
	if (vm_protect(mach_task_self(), p, vm_page_size, FALSE, VM_PROT_READ | VM_PROT_WRITE | VM_PROT_COPY)) {
		log_line("hook: %s not writable", name);
		return;
	}
	struct { uint32_t ldr, br; uint64_t address; } patch = { 0x58000050, 0xd61f0200, (uint64_t)hook };
	memcpy(at, &patch, sizeof(patch));
	sys_icache_invalidate(at, sizeof(patch));
	vm_protect(mach_task_self(), p, vm_page_size, FALSE, VM_PROT_READ | VM_PROT_EXECUTE);
	log_line("hook: %s on the GPU", name);
}

/* The cache's slide, from QuartzCore's header and its unslid address in this build. */
static uint64_t
quartzcore_slide_for(uint64_t base)
{
	for (uint32_t i = 0; i < _dyld_image_count(); i++) {
		if (strstr(_dyld_get_image_name(i), "/QuartzCore.framework/QuartzCore")) {
			return (uint64_t)_dyld_get_image_header(i) - base;
		}
	}
	return 0;
}

static uint64_t
quartzcore_slide(void)
{
	return quartzcore_slide_for(QC_BASE);
}

static int
install_hook(void)
{
	uuid_t uuid;
	uint64_t slide = quartzcore_slide();
	if (!slide || !_dyld_get_shared_cache_uuid(uuid) || memcmp(uuid, CACHE_UUID, 16)) {
		log_line("hook: the draw hooks are for cache 23G90 only");
		return 0;
	}
	uint32_t *target = (uint32_t *)(DRAW_ENTRY + slide);
	if (memcmp(target, ENTRY_WORDS, sizeof(ENTRY_WORDS))) {
		log_line("hook: entry bytes differ %08x %08x", target[0], target[1]);
		return 0;
	}
	b2l_draw_resume = (uint64_t)(target + 4);
	prepare_destination_function = (void (*)(void *))(PREPARE_DESTINATION + slide);
	marked_destination_function = (void (*)(void *))(MARKED_DESTINATION + slide);
	vm_address_t page = (vm_address_t)target & ~(vm_address_t)(vm_page_size - 1);
	kern_return_t kr = vm_protect(mach_task_self(), page, vm_page_size, FALSE,
	    VM_PROT_READ | VM_PROT_WRITE | VM_PROT_COPY);
	if (kr) {
		log_line("hook: vm_protect write failed %d", kr);
		return 0;
	}
	/* ldr x16, #8; br x16; .quad hook */
	struct { uint32_t ldr, br; uint64_t address; } patch = { 0x58000050, 0xd61f0200, (uint64_t)draw_hook };
	memcpy(target, &patch, sizeof(patch));
	sys_icache_invalidate(target, sizeof(patch));
	kr = vm_protect(mach_task_self(), page, vm_page_size, FALSE, VM_PROT_READ | VM_PROT_EXECUTE);
	log_line("hook: installed at %p, protect=%d", target, kr);
	if (kr) {
		return 0;
	}
	for (unsigned i = 0; i < sizeof(prehooks) / sizeof(prehooks[0]); i++) {
		uint32_t *at = (uint32_t *)(prehooks[i].address + slide);
		if (memcmp(at, prehooks[i].words, 16)) {
			log_line("hook: %s entry bytes differ %08x %08x", prehooks[i].name, at[0], at[1]);
			return 0;
		}
	}
	for (unsigned i = 0; i < sizeof(prehooks) / sizeof(prehooks[0]); i++) {
		uint32_t *at = (uint32_t *)(prehooks[i].address + slide);
		vm_address_t p = (vm_address_t)at & ~(vm_address_t)(vm_page_size - 1);
		*prehooks[i].resume = (uint64_t)(at + 4);
		if (vm_protect(mach_task_self(), p, vm_page_size, FALSE, VM_PROT_READ | VM_PROT_WRITE | VM_PROT_COPY)) {
			log_line("hook: %s not writable", prehooks[i].name);
			return 0;
		}
		struct { uint32_t ldr, br; uint64_t address; } pre = { 0x58000050, 0xd61f0200, (uint64_t)prehooks[i].stub };
		memcpy(at, &pre, sizeof(pre));
		sys_icache_invalidate(at, sizeof(pre));
		vm_protect(mach_task_self(), p, vm_page_size, FALSE, VM_PROT_READ | VM_PROT_EXECUTE);
	}
	log_line("hook: %u pre-hooks installed", (unsigned)(sizeof(prehooks) / sizeof(prehooks[0])));
	install_stride64(slide);
	install_blur_hook(slide, BLUR1_ENTRY, BLUR1_WORDS, &b2l_blur1_resume, (void *)blur1_hook, "gaussian_blur");
	install_blur_hook(slide, BLUR2_ENTRY, BLUR2_WORDS, &b2l_blur2_resume, (void *)blur2_hook, "gaussian_blur2");
	return 1;
}

static int
create_buffer(uint64_t bytes, uint64_t flags, uint64_t *va, uint32_t *type, uint8_t **cpu)
{
	uint64_t in[2] = { bytes, flags }, out[2] = { 0, 0 };
	uint32_t count = 2;
	mach_vm_address_t address = 0;
	mach_vm_size_t size = 0;

	if (IOConnectCallMethod(connection, kB2LMaliCreateBuffer, in, 2, NULL, 0, out, &count, NULL, NULL) ||
	    IOConnectMapMemory64(connection, (uint32_t)out[1], mach_task_self(), &address, &size, 1)) {
		return 0;
	}
	*va = out[0];
	*type = (uint32_t)out[1];
	*cpu = (uint8_t *)address;
	return 1;
}

static int
prepare_shadow(void)
{
	uint64_t info[3] = { 0, 0, 0 };
	uint32_t count = 3, type;
	uint8_t *code = NULL;

	if (IOConnectCallMethod(connection, kB2LMaliInfo, NULL, 0, NULL, 0, info, &count, NULL, NULL) ||
	    !create_buffer(B2L_MALI_PASS_BYTES(PASS_DRAWS), 0, &pass_va, &pass_type, &pass_cpu) ||
	    !create_buffer(4096, B2L_MALI_BUFFER_CODE, &code_va, &type, &code) ||
	    !create_buffer(SHADOW_BYTES, 0, &shadow_va, &type, &shadow_cpu) ||
	    !create_buffer(STAGE_BYTES, 0, &stage_va, &type, &stage_cpu)) {
		log_line("translator: buffers failed");
		return 0;
	}
	heap_va = info[0];
	heap_bytes = (uint32_t)info[1];
	memcpy(code + SHADER_TEXTURED, b2l_mali_shader_textured, sizeof(b2l_mali_shader_textured));
	memcpy(code + SHADER_SOLID, b2l_mali_shader_solid, sizeof(b2l_mali_shader_solid));
	memcpy(code + SHADER_MODULATED, b2l_mali_shader_modulated, sizeof(b2l_mali_shader_modulated));
	memcpy(code + SHADER_TINTED, b2l_mali_shader_tinted, sizeof(b2l_mali_shader_tinted));
	struct flush_rect page = { code, 4096, 4096, 1 };
	cache_flush(&page);
	return 1;
}

/*
 * S10: groundwork for Mesa's Panfrost. A second connection, of the
 * buffer-object type the B2LMali libdrm will open: the GPU properties, a
 * write-combined buffer object mapped here, a fragment clear and a write-value
 * job into it read back on the CPU, a tiler heap and a shader object, all
 * freed with the connection. Logged only; nothing else depends on it. A
 * marker in /var/tmp skips it after a run that never finished.
 */
#define BO_TEST_MARKER "/private/var/tmp/b2l-bo-test.running"
#define BO_TEST_BYTES  0x10000u
#define BO_TEST_COLOUR 0xff2040c0u

/*
 * 1 when a guarded step may run: its marker is absent, or older than this boot
 * (that run ended with the boot). A marker from this boot means the step
 * started and never finished, most likely taking backboardd with it: skip, so
 * a crash costs one restart per boot at most.
 */
static int
once_per_boot(const char *marker)
{
	struct stat st;
	struct timeval boot = { 0, 0 };
	size_t size = sizeof(boot);
	int mib[2] = { CTL_KERN, KERN_BOOTTIME };
	if (stat(marker, &st) == 0 && sysctl(mib, 2, &boot, &size, NULL, 0) == 0 && st.st_mtime >= boot.tv_sec) {
		return 0;
	}
	unlink(marker);
	int fd = open(marker, O_CREAT | O_EXCL | O_WRONLY, 0644);
	if (fd >= 0) {
		close(fd);
	}
	return 1;
}

static int
bo_call(io_connect_t c, uint32_t selector, uint64_t a, uint64_t b, uint64_t *out, uint32_t outs)
{
	uint64_t in[2] = { a, b };
	uint32_t count = outs;
	return (int)IOConnectCallMethod(c, selector, in, 2, NULL, 0, out, &count, NULL, NULL);
}

static void
bo_selftest(void)
{
	if (!once_per_boot(BO_TEST_MARKER)) {
		log_line("BO test: skipped, a run in this boot did not finish (%s)", BO_TEST_MARKER);
		return;
	}
	io_connect_t c = MACH_PORT_NULL;
	io_service_t service = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("B2LMali"));
	kern_return_t kr = service != MACH_PORT_NULL ?
	    IOServiceOpen(service, mach_task_self(), B2L_MALI_CLIENT_BO, &c) : KERN_FAILURE;
	if (service != MACH_PORT_NULL) {
		IOObjectRelease(service);
	}
	if (kr != KERN_SUCCESS) {
		log_line("BO test: open failed kr=0x%x", kr);
		unlink(BO_TEST_MARKER);
		return;
	}

	struct b2l_mali_props props;
	size_t props_size = sizeof(props);
	memset(&props, 0, sizeof(props));
	kr = IOConnectCallMethod(c, kB2LMaliProps, NULL, 0, NULL, 0, NULL, NULL, &props, &props_size);
	log_line("BO test: props kr=0x%x size=%zu gpu=0x%x shader=0x%llx tiler=0x%llx l2=0x%llx threads=%u tex0=0x%x mmu=0x%x",
	    kr, props_size, props.gpu_id, (unsigned long long)props.shader_present,
	    (unsigned long long)props.tiler_present, (unsigned long long)props.l2_present,
	    props.thread_max_threads, props.texture_features[0], props.mmu_features);

	uint64_t out[2] = { 0, 0 };
	kr = bo_call(c, kB2LMaliBoCreate, BO_TEST_BYTES, B2L_MALI_BO_NOEXEC, out, 2);
	uint32_t handle = (uint32_t)out[0];
	uint64_t va = out[1];
	mach_vm_address_t address = 0;
	mach_vm_size_t size = 0;
	kern_return_t mapped = kr ? kr : IOConnectMapMemory64(c, B2L_MALI_BO_MEMORY(handle), mach_task_self(),
	    &address, &size, B2L_MAP_ANYWHERE | B2L_MAP_WRITE_COMBINE);
	log_line("BO test: object kr=0x%x handle=%u va=0x%llx map kr=0x%x at 0x%llx size 0x%llx",
	    kr, handle, (unsigned long long)va, mapped, (unsigned long long)address, (unsigned long long)size);
	if (!kr && !mapped && size >= BO_TEST_BYTES) {
		uint8_t *cpu = (uint8_t *)address;
		volatile uint32_t *pixels = (volatile uint32_t *)(cpu + 0x1000);
		volatile uint32_t *value = (volatile uint32_t *)(cpu + 0x2000);
		for (unsigned i = 0; i < 256; i++) {
			pixels[i] = 0x5aa55aa5u;
		}
		/* A fragment job clearing a 16 x 16 target, as the kernel's self-test. */
		b2l_mali_clear_job(cpu, va, va + 0x1000, 16, 16, 64, BO_TEST_COLOUR);
		uint64_t start = mach_absolute_time();
		kr = bo_call(c, kB2LMaliJobSubmit, va, B2L_MALI_REQ_FS, out, 2);
		uint64_t ticks = mach_absolute_time() - start;
		unsigned bad = 0;
		for (unsigned i = 0; i < 256; i++) {
			bad += pixels[i] != BO_TEST_COLOUR;
		}
		log_line("BO test: clear kr=0x%x status=%llu gpu_ns=%llu call_ticks=%llu bad=%u first=0x%x",
		    kr, (unsigned long long)out[0], (unsigned long long)out[1], (unsigned long long)ticks, bad, pixels[0]);

		/* A write-value job (type 2): a 32-bit immediate (type 6) to +0x2000. */
		volatile uint32_t *job = (volatile uint32_t *)(cpu + 0x800);
		uint64_t target = va + 0x2000;
		for (unsigned i = 0; i < 16; i++) {
			job[i] = 0;
		}
		*value = 0;
		job[4] = 1u | (2u << 1) | (1u << 16);   /* 64-bit descriptor, write value, index 1 */
		job[8] = (uint32_t)target;
		job[9] = (uint32_t)(target >> 32);
		job[10] = 6;
		job[12] = 0xc0ffee42u;
		kr = bo_call(c, kB2LMaliJobSubmit, va + 0x800, 0, out, 2);
		log_line("BO test: write value kr=0x%x status=%llu gpu_ns=%llu value=0x%x",
		    kr, (unsigned long long)out[0], (unsigned long long)out[1], *value);
	}

	/* The tiler heap as Mesa asks for it, and a small shader object. */
	uint64_t heap[2] = { 0, 0 }, code[2] = { 0, 0 };
	kern_return_t heap_kr = bo_call(c, kB2LMaliBoCreate, 128u << 20, B2L_MALI_BO_HEAP | B2L_MALI_BO_NOEXEC, heap, 2);
	mach_vm_address_t heap_address = 0;
	mach_vm_size_t heap_size = 0;
	kern_return_t heap_map = heap_kr ? heap_kr : IOConnectMapMemory64(c, B2L_MALI_BO_MEMORY((uint32_t)heap[0]),
	    mach_task_self(), &heap_address, &heap_size, B2L_MAP_ANYWHERE);
	kern_return_t code_kr = bo_call(c, kB2LMaliBoCreate, 4096, 0, code, 2);
	log_line("BO test: heap kr=0x%x va=0x%llx (map refused: 0x%x) code kr=0x%x va=0x%llx",
	    heap_kr, (unsigned long long)heap[1], heap_map, code_kr, (unsigned long long)code[1]);

	if (address != 0) {
		IOConnectUnmapMemory64(c, B2L_MALI_BO_MEMORY(handle), mach_task_self(), address);
	}
	uint64_t in[1] = { handle };
	uint32_t none = 0;
	kr = IOConnectCallMethod(c, kB2LMaliBoFree, in, 1, NULL, 0, NULL, &none, NULL, NULL);
	kern_return_t again = IOConnectCallMethod(c, kB2LMaliBoFree, in, 1, NULL, 0, NULL, &none, NULL, NULL);
	IOServiceClose(c);
	unlink(BO_TEST_MARKER);
	log_line("BO test: done, free kr=0x%x, second free kr=0x%x (expected not found)", kr, again);
}

/*
 * S10: the keyboard in Notes spun in a loop (boot 35 stacks, 100% CPU): the
 * keyboard dock asks whether dictation works, finds the keyboard's language
 * missing from DictationLanguagesEnabled, rewrites that list (still empty:
 * assistantd knows no supported dictation language here), the write reports
 * a dictation availability change, and the dock asks again, reloading its
 * glyph images from disk each time. A normally set-up phone has the keyboard
 * language in that list, so the first question already succeeds. Put it there
 * once, through cfprefsd, when the list is missing or empty; logged.
 */
static CFIndex
dictation_language_count(CFStringRef key, CFStringRef domain, CFStringRef user)
{
	CFPropertyListRef value = CFPreferencesCopyValue(key, domain, user, kCFPreferencesAnyHost);
	CFIndex count = -1;
	if (value != NULL) {
		if (CFGetTypeID(value) == CFDictionaryGetTypeID()) {
			count = CFDictionaryGetCount((CFDictionaryRef)value);
		}
		CFRelease(value);
	}
	return count;
}

static void
keyboard_dictation_languages(void)
{
	CFStringRef domain = CFSTR("com.apple.keyboard.preferences");
	CFStringRef key = CFSTR("DictationLanguagesEnabled");
	CFStringRef user = CFSTR("mobile");
	CFIndex before = dictation_language_count(key, domain, user);
	if (before > 0) {
		log_line("keyboard: %ld dictation languages enabled, left alone", (long)before);
		return;
	}
	const void *keys[2] = { CFSTR("en_US"), CFSTR("en-US") };
	const void *values[2] = { kCFBooleanTrue, kCFBooleanTrue };
	CFDictionaryRef languages = CFDictionaryCreate(NULL, keys, values, 2, &kCFTypeDictionaryKeyCallBacks,
	    &kCFTypeDictionaryValueCallBacks);
	if (languages == NULL) {
		return;
	}
	CFPreferencesSetValue(key, languages, domain, user, kCFPreferencesAnyHost);
	Boolean synced = CFPreferencesSynchronize(domain, user, kCFPreferencesAnyHost);
	CFRelease(languages);
	log_line("keyboard: dictation languages were %ld (-1 = missing), en_US set: synchronize=%d, now %ld",
	    (long)before, (int)synced, (long)dictation_language_count(key, domain, user));
}

/*
 * S10: with the language in place (build 35) Notes' main thread still spent
 * its time in the same chain, now without the rewrite: AssistantServices keeps
 * reporting a dictation availability change, and each one makes the keyboard
 * dock rebuild its glyphs, which UIKit looks up by scanning the bundle on
 * disk. With dictation off ("Enable Dictation" in Settings, the "Dictation
 * Enabled" key of com.apple.assistant.support) the dock has no microphone and
 * nothing to follow. Logged before and after; set once.
 */
static void
keyboard_dictation_off(void)
{
	CFStringRef domain = CFSTR("com.apple.assistant.support");
	CFStringRef key = CFSTR("Dictation Enabled");
	CFStringRef user = CFSTR("mobile");
	CFPropertyListRef value = CFPreferencesCopyValue(key, domain, user, kCFPreferencesAnyHost);
	int before = value == NULL ? -1 : CFGetTypeID(value) == CFBooleanGetTypeID() ? CFBooleanGetValue(value) : -2;
	if (value != NULL) {
		CFRelease(value);
	}
	if (before == 0) {
		log_line("keyboard: dictation already off");
		return;
	}
	CFPreferencesSetValue(key, kCFBooleanFalse, domain, user, kCFPreferencesAnyHost);
	Boolean synced = CFPreferencesSynchronize(domain, user, kCFPreferencesAnyHost);
	log_line("keyboard: dictation was %d (-1 unset), now off: synchronize=%d", before, (int)synced);
}

/*
 * S10: Mesa on the phone (libb2l-mesa.dylib, published by the kernel from the
 * Mesa workflow's build): its probe, once per boot, beside the drawing client
 * (an OpenGL ES 3 context, a clear and a triangle read back; its own lines
 * start with "mesa:").
 */
#ifdef B2L_MESA_LIBRARY
#define MESA_MARKER "/private/var/tmp/b2l-mesa-probe.running"
static void
mesa_probe(void)
{
	if (!once_per_boot(MESA_MARKER)) {
		log_line("mesa: probe skipped, a run in this boot did not finish (%s)", MESA_MARKER);
		return;
	}
	uint64_t start = mach_absolute_time();
	void *mesa = dlopen(B2L_MESA_LIBRARY, RTLD_NOW | RTLD_LOCAL);
	int (*probe)(void) = mesa != NULL ? (int (*)(void))dlsym(mesa, "b2l_mesa_probe") : NULL;
	const char *error = mesa == NULL ? dlerror() : NULL;
	mach_timebase_info_data_t tb;
	mach_timebase_info(&tb);
	log_line("mesa: %s %s in %llu ms", B2L_MESA_LIBRARY,
	    mesa == NULL ? (error != NULL ? error : "not loaded") : probe != NULL ? "loaded" : "has no probe",
	    (unsigned long long)((mach_absolute_time() - start) * tb.numer / tb.denom / 1000000));
	int result = probe != NULL ? probe() : -1;
	unlink(MESA_MARKER);
	log_line("mesa: probe returned %d", result);
}

/*
 * Metal milestone M0 (docs/metal-on-panfrost.md), with boot argument
 * b2l_mtl_sweep=1: every function of QuartzCore's default.metallib through
 * the AIR frontend and Panfrost's compiler (b2l_mtl_sweep in the Mesa
 * library), on the CPU, in a child process: another backboardd started with
 * B2L_MTL_SWEEP=<first job> in its environment, which this library's
 * constructor sends here before anything of backboardd's own runs, and which
 * exits there. A child that dies (a compiler crash) or stops progressing is
 * started again after the job it was on; the jobs and their results are in
 * the kernel log ("mtl M0:").
 */
#define MTL_SWEEP_MARKER   "/private/var/tmp/b2l-mtl-sweep.running"
#define MTL_SWEEP_PROGRESS "/private/var/tmp/b2l-mtl-sweep.next"
#define MTL_SWEEP_DELAY_S  120u   /* after backboardd starts: the UI and the first apps first */
#define MTL_SWEEP_STALL_S  600u   /* one phase this long is taken as hung (boot 64: 120 s cut the uber shader) */
#define MTL_SWEEP_RESTARTS 40u
#define MTL_SWEEP_FINISHED 4294967295L /* the progress file once b2l_mtl_sweep returns */

extern char **environ;

static void
mtl_sweep_child(const char *start)
{
	/* Background: in boot 65 (utility QoS) backboardd crashed in a texture
	 * upload while this compiled the uber shader beside it, and M0.2 times
	 * only the uber shaders; the times are the little cores' then, an upper
	 * bound. The CPU-usage monitor is turned off for this process: in boot 64
	 * the busy "backboardd" kept spindump on one or two cores for minutes. */
	setpriority(PRIO_PROCESS, 0, 20);
	pthread_set_qos_class_self_np(QOS_CLASS_BACKGROUND, 0);
	int (*disable_cpumon)(pid_t) = (int (*)(pid_t))dlsym(RTLD_DEFAULT, "proc_disable_cpumon");
	if (disable_cpumon != NULL) {
		disable_cpumon(getpid());
	}
	void *mesa = dlopen(B2L_MESA_LIBRARY, RTLD_NOW | RTLD_LOCAL);
	int (*sweep)(unsigned, const char *) =
	    mesa != NULL ? (int (*)(unsigned, const char *))dlsym(mesa, "b2l_mtl_sweep") : NULL;
	_exit(sweep != NULL ? sweep((unsigned)strtoul(start, NULL, 10), MTL_SWEEP_PROGRESS) : 4);
}

static int
boot_arg_present(const char *token)
{
	char args[2048];
	size_t size = sizeof(args) - 1;
	if (sysctlbyname("kern.bootargs", args, &size, NULL, 0) != 0) {
		return 0;
	}
	args[size < sizeof(args) ? size : sizeof(args) - 1] = 0;
	size_t n = strlen(token);
	for (const char *p = args; *p != 0;) {
		while (*p == ' ') {
			p++;
		}
		const char *end = strchr(p, ' ');
		if (end == NULL) {
			end = p + strlen(p);
		}
		if ((size_t)(end - p) == n && memcmp(p, token, n) == 0) {
			return 1;
		}
		p = end;
	}
	return 0;
}

/*
 * S10, round 144: locationd has two clients for the satellite service
 * com.apple.gpsd, and picks one when it starts by its own setting
 * UseLegacyLibXpc. The older one speaks what our service in the place of gpsd
 * answers (userspace/gnss27/b2l-gnss.c). Written once, for the next start of
 * locationd; taken away again with the service (b2l_gnss_ios=0). The switch of
 * Location Services itself is the owner's, in Settings, and is not touched.
 */
static void
location_client(void)
{
	CFStringRef domain = CFSTR("com.apple.locationd");
	CFStringRef key = CFSTR("UseLegacyLibXpc");
	CFStringRef user = CFSTR("mobile");
	int wanted = boot_arg_present("b2l_gnss_ios=0") ? -1 : 1;
	CFPropertyListRef value = CFPreferencesCopyValue(key, domain, user, kCFPreferencesAnyHost);
	int before = value == NULL ? -1 : CFGetTypeID(value) == CFBooleanGetTypeID() ? CFBooleanGetValue(value) : -2;

	if (value != NULL) {
		CFRelease(value);
	}
	if (before == wanted) {
		log_line("location: UseLegacyLibXpc is %d (-1 unset), as wanted", before);
		return;
	}
	CFPreferencesSetValue(key, wanted == 1 ? kCFBooleanTrue : NULL, domain, user, kCFPreferencesAnyHost);
	Boolean synced = CFPreferencesSynchronize(domain, user, kCFPreferencesAnyHost);
	log_line("location: UseLegacyLibXpc was %d (-1 unset), now %d for locationd's next start: synchronize=%d", before, wanted, (int)synced);
}

/* "<job> <phase>" (b2l_mtl_sweep.c): the job, and the phase in *phase when
 * asked for (a AIR, p preprocess, b Bifrost, - between jobs). */
static long
mtl_sweep_progress(char *phase)
{
	char text[24] = { 0 };
	int fd = open(MTL_SWEEP_PROGRESS, O_RDONLY);
	if (phase != NULL) {
		*phase = '?';
	}
	if (fd < 0) {
		return -1;
	}
	ssize_t n = read(fd, text, sizeof(text) - 1);
	close(fd);
	if (n <= 0) {
		return -1;
	}
	char *end = NULL;
	long job = strtol(text, &end, 10);
	if (phase != NULL && end != NULL && end[0] == ' ' && end[1] != 0) {
		*phase = end[1];
	}
	return job;
}

static void *
mtl_sweep_thread(__unused void *argument)
{
	pthread_set_qos_class_self_np(QOS_CLASS_BACKGROUND, 0);
	sleep(MTL_SWEEP_DELAY_S);
	char path[1024];
	uint32_t path_size = sizeof(path);
	if (_NSGetExecutablePath(path, &path_size) != 0) {
		log_line("mtl M0: no executable path");
		return NULL;
	}
	unsigned envc = 0;
	while (environ[envc] != NULL) {
		envc++;
	}
	char **envp = calloc(envc + 2, sizeof(char *));
	if (envp == NULL) {
		return NULL;
	}
	unlink(MTL_SWEEP_PROGRESS);
	unsigned start = 0, restarts = 0;
	for (;;) {
		char variable[48];
		snprintf(variable, sizeof(variable), "B2L_MTL_SWEEP=%u", start);
		for (unsigned i = 0; i < envc; i++) {
			envp[i] = environ[i];
		}
		envp[envc] = variable;
		envp[envc + 1] = NULL;
		char *argv[] = { path, NULL };
		pid_t pid = 0;
		int error = posix_spawn(&pid, path, NULL, NULL, argv, envp);
		if (error != 0) {
			log_line("mtl M0: posix_spawn %s failed: %d", path, error);
			break;
		}
		log_line("mtl M0: child %d from job %u", pid, start);
		long last = -2;
		unsigned still = 0;
		/* known: 1 when waitpid gave the status. When backboardd ignores
		 * SIGCHLD the child is reaped without one (ECHILD), and only its
		 * progress file says whether it finished (MTL_SWEEP_FINISHED). */
		int status = 0, known = 0, killed = 0;
		for (;;) {
			pid_t done = waitpid(pid, &status, WNOHANG);
			if (done == pid) {
				known = 1;
				break;
			}
			if (done < 0 && errno != EINTR && kill(pid, 0) != 0) {
				break;
			}
			sleep(1);
			char phase = '?';
			long now = mtl_sweep_progress(&phase);
			long key = now * 256 + (unsigned char)phase;   /* a new phase is progress too */
			still = key == last ? still + 1 : 0;
			last = key;
			if (still >= MTL_SWEEP_STALL_S) {
				log_line("mtl M0: job %ld phase %c still running after %u s, child %d killed", now, phase,
				    still, pid);
				kill(pid, SIGKILL);
				known = waitpid(pid, &status, 0) == pid;
				killed = 1;
				break;
			}
		}
		char phase = '?';
		long at = mtl_sweep_progress(&phase);
		if (at == MTL_SWEEP_FINISHED) {
			log_line("mtl M0: child %d finished the sweep", pid);
			break;
		}
		if (!killed && known && WIFEXITED(status)) {
			log_line("mtl M0: child %d exited %d (last job %ld)", pid, WEXITSTATUS(status), at);
			break;
		}
		log_line("mtl M0: child %d %s (signal %d) at job %ld phase %c", pid, killed ? "killed" : "died",
		    killed ? SIGKILL : ((known && WIFSIGNALED(status)) ? WTERMSIG(status) : -1), at, phase);
		if (at < 0 || ++restarts > MTL_SWEEP_RESTARTS) {
			break;
		}
		start = (unsigned)at + 1;
	}
	free(envp);
	return NULL;
}

static void
mtl_sweep_start(void)
{
	if (!boot_arg_present("b2l_mtl_sweep=1")) {
		return;
	}
	/* Once per boot: a second backboardd (after a crash) does not start it
	 * again. The marker stays; the next boot finds it older than itself. */
	if (!once_per_boot(MTL_SWEEP_MARKER)) {
		log_line("mtl M0: sweep already started in this boot");
		return;
	}
	pthread_t thread;
	pthread_attr_t attributes;
	pthread_attr_init(&attributes);
	pthread_attr_setdetachstate(&attributes, PTHREAD_CREATE_DETACHED);
	pthread_create(&thread, &attributes, mtl_sweep_thread, NULL);
	pthread_attr_destroy(&attributes);
}
#else
static void
mesa_probe(void)
{
	log_line("mesa: no library in this build");
}

static void
mtl_sweep_child(__unused const char *start)
{
	_exit(4);
}

static void
mtl_sweep_start(void)
{
}
#endif

/*
 * Metal milestones M1 and M2a (docs/metal-on-panfrost.md), with boot argument
 * b2l_metal=N (N >= 1): B2LMali publishes an IOAcceleratorES that names the
 * B2LMetal plug-in, and 60 s after backboardd starts, once per boot, another
 * backboardd is started with B2L_MTL_TEST=1: the only process b2l_metal=1
 * shows the device to. This library's constructor sends that process here
 * before anything of backboardd's own runs; it runs the Metal test of
 * userspace/b2l-mtltest.c (buffers, blits, textures, IOSurface clears read
 * back, QuartzCore's library, two pipelines compiled by Panfrost; "mtl M2:
 * test:") and exits. Nothing is drawn yet (M2b).
 */
#define MTL_TEST_MARKER  "/private/var/tmp/b2l-mtl-test.running"
/* M4 (boot 85): 60 s after backboardd's start the test ran from 83 to 106 s,
 * while backboardd made its first frames (109 s); it now waits for them. */
#define MTL_TEST_DELAY_S 200u
#define MTL_TEST_LIMIT_S 180u   /* shader translations, then Core Animation's own renderer */

extern char **environ;

void b2l_mtl_test_run(void) __attribute__((visibility("hidden")));

static int
boot_arg_int(const char *prefix)
{
	char args[2048];
	size_t size = sizeof(args) - 1;
	if (sysctlbyname("kern.bootargs", args, &size, NULL, 0) != 0) {
		return 0;
	}
	args[size < sizeof(args) ? size : sizeof(args) - 1] = 0;
	size_t n = strlen(prefix);
	for (const char *p = args; *p != 0;) {
		while (*p == ' ') {
			p++;
		}
		if (strncmp(p, prefix, n) == 0) {
			return atoi(p + n);
		}
		const char *end = strchr(p, ' ');
		if (end == NULL) {
			break;
		}
		p = end;
	}
	return 0;
}

static void
mtl_test_child(void)
{
	pthread_set_qos_class_self_np(QOS_CLASS_UTILITY, 0);
	b2l_mtl_test_run();
	_exit(0);
}

static void *
mtl_test_thread(__unused void *argument)
{
	pthread_set_qos_class_self_np(QOS_CLASS_UTILITY, 0);
	sleep(MTL_TEST_DELAY_S);
	char path[1024];
	uint32_t path_size = sizeof(path);
	if (_NSGetExecutablePath(path, &path_size) != 0) {
		return NULL;
	}
	unsigned envc = 0;
	while (environ[envc] != NULL) {
		envc++;
	}
	char **envp = calloc(envc + 2, sizeof(char *));
	if (envp == NULL) {
		return NULL;
	}
	for (unsigned i = 0; i < envc; i++) {
		envp[i] = environ[i];
	}
	/* round 136: with b2l_gpu_bench=1 and no b2l_mtl_test=1, the fill bench alone */
	envp[envc] = boot_arg_int("b2l_mtl_test=") < 1 ? "B2L_MTL_TEST=bench" : "B2L_MTL_TEST=1";
	char *argv[] = { path, NULL };
	pid_t pid = 0;
	int error = posix_spawn(&pid, path, NULL, NULL, argv, envp);
	free(envp);
	if (error != 0) {
		log_line("mtl M2: posix_spawn %s failed: %d", path, error);
		return NULL;
	}
	log_line("mtl M2: test child %d started", pid);
	int status = 0;
	for (unsigned waited = 0;; waited++) {
		pid_t done = waitpid(pid, &status, WNOHANG);
		if (done == pid) {
			if (WIFEXITED(status)) {
				log_line("mtl M2: test child %d exited %d", pid, WEXITSTATUS(status));
			} else if (WIFSIGNALED(status)) {
				log_line("mtl M2: test child %d died, signal %d", pid, WTERMSIG(status));
			}
			break;
		}
		if (done < 0 && errno != EINTR && kill(pid, 0) != 0) {
			log_line("mtl M2: test child %d gone, status unknown", pid);
			break;
		}
		if (waited >= MTL_TEST_LIMIT_S) {
			log_line("mtl M2: test child %d still running after %u s, killed", pid, waited);
			kill(pid, SIGKILL);
			waitpid(pid, &status, 0);
			break;
		}
		sleep(1);
	}
	return NULL;
}

static void
mtl_test_start(void)
{
	/* M4 (boot 89): the test child (about 20 s of CPU and GPU in each boot)
	 * runs only with b2l_mtl_test=1. */
	if (boot_arg_int("b2l_metal=") < 1 || (boot_arg_int("b2l_mtl_test=") < 1 && boot_arg_int("b2l_gpu_bench=") < 1)) {
		return;
	}
	if (!once_per_boot(MTL_TEST_MARKER)) {
		return;
	}
	pthread_t thread;
	pthread_attr_t attributes;
	pthread_attr_init(&attributes);
	pthread_attr_setdetachstate(&attributes, PTHREAD_CREATE_DETACHED);
	pthread_create(&thread, &attributes, mtl_test_thread, NULL);
	pthread_attr_destroy(&attributes);
}

/*
 * The drawing client, opened by whichever thread needs it first: the start
 * thread, or Core Animation's render thread making its GLES context.
 */
static pthread_mutex_t connection_lock = PTHREAD_MUTEX_INITIALIZER;

static int
try_open_connection(void)
{
	pthread_mutex_lock(&connection_lock);
	if (connection == MACH_PORT_NULL) {
		io_service_t service = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("B2LMali"));
		if (service != MACH_PORT_NULL) {
			io_connect_t c = MACH_PORT_NULL;
			if (IOServiceOpen(service, mach_task_self(), 0, &c) == KERN_SUCCESS) {
				connection = c;
			}
			IOObjectRelease(service);
		}
	}
	int open = connection != MACH_PORT_NULL;
	pthread_mutex_unlock(&connection_lock);
	return open;
}

/*
 * S10: Core Animation composed by the Mali through Mesa (scripts/mesa,
 * b2l-target/b2l_eagl.c). iOS 26's window server has no OpenGL ES branch of
 * its own: IOMFBDisplay::get_ctx tries Metal, and on failure
 * CA::WindowServer::Server::sw_renderer() makes a CA::OGL::SWContext (stored
 * at server+0xc0) and wraps it in a CA::OGL::Renderer (server+0xc8) that
 * render_update and render_surface draw with. The four instructions that
 * start the SWContext allocation are replaced by a jump to
 * b2l_sw_renderer_stub, which gets the context from b2l_ca_context() and goes
 * back to the store at SWR_RESUME, with x21/x22 as the skipped adrp left them:
 *  - an OpenGL ES context: QuartzCore's gles_new_context() with config type 3
 *    and our EAGL object, i.e. a CA::OGL::GLESContext, which still ships;
 *  - otherwise, the software context exactly as before (sw_new_context(), the
 *    same allocation and constructor sw_renderer inlines).
 * Once per boot: a backboardd that dies while composing on the GPU leaves
 * GLES_MARKER, and the next backboardd of the same boot stays on the CPU.
 * B2L_GLES=0 builds without the patch.
 */
#ifndef B2L_GLES
#define B2L_GLES 1
#endif
#define GLES_MARKER "/private/var/tmp/b2l-gles.running"
#ifndef B2L_GLES_PAN_DEBUG
#define B2L_GLES_PAN_DEBUG ""                 /* Panfrost debug flags for the GLES context, see gles_context */
#endif

/*
 * Boot 46: the GLESContext was made, the display's IOSurface attached and its
 * framebuffer built, then backboardd aborted in CA::OGL::Context::push_surface
 * (ogl-context.cpp:1186, `found != slist->end ()`), called by
 * GLESContext::make_buffer_current. Every surface pushed must be on the
 * context's list (context+0x58, or +0x60 for surfaces flagged 0x400, linked
 * through surface+0x10). In 23G90 the GLES context's create_null_surface and
 * create_surface_with_properties put theirs there with
 * Context::track_surface, but make_buffer_current (the display's buffers) and
 * create_surface_from_iosurface do not; MetalContext::get_surface does. The
 * same gap in the software context is closed in the root
 * (scripts/patch-ca-software-surface.py). Here push_surface's entry first
 * calls b2l_gles_track, which lists the surface with track_surface when the
 * context is ours and the surface is not on its list yet.
 *
 * Boot 53: the display surfaces stayed listed for good, and Core Animation
 * frees them without unlisting (the GLES context never lists them itself):
 * after the screen went off and on, two new display surfaces came and the
 * two freed ones stayed on the list, until CA::OGL::Context::end_rendering,
 * which logs every surface still on the 0x58 list at the end of a frame
 * (every frame, here), read a freed one's link (0x14) and faulted. Only
 * push_surface's own check needs the surface listed (the list is not used
 * after it), so the hook now runs the rest of push_surface as a call and
 * b2l_gles_untrack takes the surface it listed off the list right after.
 */
int b2l_gles_track(void *ctx, void *surface);
void b2l_gles_untrack(void *ctx, void *surface, int listed);
void b2l_push_surface_hook(void);
void b2l_push_surface_body(void);
void b2l_push_surface_body_27(void);
uint64_t b2l_push_surface_resume;
uint64_t b2l_push_surface_body_at;      /* the body for this build's push_surface frame */
__asm__(".text\n.p2align 2\n.globl _b2l_push_surface_hook\n_b2l_push_surface_hook:\n"
    " stp x29, x30, [sp, #-0x50]!\n mov x29, sp\n"
    " stp x0, x1, [sp, #0x10]\n stp x2, x3, [sp, #0x20]\n str x4, [sp, #0x30]\n"
    " bl _b2l_gles_track\n str x0, [sp, #0x38]\n"
    " ldp x0, x1, [sp, #0x10]\n ldp x2, x3, [sp, #0x20]\n ldr x4, [sp, #0x30]\n"
    " adrp x16, _b2l_push_surface_body_at@PAGE\n ldr x16, [x16, _b2l_push_surface_body_at@PAGEOFF]\n"
    " blr x16\n str x0, [sp, #0x40]\n"
    " ldp x0, x1, [sp, #0x10]\n ldr x2, [sp, #0x38]\n bl _b2l_gles_untrack\n"
    " ldr x0, [sp, #0x40]\n ldp x29, x30, [sp], #0x50\n ret\n"
    /* push_surface's displaced entry words, then the rest of it, which returns to the hook */
    ".globl _b2l_push_surface_body\n_b2l_push_surface_body:\n"
    " nop\n sub sp, sp, #0x80\n stp x26, x25, [sp, #0x30]\n stp x24, x23, [sp, #0x40]\n"
    " adrp x16, _b2l_push_surface_resume@PAGE\n ldr x16, [x16, _b2l_push_surface_resume@PAGEOFF]\n br x16\n"
    /* iOS 27.2.1 (24B156): the same function with a 0x70-byte frame */
    ".globl _b2l_push_surface_body_27\n_b2l_push_surface_body_27:\n"
    " nop\n sub sp, sp, #0x70\n stp x26, x25, [sp, #0x20]\n stp x24, x23, [sp, #0x30]\n"
    " adrp x16, _b2l_push_surface_resume@PAGE\n ldr x16, [x16, _b2l_push_surface_resume@PAGEOFF]\n br x16\n");

/*
 * Boot 47: the GLESContext drew for 80 s (shaders, draws, both display
 * buffers attached, no GL error) while the panel stayed black: GLESContext
 * never calls flush, finish or a fence itself, so Panfrost kept each frame's
 * batch pending when the buffer went to the display. The buffer reaches the
 * framebuffer through IOMFBDisplay::fb_swap_set_layer (only caller:
 * swap_set_layer); its entry first calls b2l_gles_before_swap, which has
 * Mesa finish the context's work (b2l_eagl_flush).
 */
void b2l_gles_before_swap(void *surface);
void b2l_swap_layer_hook(void);
uint64_t b2l_swap_layer_resume;
__asm__(".text\n.p2align 2\n.globl _b2l_swap_layer_hook\n_b2l_swap_layer_hook:\n"
    " stp x29, x30, [sp, #-0x60]!\n mov x29, sp\n"
    " stp x0, x1, [sp, #0x10]\n stp x2, x3, [sp, #0x20]\n stp x4, x5, [sp, #0x30]\n stp x6, x7, [sp, #0x40]\n"
    " str x8, [sp, #0x50]\n"
    " mov x0, x3\n bl _b2l_gles_before_swap\n"
    " ldp x0, x1, [sp, #0x10]\n ldp x2, x3, [sp, #0x20]\n ldp x4, x5, [sp, #0x30]\n ldp x6, x7, [sp, #0x40]\n"
    " ldr x8, [sp, #0x50]\n ldp x29, x30, [sp], #0x60\n"
    /* fb_swap_set_layer's displaced entry words, then the rest of it */
    " nop\n stp x28, x27, [sp, #-0x60]!\n stp x26, x25, [sp, #0x10]\n stp x24, x23, [sp, #0x20]\n"
    " adrp x16, _b2l_swap_layer_resume@PAGE\n ldr x16, [x16, _b2l_swap_layer_resume@PAGEOFF]\n br x16\n");

/*
 * Boot 59: the lock screen time, Control Center's glyphs and Settings' icons
 * stayed blank on the GPU (they show in software). GLESContext::get passes
 * ContextProperty 10 to GLContext::get, which answers 1 for 10-12, so Core
 * Animation draws paths on the GPU (Shape::render_path for shape layers,
 * CG::fill_path and CG::DrawLines for vector content: glyph outlines,
 * symbols): it sets up the path texture functions and calls
 * draw_path_cubics / draw_path_rects, which only the Metal context
 * implements (CA::OGL::Context's are a bare ret; the GL shader generator has
 * no sampling for those functions either: the "s0 undeclared" shaders).
 * Nothing was drawn. GLESContext::get's jump table entry for property 10 now
 * points at the case that returns 0 (mov w0, #0; ret), and Core Animation
 * scan-converts paths on the CPU and draws them as images, as it does for a
 * context without GPU paths.
 */
#define GLES_GET_PATHS   10             /* GPU path rendering */
#define GLES_GET_PATHS_WAS 0x78         /* the case that tail-calls GLContext::get */
static const uint32_t GLES_GET_ZERO_WORDS[2] = { 0x52800000, 0xd65f03c0 };
static char gles_paths_note[96] = "not patched";

/*
 * The GLES path's places in QuartzCore, per build of the shared cache, chosen
 * by the cache's UUID. 24B156 (iOS 27.2.1) was found from 23G90's by symbol,
 * with both caches' local symbols, and checked word for word:
 *  - the same code at every place but two: push_surface's frame is 0x70
 *    bytes (was 0x80), hence its own displaced words; sw_renderer lost its
 *    stack check, so the allocation it skips starts at +0x24 (was +0x34), and
 *    it keeps the renderer at server+0xc8 (was +0xc0), which the resumed
 *    store does by itself;
 *  - CA::OGL::Context grew: its two surface lists are at +0x60/+0x68 (were
 *    +0x58/+0x60) and a surface's flags at +0x64 (were +0x5c). The link
 *    (+0x10), the state pointer (+0x10) and its function byte (+0x10, read by
 *    b2l_eagl.c), gles_new_context's config and GLESContext::get's jump
 *    table are unchanged, as are the GLI dispatch slots GLESContext uses.
 * The draw hooks (install_hook, B2L_GPU_HOOKS) read many more of the
 * context's fields, most of which moved: they stay 23G90-only.
 */
struct gles_build {
	const char *name;
	const char uuid[17];
	uint64_t qc_base;               /* QuartzCore's unslid header */
	uint64_t swr_patch, swr_resume, swr_x21_page, swr_x22_page;
	uint32_t swr_patch_words[4], swr_resume_words[2];
	uint64_t sw_new, gles_new;      /* sw_new_context, gles_new_context */
	uint32_t sw_new_words[2], gles_new_words[2];
	uint64_t push_surface, track_surface, fb_swap_set_layer;
	uint32_t push_words[4], track_words[4], swap_words[4];
	void (*push_body)(void);
	uint64_t get_table, get_base, get_zero;     /* GLESContext::get */
	uint32_t get_words[4];          /* adrp; add; ldrsw; adr at get_base - 0xc */
	uint32_t surface_flags, list0, list1;
};

static const struct gles_build gles_builds[] = {
	{
		"23G90", "\xcc\x67\x0b\x30\x8f\xdb\x34\xda\xaf\xab\x7a\xee\x12\x51\x38\x4b", 0x183ed7000ull,
		/* sw_renderer: adrp x21; ldr x8, [x21, #0xeb8]; cmn; b.ne ... str x20, [x19, #0xc0];
		 * x22's adrp is at 0x1841bfac8 */
		0x1841bfab8ull, 0x1841bfb1cull, 0x1ecd9c000ull, 0x1ecd9e000ull,
		{ 0xb0345ef5, 0xf9475ea8, 0xb100051f, 0x54000b61 }, { 0xf9006274, 0xf9475ea8 },
		0x184109ac4ull, 0x184109d38ull,
		{ 0xd503201f, 0xa9be4ff4 }, { 0xb9400008, 0x71000d1f },    /* ldr w8, [x0]; cmp w8, #3 */
		0x183f13150ull, 0x1840d8c58ull, 0x183f5874cull,
		{ 0xd503201f, 0xd10203ff, 0xa90367fa, 0xa9045ff8 }, { 0xd503201f, 0xd10183ff, 0xa90357f6, 0xa9044ff4 },
		{ 0xd503201f, 0xa9ba6ffc, 0xa90167fa, 0xa9025ff8 },
		b2l_push_surface_body,
		0x184072efcull, 0x1840d59acull, 0x1840d59e8ull,
		{ 0xb0fffcf1, 0x913bf231, 0xb8b07a30, 0x10000011 },
		0x5c, 0x58, 0x60,
	},
	{
		"24B156", "\x8f\xeb\xf8\xf6\xd1\x8d\x34\x0d\x8a\x42\x09\x5a\x25\x4c\x8e\x62", 0x1842d4000ull,
		/* sw_renderer+0x24: adrp x21; ldr x8, [x21, #0x398]; cmn; b.ne ... +0x88: str x20,
		 * [x19, #0xc8]; x22's adrp is at 0x18467140c */
		0x1846713fcull, 0x184671460ull, 0x1edf3e000ull, 0x1edf3f000ull,
		{ 0xb034c675, 0xf941cea8, 0xb100051f, 0x54000aa1 }, { 0xf9006674, 0xf941cea8 },
		0x1845972e4ull, 0x18459745cull,
		{ 0xd503201f, 0xa9be4ff4 }, { 0xb9400008, 0x71000d1f },
		0x18434f83cull, 0x1843f5ec8ull, 0x184364084ull,
		{ 0xd503201f, 0xd101c3ff, 0xa90267fa, 0xa9035ff8 }, { 0xd503201f, 0xd10183ff, 0xa90357f6, 0xa9044ff4 },
		{ 0xd503201f, 0xa9ba6ffc, 0xa90167fa, 0xa9025ff8 },
		b2l_push_surface_body_27,
		0x1844e49c8ull, 0x18455cde8ull, 0x18455ce24ull,
		{ 0x90fffc51, 0x91272231, 0xb8b07a30, 0x10000011 },
		0x64, 0x60, 0x68,
	},
};
static const struct gles_build *gles_layout;   /* this cache's, once install_gles_hook found it */

/*
 * Word for word, with pacibsp and nop as one: the arm64e conversion turns
 * pacibsp into a nop, and on the S10's cores (no pointer authentication) it
 * is a hint that does nothing either way.
 */
static int
words_match(const uint32_t *at, const uint32_t *want, unsigned count)
{
	for (unsigned i = 0; i < count; i++) {
		uint32_t a = at[i] == 0xd503237f ? 0xd503201f : at[i];
		uint32_t w = want[i] == 0xd503237f ? 0xd503201f : want[i];
		if (a != w) {
			return 0;
		}
	}
	return 1;
}

static const struct gles_build *
gles_build_of_cache(void)
{
	uuid_t uuid;
	if (!_dyld_get_shared_cache_uuid(uuid)) {
		return NULL;
	}
	for (unsigned i = 0; i < sizeof(gles_builds) / sizeof(gles_builds[0]); i++) {
		if (!memcmp(uuid, gles_builds[i].uuid, 16)) {
			return &gles_builds[i];
		}
	}
	return NULL;
}

static void
install_gles_no_paths(uint64_t slide)
{
	const struct gles_build *b = gles_layout;
	const uint32_t *code = (const uint32_t *)(b->get_base - 0xc + slide);
	const uint32_t *zero = (const uint32_t *)(b->get_zero + slide);
	int32_t *entry = (int32_t *)(b->get_table + slide) + (GLES_GET_PATHS - 1);
	if (!words_match(code, b->get_words, 4) || !words_match(zero, GLES_GET_ZERO_WORDS, 2) ||
	    *entry != GLES_GET_PATHS_WAS) {
		snprintf(gles_paths_note, sizeof(gles_paths_note), "words differ: %08x %08x entry 0x%x", code[0], zero[0],
		    (unsigned)*entry);
		return;
	}
	vm_address_t page = (vm_address_t)entry & ~(vm_address_t)(vm_page_size - 1);
	kern_return_t kr = vm_protect(mach_task_self(), page, vm_page_size, FALSE,
	    VM_PROT_READ | VM_PROT_WRITE | VM_PROT_COPY);
	if (kr) {
		snprintf(gles_paths_note, sizeof(gles_paths_note), "table not writable (%d)", kr);
		return;
	}
	*entry = (int32_t)(b->get_zero - b->get_base);
	vm_protect(mach_task_self(), page, vm_page_size, FALSE, VM_PROT_READ | VM_PROT_EXECUTE);
	snprintf(gles_paths_note, sizeof(gles_paths_note), "property %d answers 0 (entry at %p)", GLES_GET_PATHS,
	    (void *)entry);
}

static void *gles_ctx;                  /* the window server's GLESContext */
static void (*track_surface_function)(void *, void *);
static unsigned gles_tracked, gles_untracked;
static int (*eagl_flush_function)(void);
static unsigned gles_swaps;

void
b2l_gles_before_swap(void *surface)
{
	if (gles_ctx == NULL) {
		return;
	}
	int r = eagl_flush_function != NULL ? eagl_flush_function() : -9;
	if (gles_swaps++ < 4) {
		log_line("gles: display buffer %p to the framebuffer: Mesa finish -> %d (swap %u)", surface, r, gles_swaps);
	}
}

/* 1 when the surface was listed by the hook (and is to be unlisted after push_surface). */
int
b2l_gles_track(void *ctx, void *surface)
{
	if (ctx == NULL || ctx != gles_ctx || surface == NULL || gles_layout == NULL) {
		return 0;
	}
	uint32_t flags = *(const uint32_t *)((const char *)surface + gles_layout->surface_flags);
	/* Either list counts as listed (the flag can change after tracking). */
	const unsigned lists[2] = { gles_layout->list0, gles_layout->list1 };
	for (unsigned l = 0; l < 2; l++) {
		void *const *head = (void *const *)((const char *)ctx + lists[l]);
		for (void *s = *head; s != NULL; s = *(void *const *)((const char *)s + 0x10)) {
			if (s == surface) {
				return 0;
			}
		}
	}
	/*
	 * Boot 50: a display surface Core Animation had taken off the list came
	 * back to push_surface with its link (surface+0x10) still set, and
	 * track_surface asserts on a set link. Off both lists, the link is stale:
	 * clear it, then list the surface.
	 */
	void **link = (void **)((char *)surface + 0x10);
	if (*link != NULL) {
		if (gles_tracked < 16) {
			log_line("gles: surface %p (flags 0x%x) off the list with a stale link %p: cleared", surface, flags,
			    *link);
		}
		*link = NULL;
	}
	track_surface_function(ctx, surface);
	if (gles_tracked++ < 16) {
		log_line("gles: surface %p (flags 0x%x) put on the context's list before push_surface (%u)", surface,
		    flags, gles_tracked);
	}
	return 1;
}

/* After push_surface: the surface the hook listed comes off the list again, link cleared. */
void
b2l_gles_untrack(void *ctx, void *surface, int listed)
{
	if (!listed) {
		return;
	}
	const unsigned lists[2] = { gles_layout->list0, gles_layout->list1 };
	for (unsigned l = 0; l < 2; l++) {
		void **link = (void **)((char *)ctx + lists[l]);
		for (void *s = *link; s != NULL; link = (void **)((char *)s + 0x10), s = *link) {
			if (s == surface) {
				void **next = (void **)((char *)surface + 0x10);
				*link = *next;
				*next = NULL;
				if (gles_untracked++ < 8) {
					log_line("gles: surface %p off the context's list after push_surface (%u)", surface,
					    gles_untracked);
				}
				return;
			}
		}
	}
	if (gles_untracked++ < 8) {
		log_line("gles: surface %p was no longer on the list after push_surface", surface);
	}
}

/* ldr x16, #8; br x16; .quad target over 16 bytes of code. */
static kern_return_t
patch_jump(uint32_t *at, void (*target)(void))
{
	vm_address_t page = (vm_address_t)at & ~(vm_address_t)(vm_page_size - 1);
	kern_return_t kr = vm_protect(mach_task_self(), page, vm_page_size, FALSE,
	    VM_PROT_READ | VM_PROT_WRITE | VM_PROT_COPY);
	if (kr) {
		return kr;
	}
	struct { uint32_t ldr, br; uint64_t address; } patch = { 0x58000050, 0xd61f0200, (uint64_t)(uintptr_t)target };
	memcpy(at, &patch, sizeof(patch));
	sys_icache_invalidate(at, sizeof(patch));
	vm_protect(mach_task_self(), page, vm_page_size, FALSE, VM_PROT_READ | VM_PROT_EXECUTE);
	return KERN_SUCCESS;
}

void *b2l_ca_context(void *server);
void b2l_sw_renderer_stub(void);
uint64_t b2l_swr_resume, b2l_swr_x21, b2l_swr_x22;
__asm__(".text\n.p2align 2\n.globl _b2l_sw_renderer_stub\n_b2l_sw_renderer_stub:\n"
    " mov x0, x19\n bl _b2l_ca_context\n mov x20, x0\n"
    " adrp x16, _b2l_swr_x21@PAGE\n ldr x21, [x16, _b2l_swr_x21@PAGEOFF]\n"
    " adrp x16, _b2l_swr_x22@PAGE\n ldr x22, [x16, _b2l_swr_x22@PAGEOFF]\n"
    " adrp x16, _b2l_swr_resume@PAGE\n ldr x16, [x16, _b2l_swr_resume@PAGEOFF]\n br x16\n");

static void *(*sw_new_context_function)(void *, void *, unsigned);
static void *(*gles_new_context_function)(void *, void *, unsigned);
static int gles_hooked;                 /* the patch is in */
static char gles_install_note[160] = "not installed";
static int gles_asked;
static int gles_active;

/* From the constructor, before Core Animation makes any renderer; logged later. */
static void
install_gles_hook(void)
{
	if (!B2L_GLES) {
		snprintf(gles_install_note, sizeof(gles_install_note), "off in this build");
		return;
	}
	const struct gles_build *b = gles_build_of_cache();
	if (b == NULL) {
		snprintf(gles_install_note, sizeof(gles_install_note), "cache is neither 23G90 nor 24B156");
		return;
	}
	uint64_t slide = quartzcore_slide_for(b->qc_base);
	if (!slide) {
		snprintf(gles_install_note, sizeof(gles_install_note), "cache %s: QuartzCore not loaded", b->name);
		return;
	}
	uint32_t *at = (uint32_t *)(b->swr_patch + slide);
	const uint32_t *resume = (const uint32_t *)(b->swr_resume + slide);
	const uint32_t *sw = (const uint32_t *)(b->sw_new + slide);
	const uint32_t *gles = (const uint32_t *)(b->gles_new + slide);
	uint32_t *push = (uint32_t *)(b->push_surface + slide);
	const uint32_t *track = (const uint32_t *)(b->track_surface + slide);
	uint32_t *swap = (uint32_t *)(b->fb_swap_set_layer + slide);
	if (!words_match(at, b->swr_patch_words, 4) || !words_match(resume, b->swr_resume_words, 2) ||
	    !words_match(sw, b->sw_new_words, 2) || !words_match(gles, b->gles_new_words, 2) ||
	    !words_match(push, b->push_words, 4) || !words_match(track, b->track_words, 4) ||
	    !words_match(swap, b->swap_words, 4)) {
		snprintf(gles_install_note, sizeof(gles_install_note),
		    "cache %s, words differ: patch %08x resume %08x sw %08x gles %08x push %08x track %08x swap %08x", b->name,
		    at[0], resume[0], sw[1], gles[0], push[1], track[1], swap[1]);
		return;
	}
	gles_layout = b;
	sw_new_context_function = (void *(*)(void *, void *, unsigned))(uintptr_t)sw;
	gles_new_context_function = (void *(*)(void *, void *, unsigned))(uintptr_t)gles;
	track_surface_function = (void (*)(void *, void *))(uintptr_t)track;
	b2l_swr_resume = (uint64_t)(uintptr_t)resume;
	b2l_swr_x21 = b->swr_x21_page + slide;
	b2l_swr_x22 = b->swr_x22_page + slide;
	b2l_push_surface_resume = (uint64_t)(uintptr_t)(push + 4);
	b2l_push_surface_body_at = (uint64_t)(uintptr_t)b->push_body;
	b2l_swap_layer_resume = (uint64_t)(uintptr_t)(swap + 4);
	/* push_surface and fb_swap_set_layer first: their hooks do nothing until
	 * a GLES context exists. */
	kern_return_t kr = patch_jump(push, b2l_push_surface_hook);
	if (kr) {
		snprintf(gles_install_note, sizeof(gles_install_note), "push_surface not writable (%d)", kr);
		return;
	}
	kr = patch_jump(swap, b2l_swap_layer_hook);
	if (kr) {
		snprintf(gles_install_note, sizeof(gles_install_note), "fb_swap_set_layer not writable (%d)", kr);
		return;
	}
	kr = patch_jump(at, b2l_sw_renderer_stub);
	if (kr) {
		snprintf(gles_install_note, sizeof(gles_install_note), "sw_renderer not writable (%d)", kr);
		return;
	}
	install_gles_no_paths(slide);   /* only GLES contexts ask GLESContext::get */
	gles_hooked = 1;
	snprintf(gles_install_note, sizeof(gles_install_note),
	    "cache %s: sw_renderer patched at %p, push_surface at %p, fb_swap_set_layer at %p", b->name, (void *)at,
	    (void *)push, (void *)swap);
}

static void *
gles_context(void *server)
{
	if (gles_asked++) {
		log_line("gles: window server %p asks for a renderer too; software for it", server);
		return NULL;
	}
	unsigned waited = 0;
	while (!try_open_connection() && waited < 150) {
		usleep(100000);
		waited++;
	}
	if (connection == MACH_PORT_NULL) {
		return NULL;            /* no B2LMali in 15 s: nothing to log with */
	}
	log_line("gles: window server %p makes its renderer (B2LMali after %u ms)", server, waited * 100);
#ifdef B2L_MESA_LIBRARY
	if (!once_per_boot(GLES_MARKER)) {
		log_line("gles: a backboardd of this boot composed on the GPU and is gone (%s): software", GLES_MARKER);
		return NULL;
	}
	mach_timebase_info_data_t tb;
	mach_timebase_info(&tb);
	uint64_t start = mach_absolute_time();
	void *mesa = dlopen(B2L_MESA_LIBRARY, RTLD_NOW | RTLD_LOCAL);
	void *(*create)(void) = mesa != NULL ? (void *(*)(void))dlsym(mesa, "b2l_eagl_context_create") : NULL;
	if (create == NULL) {
		const char *error = dlerror();
		log_line("gles: %s: %s; software", B2L_MESA_LIBRARY, mesa == NULL ? (error ? error : "not loaded") :
		    "no b2l_eagl_context_create");
		unlink(GLES_MARKER);
		return NULL;
	}
	eagl_flush_function = (int (*)(void))dlsym(mesa, "b2l_eagl_flush");
	/*
	 * Boots 49-50: Core Animation's frames on the Mali had quads losing or
	 * stretching a triangle, different in every frame although nothing moved,
	 * with every job done and no fault; neither the tiler job barrier nor the
	 * copy routines changed it. Intermediate surfaces left with pieces of
	 * other draws would look like that. Boot 51 turned AFBC and transaction
	 * elimination off (noafbc,nocrc): no change; boot 52 without fp16
	 * (nofp16): no change either. Kept as a hook for further tests (Panfrost
	 * reads PAN_MESA_DEBUG when the screen is made, inside create); the
	 * suspect is now the last vertex of indexed draws (b2l_eagl.c).
	 */
	if (B2L_GLES_PAN_DEBUG[0] != '\0') {
		setenv("PAN_MESA_DEBUG", B2L_GLES_PAN_DEBUG, 0);
	}
	log_line("gles: PAN_MESA_DEBUG=%s", getenv("PAN_MESA_DEBUG") ? getenv("PAN_MESA_DEBUG") : "(none)");
	void *eagl = create();
	if (eagl == NULL) {
		log_line("gles: no EAGL context; software");
		unlink(GLES_MARKER);
		return NULL;
	}
	struct { uint32_t type, pad; void *eagl; } config = { 3, 0, eagl };
	void *ctx = gles_new_context_function(&config, NULL, 0);
	log_line("gles: CA::OGL::GLESContext %p on EAGL object %p in %llu ms%s", ctx, eagl,
	    (unsigned long long)((mach_absolute_time() - start) * tb.numer / tb.denom / 1000000),
	    ctx != NULL ? ": Core Animation composes on the Mali" : "; software");
	if (ctx == NULL) {
		unlink(GLES_MARKER);
	}
	/* b2l_eagl.c reads Core Animation's current function from it for the draws made with no
	 * program (see "Draws with no program" there). */
	void (*set_ca_context)(void *) = (void (*)(void *))dlsym(mesa, "b2l_eagl_set_ca_context");
	if (set_ca_context != NULL && ctx != NULL) {
		set_ca_context(ctx);
	}
	gles_ctx = ctx;
	gles_active = ctx != NULL;
	return ctx;
#else
	log_line("gles: no Mesa library in this build; software");
	return NULL;
#endif
}

/* From b2l_sw_renderer_stub, on the thread making the window server's renderer. */
void *
b2l_ca_context(void *server)
{
	void *ctx = gles_context(server);
	return ctx != NULL ? ctx : sw_new_context_function(NULL, NULL, 0);
}

/*
 * 2026-11-16: where Core Animation's render threads spend their time, to aim
 * the speed work. A thread samples "com.apple.coreanimation.display.primary"
 * and "...render-server" PROF_HZ times a second (thread_info for the run
 * state, thread_get_state for the PC; the kernel stops the thread for the
 * read) and every PROF_PERIOD_S logs: running samples per image (Mesa,
 * QuartzCore, libsystem...), what the waiting ones wait in (mach_msg2_trap is
 * idle, __ioctl the GPU, __psynch_* a lock), and the busiest 64-byte code
 * ranges as image+offset, to symbolise offline (Mesa's nm list, the shared
 * cache's symbols). Diagnostics only: B2L_PROFILE=1 builds with it. Off since
 * round 124: 200 looks a second from inside backboardd, and the kernel's own
 * samples (b2l_persistent_log.c) say the same without them.
 */
#ifndef B2L_PROFILE
#define B2L_PROFILE 0
#endif
#define PROF_HZ          200
#define PROF_PERIOD_S    15
#define PROF_SLOTS       4096           /* power of two */
#define PROF_THREADS     4
#define PROF_TOP         24
#define PROF_WAITS       12
#define PROF_IMAGES      16

struct prof_slot { uint64_t key; uint32_t count; };
static struct prof_slot prof_slots[PROF_SLOTS];
static struct { const char *name; uint32_t count; } prof_waits[PROF_WAITS];
static uint32_t prof_dropped;

static void
prof_add(uint64_t pc)
{
	uint64_t key = pc >> 6;
	uint32_t h = (uint32_t)((key * 0x9E3779B97F4A7C15ull) >> 40) & (PROF_SLOTS - 1);
	for (unsigned i = 0; i < PROF_SLOTS; i++, h = (h + 1) & (PROF_SLOTS - 1)) {
		if (prof_slots[h].key == key) {
			prof_slots[h].count++;
			return;
		}
		if (prof_slots[h].key == 0) {
			prof_slots[h].key = key;
			prof_slots[h].count = 1;
			return;
		}
	}
	prof_dropped++;
}

static void
prof_wait(uint64_t pc)
{
	Dl_info info;
	const char *name = dladdr((void *)(uintptr_t)pc, &info) && info.dli_sname ? info.dli_sname : "?";
	for (unsigned i = 0; i < PROF_WAITS; i++) {
		if (prof_waits[i].name == name || prof_waits[i].name == NULL) {
			prof_waits[i].name = name;
			prof_waits[i].count++;
			return;
		}
	}
	prof_dropped++;
}

static const char *
prof_base_name(const char *path)
{
	const char *slash = path ? strrchr(path, '/') : NULL;
	return slash ? slash + 1 : path ? path : "?";
}

/*
 * Boot 93: in the stalls after a lock-screen swipe backboardd ran 68 % of a
 * CPU and its render thread spent 35-65 % of its running samples in
 * libsystem_malloc (and libsystem_platform's memmove/memset); a PC alone
 * cannot say who asks. For such a sample the thread is suspended for the
 * walk of its frame records (read with vm_read_overwrite: no malloc and no
 * lock while it is stopped), resumed, and then the first return address
 * outside the allocator's libraries is counted, and the first outside every
 * system library too: who allocates, and the Core Animation, Mesa or
 * B2LMetal code above it.
 */
static void prof_put(char *line, size_t size, size_t *used, const char *head, const char *format, ...);
#define PROF_CALLERS     1024           /* power of two */
#define PROF_CALLER_TOP  12
#define PROF_WALK        12
static struct prof_slot prof_callers[2][PROF_CALLERS];  /* [0] the direct caller, [1] the first non-system */
static uint32_t prof_alloc_samples;
static const void *prof_malloc_base, *prof_platform_base, *prof_c_base;
/* Boot 94: the first code outside the system was Mesa's own ralloc (the
 * library is stripped, so the names are the nearest exported ones and the
 * offsets are read against its symbol map). The callers above that matter,
 * so each sample also counts its first four non-system return addresses as
 * one chain. */
#define PROF_CHAIN       4
#define PROF_CHAINS      256            /* power of two */
#define PROF_CHAIN_TOP   8
static struct { uint64_t pc[PROF_CHAIN]; uint32_t count; } prof_chains[PROF_CHAINS];

static void
prof_chain_count(const uint64_t *pc, unsigned n)
{
	uint64_t h = 0;
	for (unsigned i = 0; i < PROF_CHAIN; i++) {
		h = (h ^ (i < n ? pc[i] : 0)) * 0x100000001B3ull;
	}
	uint32_t at = (uint32_t)(h >> 40) & (PROF_CHAINS - 1);
	for (unsigned k = 0; k < PROF_CHAINS; k++, at = (at + 1) & (PROF_CHAINS - 1)) {
		int same = prof_chains[at].count != 0;
		for (unsigned i = 0; same && i < PROF_CHAIN; i++) {
			same = prof_chains[at].pc[i] == (i < n ? pc[i] : 0);
		}
		if (same) {
			prof_chains[at].count++;
			return;
		}
		if (prof_chains[at].count == 0) {
			for (unsigned i = 0; i < PROF_CHAIN; i++) {
				prof_chains[at].pc[i] = i < n ? pc[i] : 0;
			}
			prof_chains[at].count = 1;
			return;
		}
	}
}

static void
prof_count(struct prof_slot *table, uint64_t pc)
{
	uint64_t key = pc >> 2;
	uint32_t h = (uint32_t)((key * 0x9E3779B97F4A7C15ull) >> 40) & (PROF_CALLERS - 1);
	for (unsigned i = 0; i < PROF_CALLERS; i++, h = (h + 1) & (PROF_CALLERS - 1)) {
		if (table[h].key == key) {
			table[h].count++;
			return;
		}
		if (table[h].key == 0) {
			table[h].key = key;
			table[h].count = 1;
			return;
		}
	}
}

static void
prof_walk(thread_act_t thread)
{
	uint64_t ret[PROF_WALK];
	unsigned n = 0;
	if (thread_suspend(thread) != KERN_SUCCESS) {
		return;
	}
	arm_thread_state64_t state;
	mach_msg_type_number_t state_count = ARM_THREAD_STATE64_COUNT;
	if (thread_get_state(thread, ARM_THREAD_STATE64, (thread_state_t)&state, &state_count) == KERN_SUCCESS) {
#if __DARWIN_OPAQUE_ARM_THREAD_STATE64
		uint64_t lr = (uint64_t)(uintptr_t)state.__opaque_lr, fp = (uint64_t)(uintptr_t)state.__opaque_fp;
#else
		uint64_t lr = state.__lr, fp = state.__fp;
#endif
		ret[n++] = lr & 0x00007fffffffffffull;
		for (unsigned hop = 0; n < PROF_WALK && hop < PROF_WALK && fp != 0 && !(fp & 7); hop++) {
			uint64_t record[2];
			vm_size_t got = 0;
			if (vm_read_overwrite(mach_task_self(), (vm_address_t)fp, sizeof(record), (vm_address_t)record,
			    &got) != KERN_SUCCESS || got != sizeof(record)) {
				break;
			}
			uint64_t r = record[1] & 0x00007fffffffffffull;
			if (r == 0) {
				break;
			}
			ret[n++] = r;
			if (record[0] <= fp) {
				break;
			}
			fp = record[0];
		}
	}
	thread_resume(thread);
	prof_alloc_samples++;
	int direct = 0, first = 0;
	uint64_t chain[PROF_CHAIN];
	unsigned chained = 0;
	for (unsigned i = 0; i < n; i++) {
		Dl_info info;
		if (!dladdr((void *)(uintptr_t)ret[i], &info) || info.dli_fbase == NULL) {
			continue;
		}
		const char *name = prof_base_name(info.dli_fname);
		const int allocator = info.dli_fbase == prof_malloc_base || info.dli_fbase == prof_platform_base ||
		    info.dli_fbase == prof_c_base;
		const int system = allocator || !strncmp(name, "libsystem_", 10) || !strncmp(name, "libobjc", 7) ||
		    !strncmp(name, "libc++", 6) || !strncmp(name, "libdyld", 7) || !strcmp(name, "CoreFoundation");
		if (!direct && !allocator) {
			prof_count(prof_callers[0], ret[i]);
			direct = 1;
		}
		if (!system) {
			if (!first) {
				prof_count(prof_callers[1], ret[i]);
				first = 1;
			}
			chain[chained++] = ret[i];
			if (chained == PROF_CHAIN) {
				break;
			}
		}
	}
	if (chained != 0) {
		prof_chain_count(chain, chained);
	}
}

/* The busiest chains, one line each: image+offset of the first, then the
 * offsets of the callers above it in the same image, or image+offset. */
static void
prof_chains_report(void)
{
	for (unsigned k = 0; k < PROF_CHAIN_TOP; k++) {
		unsigned best = PROF_CHAINS;
		for (unsigned s = 0; s < PROF_CHAINS; s++) {
			if (prof_chains[s].count != 0 && (best == PROF_CHAINS || prof_chains[s].count > prof_chains[best].count)) {
				best = s;
			}
		}
		if (best == PROF_CHAINS) {
			break;
		}
		char line[240];
		size_t used = (size_t)snprintf(line, sizeof(line), "prof: chain %u:", prof_chains[best].count);
		const void *base = NULL;
		for (unsigned i = 0; i < PROF_CHAIN && prof_chains[best].pc[i] != 0 && used < sizeof(line); i++) {
			const uint64_t pc = prof_chains[best].pc[i];
			Dl_info info;
			if (dladdr((void *)(uintptr_t)pc, &info) && info.dli_fbase != NULL) {
				const unsigned long long off = (unsigned long long)(pc - (uint64_t)(uintptr_t)info.dli_fbase);
				if (info.dli_fbase == base) {
					used += (size_t)snprintf(line + used, sizeof(line) - used, " < +0x%llx", off);
				} else {
					used += (size_t)snprintf(line + used, sizeof(line) - used, "%s %s+0x%llx", i ? " <" : "",
					    prof_base_name(info.dli_fname), off);
				}
				base = info.dli_fbase;
			} else {
				used += (size_t)snprintf(line + used, sizeof(line) - used, " < 0x%llx", (unsigned long long)pc);
				base = NULL;
			}
		}
		log_line("%s", line);
		prof_chains[best].count = 0;
	}
	memset(prof_chains, 0, sizeof(prof_chains));
}

/* The busiest callers of one table, as image+offset(nearest exported name). */
static void
prof_callers_report(struct prof_slot *table, const char *head)
{
	char line[240];
	size_t used = (size_t)snprintf(line, sizeof(line), "%s", head);
	for (unsigned k = 0; k < PROF_CALLER_TOP; k++) {
		unsigned best = PROF_CALLERS;
		for (unsigned s = 0; s < PROF_CALLERS; s++) {
			if (table[s].count != 0 && (best == PROF_CALLERS || table[s].count > table[best].count)) {
				best = s;
			}
		}
		if (best == PROF_CALLERS) {
			break;
		}
		uint64_t pc = table[best].key << 2;
		Dl_info info;
		if (dladdr((void *)(uintptr_t)pc, &info) && info.dli_fbase != NULL) {
			prof_put(line, sizeof(line), &used, head, " %s+0x%llx(%.32s) %u", prof_base_name(info.dli_fname),
			    (unsigned long long)(pc - (uint64_t)(uintptr_t)info.dli_fbase), info.dli_sname ? info.dli_sname : "?",
			    table[best].count);
		} else {
			prof_put(line, sizeof(line), &used, head, " 0x%llx %u", (unsigned long long)pc, table[best].count);
		}
		table[best].count = 0;
	}
	log_line("%s", line);
}

static unsigned
prof_find_threads(thread_act_t *out, int *kinds)
{
	thread_act_array_t list = NULL;
	mach_msg_type_number_t n = 0;
	unsigned found = 0;
	if (task_threads(mach_task_self(), &list, &n) != KERN_SUCCESS) {
		return 0;
	}
	for (mach_msg_type_number_t i = 0; i < n; i++) {
		char name[96] = "";
		pthread_t p = pthread_from_mach_thread_np(list[i]);
		if (p != NULL) {
			pthread_getname_np(p, name, sizeof(name));
		}
		int kind = strstr(name, "coreanimation.display.primary") ? 0 :
		    strstr(name, "coreanimation.render-server") ? 1 : -1;
		if (kind >= 0 && found < PROF_THREADS) {
			kinds[found] = kind;
			out[found++] = list[i];
		} else {
			mach_port_deallocate(mach_task_self(), list[i]);
		}
	}
	vm_deallocate(mach_task_self(), (vm_address_t)list, n * sizeof(*list));
	return found;
}

/* 1 with the user PC and whether the thread was running. */
static int
prof_sample(thread_act_t thread, uint64_t *pc, int *running)
{
	thread_basic_info_data_t info;
	mach_msg_type_number_t count = THREAD_BASIC_INFO_COUNT;
	if (thread_info(thread, THREAD_BASIC_INFO, (thread_info_t)&info, &count) != KERN_SUCCESS) {
		return 0;
	}
	arm_thread_state64_t state;
	mach_msg_type_number_t state_count = ARM_THREAD_STATE64_COUNT;
	if (thread_get_state(thread, ARM_THREAD_STATE64, (thread_state_t)&state, &state_count) != KERN_SUCCESS) {
		return 0;
	}
#if __DARWIN_OPAQUE_ARM_THREAD_STATE64
	*pc = (uint64_t)(uintptr_t)state.__opaque_pc;
#else
	*pc = state.__pc;
#endif
	*pc &= 0x00007fffffffffffull;   /* drop any pointer signature */
	*running = info.run_state == TH_STATE_RUNNING;
	return *pc != 0;
}

/* Appends to a log line; flushes it first when full. */
static void
prof_put(char *line, size_t size, size_t *used, const char *head, const char *format, ...)
{
	char item[96];
	va_list ap;
	va_start(ap, format);
	int n = vsnprintf(item, sizeof(item), format, ap);
	va_end(ap);
	if (n <= 0) {
		return;
	}
	if (*used + (size_t)n >= size) {
		log_line("%s", line);
		*used = (size_t)snprintf(line, size, "%s", head);
	}
	*used += (size_t)snprintf(line + *used, size - *used, "%s", item);
}

static void
prof_report(unsigned samples, unsigned running, const unsigned *per_kind, unsigned threads)
{
	char line[240];
	size_t used;
	/* Running samples per image. */
	struct { const char *name; uint32_t count; } images[PROF_IMAGES];
	unsigned image_count = 0, other = 0;
	for (unsigned s = 0; s < PROF_SLOTS; s++) {
		if (prof_slots[s].count == 0) {
			continue;
		}
		Dl_info info;
		const char *name = dladdr((void *)(uintptr_t)(prof_slots[s].key << 6), &info) ?
		    prof_base_name(info.dli_fname) : "?";
		unsigned i;
		for (i = 0; i < image_count && images[i].name != name; i++) {
		}
		if (i == image_count && image_count < PROF_IMAGES) {
			images[image_count].name = name;
			images[image_count++].count = 0;
		}
		if (i < image_count) {
			images[i].count += prof_slots[s].count;
		} else {
			other += prof_slots[s].count;
		}
	}
	used = (size_t)snprintf(line, sizeof(line), "prof: %u s, %u threads, %u samples, running %u (display %u, "
	    "render-server %u), dropped %u:", PROF_PERIOD_S, threads, samples, running, per_kind[0], per_kind[1],
	    prof_dropped);
	for (unsigned k = 0; k < image_count; k++) {
		unsigned best = k;
		for (unsigned j = k + 1; j < image_count; j++) {
			best = images[j].count > images[best].count ? j : best;
		}
		__typeof__(images[0]) t = images[k];
		images[k] = images[best];
		images[best] = t;
		prof_put(line, sizeof(line), &used, "prof: images:", " %s %u.%u%%", images[k].name,
		    running ? images[k].count * 100 / running : 0, running ? images[k].count * 1000 / running % 10 : 0);
	}
	if (other) {
		prof_put(line, sizeof(line), &used, "prof: images:", " other %u", other);
	}
	log_line("%s", line);
	/* What the waiting samples wait in. */
	used = (size_t)snprintf(line, sizeof(line), "prof: waiting %u:", samples - running);
	for (unsigned i = 0; i < PROF_WAITS && prof_waits[i].name != NULL; i++) {
		prof_put(line, sizeof(line), &used, "prof: waiting:", " %s %u", prof_waits[i].name, prof_waits[i].count);
	}
	log_line("%s", line);
	/* The busiest 64-byte ranges. */
	used = (size_t)snprintf(line, sizeof(line), "prof: top:");
	for (unsigned k = 0; k < PROF_TOP; k++) {
		unsigned best = PROF_SLOTS;
		for (unsigned s = 0; s < PROF_SLOTS; s++) {
			if (prof_slots[s].count != 0 && (best == PROF_SLOTS || prof_slots[s].count > prof_slots[best].count)) {
				best = s;
			}
		}
		if (best == PROF_SLOTS) {
			break;
		}
		uint64_t pc = prof_slots[best].key << 6;
		Dl_info info;
		if (dladdr((void *)(uintptr_t)pc, &info) && info.dli_fbase != NULL) {
			/* the exported name dladdr finds: right for libsystem's call stubs,
			 * only a neighbour inside Mesa (its own symbols are hidden) */
			prof_put(line, sizeof(line), &used, "prof: top:", " %s+0x%llx(%.40s) %u",
			    prof_base_name(info.dli_fname), (unsigned long long)(pc - (uint64_t)(uintptr_t)info.dli_fbase),
			    info.dli_sname ? info.dli_sname : "?", prof_slots[best].count);
		} else {
			prof_put(line, sizeof(line), &used, "prof: top:", " 0x%llx %u", (unsigned long long)pc,
			    prof_slots[best].count);
		}
		prof_slots[best].count = 0;     /* taken; the table is cleared below */
	}
	log_line("%s", line);
	if (prof_alloc_samples != 0) {
		char head[64];
		snprintf(head, sizeof(head), "prof: %u in the allocator, called from:", prof_alloc_samples);
		prof_callers_report(prof_callers[0], head);
		prof_callers_report(prof_callers[1], "prof: allocating, first code outside the system:");
		prof_chains_report();
	}
	memset(prof_callers, 0, sizeof(prof_callers));
	memset(prof_chains, 0, sizeof(prof_chains));
	prof_alloc_samples = 0;
	memset(prof_slots, 0, sizeof(prof_slots));
	memset(prof_waits, 0, sizeof(prof_waits));
	prof_dropped = 0;
}

static void *
profile_thread(void *unused)
{
	(void)unused;
	pthread_setname_np("b2l.profile");
	sleep(20);                      /* past Core Animation's start */
	Dl_info lib;
	if (dladdr((void *)&malloc, &lib)) prof_malloc_base = lib.dli_fbase;
	if (dladdr((void *)&memset, &lib)) prof_platform_base = lib.dli_fbase;
	if (dladdr((void *)&snprintf, &lib)) prof_c_base = lib.dli_fbase;
	for (;;) {
		thread_act_t threads[PROF_THREADS];
		int kinds[PROF_THREADS];
		unsigned count = prof_find_threads(threads, kinds);
		unsigned samples = 0, running = 0, per_kind[2] = { 0, 0 }, quiet = 0;
		uint64_t until = time(NULL) + PROF_PERIOD_S;
		while ((uint64_t)time(NULL) < until) {
			unsigned ran = 0;
			for (unsigned i = 0; i < count; i++) {
				uint64_t pc;
				int is_running;
				if (!prof_sample(threads[i], &pc, &is_running)) {
					continue;
				}
				samples++;
				if (is_running) {
					running++;
					ran++;
					per_kind[kinds[i]]++;
					prof_add(pc);
					Dl_info where;
					if (prof_malloc_base != NULL && dladdr((void *)(uintptr_t)pc, &where) &&
					    (where.dli_fbase == prof_malloc_base || where.dli_fbase == prof_platform_base)) {
						prof_walk(threads[i]);
					}
				} else {
					prof_wait(pc);
				}
			}
			/*
			 * Boot 62: sampling 200 times a second kept the CPUs awake in
			 * standby too (52 % of the battery overnight). After a second
			 * without a running render thread (display off, nothing drawn)
			 * it looks once a second until they run again.
			 */
			quiet = ran ? 0 : quiet + 1;
			usleep(quiet >= PROF_HZ ? 1000000 : 1000000 / PROF_HZ);
		}
		for (unsigned i = 0; i < count; i++) {
			mach_port_deallocate(mach_task_self(), threads[i]);
		}
		if (count != 0 && running != 0) {
			prof_report(samples, running, per_kind, count);
		} else {
			memset(prof_slots, 0, sizeof(prof_slots));      /* idle: nothing worth a log line */
			memset(prof_callers, 0, sizeof(prof_callers));
			memset(prof_chains, 0, sizeof(prof_chains));
			prof_alloc_samples = 0;
			memset(prof_waits, 0, sizeof(prof_waits));
			prof_dropped = 0;
		}
	}
	return NULL;
}

static void *
start_thread(void *unused)
{
	(void)unused;
	for (int attempt = 0; attempt < 120 && !try_open_connection(); attempt++) {
		sleep(1);
	}
	if (connection == MACH_PORT_NULL) {
		return NULL;
	}
	log_line("library running in pid %d uid %d", getpid(), (int)getuid());
	log_line("gles: %s", gles_install_note);
	log_line("gles: GPU paths: %s", gles_paths_note);
	if (B2L_PROFILE) {
		pthread_t profiler;
		pthread_attr_t attributes;
		pthread_attr_init(&attributes);
		pthread_attr_setdetachstate(&attributes, PTHREAD_CREATE_DETACHED);
		pthread_create(&profiler, &attributes, profile_thread, NULL);
		pthread_attr_destroy(&attributes);
	}
	keyboard_dictation_languages();
	keyboard_dictation_off();
	location_client();
	if (!B2L_GPU_HOOKS) {
		/* S10: only the GPU client the kernel's screen copy needs (B2LMali runs
		 * its runtime while a client is open); Core Animation stays untouched. */
		uint64_t info[3] = { 0, 0, 0 };
		uint32_t count = 3;
		kern_return_t kr = IOConnectCallMethod(connection, kB2LMaliInfo, NULL, 0, NULL, 0, info, &count, NULL, NULL);
		log_line("GPU client open for the kernel's screen copy (kr=0x%x); Core Animation %s", kr,
		    gles_hooked ? "renderer patched for GLES" : "not hooked");
		if (gles_hooked) {
			/* Mesa runs in this process for Core Animation: no second screen
			 * for the probe, no BO test beside it. */
			log_line("gles: BO test and Mesa probe skipped (GLES asked %d, active %d)", gles_asked, gles_active);
			return NULL;
		}
		bo_selftest();          /* beside the open drawing client, as Mesa will be */
		mesa_probe();
		return NULL;
	}
	mach_timebase_info(&timebase);
	window_start = mach_absolute_time();
	shadow_ready = prepare_shadow();
	install_hook();
	log_line("translator ready=%d", shadow_ready);
	bo_selftest();
	mesa_probe();
	return NULL;
}

__attribute__((constructor)) static void
b2l_gpu_start(void)
{
	pthread_t thread;
	pthread_attr_t attributes;

	/* The Metal M1 test's child: ask Metal for its device, log, exit
	 * (mtl_test_thread). */
	if (getenv("B2L_MTL_TEST") != NULL) {
		mtl_test_child();
	}
	/* The Metal M0 sweep's child: compile, log, exit (mtl_sweep_thread). */
	const char *sweep = getenv("B2L_MTL_SWEEP");
	if (sweep != NULL) {
		mtl_sweep_child(sweep);
	}
	install_gles_hook();
	pthread_attr_init(&attributes);
	pthread_attr_setdetachstate(&attributes, PTHREAD_CREATE_DETACHED);
	pthread_create(&thread, &attributes, start_thread, NULL);
	pthread_attr_destroy(&attributes);
	mtl_sweep_start();
	mtl_test_start();
}
