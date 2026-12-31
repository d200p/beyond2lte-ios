// SPDX-License-Identifier: MIT-0
/*
 * tools/mfc-session/model.c: the model of the Exynos video codec block's firmware that tools/mfc_session_test.c runs a
 * session against, and the callbacks the session reaches it through. What the model is, and is not, is said at the top
 * of tools/mfc_session_test.c: it is the protocol as documented, strict about every rule the session claims to keep; it
 * is no recording of a phone, and it does not know H.264.
 */
#include "mfc-session/test.h"

/* ---- the model firmware ---- */

struct model M;

static void
violation(const char *fmt, ...)
{
	va_list ap;

	M.violations++;
	if (M.why[0] == 0) {
		va_start(ap, fmt);
		vsnprintf(M.why, sizeof(M.why), fmt, ap);
		va_end(ap);
	}
}

static uint32_t *
R(uint32_t reg)
{
	return &M.reg[reg / 4];
}

static bool
in_window(uint32_t at, uint32_t bytes)
{
	return at >= WINDOW_BASE && at <= WINDOW_BASE + WINDOW_BYTES && bytes <= WINDOW_BASE + WINDOW_BYTES - at;
}

static uint8_t
pattern(uint32_t tag, bool clean, uint32_t plane, uint32_t i)
{
	uint32_t x = (tag + 1) * 2654435761u + plane * 40503u + i * 2246822519u + (clean ? 0 : 0x5bd1e995u);

	return (uint8_t)(x >> 24) | 1;         /* never 0: a frame nobody wrote reads as zeros */
}

#define EDGE 96         /* the bytes written and looked at, at each end of a plane */

int
frame_at(uint32_t y)
{
	if (y < FRAMES_BASE || (y - FRAMES_BASE) % FRAME_STEP != 0 || (y - FRAMES_BASE) / FRAME_STEP >= NFRAMES) {
		return -1;
	}
	return (int)((y - FRAMES_BASE) / FRAME_STEP);
}

uint32_t
frame_y(int f)
{
	return FRAMES_BASE + (uint32_t)f * FRAME_STEP;
}

uint32_t
frame_uv(int f)
{
	return frame_y(f) + 0x00800000u;
}

/* the model writes a picture: the whole of what the host said the planes are (the ends carry the pattern) */
static void
write_picture(uint32_t y, uint32_t uv, uint32_t tag, bool clean)
{
	int f = frame_at(y);
	uint32_t size0 = *R(MFC_R_D_FIRST_SIZE), size1 = *R(MFC_R_D_SECOND_SIZE);

	if (f < 0 || uv != frame_uv(f)) {
		violation("a picture written to %#x and %#x: no frame of the client's", y, uv);
		return;
	}
	if (size0 > M.plane0_bytes || size1 > M.plane1_bytes) {
		violation("planes of %u and %u bytes given as %u and %u: the firmware writes past them", M.plane0_bytes, M.plane1_bytes, size0, size1);
		return;
	}
	memset(M.plane0[f], 0x80, size0);
	memset(M.plane1[f], 0x80, size1);
	for (uint32_t i = 0; i < EDGE; i++) {
		M.plane0[f][i] = pattern(tag, clean, 0, i);
		M.plane0[f][size0 - 1 - i] = pattern(tag, clean, 1, i);
		M.plane1[f][i] = pattern(tag, clean, 2, i);
		M.plane1[f][size1 - 1 - i] = pattern(tag, clean, 3, i);
	}
}

bool
frame_is(int f, uint32_t size0, uint32_t size1, uint32_t tag, bool clean)
{
	for (uint32_t i = 0; i < EDGE; i++) {
		if (M.plane0[f][i] != pattern(tag, clean, 0, i) || M.plane0[f][size0 - 1 - i] != pattern(tag, clean, 1, i) ||
		    M.plane1[f][i] != pattern(tag, clean, 2, i) || M.plane1[f][size1 - 1 - i] != pattern(tag, clean, 3, i)) {
			return false;
		}
	}
	return true;
}

