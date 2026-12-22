// SPDX-License-Identifier: MIT-0
/*
 * drivers/media/mfc/hakios.mfc_stream.h: what a video stream says about itself before the Exynos video codec block (MFC)
 * is asked to decode it: its H.264 or HEVC sequence parameter set read on the processor, the memory a session for it
 * needs, and a verdict (take it, or leave it to VideoToolbox's software decoder, with the reason). Plain C with no
 * allocation and no I/O, so that tools/mfc-stream-test.sh runs it on a computer against recorded parameter sets and
 * mutated ones; the iOS 27 fork's bsd/dev/starlte_mfc.c includes it (profiles/ios-27.copy).
 *
 * Why read the stream here when the block's firmware parses it too: a session costs the block's memory and a firmware
 * instance, and the firmware only reports a stream it cannot take after both are spent. With this, a stream the driver
 * will not take (10 bits a sample, not 4:2:0, larger than the block's memory holds) is refused when the session is
 * created, before the hardware is touched, and VideoToolbox goes on to its software decoder at once.
 *
 * The stream is the client's and untrusted: every read is bounded, every number is checked before it is used in
 * arithmetic, and a parameter set that ends early or carries a value outside the standard's range is an error (EINVAL),
 * never a guess. The syntax is the standards' (ITU-T H.264 7.3.2.1.1, H.265 7.3.2.2 and 7.3.3), read from the
 * specifications; no decoder's code was used.
 */
#ifndef HAKIOS_MFC_STREAM_H
#define HAKIOS_MFC_STREAM_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifndef EINVAL
#define MFC_STREAM_EINVAL       22
#else
#define MFC_STREAM_EINVAL       EINVAL
#endif
#ifndef ENOENT
#define MFC_STREAM_ENOENT       2
#else
#define MFC_STREAM_ENOENT       ENOENT
#endif

#define MFC_STREAM_H264         0
#define MFC_STREAM_HEVC         1

#define MFC_STREAM_MAX_SIDE     4096u           /* the most pixels a side the driver takes (hakios.exynos_mfc.c's limit) */

struct mfc_stream_info {
	uint32_t codec;                 /* MFC_STREAM_H264 or MFC_STREAM_HEVC */
	uint32_t profile, level;        /* profile_idc and level_idc (HEVC: general_profile_idc, general_level_idc) */
	uint32_t width, height;         /* coded, in luma samples */
	uint32_t shown_width, shown_height;     /* after the crop (H.264) or conformance window (HEVC) */
	uint32_t crop_left, crop_top;   /* in luma samples */
	uint32_t depth_luma, depth_chroma;      /* bits a sample */
	uint32_t chroma;                /* chroma_format_idc: 0 monochrome, 1 4:2:0, 2 4:2:2, 3 4:4:4 */
	uint32_t interlaced;            /* H.264: fields or MBAFF may follow (frame_mbs_only_flag 0) */
	uint32_t dpb;                   /* the most frames the decoder must hold for this stream */
};

/* why a stream is left to the software decoder; 0 is "the block takes it" */
enum mfc_verdict {
	MFC_TAKE = 0,
	MFC_LEAVE_DEPTH,                /* more than 8 bits a sample: the block's frames here are NV12, 8 bits */
	MFC_LEAVE_CHROMA,               /* not 4:2:0 */
	MFC_LEAVE_SIZE,                 /* a side over MFC_STREAM_MAX_SIDE, or smaller than a macroblock */
	MFC_LEAVE_MEMORY,               /* a session for it does not fit the block's memory */
	MFC_LEAVE_CROP,                 /* frames in the client's surfaces: the picture does not start at the frame's first sample */
	MFC_LEAVE_FIELDS,               /* frames in the client's surfaces: fields may follow, which no phone run has decoded */
	MFC_LEAVE_FRAMES,               /* frames in the client's surfaces: more of XNU's memory than a session's frames may take */
};

/* ---- bits of a NAL unit's payload, with the emulation prevention bytes (00 00 03) taken out as they are met ---- */

struct mfc_bits {
	const uint8_t *p;
	size_t bytes, at;               /* at: the next byte */
	uint32_t zeros;                 /* zero bytes just before `at` */
	uint32_t have;                  /* bits left of `cur` */
	uint8_t cur;
	bool bad;                       /* read past the end, or a value out of range: every later read answers 0 */
};

