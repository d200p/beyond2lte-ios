/* SPDX-License-Identifier: BSD-2-Clause
 * bsd/dev/b2l_shub.c whole, its thread included, against a made-up BCM47752: the SPI block's registers, the pins, the
 * clocks, the hub's ROM (autobaud, sync, reliable packets, the program's writes) and its program (Samsung's sensor
 * protocol, samples at the asked rates). Time passes when the driver waits or looks at the clock. tests/test_shub.py
 * puts the driver's text below (driver.h: the kernel's headers left out, its two register accessors turned into
 * host_reg_get/put) and breaks it on purpose. argv[1] is the scene. */
#include "fakekernel.h"
/* what ssp/b2l_shub_gnss.h needs besides; its own scenes are tests/test_gnss_pipe.py's */
#define timespec k_timespec
struct k_timespec { long tv_sec, tv_nsec; };
#ifndef EWOULDBLOCK
#define EWOULDBLOCK EAGAIN
#endif
#undef IO_NDELAY
#define IO_NDELAY 0x10
static const char *who = "gpsd";
void proc_selfname(char *name, int bytes) { snprintf(name, (size_t)bytes, "%s", who); }
#define THREAD_NULL 0
#define KERN_SUCCESS 0
#define NSEC_PER_SEC 1000000000ull
#undef eno_ioctl
#define eno_ioctl NULL
#undef PZERO
#undef PCATCH
#define PZERO 22
#define PCATCH 0x100
#define TRUE 1
#define FALSE 0
#define LCK_SPIN_DECLARE(v, group) int v
typedef int wait_result_t, thread_t, boolean_t; typedef long long user_ssize_t;
struct uio { char *to; long long left; };
static unsigned checks, failures;
#define CHECK(cond, ...) do { checks++; if (!(cond)) { if (failures++ < 25) { printf("FAIL line %d: ", __LINE__); \
	printf(__VA_ARGS__); printf("\n"); } } } while (0)
#include "hakios.bcm_shub.h"
#include "b2l_shub_told.h"
#include "b2l_hub_supply.h"

static const char *scene;
#define SCENE(name) (strcmp(scene, name) == 0)
static uint64_t now;                    /* ns */
static void passes(uint64_t ns);
uint64_t k_now(void) { passes(200); return now; }
void absolutetime_to_nanoseconds(uint64_t t, uint64_t *ns) { *ns = t; }
static void nanoseconds_to_absolutetime(uint64_t ns, uint64_t *t) { *t = ns; }
#define SYSCTL_INT(parent, nbr, name, access, ptr, val, descr) static int *const sysctl_##name = (ptr)
void clock_interval_to_deadline(uint32_t n, uint32_t scale, uint64_t *at) { *at = now + (uint64_t)n * scale; }
static void delay(int us) { passes((uint64_t)us * 1000); }
static void launchd_starts_locationd(void);
/* (the long ones in steps of a second: others are at work meanwhile) */
static void IOSleep(unsigned ms) { for (; ms > 1000; ms -= 1000) { passes(1000000000ull); launchd_starts_locationd(); } passes((uint64_t)ms * 1000000); launchd_starts_locationd(); }
/* a sleep that ends when it is woken, looked at every 0.1 ms */
#define event_t const volatile void *
#define THREAD_UNINT 0
#define THREAD_CONTINUE_NULL NULL
static uint64_t naps; static const volatile void *slept_on; static uint64_t sleep_ns;
static void assert_wait_timeout(event_t on, int how, unsigned n, uint64_t scale) { (void)how; slept_on = on; sleep_ns = n * scale; naps++; }
static int thread_block(void *c) { (void)c; for (; slept_on && sleep_ns; sleep_ns -= sleep_ns < 100000 ? sleep_ns : 100000) passes(sleep_ns < 100000 ? sleep_ns : 100000); slept_on = NULL; return 0; }
static void thread_wakeup(event_t on) { if (slept_on == on) slept_on = NULL; }
#define NOW_MS (now / 1000000)

/* ---- the lines the driver wrote ---- */
static char lines[65536];
static size_t lines_at;
void b2l_diag_record(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	const int n = vsnprintf(lines + lines_at, sizeof(lines) - lines_at, fmt, ap);
	va_end(ap);
	CHECK(n > 0 && n < 640 && lines[lines_at + (size_t)n - 1] == '\n', "a line of %d", n);
	if (n > 0 && lines_at + (size_t)n < sizeof(lines) - 700) lines_at += (size_t)n;
}

/* ---- the phone's registers ---- */
#define CMU 0x10800000ull
#define USI 0x10821048ull
#define SPI 0x10970000ull
#define PERIC1 0x10830000ull
#define PERIC0 0x10430000ull
#define ALIVE 0x15850000ull
static uint32_t cmu_mux = 0x10 | 0x80, cmu_div = 5, cmu_gate[3], cmu_qch, usi_mode = 1;
static uint32_t gph0_con = 0x22112222, gph0_dat = 0xC5, gph0_pud = 0x33333333;
static uint32_t gpg0_con = 0x11111011, gpg0_dat = 0x24, gpg4_con = 0x10201002, gpg4_dat = 0x81;
static uint32_t gpa0_con = 0xff0fffff, gpa0_dat = 0x40, gpa1_con = 0x0fffffff, gpa1_dat = 0x15, gpa1_pud = 0x30000000;
static unsigned maps, lock_held, bus_uses, foreign_bits;
static vm_offset_t ml_io_map(vm_offset_t pa, vm_size_t bytes)
{
	maps++;
	CHECK((pa & 0xfff) == 0 && bytes >= 0x1000 && bytes <= 0x4000, "a map of %llx + %llx", (unsigned long long)pa, (unsigned long long)bytes);
	return pa;
}
static void another_processor(void);
static int lck_spin_try_lock(int *l) { (void)l; another_processor(); if (SCENE("stuck-lock")) return 0; CHECK(!lock_held, "the lock taken twice"); lock_held = 1; return 1; }
static void lck_spin_unlock(int *l) { (void)l; CHECK(lock_held, "a lock not held let go"); lock_held = 0; }

/* the SPI block */
static struct { uint32_t ch, mode, slave, fb, usi_con, packet, swap; uint8_t tx[80], rx[80]; unsigned ntx, nrx; } sp = { .usi_con = 1, .slave = 1 };
static uint8_t slave_byte(uint8_t out);
static void slave_select(bool on);
static void spi_runs(void)
{
	while (sp.ntx > 0 && (sp.ch & 3) == 3) {
		const uint8_t out = sp.tx[0];
		memmove(sp.tx, sp.tx + 1, --sp.ntx);
		CHECK(sp.nrx < 64, "the receive side overflows");
		if (SCENE("bus-stuck") && NOW_MS > 60000) return;
		if (sp.nrx < 64) sp.rx[sp.nrx++] = slave_byte(out);
	}
}
static bool spi_ready(void)
{
	return (cmu_gate[0] & cmu_gate[1] & cmu_gate[2] & 0x300000) == 0x300000 && usi_mode == 2;
}
static uint32_t *pin_reg(uint64_t at)
{
	switch (at) {
	case PERIC1 + 0xE0: return &gph0_con;  case PERIC1 + 0xE4: return &gph0_dat;  case PERIC1 + 0xE8: return &gph0_pud;
	case PERIC0 + 0x80: return &gpg0_con;  case PERIC0 + 0x84: return &gpg0_dat;
	case PERIC0 + 0xE0: return &gpg4_con;  case PERIC0 + 0xE4: return &gpg4_dat;
	case ALIVE + 0x00: return &gpa0_con;   case ALIVE + 0x04: return &gpa0_dat;
	case ALIVE + 0x20: return &gpa1_con;   case ALIVE + 0x24: return &gpa1_dat;   case ALIVE + 0x28: return &gpa1_pud;
	default: return NULL;
	}
}
static bool hub_wants(void);
static uint32_t host_reg_get(uint64_t at)
{
	uint32_t *pin = pin_reg(at);
	if (at == ALIVE + 0x24) return (gpa1_dat & ~0x80u) | (hub_wants() ? 0x80u : 0);
	if (pin) return *pin;
	switch (at) {
	case CMU + 0x2A0: { const uint32_t v = cmu_mux; cmu_mux &= ~0x80u; return v; }
	case CMU + 0x1830: { const uint32_t v = cmu_div; cmu_div &= ~0x10000u; return v; }
	case CMU + 0x2080: return cmu_gate[0]; case CMU + 0x2108: return cmu_gate[1]; case CMU + 0x210C: return cmu_gate[2];
	case CMU + 0x3070: return cmu_qch;
	case USI: return usi_mode;
	default: break;
	}
	CHECK(at >= SPI && at < SPI + 0x100, "a read of %llx", (unsigned long long)at);
	CHECK(spi_ready(), "the bus's registers read while its clocks are shut or it is no SPI");
	bus_uses++;
	switch (at - SPI) {
	case 0x00: return sp.ch;
	case 0x14: return sp.ntx << 6 | sp.nrx << 15;
	case 0x1C: {
		uint8_t b = 0;
		CHECK(sp.nrx > 0, "an empty receive side read");
		if (sp.nrx > 0) { b = sp.rx[0]; memmove(sp.rx, sp.rx + 1, --sp.nrx); }
		return b;
	}
	default: CHECK(false, "SPI register %llx read", (unsigned long long)(at - SPI)); return 0;
	}
}
static void nstdby(bool high);
static bool powered(void);
static uint64_t driven_at;              /* AP_SLEEP went high: the start's last pin before standby is left */
static void host_reg_put(uint64_t at, uint32_t v)
{
	uint32_t *pin = pin_reg(at);
	if (pin) {
		const uint32_t changed = *pin ^ v;
		const uint32_t ours = at == PERIC1 + 0xE0 || at == PERIC1 + 0xE8 ? 0xffff : at == PERIC0 + 0x80 ? 0xf00 : at == PERIC0 + 0x84 ? 4 :
		    at == PERIC0 + 0xE0 ? 0xff0 : at == PERIC0 + 0xE4 ? 2 : at == ALIVE ? 0xf00000 : at == ALIVE + 4 ? 0x20 :
		    at == ALIVE + 0x20 || at == ALIVE + 0x28 ? 0xf0000000 : 0;
		CHECK(lock_held || SCENE("stuck-lock"), "a pin bank written without the lock");
		if (changed & ~ours) foreign_bits++;
		CHECK((changed & ~ours) == 0, "another pin's bits of %llx changed: %08x", (unsigned long long)at, changed);
		CHECK(!(at == PERIC0 + 0x80 && (gpg0_dat & 4) != 0 && (gpg0_con & 0xf00) == 0), "standby made an output while its level is high");
		if (!powered()) {       /* a chip without its supply is given no level that is high */
			CHECK(at != PERIC1 + 0xE0 || (v & 0xffff) == 0, "the bus's pins driven into a chip without its supply");
			CHECK((at != ALIVE + 4 && at != PERIC0 + 0xE4 && at != PERIC0 + 0x84) || (v & changed) == 0, "a pin of %llx high into a chip without its supply", (unsigned long long)at);
		}
		if (at == ALIVE + 4 && (changed & v & 0x20)) driven_at = now;
		*pin = v;
		if (at == PERIC0 + 0x80 || at == PERIC0 + 0x84) nstdby((gpg0_con & 0xf00) == 0x100 && (gpg0_dat & 4) != 0);
		return;
	}
	switch (at) {
	case CMU + 0x2A0: CHECK((v & ~0x90u) == (cmu_mux & ~0x90u), "other bits of the mux"); cmu_mux = (v & ~0x80u) | 0x80; return;
	case CMU + 0x1830: cmu_div = v | 0x10000; return;
	case CMU + 0x2080: cmu_gate[0] = v; return;
	case CMU + 0x2108: cmu_gate[1] = SCENE("gate-shut") ? 0 : v; return;
	case CMU + 0x210C: cmu_gate[2] = v; return;
	case CMU + 0x3070: cmu_qch = v; return;
	case USI: CHECK((cmu_gate[0] & cmu_gate[1] & cmu_gate[2]) != 0, "the block's kind chosen before its clocks"); usi_mode = v; return;
	default: break;
	}
	CHECK(at >= SPI && at < SPI + 0x100, "a write of %llx", (unsigned long long)at);
	CHECK(spi_ready(), "the bus's registers written while its clocks are shut or it is no SPI");
	bus_uses++;
	switch (at - SPI) {
	case 0x00:
		CHECK((v & 0xc) == 0xc, "not SPI mode 3");
		if (v & 0x20) sp.ntx = sp.nrx = 0;
		sp.ch = v;
		spi_runs();
		break;
	case 0x08: sp.mode = v; break;
	case 0x0C:
		CHECK(sp.usi_con == 0, "a transfer with the block in reset");
		if ((v & 1) != (sp.slave & 1)) slave_select((v & 1) == 0);
		sp.slave = v;
		break;
	case 0x18: CHECK(sp.ntx < 64, "the transmit side overflows"); if (sp.ntx < 64) sp.tx[sp.ntx++] = (uint8_t)v; spi_runs(); break;
	case 0x10: CHECK(v == 0, "the block's interrupts on"); break;
	case 0x20: sp.packet = v; break;
	case 0x24: break;
	case 0x28: sp.swap = v; break;
	case 0x2C: sp.fb = v; break;
	case 0xC4: sp.usi_con = v; break;
	default: CHECK(false, "SPI register %llx written", (unsigned long long)(at - SPI));
	}
}

