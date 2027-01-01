/* SPDX-License-Identifier: BSD-2-Clause
 * S10 port, round 151: what bsd/dev/b2l_mfc_enc.c does with a client, and with a firmware that goes wrong. Included by
 * driver_test.c. */
static int eopen(uint32_t n) { return encoder->d_open((dev_t)(41 << 8 | n), 0, 0, NULL); }
static void eclose(uint32_t n) { CHECK(encoder->d_close((dev_t)(41 << 8 | n), 0, 0, NULL) == 0); CHECK(!locked); }
static int ectl(uint32_t n, u_long cmd, void *arg) { const int e = encoder->d_ioctl((dev_t)(41 << 8 | n), cmd, (caddr_t)arg, 0, NULL); CHECK(!locked); return e; }
static uint32_t
enc_reachable(void)
{
	uint32_t n = 0;
	for (uint32_t mb = B2L_MFC_ENC_AT >> 20; mb < B2L_MFC_FRAME_AT >> 20; mb++) if (tlb2[mb]) for (int i = 0; i < 256; i++) n += tlb2[mb][i] != 0;
	return n;
}
static uint8_t enc_out[5 << 20];
static int
enc_session(uint32_t n, uint32_t surface, uint32_t w, uint32_t h, struct b2l_mfc_enc_open *o)
{
	*o = (struct b2l_mfc_enc_open){ .abi = B2L_MFC_ENC_ABI, .surface = surface, .width = w, .height = h, .bitrate = 5000000, .fps = 30, .profile = 2,
		.constant = 1, .primaries = 1, .transfer = 1, .matrix = 1 };
	return ectl(n, B2L_MFC_ENC_OPEN, o);
}
static int
enc_picture(uint32_t n, uint32_t surface, uint32_t key, uint32_t rate, struct b2l_mfc_enc_frame *f)
{
	memset(enc_out, 0x77, 64);
	*f = (struct b2l_mfc_enc_frame){ .stream = (uint64_t)(uintptr_t)enc_out, .surface = surface, .key = key, .ms = 33, .bitrate = rate };
	return ectl(n, B2L_MFC_ENC_FRAME, f);
}
static uint32_t
cpu_sum(uint32_t surface, uint32_t w, uint32_t rows)
{
	const struct surface *s = &surfaces[surface];
	uint32_t sum = 2166136261u;
	for (uint32_t i = 0; i < rows; i++) sum = enc_sum(sum, s->cpu + s->yo + i * s->stride, w);
	for (uint32_t i = 0; i < rows / 2; i++) sum = enc_sum(sum, s->cpu + s->uvo + i * s->stride, w);
	return sum;
}
static void drawn_on(uint32_t surface, uint32_t seed) { for (uint32_t i = 0; i < surfaces[surface].bytes; i++) surfaces[surface].cpu[i] = (uint8_t)(i * 7 + (i >> 9) * seed + seed); }

