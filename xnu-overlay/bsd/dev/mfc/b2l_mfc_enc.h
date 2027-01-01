/* SPDX-License-Identifier: BSD-2-Clause
 * S10 port, round 151: one H.264 encoding session with the video codec block's firmware (bsd/dev/b2l_mfc_enc.c), as plain C
 * over the callbacks of struct mfc_io, beside the decoder's session (hakios.mfc_session.h) and written the same way.
 *
 * The same firmware does both. Nobody's port for iOS encodes with it; the order of the commands, the registers, the sizes
 * of the buffers and the bits' meanings are facts read in Samsung's kernel for this phone (drivers/media/platform/exynos/mfc),
 * and the first values of the settings are those its own device tree gives (mfc_enc_first below). In the block's words:
 *
 *   OPEN_INSTANCE   an instance, with memory for the firmware's own notes;
 *   SEQ_HEADER      every setting at once. The firmware writes the stream's header (SPS, PPS) into the stream buffer and
 *                   says how many reference pictures and how much scratch memory it wants;
 *   INIT_BUFFERS    those;
 *   NAL_START       a picture in, its bytes out, at the same call: there are no B pictures here, and nothing is looked ahead;
 *   CLOSE_INSTANCE.
 *
 * Key pictures come when asked for: the firmware's own interval is as long as it goes. The stream buffer is the session's,
 * not the client's: the driver copies out what the firmware wrote.
 *
 * Round 177: HEVC (Main) too. The commands are the same; the notes, the codec's own settings and the buffer for motion are not.
 * Its choices are those Samsung's own library for Android makes for a phone's camera (LineageOS, hardware/samsung_slsi openmax,
 * Apache-2.0: facts). For H.264 not one register is written otherwise than before, nor in another order.
 *
 * Round 179: HEVC of ten bits a sample (Main 10) for films in HDR: pictures of two bytes a sample with the ten bits on top (P010), the
 * depths beside the profile, and larger copies of the pictures for the firmware, which keeps eight bits and two apart. Nothing else.
 *
 * tests/test_mfc_enc.py runs it against a made-up firmware that checks every rule here.
 */
#ifndef B2L_MFC_ENC_H
#define B2L_MFC_ENC_H
#include "hakios.mfc_session.h"

#define MFC_R_CODEC_CONTROL     0xF038          /* bits 1 to 3: pictures straight from the display, not through memory */
#define MFC_R_E_WIDTH           0xF778
#define MFC_R_E_HEIGHT          0xF77C
#define MFC_R_E_CROP_OFFSET     0xF780
#define MFC_R_E_ENC_OPTIONS     0xF784
#define MFC_R_E_PROFILE         0xF788          /* level << 8 | profile */
#define MFC_R_E_VBV_SIZE        0xF78C
#define MFC_R_E_FIXED_QP        0xF794
#define MFC_R_E_RC_CONFIG       0xF798
#define MFC_R_E_RC_QP_BOUND     0xF79C
#define MFC_R_E_RC_QP_BOUND_PB  0xF7A0
#define MFC_R_E_RC_MODE         0xF7A4
#define MFC_R_E_PADDING         0xF7AC
#define MFC_R_E_SIGNAL_TYPE     0xF7C4
#define MFC_R_E_NUM_DPB         0xF890
#define MFC_R_E_MIN_SCRATCH     0xF894
#define MFC_R_E_LUMA_DPB        0xF8C0
#define MFC_R_E_CHROMA_DPB      0xF904
#define MFC_R_E_ME_BUFFER       0xF948
#define MFC_R_E_SCRATCH_ADDR    0xF98C
#define MFC_R_E_SCRATCH_SIZE    0xF990
#define MFC_R_E_TMV_BUFFER0     0xF994
#define MFC_R_E_TMV_BUFFER1     0xF998
#define MFC_R_E_SOURCE_FIRST    0xF9E0
#define MFC_R_E_SOURCE_SECOND   0xF9E4
#define MFC_R_E_SOURCE_THIRD    0xF9E8
#define MFC_R_E_STRIDE_FIRST    0xF9EC
#define MFC_R_E_STRIDE_SECOND   0xF9F0
#define MFC_R_E_STREAM_ADDR     0xF9F8
#define MFC_R_E_STREAM_SIZE_OF  0xF9FC          /* the stream buffer's size */
#define MFC_R_E_ROI_ADDR        0xFA00
#define MFC_R_E_PARAM_CHANGE    0xFA04          /* bit 2: a new bit rate with this picture */
#define MFC_R_E_IR_SIZE         0xFA08
#define MFC_R_E_GOP_CONFIG      0xFA0C
#define MFC_R_E_SLICE_MODE      0xFA10
#define MFC_R_E_SLICE_SIZE_MB   0xFA14
#define MFC_R_E_SLICE_SIZE_BITS 0xFA18
#define MFC_R_E_FRAME_INSERTION 0xFA1C          /* 1: this picture a key picture */
#define MFC_R_E_RC_FRAME_RATE   0xFA20          /* 1000 << 16 | milliseconds a picture */
#define MFC_R_E_RC_BIT_RATE     0xFA24
#define MFC_R_E_PICTURE_TAG     0xFA30
#define MFC_R_E_METADATA_ADDR   0xFA40
#define MFC_R_E_METADATA_SIZE   0xFA44
#define MFC_R_E_STREAM_OFFSET   0xFA58
#define MFC_R_E_GOP_CONFIG2     0xFA5C
#define MFC_R_E_TIME_DELTA      0xFA68          /* milliseconds since the picture before */
#define MFC_R_E_ENCODED_SOURCE  0xFA70          /* the luma address of the picture these bytes are */
#define MFC_R_E_STREAM_SIZE     0xFA80          /* bytes written */
#define MFC_R_E_SLICE_TYPE      0xFA84
#define MFC_R_E_ASPECT_RATIO    0xFB4C
#define MFC_R_E_EXTENDED_SAR    0xFB50
#define MFC_R_E_H264_OPTIONS    0xFB54
#define MFC_R_E_H264_OPTIONS_2  0xFB58
#define MFC_R_E_H264_LF_ALPHA   0xFB5C
#define MFC_R_E_H264_LF_BETA    0xFB60
#define MFC_R_E_H264_REFRESH    0xFB64
#define MFC_R_E_H264_FMO_GROUPS 0xFB6C
#define MFC_R_E_NUM_T_LAYER     0xFBAC
#define MFC_R_E_LAYER_QP0       0xFBB0
#define MFC_R_E_LAYER_RATE0     0xFD18
#define MFC_R_E_HEVC_OPTIONS_2  0xFDC4
#define MFC_R_E_HEVC_OPTIONS    0xFDD4
#define MFC_R_E_HEVC_REFRESH    0xFDD8
#define MFC_R_E_HEVC_LF_BETA    0xFDE0
#define MFC_R_E_HEVC_LF_TC      0xFDE4

