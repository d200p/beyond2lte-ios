/*
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2025-2026 the HakiOS authors
 * From Scion-Project/scion-kernel, userland/src/gnss_chip.c at 87eb1fbed (MIT, LICENSE.MIT.txt here): the BCM4775's GNSS
 * bring-up as a library; gnss_chip.h says what it does and what this tree changed.
 */
#include "gnss_chip.h"

#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define DEV "/dev/hakios-gnss"

static int fd = -1;
static struct gc_events ev;
static uint8_t sbuf[16384];
static size_t slen;

struct rec {
	uint8_t kind, flags;
	uint16_t id, len;
	uint8_t data[2048];             /* the kernel's longest is 1100 */
};
static struct rec rbuf;
static uint32_t le32(const uint8_t *p);

static void
say(const char *fmt, ...)
{
	char line[400];
	va_list ap;

	if (ev.log == NULL) return;
	va_start(ap, fmt);
	vsnprintf(line, sizeof(line), fmt, ap);
	va_end(ap);
	ev.log(line, ev.ctx);
}

static double
now(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec + ts.tv_nsec / 1e9;
}

/* the next record within `timeout` seconds: 1, 0 on timeout, -1 when the device failed */
static int
next_rec(struct rec *r, double timeout)
{
	double end = now() + timeout;

	for (;;) {
		if (slen >= 6) {
			uint16_t len = (uint16_t)(sbuf[4] | sbuf[5] << 8);

			if (len > sizeof(r->data)) {
				say("a record of %u bytes: not this kernel's", len);
				return -1;
			}
			if (slen >= 6u + len) {
				r->kind = sbuf[0];
				r->flags = sbuf[1];
				r->id = (uint16_t)(sbuf[2] | sbuf[3] << 8);
				r->len = len;
				memcpy(r->data, sbuf + 6, len);
				memmove(sbuf, sbuf + 6 + len, slen - 6 - len);
				slen -= 6u + len;
				return 1;
			}
		}
		ssize_t n = read(fd, sbuf + slen, sizeof(sbuf) - slen);

		if (n > 0) {
			slen += (size_t)n;
			continue;
		}
		if (n == 0 || (errno != EAGAIN && errno != EINTR)) {
			say("the device failed (%d)", n == 0 ? 0 : errno);
			return -1;
		}
		if (now() >= end) return 0;     /* the read itself waits a tenth of a second for something to come */
	}
}

/* ---- MEIF from the chip -------------------------------------------------------------------------------------------- */

static int last_state = -1;
static unsigned refused;
static uint8_t img[64 * 1024];                  /* the ESW, as the kernel has it */
static struct { uint32_t addr, at, len; } piece[4];
static int pieces = -1;

static uint8_t bri_acc[16];
static unsigned bri_acc_n;
static uint8_t bri_q[8][13];
static unsigned bri_qn;
static unsigned long bri_rx_bytes;

static void
bri_rx(const uint8_t *d, unsigned n)
{
	bri_rx_bytes += n;
	for (unsigned i = 0; i < n; i++) {
		uint8_t c = d[i];
		unsigned len;

		if (bri_acc_n == 0 && c != 0xfe) continue;
		bri_acc[bri_acc_n++] = c;
		len = bri_acc_n;
		if ((len == 9 && bri_acc[8] == 0xfc && bri_acc[1] == 0 && bri_acc[2] == 0xfd &&
		    (bri_acc[3] == 0x0f || (bri_acc[3] | 0x80) == 0x86)) ||
		    (len == 13 && bri_acc[12] == 0xfc && bri_acc[1] == 0 && bri_acc[2] == 0xfd)) {
			if (bri_qn < 8) {
				memset(bri_q[bri_qn], 0, 13);
				memcpy(bri_q[bri_qn++], bri_acc, len);
			}
			bri_acc_n = 0;
		} else if (len >= 13) {
			unsigned j = 1;

			while (j < len && bri_acc[j] != 0xfe) j++;
			memmove(bri_acc, bri_acc + j, len - j);
			bri_acc_n = len - j;
		}
	}
}

