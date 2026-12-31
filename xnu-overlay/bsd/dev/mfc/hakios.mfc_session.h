// SPDX-License-Identifier: MIT-0
/*
 * drivers/media/mfc/hakios.mfc_session.h: one decode session with the Exynos video codec block's firmware, as plain C
 * that touches the block only through four callbacks (read a register, write one, wait for the firmware's answer,
 * clear memory). The iOS 27 fork's bsd/dev/starlte_mfc.c gives it the real block (profiles/ios-27.copy);
 * tools/mfc-session-test.sh gives it a model of the firmware and runs every path on a computer, with each rule broken
 * on purpose to see the test fail.
 *
 * The command sequence, the register values and the buffer sizes are hakios.exynos_mfc.c's (the 16.5 line's driver,
 * whose frames matched a software decoder's on its phone runs); the register names and numbers are those of Samsung's
 * public s5p_mfc_regs_v10.h, read as documentation. What is new here is for frames that live in the client's surfaces:
 *
 *   - The session's part of the block's memory holds only what the firmware keeps for itself: the instance context, the
 *     stream buffer, the scratch and the motion-vector buffers. mfc_session_open and mfc_session_header lay them out and
 *     refuse (ENOMEM) what does not fit; nothing is ever placed outside [base, base + bytes).
 *   - A frame the block still holds (a reference, or decoded and not yet shown) is never given to it again, under
 *     another slot or the same one (EBUSY). Otherwise the block would decode a new picture over one it is yet to show.
 *   - What the block shows must be a frame this session gave it, both planes (else the block is not understood: EIO,
 *     and only a close is left of the session).
 *   - Never a broken picture. A shown frame is marked damaged, for the client to drop, when the firmware flags its
 *     display, when its decode was flagged, when it was decoded after an error and before the next sync frame (its
 *     references may be damaged), or when the tag that comes back is not the tag of the access unit decoded into that
 *     slot (a frame from before an error that the firmware shows late, after its slot was given up).
 *   - No answer in time, or an answer that is not one of the protocol's: the session is dead and says so
 *     (mfc_session_dead); the driver then leaves the block alone until the next boot, and keeps the frames it holds.
 *
 * A session is one client's and single-threaded: the driver holds its lock around every call.
 *
 * S10 port, round 136 (Scion-Project/scion-kernel at b5d1759, MIT-0): the length of a row may be a multiple of more
 * than 16 (mfc_session_rows_of): this phone's surfaces have rows of 64, and its GPU reads no others. The frames' pool
 * at the end of the file is not used here (b2l_sysmmu.h).
 * Round 177: HEVC of ten bits a sample (`wide`), in frames of two bytes a sample with the ten bits on top (P010). For a stream
 * of 8 bits not one register is written otherwise than before.
 */
#ifndef HAKIOS_MFC_SESSION_H
#define HAKIOS_MFC_SESSION_H

#include "hakios.mfc_stream.h"
#include "hakios.mfc_check.h"

#ifdef KERNEL
#include <sys/errno.h>
#else
#include <errno.h>
#endif

/* register offsets (from the block's base), names as in s5p_mfc_regs_v10.h */
#define MFC_R_HOST2RISC_CMD     0x1100
#define MFC_R_RISC2HOST_CMD     0x1104
#define MFC_R_HOST2RISC_INT     0x0044
#define MFC_R_INSTANCE_ID       0xF008
#define MFC_R_CODEC_TYPE        0xF00C
#define MFC_R_CONTEXT_MEM_ADDR  0xF014
#define MFC_R_CONTEXT_MEM_SIZE  0xF018
#define MFC_R_PIXEL_FORMAT      0xF020
#define MFC_R_DEC_TIMEOUT       0xF03C
#define MFC_R_RET_INSTANCE_ID   0xF070
#define MFC_R_ERROR_CODE        0xF074
#define MFC_R_D_CRC_CTRL        0xF0B0
#define MFC_R_D_DEC_OPTIONS     0xF0B4
#define MFC_R_D_DISPLAY_DELAY   0xF0B8
#define MFC_R_D_SEI_ENABLE      0xF0C4
#define MFC_R_D_MIN_NUM_DPB     0xF0F0
#define MFC_R_D_MIN_FIRST_PLANE 0xF0F4
#define MFC_R_D_MIN_SECOND_PLANE 0xF0F8
#define MFC_R_D_MIN_NUM_MV      0xF100
#define MFC_R_D_MIN_SCRATCH     0xF108
#define MFC_R_D_NUM_DPB         0xF130
#define MFC_R_D_NUM_MV          0xF134
#define MFC_R_D_FIRST_STRIDE    0xF138
#define MFC_R_D_SECOND_STRIDE   0xF13C
#define MFC_R_D_FIRST_SIZE      0xF144
#define MFC_R_D_SECOND_SIZE     0xF148
#define MFC_R_D_MV_SIZE         0xF150
#define MFC_R_D_INIT_OPTIONS    0xF154
#define MFC_R_D_FIRST_DPB0      0xF160
#define MFC_R_D_SECOND_DPB0     0xF260
#define MFC_R_D_MV0             0xF460
#define MFC_R_D_SCRATCH_ADDR    0xF560
#define MFC_R_D_SCRATCH_SIZE    0xF564
#define MFC_R_D_NAL_OPTIONS     0xF5AC
#define MFC_R_D_CPB_ADDR        0xF5B0
#define MFC_R_D_CPB_SIZE        0xF5B4
#define MFC_R_D_AVAILABLE_UPPER 0xF5B8
#define MFC_R_D_AVAILABLE_LOWER 0xF5BC
#define MFC_R_D_CPB_OFFSET      0xF5C0
#define MFC_R_D_SLICE_IF        0xF5C4
#define MFC_R_D_FIRST_2BIT_SIZE 0xF578          /* ten bits kept as eight and two: not used, and said to be nothing */
#define MFC_R_D_SECOND_2BIT_SIZE 0xF57C
#define MFC_R_D_FIRST_2BIT_STRIDE 0xF580
#define MFC_R_D_SECOND_2BIT_STRIDE 0xF584
#define MFC_R_D_PICTURE_TAG     0xF5C8
#define MFC_R_D_STREAM_SIZE     0xF5D0
#define MFC_R_D_DYNAMIC_UPPER   0xF5D4
#define MFC_R_D_DYNAMIC_LOWER   0xF5D8
#define MFC_R_D_DISPLAY_WIDTH   0xF600
#define MFC_R_D_DISPLAY_HEIGHT  0xF604
#define MFC_R_D_DISPLAY_STATUS  0xF608
#define MFC_R_D_DISPLAY_FIRST   0xF60C
#define MFC_R_D_DISPLAY_SECOND  0xF610
#define MFC_R_D_DISPLAY_CROP1   0xF61C
#define MFC_R_D_DISPLAY_CROP2   0xF620
#define MFC_R_D_DECODED_STATUS  0xF644
#define MFC_R_D_DECODED_FIRST   0xF648
#define MFC_R_D_DECODED_PROFILE 0xF660
#define MFC_R_D_DECODED_NAL_SIZE 0xF664
#define MFC_R_D_RET_TAG_TOP     0xF674
#define MFC_R_D_USED_LOWER      0xF724