static uint32_t
model_used(void)
{
	uint32_t used = 0;

	for (int i = 0; i < 64; i++) {
		if (M.pic[i].live && (M.pic[i].ref || (M.used_reports_unshown && !M.pic[i].shown))) {
			used |= 1u << M.pic[i].slot;
		}
	}
	return used;
}

static void
reap(void)
{
	for (int i = 0; i < 64; i++) {
		if (M.pic[i].live && !M.pic[i].ref && M.pic[i].shown) {
			M.pic[i].live = false;
		}
	}
}

/* the next picture to show: the lowest (epoch, poc) not shown, when more wait than the stream's reorder depth (or all, draining) */
static struct picture *
next_shown(bool drain)
{
	struct picture *best = NULL;
	uint32_t waiting = 0;

	for (int i = 0; i < 64; i++) {
		struct picture *p = &M.pic[i];

		if (p->live && !p->shown) {
			waiting++;
			if (best == NULL || p->epoch < best->epoch || (p->epoch == best->epoch && p->poc < best->poc)) {
				best = p;
			}
		}
	}
	if (best != NULL && !drain && waiting <= (M.delay_counts ? M.delay : M.hdr.reorder) && best->epoch == M.epoch) {
		return NULL;
	}
	return best;
}

static void
answer(uint32_t a, uint32_t error)
{
	M.answer = a;
	M.error = error;
	M.pending_cmd = true;
}

static void
show(struct picture *p, uint32_t decoded_status)
{
	*R(MFC_R_D_DISPLAY_STATUS) = decoded_status;
	*R(MFC_R_D_DISPLAY_FIRST) = p->y ^ (M.lie_shown_y ? 0x00400000u : 0);
	*R(MFC_R_D_DISPLAY_SECOND) = p->uv ^ (M.lie_shown_uv ? 0x00400000u : 0);
	if (M.lie_shown_at != 0) {
		*R(MFC_R_D_DISPLAY_FIRST) = M.lie_shown_at;
		*R(MFC_R_D_DISPLAY_SECOND) = M.lie_shown_at + 0x00800000u;
	}
	*R(MFC_R_D_RET_TAG_TOP) = p->tag;
	p->shown = true;
	M.n_shown++;
	if (p->flag_shown) {
		M.error |= 161u << 16;
	}
}

