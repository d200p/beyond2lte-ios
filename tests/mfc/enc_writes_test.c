/* SPDX-License-Identifier: BSD-2-Clause
 * S10 port, round 177: every word the kernel says to the video block for a session of H.264, in its order, as one number each
 * (tests/test_mfc_enc_same.py). The numbers are those of round 176's bsd/dev/mfc/b2l_mfc_enc.h, before HEVC came into it: CarPlay's
 * picture goes this way, it works, and it has to go on the same. Then what an HEVC session says, against Samsung's rules. */
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "b2l_mfc_enc.h"
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); exit(1); } } while (0)

static uint32_t reg[0x10000 / 4], said, words, last_command;
static void hear(uint32_t a, uint32_t b, uint32_t c) { const uint32_t v[3] = { a, b, c }; for (int i = 0; i < 12; i++) said = (said ^ (v[i / 4] >> (i % 4 * 8) & 255)) * 16777619u; words++; }
static uint32_t rd(void *ctx, uint32_t r) { (void)ctx; hear(1, r, 0); return reg[r / 4]; }
static void wr(void *ctx, uint32_t r, uint32_t v) { (void)ctx; hear(2, r, v); reg[r / 4] = v; }
static void clear(void *ctx, uint32_t at, uint32_t bytes) { (void)ctx; hear(3, at, bytes); }
static void tell(void *ctx, const char *text) { (void)ctx; (void)text; }
static uint32_t
answer(void *ctx, uint32_t ms, bool patient, uint32_t *error)
{
	(void)ctx;
	hear(4, ms, patient);
	*error = 0;
	last_command = reg[MFC_R_HOST2RISC_CMD / 4];
	switch (last_command) {
	case MFC_H2R_OPEN_INSTANCE: reg[MFC_R_RET_INSTANCE_ID / 4] = 3; return MFC_R2H_OPEN_INSTANCE;
	case MFC_H2R_SEQ_HEADER: reg[MFC_R_E_STREAM_SIZE / 4] = 28; reg[MFC_R_E_NUM_DPB / 4] = 2; reg[MFC_R_E_MIN_SCRATCH / 4] = 14001; return MFC_R2H_SEQ_DONE;
	case MFC_H2R_INIT_BUFFERS: return MFC_R2H_INIT_BUFFERS;
	case MFC_H2R_NAL_START: reg[MFC_R_E_STREAM_SIZE / 4] = 4000; reg[MFC_R_E_SLICE_TYPE / 4] = 2; reg[MFC_R_E_ENCODED_SOURCE / 4] = reg[MFC_R_E_SOURCE_FIRST / 4]; return MFC_R2H_FRAME_DONE;
	default: return MFC_R2H_CLOSE_INSTANCE;
	}
}
static const struct mfc_io io = { .rd = rd, .wr = wr, .answer = answer, .clear = clear, .say = tell };

/* a whole session: its settings, buffers, six pictures (the fourth a key one, the fifth at another rate), its end */
static uint32_t
session(struct mfc_enc_settings s, struct mfc_enc *e, bool settle)
{
	struct mfc_enc_result r;

	memset(reg, 0, sizeof(reg)); memset(e, 0, sizeof(*e));
	said = 2166136261u; words = 0;
	CHECK(!settle || mfc_enc_settle(&s));
	hear(s.level, s.bitrate, mfc_enc_open_bytes(&s));
	CHECK(mfc_enc_open(e, &io, &s, 0x20000000) == 0);
	hear(e->luma, e->chroma, e->me); hear(e->scratch, e->codec_bytes, e->stream_bytes);
	CHECK(mfc_enc_buffers(e, &io, 0x20800000) == 0);
	for (uint32_t i = 0; i < 6; i++) CHECK(mfc_enc_frame(e, &io, 0x30000000 + (i & 1) * 0x1000000, 0x30800000 + (i & 1) * 0x1000000, i == 3 ? MFC_ENC_KEY : 0,
	    i * 11, i == 4 ? 3000000 : 0, &r) == 0 && r.bytes == 4000);
	CHECK(mfc_enc_close(e, &io) == 0);
	return said;
}