#define MFC_FW_CODEC_H264_ENC   20u
#define MFC_FW_CODEC_HEVC_ENC   26u
#define MFC_FW_CLEAR_CONTEXT    (1u << 16)      /* with the codec: the firmware clears its notes itself too */
#define MFC_R2H_BUFFER_FULL     16

#define MFC_ENC_BASELINE        3u              /* the firmware's numbers: constrained baseline, main, high */
#define MFC_ENC_MAIN            1u
#define MFC_ENC_HIGH            2u
#define MFC_ENC_MAIN10          (3u | 2u << 17 | 2u << 20)      /* HEVC: the profile, and luma's and chroma's bits over eight */
#define MFC_ENC_CONTEXT         0x19000u        /* the firmware's notes for an H.264 encoder: 100 KB */
#define MFC_ENC_CONTEXT_HEVC    0xC800u         /* for an HEVC one, at the same place */
#define MFC_ENC_DPB_MAX         16u
#define MFC_ENC_SCRATCH_MAX     (16u << 20)
#define MFC_ENC_NEVER           0x3FFFFFFFu     /* pictures between two key pictures of the firmware's own: the most it takes */
#define MFC_ENC_SIDE_MIN        128u
#define MFC_ENC_STREAM_MIN      (512u << 10)
#define MFC_ENC_STREAM_MAX      (4u << 20)
#define MFC_ENC_RATE_MIN        64000u
#define MFC_ENC_RATE_MAX        100000000u

struct mfc_enc_settings {
	uint32_t width, height;         /* the picture: even */
	uint32_t y_stride, uv_stride;   /* its rows' bytes */
	uint32_t bitrate;               /* bits a second */
	uint32_t fps;                   /* as many as are expected; the time between two is given with each picture */
	uint32_t profile;               /* MFC_ENC_* */
	uint32_t level;                 /* as the standard writes it (40: 4.0); 0: the least that holds this picture, rate and fps */
	uint32_t constant;              /* 1: the rate is a limit to keep to; 0: an average, a busy picture may have more */
	uint32_t full_range;            /* the samples go from 0 to 255 */
	uint32_t primaries, transfer, matrix;   /* the standard's numbers; 0: not said */
	bool hevc;                      /* HEVC, Main: `profile` is not looked at */
	bool ten;                       /* and Main 10 of it: samples of two bytes, the ten bits on top; y_stride is in bytes still */
	uint32_t tier;                  /* HEVC: 1: the level's high tier, for its larger rates (mfc_enc_settle) */
};

