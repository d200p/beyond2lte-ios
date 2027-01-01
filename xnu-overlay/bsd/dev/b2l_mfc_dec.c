// SPDX-License-Identifier: MIT-0
/*
 * S10 port, round 136: the Exynos 9820's video codec block as a decoder: /dev/hakios-mfc (mfc/hakios.mfc_dev.h), H.264
 * and HEVC decoded into a client's IOSurfaces. One client at a time: the decoder library in videocodecd
 * (userspace/mfc27). b2l_mfc.c switches the block on and starts its firmware.
 *
 * Ported from Scion's driver for the Exynos 9810 (Scion-Project/xnu, branch scion/xnu-12377 at 0c97181a,
 * bsd/dev/starlte_mfc_dec.c, MIT-0); the session, the stream reader and the self-test's streams are theirs too
 * (Scion-Project/scion-kernel at b5d1759, drivers/media/mfc, MIT-0). What differs here:
 *   - a frame may have any pages: it gets a place in the block's own addresses for as long as the block has it
 *     (mfc/b2l_sysmmu.h), and the place is empty again when it is let go;
 *   - rows are multiples of 64 bytes, as this phone's surfaces have them and its GPU reads them; the self-test says
 *     whether the firmware keeps to that, and if it does not, whether it does to 16 (then only pictures whose width is a
 *     multiple of 64 are taken);
 *   - the driver's memory is ordinary cached memory: what the block is to read is written back first;
 *   - a mark on the disk around every first touch of the hardware (mfc/b2l_mfc_mark.h);
 *   - the domain's clocks are left to their own gating while no client has the device.
 *
 * The life of the block in a boot:
 *   at boot      the device is made. The block is not touched.
 *   first open   the block is switched on, its firmware started, and the H.264 test stream (six frames, 176 x 144)
 *                decoded into frames of ordinary memory, each frame's CRC compared with what ffmpeg decodes. Wrong: the
 *                open is ENXIO for the rest of the boot, and video stays in software.
 *   first HEVC   the same with the HEVC stream, before the first HEVC session. Wrong: HEVC stays in software.
 * A stream the reader does not take gets a verdict and stays in iOS's software decoder. A block that answers what the
 * protocol does not have, or nothing, is stopped and not used again this boot; the frames it had are kept for good.
 *
 * Round 151: the block encodes too (b2l_mfc_enc.c). Its sessions and this one's are the firmware's own instances, side by
 * side; one lock lets one command at a time to the block, and its clocks run while either has a client.
 *
 * Round 177: films of 4K, and HEVC of ten bits a sample (Main 10: HDR10, HLG, Dolby Vision's own first layer), whose frames are
 * 'x420' surfaces. Ten bits have a self-test of their own before their first session (mfc/b2l_mfc_hevc10_test.h); wrong: they stay
 * in software, and the rest is not touched. A frame of more than 16 MB takes two of the block's places. The 128 MB a session's frames
 * could take until now kept nothing from being used: iOS's own decoder in software makes as many frames of the same size. The
 * block's clock follows the film (mfc/b2l_mfc_rate.h).
 *
 * b2l_mfc: 0 no device; 1 both codecs; 2 H.264 only. b2l_mfc_10bit=0: ten bits stay in software. b2l_mfc_4k=0: 128 MB of frames,
 * as before, which leaves 4K in software. b2l_mfc_recent=N: at most N (6 to 20) of the frames just shown are kept for a player.
 * Log lines start with "B2L MFC:".
 */
#if defined(ARM64_BOARD_CONFIG_B2L)
#include <kern/clock.h>
#include <kern/kalloc.h>
#include <kern/locks.h>
#include <libkern/crc.h>
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <mach/vm_param.h>
#include <miscfs/devfs/devfs.h>
#include <pexpert/pexpert.h>
#include <sys/conf.h>
#include <sys/errno.h>
#include <sys/fcntl.h>
#include <sys/kauth.h>
#include <sys/mount.h>
#include <sys/param.h>
#include <sys/proc.h>
#include <sys/systm.h>
#include <sys/uio.h>
#include <sys/vnode.h>
#include <sys/vnode_if.h>
#include <arm64/b2l_diag.h>
#include "mfc/b2l_mfc.h"
#include "mfc/b2l_mfc_rate.h"
#include "mfc/b2l_mfc_mark.h"
#include "mfc/b2l_sysmmu.h"
#include "mfc/hakios.mfc_stream.h"
#include "mfc/hakios.mfc_session.h"
#include "mfc/hakios.mfc_dev.h"
#include "mfc/hakios.mfc_selftest.h"

extern void delay(int usec);
extern void IOSleep(unsigned milliseconds);
extern void b2l_sha256(const void *, size_t, uint8_t[32]);

#define say(...)                b2l_diag_record("B2L MFC: " __VA_ARGS__)

#define RISC_ON                 0x0000u
#define RISC2HOST_INT           0x003Cu
#define SCRATCH_ALLOWED         (4u << 20)      /* for the firmware's scratch, before it has said its size */
#define HEADER_MAX              4096u           /* parameter sets: a few dozen bytes; a client's larger than this is refused */
#define FORMAT_420V             0x34323076u     /* '420v': 8-bit 4:2:0, two planes, video range */
#define FORMAT_420F             0x34323066u     /* '420f': the same, full range */
#define FORMAT_X420             0x78343230u     /* 'x420': 10-bit 4:2:0, two planes, two bytes a sample, video range */
#define FORMAT_XF20             0x78663230u     /* 'xf20': the same, full range */
#define FRAMES_RAM_4K           (448ull << 20)  /* a session's frames and the client's: ten bits of 3840 x 2160, 15 or 16 of 25 MB */
#define FRAMES_RAM_SMALL        (256ull << 20)  /* on a phone of 6 GB or less: 4K of eight bits fits */
#define PLACES_FOR_FRAMES       (B2L_MFC_REGIONS - 4u)  /* the encoder's two pictures have theirs beside them */
#define SESSIONS_SAID           40u             /* a boot's first sessions are said one by one; a picture is a session too */

