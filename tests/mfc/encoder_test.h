/* SPDX-License-Identifier: BSD-2-Clause
 * S10 port, round 151: the made-up firmware of driver_test.c as an encoder, strict about what Samsung's driver tells the
 * real one. Its "H.264" is a real header (SPS, PPS) and slices whose bytes are the picture itself (a small one) or a sum of
 * it (a large one); a second decoder, for the instance the driver's self-test opens at an encoder's place, gives such a
 * picture back. Every byte is read and written through the SysMMUs' tables, from RAM: what the driver leaves in the CPU's
 * cache is not there. Round 177: the same for "HEVC" (VPS, SPS, PPS; a slice's header is of two bytes). Included by driver_test.c.
 */
#define ENC(i) (&enc_inst[i])
static struct enc_inst {
	bool live, header, buffers, hevc, ten;
	uint32_t w, h, stride, context, stream, room, pictures, rate, luma, chroma, me, at[2][3], scratch, level, profile;
} enc_inst[2];
static struct { bool live, buffers, hevc, ten; uint32_t stride, w, h; } echo;
static struct {
	bool refuse, no_header, no_key, blurred, full, hang, others, nothing;   /* what goes wrong */
	uint32_t keys, pictures, ms, rate_changes, last_sum, tries, tries_done, hevc_tries, hevc_done, ten_tries, ten_done;
	bool never_ended, hevc_never, hevc_wrong, ten_never, ten_wrong, ten_eight;
} Q;
static void
encoder_fresh(void)
{
	const bool never = Q.never_ended, hevc = Q.hevc_never, ten = Q.ten_never;
	memset(enc_inst, 0, sizeof(enc_inst)); memset(&echo, 0, sizeof(echo)); memset(&Q, 0, sizeof(Q));
	Q.never_ended = never; Q.hevc_never = hevc; Q.ten_never = ten;
}
bool b2l_try_begin(const char *path); void b2l_try_end(const char *path);
static bool of_hevc(const char *path) { const bool hevc = !strcmp(path, "/usr/local/lib/.b2l-mfc-enc-hevc"); CHECK(!locked && (hevc || !strcmp(path, "/usr/local/lib/.b2l-mfc-enc"))); return hevc; }
static bool of_ten(const char *path) { return !locked && !strcmp(path, "/usr/local/lib/.b2l-mfc-enc-ten"); }
bool b2l_try_begin(const char *path) { if (of_ten(path)) { did('x'); Q.ten_tries++; return !Q.ten_never; } if (of_hevc(path)) { did('h'); Q.hevc_tries++; return !Q.hevc_never; } did('b'); Q.tries++; return !Q.never_ended; }
void b2l_try_end(const char *path) { if (of_ten(path)) { did('X'); Q.ten_done++; return; } if (of_hevc(path)) { did('H'); Q.hevc_done++; } else { did('e'); Q.tries_done++; } }

