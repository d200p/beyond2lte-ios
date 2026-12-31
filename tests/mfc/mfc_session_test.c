// SPDX-License-Identifier: MIT-0
/*
 * tools/mfc_session_test.c: drivers/media/mfc/hakios.mfc_session.h (a decode session with the Exynos video codec block's
 * firmware) run on a computer against a model of the firmware. Built and run by tools/mfc-session-test.sh, which also
 * runs it against the header broken on purpose, one rule at a time: each broken one has to fail here.
 *
 * WHAT THE MODEL IS, AND IS NOT. No phone run of either line has a recorded command and answer sequence of a decode
 * (the 16.5 line's logs on hand stop before the firmware starts), so there is no recording to replay. The model below
 * is the protocol as hakios.exynos_mfc.c documents it and as Samsung's public register header names it: the registers a
 * command reads, the answers there are, one frame buffer handed over with each access unit under a slot number, the
 * slots still referenced in D_USED_LOWER (which does not report a picture decoded and not yet shown: the 16.5 driver's
 * note), a picture shown by its plane addresses with the tag of its access unit, display order that is not decode
 * order, a drain, errors answered as ERR or as a flagged frame. It is strict where the real firmware is not known to
 * be: it holds the host to every rule the session header claims to keep, and it writes "pictures" into the frames it
 * is given so that the test can see, byte for byte, whether a frame that reaches the client is the picture it should
 * be. It does not know H.264: an access unit here is a small made-up record. What only a phone can show (the real
 * firmware's sizes, its timing, whether it accepts frames below its own base address) is the phone test's.
 *
 * The parts: this file (the session's setup over a made-up header, the layout, the header, the ends), tools/mfc-session/
 * model.c (the model firmware and the callbacks the session reaches it through), frames.c (a client that holds frames
 * as the decoder library does, the streams, the error paths), test.h (what they share).
 *
 * What is checked:
 *   1. the layout of a session's memory: everything inside its part of the block's memory, nothing overlapping, the
 *      context cleared, a stream buffer or codec buffers that do not fit refused;
 *   2. the header: the firmware's numbers checked (a crop outside the picture, sizes that are not sane), the firmware
 *      and the parameter-set reader agreeing on the picture, the firmware's larger plane sizes taken;
 *   3. frames, over many made-up streams (sync frames, reference and non-reference pictures, display order unlike
 *      decode order) with a client that holds frames the way the decoder library does: every frame shown and not
 *      marked damaged is byte for byte the picture of its tag, shown once; nothing is shown twice; no frame the block
 *      holds is given to it again; the block's memory outside the session is never written;
 *   4. error paths: an access unit the firmware refuses, one it decodes with a flag (concealed), a frame flagged when
 *      shown, frames the firmware never shows (given up) and one it shows late: after any of them no damaged picture
 *      goes out unmarked, and from the next sync frame on every picture goes out clean again;
 *   5. the ends: a drain, a stream that changes size, a firmware that stops answering, an answer the protocol does not
 *      have, a close the firmware refuses, calls in the wrong state, a client that gives a held frame again, a picture
 *      shown from a frame that is not ours or that the block had let go of.
 *
 * S10 port, round 136 (Scion-Project/scion-kernel at b5d1759, tools/, MIT-0): run by tests/test_mfc_session.py, with rows of a
 * multiple of 16 bytes as there and of 64 as this phone needs them (`rows_of`). Round 177: test_ten_bits.
 */
#include "mfc-session/test.h"

unsigned long checks, failed;
const char *current = "";

static uint32_t seed = 12345;
uint32_t
rnd(uint32_t n)
{
	seed = seed * 1664525u + 1013904223u;
	return n == 0 ? 0 : (seed >> 8) % n;
}

/* ---- the test's side: a session set up over a made-up header ---- */

void
model_reset(void)
{
	uint8_t *window = M.window;

	for (int f = 0; f < NFRAMES; f++) {
		free(M.plane0[f]);
		free(M.plane1[f]);
	}
	memset(&M, 0, sizeof(M));
	M.window = window != NULL ? window : malloc(WINDOW_BYTES);
	memset(M.window, 0x33, WINDOW_BYTES);           /* the last client's leftovers */
	close_refused = close_silent = false;
	said[0] = 0;
}

struct hdr
header_of(uint32_t width, uint32_t height, uint32_t dpb, uint32_t reorder, uint32_t refs)
{
	struct hdr h = { .magic = HDR_MAGIC, .width = width, .height = height, .dpb = dpb, .reorder = reorder, .refs = refs, .scratch = 300000,
		         .mv_count = dpb + 1 };

	return h;
}

struct mfc_stream_info
probe_of(const struct hdr *h)
{
	struct mfc_stream_info p = { .codec = start_codec, .width = h->width, .height = h->height, .shown_width = h->width - h->crop_l - h->crop_r,
		                     .shown_height = h->height - h->crop_t - h->crop_b, .crop_left = h->crop_l, .crop_top = h->crop_t,
		                     .depth_luma = h->ten ? 10 : 8, .depth_chroma = h->ten ? 10 : 8, .chroma = 1, .dpb = h->dpb };

	return p;
}