static LCK_GRP_DECLARE(mfc_grp, "b2l_mfc");
static LCK_MTX_DECLARE(mfc_lock, &mfc_grp);     /* everything below, and every register of the block once it is started */
static struct b2l_mfc_block B;
static struct mfc_session S;
enum { BLOCK_OFF, BLOCK_FIRMWARE, BLOCK_READY, BLOCK_FAILED };
static int block_state;                         /* only forwards; FAILED: for good */
enum { CODEC_UNTESTED, CODEC_RIGHT, CODEC_WRONG };
static int codec_state[MFC_SELFTESTS];          /* by MFC_STREAM_H264, MFC_STREAM_HEVC, and MFC_SELFTEST_HEVC10 */
static uint32_t codec_rows[MFC_SELFTESTS];      /* the row lengths each was found right with: multiples of this */
static bool dead;                               /* the block is not understood: left alone until the next boot */
static bool opened;                             /* the device has its one client */
static bool hevc_off;                           /* b2l_mfc=2 */
static struct mfc_limits most = { .frames_ram = MFC_FRAMES_RAM_MAX, .places = PLACES_FOR_FRAMES, .place_bytes = B2L_MFC_FRAME_BYTES };
static uint32_t recent_most = MFC_CLIENT_RECENT_MOST;
/* the open session: what its clock is chosen by, and what its pictures cost */
static struct b2l_mfc_load load;
static uint32_t load_pictures;
static uint64_t load_bytes, load_ticks, block_ticks;
static uint8_t kernel_digest[32];

struct held {
	struct b2l_mfc_frame frame;
	uint32_t region;
};
static struct held slot_frame[MFC_SESSION_MAX_DPB];
static uint32_t slot_has;                       /* slots whose slot_frame is held */
static uint64_t regions;                        /* bit i: that place in the block's addresses is a frame's */
static uint32_t elsewhere, sessions_said, frames_total;
static uint32_t users;                          /* clients that have the block: the decoder's one and the encoder's */
/* round 171: the block has no power and its firmware is gone; how often it was found with nobody; it does not go off; it came back once */
static bool offered, asleep, stays, woken;
static uint32_t alone;

/* ---- the mark on the disk ---- */

static int
mark_write(char state)
{
	const vfs_context_t ctx = vfs_context_kernel();
	char text[B2L_MFC_MARK_BYTES];
	vnode_t vp = NULLVP;
	int resid = 0, e = vnode_open(B2L_MFC_MARK_PATH, FREAD | FWRITE | O_CREAT, 0644, VNODE_LOOKUP_NOFOLLOW, &vp, ctx), c;

	if (e != 0) {
		return e;
	}
	b2l_mfc_mark_make(text, state, kernel_digest);
	e = vnode_isreg(vp) ? vn_rdwr(UIO_WRITE, vp, text, (int)sizeof(text), 0, UIO_SYSSPACE, IO_SYNC, vfs_context_ucred(ctx), &resid,
	    vfs_context_proc(ctx)) : EINVAL;
	if (e == 0) {
		/* on the disk itself, the file's name too: what it says is for a kernel that comes after a panic */
		e = resid != 0 ? EIO : VNOP_IOCTL(vp, F_FULLFSYNC, NULL, 0, ctx);
	}
	c = vnode_close(vp, FREAD | FWRITE, ctx);
	return e != 0 ? e : c;
}

static bool
mark_stops(void)
{
	const vfs_context_t ctx = vfs_context_kernel();
	char text[B2L_MFC_MARK_BYTES];
	vnode_t vp = NULLVP;
	int resid = 0;
	bool stops = false;

	if (vnode_open(B2L_MFC_MARK_PATH, FREAD, 0, VNODE_LOOKUP_NOFOLLOW, &vp, ctx) != 0) {
		return false;
	}
	if (vnode_isreg(vp) && vn_rdwr(UIO_READ, vp, text, (int)sizeof(text), 0, UIO_SYSSPACE, 0, vfs_context_ucred(ctx), &resid,
	    vfs_context_proc(ctx)) == 0 && resid == 0) {
		stops = b2l_mfc_mark_stops(text, sizeof(text), kernel_digest);
	}
	(void)vnode_close(vp, FREAD, ctx);
	return stops;
}

/* ---- what the session reaches the block through ---- */

static uint32_t
io_rd(void *ctx __unused, uint32_t reg)
{
	return *(volatile uint32_t *)((uintptr_t)B.regs + reg);
}

static void
io_wr(void *ctx __unused, uint32_t reg, uint32_t value)
{
	__builtin_arm_dsb(15);
	*(volatile uint32_t *)((uintptr_t)B.regs + reg) = value;
	__builtin_arm_dsb(15);
}

/* `patient`: a picture, which takes milliseconds: the thread sleeps rather than spins */
static uint32_t
io_answer(void *ctx __unused, uint32_t ms, bool patient, uint32_t *error)
{
	uint64_t end;

	clock_interval_to_deadline(ms, NSEC_PER_MSEC, &end);
	for (uint32_t i = 0;; i++) {
		if (io_rd(NULL, RISC2HOST_INT) != 0) {
			const uint32_t answer = io_rd(NULL, MFC_R_RISC2HOST_CMD) & 0x1FFFF;

			*error = io_rd(NULL, MFC_R_ERROR_CODE);
			io_wr(NULL, MFC_R_RISC2HOST_CMD, 0);
			io_wr(NULL, RISC2HOST_INT, 0);
			return answer;
		}
		if (mach_absolute_time() > end) {
			break;
		}
		if (i < (patient ? 2u : 100u)) {
			delay(200);
		} else {
			IOSleep(1);
		}
	}
	*error = io_rd(NULL, MFC_R_ERROR_CODE);
	return 0;
}

static bool
in_window(uint64_t at, uint64_t bytes)
{
	return at >= B.window_at && at <= (uint64_t)B.window_at + B.window_bytes && bytes <= (uint64_t)B.window_at + B.window_bytes - at;
}

static void
io_clear(void *ctx __unused, uint32_t at, uint32_t bytes)
{
	if (in_window(at, bytes)) {
		bzero(B.window + (at - B.window_at), bytes);
		b2l_mfc_out(B.window + (at - B.window_at), bytes);
	}
}