static inline void
mfc_bits_init(struct mfc_bits *b, const uint8_t *p, size_t bytes)
{
	b->p = p;
	b->bytes = bytes;
	b->at = 0;
	b->zeros = 0;
	b->have = 0;
	b->cur = 0;
	b->bad = false;
}

static inline uint32_t
mfc_bit(struct mfc_bits *b)
{
	if (b->bad) {
		return 0;
	}
	if (b->have == 0) {
		if (b->at < b->bytes && b->zeros >= 2 && b->p[b->at] == 3) {
			b->at++;                /* the emulation prevention byte */
			b->zeros = 0;
		}
		if (b->at >= b->bytes) {
			b->bad = true;
			return 0;
		}
		b->cur = b->p[b->at++];
		b->zeros = b->cur == 0 ? b->zeros + 1 : 0;
		b->have = 8;
	}
	b->have--;
	return (b->cur >> b->have) & 1u;
}

/* n bits, n at most 32 */
static inline uint32_t
mfc_u(struct mfc_bits *b, uint32_t n)
{
	uint32_t v = 0;

	for (uint32_t i = 0; i < n && !b->bad; i++) {
		v = (v << 1) | mfc_bit(b);
	}
	return b->bad ? 0 : v;
}

static inline void
mfc_skip(struct mfc_bits *b, uint32_t n)
{
	for (uint32_t i = 0; i < n && !b->bad; i++) {
		(void)mfc_bit(b);
	}
}

/* ue(v): an Exp-Golomb code of at most 32 leading zeros is the standards' longest; here at most 31, so the value fits */
static inline uint32_t
mfc_ue(struct mfc_bits *b)
{
	uint32_t zeros = 0;

	while (!b->bad && mfc_bit(b) == 0) {
		if (++zeros > 31) {
			b->bad = true;
		}
	}
	if (b->bad) {
		return 0;
	}
	return (uint32_t)((1ull << zeros) - 1 + mfc_u(b, zeros));
}

static inline int32_t
mfc_se(struct mfc_bits *b)
{
	uint32_t k = mfc_ue(b);

	return (k & 1) ? (int32_t)((k + 1) / 2) : -(int32_t)(k / 2);
}

/* a ue(v) that must be at most `most`: more is a broken stream */
static inline uint32_t
mfc_ue_most(struct mfc_bits *b, uint32_t most)
{
	uint32_t v = mfc_ue(b);

	if (v > most) {
		b->bad = true;
		return 0;
	}
	return v;
}

/* ---- H.264 ---- */

/* 7.3.2.1.1.1: a scaling list's values are not needed, only its length in the stream */
static inline void
mfc_h264_skip_scaling_list(struct mfc_bits *b, uint32_t size)
{
	int32_t last = 8, next = 8;

	for (uint32_t i = 0; i < size && !b->bad; i++) {
		if (next != 0) {
			int32_t delta = mfc_se(b);

			if (delta < -128 || delta > 127) {
				b->bad = true;
				return;
			}
			next = (last + delta + 256) % 256;
		}
		last = next == 0 ? last : next;
	}
}

/* Table A-1's MaxDpbMbs for a level_idc (level 1b is told from 1.1 by a constraint flag; both are far below any limit here) */
static inline uint32_t
mfc_h264_max_dpb_mbs(uint32_t level)
{
	static const struct { uint8_t level; uint32_t mbs; } table[] = {
		{ 10, 396 }, { 11, 900 }, { 12, 2376 }, { 13, 2376 }, { 20, 2376 }, { 21, 4752 }, { 22, 8100 }, { 30, 8100 },
		{ 31, 18000 }, { 32, 20480 }, { 40, 32768 }, { 41, 32768 }, { 42, 34816 }, { 50, 110400 }, { 51, 184320 },
		{ 52, 184320 }, { 60, 696320 }, { 61, 696320 }, { 62, 696320 },
	};

	for (size_t i = 0; i < sizeof(table) / sizeof(table[0]); i++) {
		if (level <= table[i].level) {
			return table[i].mbs;
		}
	}
	return 696320;
}

/* E.1.2 hrd_parameters(): stepped over */
static inline void
mfc_h264_skip_hrd(struct mfc_bits *b)
{
	uint32_t count = mfc_ue_most(b, 31) + 1;        /* cpb_cnt_minus1 */

	mfc_skip(b, 8);                 /* bit_rate_scale, cpb_size_scale */
	for (uint32_t i = 0; i < count && !b->bad; i++) {
		(void)mfc_ue(b);                /* bit_rate_value_minus1 */
		(void)mfc_ue(b);                /* cpb_size_value_minus1 */
		mfc_skip(b, 1);                 /* cbr_flag */
	}
	mfc_skip(b, 20);                /* four lengths of 5 bits */
}

