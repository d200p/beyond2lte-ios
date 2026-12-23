/* SPDX-License-Identifier: BSD-2-Clause
 * For tests/test_gnss_service.py: a made-up kernel device and a made-up receiver behind it, for the stand-in's own
 * library (userspace/gnss27/gnss_chip.c, gnss_receiver.c, included after this file with its calls renamed).
 *
 * The device: requests 'R', 'E', 'L' as xnu-overlay/bsd/dev/ssp/b2l_gnss_model.h describes them, records back. The
 * receiver: MEIF with its framing, sums and serials, the engine's states, and in PASSTHROUGH a boot ROM that keeps what
 * is written and answers with the byte sum and a CRC-8 of its own making. Time is the test's: a read without a record
 * takes a tenth of a second of it, a write a hundredth. */
#include <errno.h>
#include <stdbool.h>
#include "b2l_gnss_model.h"      /* the kernel's own rules: which calls pass */

enum { M_HEALTHY, M_NO_DEVICE, M_NOT_YET, M_DAMAGED_BLOCK, M_NO_ROM, M_SILENT_ENGINE, M_FALLS };
static struct {
	int kind;                       /* one of the above */
	int fail_blocks;                /* so many block checks answered wrong */
	bool open;
	double now;
	uint8_t out[400000];            /* records on their way to the program */
	size_t out_at, out_n;
	unsigned state, serial;         /* the engine's state; the next MEIF serial it takes */
	bool stream, log_on, pin, started, through, bad;
	unsigned kinds, blocks, starts, stops, lines, pieces, resets, esw_ctrl, config, lna;
	double last_kind, started_at;
	uint8_t memory[0x90000];        /* the baseband's */
	uint8_t bri[4096];
	unsigned bri_n;
	bool esw_runs;
	uint8_t meif[4096];
	unsigned meif_n;
	int meif_st;
	char said[40][161];
} m;

static const uint32_t esw_at[3] = { 0x5fdf0, 0x78000, 0x5fff0 }, esw_len[3] = { 528, 25844, 12 };
static uint8_t esw[3][25844];

static void
m_record(uint8_t kind, uint8_t flags, unsigned id, const uint8_t *d, unsigned n)
{
	uint8_t *p = m.out + m.out_n;

	assert(m.out_n + 6 + n <= sizeof(m.out));
	p[0] = kind; p[1] = flags; p[2] = (uint8_t)id; p[3] = (uint8_t)(id >> 8); p[4] = (uint8_t)n; p[5] = (uint8_t)(n >> 8);
	if (n) memcpy(p + 6, d, n);
	m.out_n += 6 + n;
}

static void
m_meif(unsigned id, const uint8_t *d, unsigned n)
{
	uint8_t b[600], f[1300];
	unsigned sum = 0, k = 2;

	b[0] = (uint8_t)id; b[1] = (uint8_t)(id >> 8); b[2] = (uint8_t)(6 + n); b[3] = (uint8_t)((6 + n) >> 8); b[4] = b[5] = 0;
	memcpy(b + 6, d, n);
	n += 6;
	for (unsigned i = 0; i < n; i++) sum += b[i];
	b[n++] = (uint8_t)sum; b[n++] = (uint8_t)(sum >> 8);
	f[k++] = 0xa5; f[k++] = 0x93;
	for (unsigned i = 0; i < n; i++) { f[k++] = b[i]; if (b[i] == 0xa5) f[k++] = 0xa5; }
	f[k++] = 0xa5; f[k++] = 0x68;
	f[0] = (uint8_t)(k - 2); f[1] = (uint8_t)((k - 2) >> 8);
	if (!m.stream) return;
	/* cut in two RPCs, in the middle of anything */
	uint8_t second[700];
	unsigned half = (k - 2) / 2, rest = k - 2 - half;
	f[0] = (uint8_t)half; f[1] = 0;
	m_record('R', 0, 0x1f, f, 2 + half);
	second[0] = (uint8_t)rest; second[1] = (uint8_t)(rest >> 8);
	memcpy(second + 2, f + 2 + half, rest);
	m_record('R', 0, 0x1f, second, 2 + rest);
}

static void
m_go(unsigned to)
{
	uint8_t d[4] = { (uint8_t)m.state, 0, (uint8_t)to, 0 };

	m.state = to;
	m_meif(4, d, 4);
}

static void
m_bri_says(uint8_t cmd, uint32_t a, uint32_t b)
{
	uint8_t d[2 + 13] = { 13, 0, 0xfe, 0, 0xfd, cmd };

	for (int i = 0; i < 4; i++) { d[6 + i] = (uint8_t)(a >> (8 * i)); d[10 + i] = (uint8_t)(b >> (8 * i)); }
	d[14] = 0xfc;
	m_meif(0x8002, d, sizeof(d));
}

