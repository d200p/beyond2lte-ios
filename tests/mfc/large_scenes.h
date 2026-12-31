/* SPDX-License-Identifier: BSD-2-Clause
 * S10 port, round 177: films of ten bits a sample and of 4K, in driver_test.c's made-up phone. The headers are real: a graphics
 * card's encoder made them for 3840 x 2160, HEVC Main 10 with BT.2020 and PQ, HEVC Main, and H.264 High (level 5.1). The pictures
 * are this model's: it writes at every page of both planes, so that a page the block has no word for is a fault. */
static const uint8_t large_hevc10[] = {
	0x00, 0x00, 0x00, 0x01, 0x40, 0x01, 0x0c, 0x01, 0xff, 0xff, 0x02, 0x20, 0x00, 0x00, 0x03, 0x00, 0x90, 0x00, 0x00, 0x03, 0x00, 0x00, 0x03, 0x00,
	0x96, 0x97, 0x02, 0x40, 0x00, 0x00, 0x00, 0x01, 0x42, 0x01, 0x01, 0x02, 0x20, 0x00, 0x00, 0x03, 0x00, 0x90, 0x00, 0x00, 0x03, 0x00, 0x00, 0x03,
	0x00, 0x96, 0xa0, 0x01, 0xe0, 0x20, 0x02, 0x20, 0x7c, 0x4b, 0x65, 0x97, 0x4a, 0x42, 0x11, 0x91, 0x7f, 0xe3, 0x01, 0x6a, 0x12, 0x20, 0x12, 0x08,
	0x00, 0x00, 0x03, 0x00, 0x08, 0x00, 0x00, 0x03, 0x00, 0xf0, 0x40, 0x00, 0x00, 0x00, 0x01, 0x44, 0x01, 0xc0, 0x93, 0x3c, 0x0c, 0xc9 };
static const uint8_t large_hevc[] = {
	0x00, 0x00, 0x00, 0x01, 0x40, 0x01, 0x0c, 0x01, 0xff, 0xff, 0x01, 0x60, 0x00, 0x00, 0x03, 0x00, 0x90, 0x00, 0x00, 0x03, 0x00, 0x00, 0x03, 0x00,
	0x96, 0x97, 0x02, 0x40, 0x00, 0x00, 0x00, 0x01, 0x42, 0x01, 0x01, 0x01, 0x60, 0x00, 0x00, 0x03, 0x00, 0x90, 0x00, 0x00, 0x03, 0x00, 0x00, 0x03,
	0x00, 0x96, 0xa0, 0x01, 0xe0, 0x20, 0x02, 0x20, 0x7c, 0x4e, 0x59, 0x74, 0xa4, 0x21, 0x19, 0x17, 0xfe, 0x30, 0x10, 0x10, 0x00, 0x00, 0x03, 0x00,
	0x10, 0x00, 0x00, 0x03, 0x01, 0xe0, 0x80, 0x00, 0x00, 0x00, 0x01, 0x44, 0x01, 0xc0, 0x93, 0x7c, 0x0c, 0xc9 };
static const uint8_t large_h264[] = {
	0x00, 0x00, 0x00, 0x01, 0x67, 0x64, 0x00, 0x33, 0xac, 0x2b, 0x20, 0x07, 0x80, 0x08, 0x7d, 0x80, 0x88, 0x00, 0x00, 0x1f, 0x40, 0x00, 0x07, 0x53,
	0x04, 0x20, 0x00, 0x00, 0x00, 0x01, 0x68, 0xeb, 0x8f, 0x2c };
static uint8_t large_stream[300000];            /* a picture: its number, and no start code after it */