void
put_stream(const struct mfc_session *s, const void *p, size_t bytes)
{
	memcpy(M.window + (s->cpb_at - WINDOW_BASE), p, bytes);
}

bool start_decode_order;
uint32_t start_codec;
uint32_t rows_of = 16;

/* open, header, buffers: the error of the first step that fails */
int
start(struct mfc_session *s, const struct hdr *h, uint64_t cpb)
{
	struct mfc_stream_info probe = probe_of(h);
	int e;

	memset(s, 0, sizeof(*s));
	if ((e = mfc_session_open(s, &io, start_codec, WINDOW_BASE, WINDOW_BYTES, cpb)) != 0) {
		return e;
	}
	if (start_decode_order && (e = mfc_session_decode_order(s)) != 0) {
		return e;
	}
	if (rows_of != 16 && (e = mfc_session_rows_of(s, rows_of)) != 0) {
		return e;
	}
	put_stream(s, h, sizeof(*h));
	if ((e = mfc_session_header(s, &io, sizeof(*h), &probe)) != 0) {
		return e;
	}
	CHECK(mfc_session_rows_of(s, 64) == ENXIO, "the rows' length changed after the header");
	if ((e = mfc_session_buffers(s, &io)) != 0) {
		return e;
	}
	if (start_decode_order) {
		CHECK(mfc_session_decode_order(s) == EBUSY && s->decode_order, "decoding order asked for after the header");
	}
	for (int f = 0; f < NFRAMES; f++) {
		free(M.plane0[f]);
		free(M.plane1[f]);
		M.plane0[f] = calloc(1, s->plane0);     /* exactly what the session says a frame must hold: a byte more is the sanitizer's */
		M.plane1[f] = calloc(1, s->plane1);
	}
	M.plane0_bytes = s->plane0;
	M.plane1_bytes = s->plane1;
	return 0;
}

/* ---- 1 and 2: layout and header ---- */

static void
test_layout(void)
{
	struct mfc_session s;
	struct hdr h = header_of(640, 368, 4, 2, 3);
	struct mfc_stream_info probe;

	model_reset();
	CHECK(start(&s, &h, 256 << 10) == 0 && M.violations == 0, "a plain session does not start: %s", M.why);
	CHECK(s.state == MFC_S_RUNNING && s.inst == 7, "state %d", s.state);
	CHECK(s.ctx_at == WINDOW_BASE && s.cpb_at == WINDOW_BASE + (2u << 20) && s.codec_at == s.cpb_at + (256u << 10), "layout");
	CHECK(s.stride == 640 && s.plane0 == 640 * 384 && s.plane1 == 640 * (184 + 16) && s.slots == 7 && s.rows == 400, "sizes %u %u %u %u %u",
	    s.stride, s.plane0, s.plane1, s.slots, s.rows);
	CHECK(s.codec_bytes == MFC_ROUND_UP(s.scratch + 5 * s.mv_bytes, 4096) && s.scratch == MFC_ROUND_UP(300000, 256), "codec buffers");
	CHECK(mfc_session_close(&s, &io) == 0 && s.state == MFC_S_CLOSED, "close");

	/* arguments */
	memset(&s, 0, sizeof(s));
	CHECK(mfc_session_open(&s, &io, 5, WINDOW_BASE, WINDOW_BYTES, 1 << 20) == EINVAL, "a codec that is neither");
	CHECK(mfc_session_open(&s, &io, MFC_STREAM_H264, WINDOW_BASE + 1, WINDOW_BYTES, 1 << 20) == EINVAL, "a base off the page");
	CHECK(mfc_session_open(&s, &io, MFC_STREAM_H264, 0xfffff000ull, 8192, 1 << 20) == EINVAL, "memory past 4 GB");
	CHECK(mfc_session_open(&s, &io, MFC_STREAM_H264, 0x100000000ull, 1 << 24, 1 << 20) == EINVAL, "memory above 4 GB");
	CHECK(mfc_session_open(&s, &io, MFC_STREAM_H264, WINDOW_BASE, WINDOW_BYTES, 1024) == EINVAL, "a stream buffer that is all pad");
	CHECK(mfc_session_open(&s, &io, MFC_STREAM_H264, WINDOW_BASE, 1 << 20, 4096) == ENOMEM, "memory smaller than the context");
	CHECK(mfc_session_open(&s, &io, MFC_STREAM_H264, WINDOW_BASE, WINDOW_BYTES, WINDOW_BYTES - (2u << 20) + 4096) == ENOMEM,
	    "a stream buffer a page too large");
	CHECK(M.n_cmds == 4 && s.state == MFC_S_CLOSED, "a refused open reached the firmware (%u commands)", M.n_cmds);
	/* the stream buffer may take all that is left; then the codec buffers do not fit */
	model_reset();
	CHECK(start(&s, &h, WINDOW_BYTES - (2u << 20)) == ENOMEM && s.state == MFC_S_OPEN, "codec buffers with no room: state %d", s.state);
	CHECK(mfc_session_close(&s, &io) == 0, "close after a header that did not fit");
	/* exactly enough, and a page less */
	model_reset();
	CHECK(start(&s, &h, 256 << 10) == 0, "start");
	{
		uint64_t need = (2u << 20) + (256u << 10) + s.codec_bytes;
		struct mfc_session t;

		probe = probe_of(&h);
		model_reset();
		memset(&t, 0, sizeof(t));
		CHECK(mfc_session_open(&t, &io, MFC_STREAM_H264, WINDOW_BASE, need, 256 << 10) == 0, "open in exactly enough");
		put_stream(&t, &h, sizeof(h));
		CHECK(mfc_session_header(&t, &io, sizeof(h), &probe) == 0 && mfc_session_buffers(&t, &io) == 0 && M.violations == 0,
		    "a session in exactly enough memory: %s", M.why);
		model_reset();
		memset(&t, 0, sizeof(t));
		CHECK(mfc_session_open(&t, &io, MFC_STREAM_H264, WINDOW_BASE, need - 4096, 256 << 10) == 0, "open in a page less");
		put_stream(&t, &h, sizeof(h));
		CHECK(mfc_session_header(&t, &io, sizeof(h), &probe) == ENOMEM, "a session in a page less than enough");
		CHECK(strstr(said, "do not fit") != NULL, "said: %s", said);
	}
	/* a session at the very top of 4 GB: `end` wraps to 0 and the room is still right */
	memset(&s, 0, sizeof(s));
	s.end = 0;
	s.codec_at = 0xfff00000u;
	CHECK(mfc_session_room_left(&s) == 0x100000, "room under 4 GB");
}