/*
 * E.1.1 vui_parameters(), for the one number of it that matters here: max_dec_frame_buffering, the frames the encoder
 * says a decoder must hold (usually far fewer than the level allows). True and *held when the stream states it.
 */
static inline bool
mfc_h264_vui_held(struct mfc_bits *b, uint32_t *held)
{
	uint32_t nal_hrd, vcl_hrd;

	if (mfc_u(b, 1)) {              /* aspect_ratio_info_present_flag */
		if (mfc_u(b, 8) == 255) {       /* aspect_ratio_idc: Extended_SAR */
			mfc_skip(b, 32);
		}
	}
	if (mfc_u(b, 1)) {              /* overscan_info_present_flag */
		mfc_skip(b, 1);
	}
	if (mfc_u(b, 1)) {              /* video_signal_type_present_flag */
		mfc_skip(b, 4);                 /* video_format, video_full_range_flag */
		if (mfc_u(b, 1)) {              /* colour_description_present_flag */
			mfc_skip(b, 24);
		}
	}
	if (mfc_u(b, 1)) {              /* chroma_loc_info_present_flag */
		(void)mfc_ue_most(b, 5);
		(void)mfc_ue_most(b, 5);
	}
	if (mfc_u(b, 1)) {              /* timing_info_present_flag */
		mfc_skip(b, 65);                /* num_units_in_tick, time_scale, fixed_frame_rate_flag */
	}
	nal_hrd = mfc_u(b, 1);
	if (nal_hrd) {
		mfc_h264_skip_hrd(b);
	}
	vcl_hrd = mfc_u(b, 1);
	if (vcl_hrd) {
		mfc_h264_skip_hrd(b);
	}
	if (nal_hrd || vcl_hrd) {
		mfc_skip(b, 1);                 /* low_delay_hrd_flag */
	}
	mfc_skip(b, 1);                 /* pic_struct_present_flag */
	if (!mfc_u(b, 1)) {             /* bitstream_restriction_flag */
		return false;
	}
	mfc_skip(b, 1);                 /* motion_vectors_over_pic_boundaries_flag */
	(void)mfc_ue_most(b, 16);       /* max_bytes_per_pic_denom */
	(void)mfc_ue_most(b, 16);       /* max_bits_per_mb_denom */
	(void)mfc_ue_most(b, 16);       /* log2_max_mv_length_horizontal */
	(void)mfc_ue_most(b, 16);       /* log2_max_mv_length_vertical */
	(void)mfc_ue_most(b, 16);       /* max_num_reorder_frames */
	*held = mfc_ue_most(b, 16);     /* max_dec_frame_buffering */
	return !b->bad;
}

/*
 * An H.264 sequence parameter set: `nal` starts at the NAL unit's header byte (nal_unit_type 7), `bytes` is the unit's
 * length without any start code. 0 and *out, or MFC_STREAM_EINVAL.
 */