int
main(int argc, char **argv)
{
	static const struct { const char *what; struct mfc_enc_settings s; uint32_t words, said; } known[] = {
		/* the car's, as boots 187 to 191 had it: 1920 x 640, 5 Mbit/s at the most, main, levels 0 to 255, colours 1 13 6 */
		{ "CarPlay's picture", { .width = 1920, .height = 640, .y_stride = 1920, .uv_stride = 1920, .bitrate = 5000000, .fps = 30, .profile = 1, .constant = 1,
		    .full_range = 1, .primaries = 1, .transfer = 13, .matrix = 6 }, 238, 0x9307aaa6u },
		{ "a wide car's at 60", { .width = 2560, .height = 1080, .y_stride = 2560, .uv_stride = 2560, .bitrate = 8000000, .fps = 60, .profile = 2, .constant = 1,
		    .primaries = 1, .transfer = 1, .matrix = 1 }, 238, 0xcac415b6u },
		{ "the block's own test", { .width = 320, .height = 192, .y_stride = 320, .uv_stride = 320, .bitrate = 1000000, .fps = 30, .profile = 2, .constant = 1,
		    .primaries = 1, .transfer = 1, .matrix = 1 }, 238, 0xd23dc165u },
		{ "a film", { .width = 1920, .height = 1080, .y_stride = 1984, .uv_stride = 1984, .bitrate = 17000000, .fps = 30, .profile = 2 }, 238, 0xf8af20b5u },
		{ "baseline", { .width = 1280, .height = 720, .y_stride = 1280, .uv_stride = 1280, .bitrate = 1, .profile = 3, .level = 40 }, 238, 0x58a1c8d6u },
	};
	struct mfc_enc e;

	(void)argv;
	for (unsigned i = 0; i < sizeof(known) / sizeof(known[0]); i++) {
		const uint32_t now = session(known[i].s, &e, true);
		if (argc > 1) printf("%u 0x%08xu\n", words, now);
		else if (now != known[i].said || words != known[i].words) { printf("FAIL: %s: %u words, %#x, where round 176 said %u and %#x\n", known[i].what, words, now, known[i].words, known[i].said); return 1; }
	}

	struct mfc_enc_settings s = { .width = 1920, .height = 1080, .y_stride = 1920, .uv_stride = 1920, .bitrate = 8000000, .fps = 30, .primaries = 1, .transfer = 1, .matrix = 1, .hevc = true };
	CHECK(session(s, &e, true) != 0 && (reg[MFC_R_CODEC_TYPE / 4] & 0xffff) == 26 && reg[MFC_R_CONTEXT_MEM_SIZE / 4] == 0xC800);
	CHECK(reg[MFC_R_E_PROFILE / 4] == 40 << 8 && reg[MFC_R_E_HEVC_OPTIONS / 4] == 0x8050D211 && reg[MFC_R_E_HEVC_REFRESH / 4] == 0 && reg[MFC_R_E_HEVC_OPTIONS_2 / 4] == 0);
	CHECK(reg[MFC_R_E_LUMA_DPB / 4] == 0x20800000 + 14080 && reg[MFC_R_E_SIGNAL_TYPE / 4] == 0x81010101);   /* 14001 of scratch to 256 */
	CHECK(e.luma == 1920 * 1088 + 64 && e.chroma == 1920 * 544 + 64 && e.me == ((63 * 37 * 32 + (34 * 128 + 2304) * 63 / 4 + 255) & ~255u));
	CHECK(reg[MFC_R_E_H264_OPTIONS / 4] == 0x3011);  /* the first settings', and nothing of H.264's after them */
	/* the levels, against the standard's tables A.8 and A.9 */
	static const struct { uint32_t w, h, fps, rate, level, tier; } t[] = {
		{ 1920, 1080, 30, 8000000, 40, 0 }, { 1920, 1080, 60, 8000000, 41, 0 }, { 1920, 1080, 30, 15000000, 41, 0 }, { 1280, 720, 30, 4000000, 31, 0 },
		{ 1920, 1080, 240, 30000000, 51, 0 }, { 3840, 2160, 30, 24000000, 50, 0 }, { 3840, 2160, 60, 54000000, 52, 0 }, { 3840, 2160, 30, 90000000, 50, 1 },
		{ 640, 480, 30, 1000000, 30, 0 }, { 176, 144, 15, 100000, 10, 0 }, { 1080, 1920, 30, 8000000, 40, 0 }, { 4096, 512, 30, 8000000, 40, 0 },
	};
	for (unsigned i = 0; i < sizeof(t) / sizeof(t[0]); i++) {
		struct mfc_enc_settings k = { .width = t[i].w, .height = t[i].h, .y_stride = (t[i].w + 63) & ~63u, .uv_stride = (t[i].w + 63) & ~63u, .bitrate = t[i].rate, .fps = t[i].fps, .hevc = true };
		if (!mfc_enc_settle(&k) || k.level != t[i].level || k.tier != t[i].tier) { printf("FAIL: %ux%u at %u: level %u, tier %u\n", k.width, k.height, k.fps, k.level, k.tier); return 1; }
	}
	s.width = 3840; s.height = 2160; s.y_stride = s.uv_stride = 3840; s.fps = 240; CHECK(!mfc_enc_settle(&s));
	/* what comes out: a key picture is an IDR or a CRA one */
	static const uint8_t idr[] = { 0, 0, 0, 1, 0x26, 1, 9 }, cra[] = { 0, 0, 1, 0x2A, 1, 9 }, trail[] = { 0, 0, 0, 1, 0x02, 1, 9 }, sets[] = { 0, 0, 0, 1, 0x40, 1, 0, 0, 1, 0x42, 1, 9, 0, 0, 1, 0x28, 1, 9 },
	    none[] = { 0, 0, 1, 0x4E, 1, 5, 5 };
	CHECK(mfc_enc_slice_of(idr, sizeof(idr), true) == 5 && mfc_enc_slice_of(cra, sizeof(cra), true) == 5 && mfc_enc_slice_of(trail, sizeof(trail), true) == 1 &&
	    mfc_enc_slice_of(sets, sizeof(sets), true) == 5 && mfc_enc_slice_of(none, sizeof(none), true) == 0);
	printf("an H.264 session word for word as before HEVC: all right\n");
	return 0;
}