static void
meif_got(const uint8_t *m, unsigned n)
{
	unsigned id = n >= 2 ? (unsigned)(m[0] | m[1] << 8) : 0xffff;

	if (id == 0x8002 && n >= 10) {
		unsigned c = m[6] | m[7] << 8;

		bri_rx(m + 8, c <= n - 10 ? c : n - 10);
		return;
	}
	if (id == 4 && n >= 10) {
		unsigned from = m[6] | m[7] << 8, to = m[8] | m[9] << 8;

		last_state = (int)to;
		say("engine %u -> %u", from, to);
		return;
	}
	if (id == 1 || id == 2) refused++;
}

/* RPC 0x1F, [u16 n][n bytes], the bytes A5 93 ... A5 68 framed MEIF */
static void
meif_rx(const uint8_t *d, unsigned len)
{
	static uint8_t m[4096];
	static unsigned k;
	static int st;  /* 0 outside, 1 inside, 2 inside after A5, 3 outside after A5 */
	unsigned n = len >= 2 ? (unsigned)(d[0] | d[1] << 8) : 0;

	if (n + 2 > len) n = len >= 2 ? len - 2 : 0;
	for (unsigned i = 2; i < n + 2; i++) {
		uint8_t c = d[i];

		switch (st) {
		case 0: st = c == 0xa5 ? 3 : 0; break;
		case 3: st = c == 0x93 ? 1 : c == 0xa5 ? 3 : 0; k = 0; break;
		case 1:
			if (c == 0xa5) st = 2;
			else if (k < sizeof(m)) m[k++] = c;
			break;
		case 2:
			if (c == 0xa5) {
				st = 1;
				if (k < sizeof(m)) m[k++] = c;
			} else if (c == 0x68) {
				meif_got(m, k);
				st = 0;
			} else {
				st = c == 0x93 ? 1 : 0;
				k = 0;
			}
			break;
		}
	}
}

/* hand a record from the hub to whoever wants it */
static void
dispatch(const struct rec *r)
{
	if (r->kind != 'R') return;
	if (r->id == 0x1f) {
		meif_rx(r->data, r->len);
	} else if (r->id == 0x18) {
		say("the chip asserted");
	} else if (r->id == 0x19 && r->len > 2 && ev.text) {
		static char t[sizeof(rbuf.data)];
		unsigned k = 0;

		for (unsigned i = 2; i < r->len; i++) t[k++] = r->data[i] >= 0x20 && r->data[i] < 0x7f ? (char)r->data[i] : ' ';
		t[k] = 0;
		ev.text(t, ev.ctx);
	}
}

int
gc_poll(double seconds)
{
	double end = now() + seconds;
	int r;

	while (now() < end) {
		r = next_rec(&rbuf, end - now());
		if (r < 0) return -1;
		if (r == 0) break;
		dispatch(&rbuf);
	}
	return 0;
}

/* ---- to the chip ----------------------------------------------------------------------------------------------- */

/* 0: given to the kernel, 1: not yet, -1: failed */
static int
put(const uint8_t *p, size_t n)
{
	for (int t = 0; t < 500; t++) {
		if (write(fd, p, n) == (ssize_t)n) return 0;
		if (errno == EAGAIN) return 1;
		if (errno != EBUSY && errno != EINTR) {
			say("a request of %u bytes refused (%d)", (unsigned)n, errno);
			return -1;
		}
		usleep(10000);
	}
	say("the device stays busy");
	return -1;
}

/* wait for the kernel's word on what was just sent; the hub's records on the way are handed on */
static struct rec *
answer(uint8_t kind, double timeout)
{
	double end = now() + timeout;

	while (now() < end) {
		if (next_rec(&rbuf, end - now()) <= 0) break;
		if (rbuf.kind == kind) return &rbuf;
		dispatch(&rbuf);
	}
	return NULL;
}

int
gc_rpc(unsigned id, const uint8_t *data, size_t n)
{
	uint8_t q[3 + 1000];
	struct rec *r;

	if (n > 1000) return -1;
	q[0] = 'R';
	q[1] = (uint8_t)id;
	q[2] = (uint8_t)(id >> 8);
	memcpy(q + 3, data, n);
	if (put(q, 3 + n) != 0) return -1;
	r = answer('A', 8);
	if (r == NULL || !r->flags) {
		say("RPC 0x%x: %s", id, r == NULL ? "no word from the kernel" : "NOT acknowledged");
		return -1;
	}
	return 0;
}