/* commands, and the firmware's answers (RISC2HOST_CMD's low 17 bits) */
#define MFC_H2R_OPEN_INSTANCE   2
#define MFC_H2R_SEQ_HEADER      3
#define MFC_H2R_INIT_BUFFERS    4
#define MFC_H2R_NAL_START       5
#define MFC_H2R_CLOSE_INSTANCE  6
#define MFC_H2R_LAST_FRAME      9
#define MFC_R2H_OPEN_INSTANCE   2
#define MFC_R2H_SEQ_DONE        3
#define MFC_R2H_INIT_BUFFERS    4
#define MFC_R2H_CLOSE_INSTANCE  6
#define MFC_R2H_COMPLETE_SEQ    9
#define MFC_R2H_FRAME_DONE      13
#define MFC_R2H_FIELD_DONE      14
#define MFC_R2H_ERR             32

#define MFC_FW_CODEC_H264       0
#define MFC_FW_CODEC_HEVC       17

#define MFC_ANSWER_MS           2000u           /* how long the firmware has for any answer */
#define MFC_MV_REGISTERS        ((MFC_R_D_SCRATCH_ADDR - MFC_R_D_MV0) / 4)

/* D_DEC_OPTIONS: concealment mode 4 at bit 8, realloc at bit 13, parse everything including the PPS at bit 15 */
#define MFC_DEC_OPTIONS         ((0x4u << 8) | (1u << 13) | (1u << 15))
/*
 * D_DEC_OPTIONS bit 3: D_DISPLAY_DELAY counts (the V4L2 control "display delay" of Samsung's driver). With a delay of 0
 * the firmware shows each picture at the call that decoded it, in the order the stream has them, instead of holding
 * pictures back until their turn to be seen. See mfc_session_decode_order().
 */
#define MFC_DEC_OPTION_DELAY    (1u << 3)

/* PIXEL_FORMAT: 0 NV12; bit 4: ten bits a sample as P010 (rather than eight and two apart) */
#define MFC_PIXELS_NV12         0u
#define MFC_PIXELS_P010         (1u << 4)
/* D_DECODED_PICTURE_PROFILE once the header is read: bits 16 to 18 luma's bits a sample over 8, 19 to 21 chroma's */
#define MFC_PROFILE_DEPTHS(v)   (((v) >> 16) & 0x3Fu)
#define MFC_PROFILE_TEN_BITS    (2u | 2u << 3)

struct mfc_io {
	void *ctx;
	uint32_t (*rd)(void *ctx, uint32_t reg);
	void (*wr)(void *ctx, uint32_t reg, uint32_t value);
	/*
	 * The firmware's answer to the command just written: RISC2HOST_CMD's low 17 bits, acknowledged, with ERROR_CODE as it
	 * stood then in *error; 0 when none came in `ms`. `patient`: the answer is a frame's, milliseconds away, so sleep
	 * between looks rather than spin.
	 */
	uint32_t (*answer)(void *ctx, uint32_t ms, bool patient, uint32_t *error);
	/* zero `bytes` of the block's memory at physical address `at` */
	void (*clear)(void *ctx, uint32_t at, uint32_t bytes);
	void (*say)(void *ctx, const char *text);
};

enum mfc_session_state {
	MFC_S_CLOSED = 0,
	MFC_S_OPEN,             /* the firmware has an instance */
	MFC_S_HEADER,           /* and has read the stream's header */
	MFC_S_RUNNING,          /* and has its buffers: frames may be decoded */
	MFC_S_DONE,             /* drained, or the stream changed size: only a close is left */
	MFC_S_DEAD,             /* the block did not answer, or answered what the protocol does not have */
};

