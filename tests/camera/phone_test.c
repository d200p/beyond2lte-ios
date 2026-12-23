/* SPDX-License-Identifier: BSD-2-Clause
 * bsd/dev/b2l_camera.c whole against a made-up Galaxy S10: the pins and the sensors, lens motors and power chip that hang on
 * them as I2C devices bit by bit, the power domain and its clocks, the link, its DMA writing frames through the SysMMU's
 * tables into memory the processor sees only once its caches are told, time that passes when the driver waits.
 * tests/test_camera_driver.py puts the driver's text below (driver.h: the kernel's headers left out, its two register
 * accessors turned into host_reg_get/put, the secure monitor's call into host_monitor) and breaks it on purpose.
 * argv[1] is the scene. */
#include "fakekernel.h"
#define NSEC_PER_SEC 1000000000ull
#define NSEC_PER_USEC 1000ull
#define THREAD_UNINT 0
#define THREAD_CONTINUE_NULL 0
#define MAXPATHLEN 1024
typedef long long user_ssize_t; typedef void *event_t, *thread_call_param_t; typedef struct call { void (*run)(void *, void *); } *thread_call_t;
struct uio { char *to; long long left; int fails; };
static unsigned checks, wrong;
#define CHECK(cond, ...) do { checks++; if (!(cond)) { if (wrong++ < 25) { printf("FAIL line %d: ", __LINE__); \
	printf(__VA_ARGS__); printf("\n"); } } } while (0)
#include "b2l_cam_model.h"
#include "b2l_s2mpb02_model.h"
#include "b2l_mfc_mark.h"

static const char *scene;
#define SCENE(name) (strcmp(scene, name) == 0)
static uint64_t now = 3 * NSEC_PER_SEC;
static void passes(uint64_t ns);
uint64_t k_now(void) { passes(50); return now; }
void absolutetime_to_nanoseconds(uint64_t t, uint64_t *ns) { *ns = t; }
static void nanoseconds_to_absolutetime(uint64_t ns, uint64_t *t) { *t = ns; }
void clock_interval_to_deadline(uint32_t n, uint32_t scale, uint64_t *at) { *at = now + (uint64_t)n * scale; }
static bool phone_going_off;
static void delay(int us) { CHECK(us >= 0 && us <= 1000, "awake for %d us at a time", us); passes((uint64_t)us * 1000); }
static uint64_t nap;
static int assert_wait_timeout(event_t e, int how, uint32_t n, uint32_t scale) { (void)e; (void)how; nap = (uint64_t)n * scale; return 0; }
static int thread_block(int c) { (void)c; CHECK(!phone_going_off, "asleep while the phone goes off"); passes(nap); return 0; }

static char lines[65536];
static size_t lines_at;
void b2l_diag_record(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	const int n = vsnprintf(lines + lines_at, sizeof(lines) - lines_at, fmt, ap);
	va_end(ap);
	CHECK(n > 0 && n < 420 && lines[lines_at + (size_t)n - 1] == '\n', "a line of %d", n);
	if (n > 0 && lines_at + (size_t)n < sizeof(lines) - 1000) lines_at += (size_t)n;
}
static bool said(const char *what) { return strstr(lines, what) != NULL; }

/* ---- what is on ---- */
static uint8_t pb03[16], pb02[64];              /* the two power chips' registers */
static bool rail_is(unsigned rail)
{
	if (rail == B2L_CAM_RAIL_BUCK) return (pb02[0x0d] & 0xc0) == 0xc0 && pb02[0x0e] == 0x90;
	return (b2l_cam_rails[rail].chip ? pb02 : pb03)[b2l_cam_rails[rail].reg] == b2l_cam_rails[rail].value;
}
static int b2l_s2mpb02_read(uint8_t reg, uint8_t *value)
{
	passes(300000);
	if (SCENE("no-chip") || !b2l_pb02_camera_reads(reg)) return 5;
	*value = pb02[reg]; return 0;
}
static int b2l_s2mpb02_write(uint8_t reg, uint8_t value)
{
	passes(500000);
	CHECK(b2l_pb02_camera_may(reg, value, pb02[0x0d], pb02[0x0e]), "the S2MPB02's register %x gets %x", reg, value);
	if (!b2l_pb02_camera_may(reg, value, pb02[0x0d], pb02[0x0e])) return 6;
	if (SCENE("rail-fails") && reg == 0x2b && (value & 0x80)) return 5;
	pb02[reg] = value; return 0;
}

/* ---- pins ---- */
#define PERIC0 0x10430000ull
#define PERIC1 0x10830000ull
#define CMGP 0x15c30000ull
struct bank { uint64_t at; uint32_t con, dat, con0, dat0; };
static struct bank banks[] = {
	{ PERIC0 + 0x80, 0x11111011, 0x24, 0, 0 }, { PERIC0 + 0xc0, 0x00010001, 0x11, 0, 0 }, { PERIC0 + 0xe0, 0x10200112, 0x82, 0, 0 },
	{ PERIC1 + 0x00, 0x00222222, 0x3f, 0, 0 }, { PERIC1 + 0x20, 0x22002222, 0xff, 0, 0 }, { PERIC1 + 0x60, 0, 0xff, 0, 0 },
	{ PERIC1 + 0x80, 0x00001111, 0x05, 0, 0 }, { PERIC1 + 0xc0, 0x01000010, 0x42, 0, 0 }, { CMGP + 0xc0, 0, 1, 0, 0 }, { CMGP + 0xe0, 0, 1, 0, 0 },
};
#define BANKS (sizeof(banks) / sizeof(banks[0]))
static struct bank *bank_at(uint64_t at)
{
	for (unsigned i = 0; i < BANKS; i++) if (banks[i].at == at) return &banks[i];
	return NULL;
}
static uint32_t con_of(uint64_t bank, unsigned pin) { return bank_at(bank)->con >> (4 * pin) & 15; }
static bool out_high(uint64_t bank, unsigned pin) { return con_of(bank, pin) == 1 && (bank_at(bank)->dat >> pin & 1); }