static void
io_say(void *ctx __unused, const char *text)
{
	say("%s\n", text);
}

static const struct mfc_io io = { .ctx = NULL, .rd = io_rd, .wr = io_wr, .answer = io_answer, .clear = io_clear, .say = io_say };

/* the block answered what the protocol does not have, or nothing: its processor stopped, its way to memory shut */
static void
block_dead(const char *when)
{
	if (!dead) {
		dead = true;
		(void)b2l_mfc_faults(when);
		say("%s: THE BLOCK IS NOT UNDERSTOOD (state %d, error %#x): it is stopped, video stays in software until the next boot\n", when,
		    (int)S.state, io_rd(NULL, MFC_R_ERROR_CODE));
		io_wr(NULL, RISC_ON, 0);
		b2l_mfc_shut();
	}
}

/* the session's stream buffer: `bytes` are in it; zeros after them for the firmware's reads ahead, and all of it to memory */
static uint8_t *
stream_at(void)
{
	return B.window + (S.cpb_at - B.window_at);
}

static void
stream_end(uint32_t bytes)
{
	bzero(stream_at() + bytes, MFC_STREAM_PAD);
	b2l_mfc_out(stream_at(), bytes + MFC_STREAM_PAD);
}

/* ---- the block's places for frames ---- */

/* the places a frame of `bytes` takes, from the first of them on */
static uint64_t
region_bits(uint32_t first, uint32_t bytes)
{
	return ((1ull << ((bytes + B2L_MFC_FRAME_BYTES - 1) / B2L_MFC_FRAME_BYTES)) - 1) << first;
}

/* the frame at a free place (two side by side for one of more than 16 MB), or -1. The block is idle: every caller is between two of its commands. */
static int
region_give(void *descriptor, uint32_t bytes)
{
	const uint32_t takes = (bytes + B2L_MFC_FRAME_BYTES - 1) / B2L_MFC_FRAME_BYTES;

	for (uint32_t i = 0; takes != 0 && i + takes <= B2L_MFC_REGIONS; i++) {
		if (!(regions & region_bits(i, bytes))) {
			if (b2l_mfc_give(i, descriptor, bytes) != 0) {
				return -1;
			}
			regions |= region_bits(i, bytes);
			return (int)i;
		}
	}
	return -1;
}

static void
region_take(uint32_t region, uint32_t bytes)
{
	b2l_mfc_take(region, bytes);
	regions &= ~region_bits(region, bytes);
}

/* ---- the self-test (the streams, their units and CRCs: hakios.mfc_selftest.h; tags 100 to 105) ---- */

#define TEST_FRAMES     (MFC_SESSION_MAX_DPB + 2)

struct test_frame {
	void *descriptor;
	uint8_t *memory;                /* plane 0, then plane 1 at `second` */
	uint32_t second, bytes;
	int region, slot;
};

/* CRC-32 over the shown luma rows, then the shown chroma rows; samples of ten bits have two bytes */
static uint32_t
frame_crc(const struct test_frame *f)
{
	const uint32_t two = S.wide ? 1 : 0;
	uint32_t crc = 0;

	for (uint32_t i = 0; i < S.crop_h; i++) {
		crc = crc32(crc, f->memory + (uint64_t)(i + S.crop_y) * S.stride + (S.crop_x << two), S.crop_w << two);
	}
	for (uint32_t i = 0; i < S.crop_h / 2; i++) {
		crc = crc32(crc, f->memory + f->second + (uint64_t)(i + S.crop_y / 2) * S.stride + ((S.crop_x & ~1u) << two), S.crop_w << two);
	}
	return crc;
}

/*
 * One codec's test stream decoded once, with rows of a multiple of `rows` bytes. 0: every frame right; ENOMEM: no memory
 * for the frames (nothing is known of the block: to be tried again); anything else: wrong. `test`: mfc_selftest_of()'s.
 */
