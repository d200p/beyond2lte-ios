/* SPDX-License-Identifier: BSD-2-Clause
 * The satellite receiver's scenes on tests/ssp/driver_test.c's made-up hub; tests/test_gnss_pipe.py puts this file in
 * and the hub's answers with it. The program (gpsd's stand-in) acts in steps, between two moments of the hub's thread. */
static const struct cdevsw *gnss_device;
static int arg_gnss = -1;

/* ---- the chip's side ---- */
static struct { unsigned calls, kinds, pins, words, starts, stops, on, off, chip; } heard;
static bool gnss_rpc_in(uint16_t id, const uint8_t *d, uint16_t n)
{
	heard.calls++;
	switch (id) {
	case 0x1C: CHECK(n == 1 && d[0] <= 1, "the stream's call"); d[0] ? heard.on++ : heard.off++; return true;
	case 0x34: CHECK(n == 2 && d[0] == 17, "the pin's call"); heard.pins++; return true;
	case 0x2B: CHECK(n == 6 && d[0] == 1, "the log's call"); heard.kinds++; return true;
	case 0x1E:
		CHECK(n >= 3 && shub_le16(d) == n - 2, "a message of %u in %u bytes: the hub asserts", shub_le16(d), n);
		heard.chip++;
		out_rpc(0x1F, (const uint8_t *)"\3\0abc", 5, true);
		return true;
	case 0x401:
		CHECK(n >= 4 && shub_le16(d) == n - 3 && d[n - 1] == 0 && strlen((const char *)d + 2) + 1 == shub_le16(d), "a word whose length is wrong: the hub asserts");
		heard.words++;
		if (strcmp((const char *)d + 2, "gnss_start") == 0) {
			static const char where[] = "..ONCHIP_NMEA[0][$GPGGA,101112.00,1234.5678,N,01234.5678,E,1,07,1.1,20.0,M,0.0,M,,*55";
			heard.starts++;
			out_rpc(SHUB_RPC_LOG, (const uint8_t *)where, sizeof(where) - 1, false);
		}
		if (strcmp((const char *)d + 2, "gnss_stop") == 0) heard.stops++;
		return true;
	default: return false;
	}
}

/* ---- the program's side ---- */
typedef int rw_fn(int, struct uio *, int);
static int put(const void *p, unsigned n)
{
	struct uio u = { (char *)(uintptr_t)p, n };
	uio_out = true;
	const long long had = u.left;
	int e = ((rw_fn *)gnss_device->d_write)(0, &u, 0);
	uio_out = false;
	if (e == EWOULDBLOCK && u.left != had) e = 0;   /* as XNU's write() does: bytes went, so it is success */
	return e;
}
static int call(uint16_t id, const void *d, unsigned n)
{
	uint8_t q[1100] = { 'R', (uint8_t)id, (uint8_t)(id >> 8) };
	memcpy(q + 3, d, n);
	return put(q, 3 + n);
}
static struct rec { uint8_t kind, flags; uint16_t id, n; uint8_t d[1100]; } recs[64];
static unsigned nrecs;
static int take(void)                   /* what waits, as records */
{
	static uint8_t b[70000];
	unsigned have = 0;
	int e;
	nrecs = 0;
	do {
		struct uio u = { (char *)b + have, 777 };
		e = ((rw_fn *)gnss_device->d_read)(0, &u, 0);
		if (e == 0) have += 777u - (unsigned)u.left;
	} while (e == 0);
	for (unsigned at = 0; at + 6 <= have;) {
		struct rec *r = &recs[nrecs < 63 ? nrecs++ : 63];
		r->kind = b[at]; r->flags = b[at + 1]; r->id = shub_le16(b + at + 2); r->n = shub_le16(b + at + 4);
		CHECK(r->n <= sizeof(r->d) && at + 6 + r->n <= have, "a record cut short");
		if (r->n > sizeof(r->d) || at + 6 + r->n > have) break;
		memcpy(r->d, b + at + 6, r->n);
		at += 6u + r->n;
	}
	return e;
}
static const struct rec *find(uint8_t kind, uint16_t id)
{
	for (unsigned i = 0; i < nrecs; i++) if (recs[i].kind == kind && recs[i].id == id) return &recs[i];
	return NULL;
}
static int gnss_opened(void) { return gnss_device->d_open(0, 0, 0, NULL); }
static bool gnss_scene(void) { return strncmp(scene, "gnss", 4) == 0; }
#define LOG_HAS(t) (strstr(lines, t) != NULL)
static const uint8_t one = 1;

