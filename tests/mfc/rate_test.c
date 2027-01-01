/* SPDX-License-Identifier: BSD-2-Clause
 * S10 port, round 177: what the video block takes and how fast it runs (tests/test_mfc_rate.py). The parameter sets are real ones, of
 * a graphics card's encoder. */
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "hakios.mfc_stream.h"
#include "b2l_mfc_rate.h"
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); exit(1); } } while (0)

static const uint8_t hevc10[] = {        /* 3840 x 2160, Main 10, level 5 */
	0x00, 0x00, 0x00, 0x01, 0x42, 0x01, 0x01, 0x02, 0x20, 0x00, 0x00, 0x03, 0x00, 0x90, 0x00, 0x00, 0x03, 0x00, 0x00, 0x03,
	0x00, 0x96, 0xa0, 0x01, 0xe0, 0x20, 0x02, 0x20, 0x7c, 0x4b, 0x65, 0x97, 0x4a, 0x42, 0x11, 0x91, 0x7f, 0xe3, 0x01, 0x6a, 0x12, 0x20, 0x12, 0x08,
	0x00, 0x00, 0x03, 0x00, 0x08, 0x00, 0x00, 0x03, 0x00, 0xf0, 0x40 };
static const uint8_t hevc10_1080[] = {   /* 1920 x 1080, Main 10 */
	0x00, 0x00, 0x00, 0x01, 0x42, 0x01, 0x01, 0x02, 0x20, 0x00, 0x00, 0x03, 0x00, 0x90, 0x00, 0x00, 0x03, 0x00, 0x00, 0x03, 0x00, 0x78, 0xa0, 0x03,
	0xc0, 0x80, 0x11, 0x07, 0xca, 0xd9, 0x65, 0xd2, 0x90, 0x84, 0x64, 0x5f, 0xf8, 0xc0, 0x5a, 0x84, 0x88, 0x04, 0x82, 0x00, 0x00, 0x03, 0x00, 0x02,
	0x00, 0x00, 0x03, 0x00, 0x3c, 0x10 };
static const uint8_t h264[] = {          /* 3840 x 2160, High, level 5.1 */
	0x00, 0x00, 0x00, 0x01, 0x67, 0x64, 0x00, 0x33, 0xac, 0x2b, 0x20, 0x07, 0x80, 0x08, 0x7d, 0x80, 0x88, 0x00, 0x00, 0x1f, 0x40, 0x00, 0x07, 0x53,
	0x04, 0x20 };

#define ROOM            (0x2000000ull - 0x108000)       /* the window less the firmware: b2l_mfc.c */
#define SCRATCH         (4ull << 20)
#define MB              (1ull << 20)

static struct mfc_stream_info
made(uint32_t codec, uint32_t w, uint32_t h, uint32_t depth, uint32_t dpb)
{
	return (struct mfc_stream_info){ .codec = codec, .profile = 1, .level = 150, .width = w, .height = h, .shown_width = w, .shown_height = h, .depth_luma = depth,
		.depth_chroma = depth, .chroma = 1, .dpb = dpb };
}