static inline int
mfc_h264_sps(const uint8_t *nal, size_t bytes, struct mfc_stream_info *out)
{
	struct mfc_bits b;
	uint32_t profile, level, chroma = 1, depth_luma = 8, depth_chroma = 8, poc_type, refs, mbs_wide, map_high, frame_only;
	uint32_t crop_l = 0, crop_r = 0, crop_t = 0, crop_b = 0, unit_x, unit_y, width, height, dpb, held = 0;
	bool stated = false;

	if (nal == NULL || out == NULL || bytes < 4 || (nal[0] & 0x80) != 0 || (nal[0] & 0x1f) != 7) {
		return MFC_STREAM_EINVAL;
	}
	mfc_bits_init(&b, nal + 1, bytes - 1);
	profile = mfc_u(&b, 8);
	mfc_skip(&b, 8);                /* constraint_set flags and reserved_zero_2bits */
	level = mfc_u(&b, 8);
	(void)mfc_ue_most(&b, 31);      /* seq_parameter_set_id */
	if (profile == 100 || profile == 110 || profile == 122 || profile == 244 || profile == 44 || profile == 83 ||
	    profile == 86 || profile == 118 || profile == 128 || profile == 138 || profile == 139 || profile == 134 ||
	    profile == 135) {
		chroma = mfc_ue_most(&b, 3);
		if (chroma == 3) {
			mfc_skip(&b, 1);        /* separate_colour_plane_flag */
		}
		depth_luma = 8 + mfc_ue_most(&b, 6);
		depth_chroma = 8 + mfc_ue_most(&b, 6);
		mfc_skip(&b, 1);                /* qpprime_y_zero_transform_bypass_flag */
		if (mfc_u(&b, 1)) {             /* seq_scaling_matrix_present_flag */
			uint32_t lists = chroma != 3 ? 8 : 12;

			for (uint32_t i = 0; i < lists && !b.bad; i++) {
				if (mfc_u(&b, 1)) {
					mfc_h264_skip_scaling_list(&b, i < 6 ? 16 : 64);
				}
			}
		}
	}
	(void)mfc_ue_most(&b, 12);      /* log2_max_frame_num_minus4 */
	poc_type = mfc_ue_most(&b, 2);
	if (poc_type == 0) {
		(void)mfc_ue_most(&b, 12);      /* log2_max_pic_order_cnt_lsb_minus4 */
	} else if (poc_type == 1) {
		uint32_t cycle;

		mfc_skip(&b, 1);                /* delta_pic_order_always_zero_flag */
		(void)mfc_se(&b);               /* offset_for_non_ref_pic */
		(void)mfc_se(&b);               /* offset_for_top_to_bottom_field */
		cycle = mfc_ue_most(&b, 255);
		for (uint32_t i = 0; i < cycle && !b.bad; i++) {
			(void)mfc_se(&b);
		}
	}
	refs = mfc_ue_most(&b, 16);     /* max_num_ref_frames */
	mfc_skip(&b, 1);                /* gaps_in_frame_num_value_allowed_flag */
	mbs_wide = mfc_ue_most(&b, 4095) + 1;
	map_high = mfc_ue_most(&b, 4095) + 1;
	frame_only = mfc_u(&b, 1);
	if (!frame_only) {
		mfc_skip(&b, 1);                /* mb_adaptive_frame_field_flag */
	}
	mfc_skip(&b, 1);                /* direct_8x8_inference_flag */
	if (mfc_u(&b, 1)) {             /* frame_cropping_flag */
		crop_l = mfc_ue_most(&b, 65535);
		crop_r = mfc_ue_most(&b, 65535);
		crop_t = mfc_ue_most(&b, 65535);
		crop_b = mfc_ue_most(&b, 65535);
	}
	if (mfc_u(&b, 1)) {             /* vui_parameters_present_flag */
		stated = mfc_h264_vui_held(&b, &held);
	}
	if (b.bad) {
		return MFC_STREAM_EINVAL;
	}
	width = mbs_wide * 16;
	height = (2 - frame_only) * map_high * 16;
	/* 7.4.2.1.1: the crop's units are chroma samples across, and chroma rows times fields down */
	unit_x = (chroma == 1 || chroma == 2) ? 2 : 1;
	unit_y = (chroma == 1 ? 2 : 1) * (2 - frame_only);
	if ((uint64_t)(crop_l + crop_r) * unit_x >= width || (uint64_t)(crop_t + crop_b) * unit_y >= height) {
		return MFC_STREAM_EINVAL;       /* a crop that leaves no picture */
	}
	/*
	 * The frames held: what the stream states (E.2.1 max_dec_frame_buffering), else what its level allows (A.3.1:
	 * MaxDpbMbs over the frame's macroblocks, at most 16); never fewer than the references, never none.
	 */
	if (stated) {
		dpb = held;
	} else {
		dpb = mfc_h264_max_dpb_mbs(level) / (mbs_wide * (2 - frame_only) * map_high);
		dpb = dpb > 16 ? 16 : dpb;
	}
	dpb = dpb < refs ? refs : dpb;
	dpb = dpb == 0 ? 1 : dpb;
	out->codec = MFC_STREAM_H264;
	out->profile = profile;
	out->level = level;
	out->width = width;
	out->height = height;
	out->crop_left = crop_l * unit_x;
	out->crop_top = crop_t * unit_y;
	out->shown_width = width - (crop_l + crop_r) * unit_x;
	out->shown_height = height - (crop_t + crop_b) * unit_y;
	out->depth_luma = depth_luma;
	out->depth_chroma = depth_chroma;
	out->chroma = chroma;
	out->interlaced = !frame_only;
	out->dpb = dpb;
	return 0;
}

/* ---- HEVC ---- */