struct mfc_session {
	enum mfc_session_state state;
	uint32_t codec;                 /* MFC_STREAM_H264 or MFC_STREAM_HEVC */
	uint32_t inst;
	/* this session's part of the block's memory (physical addresses), and what is laid out in it */
	uint32_t base, end;
	uint32_t ctx_at, cpb_at, cpb_bytes, codec_at, codec_bytes;
	/* what the firmware made of the header */
	uint32_t width, height, crop_x, crop_y, crop_w, crop_h;
	uint32_t stride, plane0, plane1, rows, min_dpb, slots, mv_count, mv_bytes, scratch;
	/* the frames */
	uint32_t slot_y[MFC_SESSION_MAX_DPB], slot_uv[MFC_SESSION_MAX_DPB], slot_tag[MFC_SESSION_MAX_DPB];
	uint32_t slot_epoch[MFC_SESSION_MAX_DPB];       /* the sync frame (by count) each slot's picture follows */
	uint32_t slot_seq[MFC_SESSION_MAX_DPB];         /* when each slot's picture was decoded (n_in then) */
	uint32_t epoch;                 /* sync frames decoded */
	uint32_t given;                 /* slots that have been given a frame */
	uint32_t used;                  /* slots the firmware still references */
	uint32_t pending;               /* slots of frames decoded and not yet shown (D_USED_LOWER does not report these) */
	uint32_t tagged;                /* slots whose slot_tag is the tag of the picture decoded into them */
	uint32_t damaged;               /* slots whose picture is not to be shown */
	bool gave_up;                   /* frames decoded and never shown were given up: the firmware may show one yet, from where it was */
	bool decode_order;              /* mfc_session_decode_order(): pictures shown as they are decoded */
	uint32_t row_align;             /* mfc_session_rows_of(): a frame's rows are a multiple of this; 0: of 16 */
	bool wide;                      /* ten bits a sample: a frame's samples are two bytes each */
	bool tainted;                   /* an error since the last sync frame: what is decoded now may lean on a damaged picture */
	/* counts, for the driver's log */
	uint32_t n_in, n_out, n_damaged, n_errors, n_odd;
};

/* what one mfc_session_frame call did */
struct mfc_frame_result {
	int slot;               /* the slot the given frame took, -1 when it was not taken */
	int decoded_slot;       /* the slot of the frame this call's picture was decoded into (the given one's, as a rule), -1: none */
	bool finished;          /* drained: nothing more will be shown */
	bool shown;             /* a frame is to be shown: */
	int shown_slot;
	uint32_t shown_tag;
	bool shown_damaged;     /* not to be shown after all: the client drops it */
	uint32_t held;          /* slots the block still holds: the client keeps those frames from anyone else */
	uint32_t error_code;    /* ERROR_CODE as the firmware left it */
};

#define MFC_FRAME_SYNC          1u      /* the access unit is a sync frame (H.264: an IDR picture): no earlier picture is referenced */
#define MFC_FRAME_LAST          2u      /* no stream: drain the decoder */

static inline void
mfc_session_say(const struct mfc_io *io, const char *text)
{
	if (io->say != NULL) {
		io->say(io->ctx, text);
	}
}

static inline bool
mfc_session_dead(const struct mfc_session *s)
{
	return s->state == MFC_S_DEAD;
}

/* a command and its answer: 0, or EIO (and the session dead when nothing came or the answer is not `want`) */
static inline int
mfc_session_expect(struct mfc_session *s, const struct mfc_io *io, uint32_t cmd, uint32_t want, uint32_t *error)
{
	uint32_t answer;

	io->wr(io->ctx, MFC_R_RISC2HOST_CMD, 0);
	io->wr(io->ctx, MFC_R_HOST2RISC_CMD, cmd);
	io->wr(io->ctx, MFC_R_HOST2RISC_INT, 1);
	answer = io->answer(io->ctx, MFC_ANSWER_MS, false, error);
	if (answer == want) {
		return 0;
	}
	if (answer == MFC_R2H_ERR) {
		return EBADMSG;         /* the firmware refuses what it was given: the block itself is in order */
	}
	s->state = MFC_S_DEAD;
	return EIO;
}

/* the stream the firmware reads next: `bytes` at the start of the stream buffer */
static inline void
mfc_session_give_stream(const struct mfc_session *s, const struct mfc_io *io, uint32_t bytes)
{
	io->wr(io->ctx, MFC_R_D_STREAM_SIZE, bytes);
	io->wr(io->ctx, MFC_R_D_CPB_ADDR, s->cpb_at);
	io->wr(io->ctx, MFC_R_D_CPB_SIZE, s->cpb_bytes);
	io->wr(io->ctx, MFC_R_D_CPB_OFFSET, 0);
}

/* the most bytes of stream one call may carry */
static inline uint32_t
mfc_session_stream_room(const struct mfc_session *s)
{
	return s->cpb_bytes > MFC_STREAM_PAD ? s->cpb_bytes - MFC_STREAM_PAD : 0;
}

/*
 * Open an instance for `codec` in [base, base + bytes) of the block's memory (page aligned, below 4 GB), with a stream
 * buffer of cpb_bytes. 0; EINVAL (arguments), ENOMEM (the context and the stream buffer do not fit), EBADMSG (the
 * firmware refuses), EIO (dead).
 */