static void
test_encoder(void)
{
	struct b2l_mfc_enc_open o, again;
	struct b2l_mfc_enc_frame f;
	struct hakios_mfc27_open v;
	struct hakios_mfc27_decode d;
	uint32_t sum;

	phone("b2l_mfc_enc=0"); arg_enc = 0; b2l_mfc_init();
	CHECK(device != NULL && encoder == NULL && nodes_made == 0);
	phone("the car's picture"); b2l_mfc_init();
	CHECK(encoder != NULL && nodes_made == 2 && untouched());
	snprintf(caller, sizeof(caller), "backboardd"); CHECK(eopen(0) == EPERM && untouched());
	snprintf(caller, sizeof(caller), "airplayd"); CHECK(eopen(2) == EPERM && untouched());
	order[0] = 0;
	CHECK(eopen(0) == 0);
	/* the mark, then everything of the block for the first time, then the test, then the mark */
	CHECK(!strcmp(order, "bTPSPRDe") && Q.tries == 1 && Q.tries_done == 1);
	CHECK(SAID("encoder: self-test: 8 of 8 pictures right, the worst by 0") && SAID("encoder: RIGHT") && Q.pictures == 8 && Q.keys == 2 && Q.rate_changes == 1);
	CHECK(live() == 2 && reachable() == 0 && enc_reachable() == 0 && F.faults == 0 && allocations == 0 && !enc_inst[0].live && !echo.live);
	CHECK(eopen(0) == EBUSY && enc_picture(0, 1, 0, 0, &f) == ENXIO && ectl(0, 0x1234, &o) == ENOTTY);
	/* pictures that will not do, and none stays held */
	const uint32_t car = surface_make(1920, 1920, 640, 640, 0x34323066), other = surface_make(1920, 1920, 640, 640, 0x34323066),
	    wide = surface_make(1984, 1920, 640, 640, 0x34323066), bgra = surface_make(1920, 1920, 640, 640, 0x42475241), low = surface_make(1920, 1920, 640, 639, 0x34323066);
	CHECK(enc_session(0, 23, 1920, 640, &o) == ENXIO && enc_session(0, bgra, 1920, 640, &o) == ENXIO && enc_session(0, car, 1920, 656, &o) == ENXIO);
	surfaces[low].uvo = 1920 * 639; CHECK(enc_session(0, low, 1920, 640, &o) == ENXIO);     /* a row short */
	o = (struct b2l_mfc_enc_open){ .abi = 1 }; CHECK(ectl(0, B2L_MFC_ENC_OPEN, &o) == EINVAL);
	CHECK(enc_session(0, car, 1919, 640, &o) == EINVAL && enc_session(0, car, 64, 64, &o) == EINVAL);
	CHECK(enc_session(0, car, 1920, 640, &again) == 0 && enc_session(0, car, 1920, 640, &o) == EBUSY); o = again;
	CHECK(o.header_bytes > 16 && !memcmp(o.header, "\0\0\0\1\x67\x64\0\x20", 8) && o.stream_room == 1228800);      /* level 3.2 holds it */
	CHECK((R(MFC, MFC_R_E_SIGNAL_TYPE) & 0x03ffffff) == 0x03010101 && R(MFC, MFC_R_E_RC_MODE) == 0);
	for (uint32_t i = 0; i < 5; i++) {
		const uint32_t s = i & 1 ? other : car;
		drawn_on(s, i + 1); sum = cpu_sum(s, 1920, 640);
		CHECK(enc_picture(0, s, i == 3, i == 2 ? 3000000 : 0, &f) == 0 && f.bytes == 9 && f.is_key == (i == 0 || i == 3));
		CHECK(!memcmp(enc_out, i == 0 || i == 3 ? "\0\0\0\1\x65" : "\0\0\0\1\x41", 5) && !memcmp(enc_out + 5, &sum, 4));
		CHECK(surfaces[s].holds == 0 && reachable() == 0 && F.faults == 0 && Q.ms == 33);
	}
	CHECK(Q.rate_changes == 2 && enc_inst[0].rate == 3000000);
	/* pictures the block cannot read where they are: other rows than the session's, a plane at an odd place. The copy is read. */
	for (int i = 0; i < 3; i++) {
		const uint32_t s = i < 2 ? wide : car;
		if (i == 2) surfaces[car].uvo += 64;
		drawn_on(s, 20 + (uint32_t)i); sum = cpu_sum(s, 1920, 640);
		CHECK(enc_picture(0, s, 0, 0, &f) == 0 && !memcmp(enc_out + 5, &sum, 4) && surfaces[s].holds == 0 && F.faults == 0);
		if (i == 2) surfaces[car].uvo -= 64;
	}
	CHECK(enc_picture(0, bgra, 0, 0, &f) == ENXIO && surfaces[bgra].holds == 0);
	f = (struct b2l_mfc_enc_frame){ .surface = car }; CHECK(ectl(0, B2L_MFC_ENC_FRAME, &f) == EFAULT);
	f = (struct b2l_mfc_enc_frame){ .stream = (uint64_t)(uintptr_t)enc_out, .surface = car, .ms = 5000 };
	CHECK(ectl(0, B2L_MFC_ENC_FRAME, &f) == 0 && Q.ms == 1000);
	/* the decoder's client comes and goes meanwhile, and a second encoder: each its own instance, clocks and memory */
	snprintf(caller, sizeof(caller), "videocodecd");
	CHECK(dopen() == 0 && session(0, &v) == 0);
	const uint32_t held = surface_make(192, 176, 144, v.rows, 0x34323076);
	CHECK(decode(0, 0, held, &d) == 0 && picture(held, 0));
	drawn_on(car, 9); sum = cpu_sum(car, 1920, 640);
	CHECK(enc_picture(0, car, 0, 0, &f) == 0 && !memcmp(enc_out + 5, &sum, 4));
	snprintf(caller, sizeof(caller), "cameracaptured");
	CHECK(eopen(1) == 0 && Q.tries == 1);           /* tested once */
	const uint32_t film = surface_make(1920, 1920, 1080, 1088, 0x34323076);
	CHECK(enc_session(1, film, 1920, 1080, &o) == 0 && enc_inst[1].live && enc_inst[1].level == 40);
	drawn_on(film, 4); sum = cpu_sum(film, 1920, 1088);
	CHECK(enc_picture(1, film, 0, 0, &f) == 0 && f.is_key && !memcmp(enc_out + 5, &sum, 4));
	const uint32_t held2 = surface_make(192, 176, 144, v.rows, 0x34323076);
	CHECK(decode(0, 1, held2, &d) == 0 && picture(held2, 1));
	dclose();
	for (uint32_t q = 0x300C; q <= 0x305C; q += 4) CHECK(R(CMU, q) & 2);     /* the encoders are still there */
	CHECK(enc_picture(1, film, 1, 0, &f) == 0 && f.is_key && enc_picture(0, car, 0, 0, &f) == 0 && !f.is_key);
	CHECK(ectl(1, B2L_MFC_ENC_CLOSE, NULL) == 0 && enc_picture(1, film, 0, 0, &f) == ENXIO && enc_session(1, film, 1920, 1080, &o) == 0);
	eclose(1); eclose(0);
	CHECK(SAID("cameracaptured's session ends: 2 pictures of 1920x1080") && SAID("airplayd's session ends") && F.faults == 0);
	for (uint32_t q = 0x300C; q <= 0x305C; q += 4) CHECK(R(CMU, q) == 0x5004);
	for (uint32_t i = 0; i < 24; i++) CHECK(surfaces[i].holds == 0);
	CHECK(live() == 2 + 5 + 3 && reachable() == 0 && enc_reachable() == 0 && allocations == 0);
	/* a surface that ends with its last page: what is read ahead is there, and is taken away again */
	/* a film whose surfaces have its 1080 rows and no more: the copy goes on with the last row, and with the last samples */
	phone("a film's tight surfaces"); snprintf(caller, sizeof(caller), "cameracaptured"); b2l_mfc_init(); CHECK(eopen(0) == 0);
	for (int k = 0; k < 2; k++) {
		const uint32_t w = k ? 1910 : 1920, tightly = surface_make(w, w, 1080, 1080, 0x34323076);
		CHECK(enc_session(0, tightly, w, 1080, &o) == 0 && enc_inst[0].stride == 1920);
		for (int i = 0; i < 2; i++) {
			drawn_on(tightly, 5 + (uint32_t)i);
			const uint8_t *y = surfaces[tightly].cpu + surfaces[tightly].yo, *uv = surfaces[tightly].cpu + surfaces[tightly].uvo;
			sum = 2166136261u;
			for (uint32_t r = 0; r < 1088; r++) sum = enc_sum(sum, y + (r < 1080 ? r : 1079) * w, w);
			for (uint32_t r = 0; r < 544; r++) sum = enc_sum(sum, uv + (r < 540 ? r : 539) * w, w);
			CHECK(enc_picture(0, tightly, 0, 0, &f) == 0 && !memcmp(enc_out + 5, &sum, 4) && surfaces[tightly].holds == 0 && F.faults == 0);
			CHECK(last_blocks[0] == y[w - 1] && last_blocks[1] == uv[w - 2] && last_blocks[2] == uv[w - 1]);
		}
		CHECK(ectl(0, B2L_MFC_ENC_CLOSE, NULL) == 0 && reachable() == 0 && enc_reachable() == 0 && live() == 2 + 1 + (uint32_t)k);
	}
	CHECK(SAID("(1 of them key, 2 copied first)"));
	memory_refuse = 3; CHECK(enc_session(0, 1, 1920, 1080, &o) == 0 && enc_picture(0, 1, 0, 0, &f) == ENOMEM && surfaces[1].holds == 0); memory_refuse = 0;
	eclose(0);
	phone("a surface with nothing after it"); snprintf(caller, sizeof(caller), "airplayd"); b2l_mfc_init(); CHECK(eopen(0) == 0);
	const uint32_t tight = surface_make(2048, 2048, 512, 512, 0x34323066);
	CHECK(surfaces[tight].bytes == 2048 * 512 * 3 / 2 && enc_session(0, tight, 2048, 512, &o) == 0);
	for (int i = 0; i < 3; i++) { drawn_on(tight, 3); CHECK(enc_picture(0, tight, 0, 0, &f) == 0 && F.faults == 0 && reachable() == 0); }
	eclose(0);
	/* the levels, against the standard's table */
	struct mfc_enc_settings s = { .width = 1920, .height = 1080, .y_stride = 1920, .uv_stride = 1920, .bitrate = 17000000, .fps = 30, .profile = 2 };
	CHECK(mfc_enc_settle(&s) && s.level == 40); s.level = 0; s.fps = 60; CHECK(mfc_enc_settle(&s) && s.level == 42);
	s.level = 51; CHECK(mfc_enc_settle(&s) && s.level == 51); s.level = 31; CHECK(mfc_enc_settle(&s) && s.level == 42);
	s = (struct mfc_enc_settings){ .width = 1280, .height = 720, .y_stride = 1280, .uv_stride = 1280, .bitrate = 1, .fps = 0, .profile = 3 };
	CHECK(mfc_enc_settle(&s) && s.level == 31 && s.fps == 30 && s.bitrate == 64000);
	s.bitrate = 15000000; s.level = 0; CHECK(mfc_enc_settle(&s) && s.level == 32); s.profile = 2; s.level = 0; CHECK(mfc_enc_settle(&s) && s.level == 31);
	s.uv_stride = 1344; CHECK(!mfc_enc_settle(&s));
	s = (struct mfc_enc_settings){ .width = 3840, .height = 2160, .y_stride = 3840, .uv_stride = 3840, .bitrate = 1u << 31, .fps = 60, .profile = 2 };
	CHECK(mfc_enc_settle(&s) && s.level == 52 && s.bitrate == 100000000); s.fps = 120; CHECK(!mfc_enc_settle(&s));
}