static int
large_unit(const uint8_t *got, uint32_t bytes)
{
	const uint8_t *const headers[] = { large_h264, large_hevc, large_hevc10 };
	const uint32_t sizes[] = { sizeof(large_h264), sizeof(large_hevc), sizeof(large_hevc10) };
	if (bytes == sizes[F.codec] && !memcmp(got, headers[F.codec], bytes)) return 100;
	return bytes > 1000 && !memcmp(got, large_stream + 1, bytes < 64 ? bytes : 64) && got[bytes - 1] == 0x55 ? got[64] : -1;
}
static void
large_sizes(void)
{
	R(MFC, MFC_R_D_DISPLAY_WIDTH) = 3840; R(MFC, MFC_R_D_DISPLAY_HEIGHT) = 2160;
	R(MFC, MFC_R_D_DISPLAY_CROP1) = R(MFC, MFC_R_D_DISPLAY_CROP2) = 0;
	R(MFC, MFC_R_D_MIN_NUM_DPB) = 5; R(MFC, MFC_R_D_MIN_NUM_MV) = 8; R(MFC, MFC_R_D_MIN_SCRATCH) = 1500000;
	R(MFC, MFC_R_D_MIN_FIRST_PLANE) = (F.codec == 2 ? 2 : 1) * 3840 * 2160 + 64; R(MFC, MFC_R_D_MIN_SECOND_PLANE) = (F.codec == 2 ? 2 : 1) * 3840 * 1080 + 64;
}
static void
large_picture(uint32_t y, uint32_t uv, int unit)
{
	const uint32_t planes[2] = { y, uv }, sizes[2] = { R(MFC, MFC_R_D_FIRST_SIZE), R(MFC, MFC_R_D_SECOND_SIZE) };
	CHECK(sizes[0] >= R(MFC, MFC_R_D_MIN_FIRST_PLANE) && sizes[1] >= R(MFC, MFC_R_D_MIN_SECOND_PLANE));
	for (int p = 0; p < 2; p++) {
		for (uint32_t at = 0; at < sizes[p]; at += 4096) block_fills(planes[p] + at, (uint8_t)(0x80 | unit), 8);
		block_fills(planes[p] + sizes[p] - 8, (uint8_t)(0x80 | unit), 8);
	}
}
static bool
large_seen(uint32_t surface, uint32_t unit, const struct hakios_mfc27_open *o)
{
	const struct surface *s = &surfaces[surface];
	for (uint32_t at = 0; at < o->plane0; at += 4096) if (s->cpu[s->yo + at] != (0x80 | unit)) return false;
	return s->cpu[s->yo + o->plane0 - 1] == (0x80 | unit) && s->cpu[s->uvo] == (0x80 | unit) && s->cpu[s->uvo + o->plane1 - 1] == (0x80 | unit);
}