/* ---- the I2C devices ---- */
struct sensor {
	const struct b2l_cam_sensor *s;
	uint8_t reg[65536]; uint16_t at;
	uint32_t told, told_first; bool held;   /* a hash of every register written since it was reset, in order; the same before its first exposure */
	bool streams; uint64_t began;           /* frame n begins at `began', plus the lengths of those before */
	struct { uint32_t lines, gain, frame; } next, exposing, reading;
	uint32_t frames;
};
static struct sensor sensors[B2L_CAM_COUNT];
static uint8_t lens_regs[3][256];
static unsigned lens_moves, lens_jumps;
struct device {
	uint8_t address; int kind, n;           /* kind 0: a sensor, 1: a lens motor (0 wide, 1 front, 2 telephoto), 2: the S2MPB03 */
};
struct bus {
	uint64_t scl_bank, sda_bank; unsigned scl, sda; int pullup;      /* the rail its resistors are on; -1: always */
	struct device d[2]; unsigned devices;
	/* the slaves' side */
	bool last_scl, last_sda, active, read, pulls, addressed; int bit; uint8_t byte; const struct device *to; unsigned nth; uint8_t first[2];
	unsigned messages;
};
static struct bus buses[] = {
	{ .scl_bank = CMGP + 0xc0, .sda_bank = CMGP + 0xe0, .scl = 0, .sda = 0, .pullup = -1, .d = { { 0x56, 2, 0 } }, .devices = 1 },
	{ .scl_bank = PERIC1 + 0x60, .sda_bank = PERIC1 + 0x60, .scl = 0, .sda = 1, .pullup = B2L_CAM_RAIL_IO, .d = { { 0x10, 0, B2L_CAM_WIDE } }, .devices = 1 },
	{ .scl_bank = PERIC1 + 0x60, .sda_bank = PERIC1 + 0x60, .scl = 2, .sda = 3, .pullup = B2L_CAM_RAIL_ULTRA_IO, .d = { { 0x2d, 0, B2L_CAM_ULTRA } }, .devices = 1 },
	{ .scl_bank = PERIC1 + 0x60, .sda_bank = PERIC1 + 0x60, .scl = 4, .sda = 5, .pullup = B2L_CAM_RAIL_FRONT_IO, .d = { { 0x10, 0, B2L_CAM_FRONT } }, .devices = 1 },
	{ .scl_bank = PERIC1 + 0x60, .sda_bank = PERIC1 + 0x60, .scl = 6, .sda = 7, .pullup = B2L_CAM_RAIL_IO, .d = { { 0x0c, 1, 0 }, { 0x0f, 1, 2 } }, .devices = 2 },
	{ .scl_bank = PERIC1 + 0x00, .sda_bank = PERIC1 + 0x00, .scl = 6, .sda = 7, .pullup = B2L_CAM_RAIL_IO, .d = { { 0x2d, 0, B2L_CAM_TELE } }, .devices = 1 },
	{ .scl_bank = PERIC1 + 0x20, .sda_bank = PERIC1 + 0x20, .scl = 2, .sda = 3, .pullup = B2L_CAM_RAIL_FRONT_IO, .d = { { 0x0c, 1, 1 } }, .devices = 1 },
};
#define BUSES (sizeof(buses) / sizeof(buses[0]))
static uint32_t hw_cmu_top[0x1000], hw_cmu[0x1000], hw_pmu[0xc00], hw_sysreg[0x400], hw_dma_top[8], hw_sysmmu[0x2400], hw_links[3][0x400], hw_dmas[3][0x400];
static bool sensor_alive(const struct sensor *x)
{
	const struct b2l_cam_sensor *s = x->s; const unsigned n = s->clock;
	for (unsigned i = 0; i < s->on_steps; i++) if (s->on[i].kind == B2L_CAM_STEP_RAIL && !rail_is(s->on[i].which)) return false;
	return out_high((s->reset_block ? PERIC1 : PERIC0) + s->reset_bank, s->reset_pin) && con_of(PERIC1 + 0x80, 4 + n) == 2 &&
	       (hw_cmu_top[(0x1010 + 4 * n) / 4] & 1) == 0 && (hw_cmu_top[(0x180c + 4 * n) / 4] & 0x1f) == 0 && (hw_cmu_top[(0x3008 + 4 * n) / 4] & 3) == 3 &&
	       (hw_cmu_top[(0x2028 + 4 * n) / 4] & 0x300000) == 0x300000;
}
static bool device_there(const struct device *d)
{
	static const uint8_t lens_rail[3] = { B2L_CAM_RAIL_WIDE_LENS, B2L_CAM_RAIL_FRONT_LENS, B2L_CAM_RAIL_TELE_LENS };
	if (d->kind == 2) return true;
	if (d->kind == 1) return rail_is(lens_rail[d->n]) && !SCENE("no-lens");
	return sensor_alive(&sensors[d->n]) && !(SCENE("absent") && d->n == B2L_CAM_WIDE) && !(SCENE("tele-dies") && d->n == B2L_CAM_TELE);
}
static uint64_t period(const struct sensor *x, uint32_t frame) { return (uint64_t)frame * x->s->line_ns; }
static void sensor_written(struct sensor *x, uint16_t reg, uint16_t value, unsigned bytes)
{
	if (reg == 0x0104 && value == 1 && !x->held) { x->held = true; x->told_first = x->told; }
	x->told = (x->told ^ (uint32_t)(reg << 4 | bytes)) * 16777619u; x->told = (x->told ^ value) * 16777619u;
	if (reg == 0x0100) {
		const bool on = x->reg[0x0100] == 1;
		if (on && !x->streams) { x->began = now + 5000000; x->frames = 0; x->exposing = x->reading = x->next; }
		x->streams = on;
	}
	if (reg == 0x0104 && value == 0) {
		x->next.frame = (uint32_t)(x->reg[0x340] << 8 | x->reg[0x341]);
		x->next.lines = (uint32_t)(x->reg[0x202] << 8 | x->reg[0x203]);
		x->next.gain = (uint32_t)(x->reg[0x204] << 8 | x->reg[0x205]);
	}
}
static uint8_t device_reads(struct bus *b)
{
	const struct device *d = b->to;
	if (d->kind == 0) {
		struct sensor *x = &sensors[d->n]; const uint16_t at = x->at++;
		if (at <= 1) return (uint8_t)((SCENE("wrong-id") ? 0x1234 : x->s->id) >> (at ? 0 : 8));
		if (at == 5) return x->streams && now >= x->began ? (uint8_t)(x->frames % 0xff) : 0xff;
		return x->reg[at];
	}
	return d->kind == 1 ? lens_regs[d->n][b->first[0]] : pb03[b->first[0] & 15];
}
static void device_writes(struct bus *b, uint8_t byte)
{
	const struct device *d = b->to; const unsigned n = b->nth++;
	if (n < 2) b->first[n] = byte;
	if (d->kind == 0) {
		struct sensor *x = &sensors[d->n];
		if (n == 1) x->at = (uint16_t)(b->first[0] << 8 | byte);
		if (n >= 2) { x->reg[x->at] = byte; if (x->at != 0x6f13) x->at++; else x->at = 0x6f12; }
	} else if (d->kind == 1 && n == 1) {
		if (b->first[0] == 0) { const int step = (int)byte - lens_regs[d->n][0]; lens_moves++; if (step > 13 || step < -13) lens_jumps++; }
		lens_regs[d->n][b->first[0]] = byte;
	} else if (d->kind == 2 && n == 1) {
		const uint8_t reg = b->first[0];
		CHECK(reg >= 3 && reg <= 8, "the S2MPB03's register %x written", reg);
		for (unsigned i = 0; i < B2L_CAM_RAILS; i++) if (!b2l_cam_rails[i].chip && b2l_cam_rails[i].reg == reg) CHECK(byte == b2l_cam_rails[i].value || !(byte & 0x80), "S2MPB03 %x: %x", reg, byte);
		if (reg < 16) pb03[reg] = byte;
	}
}
static bool line(const struct bus *b, unsigned which, bool pulled)
{
	const uint64_t bank = which ? b->sda_bank : b->scl_bank; const unsigned pin = which ? b->sda : b->scl;
	if (con_of(bank, pin) == 1) { CHECK(!(bank_at(bank)->dat >> pin & 1), "a bus line driven high"); return false; }
	return !pulled && (b->pullup < 0 || rail_is((unsigned)b->pullup));
}
/* the last whole message to a sensor, as registers of one or two bytes (a burst: two at a time) */
/* let out of reset only when all it lives on is there; on the way off the order is Samsung's, which takes the lens and the link away first */
static void supplies_first(void)
{
	static bool was[B2L_CAM_COUNT];
	for (unsigned i = 1; i < B2L_CAM_COUNT; i++) {
		const struct b2l_cam_sensor *s = sensors[i].s; bool all = true;
		for (unsigned k = 0; k < s->on_steps; k++) all = all && (s->on[k].kind != B2L_CAM_STEP_RAIL || rail_is(s->on[k].which));
		const bool out = out_high((s->reset_block ? PERIC1 : PERIC0) + s->reset_bank, s->reset_pin);
		CHECK(all || !out || was[i], "camera %u out of reset without its supplies", i);
		was[i] = out;
	}
}
static void message_ends(struct bus *b)
{
	if (b->to && b->to->kind == 0 && !b->read && b->nth > 2) {
		struct sensor *x = &sensors[b->to->n]; const uint16_t reg = (uint16_t)(b->first[0] << 8 | b->first[1]);
		const unsigned bytes = b->nth - 2;
		if (bytes == 1) sensor_written(x, reg, x->reg[reg], 1);
		else if (bytes == 2) sensor_written(x, reg, (uint16_t)(x->reg[reg] << 8 | x->reg[(uint16_t)(reg + 1)]), 2);
		else { CHECK(reg == 0x6f12 && bytes % 2 == 0, "a burst of %u to %x", bytes, reg); x->told = (x->told ^ bytes) * 16777619u; }
	}
	b->active = b->pulls = false; b->to = NULL;
}
static void bus_moves(struct bus *b)
{
	if (SCENE("held") && b == &buses[1]) return;
	for (;;) {
		const bool scl = line(b, 0, false), sda = line(b, 1, b->pulls);
		if (scl == b->last_scl && sda == b->last_sda) return;
		if (scl && b->last_scl && !sda && b->last_sda) {                 /* start */
			if (b->active && b->to && b->nth > 2) CHECK(false, "a start in the middle");
			b->active = true; b->addressed = false; b->bit = 0; b->byte = 0; b->pulls = false; b->read = false; b->messages++;
		} else if (scl && b->last_scl && sda && !b->last_sda) {          /* stop */
			message_ends(b);
		} else if (b->active && scl && !b->last_scl) {                  /* the clock up: a bit is taken */
			if (b->bit < 8 && !(b->read && b->addressed)) b->byte = (uint8_t)(b->byte << 1 | sda);
			if (b->bit == 8 && b->read && b->addressed && sda) b->to = NULL; /* not acknowledged: the read is over */
			b->bit++;
		} else if (b->active && !scl && b->last_scl) {                  /* the clock down: the next bit is put */
			b->pulls = false;
			if (b->bit == 8 && !(b->read && b->addressed)) {        /* the acknowledge is ours */
				if (!b->addressed) {
					b->to = NULL; b->read = b->byte & 1;
					for (unsigned i = 0; i < b->devices; i++) if (b->d[i].address == b->byte >> 1 && device_there(&b->d[i])) b->to = &b->d[i];
					if (!b->read) b->nth = 0;
				} else if (b->to) device_writes(b, b->byte);
				b->pulls = b->to != NULL;
			} else if (b->bit == 9 || (b->read && b->addressed && b->bit < 8)) {
				if (b->bit == 9) { b->bit = 0; b->byte = 0; b->addressed = true; if (b->read && b->to) b->byte = device_reads(b); }
				if (b->read && b->to) b->pulls = !(b->byte >> (7 - b->bit) & 1);
			}
		}
		b->last_scl = scl; b->last_sda = line(b, 1, b->pulls);
		if (b->last_sda == sda) return;
	}
}
static void b2l_pins_rmw(volatile uint32_t *reg, uint32_t mask, uint32_t value)
{
	const uint64_t at = (uint64_t)(uintptr_t)reg; struct bank *b = bank_at(at & ~0x1full);
	CHECK(b != NULL && ((at & 0x1f) == 0 || (at & 0x1f) == 4) && (value & ~mask) == 0, "pins %llx: %x of %x", (unsigned long long)at, value, mask);
	if (!b) return;
	if ((at & 0x1f) == 0) b->con = (b->con & ~mask) | value; else b->dat = (b->dat & ~mask) | value;
	passes(100); supplies_first();
	for (unsigned i = 0; i < BUSES; i++) if (buses[i].scl_bank == b->at || buses[i].sda_bank == b->at) bus_moves(&buses[i]);
	for (unsigned i = 1; i < B2L_CAM_COUNT; i++) {
		struct sensor *x = &sensors[i]; const struct b2l_cam_sensor *s = x->s;
		if (b->at == (s->reset_block ? PERIC1 : PERIC0) + s->reset_bank && !out_high(b->at, s->reset_pin)) {
			memset(x->reg, 0, sizeof(x->reg)); x->told = 2166136261u; x->held = x->streams = false;
			x->reg[0x86] = i == B2L_CAM_FRONT ? 7 : 2; x->reg[0x87] = i == B2L_CAM_FRONT ? 0xc0 : 0;
		}
	}
}