enum mfc_enc_state {
	MFC_E_CLOSED = 0,
	MFC_E_HEADER,           /* the firmware has an instance and wrote the header */
	MFC_E_RUNNING,          /* and has its buffers */
	MFC_E_DEAD,             /* no answer, or one the protocol does not have */
};

struct mfc_enc {
	enum mfc_enc_state state;
	struct mfc_enc_settings set;
	uint32_t inst;
	uint32_t stream_at, stream_bytes, header_bytes;
	uint32_t dpb, scratch, luma, chroma, me;
	uint32_t codec_bytes;           /* what mfc_enc_buffers() is to be given */
	uint32_t n_in, n_key, n_errors;
};

struct mfc_enc_result {
	uint32_t bytes;                 /* at the start of the stream buffer */
	uint32_t type;                  /* the firmware's: 1 I, 2 P, 3 B */
	uint32_t error_code;
};
#define MFC_ENC_KEY             1u

/* the settings as this phone's device tree has them before a session's own are put in (enc_param_addr, enc_param_val) */
static const struct { uint16_t reg; uint32_t value; } mfc_enc_first[] = {
	{ 0xF7B4, 0x100 }, { 0xF7B8, 0x100 },           /* how far motion is looked for, across and down */
	{ 0xF7B0, 0 }, { 0xF798, 0x4000 }, { 0xFA2C, 0x3fd00 }, { 0xF790, 0 }, { 0xFA34, 0 }, { 0xFA38, 10000 }, { 0xFA3C, 1000 },
	{ 0xF7C0, 0 }, { 0xF7C8, 0 }, { 0xF7CC, 0 }, { 0xFA60, 0 }, { 0xFDD4, 0x8050f215 }, { 0xFDDC, 0 }, { 0xFB54, 0x3011 },
	{ 0xFB58, 0 }, { 0xFBA8, 0 }, { 0xFD90, 0x2d }, { 0xFD94, 0xa00 }, { 0xFD40, 0x1d }, { 0xFD48, 1000000 },
	{ 0xFD4C, 0x33003300 }, { 0xFD50, 2 }, { 0xFD80, 1 },
};

/* The least level of the standard (its table A-1) that holds pictures this large, this many a second at this rate; 0: none. */
static inline uint32_t
mfc_enc_level_of(const struct mfc_enc_settings *s)
{
	static const struct { uint32_t level, mbs_second, mbs_picture, kbits; } table[] = {
		{ 10, 1485, 99, 64 }, { 11, 3000, 396, 192 }, { 12, 6000, 396, 384 }, { 13, 11880, 396, 768 }, { 20, 11880, 396, 2000 },
		{ 21, 19800, 792, 4000 }, { 22, 20250, 1620, 4000 }, { 30, 40500, 1620, 10000 }, { 31, 108000, 3600, 14000 },
		{ 32, 216000, 5120, 20000 }, { 40, 245760, 8192, 20000 }, { 41, 245760, 8192, 50000 }, { 42, 522240, 8704, 50000 },
		{ 50, 589824, 22080, 135000 }, { 51, 983040, 36864, 240000 }, { 52, 2073600, 36864, 240000 },
	};
	const uint64_t across = (s->width + 15) / 16, down = (s->height + 15) / 16, mbs = across * down;
	const uint64_t kbits = (uint64_t)s->bitrate * (s->profile == MFC_ENC_HIGH ? 4 : 5) / 5000;      /* high profile: a quarter more is allowed */

	for (uint32_t i = 0; i < sizeof(table) / sizeof(table[0]); i++) {
		if (mbs <= table[i].mbs_picture && mbs * s->fps <= table[i].mbs_second && kbits <= table[i].kbits &&
		    across * across <= 8ull * table[i].mbs_picture && down * down <= 8ull * table[i].mbs_picture) {
			return table[i].level;
		}
	}
	return 0;
}