static void
test_header(void)
{
	struct mfc_session s;
	struct hdr h;
	struct mfc_stream_info probe;

	/* the firmware asks for larger planes than the formula: taken */
	model_reset();
	h = header_of(1920, 1088, 4, 2, 4);
	h.extra0 = 5000;
	h.extra1 = 600000;
	CHECK(start(&s, &h, 1 << 20) == 0 && M.violations == 0, "larger planes: %s", M.why);
	CHECK(s.plane0 == MFC_ROUND_UP(1920 * 1088 + 5000, 256) && s.plane1 == MFC_ROUND_UP(1920 * 544 + 600000, 256), "planes %u %u", s.plane0, s.plane1);
	CHECK(s.rows >= 2 * ((s.plane1 + s.stride - 1) / s.stride) && s.rows * s.stride >= s.plane0, "rows %u", s.rows);
	/* HEVC: the firmware's own codec number, luma rows to 16 and not H.264's 32, and its motion-vector buffers by 64x64 blocks */
	model_reset();
	start_codec = MFC_STREAM_HEVC;
	h = header_of(640, 368, 4, 2, 3);
	CHECK(start(&s, &h, 1 << 20) == 0 && M.violations == 0, "an HEVC session: %s", M.why);
	CHECK(s.codec == MFC_STREAM_HEVC && s.plane0 == MFC_ROUND_UP(640 * 368, 256) && s.plane1 == MFC_ROUND_UP(640 * (184 + 16), 256), "HEVC planes %u %u",
	    s.plane0, s.plane1);
	CHECK(s.mv_bytes == 10 * 6 * 256 + 512, "HEVC motion-vector buffers of %u bytes", s.mv_bytes);
	start_codec = MFC_STREAM_H264;
	model_reset();
	h = header_of(640, 368, 4, 2, 3);
	CHECK(start(&s, &h, 1 << 20) == 0 && s.plane0 == MFC_ROUND_UP(640 * 384, 256), "H.264's luma rows to 32: %u", s.plane0);
	/* a codec the session does not have */
	model_reset();
	memset(&s, 0, sizeof(s));
	CHECK(mfc_session_open(&s, &io, 2, WINDOW_BASE, WINDOW_BYTES, 1 << 20) == EINVAL && M.n_cmds == 0, "a codec that is neither: nothing sent");
	/* a crop at the right and the bottom, as 1080 rows in 1088 */
	model_reset();
	h = header_of(1920, 1088, 4, 2, 4);
	h.crop_b = 8;
	CHECK(start(&s, &h, 1 << 20) == 0 && s.crop_w == 1920 && s.crop_h == 1080 && s.crop_x == 0 && s.crop_y == 0, "1080 of 1088");
	/* a crop outside the picture */
	model_reset();
	h = header_of(640, 368, 4, 2, 3);
	h.crop_l = 400;
	h.crop_r = 240;
	CHECK(start(&s, &h, 1 << 20) == EINVAL && s.state == MFC_S_OPEN, "a crop that leaves nothing");
	/* the two readers disagree */
	model_reset();
	h = header_of(640, 368, 4, 2, 3);
	memset(&s, 0, sizeof(s));
	CHECK(mfc_session_open(&s, &io, MFC_STREAM_H264, WINDOW_BASE, WINDOW_BYTES, 1 << 20) == 0, "open");
	put_stream(&s, &h, sizeof(h));
	probe = probe_of(&h);
	probe.shown_height = 360;
	CHECK(mfc_session_header(&s, &io, sizeof(h), &probe) == EINVAL && strstr(said, "disagree") != NULL, "the readers disagree on the height");
	CHECK(s.state == MFC_S_OPEN && mfc_session_buffers(&s, &io) == ENXIO, "buffers after a refused header");
	CHECK(mfc_session_close(&s, &io) == 0, "close");
	model_reset();
	memset(&s, 0, sizeof(s));
	CHECK(mfc_session_open(&s, &io, MFC_STREAM_H264, WINDOW_BASE, WINDOW_BYTES, 1 << 20) == 0, "open");
	put_stream(&s, &h, sizeof(h));
	probe = probe_of(&h);
	probe.crop_left = 2;
	probe.shown_width -= 2;
	CHECK(mfc_session_header(&s, &io, sizeof(h), &probe) == EINVAL, "the readers disagree on the crop");
	/* sizes that are not sane */
	model_reset();
	h = header_of(640, 368, 4, 2, 3);
	h.scratch = 65u << 20;
	CHECK(start(&s, &h, 1 << 20) == EINVAL, "a scratch of 65 MB");
	model_reset();
	h = header_of(640, 368, 4, 2, 3);
	h.mv_count = 65;
	CHECK(start(&s, &h, 1 << 20) == EINVAL, "65 MV buffers");
	model_reset();
	h = header_of(640, 368, 40, 2, 3);
	h.mv_count = 5;
	CHECK(start(&s, &h, 1 << 20) == EINVAL, "40 frames to hold");
	model_reset();
	h = header_of(4112, 368, 4, 2, 3);
	CHECK(start(&s, &h, 1 << 20) == EINVAL, "4112 wide by the firmware");
	/* a header the firmware refuses: EBADMSG, the block in order */
	model_reset();
	h = header_of(640, 368, 4, 2, 3);
	h.refuse = 1;
	CHECK(start(&s, &h, 1 << 20) == EBADMSG && s.state == MFC_S_OPEN && !mfc_session_dead(&s), "a refused header");
	CHECK(mfc_session_close(&s, &io) == 0 && s.state == MFC_S_CLOSED, "close after it");
	/* a header too long for the stream buffer */
	model_reset();
	memset(&s, 0, sizeof(s));
	CHECK(mfc_session_open(&s, &io, MFC_STREAM_H264, WINDOW_BASE, WINDOW_BYTES, 8192) == 0, "open");
	CHECK(mfc_session_header(&s, &io, 8192 - MFC_STREAM_PAD + 1, NULL) == EFBIG, "a header a byte into the pad");
	CHECK(mfc_session_header(&s, &io, 0, NULL) == EFBIG, "no header");
	CHECK(M.n_cmds == 1, "a refused header reached the firmware");
	/* 32 slots at most */
	model_reset();
	h = header_of(176, 144, 31, 2, 3);
	h.mv_count = 5;
	CHECK(start(&s, &h, 1 << 20) == 0 && s.slots == 32, "slots %u", s.slots);
}