/* ---- memory: the processor's view, and what is behind its caches ---- */
struct block { uint8_t *host, *behind; uint32_t bytes; uint64_t pa; bool used; struct { uint32_t frame, offset; } *page; };
static struct block blocks[64]; static unsigned nblocks, live;
static void *b2l_mfc_memory(uint32_t bytes, uint8_t **memory)
{
	struct block *m = &blocks[nblocks];
	if (SCENE("no-memory") && bytes > 1000000) return NULL;
	CHECK(nblocks < 63, "memory taken again and again"); if (nblocks < 63) nblocks++;
	m->bytes = (bytes + 16383) & ~16383u; m->host = calloc(1, m->bytes); m->behind = calloc(1, m->bytes);
	m->page = calloc(m->bytes / 4096, sizeof(*m->page)); m->pa = 0x880000000ull + nblocks * 0x10000000ull; m->used = true; live++;
	*memory = m->host; return m;
}
static void b2l_mfc_memory_free(void *d) { struct block *m = d; CHECK(m->used, "freed twice"); m->used = false; live--; memset(m->host, 0xDD, m->bytes); }
/* pages of 16 KB in an order of their own: not one piece */
static uint64_t b2l_mfc_memory_pa(void *d, uint32_t at)
{
	const struct block *m = d; const uint32_t pages = m->bytes / 16384;
	return m->pa + (uint64_t)((at / 16384 * 7 + 3) % (pages % 7 ? pages : pages + 1)) * 16384 + at % 16384;
}
static uint8_t *behind_pa(uint64_t pa, struct block **block, uint32_t *offset)
{
	for (unsigned i = 0; i < nblocks; i++) for (uint32_t at = 0; at < blocks[i].bytes; at += 16384)
		if (blocks[i].used && pa >= b2l_mfc_memory_pa(&blocks[i], at) && pa < b2l_mfc_memory_pa(&blocks[i], at) + 16384) {
			*block = &blocks[i]; *offset = at + (uint32_t)(pa - b2l_mfc_memory_pa(&blocks[i], at)); return blocks[i].behind + *offset;
		}
	return NULL;
}
static uint16_t value_of(uint32_t frame, uint32_t pixel) { return (uint16_t)((pixel * 37 + (pixel >> 10) + frame * 101) & 0x3ff); }
static void b2l_mfc_out(const void *memory, uint32_t bytes)
{
	const uint8_t *p = memory; passes(bytes / 64);
	for (unsigned i = 0; i < nblocks; i++) {
		struct block *m = &blocks[i];
		if (p < m->host || p >= m->host + m->bytes) continue;
		CHECK(m->used && p + bytes <= m->host + m->bytes, "caches: outside the memory");
		const uint32_t from = (uint32_t)(p - m->host) & ~63u, to = ((uint32_t)(p - m->host) + bytes + 63) & ~63u;
		for (uint32_t at = from; at < to; at += 64) {
			if (m->page[at / 4096].frame == 0) { memcpy(m->behind + at, m->host + at, 64); continue; }
			for (uint32_t j = 0; j < 32; j++) ((uint16_t *)(void *)(m->host + at))[j] = value_of(m->page[at / 4096].frame, (m->page[at / 4096].offset + at % 4096) / 2 + j);
		}
		return;
	}
	CHECK(false, "caches: %p is no memory of ours", memory);
}
void host_zero(void *at, size_t bytes) { memset(at, 0, bytes); }