static inline int
mfc_session_open(struct mfc_session *s, const struct mfc_io *io, uint32_t codec, uint64_t base, uint64_t bytes, uint64_t cpb_bytes)
{
	struct mfc_session zero = { .state = MFC_S_CLOSED };
	uint32_t error = 0;
	int e;

	if (s->state == MFC_S_DEAD) {
		return EIO;
	}
	if (s->state != MFC_S_CLOSED) {
		return EBUSY;
	}
	if ((codec != MFC_STREAM_H264 && codec != MFC_STREAM_HEVC) || (base & 4095) != 0 || (bytes & 4095) != 0 || base == 0 ||
	    base > 0xffffffffull || bytes > 0x100000000ull - base || (cpb_bytes & 4095) != 0 || cpb_bytes <= MFC_STREAM_PAD) {
		return EINVAL;
	}
	if (bytes < MFC_SESSION_CONTEXT || cpb_bytes > bytes - MFC_SESSION_CONTEXT) {
		return ENOMEM;
	}
	*s = zero;
	s->codec = codec;
	s->base = (uint32_t)base;
	s->end = (uint32_t)(base + bytes - 1) + 1;      /* base + bytes is at most 4 GB: `end` 0 means exactly that */
	s->ctx_at = s->base;
	s->cpb_at = s->ctx_at + MFC_SESSION_CONTEXT;
	s->cpb_bytes = (uint32_t)cpb_bytes;
	s->codec_at = s->cpb_at + s->cpb_bytes;
	io->clear(io->ctx, s->ctx_at, MFC_SESSION_CONTEXT);     /* the firmware expects its context zeroed; the last client's was here */
	io->wr(io->ctx, MFC_R_CODEC_TYPE, codec == MFC_STREAM_H264 ? MFC_FW_CODEC_H264 : MFC_FW_CODEC_HEVC);
	io->wr(io->ctx, MFC_R_CONTEXT_MEM_ADDR, s->ctx_at);
	io->wr(io->ctx, MFC_R_CONTEXT_MEM_SIZE, MFC_SESSION_CONTEXT);
	io->wr(io->ctx, MFC_R_D_CRC_CTRL, 0);
	if ((e = mfc_session_expect(s, io, MFC_H2R_OPEN_INSTANCE, MFC_R2H_OPEN_INSTANCE, &error)) != 0) {
		return e;
	}
	s->inst = io->rd(io->ctx, MFC_R_RET_INSTANCE_ID);
	s->state = MFC_S_OPEN;
	return 0;
}

/*
 * S10 port: a frame's rows are a multiple of `align` bytes (a power of two, 16 to 256) in place of 16: between the open
 * and the header. The length goes to the firmware (D_FIRST_STRIDE, D_SECOND_STRIDE); whether it keeps to it, the
 * driver's self-test tells (176 pixels are rows of 176 and of 192). 0; EINVAL; ENXIO (not just opened).
 */
static inline int
mfc_session_rows_of(struct mfc_session *s, uint32_t align)
{
	if (align < 16 || align > 256 || (align & (align - 1)) != 0) {
		return EINVAL;
	}
	if (s->state != MFC_S_OPEN) {
		return ENXIO;
	}
	s->row_align = align;
	return 0;
}

/* bytes left of the session's memory after what is laid out so far */
static inline uint64_t
mfc_session_room_left(const struct mfc_session *s)
{
	uint64_t end = s->end == 0 ? 0x100000000ull : s->end;

	return end - s->codec_at;
}

/*
 * Ask, between mfc_session_open and mfc_session_header, for every picture at the call that decoded it (decoding order)
 * and none held back for its turn to be seen. This is what a VideoToolbox decoder is to do: VideoToolbox's clients put
 * the pictures in order themselves, and "finish the delayed frames" in the middle of a stream (AVPlayer does it after
 * the first picture) must not end the firmware's instance, which a drain would. 0; EBUSY when the header is done.
 */
static inline int
mfc_session_decode_order(struct mfc_session *s)
{
	if (s->state != MFC_S_OPEN) {
		return EBUSY;
	}
	s->decode_order = true;
	return 0;
}

/* a plane's least size, given for rows of `width` rounded to 16, for rows of `stride` (at most MFC_BUFFER_MAX * 16) */
static inline uint32_t
mfc_min_plane_of(uint32_t least, uint32_t stride, uint32_t width)
{
	const uint64_t own = MFC_ROUND_UP(width, 16);

	return (uint32_t)(((uint64_t)least * stride + own - 1) / own);
}

/*
 * Have the firmware read the header: `bytes` of Annex B parameter sets the driver put at the start of the stream buffer.
 * `probe` is what hakios.mfc_stream.h read from the same bytes: the firmware has to agree with it on the picture, or the
 * stream is not taken (two readers that disagree: one of them is wrong about this stream). 0 with the session's sizes
 * set; EFBIG; EBADMSG (the firmware refuses the header), EINVAL (its numbers are not sane, or disagree), ENOMEM (its
 * scratch and motion-vector buffers do not fit what is left of the session's memory), EIO (dead).
 */