static void
model_command(uint32_t cmd)
{
	M.n_cmds++;
	M.answer = 0;
	M.error = 0;
	switch (cmd) {
	case MFC_H2R_OPEN_INSTANCE: {
		uint32_t at = *R(MFC_R_CONTEXT_MEM_ADDR), bytes = *R(MFC_R_CONTEXT_MEM_SIZE);

		if (M.open || bytes != MFC_SESSION_CONTEXT || !in_window(at, bytes) || *R(MFC_R_CODEC_TYPE) != (start_codec == MFC_STREAM_HEVC ? 17u : 0u)) {
			violation("OPEN_INSTANCE with a context of %u bytes at %#x, codec %u", bytes, at, *R(MFC_R_CODEC_TYPE));
			answer(MFC_R2H_ERR, 1);
			return;
		}
		for (uint32_t i = 0; i < bytes; i++) {
			if (M.window[at - WINDOW_BASE + i] != 0) {
				violation("the instance context is not cleared");
				answer(MFC_R2H_ERR, 2);
				return;
			}
		}
		memset(M.window + (at - WINDOW_BASE), 0xc7, bytes);     /* the firmware uses its context */
		M.open = true;
		M.header = M.buffers = M.finished = false;
		M.epoch = 0;
		memset(M.pic, 0, sizeof(M.pic));
		M.late_armed = false;
		*R(MFC_R_RET_INSTANCE_ID) = 7;
		answer(MFC_R2H_OPEN_INSTANCE, 0);
		return;
	}
	case MFC_H2R_SEQ_HEADER: {
		uint32_t at = *R(MFC_R_D_CPB_ADDR), room = *R(MFC_R_D_CPB_SIZE), bytes = *R(MFC_R_D_STREAM_SIZE), stride, rows;

		if (!M.open || *R(MFC_R_INSTANCE_ID) != 7 || !in_window(at, room) || bytes + MFC_STREAM_PAD > room || *R(MFC_R_D_CPB_OFFSET) != 0) {
			violation("SEQ_HEADER with %u bytes of stream in %u at %#x", bytes, room, at);
			answer(MFC_R2H_ERR, 3);
			return;
		}
		if (bytes < sizeof(M.hdr)) {
			answer(MFC_R2H_ERR, 102);
			return;
		}
		M.delay_counts = (*R(MFC_R_D_DEC_OPTIONS) & (1u << 3)) != 0;
		M.delay = *R(MFC_R_D_DISPLAY_DELAY);
		memcpy(&M.hdr, M.window + (at - WINDOW_BASE), sizeof(M.hdr));
		if (M.hdr.magic != HDR_MAGIC || M.hdr.refuse) {
			answer(MFC_R2H_ERR, 104);
			return;
		}
		stride = (M.hdr.width + 15) & ~15u;
		rows = (M.hdr.height + 15) & ~15u;
		*R(MFC_R_D_DISPLAY_WIDTH) = M.hdr.width;
		*R(MFC_R_D_DISPLAY_HEIGHT) = M.hdr.height;
		*R(MFC_R_D_DISPLAY_CROP1) = M.hdr.crop_r << 16 | M.hdr.crop_l;
		*R(MFC_R_D_DISPLAY_CROP2) = M.hdr.crop_b << 16 | M.hdr.crop_t;
		*R(MFC_R_D_MIN_NUM_DPB) = M.hdr.dpb;
		*R(MFC_R_D_MIN_NUM_MV) = M.hdr.mv_count;
		*R(MFC_R_D_MIN_SCRATCH) = M.hdr.scratch;
		if ((*R(MFC_R_PIXEL_FORMAT) == 16) != (M.hdr.ten != 0) && M.hdr.ten != 2) {
			violation("SEQ_HEADER for pixels of kind %u, a stream of %u bits", *R(MFC_R_PIXEL_FORMAT), M.hdr.ten ? 10 : 8);
		}
		*R(MFC_R_D_DECODED_PROFILE) = M.hdr.ten == 1 ? 2 | 2 << 16 | 2 << 19 : 1;
		stride *= M.hdr.ten ? 2 : 1;
		*R(MFC_R_D_MIN_FIRST_PLANE) = stride * rows + M.hdr.extra0;
		*R(MFC_R_D_MIN_SECOND_PLANE) = stride * rows / 2 + M.hdr.extra1;
		*R(MFC_R_D_DECODED_NAL_SIZE) = bytes;
		M.header = true;
		answer(MFC_R2H_SEQ_DONE, 0);
		return;
	}
	case MFC_H2R_INIT_BUFFERS: {
		uint32_t scratch = *R(MFC_R_D_SCRATCH_ADDR), scratch_bytes = *R(MFC_R_D_SCRATCH_SIZE), mv = *R(MFC_R_D_MV_SIZE),
		    n = *R(MFC_R_D_NUM_MV), ctx = *R(MFC_R_CONTEXT_MEM_ADDR), cpb = *R(MFC_R_D_CPB_ADDR), cpb_bytes = *R(MFC_R_D_CPB_SIZE);
		const uint32_t rows16 = (M.hdr.height + 15) & ~15u;
		uint32_t lo[40], hi[40], k = 0;

		if (!M.header || M.buffers || *R(MFC_R_INSTANCE_ID) != 7 || !(*R(MFC_R_D_INIT_OPTIONS) & 8) || n != M.hdr.mv_count || n > 32 ||
		    /* the least sizes counted on the rows it is given, as the S10's firmware does (boot 140: error 57) */
		    scratch_bytes < M.hdr.scratch || *R(MFC_R_D_FIRST_SIZE) < *R(MFC_R_D_FIRST_STRIDE) * rows16 + M.hdr.extra0 ||
		    *R(MFC_R_D_SECOND_SIZE) < *R(MFC_R_D_SECOND_STRIDE) * rows16 / 2 + M.hdr.extra1 || *R(MFC_R_D_NUM_DPB) < M.hdr.dpb || *R(MFC_R_D_NUM_DPB) > 32 ||
		    *R(MFC_R_D_FIRST_STRIDE) != (((M.hdr.ten ? 2 * ((M.hdr.width + 15) & ~15u) : M.hdr.width) + rows_of - 1) & ~(rows_of - 1)) ||
		    *R(MFC_R_PIXEL_FORMAT) != (M.hdr.ten ? 16u : 0u) || (M.hdr.ten && (*R(0xF578) | *R(0xF57C) | *R(0xF580) | *R(0xF584)) != 0) || *R(MFC_R_D_SECOND_STRIDE) != *R(MFC_R_D_FIRST_STRIDE) ||
		    mv < (start_codec == MFC_STREAM_HEVC ? ((M.hdr.width + 63) / 64) * ((M.hdr.height + 63) / 64) * 256 + 512 :
		    ((M.hdr.width + 15) / 16) * ((M.hdr.height + 15) / 16) * 16)) {
			violation("INIT_BUFFERS: %u frames, planes %u and %u, scratch %u, %u MV buffers of %u", *R(MFC_R_D_NUM_DPB), *R(MFC_R_D_FIRST_SIZE),
			    *R(MFC_R_D_SECOND_SIZE), scratch_bytes, n, mv);
			answer(MFC_R2H_ERR, 4);
			return;
		}
		lo[k] = ctx, hi[k++] = ctx + MFC_SESSION_CONTEXT;
		lo[k] = cpb, hi[k++] = cpb + cpb_bytes;
		lo[k] = scratch, hi[k++] = scratch + scratch_bytes;
		for (uint32_t i = 0; i < n; i++) {
			lo[k] = *R(MFC_R_D_MV0 + 4 * i), hi[k++] = *R(MFC_R_D_MV0 + 4 * i) + mv;
		}
		for (uint32_t i = 0; i < k; i++) {
			if (!in_window(lo[i], hi[i] - lo[i])) {
				violation("INIT_BUFFERS: a buffer at %#x-%#x, outside the session's memory", lo[i], hi[i]);
				answer(MFC_R2H_ERR, 5);
				return;
			}
			for (uint32_t j = 0; j < i; j++) {
				if (lo[i] < hi[j] && lo[j] < hi[i]) {
					violation("INIT_BUFFERS: buffers at %#x-%#x and %#x-%#x overlap", lo[i], hi[i], lo[j], hi[j]);
					answer(MFC_R2H_ERR, 6);
					return;
				}
			}
		}
		/* the firmware uses them */
		memset(M.window + (scratch - WINDOW_BASE), 0xa5, scratch_bytes);
		for (uint32_t i = 0; i < n; i++) {
			memset(M.window + (*R(MFC_R_D_MV0 + 4 * i) - WINDOW_BASE), 0xb6, mv);
		}
		M.num_dpb = *R(MFC_R_D_NUM_DPB);
		M.buffers = true;
		answer(MFC_R2H_INIT_BUFFERS, 0);
		return;
	}
	case MFC_H2R_NAL_START:
	case MFC_H2R_LAST_FRAME: {
		bool drain = cmd == MFC_H2R_LAST_FRAME;
		uint32_t dyn = *R(MFC_R_D_DYNAMIC_LOWER), avail = *R(MFC_R_D_AVAILABLE_LOWER), slot, y, uv, tag = *R(MFC_R_D_PICTURE_TAG),
		    bytes = *R(MFC_R_D_STREAM_SIZE), refs = 0;
		struct picture *p, *out, *spot = NULL;
		struct au au;

		if (!M.buffers || M.finished || *R(MFC_R_INSTANCE_ID) != 7 || dyn == 0 || (dyn & (dyn - 1)) != 0 || *R(MFC_R_D_DYNAMIC_UPPER) != 0 ||
		    *R(MFC_R_D_AVAILABLE_UPPER) != 0) {
			violation("a frame command the model does not take (buffers %d, finished %d, dynamic %#x)", M.buffers, M.finished, dyn);
			answer(MFC_R2H_ERR, 7);
			return;
		}
		for (slot = 0; !(dyn & (1u << slot)); slot++) {
		}
		y = *R(MFC_R_D_FIRST_DPB0 + 4 * slot);
		uv = *R(MFC_R_D_SECOND_DPB0 + 4 * slot);
		/*
		 * Available is what the firmware may decode into: the frame of this call alone. A frame it holds from before was
		 * shown to the client; named here, the firmware (HEVC, on the phone) decodes the next picture into it.
		 */
		if (slot >= M.num_dpb || avail != dyn) {
			violation("slot %u of %u, available %#x (only the frame given, %#x, may be), referenced %#x", slot, M.num_dpb, avail, dyn,
			    model_used());
		}
		for (int i = 0; i < 64; i++) {
			p = &M.pic[i];
			if (p->live && (p->slot == slot || p->y == y || p->uv == uv)) {
				violation("a frame the block holds (slot %u at %#x, %s) given again as slot %u at %#x", p->slot, p->y,
				    p->shown ? "a reference" : "not yet shown", slot, y);
				p->live = false;        /* the picture is lost: its memory is the new one's */
			}
		}
		*R(MFC_R_D_DISPLAY_STATUS) = 3;
		*R(MFC_R_D_DECODED_STATUS) = 3;
		*R(MFC_R_D_DECODED_FIRST) = 0;
		if (M.show_late && M.late_armed && !drain) {
			/* a picture forgotten at an error shown late, from where it was */
			M.late_armed = false;
			show(&M.late, 2);
			*R(MFC_R_D_USED_LOWER) = model_used();
			answer(MFC_R2H_FRAME_DONE, M.error);
			return;
		}
		if (drain) {
			out = next_shown(true);
			if (out == NULL) {
				M.finished = true;
				answer(MFC_R2H_COMPLETE_SEQ, 0);
				return;
			}
			show(out, 2);
			reap();
			*R(MFC_R_D_USED_LOWER) = model_used();
			answer(MFC_R2H_FRAME_DONE, M.error);
			return;
		}
		if (bytes != sizeof(au) || !in_window(*R(MFC_R_D_CPB_ADDR), bytes)) {
			answer(MFC_R2H_ERR, 103);
			return;
		}
		memcpy(&au, M.window + (*R(MFC_R_D_CPB_ADDR) - WINDOW_BASE), sizeof(au));
		if (au.magic != AU_MAGIC) {
			answer(MFC_R2H_ERR, 103);
			return;
		}
		if (au.flags & AU_HANG) {
			return;                 /* nothing, ever */
		}
		if (au.flags & AU_ODD) {
			answer(77, 0);
			return;
		}
		if (au.flags & AU_REFUSED) {
			if (au.flags & AU_DROP_UNSHOWN) {
				for (int i = 0; i < 64; i++) {
					p = &M.pic[i];
					if (p->live && !p->shown) {
						if (!M.late_armed) {
							M.late = *p;
							M.late_armed = true;
						}
						p->shown = true;        /* never to be shown: forgotten (a reference stays one) */
					}
				}
				reap();
			}
			/* the references are damaged from here: whatever leans on them is not clean */
			for (int i = 0; i < 64; i++) {
				if (M.pic[i].live && M.pic[i].ref) {
					M.pic[i].clean = false;
				}
			}
			answer(MFC_R2H_ERR, 34);
			return;
		}
		/* decode: the references first */
		if (au.type == AU_IDR) {
			M.epoch++;
			for (int i = 0; i < 64; i++) {
				M.pic[i].ref = false;
			}
		}
		for (int i = 0; i < 64; i++) {
			if (M.pic[i].live && M.pic[i].ref) {
				refs++;
			}
			if (!M.pic[i].live && spot == NULL) {
				spot = &M.pic[i];
			}
		}
		spot->live = true;
		spot->slot = slot;
		spot->y = y;
		spot->uv = uv;
		spot->tag = tag;
		spot->poc = au.poc;
		spot->epoch = M.epoch;
		spot->shown = false;
		spot->flag_shown = (au.flags & AU_FLAG_SHOWN) != 0;
		spot->clean = !(au.flags & AU_CONCEALED);
		for (int i = 0; i < 64; i++) {
			if (au.type != AU_IDR && M.pic[i].live && M.pic[i].ref && !M.pic[i].clean) {
				spot->clean = false;    /* it leans on a damaged picture */
			}
		}
		if (au.type != AU_IDR && refs == 0) {
			spot->clean = false;            /* nothing to lean on */
		}
		spot->ref = au.type != AU_NONREF;
		if (spot->ref && refs + 1 > M.hdr.refs) {
			/* the oldest reference goes */
			struct picture *oldest = NULL;

			for (int i = 0; i < 64; i++) {
				p = &M.pic[i];
				if (p->live && p->ref && p != spot && (oldest == NULL || p->tick < oldest->tick)) {
					oldest = p;
				}
			}
			if (oldest != NULL) {
				oldest->ref = false;
			}
		}
		spot->tick = M.tick++;
		write_picture(y, uv, tag, spot->clean);
		M.n_decoded++;
		*R(MFC_R_D_DECODED_FIRST) = y;
		if (au.flags & AU_CONCEALED) {
			M.error = 150;
		} else if (au.flags & AU_WARN_ONLY) {
			M.error = 190;
		}
		if (au.flags & AU_RESIZE) {
			*R(MFC_R_D_DISPLAY_STATUS) = 1u << 4;
			*R(MFC_R_D_DECODED_STATUS) = 0;
			*R(MFC_R_D_USED_LOWER) = model_used();
			answer(MFC_R2H_FRAME_DONE, M.error);
			return;
		}
		out = next_shown(false);
		if (out != NULL) {
			show(out, 1);
			*R(MFC_R_D_DECODED_STATUS) = 1;
		} else {
			*R(MFC_R_D_DISPLAY_STATUS) = 0;
			*R(MFC_R_D_DECODED_STATUS) = 0;
		}
		reap();
		*R(MFC_R_D_USED_LOWER) = model_used();
		answer(rnd(8) == 0 ? MFC_R2H_FIELD_DONE : MFC_R2H_FRAME_DONE, M.error);
		return;
	}
	case MFC_H2R_CLOSE_INSTANCE:
		if (!M.open || *R(MFC_R_INSTANCE_ID) != 7) {
			violation("CLOSE_INSTANCE of an instance that is not open");
			answer(MFC_R2H_ERR, 8);
			return;
		}
		M.open = M.header = M.buffers = false;
		answer(MFC_R2H_CLOSE_INSTANCE, 0);
		return;
	default:
		violation("command %u", cmd);
		return;
	}
}