/* ---- 5: the ends ---- */

static void
test_ends(void)
{
	static struct client c;
	struct mfc_session s;
	struct hdr h = header_of(640, 368, 4, 2, 3);
	struct au a = { .magic = AU_MAGIC, .type = AU_IDR };
	struct mfc_frame_result r;
	bool finished;

	/* wrong states */
	memset(&s, 0, sizeof(s));
	CHECK(mfc_session_frame(&s, &io, 16, 0, 0, frame_y(0), frame_uv(0), &r) == ENXIO, "a frame with no session");
	CHECK(mfc_session_header(&s, &io, 16, NULL) == ENXIO && mfc_session_buffers(&s, &io) == ENXIO, "a header with no session");
	CHECK(mfc_session_close(&s, &io) == 0, "a close with no session");
	model_reset();
	CHECK(start(&s, &h, 256 << 10) == 0, "start");
	CHECK(mfc_session_open(&s, &io, MFC_STREAM_H264, WINDOW_BASE, WINDOW_BYTES, 1 << 20) == EBUSY, "an open over an open session");
	CHECK(mfc_session_header(&s, &io, 16, NULL) == ENXIO, "a second header");
	/* arguments of a frame */
	put_stream(&s, &a, sizeof(a));
	CHECK(mfc_session_frame(&s, &io, sizeof(a), 0, 0, 0, frame_uv(0), &r) == EINVAL, "a frame at 0");
	CHECK(mfc_session_frame(&s, &io, sizeof(a), 0, 0, frame_y(0) + 16, frame_uv(0), &r) == EINVAL, "a plane off its 256 bytes");
	CHECK(mfc_session_frame(&s, &io, sizeof(a), 0, 0, frame_y(0), frame_y(0), &r) == EINVAL, "both planes at one address");
	CHECK(mfc_session_frame(&s, &io, 0, 0, 0, frame_y(0), frame_uv(0), &r) == EINVAL, "no stream and no drain");
	CHECK(mfc_session_frame(&s, &io, 8, 0, MFC_FRAME_LAST, frame_y(0), frame_uv(0), &r) == EINVAL, "a drain with stream");
	CHECK(mfc_session_frame(&s, &io, mfc_session_stream_room(&s) + 1, 0, 0, frame_y(0), frame_uv(0), &r) == EFBIG, "an access unit a byte into the pad");
	CHECK(M.n_cmds == 3, "a refused frame reached the firmware (%u commands)", M.n_cmds);
	/* a held frame given again */
	CHECK(mfc_session_frame(&s, &io, sizeof(a), 1, MFC_FRAME_SYNC, frame_y(0), frame_uv(0), &r) == 0 && r.slot == 0 && (r.held & 1), "a first frame");
	a.type = AU_REF, a.poc = 4;
	put_stream(&s, &a, sizeof(a));
	CHECK(mfc_session_frame(&s, &io, sizeof(a), 2, 0, frame_y(0), frame_uv(0), &r) == EBUSY, "the same frame while the block holds it");
	CHECK(mfc_session_frame(&s, &io, sizeof(a), 2, 0, frame_y(1), frame_uv(0), &r) == EBUSY, "its chroma plane under another frame");
	CHECK(mfc_session_frame(&s, &io, sizeof(a), 2, 0, frame_uv(0), frame_y(1), &r) == EBUSY, "its chroma plane as a luma plane");
	CHECK(M.violations == 0, "a held frame reached the firmware: %s", M.why);
	CHECK(mfc_session_frame(&s, &io, sizeof(a), 2, 0, frame_y(1), frame_uv(1), &r) == 0 && r.slot == 1, "another frame");
	/* drained: no more frames, and the client is told nothing is held */
	finished = false;
	for (int k = 0; k < 10 && !finished; k++) {
		CHECK(mfc_session_frame(&s, &io, 0, 0, MFC_FRAME_LAST, frame_y(5 + k), frame_uv(5 + k), &r) == 0, "a drain call");
		finished = r.finished;
	}
	CHECK(finished && r.held == 0 && s.state == MFC_S_DONE, "drained");
	CHECK(mfc_session_frame(&s, &io, sizeof(a), 3, 0, frame_y(2), frame_uv(2), &r) == ENXIO, "a frame after the drain");
	CHECK(mfc_session_close(&s, &io) == 0, "close");

	/* the stream changes size */
	model_reset();
	CHECK(start(&s, &h, 256 << 10) == 0, "start");
	client_init(&c, &s);
	a.type = AU_IDR, a.poc = 0, a.flags = 0;
	CHECK(client_step(&c, &s, &a, 0, NULL, NULL) == 0, "a frame");
	a.flags = AU_RESIZE;
	CHECK(client_step(&c, &s, &a, 1, NULL, NULL) == ESTALE && s.state == MFC_S_DONE, "a size change (state %d)", s.state);
	a.flags = 0;
	CHECK(client_step(&c, &s, &a, 2, NULL, NULL) == ENXIO, "a frame after it");
	CHECK(mfc_session_close(&s, &io) == 0 && !mfc_session_dead(&s), "close after it");

	/* the firmware stops answering */
	model_reset();
	CHECK(start(&s, &h, 256 << 10) == 0, "start");
	client_init(&c, &s);
	a.flags = 0;
	CHECK(client_step(&c, &s, &a, 0, NULL, NULL) == 0, "a frame");
	a.flags = AU_HANG;
	CHECK(client_step(&c, &s, &a, 1, NULL, NULL) == EIO && mfc_session_dead(&s), "no answer: state %d", s.state);
	a.flags = 0;
	CHECK(client_step(&c, &s, &a, 2, NULL, NULL) == EIO, "a frame after no answer");
	CHECK(mfc_session_close(&s, &io) == EIO && mfc_session_dead(&s), "a close after no answer says the block still has the frames");
	CHECK(mfc_session_open(&s, &io, MFC_STREAM_H264, WINDOW_BASE, WINDOW_BYTES, 1 << 20) == EIO, "an open on a dead block");

	/* an answer the protocol does not have */
	model_reset();
	CHECK(start(&s, &h, 256 << 10) == 0, "start");
	client_init(&c, &s);
	a.flags = AU_ODD;
	CHECK(client_step(&c, &s, &a, 0, NULL, NULL) == EIO && mfc_session_dead(&s), "an odd answer: state %d", s.state);

	/* a close the firmware refuses, and one it does not answer */
	model_reset();
	CHECK(start(&s, &h, 256 << 10) == 0, "start");
	close_refused = true;
	CHECK(mfc_session_close(&s, &io) == EIO && mfc_session_dead(&s), "a refused close");
	model_reset();
	CHECK(start(&s, &h, 256 << 10) == 0, "start");
	close_silent = true;
	CHECK(mfc_session_close(&s, &io) == EIO && mfc_session_dead(&s), "a close with no answer");

	/* an open the firmware does not answer */
	model_reset();
	memset(&s, 0, sizeof(s));
	M.open = true;          /* the model refuses a second instance: ERR, the block in order */
	CHECK(mfc_session_open(&s, &io, MFC_STREAM_H264, WINDOW_BASE, WINDOW_BYTES, 1 << 20) == EBADMSG && s.state == MFC_S_CLOSED, "a refused open");

}