/* The same for HEVC (its tables A.8 and A.9): the least level in the main tier; only a rate that none has there takes the high one. */
static inline uint32_t
mfc_enc_hevc_level_of(const struct mfc_enc_settings *s, uint32_t *tier)
{
	static const struct { uint32_t level, picture, second, kbits[2]; } table[] = {
		{ 10, 36864, 552960, { 128, 0 } }, { 20, 122880, 3686400, { 1500, 0 } }, { 21, 245760, 7372800, { 3000, 0 } },
		{ 30, 552960, 16588800, { 6000, 0 } }, { 31, 983040, 33177600, { 10000, 0 } }, { 40, 2228224, 66846720, { 12000, 30000 } },
		{ 41, 2228224, 133693440, { 20000, 50000 } }, { 50, 8912896, 267386880, { 25000, 100000 } },
		{ 51, 8912896, 534773760, { 40000, 160000 } }, { 52, 8912896, 1069547520, { 60000, 240000 } },
	};
	const uint64_t across = MFC_ROUND_UP(s->width, 8), down = MFC_ROUND_UP(s->height, 8), samples = across * down;

	for (*tier = 0; *tier < 2; ++*tier) {
		for (uint32_t i = 0; i < sizeof(table) / sizeof(table[0]); i++) {
			if (samples <= table[i].picture && samples * s->fps <= table[i].second && s->bitrate / 1000 <= table[i].kbits[*tier] &&
			    across * across <= 8ull * table[i].picture && down * down <= 8ull * table[i].picture) {
				return table[i].level;
			}
		}
	}
	return 0;
}

/* the settings made whole (a level, the rates inside what is taken); false: not a picture for the block */
static inline bool
mfc_enc_settle(struct mfc_enc_settings *s)
{
	uint32_t least;

	if (s->ten && (!s->hevc || s->y_stride < 2 * MFC_ROUND_UP(s->width, 16) || (uint64_t)s->width * s->height > 2048ull * 1152)) {
		return false;                   /* (4K of ten bits is 25 MB a picture: the block has 16 for each, b2l_sysmmu.h) */
	}
	if (s->width < MFC_ENC_SIDE_MIN || s->height < MFC_ENC_SIDE_MIN || s->width > MFC_STREAM_MAX_SIDE || s->height > MFC_STREAM_MAX_SIDE ||
	    ((s->width | s->height) & 1) != 0 || (uint64_t)s->width * s->height > 4096ull * 2304 || s->y_stride != s->uv_stride ||
	    s->y_stride < MFC_ROUND_UP(s->width, 16) || (s->y_stride & 15) != 0 || s->y_stride > 8192 ||
	    (!s->hevc && s->profile != MFC_ENC_BASELINE && s->profile != MFC_ENC_MAIN && s->profile != MFC_ENC_HIGH) || s->full_range > 1 ||
	    s->constant > 1 || s->primaries > 255 || s->transfer > 255 || s->matrix > 255) {
		return false;
	}
	s->fps = s->fps == 0 ? 30 : s->fps > 240 ? 240 : s->fps;
	s->bitrate = s->bitrate < MFC_ENC_RATE_MIN ? MFC_ENC_RATE_MIN : s->bitrate > MFC_ENC_RATE_MAX ? MFC_ENC_RATE_MAX : s->bitrate;
	least = s->hevc ? mfc_enc_hevc_level_of(s, &s->tier) : mfc_enc_level_of(s);
	if (least == 0) {
		return false;
	}
	if (s->level < least || s->level > 52) {
		s->level = least;               /* one too low for its own picture would be a lie in the stream's header */
	}
	return true;
}

/* the stream buffer: a byte a pixel, more than any picture takes at the least QP used here */
static inline uint32_t
mfc_enc_stream_bytes(const struct mfc_enc_settings *s)
{
	const uint32_t bytes = s->width * s->height;

	return (uint32_t)MFC_ROUND_UP(bytes < MFC_ENC_STREAM_MIN ? MFC_ENC_STREAM_MIN : bytes > MFC_ENC_STREAM_MAX ? MFC_ENC_STREAM_MAX : bytes, 4096);
}

/* what mfc_enc_open() is to be given: the firmware's notes and the stream buffer */
static inline uint32_t
mfc_enc_open_bytes(const struct mfc_enc_settings *s)
{
	return MFC_ENC_CONTEXT + mfc_enc_stream_bytes(s);
}

static inline int
mfc_enc_expect(struct mfc_enc *e, const struct mfc_io *io, uint32_t cmd, uint32_t want, uint32_t *error)
{
	uint32_t answer;

	io->wr(io->ctx, MFC_R_RISC2HOST_CMD, 0);
	io->wr(io->ctx, MFC_R_HOST2RISC_CMD, cmd);
	io->wr(io->ctx, MFC_R_HOST2RISC_INT, 1);
	answer = io->answer(io->ctx, MFC_ANSWER_MS, cmd == MFC_H2R_NAL_START, error);
	if (answer == want) {
		return 0;
	}
	if (answer == MFC_R2H_ERR) {
		return EBADMSG;
	}
	if (cmd == MFC_H2R_NAL_START && answer == MFC_R2H_BUFFER_FULL) {
		return EFBIG;
	}
	e->state = MFC_E_DEAD;
	return EIO;
}