/* ---- the domain ---- */
static unsigned behind_the_domain, monitor_calls; static bool dma_running; static uint32_t pointer, dma_frames;
static bool domain_on(void) { return (hw_pmu[0x1e04 / 4] & 1) && (hw_pmu[0x2504 / 4] & 1); }
uint64_t host_monitor(uint64_t f, uint64_t a, uint64_t b, uint64_t c)
{
	CHECK(f == 0x82000410 && a == 1 && b == 0x17010204 && c == 2, "the monitor's call"); monitor_calls++;
	return SCENE("monitor-refuses") ? ~0ull : 0;
}
static uint32_t *reg_at(uint64_t at, bool write)
{
	if (at >= 0x15860000ull && at < 0x15863000ull) return &hw_pmu[(at - 0x15860000ull) / 4];
	if (at >= 0x1a240000ull && at < 0x1a244000ull) return &hw_cmu_top[(at - 0x1a240000ull) / 4];
	static uint32_t phy[0x1000];
	if (at >= 0x19160000ull && at < 0x19164000ull) {
		bool open = false;
		for (unsigned i = 0; i < 3; i++) {
			const struct b2l_cam_link *l = &b2l_cam_links[i];
			open = open || (at >= 0x19160000ull + l->phy && at < 0x19160000ull + l->phy + 0x500 && (hw_pmu[l->isolation / 4] & 1) && (hw_sysreg[0x500 / 4] >> l->reset_bit & 1));
		}
		CHECK(domain_on() && open, "a PHY's register %llx while it is cut off or held in reset", (unsigned long long)at);
		return &phy[(at - 0x19160000ull) / 4];
	}
	CHECK(at >= 0x17000000ull && at < 0x17220000ull, "a register of nobody's: %llx", (unsigned long long)at);
	CHECK(domain_on(), "%llx touched with the domain off: the phone hangs", (unsigned long long)at);
	behind_the_domain++;
	if (at < 0x17004000ull) return &hw_cmu[(at - 0x17000000ull) / 4];
	CHECK((hw_cmu_top[0x20a0 / 4] & 0x300000) == 0x300000, "%llx touched without the bus's clock", (unsigned long long)at);
	if (at >= 0x17020000ull && at < 0x17021000ull) return &hw_sysreg[(at - 0x17020000ull) / 4];
	if (at >= 0x17210000ull && at < 0x17219000ull) { CHECK(!write || (hw_cmu[0x3088 / 4] & 2), "the SysMMU without its clock"); return &hw_sysmmu[(at - 0x17210000ull) / 4]; }
	if (at >= 0x170e0000ull && at < 0x170e0020ull) return &hw_dma_top[(at - 0x170e0000ull) / 4];
	for (unsigned i = 0; i < 3; i++) {
		if (at >= 0x17030000ull + i * 0x10000ull && at < 0x17031000ull + i * 0x10000ull) { CHECK(hw_cmu[(0x304c + 4 * i) / 4] & 2, "link %u without its clock", i); return &hw_links[i][(at & 0xfff) / 4]; }
		if (at >= 0x170a0000ull + i * 0x10000ull && at < 0x170a1000ull + i * 0x10000ull) { CHECK(hw_cmu[0x305c / 4] & 2, "the DMA without its clock"); return &hw_dmas[i][(at & 0xfff) / 4]; }
	}
	CHECK(false, "a register of nobody's: %llx", (unsigned long long)at);
	return &phy[0];
}
static uint32_t host_reg_get(uint64_t at)
{
	struct bank *b = bank_at(at & ~0x1full);
	passes(100);
	if (b) {
		uint32_t v = b->dat;
		if ((at & 0x1f) == 0) return b->con;
		for (unsigned i = 0; i < BUSES; i++) for (unsigned w = 0; w < 2; w++) if ((w ? buses[i].sda_bank : buses[i].scl_bank) == b->at) {
			const unsigned pin = w ? buses[i].sda : buses[i].scl; const bool high = line(&buses[i], w, w && buses[i].pulls) && !(SCENE("held") && i == 1 && w);
			v = (v & ~(1u << pin)) | (uint32_t)high << pin;
		}
		return v;
	}
	return *reg_at(at, false);
}
static void host_reg_put(uint64_t at, uint32_t v)
{
	uint32_t *r; const uint32_t was = *(r = reg_at(at, true));
	CHECK(bank_at(at & ~0x1full) == NULL, "a pin bank written without the lock");
	passes(100);
	*r = v;
	if (at == 0x15860000ull + 0x2500) hw_pmu[0x2504 / 4] = SCENE("domain-dead") ? 0 : v & 1;
	if (at == 0x17210000ull && (v & 1) && SCENE("sysmmu-refuses")) *r = 0;
	for (unsigned i = 0; i < 3; i++) {
		if (r == &hw_links[i][1] && (v & 2)) memset(hw_links[i], 0, sizeof(hw_links[i]));
		if (r == &hw_links[i][5] || r == &hw_links[i][7] || r == &hw_dmas[i][0x408 / 4]) *r = was & ~v;
		if (r == &hw_dmas[i][0] ) {
			const bool on = (v & 3) == 3;
			if (on && !dma_running) { CHECK(hw_sysmmu[0] == 5, "the DMA begins before the SysMMU translates"); pointer = SCENE("other-slot") ? 1 : 0; dma_frames = 0; }
			dma_running = on;
			hw_dmas[i][0x90 / 4] = on || SCENE("dma-stuck") ? (hw_dmas[i][0x90 / 4] | 1) : 0;
		}
		if (r == &hw_dmas[i][0x414 / 4] && (v & 1)) hw_dmas[i][0x408 / 4] |= 1u << 16;
	}
}

/* ---- frames ---- */
static uint32_t frame_lines_of[4096], frame_gain_of[4096], frame_len_of[4096]; static uint64_t frame_end_of[4096]; static uint32_t last_whole, being_written_slot;
static void frame_edges(void)
{
	for (unsigned i = 1; i < B2L_CAM_COUNT; i++) {
		struct sensor *x = &sensors[i]; const unsigned l = x->s->link; uint32_t *dma = hw_dmas[l];
		static uint64_t end[B2L_CAM_COUNT];
		while (x->streams && sensor_alive(x)) {
			if (end[i] == 0 && now >= x->began) {           /* a frame's readout begins */
				x->reading = x->exposing; x->exposing = x->next; x->frames++;    /* the new length holds as the new exposure is made, a frame before it is read */
				end[i] = x->began + period(x, x->exposing.frame) * 7 / 10;
				if (dma_running && (hw_links[l][1] & 1) && domain_on()) {
					dma[0x408 / 4] |= 1u << 4;
					if (dma_frames > 0) pointer = (pointer + 1) % 4;
					being_written_slot = pointer; dma[0x90 / 4] = 1 | pointer << 2;
				}
				continue;
			}
			if (end[i] != 0 && now >= end[i]) {
				if (dma_running && (hw_links[l][1] & 1) && domain_on() && !SCENE("no-frames")) {
					const uint32_t n = ++dma_frames, address = dma[(0x10 + 4 * (SCENE("other-slot") ? (pointer + 3) % 4 : pointer)) / 4], bytes = x->s->width * 2u * x->s->height;
					struct block *m = NULL; uint32_t at = 0;
					CHECK((dma[0xa4 / 4] & 0x3fff) == x->s->width && (hw_links[l][0x44 / 4] == ((uint32_t)x->s->height << 16 | x->s->width)) && (hw_links[l][0x40 / 4] & 0x3fff) == (1u << 12 | 0x2b << 2),
					    "the picture's size told to the link and the DMA");
					CHECK((dma[0] >> 2 & 15) == 0 && (dma[0xb0 / 4] & 15) == 15 && hw_sysreg[(0x40c + 4 * l) / 4] == 0 && (hw_links[l][0x704 / 4] & 0x1f) == 0x1f, "the DMA's slots");
					CHECK((hw_cmu_top[0x1094 / 4] & 3) == 0 && (hw_cmu_top[0x1884 / 4] & 15) == 0, "the bus slower than a frame needs");
					for (uint32_t page = 0; page < bytes; page += 4096) {
						struct block *t = NULL; uint32_t to = 0; const uint32_t va = address + page;
						const uint32_t *l1 = (const uint32_t *)(const void *)behind_pa(((uint64_t)hw_sysmmu[3] << 12) + (va >> 20) * 4, &t, &to);
						const uint32_t *l2 = l1 && (*l1 & 3) == 1 ? (const uint32_t *)(const void *)behind_pa(((uint64_t)(*l1 & ~3u) << 4) + (va >> 12 & 255) * 4, &t, &to) : NULL;
						if (!l2 || (*l2 & 3) != 2 || !behind_pa((uint64_t)(*l2 & ~3u) << 4, &m, &at)) { hw_sysmmu[0x60 / 4] = 1; hw_sysmmu[0x70 / 4] = va; CHECK(false, "a frame's page %x is nowhere", va); break; }
						m->page[at / 4096].frame = n; m->page[at / 4096].offset = page;
					}
					frame_lines_of[n % 4096] = x->reading.lines; frame_gain_of[n % 4096] = x->reading.gain; frame_len_of[n % 4096] = x->reading.frame; frame_end_of[n % 4096] = end[i]; last_whole = n;
					dma[0x408 / 4] |= 1u << 8;
				}
				x->began += period(x, x->exposing.frame); end[i] = 0;
				continue;
			}
			break;
		}
		if (!x->streams) end[i] = 0;
	}
}
static struct call the_call; static uint64_t call_at; static bool in_call;
static void passes(uint64_t ns) { now += ns; frame_edges(); }

