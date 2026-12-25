/* SPDX-License-Identifier: BSD-2-Clause
 * S10 port, round 151: the made-up firmware of driver_test.c as an encoder, strict about what Samsung's driver tells the
 * real one. Its "H.264" is a real header (SPS, PPS) and slices whose bytes are the picture itself (a small one) or a sum of
 * it (a large one); a second decoder, for the instance the driver's self-test opens at an encoder's place, gives such a
 * picture back. Every byte is read and written through the SysMMUs' tables, from RAM: what the driver leaves in the CPU's
 * cache is not there. Included by driver_test.c.
 */
#define ENC(i) (&enc_inst[i])
static struct enc_inst {
	bool live, header, buffers;
	uint32_t w, h, stride, context, stream, room, pictures, rate, luma, chroma, me, at[2][3], scratch, level, profile;
} enc_inst[2];
static struct { bool live, buffers; uint32_t stride, w, h; } echo;
static struct {
	bool refuse, no_header, no_key, blurred, full, hang, others, nothing;   /* what goes wrong */
	uint32_t keys, pictures, ms, rate_changes, last_sum, tries, tries_done;
	bool never_ended;
} Q;
static void
encoder_fresh(void)
{
	const bool never = Q.never_ended;
	memset(enc_inst, 0, sizeof(enc_inst)); memset(&echo, 0, sizeof(echo)); memset(&Q, 0, sizeof(Q));
	Q.never_ended = never;
}
bool b2l_try_begin(const char *path); void b2l_try_end(const char *path);
bool b2l_try_begin(const char *path) { CHECK(!locked && !strcmp(path, "/usr/local/lib/.b2l-mfc-enc")); did('b'); Q.tries++; return !Q.never_ended; }
void b2l_try_end(const char *path) { CHECK(!locked && !strcmp(path, "/usr/local/lib/.b2l-mfc-enc")); did('e'); Q.tries_done++; }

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
	static uint8_t bytes[320 * 192 * 3 / 2 + 16];
	const uint32_t at = R(MFC, MFC_R_D_CPB_ADDR), n = R(MFC, MFC_R_D_STREAM_SIZE);
	CHECK(echo.live);
	switch (c) {
	case MFC_H2R_SEQ_HEADER:
		block_reads(at, bytes, n + 1);
		CHECK(!memcmp(bytes, "\0\0\0\1\x67", 5) && bytes[n] == 0);
		echo.w = 320; echo.h = 192;
		R(MFC, MFC_R_D_DISPLAY_WIDTH) = 320; R(MFC, MFC_R_D_DISPLAY_HEIGHT) = 192; R(MFC, MFC_R_D_DISPLAY_CROP1) = R(MFC, MFC_R_D_DISPLAY_CROP2) = 0;
		R(MFC, MFC_R_D_MIN_NUM_DPB) = 2; R(MFC, MFC_R_D_MIN_NUM_MV) = 3; R(MFC, MFC_R_D_MIN_SCRATCH) = 100000;
		R(MFC, MFC_R_D_MIN_FIRST_PLANE) = 320 * 192; R(MFC, MFC_R_D_MIN_SECOND_PLANE) = 320 * 96;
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
		CHECK(echo.buffers && dyn != 0 && n == 5 + 320 * 192 * 3 / 2);
		while (!(dyn & (1u << s))) s++;
		block_reads(at, bytes, n);
		CHECK(!memcmp(bytes, "\0\0\0\1", 4) && (bytes[4] == 0x65 || bytes[4] == 0x41));
		const uint32_t y = R(MFC, MFC_R_D_FIRST_DPB0 + 4 * s), uv = R(MFC, MFC_R_D_SECOND_DPB0 + 4 * s);
		for (uint32_t i = 0; i < 192; i++) block_writes(y + i * echo.stride, bytes + 5 + i * 320, 320);
		for (uint32_t i = 0; i < 96; i++) block_writes(uv + i * echo.stride, bytes + 5 + (192 + i) * 320, 320);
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
static uint8_t last_blocks[3];                  /* the first row's last sample of the last block, and the colour's two */
static uint32_t enc_sum(uint32_t sum, const uint8_t *p, uint32_t n) { for (uint32_t i = 0; i < n; i++) sum = (sum ^ p[i]) * 16777619u; return sum; }
static void
encoder_command(uint32_t c)
{
	if (c == MFC_H2R_OPEN_INSTANCE) {
		const uint32_t context = R(MFC, MFC_R_CONTEXT_MEM_ADDR), size = R(MFC, MFC_R_CONTEXT_MEM_SIZE);
		uint32_t zero[1024];
		block_reads(context, zero, 4096);
		for (int i = 0; i < 1024; i++) CHECK(zero[i] == 0);
		if (R(MFC, MFC_R_CODEC_TYPE) == 0) {            /* the self-test's decoder */
			CHECK(!echo.live && size == MFC_SESSION_CONTEXT);
			memset(&echo, 0, sizeof(echo)); echo.live = true;
			R(MFC, MFC_R_RET_INSTANCE_ID) = 5;
		} else {
			CHECK(R(MFC, MFC_R_CODEC_TYPE) == (20 | 1 << 16) && size == 0x19000 && !(R(MFC, 0xF038) & 14));
			const int i = ENC(0)->live ? 1 : 0;
			CHECK(!ENC(i)->live);
			memset(ENC(i), 0, sizeof(*ENC(i))); ENC(i)->live = true; ENC(i)->context = context;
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
		uint8_t header[128];
		CHECK(!e->header);
		e->w = R(MFC, MFC_R_E_WIDTH); e->h = R(MFC, MFC_R_E_HEIGHT); e->stride = R(MFC, MFC_R_E_STRIDE_FIRST);
		CHECK(e->w >= 128 && e->h >= 128 && e->stride >= e->w && e->stride == R(MFC, MFC_R_E_STRIDE_SECOND) && R(MFC, MFC_R_PIXEL_FORMAT) == 0);
		e->stream = R(MFC, MFC_R_E_STREAM_ADDR); e->room = R(MFC, MFC_R_E_STREAM_SIZE_OF); e->rate = R(MFC, MFC_R_E_RC_BIT_RATE);
		CHECK((e->stream & 15) == 0 && (e->room & 511) == 0 && e->room >= 512 << 10 && R(MFC, MFC_R_E_STREAM_OFFSET) == 0);
		CHECK(e->stream >= e->context + 0x19000 || e->context >= e->stream + e->room);
		CHECK((R(MFC, MFC_R_E_RC_CONFIG) & 0x300) == 0x300 && (R(MFC, MFC_R_E_RC_CONFIG) & 0x100400) == 0x100000 && e->rate >= 64000);
		CHECK(R(MFC, MFC_R_E_RC_FRAME_RATE) >> 16 == 1000 && (R(MFC, MFC_R_E_RC_FRAME_RATE) & 0xffff) != 0 && R(MFC, MFC_R_E_ENC_OPTIONS) == 0);
		CHECK((R(MFC, MFC_R_E_GOP_CONFIG) & 0x30000) == 0 && (R(MFC, MFC_R_E_GOP_CONFIG) | (R(MFC, MFC_R_E_GOP_CONFIG2) << 16)) >= 0x3FFFFFFF);
		CHECK(R(MFC, MFC_R_E_SLICE_MODE) == 0 && R(MFC, 0xF7B4) == 0x100 && R(MFC, 0xF7B8) == 0x100 && R(MFC, 0xFA2C) == 0x3fd00);
		CHECK((R(MFC, MFC_R_E_NUM_T_LAYER) & 7) == 0 && (R(MFC, MFC_R_E_RC_QP_BOUND) >> 8 & 255) <= 51 && R(MFC, MFC_R_E_FRAME_INSERTION) == 0);
		e->profile = R(MFC, MFC_R_E_PROFILE) & 63; e->level = R(MFC, MFC_R_E_PROFILE) >> 8 & 255;
		CHECK((e->profile == 3 && (R(MFC, MFC_R_E_H264_OPTIONS) & 0x3001) == 0) || (e->profile == 1 && (R(MFC, MFC_R_E_H264_OPTIONS) & 0x3001) == 1) ||
		    (e->profile == 2 && (R(MFC, MFC_R_E_H264_OPTIONS) & 0x3001) == 0x3001));
		CHECK(e->level >= 10 && e->level <= 52 && (e->w * e->h <= 1920 * 1088 || e->level >= 50));
		if (Q.refuse) { answer(MFC_R2H_ERR, 77); return; }
		const uint32_t n = header_of(e, header);
		block_writes(e->stream, header, n);
		R(MFC, MFC_R_E_STREAM_SIZE) = Q.no_header ? 0 : n; R(MFC, MFC_R_E_NUM_DPB) = 2; R(MFC, MFC_R_E_MIN_SCRATCH) = 300001;
		e->header = true;
		answer(MFC_R2H_SEQ_DONE, 0);
		return;
	}
	case MFC_H2R_INIT_BUFFERS: {
		CHECK(e->header && !e->buffers);
		e->luma = ((e->w + 63) & ~63u) * ((e->h + 31) & ~31u) + 64; e->chroma = (e->luma - 64) / 2 + 64; e->me = enc_me(e->w, e->h);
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
		static uint8_t row[8192], raw[5 + 320 * 192 * 3 / 2];
		const uint32_t y = R(MFC, MFC_R_E_SOURCE_FIRST), uv = R(MFC, MFC_R_E_SOURCE_SECOND), rows = (e->h + 15) & ~15u, small = e->w == 320 && e->h == 192;
		const bool key = R(MFC, MFC_R_E_FRAME_INSERTION) == 1 && !(Q.no_key && e->pictures != 0);
		uint32_t n = 5, sum = 2166136261u;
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
			block_reads(i < rows ? y + i * e->stride : uv + (i - rows) * e->stride, row, (e->w + 15) & ~15u);
			if (small) { memcpy(raw + n, row, e->w); n += e->w; }
			sum = enc_sum(sum, row, e->w);
			if (i == 0) last_blocks[0] = row[((e->w + 15) & ~15u) - 1];
			if (i == rows) { last_blocks[1] = row[((e->w + 15) & ~15u) - 2]; last_blocks[2] = row[((e->w + 15) & ~15u) - 1]; }
		}
		block_reads(uv + rows / 2 * e->stride, row, 64);        /* and a little ahead */
		if (Q.blurred && e->pictures == 2) for (uint32_t i = 5; i < n; i++) raw[i] = (uint8_t)(raw[i] + 12);
		if (!small) { memcpy(raw + n, &sum, 4); n += 4; }
		memcpy(raw, "\0\0\0\1", 4); raw[4] = key ? 0x65 : 0x41;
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