static int
self_test(uint32_t test, uint32_t rows)
{
	const struct mfc_selftest t = mfc_selftest_of(test);
	const uint32_t header = mfc_selftest_header_bytes(test), codec = test == MFC_STREAM_H264 ? MFC_STREAM_H264 : MFC_STREAM_HEVC;
	const struct mfc_limits any = { .frames_ram = MFC_FRAMES_RAM_MAX, .wide = true };
	struct test_frame *frames;
	struct mfc_stream_info probe = { 0 };
	struct mfc_frame_result r;
	uint32_t nframes = 0, shown = 0, right = 0, each, wrong_crc = 0;
	uint64_t begun, ns;
	bool no_memory = false;
	int e;

	if (header == 0 || mfc_stream_probe(codec, t.stream, header, &probe) != 0 ||
	    mfc_stream_verdict_with(&probe, B.sessions_bytes, SCRATCH_ALLOWED, &any) != MFC_TAKE) {
		say("self-test (%s): the test stream's own header is not taken (%u bytes): a build error\n", t.name, header);
		return EINVAL;
	}
	frames = kalloc_data(TEST_FRAMES * sizeof(*frames), Z_WAITOK | Z_ZERO);
	if (frames == NULL) {
		return ENOMEM;
	}
	e = mfc_session_open(&S, &io, codec, B.sessions, B.sessions_bytes, mfc_stream_buffer_bytes(&probe));
	if (e == 0) {
		e = mfc_session_rows_of(&S, rows);
	}
	if (e == 0) {
		memcpy(stream_at(), t.stream, header);
		stream_end(header);
		e = mfc_session_header(&S, &io, header, &probe);
	}
	if (e == 0) {
		e = mfc_session_buffers(&S, &io);
	}
	if (e != 0) {
		say("self-test (%s, rows of %u): the instance, the header and the buffers: errno %d, error %#x\n", t.name, rows, e,
		    io_rd(NULL, MFC_R_ERROR_CODE));
		goto out;
	}
	/* the frames: two more than the block may hold */
	each = (uint32_t)(round_page(S.plane0) + round_page(S.plane1));
	for (nframes = 0; nframes < S.slots + 2 && nframes < TEST_FRAMES; nframes++) {
		struct test_frame *f = &frames[nframes];

		f->slot = f->region = -1;
		f->bytes = each;
		f->second = (uint32_t)round_page(S.plane0);
		f->descriptor = b2l_mfc_memory(each, &f->memory);
		f->region = f->descriptor == NULL ? -1 : region_give(f->descriptor, each);
		if (f->region < 0) {
			nframes += f->descriptor != NULL;
			e = ENOMEM;
			no_memory = true;
			goto out;
		}
	}
	begun = mach_absolute_time();
	for (uint32_t unit = 0; unit < MFC_SELFTEST_FRAMES + 8 && e == 0; unit++) {
		const bool drain = unit >= MFC_SELFTEST_FRAMES;
		const uint32_t offset = drain ? 0 : unit == 0 ? header : t.units[unit], bytes = drain ? 0 : t.units[unit + 1] - offset;
		struct test_frame *f = NULL;

		for (uint32_t i = 0; i < nframes && f == NULL; i++) {
			if (frames[i].slot < 0 || !((S.used | S.pending) & (1u << frames[i].slot))) {
				f = &frames[i];
			}
		}
		if (f == NULL) {
			e = ENOSPC;
			break;
		}
		f->slot = -1;
		if (!drain) {
			memcpy(stream_at(), t.stream + offset, bytes);
			stream_end(bytes);
		}
		b2l_mfc_out(f->memory, f->bytes);
		e = mfc_session_frame(&S, &io, bytes, 100 + unit, drain ? MFC_FRAME_LAST : unit == 0 ? MFC_FRAME_SYNC : 0,
		    b2l_mfc_region_at((uint32_t)f->region), b2l_mfc_region_at((uint32_t)f->region) + f->second, &r);
		if (e != 0) {
			say("self-test (%s, rows of %u): unit %u: errno %d, error %#x\n", t.name, rows, unit, e, r.error_code);
			break;
		}
		for (uint32_t i = 0; i < nframes; i++) {
			if (frames[i].slot == r.slot) {
				frames[i].slot = -1;    /* a frame that had this slot before: the block let go of it */
			}
		}
		f->slot = r.slot;
		b2l_mfc_out(f->memory, f->bytes);
		if (r.shown) {
			const uint32_t expected = r.shown_tag >= 100 && r.shown_tag < 100 + MFC_SELFTEST_FRAMES ? t.crc[r.shown_tag - 100] : 0;
			uint32_t crc = 0;

			for (uint32_t i = 0; i < nframes; i++) {
				if (r.shown_slot >= 0 && frames[i].slot == r.shown_slot && !r.shown_damaged) {
					crc = frame_crc(&frames[i]);
				}
			}
			shown++;
			if (crc == expected && crc != 0) {
				right++;
			} else if (wrong_crc++ == 0) {
				say("self-test (%s, rows of %u): frame %u: CRC %#x where %#x was due%s\n", t.name, rows, r.shown_tag, crc, expected,
				    r.shown_damaged ? " (marked damaged)" : "");
			}
		}
		if (r.finished) {
			break;
		}
	}
	absolutetime_to_nanoseconds(mach_absolute_time() - begun, &ns);
	say("self-test (%s, rows of %u): %ux%u in rows of %u bytes: %u frames shown, %u right, of %u, in %llu us (errno %d; %u errors, %u odd "
	    "answers)\n", t.name, rows, S.crop_w, S.crop_h, S.stride, shown, right, MFC_SELFTEST_FRAMES, ns / 1000, e, S.n_errors, S.n_odd);
out:
	if (mfc_session_close(&S, &io) != 0 || mfc_session_dead(&S)) {
		block_dead("self-test");
	} else {
		(void)b2l_mfc_faults("self-test");     /* said; the frames' CRCs are what decides */
	}
	/* the frames' memory goes back only when the block has let go of it for certain */
	for (uint32_t i = 0; i < nframes && !dead; i++) {
		if (frames[i].region >= 0) {
			region_take((uint32_t)frames[i].region, frames[i].bytes);
		}
		b2l_mfc_memory_free(frames[i].descriptor);
	}
	kfree_data(frames, TEST_FRAMES * sizeof(*frames));
	bzero(&S, sizeof(S));
	if (dead) {
		return EIO;
	}
	if (no_memory) {
		return ENOMEM;
	}
	return e != 0 ? e : right == MFC_SELFTEST_FRAMES && shown == MFC_SELFTEST_FRAMES ? 0 : EBADMSG;
}

/*
 * A codec's self-test when it has not been run: 0 the codec is right (now or before); ENOMEM not known, ask again;
 * anything else: wrong, for the rest of the boot. No session may be open. Under the lock.
 */
static int
codec_test(uint32_t codec)
{
	static const uint32_t row_lengths[] = { 64, 16 };
	const char *name = mfc_selftest_of(codec).name;
	int e = EBADMSG;

	if (codec_state[codec] != CODEC_UNTESTED) {
		return codec_state[codec] == CODEC_RIGHT ? 0 : EBADMSG;
	}
	for (uint32_t i = 0; i < 2 && e != 0 && !dead; i++) {
		e = self_test(codec, row_lengths[i]);
		if (e == ENOMEM) {
			say("self-test: %s: no memory for the test's frames: tried again at the next open\n", name);
			return ENOMEM;
		}
		codec_rows[codec] = row_lengths[i];
	}
	codec_state[codec] = e == 0 ? CODEC_RIGHT : CODEC_WRONG;
	if (e == 0) {
		say("self-test: %s is right, in rows of multiples of %u bytes%s\n", name, codec_rows[codec],
		    codec_rows[codec] == 64 ? "" : ": only pictures whose width is a multiple of 64 go to the block");
	} else {
		say("self-test: %s is NOT what ffmpeg decodes (errno %d): it is not offered to iOS\n", name, e);
	}
	return e;
}