/* 7.3.3 profile_tier_level(1, max_sub_layers_minus1): the general profile and level are kept, the rest is stepped over */
static inline void
mfc_hevc_profile_tier_level(struct mfc_bits *b, uint32_t max_sub_layers_minus1, uint32_t *profile, uint32_t *level)
{
	uint32_t profile_present[8] = { 0 }, level_present[8] = { 0 };

	mfc_skip(b, 3);                 /* general_profile_space, general_tier_flag */
	*profile = mfc_u(b, 5);
	mfc_skip(b, 32);                /* general_profile_compatibility_flag[32] */
	mfc_skip(b, 48);                /* four source flags, 43 reserved bits, general_inbld_flag or a reserved bit */
	*level = mfc_u(b, 8);
	for (uint32_t i = 0; i < max_sub_layers_minus1; i++) {
		profile_present[i] = mfc_u(b, 1);
		level_present[i] = mfc_u(b, 1);
	}
	if (max_sub_layers_minus1 > 0) {
		mfc_skip(b, 2 * (8 - max_sub_layers_minus1));   /* reserved_zero_2bits */
	}
	for (uint32_t i = 0; i < max_sub_layers_minus1; i++) {
		if (profile_present[i]) {
			mfc_skip(b, 88);
		}
		if (level_present[i]) {
			mfc_skip(b, 8);
		}
	}
}

/*
 * An HEVC sequence parameter set: `nal` starts at the NAL unit's two header bytes (nal_unit_type 33), `bytes` is the
 * unit's length without any start code. 0 and *out, or MFC_STREAM_EINVAL.
 */
static inline int
mfc_hevc_sps(const uint8_t *nal, size_t bytes, struct mfc_stream_info *out)
{
	struct mfc_bits b;
	uint32_t max_sub, profile = 0, level = 0, chroma, width, height, depth_luma, depth_chroma, dpb = 0;
	uint32_t win_l = 0, win_r = 0, win_t = 0, win_b = 0, unit_x, unit_y, ordering;

	if (nal == NULL || out == NULL || bytes < 6 || (nal[0] & 0x80) != 0 || ((nal[0] >> 1) & 0x3f) != 33) {
		return MFC_STREAM_EINVAL;
	}
	mfc_bits_init(&b, nal + 2, bytes - 2);
	mfc_skip(&b, 4);                /* sps_video_parameter_set_id */
	max_sub = mfc_u(&b, 3);         /* sps_max_sub_layers_minus1 */
	if (max_sub > 6) {
		return MFC_STREAM_EINVAL;
	}
	mfc_skip(&b, 1);                /* sps_temporal_id_nesting_flag */
	mfc_hevc_profile_tier_level(&b, max_sub, &profile, &level);
	(void)mfc_ue_most(&b, 15);      /* sps_seq_parameter_set_id */
	chroma = mfc_ue_most(&b, 3);
	if (chroma == 3) {
		mfc_skip(&b, 1);                /* separate_colour_plane_flag */
	}
	width = mfc_ue_most(&b, 65535);
	height = mfc_ue_most(&b, 65535);
	if (mfc_u(&b, 1)) {             /* conformance_window_flag */
		win_l = mfc_ue_most(&b, 65535);
		win_r = mfc_ue_most(&b, 65535);
		win_t = mfc_ue_most(&b, 65535);
		win_b = mfc_ue_most(&b, 65535);
	}
	depth_luma = 8 + mfc_ue_most(&b, 8);
	depth_chroma = 8 + mfc_ue_most(&b, 8);
	(void)mfc_ue_most(&b, 12);      /* log2_max_pic_order_cnt_lsb_minus4 */
	ordering = mfc_u(&b, 1);        /* sps_sub_layer_ordering_info_present_flag */
	for (uint32_t i = ordering ? 0 : max_sub; i <= max_sub && !b.bad; i++) {
		dpb = mfc_ue_most(&b, 15) + 1;  /* sps_max_dec_pic_buffering_minus1: the highest sub-layer's is the last read */
		(void)mfc_ue(&b);               /* sps_max_num_reorder_pics */
		(void)mfc_ue(&b);               /* sps_max_latency_increase_plus1 */
	}
	if (b.bad || width < 8 || height < 8 || ((width | height) & 7) != 0) {
		return MFC_STREAM_EINVAL;       /* 7.4.3.2.1: whole coding blocks, and the smallest is 8 samples */
	}
	unit_x = (chroma == 1 || chroma == 2) ? 2 : 1;
	unit_y = chroma == 1 ? 2 : 1;
	if ((uint64_t)(win_l + win_r) * unit_x >= width || (uint64_t)(win_t + win_b) * unit_y >= height) {
		return MFC_STREAM_EINVAL;
	}
	out->codec = MFC_STREAM_HEVC;
	out->profile = profile;
	out->level = level;
	out->width = width;
	out->height = height;
	out->crop_left = win_l * unit_x;
	out->crop_top = win_t * unit_y;
	out->shown_width = width - (win_l + win_r) * unit_x;
	out->shown_height = height - (win_t + win_b) * unit_y;
	out->depth_luma = depth_luma;
	out->depth_chroma = depth_chroma;
	out->chroma = chroma;
	out->interlaced = 0;
	out->dpb = dpb;
	return 0;
}