static inline int
mfc_session_header(struct mfc_session *s, const struct mfc_io *io, uint32_t bytes, const struct mfc_stream_info *probe)
{
	uint32_t error = 0, c1, c2, min0, min1, min_scratch, rows;
	uint64_t codec_bytes;
	int e;

	if (s->state == MFC_S_DEAD) {
		return EIO;
	}
	if (s->state != MFC_S_OPEN) {
		return ENXIO;
	}
	if (bytes == 0 || bytes > mfc_session_stream_room(s)) {
		return EFBIG;
	}
	io->wr(io->ctx, MFC_R_D_DEC_OPTIONS, MFC_DEC_OPTIONS | (s->decode_order ? MFC_DEC_OPTION_DELAY : 0));
	if (s->decode_order) {
		io->wr(io->ctx, MFC_R_D_DISPLAY_DELAY, 0);
	}
	s->wide = probe != NULL && mfc_stream_wide(probe);
	io->wr(io->ctx, MFC_R_PIXEL_FORMAT, s->wide ? MFC_PIXELS_P010 : MFC_PIXELS_NV12);
	io->wr(io->ctx, MFC_R_D_SEI_ENABLE, 1u << 2);
	mfc_session_give_stream(s, io, bytes);
	io->wr(io->ctx, MFC_R_INSTANCE_ID, s->inst);
	if ((e = mfc_session_expect(s, io, MFC_H2R_SEQ_HEADER, MFC_R2H_SEQ_DONE, &error)) != 0) {
		return e;
	}
	s->width = io->rd(io->ctx, MFC_R_D_DISPLAY_WIDTH);
	s->height = io->rd(io->ctx, MFC_R_D_DISPLAY_HEIGHT);
	if (s->width == 0 || s->height == 0 || s->width > MFC_STREAM_MAX_SIDE || s->height > MFC_STREAM_MAX_SIDE) {
		return EINVAL;
	}
	/* crop: CROP1 holds right << 16 | left, CROP2 bottom << 16 | top */
	c1 = io->rd(io->ctx, MFC_R_D_DISPLAY_CROP1);
	c2 = io->rd(io->ctx, MFC_R_D_DISPLAY_CROP2);
	if (!mfc_crop_inside(s->width, s->height, c1, c2)) {
		return EINVAL;
	}
	s->crop_x = c1 & 0xffff;
	s->crop_w = s->width - (c1 & 0xffff) - (c1 >> 16);
	s->crop_y = c2 & 0xffff;
	s->crop_h = s->height - (c2 & 0xffff) - (c2 >> 16);
	if (probe != NULL && (s->crop_w != probe->shown_width || s->crop_h != probe->shown_height || s->crop_x != probe->crop_left ||
	    s->crop_y != probe->crop_top || MFC_ROUND_UP(s->width, 16) != MFC_ROUND_UP(probe->width, 16))) {
		mfc_session_say(io, "the firmware and the parameter-set reader disagree on the picture: not taken");
		return EINVAL;
	}
	if (s->wide && MFC_PROFILE_DEPTHS(io->rd(io->ctx, MFC_R_D_DECODED_PROFILE)) != MFC_PROFILE_TEN_BITS) {
		mfc_session_say(io, "the firmware does not see ten bits a sample where the parameter-set reader does: not taken");
		return EINVAL;
	}
	min0 = io->rd(io->ctx, MFC_R_D_MIN_FIRST_PLANE);
	min1 = io->rd(io->ctx, MFC_R_D_MIN_SECOND_PLANE);
	min_scratch = io->rd(io->ctx, MFC_R_D_MIN_SCRATCH);
	s->mv_count = io->rd(io->ctx, MFC_R_D_MIN_NUM_MV);
	s->min_dpb = io->rd(io->ctx, MFC_R_D_MIN_NUM_DPB);
	if (!mfc_sizes_sane(min0, min1, min_scratch, s->mv_count, MFC_MV_REGISTERS) || s->min_dpb > MFC_SESSION_MAX_DPB) {
		return EINVAL;
	}
	const uint32_t across = s->wide ? 2 * (uint32_t)MFC_ROUND_UP(s->width, 16) : s->width;  /* bytes, before the rounding */

	s->stride = (uint32_t)MFC_ROUND_UP(across, s->row_align != 0 ? s->row_align : 16u);
	rows = (uint32_t)MFC_ROUND_UP(s->height, 16);
	/*
	 * S10 port (boot 140): the firmware counts its least sizes on rows of the picture's own length, to 16, and asks for a
	 * few bytes past the last one; INIT_BUFFERS checks them on the length it is given. 854x480 in rows of 896 was refused
	 * (error 57, a frame buffer too small): the only common size with longer rows and no spare ones, 480 being a multiple
	 * of 32 already. So the least sizes grow with the rows.
	 */
	min0 = mfc_min_plane_of(min0, s->stride, across);
	min1 = mfc_min_plane_of(min1, s->stride, across);
	s->plane0 = s->stride * (s->codec == MFC_STREAM_H264 ? (uint32_t)MFC_ROUND_UP(rows, 32) : rows);
	s->plane1 = s->stride * (rows / 2 + 16);
	s->plane0 = (uint32_t)MFC_ROUND_UP(s->plane0 > min0 ? s->plane0 : min0, 256);
	s->plane1 = (uint32_t)MFC_ROUND_UP(s->plane1 > min1 ? s->plane1 : min1, 256);
	s->scratch = (uint32_t)MFC_ROUND_UP(min_scratch, 256);
	s->slots = s->min_dpb + MFC_SESSION_EXTRA_DPB;
	if (s->slots > MFC_SESSION_MAX_DPB) {
		s->slots = MFC_SESSION_MAX_DPB;
	}
	s->mv_bytes = (uint32_t)mfc_mv_bytes(s->codec, s->width, s->height);
	/* the luma rows a client's frame must have for both planes to hold what the firmware may write */
	s->rows = s->plane0 / s->stride + (s->plane0 % s->stride != 0);
	if (s->rows < 2 * (s->plane1 / s->stride + (s->plane1 % s->stride != 0))) {
		s->rows = 2 * (s->plane1 / s->stride + (s->plane1 % s->stride != 0));
	}
	codec_bytes = MFC_ROUND_UP((uint64_t)s->scratch + (uint64_t)s->mv_count * s->mv_bytes, 4096);
	if (codec_bytes > mfc_session_room_left(s)) {
		mfc_session_say(io, "the firmware's scratch and motion-vector buffers do not fit the block's memory: not taken");
		return ENOMEM;
	}
	s->codec_bytes = (uint32_t)codec_bytes;
	s->state = MFC_S_HEADER;
	return 0;
}