/* 0: ready. ENXIO: not, and why was said. Under the lock; about a second the first time, nothing after. */
static int
block_ready(void)
{
	/* a moment without memory is no fault of the block's: this client is decoded in software, the next one asks again */
	if (block_state != BLOCK_FAILED && (asleep || block_state == BLOCK_OFF) && !b2l_mfc_room()) {
		return ENXIO;
	}
	if (asleep && (block_state == BLOCK_FIRMWARE || block_state == BLOCK_READY)) {  /* what the tests said stays true */
		const bool first = !woken;
		uint64_t from = mach_absolute_time(), ns;

		if (first && mark_write(B2L_MFC_MARK_TRYING) != 0) {
			say("the mark %s cannot be kept: the block is not touched\n", B2L_MFC_MARK_PATH);
			block_state = BLOCK_FAILED;
			return ENXIO;
		}
		const struct b2l_mfc_block *block = b2l_mfc_start();

		if (block != NULL) {
			B = *block;
		} else {
			block_state = BLOCK_FAILED;
		}
		if (first) {
			(void)mark_write(B2L_MFC_MARK_DONE);
			woken = true;
			absolutetime_to_nanoseconds(mach_absolute_time() - from, &ns);
			say("power: %s after a rest without power, in %llu us\n", block != NULL ? "it runs again" : "IT DOES NOT COME BACK",
			    (unsigned long long)(ns / 1000));
		}
	}
	asleep = false;
	if (block_state == BLOCK_OFF || block_state == BLOCK_FIRMWARE) {
		int e = mark_write(B2L_MFC_MARK_TRYING);

		if (e != 0) {
			say("the mark %s cannot be kept (errno %d): the block is not touched\n", B2L_MFC_MARK_PATH, e);
			block_state = BLOCK_FAILED;
			return ENXIO;
		}
		if (block_state == BLOCK_OFF) {
			const struct b2l_mfc_block *block = b2l_mfc_start();

			if (block != NULL) {
				B = *block;
			}
			block_state = block != NULL ? BLOCK_FIRMWARE : BLOCK_FAILED;
		}
		if (block_state == BLOCK_FIRMWARE) {
			e = codec_test(MFC_STREAM_H264);
			if (e != ENOMEM) {      /* no memory just now: the next open tries the test again */
				block_state = e == 0 && !dead ? BLOCK_READY : BLOCK_FAILED;
			}
		}
		(void)mark_write(B2L_MFC_MARK_DONE);
		say("%s\n", block_state == BLOCK_READY ? "ready: 8-bit 4:2:0 H.264, and HEVC once its own test has passed; the rest is left to software" :
		    "NOT ready: video stays in software");
	}
	return block_state == BLOCK_READY && !dead ? 0 : ENXIO;
}

/* ---- who uses the block, and what the encoder (b2l_mfc_enc.c) is given of it ---- */

void b2l_mfc_lock(void) { lck_mtx_lock(&mfc_lock); }
void b2l_mfc_unlock(void) { lck_mtx_unlock(&mfc_lock); }
bool b2l_mfc_is_dead(void) { return dead; }
void b2l_mfc_dead(const char *when) { block_dead(when); }
const struct mfc_io *b2l_mfc_io(void) { return &io; }
int b2l_mfc_region_give(void *descriptor, uint32_t bytes) { return region_give(descriptor, bytes); }
void b2l_mfc_region_take(uint32_t region, uint32_t bytes) { region_take(region, bytes); }
_Static_assert(B2L_MFC_HEVC10 == MFC_SELFTEST_HEVC10, "one number for HEVC of ten bits");
uint32_t b2l_mfc_rows(uint32_t codec) { return codec_rows[codec]; }

int
b2l_mfc_enter(void)
{
	int e;

	if (dead) {
		return ENXIO;
	}
	alone = 0;
	if (users == 0) {
		b2l_mfc_clocks(true);           /* nothing before the block was ever on, and nothing while it has no power */
	}
	if ((e = block_ready()) == 0) {         /* the first user switches the block on, starts its firmware and tests it */
		users++;
	} else if (!dead && users == 0) {
		b2l_mfc_clocks(false);
	}
	return e;
}

void
b2l_mfc_leave(void)
{
	if (--users == 0 && !dead) {
		b2l_mfc_clocks(false);
	}
}

int
b2l_mfc_rest_would(void)
{
	return !offered || dead || stays || block_state == BLOCK_FAILED ? -1 : users == 0;
}

int
b2l_mfc_rest(void)
{
	int result = 0;

	if (!offered) {
		return -1;
	}
	if (!lck_mtx_try_lock(&mfc_lock)) {
		return 0;
	}
	if (dead || stays || block_state == BLOCK_FAILED) {
		result = -1;
	} else if (asleep) {
		result = 1;
	} else if (users != 0) {
		alone = 0;
		b2l_mfc_paused();
	} else if (++alone >= 2) {
		alone = 0;
		asleep = b2l_mfc_stop();
		stays = !asleep;
		result = asleep ? 1 : -1;
		if (stays && block_state != BLOCK_OFF) {
			asleep = true;          /* its firmware is stopped all the same: the next client starts it */
		}
	}
	lck_mtx_unlock(&mfc_lock);
	return result;
}

int
b2l_mfc_codec_known(uint32_t codec)
{
	int e;

	if (codec_state[codec] != CODEC_UNTESTED) {
		return codec_state[codec] == CODEC_RIGHT ? 0 : EBADMSG;
	}
	if (S.state != MFC_S_CLOSED) {
		return EBUSY;                   /* the test takes the client's session */
	}
	if ((codec != MFC_STREAM_H264 && hevc_off) || (codec == MFC_SELFTEST_HEVC10 && !most.wide)) {
		return EBADMSG;
	}
	if (mark_write(B2L_MFC_MARK_TRYING) != 0) {
		return EIO;
	}
	e = codec_test(codec);
	(void)mark_write(B2L_MFC_MARK_DONE);
	return e;
}

/* ---- the device ---- */

static void
held_done(struct held *h)
{
	region_take(h->region, h->frame.bytes);
	b2l_mfc_frame_done(h->frame.hold);
}

/* the session over: closed, and every frame let go; or, when the block will not close it, the frames kept for good */
static void
session_end(const char *when)
{
	if (S.state != MFC_S_CLOSED && (mfc_session_close(&S, &io) != 0 || mfc_session_dead(&S))) {
		block_dead(when);
	}
	for (uint32_t i = 0; i < MFC_SESSION_MAX_DPB; i++) {
		if ((slot_has & (1u << i)) && !dead) {
			held_done(&slot_frame[i]);
		}
	}
	slot_has = 0;
	elsewhere = 0;
	bzero(&S, sizeof(S));
	b2l_mfc_wants(0, 0);
}