/* ---- the rest of the kernel ---- */
static int held; static bool lock_kept;
void lck_mtx_lock(int *l) { (void)l; CHECK(!held, "the lock taken twice"); held = 1; }
void lck_mtx_unlock(int *l) { (void)l; CHECK(held, "a lock not held let go"); held = 0; }
static int lck_mtx_try_lock(int *l) { (void)l; if (held || lock_kept) return 0; held = 1; return 1; }
static thread_call_t thread_call_allocate(void (*f)(void *, void *), void *p) { (void)p; the_call.run = f; return &the_call; }
static int thread_call_enter_delayed(thread_call_t c, uint64_t at) { (void)c; call_at = at; return 0; }
static void calls_run(void) { while (call_at != 0 && now >= call_at && !in_call) { call_at = 0; in_call = true; the_call.run(NULL, NULL); in_call = false; } }
static void idle(uint64_t ms) { for (uint64_t i = 0; i < ms; i += 10) { passes(10000000); calls_run(); } }
static ptrdiff_t moved_most;
static user_ssize_t uio_resid(const struct uio *u) { return u->left; }
static int uiomove(const char *p, int n, struct uio *u) { if (u->fails) return EFAULT; CHECK(n >= 0 && n <= u->left, "too much"); memcpy(u->to, p, (size_t)n); u->to += n; u->left -= n; if (n > moved_most) moved_most = n; passes((uint64_t)n / 8); return 0; }
static vm_offset_t ml_io_map(vm_offset_t pa, vm_size_t bytes) { CHECK((pa & 0xfff) == 0 && bytes <= 0x9000, "a map of %llx", (unsigned long long)pa); return pa; }
static const char *args[8]; static uint32_t arg_values[8]; static unsigned nargs;
int PE_parse_boot_argn(const char *name, void *value, int size) { CHECK(size == 4, "an argument's size"); for (unsigned i = 0; i < nargs; i++) if (!strcmp(args[i], name)) { memcpy(value, &arg_values[i], 4); return 1; } return 0; }
static void arg(const char *name, uint32_t value) { args[nargs] = name; arg_values[nargs++] = value; }
char version[] = "Darwin Kernel Version made up";
static void b2l_sha256(const void *p, size_t n, uint8_t out[32]) { uint32_t h = 2166136261u; for (size_t i = 0; i < n; i++) h = (h ^ ((const uint8_t *)p)[i]) * 16777619u; for (int i = 0; i < 32; i++) out[i] = (uint8_t)(h >> (i % 4 * 8)); }
struct k_vnode { int x; }; static struct k_vnode file_vnode, app_vnode;
static char files[B2L_CAM_COUNT][B2L_MFC_MARK_BYTES], history[64]; static unsigned nhistory, open_file; static bool file_there[B2L_CAM_COUNT];
vfs_context_t vfs_context_kernel(void) { return &file_vnode; }
int vnode_open(const char *path, int fmode, int cmode, int flags, vnode_t *vpp, vfs_context_t ctx)
{
	(void)cmode; (void)ctx; CHECK(flags == VNODE_LOOKUP_NOFOLLOW && !strncmp(path, "/usr/local/lib/.b2l-camera-", 27) && path[27] >= '1' && path[27] <= '4' && !path[28] && !open_file, "the file %s", path);
	open_file = (unsigned)(path[27] - '0');
	if (!file_there[open_file] && !(fmode & O_CREAT)) { open_file = 0; return 2; }
	file_there[open_file] = true; *vpp = &file_vnode; return 0;
}
int vnode_close(vnode_t vp, int flags, vfs_context_t ctx) { (void)vp; (void)flags; (void)ctx; open_file = 0; return 0; }
int vnode_isreg(vnode_t vp) { (void)vp; return 1; }
int vn_rdwr(enum uio_rw rw, vnode_t vp, caddr_t base, int len, long long offset, int seg, int ioflg, kauth_cred_t cred, int *resid, struct proc *p)
{
	(void)vp; (void)seg; (void)ioflg; (void)cred; (void)p; CHECK(offset == 0 && len == (int)B2L_MFC_MARK_BYTES && open_file, "the mark's bytes"); *resid = 0;
	if (rw == UIO_WRITE) { memcpy(files[open_file], base, (size_t)len); if (nhistory < 60) { history[nhistory++] = (char)('0' + open_file); history[nhistory++] = base[0]; } } else memcpy(base, files[open_file], (size_t)len);
	return 0;
}
int VNOP_IOCTL(vnode_t vp, u_long command, caddr_t data, int fflag, vfs_context_t ctx) { (void)vp; (void)data; (void)fflag; (void)ctx; CHECK(command == F_FULLFSYNC, "ioctl"); return 0; }
static const char *app_path = "/System/Library/Frameworks/x"; static unsigned vnodes_held;
static vnode_t proc_getexecutablevnode(struct proc *p) { (void)p; vnodes_held++; return &app_vnode; }
static int vnode_put(vnode_t vp) { (void)vp; vnodes_held--; return 0; }
static int vn_getpath(vnode_t vp, char *to, int *bytes) { (void)vp; *bytes = snprintf(to, (size_t)*bytes, "%s", app_path) + 1; return 0; }

#include "driver.h"

/* ---- a made-up set of tables: a patch, a global with a burst and a pause, a mode ---- */
static struct b2l_cam_slot *slot = (struct b2l_cam_slot *)(uintptr_t)&b2l_cam_slot_image;
static uint32_t *put_at;
static void three(uint32_t a, uint32_t b, uint32_t c) { *put_at++ = a; *put_at++ = b; *put_at++ = c; }
static uint32_t expect_told[B2L_CAM_COUNT];
static uint32_t told(uint32_t h, uint32_t reg, uint32_t value, uint32_t bytes) { h = (h ^ (reg << 4 | bytes)) * 16777619u; return (h ^ value) * 16777619u; }
static void fill_slot(void)
{
	static uint32_t data[8192]; struct b2l_cam_table *dir = (struct b2l_cam_table *)(void *)data; unsigned n = 0;
	put_at = data + 4 * 9;
	for (unsigned i = 1; i < B2L_CAM_COUNT; i++) for (unsigned kind = i == B2L_CAM_WIDE ? 0 : 1; kind < 3; kind++) {
		const struct b2l_cam_sensor *s = &b2l_cam_sensors[i]; uint32_t *from = put_at;
		if (kind < 2) {
			three(0x6028, 0x2000 + i, 2); three(0x602a, 0x1000 * (kind + 1), 2); three(0xf0000001, 0x6f12, 0);
			for (unsigned j = 0; j < 40; j++) three(0xf0000002, (j * 2654435761u) >> 16, 0);
			three(0x0136, 0x1a00, 2); three(0xf0000003, 5000, 0); three(0x0b04, 1, 1);
		} else { three(0x034c, s->width, 2); three(0x034e, s->height, 2); three(0x0340, i == B2L_CAM_ULTRA ? s->frame_lines / 2 : s->frame_lines, 2); three(0x0114, 3, 1); }
		dir[n++] = (struct b2l_cam_table){ i, kind, (uint32_t)((uint8_t *)from - (uint8_t *)data), (uint32_t)(put_at - from) };
		if (SCENE("no-tele-table") && i == B2L_CAM_TELE) n--;
	}
	slot->tables = n; slot->length = (uint32_t)((uint8_t *)put_at - (uint8_t *)data); memcpy(slot->data, data, slot->length);
	b2l_sha256(slot->data, slot->length, slot->sha256);
	for (unsigned i = 1; i < B2L_CAM_COUNT; i++) {
		const struct b2l_cam_sensor *s = &b2l_cam_sensors[i]; uint32_t h = 2166136261u;
		for (unsigned kind = i == B2L_CAM_WIDE ? 0 : 1; kind < 3; kind++) {
			const struct b2l_cam_write *w = kind == 2 ? s->before_mode : NULL;
			for (unsigned j = 0; w && j < B2L_CAM_WRITES_MOST && w[j].reg; j++) h = told(h, w[j].reg, w[j].value, w[j].bytes);
			if (kind < 2) { h = told(h, 0x6028, 0x2000 + i, 2); h = told(h, 0x602a, 0x1000 * (kind + 1), 2); h = (h ^ 80) * 16777619u; h = told(h, 0x0136, 0x1a00, 2); h = told(h, 0x0b04, 1, 1); }
			else { h = told(h, 0x034c, s->width, 2); h = told(h, 0x034e, s->height, 2); h = told(h, 0x0340, i == B2L_CAM_ULTRA ? s->frame_lines / 2 : s->frame_lines, 2); h = told(h, 0x0114, 3, 1); }
		}
		for (unsigned j = 0; j < B2L_CAM_WRITES_MOST && s->after_mode[j].reg; j++) h = told(h, s->after_mode[j].reg, s->after_mode[j].value, s->after_mode[j].bytes);
		expect_told[i] = h;
	}
}