/* give the firmware its buffers (no frames: those come one with each access unit). 0; EBADMSG; EIO (dead). */
static inline int
mfc_session_buffers(struct mfc_session *s, const struct mfc_io *io)
{
	uint32_t error = 0, at;
	int e;

	if (s->state == MFC_S_DEAD) {
		return EIO;
	}
	if (s->state != MFC_S_HEADER) {
		return ENXIO;
	}
	io->wr(io->ctx, MFC_R_D_NUM_DPB, s->slots);
	io->wr(io->ctx, MFC_R_D_FIRST_SIZE, s->plane0);
	io->wr(io->ctx, MFC_R_D_SECOND_SIZE, s->plane1);
	io->wr(io->ctx, MFC_R_D_SCRATCH_ADDR, s->codec_at);
	io->wr(io->ctx, MFC_R_D_SCRATCH_SIZE, s->scratch);
	io->wr(io->ctx, MFC_R_D_MV_SIZE, s->mv_bytes);
	io->wr(io->ctx, MFC_R_D_INIT_OPTIONS, 1u << 3);         /* bit 3: a frame buffer with each frame ("dynamic DPB") */
	io->wr(io->ctx, MFC_R_D_FIRST_STRIDE, s->stride);
	io->wr(io->ctx, MFC_R_D_SECOND_STRIDE, s->stride);
	io->wr(io->ctx, MFC_R_D_NUM_MV, s->mv_count);
	at = s->codec_at + s->scratch;
	for (uint32_t i = 0; i < s->mv_count; i++, at += s->mv_bytes) {
		io->wr(io->ctx, MFC_R_D_MV0 + 4 * i, at);
	}
	if (s->wide) {
		io->wr(io->ctx, MFC_R_D_FIRST_2BIT_SIZE, 0);
		io->wr(io->ctx, MFC_R_D_SECOND_2BIT_SIZE, 0);
		io->wr(io->ctx, MFC_R_D_FIRST_2BIT_STRIDE, 0);
		io->wr(io->ctx, MFC_R_D_SECOND_2BIT_STRIDE, 0);
	}
	io->wr(io->ctx, MFC_R_PIXEL_FORMAT, s->wide ? MFC_PIXELS_P010 : MFC_PIXELS_NV12);
	io->wr(io->ctx, MFC_R_INSTANCE_ID, s->inst);
	if ((e = mfc_session_expect(s, io, MFC_H2R_INIT_BUFFERS, MFC_R2H_INIT_BUFFERS, &error)) != 0) {
		return e;
	}
	s->state = MFC_S_RUNNING;
	return 0;
}

/* the slot whose luma plane is at `y`, among those given a frame; -1 when none */
static inline int
mfc_session_slot_at(const struct mfc_session *s, uint32_t y)
{
	for (uint32_t i = 0; i < s->slots; i++) {
		if ((s->given & (1u << i)) && s->slot_y[i] == y) {
			return (int)i;
		}
	}
	return -1;
}

/*
 * Decode one access unit (`bytes` of it at the start of the stream buffer, tagged `tag`) into the frame whose planes are
 * at y and uv (each of at least plane0 and plane1 bytes, 256-byte aligned, below 4 GB: the caller checked the frame it
 * came from), or with MFC_FRAME_LAST drain. *r says which slot the frame took, what is to be shown and what the block
 * still holds.
 *
 * 0; ENXIO (no session that can decode); EINVAL (arguments); EFBIG (an access unit larger than the stream buffer: it is not
 * decoded, and what is decoded until the next sync frame is marked damaged); EBUSY (the block still holds that frame); ENOSPC
 * (every slot is referenced: more frames than the firmware said it would hold); EBADMSG (the firmware refuses the
 * access unit: the frame was not taken, the session goes on, and what is decoded until the next sync frame is marked
 * damaged); ESTALE (the stream changed size: only a close is left); EIO (the block showed a frame that is not ours:
 * only a close is left; or no answer, or one the protocol does not have: dead).
 */