/* ---- a stream's header ---- */

/*
 * The next NAL unit of an Annex B buffer (start codes 00 00 01, any number of zero bytes before them): from *at on;
 * *nal and *nal_bytes are the unit without its start code and without the zero bytes that trail it; *at moves past it.
 * False when there is no further unit.
 */
static inline bool
mfc_annexb_next(const uint8_t *buf, size_t bytes, size_t *at, const uint8_t **nal, size_t *nal_bytes)
{
	size_t i = *at, start, end;

	for (;; i++) {
		if (i + 3 > bytes) {
			return false;
		}
		if (buf[i] == 0 && buf[i + 1] == 0 && buf[i + 2] == 1) {
			break;
		}
	}
	start = i + 3;
	for (end = start; end + 3 <= bytes; end++) {
		if (buf[end] == 0 && buf[end + 1] == 0 && buf[end + 2] == 1) {
			break;
		}
	}
	if (end + 3 > bytes) {
		end = bytes;
	}
	*at = end;
	while (end > start && buf[end - 1] == 0) {
		end--;                  /* trailing_zero_8bits, and the next start code's leading zeros */
	}
	*nal = buf + start;
	*nal_bytes = end - start;
	return true;
}

/*
 * The first sequence parameter set of an Annex B header (what a client gives the driver when it opens a session):
 * 0 and *out, MFC_STREAM_ENOENT when the header carries none, MFC_STREAM_EINVAL when the one it carries is broken.
 */
static inline int
mfc_stream_probe(uint32_t codec, const uint8_t *annexb, size_t bytes, struct mfc_stream_info *out)
{
	const uint8_t *nal;
	size_t at = 0, nal_bytes;

	if (annexb == NULL || out == NULL || (codec != MFC_STREAM_H264 && codec != MFC_STREAM_HEVC)) {
		return MFC_STREAM_EINVAL;
	}
	while (mfc_annexb_next(annexb, bytes, &at, &nal, &nal_bytes)) {
		if (nal_bytes == 0) {
			continue;
		}
		if (codec == MFC_STREAM_H264 && (nal[0] & 0x1f) == 7) {
			return mfc_h264_sps(nal, nal_bytes, out);
		}
		if (codec == MFC_STREAM_HEVC && ((nal[0] >> 1) & 0x3f) == 33) {
			return mfc_hevc_sps(nal, nal_bytes, out);
		}
	}
	return MFC_STREAM_ENOENT;
}

/* ---- the memory a session needs, and the verdict ---- */

#define MFC_ROUND_UP(x, a)      (((x) + (uint64_t)(a) - 1) & ~((uint64_t)(a) - 1))

#define MFC_SESSION_CONTEXT     (2u << 20)      /* the firmware's instance context for H.264 and HEVC */
#define MFC_SESSION_EXTRA_DPB   3u              /* frames beyond the stream's own: one being decoded, two with the client */
#define MFC_SESSION_MAX_DPB     32u             /* the frame-buffer registers there are */

/*
 * One decoded frame's two NV12 planes as the block lays them out (the sizes hakios.exynos_mfc.c gives it, which every
 * frame of the 16.5 line's phone runs was decoded with): rows of 16-pixel-aligned width, H.264's luma rows aligned to
 * 32, 16 more chroma rows, each plane rounded up to 256 bytes. The firmware may ask for more (D_MIN_*_PLANE); a driver
 * takes the larger. Width and height at most 65535 (the parsers' limit): nothing here wraps.
 */