static void
test_encoder_wrong(void)
{
	struct b2l_mfc_enc_open o;
	struct b2l_mfc_enc_frame f;

	/* each way the block can fail its test: not used in this boot, everything given back, and the decoder not touched by it */
	for (int i = 0; i < 6; i++) {
		phone("an encoder that is not right"); snprintf(caller, sizeof(caller), "airplayd");
		*(i == 0 ? &Q.refuse : i == 1 ? &Q.no_header : i == 2 ? &Q.no_key : i == 3 ? &Q.blurred : i == 4 ? &Q.others : &Q.nothing) = true;
		b2l_mfc_init();
		CHECK(eopen(0) == ENXIO && SAID("NOT RIGHT") && Q.tries_done == 1 && live() == 2 && enc_reachable() == 0 && reachable() == 0 && allocations == 0);
		CHECK(!enc_inst[0].live && !echo.live && eopen(1) == ENXIO && Q.tries == 1);
		for (uint32_t q = 0x300C; q <= 0x305C; q += 4) CHECK(R(CMU, q) == 0x5004);
		snprintf(caller, sizeof(caller), "videocodecd"); CHECK(dopen() == 0); dclose();
	}
	phone("no memory for the test"); snprintf(caller, sizeof(caller), "airplayd"); b2l_mfc_init();
	CHECK(eopen(0) == 0); eclose(0);
	for (uint32_t k = 1; k <= 8; k++) {
		phone("no memory for the test"); snprintf(caller, sizeof(caller), "videocodecd"); b2l_mfc_init(); CHECK(dopen() == 0); dclose();
		snprintf(caller, sizeof(caller), "airplayd"); memory_refuse = k;
		CHECK(eopen(0) == EBUSY && live() == 2 && enc_reachable() == 0 && reachable() == 0 && allocations == 0 && !SAID("NOT RIGHT"));
		memory_refuse = 0; CHECK(eopen(0) == 0); eclose(0);      /* tried again */
	}
	phone("the last tries never ended"); snprintf(caller, sizeof(caller), "airplayd"); Q.never_ended = true; b2l_mfc_init();
	CHECK(eopen(0) == ENXIO && untouched() && SAID("NEVER ENDED") && eopen(1) == ENXIO && Q.tries == 1 && Q.tries_done == 0); Q.never_ended = false;
	phone("the block itself does not start"); snprintf(caller, sizeof(caller), "airplayd"); F.silent = true; b2l_mfc_init();
	CHECK(eopen(0) == ENXIO && Q.tries_done == 1 && eopen(0) == ENXIO);
	/* in the middle of a client's pictures */
	phone("a picture that does not fit"); snprintf(caller, sizeof(caller), "airplayd"); b2l_mfc_init(); CHECK(eopen(0) == 0);
	uint32_t car = surface_make(1920, 1920, 640, 640, 0x34323066);
	CHECK(enc_session(0, car, 1920, 640, &o) == 0 && enc_picture(0, car, 0, 0, &f) == 0);
	Q.full = true; CHECK(enc_picture(0, car, 0, 0, &f) == EFBIG && surfaces[car].holds == 0 && reachable() == 0); Q.full = false;
	Q.others = true; CHECK(enc_picture(0, car, 0, 0, &f) == EPROTO && f.bytes == 0); Q.others = false;
	CHECK(ectl(0, B2L_MFC_ENC_CLOSE, NULL) == 0 && enc_session(0, car, 1920, 640, &o) == 0 && enc_picture(0, car, 0, 0, &f) == 0 && f.is_key);
	Q.hang = true;
	CHECK(enc_picture(0, car, 0, 0, &f) == EIO && SAID("NOT UNDERSTOOD") && R(MFC, 0) == 0 && R(MMU0, 0) == 3);
	CHECK(surfaces[car].holds == 1 && ectl(0, B2L_MFC_ENC_CLOSE, NULL) == EIO);      /* what the block had is kept from everyone */
	const uint32_t kept = live();
	eclose(0); CHECK(eopen(0) == ENXIO && live() == kept && kept == 2 + 1 + 2);     /* the session's memory too */
	snprintf(caller, sizeof(caller), "videocodecd"); CHECK(dopen() == ENXIO);
}