static inline int
mfc_session_frame(struct mfc_session *s, const struct mfc_io *io, uint32_t bytes, uint32_t tag, uint32_t flags, uint32_t y,
    uint32_t uv, struct mfc_frame_result *r)
{
	bool last = (flags & MFC_FRAME_LAST) != 0;
	uint32_t slot, answer, error = 0, status, decoded, all;
	int at;

	r->slot = -1;
	r->decoded_slot = -1;
	r->finished = false;
	r->shown = false;
	r->shown_slot = -1;
	r->shown_tag = 0;
	r->shown_damaged = false;
	r->held = s->used | s->pending;
	r->error_code = 0;
	if (s->state == MFC_S_DEAD) {
		return EIO;
	}
	if (s->state != MFC_S_RUNNING) {
		return ENXIO;
	}
	if ((last && bytes != 0) || (!last && bytes == 0) || y == 0 || uv == 0 || (y & 0xff) != 0 || (uv & 0xff) != 0 || y == uv) {
		return EINVAL;
	}
	if (bytes > mfc_session_stream_room(s)) {
		s->tainted = true;              /* an access unit the block never gets: what follows leans on a picture that is not there */
		s->n_errors++;
		return EFBIG;
	}
	all = s->slots == 32 ? 0xffffffffu : (1u << s->slots) - 1;
	/* a frame the block still holds is not given again */
	for (slot = 0; slot < s->slots; slot++) {
		if (((s->used | s->pending) & s->given & (1u << slot)) && (s->slot_y[slot] == y || s->slot_uv[slot] == uv ||
		    s->slot_y[slot] == uv || s->slot_uv[slot] == y)) {
			return EBUSY;
		}
	}
	for (slot = 0; slot < s->slots && ((s->used | s->pending) & (1u << slot)); slot++) {
	}
	if (slot == s->slots) {
		/*
		 * A frame decoded and never shown (the firmware drops what it decoded around an error) would hold its slot for
		 * ever. The one that has waited longest is given up: a frame the firmware forgot is older than any it still means
		 * to show. Should the firmware show it later all the same, it is marked damaged (its slot's tag is no longer its
		 * own, or its address is no slot's).
		 */
		uint32_t oldest = s->slots;

		for (uint32_t i = 0; i < s->slots; i++) {
			if ((s->pending & ~s->used & (1u << i)) && (oldest == s->slots || (int32_t)(s->slot_seq[i] - s->slot_seq[oldest]) < 0)) {
				oldest = i;
			}
		}
		if (oldest == s->slots) {
			return ENOSPC;
		}
		slot = oldest;
		s->pending &= ~(1u << slot);
		s->tagged &= ~(1u << slot);
		s->given &= ~(1u << slot);
		s->gave_up = true;
		mfc_session_say(io, "every frame was held: the one decoded longest ago and never shown is given up");
	}
	io->wr(io->ctx, MFC_R_D_FIRST_SIZE, s->plane0);
	io->wr(io->ctx, MFC_R_D_SECOND_SIZE, s->plane1);
	io->wr(io->ctx, MFC_R_D_FIRST_DPB0 + 4 * slot, y);
	io->wr(io->ctx, MFC_R_D_SECOND_DPB0 + 4 * slot, uv);
	io->wr(io->ctx, MFC_R_D_DYNAMIC_LOWER, 1u << slot);
	io->wr(io->ctx, MFC_R_D_DYNAMIC_UPPER, 0);
	/*
	 * Available for a picture: this call's frame and no other. The mask says which frames the firmware may decode into,
	 * not which it may read: its references stay its own without being named here. With the frames it still held named
	 * too (as this was until 20 Dec 2026), the firmware decoded HEVC pictures into them: an HEVC slice lets go of
	 * references before its picture is decoded, and the frame let go of was taken for that very picture, in 40 of 180
	 * access units of an open-GOP clip on the phone. The client had been shown that frame already and may still have had
	 * it on the screen; and its cached lines were the old picture's (docs/ios27/VIDEO.md, the record of 20 Dec). H.264
	 * lets go of references after the picture, so it never showed there.
	 */
	io->wr(io->ctx, MFC_R_D_AVAILABLE_LOWER, 1u << slot);
	io->wr(io->ctx, MFC_R_D_AVAILABLE_UPPER, 0);
	io->wr(io->ctx, MFC_R_D_SLICE_IF, 0);
	io->wr(io->ctx, MFC_R_D_NAL_OPTIONS, 0);
	io->wr(io->ctx, MFC_R_DEC_TIMEOUT, 200000000);
	io->wr(io->ctx, MFC_R_D_PICTURE_TAG, tag);
	mfc_session_give_stream(s, io, bytes);
	io->wr(io->ctx, MFC_R_INSTANCE_ID, s->inst);
	io->wr(io->ctx, MFC_R_RISC2HOST_CMD, 0);
	io->wr(io->ctx, MFC_R_HOST2RISC_CMD, last ? MFC_H2R_LAST_FRAME : MFC_H2R_NAL_START);
	io->wr(io->ctx, MFC_R_HOST2RISC_INT, 1);
	answer = io->answer(io->ctx, MFC_ANSWER_MS, true, &error);
	r->error_code = error;
	if (answer == MFC_R2H_ERR) {
		/* the firmware took nothing: the slot is as free as it was, its old address forgotten */
		s->given &= ~(1u << slot);
		s->tainted = true;
		s->n_errors++;
		return EBADMSG;
	}
	if (answer != MFC_R2H_COMPLETE_SEQ && answer != MFC_R2H_FRAME_DONE && answer != MFC_R2H_FIELD_DONE) {
		s->state = MFC_S_DEAD;
		return EIO;
	}
	/* from here the firmware has the frame under that slot */
	s->slot_y[slot] = y;
	s->slot_uv[slot] = uv;
	s->tagged &= ~(1u << slot);             /* no picture of this session's is in it yet */
	s->damaged &= ~(1u << slot);
	s->given |= 1u << slot;
	r->slot = (int)slot;
	if (!last) {
		s->n_in++;
	}
	if (answer == MFC_R2H_COMPLETE_SEQ) {
		s->used = 0;
		s->pending = 0;
		r->held = 0;
		r->finished = true;
		s->state = MFC_S_DONE;
		return 0;
	}
	s->used = io->rd(io->ctx, MFC_R_D_USED_LOWER) & all;
	status = io->rd(io->ctx, MFC_R_D_DISPLAY_STATUS);
	decoded = io->rd(io->ctx, MFC_R_D_DECODED_STATUS) & 7;
	if ((error & 0xffff) != 0) {
		s->tainted = true;              /* the decode was flagged (a warning counts: concealed macroblocks are a broken picture) */
		s->n_errors++;
	} else if ((flags & MFC_FRAME_SYNC) && (decoded == 0 || decoded == 1)) {
		s->tainted = false;             /* a sync frame decoded clean: nothing before it is referenced from here on */
		s->epoch++;
	}
	if (decoded == 0 || decoded == 1) {
		/* a picture was decoded: into which of our frames (the firmware says where) */
		at = mfc_session_slot_at(s, io->rd(io->ctx, MFC_R_D_DECODED_FIRST));
		if (at < 0) {
			/* decoded to where no frame of ours is: whatever it was, nothing after it is trusted until a sync frame */
			s->tainted = true;
			s->n_odd++;
		} else {
			r->decoded_slot = at;
			s->pending |= 1u << at;
			s->slot_tag[at] = tag;
			s->slot_epoch[at] = s->epoch;
			s->slot_seq[at] = s->n_in;
			s->tagged |= 1u << at;
			if (s->tainted) {
				s->damaged |= 1u << at;
			} else {
				s->damaged &= ~(1u << at);
			}
		}
	}
	if ((status >> 4) & 3) {
		/* the stream changed size in-band (D_DISPLAY_STATUS bits 5:4): the buffers are the old size's */
		r->held = s->used | s->pending;
		s->state = MFC_S_DONE;
		return ESTALE;
	}
	if ((status & 7) == 1 || (status & 7) == 2) {
		uint32_t shown_y = io->rd(io->ctx, MFC_R_D_DISPLAY_FIRST), shown_uv = io->rd(io->ctx, MFC_R_D_DISPLAY_SECOND);

		at = mfc_session_slot_at(s, shown_y);
		r->shown_tag = io->rd(io->ctx, MFC_R_D_RET_TAG_TOP);
		if (at < 0 && s->gave_up) {
			/* a frame given up, shown after all from where it was: that memory is another picture's by now */
			r->shown = true;
			r->shown_damaged = true;
			s->n_out++;
			s->n_damaged++;
			r->held = s->used | s->pending;
			s->given &= r->held;
			return 0;
		}
		if (at < 0 || s->slot_uv[at] != shown_uv) {
			r->held = s->used | s->pending;
			s->n_odd++;
			s->state = MFC_S_DONE;
			return EIO;
		}
		r->shown = true;
		r->shown_slot = at;
		r->shown_damaged = (s->damaged & (1u << at)) != 0 || (error >> 16) != 0 || !(s->tagged & (1u << at)) ||
		    r->shown_tag != s->slot_tag[at];
		if ((error >> 16) != 0 && s->slot_epoch[at] == s->epoch) {
			s->tainted = true;      /* flagged when shown: what leans on it (nothing past the next sync frame) is not trusted either */
		}
		s->pending &= ~(1u << at);
		s->damaged &= ~(1u << at);
		s->tagged &= ~(1u << at);
		s->n_out++;
		if (r->shown_damaged) {
			s->n_damaged++;
		}
	}
	r->held = s->used | s->pending;
	s->given &= r->held;            /* a slot the block no longer holds has no frame: its address is nobody's */
	return 0;
}