static void
block_writes(uint32_t at, const uint8_t *from, uint32_t n)
{
	for (uint32_t i = 0; i < n; i++) { uint8_t *p = walk(at + i, true); if (p != NULL) *p = from[i]; }
}
/* bits, most significant first, and the 3s between zeros at the end */
struct bits { uint8_t b[64]; uint32_t n; };
static void put(struct bits *b, uint32_t v, uint32_t n) { while (n--) { b->b[b->n / 8] |= (uint8_t)((v >> n & 1) << (7 - b->n % 8)); b->n++; } }
static void ue(struct bits *b, uint32_t v) { uint32_t n = 0; while ((v + 1) >> (n + 1)) n++; put(b, 0, n); put(b, v + 1, n + 1); }
static uint32_t
header_of(const struct enc_inst *e, uint8_t *out)
{
	const uint32_t p = R(MFC, MFC_R_E_PROFILE), o = R(MFC, MFC_R_E_H264_OPTIONS), v = R(MFC, MFC_R_E_SIGNAL_TYPE), mw = (e->w + 15) / 16, mh = (e->h + 15) / 16;
	const uint32_t idc = (p & 63) == 2 ? 100 : (p & 63) == 1 ? 77 : 66;
	struct bits b = { { 0 }, 0 };
	uint32_t n = 0, zeros = 0;
	put(&b, idc, 8); put(&b, (o >> 26 & 1) << 7 | (idc == 66) << 6, 8); put(&b, p >> 8 & 255, 8); ue(&b, 0);
	if (idc == 100) { ue(&b, 1); ue(&b, 0); ue(&b, 0); put(&b, 0, 2); }
	ue(&b, 0); ue(&b, 0); ue(&b, 0); ue(&b, 1); put(&b, 0, 1); ue(&b, mw - 1); ue(&b, mh - 1); put(&b, 3, 2);
	const uint32_t right = (mw * 16 - e->w) / 2, low = (mh * 16 - e->h) / 2;
	put(&b, right != 0 || low != 0, 1);
	if (right != 0 || low != 0) { ue(&b, 0); ue(&b, right); ue(&b, 0); ue(&b, low); }
	put(&b, 1, 1); put(&b, 0, 2);
	put(&b, v >> 31, 1); if (v >> 31) { put(&b, 5, 3); put(&b, v >> 25 & 1, 1); put(&b, v >> 24 & 1, 1); if (v >> 24 & 1) put(&b, v & 0xffffff, 24); }
	put(&b, 0, 5); put(&b, o >> 30 & 1, 1);
	if (o >> 30 & 1) { put(&b, 1, 1); ue(&b, 0); ue(&b, 0); ue(&b, 10); ue(&b, 10); ue(&b, 0); ue(&b, 1); }
	put(&b, 1, 1);
	memcpy(out, "\0\0\0\1\x67", 5); n = 5;
	for (uint32_t i = 0; i < (b.n + 7) / 8; i++) {
		if (zeros == 2 && b.b[i] <= 3) { out[n++] = 3; zeros = 0; }
		out[n++] = b.b[i]; zeros = b.b[i] == 0 ? zeros + 1 : 0;
	}
	memcpy(out + n, "\0\0\0\1\x68\xee\x3c\x80", 8);
	return n + 8;
}
/* one unit: its header's bytes, then the bits, with the 3s */
static uint32_t
unit_out(uint8_t *out, const char *head, uint32_t heads, const struct bits *b)
{
	uint32_t n = 4 + heads, zeros = 0;
	memcpy(out, "\0\0\0\1", 4); memcpy(out + 4, head, heads);
	for (uint32_t i = 0; i < (b->n + 7) / 8; i++) {
		if (zeros == 2 && b->b[i] <= 3) { out[n++] = 3; zeros = 0; }
		out[n++] = b->b[i]; zeros = b->b[i] == 0 ? zeros + 1 : 0;
	}
	return n;
}
static void
tier_level(struct bits *b, uint32_t p)
{
	const bool ten = (p & 15) == 3;
	put(b, 0, 2); put(b, p >> 16 & 1, 1); put(b, ten ? 2 : 1, 5); put(b, ten ? 0x20000000 : 0x60000000, 32); put(b, 0x9, 4); put(b, 0, 32); put(b, 0, 12); put(b, (p >> 8 & 255) * 3, 8);
}
static uint32_t
hevc_header_of(const struct enc_inst *e, uint8_t *out)
{
	const uint32_t p = R(MFC, MFC_R_E_PROFILE), v = R(MFC, MFC_R_E_SIGNAL_TYPE), w = (e->w + 7) & ~7u, h = (e->h + 7) & ~7u;
	struct bits b = { { 0 }, 0 };
	uint32_t n;
	CHECK(e->ten ? (p & 15) == 3 && p >> 17 == (2 | 2 << 3) : (p & 15) == 0 && p >> 17 == 0);      /* Main, eight bits; Main 10 */
	put(&b, 0, 4); put(&b, 3, 2); put(&b, 0, 6); put(&b, 0, 3); put(&b, 1, 1); put(&b, 0xffff, 16); tier_level(&b, p); put(&b, 1, 1); ue(&b, 1); ue(&b, 0); ue(&b, 0);
	put(&b, 0, 6); ue(&b, 0); put(&b, 0, 1); put(&b, 0, 1); put(&b, 1, 1);
	n = unit_out(out, "\x40\1", 2, &b);
	b = (struct bits){ { 0 }, 0 };
	put(&b, 0, 4); put(&b, 0, 3); put(&b, 1, 1); tier_level(&b, p); ue(&b, 0); ue(&b, 1); ue(&b, w); ue(&b, h);
	put(&b, w != e->w || h != e->h, 1); if (w != e->w || h != e->h) { ue(&b, 0); ue(&b, (w - e->w) / 2); ue(&b, 0); ue(&b, (h - e->h) / 2); }
	ue(&b, e->ten && !Q.ten_eight ? 2 : 0); ue(&b, e->ten && !Q.ten_eight ? 2 : 0); ue(&b, 4); put(&b, 1, 1); ue(&b, 1); ue(&b, 0); ue(&b, 0); ue(&b, 0); ue(&b, 2); ue(&b, 0); ue(&b, 2); ue(&b, 1); ue(&b, 1);
	put(&b, 0, 1); put(&b, 0, 1); put(&b, 1, 1); put(&b, 0, 1); ue(&b, 0); put(&b, 0, 1); put(&b, 1, 1); put(&b, 1, 1);
	put(&b, 1, 1); put(&b, 0, 2); put(&b, v >> 31, 1);
	if (v >> 31) { put(&b, 5, 3); put(&b, v >> 25 & 1, 1); put(&b, v >> 24 & 1, 1); if (v >> 24 & 1) put(&b, v & 0xffffff, 24); }
	put(&b, 0, 7); put(&b, 0, 1); put(&b, 1, 1);
	n += unit_out(out + n, "\x42\1", 2, &b);
	memcpy(out + n, "\0\0\0\1\x44\1\xc0\x73\xc0\x4c\x90", 11);
	return n + 11;
}
static uint32_t hevc_me(uint32_t w, uint32_t h) { const uint32_t x = (w + 31) / 32, y = (h + 31) / 32; return (((x + 3) * (y + 3) * 32 + (y * 128 + 2304) * (x + 3) / 4) + 255) & ~255u; }
static uint32_t enc_me(uint32_t w, uint32_t h) { const uint32_t x = (w + 15) / 16, y = (h + 15) / 16; return (((x + 3) * (y + 3) * 8 + (x * y + 63) / 64 * 32 + (y * 64 + 2304) * (x + 7) / 8) + 255) & ~255u; }
static bool
encoders_own(uint32_t c)
{
	if (c == MFC_H2R_OPEN_INSTANCE) return R(MFC, MFC_R_CONTEXT_MEM_ADDR) >= B2L_MFC_ENC_AT && R(MFC, MFC_R_CONTEXT_MEM_ADDR) < B2L_MFC_FRAME_AT;
	return R(MFC, MFC_R_INSTANCE_ID) >= 5;
}
static void
echo_command(uint32_t c)
{
	static uint8_t bytes[320 * 192 * 3 + 16];
	const uint32_t at = R(MFC, MFC_R_D_CPB_ADDR), n = R(MFC, MFC_R_D_STREAM_SIZE), head = echo.hevc ? 6 : 5, row = echo.ten ? 640 : 320;
	CHECK(echo.live);
	switch (c) {
	case MFC_H2R_SEQ_HEADER:
		block_reads(at, bytes, n + 1);
		CHECK(!memcmp(bytes, echo.hevc ? "\0\0\0\1\x40" : "\0\0\0\1\x67", 5) && bytes[n] == 0);
		echo.w = 320; echo.h = 192; CHECK(R(MFC, MFC_R_PIXEL_FORMAT) == (echo.ten ? 16 : 0));
		if (echo.ten) R(MFC, MFC_R_D_DECODED_PROFILE) = 2u << 16 | 2u << 19;
		R(MFC, MFC_R_D_DISPLAY_WIDTH) = 320; R(MFC, MFC_R_D_DISPLAY_HEIGHT) = 192; R(MFC, MFC_R_D_DISPLAY_CROP1) = R(MFC, MFC_R_D_DISPLAY_CROP2) = 0;
		R(MFC, MFC_R_D_MIN_NUM_DPB) = 2; R(MFC, MFC_R_D_MIN_NUM_MV) = 3; R(MFC, MFC_R_D_MIN_SCRATCH) = 100000;
		R(MFC, MFC_R_D_MIN_FIRST_PLANE) = row * 192; R(MFC, MFC_R_D_MIN_SECOND_PLANE) = row * 96;
		CHECK(R(MFC, MFC_R_D_DEC_OPTIONS) & (1u << 3));
		answer(MFC_R2H_SEQ_DONE, 0);
		return;
	case MFC_H2R_INIT_BUFFERS:
		echo.stride = R(MFC, MFC_R_D_FIRST_STRIDE); echo.buffers = true;
		answer(MFC_R2H_INIT_BUFFERS, 0);
		return;
	case MFC_H2R_NAL_START: {
		const uint32_t dyn = R(MFC, MFC_R_D_DYNAMIC_LOWER);
		uint32_t s = 0;
		CHECK(echo.buffers && dyn != 0 && n == head + row * 192 * 3 / 2);
		while (!(dyn & (1u << s))) s++;
		block_reads(at, bytes, n);
		CHECK(!memcmp(bytes, "\0\0\0\1", 4) && (echo.hevc ? bytes[4] == 0x26 || bytes[4] == 0x02 : bytes[4] == 0x65 || bytes[4] == 0x41));
		const uint32_t y = R(MFC, MFC_R_D_FIRST_DPB0 + 4 * s), uv = R(MFC, MFC_R_D_SECOND_DPB0 + 4 * s);
		for (uint32_t i = 0; i < 192; i++) block_writes(y + i * echo.stride, bytes + head + i * row, row);
		for (uint32_t i = 0; i < 96; i++) block_writes(uv + i * echo.stride, bytes + head + (192 + i) * row, row);
		R(MFC, MFC_R_D_DECODED_FIRST) = y; R(MFC, MFC_R_D_DECODED_STATUS) = 1; R(MFC, MFC_R_D_DISPLAY_STATUS) = 1;
		R(MFC, MFC_R_D_DISPLAY_FIRST) = y; R(MFC, MFC_R_D_DISPLAY_SECOND) = uv; R(MFC, MFC_R_D_RET_TAG_TOP) = R(MFC, MFC_R_D_PICTURE_TAG);
		R(MFC, MFC_R_D_USED_LOWER) = 1u << s;
		answer(MFC_R2H_FRAME_DONE, 0);
		return;
	}
	case MFC_H2R_CLOSE_INSTANCE:
		echo.live = false;
		answer(MFC_R2H_CLOSE_INSTANCE, 0);
		return;
	}
	CHECK(!"the echo's command");
}
static bool echo_of_ten(void) { for (int i = 0; i < 2; i++) if (ENC(i)->live && ENC(i)->ten && ENC(i)->w == 320) return true; return false; }
static uint8_t last_blocks[4];                  /* the first row's last sample of the last block, and the colour's two */
static uint32_t enc_sum(uint32_t sum, const uint8_t *p, uint32_t n) { for (uint32_t i = 0; i < n; i++) sum = (sum ^ p[i]) * 16777619u; return sum; }
static void
encoder_command(uint32_t c)
{
	if (c == MFC_H2R_OPEN_INSTANCE) {
		const uint32_t context = R(MFC, MFC_R_CONTEXT_MEM_ADDR), size = R(MFC, MFC_R_CONTEXT_MEM_SIZE);
		uint32_t zero[1024];
		block_reads(context, zero, 4096);
		for (int i = 0; i < 1024; i++) CHECK(zero[i] == 0);
		if (R(MFC, MFC_R_CODEC_TYPE) == 0 || R(MFC, MFC_R_CODEC_TYPE) == 17) {          /* the self-test's decoder */
			CHECK(!echo.live && size == MFC_SESSION_CONTEXT);
			memset(&echo, 0, sizeof(echo)); echo.live = true; echo.hevc = R(MFC, MFC_R_CODEC_TYPE) == 17; echo.ten = echo_of_ten();
			R(MFC, MFC_R_RET_INSTANCE_ID) = 5;
		} else {
			const bool hevc = R(MFC, MFC_R_CODEC_TYPE) == (26 | 1 << 16);
			CHECK((hevc || R(MFC, MFC_R_CODEC_TYPE) == (20 | 1 << 16)) && size == (hevc ? 0xC800 : 0x19000) && !(R(MFC, 0xF038) & 14));
			const int i = ENC(0)->live ? 1 : 0;
			CHECK(!ENC(i)->live);
			memset(ENC(i), 0, sizeof(*ENC(i))); ENC(i)->live = true; ENC(i)->context = context; ENC(i)->hevc = hevc;
			R(MFC, MFC_R_RET_INSTANCE_ID) = 10 + (uint32_t)i;
			block_fills(context, 0xc7, size);
		}
		answer(MFC_R2H_OPEN_INSTANCE, 0);
		return;
	}
	if (R(MFC, MFC_R_INSTANCE_ID) == 5) { echo_command(c); return; }
	CHECK(R(MFC, MFC_R_INSTANCE_ID) == 10 || R(MFC, MFC_R_INSTANCE_ID) == 11);
	struct enc_inst *e = ENC(R(MFC, MFC_R_INSTANCE_ID) - 10);
	CHECK(e->live);
	switch (c) {
	case MFC_H2R_SEQ_HEADER: {
		uint8_t header[200];
		CHECK(!e->header);
		e->w = R(MFC, MFC_R_E_WIDTH); e->h = R(MFC, MFC_R_E_HEIGHT); e->stride = R(MFC, MFC_R_E_STRIDE_FIRST);
		e->ten = R(MFC, MFC_R_PIXEL_FORMAT) == 16; CHECK(e->ten ? e->hevc : R(MFC, MFC_R_PIXEL_FORMAT) == 0);
		CHECK(e->w >= 128 && e->h >= 128 && e->stride >= e->w * (e->ten ? 2 : 1) && e->stride == R(MFC, MFC_R_E_STRIDE_SECOND));
		e->stream = R(MFC, MFC_R_E_STREAM_ADDR); e->room = R(MFC, MFC_R_E_STREAM_SIZE_OF); e->rate = R(MFC, MFC_R_E_RC_BIT_RATE);
		CHECK((e->stream & 15) == 0 && (e->room & 511) == 0 && e->room >= 512 << 10 && R(MFC, MFC_R_E_STREAM_OFFSET) == 0);
		CHECK(e->stream >= e->context + 0x19000 || e->context >= e->stream + e->room);
		CHECK((R(MFC, MFC_R_E_RC_CONFIG) & 0x300) == 0x300 && (R(MFC, MFC_R_E_RC_CONFIG) & 0x100400) == 0x100000 && e->rate >= 64000);
		CHECK(R(MFC, MFC_R_E_RC_FRAME_RATE) >> 16 == 1000 && (R(MFC, MFC_R_E_RC_FRAME_RATE) & 0xffff) != 0 && R(MFC, MFC_R_E_ENC_OPTIONS) == 0);
		CHECK((R(MFC, MFC_R_E_GOP_CONFIG) & 0x30000) == 0 && (R(MFC, MFC_R_E_GOP_CONFIG) | (R(MFC, MFC_R_E_GOP_CONFIG2) << 16)) >= 0x3FFFFFFF);
		CHECK(R(MFC, MFC_R_E_SLICE_MODE) == 0 && R(MFC, 0xF7B4) == 0x100 && R(MFC, 0xF7B8) == 0x100 && R(MFC, 0xFA2C) == 0x3fd00);
		CHECK((R(MFC, MFC_R_E_NUM_T_LAYER) & 7) == 0 && (R(MFC, MFC_R_E_RC_QP_BOUND) >> 8 & 255) <= 51 && R(MFC, MFC_R_E_FRAME_INSERTION) == 0);
		e->profile = R(MFC, MFC_R_E_PROFILE) & 63; e->level = R(MFC, MFC_R_E_PROFILE) >> 8 & 255;
		if (e->hevc) CHECK(R(MFC, 0xFDD4) == 0x8050D211 && R(MFC, 0xFDD8) == 0 && (R(MFC, MFC_R_E_RC_MODE) & 3) <= 2);
		else CHECK((e->profile == 3 && (R(MFC, MFC_R_E_H264_OPTIONS) & 0x3001) == 0) || (e->profile == 1 && (R(MFC, MFC_R_E_H264_OPTIONS) & 0x3001) == 1) ||
		    (e->profile == 2 && (R(MFC, MFC_R_E_H264_OPTIONS) & 0x3001) == 0x3001));
		CHECK(e->level >= 10 && e->level <= 52 && (e->w * e->h <= 1920 * 1088 || e->level >= 50));
		if (Q.refuse) { answer(MFC_R2H_ERR, 77); return; }
		const uint32_t n = e->hevc ? hevc_header_of(e, header) : header_of(e, header);
		block_writes(e->stream, header, n);
		R(MFC, MFC_R_E_STREAM_SIZE) = Q.no_header ? 0 : n; R(MFC, MFC_R_E_NUM_DPB) = 2; R(MFC, MFC_R_E_MIN_SCRATCH) = 300001;
		e->header = true;
		answer(MFC_R2H_SEQ_DONE, 0);
		return;
	}
	case MFC_H2R_INIT_BUFFERS: {
		CHECK(e->header && !e->buffers);
		e->luma = ((e->w + 63) & ~63u) * ((e->h + 31) & ~31u) + 64; e->chroma = (e->luma - 64) / 2 + 64; e->me = e->hevc ? hevc_me(e->w, e->h) : enc_me(e->w, e->h);
		if (e->ten) e->luma = e->chroma = ((e->w + 63) & ~63u) * ((e->h + 31) & ~31u) + ((e->w + 31) / 32 * 8 + 15 & ~15u) * ((e->h + 31) & ~31u) + 64;
		e->scratch = R(MFC, MFC_R_E_SCRATCH_ADDR);
		CHECK(R(MFC, MFC_R_E_SCRATCH_SIZE) >= 300001);
		block_fills(e->scratch, 0x5c, 300001);
		for (uint32_t i = 0; i < 2; i++) {      /* each its own bytes, looked at again with every picture: none may lie over another */
			const uint32_t size[3] = { e->luma, e->chroma, e->me };
			for (uint32_t k = 0; k < 3; k++) {
				e->at[i][k] = R(MFC, (k == 0 ? MFC_R_E_LUMA_DPB : k == 1 ? MFC_R_E_CHROMA_DPB : MFC_R_E_ME_BUFFER) + 4 * i);
				CHECK((e->at[i][k] & 63) == 0);
				block_fills(e->at[i][k], (uint8_t)(0x10 + i * 8 + k), size[k]);
			}
		}
		e->buffers = true;
		answer(MFC_R2H_INIT_BUFFERS, 0);
		return;
	}
	case MFC_H2R_NAL_START: {
		static uint8_t row[8192], raw[6 + 320 * 192 * 3];
		const uint32_t y = R(MFC, MFC_R_E_SOURCE_FIRST), uv = R(MFC, MFC_R_E_SOURCE_SECOND), rows = (e->h + 15) & ~15u, small = e->w == 320 && e->h == 192;
		const bool key = R(MFC, MFC_R_E_FRAME_INSERTION) == 1 && !(Q.no_key && e->pictures != 0);
		const uint32_t head = e->hevc ? 6 : 5, own = e->w * (e->ten ? 2 : 1), across = ((e->w + 15) & ~15u) * (e->ten ? 2 : 1);
		uint32_t n = head, sum = 2166136261u;
		CHECK(e->buffers && y != 0 && uv != 0 && ((y | uv) & 255) == 0 && R(MFC, MFC_R_E_STREAM_ADDR) == e->stream && R(MFC, MFC_R_E_STREAM_SIZE_OF) == e->room);
		CHECK((e->pictures != 0 || key) && R(MFC, MFC_R_E_TIME_DELTA) >= 1 && R(MFC, MFC_R_E_TIME_DELTA) <= 1000 && R(MFC, MFC_R_E_SLICE_MODE) == 0);
		Q.ms = R(MFC, MFC_R_E_TIME_DELTA);
		if (R(MFC, MFC_R_E_PARAM_CHANGE) != 0) { CHECK(R(MFC, MFC_R_E_PARAM_CHANGE) == 4 && R(MFC, MFC_R_E_RC_BIT_RATE) != e->rate); e->rate = R(MFC, MFC_R_E_RC_BIT_RATE); Q.rate_changes++; }
		for (uint32_t i = 0; i < 2; i++) for (uint32_t k = 0; k < 3; k++) {
			const uint32_t size = k == 0 ? e->luma : k == 1 ? e->chroma : e->me;
			CHECK(*walk(e->at[i][k], true) == 0x10 + i * 8 + k && *walk(e->at[i][k] + size - 1, true) == 0x10 + i * 8 + k);
		}
		CHECK(*walk(e->scratch + 300000, true) == 0x5c && *walk(e->context, true) == 0xc7);
		if (Q.hang) return;
		if (Q.refuse) { answer(MFC_R2H_ERR, 78); return; }
		if (Q.full) { answer(16, 0); return; }
		for (uint32_t i = 0; i < rows * 3 / 2; i++) {   /* whole blocks: the rows below the picture too */
			block_reads(i < rows ? y + i * e->stride : uv + (i - rows) * e->stride, row, across);
			if (small) { memcpy(raw + n, row, own); n += own; }
			sum = enc_sum(sum, row, own);
			if (i == 0) { last_blocks[0] = row[across - 1]; last_blocks[3] = row[across - 2]; }
			if (i == rows) { last_blocks[1] = row[across - 2]; last_blocks[2] = row[across - 1]; }
		}
		block_reads(uv + rows / 2 * e->stride, row, 64);        /* and a little ahead */
		if (Q.ten_wrong && e->ten && e->pictures == 4) for (uint32_t i = head + 1; i < n; i += 2) raw[i] = (uint8_t)(raw[i] + 12);
		if ((Q.blurred || (Q.hevc_wrong && e->hevc)) && e->pictures == 2) for (uint32_t i = head; i < n; i++) raw[i] = (uint8_t)(raw[i] + 12);
		if (!small) { memcpy(raw + n, &sum, 4); n += 4; }
		memcpy(raw, "\0\0\0\1", 4); raw[4] = e->hevc ? (key ? 0x26 : 0x02) : key ? 0x65 : 0x41; if (e->hevc) raw[5] = 1;
		block_writes(e->stream, raw, n);
		e->pictures++; Q.pictures++; Q.keys += key; Q.last_sum = sum;
		R(MFC, MFC_R_E_STREAM_SIZE) = Q.nothing ? 0 : n; R(MFC, MFC_R_E_SLICE_TYPE) = key ? 1 : 2; R(MFC, MFC_R_E_ENCODED_SOURCE) = Q.others ? y + 256 : y;
		answer(MFC_R2H_FRAME_DONE, 0);
		return;
	}
	case MFC_H2R_CLOSE_INSTANCE:
		e->live = false;
		if (!Q.hang) answer(MFC_R2H_CLOSE_INSTANCE, 0);
		return;
	}
	CHECK(!"an encoder's command nobody knows");
}
