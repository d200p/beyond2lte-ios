/* SPDX-License-Identifier: BSD-2-Clause
 * S10 port, round 136: the Exynos 9820's video codec block, between its parts:
 *   bsd/dev/b2l_mfc.c               the block switched on, its address tables, its firmware
 *   bsd/dev/b2l_mfc_dec.c           /dev/hakios-mfc: sessions, frames, the self-test
 *   iokit/Kernel/arm/B2LSurface.cpp a client's IOSurface as a frame; wired memory
 *   bsd/kern/b2l_hakios_dev.h       calls b2l_mfc_init() at boot
 */
#ifndef B2L_MFC_H
#define B2L_MFC_H
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* At boot: the device, and nothing of the hardware touched. b2l_mfc=0, or an image without the firmware: no device. */
void b2l_mfc_init(void);
void b2l_mfc_decoder_init(void);

/* the block over a firmware that runs; addresses are the block's own (mfc/b2l_sysmmu.h) */
struct b2l_mfc_block {
	volatile uint8_t *regs;
	uint8_t *window;                /* the driver's memory as the kernel sees it: cached, see b2l_mfc_out() */
	uint32_t window_at, window_bytes;
	uint32_t sessions, sessions_bytes;      /* the part of it a session may use */
};
/* once a boot, by the decoder, when the device is first opened; NULL: a step failed and was said */
const struct b2l_mfc_block *b2l_mfc_start(void);
/* the block's clocks asked for (a client has the device) or left to its own gating as the boot chain had them */
void b2l_mfc_clocks(bool on);
/* the lines of [memory, memory + bytes) written to RAM and dropped from every cache */
void b2l_mfc_out(const void *memory, uint32_t bytes);
/* wired memory (b2l_mfc_memory's or a frame's `memory`) at a frame's place for the block; 0, or what is wrong. The block is idle. */
int b2l_mfc_give(uint32_t region, void *descriptor, uint32_t bytes);
void b2l_mfc_take(uint32_t region, uint32_t bytes);
/* a fault of the SysMMUs, said; true when there was one */
bool b2l_mfc_faults(const char *when);
/* nothing the block asks for reaches memory from here on */
void b2l_mfc_shut(void);

/* ---- B2LSurface.cpp ---- */

struct b2l_mfc_frame {
	void *hold;                     /* until b2l_mfc_frame_done() */
	void *descriptor;               /* for b2l_mfc_give() */
	uint8_t *memory;                /* the whole surface as the kernel sees it (cached) */
	uint32_t bytes;
	uint32_t y_offset, uv_offset, y_room, uv_room, y_stride, uv_stride;
	uint32_t width, height, format;
};
/* the surface as a frame, held; ENOENT: no such surface; EINVAL: not two planes; ENOMEM */
int b2l_mfc_frame(uint32_t surface, struct b2l_mfc_frame *frame);
void b2l_mfc_frame_written(void *hold);         /* new pixels: its readers' copies are old */
void b2l_mfc_frame_done(void *hold);
/* zeroed wired memory, any pages; NULL: none. *memory: the kernel's address */
void *b2l_mfc_memory(uint32_t bytes, uint8_t **memory);
void b2l_mfc_memory_free(void *descriptor);
/* the physical address of a descriptor's byte `at` */
uint64_t b2l_mfc_memory_pa(void *descriptor, uint32_t at);

#ifdef __cplusplus
}
#endif
#endif