/* ---- the hub ---- */
#define PROGRAM_AT 0x00800000u
static uint8_t program[70000], made[60000], got[60000];
static uint32_t program_bytes, made_bytes, made_records, got_records;
static struct {
	bool on, baud, app;
	uint64_t since, deaf_until;
	unsigned bursts, starts;
	uint8_t out[8192]; unsigned nout;
	struct shub_tl_rx rx;
	uint8_t tx_seq, tx_rel, rx_seq, rx_rel, rel_acked; bool rel_any;
	unsigned want; uint8_t want_cmd;                /* a write's bytes awaited after the go-ahead */
	uint32_t period[SSP_SENSORS]; uint64_t next[SSP_SENSORS];
	unsigned sent[SSP_SENSORS];
	int g[3];                                       /* gravity, in the hub's counts and sign */
	bool asleep, silent, fell, deaf;                /* deaf: no command is answered, the samples go on */
	uint64_t clock, clock_at;                       /* the time it was told, and when */
	unsigned owed_acks, acks;
} hub;
static uint8_t settings[256][32]; static unsigned settings_seen[256];
static unsigned reliable_seen, reliable_twice, dropped_acks, cmds_bad, partial;
static void out_bytes(const uint8_t *p, size_t n)
{
	CHECK(hub.nout + n <= sizeof(hub.out), "the hub's queue is never read");
	if (hub.nout + n <= sizeof(hub.out)) { memcpy(hub.out + hub.nout, p, n); hub.nout += (unsigned)n; }
}
static void out_packet(uint16_t flags, uint8_t detail0, uint8_t detail1, uint8_t detail2, const uint8_t *pay, uint16_t n)
{
	uint8_t b[2400];
	struct shub_pkt p = { .seq = hub.tx_seq, .flags = flags, .payload = pay, .size = n };
	p.detail[0] = detail0; p.detail[1] = detail1; p.detail[2] = detail2; p.detail[3] = detail2;
	out_bytes(b, shub_tl_build(b, sizeof(b), &p));
	hub.tx_seq++;
}
static void out_rpc(uint16_t id, const uint8_t *d, uint16_t n, bool reliable)
{
	uint8_t pay[1100];
	const uint16_t k = (uint16_t)shub_rpc_put(pay, id, d, n);
	if (reliable) { out_packet(SHUB_F_RELIABLE, 0, hub.tx_rel++, 0, pay, k); hub.owed_acks++; }
	else out_packet(0, 0, 0, 0, pay, k);
}
static void out_ssp(uint16_t opts, uint16_t len, const uint8_t *d, uint16_t n)
{
	uint8_t b[600] = { (uint8_t)(4 + n), (uint8_t)((4 + n) >> 8), (uint8_t)opts, (uint8_t)(opts >> 8), (uint8_t)len, (uint8_t)(len >> 8) };
	if (n) memcpy(b + 6, d, n);
	/* a long answer comes in two pieces */
	if (n > 30) {
		b[0] = 20; b[1] = 0;
		out_rpc(SHUB_RPC_SENSOR_RSP, b, 22, false);
		uint8_t c[600] = { (uint8_t)(4 + n - 20), 0 };
		memcpy(c + 2, b + 22, (size_t)(4 + n - 20));
		out_rpc(SHUB_RPC_SENSOR_RSP, c, (uint16_t)(2 + 4 + n - 20), false);
	} else out_rpc(SHUB_RPC_SENSOR_RSP, b, (uint16_t)(6 + n), false);
}
static unsigned lamps;
static void setting(uint8_t cmd, const uint8_t *d, unsigned n)
{
	static const unsigned char sizes[256] = { [0x46] = 13, [0x49] = 28, [0x91] = 8, [0xCD] = 12, [0xF2] = 8 };
	CHECK(!sizes[cmd] || n == sizes[cmd], "%u bytes for %02x", n, cmd);
	settings_seen[cmd]++;
	memcpy(settings[cmd], d, n < 32 ? n : 32);
	if (cmd == 0xA1 || cmd == 0xA4) {
		CHECK(n == 10 && d[0] < SSP_SENSORS && shub_le32(d + 1) >= 10, "a sensor switched on with %u bytes, sensor %u, %u ms", n, d[0], shub_le32(d + 1));
		CHECK((cmd == 0xA4) == (hub.period[d[0]] != 0), "add and change mixed up for sensor %u", d[0]);
		CHECK(cmd != 0xA1 || d[0] != 7 || settings_seen[0xF2] > lamps++, "the lamp without its limits");
		hub.period[d[0]] = shub_le32(d + 1);
		/* the light sensor needs its time when it is switched on: a second here, a tenth of one in one scene */
		hub.next[d[0]] = now + (cmd == 0xA1 && d[0] == SSP_LIGHT && !SCENE("swap") && !SCENE("looked-at") ? 1000 : hub.period[d[0]]) * 1000000ull;
	} else if (cmd == 0xA2) {
		CHECK(n == 5 && hub.period[d[0]] != 0, "a sensor that is off switched off");
		hub.period[d[0]] = 0;
	} else if (cmd == 0xA7) {
		uint64_t t = 0;
		for (int i = 7; i >= 0; i--) t = t << 8 | d[i];
		CHECK(t <= now && now - t < 100000000ull, "the time sent is %llu, now %llu", (unsigned long long)t, (unsigned long long)now);
		hub.clock = t; hub.clock_at = now;
	}
}
static void ssp_in(const uint8_t *d, unsigned n)
{
	if (hub.want) {
		CHECK(n == hub.want, "command %02x: %u bytes, %u announced", hub.want_cmd, n, hub.want);
		if (n == hub.want) setting(hub.want_cmd, d, n);
		hub.want = 0;
		return;
	}
	CHECK(n >= 9, "a command of %u bytes", n);
	if (n < 9 || hub.deaf) return;
	const uint8_t cmd = d[0];
	const uint16_t len = shub_le16(d + 1), opts = shub_le16(d + 3);
	if (opts == 0) {
		uint8_t a[64] = { 0 };
		if (cmd == 0x0F) a[0] = SCENE("not-sensors") ? 0x12 : 0x55;
		else if (cmd == 0xF4) shub_put32(a, SCENE("no-mag") ? 0x2a3 : 0x402b3),     /* that one has no step counter either */
			a[3] |= strncmp(scene, "raise", 5) == 0 && !SCENE("raise-none") ? 8 : 0, a[4] |= strncmp(scene, "raise", 5) == 0 && !SCENE("raise-none") && !SCENE("raise-pick") ? 0x10 : 0;
		else if (cmd == 0xF0) shub_put32(a, 21031900);
		else if (cmd == 0xE1) a[0] = 8;
		/* the light sensor's numbers: others at first, what was written after; the panel's count */
		else if (cmd == 0x50) { CHECK(len == 28, "%u bytes of the light's", len); if (settings_seen[0x49]) memcpy(a, settings[0x49], 28); else if (SCENE("light")) b2l_shub_coef_bytes(a); else shub_put32(a, 7); }
		else { cmds_bad++; CHECK(false, "a read of %02x", cmd); }
		out_ssp(0, len, a, len);
	} else if (opts == 1 && len == 0) {
		CHECK(cmd == 0xD1 || cmd == 0xD2 || cmd == 0xD3, "an empty write of %02x", cmd);
		settings_seen[cmd]++;
		if (cmd != 0xD3) hub.asleep = cmd == 0xD2;
	} else if (opts == 1 && n == 9u + len) {
		setting(cmd, d + 9, len);
		out_ssp(1, 0, NULL, 0);
	} else if (opts == 1) {
		CHECK(n == 9, "a head of %u", n);
		hub.want = len;
		hub.want_cmd = cmd;
		out_ssp(1, 0, NULL, 0);
	} else CHECK(false, "options %x", opts);
}
static void hub_packet(void)
{
	struct shub_pkt p;
	const int r = shub_tl_parse(hub.rx.buf, hub.rx.len, &p);
	CHECK(r == SHUB_TL_OK, "a packet the hub refuses (%d, %zu bytes)", r, hub.rx.len);
	if (r != SHUB_TL_OK || hub.silent) return;
	if (p.flags & SHUB_F_INTERNAL) {
		CHECK(p.size == 2 && p.payload[0] == 0 && p.payload[1] >= 1, "a sync request of %u bytes", p.size);
		const uint8_t a[8] = { 1, p.payload[1], p.seq, 0, hub.rx_rel, hub.tx_seq, hub.tx_rel, 0 };
		hub.rx_seq = p.seq;
		if (now >= hub.deaf_until) out_packet(SHUB_F_INTERNAL | SHUB_F_IGNORE_SEQID, 0, 0, 0, a, 8);
		return;
	}
	CHECK(p.seq == (uint8_t)(hub.rx_seq + 1), "packet %u after %u", p.seq, hub.rx_seq);
	hub.rx_seq = p.seq;
	if (p.flags & SHUB_F_ACK) hub.acks++;
	if (p.flags & SHUB_F_RELIABLE_ACK) { hub.rel_acked = p.detail[2]; if (hub.owed_acks) hub.owed_acks--; }
	if (p.flags & SHUB_F_RELIABLE_NACK) CHECK(false, "a refusal of %u", p.detail[3]);
	if (p.flags & SHUB_F_RELIABLE) {
		const uint8_t rel = p.detail[1];
		static unsigned count;
		CHECK((p.flags & SHUB_F_RELIABLE_ACK) == 0, "both ways at once");
		if (++count % 17 == 5) { dropped_acks++; return; }                       /* lost on the way in: asked again */
		const bool again = rel == hub.rx_rel && hub.rel_any;
		CHECK(again || rel == (uint8_t)(hub.rx_rel + 1), "reliable packet %u after %u", rel, hub.rx_rel);
		hub.rx_rel = rel; hub.rel_any = true;
		if (count % 23 == 7) dropped_acks++;                                    /* the answer lost: heard twice */
		else out_packet(SHUB_F_RELIABLE_ACK, 0, 0, rel, NULL, 0);
		if (again) { reliable_twice++; return; }
		reliable_seen++;
	}
	size_t at = 0; uint16_t id, n; const uint8_t *d;
	while (p.size && shub_rpc_next(p.payload, p.size, &at, &id, &d, &n) == 1) {
		if (id == SHUB_RPC_VERSION_REQ) {
			uint8_t a[12];
			shub_put32(a, 0x004775B0); shub_put32(a + 4, hub.app ? 0x0006431f : 0x0004527c); shub_put32(a + 8, hub.app ? 1 : 0);
			out_rpc(SHUB_RPC_VERSION, a, 12, true);
		} else if (id == SHUB_RPC_WRITE_MEM && !hub.app) {
			const uint32_t to = shub_le32(d) - PROGRAM_AT;
			CHECK(n == 6 + shub_le16(d + 4) && to < sizeof(got) && to + n - 6 <= sizeof(got), "a write of %u at %08x", n, to);
			if (to < sizeof(got) && to + n - 6 <= sizeof(got)) memcpy(got + to, d + 6, (size_t)n - 6);
			got_records++;
		} else if (id == SHUB_RPC_START_APP && !hub.app) {
			CHECK(n == 4 && shub_le32(d) == (PROGRAM_AT | 0x161), "started at %08x", shub_le32(d));
			CHECK(memcmp(got, made, made_bytes) == 0, "the program is not whole when it is started");
			memset(&hub.rx, 0, sizeof(hub.rx));
			hub.app = true; hub.baud = false; hub.nout = 0; hub.tx_seq = 40; hub.tx_rel = 9; hub.rx_rel = 200; hub.rel_any = false;
			hub.owed_acks = 0;
			hub.starts++; hub.deaf = false;
			hub.deaf_until = now + 130000000ull;
			return;
		} else if (id == SHUB_RPC_SENSOR_REQ && hub.app) {
			CHECK(n >= 2 && shub_le16(d) == n - 2, "a sensor request's length");
			ssp_in(d + 2, n - 2u);
		} else CHECK(false, "RPC %x in the %s", id, hub.app ? "program" : "ROM");
	}
}
static void hub_hears(const uint8_t *p, unsigned n)
{
	for (unsigned i = 0; i < n; i++) {
		if (!hub.baud) {
			hub.bursts = p[i] == 0x80 ? hub.bursts + 1 : 0;
			if (hub.bursts >= 32) {
				hub.baud = true; hub.bursts = 0;
				if (hub.app) { const uint8_t a[] = { SSP_REC_TIME_SYNC, SSP_REC_SENSOR_INIT }; out_ssp(2, 2, a, 2); }
			}
			continue;
		}
		if (shub_tl_byte(&hub.rx, p[i]) == SHUB_TL_PACKET) hub_packet();
	}
}
static struct { bool on; unsigned at, len, avail, take; uint8_t cmd, in[2100]; } tr;
/* the PMIC, by b2l_hub_supply(): the rail is what the scene's boot left. A hub without it says nothing. */
static uint8_t rail = 0xEC; static unsigned rail_asks, rail_writes, rail_backs;
static bool powered(void) { return (rail & 0xC0) != 0; }
static int b2l_hub_supply(int what, uint8_t *was, uint8_t *is)
{
	if (what == B2L_HUB_SUPPLY_BACK) {
		rail_backs++;
		CHECK(rail_writes == 1 && (gph0_con & 0xffff) == 0 && (gph0_pud & 0xffff) == 0x1111 && (gpa0_dat & 0x20) == 0 && (gpg0_dat & 4) == 0 && (gpg4_dat & 2) == 0,
		    "the supply taken from under pins that are high: %08x %02x %02x %02x", gph0_con, gpa0_dat, gpg0_dat, gpg4_dat);
		*was = rail; *is = rail = 0x2C;
		return B2L_HUB_SUPPLY_OFF;
	}
	rail_asks++;
	CHECK(what == (SCENE("cold-left") ? B2L_HUB_SUPPLY_LOOK : B2L_HUB_SUPPLY_WANTED), "the question %d", what);
	CHECK((gpg0_dat & 4) == 0 && (gpg4_dat & 2) == 0 && !lock_held, "the supply looked at with the chip let go");
	*was = *is = rail;
	if (SCENE("pmic-silent")) { *was = *is = 0; return B2L_HUB_SUPPLY_FAILED; }
	if (powered()) return B2L_HUB_SUPPLY_ON;
	if (what == B2L_HUB_SUPPLY_LOOK) return B2L_HUB_SUPPLY_OFF;
	if (SCENE("rail-late") && rail_asks == 2) { *was = *is = 0; return B2L_HUB_SUPPLY_FAILED; }     /* silent, and it was off a moment ago */
	if (SCENE("rail-late") && rail_asks < 4) return B2L_HUB_SUPPLY_REFUSED;
	rail_writes++;
	*is = rail = 0xEC;
	return B2L_HUB_SUPPLY_SWITCHED;
}
static unsigned locationd_ends, lets_go; static bool quiesced;
static void nstdby(bool high)
{
	if (high == hub.on) return;
	if (!high) { hub.on = false; return; }
	lets_go++;
	CHECK(!quiesced || SCENE("off-between"), "let go after the phone went off");
	const int g[3] = { hub.g[0], hub.g[1], hub.g[2] };
	const unsigned starts = hub.starts;
	memset(&hub, 0, sizeof(hub));
	memcpy(hub.g, g, sizeof(g));
	hub.starts = starts;
	hub.on = true; hub.since = now; hub.tx_seq = 7; hub.tx_rel = 3; hub.rx_rel = 90;
	hub.silent = SCENE("mute") || SCENE("early-mute") || SCENE("cold-mute") || !powered() || (SCENE("told-falls") && locationd_ends) ||
	    (SCENE("told-late") && (now < 235000000000ull || locationd_ends));
	memset(got, 0, sizeof(got)); got_records = 0;
}
static bool hub_wants(void) { return hub.on && !hub.silent && hub.nout > 0 && now - hub.since > 1000000; }
/* iokit/Kernel/arm/B2LWakePins.h (tests/test_wake_pins.py): the hub's line as an interrupt. In one scene it never comes. */
static bool pin_kicked, pin_came, pin_is_dead; static unsigned pin_waits, pin_missed, sleep_ends; static uint64_t wire_left;
static bool b2l_wake_pin_tells(unsigned pin) { CHECK(pin == 15, "pin %u", pin); return pin_came && !pin_is_dead; }
static bool b2l_wake_pin_dead(unsigned pin) { CHECK(pin == 15, "pin %u", pin); return pin_is_dead; }
static void b2l_wake_pin_kick(unsigned pin) { CHECK(pin == 15, "pin %u", pin); pin_kicked = true; }
static bool b2l_wake_pin_wait(unsigned pin, uint32_t ms)
{
	CHECK(pin == 15 && ms >= 1 && ms <= 15001 && !lock_held && !SCENE("looked-at") && !SCENE("raise-looks") && !pin_is_dead, "a wait of %u ms for pin %u", ms, pin);
	if (pin_waits++ == 0) gpa1_con |= 0xf0000000u;          /* asked for once: whoever takes it away has no interrupt any more */
	for (uint64_t left = ms * 1000000ull; left != 0 && !pin_kicked && (!hub_wants() || SCENE("pin-dead") || gpa1_con >> 28 != 0xf);) {
		const uint64_t part = left < 100000 ? left : 100000;
		passes(part); left -= part;
	}
	pin_kicked = false;
	if (!wire_left) wire_left = now;
	if (SCENE("pin-dead")) pin_is_dead = hub_wants() && ++pin_missed >= 3;
	else pin_came |= hub_wants();
	return hub_wants();
}
static void slave_select(bool on)
{
	if (on) {
		CHECK(!tr.on, "selected twice");
		CHECK((gpg4_dat & 2) != 0 && (gpg4_con & 0xf0) == 0x10, "the hub not woken before a transfer");
		CHECK(now - hub.since >= 50000000ull && hub.on, "a transfer %llu us after the hub's power", (unsigned long long)(now - hub.since) / 1000);
		CHECK((gph0_con & 0xffff) == 0x2222 && (gph0_pud & 0xffff) == 0, "the bus's pins");
		memset(&tr, 0, sizeof(tr));
		tr.on = true;
		/* something to say just as the phone starts to write: its first bytes come back with the write */
		static unsigned count;
		if (hub.nout == 0 && hub.baud && !hub.silent && ++count % 9 == 4) out_rpc(SHUB_RPC_LOG, (const uint8_t *)"\5\0hello", 7, true);
		tr.avail = hub_wants() ? hub.nout : 0;
		return;
	}
	CHECK(tr.on, "let go without a select");
	tr.on = false;
	if (!hub.on || hub.silent || tr.at < 3) return;
	if (tr.cmd == SHUB_SSI_RX) {
		const unsigned n = tr.at - 3 < tr.avail ? tr.at - 3 : tr.avail;
		if (tr.at > 3 && n) { memmove(hub.out, hub.out + n, hub.nout - n); hub.nout -= n; }
	} else if (tr.cmd == SHUB_SSI_TX) {
		const unsigned n = tr.len < tr.avail ? tr.len : tr.avail;
		CHECK(tr.at == tr.len + 5, "a write of %u in %u bytes", tr.len, tr.at);
		if (n) { memmove(hub.out, hub.out + n, hub.nout - n); hub.nout -= n; }
		if (!hub.silent) hub_hears(tr.in, tr.take);
	} else CHECK(false, "control byte %02x", tr.cmd);
}
static uint8_t slave_byte(uint8_t out)
{
	const unsigned i = tr.at++;
	if (!hub.on || hub.silent) return 0;
	if (i == 0) { tr.cmd = out; return 0x1f; }
	if (tr.cmd == SHUB_SSI_RX) {
		if (tr.avail > 2045) tr.avail = 2045;
		return i == 1 ? (uint8_t)tr.avail : i == 2 ? (uint8_t)(tr.avail >> 8) : i - 3 < tr.avail ? hub.out[i - 3] : 0;
	}
	if (i == 1) { tr.len = out; if (tr.avail > 5) tr.avail = 5; return (uint8_t)tr.avail; }
	if (i == 2) {
		static unsigned count;
		tr.len |= (unsigned)out << 8;
		tr.take = tr.len;
		if (++count % 29 == 3 && tr.len > 60) { tr.take = 40; partial++; }       /* its buffer is full: the rest again */
		return 0;
	}
	if (i - 3 < tr.len) { tr.in[i - 3] = out; return i - 3 < tr.avail ? hub.out[i - 3] : 0; }
	CHECK(out == 0, "the write's tail");
	return i == 3 + tr.len ? (uint8_t)tr.take : (uint8_t)(tr.take >> 8);
}
static uint64_t gestures; static bool hasty;             /* made by whoever holds the phone, for the hub to tell; hasty: told whenever it is asked */
static uint8_t near = 1; static uint64_t clock_jumps;
#define HUB_STEPS 18
static bool walking; static unsigned walked;             /* a step every 600 ms, and how many the hub has told */
static void put16(uint8_t *p, int v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void sample(int s)
{
	uint8_t f[80]; unsigned n = 0;
	f[n++] = SSP_REC_SAMPLE; f[n++] = (uint8_t)s;
	uint8_t *d = f + n;
	memset(d, 0, 40);
	if (s == SSP_ACCEL) { put16(d, hub.g[0]); put16(d + 2, hub.g[1]); put16(d + 4, hub.g[2]); }
	else if (s == SSP_GYRO) { shub_put32(d, 1000000); shub_put32(d + 4, (uint32_t)-1000000); shub_put32(d + 8, 0); }
	else if (s == SSP_MAG) { put16(d, 1000); put16(d + 2, -2000); put16(d + 4, 300); d[6] = 3; }
	else if (s == SSP_PRESSURE) { shub_put32(d, 1013 * 4096); put16(d + 4, 2500); }
	else if (s == SSP_LIGHT) { shub_put32(d, 120 + (hub.sent[s] / 5) * 500); shub_put32(d + 4, 4000); }
	else if (s == SSP_PROXIMITY) { d[0] = near; put16(d + 1, 300); }
	else if (s == HUB_STEPS) { shub_put32(d, 1); walked++; }
	else if (s == 27 || s == 36) { d[0] = 1; gestures &= ~(1ull << s); }
	n += ssp_sample_size[s];
	{       /* the hub's own time of the sample; after the second setting its clock is made to jump, and later to rave */
		uint64_t t = SCENE("no-times") ? 0x1111111111111111ull : hub.clock + (now - hub.clock_at);
		if (clock_jumps) t -= clock_jumps;
		for (int i = 0; i < 8; i++) f[n++] = (uint8_t)(t >> (8 * i));
	}
	if (hub.sent[s] == 3 && s == SSP_ACCEL) { f[n++] = SSP_REC_BIG_COLLECT; f[n++] = 1; f[n++] = 1; memset(f + n, 0xB0, 17); n += 17; }
	/* it learns: a gyroscope's zero, twice the same, then another; the magnetometer's */
	if (!SCENE("told-once") && s == SSP_ACCEL && (hub.sent[s] == 7 || hub.sent[s] == 9 || hub.sent[s] == 30 || hub.sent[s] == 4000)) { f[n++] = SSP_REC_GYRO_CAL; memset(f + n, hub.sent[s] == 4000 ? 0x23 : hub.sent[s] == 30 ? 0x22 : 0x21, 12); n += 12; }
	if (!SCENE("told-once") && s == SSP_ACCEL && hub.sent[s] == 8) { f[n++] = SSP_REC_MAG_CAL; memset(f + n, 0x33, 13); n += 13; }
	if (hub.sent[s] == 5 && s == SSP_ACCEL) { f[n++] = 0x99; f[n++] = 1; }           /* a record nobody knows */
	hub.sent[s]++;
	out_ssp(2, (uint16_t)n, f, (uint16_t)n);
}

/* ---- the scene ---- */
static uint64_t next_step;
static void steps(void);
static bool in_step;
static void passes(uint64_t ns)
{
	const uint64_t end = now + ns;
	if (now > (SCENE("falls-often") ? 9000 : 1700) * NSEC_PER_SEC) {
		printf("%s: it never ends\n", scene);
		exit(1);
	}
	while (now < end) {
		uint64_t to = end;
		if (hub.on && hub.app && hub.baud && !hub.silent)
			for (int s = 0; s < SSP_SENSORS; s++) if (hub.period[s] && hub.next[s] < to) to = hub.next[s];
		if (next_step > now && next_step < to) to = next_step;
		now = to > now ? to : now;
		if (hub.on && hub.app && hub.baud && !hub.silent && !tr.on)
			for (int s = 0; s < SSP_SENSORS; s++)
				if (hub.period[s] && hub.next[s] <= now) { hub.next[s] = now + (s == HUB_STEPS ? 600 : hub.period[s]) * 1000000ull; if (s == 27 || s == 36 ? (gestures >> s & 1) || (hasty && s == 36) : s != HUB_STEPS || walking) sample(s); }
		if (!in_step && now >= next_step && !lock_held) { in_step = true; steps(); in_step = false; }
		if (tr.on) { now = end > now ? end : now; break; }
	}
}

/* what the rest of the kernel gives the driver */
char version[] = "a made-up kernel";
static void b2l_sha256(const void *p, size_t n, uint8_t out[32])
{
	uint32_t h = 5381;
	for (size_t i = 0; i < n; i++) h = h * 33 + ((const uint8_t *)p)[i];
	for (int i = 0; i < 32; i++) { h = h * 1103515245u + 12345; out[i] = (uint8_t)(h >> 16); }
}
static uint32_t published; static unsigned publishes;
static bool locationd_with; static uint64_t locationd_at;
int b2l_shub_tells_locationd(void);
void b2l_shub_locationd_started(void);
/* round 177: launchd's first locationd, 5 s after launchd, and what it is told; "early-often": it falls three times */
static bool early_scene(void) { return strncmp(scene, "early", 5) == 0; }
static int early_sysctl = -1; static unsigned first_starts;
static int *early_look(void);
static void launchd_starts_locationd(void)
{
	if (!early_scene() || now < (5 + 7 * first_starts) * NSEC_PER_SEC || first_starts >= (SCENE("early-often") ? 4u : 1u)) return;
	first_starts++;
	early_sysctl = *early_look();
	if (!SCENE("early-later") && b2l_shub_tells_locationd()) { locationd_with = true; b2l_shub_locationd_started(); }
}
/* SpringBoard: there from the 25th second; or, a slow start, from the 200th, and again from the 310th */
static uint64_t b2l_home_screen_seconds(void)
{
	static bool held;
	if (SCENE("home-late") && !held && now >= 100 * NSEC_PER_SEC) { held = true; now += 16 * NSEC_PER_SEC; }      /* boot 162: kept waiting */
	const uint64_t s = now / NSEC_PER_SEC, from = !SCENE("home-late") ? 25 : s < 300 ? 200 : 310;
	return s > from ? s - from : 0;
}
static int b2l_locationd_end(void)
{
	locationd_ends++; locationd_at = now;
	if (SCENE("told-falls") || SCENE("told-late")) hub.silent = true;       /* and from here on the hub says nothing any more */
	locationd_with = b2l_shub_tells_locationd() != 0;       /* launchd starts it again at once */
	if (locationd_with) b2l_shub_locationd_started();
	return 1;
}
static struct { unsigned n, uneven; int32_t v[3]; uint64_t at, gap; } ev[6];
static uint64_t light_from, light_after; static int32_t light_saw;     /* the first event of the light after light_from, and how much after */
static int32_t light_then; static unsigned light_n;
static uint64_t even_gap;               /* the gyroscope's period, when its events' times are looked at */
static void b2l_hid_sensors_publish(uint32_t mask) { publishes++; published = mask; }
static void b2l_hid_sensor(int s, uint64_t t, const int32_t v[3])
{
	CHECK(s >= 0 && s < 6 && (published & (1u << s)), "an event of a sensor iOS was not given (%d)", s);
	CHECK(t <= now, "an event of the future");
	CHECK(t > ev[s].at, "sensor %d: a time that does not go on", s);
	if (s == 1 && even_gap && (t - ev[1].at + 1000000 < even_gap || t - ev[1].at > even_gap + 1000000)) ev[1].uneven++;
	if (s == 4 && light_from && t >= light_from) { light_after = now - light_from; light_saw = v[0]; light_from = 0; }
	ev[s].n++; memcpy(ev[s].v, v, 12); ev[s].gap = t - ev[s].at; ev[s].at = t;
}
static unsigned told_steps, step_messages; static uint64_t steps_at;
static uint32_t moving_kind = 99; static unsigned moving_messages; static uint64_t moving_at;
static void b2l_hid_steps(uint64_t t, const uint8_t *m, uint32_t n)
{
	uint32_t total;
	if (n == 105) {                                         /* round 176: what one does, before the steps it is of */
		CHECK((published & 0x40) && m[0] == 3 && t <= now && t > moving_at && t > steps_at, "a message of %u bytes, %u", n, m[0]);
		memcpy(&moving_kind, m + 4, 4); moving_messages++; moving_at = t;
		return;
	}
	CHECK(moving_messages != 0 || told_steps + m[36] < 8, "%u steps told and nothing of what they are", told_steps + m[36]);
	CHECK((published & 0x40) && n == 64 && m[0] == 4 && t <= now && t > steps_at, "a message of %u bytes, %u", n, m[0]);
	memcpy(&total, m + 4, 4);
	CHECK(total == told_steps + m[36] && total <= walked && m[36] >= 4 && m[36] <= 6, "%u steps, %u of them new, after %u; %u walked", total, m[36], told_steps, walked);
	told_steps = total; step_messages++; steps_at = t;
}
static int arg_shub = -1, arg_hid = -1, arg_turn = -1, arg_ldo = -1, arg_motion = -1, arg_raise = -1;
int PE_parse_boot_argn(const char *name, void *value, int size)
{
	const int v = strcmp(name, "b2l_shub") == 0 ? arg_shub : strcmp(name, "b2l_shub_hid") == 0 ? arg_hid : strcmp(name, "b2l_shub_turn") == 0 ? arg_turn :
	    strcmp(name, "b2l_shub_ldo") == 0 ? arg_ldo : strcmp(name, "b2l_motion") == 0 ? arg_motion : strcmp(name, "b2l_shub_irq") == 0 && (SCENE("looked-at") || SCENE("raise-looks")) ? 0 :
	    strcmp(name, "b2l_motion_early") == 0 ? (SCENE("early-off") ? 0 : -1) :
	    strcmp(name, "b2l_raise") == 0 ? arg_raise : strcmp(name, "b2l_gnss") == 0 ? 0 : -1;
	CHECK(size == 4, "an argument of %d bytes", size);
	if (v >= 0) memcpy(value, &v, 4);
	return v >= 0;
}
static void (*thread_body)(void *, wait_result_t);
static int kernel_thread_start(void (*body)(void *, wait_result_t), void *arg, thread_t *t) { (void)arg; *t = 1; thread_body = body; return 0; }
static void thread_deallocate(thread_t t) { (void)t; }
void thread_set_thread_name(thread_t thread, const char *name);
void thread_set_thread_name(thread_t thread, const char *name) { (void)thread; (void)name; }
void b2l_light_thread(thread_t thread);
static int on_small_cores;
void b2l_light_thread(thread_t thread) { (void)thread; on_small_cores++; }
static thread_t current_thread(void) { return 1; }
static bool thread_ended;
static void thread_terminate(thread_t t) { (void)t; thread_ended = true; }
static int mutex_held;
void lck_mtx_lock(int *l) { (void)l; CHECK(!mutex_held, "the mutex taken twice"); mutex_held = 1; }
void lck_mtx_unlock(int *l) { (void)l; CHECK(mutex_held, "a mutex not held let go"); mutex_held = 0; }
static unsigned wakeups; static uint64_t woken_at;
static void wakeup(void *e) { (void)e; wakeups++; woken_at = now; }
void b2l_sleep_end(const char *why) { (void)why; CHECK(!mutex_held, "the sleep ended with a mutex held"); sleep_ends++; }
static int msleep(void *e, int *l, int pri, const char *what, void *ts) { (void)e; (void)l; (void)what; (void)ts; CHECK(pri & PCATCH, "a wait no signal ends"); return EINTR; }
static long long uio_resid(struct uio *u) { return u->left; }
static void uio_setresid(struct uio *u, long long n) { u->left = n; }
static int uiomove(k_caddr_t from, int n, struct uio *u) { CHECK(!mutex_held, "user memory under the lock"); memcpy(u->to, from, (size_t)n); u->left -= n; return 0; }
static const struct cdevsw *device;
int cdevsw_add(int major, const struct cdevsw *t) { (void)major; device = t; return 9; }
static char node[40];
void *devfs_make_node(dev_t dev, int type, int uid, int gid, int mode, const char *fmt, ...)
{
	CHECK(dev == makedev(9, 0) && type == DEVFS_CHAR && uid == 0 && gid == 0 && mode == 0666, "the device's node");
	snprintf(node, sizeof(node), "%s", fmt);
	return node;
}
/* the mark's file */
static char file[32]; static int file_bytes = -1; static char history[16]; static unsigned nhistory; static bool file_open;
static char told_file[32]; static int told_bytes = -1; static char told_history[8]; static unsigned ntold;      /* locationd's */
static uint64_t told_done_at;
static char early_file[32]; static int early_bytes = -1; static char early_history[8]; static unsigned nearly;  /* told at its first start */
struct k_vnode { int x; }; static struct k_vnode file_vnode, told_vnode, cal_vnode, early_vnode;
static uint8_t cal_file[48]; static int cal_bytes = -1; static unsigned cal_writes; static uint64_t cal_at;       /* what the hub learned */
vfs_context_t vfs_context_kernel(void) { return (vfs_context_t)1; }
int vnode_open(const char *path, int fmode, int cmode, int flags, vnode_t *vpp, vfs_context_t ctx)
{
	(void)cmode; (void)ctx;
	if (strcmp(path, "/usr/local/lib/.b2l-shub-cal") == 0) {
		CHECK(flags == VNODE_LOOKUP_NOFOLLOW && !file_open, "the file %s", path);
		if (cal_bytes < 0 && !(fmode & O_CREAT)) return ENOENT;
		file_open = true; *vpp = &cal_vnode; return 0;
	}
	if (strcmp(path, "/usr/local/lib/.b2l-motion-early") == 0) {
		CHECK(flags == VNODE_LOOKUP_NOFOLLOW && !file_open, "the file %s", path);
		if (early_bytes < 0 && !(fmode & O_CREAT)) return ENOENT;
		file_open = true; *vpp = &early_vnode; return 0;
	}
	const bool hub_s = strcmp(path, "/usr/local/lib/.b2l-shub-start") == 0;
	CHECK((hub_s || strcmp(path, "/usr/local/lib/.b2l-motion-start") == 0) && flags == VNODE_LOOKUP_NOFOLLOW && !file_open, "the file %s", path);
	if ((hub_s ? file_bytes : told_bytes) < 0 && !(fmode & O_CREAT)) return ENOENT;
	file_open = true; *vpp = hub_s ? &file_vnode : &told_vnode; return 0;
}
int vnode_close(vnode_t vp, int flags, vfs_context_t ctx) { (void)vp; (void)flags; (void)ctx; CHECK(file_open, "closed twice"); file_open = false; return 0; }
int vnode_isreg(vnode_t vp) { (void)vp; return 1; }
static int proc_pid(struct proc *p) { (void)p; return 77; }
int vn_rdwr(enum uio_rw rw, vnode_t vp, caddr_t base, int len, long long offset, int seg, int ioflg, kauth_cred_t cred, int *resid, struct proc *p)
{
	(void)offset; (void)seg; (void)ioflg; (void)cred; (void)p;
	if (vp == &cal_vnode) {
		if (rw == UIO_READ) { const int n = cal_bytes < len ? cal_bytes : len; memcpy(base, cal_file, (size_t)n); *resid = len - n; return 0; }
		CHECK(len == 40 && (!cal_writes || now - cal_at >= 1800ull * NSEC_PER_SEC), "written again after %llu s", (unsigned long long)((now - cal_at) / NSEC_PER_SEC));
		memcpy(cal_file, base, (size_t)len); cal_bytes = len; *resid = 0; cal_writes++; cal_at = now;
		return 0;
	}
	if (vp == &early_vnode) {
		if (rw == UIO_READ) { const int n = early_bytes < len ? early_bytes : len; memcpy(base, early_file, (size_t)n); *resid = len - n; return 0; }
		CHECK(nearly || (!b2l_shub_tells_locationd() && *early_look() == 0), "locationd is told before the mark is on the disk");
		memcpy(early_file, base, (size_t)len); early_bytes = len; *resid = 0;
		if (nearly < sizeof(early_history) - 1) early_history[nearly++] = base[0];
		return 0;
	}
	if (vp == &told_vnode) {
		if (rw == UIO_READ) { const int n = told_bytes < len ? told_bytes : len; memcpy(base, told_file, (size_t)n); *resid = len - n; return 0; }
		memcpy(told_file, base, (size_t)len); told_bytes = len; *resid = 0;
		if (ntold < sizeof(told_history) - 1) told_history[ntold++] = base[0];
		if (base[0] == 'D') told_done_at = now;
		return 0;
	}
	if (rw == UIO_READ) { const int n = file_bytes < len ? file_bytes : len; memcpy(base, file, (size_t)n); *resid = len - n; return 0; }
	memcpy(file, base, (size_t)len); file_bytes = len; *resid = 0;
	if (nhistory < sizeof(history) - 1) history[nhistory++] = base[0];
	return 0;
}
int VNOP_IOCTL(vnode_t vp, u_long command, caddr_t data, int fflag, vfs_context_t ctx) { (void)vp; (void)data; (void)fflag; (void)ctx; CHECK(command == F_FULLFSYNC, "ioctl"); return 0; }

#include "driver.h"

static int *early_look(void) { return &sensors_told; }
/* the phone goes off on another processor, in the one moment that counts: standby is about to be left, the lock not yet had */
static void another_processor(void)
{
	if (SCENE("off-between") && !quiesced && driven_at && now - driven_at >= 19000000ull && !hub.on) { quiesced = true; b2l_shub_quiesce(); }
}
static int turned(void)         /* what backboardd's thread would read now; 0: it would sleep */
{
	int32_t v = 0;
	struct uio u = { (char *)&v, 4 };
	const int e = device->d_read ? ((int (*)(int, struct uio *, int))device->d_read)(0, &u, 0) : -1;
	CHECK(e == 0 ? u.left == 0 : e == EINTR && u.left == 4, "a read that gives %d", e);
	return e == 0 ? v : 0;
}
static void hold(int x, int y, int z) { hub.g[0] = x; hub.g[1] = y; hub.g[2] = z; }
#define G 4096
static unsigned step, seen[6];
#define PERIOD(s) hub.period[s]
#define NEAR_(a, b, d) ((a) - (b) <= (d) && (b) - (a) <= (d))
#define AFTER(ms) next_step = now + (uint64_t)(ms) * 1000000; break
static unsigned waits_then;
#include "raise_scenes.h"
static uint64_t uses_then;
static void steps(void)
{
	if (thread_body == NULL) return;
	if (strncmp(scene, "raise", 5) == 0) { raise_steps(); return; }
	switch (step++) {
	case 0:                                                 /* 39 s: the hub has not been touched */
		CHECK(*sysctl_b2l_sensors == 0, "iOS is told of sensors before the hub has them: %x", *sysctl_b2l_sensors);
		CHECK(NOW_MS >= 39000 && !hub.on && bus_uses == 0 && maps == 0, "the hub before its time");
		AFTER(20000);
	case 1:                                                 /* ready, nobody listens: the accelerometer alone, for the orientation */
		CHECK(hub.app && publishes == 1 && published == (SCENE("no-mag") ? 0x3bu : 0x7fu) && *sysctl_b2l_sensors == (SCENE("no-mag") ? 0x30b : SCENE("swap") ? 0x11f : 0x31f) &&
		    !b2l_shub_tells_locationd() && !locationd_ends, "published %x (%u times)", published, publishes);
		CHECK(PERIOD(SSP_ACCEL) == 60 && !PERIOD(SSP_GYRO) && !PERIOD(SSP_MAG) && !PERIOD(SSP_PRESSURE) && !PERIOD(SSP_PROXIMITY) && PERIOD(SSP_LIGHT) == 100,
		    "rates %u %u %u %u %u %u", PERIOD(SSP_ACCEL), PERIOD(SSP_GYRO), PERIOD(SSP_MAG), PERIOD(SSP_PRESSURE), PERIOD(SSP_PROXIMITY), PERIOD(SSP_LIGHT));
		CHECK(!ev[0].n && !ev[1].n && !ev[2].n && !ev[3].n, "events nobody asked for");
		CHECK(turned() == 1 && turned() == 0, "upright is not told once");
		CHECK(history[0] == 'S' && history[1] == 'D' && nhistory == 2, "the marks %s", history);
		CHECK(settings_seen[0xB6] == 1 && settings[0xB6][0] == 1 && settings[0xB6][1] == 26 && settings[0xF1][0] == 4 && settings[0xF1][1] == 4 &&
		    settings[0xF1][2] == 7 && settings_seen[0xEC] == 1 && settings[0xEC][0] == 0 && settings[0xB3][0] == 0x41 && settings[0xB3][3] == 4,
		    "the board's settings");
		CHECK(settings_seen[0x49] == 1 && shub_le32(settings[0x49]) == (uint32_t)-888 && shub_le32(settings[0x49] + 16) == 3673 && shub_le32(settings[0x49] + 24) == 1370, "the light's numbers");
		CHECK(settings_seen[0x91] == 0 && settings_seen[0xCD] == 0 && settings_seen[0x46] == 0, "something told that nobody knows yet");
		b2l_shub_panel(12800, 5020);
		CHECK(settings_seen[0xFD] == (SCENE("no-mag") ? 0 : 1) && (SCENE("no-mag") || (settings[0xFD][0] == 0x69 && settings[0xFD][26] == 0x1c)), "the magnetometer's matrix");
		CHECK(settings_seen[0xD1] == 1 && settings_seen[0xD3] == 1 && settings_seen[0xA7] >= 1, "awake and on time");
		CHECK((gpa0_dat & 0x20) && (gpa0_con & 0xf00000) == 0x100000 && (gpa1_pud >> 28) == 1 && (gpa1_con >> 28) == (SCENE("looked-at") ? 0u : 0xfu), "the pins of the phone's state");
		b2l_shub_shake(1);                              /* round 179: nothing comes of it while the phone is only turned */
		hold(-G, 0, 200);                                /* the top to the left: Android's x is down on the left side */
		AFTER(200);
	case 2: CHECK(turned() == 0, "a turn told before it held");
		CHECK(settings_seen[0x91] == 1 && shub_le32(settings[0x91]) == 12800 && shub_le32(settings[0x91] + 4) == 5020, "the panel's brightness, %u times", settings_seen[0x91]); AFTER(1500);
	case 3: CHECK(turned() == (SCENE("swap") ? 3 : 4), "x up"); hold(G, 0, 200); AFTER(1500);
	case 4: CHECK(turned() == (SCENE("swap") ? 4 : 3), "x down"); hold(0, G, 0); AFTER(1500);
	case 5: CHECK(turned() == 1, "upright again"); hold(0, 2600, 2600); AFTER(1500);
	case 6: CHECK(turned() == 0, "at an angle nothing changes"); hold(0, 100, G); AFTER(1500);
	case 7: CHECK(turned() == 5, "face up"); hold(0, 0, -G); AFTER(1500);
	case 8: CHECK(turned() == 6, "face down"); hold(0, -G, 0); AFTER(1500);
	case 9:
		CHECK(turned() == 2, "upside down");
		CHECK(!ev[0].n, "%u jolts of a phone that was only turned", ev[0].n);
		hold(0, 200, -2 * G); step = 91; AFTER(600);
	case 91:
		/* ten readings at 60 ms, and no faster for it */
		CHECK(ev[0].n >= 7 && ev[0].n <= 11 && ev[0].v[2] == 2 * 65536 && PERIOD(SSP_ACCEL) == 60, "a jolt: %u events, %d, every %u ms", ev[0].n, ev[0].v[2], PERIOD(SSP_ACCEL));
		CHECK(strstr(lines, "iOS asked to hear of: 0 -48 2000 thousandths") != NULL || strstr(lines, "iOS asked to hear of: 0 -49 2000 thousandths") != NULL, "the jolt's line");
		b2l_shub_shake(0); seen[0] = ev[0].n; step = 92; AFTER(300);
	case 92:
		CHECK(ev[0].n == seen[0], "a jolt nobody asked for"); hold(0, -G, 0); step = 93; AFTER(1500);
	case 93:
		(void)turned(); step = 10;
		hold(0, G, 0);
		b2l_shub_interval(B2L_SENSOR_ACCEL, 10000); b2l_shub_interval(B2L_SENSOR_GYRO, 5000); b2l_shub_interval(B2L_SENSOR_COMPASS, 20000);
		b2l_shub_interval(B2L_SENSOR_PRESSURE, 1000000); b2l_shub_interval(7, 1); b2l_shub_interval(8, 1); b2l_shub_interval(-1, 1);
		AFTER(4000);
	case 10:
		CHECK(turned() == 1, "upright");
		CHECK(PERIOD(SSP_ACCEL) == 10 && PERIOD(SSP_GYRO) == 10 && PERIOD(SSP_MAG) == (SCENE("no-mag") ? 0u : 20u) && PERIOD(SSP_PRESSURE) == 1000, "the asked rates %u %u %u %u",
		    PERIOD(SSP_ACCEL), PERIOD(SSP_GYRO), PERIOD(SSP_MAG), PERIOD(SSP_PRESSURE));
		CHECK(ev[0].n > 300 && ev[0].v[1] == -65536 && ev[0].v[0] == 0, "the accelerometer: %u events, %d %d %d", ev[0].n, ev[0].v[0], ev[0].v[1], ev[0].v[2]);
		CHECK(ev[1].n > 300 && ev[1].v[0] == 35 * 65536 && ev[1].v[1] == -35 * 65536, "the gyroscope: %u events, %d", ev[1].n, ev[1].v[0]);
		CHECK(SCENE("no-mag") ? ev[2].n == 0 : ev[2].n > 150 && NEAR_(ev[2].v[0], 983040, 3000), "the magnetometer: %u events, %d", ev[2].n, ev[2].v[0]);
		CHECK(ev[3].n >= 2 && ev[3].n <= 5 && NEAR_(ev[3].v[0], 6638797, 700), "the barometer: %u events, %d", ev[3].n, ev[3].v[0]);
		CHECK(ev[0].gap < 40000000, "%llu us between two events", (unsigned long long)ev[0].gap / 1000);
		CHECK(ev[4].n > 10 && ev[5].n == 0 && !PERIOD(SSP_PROXIMITY), "no light for iOS, or the proximity's lamp lit unasked");
		CHECK(strstr(lines, "us before ours") != NULL && (SCENE("no-mag") || strstr(lines, "field: ") != NULL), "the times' and the field's lines");
		b2l_shub_interval(B2L_SENSOR_GYRO, 0); b2l_shub_interval(B2L_SENSOR_COMPASS, 0);
		b2l_shub_screen(0);
		AFTER(1500);
	case 11: CHECK(!hub.asleep && PERIOD(SSP_ACCEL) == 10 && !PERIOD(SSP_GYRO), "the dark counts at once"); AFTER(2000);
	case 12:
		CHECK(hub.asleep && PERIOD(SSP_ACCEL) == 200 && !PERIOD(SSP_PRESSURE) && !PERIOD(SSP_LIGHT), "in the dark: %d, %u %u %u", hub.asleep, PERIOD(SSP_ACCEL), PERIOD(SSP_PRESSURE), PERIOD(SSP_LIGHT));
		b2l_shub_interval(B2L_SENSOR_ACCEL, 0); b2l_shub_interval(B2L_SENSOR_PRESSURE, 0);
		AFTER(2000);
	case 13:
		for (int i = 0; i < SSP_SENSORS; i++) CHECK(PERIOD(i) == (i == HUB_STEPS && !SCENE("no-mag") ? 200u : 0u), "sensor %d in the dark: %u", i, PERIOD(i));
		CHECK(!step_messages, "steps nobody took");
		for (int i = 0; i < 4; i++) seen[i] = ev[i].n;
		uses_then = bus_uses; waits_then = pin_waits;
		AFTER(30000);
	case 14:
		CHECK(SCENE("looked-at") || SCENE("pin-dead") || pin_waits - waits_then <= 4, "awake %u times in half a minute of dark", pin_waits - waits_then);
		waits_then = pin_waits;
		if (SCENE("swap") || SCENE("looked-at")) b2l_shub_interval(B2L_SENSOR_LIGHT, 99000);        /* asked for in the dark already: only the display brings it */
		CHECK(bus_uses - uses_then < 3000, "the bus used %llu times in half a minute of dark", (unsigned long long)(bus_uses - uses_then));
		uses_then = bus_uses;
		walking = true;                                 /* the phone in a pocket */
		AFTER(30000);
	case 15:                                                /* fifty steps, twelve messages, and the time told */
		CHECK(SCENE("looked-at") || SCENE("pin-dead") || pin_waits - waits_then <= 80, "awake %u times in half a minute of walking", pin_waits - waits_then);
		for (int i = 0; i < 4; i++) CHECK(seen[i] == ev[i].n, "events in the dark");
		CHECK(bus_uses - uses_then < 12000, "the bus used %llu times in half a minute of walking", (unsigned long long)(bus_uses - uses_then));
		CHECK(hub.starts == 1, "started again for the silence of the dark");
		walking = false;
		light_then = ev[4].v[0]; light_from = now;      /* as CoreBrightness: it asks when the display is on, and waits 250 ms */
		CHECK(SCENE("no-mag") ? !walked && !step_messages : walked >= 49 && step_messages >= 9 && step_messages <= 12 && told_steps + 6 >= walked, "in the dark %u steps walked, %u told in %u messages", walked, told_steps, step_messages);
		CHECK(SCENE("no-mag") ? !moving_messages : moving_kind == 0x10 && moving_messages >= 2 && moving_messages <= 4, "in the dark a walk told as %u, %u times", moving_kind, moving_messages);
		b2l_shub_screen(1);
		b2l_shub_interval(B2L_SENSOR_LIGHT, 99000);
		light_n = ev[4].n;
		step = 151;
		AFTER(300);
	case 151:
		CHECK(!light_from && light_after < (SCENE("looked-at") || SCENE("pin-dead") ? 230000000u : 190000000u) && ev[4].n >= light_n + 1 && (SCENE("swap") || SCENE("looked-at") ? ev[4].n >= light_n + 1 + SCENE("swap") && light_after < 150000000 /* a new one, before the old is given for want of it */ : light_saw == light_then && ev[4].n == light_n + 1),
		    "the light's first reading after %llu ms: %d, before the dark %d; %u in 0.3 s", (unsigned long long)light_after / 1000000, light_saw, light_then, ev[4].n - light_n);
		light_n = ev[4].n;
		step = 16;
		AFTER(2700);
	case 16:
		CHECK(ev[4].n - light_n >= 15 && ev[4].n - light_n <= 28, "%u readings of the light in 2.7 s", ev[4].n - light_n);
		CHECK(!hub.asleep && PERIOD(SSP_ACCEL) == 60, "light again: %u", PERIOD(SSP_ACCEL));
		CHECK(told_steps == walked, "the last steps are not told: %u of %u", told_steps, walked);
		AFTER(320000);
	case 17:                                                /* a call: the lamp, the ear, the screen dark by it, and back */
		CHECK(SCENE("no-mag") ? !moving_messages : moving_kind == 0 && moving_messages >= 3 && moving_messages <= 6, "after the walk %u, %u messages", moving_kind, moving_messages);
		CHECK(!PERIOD(SSP_PROXIMITY) && ev[5].n == 0, "the lamp before a call");
		if (SCENE("swap")) CHECK(!locationd_ends && !ntold && !b2l_shub_tells_locationd(), "locationd told against the argument");
		else CHECK(locationd_ends == 1 && locationd_with && locationd_at >= 265000000000ull && locationd_at < 272000000000ull && strcmp(told_history, "SD") == 0,
		    "locationd: ended %u times, at %llu s, marks %s", locationd_ends, (unsigned long long)locationd_at / 1000000000, told_history);
		near = 0;
		b2l_shub_interval(B2L_SENSOR_PROXIMITY, 200000);
		AFTER(1500);
	case 18:
		CHECK(PERIOD(SSP_PROXIMITY) == 200 && ev[5].n == 1 && ev[5].v[0] == 0, "asked: %u ms, %u events", PERIOD(SSP_PROXIMITY), ev[5].n);
		near = 1;
		AFTER(1500);
	case 19:
		CHECK(ev[5].n == 2 && ev[5].v[0] == 0x40, "near: %u events, %x", ev[5].n, ev[5].v[0]);
		b2l_shub_screen(0);
		AFTER(6000);
	case 20:
		CHECK(!hub.asleep && PERIOD(SSP_PROXIMITY) == 200 && !PERIOD(SSP_LIGHT), "at the ear, the screen dark: asleep %d, %u ms", hub.asleep, PERIOD(SSP_PROXIMITY));
		near = 0;
		AFTER(1500);
	case 21:
		CHECK(ev[5].n == 3 && ev[5].v[0] == 0, "the ear gone is not told in the dark: %u events", ev[5].n);
		near = 1;
		AFTER(1500);
	case 22:
		CHECK(ev[5].n == 4 && ev[5].v[0] == 0x40, "near again");
		b2l_shub_interval(B2L_SENSOR_PROXIMITY, 0);        /* the call ends with the phone at the ear */
		AFTER(1500);
	case 23:
		CHECK(!PERIOD(SSP_PROXIMITY) && ev[5].n == 5 && ev[5].v[0] == 0, "the lamp out: %u ms, %u events, the last %x", PERIOD(SSP_PROXIMITY), ev[5].n, ev[5].v[0]);
		CHECK(hub.asleep, "the dark after the call");
		b2l_shub_interval(B2L_SENSOR_LIGHT, 0);
		b2l_shub_screen(1);
		b2l_shub_interval(B2L_SENSOR_GYRO, 10000);
		AFTER(2000);
	case 24:                                                /* the gyroscope's times are the hub's, not those of the reading */
		CHECK(!hub.asleep && PERIOD(SSP_GYRO) == 10, "back");
		even_gap = SCENE("no-times") ? 0 : 10000000; ev[1].uneven = 0; seen[1] = ev[1].n;
		AFTER(5000);
	case 25:
		CHECK(ev[1].n - seen[1] > 400 && ev[1].uneven <= 3, "%u events, %u of them out of step", ev[1].n - seen[1], ev[1].uneven);
		even_gap = 0; seen[1] = ev[1].n;
		clock_jumps = 30000000;                         /* the hub's clock goes back, further than two samples */
		AFTER(3000);
	case 26:
		CHECK(ev[1].n - seen[1] > 250, "%u events after the hub's clock went back", ev[1].n - seen[1]);
		clock_jumps = 900000000; seen[1] = ev[1].n;     /* and is no use at all */
		AFTER(3000);
	case 27:
		CHECK(ev[1].n - seen[1] > 250, "%u events with a clock that raves", ev[1].n - seen[1]);
		clock_jumps = 0;
		b2l_shub_interval(B2L_SENSOR_GYRO, 0);
		b2l_shub_interval(B2L_SENSOR_PROXIMITY, 200000);
		AFTER(2000);
	case 28:
		CHECK(ev[5].v[0] == 0x40 && ev[5].n == 6, "near, before the end");
		CHECK(settings_seen[0xA7] >= 3 && now - hub.clock < 70000000000ull, "the time is not sent again");
		if (SCENE("silence")) hub.silent = true;
		if (SCENE("exception")) { out_rpc(SHUB_RPC_EXCEPTION, (const uint8_t *)"\1", 1, true); }
		AFTER(20000);
	case 29:
		if (SCENE("silence") || SCENE("exception")) CHECK(ev[5].n == 8 && ev[5].v[0] == 0x40, "a hub that fell leaves the ear where it was: %u events", ev[5].n);
		if (lamps) {       /* what it learned, given back to a hub that starts again, and once on the disk; the panel told again */
			const bool twice = SCENE("silence") || SCENE("exception");
			CHECK(cal_writes == 1 && cal_bytes == 40 && cal_file[8] == 3 && cal_file[9] == 0x22 && cal_file[21] == 0x33, "on the disk %u times, %d bytes", cal_writes, cal_bytes);
			CHECK(settings_seen[0xCD] == (twice ? 1u : 0u) && settings_seen[0x46] == (twice ? 1u : 0u) && (!twice || (settings[0xCD][11] == 0x23 && settings[0x46][12] == 0x33)), "given back %u and %u times", settings_seen[0xCD], settings_seen[0x46]);
			CHECK(settings_seen[0x49] == 1 && settings_seen[0x91] == (twice ? 2u : 1u) && settings_seen[0x90] == 0, "the light's %u, the panel's %u", settings_seen[0x49], settings_seen[0x91]);
			CHECK(settings_seen[0xF2] == lamps && lamps >= 1 && settings[0xF2][4] == 0x3f && settings[0xF2][5] == 0xf0, "the lamp's limits, %u", lamps);
		}
		CHECK(hub.starts == (SCENE("silence") || SCENE("exception") ? 2u : 1u), "started %u times", hub.starts);
		CHECK(publishes == 1, "the services made again");
		CHECK(gpa1_con >> 28 == (SCENE("looked-at") ? 0u : 0xfu), "the hub's line is no interrupt any more");
		if (NOW_MS > 400000 && !SCENE("told-twice")) CHECK(locationd_ends == (SCENE("swap") ? 0u : 1u) && ntold == 2 * locationd_ends && (!ntold || told_history[1] == 'D'), "locationd's mark at the end: %s", told_history);
		CHECK(PERIOD(SSP_ACCEL) == 60 && hub.owed_acks <= 1 && hub.acks > 0, "running at the end (one may be on its way); %u packets not acknowledged", hub.owed_acks);
		quiesced = true;
		b2l_shub_quiesce();
		CHECK(!hub.on, "the hub on after the phone went off");
		uses_then = bus_uses;
		AFTER(5000);
	default:
		if (SCENE("falls-silent")) hub.silent = true;
		if (SCENE("deaf")) {    /* four commands without an answer, and it is started again */
			CHECK(hub.starts == (step < 1006 ? 1u : 2u), "started %u times at step %u", hub.starts, step);
			if (step == 1001) hub.deaf = true;
			if (step <= 1005) { b2l_shub_panel(100 * step, 1); AFTER(step == 1005 ? 30000 : 1000); }
			if (step == 1006) { CHECK(!hub.deaf && shub_le32(settings[0x91]) == 100500, "back, with the last brightness: %u", shub_le32(settings[0x91])); quiesced = true; b2l_shub_quiesce(); }
		}
		if (early_scene() && !SCENE("early-mute")) CHECK(*sysctl_b2l_sensors == 0x31f, "with the hub: %x", *sysctl_b2l_sensors);
		if (SCENE("mute") || SCENE("cold-mute") || SCENE("cold-left")) CHECK(*sysctl_b2l_sensors == 0, "iOS is told of sensors that never came");
		if (SCENE("off-in-start")) { quiesced = true; b2l_shub_quiesce(); }
		if (SCENE("falls-often") && step > 1001) { if (step > 1006) b2l_shub_quiesce(); else hub.silent = true; }
		if (SCENE("falls-often")) { AFTER(700000); }
		AFTER(60000);
	}
}
static void lines_or(const char *what) { if (failures) printf("(%s) the driver's lines:\n%s", what, lines); }

static void make_program(void)
{
	uint32_t at = 0, seed = 1;
	made_bytes = 0; program_bytes = 0;
	while (made_records < 90) {
		seed = seed * 1103515245u + 12345;
		const uint32_t n = made_records == 7 ? 994 : 1 + (seed >> 16) % 900;
		uint8_t *r = program + program_bytes;
		r[0] = 0xF1; r[1] = (uint8_t)(n + 4); r[2] = (uint8_t)((n + 4) >> 8);
		shub_put32(r + 3, PROGRAM_AT + at);
		for (uint32_t i = 0; i < n; i++) {
			seed = seed * 1103515245u + 12345;
			r[7 + i] = (seed >> 20) % 7 == 0 ? 0xB0 : (seed >> 20) % 7 == 1 ? 0x11 : (seed >> 20) % 7 == 2 ? 0x13 : (uint8_t)(seed >> 16);
		}
		if (at + n > sizeof(made)) break;
		memcpy(made + at, r + 7, n);
		at += n; program_bytes += 7 + n; made_records++;
	}
	made_bytes = at;
}
int main(int argc, char **argv)
{
	scene = argc > 1 ? argv[1] : "whole";
	struct b2l_shub_slot *slot = (struct b2l_shub_slot *)(uintptr_t)&b2l_shub_slot_image;
	make_program();
	hold(0, G, 0);
	if (!SCENE("empty")) {
		slot->length = program_bytes; slot->entry = PROGRAM_AT | 0x161;
		memcpy(slot->data, program, program_bytes);
		b2l_sha256(program, program_bytes, slot->sha256);
	}
	if (SCENE("damaged")) slot->data[5000] ^= 1;
	if (SCENE("swap")) arg_turn = 1, arg_motion = 1;
	if (SCENE("light")) arg_motion = 0;
	if (SCENE("off")) arg_shub = 0;
	if (SCENE("raise-arg")) arg_raise = 0;
	if (SCENE("raise-one")) arg_raise = 1;
	if (SCENE("light")) arg_hid = 0x3f;
	if (SCENE("cold") || SCENE("rail-late") || SCENE("cold-mute") || SCENE("cold-left")) rail = 0x2C, gph0_con = 0x22110000;       /* no Linux was there before */
	if (SCENE("cold-left")) arg_ldo = 0;
	if (SCENE("tried-once") || SCENE("tried-twice")) {
		uint8_t d[32];
		b2l_sha256(version, strlen(version), d);
		b2l_mfc_mark_make(file, SCENE("tried-once") ? 'S' : 'T', d); file_bytes = 19;
	}
	if (SCENE("told-once") || SCENE("told-twice")) {
		uint8_t d[32];
		b2l_sha256(version, strlen(version), d);
		b2l_mfc_mark_make(told_file, SCENE("told-once") ? 'S' : 'T', d); told_bytes = 19;
	}
	if (early_scene()) {
		uint8_t d[32];
		b2l_sha256(version, strlen(version), d);
		if (!SCENE("early-first")) b2l_mfc_mark_make(told_file, 'D', d), told_bytes = 19;
		if (SCENE("early-never") || SCENE("early-twice")) b2l_mfc_mark_make(early_file, SCENE("early-never") ? 'X' : 'T', d), early_bytes = 19;
	}
	if (SCENE("other-kernel")) { const uint8_t d[32] = { 1, 2, 3 }; b2l_mfc_mark_make(file, 'T', d); file_bytes = 19; }
	/* a phone that had learned; one whose file is not whole; one whose file has another length */
	if (SCENE("told-once") || SCENE("tried-once") || SCENE("other-kernel")) {
		struct b2l_shub_cal c = { .has_gyro = true, .has_mag = true };
		memset(c.gyro, 0x44, 12); memset(c.mag, 0x55, 13);
		b2l_shub_cal_write(cal_file, &c); cal_bytes = SCENE("other-kernel") ? 41 : 40;
		if (SCENE("tried-once")) cal_file[12] ^= 1;
	}
	next_step = 39000000000ull;
	b2l_shub_init();
	if (SCENE("off") || SCENE("empty")) {
		CHECK(*sysctl_b2l_sensors == 0 && !b2l_shub_tells_locationd(), "sensors without a hub");
		CHECK(!thread_body && !device && !maps && file_bytes < 0, "something of the hub's without its program");
		b2l_shub_screen(0); b2l_shub_quiesce();
		CHECK(!maps && !bus_uses, "something touched");
		goto done;
	}
	CHECK(thread_body && device && strcmp(node, "hakios-orientation") == 0, "the device and the thread");
	CHECK(device->d_open(0, 0, 0, NULL) == 0 && turned() == 0, "an orientation before the hub");
	const bool walks = SCENE("whole") || SCENE("swap") || SCENE("silence") || SCENE("exception") || SCENE("no-mag") || SCENE("stuck-lock") || SCENE("no-times") || SCENE("looked-at") || SCENE("pin-dead");
	if (!walks) step = 1000, next_step = 180000000000ull;
	if (!walks) {
		/* one look each */
		static uint64_t stop_at;
		stop_at = SCENE("light") || SCENE("tried-once") || SCENE("other-kernel") || SCENE("cold") || SCENE("pmic-silent") ? 60000 : SCENE("rail-late") ? 200000 : SCENE("told-once") || SCENE("told-twice") || (early_scene() && !SCENE("early-mute")) ? 400000 : SCENE("home-late") ? 700000 : 0;
		if (stop_at) { step = 29; next_step = stop_at * 1000000; hub.starts = 0; }
	}
	if (SCENE("off-in-start")) next_step = 40010000000ull;          /* the supply is there, standby about to be left */
	thread_body(NULL, 0);
	CHECK(thread_ended, "the thread goes on");
	CHECK(!b2l_shub_raise_can(), "the switch in Settings for a hub nobody runs");
	if (SCENE("told-once")) CHECK(settings_seen[0xCD] == 1 && settings[0xCD][0] == 0x44 && settings_seen[0x46] == 1 && settings[0x46][0] == 0x55 && !cal_writes, "the disk's not given: %u %u, %u writes", settings_seen[0xCD], settings_seen[0x46], cal_writes);
	if (SCENE("tried-once") || SCENE("other-kernel")) CHECK(!settings_seen[0xCD] && !settings_seen[0x46], "a file that is not whole believed");
	if (SCENE("light")) CHECK(!settings_seen[0x49], "right numbers written again");
	CHECK(*sysctl_b2l_sensors == 0 && !b2l_shub_tells_locationd(), "iOS is told of sensors nobody runs");
	if (walks) {
		CHECK(step >= 29, "the scene ended at step %u", step);
		CHECK(bus_uses == uses_then || bus_uses - uses_then < 60, "the bus used %llu times after the phone went off", (unsigned long long)(bus_uses - uses_then));
		CHECK(reliable_seen > made_records && dropped_acks > 5 && reliable_twice > 2 && partial > 2, "the hub's bad moments: %u %u %u %u", reliable_seen, dropped_acks, reliable_twice, partial);
		CHECK(pin_is_dead == SCENE("pin-dead") && pin_came == !(SCENE("pin-dead") || SCENE("looked-at")), "the hub's line: came %d, dead %d", pin_came, pin_is_dead);
		CHECK(got_records == made_records, "%u writes of %u", got_records, made_records);
		CHECK(strstr(lines, "is not understood from byte") != NULL, "the record nobody knows is not said");
	} else if (strncmp(scene, "raise", 5) == 0) {
		CHECK(step >= 1101 && !hub.on && strstr(lines, "with the display off the hub looks for") == NULL == (SCENE("raise-none") || SCENE("raise-arg")), "the scene ended at step %u", step);
	} else if (SCENE("light")) {
		CHECK(published == 0x3f && ev[4].n > 10 && ev[4].v[1] == 4000 && ev[5].n == 0, "light given, proximity not asked: %x, %u %u events", published, ev[4].n, ev[5].n);
	} else if (SCENE("tried-once")) {
		CHECK(history[0] == 'T' && history[1] == 'D', "the marks %s", history);
	} else if (SCENE("other-kernel")) {
		CHECK(history[0] == 'S', "another kernel's mark stops this one");
	} else if (SCENE("tried-twice") || SCENE("damaged")) {
		CHECK(!maps && !bus_uses && !hub.on && nhistory == 0, "the hub touched");
	} else if (SCENE("told-once")) {
		CHECK(locationd_ends == 1 && told_history[0] == 'T' && told_history[1] == 'D', "the second try: %s", told_history);
	} else if (SCENE("told-twice")) {
		CHECK(!locationd_ends && !ntold && strstr(lines, "two tries never ended"), "a third try with locationd");
	} else if (early_scene()) {
		const bool told = SCENE("early") || SCENE("early-later") || SCENE("early-often") || SCENE("early-mute");
		const bool again = !told || SCENE("early-later");       /* at the fourth minute, as before */
		CHECK(first_starts == (SCENE("early-often") ? 4u : 1u) && early_sysctl == (told ? 0x21f : 0), "the first locationd reads %x", early_sysctl);
		CHECK(!strcmp(early_history, told ? SCENE("early-often") || SCENE("early-mute") ? "SX" : "SD" : ""), "the early mark: %s", early_history);
		CHECK(locationd_ends == (again ? 1u : 0u) && !strcmp(told_history, again ? "SD" : "") && locationd_with, "ended %u times, marks %s", locationd_ends, told_history);
		CHECK((strstr(lines, "earlier did not go well") != NULL) == (SCENE("early-never") || SCENE("early-twice")), "the line about earlier");
		CHECK((strstr(lines, "at its first start: ") != NULL) == told, "the line about the first start");
	} else if (SCENE("cold")) {
		CHECK(rail == 0xEC && rail_writes == 1 && rail_asks == 1 && !rail_backs && lets_go == 1 && strstr(lines, "supply: LDO21 2c, off: switched on at 1.8 V (ec)"), "the supply: %02x, %u writes", rail, rail_writes);
	} else if (SCENE("pmic-silent")) {
		CHECK(rail_writes == 0 && strstr(lines, "the PMIC does not answer"), "a PMIC that says nothing");
	} else if (SCENE("rail-late")) {
		CHECK(rail_writes == 1 && rail_asks == 4 && lets_go == 1 && publishes == 1 && strstr(lines, "tried again (1 of 3)") && strstr(lines, "did not take the change: no start"),
		    "the supply after a rest: %u asks, the chip let go %u times", rail_asks, lets_go);
	} else if (SCENE("home-late")) {
		CHECK(locationd_ends == 1 && locationd_at >= 550000000000ull && locationd_at < 557000000000ull && strcmp(told_history, "SD") == 0,
		    "after a slow start, locationd: ended %u times, at %llu s", locationd_ends, (unsigned long long)locationd_at / 1000000000);
	} else if (SCENE("told-falls") || SCENE("told-late")) {
		CHECK(locationd_ends == 1 && strcmp(told_history, "SD") == 0 && told_done_at - locationd_at >= 120000000000ull && told_done_at - locationd_at < 128000000000ull,
		    "the mark of a hub that fell: %s, %llu s after", told_history, (unsigned long long)(told_done_at - locationd_at) / 1000000000);
		CHECK(!hub.on && strstr(lines, "no sensors until the next boot"), "a hub that does not work is left on");
	} else if (SCENE("deaf")) {
		CHECK(!hub.on && publishes == 1 && step == 1006 && strstr(lines, "the hub's program fell"), "the end at step %u", step);
	} else if (SCENE("off-in-start") || SCENE("off-between")) {
		CHECK(!hub.on && lets_go == (SCENE("off-between") ? 1u : 0u) && publishes == 0, "a start goes on after the phone went off: let go %u times", lets_go);
	} else if (SCENE("cold-mute")) {
		CHECK(rail == 0x2C && rail_writes == 1 && rail_backs == 1 && lets_go == 12 && strstr(lines, "supply: LDO21 ec, switched off again (2c)\n"), "the supply of a hub given up: %02x, %u times back",
		    rail, rail_backs);
	} else if (SCENE("falls-often")) {
		CHECK(!strstr(lines, "left in standby") && hub.starts >= 6 && publishes == 1, "good hours are not counted: %u starts", hub.starts);
	} else if (SCENE("gate-shut")) {
		CHECK(!bus_uses && !hub.on && history[1] == 'D', "the bus without its clocks");
	} else if (SCENE("cold-left") || SCENE("mute") || SCENE("not-sensors") || SCENE("bus-stuck") || SCENE("falls-silent")) {
		CHECK(!hub.on && (gpg0_dat & 4) == 0 && (gpg4_dat & 2) == 0, "a hub that does not work is left on");
		CHECK(publishes == (SCENE("falls-silent") ? 1u : 0u) || SCENE("bus-stuck"), "services of a hub that does not work");
		CHECK(history[nhistory - 1] == 'D', "the marks %s", history);
		/* (each three starts after a rest are a try again: one that never ends is counted) */
		if (SCENE("mute")) CHECK(!strcmp(history, "SDSDSDSD"), "the marks %s", history);
		CHECK(strstr(lines, "left in standby") != NULL, "not said");
		if (!SCENE("bus-stuck")) CHECK(strstr(lines, "tried again (3 of 3)") && strstr(lines, "no sensors until the next boot") && rail_asks == 12, "%u starts", rail_asks);
		if (SCENE("cold-left")) CHECK(rail == 0x2C && !lets_go && strstr(lines, "left so (b2l_shub_ldo=0): no start"), "the supply switched against the argument, or the chip let go without it");
		else CHECK(!rail_backs && rail == 0xEC, "a supply another switched on taken away");
	} else CHECK(false, "no such scene: %s", scene);
done:
	CHECK(foreign_bits == 0 && !lock_held && !mutex_held && !file_open, "left behind");
	lines_or(scene);
	printf("%s: %u checks, %u failed, %llu s\n", scene, checks, failures, (unsigned long long)(now / 1000000000));
	return failures != 0;
}