static inline void
mfc_frame_planes(uint32_t codec, uint32_t width, uint32_t height, uint64_t *stride, uint64_t *plane0, uint64_t *plane1)
{
	uint64_t s = MFC_ROUND_UP(width, 16), rows = MFC_ROUND_UP(height, 16);

	*stride = s;
	*plane0 = MFC_ROUND_UP(s * (codec == MFC_STREAM_H264 ? MFC_ROUND_UP(rows, 32) : rows), 256);
	*plane1 = MFC_ROUND_UP(s * (rows / 2 + 16), 256);
}

/* one motion-vector buffer (one for each frame held), as the Samsung BSP sizes them for the v10 block */
static inline uint64_t
mfc_mv_bytes(uint32_t codec, uint32_t width, uint32_t height)
{
	uint64_t w = width, h = height, bytes;

	if (codec == MFC_STREAM_HEVC) {
		bytes = ((w + 63) / 64) * ((h + 63) / 64) * 256 + 512;
	} else {
		bytes = ((w + 15) / 16) * ((((h + 15) / 16 + 1) / 2) * 2) * 64 + 1024;
	}
	return MFC_ROUND_UP(bytes, 16);
}

/* the frames a session is given: the stream's own and MFC_SESSION_EXTRA_DPB, at most MFC_SESSION_MAX_DPB */
static inline uint32_t
mfc_session_frames(const struct mfc_stream_info *s)
{
	uint32_t frames = s->dpb + MFC_SESSION_EXTRA_DPB;

	return frames > MFC_SESSION_MAX_DPB ? MFC_SESSION_MAX_DPB : frames;
}

/*
 * The bytes of the block's memory a session for this stream needs when its frames are the driver's own (copied out to
 * the client): the instance context, the stream buffer (`cpb` bytes), the frames, a motion-vector buffer for each, and
 * the firmware's scratch, which only the firmware knows (D_MIN_SCRATCH): `scratch` is the caller's allowance for it.
 * Each piece is page aligned, as the driver's allocator places them.
 */
static inline uint64_t
mfc_session_bytes(const struct mfc_stream_info *s, uint64_t cpb, uint64_t scratch)
{
	uint64_t stride, plane0, plane1, frames = mfc_session_frames(s);

	mfc_frame_planes(s->codec, s->width, s->height, &stride, &plane0, &plane1);
	return MFC_ROUND_UP(MFC_SESSION_CONTEXT, 4096) + MFC_ROUND_UP(cpb, 4096) + frames * MFC_ROUND_UP(plane0 + plane1, 4096) +
	       MFC_ROUND_UP(scratch + frames * mfc_mv_bytes(s->codec, s->width, s->height), 4096);
}

/*
 * ---- the same with the frames in the client's surfaces ("zero copy": the iOS 27 fork, whose block has 32 MB) ----
 *
 * The frames are what a session's memory mostly is (1080p H.264: 7 frames of 3.1 MB, 22 of 36.6 MB). When the block
 * decodes straight into the client's IOSurfaces they are not the block's memory at all: XNU's own, each one physically
 * contiguous and below 4 GB (the block's addresses are 32 bits wide and its SysMMUs pass them through), made when the
 * client's pixel-buffer pool makes them and given back when the pool lets go. What is left in the block's memory is the
 * firmware's own: the instance context, the stream buffer, the scratch and the motion-vector buffers.
 */

#define MFC_STREAM_PAD          1024u           /* bytes of the stream buffer past the stream the firmware may read */
#define MFC_STREAM_BUFFER_MIN   (256u << 10)
#define MFC_CLIENT_SPARE        8u              /* frames a client holds beyond the session's: six just emitted, two in hand */
#define MFC_FRAMES_RAM_MAX      (128ull << 20)  /* the most of XNU's memory one session's frames may take */

/*
 * The stream buffer sized to need: one access unit at a time is in it, and a coded picture is at most its raw size over
 * MinCR, which is 2 or more at every level (H.264 A.3.1 and table A-1, H.265 A.4.2), so a buffer of the raw 4:2:0
 * picture is twice the most a conforming stream sends, with MFC_STREAM_PAD for the firmware's reads past the end. An
 * access unit that does not fit is refused when it comes (EFBIG: that frame is an error, never half a picture).
 */
static inline uint64_t
mfc_stream_buffer_bytes(const struct mfc_stream_info *s)
{
	uint64_t bytes = MFC_ROUND_UP(s->width, 16) * MFC_ROUND_UP(s->height, 16) * 3 / 2 + MFC_STREAM_PAD;

	return MFC_ROUND_UP(bytes < MFC_STREAM_BUFFER_MIN ? MFC_STREAM_BUFFER_MIN : bytes, 4096);
}