static inline void
mfc_enc_stream_buffer(const struct mfc_enc *e, const struct mfc_io *io)
{
	io->wr(io->ctx, MFC_R_E_STREAM_ADDR, e->stream_at);
	io->wr(io->ctx, MFC_R_E_STREAM_SIZE_OF, e->stream_bytes);
	io->wr(io->ctx, MFC_R_E_STREAM_OFFSET, 0);
}

/* the codec's own settings, HEVC; between those that are the same for both */
static inline void
mfc_enc_write_hevc(const struct mfc_enc_settings *s, const struct mfc_io *io)
{
	io->wr(io->ctx, MFC_R_E_PROFILE, s->tier << 16 | s->level << 8 | (s->ten ? MFC_ENC_MAIN10 : 0));        /* Main is 0; eight bits */
	/*
	 * The device tree's first value, less a second reference (2: half as fast) and P pictures written as B ones (13): blocks
	 * down to 8 x 8 (0), a key picture is an IDR one (3, 4: 2), the loop filter on, also across slices (9), layers' numbers
	 * may nest (14), strong smoothing (15), five candidates for motion (18 to 20). 30, 32 x 32 transforms, would halve the speed.
	 */
	io->wr(io->ctx, MFC_R_E_HEVC_OPTIONS, 0x8050D211);
	io->wr(io->ctx, MFC_R_E_HEVC_REFRESH, 0);
	io->wr(io->ctx, MFC_R_E_HEVC_LF_BETA, 0);
	io->wr(io->ctx, MFC_R_E_HEVC_LF_TC, 0);
	io->wr(io->ctx, MFC_R_E_HEVC_OPTIONS_2, 0);             /* nothing said of the light: of eight bits it is not, HLG needs no word */
}

static inline void
mfc_enc_write_settings(const struct mfc_enc_settings *s, const struct mfc_io *io)
{
	const bool high = s->profile == MFC_ENC_HIGH;

	io->wr(io->ctx, MFC_R_E_FRAME_INSERTION, 0);
	io->wr(io->ctx, MFC_R_E_ROI_ADDR, 0);
	io->wr(io->ctx, MFC_R_E_PARAM_CHANGE, 0);
	io->wr(io->ctx, MFC_R_E_PICTURE_TAG, 0);
	io->wr(io->ctx, MFC_R_E_METADATA_ADDR, 0);
	io->wr(io->ctx, MFC_R_E_METADATA_SIZE, 0);
	for (uint32_t i = 0; i < sizeof(mfc_enc_first) / sizeof(mfc_enc_first[0]); i++) {
		io->wr(io->ctx, mfc_enc_first[i].reg, mfc_enc_first[i].value);
	}
	io->wr(io->ctx, MFC_R_E_WIDTH, s->width);
	io->wr(io->ctx, MFC_R_E_HEIGHT, s->height);
	io->wr(io->ctx, MFC_R_E_CROP_OFFSET, 0);
	io->wr(io->ctx, MFC_R_E_SLICE_MODE, 0);                 /* a picture is one slice */
	io->wr(io->ctx, MFC_R_E_SLICE_SIZE_MB, 0);
	io->wr(io->ctx, MFC_R_E_SLICE_SIZE_BITS, 0);
	io->wr(io->ctx, MFC_R_E_IR_SIZE, 0);
	io->wr(io->ctx, MFC_R_E_ENC_OPTIONS, 0);                /* no picture is left out; the header by itself, not before the first one */
	io->wr(io->ctx, MFC_R_PIXEL_FORMAT, s->ten ? MFC_PIXELS_P010 : 0);      /* NV12, 8 bits */
	io->wr(io->ctx, MFC_R_E_PADDING, 0);
	/* the rate: kept picture by picture (bit 9) and inside one (bit 8), by the time that really passes (bit 20) */
	io->wr(io->ctx, MFC_R_E_RC_CONFIG, 0x4000 | 1u << 20 | 1u << 9 | 1u << 8 | 29);
	io->wr(io->ctx, MFC_R_E_RC_FRAME_RATE, 1000u << 16 | 1000 / s->fps);
	io->wr(io->ctx, MFC_R_E_RC_BIT_RATE, s->bitrate);
	io->wr(io->ctx, MFC_R_E_RC_MODE, s->constant ? 0 : 2);
	io->wr(io->ctx, MFC_R_E_VBV_SIZE, 0);
	/* a P picture leans on the one before; no B; key pictures when asked for */
	io->wr(io->ctx, MFC_R_E_GOP_CONFIG, 1u << 19 | (MFC_ENC_NEVER & 0xffff));
	io->wr(io->ctx, MFC_R_E_GOP_CONFIG2, MFC_ENC_NEVER >> 16);
	if (s->hevc) {
		mfc_enc_write_hevc(s, io);
	} else {
		io->wr(io->ctx, MFC_R_E_PROFILE, s->level << 8 | s->profile);
		/*
		 * CABAC (bit 0) outside baseline and 8 x 8 transforms (12, 13) in high; the loop filter on (1, 2: 0); progressive
		 * (3), closed groups (4), one reference (7); 26, in baseline: the header says that any baseline decoder can read
		 * this; 30: it says that no picture has to wait for its turn, so a decoder shows each at once.
		 */
		io->wr(io->ctx, MFC_R_E_H264_OPTIONS, (s->profile != MFC_ENC_BASELINE ? 1u : 0) | (high ? 3u << 12 : 0) |
		    (s->profile == MFC_ENC_BASELINE ? 1u << 26 : 0) | 1u << 30);
		io->wr(io->ctx, MFC_R_E_H264_LF_ALPHA, 0);
		io->wr(io->ctx, MFC_R_E_H264_LF_BETA, 0);
	}
	io->wr(io->ctx, MFC_R_E_RC_QP_BOUND, 50u << 8 | 8);
	io->wr(io->ctx, MFC_R_E_RC_QP_BOUND_PB, 50u << 24 | 8u << 16 | 50u << 8 | 8);
	io->wr(io->ctx, MFC_R_E_FIXED_QP, 32u << 16 | 30u << 8 | 29);
	if (!s->hevc) {
		io->wr(io->ctx, MFC_R_E_ASPECT_RATIO, 0);
		io->wr(io->ctx, MFC_R_E_EXTENDED_SAR, 0);
		io->wr(io->ctx, MFC_R_E_H264_REFRESH, 0);
		io->wr(io->ctx, MFC_R_E_H264_OPTIONS_2, 0);
	}
	io->wr(io->ctx, MFC_R_E_NUM_T_LAYER, 7u << 4);          /* no layers */
	for (uint32_t i = 0; i < 7; i++) {
		io->wr(io->ctx, MFC_R_E_LAYER_QP0 + 4 * i, 0);
		io->wr(io->ctx, MFC_R_E_LAYER_RATE0 + 4 * i, 0);
	}
	io->wr(io->ctx, MFC_R_E_SIGNAL_TYPE, 1u << 31 | s->full_range << 25 |
	    (s->primaries != 0 && s->transfer != 0 && s->matrix != 0 ? 1u << 24 | s->primaries << 16 | s->transfer << 8 | s->matrix : 0));
	if (!s->hevc) {
		io->wr(io->ctx, MFC_R_E_H264_FMO_GROUPS, 0);
	}
}