/* ---- the phone before and after ---- */
static uint32_t top0[0x1000], cmu0[0x1000], pmu0[0xc00], sys0[0x400], dtop0[8]; static uint8_t pb03_0[16], pb02_0[64];
static void remember(void)
{
	memcpy(top0, hw_cmu_top, sizeof top0); memcpy(cmu0, hw_cmu, sizeof cmu0); memcpy(pmu0, hw_pmu, sizeof pmu0); memcpy(sys0, hw_sysreg, sizeof sys0); memcpy(dtop0, hw_dma_top, sizeof dtop0);
	memcpy(pb03_0, pb03, sizeof pb03); memcpy(pb02_0, pb02, sizeof pb02);
	for (unsigned i = 0; i < BANKS; i++) { banks[i].con0 = banks[i].con; banks[i].dat0 = banks[i].dat; }
}
static void as_before(const char *when)
{
	pmu0[0x2500 / 4] = hw_pmu[0x2500 / 4]; pmu0[0x2504 / 4] = hw_pmu[0x2504 / 4];        /* (the domain stays on) */
	sys0[0x500 / 4] = hw_sysreg[0x500 / 4];
	CHECK(!memcmp(top0, hw_cmu_top, sizeof top0), "%s: CMU_TOP is not as it was found", when);
	CHECK(!memcmp(cmu0, hw_cmu, sizeof cmu0), "%s: the domain's clocks are not as they were", when);
	CHECK(!memcmp(pmu0, hw_pmu, sizeof pmu0) && !memcmp(sys0, hw_sysreg, sizeof sys0) && !memcmp(dtop0, hw_dma_top, sizeof dtop0), "%s: PMU, SYSREG or the DMA's top", when);
	CHECK((hw_sysreg[0x500 / 4] & 7) == 0 || behind_the_domain == 0, "%s: a PHY out of reset", when);
	CHECK(!memcmp(pb03_0, pb03, sizeof pb03) && !memcmp(pb02_0, pb02, sizeof pb02), "%s: a supply is not as it was", when);
	CHECK(!dma_running && live <= 1 && !held, "%s: the DMA runs, or %u pieces of memory are left", when, live);
	for (unsigned i = 1; i < B2L_CAM_COUNT; i++) CHECK(!sensor_alive(&sensors[i]) && !(out_high((sensors[i].s->reset_block ? PERIC1 : PERIC0) + sensors[i].s->reset_bank, sensors[i].s->reset_pin)), "%s: camera %u is on", when, i);
	for (unsigned i = 0; i < BUSES; i++) CHECK(con_of(buses[i].scl_bank, buses[i].scl) != 1 && con_of(buses[i].sda_bank, buses[i].sda) != 1, "%s: bus %u is held", when, i);
	/* the pins that are not the cameras' */
	static const struct { uint64_t at; uint32_t mine; } own[] = { { PERIC0 + 0x80, 1u << 3 }, { PERIC0 + 0xc0, 3u << 5 }, { PERIC0 + 0xe0, 1u << 3 }, { PERIC1 + 0x80, 0xf0 }, { PERIC1 + 0xc0, 1 }, { PERIC1 + 0x00, 0xc0 }, { PERIC1 + 0x20, 0x0c }, { PERIC1 + 0x60, 0xff } };
	for (unsigned i = 0; i < sizeof own / sizeof own[0]; i++) {
		const struct bank *b = bank_at(own[i].at); uint32_t con = 0; for (unsigned pin = 0; pin < 8; pin++) con |= own[i].mine >> pin & 1 ? 15u << (4 * pin) : 0;
		CHECK(((b->con ^ b->con0) & ~con) == 0 && ((b->dat ^ b->dat0) & ~own[i].mine) == 0, "%s: another driver's pin in bank %llx", when, (unsigned long long)own[i].at);
	}
}

/* ---- the reader ---- */
static uint8_t picture[120 + 2880 * 1728]; static struct frame_header head; static uint32_t frame_seen, said_late; static bool steady;
static int look(size_t bytes)
{
	struct uio u = { (char *)picture, (long long)bytes, 0 }; const uint64_t from = now; memset(&head, 0, sizeof head);
	const int e = b2l_camera_read(&u); calls_run();
	CHECK(now - from < 4 * NSEC_PER_SEC, "a read of %llu ms", (unsigned long long)((now - from) / 1000000)); CHECK(!held, "the lock is kept");
	if (e == 0 && bytes >= 120) memcpy(&head, picture, sizeof head);
	return e;
}
static uint32_t px(uint32_t x, uint32_t y) { const uint8_t *g = picture + 120 + (size_t)y * head.stride + x / 4 * 5; return (uint32_t)g[x % 4] << 2 | (g[4] >> (2 * (x % 4)) & 3); }
/* a whole frame, and the frame is the newest there is, and it says the exposure it had */
static void whole_frame(uint32_t sensor, uint32_t given_as)
{
	const struct b2l_cam_sensor *s = &b2l_cam_sensors[sensor]; const size_t bytes = 120 + (size_t)s->width / 4 * 5 * s->height;
	const uint32_t before = last_whole;
	const int e = look(bytes); uint32_t n = 0;
	CHECK(e == 0, "a frame: error %d", e); if (e) return;
	CHECK(!memcmp(head.magic, "RWFRAME1", 8) && head.header_bytes == 120 && head.width == s->width && head.height == s->height && head.stride == s->width / 4u * 5 && head.format == 1 &&
	    head.bayer == 1 && head.black == 64 && head.sensor == given_as && head.line_ns == s->line_ns && head.margin == s->margin && head.frame_lines_min == s->frame_lines, "the frame's header");
	for (uint32_t k = before > 8 ? before - 8 : 1; k <= last_whole + 1 && !n; k++) if (px(0, 0) == value_of(k, 0) && px(1, 3) == value_of(k, 3 * s->width + 1)) n = k;
	CHECK(n != 0 && n + 1 >= last_whole && n > frame_seen, "the frame given is %u, the newest %u, the one before %u", n, last_whole, frame_seen);
	for (uint32_t y = 0; y < s->height; y += 97) for (uint32_t x = y % 13; x < s->width; x += 41) if (px(x, y) != value_of(n, y * s->width + x)) { CHECK(false, "frame %u at %u,%u", n, x, y); y = s->height; break; }
	CHECK(px(s->width - 1u, s->height - 1u) == value_of(n, (uint32_t)s->width * s->height - 1), "the frame's last pixel");
	/* the exposure it had, or, for one frame, the one before it: never a new one for a frame that had the old one, which would
	 * make iOS correct twice */
	bool right = head.exposure_lines == frame_lines_of[n % 4096] && head.gain == frame_gain_of[n % 4096] && head.frame_lines == frame_len_of[n % 4096];
	if (!right) right = n > 1 && head.exposure_lines == frame_lines_of[(n - 1) % 4096] && head.gain == frame_gain_of[(n - 1) % 4096] && ++said_late < 6;
	CHECK(right, "frame %u says %u lines, gain %u, of %u; it had %u, %u, %u", n, head.exposure_lines, head.gain, head.frame_lines, frame_lines_of[n % 4096], frame_gain_of[n % 4096], frame_len_of[n % 4096]);
	const long long off = (long long)head.time - (long long)frame_end_of[n % 4096], one = (long long)head.frame_lines * s->line_ns;
	CHECK(off > (steady ? -1000000 : -one) && off < (steady || SCENE("whole") ? 0 : one) + 3000000, "the frame's time is %lld us off", off / 1000);
	frame_seen = n;
}
static void sensor_right(uint32_t sensor)
{
	const struct sensor *x = &sensors[sensor];
	CHECK(x->held && x->told_first == expect_told[sensor], "camera %u was not told its tables whole and in order", sensor);
	CHECK(x->streams && sensor_alive(x), "camera %u does not run", sensor);
}
static unsigned marks_of(char which) { unsigned n = 0; for (unsigned i = 0; i < nhistory; i += 2) n += history[i] == which; return n; }

