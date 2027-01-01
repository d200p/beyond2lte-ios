/* SPDX-License-Identifier: BSD-2-Clause
 * S10 port, round 136: the Exynos 9820's video codec block, between its parts:
 *   bsd/dev/b2l_mfc.c               the block switched on, its address tables, its firmware
 *   bsd/dev/b2l_mfc_dec.c           /dev/hakios-mfc: sessions, frames, the self-test
 *   bsd/dev/b2l_mfc_enc.c           /dev/b2l-mfc-enc0 and 1: pictures into H.264 (round 151) and HEVC (177)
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
/* the memory b2l_mfc_start() needs, and nothing of the hardware; false: there is none just now, the next one asks again */
bool b2l_mfc_room(void);
/* by the decoder, when the device is first opened and after every b2l_mfc_stop(); NULL: a step failed and was said */
const struct b2l_mfc_block *b2l_mfc_start(void);
/* round 171: the block without power, whether it was ever started or not; nobody has it. False: it keeps it until the next boot. */
bool b2l_mfc_stop(void);
/* the same for whoever looks now and then (B2LBattery.cpp): 1 it has no power, 0 somebody has it or had it at the last look, -1 never */
int b2l_mfc_rest(void);
int b2l_mfc_rest_would(void);                   /* only asks: 1 nobody has it, 0 somebody, -1 never */
/* the block's clocks asked for (a client has the device) or left to its own gating as the boot chain had them */
void b2l_mfc_clocks(bool on);
/* the lines of [memory, memory + bytes) written to RAM and dropped from every cache */
void b2l_mfc_out(const void *memory, uint32_t bytes);
/* wired memory (b2l_mfc_memory's or a frame's `memory`) at a frame's place for the block; 0, or what is wrong. The block is idle. */
int b2l_mfc_give(uint32_t region, void *descriptor, uint32_t bytes);
void b2l_mfc_take(uint32_t region, uint32_t bytes);
/* round 151: the encoder's places (B2L_MFC_ENC_*), and a page after a frame that is only read; the same rules */
int b2l_mfc_place(uint32_t place, uint32_t at, void *descriptor, uint32_t bytes);
void b2l_mfc_unplace(uint32_t place, uint32_t at, uint32_t bytes);
bool b2l_mfc_tail(uint32_t region, uint32_t bytes, bool there);
/* a fault of the SysMMUs, said; true when there was one */
bool b2l_mfc_faults(const char *when);
/* nothing the block asks for reaches memory from here on */
void b2l_mfc_shut(void);

/*
 * round 177: the block's clock (mfc/b2l_mfc_rate.h says how much for what). Each of its users says what it needs, 0 when it is done,
 * and the most of them is asked for; under the block's lock, between two of its commands.
 */
#define B2L_MFC_WORKERS         3u      /* the decoder's session, and the encoder's two */
void b2l_mfc_wants(uint32_t who, uint32_t khz);
void b2l_mfc_worked(void);              /* a picture is about to be worked on */
void b2l_mfc_paused(void);              /* looked at now and then: two seconds without one, and the clock is the least */
bool b2l_mfc_heavy(void);               /* B2LMali.cpp: a film of the large kind is being decoded just now */

/* ---- b2l_mfc_dec.c, for the encoder (b2l_mfc_enc.c): one block, one lock, one count of who uses it ---- */

struct mfc_io;
void b2l_mfc_lock(void);
void b2l_mfc_unlock(void);
/* all of these under the lock */
int b2l_mfc_enter(void);                /* one more user: 0, the block runs and its H.264 is right; or ENXIO */
void b2l_mfc_leave(void);
bool b2l_mfc_is_dead(void);
void b2l_mfc_dead(const char *when);
const struct mfc_io *b2l_mfc_io(void);
int b2l_mfc_region_give(void *descriptor, uint32_t bytes);
void b2l_mfc_region_take(uint32_t region, uint32_t bytes);
#define B2L_MFC_HEVC10          2u      /* a codec for the next two: HEVC of ten bits (MFC_SELFTEST_HEVC10) */
uint32_t b2l_mfc_rows(uint32_t codec);  /* the decoder's rows are a multiple of this */
int b2l_mfc_codec_known(uint32_t codec);        /* its decoder tested, now if not before: 0 right, EBUSY and ENOMEM ask again, else wrong */

/* ---- b2l_mfc_enc.c ---- */
void b2l_mfc_encoder_init(void);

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