/*
 * An instance with these settings (mfc_enc_settle() said yes to them), its notes and stream buffer in [at, at +
 * mfc_enc_open_bytes()) of the block's memory. 0: the header's header_bytes are at the start of the stream buffer and
 * codec_bytes is set; EBADMSG (the firmware refuses), EINVAL (what it says of itself is not sane: only a close is left),
 * EIO (dead).
 */
static inline int
mfc_enc_open(struct mfc_enc *e, const struct mfc_io *io, const struct mfc_enc_settings *set, uint32_t at)
{
	const struct mfc_enc zero = { .state = MFC_E_CLOSED };
	const uint32_t across = (set->width + 15) / 16, down = (set->height + 15) / 16;
	uint32_t error = 0, plane;
	int r;

	if (e->state != MFC_E_CLOSED) {
		return e->state == MFC_E_DEAD ? EIO : EBUSY;
	}
	if ((at & 4095) != 0 || at == 0) {
		return EINVAL;
	}
	*e = zero;
	e->set = *set;
	e->stream_at = at + MFC_ENC_CONTEXT;
	e->stream_bytes = mfc_enc_stream_bytes(set);
	io->clear(io->ctx, at, MFC_ENC_CONTEXT);
	io->wr(io->ctx, MFC_R_CODEC_CONTROL, io->rd(io->ctx, MFC_R_CODEC_CONTROL) & ~(7u << 1));
	io->wr(io->ctx, MFC_R_CODEC_TYPE, (set->hevc ? MFC_FW_CODEC_HEVC_ENC : MFC_FW_CODEC_H264_ENC) | MFC_FW_CLEAR_CONTEXT);
	io->wr(io->ctx, MFC_R_CONTEXT_MEM_ADDR, at);
	io->wr(io->ctx, MFC_R_CONTEXT_MEM_SIZE, set->hevc ? MFC_ENC_CONTEXT_HEVC : MFC_ENC_CONTEXT);
	if ((r = mfc_enc_expect(e, io, MFC_H2R_OPEN_INSTANCE, MFC_R2H_OPEN_INSTANCE, &error)) != 0) {
		return r;
	}
	e->inst = io->rd(io->ctx, MFC_R_RET_INSTANCE_ID);
	e->state = MFC_E_HEADER;
	mfc_enc_stream_buffer(e, io);
	io->wr(io->ctx, MFC_R_E_STRIDE_FIRST, set->y_stride);
	io->wr(io->ctx, MFC_R_E_STRIDE_SECOND, set->uv_stride);
	mfc_enc_write_settings(set, io);
	io->wr(io->ctx, MFC_R_INSTANCE_ID, e->inst);
	if ((r = mfc_enc_expect(e, io, MFC_H2R_SEQ_HEADER, MFC_R2H_SEQ_DONE, &error)) != 0) {
		return r;
	}
	e->header_bytes = io->rd(io->ctx, MFC_R_E_STREAM_SIZE);
	e->dpb = io->rd(io->ctx, MFC_R_E_NUM_DPB);
	e->scratch = io->rd(io->ctx, MFC_R_E_MIN_SCRATCH);
	if (e->header_bytes < 8 || e->header_bytes > 1024 || e->dpb == 0 || e->dpb > MFC_ENC_DPB_MAX || e->scratch > MFC_ENC_SCRATCH_MAX) {
		return EINVAL;
	}
	/* the firmware's own copies of the pictures, and what it notes of their motion */
	plane = (uint32_t)(MFC_ROUND_UP(set->width, 64) * MFC_ROUND_UP(set->height, 32));
	e->luma = plane + 64;
	e->chroma = plane / 2 + 64;
	e->me = (uint32_t)MFC_ROUND_UP((across + 3) * (down + 3) * 8 + (across * down + 63) / 64 * 32 + (down * 64 + 2304) * (across + 7) / 8, 256);
	if (set->hevc) {        /* counted in blocks of 32 x 32 */
		const uint32_t wide = (set->width + 31) / 32, high = (set->height + 31) / 32;

		e->me = (uint32_t)MFC_ROUND_UP((wide + 3) * (high + 3) * 32 + (high * 128 + 2304) * (wide + 3) / 4, 256);
		if (set->ten) {         /* the two bits beside the eight, a quarter of a byte each; and as much for the chroma as for the luma */
			plane += (uint32_t)MFC_ROUND_UP(wide * 8, 16) * high * 32;
			e->luma = e->chroma = plane + 64;
		}
	}
	e->scratch = (uint32_t)MFC_ROUND_UP(e->scratch, 256);
	e->codec_bytes = e->scratch + e->dpb * (e->luma + e->chroma + e->me);
	return 0;
}