/*
 * The clock the film needs: at its start by its size, then by its pictures a second (the client knows them) and by the most bits a
 * second that any 32 of its pictures had, which only grow, so that the clock does not go up and down with every scene.
 */
static void
load_follow(uint32_t fps, uint32_t bytes)
{
	bool changed = fps != 0 && fps != load.fps;

	load.fps = fps != 0 ? fps : load.fps;
	load_bytes += bytes;
	if (++load_pictures % 32 == 0) {
		const uint64_t bits = load_bytes / 32 * 8 * load.fps;

		changed = changed || bits > load.bits;
		load.bits = bits > load.bits ? bits : load.bits;
		load_bytes = 0;
	}
	if (changed) {
		b2l_mfc_wants(0, b2l_mfc_khz_for(&load));
	}
}

/* would the surface do as a frame of the open session? HAKIOS_MFC_WHY_*; held in *f when it would */
static uint32_t
frame_for_session(uint32_t surface, struct b2l_mfc_frame *f)
{
	const int e = b2l_mfc_frame(surface, f);

	if (e != 0) {
		return e == ENOENT ? HAKIOS_MFC_WHY_ABSENT : e == ENOMEM ? HAKIOS_MFC_WHY_MEMORY : HAKIOS_MFC_WHY_KIND;
	}
	if (S.wide ? f->format != FORMAT_X420 && f->format != FORMAT_XF20 : f->format != FORMAT_420V && f->format != FORMAT_420F) {
		b2l_mfc_frame_done(f->hold);
		return HAKIOS_MFC_WHY_KIND;
	}
	if (f->bytes > 2 * B2L_MFC_FRAME_BYTES || f->y_stride != S.stride || f->uv_stride != S.stride || f->y_room < S.plane0 ||
	    f->uv_room < S.plane1 || (f->y_offset & 0xff) != 0 || (f->uv_offset & 0xff) != 0 || f->width < S.crop_w || f->height < S.crop_h) {
		static uint32_t said;

		if (said++ < 8) {
			say("device: a surface of %ux%u, rows of %u and %u, planes at %u and %u with room for %u and %u, does not hold a frame in "
			    "rows of %u with planes of %u and %u\n", f->width, f->height, f->y_stride, f->uv_stride, f->y_offset, f->uv_offset,
			    f->y_room, f->uv_room, S.stride, S.plane0, S.plane1);
		}
		b2l_mfc_frame_done(f->hold);
		return HAKIOS_MFC_WHY_SHAPE;
	}
	return HAKIOS_MFC_WHY_OK;
}

static int
dev_session_open(struct hakios_mfc27_open *o)
{
	struct mfc_stream_info probe = { 0 };
	uint8_t *header;
	int e;

	if (o->abi != HAKIOS_MFC_ABI || (o->codec != MFC_STREAM_H264 && o->codec != MFC_STREAM_HEVC) || o->header_bytes == 0 ||
	    o->header_bytes > HEADER_MAX || (o->codec == MFC_STREAM_HEVC && hevc_off)) {
		return EINVAL;
	}
	if (S.state != MFC_S_CLOSED) {
		return EBUSY;
	}
	/* HEVC's own self-test, before its first session (H.264's ran when the device was opened) */
	if (codec_state[o->codec] == CODEC_UNTESTED) {
		if (mark_write(B2L_MFC_MARK_TRYING) != 0) {
			return EINVAL;
		}
		e = codec_test(o->codec);
		(void)mark_write(B2L_MFC_MARK_DONE);
	} else {
		e = codec_test(o->codec);
	}
	if (e != 0) {
		return dead ? EIO : e == ENOMEM ? ENOMEM : EINVAL;
	}
	header = kalloc_data(HEADER_MAX, Z_WAITOK);
	if (header == NULL) {
		return ENOMEM;
	}
	e = copyin((user_addr_t)o->header, header, o->header_bytes);
	if (e == 0 && mfc_stream_probe(o->codec, header, o->header_bytes, &probe) != 0) {
		e = EINVAL;
	}
	if (e != 0) {
		kfree_data(header, HEADER_MAX);
		return e;
	}
	const uint32_t test = o->codec == MFC_STREAM_HEVC && mfc_stream_wide(&probe) ? MFC_SELFTEST_HEVC10 : o->codec;
	const char *name = mfc_selftest_of(test).name;
	const bool talk = sessions_said < SESSIONS_SAID;

	o->verdict = mfc_stream_verdict_with(&probe, B.sessions_bytes, SCRATCH_ALLOWED, &most);
	/* ten bits have a test of their own, before their first session */
	if (o->verdict == MFC_TAKE && test == MFC_SELFTEST_HEVC10) {
		const bool first = codec_state[test] == CODEC_UNTESTED;

		e = first && mark_write(B2L_MFC_MARK_TRYING) != 0 ? EIO : codec_test(test);
		if (first) {
			(void)mark_write(B2L_MFC_MARK_DONE);
		}
		if (dead) {
			kfree_data(header, HEADER_MAX);
			return EIO;
		}
		if (e != 0) {
			o->verdict = MFC_LEAVE_DEPTH;
		}
	}
	if (o->verdict != MFC_TAKE) {
		if (talk) {
			sessions_said++;
			say("device: %s %ux%u, profile %u, level %u: %s\n", name, probe.shown_width, probe.shown_height, probe.profile, probe.level,
			    mfc_verdict_name((enum mfc_verdict)o->verdict));
		}
		kfree_data(header, HEADER_MAX);
		return 0;               /* no session: the verdict says why, and the client leaves the stream to software */
	}
	e = mfc_session_open(&S, &io, o->codec, B.sessions, B.sessions_bytes, mfc_stream_buffer_bytes(&probe));
	if (e == 0) {
		e = mfc_session_rows_of(&S, codec_rows[test]);
	}
	if (e == 0) {
		/* a client's session shows each picture at the call that decoded it, as a VideoToolbox decoder is to */
		e = mfc_session_decode_order(&S);
	}
	if (e == 0) {
		memcpy(stream_at(), header, o->header_bytes);
		stream_end(o->header_bytes);
		e = mfc_session_header(&S, &io, o->header_bytes, &probe);
	}
	if (e == 0) {
		e = mfc_session_buffers(&S, &io);
	}
	kfree_data(header, HEADER_MAX);
	if (e != 0) {
		say("device: %s %ux%u, profile %u, level %u: taken by the reader, but the session did not start (errno %d, error %#x)\n", name,
		    probe.shown_width, probe.shown_height, probe.profile, probe.level, e, io_rd(NULL, MFC_R_ERROR_CODE));
		session_end("device (open)");
		return dead ? EIO : e;
	}
	o->width = S.crop_w;
	o->height = S.crop_h;
	o->stride = S.stride;
	o->rows = S.rows;
	o->plane0 = S.plane0;
	o->plane1 = S.plane1;
	o->slots = S.slots;
	o->stream_room = mfc_session_stream_room(&S);
	o->depth = S.wide ? 10 : 8;
	o->recent = mfc_session_recent(&probe, most.frames_ram);
	o->recent = o->recent > recent_most ? recent_most : o->recent;
	load = (struct b2l_mfc_load){ .width = S.crop_w, .height = S.crop_h, .frame_bytes = S.plane0 + S.plane1, .wide = S.wide };
	load_pictures = 0;
	load_bytes = load_ticks = block_ticks = 0;
	b2l_mfc_wants(0, b2l_mfc_khz_for(&load));
	if (talk) {
		sessions_said++;
		say("device: a session: %s %ux%u, profile %u, level %u, %u slots, rows of %u bytes, planes of %u and %u, %u shown ones kept\n", name,
		    S.crop_w, S.crop_h, probe.profile, probe.level, S.slots, S.stride, S.plane0, S.plane1, o->recent);
	}
	return 0;
}