/* the boot ROM: frames "fe|ff count fd command ... fc", their length known from the command */
static void
m_rom(const uint8_t *d, unsigned n)
{
	if (m.kind == M_NO_ROM) return;
	for (unsigned i = 0; i < n; i++) {
		if (m.bri_n == 0 && d[i] != 0xfe && d[i] != 0xff) continue;      /* the autobaud's bytes */
		assert(m.bri_n < sizeof(m.bri));
		m.bri[m.bri_n++] = d[i];
		if (m.bri_n < 4) continue;
		const uint8_t *b = m.bri;
		unsigned words = b[1] + 1u, whole;
		assert(b[2] == 0xfd);
		switch (b[3]) {
		case 0x0f: case 0x05: whole = 9; break;
		case 0x43: whole = 4 + 4 + 8 + 1; break;
		case 0x09: whole = 9; break;
		case 0x4c: whole = 4 + 4 + 4 * words + 1; break;
		case 0x4a: whole = 4 + 4 + 2 + 1; break;
		default: assert(!"a command the boot ROM does not have"); return;
		}
		if (m.bri_n < whole) continue;
		assert(b[whole - 1] == 0xfc);
		m.bri_n = 0;
		uint32_t at = b[4] | b[5] << 8 | b[6] << 16 | (uint32_t)b[7] << 24;
		if (b[3] == 0x0f) {
			uint8_t r[2 + 9] = { 9, 0, 0xfe, 0, 0xfd, 0x0f, 1, 0x33, 0x0e, 0x10, 0xfc };
			m_meif(0x8002, r, sizeof(r));
		} else if (b[3] == 0x09) {
			m_bri_says(0x89, at, 0x47750b00);
		} else if (b[3] == 0x4c) {
			assert(at >= 0x40000 && at + 4 * words <= sizeof(m.memory));
			memcpy(m.memory + at, b + 8, 4 * words);
		} else if (b[3] == 0x4a) {
			unsigned size = b[8] | b[9] << 8, sum = 0, crc = 0;
			assert(size >= 4 && size <= 1020 && at + size <= sizeof(m.memory));
			for (unsigned k = 0; k < size; k++) {
				sum += m.memory[at + k];
				for (int bit = 7; bit >= 0; bit--) {            /* x^8 + x^6 + x^3 + x^2 + 1, a bit at a time */
					crc = crc << 1 | (unsigned)(m.memory[at + k] >> bit & 1);
					if (crc & 0x100) crc ^= 0x14d;
				}
			}
			for (int bit = 0; bit < 8; bit++) { crc <<= 1; if (crc & 0x100) crc ^= 0x14d; }
			m.blocks++;
			if (m.fail_blocks > 0) { m.fail_blocks--; crc ^= 1; }
			m_bri_says(0x8a, at, (sum & 0xffffff) | crc << 24);
		} else if (b[3] == 0x05) {
			assert(b[4] == 0x55 && b[5] == 0xaa && b[6] == 0 && b[7] == 0xff);
			m.esw_runs = true;
		}
	}
}

static void
m_meif_in(const uint8_t *b, unsigned n)
{
	unsigned id = b[0] | b[1] << 8, len = b[2] | b[3] << 8, sum = 0, kind;

	assert(n == len + 2 && !(len & 1));
	for (unsigned i = 0; i < len; i++) sum += b[i];
	assert((sum & 0xffff) == (unsigned)(b[len] | b[len + 1] << 8));
	if (m.kind == M_SILENT_ENGINE && !m.through && m.esw_runs) return;
	if (id == 3) {
		assert(len == 8);
		switch (b[6]) {
		case 0: m.serial = 1; m.resets++; m.through = false; m_go(2); break;
		case 10: m.serial = 1; m.through = true; m_go(10); break;
		case 11: { uint8_t d[4] = { (uint8_t)m.state, 0, (uint8_t)m.state, 0 }; m_meif(4, d, 4); break; }
		case 4: assert(m.esw_runs && (m.state == 5 || (m.esw_ctrl && m.config && m.lna))); m_go(4); break;
		case 5: assert(m.state == 4); m_go(5); break;
		default: assert(!"a state nobody asks for");
		}
		return;
	}
	if (b[4] != (uint8_t)m.serial) { uint8_t z[2] = { 0, 0 }; m.bad = true; m_meif(2, z, 2); return; }
	m.serial++;
	if (id == 0x8002) {
		assert(m.through);
		m_rom(b + 8, b[6] | b[7] << 8);
	} else if (id == 0x10) {
		m.esw_ctrl++;
	} else if (id == 6) {
		kind = b[8] | b[9] << 8;
		if (kind == 25) m.lna++; else m.config++;
	} else {
		assert(!"a message nobody sends");
	}
}