int
gc_ready(void)
{
	static const uint8_t q[4] = { 'R', 0x1c, 0, 0 };        /* the receiver's stream off, as it is */
	struct rec *r;
	int e = put(q, sizeof(q));

	if (e != 0) return e < 0 ? -1 : 0;
	r = answer('A', 8);
	return r != NULL && r->flags ? 1 : -1;
}

void
gc_say(const char *line)
{
	uint8_t q[1 + 160];
	size_t n = strlen(line);

	if (n > sizeof(q) - 1) n = sizeof(q) - 1;
	q[0] = 'L';
	memcpy(q + 1, line, n);
	/* not put(): that one says why it failed, and would come back here */
	for (int t = 0; t < 100 && fd >= 0 && write(fd, q, 1 + n) < 0 && errno == EBUSY; t++) usleep(10000);
}

int
gc_pvt(const char *text)
{
	uint8_t q[1000];
	size_t t = strlen(text) + 1;

	if (t > 900) return -1;
	q[0] = (uint8_t)t;
	q[1] = (uint8_t)(t >> 8);
	memcpy(q + 2, text, t);
	q[2 + t] = 0;
	return gc_rpc(0x401, q, 3 + t);
}

int
gc_log_facility(unsigned facility)
{
	uint8_t q[6] = { 0x01, (uint8_t)facility, 0xff, 0xff, 0xff, 0xff };

	return gc_rpc(0x2b, q, sizeof(q));
}

static unsigned meif_serial = 1;

int
gc_meif(unsigned id, const uint8_t *p, unsigned plen)
{
	static uint8_t msg[2200], fr[4500], q[2 + 1000];
	unsigned n = 6 + plen, sum = 0, k = 0;

	if (plen > 2100) return -1;
	memcpy(msg + 6, p, plen);
	if (n & 1) msg[n++] = 0;        /* the length is always even (gpsd asserts it) */
	msg[0] = (uint8_t)id;
	msg[1] = (uint8_t)(id >> 8);
	msg[2] = (uint8_t)n;
	msg[3] = (uint8_t)(n >> 8);
	msg[4] = (uint8_t)meif_serial++;
	msg[5] = 0;
	for (unsigned i = 0; i < n; i++) sum += msg[i];
	msg[n] = (uint8_t)sum;
	msg[n + 1] = (uint8_t)(sum >> 8);
	fr[k++] = 0xa5;
	fr[k++] = 0x93;
	for (unsigned i = 0; i < n + 2; i++) {
		fr[k++] = msg[i];
		if (msg[i] == 0xa5) fr[k++] = 0xa5;
	}
	fr[k++] = 0xa5;
	fr[k++] = 0x68;
	for (unsigned off = 0; off < k;) {
		unsigned c = k - off < 990 ? k - off : 990;

		q[0] = (uint8_t)c;
		q[1] = (uint8_t)(c >> 8);
		memcpy(q + 2, fr + off, c);
		if (gc_rpc(0x1e, q, 2 + c) != 0) {
			say("MEIF 0x%x serial %u not delivered", id, msg[4]);
			return -1;
		}
		off += c;
	}
	return 0;
}

int
gc_wait_state(unsigned state, double seconds)
{
	double end = now() + seconds;

	while (now() < end) {
		if (last_state == (int)state) return 0;
		if (gc_poll(0.1) != 0) return -1;
	}
	return last_state == (int)state ? 0 : -1;
}

static int
control(unsigned state)
{
	uint8_t st[2] = { (uint8_t)state, 0 };

	return gc_meif(3, st, 2);
}

/* ---- the baseband's boot ROM (bri), through PASSTHROUGH -------------------------------------------------------- */

static int
bri_send(const uint8_t *d, unsigned n)
{
	static uint8_t p[2 + 900];

	while (n > 0) {
		unsigned c = n < 900 ? n : 900;

		p[0] = (uint8_t)c;
		p[1] = (uint8_t)(c >> 8);
		memcpy(p + 2, d, c);
		if (gc_meif(0x8002, p, 2 + c) != 0) return -1;
		d += c;
		n -= c;
	}
	return 0;
}