/* The firmware's buffers in [at, at + codec_bytes). 0; EBADMSG; EIO (dead); ENXIO (no header yet). */
static inline int
mfc_enc_buffers(struct mfc_enc *e, const struct mfc_io *io, uint32_t at)
{
	uint32_t error = 0;
	int r;

	if (e->state != MFC_E_HEADER || e->codec_bytes == 0) {
		return e->state == MFC_E_DEAD ? EIO : ENXIO;
	}
	if ((at & 4095) != 0 || at == 0) {
		return EINVAL;
	}
	io->wr(io->ctx, MFC_R_E_SCRATCH_ADDR, at);
	io->wr(io->ctx, MFC_R_E_SCRATCH_SIZE, e->scratch);
	at += e->scratch;
	for (uint32_t i = 0; i < e->dpb; i++, at += e->luma) {
		io->wr(io->ctx, MFC_R_E_LUMA_DPB + 4 * i, at);
	}
	for (uint32_t i = 0; i < e->dpb; i++, at += e->chroma) {
		io->wr(io->ctx, MFC_R_E_CHROMA_DPB + 4 * i, at);
	}
	for (uint32_t i = 0; i < e->dpb; i++, at += e->me) {
		io->wr(io->ctx, MFC_R_E_ME_BUFFER + 4 * i, at);
	}
	io->wr(io->ctx, MFC_R_E_TMV_BUFFER0, at);               /* neither codec has one: nothing is written there */
	io->wr(io->ctx, MFC_R_E_TMV_BUFFER1, at);
	io->wr(io->ctx, MFC_R_INSTANCE_ID, e->inst);
	if ((r = mfc_enc_expect(e, io, MFC_H2R_INIT_BUFFERS, MFC_R2H_INIT_BUFFERS, &error)) != 0) {
		return r;
	}
	e->state = MFC_E_RUNNING;
	return 0;
}

/*
 * One picture, its planes at y and uv (256-byte aligned; every row the 16 x 16 blocks touch can be read there), `ms` after
 * the one before, at `bitrate` from here on when that is not 0. 0 with *r set. EBADMSG (the firmware refuses it), EFBIG (its
 * bytes do not fit the stream buffer), EPROTO (it answers, and the bytes are none or another picture's): the session is not
 * to go on after these, the next picture would lean on one nobody has. EIO: dead.
 */