static void
m_rpc(unsigned id, const uint8_t *d, unsigned n)
{
	switch (id) {
	case 0x34: assert(n == 2 && d[0] == 17 && d[1] == 1); m.pin = true; break;
	case 0x1c: assert(n == 1 && d[0] <= 1); m.stream = d[0]; break;
	case 0x2b: assert(n == 6 && m.now - m.last_kind >= 1.5); m.last_kind = m.now; m.kinds++; break;
	case 0x401: {
		const char *w = (const char *)d + 2;
		assert(n == strlen(w) + 4 && (unsigned)(d[0] | d[1] << 8) == strlen(w) + 1 && d[n - 1] == 0);
		if (!strcmp(w, "gnss_start")) { assert(m.state == 5 && !m.started); m.started = true; m.started_at = m.now; m.starts++; }
		else if (!strcmp(w, "gnss_stop")) { m.started = false; m.stops++; }
		else if (!strcmp(w, "enable_log_to_host_LOG_INFO_Overwrite")) m.log_on = true;
		else assert(!strcmp(w, "disable_indoor"));
		break;
	}
	case 0x1e:
		assert(m.stream && n >= 2 && n == 2u + (unsigned)(d[0] | d[1] << 8));
		for (unsigned i = 2; i < n; i++) {
			uint8_t c = d[i];
			switch (m.meif_st) {
			case 0: assert(c == 0xa5); m.meif_st = 1; break;
			case 1: assert(c == 0x93); m.meif_st = 2; m.meif_n = 0; break;
			case 2: if (c == 0xa5) m.meif_st = 3; else m.meif[m.meif_n++] = c; break;
			case 3: if (c == 0xa5) { m.meif[m.meif_n++] = c; m.meif_st = 2; }
				else { assert(c == 0x68); m.meif_st = 0; m_meif_in(m.meif, m.meif_n); } break;
			}
		}
		break;
	default: assert(!"a call the kernel does not let through");
	}
}

/* ---- the calls of the library -------------------------------------------------------------------------------- */

static int
t_open(const char *path, int flags, ...)
{
	assert(!strcmp(path, "/dev/hakios-gnss") && (flags & 3) == 2 && !m.open);
	if (m.kind == M_NO_DEVICE) { errno = ENOENT; return -1; }
	m.open = true;
	m.out_at = m.out_n = 0;
	return 7;
}

static int t_close(int fd) { assert(fd == 7 && m.open); m.open = false; m.stream = m.started = false; return 0; }
static int t_usleep(unsigned us) { m.now += us / 1e6; return 0; }
static int t_clock_gettime(int c, struct timespec *t) { (void)c; t->tv_sec = (long)m.now; t->tv_nsec = (long)((m.now - (double)(long)m.now) * 1e9); return 0; }

static long
t_read(int fd, void *p, size_t n)
{
	size_t have = m.out_n - m.out_at, give;

	assert(fd == 7 && m.open && n > 0);
	if (m.kind == M_FALLS && m.started && m.now - m.started_at > 3) { errno = ENXIO; return -1; }
	if (have == 0) { m.out_at = m.out_n = 0; m.now += 0.1; errno = EAGAIN; return -1; }
	give = have < n ? have : n;
	if (give > 700) give = 700;                             /* the records come in pieces */
	memcpy(p, m.out + m.out_at, give);
	m.out_at += give;
	return (long)give;
}

static long
t_write(int fd, const void *v, size_t n)
{
	const uint8_t *p = v;

	assert(fd == 7 && m.open && n > 0 && n <= B2L_GNSS_ASK_MOST);
	m.now += 0.01;
	if (p[0] == 'L') {
		assert(n <= 1 + B2L_GNSS_SAY_MOST);
		if (m.lines < 40) { memcpy(m.said[m.lines], p + 1, n - 1); m.said[m.lines][n - 1] = 0; }
		m.lines++;
		return (long)n;
	}
	if (p[0] == 'E') {
		static uint8_t d[1008];
		unsigned i = p[1] | p[2] << 8, at = p[3] | p[4] << 8 | p[5] << 16, k;
		assert(n == 7);
		if (i >= m.pieces) { m_record('E', 0, i, d, 0); return 7; }
		k = esw_len[i] - at < 1000 ? esw_len[i] - at : 1000;
		for (int b = 0; b < 4; b++) { d[b] = (uint8_t)(esw_at[i] >> (8 * b)); d[4 + b] = (uint8_t)(esw_len[i] >> (8 * b)); }
		memcpy(d + 8, esw[i] + at, k);
		m_record('E', 1, i, d, 8 + k);
		return 7;
	}
	assert(p[0] == 'R');
	if (m.kind == M_NOT_YET) { errno = EAGAIN; return -1; }
	assert(b2l_gnss_check((uint16_t)(p[1] | p[2] << 8), p + 3, n - 3, (uint64_t)((m.now - m.last_kind) * 1000)) == B2L_GNSS_GOOD);
	m_rpc(p[1] | p[2] << 8, p + 3, (unsigned)n - 3);
	m_record('A', 1, p[1] | p[2] << 8, NULL, 0);
	return (long)n;
}