static void gnss_steps(void)
{
	static unsigned at, accel_then;
	if (SCENE("gnss-none")) { if (at++ == 0) { AFTER_(60000); } b2l_shub_quiesce(); AFTER_(60000); }
	switch (at++) {
	case 0:                                                 /* 39 s: the hub is not there yet */
		CHECK(gnss_device && !hub.on, "the device before the hub");
		who = "Maps"; CHECK(gnss_opened() == EPERM, "another program opens it"); who = "gpsd";
		CHECK(gnss_opened() == 0 && gnss_opened() == EBUSY, "one opener");
		CHECK(call(0x1C, &one, 1) == EAGAIN, "a call without a hub");
		{
			const uint8_t first[7] = { 'E', 1, 0, 0, 0, 0, 0 }, rest[7] = { 'E', 1, 0, 0xe8, 3, 0, 0 }, none[7] = { 'E', 2, 0 }, past[7] = { 'E', 0, 0, 16, 0, 0, 0 };
			const bool filled = !SCENE("gnss-empty") && !SCENE("gnss-damaged");
			const struct rec *r;
			CHECK(put(first, 7) == 0 && take() == EAGAIN && (r = find('E', 1)) && r->flags == filled, "a piece of the software");
			if (filled) CHECK(r->n == 1008 && shub_le32(r->d) == 0x78000 && shub_le32(r->d + 4) == 1500 && r->d[8] == 16 && r->d[1007] == (uint8_t)(16 + 999), "the first piece's bytes");
			CHECK(put(rest, 7) == 0 && take() == EAGAIN && (r = find('E', 1)) && r->flags == filled && (!filled || (r->n == 508 && r->d[8] == (uint8_t)(16 + 1000))), "its rest");
			CHECK(put(none, 7) == 0 && take() == EAGAIN && (r = find('E', 2)) && !r->flags && !r->n, "a piece that is not there");
			CHECK(put(past, 7) == 0 && take() == EAGAIN && (r = find('E', 0)) && !r->flags, "past the end of a piece");
			CHECK(put(first, 6) == EINVAL && put("x", 1) == EINVAL, "a request in no form");
		}
		AFTER_(80000);
	case 1:
		CHECK(hub.app && call(0x1C, &one, 1) == EAGAIN && heard.calls == 0, "a call before the hub has settled");
		AFTER_(160000);
	case 2: {
		static const uint8_t mem[] = { 0, 0, 0x80, 0, 1, 0, 9 }, kind[] = { 1, 0x0c, 255, 255, 255, 255 }, words[][16] = { "\x0a\0gnss_start", "\x0c\0gnss_start", "\x0c\0gnss_stort" };
		CHECK(call(0x05, mem, sizeof(mem)) == EINVAL && call(0x2E, mem, 4) == EINVAL && call(0x1D, &one, 1) == EINVAL && call(0x20, mem, 7) == EINVAL, "a call that is not the receiver's");
		CHECK(call(0x1C, "\2", 1) == EINVAL && call(0x1C, mem, 0) == EINVAL && call(0x34, "\1\1", 2) == EINVAL && call(0x2B, kind, 6) == EINVAL, "a call in the wrong form");
		CHECK(call(0x1E, "\5\0abc", 5) == EINVAL && call(0x1E, "\0\0", 2) == EINVAL, "a message whose length is wrong");
		CHECK(call(0x401, words[0], 14) == EINVAL && call(0x401, words[1], 14) == EINVAL && call(0x401, words[2], 14) == EINVAL, "a word whose length or text is wrong");
		CHECK(!LOG_HAS("4500.0000"), "?");
		CHECK(call(0x1C, &one, 1) == 0, "the first call");
		CHECK(call(0x1C, &one, 1) == EBUSY, "two calls at once");
		accel_then = hub.sent[SSP_ACCEL];
		AFTER_(700);
	}
	case 3:
		CHECK(take() == EAGAIN && find('A', 0x1C) && find('A', 0x1C)->flags == 1 && heard.on == 1 && heard.calls == 1, "its outcome");
		CHECK(call(0x34, "\x11\1", 2) == 0, "the pin");
		AFTER_(700);
	case 4: { static const uint8_t kind[] = { 1, 0x0e, 255, 255, 255, 255 }; CHECK(find('A', 0x34) == NULL && take() == EAGAIN && find('A', 0x34) && call(0x2B, kind, 6) == 0, "a kind of log"); AFTER_(700); }
	case 5: { static const uint8_t kind[] = { 1, 0x16, 255, 255, 255, 255 }; CHECK(call(0x2B, kind, 6) == EAGAIN && heard.kinds == 1, "two kinds of log at once"); AFTER_(1500); }
	case 6: { static const uint8_t kind[] = { 1, 0x16, 255, 255, 255, 255 }; CHECK(call(0x2B, kind, 6) == 0, "the second one later"); AFTER_(700); }
	case 7: CHECK(take() == EAGAIN && call(0x1E, "\3\0abc", 5) == 0, "a message to the chip"); AFTER_(700);
	case 8:
		CHECK(take() == EAGAIN && find('R', 0x1F) && find('R', 0x1F)->n == 5 && heard.chip == 1, "the chip's answer");
		texts_said = 0;         /* the kernel has lines left for the hub's text: a position among them would be seen */
		CHECK(call(0x401, "\x0b\0gnss_start\0", 14) == 0, "the search");
		AFTER_(700);
	case 9:
		CHECK(take() == EAGAIN && find('R', SHUB_RPC_LOG), "the hub's text is the program's");
		{ bool there = false; for (unsigned i = 0; i < nrecs; i++) there |= recs[i].kind == 'R' && recs[i].id == SHUB_RPC_LOG && recs[i].n > 60 && memcmp(recs[i].d + 2, "ONCHIP", 6) == 0; CHECK(there, "the receiver's sentence"); }
		CHECK(!LOG_HAS("1234.5678") && !LOG_HAS("GGA"), "a position in the kernel's log");
		CHECK(put("Lsearching; 0 satellites\1", 25) == 0 && LOG_HAS("the satellites: searching; 0 satellites."), "the program's line");
		CHECK(hub.starts == 1 && hub.period[SSP_ACCEL] == 60 && hub.sent[SSP_ACCEL] > accel_then + 60, "the sensors meanwhile: %u samples", hub.sent[SSP_ACCEL] - accel_then);
		if (SCENE("gnss-falls")) { out_rpc(SHUB_RPC_EXCEPTION, &one, 1, true); AFTER_(12000); }
		gnss_device->d_close(0, 0, 0, NULL);            /* gone without a word */
		CHECK(gnss_opened() == 0, "opened again");
		CHECK(call(0x1C, &one, 1) == EBUSY, "a call while the one before is cleaned up");
		AFTER_(1500);
	case 10:
		if (SCENE("gnss-falls")) {
			CHECK(hub.starts == 2 && LOG_HAS("not counted"), "started %u times", hub.starts);
			(void)take();
			CHECK(call(0x1C, &one, 1) == ENXIO && take() == ENXIO, "the receiver after a fall");
			gnss_device->d_close(0, 0, 0, NULL);
			CHECK(gnss_opened() == ENXIO, "opened after a fall");
			AFTER_(3000);
		}
		CHECK(heard.stops == 1 && heard.off == 1 && LOG_HAS("search ended, stream ended"), "the receiver is not put to rest: %u %u", heard.stops, heard.off);
		CHECK(take() == EAGAIN && nrecs <= 4, "what the last opener had asked");
		gnss_device->d_close(0, 0, 0, NULL);
		b2l_shub_quiesce();
		AFTER_(3000);
	default:
		if (SCENE("gnss-falls") && hub.on && hub.app && at > 11) out_rpc(SHUB_RPC_EXCEPTION, &one, 1, true);
		AFTER_(60000);
	}
}
static void gnss_checks(void)
{
	if (SCENE("gnss-none")) { CHECK(!gnss_device && !LOG_HAS("satellite"), "something of the receiver's without its boot argument"); return; }
	if (SCENE("gnss-falls")) CHECK(hub.starts == 13 && !hub.on && LOG_HAS("left in standby: no sensors"), "the sensors' three starts, four times over, and the receiver's one: %u", hub.starts);
	else CHECK(hub.starts == 1, "started %u times", hub.starts);
	CHECK(heard.calls == (SCENE("gnss-falls") ? 6u : 8u), "%u calls", heard.calls);
	if (SCENE("gnss-damaged")) CHECK(LOG_HAS("NOT what was put there"), "a damaged slot is not said");
}