/* HEVC of ten bits a sample: a test of its own, frames of its own kind; and what else can become of it */
static void
test_ten_bits(void)
{
	struct hakios_mfc27_open o;
	struct hakios_mfc27_decode d;
	struct hakios_mfc27_check c;

	phone("ten bits a sample"); b2l_mfc_init();
	CHECK(dopen() == 0 && session(1, &o) == 0 && o.depth == 8 && ctl(HAKIOS_MFC27_CLOSE, NULL) == 0 && F.pictures == 12);
	order[0] = 0;
	CHECK(session(2 * 0 + 1, &o) == 0 && ctl(HAKIOS_MFC27_CLOSE, NULL) == 0 && order[0] == 0);
	const struct mfc_selftest t = mfc_selftest_of(MFC_SELFTEST_HEVC10);
	o = (struct hakios_mfc27_open){ .abi = HAKIOS_MFC_ABI, .codec = 1, .header = (uint64_t)(uintptr_t)t.stream, .header_bytes = mfc_selftest_header_bytes(2) };
	const struct hakios_mfc27_open ask = o;
	CHECK(ctl(HAKIOS_MFC27_OPEN, &o) == 0 && o.verdict == 0 && o.depth == 10 && o.stride == 384 && o.plane0 == 384 * 160 && o.width == 176 && o.height == 144 && !strcmp(order, "TD") && F.pictures == 18);
	CHECK(SAID("HEVC 10-bit is right, in rows of multiples of 64 bytes") && o.recent == 20 && rate_khz == 267000 && rates_asked == 0);
	const uint32_t eight = surface_make(384, 176, 144, o.rows, 0x34323076), ten = surface_make(384, 176, 144, o.rows, 0x78343230), full = surface_make(384, 176, 144, o.rows, 0x78663230),
	    narrow = surface_make(192, 176, 144, o.rows, 0x78343230);
	c.surface = eight; CHECK(ctl(HAKIOS_MFC27_CHECK, &c) == 0 && c.why == HAKIOS_MFC_WHY_KIND);
	c.surface = narrow; CHECK(ctl(HAKIOS_MFC27_CHECK, &c) == 0 && c.why == HAKIOS_MFC_WHY_SHAPE);
	c.surface = full; CHECK(ctl(HAKIOS_MFC27_CHECK, &c) == 0 && c.why == HAKIOS_MFC_WHY_OK);
	const uint32_t from = mfc_selftest_header_bytes(2);
	d = (struct hakios_mfc27_decode){ .stream = (uint64_t)(uintptr_t)(t.stream + from), .bytes = t.units[1] - from, .tag = 1, .surface = ten, .flags = HAKIOS_MFC_SYNC | HAKIOS_MFC_FPS(60) };
	CHECK(ctl(HAKIOS_MFC27_DECODE, &d) == 0 && d.shown && !d.shown_damaged);
	for (uint32_t i = 0; i < 144; i++) for (uint32_t x = 0; x < 352; x++) CHECK(surfaces[ten].cpu[i * 384 + x] == (0x40 | (i & 1)));
	d.flags = 1u << 20; CHECK(ctl(HAKIOS_MFC27_DECODE, &d) == EINVAL);
	CHECK(ctl(HAKIOS_MFC27_CLOSE, NULL) == 0 && session(1, &o) == 0);
	c.surface = ten; CHECK(ctl(HAKIOS_MFC27_CHECK, &c) == 0 && c.why == HAKIOS_MFC_WHY_KIND);
	order[0] = 0;
	CHECK(ctl(HAKIOS_MFC27_CLOSE, NULL) == 0 && (o = ask, ctl(HAKIOS_MFC27_OPEN, &o)) == 0 && o.verdict == 0 && order[0] == 0);     /* tested once */
	dclose();
	/* its test goes wrong: those streams are software's, the others are not touched by it */
	for (int how = 0; how < 2; how++) {
		phone(how ? "a firmware that does not see ten bits" : "ten bits wrong"); b2l_mfc_init(); F.wrong10 = !how; F.blind10 = how;
		CHECK(dopen() == 0 && (o = ask, ctl(HAKIOS_MFC27_OPEN, &o)) == 0 && o.verdict == MFC_LEAVE_DEPTH && SAID("HEVC 10-bit is NOT what ffmpeg decodes"));
		order[0] = 0;
		CHECK((o = ask, ctl(HAKIOS_MFC27_OPEN, &o)) == 0 && o.verdict == MFC_LEAVE_DEPTH && order[0] == 0 && session(1, &o) == 0 && o.verdict == 0);
		dclose();
	}
	phone("b2l_mfc_10bit=0"); arg_ten = 0; b2l_mfc_init();
	CHECK(dopen() == 0 && (o = ask, ctl(HAKIOS_MFC27_OPEN, &o)) == 0 && o.verdict == MFC_LEAVE_DEPTH && !SAID("10-bit is") && session(1, &o) == 0);
	dclose();
}

static int
large_open(uint32_t kind, struct hakios_mfc27_open *o)
{
	const uint8_t *const headers[] = { large_h264, large_hevc, large_hevc10 };
	const uint32_t sizes[] = { sizeof(large_h264), sizeof(large_hevc), sizeof(large_hevc10) };
	struct hakios_mfc27_open small;
	F.big = false;
	if (kind != 0) { CHECK(session(1, &small) == 0 && ctl(HAKIOS_MFC27_CLOSE, NULL) == 0); }     /* the tests are made with the small streams */
	if (kind == 2) {
		small = (struct hakios_mfc27_open){ .abi = HAKIOS_MFC_ABI, .codec = 1, .header = (uint64_t)(uintptr_t)mfc_selftest_hevc10, .header_bytes = mfc_selftest_header_bytes(2) };
		CHECK(ctl(HAKIOS_MFC27_OPEN, &small) == 0 && (small.verdict != 0 || ctl(HAKIOS_MFC27_CLOSE, NULL) == 0));
	}
	F.big = true;
	*o = (struct hakios_mfc27_open){ .abi = HAKIOS_MFC_ABI, .codec = kind != 0, .header = (uint64_t)(uintptr_t)headers[kind], .header_bytes = sizes[kind] };
	return ctl(HAKIOS_MFC27_OPEN, o);
}
static int
large_decode(uint32_t unit, uint32_t surface, uint32_t bytes, uint32_t fps, struct hakios_mfc27_decode *d)
{
	for (uint32_t i = 0; i < sizeof(large_stream); i++) large_stream[i] = 0x55;
	large_stream[1 + 64] = (uint8_t)unit;
	*d = (struct hakios_mfc27_decode){ .stream = (uint64_t)(uintptr_t)(large_stream + 1), .bytes = bytes, .tag = unit, .surface = surface,
		.flags = (unit == 0 ? HAKIOS_MFC_SYNC : 0) | HAKIOS_MFC_FPS(fps) };
	return ctl(HAKIOS_MFC27_DECODE, d);
}