/* records for up to `t` seconds, stopping at a bri answer with command `cmd` (0x09, 0x0a: the low four bits) */
static int
bri_wait(int cmd, double t, uint8_t *out)
{
	double end = now() + t;

	for (;;) {
		for (unsigned i = 0; i < bri_qn; i++) {
			uint8_t c = bri_q[i][3];
			int hit = cmd == 0x09 || cmd == 0x0a ? (c & 0x0f) == cmd : c == cmd;

			if (hit) {
				if (out != NULL) memcpy(out, bri_q[i], 13);
				memmove(bri_q[i], bri_q[i + 1], (bri_qn - i - 1) * 13);
				bri_qn--;
				return 1;
			}
		}
		if (now() >= end || next_rec(&rbuf, end - now()) <= 0) return 0;
		dispatch(&rbuf);
	}
}

/* CRC-8, polynomial 0x4d, MSB first, from 0 (GlUtlCrc; the baseband's block check) */
static uint8_t
crc8_4d(const uint8_t *d, unsigned n)
{
	uint8_t c = 0;

	while (n--) {
		c ^= *d++;
		for (int b = 0; b < 8; b++) c = (uint8_t)(c & 0x80 ? (c << 1) ^ 0x4d : c << 1);
	}
	return c;
}

static uint32_t
le32(const uint8_t *p)
{
	return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24;
}

static int
bri_read(uint32_t addr, uint32_t *val)
{
	uint8_t m[9] = { 0xff, 0x00, 0xfd, 0x09, (uint8_t)addr, (uint8_t)(addr >> 8), (uint8_t)(addr >> 16),
		(uint8_t)(addr >> 24), 0xfc }, a[13];

	for (int t = 0; t < 3; t++) {
		if (bri_send(m, sizeof(m)) != 0) return -1;
		while (bri_wait(0x09, 0.5, a)) {
			if (le32(a + 4) == addr) {
				*val = le32(a + 8);
				return 0;
			}
		}
	}
	return -1;
}

/* write `size` bytes at `addr` (a last partial word rewritten whole) and check them: the byte sum and the CRC-8 */
static int
bri_block(const uint8_t *d, uint32_t addr, unsigned size)
{
	static uint8_t m[8 + 4096 + 32];
	unsigned body = size & ~3u, tail = size & 3u, sum = 0;
	uint8_t crc = crc8_4d(d, size), a[13];

	if (size < 4 || size > 4096) return -1;
	for (unsigned i = 0; i < size; i++) sum += d[i];
	for (int t = 0; t < 3; t++) {
		unsigned k = 0;
		uint32_t at = addr + size - 4;

		m[k++] = 0xfe;
		m[k++] = (uint8_t)(body / 4 - 1);
		m[k++] = 0xfd;
		m[k++] = 0x4c;
		for (int i = 0; i < 4; i++) m[k++] = (uint8_t)(addr >> (8 * i));
		memcpy(m + k, d, body);
		k += body;
		m[k++] = 0xfc;
		if (tail) {
			m[k++] = 0xfe;
			m[k++] = 0x00;
			m[k++] = 0xfd;
			m[k++] = 0x4c;
			for (int i = 0; i < 4; i++) m[k++] = (uint8_t)(at >> (8 * i));
			memcpy(m + k, d + size - 4, 4);
			k += 4;
			m[k++] = 0xfc;
		}
		m[k++] = 0xfe;
		m[k++] = 0x00;
		m[k++] = 0xfd;
		m[k++] = 0x4a;
		for (int i = 0; i < 4; i++) m[k++] = (uint8_t)(addr >> (8 * i));
		m[k++] = (uint8_t)size;
		m[k++] = (uint8_t)(size >> 8);
		m[k++] = 0xfc;
		if (bri_send(m, k) != 0) return -1;
		while (bri_wait(0x0a, 2.0, a)) {
			uint32_t ra = le32(a + 4), rs = a[8] | a[9] << 8 | a[10] << 16;

			if (ra != addr) continue;
			if (rs == (sum & 0xffffff) && a[11] == crc) return 0;
			say("block %05x (%u bytes): sum %06x crc %02x, expected %06x %02x", addr, size, rs, a[11],
			    sum & 0xffffff, crc);
			break;
		}
	}
	return -1;
}