/* a frame the firmware shows with planes that are not one frame's: only a close is left of the session, and the block is not dead */
static void
test_shown_not_ours(void)
{
	for (int which = 0; which < 2; which++) {
		struct mfc_session s;
		struct hdr h = header_of(320, 240, 2, 0, 1);
		struct au a = { .magic = AU_MAGIC, .type = AU_IDR };
		struct mfc_frame_result r;

		model_reset();
		CHECK(start(&s, &h, 256 << 10) == 0, "start");
		put_stream(&s, &a, sizeof(a));
		CHECK(mfc_session_frame(&s, &io, sizeof(a), 0, MFC_FRAME_SYNC, frame_y(0), frame_uv(0), &r) == 0 && r.shown && r.shown_slot == 0 &&
		    !r.shown_damaged, "a frame shown");
		a.type = AU_REF, a.poc = 4;
		put_stream(&s, &a, sizeof(a));
		M.lie_shown_uv = which == 0;
		M.lie_shown_y = which == 1;
		CHECK(mfc_session_frame(&s, &io, sizeof(a), 1, 0, frame_y(1), frame_uv(1), &r) == EIO && !r.shown, "a frame shown with a %s plane that is no frame's",
		    which == 0 ? "chroma" : "luma");
		CHECK(s.state == MFC_S_DONE && !mfc_session_dead(&s), "state %d", s.state);
		CHECK(mfc_session_frame(&s, &io, sizeof(a), 2, 0, frame_y(2), frame_uv(2), &r) == ENXIO, "a frame after it");
		CHECK(mfc_session_close(&s, &io) == 0 && s.state == MFC_S_CLOSED, "close after it");
	}
}