/* round 177: HEVC, tried by itself in the place of the client that wants it; a car's picture has the block's time before it */
static int
hevc_session(uint32_t n, uint32_t surface, uint32_t w, uint32_t h, uint32_t rate, uint32_t fps, struct b2l_mfc_enc_open *o)
{
	*o = (struct b2l_mfc_enc_open){ .abi = B2L_MFC_ENC_ABI, .surface = surface, .width = w, .height = h, .bitrate = rate, .fps = fps, .profile = B2L_MFC_ENC_HEVC,
		.primaries = 1, .transfer = 1, .matrix = 1 };
	return ectl(n, B2L_MFC_ENC_OPEN, o);
}

static void
test_encoder_hevc(void)
{
	struct b2l_mfc_enc_open o;
	struct b2l_mfc_enc_frame f;
	struct hakios_mfc27_open v;
	struct hakios_mfc27_decode d;
	uint32_t sum;

	phone("a film in HEVC"); snprintf(caller, sizeof(caller), "cameracaptured"); b2l_mfc_init(); CHECK(eopen(0) == 0 && Q.hevc_tries == 0);
	const uint32_t film = surface_make(1920, 1920, 1080, 1088, 0x34323066);
	order[0] = 0;
	CHECK(hevc_session(0, film, 1920, 1080, 8000000, 30, &o) == 0 && !strcmp(order, "hTDH") && Q.hevc_tries == 1 && Q.hevc_done == 1);
	CHECK(SAID("encoder: self-test: 8 of 8 pictures right") && SAID("encoder: HEVC: RIGHT") && SAID("cameracaptured: HEVC, 1920x1080"));
	CHECK(enc_inst[0].hevc && !echo.live && enc_inst[0].level == 40 && !memcmp(o.header, "\0\0\0\1\x40\1", 6) && o.header_bytes > 60 && reachable() == 0 && F.faults == 0);
	CHECK((R(MFC, MFC_R_E_SIGNAL_TYPE) & 0x03ffffff) == 0x03010101 && rate_khz == 267000 && rates_asked == 0);
	for (uint32_t i = 0; i < 5; i++) {
		drawn_on(film, i + 1); sum = cpu_sum(film, 1920, 1088);
		CHECK(enc_picture(0, film, i == 3, 0, &f) == 0 && f.bytes == 10 && f.is_key == (i == 0 || i == 3) && !memcmp(enc_out + 6, &sum, 4) && F.faults == 0);
		CHECK(enc_out[4] == (i == 0 || i == 3 ? 0x26 : 0x02) && surfaces[film].holds == 0);
	}
	CHECK(ectl(0, B2L_MFC_ENC_CLOSE, NULL) == 0 && enc_reachable() == 0 && live() == 2 + 1);
	CHECK(hevc_session(0, film, 1920, 1080, 8000000, 30, &o) == 0 && Q.hevc_tries == 1 && ectl(0, B2L_MFC_ENC_CLOSE, NULL) == 0);        /* tested once */
	CHECK(enc_session(0, film, 1920, 1080, &o) == 0 && !enc_inst[0].hevc && ectl(0, B2L_MFC_ENC_CLOSE, NULL) == 0);
	/* 4K asks for a quicker clock and gives it back; and the memory is not to rest while it goes on */
	const uint32_t large = surface_make(3840, 3840, 2160, 2160, 0x34323076);
	CHECK(hevc_session(0, large, 3840, 2160, 24000000, 30, &o) == 0 && enc_inst[0].level == 50 && rate_khz == 534000);
	drawn_on(large, 3); sum = cpu_sum(large, 3840, 2160);
	CHECK(enc_picture(0, large, 0, 0, &f) == 0 && !memcmp(enc_out + 6, &sum, 4) && b2l_mfc_heavy() && F.faults == 0);
	/* beside a car's picture, which asks for nothing and is as it was */
	snprintf(caller, sizeof(caller), "airplayd"); CHECK(eopen(1) == 0 && Q.tries == 1);
	const uint32_t car = surface_make(1920, 1920, 640, 640, 0x34323066);
	CHECK(enc_session(1, car, 1920, 640, &o) == 0 && enc_inst[1].live && !enc_inst[1].hevc && rate_khz == 534000);
	drawn_on(car, 9); sum = cpu_sum(car, 1920, 640);
	CHECK(enc_picture(1, car, 0, 0, &f) == 0 && !memcmp(enc_out + 5, &sum, 4));
	const uint32_t asked = rates_asked;
	eclose(0); CHECK(rate_khz == 267000 && rates_asked == asked + 1 && !b2l_mfc_heavy());
	for (int i = 0; i < 3; i++) CHECK(enc_picture(1, car, 0, 0, &f) == 0 && rates_asked == asked + 1);
	now_us += 3000000; CHECK(b2l_mfc_rest() == 0 && enc_picture(1, car, 0, 0, &f) == 0 && rates_asked == asked + 1);
	eclose(1); CHECK(enc_reachable() == 0 && live() == 2 + 3 && allocations == 0);

	phone("HEVC not while a car's picture goes on"); snprintf(caller, sizeof(caller), "airplayd"); b2l_mfc_init(); CHECK(eopen(0) == 0);
	const uint32_t car2 = surface_make(1920, 1920, 640, 640, 0x34323066), film2 = surface_make(1920, 1920, 1080, 1088, 0x34323066);
	CHECK(enc_session(0, car2, 1920, 640, &o) == 0 && enc_picture(0, car2, 0, 0, &f) == 0);
	snprintf(caller, sizeof(caller), "videocodecd"); CHECK(eopen(1) == 0);
	const uint32_t commands = F.commands;
	CHECK(hevc_session(1, film2, 1920, 1080, 8000000, 30, &o) == EBUSY && F.commands == commands && Q.hevc_tries == 0);
	CHECK(enc_picture(0, car2, 0, 0, &f) == 0 && !f.is_key);
	eclose(0);
	/* and over another film, with somebody's film being decoded: in the second place, and none of them is touched */
	snprintf(caller, sizeof(caller), "cameracaptured"); CHECK(eopen(0) == 0 && enc_session(0, film2, 1920, 1080, &o) == 0 && enc_picture(0, film2, 0, 0, &f) == 0);
	snprintf(caller, sizeof(caller), "videocodecd"); CHECK(dopen() == 0 && session(0, &v) == 0);
	const uint32_t held = surface_make(192, 176, 144, v.rows, 0x34323076), held2 = surface_make(192, 176, 144, v.rows, 0x34323076);
	CHECK(decode(0, 0, held, &d) == 0 && picture(held, 0));
	CHECK(hevc_session(1, film2, 1920, 1080, 8000000, 30, &o) == EBUSY && Q.hevc_tries == 1 && Q.hevc_done == 1);          /* the decoder's HEVC is not known, and it is busy */
	CHECK(decode(0, 1, held2, &d) == 0 && picture(held2, 1) && ctl(HAKIOS_MFC27_CLOSE, NULL) == 0);
	CHECK(hevc_session(1, film2, 1920, 1080, 8000000, 30, &o) == 0 && enc_inst[1].hevc && Q.hevc_tries == 2);
	drawn_on(film2, 7); sum = cpu_sum(film2, 1920, 1088);
	CHECK(enc_picture(0, film2, 0, 0, &f) == 0 && !f.is_key && !memcmp(enc_out + 5, &sum, 4) && enc_picture(1, film2, 0, 0, &f) == 0 && f.is_key && !memcmp(enc_out + 6, &sum, 4));
	dclose(); eclose(0); eclose(1); CHECK(F.faults == 0 && enc_reachable() == 0 && live() == 2 + 4 && allocations == 0);

	phone("HEVC that comes out wrong"); snprintf(caller, sizeof(caller), "cameracaptured"); Q.hevc_wrong = true; b2l_mfc_init(); CHECK(eopen(0) == 0);
	const uint32_t film3 = surface_make(1920, 1920, 1080, 1088, 0x34323066);
	CHECK(hevc_session(0, film3, 1920, 1080, 8000000, 30, &o) == ENXIO && SAID("HEVC: NOT RIGHT") && Q.hevc_done == 1 && enc_reachable() == 0 && live() == 2 + 1);
	CHECK(hevc_session(0, film3, 1920, 1080, 8000000, 30, &o) == ENXIO && Q.hevc_tries == 1 && enc_session(0, film3, 1920, 1080, &o) == 0 && enc_picture(0, film3, 0, 0, &f) == 0);
	eclose(0);
	for (uint32_t k = 1; k <= 8; k++) {
		phone("no memory for HEVC's test"); snprintf(caller, sizeof(caller), "cameracaptured"); b2l_mfc_init(); CHECK(eopen(0) == 0);
		const uint32_t film4 = surface_make(1920, 1920, 1080, 1088, 0x34323066);
		memory_refuse = k; CHECK(hevc_session(0, film4, 1920, 1080, 8000000, 30, &o) == ENOMEM && live() == 2 + 1 && enc_reachable() == 0 && reachable() == 0 && allocations == 0);
		memory_refuse = 0; CHECK(hevc_session(0, film4, 1920, 1080, 8000000, 30, &o) == 0); eclose(0);
	}
	phone("HEVC's last tries never ended"); snprintf(caller, sizeof(caller), "cameracaptured"); Q.hevc_never = true; b2l_mfc_init(); CHECK(eopen(0) == 0);
	const uint32_t film5 = surface_make(1920, 1920, 1080, 1088, 0x34323066);
	CHECK(hevc_session(0, film5, 1920, 1080, 8000000, 30, &o) == ENXIO && SAID("NEVER ENDED") && Q.hevc_done == 0 && enc_session(0, film5, 1920, 1080, &o) == 0);
	eclose(0); Q.hevc_never = false;
	phone("b2l_mfc_enc_hevc=0"); snprintf(caller, sizeof(caller), "cameracaptured"); arg_hevc = 0; b2l_mfc_init(); CHECK(eopen(0) == 0);
	const uint32_t film6 = surface_make(1920, 1920, 1080, 1088, 0x34323066);
	CHECK(hevc_session(0, film6, 1920, 1080, 8000000, 30, &o) == ENXIO && Q.hevc_tries == 0 && enc_session(0, film6, 1920, 1080, &o) == 0);
	eclose(0);
}