int
main(void)
{
	const struct mfc_limits most = { .frames_ram = 448 * MB, .places = 32, .place_bytes = 16u << 20, .wide = true };
	const struct mfc_limits small = { .frames_ram = 256 * MB, .places = 32, .place_bytes = 16u << 20, .wide = true };
	const struct mfc_limits eight = { .frames_ram = 448 * MB, .places = 32, .place_bytes = 16u << 20 };
	struct mfc_stream_info s;

	/* real streams */
	CHECK(mfc_stream_probe(MFC_STREAM_HEVC, hevc10, sizeof(hevc10), &s) == 0 && s.shown_width == 3840 && s.shown_height == 2160 && s.depth_luma == 10 && s.depth_chroma == 10);
	CHECK(mfc_stream_verdict_with(&s, ROOM, SCRATCH, &most) == MFC_TAKE && mfc_stream_verdict_with(&s, ROOM, SCRATCH, &eight) == MFC_LEAVE_DEPTH);
	CHECK(mfc_stream_verdict_zc(&s, ROOM, SCRATCH) == MFC_LEAVE_DEPTH && mfc_stream_verdict_with(&s, ROOM, SCRATCH, &small) == MFC_LEAVE_FRAMES);
	CHECK(mfc_stream_places(&s, 16u << 20) == 2 && mfc_stream_frame_bytes(&s) > 24 * MB && mfc_session_recent(&s, 448 * MB) == 4);
	CHECK(mfc_session_frame_ram(&s) + 16384 >= (s.dpb + 3 + 6) * mfc_stream_frame_bytes(&s) && mfc_session_frame_ram(&s) < 448 * MB);
	CHECK(mfc_stream_probe(MFC_STREAM_HEVC, hevc10_1080, sizeof(hevc10_1080), &s) == 0 && s.shown_width == 1920 && s.shown_height == 1080 && s.depth_luma == 10);
	CHECK(mfc_stream_verdict_with(&s, ROOM, SCRATCH, &most) == MFC_TAKE && mfc_stream_places(&s, 16u << 20) == 1 && mfc_session_recent(&s, 448 * MB) == 10);
	CHECK(mfc_stream_probe(MFC_STREAM_H264, h264, sizeof(h264), &s) == 0 && s.shown_width == 3840 && s.shown_height == 2160 && s.level == 51 && s.dpb >= 1 && s.dpb <= 5);
	CHECK(mfc_stream_verdict_with(&s, ROOM, SCRATCH, &most) == MFC_TAKE && mfc_stream_verdict_zc(&s, ROOM, SCRATCH) == MFC_LEAVE_FRAMES);
	/* the most a 4K stream of level 5.1 may hold back, in the block's 32 MB */
	s.dpb = 5;
	CHECK(mfc_stream_verdict_with(&s, ROOM, SCRATCH, &most) == MFC_TAKE && mfc_session_window_bytes(&s, 3840 * 2176 * 3 / 2, SCRATCH) > ROOM);
	/* a stream buffer is never under what a level lets a picture be: raw over 2 */
	static const uint32_t sizes[][2] = { { 176, 144 }, { 1920, 1080 }, { 2560, 1440 }, { 3840, 2160 }, { 4096, 2304 } };
	for (unsigned i = 0; i < 5; i++) {
		s = made(MFC_STREAM_H264, sizes[i][0], (sizes[i][1] + 15) & ~15u, 8, 4);
		CHECK(mfc_stream_buffer_bytes(&s) >= (uint64_t)s.width * s.height * 3 / 4 + MFC_STREAM_PAD);
		CHECK(i >= 3 || mfc_stream_buffer_bytes(&s) >= (uint64_t)s.width * s.height * 3 / 2 + MFC_STREAM_PAD);  /* as it always was */
	}
	/* what the block cannot do, whatever is allowed */
	s = made(MFC_STREAM_H264, 1920, 1088, 10, 4); CHECK(mfc_stream_verdict_with(&s, ROOM, SCRATCH, &most) == MFC_LEAVE_DEPTH);
	s = made(MFC_STREAM_HEVC, 1920, 1080, 12, 4); CHECK(mfc_stream_verdict_with(&s, ROOM, SCRATCH, &most) == MFC_LEAVE_DEPTH);
	s = made(MFC_STREAM_HEVC, 1920, 1080, 10, 4); s.depth_chroma = 8; CHECK(mfc_stream_verdict_with(&s, ROOM, SCRATCH, &most) == MFC_LEAVE_DEPTH);
	s = made(MFC_STREAM_HEVC, 1920, 1080, 10, 4); s.chroma = 2; CHECK(mfc_stream_verdict_with(&s, ROOM, SCRATCH, &most) == MFC_LEAVE_CHROMA);
	s = made(MFC_STREAM_HEVC, 4104, 2160, 8, 4); CHECK(mfc_stream_verdict_with(&s, ROOM, SCRATCH, &most) == MFC_LEAVE_SIZE);
	/* sixteen frames of 25 MB: not in the block's places, however much memory there is */
	s = made(MFC_STREAM_HEVC, 3840, 2160, 10, 16);
	CHECK(mfc_stream_verdict_with(&s, ROOM, SCRATCH, &most) == MFC_LEAVE_FRAMES);
	const struct mfc_limits endless = { .frames_ram = 1ull << 40, .places = 32, .place_bytes = 16u << 20, .wide = true };
	CHECK(mfc_stream_verdict_with(&s, ROOM, SCRATCH, &endless) == MFC_LEAVE_FRAMES);
	s.dpb = 13; CHECK(mfc_stream_verdict_with(&s, ROOM, SCRATCH, &endless) == MFC_TAKE);
	/* the frames kept for a player: 64 MB of them, 20 at most, 6 at least (4 of the largest), and never out of what the session needs */
	s = made(MFC_STREAM_H264, 640, 368, 8, 4); CHECK(mfc_session_recent(&s, 448 * MB) == 20);
	s = made(MFC_STREAM_H264, 1920, 1088, 8, 4); CHECK(mfc_session_recent(&s, 448 * MB) == 20 && mfc_session_recent(&s, mfc_session_frame_ram(&s)) == 6);
	CHECK(mfc_session_recent(&s, mfc_session_frame_ram(&s) + 10 * MB) == 9 && mfc_session_recent(&s, 0) == 6);
	s = made(MFC_STREAM_H264, 2560, 1440, 8, 4); CHECK(mfc_session_recent(&s, 448 * MB) == 12);
	s = made(MFC_STREAM_HEVC, 3840, 2160, 8, 5); CHECK(mfc_session_recent(&s, 448 * MB) == 5);

	/* the clock */
	struct b2l_mfc_load l = { .width = 1920, .height = 1080, .fps = 60, .frame_bytes = 3200000 };
	CHECK(b2l_mfc_khz_for(&l) == 267000);                   /* as since round 174 */
	l.fps = 0; CHECK(b2l_mfc_khz_for(&l) == 267000);
	l.fps = 240; CHECK(b2l_mfc_khz_for(&l) == 666000);
	l.fps = 60; l.wide = true; l.frame_bytes *= 2; CHECK(b2l_mfc_khz_for(&l) == 267000);
	l = (struct b2l_mfc_load){ .width = 3840, .height = 2160, .frame_bytes = 12600000 };
	CHECK(b2l_mfc_khz_for(&l) == 666000);                   /* not known: the most */
	l.fps = 24; CHECK(b2l_mfc_khz_for(&l) == 267000);
	l.fps = 30; CHECK(b2l_mfc_khz_for(&l) == 400000);       /* our own time counted: 13 % of it */
	l.fps = 60; CHECK(b2l_mfc_khz_for(&l) == 666000);
	l.wide = true; l.frame_bytes *= 2;
	l.fps = 24; CHECK(b2l_mfc_khz_for(&l) == 400000);
	l.fps = 30; CHECK(b2l_mfc_khz_for(&l) == 534000 || b2l_mfc_khz_for(&l) == 400000);
	l.fps = 60; CHECK(b2l_mfc_khz_for(&l) == 666000);
	l = (struct b2l_mfc_load){ .width = 3840, .height = 2160, .fps = 24, .frame_bytes = 12600000, .bits = 80000000 };
	CHECK(b2l_mfc_khz_for(&l) == 267000);
	l.bits = 120000000; CHECK(b2l_mfc_khz_for(&l) == 400000);
	l.bits = 180000000; CHECK(b2l_mfc_khz_for(&l) == 534000);
	l.bits = 400000000; CHECK(b2l_mfc_khz_for(&l) == 666000);
	/* encoding (round 179): twice the work of decoding. 1080p stays at the rate a car's picture has, 4K at 30 does not. */
	l = (struct b2l_mfc_load){ .width = 1920, .height = 1080, .fps = 30, .frame_bytes = 3133440, .encode = true };
	CHECK(b2l_mfc_khz_for(&l) == 267000);
	l.wide = true; l.frame_bytes *= 2; CHECK(b2l_mfc_khz_for(&l) == 267000);
	l.wide = false; l.frame_bytes /= 2; l.fps = 60; CHECK(b2l_mfc_khz_for(&l) == 267000);
	l = (struct b2l_mfc_load){ .width = 3840, .height = 2160, .fps = 30, .frame_bytes = 12600000, .encode = true };
	CHECK(b2l_mfc_khz_for(&l) == 534000);
	/* more of anything is never slower */
	for (uint32_t w = 64; w <= 4096; w += 224) for (uint32_t fps = 1; fps < 250; fps += 7) {
		struct b2l_mfc_load a = { .width = w, .height = w * 9 / 16, .fps = fps, .frame_bytes = w * w }, b = a;
		b.fps += 7; CHECK(b2l_mfc_khz_for(&b) >= b2l_mfc_khz_for(&a));
		b = a; b.wide = true; CHECK(b2l_mfc_khz_for(&b) >= b2l_mfc_khz_for(&a));
		b = a; b.bits = 100000000; CHECK(b2l_mfc_khz_for(&b) >= b2l_mfc_khz_for(&a));
	}
	printf("the video block's limits and its clock: all right\n");
	return 0;
}