/*
 * A picture shown from a frame the block had let go of. The firmware and the session then no longer agree on who has
 * which frame (the client may have that memory in use for something else), so it is not shown, damaged or not: the
 * session is over, as for any shown frame that is not ours.
 */
static void
test_shown_let_go(void)
{
	struct mfc_session s;
	struct hdr h = header_of(320, 240, 4, 0, 2);
	struct au a = { .magic = AU_MAGIC, .type = AU_IDR };
	struct mfc_frame_result r;

	current = "a frame let go of, shown";
	model_reset();
	CHECK(start(&s, &h, 256 << 10) == 0, "start");
	put_stream(&s, &a, sizeof(a));
	CHECK(mfc_session_frame(&s, &io, sizeof(a), 0, MFC_FRAME_SYNC, frame_y(0), frame_uv(0), &r) == 0 && r.slot == 0, "the first frame");
	a.type = AU_REF, a.poc = 2;
	put_stream(&s, &a, sizeof(a));
	CHECK(mfc_session_frame(&s, &io, sizeof(a), 1, 0, frame_y(1), frame_uv(1), &r) == 0 && r.slot == 1 && (r.held & 3) == 3, "the second, both held (%#x)",
	    r.held);
	/* a sync frame: the two before it are referenced no more, and were shown: the block lets go of them */
	a.type = AU_IDR, a.poc = 0;
	put_stream(&s, &a, sizeof(a));
	CHECK(mfc_session_frame(&s, &io, sizeof(a), 2, MFC_FRAME_SYNC, frame_y(2), frame_uv(2), &r) == 0 && r.slot == 2 && (r.held & 3) == 0,
	    "a sync frame, the first two let go (slot %d, held %#x)", r.slot, r.held);
	/* the next frame takes slot 0; slot 1 has no frame now, and the firmware shows a picture from where slot 1's was */
	a.type = AU_REF, a.poc = 2;
	put_stream(&s, &a, sizeof(a));
	M.lie_shown_at = frame_y(1);
	CHECK(mfc_session_frame(&s, &io, sizeof(a), 3, 0, frame_y(3), frame_uv(3), &r) == EIO && !r.shown, "a picture shown from a frame let go of");
	CHECK(s.state == MFC_S_DONE && !mfc_session_dead(&s), "state %d", s.state);
	CHECK(mfc_session_close(&s, &io) == 0, "close after it");
	CHECK(M.violations == 0, "the model: %s", M.why);
}

/*
 * ---- 8: an access unit too large for the stream buffer is not decoded, and the pictures after it, which lean on one
 * the block never had, are marked until the next sync frame ----
 */
static void
test_too_large(void)
{
	struct mfc_session s;
	struct hdr h = header_of(320, 240, 4, 0, 2);
	struct au a = { .magic = AU_MAGIC, .type = AU_IDR };
	struct mfc_frame_result r;
	uint32_t shown = 0, damaged = 0;
	bool finished = false;

	current = "an access unit too large";
#define STEP(call, what) do { \
		CHECK((call) == 0, what); \
		if (r.shown) { \
			shown |= 1u << r.shown_tag; \
			damaged |= r.shown_damaged ? 1u << r.shown_tag : 0; \
		} \
	} while (0)
	model_reset();
	CHECK(start(&s, &h, 256 << 10) == 0, "start");
	put_stream(&s, &a, sizeof(a));
	STEP(mfc_session_frame(&s, &io, sizeof(a), 1, MFC_FRAME_SYNC, frame_y(0), frame_uv(0), &r), "the first frame");
	CHECK(mfc_session_frame(&s, &io, mfc_session_stream_room(&s) + 1, 2, 0, frame_y(1), frame_uv(1), &r) == EFBIG && r.slot < 0 && !r.shown,
	    "an access unit a byte into the pad");
	a.type = AU_REF, a.poc = 4;
	put_stream(&s, &a, sizeof(a));
	STEP(mfc_session_frame(&s, &io, sizeof(a), 3, 0, frame_y(1), frame_uv(1), &r), "the frame after it");
	a.type = AU_IDR, a.poc = 0;
	put_stream(&s, &a, sizeof(a));
	STEP(mfc_session_frame(&s, &io, sizeof(a), 4, MFC_FRAME_SYNC, frame_y(2), frame_uv(2), &r), "a sync frame");
	a.type = AU_REF, a.poc = 2;
	put_stream(&s, &a, sizeof(a));
	STEP(mfc_session_frame(&s, &io, sizeof(a), 5, 0, frame_y(3), frame_uv(3), &r), "the frame after the sync frame");
	for (int k = 0; k < 10 && !finished; k++) {
		STEP(mfc_session_frame(&s, &io, 0, 0, MFC_FRAME_LAST, frame_y(5 + k), frame_uv(5 + k), &r), "a drain call");
		finished = r.finished;
	}