static inline int
mfc_enc_frame(struct mfc_enc *e, const struct mfc_io *io, uint32_t y, uint32_t uv, uint32_t flags, uint32_t ms, uint32_t bitrate,
    struct mfc_enc_result *r)
{
	uint32_t error = 0;
	int f;

	r->bytes = r->type = r->error_code = 0;
	if (e->state != MFC_E_RUNNING) {
		return e->state == MFC_E_DEAD ? EIO : ENXIO;
	}
	if (y == 0 || uv == 0 || ((y | uv) & 0xff) != 0 || y == uv) {
		return EINVAL;
	}
	if (bitrate != 0) {
		bitrate = bitrate < MFC_ENC_RATE_MIN ? MFC_ENC_RATE_MIN : bitrate > MFC_ENC_RATE_MAX ? MFC_ENC_RATE_MAX : bitrate;
	}
	if (bitrate != 0 && bitrate != e->set.bitrate) {
		e->set.bitrate = bitrate;
		io->wr(io->ctx, MFC_R_E_RC_BIT_RATE, bitrate);
		io->wr(io->ctx, MFC_R_E_PARAM_CHANGE, 1u << 2);
	} else {
		io->wr(io->ctx, MFC_R_E_PARAM_CHANGE, 0);
	}
	io->wr(io->ctx, MFC_R_E_SOURCE_FIRST, y);
	io->wr(io->ctx, MFC_R_E_SOURCE_SECOND, uv);
	io->wr(io->ctx, MFC_R_E_SOURCE_THIRD, 0);
	mfc_enc_stream_buffer(e, io);
	io->wr(io->ctx, MFC_R_E_FRAME_INSERTION, (flags & MFC_ENC_KEY) != 0 || e->n_in == 0 ? 1 : 0);
	io->wr(io->ctx, MFC_R_E_PICTURE_TAG, e->n_in);
	io->wr(io->ctx, MFC_R_E_SLICE_MODE, 0);
	io->wr(io->ctx, MFC_R_E_TIME_DELTA, ms == 0 ? 1000 / e->set.fps : ms > 1000 ? 1000 : ms);
	io->wr(io->ctx, MFC_R_INSTANCE_ID, e->inst);
	f = mfc_enc_expect(e, io, MFC_H2R_NAL_START, MFC_R2H_FRAME_DONE, &error);
	r->error_code = error;
	if (f != 0) {
		e->n_errors++;
		return f;
	}
	r->bytes = io->rd(io->ctx, MFC_R_E_STREAM_SIZE);
	r->type = io->rd(io->ctx, MFC_R_E_SLICE_TYPE);
	if (r->bytes < 5 || r->bytes > e->stream_bytes || io->rd(io->ctx, MFC_R_E_ENCODED_SOURCE) != y) {
		e->n_errors++;
		return EPROTO;
	}
	e->n_in++;
	return 0;
}

/* 0: the instance is closed and its memory the driver's again; EIO: it may still be written to. */
static inline int
mfc_enc_close(struct mfc_enc *e, const struct mfc_io *io)
{
	uint32_t error = 0;

	if (e->state == MFC_E_CLOSED) {
		return 0;
	}
	if (e->state == MFC_E_DEAD) {
		return EIO;
	}
	io->wr(io->ctx, MFC_R_INSTANCE_ID, e->inst);
	if (mfc_enc_expect(e, io, MFC_H2R_CLOSE_INSTANCE, MFC_R2H_CLOSE_INSTANCE, &error) != 0) {
		e->state = MFC_E_DEAD;
		return EIO;
	}
	e->state = MFC_E_CLOSED;
	return 0;
}

/* The kind of the first slice in Annex B bytes: 5 a key picture (H.264: IDR; HEVC: IDR, BLA, CRA), 1 any other, 0 no slice at all. */
static inline uint32_t
mfc_enc_slice_of(const uint8_t *stream, uint32_t bytes, bool hevc)
{
	for (uint32_t i = 0; i + 3 < bytes; i++) {
		if (stream[i] == 0 && stream[i + 1] == 0 && stream[i + 2] == 1) {
			const uint32_t type = hevc ? stream[i + 3] >> 1 & 63 : stream[i + 3] & 31;

			if (hevc && type < 32) {
				return type >= 16 && type <= 21 ? 5 : 1;
			}
			if (!hevc && type >= 1 && type <= 5) {
				return type;
			}
			i += 3;
		}
	}
	return 0;
}
#endif