int
gc_pieces(void)
{
	uint32_t at = 0;

	if (pieces >= 0) return pieces;
	for (int i = 0; i < 4; i++) {
		uint32_t have = 0;

		do {
			uint8_t q[7] = { 'E', (uint8_t)i, 0, (uint8_t)have, (uint8_t)(have >> 8), (uint8_t)(have >> 16), 0 };
			struct rec *r = put(q, sizeof(q)) == 0 ? answer('E', 1) : NULL;

			if (r == NULL || r->id != i) return -1;
			if (!r->flags && have == 0) return pieces = i;  /* no more of them */
			if (!r->flags || r->len <= 8) return -1;
			piece[i].addr = le32(r->data);
			piece[i].len = le32(r->data + 4);
			piece[i].at = at;
			if (piece[i].len > sizeof(img) - at || r->len - 8u > piece[i].len - have) return -1;
			memcpy(img + at + have, r->data + 8, r->len - 8u);
			have += r->len - 8u;
		} while (have < piece[i].len);
		at += have;
	}
	return pieces = 4;
}

int
gc_esw_load(void)
{
	static const uint8_t autobaud[16] = { 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80,
		0x80, 0x80, 0x80, 0x80 };
	static const uint8_t hwflow[9] = { 0xff, 0x00, 0xfd, 0x0f, 0x01, 0x33, 0x0e, 0x10, 0xfc };
	static const uint8_t hwflow2[17] = { 0xfe, 0x01, 0xfd, 0x43, 0x30, 0x01, 0x00, 0xc0, 0x01, 0x00, 0x80, 0x80, 0x80,
		0x80, 0x80, 0x80, 0xfc };
	static const uint8_t gool[9] = { 0xff, 0x00, 0xfd, 0x05, 0x55, 0xaa, 0x00, 0xff, 0xfc };
	unsigned total = 0, blocks = 0;
	uint8_t a[13];
	uint32_t v;
	double t0;
	int ok = 0;

	if (pieces <= 0) return -1;
	/* RESET, then PASSTHROUGH: the chip forwards MEIF 0x8002 PASS_THRU bytes to the baseband */
	meif_serial = 1;
	if (control(GC_RESET) != 0) return -1;
	bri_wait(-1, 1.5, NULL);
	last_state = -1;
	refused = 0;
	if (control(GC_PASSTHROUGH) != 0) return -1;
	for (double end = now() + 3; now() < end && last_state != GC_PASSTHROUGH && refused == 0;) bri_wait(-1, 0.1, NULL);
	if (last_state != GC_PASSTHROUGH) say("no PASSTHROUGH state report (last %d); going on", last_state);
	meif_serial = 1;        /* after a RESET the chip wants serial 1 next; CONTROL messages are not counted */

	for (int t = 0; t < 3 && !ok; t++) {
		if (bri_send(autobaud, sizeof(autobaud)) != 0 || bri_send(hwflow, sizeof(hwflow)) != 0 ||
		    bri_send(hwflow2, sizeof(hwflow2)) != 0) return -1;
		ok = bri_wait(0x0f, 0.6, a);
	}
	if (!ok) say("bri: no flow control answer; going on");
	if (bri_read(0xc0000000, &v) != 0) {
		say("bri: the baseband's boot ROM does not answer");
		return -1;
	}
	say("bri: baseband version 0x%08x", v);

	t0 = now();
	for (int s = 0; s < pieces; s++) {
		const uint32_t len = piece[s].len;

		if (len < 4 || (len & 3)) {
			say("piece %d: %u bytes, not whole words", s, len);
			return -1;
		}
		for (uint32_t off = 0; off < len;) {
			uint32_t rem = len - off, sz = rem;

			if (rem > 1020) sz = rem - 1020 < 4 ? 1016 : 1020;      /* never leave less than a word */
			if (bri_block(img + piece[s].at + off, piece[s].addr + off, sz) != 0) {
				say("ESW block at %05x failed", piece[s].addr + off);
				return -1;
			}
			off += sz;
			total += sz;
			blocks++;
		}
	}
	say("ESW: %u bytes in %u blocks written and checked, %.1f s", total, blocks, now() - t0);
	bri_rx_bytes = 0;
	if (bri_send(gool, sizeof(gool)) != 0) return -1;      /* GetOutOfLegacy: the ESW starts */
	bri_wait(-1, 2, NULL);
	say("ESW running (%lu bytes from the baseband)", bri_rx_bytes);
	return 0;
}