#undef STEP
	CHECK(finished && shown == 0x3a, "every frame decoded was shown (%#x)", shown);
	CHECK(damaged == 0x08, "only the frame after the missing one is marked (%#x)", damaged);
	CHECK(s.n_errors == 1, "the missing access unit counted (%u)", s.n_errors);
	CHECK(mfc_session_close(&s, &io) == 0, "close");
	CHECK(M.violations == 0, "the model: %s", M.why);
}

/* the frames' pool: the lowest free piece, nothing for a frame larger than a piece, a piece still mapped never again */
static void
test_pool(void)
{
	struct mfc_pool p;
	uint32_t i;

	current = "the frames' pool";
	/* a piece holds the largest frame the pool is for, each plane rounded to a 4 KB page */
	CHECK(2088960u + 1075200u <= MFC_POOL_PIECE && ((2088960u + 4095u) & ~4095u) + ((1075200u + 4095u) & ~4095u) <= MFC_POOL_PIECE,
	    "a 1920x1088 frame fits a piece (%#x)", MFC_POOL_PIECE);
	CHECK(MFC_POOL_PIECE % 4096 == 0 && MFC_POOL_PIECES <= 32, "a piece is whole pages, the pieces fit the bits");
	mfc_pool_set(&p, 99);
	CHECK(p.pieces == MFC_POOL_PIECES, "no more pieces than the pool has (%u)", p.pieces);
	mfc_pool_set(&p, 3);
	CHECK(p.pieces == 3 && mfc_pool_free(&p) == 3, "three pieces were had at boot");
	CHECK(mfc_pool_take(&p, 0) == -1, "no piece for nothing");
	CHECK(mfc_pool_take(&p, MFC_POOL_PIECE + 1) == -1 && mfc_pool_free(&p) == 3, "no piece for a frame larger than one");
	CHECK(mfc_pool_take(&p, MFC_POOL_PIECE) == 0, "a frame of exactly a piece");
	CHECK(mfc_pool_take(&p, 4096) == 1 && mfc_pool_take(&p, 4096) == 2, "the lowest free piece, each once");
	CHECK(mfc_pool_take(&p, 4096) == -1 && mfc_pool_free(&p) == 0, "none when all are frames'");
	CHECK(!mfc_pool_give(&p, 3, false) && !mfc_pool_give(&p, 31, false) && !mfc_pool_give(&p, 32, false) && p.taken == 7,
	    "a piece the pool does not have is not given back");
	CHECK(mfc_pool_give(&p, 1, false) && mfc_pool_free(&p) == 1, "a piece back");
	CHECK(!mfc_pool_give(&p, 1, false) && !mfc_pool_give(&p, 1, true) && p.lost == 0, "not twice");
	CHECK(mfc_pool_take(&p, 8192) == 1, "and it is the next frame's");
	CHECK(mfc_pool_give(&p, 0, true) && p.lost == 1 && mfc_pool_free(&p) == 0, "a piece back that somebody still maps");
	CHECK(mfc_pool_take(&p, 4096) == -1, "is no frame's again");
	CHECK(mfc_pool_give(&p, 2, false) && mfc_pool_give(&p, 1, false) && mfc_pool_free(&p) == 2, "the others back");
	CHECK(mfc_pool_take(&p, 4096) == 1 && mfc_pool_take(&p, 4096) == 2 && mfc_pool_take(&p, 4096) == -1, "two pieces are left");
	/* every order of sixteen pieces: each piece one frame's at a time */
	mfc_pool_set(&p, MFC_POOL_PIECES);
	for (i = 0; i < 4 * MFC_POOL_PIECES; i++) {
		int got = mfc_pool_take(&p, 1 + i * 1000);
		uint32_t before = p.taken;
		CHECK(i < MFC_POOL_PIECES ? got == (int)i : got == -1, "take %u gives %d", i, got);
		if (i >= MFC_POOL_PIECES) {
			uint32_t back = (i * 7) % MFC_POOL_PIECES;
			CHECK(mfc_pool_give(&p, back, false) && mfc_pool_take(&p, 4096) == (int)back && p.taken == before,
			    "piece %u back and taken again", back);
		}
	}
	mfc_pool_set(&p, 0);
	CHECK(mfc_pool_take(&p, 4096) == -1 && mfc_pool_free(&p) == 0, "no pool, no piece");
}