static int
dev_decode(struct hakios_mfc27_decode *d)
{
	const bool drain = (d->flags & HAKIOS_MFC_DRAIN) != 0;
	const uint64_t begun = mach_absolute_time();
	uint64_t given, answered;
	struct held h;
	struct mfc_frame_result r;
	uint32_t base;
	int e, region;

	d->slot = d->shown_slot = -1;
	d->shown = d->shown_tag = d->shown_damaged = d->finished = d->error_code = 0;
	d->held = S.used | S.pending;
	if (S.state != MFC_S_RUNNING) {
		return ENXIO;
	}
	if ((d->flags & ~(HAKIOS_MFC_SYNC | HAKIOS_MFC_DRAIN | HAKIOS_MFC_FPS(255))) != 0 || (drain && d->bytes != 0) || (!drain && d->bytes == 0)) {
		return EINVAL;
	}
	if (frame_for_session(d->surface, &h.frame) != HAKIOS_MFC_WHY_OK) {
		return ENXIO;
	}
	/* a surface the block has already is not given again: at another place the session would not know it for the same */
	for (uint32_t i = 0; i < MFC_SESSION_MAX_DPB; i++) {
		if ((slot_has & (1u << i)) && slot_frame[i].frame.hold == h.frame.hold) {
			b2l_mfc_frame_done(h.frame.hold);
			return EBUSY;
		}
	}
	/* an access unit too large is not copied in: the session answers EFBIG for it and marks what follows */
	if (!drain && d->bytes <= mfc_session_stream_room(&S)) {
		e = copyin((user_addr_t)d->stream, stream_at(), d->bytes);
		if (e != 0) {
			b2l_mfc_frame_done(h.frame.hold);
			return e;
		}
		stream_end(d->bytes);
	}
	region = region_give(h.frame.descriptor, h.frame.bytes);
	if (region < 0) {
		b2l_mfc_frame_done(h.frame.hold);
		return ENXIO;
	}
	h.region = (uint32_t)region;
	base = b2l_mfc_region_at(h.region);
	b2l_mfc_out(h.frame.memory, h.frame.bytes);
	if (!drain) {
		load_follow(HAKIOS_MFC_FPS_OF(d->flags), d->bytes);
	}
	b2l_mfc_worked();
	given = mach_absolute_time();
	e = mfc_session_frame(&S, &io, d->bytes, d->tag, (drain ? MFC_FRAME_LAST : 0) | ((d->flags & HAKIOS_MFC_SYNC) ? MFC_FRAME_SYNC : 0),
	    base + h.frame.y_offset, base + h.frame.uv_offset, &r);
	answered = mach_absolute_time();
	d->error_code = r.error_code;
	d->held = r.held;
	if (mfc_session_dead(&S)) {
		block_dead("device (a frame)");         /* the surface stays held, and at its place: the block may have it */
		return EIO;
	}
	if (r.slot < 0) {
		held_done(&h);                          /* not taken: the client's again */
		return e != 0 ? e : EIO;
	}
	if (!drain) {
		/* the block may have written a picture into it: nobody's cache has it, and its readers make their copies again */
		b2l_mfc_out(h.frame.memory, h.frame.bytes);
		if (e == 0) {
			b2l_mfc_frame_written(h.frame.hold);
			frames_total++;
		}
	}
	/* a picture that went into a frame given at an earlier call (not expected: only this call's is offered): the same for that one */
	if (r.decoded_slot >= 0 && r.decoded_slot != r.slot && (slot_has & (1u << r.decoded_slot))) {
		const struct b2l_mfc_frame *f = &slot_frame[r.decoded_slot].frame;

		b2l_mfc_out(f->memory, f->bytes);
		b2l_mfc_frame_written(f->hold);
		if (elsewhere++ == 0) {
			say("device: a picture (tag %u) went into the frame of slot %d, given at an earlier call, not into this call's (slot %d)\n", d->tag,
			    r.decoded_slot, r.slot);
		}
	}
	/* the block has the frame under r.slot (a slot it had let go of: what was held there is the client's again) */
	if (slot_has & (1u << r.slot)) {
		held_done(&slot_frame[r.slot]);
	}
	slot_frame[r.slot] = h;
	slot_has |= 1u << r.slot;
	/* and after a call that went well, so is what is held under every slot the block no longer has; else all is kept until the close */
	for (uint32_t i = 0; e == 0 && i < MFC_SESSION_MAX_DPB; i++) {
		if ((slot_has & (1u << i)) && !(r.held & (1u << i))) {
			held_done(&slot_frame[i]);
			slot_has &= ~(1u << i);
		}
	}
	d->slot = r.slot;
	d->finished = r.finished;
	if (r.shown) {
		d->shown = 1;
		d->shown_slot = r.shown_slot;
		d->shown_tag = r.shown_tag;
		d->shown_damaged = r.shown_damaged;
	}
	block_ticks += answered - given;
	load_ticks += mach_absolute_time() - begun;
	return e;
}