int main(int argc, char **argv)
{
	scene = argc > 1 ? argv[1] : "whole";
	for (unsigned i = 1; i < B2L_CAM_COUNT; i++) { sensors[i].s = &b2l_cam_sensors[i]; }
	for (unsigned i = 0; i < 3; i++) { lens_regs[i][0xf3] = 0x0e; lens_regs[i][0] = 60; }
	memcpy(pb03, (const uint8_t[16]){ 0x11, 0, 0, 0x1c, 0x20, 0x2c, 0x1a, 0x18, 0x28 }, 16);
	for (unsigned r = 0x20; r <= 0x2d; r++) pb02[r] = b2l_pb02_ldo_value((uint8_t)r) & 0x7f;
	pb02[0x0d] = 0x15; pb02[0x0e] = 0x50; pb02[0x2e] = 0x99;
	hw_pmu[0x1e04 / 4] = !SCENE("panel-off"); hw_pmu[0x2504 / 4] = hw_pmu[0x2500 / 4] = !SCENE("domain-off") && !SCENE("domain-dead") && !SCENE("monitor-refuses");
	hw_cmu_top[0x1094 / 4] = 3; hw_cmu_top[0x1884 / 4] = 15; hw_cmu_top[0x20a0 / 4] = 0x100000; hw_cmu_top[0x1010 / 4] = 1; hw_cmu_top[0x180c / 4] = 7; hw_cmu_top[0x3008 / 4] = 4; hw_cmu_top[0x2028 / 4] = 0x8000;
	hw_cmu[0x100 / 4] = 0x10; hw_cmu[0x304c / 4] = 1; hw_cmu[0x3054 / 4] = 1; hw_sysreg[0x40c / 4] = 2; hw_sysreg[0x414 / 4] = 2; hw_dma_top[0] = 0xf5; hw_dma_top[2] = 1; hw_dma_top[3] = 0xf1230123; hw_dma_top[4] = 0x1f; hw_sysmmu[0x34 / 4] = 0x70600000;
	for (unsigned i = 0; i < BUSES; i++) { buses[i].last_scl = line(&buses[i], 0, false); buses[i].last_sda = line(&buses[i], 1, false); }
	remember();
	if (!SCENE("empty")) fill_slot();
	if (SCENE("damaged")) slot->data[slot->length / 2] ^= 1;
	if (SCENE("off")) arg("b2l_camera", 0);
	if (SCENE("ultra")) { arg("b2l_camera_rear", B2L_CAM_ULTRA); }
	if (SCENE("tried-once") || SCENE("tried-twice")) {
		uint8_t d[32]; b2l_sha256(version, strlen(version), d); b2l_mfc_mark_make(files[1], SCENE("tried-once") ? 'S' : 'T', d); file_there[1] = true;
	}
	if (SCENE("other-kernel")) { const uint8_t d[32] = { 1, 2, 3 }; b2l_mfc_mark_make(files[1], 'T', d); file_there[1] = true; }
	if (SCENE("rail-on")) { pb03[5] = 0xac; remember(); }
	if (SCENE("rail-other")) { pb03[5] = 0xb0; remember(); }

	b2l_camera_init();
	CHECK(nblocks == 0 && behind_the_domain == 0, "hardware or memory at the start");
	if (SCENE("empty") || SCENE("damaged") || SCENE("off")) {
		CHECK(look(sizeof picture) == ENODEV && b2l_camera_command(3, 2, 0, 0) == ENODEV && b2l_camera_open(NULL) == 0, "no camera is not said");
		b2l_camera_close(); b2l_camera_quiesce();
		CHECK(nblocks == 0 && nhistory == 0 && behind_the_domain == 0, "something was touched");
		goto end;
	}
	/* the first 45 seconds: asked, and told to come back */
	CHECK(b2l_camera_open(NULL) == 0, "iOS refused");
	app_path = "/private/var/containers/Bundle/Application/X/Y.app/Y"; CHECK(b2l_camera_open(NULL) == EPERM && vnodes_held == 0, "an app has the camera without asking"); app_path = "/usr/libexec/x";
	{
		unsigned answers = 0;
		while (now < 47900ull * NSEC_PER_MSEC) { CHECK(look(120) == EAGAIN, "a frame while iOS starts"); answers++; }
		CHECK(answers < 600, "%u answers: the reader does not sleep", answers); passes(200 * NSEC_PER_MSEC);
	}
	CHECK(nblocks == 0 && nhistory == 0 && behind_the_domain == 0, "something was touched while iOS starts");
	CHECK(look(100) == EINVAL, "a buffer smaller than the header");

	if (SCENE("whole") || SCENE("domain-off") || SCENE("rail-on") || SCENE("tried-once") || SCENE("other-kernel") || SCENE("other-slot") || SCENE("no-lens")) {
		CHECK(look(120) == 0 && head.width == 2016 && head.lenses == 0x16, "the first header (lenses %x)", head.lenses);
		sensor_right(B2L_CAM_WIDE);
		frame_seen = 0;
		for (unsigned i = 0; i < 12; i++) whole_frame(B2L_CAM_WIDE, B2L_CAM_WIDE);
		CHECK(head.focus == (SCENE("no-lens") ? 0xffffffffu : 240), "the lens at %u", head.focus);
		if (SCENE("no-lens")) { CHECK(b2l_camera_command(4, 300, 0, 0) == ENXIO, "a lens that is not there moves"); }
		/* the exposure: into the frame it changes, not before; held to what the sensor can do */
		CHECK(b2l_camera_command(1, 5000, 64, 0) == 0, "the exposure");
		for (unsigned i = 0; i < 6; i++) whole_frame(B2L_CAM_WIDE, B2L_CAM_WIDE);
		CHECK(head.exposure_lines == 5000 && head.gain == 64, "the exposure asked for never comes");
		CHECK(b2l_camera_command(1, 60000, 9999, 0) == 0, "a long exposure");
		for (unsigned i = 0; i < 6; i++) whole_frame(B2L_CAM_WIDE, B2L_CAM_WIDE);
		CHECK(head.exposure_lines == 60000 && head.gain == 512 && head.frame_lines == 60048, "a long exposure: %u, %u, %u", head.exposure_lines, head.gain, head.frame_lines);
		CHECK(b2l_camera_command(1, 8000, 100, 0) == 0, "back");
		for (unsigned i = 0; i < 6; i++) whole_frame(B2L_CAM_WIDE, B2L_CAM_WIDE);
		if (!SCENE("no-lens")) {
			CHECK(b2l_camera_command(4, 288, 0, 0) == 0 && b2l_camera_command(4, 5000, 0, 0) == EINVAL, "the lens"); whole_frame(1, 1);
			CHECK(head.focus == 288 && lens_regs[0][0] == 72 && lens_regs[0][2] == 0, "the lens at %u", head.focus);
		}
		CHECK(b2l_camera_command(2, 0, 0, 0) == ENOTSUP, "a kept picture");
		{ const uint64_t from = now; const uint32_t n = frame_seen; steady = true; for (unsigned i = 0; i < 30; i++) whole_frame(1, 1); steady = false; CHECK(frame_seen - n == 30 && now - from < 30 * 34000000ull, "30 frames in %llu ms, %u passed over", (unsigned long long)((now - from) / 1000000), frame_seen - n - 30); }
		/* a slow reader: the newest frame each time, never one that is being written */
		if (!SCENE("whole")) for (unsigned i = 0; i < 6; i++) { idle(70 + 13 * i); whole_frame(1, 1); }
		{ struct uio u = { (char *)picture, 120 + 2520 * 10 + 7, 0 }; CHECK(b2l_camera_read(&u) == 0 && u.left == 0, "a short buffer"); }
		{ struct uio u = { (char *)picture, 1000, 1 }; CHECK(b2l_camera_read(&u) == EFAULT && !held, "a bad buffer"); }
		const unsigned jumps = lens_jumps, moves = lens_moves;
		b2l_camera_close(); as_before("closed");
		CHECK(nhistory == 4 && history[0] == '1' && history[1] == (SCENE("tried-once") ? 'T' : 'S') && history[2] == '1' && history[3] == 'D', "the marks %s", history);
		CHECK(SCENE("no-lens") || (lens_regs[0][0] == 0 && lens_regs[0][2] == 0x20), "the lens is not at rest");
		CHECK(lens_jumps == jumps && (lens_moves > moves + 3 || SCENE("no-lens")), "the lens is thrown to its rest: it knocks");
		CHECK(monitor_calls == (SCENE("domain-off") ? 1u : 0u), "the monitor's calls");
		/* again: the exposure where it was, and no new mark */
		CHECK(look(120) == 0 && head.exposure_lines == 8000 && head.gain == 100, "the second time: %u lines, gain %u", head.exposure_lines, head.gain);
		frame_seen = 0; whole_frame(1, 1);
		idle(9000); as_before("nobody reads"); CHECK(said("nobody reads it") && nhistory == 4, "it stays on with nobody there");
		CHECK(look(120) == 0, "it does not come back"); b2l_camera_close(); as_before("closed again");
	} else if (SCENE("front") || SCENE("tele") || SCENE("ultra")) {
		const uint32_t which = SCENE("front") ? B2L_CAM_FRONT : SCENE("tele") ? B2L_CAM_TELE : B2L_CAM_ULTRA, as = SCENE("ultra") ? B2L_CAM_WIDE : which;
		CHECK(b2l_camera_command(3, as, 0, 0) == 0 && behind_the_domain == 0, "the sensor's choice");
		CHECK(look(120) == 0 && head.sensor == as && head.width == b2l_cam_sensors[which].width, "camera %u's first header", which); sensor_right(which); frame_seen = 0;
		for (unsigned i = 0; i < 8; i++) whole_frame(which, as);
		CHECK(b2l_camera_command(1, 700, 3000, 0) == 0, "its exposure"); for (unsigned i = 0; i < 6; i++) whole_frame(which, as);
		CHECK(head.exposure_lines == 700 && head.gain == (SCENE("front") ? 0x7c0 : 0x200) && head.gain_max == head.gain, "its most gain %u", head.gain);
		CHECK((head.focus != 0xffffffffu) == !SCENE("ultra"), "its lens");
		CHECK(!SCENE("ultra") || (head.lenses == 0x1e), "the lenses %x", head.lenses);
		b2l_camera_close(); as_before("closed");
	} else if (SCENE("switch")) {
		for (unsigned round = 0; round < 3; round++) for (unsigned k = 0; k < 3; k++) {
			static const uint32_t order[3] = { B2L_CAM_WIDE, B2L_CAM_TELE, B2L_CAM_FRONT }; unsigned on = 0;
			CHECK(b2l_camera_command(3, order[k], ~0u, 0) == 0 && look(120) == 0 && head.sensor == order[k], "to camera %u", order[k]); frame_seen = 0; whole_frame(order[k], order[k]);
			for (unsigned i = 1; i < B2L_CAM_COUNT; i++) on += sensor_alive(&sensors[i]);
			CHECK(on == 1, "%u cameras on", on);
		}
		CHECK(b2l_camera_command(3, 9, 0, 0) == 0 && look(120) == EIO && b2l_camera_command(3, B2L_CAM_ULTRA, 0, 0) == 0 && look(120) == EIO, "a camera there is not");
		b2l_camera_close(); as_before("closed"); CHECK(live == 1, "memory: %u pieces", live);
		CHECK(look(120) == 0 && head.sensor == B2L_CAM_WIDE, "the next program does not begin with the wide camera"); b2l_camera_close();
	} else if (SCENE("absent") || SCENE("wrong-id") || SCENE("held") || SCENE("rail-other") || SCENE("rail-fails") || SCENE("sysmmu-refuses") || SCENE("no-frames") || SCENE("domain-dead") || SCENE("monitor-refuses") || SCENE("no-memory")) {
		for (unsigned i = 0; i < 6; i++) { CHECK(look(120) == EIO, "a frame from nowhere"); as_before("after a failure"); }
		CHECK(marks_of('1') == 2 && history[nhistory - 1] == 'D', "the marks %s", history);
		CHECK(said("it has failed, not again in this boot"), "tried without end");
		CHECK(!SCENE("sysmmu-refuses") || dma_frames == 0, "frames without a SysMMU");
		b2l_camera_close(); as_before("closed");
		if (SCENE("absent")) { CHECK(b2l_camera_command(3, B2L_CAM_FRONT, 0, 0) == 0 && look(120) == 0 && head.lenses == 0x14, "the front camera pays for the wide one (%x)", head.lenses); b2l_camera_close(); as_before("the front one closed"); }
	} else if (SCENE("panel-off") || SCENE("no-chip")) {
		for (unsigned i = 0; i < 6; i++) CHECK(look(120) == EIO, "a frame");
		as_before("nothing begun"); CHECK(behind_the_domain == 0 && nhistory == 0 && nblocks == 0, "something was touched");
		if (SCENE("panel-off")) { hw_pmu[0x1e04 / 4] = 1; pmu0[0x1e04 / 4] = 1; CHECK(look(120) == 0, "not when the panel is back"); b2l_camera_close(); as_before("closed"); }
	} else if (SCENE("tele-dies") || SCENE("no-tele-table")) {
		CHECK(look(120) == 0 && head.lenses == 0x16, "lenses %x", head.lenses);
		CHECK(b2l_camera_command(3, B2L_CAM_TELE, 0, 0) == 0 && look(120) == EIO, "a telephoto that is dead"); as_before("the telephoto failed");
		CHECK(b2l_camera_command(3, B2L_CAM_WIDE, 0, 0) == 0 && look(120) == 0 && head.lenses == 0x06, "the wide camera after it: %x", head.lenses);
		b2l_camera_close(); as_before("closed");
	} else if (SCENE("tried-twice")) {
		CHECK(look(120) == EIO && nhistory == 0 && behind_the_domain == 0 && nblocks == 0, "a third try"); as_before("not tried");
		CHECK(b2l_camera_command(3, B2L_CAM_FRONT, 0, 0) == 0 && look(120) == 0 && head.lenses == 0x14, "the front camera pays for the wide one's"); b2l_camera_close(); as_before("closed");
	} else if (SCENE("dma-stuck")) {
		CHECK(look(120) == 0, "a frame"); b2l_camera_close();
		CHECK(live == 2 && hw_sysmmu[0] == 3, "a DMA at work, and its memory given back"); CHECK(!memcmp(pb03_0, pb03, sizeof pb03), "a supply");
		CHECK(look(120) == EIO && said("no camera until the next boot"), "started again over a DMA that is at work"); b2l_camera_close();
	} else if (SCENE("goes-off")) {
		CHECK(look(120) == 0, "a frame"); phone_going_off = true; const unsigned marks = nhistory; const uint64_t from = now;
		b2l_camera_quiesce(); CHECK(now - from < 600 * NSEC_PER_MSEC && nhistory == marks, "%llu ms", (unsigned long long)((now - from) / 1000000));
		pmu0[0x2500 / 4] = 1; CHECK(!memcmp(pb03_0, pb03, sizeof pb03) && !memcmp(pb02_0, pb02, sizeof pb02) && !dma_running, "a camera on in a phone that is off");
		CHECK(look(120) == EIO, "switched on again");
	} else if (SCENE("goes-off-busy")) {
		CHECK(look(120) == 0, "a frame"); lock_kept = true; const uint64_t from = now; b2l_camera_quiesce(); CHECK(now - from < 300 * NSEC_PER_MSEC, "the phone waits for a camera"); lock_kept = false;
	} else CHECK(false, "no scene %s", scene);
end:
	CHECK(checks > 10, "nothing was checked");
	if (wrong) printf("%s", lines);
	printf("%s: %u checks, %u wrong\n", scene, checks, wrong);
	return wrong != 0;
}