/* a film of 4K: what it takes, where its frames go, and the clock that follows it */
static void
test_large(void)
{
	struct hakios_mfc27_open o;
	struct hakios_mfc27_decode d;
	static const uint32_t format[] = { 0x34323076, 0x34323076, 0x78343230 };

	for (uint32_t kind = 0; kind < 3; kind++) {
		phone(kind == 0 ? "4K in H.264" : kind == 1 ? "4K in HEVC" : "4K in HEVC of ten bits"); b2l_mfc_init();
		CHECK(dopen() == 0 && large_open(kind, &o) == 0 && o.verdict == 0);
		CHECK(o.width == 3840 && o.height == 2160 && o.stride == (kind == 2 ? 7680 : 3840) && o.depth == (kind == 2 ? 10 : 8) && o.slots == 8);
		CHECK(o.recent == (kind == 2 ? 4 : 5) && o.stream_room >= 3840 * 2160 * 3 / 4);
		CHECK(rate_khz == 666000 && !b2l_mfc_heavy());          /* its times not known yet: as if it were 60 a second */
		uint32_t s[3];
		for (int i = 0; i < 3; i++) s[i] = surface_make(o.stride, 3840, 2160, o.rows, format[kind]);
		CHECK(surfaces[s[0]].bytes > (kind == 2 ? 24u << 20 : 12u << 20) && surfaces[s[0]].bytes < (kind == 2 ? 27u << 20 : 16u << 20));
		for (uint32_t unit = 0; unit < 6; unit++) {
			CHECK(large_decode(unit, s[unit % 3], 100000 + unit, unit < 2 ? 0 : 30, &d) == 0 && d.shown && d.shown_tag == unit && !d.shown_damaged);
			CHECK(large_seen(s[unit % 3], unit, &o) && F.faults == 0 && reachable() == surfaces[s[0]].bytes / 4096 && b2l_mfc_heavy());
			CHECK(rate_khz == (unit < 2 ? 666000 : 400000));
		}
		CHECK(rates_asked == 2 && SAID("the block's clock: 400 MHz"));
		/* it stands still: after two seconds and a look the clock is the least, and the memory may rest; the next picture has it back */
		CHECK(b2l_mfc_rest() == 0 && rate_khz == 400000);
		now_us += 2100000;
		CHECK(!b2l_mfc_heavy() && b2l_mfc_rest() == 0 && rate_khz == 267000 && b2l_mfc_rest() == 0 && rates_asked == 3);
		CHECK(large_decode(6, s[0], 100000, 30, &d) == 0 && rate_khz == 400000 && b2l_mfc_heavy() && rates_asked == 4);
		CHECK(large_decode(7, s[1], 250000, 60, &d) == 0 && rate_khz == 666000);
		for (uint32_t unit = 8; unit < 40; unit++) CHECK(large_decode(unit, s[unit % 3], 250000, 24, &d) == 0 && large_seen(s[unit % 3], unit, &o));
		CHECK(rate_khz == (kind == 2 ? 400000 : 267000));       /* 24 a second of eight bits: Samsung's too are at 267 MHz */
		CHECK(ctl(HAKIOS_MFC27_CLOSE, NULL) == 0 && rate_khz == 267000 && reachable() == 0 && !b2l_mfc_heavy());
		F.big = false;
		CHECK(session(0, &o) == 0 && rate_khz == 267000);
		dclose();
		CHECK(b2l_mfc_rest() == 0 && b2l_mfc_rest() == 1 && !fed && !b2l_mfc_heavy());
	}
	phone("b2l_mfc_4k=0"); arg_4k = 0; b2l_mfc_init();
	CHECK(dopen() == 0 && large_open(1, &o) == 0 && o.verdict == MFC_LEAVE_FRAMES && rates_asked == 0);
	dclose();
	phone("4K of ten bits on a phone of 4 GB"); max_mem = 4ull << 30; b2l_mfc_init();
	CHECK(dopen() == 0 && large_open(2, &o) == 0 && o.verdict == MFC_LEAVE_FRAMES && large_open(1, &o) == 0 && o.verdict == 0);
	dclose();
	max_mem = 7ull << 30;
	phone("b2l_mfc_recent=6"); arg_recent = 6; b2l_mfc_init();
	CHECK(dopen() == 0 && session(0, &o) == 0 && o.recent == 6);
	dclose();
}