/*
 * Close the instance. 0 and the session closed (its frames are nobody's any more); EIO when the firmware did not answer:
 * the session is dead, and the block may still write to the frames it holds, so the driver must not let them go.
 */
static inline int
mfc_session_close(struct mfc_session *s, const struct mfc_io *io)
{
	uint32_t error = 0;
	int e;

	if (s->state == MFC_S_CLOSED) {
		return 0;
	}
	if (s->state == MFC_S_DEAD) {
		return EIO;
	}
	io->wr(io->ctx, MFC_R_INSTANCE_ID, s->inst);
	e = mfc_session_expect(s, io, MFC_H2R_CLOSE_INSTANCE, MFC_R2H_CLOSE_INSTANCE, &error);
	if (e == EBADMSG) {
		s->state = MFC_S_DEAD;          /* a close the firmware refuses: it still has the instance, and the frames */
	}
	if (s->state == MFC_S_DEAD) {
		return EIO;
	}
	s->state = MFC_S_CLOSED;
	s->used = s->pending = s->given = 0;
	return 0;
}

/*
 * The frames' pool. The block writes a picture into one piece of memory below 4 GB (its addresses are 32 bits wide and
 * physical), and on the Galaxy S9 the VM has such a piece of a frame's size only early in boot: minutes later the RAM
 * below 4 GB is too broken up by wired pages (phone 2, 13 Dec 2026, lowmem=1: four minutes after boot 1 MB in one piece
 * was had, 2 MB and 4 MB were not; a 1920x1088 frame is 3.1 MB). So with the block's switch on the surfaces' driver takes
 * MFC_POOL_PIECES pieces of MFC_POOL_PIECE bytes when it starts and keeps them; a frame that fits a piece gets the
 * lowest free one, and gives it back when its surface goes. A piece that comes back while somebody still has it mapped
 * is never given again (the next frame in it would be that somebody's to read). The caller holds its own lock.
 */
#define MFC_POOL_PIECE          0x380000u       /* a 1920x1088 frame: 2088960 + 1075200 bytes, each plane to a page */
#define MFC_POOL_PIECES         16u             /* H.264's largest decoded-picture buffer */

struct mfc_pool {
	uint32_t pieces;        /* how many were had at boot */
	uint32_t taken;         /* bit i: piece i is a frame's now */
	uint32_t lost;          /* bit i: piece i came back still mapped, and is out of the pool for good */
};

static inline void
mfc_pool_set(struct mfc_pool *p, uint32_t pieces)
{
	p->pieces = pieces > MFC_POOL_PIECES ? MFC_POOL_PIECES : pieces;
	p->taken = p->lost = 0;
}

/* the piece for a frame of `bytes`, or -1: it does not fit a piece, or none is free */
static inline int
mfc_pool_take(struct mfc_pool *p, uint32_t bytes)
{
	uint32_t i;

	if (bytes == 0 || bytes > MFC_POOL_PIECE) {
		return -1;
	}
	for (i = 0; i < p->pieces; i++) {
		if (((p->taken | p->lost) & (1u << i)) == 0) {
			p->taken |= 1u << i;
			return (int)i;
		}
	}
	return -1;
}

/* a frame's piece back; false when it was not a frame's (nothing is changed then) */
static inline bool
mfc_pool_give(struct mfc_pool *p, uint32_t piece, bool still_mapped)
{
	if (piece >= p->pieces || (p->taken & (1u << piece)) == 0) {
		return false;
	}
	p->taken &= ~(1u << piece);
	if (still_mapped) {
		p->lost |= 1u << piece;
	}
	return true;
}

/* how many pieces a frame could get now */
static inline uint32_t
mfc_pool_free(const struct mfc_pool *p)
{
	uint32_t i, n = 0;

	for (i = 0; i < p->pieces; i++) {
		n += ((p->taken | p->lost) & (1u << i)) == 0;
	}
	return n;
}

#endif /* HAKIOS_MFC_SESSION_H */