int
gc_engine_on(void)
{
	/* "lte_band_13:0;esw_ctrl:1,1,0;": keep (retain) the ESW the baseband has, for the on-chip engine */
	static const uint8_t esw_ctrl[] = { 0x00, 0x80, 0x00, 0x00, 0x00, 0x00, 'l', 't', 'e', '_', 'b', 'a', 'n', 'd', '_',
		'1', '3', ':', '0', ';', 'e', 's', 'w', '_', 'c', 't', 'r', 'l', ':', '1', ',', '1', ',', '0', ';', 0, 0, 0 };
	/*
	 * CONFIG_SET as gpsd builds it for gps.xml (docs/gnss.md, "gpsd's real CONFIG_SET"), WITHOUT the external
	 * oscillator: no item 10, and item 5's byte at +8 back to 6, since the 49.152 MHz CNTIN reference comes from the
	 * modem, which does not run here. Six items: 5 MEASUREMENT, 8 ME_OSC_PARAMS (2 ppm), 0x8002 MISC, 0x8006
	 * PLATFORM_SPECIFIC, 7 RF_PARAMS (zero), 0x8001 LOGGINGS (on). The bytes of the d8957eb run.
	 */
	static const uint8_t config[] = { 0x06, 0x00,
		0x05, 0x00, 0x10, 0x00, 0xe8, 0x03, 0x01, 0x00, 0x00, 0x03, 0x06, 0x00, 0x0a, 0x00, 0x0a, 0x00,
		0x08, 0x00, 0x08, 0x00, 0x00, 0x02, 0x01, 0x00,
		0x02, 0x80, 0x10, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
		0x06, 0x80, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00,
		0x07, 0x00, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00,
		0x01, 0x80, 0x10, 0x00, 0xff, 0x00, 0x00, 0x00, 0xff, 0xff, 0xff, 0xff, 0x00, 0x00, 0x00, 0x00 };
	/* MEIF_EXT_LNA_CONF_SB (25): an external LNA (gps.xml); sent in the open-sky runs and the d8957eb run */
	static const uint8_t ext_lna[] = { 0x01, 0x00, 0x19, 0x00, 0x08, 0x00, 0x01, 0x00, 0x00, 0x00 };

	/* serials: RESET outside the count, then 1 esw_ctrl, 2 CONFIG_SET, 3 EXT_LNA, 4 IDLE, 5 ON */
	meif_serial = 99;
	if (control(GC_RESET) != 0) return -1;
	gc_poll(2);
	meif_serial = 1;
	if (gc_meif(0x10, esw_ctrl, sizeof(esw_ctrl)) != 0) return -1;
	gc_poll(1);
	if (gc_meif(6, config, sizeof(config)) != 0) return -1;
	gc_poll(1);
	if (gc_meif(6, ext_lna, sizeof(ext_lna)) != 0) return -1;
	gc_poll(1);
	last_state = -1;
	if (control(GC_IDLE) != 0 || gc_wait_state(GC_IDLE, 15) != 0) {
		say("the engine did not reach IDLE (last state %d)", last_state);
		return -1;
	}
	if (control(GC_ON) != 0 || gc_wait_state(GC_ON, 5) != 0) {
		say("the engine did not reach ON (last state %d)", last_state);
		return -1;
	}
	return 0;
}

int
gc_engine_rest(void)
{
	last_state = -1;
	return control(GC_IDLE) == 0 && gc_wait_state(GC_IDLE, 3) == 0 ? 0 : -1;
}

int
gc_state_asked(void)
{
	static const uint8_t on = 1, off = 0;
	int state = -1;

	if (gc_rpc(0x1c, &on, 1) != 0) return -1;
	last_state = -1;
	meif_serial = 1;
	if (control(GC_WHICH) == 0) {
		for (double end = now() + 2; now() < end && last_state < 0;) if (gc_poll(0.1) != 0) return -1;
		state = last_state;
	}
	return gc_rpc(0x1c, &off, 1) == 0 ? state : -1;
}

int
gc_open(const struct gc_events *e)
{
	memset(&ev, 0, sizeof(ev));
	if (e) ev = *e;
	slen = 0;
	last_state = -1;
	bri_qn = bri_acc_n = 0;
	pieces = -1;
	fd = open(DEV, O_RDWR);
	return fd < 0 ? -1 : 0;
}

void
gc_close(void)
{
	if (fd >= 0) close(fd);
	fd = -1;
}