/* round 179: ten bits a sample, for films in HDR: a test and a mark of its own; whatever becomes of it, HEVC of eight bits is as it was */
static int
ten_session(uint32_t n, uint32_t surface, uint32_t w, uint32_t h, struct b2l_mfc_enc_open *o)
{
	*o = (struct b2l_mfc_enc_open){ .abi = B2L_MFC_ENC_ABI, .surface = surface, .width = w, .height = h, .bitrate = 12000000, .fps = 30, .profile = B2L_MFC_ENC_HEVC10,
		.primaries = 9, .transfer = 18, .matrix = 9 };
	return ectl(n, B2L_MFC_ENC_OPEN, o);
}

static void
test_encoder_ten(void)
{
	struct b2l_mfc_enc_open o;
	struct b2l_mfc_enc_frame f;
	uint32_t sum;

	phone("a film in HDR"); snprintf(caller, sizeof(caller), "cameracaptured"); b2l_mfc_init(); CHECK(eopen(0) == 0);
	const uint32_t film = surface_make(3840, 1920, 1080, 1088, 0x78343230), full = surface_make(3840, 1920, 1080, 1088, 0x78663230),
	    eight = surface_make(3840, 1920, 1080, 1088, 0x34323076), thin = surface_make(1920, 1920, 1080, 1088, 0x78343230);
	CHECK(ten_session(0, eight, 1920, 1080, &o) == ENXIO && Q.ten_tries == 1 && Q.ten_done == 1 && SAID("encoder: HEVC of ten bits: RIGHT") && Q.hevc_tries == 0);
	CHECK(SAID("encoder: self-test: 8 of 8 pictures right, the worst by 0") && !SAID("encoder: HEVC: "));
	CHECK(hevc_session(0, film, 1920, 1080, 8000000, 30, &o) == ENXIO && Q.hevc_tries == 1 && enc_session(0, film, 1920, 1080, &o) == ENXIO);
	CHECK(ten_session(0, thin, 1920, 1080, &o) == ENXIO);           /* rows of half the bytes */
	CHECK(ten_session(0, film, 1920, 1080, &o) == 0 && Q.ten_tries == 1 && enc_inst[0].ten && enc_inst[0].stride == 3840 && enc_inst[0].level == 40 && reachable() == 0 && F.faults == 0);
	CHECK((R(MFC, MFC_R_E_PROFILE) & 0xff00ff) == 0x240003 && (R(MFC, MFC_R_E_SIGNAL_TYPE) & 0x03ffffff) == 0x01091209 && rate_khz == 267000);
	CHECK(SAID("cameracaptured: HEVC of ten bits, 1920x1080 in rows of 3840") && SAID("levels 64 to 940, colours 9 18 9"));
	for (uint32_t i = 0; i < 4; i++) {
		drawn_on(film, i + 1); sum = cpu_sum(film, 3840, 1088);
		CHECK(enc_picture(0, film, i == 2, 0, &f) == 0 && f.is_key == (i == 0 || i == 2) && !memcmp(enc_out + 6, &sum, 4) && F.faults == 0 && surfaces[film].holds == 0);
	}
	CHECK(enc_picture(0, eight, 0, 0, &f) == ENXIO && enc_picture(0, full, 0, 0, &f) == 0 && ectl(0, B2L_MFC_ENC_CLOSE, NULL) == 0);
	CHECK(ten_session(0, full, 1920, 1080, &o) == 0 && (R(MFC, MFC_R_E_SIGNAL_TYPE) & 0x03ffffff) == 0x03091209 && ectl(0, B2L_MFC_ENC_CLOSE, NULL) == 0);
	/* rows the block cannot read where they are: the copy goes on with whole samples of two bytes */
	const uint32_t tight = surface_make(3820, 1910, 1080, 1080, 0x78343230);
	CHECK(ten_session(0, tight, 1910, 1080, &o) == 0 && enc_inst[0].stride == 3840);
	drawn_on(tight, 5);
	const uint8_t *y = surfaces[tight].cpu + surfaces[tight].yo, *uv = surfaces[tight].cpu + surfaces[tight].uvo;
	sum = 2166136261u;
	for (uint32_t r = 0; r < 1088; r++) sum = enc_sum(sum, y + (r < 1080 ? r : 1079) * 3820, 3820);
	for (uint32_t r = 0; r < 544; r++) sum = enc_sum(sum, uv + (r < 540 ? r : 539) * 3820, 3820);
	CHECK(enc_picture(0, tight, 0, 0, &f) == 0 && !memcmp(enc_out + 6, &sum, 4) && surfaces[tight].holds == 0 && F.faults == 0);
	CHECK(last_blocks[0] == y[3819] && last_blocks[3] == y[3818] && y[3818] != y[3819] && last_blocks[1] == uv[3818] && last_blocks[2] == uv[3819]);
	CHECK(ectl(0, B2L_MFC_ENC_CLOSE, NULL) == 0);
	/* 4K of ten bits is not taken */
	const uint32_t large = surface_make(7680, 3840, 2160, 2160, 0x78343230);
	CHECK(ten_session(0, large, 3840, 2160, &o) == EINVAL);
	eclose(0); CHECK(enc_reachable() == 0 && reachable() == 0 && live() == 2 + 6 && allocations == 0);

	/* wrong by what eight bits would not be (the lowest byte alone), or a header that says eight: not used, and eight bits are */
	for (int how = 0; how < 2; how++) {
		phone("ten bits that come out wrong"); snprintf(caller, sizeof(caller), "cameracaptured"); *(how ? &Q.ten_eight : &Q.ten_wrong) = true; b2l_mfc_init(); CHECK(eopen(0) == 0);
		const uint32_t film2 = surface_make(3840, 1920, 1080, 1088, 0x78343230), film3 = surface_make(1920, 1920, 1080, 1088, 0x34323066);
		CHECK(ten_session(0, film2, 1920, 1080, &o) == ENXIO && SAID("HEVC of ten bits: NOT RIGHT") && enc_reachable() == 0 && live() == 2 + 2 && allocations == 0);
		CHECK(ten_session(0, film2, 1920, 1080, &o) == ENXIO && Q.ten_tries == 1 && hevc_session(0, film3, 1920, 1080, 8000000, 30, &o) == 0 && enc_picture(0, film3, 0, 0, &f) == 0);
		eclose(0);
	}
	phone("a decoder that does not read ten bits"); snprintf(caller, sizeof(caller), "cameracaptured"); F.wrong10 = true; b2l_mfc_init(); CHECK(eopen(0) == 0);
	const uint32_t film4 = surface_make(3840, 1920, 1080, 1088, 0x78343230);
	CHECK(ten_session(0, film4, 1920, 1080, &o) == ENXIO && Q.ten_done == 1); eclose(0);
	for (int which = 0; which < 3; which++) {
		phone("ten bits switched off"); snprintf(caller, sizeof(caller), "cameracaptured"); *(which == 0 ? &arg_enc_ten : which == 1 ? &arg_ten : &arg_hevc) = 0; b2l_mfc_init();
		const uint32_t film5 = surface_make(3840, 1920, 1080, 1088, 0x78343230), film6 = surface_make(1920, 1920, 1080, 1088, 0x34323066);
		CHECK(eopen(0) == 0 && ten_session(0, film5, 1920, 1080, &o) == ENXIO && Q.ten_tries == (which == 1));
		CHECK(hevc_session(0, film6, 1920, 1080, 8000000, 30, &o) == (which == 2 ? ENXIO : 0)); eclose(0);
	}
	phone("ten bits' last tries never ended"); snprintf(caller, sizeof(caller), "cameracaptured"); Q.ten_never = true; b2l_mfc_init(); CHECK(eopen(0) == 0);
	const uint32_t film7 = surface_make(3840, 1920, 1080, 1088, 0x78343230);
	CHECK(ten_session(0, film7, 1920, 1080, &o) == ENXIO && SAID("TRIES OF HEVC of ten bits NEVER ENDED") && Q.ten_done == 0); eclose(0); Q.ten_never = false;
}