/* the bytes of the block's memory a session needs when its frames are the client's: mfc_session_bytes less the frames */
static inline uint64_t
mfc_session_window_bytes(const struct mfc_stream_info *s, uint64_t cpb, uint64_t scratch)
{
	return MFC_ROUND_UP(MFC_SESSION_CONTEXT, 4096) + MFC_ROUND_UP(cpb, 4096) +
	       MFC_ROUND_UP(scratch + mfc_session_frames(s) * mfc_mv_bytes(s->codec, s->width, s->height), 4096);
}

/* the bytes of XNU's memory the client's frames take: the session's and MFC_CLIENT_SPARE, each to a 16 KiB page */
static inline uint64_t
mfc_session_frame_ram(const struct mfc_stream_info *s)
{
	uint64_t stride, plane0, plane1;

	mfc_frame_planes(s->codec, s->width, s->height, &stride, &plane0, &plane1);
	return (mfc_session_frames(s) + MFC_CLIENT_SPARE) * MFC_ROUND_UP(plane0 + plane1, 16384);
}

/*
 * Take the stream or leave it when the frames are the client's surfaces: `room` is the block's memory a session may
 * have, `scratch` the allowance for the firmware's scratch (the firmware says the real size after the header; the
 * driver checks again then). Beyond mfc_stream_verdict's reasons: a picture that does not start at the frame's first
 * sample (the client's surface shows from its first byte), fields (see MFC_LEAVE_FIELDS), and frames that would take
 * more of XNU's memory than MFC_FRAMES_RAM_MAX.
 */
static inline enum mfc_verdict
mfc_stream_verdict_zc(const struct mfc_stream_info *s, uint64_t room, uint64_t scratch)
{
	if (s->depth_luma != 8 || s->depth_chroma != 8) {
		return MFC_LEAVE_DEPTH;
	}
	if (s->chroma != 1) {
		return MFC_LEAVE_CHROMA;
	}
	if (s->width < 16 || s->height < 16 || s->width > MFC_STREAM_MAX_SIDE || s->height > MFC_STREAM_MAX_SIDE) {
		return MFC_LEAVE_SIZE;
	}
	if (s->crop_left != 0 || s->crop_top != 0) {
		return MFC_LEAVE_CROP;
	}
	if (s->interlaced) {
		return MFC_LEAVE_FIELDS;
	}
	if (mfc_session_window_bytes(s, mfc_stream_buffer_bytes(s), scratch) > room) {
		return MFC_LEAVE_MEMORY;
	}
	if (mfc_session_frame_ram(s) > MFC_FRAMES_RAM_MAX) {
		return MFC_LEAVE_FRAMES;
	}
	return MFC_TAKE;
}

/* take the stream or leave it, given the bytes of the block's memory a session may have */
static inline enum mfc_verdict
mfc_stream_verdict(const struct mfc_stream_info *s, uint64_t room, uint64_t cpb, uint64_t scratch)
{
	if (s->depth_luma != 8 || s->depth_chroma != 8) {
		return MFC_LEAVE_DEPTH;
	}
	if (s->chroma != 1) {
		return MFC_LEAVE_CHROMA;
	}
	if (s->width < 16 || s->height < 16 || s->width > MFC_STREAM_MAX_SIDE || s->height > MFC_STREAM_MAX_SIDE) {
		return MFC_LEAVE_SIZE;
	}
	if (mfc_session_bytes(s, cpb, scratch) > room) {
		return MFC_LEAVE_MEMORY;
	}
	return MFC_TAKE;
}

static inline const char *
mfc_verdict_name(enum mfc_verdict v)
{
	switch (v) {
	case MFC_TAKE:          return "taken";
	case MFC_LEAVE_DEPTH:   return "left to software: more than 8 bits a sample";
	case MFC_LEAVE_CHROMA:  return "left to software: not 4:2:0";
	case MFC_LEAVE_SIZE:    return "left to software: the picture's size";
	case MFC_LEAVE_MEMORY:  return "left to software: a session does not fit the block's memory";
	case MFC_LEAVE_CROP:    return "left to software: the picture does not start at the frame's first sample";
	case MFC_LEAVE_FIELDS:  return "left to software: fields may follow";
	case MFC_LEAVE_FRAMES:  return "left to software: its frames would take too much of XNU's memory";
	}
	return "?";
}

#endif /* HAKIOS_MFC_STREAM_H */