static int
dev_open(dev_t dev __unused, int flags __unused, int devtype __unused, struct proc *p __unused)
{
	char name[32] = "";
	int e = 0;

	/* the decoder library's host; not a lock on the door (a name is anyone's to take), a guard against chance */
	proc_selfname(name, sizeof(name));
	if (strncmp(name, "videocodecd", sizeof(name)) != 0) {
		return EPERM;
	}
	lck_mtx_lock(&mfc_lock);
	if (dead) {
		e = ENXIO;
	} else if (opened) {
		e = EBUSY;
	} else {
		e = b2l_mfc_enter();
		opened = e == 0;
	}
	lck_mtx_unlock(&mfc_lock);
	return e;
}

static int
dev_close(dev_t dev __unused, int flags __unused, int devtype __unused, struct proc *p __unused)
{
	lck_mtx_lock(&mfc_lock);
	if (S.state != MFC_S_CLOSED && (sessions_said < SESSIONS_SAID || S.n_errors != 0)) {
		uint64_t all, own;

		absolutetime_to_nanoseconds(load_ticks, &all);
		absolutetime_to_nanoseconds(block_ticks, &own);
		say("device: the session ends: %u access units in, %u frames out, %u of them damaged and dropped, %u errors (%u frames this boot); "
		    "%llu us a picture, %llu of them the block's, at %u a second\n", S.n_in, S.n_out, S.n_damaged, S.n_errors, frames_total,
		    (unsigned long long)(all / 1000 / (S.n_in + 1)), (unsigned long long)(own / 1000 / (S.n_in + 1)), load.fps);
	}
	session_end("device (close)");
	if (!dead) {
		(void)b2l_mfc_faults("device (close)");
	}
	b2l_mfc_leave();
	opened = false;
	lck_mtx_unlock(&mfc_lock);
	return 0;
}

static int
dev_ioctl(dev_t dev __unused, u_long cmd, caddr_t data, int flag __unused, struct proc *p __unused)
{
	int e;

	lck_mtx_lock(&mfc_lock);
	if (dead) {
		e = EIO;
	} else if (cmd == HAKIOS_MFC27_OPEN) {
		e = dev_session_open((struct hakios_mfc27_open *)(void *)data);
	} else if (cmd == HAKIOS_MFC27_CHECK) {
		struct hakios_mfc27_check *c = (struct hakios_mfc27_check *)(void *)data;
		struct b2l_mfc_frame f;

		if (S.state != MFC_S_RUNNING) {
			e = ENXIO;
		} else {
			c->why = frame_for_session(c->surface, &f);
			if (c->why == HAKIOS_MFC_WHY_OK) {
				b2l_mfc_frame_done(f.hold);
			}
			e = 0;
		}
	} else if (cmd == HAKIOS_MFC27_DECODE) {
		e = dev_decode((struct hakios_mfc27_decode *)(void *)data);
	} else if (cmd == HAKIOS_MFC27_CLOSE) {
		session_end("device (the client's close)");
		e = dead ? EIO : 0;
	} else {
		e = ENOTTY;
	}
	lck_mtx_unlock(&mfc_lock);
	return e;
}

static const struct cdevsw mfc_cdevsw = {
	.d_open = dev_open, .d_close = dev_close, .d_read = eno_rdwrt,
	.d_write = eno_rdwrt, .d_ioctl = dev_ioctl, .d_stop = eno_stop,
	.d_reset = eno_reset, .d_ttys = NULL, .d_select = eno_select,
	.d_mmap = eno_mmap, .d_strategy = eno_strat, .d_reserved_1 = eno_getc,
	.d_reserved_2 = eno_putc, .d_type = 0,
};

void
b2l_mfc_decoder_init(void)
{
	int major, setting = 1, ten = 1, large = 1;

	PE_parse_boot_argn("b2l_mfc", &setting, sizeof(setting));
	hevc_off = setting == 2;
	PE_parse_boot_argn("b2l_mfc_10bit", &ten, sizeof(ten));
	PE_parse_boot_argn("b2l_mfc_4k", &large, sizeof(large));
	PE_parse_boot_argn("b2l_mfc_recent", &recent_most, sizeof(recent_most));
	recent_most = recent_most < 6 ? 6 : recent_most;
	most.wide = ten != 0;
	most.frames_ram = large == 0 ? MFC_FRAMES_RAM_MAX : max_mem > (6ull << 30) ? FRAMES_RAM_4K : FRAMES_RAM_SMALL;
	b2l_sha256(version, strlen(version), kernel_digest);
	if (mark_stops()) {
		say("THE LAST TRY NEVER ENDED (%s): this kernel leaves the block alone, video stays in software; another build tries again\n",
		    B2L_MFC_MARK_PATH);
		return;
	}
	major = cdevsw_add(-1, &mfc_cdevsw);
	if (major < 0 || devfs_make_node(makedev(major, 0), DEVFS_CHAR, UID_ROOT, GID_WHEEL, 0666, "hakios-mfc") == NULL) {
		say("/dev/hakios-mfc could not be made: video stays in software\n");
		return;
	}
	offered = true;
	say("/dev/hakios-mfc is there%s; the block is switched on, started and tested when it is first opened\n", hevc_off ? " (H.264 only)" : "");
	b2l_mfc_encoder_init();
}
#endif /* ARM64_BOARD_CONFIG_B2L */