/* ---- the callbacks ---- */

static uint32_t
io_rd(void *ctx, uint32_t reg)
{
	(void)ctx;
	return *R(reg);
}

static void
io_wr(void *ctx, uint32_t reg, uint32_t value)
{
	(void)ctx;
	*R(reg) = value;
	if (reg == MFC_R_HOST2RISC_INT && value == 1) {
		model_command(*R(MFC_R_HOST2RISC_CMD));
	}
}

bool close_refused, close_silent;

static uint32_t
io_answer(void *ctx, uint32_t ms, bool patient, uint32_t *error)
{
	(void)ctx;
	(void)patient;
	if (ms < 2000) {                /* the model's own figure (what the 16.5 driver gave the firmware), not the header's name for it */
		violation("an answer waited for only %u ms", ms);
	}
	if (*R(MFC_R_HOST2RISC_CMD) == MFC_H2R_CLOSE_INSTANCE && (close_refused || close_silent)) {
		*error = 9;
		M.pending_cmd = false;
		return close_silent ? 0 : MFC_R2H_ERR;
	}
	if (!M.pending_cmd) {
		return 0;
	}
	M.pending_cmd = false;
	*error = M.error;
	return M.answer;
}

static void
io_clear(void *ctx, uint32_t at, uint32_t bytes)
{
	(void)ctx;
	if (!in_window(at, bytes)) {
		violation("a clear of %u bytes at %#x, outside the session's memory", bytes, at);
		return;
	}
	memset(M.window + (at - WINDOW_BASE), 0, bytes);
}

char said[400];
static void
io_say(void *ctx, const char *text)
{
	(void)ctx;
	snprintf(said, sizeof(said), "%s", text);
}

const struct mfc_io io = { .ctx = NULL, .rd = io_rd, .wr = io_wr, .answer = io_answer, .clear = io_clear, .say = io_say };