/* S10 port: the length of a row: as asked for, given to the firmware, and what the planes are counted from */
static void
test_rows(void)
{
	static const struct { uint32_t width, height, align, stride; } t[] = {
		{ 176, 144, 16, 176 }, { 176, 144, 64, 192 }, { 854, 480, 16, 864 }, { 854, 480, 64, 896 }, { 1920, 1088, 64, 1920 },
		{ 640, 368, 64, 640 }, { 1080, 1920, 64, 1088 }, { 64, 64, 256, 256 },
	};
	const uint32_t before = rows_of;
	struct mfc_session s;

	for (unsigned i = 0; i < sizeof(t) / sizeof(t[0]); i++) {
		struct hdr h = header_of(t[i].width, t[i].height, 4, 2, 3);
		const uint32_t rows = (t[i].height + 15) & ~15u;

		h.extra0 = h.extra1 = 64;       /* what the firmware asks past the last row */
		const uint64_t own = (t[i].width + 15) & ~15u, least = (own * rows + 64) * t[i].stride, held = (uint64_t)t[i].stride * ((rows + 31) & ~31u);
		rows_of = t[i].align;
		model_reset();
		CHECK(start(&s, &h, 256 << 10) == 0 && M.violations == 0, "%ux%u in rows of %u: %s", t[i].width, t[i].height, t[i].align, M.why);
		CHECK(s.stride == t[i].stride && s.crop_w == t[i].width, "%ux%u in rows of %u: %u", t[i].width, t[i].height, t[i].align, s.stride);
		CHECK(s.plane0 == MFC_ROUND_UP(held * own >= least ? held : (least + own - 1) / own, 256) && s.plane1 == MFC_ROUND_UP(t[i].stride * (rows / 2 + 16), 256) &&
		    s.rows * s.stride >= s.plane0, "planes %u %u, rows %u", s.plane0, s.plane1, s.rows);
		CHECK(mfc_session_close(&s, &io) == 0, "close");
	}
	rows_of = before;
	memset(&s, 0, sizeof(s));
	CHECK(mfc_session_rows_of(&s, 64) == ENXIO, "rows for no session");
	CHECK(mfc_session_open(&s, &io, MFC_STREAM_H264, WINDOW_BASE, WINDOW_BYTES, 1 << 20) == 0, "open");
	CHECK(mfc_session_rows_of(&s, 0) == EINVAL && mfc_session_rows_of(&s, 8) == EINVAL && mfc_session_rows_of(&s, 48) == EINVAL &&
	    mfc_session_rows_of(&s, 512) == EINVAL && s.row_align == 0, "rows of no use taken");
	CHECK(mfc_session_rows_of(&s, 64) == 0 && s.row_align == 64, "rows of 64");
	CHECK(mfc_session_close(&s, &io) == 0, "close");
}

/* S10 port, round 177: ten bits a sample: two bytes each, in rows, planes and what the firmware asks for at the least */
static void
test_ten_bits(void)
{
	static const struct { uint32_t width, height, align, stride; } t[] = {
		{ 176, 144, 64, 384 }, { 854, 480, 16, 1728 }, { 854, 480, 64, 1728 }, { 1920, 1088, 64, 3840 }, { 1080, 1920, 64, 2176 }, { 3840, 2160, 64, 7680 },
	};
	const uint32_t before = rows_of;
	struct mfc_session s;

	start_codec = MFC_STREAM_HEVC;
	for (unsigned i = 0; i < sizeof(t) / sizeof(t[0]); i++) {
		struct hdr h = header_of(t[i].width, t[i].height, 4, 2, 3);
		const uint32_t rows = (t[i].height + 15) & ~15u;

		h.ten = 1;
		h.extra0 = h.extra1 = 64;
		rows_of = t[i].align;
		model_reset();
		for (uint32_t r = 0xF578; r <= 0xF584; r += 4) M.reg[r / 4] = 0x1234;      /* what somebody else left there */
		CHECK(start(&s, &h, 256 << 10) == 0 && M.violations == 0 && s.wide, "ten bits, %ux%u in rows of %u: %s", t[i].width, t[i].height, t[i].align, M.why);
		CHECK(s.stride == t[i].stride && s.plane0 >= s.stride * rows + 64 && s.plane1 >= s.stride * rows / 2 + 64, "ten bits: %u, %u, %u", s.stride, s.plane0, s.plane1);
		CHECK(mfc_session_close(&s, &io) == 0, "close");
	}
	/* the reader sees ten bits, the firmware does not */
	struct hdr h = header_of(640, 368, 4, 2, 3);
	h.ten = 2;
	model_reset();
	CHECK(start(&s, &h, 256 << 10) == EINVAL && s.state == MFC_S_OPEN && strstr(said, "ten bits") != NULL, "a firmware that sees eight bits: %s", said);
	CHECK(mfc_session_close(&s, &io) == 0, "close");
	start_codec = MFC_STREAM_H264;
	rows_of = before;
}

int
main(void)
{
	for (rows_of = 16; rows_of <= 64; rows_of *= 4) {
		test_layout();
		test_header();
		test_streams();
		test_given_up();
		test_late_same_address();
		test_ends();
		test_shown_not_ours();
		test_shown_let_go();
		test_too_large();
		test_pool();
	}
	rows_of = 16;
	test_rows();
	test_ten_bits();
	printf("mfc_session_test: %lu checks, %lu failed\n", checks, failed);
	return failed != 0;
}
