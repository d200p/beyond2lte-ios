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
/* a sysctl's handler, called as sysctlbyname() would have it called */
#define SYSCTL_HANDLER_ARGS (int *oidp, void *arg1, int arg2, int *req)
#define SYSCTL_OUT(req, value, bytes) ((void)oidp, (void)arg1, (void)arg2, *(req) = *(value), (bytes) == 4 ? 0 : EINVAL)
#define SYSCTL_PROC(parent, number, name, access, a, b, handler, kind, text) static int sysctl_##name(void) { int v = -1; return handler(0, 0, 0, &v) == 0 ? v : -1; }
static void uio_setresid(struct uio *u, long long left) { u->left = left; }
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
static uint64_t off_at; static void (*goes_off)(void);  /* another processor begins to switch the phone off then */
/* XNU's puts the thread to sleep where the processor's idle latency is not known: a microsecond was eighteen on the phone */
static void delay(int us) { CHECK(us >= 0 && us <= 1000, "awake for %d us at a time", us); passes((uint64_t)us * 1000 + 17000); }
static uint64_t nap;
/* iOS lets a sleeper lie for an eighth longer, a millisecond at most, to wake several at once */
static int assert_wait_timeout(event_t e, int how, uint32_t n, uint32_t scale)
{
	(void)e; (void)how; nap = (uint64_t)n * scale;
	if (SCENE("slack")) nap += nap / 8 < 1000000 ? nap / 8 : 1000000;
	return 0;
}
static int thread_block(int c)
{
	(void)c; CHECK(!phone_going_off, "asleep while the phone goes off");
	while (nap > 1000000 && !phone_going_off) { passes(1000000); nap -= 1000000; }  /* that other processor wakes who sleeps */
	if (!phone_going_off) passes(nap);
	return 0;
}
static int thread_wakeup(event_t e) { (void)e; return 0; }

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
static bool base_on(void) { return (pb02[0x0b] & 0xc0) == 0xc0 && pb02[0x0c] == 0x90; }
static unsigned base_writes;
static bool rail_is(unsigned rail)
{
	/* the S2MPB03's outputs of 1.0 to 1.1 V are made from the other chip's BUCK1 */
	if (rail < B2L_CAM_RAILS && !b2l_cam_rails[rail].chip && (rail == B2L_CAM_RAIL_CORE || rail == B2L_CAM_RAIL_LINK || rail == B2L_CAM_RAIL_KEEP) && !base_on()) return false;
	if (rail == B2L_CAM_RAIL_BUCK) return (pb02[0x0d] & 0xc0) == 0xc0 && pb02[0x0e] == 0x90;
	return (b2l_cam_rails[rail].chip ? pb02 : pb03)[b2l_cam_rails[rail].reg] == b2l_cam_rails[rail].value;
}
static int b2l_s2mpb02_read(uint8_t reg, uint8_t *value)
{
	passes(300000);
	if (SCENE("no-chip") || !b2l_pb02_camera_reads(reg)) return 5;
	*value = pb02[reg]; return 0;
}
static unsigned refused;
static int b2l_s2mpb02_write(uint8_t reg, uint8_t value)
{
	uint8_t ctrl = 0, volts = 0;
	passes(500000);
	const bool buck = b2l_pb02_buck_of(reg, &ctrl, &volts), may = b2l_pb02_camera_may(reg, value, buck ? pb02[ctrl] : 0, buck ? pb02[volts] : 0);
	CHECK(may, "the S2MPB02's register %x gets %x", reg, value);
	if (!may) return 6;
	if (reg == 0x0b || reg == 0x0c || reg == 0x0f) base_writes++;
	if (SCENE("base-fails") && reg == 0x0b) return 5;
	if (SCENE("rail-fails") && reg == 0x2b && (value & 0x80)) return 5;
	if (SCENE("rail-late") && reg == 0x2b && !(value & 0x80) && now < 60 * NSEC_PER_SEC && refused++ < 2) return 5;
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
	{ PERIC1 + 0xe0, 0x22002222, 0xcf, 0, 0 }, { CMGP + 0x3a0, 0, 1, 0, 0 },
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
	uint32_t burst, window;                 /* words of a burst that is under way, however many messages it takes; a hash of all of them */
	uint32_t told, told_first; bool held;   /* a hash of every register written since it was reset, in order; the same before its first exposure */
	bool streams; uint64_t began;           /* frame n begins at `began', plus the lengths of those before */
	struct { uint32_t lines, gain, frame; } next, exposing, reading;
	uint32_t frames;
};
static struct sensor sensors[B2L_CAM_COUNT];
static struct b2l_cam_sensor whole_of[B2L_CAM_COUNT];   /* each as it is with every pixel read: which of the two it is, its registers say */
static uint8_t lens_regs[3][256];
static unsigned lens_moves, lens_jumps, hard_messages, rom_reads, rom_bytes[2], white_bytes[4];
struct device {
	uint8_t address; int kind, n;           /* kind 0: a sensor, 1: a lens motor (0 wide, 1 front, 2 telephoto), 2: the S2MPB03, 3: the iris's processor */
};
struct bus {
	uint64_t scl_bank, sda_bank; unsigned scl, sda; int pullup;      /* the rail its resistors are on; -1: always */
	struct device d[3]; unsigned devices;
	/* the slaves' side */
	bool last_scl, last_sda, active, read, pulls, addressed; int bit; uint8_t byte; const struct device *to; unsigned nth; uint8_t first[2];
	unsigned messages; uint64_t clock_moved, began;
};
static struct bus buses[] = {
	{ .scl_bank = CMGP + 0xc0, .sda_bank = CMGP + 0xe0, .scl = 0, .sda = 0, .pullup = -1, .d = { { 0x56, 2, 0 } }, .devices = 1 },
	{ .scl_bank = PERIC1 + 0x60, .sda_bank = PERIC1 + 0x60, .scl = 0, .sda = 1, .pullup = B2L_CAM_RAIL_IO, .d = { { 0x10, 0, B2L_CAM_WIDE } }, .devices = 1 },
	{ .scl_bank = PERIC1 + 0x60, .sda_bank = PERIC1 + 0x60, .scl = 2, .sda = 3, .pullup = B2L_CAM_RAIL_ULTRA_IO, .d = { { 0x2d, 0, B2L_CAM_ULTRA }, { 0x51, 4, 1 } }, .devices = 2 },
	{ .scl_bank = PERIC1 + 0x60, .sda_bank = PERIC1 + 0x60, .scl = 4, .sda = 5, .pullup = B2L_CAM_RAIL_FRONT_IO, .d = { { 0x10, 0, B2L_CAM_FRONT } }, .devices = 1 },
	{ .scl_bank = PERIC1 + 0x60, .sda_bank = PERIC1 + 0x60, .scl = 6, .sda = 7, .pullup = B2L_CAM_RAIL_IO, .d = { { 0x0c, 1, 0 }, { 0x0f, 1, 2 }, { 0x50, 4, 0 } }, .devices = 3 },
	{ .scl_bank = PERIC1 + 0x00, .sda_bank = PERIC1 + 0x00, .scl = 6, .sda = 7, .pullup = B2L_CAM_RAIL_IO, .d = { { 0x2d, 0, B2L_CAM_TELE } }, .devices = 1 },
	{ .scl_bank = PERIC1 + 0x20, .sda_bank = PERIC1 + 0x20, .scl = 2, .sda = 3, .pullup = B2L_CAM_RAIL_FRONT_IO, .d = { { 0x0c, 1, 1 }, { 0x51, 4, 2 } }, .devices = 2 },
	{ .scl_bank = PERIC1 + 0xe0, .sda_bank = PERIC1 + 0xe0, .scl = 4, .sda = 5, .pullup = B2L_CAM_RAIL_IRIS_CORE, .d = { { 0x51, 3, 0 } }, .devices = 1 },
};
/* the processor that moves the iris: 20 ms after its reset it answers and is ready; told to go it is busy for 15 */
static struct { bool out; uint64_t since, busy_until; uint8_t at, where; unsigned moves, looks; uint32_t hall; } iris;
/* round 168: the same processor holds the lens: what it was told, and the bytes of the module's memory it has to be told */
static struct { uint8_t reg[0x600]; bool on, asleep; unsigned begun, tests; uint64_t test_until; } grip;
static const uint8_t steady_gains[8] = { 0x71, 0x3d, 0x8a, 0x3f, 0x5c, 0x8f, 0x82, 0xbf }, steady_shifts[8] = { 0x10, 0x01, 0xf0, 0xfe, 9, 9, 9, 9 };
static unsigned steady_bytes;
static bool iris_ready(void) { return iris.out && now - iris.since >= 20000000 && !SCENE("iris-gone") && !SCENE("iris-dead"); }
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
static bool absent;
static bool device_there(const struct device *d)
{
	static const uint8_t lens_rail[3] = { B2L_CAM_RAIL_WIDE_LENS, B2L_CAM_RAIL_FRONT_LENS, B2L_CAM_RAIL_TELE_LENS };
	if (d->kind == 2) return true;
	if (d->kind == 4) return !SCENE("no-rom");
	if (d->kind == 3) return iris_ready();
	if (d->kind == 1) return rail_is(lens_rail[d->n]) && !SCENE("no-lens");
	return sensor_alive(&sensors[d->n]) && !((SCENE("absent") || absent) && d->n == B2L_CAM_WIDE) && !(SCENE("tele-dies") && d->n == B2L_CAM_TELE);
}
/* (a sensor's clock is not the phone's: here it runs half a percent fast) */
static uint64_t period(const struct sensor *x, uint32_t frame) { return (uint64_t)frame * x->s->line_ns / 1000 * (SCENE("fast-beat") ? 995 : 1000); }
static void sensor_written(struct sensor *x, uint16_t reg, uint16_t value, unsigned bytes)
{
	if (x->burst) { x->told = (x->told ^ x->burst) * 16777619u; x->burst = 0; }
	if (reg == 0x0104 && value == 1 && !x->held) { x->held = true; x->told_first = x->told; }
	x->told = (x->told ^ (uint32_t)(reg << 4 | bytes)) * 16777619u; x->told = (x->told ^ value) * 16777619u;
	if (reg == 0x034c && x == &sensors[B2L_CAM_TELE]) { static const uint8_t window[8] = { 0, 100, 0, 60, 0x10, 0x23, 0x0c, 0x0b }; memcpy(x->reg + 0x344, window, 8); }   /* (its table has them) */
	if (reg == 0x034c) { const ptrdiff_t i = x - sensors; CHECK(!x->streams, "a mode told to camera %d while it streams", (int)i); x->s = value == whole_of[i].width ? &whole_of[i] : &b2l_cam_sensors[i]; }
	if (reg == 0x0100) {
		const bool on = x->reg[0x0100] == 1 && !(SCENE("all-fails") && x->s->width == whole_of[x - sensors].width);
		if (on && !x->streams) { x->exposing = x->reading = x->next; x->began = now + 5000000 + (uint64_t)x->next.frame * x->s->line_ns; x->frames = 0; }
		x->streams = on;
		/* (round 155: the wide one's table of every pixel turns on a second exposure for some of them) */
		CHECK(!on || (x->reg[0x021e] | x->reg[0x021f]) == 0, "some of camera %d's pixels have an exposure of their own", (int)(x - sensors));
	}
	if (reg == 0x0104 && value == 0) {
		x->next.frame = (uint32_t)(x->reg[0x340] << 8 | x->reg[0x341]);
		x->next.lines = (uint32_t)(x->reg[0x202] << 8 | x->reg[0x203]);
		x->next.gain = (uint32_t)(x->reg[0x204] << 8 | x->reg[0x205]);
	}
}
static const int shade_n[B2L_CAM_SHADES] = { 0, 0, 0, 1, 2 };   /* which module's memory each is in */
static unsigned shade_reads; static bool shades_from;           /* no lens's shade is read while a picture is waited for */
static uint8_t shade_byte(uint32_t at) { return (uint8_t)(at * 2654435761u >> 24); }
static uint32_t shade_sum(unsigned k)
{
	static uint32_t sums[B2L_CAM_SHADES]; static uint8_t t[0x3300];
	if (!sums[k]) { for (uint32_t i = 0; i < b2l_cam_shades[k].bytes; i++) t[i] = shade_byte(b2l_cam_shades[k].from + i); sums[k] = b2l_cam_sum(t, b2l_cam_shades[k].bytes); }
	return sums[k];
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
	if (d->kind == 4) {
		/* the module's memory: two bytes of address, then as many as are read; the rest of it is nobody's business */
		static const uint32_t written[2][4] = { { 194, 229, 0xffffffff, 391 }, { 280, 343, 0xffffffff, 0xffffffff } };
		static const struct { uint32_t from; int n; uint16_t level[4]; } white[4] = { { 0x7474, 0, { 380, 794, 796, 457 } }, { 0x1a4c, 2, { 375, 776, 771, 468 } }, { 0x2224, 1, { 378, 778, 777, 375 } }, { 0xae84, 0, { 356, 773, 777, 382 } } };
		const uint32_t at = (uint32_t)(b->first[0] << 8 | b->first[1]) + rom_reads++;
		/* round 171: the module its tables were made with, the telephoto's middle, the lenses' shades with their sums */
		static const struct { uint32_t from; int n; uint16_t level[4]; } master[4] = { { 0x7450, 0, { 390, 800, 800, 470 } }, { 0x1a40, 2, { 375, 776, 771, 468 } }, { 0x2200, 1, { 378, 778, 777, 375 } }, { 0xae60, 0, { 400, 800, 800, 400 } } };
		for (unsigned k = 0; k < 4; k++) if (at - master[k].from < 8 && master[k].n == d->n) return SCENE("bad-rom") ? 0xff : (uint8_t)(master[k].level[(at - master[k].from) / 2] >> (8 * (at - master[k].from & 1)));
		if (d->n == 0 && at - 0xb696u < 2) return SCENE("bad-rom") ? 0xff : SCENE("tele") ? (at & 1 ? 9 : 7) : 0;
		for (unsigned k = 0; k < B2L_CAM_SHADES; k++) if (shade_n[k] == d->n && (at - b2l_cam_shades[k].from < b2l_cam_shades[k].bytes || at - b2l_cam_shades[k].sum_at < 4u) && shades_from) {
			if (at - b2l_cam_shades[k].from < b2l_cam_shades[k].bytes) { shade_reads++; return shade_byte(at); }
			return (uint8_t)((shade_sum(k) ^ (SCENE("bad-rom") ? 1 : 0)) >> (8 * (at - b2l_cam_shades[k].sum_at)));
		}
		for (unsigned k = 0; k < 4; k++) if (at - white[k].from < 8 && white[k].n == d->n) {
			CHECK(++white_bytes[k] <= (SCENE("bad-rom") ? 24 : 8), "the module's white read again");
			return SCENE("bad-rom") ? 0xff : (uint8_t)(white[k].level[(at - white[k].from) / 2] >> (8 * (at - white[k].from & 1)));
		}
		CHECK(d->n == 0, "the module's memory read at %x", at);
		if (at - 0x7550u < 8 || at - 0xb625u < 8) {
			CHECK(++steady_bytes <= (SCENE("bad-rom") ? 48 : 16), "what the lens is held by read again");
			return SCENE("bad-rom") ? 0xff : at < 0x8000 ? steady_gains[at - 0x7550] : steady_shifts[at - 0xb625];
		}
		const unsigned tele = at >= 0xae34, i = at - (tele ? 0xae34 : 0x7424);
		CHECK(i < 16, "the module's memory read at %x", at); CHECK(++rom_bytes[tele] <= (SCENE("bad-rom") ? 48 : 16), "the module's memory read again");
		return SCENE("bad-rom") ? 0xff : (uint8_t)(written[tele][i / 4] >> (8 * (i % 4)));
	}
	if (d->kind == 3) {
		const unsigned at = (unsigned)(b->first[0] << 8 | b->first[1]);
		if (at == 0x50) { CHECK(grip.tests == 1, "a test nobody began"); return SCENE("steady-mute") || now < grip.test_until; }
		if (at == 0x51) return SCENE("steady-loose");
		if (at == 0xe4) { static const uint8_t seen[8] = { 0, 0, 0, 0, 7, 0, 0xf4, 0xff }; return seen[rom_reads++ & 7]; }
		CHECK(b->first[0] == 0 && (b->first[1] == 0x01 || b->first[1] == 0x61 || (iris.looks && (b->first[1] == 0x2c || b->first[1] == 0x2d))), "the iris's register %02x%02x read", b->first[0], b->first[1]);
		if (b->first[1] >= 0x2c && b->first[1] <= 0x2d) return (uint8_t)(iris.hall >> (b->first[1] == 0x2d ? 8 : 0));
		return b->first[1] == 0x01 ? now - iris.since >= 26000000 : SCENE("iris-stuck") && iris.moves != 0 ? 1 : now < iris.busy_until;
	}
	return d->kind == 1 ? lens_regs[d->n][b->first[0]] : pb03[b->first[0] & 15];
}
static void device_writes(struct bus *b, uint8_t byte)
{
	const struct device *d = b->to; const unsigned n = b->nth++;
	if (n < 2) b->first[n] = byte;
	if (d->kind == 4) { CHECK(n < 2, "the module's memory written"); rom_reads = 0; }
	if (d->kind == 0) {
		struct sensor *x = &sensors[d->n];
		if (n == 1) x->at = (uint16_t)(b->first[0] << 8 | byte);
		if (n >= 2) { if (x->at == 0x6f12 || x->at == 0x6f13) x->window = (x->window ^ byte) * 16777619u; x->reg[x->at] = byte; if (x->at != 0x6f13) x->at++; else x->at = 0x6f12; }
	} else if (d->kind == 1 && n == 1) {
		if (b->first[0] == 0) { const int step = (int)byte - lens_regs[d->n][0]; lens_moves++; if (step > 13 || step < -13) lens_jumps++; }
		lens_regs[d->n][b->first[0]] = byte;
	} else if (d->kind == 3 && n >= 2 && !(b->first[0] == 0 && (b->first[1] == 0x61 || b->first[1] == 0x63))) {
		const unsigned at = (unsigned)(b->first[0] << 8 | b->first[1]) + n - 2;
		static const uint16_t told[] = { 0, 2, 0x30, 0x39, 0x3a, 0x50, 0x52, 0x53, 0x54, 0x55, 0x56, 0x57, 0xbe, 0x238, 0x239, 0x23a, 0x23b, 0x240, 0x241, 0x242,
			0x254, 0x255, 0x256, 0x257, 0x258, 0x259, 0x25a, 0x25b, 0x348, 0x349, 0x34a, 0x34b, 0x3d8, 0x3d9, 0x3da, 0x3db, 0x440, 0x442, 0x443, 0x444, 0x445 };
		bool known = false; for (unsigned i = 0; i < sizeof(told) / sizeof(told[0]); i++) known |= told[i] == at;
		CHECK(known, "the lens's processor told %x at %x", byte, at); CHECK(now - iris.since >= 26000000, "it is told before it is ready");
		rom_reads = 0; if (!known) return;
		grip.reg[at] = byte;
		if (at == 0 && byte == 1) {
			CHECK(!memcmp(grip.reg + 0x254, steady_gains, 8) && !memcmp(grip.reg + 0x442, steady_shifts, 4) && grip.reg[0x440] == 1, "held without what its maker measured");
			CHECK(grip.reg[0x240] == 1 && grip.reg[0x241] == 1 && grip.reg[0x242] == 0x20 && grip.reg[0xbe] == 1 && grip.reg[2] == 0 && grip.reg[0x39] == 1, "held the wrong way round");
			CHECK(now >= iris.busy_until && rail_is(B2L_CAM_RAIL_WIDE_LENS), "held while the blades move, or without what pushes it"); grip.on = true; grip.begun++; grip.asleep = false;
		} else if (at == 0) grip.on = false;
		else if (at == 0x30) { CHECK(byte == 3 && !grip.on, "the gyroscope's door shut while it is looked through"); grip.asleep = true; }
		else if (at == 0x50) { CHECK(byte == 1 && grip.reg[0x52] == 0xff && grip.reg[0xbe] == 1 && grip.reg[0x55] == 0x34 && now >= iris.busy_until && !grip.on, "a test of what"); grip.tests++; grip.test_until = now + 400000000; }
		else if (at != 0x3a) CHECK(!grip.on, "told %x while it holds", at);
	} else if (d->kind == 3 && n == 2) {
		CHECK(b->first[0] == 0 && (b->first[1] == 0x63 ? byte == 1 || byte == 2 : b->first[1] == 0x61 && (byte == 1 || byte == 0x10)), "the iris's register %02x%02x gets %x", b->first[0], b->first[1], byte);
		CHECK(now >= iris.busy_until, "the iris told while it moves"); CHECK(now - iris.since >= 26000000, "the iris told before it is ready");
		if (b->first[1] == 0x63) iris.where = byte;
		else if (byte == 0x10) { iris.looks++; iris.busy_until = now + 8000000; iris.hall = SCENE("iris-mute") ? 0 : SCENE("iris-low") ? (iris.looks == 1 ? 82 : iris.at == 1 ? 978 : 0) : !rail_is(B2L_CAM_RAIL_WIDE_LENS) ? 16 - iris.looks : (SCENE("iris-still") || iris.at != 1 ? 0x0a10u : 0x0522u) + iris.looks; }
		else { if (rail_is(B2L_CAM_RAIL_WIDE_LENS)) iris.at = iris.where; iris.moves++; iris.busy_until = now + 15000000; }
	} else if (d->kind == 2 && n == 1) {
		const uint8_t reg = b->first[0];
		CHECK(reg >= 3 && reg <= 9, "the S2MPB03's register %x written", reg);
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
		CHECK(all || !out || was[i] || SCENE("base-fails"), "camera %u out of reset without its supplies", i);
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
		else { CHECK(reg == 0x6f12 && bytes % 2 == 0, "a burst of %u to %x", bytes, reg); x->burst += bytes; }
	}
	b->active = b->pulls = false; b->to = NULL;
}
static void bus_moves(struct bus *b)
{
	if (SCENE("held") && b == &buses[1]) return;
	for (;;) {
		const bool scl = line(b, 0, false), sda = line(b, 1, b->pulls);
		if (scl == b->last_scl && sda == b->last_sda) return;
		if (scl != b->last_scl) {        /* I2C's fast mode: 1.3 us low, 0.6 high, 400 kHz */
			if (b->active) CHECK(now - b->clock_moved >= (scl ? 1300u : 600u), "the clock %s for %llu ns", scl ? "low" : "high", (unsigned long long)(now - b->clock_moved));
			b->clock_moved = now;
		}
		if (scl && b->last_scl && !sda && b->last_sda) {                 /* start */
			if (b->active && b->to && b->nth > 2) CHECK(false, "a start in the middle");
			b->active = true; b->addressed = false; b->bit = 0; b->byte = 0; b->pulls = false; b->read = false; b->messages++; b->began = now;
		} else if (scl && b->last_scl && sda && !b->last_sda) {          /* stop */
			/* thousands of registers go this way before a first picture: 200 kHz at the least (the lens's and the supplies' few bytes slower) */
			if (b->to && b->to->kind == 0 && !b->read) CHECK(now - b->began <= (b->nth + 1) * 9 * 5000ull + 20000, "%u bytes to a sensor took %llu us", b->nth, (unsigned long long)(now - b->began) / 1000);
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
static unsigned pins_touched;
/* what a bank's data register reads: of an output its level, of an input its wire */
static uint32_t reads_as(const struct bank *b)
{
	uint32_t v = b->dat;
	for (unsigned i = 0; i < BUSES; i++) for (unsigned which = 0; which < 2; which++) {
		const struct bus *u = &buses[i]; const unsigned pin = which ? u->sda : u->scl;
		if ((which ? u->sda_bank : u->scl_bank) == b->at && (b->con >> (4 * pin) & 15) != 1) v = (v & ~(1u << pin)) | (uint32_t)line(u, which, which && u->pulls) << pin;
	}
	return v;
}
static void pins_changed(struct bank *b);
static void b2l_pins_rmw(volatile uint32_t *reg, uint32_t mask, uint32_t value)
{
	pins_touched++;
	const uint64_t at = (uint64_t)(uintptr_t)reg; struct bank *b = bank_at(at & ~0x1full);
	CHECK(b != NULL && ((at & 0x1f) == 0 || (at & 0x1f) == 4) && (value & ~mask) == 0, "pins %llx: %x of %x", (unsigned long long)at, value, mask);
	if (!b) return;
	if ((at & 0x1f) == 0) b->con = (b->con & ~mask) | value; else b->dat = (reads_as(b) & ~mask) | value;
	pins_changed(b);
}
static void b2l_pins_low(volatile uint32_t *bank, unsigned pin)
{
	pins_touched++;
	struct bank *b = bank_at((uint64_t)(uintptr_t)bank);
	CHECK(b != NULL && pin < 8, "pin %u of %llx pulled down", pin, (unsigned long long)(uintptr_t)bank);
	if (!b) return;
	b->dat = reads_as(b) & ~(1u << pin); b->con = (b->con & ~(15u << (4 * pin))) | 1u << (4 * pin);
	pins_changed(b);
}
static void pins_changed(struct bank *b)
{
	passes(100); supplies_first();
	{ const bool out = out_high(PERIC0 + 0x80, 6), fed = rail_is(B2L_CAM_RAIL_IRIS_MOTOR) && rail_is(B2L_CAM_RAIL_IRIS_CORE);
	  if (out && !iris.out) { CHECK(fed && con_of(CMGP + 0x3a0, 0) == 1 && !(bank_at(CMGP + 0x3a0)->dat & 1), "the iris's processor let go without its supplies, or into its loader"); iris.since = now; iris.busy_until = 0; }
	  if (iris.out && !out) { CHECK(!grip.on && (grip.begun == 0 || grip.asleep), "the lens's processor put out while it holds"); memset(grip.reg, 0, sizeof(grip.reg)); }
	  iris.out = out && fed; }
	for (unsigned i = 0; i < BUSES; i++) if (buses[i].scl_bank == b->at || buses[i].sda_bank == b->at) bus_moves(&buses[i]);
	/* round 156: the amplifiers' driver, on two other pins of the iris's bank, at any moment: it writes back what these read */
	if (b->at == PERIC1 + 0xe0) b->dat = reads_as(b);
	for (unsigned i = 1; i < B2L_CAM_COUNT; i++) {
		struct sensor *x = &sensors[i]; const struct b2l_cam_sensor *s = x->s;
		if (b->at == (s->reset_block ? PERIC1 : PERIC0) + s->reset_bank && !out_high(b->at, s->reset_pin)) {
			memset(x->reg, 0, sizeof(x->reg)); x->told = x->window = 2166136261u; x->burst = 0; x->held = x->streams = false; hard_messages = 0;
			if (i == B2L_CAM_WIDE) { x->reg[2] = SCENE("all-old") ? 0xa0 : 0xa1; x->reg[3] = 1; x->reg[0x3012] = x->reg[0x3013] = 1; }
			x->s = &b2l_cam_sensors[i];
			x->reg[0x86] = i == B2L_CAM_FRONT ? 7 : 2; x->reg[0x87] = i == B2L_CAM_FRONT ? 0xc0 : 0;
		}
	}
}

/* ---- memory: the processor's view, and what is behind its caches ---- */
struct block { uint8_t *host, *behind; uint32_t bytes, *whose; uint64_t pa; bool used; struct { uint32_t frame, offset; bool clean; } *page; };
static struct block blocks[64]; static unsigned nblocks, live, refused; static bool short_of_it;
/* pages of 16 KB in an order of their own: not one piece */
static uint32_t page_of(const struct block *m, uint32_t i) { const uint32_t pages = m->bytes / 16384; return pages % 7 ? (i * 7 + 3) % pages : i; }
static void *b2l_mfc_memory(uint32_t bytes, uint8_t **memory)
{
	struct block *m = &blocks[nblocks];
	if ((short_of_it && bytes > 1000000) || (SCENE("all-no-memory") && bytes > 40000000)) { refused++; return NULL; }
	CHECK(nblocks < 63, "memory taken again and again"); if (nblocks < 63) nblocks++;
	m->bytes = (bytes + 16383) & ~16383u; m->host = calloc(1, m->bytes); m->behind = calloc(1, m->bytes);
	m->page = calloc(m->bytes / 4096, sizeof(*m->page)); m->pa = 0x880000000ull + nblocks * 0x10000000ull; m->used = true; live++;
	m->whose = calloc(m->bytes / 16384 + 1, sizeof(uint32_t));     /* the other way round: of each page of the addresses, which of the memory's it is */
	for (uint32_t i = 0; i < m->bytes / 16384; i++) m->whose[page_of(m, i)] = i;
	*memory = m->host; return m;
}
static void b2l_mfc_memory_free(void *d) { struct block *m = d; CHECK(m->used, "freed twice"); m->used = false; live--; memset(m->host, 0xDD, m->bytes); }
static uint64_t b2l_mfc_memory_pa(void *d, uint32_t at)
{
	const struct block *m = d;
	return m->pa + (uint64_t)page_of(m, at / 16384) * 16384 + at % 16384;
}
static uint8_t *behind_pa(uint64_t pa, struct block **block, uint32_t *offset)
{
	for (unsigned i = 0; i < nblocks; i++) if (blocks[i].used && pa >= blocks[i].pa && pa < blocks[i].pa + blocks[i].bytes) {
		*block = &blocks[i]; *offset = blocks[i].whose[(pa - blocks[i].pa) / 16384] * 16384 + (uint32_t)(pa % 16384); return blocks[i].behind + *offset;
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
			/* what the driver itself has written over a frame (its mark of a slot that is empty) goes to memory, as DC CIVAC has it; once */
			const bool marked_empty = at + 64 == to && ((uint64_t *)(void *)(m->host + at))[(p + bytes - m->host - at) / 8 - 1] == 0xa5a5a5a5a5a5a5a5ull;
			if (marked_empty && !m->page[at / 4096].clean) { m->page[at / 4096].frame = 0; m->page[at / 4096].clean = true; memcpy(m->behind + at, m->host + at, 64); continue; }
			if (m->page[at / 4096].frame == 0) { memcpy(m->behind + at, m->host + at, 64); continue; }
			m->page[at / 4096].clean = false;
			for (uint32_t j = 0; j < 32; j++) ((uint16_t *)(void *)(m->host + at))[j] = value_of(m->page[at / 4096].frame, (m->page[at / 4096].offset + at % 4096) / 2 + j);
		}
		return;
	}
	CHECK(false, "caches: %p is no memory of ours", memory);
}
void host_zero(void *at, size_t bytes) { memset(at, 0, bytes); }

/* ---- the domain ---- */
#define OTHER_SLOT      (SCENE("other-slot") || SCENE("all-other-slot"))        /* the pointer counts from one further on */
static unsigned behind_the_domain, monitor_calls; static bool dma_running; static uint32_t pointer, dma_frames;
static bool domain_on(void) { return (hw_pmu[0x1e04 / 4] & 1) && (hw_pmu[0x2504 / 4] & 1); }
static void mark_there(const char *when);
/* what its registers hold as it comes on; as it goes off, nothing anybody may count on */
static void domain_changes(bool on)
{
	memset(hw_cmu, on ? 0 : 0xee, sizeof(hw_cmu)); memset(hw_sysreg, on ? 0 : 0xee, sizeof(hw_sysreg)); memset(hw_dma_top, on ? 0 : 0xee, sizeof(hw_dma_top));
	memset(hw_links, on ? 0 : 0xee, sizeof(hw_links)); memset(hw_dmas, on ? 0 : 0xee, sizeof(hw_dmas)); memset(hw_sysmmu, on ? 0 : 0xee, sizeof(hw_sysmmu));
}
uint64_t host_monitor(uint64_t f, uint64_t a, uint64_t b, uint64_t c)
{
	CHECK(f == 0x82000410 && a <= 1 && b == 0x17010204 && c == 2 && domain_on(), "the monitor's call"); monitor_calls++;
	CHECK(a == 1 || (!dma_running && hw_sysmmu[0] != 5), "the domain goes off under the DMA");
	mark_there("the monitor");
	return SCENE("monitor-refuses") || SCENE("refused-stuck") || (SCENE("domain-stays") && a == 0) ? ~0ull : 0;
}
/* ---- the processor's own I2C controllers, a byte at a time, as fast as their clock and what they are told make them ---- */
static uint32_t hw_peric1[0x1000], peric1_0[0x1000]; static unsigned hard_touched, hard_tries; static bool hard_marked, hard_ended;
static struct hard { uint32_t r[64]; uint8_t out[64], in[64]; unsigned nout, nin, left; bool runs, reads, first, stops; uint64_t next; } hards[3];
static bool hard_clocked(unsigned n)
{
	return (hw_peric1[(0x2008 + 4 * n) / 4] & 0x300000) == 0x300000 && (hw_peric1[(0x2034 + 8 * n) / 4] & 0x300000) == 0x300000 &&
	    (hw_peric1[(0x2038 + 8 * n) / 4] & 0x300000) == 0x300000 && (hw_peric1[(0x3014 + 4 * n) / 4] & 2);
}
static void hard_goes_on(unsigned n)
{
	struct hard *h = &hards[n]; struct bus *b = &buses[1 + n];
	/* the crystal, undivided, and the settings for it: a bit is 30 clocks of 26 MHz */
	const uint64_t bit = 15u * ((h->r[0x68 / 4] >> 16 & 0xff) + 1) * 1000 / 26;
	const bool ours = con_of(b->scl_bank, b->scl) == 2 && con_of(b->sda_bank, b->sda) == 2;
	while (h->runs && now >= h->next) {
		if (h->first) {
			const uint8_t address = h->r[0x70 / 4] >> 10 & 0x7f; h->first = false; b->to = NULL; b->read = h->reads; b->messages++; if (!h->reads) b->nth = 0; hard_messages++;
			CHECK((hw_peric1[(0x120 + 0x20 * n) / 4] & 0x10) == 0 && (hw_peric1[(0x1800 + 4 * n) / 4] & 15) == 0 && bit >= 1000 && bit < 1300 && (h->r[0x64 / 4] & 255) == 0xe0 && (h->r[0x60 / 4] >> 16 & 255) == 0xf0, "the controller's bit is %llu ns", (unsigned long long)bit);
			CHECK((h->r[0x40 / 4] >> 31) && (h->r[0] & 8) && (h->r[0] & (h->reads ? 0x40 : 0x80)) && (h->r[1] & 3) == 3, "a message of a controller that is not set up");
			for (unsigned i = 0; i < b->devices; i++) if (b->d[i].address == address && device_there(&b->d[i]) && ours && !SCENE("hard-mute") && !(SCENE("held") && n == 0)) b->to = &b->d[i];
			if (SCENE("hard-breaks") && hard_messages > 5) { h->next = now + 1000 * NSEC_PER_SEC; return; }     /* it just stops */
			if (b->to == NULL) { h->r[0x24 / 4] |= 1u << 10; h->runs = false; h->nout = 0; return; }
			h->next += 9 * bit;
		} else if (h->left != 0 && h->reads) {
			if (h->nin == 64) { h->next = now + 1000; return; }
			h->in[h->nin++] = device_reads(b); h->left--; h->next += 9 * bit;
		} else if (h->left != 0) {
			if (h->nout == 0) { h->next = now + 1000; return; }     /* (the clock is held until there is one) */
			device_writes(b, h->out[0]); memmove(h->out, h->out + 1, 63); h->nout--; h->left--; h->next += 9 * bit;
		} else {
			h->runs = false; h->r[0x24 / 4] |= 1u << 7; if (h->stops) message_ends(b);
		}
	}
}
static uint32_t *hard_at(uint64_t at)
{
	const unsigned n = (unsigned)((at - 0x10860000ull) >> 16);
	CHECK(hard_clocked(n), "controller %u touched without its clock: the phone hangs", n); CHECK(hard_marked, "controller %u touched with no mark on the disk", n); hard_touched++;
	hard_goes_on(n); return &hards[n].r[(at & 0xff) / 4];
}
static uint32_t hard_get(uint64_t at)
{
	struct hard *h = &hards[(at - 0x10860000ull) >> 16]; const uint32_t v = *hard_at(at);
	switch (at & 0xffff) {
	case 0x30: return (h->nin ? 0 : 1u << 24) | h->nin << 16 | (h->nout ? 0 : 1u << 8) | (h->nout == 64 ? 1u << 7 : 0) | h->nout % 64;
	case 0x38: { const uint8_t b = h->in[0]; CHECK(h->nin, "a byte that has not come"); if (h->nin) { memmove(h->in, h->in + 1, 63); h->nin--; } return b; }
	case 0x50: return h->runs || SCENE("hard-breaks") ? 1u << 17 : 0;
	}
	return v;
}
static void hard_put(uint64_t at, uint32_t v)
{
	struct hard *h = &hards[(at - 0x10860000ull) >> 16]; uint32_t *r = hard_at(at);
	if (SCENE("hard-gone")) return;
	switch (at & 0xffff) {
	case 0x00: if (v >> 31) { memset(h, 0, sizeof *h); h->r[0x68 / 4] = 0x00ff0000; } break;
	case 0x24: *r &= ~v; return;
	case 0x34: CHECK(h->nout < 64 && h->runs, "a byte too many, or before the message"); if (h->nout < 64) h->out[h->nout++] = (uint8_t)v; return;
	case 0x44: if (v >> 31) { CHECK(!h->runs && (v & 0xffff) != 0 && (v & 0xffff) <= 62, "a message of %u", v & 0xffff); h->runs = h->first = true; h->left = v & 0xffff; h->reads = v >> 16 & 1; h->stops = v >> 17 & 1; h->next = now + 1000; h->nin = 0; } break;
	}
	*r = v;
}
/* the mark of the look at them (b2l_try.c), beside the cameras' own */
static bool b2l_try_begin(const char *path) { CHECK(!strcmp(path, "/usr/local/lib/.b2l-camera-bus") && hard_touched == 0, "the bus's mark"); hard_tries++; hard_marked = !SCENE("hard-tried"); return hard_marked; }
static void b2l_try_end(const char *path) { (void)path; CHECK(hard_marked && !hard_ended, "the mark's end"); hard_ended = true; }

/* round 174: the bus's rate has a voltage, and the firmware gives both. The driver makes it 666 MHz itself: only while it is fed */
static bool bus_fed;
static bool b2l_rate_camera(bool on) { bus_fed = on; hw_cmu_top[0x1094 / 4] = on ? 0 : 1; hw_cmu_top[0x1884 / 4] = on ? 1 : 3; return true; }
static void bus_look(void) { CHECK(bus_fed || (hw_cmu_top[0x1094 / 4] & 3) != 0 || (hw_cmu_top[0x1884 / 4] & 15) != 0, "the bus at its highest rate without the voltage for it"); }

static uint32_t *reg_at(uint64_t at, bool write)
{
	if (at >= 0x10800000ull && at < 0x10804000ull) return &hw_peric1[(at - 0x10800000ull) / 4];
	if (at >= 0x10860000ull && at < 0x10890000ull) return hard_at(at);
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
	if (at >= 0x10860000ull && at < 0x10890000ull) return hard_get(at);
	return *reg_at(at, false);
}
static void host_reg_put(uint64_t at, uint32_t v)
{
	if (at >= 0x10860000ull && at < 0x10890000ull) { passes(100); hard_put(at, v); return; }
	uint32_t *r; const uint32_t was = *(r = reg_at(at, true));
	CHECK(bank_at(at & ~0x1full) == NULL, "a pin bank written without the lock");
	passes(100);
	*r = v;
	if (at == 0x15860000ull + 0x2500) {
		const uint32_t before = hw_pmu[0x2504 / 4];
		mark_there("the domain's switch");
		CHECK(before == 0 || (v & 1) || !dma_running, "the domain switched off under the DMA");
		hw_pmu[0x2504 / 4] = SCENE("domain-dead") ? 0 : (SCENE("domain-stuck") || SCENE("refused-stuck")) && before ? before : v & 1;
		if (hw_pmu[0x2504 / 4] != before) domain_changes(v & 1);
	}
	if (at == 0x17210000ull) mark_there("the SysMMU");
	if (at == 0x17210000ull && (v & 1) && SCENE("sysmmu-refuses")) *r = 0;
	for (unsigned i = 0; i < 3; i++) {
		if (r == &hw_links[i][1] && (v & 2)) memset(hw_links[i], 0, sizeof(hw_links[i]));
		if (r == &hw_links[i][5] || r == &hw_links[i][7] || r == &hw_dmas[i][0x408 / 4]) *r = was & ~v;
		if (r == &hw_dmas[i][0] ) {
			const bool on = (v & 3) == 3;
			if (on && !dma_running) { CHECK(hw_sysmmu[0] == 5, "the DMA begins before the SysMMU translates"); pointer = OTHER_SLOT ? 1 : 0; dma_frames = 0; }
			dma_running = on;
			hw_dmas[i][0x90 / 4] = on || SCENE("dma-stuck") ? (hw_dmas[i][0x90 / 4] | 1) : 0;
		}
		if (r == &hw_dmas[i][0x414 / 4] && (v & 1)) { mark_there("the DMA's stop"); hw_dmas[i][0x408 / 4] |= 1u << 16; }
	}
}

/* ---- frames ---- */
static unsigned frames_harmed, harmed_frame;
#define DMA_ERROR_BIT (1u << 12)
static uint32_t frame_lines_of[4096], frame_gain_of[4096], frame_len_of[4096]; static uint64_t frame_end_of[4096]; static uint32_t last_whole; static bool lost;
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
					dma[0x90 / 4] = 1 | pointer << 2;
				}
				continue;
			}
			if (end[i] != 0 && now >= end[i]) {
				if (dma_running && (hw_links[l][1] & 1) && domain_on() && !SCENE("no-frames") && !lost) {
					const uint32_t n = ++dma_frames, address = dma[(0x10 + 4 * (OTHER_SLOT ? (pointer + 3) % 4 : pointer)) / 4], bytes = x->s->width * 2u * x->s->height;
					struct block *m = NULL; uint32_t at = 0;
					CHECK((dma[0xa4 / 4] & 0x3fff) == x->s->width && (hw_links[l][0x44 / 4] == ((uint32_t)x->s->height << 16 | x->s->width)) && (hw_links[l][0x40 / 4] & 0x3fff) == (1u << 12 | 0x2b << 2),
					    "the picture's size told to the link and the DMA");
					CHECK((dma[0] >> 2 & 15) == 0 && (dma[0xb0 / 4] & 15) == 15 && hw_sysreg[(0x40c + 4 * l) / 4] == 0 && (hw_links[l][0x704 / 4] & 0x1f) == 0x1f, "the DMA's slots");
					CHECK((hw_cmu_top[0x1094 / 4] & 3) == 0 && (hw_cmu_top[0x1884 / 4] & 15) == 0, "the bus slower than a frame needs"); bus_look();
					CHECK((hw_cmu[0x1804 / 4] & 7) == 1, "the registers' clock at the bus's rate");
					for (uint32_t page = 0; page < bytes; page += 4096) {
						struct block *t = NULL; uint32_t to = 0; const uint32_t va = address + page;
						const uint32_t *l1 = (const uint32_t *)(const void *)behind_pa(((uint64_t)hw_sysmmu[3] << 12) + (va >> 20) * 4, &t, &to);
						const uint32_t *l2 = l1 && (*l1 & 3) == 1 ? (const uint32_t *)(const void *)behind_pa(((uint64_t)(*l1 & ~3u) << 4) + (va >> 12 & 255) * 4, &t, &to) : NULL;
						if (!l2 || (*l2 & 3) != 2 || !behind_pa((uint64_t)(*l2 & ~3u) << 4, &m, &at)) { hw_sysmmu[0x60 / 4] = 1; hw_sysmmu[0x70 / 4] = va; CHECK(false, "a frame's page %x is nowhere", va); break; }
						m->page[at / 4096].frame = n; m->page[at / 4096].offset = page;
					}
					frame_lines_of[n % 4096] = x->reading.lines; frame_gain_of[n % 4096] = x->reading.gain; frame_len_of[n % 4096] = x->reading.frame; frame_end_of[n % 4096] = end[i]; last_whole = n;
					if (SCENE("harmed") && n % 10 == 0) { hw_links[l][0x14 / 4] |= 1u << 8; frames_harmed++; harmed_frame = n; }
					if (SCENE("harmed-dma") && n % 10 == 0) { dma[0x408 / 4] |= DMA_ERROR_BIT; frames_harmed++; harmed_frame = n; }
					if (SCENE("harmed-all")) { hw_links[l][0x14 / 4] |= 1u; frames_harmed++; }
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
static struct call the_calls[3]; static uint64_t call_at[3]; static unsigned ncalls; static bool in_call;
static void passes(uint64_t ns) { now += ns; frame_edges(); if (off_at != 0 && now >= off_at) { off_at = 0; phone_going_off = true; goes_off(); } }

/* ---- the rest of the kernel ---- */
static int held; static bool lock_kept;
void lck_mtx_lock(int *l) { (void)l; CHECK(!held, "the lock taken twice"); held = 1; }
void lck_mtx_unlock(int *l) { (void)l; CHECK(held, "a lock not held let go"); held = 0; }
bool lck_mtx_try_lock(int *l) { (void)l; if (held || lock_kept) return 0; held = 1; return 1; }
static thread_call_t thread_call_allocate(void (*f)(void *, void *), void *p) { (void)p; CHECK(ncalls < 3, "calls"); the_calls[ncalls].run = f; return &the_calls[ncalls++]; }
static int thread_call_enter_delayed(thread_call_t c, uint64_t at) { call_at[c - the_calls] = at; return 0; }
static void calls_run(void) { for (unsigned i = 0; i < ncalls; i++) while (call_at[i] != 0 && now >= call_at[i] && !in_call) { call_at[i] = 0; in_call = true; the_calls[i].run(NULL, NULL); in_call = false; } }
static void idle(uint64_t ms) { for (uint64_t i = 0; i < ms; i += 10) { passes(10000000); calls_run(); } }
static ptrdiff_t moved_most; static uint64_t slow;       /* nanoseconds more, for one piece of a copy */
static user_ssize_t uio_resid(const struct uio *u) { return u->left; }
static int uiomove(const char *p, int n, struct uio *u) { if (u->fails) return EFAULT; CHECK(n >= 0 && n <= u->left, "too much"); memcpy(u->to, p, (size_t)n); u->to += n; u->left -= n; if (n > moved_most) moved_most = n; passes((uint64_t)n / 8 + (n > 128 ? slow : 0)); if (n > 128) slow = 0; return 0; }
static vm_offset_t ml_io_map(vm_offset_t pa, vm_size_t bytes) { CHECK((pa & 0xfff) == 0 && bytes <= 0x9000, "a map of %llx", (unsigned long long)pa); return pa; }
static const char *args[8]; static uint32_t arg_values[8]; static unsigned nargs;
int PE_parse_boot_argn(const char *name, void *value, int size) { CHECK(size == 4, "an argument's size"); for (unsigned i = 0; i < nargs; i++) if (!strcmp(args[i], name)) { memcpy(value, &arg_values[i], 4); return 1; } return 0; }
static void arg(const char *name, uint32_t value) { args[nargs] = name; arg_values[nargs++] = value; }
char version[] = "Darwin Kernel Version made up";
static void b2l_sha256(const void *p, size_t n, uint8_t out[32]) { uint32_t h = 2166136261u; for (size_t i = 0; i < n; i++) h = (h ^ ((const uint8_t *)p)[i]) * 16777619u; for (int i = 0; i < 32; i++) out[i] = (uint8_t)(h >> (i % 4 * 8)); }
struct k_vnode { int x; }; static struct k_vnode file_vnode, app_vnode;
static unsigned lens_kept[B2L_CAM_SHADES], lens_writes;
static char files[10][B2L_MFC_MARK_BYTES], history[64]; static unsigned nhistory, open_file; static bool file_there[10];
vfs_context_t vfs_context_kernel(void) { return &file_vnode; }
int vnode_open(const char *path, int fmode, int cmode, int flags, vnode_t *vpp, vfs_context_t ctx)
{
	(void)cmode; (void)ctx;
	if (!strncmp(path, "/usr/local/lib/.b2l-lens-", 25)) {
		CHECK(path[25] >= '0' && path[25] < '0' + (int)B2L_CAM_SHADES && !path[26] && !open_file, "the file %s", path);
		open_file = 20u + (unsigned)(path[25] - '0'); if (!lens_kept[open_file - 20] && !(fmode & O_CREAT)) { open_file = 0; shades_from = true; return 2; }
		*vpp = &file_vnode; return 0;
	}
	CHECK(flags == VNODE_LOOKUP_NOFOLLOW && !strncmp(path, "/usr/local/lib/.b2l-camera-", 27) && path[27] >= '1' && path[27] <= '9' && path[27] != '5' && !path[28] && !open_file, "the file %s", path);
	open_file = (unsigned)(path[27] - '0');
	if (!file_there[open_file] && !(fmode & O_CREAT)) { open_file = 0; return 2; }
	file_there[open_file] = true; *vpp = &file_vnode; return 0;
}
int vnode_close(vnode_t vp, int flags, vfs_context_t ctx) { (void)vp; (void)flags; (void)ctx; open_file = 0; return 0; }
int vnode_isreg(vnode_t vp) { (void)vp; return 1; }
int vn_rdwr(enum uio_rw rw, vnode_t vp, caddr_t base, int len, long long offset, int seg, int ioflg, kauth_cred_t cred, int *resid, struct proc *p)
{
	if (open_file >= 20) {
		const unsigned k = open_file - 20; CHECK(rw == UIO_WRITE && offset == 0 && len == b2l_cam_shades[k].bytes && b2l_cam_sum((const uint8_t *)base, (uint32_t)len) == shade_sum(k), "a lens's shade of %d bytes", len);
		lens_kept[k]++; lens_writes++; *resid = 0; return 0;
	}
	(void)vp; (void)seg; (void)ioflg; (void)cred; (void)p; CHECK(offset == 0 && len == (int)B2L_MFC_MARK_BYTES && open_file, "the mark's bytes"); *resid = 0;
	if (rw == UIO_WRITE) { memcpy(files[open_file], base, (size_t)len); if (nhistory < 60) { history[nhistory++] = (char)('0' + open_file); history[nhistory++] = base[0]; } } else memcpy(base, files[open_file], (size_t)len);
	return 0;
}
int VNOP_IOCTL(vnode_t vp, u_long command, caddr_t data, int fflag, vfs_context_t ctx) { (void)vp; (void)data; (void)fflag; (void)ctx; CHECK(command == F_FULLFSYNC, "ioctl"); return 0; }
static const char *app_path = "/System/Library/Frameworks/x"; static unsigned vnodes_held; static int no_path;
static vnode_t proc_getexecutablevnode(struct proc *p) { (void)p; if (no_path == 2) return NULL; vnodes_held++; return &app_vnode; }
static int vnode_put(vnode_t vp) { (void)vp; vnodes_held--; return 0; }
static int vn_getpath(vnode_t vp, char *to, int *bytes) { (void)vp; if (no_path) return 2; *bytes = snprintf(to, (size_t)*bytes, "%s", app_path) + 1; return 0; }

#include "driver.h"

/* ---- a made-up set of tables: a patch, a global with a burst and a pause, a mode ---- */
static struct b2l_cam_slot *slot = (struct b2l_cam_slot *)(uintptr_t)&b2l_cam_slot_image;
static uint32_t *put_at;
static void three(uint32_t a, uint32_t b, uint32_t c) { *put_at++ = a; *put_at++ = b; *put_at++ = c; }
static uint32_t expect_told[B2L_CAM_COUNT], expect_window[B2L_CAM_COUNT];
static uint32_t told(uint32_t h, uint32_t reg, uint32_t value, uint32_t bytes) { h = (h ^ (reg << 4 | bytes)) * 16777619u; return (h ^ value) * 16777619u; }
static void fill_slot(void)
{
	static uint32_t data[8192]; struct b2l_cam_table *dir = (struct b2l_cam_table *)(void *)data; unsigned n = 0;
	put_at = data + 4 * 13;
	for (unsigned i = 1; i < B2L_CAM_COUNT; i++) for (unsigned kind = i == B2L_CAM_WIDE ? 0 : 1; kind < (SCENE("all-none") ? 3 : 4); kind++) {
		const struct b2l_cam_sensor *s = kind == 3 ? &whole_of[i] : &b2l_cam_sensors[i]; uint32_t *from = put_at;
		if (kind < 2) {
			three(0x6028, 0x2000 + i, 2); three(0x602a, 0x1000 * (kind + 1), 2); three(0xf0000001, 0x6f12, 0);
			for (unsigned j = 0; j < 40; j++) three(0xf0000002, (j * 2654435761u) >> 16, 0);
			three(0x0136, 0x1a00, 2); three(0xf0000003, i == B2L_CAM_WIDE ? 90000 : 5000, 0); three(0x0b04, 1, 1);
		} else { three(0x034c, s->width, 2); three(0x034e, s->height, 2); three(0x0340, i == B2L_CAM_ULTRA && kind == 2 ? s->frame_lines / 2 : s->frame_lines, 2); three(0x0114, 3, 1); if (i == B2L_CAM_WIDE) three(0x021e, kind == 3 ? 0x0100 : 0, 2); }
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
			else { h = told(h, 0x034c, s->width, 2); h = told(h, 0x034e, s->height, 2); h = told(h, 0x0340, i == B2L_CAM_ULTRA ? s->frame_lines / 2 : s->frame_lines, 2); h = told(h, 0x0114, 3, 1); if (i == B2L_CAM_WIDE) h = told(h, 0x021e, 0, 2); }
		}
		for (unsigned j = 0; j < B2L_CAM_WRITES_MOST && s->after_mode[j].reg; j++) h = told(h, s->after_mode[j].reg, s->after_mode[j].value, s->after_mode[j].bytes);
		if (i == B2L_CAM_TELE && SCENE("tele")) { h = told(h, 0x0344, 164, 2); h = told(h, 0x0346, 108, 2); h = told(h, 0x0348, 0x1023 + 64, 2); h = told(h, 0x034a, 0x0c0b + 48, 2); }
		expect_told[i] = h;
		h = 2166136261u;
		for (unsigned kind = i == B2L_CAM_WIDE ? 0 : 1; kind < 2; kind++) for (uint32_t j = 0; j < 40; j++) { const uint32_t w = (j * 2654435761u) >> 16; h = (h ^ (w >> 8)) * 16777619u; h = (h ^ (w & 255)) * 16777619u; }
		for (unsigned k = 0; k < 2; k++) for (unsigned j = 0; j < B2L_CAM_WRITES_MOST && (k ? s->after_mode : s->before_mode)[j].reg; j++) {
			const struct b2l_cam_write *w = &(k ? s->after_mode : s->before_mode)[j];
			if (w->reg == 0x6f12) { h = (h ^ (w->value >> 8)) * 16777619u; h = (h ^ (w->value & 255)) * 16777619u; }
		}
		expect_window[i] = h;
	}
}

/* ---- the phone before and after ---- */
static bool found_on;
static uint32_t top0[0x1000], cmu0[0x1000], pmu0[0xc00], sys0[0x400], dtop0[8]; static uint8_t pb03_0[16], pb02_0[64];
static void remember(void)
{
	found_on = domain_on();
	memcpy(peric1_0, hw_peric1, sizeof peric1_0); memcpy(top0, hw_cmu_top, sizeof top0); memcpy(cmu0, hw_cmu, sizeof cmu0); memcpy(pmu0, hw_pmu, sizeof pmu0); memcpy(sys0, hw_sysreg, sizeof sys0); memcpy(dtop0, hw_dma_top, sizeof dtop0);
	memcpy(pb03_0, pb03, sizeof pb03); memcpy(pb02_0, pb02, sizeof pb02);
	for (unsigned i = 0; i < BANKS; i++) { banks[i].con0 = banks[i].con; banks[i].dat0 = banks[i].dat; }
}
/* what Samsung's kernel has on all the time is on after a start, and stays */
static void bases_stay(void)
{
	if (base_on() && (pb02[0x0f] & 0xc0) == 0xc0) { pb02_0[0x0b] |= 0xc0; pb02_0[0x0c] = 0x90; pb02_0[0x0f] |= 0xc0; }
	if (SCENE("base-fails")) { pb02_0[0x0c] = 0x90; pb02_0[0x0f] |= 0xc0; }
}
static void as_before(const char *when)
{
	bases_stay();
	if (SCENE("domain-stays") || SCENE("domain-stuck")) pmu0[0x2500 / 4] = pmu0[0x2504 / 4] = 1;  /* found off, and it will not go off again */
	CHECK(!memcmp(top0, hw_cmu_top, sizeof top0), "%s: CMU_TOP is not as it was found", when);
	CHECK(!bus_fed, "%s: the bus's voltage is still up", when);
	CHECK(!memcmp(peric1_0, hw_peric1, sizeof peric1_0), "%s: the bus controllers' clocks are not as they were found", when);
	CHECK(hard_tries <= 1 && (!hard_marked || hard_ended), "%s: the bus controllers looked at %u times", when, hard_tries);
	CHECK(!memcmp(pmu0, hw_pmu, sizeof pmu0), "%s: the PMU: the domain is %s, as found %s", when, hw_pmu[0x2504 / 4] & 1 ? "on" : "off", pmu0[0x2504 / 4] & 1 ? "on" : "off");
	if (domain_on() && found_on) {
		sys0[0x500 / 4] = hw_sysreg[0x500 / 4];
		CHECK(!memcmp(cmu0, hw_cmu, sizeof cmu0), "%s: the domain's clocks are not as they were", when);
		CHECK(!memcmp(sys0, hw_sysreg, sizeof sys0) && !memcmp(dtop0, hw_dma_top, sizeof dtop0), "%s: SYSREG or the DMA's top", when);
	}
	CHECK(!domain_on() || (hw_sysreg[0x500 / 4] & 7) == 0 || behind_the_domain == 0, "%s: a PHY out of reset", when);
	CHECK(!memcmp(pb03_0, pb03, sizeof pb03) && !memcmp(pb02_0, pb02, sizeof pb02), "%s: a supply is not as it was", when);
	CHECK(!dma_running && live <= 1 && !held, "%s: the DMA runs, or %u pieces of memory are left", when, live);
	for (unsigned i = 1; i < B2L_CAM_COUNT; i++) CHECK(!sensor_alive(&sensors[i]) && !(out_high((sensors[i].s->reset_block ? PERIC1 : PERIC0) + sensors[i].s->reset_bank, sensors[i].s->reset_pin)), "%s: camera %u is on", when, i);
	for (unsigned i = 0; i < BUSES; i++) { const unsigned c = con_of(buses[i].scl_bank, buses[i].scl), d = con_of(buses[i].sda_bank, buses[i].sda); CHECK(c != 1 && d != 1 && ((c == 0 && d == 0) || i < 1 || i > 3), "%s: bus %u is held, or its controller's", when, i); }
	/* the pins that are not the cameras' */
	static const struct { uint64_t at; uint32_t mine; } own[] = { { PERIC0 + 0x80, 1u << 3 | 1u << 6 }, { PERIC1 + 0xe0, 3u << 4 }, { PERIC0 + 0xc0, 3u << 5 }, { PERIC0 + 0xe0, 1u << 3 }, { PERIC1 + 0x80, 0xf0 }, { PERIC1 + 0xc0, 1 }, { PERIC1 + 0x00, 0xc0 }, { PERIC1 + 0x20, 0x0c }, { PERIC1 + 0x60, 0xff } };
	for (unsigned i = 0; i < sizeof own / sizeof own[0]; i++) {
		const struct bank *b = bank_at(own[i].at); uint32_t con = 0; for (unsigned pin = 0; pin < 8; pin++) con |= own[i].mine >> pin & 1 ? 15u << (4 * pin) : 0;
		CHECK(((b->con ^ b->con0) & ~con) == 0 && ((b->dat ^ b->dat0) & ~own[i].mine) == 0, "%s: another driver's pin in bank %llx", when, (unsigned long long)own[i].at);
	}
}

/* ---- the reader ---- */
static uint8_t picture[128 + 5760 * 3456]; static struct frame_header head; static uint32_t frame_seen, said_late; static bool steady;
static uint64_t time_seen;
static int look(size_t bytes)
{
	struct uio u = { (char *)picture, (long long)bytes, 0 }; const uint64_t from = now; memset(&head, 0, sizeof head);
	int e = b2l_camera_read(&u); calls_run();
	if (e == EAGAIN && u.left != (long long)bytes) e = 0;   /* read(), as bsd/kern/sys_generic.c has it: some bytes have gone, so it is no error */
	CHECK(now - from < 4 * NSEC_PER_SEC, "a read of %llu ms", (unsigned long long)((now - from) / 1000000)); CHECK(!held, "the lock is kept");
	if (e == 0 && bytes >= 128) memcpy(&head, picture, sizeof head);
	return e;
}
static uint32_t px(uint32_t x, uint32_t y) { const uint8_t *g = picture + 128 + (size_t)y * head.stride + x / 4 * 5; return (uint32_t)g[x % 4] << 2 | (g[4] >> (2 * (x % 4)) & 3); }
static bool all_can = true;     /* the header says so of the viewfinder's frames */
/* a whole frame, and the frame is the newest there is, and it says the exposure it had */
static bool all;                /* every pixel asked for */
static uint32_t quick;          /* the shortest frame there is now, where it is not the mode's own (round 177) */
static void whole_frame(uint32_t sensor, uint32_t given_as)
{
	const struct b2l_cam_sensor *s = all ? &whole_of[sensor] : &b2l_cam_sensors[sensor]; const size_t bytes = 128 + (size_t)s->width / 4 * 5 * s->height;
	const uint32_t before = last_whole;
	const int e = look(bytes); uint32_t n = 0;
	CHECK(e == 0, "a frame: error %d", e); if (e) return;
	CHECK(!memcmp(head.magic, "RWFRAME1", 8) && head.header_bytes == 128 && head.width == s->width && head.height == s->height && head.stride == s->width / 4u * 5 && head.format == 1 &&
	    head.bayer == 1 && head.black == (SCENE("black") ? 80 : 64) && head.frame_lines_max == b2l_cam_frame_most(s) && head.sensor == given_as && head.line_ns == s->line_ns && head.margin == s->margin && head.frame_lines_min == (quick != 0 && !all ? quick : s->frame_lines) && head.whole == (all ? 2 : all_can ? 1 : 0), "the frame's header (every pixel: %u)", head.whole);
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
	CHECK(head.time > time_seen && head.time <= now, "two frames of one time (%llu)", (unsigned long long)head.time); time_seen = head.time;
	frame_seen = n;
}
static void sensor_right(uint32_t sensor)
{
	const struct sensor *x = &sensors[sensor];
	CHECK(x->held && x->told_first == expect_told[sensor] && x->window == expect_window[sensor], "camera %u was not told its tables whole and in order", sensor);
	CHECK(x->streams && sensor_alive(x), "camera %u does not run", sensor);
}
/* the phone hangs here, if anywhere: does the disk say that this sensor is being switched on or off, or that it was seen through? */
static void mark_there(const char *when)
{
	for (unsigned i = 1; i < B2L_CAM_COUNT; i++) if (sensor_alive(&sensors[i]) && !halting)
		CHECK((file_there[i] && (files[i][0] == 'S' || files[i][0] == 'T' || files[i][0] == 'D')) || (file_there[i + 5] && files[i + 5][0] != 'N'), "%s of camera %u with '%c' on the disk", when, i, file_there[i] ? files[i][0] : '-');
}
/* what b2l_camera_quiesce() does first; it goes on once the lock is free */
static void another_processor(void) { halting = true; }
static bool all_off(void) { bool on = dma_running; for (unsigned i = 0; i <= B2L_CAM_RAILS; i++) on = on || rail_is(i); return !on; }

int main(int argc, char **argv)
{
	scene = argc > 1 ? argv[1] : "whole";
	for (unsigned i = 1; i < B2L_CAM_COUNT; i++) { sensors[i].s = &b2l_cam_sensors[i]; if (!b2l_cam_whole_of(&whole_of[i], i)) return 2; }
	all_can = !SCENE("all-none") && !SCENE("all-off");
	if (SCENE("all-off")) arg("b2l_camera_whole", 0);
	if (SCENE("sixty-off")) arg("b2l_camera_fast", 0);
	for (unsigned i = 0; i < 3; i++) { lens_regs[i][0xf3] = 0x0e; lens_regs[i][0] = 60; }
	memcpy(pb03, (const uint8_t[16]){ 0x11, 0, 0, 0x1c, 0x20, 0x2c, 0x1a, 0x18, 0x28, 0x28 }, 16);
	for (unsigned r = 0x20; r <= 0x2d; r++) pb02[r] = b2l_pb02_ldo_value((uint8_t)r) & 0x7f;
	pb02[0x0d] = 0x15; pb02[0x0e] = 0x50; pb02[0x2e] = 0x99;
	pb02[0x0b] = 0x58; pb02[0x0c] = 0x40; pb02[0x0f] = 0x58; pb02[0x10] = 0x2a;     /* a phone that comes from nothing: both half on, one too low */
	if (SCENE("base-on")) { pb02[0x0b] = 0xd8; pb02[0x0c] = 0x90; pb02[0x0f] = 0xd8; }      /* one that ran the recovery before */
	if (SCENE("base-other")) { pb02[0x0b] = 0xd8; pb02[0x10] = 0x71; }
	hw_pmu[0x1e04 / 4] = !SCENE("panel-off");
	hw_pmu[0x2504 / 4] = hw_pmu[0x2500 / 4] = !SCENE("domain-off") && !SCENE("domain-dead") && !SCENE("monitor-refuses") && !SCENE("domain-stays") && !SCENE("domain-stuck") && !SCENE("refused-stuck");
	for (unsigned i = 0; i < 3; i++) { hw_peric1[(0x120 + 0x20 * i) / 4] = 0x10; hw_peric1[(0x1800 + 4 * i) / 4] = 1 + i; hw_peric1[(0x2008 + 4 * i) / 4] = 0x100000; hw_peric1[(0x2034 + 8 * i) / 4] = 0x8000; hw_peric1[(0x3014 + 4 * i) / 4] = 4; }
	hw_cmu_top[0x1094 / 4] = 3; hw_cmu_top[0x1884 / 4] = 15; hw_cmu_top[0x20a0 / 4] = 0x100000; hw_cmu_top[0x1010 / 4] = 1; hw_cmu_top[0x180c / 4] = 7; hw_cmu_top[0x3008 / 4] = 4; hw_cmu_top[0x2028 / 4] = 0x8000;
	hw_cmu[0x100 / 4] = 0x10; hw_cmu[0x304c / 4] = 1; hw_cmu[0x3054 / 4] = 1; hw_sysreg[0x40c / 4] = 2; hw_sysreg[0x414 / 4] = 2; hw_dma_top[0] = 0xf5; hw_dma_top[2] = 1; hw_dma_top[3] = 0xf1230123; hw_dma_top[4] = 0x1f; hw_sysmmu[0x34 / 4] = 0x70600000; hw_cmu[0x1804 / 4] = 1;
	if (!domain_on()) domain_changes(false);
	goes_off = another_processor;
	for (unsigned i = 0; i < BUSES; i++) { buses[i].last_scl = line(&buses[i], 0, false); buses[i].last_sda = line(&buses[i], 1, false); }
	remember();
	if (!SCENE("empty")) fill_slot();
	if (SCENE("damaged")) slot->data[slot->length / 2] ^= 1;
	if (SCENE("off")) arg("b2l_camera", 0);
	if (SCENE("ultra")) { arg("b2l_camera_rear", B2L_CAM_ULTRA); }
	if (SCENE("by-hand")) { arg("b2l_camera_bus", 0); }
	if (SCENE("tried-once") || SCENE("tried-twice")) {
		uint8_t d[32]; b2l_sha256(version, strlen(version), d); b2l_mfc_mark_make(files[1], SCENE("tried-once") ? 'S' : 'T', d); file_there[1] = true;
	}
	if (SCENE("other-kernel")) { lens_kept[0] = lens_kept[1] = 1; const uint8_t d[32] = { 1, 2, 3 }; b2l_mfc_mark_make(files[1], 'T', d); file_there[1] = true; }
	/* a restart while the wide camera ran, and the front one at that: what is on is to be off in the end */
	if (SCENE("left-on") || SCENE("left-on-idle") || SCENE("rail-late")) {
		for (unsigned i = 0; i < B2L_CAM_RAILS; i++) if (!b2l_cam_rails[i].chip || i == B2L_CAM_RAIL_WIDE_LENS || i == B2L_CAM_RAIL_FRONT_IO) (b2l_cam_rails[i].chip ? pb02 : pb03)[b2l_cam_rails[i].reg] = b2l_cam_rails[i].value;
		pb02[0x0d] |= 0xc0; pb02[0x0e] = 0x90; pb02_0[0x0e] = 0x90;
		for (unsigned i = 0; i < B2L_CAM_RAILS; i++) (b2l_cam_rails[i].chip ? pb02_0 : pb03_0)[b2l_cam_rails[i].reg] = (b2l_cam_rails[i].chip ? pb02 : pb03)[b2l_cam_rails[i].reg] & 0x7f;
	}
	if (SCENE("left-on") || SCENE("left-on-idle") || SCENE("rail-late")) { pb02[0x0b] = pb02_0[0x0b] = 0xd8; pb02[0x0c] = pb02_0[0x0c] = 0x90; }
	if (SCENE("rail-other")) { pb03[5] = 0xb0; remember(); }
	if (SCENE("buck-half")) { pb02[0x0d] = 0x55; }          /* off in the end: 0x15 */
	if (SCENE("buck-other")) { pb02[0x0d] = 0xd5; remember(); }
	if (SCENE("black")) arg("b2l_camera_black", 80);
	if (SCENE("iris-off")) arg("b2l_camera_iris", 0); else if (!SCENE("iris-test") && !SCENE("iris-low") && !SCENE("iris-still") && !SCENE("iris-mute") && !SCENE("iris-dead") && !SCENE("steady-loose") && !SCENE("steady-mute")) arg("b2l_camera_iris", 2);
	if (SCENE("steady-off")) arg("b2l_camera_steady", 0);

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
	for (no_path = 1; no_path < 3; no_path++) CHECK(b2l_camera_open(NULL) == EPERM && vnodes_held == 0, "nobody knows who, and it has the camera"); no_path = 0;
	{
		unsigned answers = 0;
		while (now < 47900ull * NSEC_PER_MSEC) { CHECK(look(128) == EAGAIN, "a frame while iOS starts"); answers++; }
		CHECK(answers < 600, "%u answers: the reader does not sleep", answers); passes(200 * NSEC_PER_MSEC);
	}
	CHECK(nblocks == 0 && nhistory == 0 && behind_the_domain == 0, "something was touched while iOS starts");
	CHECK(look(100) == EINVAL, "a buffer smaller than the header");

	if (SCENE("whole") || SCENE("no-rom") || SCENE("bad-rom") || SCENE("domain-off") || SCENE("domain-stays") || SCENE("domain-stuck") || SCENE("left-on") || SCENE("tried-once") || SCENE("other-kernel") || SCENE("other-slot") || SCENE("no-lens") || SCENE("slack") || SCENE("base-on") ||
	    SCENE("by-hand") || SCENE("hard-tried") || SCENE("hard-gone") || SCENE("hard-mute") || SCENE("iris-gone") || SCENE("iris-off") || SCENE("iris-stuck") || SCENE("steady-off")) {
		CHECK(look(128) == 0 && head.width == 2016 && head.lenses == 0x1e, "the first header (lenses %x)", head.lenses);
		CHECK(sysctl_b2l_camera_lenses() == 0x1e, "the lenses told: %x", sysctl_b2l_camera_lenses());
		sensor_right(B2L_CAM_WIDE);
		/* round 149: its bus controller's work, or by hand where there is none, and it is said which */
		CHECK((cam.bus.hard != 0) == (said("by its bus controller")) && (cam.bus.hard == 0) == (SCENE("by-hand") || SCENE("hard-tried") || SCENE("hard-gone") || SCENE("hard-mute")), "which bus");
		CHECK(!(SCENE("by-hand") || SCENE("hard-tried")) || (hard_touched == 0 && said("NEVER ENDED (/usr/local/lib/.b2l-camera-bus)") == SCENE("hard-tried")), "a controller touched");
		CHECK(!SCENE("hard-gone") || said("NOT USED"), "a controller that does not take what it is told"); CHECK(!SCENE("hard-mute") || said("answers by hand and not its bus controller"), "a controller that does not reach the sensor");
		frame_seen = 0;
		for (unsigned i = 0; i < 12; i++) whole_frame(B2L_CAM_WIDE, B2L_CAM_WIDE);
		const bool rom = !SCENE("no-lens") && !SCENE("no-rom") && !SCENE("bad-rom");
		CHECK(head.focus == (SCENE("no-lens") ? 0xffffffffu : rom ? 338 : 240) && head.focus_far == (rom ? 388 : 0) && head.focus_near == (rom ? 782 : 0), "the lens at %u, %u to %u", head.focus, head.focus_far, head.focus_near);
		{ const bool white = !SCENE("no-rom") && !SCENE("bad-rom"); CHECK(head.module_red == (white ? 380 * 8192 / 1590 : 0) && head.module_blue == (white ? 457 * 8192 / 1590 : 0), "the module's white %u, %u", head.module_red, head.module_blue); }
		/* round 168: the lens is held, by what its maker measured, and the processor knows where the focus is */
		{ const bool held = rom && !SCENE("iris-gone") && !SCENE("iris-off") && !SCENE("iris-stuck") && !SCENE("steady-off");
		  CHECK(grip.on == held && grip.begun == held && cam.steady == held && said("the lens against the hand: held") == held && grip.reg[0x3a] == (held ? 84 : 0), "the lens held: %d, its focus at %u", grip.on, grip.reg[0x3a]);
		  CHECK(steady_bytes == (SCENE("steady-off") || SCENE("no-lens") || SCENE("no-rom") || SCENE("iris-gone") || SCENE("iris-off") ? 0u : 16u), "%u bytes of the module's memory", steady_bytes);
		  if (held) { const uint8_t had = grip.reg[0x3a]; CHECK(b2l_camera_command(4, 400, 0, 0) == 0 && grip.reg[0x3a] == 100 && b2l_camera_command(4, 338, 0, 0) == 0 && grip.reg[0x3a] == had, "the focus not told"); } }
		if (SCENE("no-lens")) { CHECK(b2l_camera_command(4, 300, 0, 0) == ENXIO, "a lens that is not there moves"); }
		/* the exposure: into the frame it changes, not before; held to what the sensor can do */
		CHECK(b2l_camera_command(1, 5000, 64, 0) == 0, "the exposure");
		for (unsigned i = 0; i < 6; i++) whole_frame(B2L_CAM_WIDE, B2L_CAM_WIDE);
		CHECK(head.exposure_lines == 5000 && head.gain == 64, "the exposure asked for never comes");
		CHECK(b2l_camera_command(1, 60000, 9999, 0) == 0, "a long exposure");
		for (unsigned i = 0; i < 6; i++) whole_frame(B2L_CAM_WIDE, B2L_CAM_WIDE);
		CHECK(head.exposure_lines == 60000 && head.gain == 512 && head.frame_lines == 60048, "a long exposure: %u, %u, %u", head.exposure_lines, head.gain, head.frame_lines);
		CHECK(b2l_camera_command(1, 8001, 100, 0) == 0, "back (two lines at a time)");
		for (unsigned i = 0; i < 6; i++) whole_frame(B2L_CAM_WIDE, B2L_CAM_WIDE);
		CHECK(head.exposure_lines == 8000, "%u lines of a sensor that counts them by two", head.exposure_lines);
		if (!SCENE("no-lens")) {
			CHECK(b2l_camera_command(4, 288, 0, 0) == 0 && b2l_camera_command(4, 5000, 0, 0) == EINVAL, "the lens"); whole_frame(1, 1);
			/* round 170: a frame says where the lens stood for it: this one's was exposed while it went, and soon there is one that saw it stand */
			CHECK((head.focus & 0x10000) != 0 && ((head.focus & 0xffff) == 288 || (head.focus & 0xffff) == 338) && lens_regs[0][0] == 72 && lens_regs[0][2] == 0, "the lens at %x", head.focus);
			for (unsigned i = 0; i < 3 && head.focus != 288; i++) whole_frame(1, 1);
			CHECK(head.focus == 288, "the lens at %x", head.focus);
		}
		/* round 152, the iris: where the stream begins is known; told to go, with the exposure that goes with it, no frame says one of the two before both are so */
		if (SCENE("iris-gone") || SCENE("iris-off")) {
			CHECK(head.aperture == 0 && b2l_camera_command(5, 24, 0, 0) == ENXIO && !out_high(PERIC0 + 0x80, 6) && !rail_is(B2L_CAM_RAIL_IRIS_MOTOR) && !rail_is(B2L_CAM_RAIL_IRIS_CORE), "an iris that is not there");
			CHECK(said("no answer, status 00: the aperture stays as it is") == SCENE("iris-gone"), "not said");
		} else {
			CHECK(head.aperture == 15 && iris.at == 2 && iris.moves == 1 && said("the iris's processor answers (status 01): f/1.5"), "the iris at %u (%u moves)", head.aperture, iris.moves);
			CHECK(b2l_camera_command(5, 20, 0, 0) == EINVAL && b2l_camera_command(5, 0, 0, 0) == EINVAL && iris.moves == 1, "an aperture there is not");
			if (SCENE("iris-stuck")) { CHECK(b2l_camera_command(5, 24, 12000, 100) == EIO, "a stuck iris"); whole_frame(1, 1); CHECK(head.aperture == 15 && head.exposure_lines == 8000, "the exposure without the iris"); }
			else {
				const uint64_t told_at = now; unsigned between = 0; bool there = false;
				CHECK(b2l_camera_command(5, 24, 20480, 100) == 0 && iris.at == 1 && now - told_at < 3000000, "the iris's order (%llu us)", (unsigned long long)(now - told_at) / 1000);
				for (unsigned i = 0; i < 8; i++) {
					whole_frame(1, 1);
					const bool all = head.time > iris.busy_until + ((uint64_t)head.exposure_lines + b2l_cam_sensors[1].frame_lines) * 1318 && head.exposure_lines == 20480;
					CHECK(head.aperture == 24 ? all : head.aperture == 0xffff && !there, "frame %u says f/%u, exposed for %u lines", i, head.aperture, head.exposure_lines);
					there = there || head.aperture == 24; between += !there;
				}
				CHECK(there && between <= 4, "%u frames between the two", between);
				CHECK(b2l_camera_command(5, 24, 0, 0) == 0 && b2l_camera_command(5, 24, 8000, 100) == 0 && iris.moves == 2, "to where it is"); for (unsigned i = 0; i < 6; i++) whole_frame(1, 1);
				CHECK(head.exposure_lines == 8000 && head.aperture == 24, "the exposure alone");
			}
		}
		CHECK(b2l_camera_command(2, 0, 0, 0) == ENOTSUP, "a kept picture");
		{ const uint64_t from = now; const uint32_t n = frame_seen; steady = true; for (unsigned i = 0; i < 30; i++) whole_frame(1, 1); steady = false; CHECK(frame_seen - n == 30 && now - from < 30 * 34000000ull, "30 frames in %llu ms, %u passed over", (unsigned long long)((now - from) / 1000000), frame_seen - n - 30); }
		/* a reader that is in time finds each frame's end itself */
		CHECK(cam.late <= 2, "%u of %llu frames late", cam.late, (unsigned long long)cam.sequence);
		CHECK(SCENE("base-on") ? base_writes == 0 && said("BUCK1 as found d8 90: on\n") : SCENE("left-on") || (base_writes == 3 && said("BUCK1 as found 58 40: on now") && said("the buck-boost as found 58 2a: on now")), "%u writes to what is always on", base_writes);
		/* a slow reader: the newest frame each time, never one that is being written */
		if (!SCENE("whole")) for (unsigned i = 0; i < 6; i++) { idle(70 + 13 * i); whole_frame(1, 1); }
		{ struct uio u = { (char *)picture, 128 + 2520 * 10 + 7, 0 }; CHECK(b2l_camera_read(&u) == 0 && u.left == 0, "a short buffer"); }
		{ struct uio u = { (char *)picture, 1000, 1 }; CHECK(b2l_camera_read(&u) == EFAULT && !held, "a bad buffer"); }
		const unsigned jumps = lens_jumps, moves = lens_moves;
		b2l_camera_close(); as_before("closed");
		CHECK(!strcmp(history, SCENE("tried-once") ? "1T1S1T1D" : "1S1N1S1D"), "the marks %s", history);
		CHECK(SCENE("no-lens") || (lens_regs[0][0] == 0 && lens_regs[0][2] == 0x20), "the lens is not at rest");
		CHECK(lens_jumps == jumps && (lens_moves > moves + 3 || SCENE("no-lens")), "the lens is thrown to its rest: it knocks");
		CHECK(monitor_calls == (SCENE("domain-off") || SCENE("domain-stays") ? 2u : SCENE("domain-stuck") ? 3u : 0u), "the monitor's calls: %u", monitor_calls);
		CHECK(said("as this boot finds them (a bit each): on 0, ") == !SCENE("left-on"), "the supplies are not told as found");
		/* again: the exposure where it was, and no new mark */
		CHECK(look(128) == 0 && head.exposure_lines == 8000 && head.gain == 100, "the second time: %u lines, gain %u", head.exposure_lines, head.gain);
		CHECK(SCENE("iris-gone") || SCENE("iris-off") || (iris.at == (SCENE("iris-stuck") ? 2 : 1) && cam.iris.now == (SCENE("iris-stuck") ? 0u : 24u)), "the iris not where it was left");
		frame_seen = 0; whole_frame(1, 1);
		idle(9000); as_before("nobody reads"); CHECK(said("nobody reads it") && nhistory == 8, "it stays on with nobody there");
		CHECK(look(128) == 0, "it does not come back"); b2l_camera_close(); as_before("closed again");
		CHECK(lens_writes == (SCENE("no-rom") || SCENE("bad-rom") || SCENE("other-kernel") ? 0u : 2u) && (!SCENE("other-kernel") || shade_reads == 0) && (lens_writes == 0 || (lens_kept[0] == 1 && lens_kept[1] == 1 && shade_reads == 2 * 0x19fc)), "the lens's shade kept %u times, %u bytes read", lens_writes, shade_reads);
		CHECK(SCENE("no-rom") || SCENE("bad-rom") || said("and the module its maker went by: red 1996, blue 2406\n"), "the module gone by");
	} else if (SCENE("harmed") || SCENE("harmed-dma") || SCENE("harmed-all")) {
		/* round 171: a frame that lost something on its way is not given; but no lens goes dark for it */
		CHECK(look(128) == 0, "a frame"); frame_seen = 0;
		for (unsigned i = 0; i < 40; i++) { whole_frame(1, 1); CHECK(SCENE("harmed-all") || frame_seen % 10 != 0, "frame %u is not whole and was given", frame_seen); }
		CHECK(SCENE("harmed-all") ? cam.bad >= 100 && frame_seen >= 150 : cam.bad >= 3 && cam.bad <= 5 && frame_seen <= 48, "%u not given, frame %u", cam.bad, frame_seen);
		b2l_camera_close(); as_before("closed"); CHECK(said("not given for them"), "not said");
	} else if (SCENE("front") || SCENE("tele") || SCENE("ultra")) {
		const uint32_t which = SCENE("front") ? B2L_CAM_FRONT : SCENE("tele") ? B2L_CAM_TELE : B2L_CAM_ULTRA, as = SCENE("ultra") ? B2L_CAM_WIDE : which;
		CHECK(b2l_camera_command(3, as, 0, 0) == 0 && behind_the_domain == 0, "the sensor's choice");
		CHECK(look(128) == 0 && head.sensor == as && head.width == b2l_cam_sensors[which].width, "camera %u's first header", which); sensor_right(which); frame_seen = 0;
		for (unsigned i = 0; i < 8; i++) whole_frame(which, as);
		CHECK(b2l_camera_command(1, 700, 3000, 0) == 0, "its exposure"); for (unsigned i = 0; i < 6; i++) whole_frame(which, as);
		CHECK(head.exposure_lines == 700 && head.gain == (SCENE("front") ? 0x7c0 : 0x200) && head.gain_max == head.gain, "its most gain %u", head.gain);
		/* the longest it is said to take, and it is still a camera: also when it begins with that */
		CHECK(b2l_camera_command(1, 0xffff, 32, 0xffff) == 0, "its longest exposure"); for (unsigned i = 0; i < 5; i++) whole_frame(which, as);
		CHECK(head.frame_lines == head.frame_lines_max && head.exposure_lines == head.frame_lines_max - head.margin, "%u lines of %u, at most %u", head.exposure_lines, head.frame_lines, head.frame_lines_max);
		b2l_camera_close(); as_before("closed with a long exposure"); CHECK(b2l_camera_command(3, as, 0, 0) == 0 && look(128) == 0, "again"); frame_seen = 0; whole_frame(which, as);
		CHECK(head.frame_lines == head.frame_lines_max, "it begins with %u lines", head.frame_lines);
		CHECK((head.focus != 0xffffffffu) == !SCENE("ultra"), "its lens");
		{ static const uint32_t white[3][3] = { { 375, 776 + 771, 468 }, { 356, 773 + 777, 382 }, { 378, 778 + 777, 375 } }; const uint32_t *w = white[SCENE("front") ? 0 : SCENE("tele") ? 1 : 2];
		  CHECK(head.module_red == w[0] * 8192 / w[1] && head.module_blue == w[2] * 8192 / w[1], "its module's white %u, %u", head.module_red, head.module_blue); }
		if (SCENE("tele")) CHECK(said("its middle, as its maker measured it (7 9): moved by 64, 48\n") && sensors[which].reg[0x345] == 164, "its window");
		if (SCENE("tele")) CHECK(head.focus == 510 && head.focus_far == 560 && head.focus_near == 812, "its lens at %u, %u to %u", head.focus, head.focus_far, head.focus_near);
		CHECK(!SCENE("ultra") || (head.lenses == 0x1e), "the lenses %x", head.lenses);
		b2l_camera_close(); as_before("closed");
	} else if (SCENE("switch")) {
		for (unsigned round = 0; round < 3; round++) for (unsigned k = 0; k < 4; k++) {
			static const uint32_t order[4] = { B2L_CAM_WIDE, B2L_CAM_TELE, B2L_CAM_ULTRA, B2L_CAM_FRONT }; unsigned on = 0;
			CHECK(b2l_camera_command(3, order[k], ~0u, 0) == 0 && look(128) == 0 && head.sensor == order[k], "to camera %u", order[k]); frame_seen = 0; whole_frame(order[k], order[k]);
			for (unsigned i = 1; i < B2L_CAM_COUNT; i++) on += sensor_alive(&sensors[i]);
			CHECK(on == 1, "%u cameras on", on);
		}
		CHECK(b2l_camera_command(3, 9, 0, 0) == 0 && look(128) == EIO && b2l_camera_command(3, 0, 0, 0) == 0 && look(128) == EIO, "a camera there is not");
		b2l_camera_close(); as_before("closed"); CHECK(live == 1, "memory: %u pieces", live);
		CHECK(look(128) == 0 && head.sensor == B2L_CAM_WIDE, "the next program does not begin with the wide camera"); b2l_camera_close();
	} else if (SCENE("sixty")) {
		/* sixty a second: asked for before the camera is on, while it runs, through a photograph and back again */
		CHECK(sysctl_b2l_camera_fast() == 0x0a && said("at 60 a second 0xa"), "who can: %x", sysctl_b2l_camera_fast());
		CHECK(b2l_camera_command(6, 24, 0, 0) == EINVAL && b2l_camera_command(6, 60, 0, 0) == 0 && look(128) == 0, "asked for while it is off");
		quick = 0x3160; frame_seen = 0; for (unsigned i = 0; i < 6; i++) whole_frame(1, 1);
		{ const uint64_t from = now; const uint32_t n = frame_seen; for (unsigned i = 0; i < 60; i++) whole_frame(1, 1); CHECK(frame_seen - n == 60 && now - from < 1050000000ull && now - from > 950000000ull, "60 frames (%u) in %llu ms", frame_seen - n, (now - from) / 1000000); }
		CHECK(b2l_camera_command(1, 20000, 100, 0) == 0, "an exposure that does not fit"); for (unsigned i = 0; i < 6; i++) whole_frame(1, 1); CHECK(head.exposure_lines == 20000 && head.frame_lines == 20048, "%u of %u", head.exposure_lines, head.frame_lines);
		CHECK(b2l_camera_command(1, 12592, 100, 0) == 0, "the longest that does"); for (unsigned i = 0; i < 6; i++) whole_frame(1, 1); CHECK(head.exposure_lines == 12592 && head.frame_lines == 12640, "%u of %u", head.exposure_lines, head.frame_lines);
		CHECK(b2l_camera_command(6, 30, 0, 0) == 0 && b2l_camera_command(6, 30, 0, 0) == 0, "thirty again"); quick = 0; for (unsigned i = 0; i < 6; i++) whole_frame(1, 1); CHECK(head.frame_lines == 0x62c0 && head.exposure_lines == 12592 && said("30 frames a second from here on (25280 lines"), "%u lines", head.frame_lines);
		CHECK(b2l_camera_command(1, 25200, 100, 0) == 0, "a dark room"); for (unsigned i = 0; i < 6; i++) whole_frame(1, 1);
		CHECK(b2l_camera_command(6, 60, 0, 0) == 0 && said("60 frames a second from here on"), "while it runs"); quick = 0x3160; for (unsigned i = 0; i < 6; i++) whole_frame(1, 1); CHECK(head.frame_lines == 25248, "the exposure until another is asked for: %u", head.frame_lines);
		CHECK(b2l_camera_command(1, 8000, 100, 0) == 0, "its exposure"); for (unsigned i = 0; i < 6; i++) whole_frame(1, 1); CHECK(head.frame_lines == 12640, "short again: %u", head.frame_lines);
		/* a photograph: every pixel at its own rate, and back to sixty */
		CHECK(b2l_camera_command(3, B2L_CAM_WIDE, 1, 0) == 0 && look(128) == 0, "every pixel"); all = true; frame_seen = 0; for (unsigned i = 0; i < 4; i++) whole_frame(1, 1); CHECK(head.frame_lines == 0x3160 && head.line_ns == 2636, "its frame");
		CHECK(b2l_camera_command(3, B2L_CAM_WIDE, 0, 0) == 0 && look(128) == 0, "back"); all = false; frame_seen = 0; for (unsigned i = 0; i < 6; i++) whole_frame(1, 1); CHECK(head.frame_lines == 12640 && head.line_ns == 1318, "sixty again: %u", head.frame_lines);
		/* a sensor that cannot goes on as it is; one that can has its own table's rate */
		CHECK(b2l_camera_command(3, B2L_CAM_TELE, ~0u, 0) == 0 && look(128) == 0, "the telephoto"); quick = 0; frame_seen = 0; for (unsigned i = 0; i < 6; i++) whole_frame(B2L_CAM_TELE, B2L_CAM_TELE); CHECK(head.frame_lines == 0x0667 && b2l_camera_command(6, 60, 0, 0) == ENOTSUP, "it cannot");
		CHECK(b2l_camera_command(3, B2L_CAM_ULTRA, ~0u, 0) == 0 && look(128) == 0, "the ultra-wide"); quick = 0x0728; frame_seen = 0; for (unsigned i = 0; i < 6; i++) whole_frame(B2L_CAM_ULTRA, B2L_CAM_ULTRA); CHECK(head.frame_lines == 0x0728, "%u lines", head.frame_lines);
		b2l_camera_close(); as_before("closed"); quick = 0; frame_seen = 0; CHECK(look(128) == 0, "the next program"); for (unsigned i = 0; i < 6; i++) whole_frame(1, 1); CHECK(head.frame_lines == 0x62c0, "has thirty a second: %u", head.frame_lines); b2l_camera_close();
		CHECK(b2l_camera_command(6, 60, 0, 0) == 0 && look(128) == 0, "sixty from the start, after thirty"); quick = 0x3160; frame_seen = 0; for (unsigned i = 0; i < 6; i++) whole_frame(1, 1); CHECK(head.frame_lines == 12640, "begins with the frame it had: %u", head.frame_lines); b2l_camera_close();
	} else if (SCENE("sixty-off")) {
		CHECK(sysctl_b2l_camera_fast() == 0 && b2l_camera_command(6, 60, 0, 0) == ENOTSUP && b2l_camera_command(6, 30, 0, 0) == 0 && look(128) == 0, "none can"); for (unsigned i = 0; i < 6; i++) whole_frame(1, 1); CHECK(head.frame_lines == 0x62c0, "%u lines", head.frame_lines); b2l_camera_close();
	} else if (SCENE("absent") || SCENE("wrong-id") || SCENE("held") || SCENE("rail-other") || SCENE("rail-fails") || SCENE("sysmmu-refuses") || SCENE("no-frames") || SCENE("domain-dead") || SCENE("monitor-refuses")) {
		/* tried three times, the reader told to come back while there is one more */
		for (unsigned i = 0; i < 6; i++) { CHECK(look(128) == (i < 2 ? EAGAIN : EIO), "try %u: a frame from nowhere, or no other try", i); as_before("after a failure"); CHECK(files[1][0] == 'N', "a failure leaves '%c' on the disk", files[1][0]); }
		CHECK(!strcmp(history, "1S1N1S1N1S1N"), "the marks %s", history);
		CHECK(said("it has failed, not again in this boot"), "tried without end");
		CHECK(!SCENE("sysmmu-refuses") || dma_frames == 0, "frames without a SysMMU");
		CHECK(!SCENE("absent") || (said("did not start: supplies (chip:register=value) 0:06=9a 0:08=a8 0:07=98 0:03=9c 1:2b=ec 0:05=ac 0:04=a0; the S2MPB03's status 00 00; BUCK1 d8 90, buck-boost d8 2a\n") &&
		    said("did not start: reset pin 1, reads 1; clock pin 2, mux 00000000 divider 00000000 gate 00308000 00000007; the bus reads 1 1; the lens motor: answered\n")), "a sensor that does not answer, and nothing said of what it lives on");
		b2l_camera_close(); as_before("closed");
		if (SCENE("absent")) { CHECK(b2l_camera_command(3, B2L_CAM_FRONT, 0, 0) == 0 && look(128) == 0 && head.lenses == 0x1c, "the front camera pays for the wide one (%x)", head.lenses); b2l_camera_close(); as_before("the front one closed"); }
	} else if (SCENE("no-memory")) {
		/* the kernel's room is full for a while: no failure of the camera's, however often it is asked, and there it is when there is room */
		short_of_it = true;
		for (unsigned i = 0; i < 20; i++) { CHECK(look(128) == EAGAIN, "try %u without memory is not told to come back", i); as_before("without memory"); }
		CHECK(refused == 20 && nhistory == 0 && behind_the_domain == 0, "%u asked, marks '%s': something was begun", refused, history);
		{ const char *once = strstr(lines, "times so far): not now"); CHECK(once && !strstr(once + 1, "times so far): not now"), "said again and again"); }
		CHECK(!said("not again in this boot") && !said("did not start"), "a shortage taken for a failure");
		short_of_it = false;
		CHECK(look(128) == 0 && said("after it was refused 20 times"), "no camera though there is memory again"); b2l_camera_close(); as_before("closed");
		/* and in between two uses */
		short_of_it = true; CHECK(look(128) == EAGAIN, "a frame without memory"); as_before("without memory again");
		short_of_it = false; CHECK(look(128) == 0, "the second time"); b2l_camera_close(); as_before("closed again");
	} else if (SCENE("hard-breaks")) {
		/* it stops in the middle of a table: that start fails, and the next one is by hand */
		CHECK(look(128) == EAGAIN && cam.s == NULL, "a start with half its registers"); as_before("after the controller stopped");
		CHECK(look(128) == 0 && cam.bus.hard == 0, "by hand then"); sensor_right(B2L_CAM_WIDE); frame_seen = 0; for (unsigned i = 0; i < 5; i++) whole_frame(1, 1);
		b2l_camera_close(); as_before("closed");
	} else if (SCENE("panel-off") || SCENE("no-chip")) {
		if (SCENE("no-chip")) { const unsigned moved = pins_touched; idle(130000); CHECK(pins_touched == moved && !said("supplies as this boot"), "pins whose clock nobody opened are touched"); }
		{ const uint64_t from = now; for (unsigned i = 0; i < 6; i++) CHECK(look(128) == (SCENE("panel-off") || i < 2 ? EAGAIN : EIO), "a frame"); CHECK(SCENE("no-chip") || now - from > 500 * NSEC_PER_MSEC, "the reader does not rest"); }
		{ const char *once = strstr(lines, "hangs on it: not now"); CHECK(!SCENE("panel-off") || (once && !strstr(once + 1, "hangs on it: not now")), "said again and again"); }
		as_before("nothing begun"); CHECK(behind_the_domain == 0 && nhistory == 0 && nblocks == 0, "something was touched");
		if (SCENE("panel-off")) { hw_pmu[0x1e04 / 4] = 1; domain_changes(true); hw_cmu[0x1804 / 4] = 1; remember(); CHECK(look(128) == 0, "not when the panel is back"); b2l_camera_close(); as_before("closed"); }
	} else if (SCENE("tele-dies") || SCENE("no-tele-table")) {
		CHECK(look(128) == 0 && head.lenses == 0x1e, "lenses %x", head.lenses);
		CHECK(b2l_camera_command(3, B2L_CAM_TELE, 0, 0) == 0 && look(128) == EIO, "a telephoto that is dead"); as_before("the telephoto failed");
		CHECK(b2l_camera_command(3, B2L_CAM_WIDE, 0, 0) == 0 && look(128) == 0 && head.lenses == 0x0e && sysctl_b2l_camera_lenses() == 0x0e, "the wide camera after it: %x", head.lenses);
		b2l_camera_close(); as_before("closed");
	} else if (SCENE("tried-twice")) {
		CHECK(look(128) == EIO && nhistory == 0 && behind_the_domain == 0 && live <= 1, "a third try, or its memory kept (%u)", live); as_before("not tried");
		CHECK(b2l_camera_command(3, B2L_CAM_FRONT, 0, 0) == 0 && look(128) == 0 && head.lenses == 0x1c, "the front camera pays for the wide one's"); b2l_camera_close(); as_before("closed");
	} else if (SCENE("dma-stuck")) {
		CHECK(look(128) == 0, "a frame"); b2l_camera_close();
		CHECK(live == 2 && hw_sysmmu[0] == 3, "a DMA at work, and its memory given back"); CHECK(!memcmp(pb03_0, pb03, sizeof pb03), "a supply");
		CHECK(look(128) == EIO && said("no camera until the next boot"), "started again over a DMA that is at work"); b2l_camera_close();
	} else if (SCENE("left-on-idle")) {
		CHECK(!all_off(), "nothing was left on"); idle(60000); CHECK(!all_off() && nhistory == 0, "the supplies touched while iOS starts");
		idle(20000); CHECK(all_off(), "a sensor on for the whole of the boot"); as_before("never opened"); CHECK(nhistory == 0 && nblocks == 0 && behind_the_domain == 0, "more than the supplies touched");
	} else if (SCENE("refused-stuck")) {
		/* the monitor does not open the domain, and it does not go off: it is on, and nobody may read in it */
		for (unsigned i = 0; i < 3; i++) CHECK(look(128) == EIO, "a camera behind a domain nobody opened");
		CHECK(behind_the_domain == 0 && monitor_calls == 1 && all_off() && said("neither works nor goes off"), "the closed domain touched");
	} else if (SCENE("iris-test") || SCENE("iris-low") || SCENE("iris-still") || SCENE("iris-mute") || SCENE("iris-dead") || SCENE("steady-loose") || SCENE("steady-mute")) {
		/* round 152: 50 seconds after the start the iris opens, closes and opens, each time to be seen; nothing of it stays on, and no sensor was */
		const uint64_t from = now; idle(5000); bases_stay();
		CHECK(iris.moves == (SCENE("iris-dead") ? 0u : 3u) && iris.at == (SCENE("iris-dead") ? 0 : 2) && now - from >= 5000000000ull, "%u moves", iris.moves); as_before("after the iris's test");
		CHECK(nhistory == 0 && behind_the_domain == 0, "more than the iris was touched");
		CHECK(said("its sensor says 2577 as found, 2578 at f/1.5, 1317 at f/2.4, 2580 at f/1.5 again: it opens and closes\n") == (SCENE("iris-test") || SCENE("steady-loose") || SCENE("steady-mute")) &&
		    said("its sensor says 82 as found, 0 at f/1.5, 978 at f/2.4, 0 at f/1.5 again: it opens and closes\n") == SCENE("iris-low") && said("IT DOES NOT MOVE, and is not used\n") == SCENE("iris-still") &&
		    said("told to move, not seen\n") == SCENE("iris-mute") && said("no answer (status 00), 0 moves of 3") == SCENE("iris-dead"), "what the test says");
		/* round 168: and the lens is sent round once, where the iris moves */
		CHECK(grip.tests == (SCENE("iris-dead") || SCENE("iris-still") ? 0u : 1u) && !grip.on && said("it goes where it is sent (00); too far off 0 and 0 times, by 7 and -12 at the most\n") == (SCENE("iris-test") || SCENE("iris-low") || SCENE("iris-mute")) &&
		    said("IT DOES NOT, and is not used (01)") == SCENE("steady-loose") && said("NOT DONE, and it is not used (ff)") == SCENE("steady-mute"), "what the lens's test says (%u)", grip.tests);
		idle(20000); CHECK(iris.moves == (SCENE("iris-dead") ? 0u : 3u), "tested again");
		CHECK(look(128) == 0, "the camera after it"); frame_seen = 0; for (unsigned i = 0; i < 6; i++) whole_frame(1, 1);
		CHECK(head.aperture == (SCENE("iris-still") || SCENE("iris-dead") ? 0u : 15u), "f/%u after it", head.aperture);
		CHECK(grip.on == (SCENE("iris-test") || SCENE("iris-low") || SCENE("iris-mute")), "held after its test: %d", grip.on);
		b2l_camera_close(); as_before("closed");
	} else if (SCENE("rail-late")) {
		/* the chip does not take the first "off": what is still on as the camera is started is off with it */
		CHECK(look(128) == 0 && said("supply 15 is on already"), "a frame"); b2l_camera_close(); as_before("closed");
	} else if (SCENE("buck-half")) {
		CHECK(b2l_camera_command(3, B2L_CAM_FRONT, 0, 0) == 0 && look(128) == 0 && said("half on"), "a frame of the front camera"); b2l_camera_close(); as_before("closed");
	} else if (SCENE("buck-other")) {
		CHECK(b2l_camera_command(3, B2L_CAM_FRONT, 0, 0) == 0 && look(128) == EAGAIN && look(128) == EAGAIN && look(128) == EIO, "BUCK2 at a voltage of its own"); b2l_camera_close(); as_before("closed");
		CHECK(look(128) == 0, "the wide camera, which has nothing of it"); b2l_camera_close(); as_before("the wide one closed");
	} else if (SCENE("base-other")) {
		/* BUCK1 on at a voltage of nobody's: 1.3 V, as Samsung's kernel makes it; the buck-boost above what it may be: left off */
		CHECK(look(128) == 0 && base_on() && base_writes == 1 && said("BUCK1 as found d8 40: on now") && said("the buck-boost as found 58 71: NOT ON"), "a frame, %u writes", base_writes);
		pb02_0[0x0c] = 0x90; b2l_camera_close(); as_before("closed");
	} else if (SCENE("base-fails")) {
		for (unsigned i = 0; i < 3; i++) { CHECK(look(128) == (i < 2 ? EAGAIN : EIO), "the wide camera without BUCK1"); as_before("after a failure"); }
		CHECK(said("BUCK1 as found 58 40: NOT ON") && said("BUCK1 58 90"), "not said");
		CHECK(b2l_camera_command(3, B2L_CAM_FRONT, 0, 0) == 0 && look(128) == 0, "the front camera, which has nothing of it"); b2l_camera_close(); as_before("the front one closed");
	} else if (SCENE("round")) {
		/* a reader that stays away for so long that the DMA is where it was: never the frame that is being written */
		CHECK(look(128) == 0, "a frame"); frame_seen = 0;
		for (unsigned i = 0; i < 90; i++) { passes(100000000 + i * 1700000); whole_frame(1, 1); }
		b2l_camera_close(); as_before("closed");
	} else if (SCENE("fast-beat")) {
		/* the reader comes just after a frame's end, by the sensor's clock, which is not ours: never one time for two frames */
		CHECK(look(128) == 0, "a frame"); frame_seen = 0;
		for (unsigned i = 0; i < 120; i++) { passes(31500000 + i % 40 * 25000); whole_frame(1, 1); }
		CHECK(cam.late > 5, "%u late: nothing was tried", cam.late); b2l_camera_close(); as_before("closed");
	} else if (SCENE("all") || SCENE("all-other-slot")) {
		/* round 153: for a photograph the sensor gives every pixel, and then the viewfinder's frames again, each of the four */
		for (uint32_t s = 1; s < B2L_CAM_COUNT; s++) {
			const struct b2l_cam_sensor *one = &b2l_cam_sensors[s], *w = &whole_of[s];
			CHECK(b2l_camera_command(3, s, ~0u, 0) == 0 && look(128) == 0 && head.width == one->width && head.whole == 1, "camera %u", s); frame_seen = 0;
			for (unsigned i = 0; i < 70; i++) whole_frame(s, s);
			CHECK(b2l_camera_command(1, one->frame_lines / 3, 64, 0) == 0, "the exposure"); for (unsigned i = 0; i < 6; i++) whole_frame(s, s);
			for (unsigned round = 0; round < 3; round++) {
				const uint32_t lines = head.exposure_lines, long_one = head.frame_lines, resets = sensors[s].told_first; const uint64_t from = now; const unsigned was = live, rails = pb03[5];
				CHECK(b2l_camera_command(3, s, 1, 0) == 0 && look(128) == 0, "every pixel asked for");
				CHECK(now - from < 330 * NSEC_PER_MSEC, "camera %u, time %u: %llu ms until the first", s, round, (unsigned long long)((now - from) / 1000000));
				CHECK(head.width == w->width && head.height == w->height && head.sensor == s && head.whole == 2 && head.focus_far == (one->lens_rom ? head.focus_far : 0), "camera %u gives %ux%u", s, head.width, head.height);
				all = true; frame_seen = 0; said_late = 0; last_whole = 0; for (unsigned i = 0; i < 4; i++) whole_frame(s, s);
				CHECK(head.gain == 64 && head.exposure_lines * (uint64_t)w->line_ns + (s == 1 ? 4 : 1) * w->line_ns > lines * (uint64_t)one->line_ns && (s != 1 || head.exposure_lines % 4 == 0) && head.exposure_lines * (uint64_t)w->line_ns < lines * (uint64_t)one->line_ns + w->line_ns, "%u lines for %u of the other mode's", head.exposure_lines, lines);
				CHECK(sensors[s].reg[0x3012] == (s == 1 ? 2 : sensors[s].reg[0x3012]), "its lines are not read twice");
				CHECK(b2l_camera_command(1, head.exposure_lines / 4, 32, 0) == 0, "a darker one"); for (unsigned i = 0; i < 4; i++) whole_frame(s, s); CHECK(head.gain == 32, "it does not come");
				CHECK(b2l_camera_command(3, s, ~0u, 0) == 0 && look(128) == 0 && head.width == one->width && head.whole == 1 && head.exposure_lines == lines && head.gain == 64 && head.frame_lines == long_one, "back: %u lines of %u, gain %u", head.exposure_lines, head.frame_lines, head.gain);
				all = false; frame_seen = 0; said_late = 0; last_whole = 0; for (unsigned i = 0; i < 5; i++) whole_frame(s, s);
				CHECK(sensors[s].reg[0x3012] == (s == 1), "its lines are still read twice"); CHECK(files[s + 5][0] == 'D' && sensors[s].told_first == resets && live == was + (round == 0) && pb03[5] == rails, "the mark '%c', %u pieces of memory", files[s + 5][0], live);
			}
			CHECK(last_exposure[s].lines == one->frame_lines / 3, "the exposure left for the next stream is %u", last_exposure[s].lines);
		}
		b2l_camera_close(); as_before("closed");
		/* asked for with nothing on, and closed in the middle of it */
		CHECK(b2l_camera_command(3, B2L_CAM_WIDE, 1, 0) == 0 && look(128) == 0 && head.whole == 2, "every pixel from the start");
		/* (what it is given then is in the lines of that mode: none of the viewfinder's business) */
		{ const uint32_t had = last_exposure[1].lines; CHECK(b2l_camera_command(1, 777, 48, 0) == 0 && last_exposure[1].lines == had, "%u lines left for the next stream", last_exposure[1].lines); }
		b2l_camera_close(); as_before("closed in the middle");
		CHECK(look(128) == 0 && head.whole == 1, "the next one begins with every pixel"); b2l_camera_close(); as_before("closed again");
	} else if (SCENE("all-old") || SCENE("all-none") || SCENE("all-off") || SCENE("all-no-memory")) {
		CHECK(look(128) == 0 && head.whole == all_can, "a frame"); frame_seen = 0; for (unsigned i = 0; i < 5; i++) whole_frame(1, 1);
		CHECK(b2l_camera_command(3, 1, 1, 0) == 0 && look(128) == 0 && head.whole == (SCENE("all-old") ? 2 : all_can), "asked for");
		if (SCENE("all-old")) { CHECK(sensors[1].reg[0x3012] == 1 && said("read once"), "an old one told to read twice"); all = true; last_whole = 0; }
		frame_seen = 0; for (unsigned i = 0; i < 5; i++) whole_frame(1, 1); b2l_camera_close(); as_before("closed");
	} else if (SCENE("all-fails") || SCENE("all-lost")) {
		/* what does not work costs one restart, and is not tried again */
		CHECK(look(128) == 0, "a frame"); frame_seen = 0; for (unsigned i = 0; i < 70; i++) whole_frame(1, 1);
		CHECK(b2l_camera_command(3, 1, 1, 0) == 0, "asked for"); if (SCENE("all-lost")) { CHECK(look(128) == 0 && head.whole == 2, "there"); lost = true; }
		CHECK(look(128) == EAGAIN, "no frames, and it is not said"); as_before("after it"); lost = false; CHECK(files[6][0] == 'N', "'%c' on the disk", files[6][0]);
		all_can = false; CHECK(look(128) == 0 && head.whole == 0 && head.width == 2016 && failures[1] == 0, "the viewfinder does not come back"); frame_seen = 0; last_whole = 0; for (unsigned i = 0; i < 5; i++) whole_frame(1, 1);
		CHECK(b2l_camera_command(3, 1, 1, 0) == 0 && look(128) == 0 && head.whole == 0, "tried again"); b2l_camera_close(); as_before("closed");
	} else if (SCENE("all-goes-off")) {
		CHECK(look(128) == 0 && b2l_camera_command(3, 1, 1, 0) == 0, "a frame"); off_at = now + 60 * NSEC_PER_MSEC; int e = 0; while (off_at != 0 && e == 0) e = look(128);
		b2l_camera_quiesce(); CHECK(all_off() && !held && !said("not known to be off"), "a camera on in a phone that goes off");
		for (unsigned i = 0; i < nblocks; i++) if (blocks[i].used && blocks[i].bytes > 1000000) { blocks[i].used = false; live--; } as_before("going off");
	} else if (SCENE("black")) {
		CHECK(look(128) == 0, "a frame"); frame_seen = 0; whole_frame(1, 1); CHECK(said("black 80; exposure"), "the log says another black level than the frames"); b2l_camera_close();
	} else if (SCENE("slow-copy")) {
		CHECK(look(128) == 0, "a frame"); frame_seen = 0; for (unsigned i = 0; i < 5; i++) whole_frame(1, 1);
		slow = 110 * NSEC_PER_MSEC; CHECK(look(sizeof picture) == EAGAIN, "a frame with a part of a newer one in it");
		slow = 60 * NSEC_PER_MSEC; frame_seen = 0; { const int e = look(128 + 2520 * 1512); CHECK(e == 0, "a frame copied in time: %d", e); } whole_frame(1, 1);
		/* with frames of 86 ms there is more time */
		CHECK(b2l_camera_command(1, 65000, 32, 0) == 0, "a long exposure"); for (unsigned i = 0; i < 6; i++) whole_frame(1, 1);
		slow = 180 * NSEC_PER_MSEC; { const int e = look(128 + 2520 * 1512); CHECK(e == 0, "a frame copied in the time there is: %d", e); } b2l_camera_close(); as_before("closed"); CHECK(said(" 1 overtaken"), "not counted");
	} else if (SCENE("hiccup")) {
		/* no frames for a while: the reader is told to come back, and they are there again; before two seconds of them and after */
		CHECK(look(128) == 0, "a frame"); for (unsigned i = 0; i < 5; i++) whole_frame(1, 1);
		for (unsigned round = 0; round < 6; round++) {
			lost = true; CHECK(look(128) == EAGAIN, "round %u: a fault, and no other try", round); as_before("after a fault"); lost = false;
			CHECK(look(128) == 0, "round %u: it does not come back", round); frame_seen = 0; for (unsigned i = 0; i < 70; i++) whole_frame(1, 1);
		}
		CHECK(files[1][0] == 'D', "'%c' on the disk", files[1][0]); b2l_camera_close(); as_before("closed");
		lost = true; for (unsigned i = 0; i < 5; i++) CHECK(look(128) == (i < 2 ? EAGAIN : EIO), "try %u", i);
	} else if (SCENE("tele-hiccup")) {
		/* a telephoto that has given frames is there: one start that fails (a bus kept waiting, boot 157) does not cost it the day */
		CHECK(b2l_camera_command(3, B2L_CAM_TELE, 0, 0) == 0 && look(128) == 0, "a frame"); frame_seen = 0; for (unsigned i = 0; i < 70; i++) whole_frame(B2L_CAM_TELE, B2L_CAM_TELE);
		b2l_camera_close(); as_before("closed");
		lost = true; for (unsigned i = 0; i < 2; i++) CHECK(b2l_camera_command(3, B2L_CAM_TELE, 0, 0) == 0 && look(128) == EAGAIN && sysctl_b2l_camera_lenses() == 0x1e, "try %u: gone after one fault", i); lost = false;
		CHECK(look(128) == 0 && head.sensor == B2L_CAM_TELE, "it does not come back"); frame_seen = 0; for (unsigned i = 0; i < 70; i++) whole_frame(B2L_CAM_TELE, B2L_CAM_TELE); b2l_camera_close(); as_before("closed again");
		lost = true; for (unsigned i = 0; i < 4; i++) CHECK(b2l_camera_command(3, B2L_CAM_TELE, 0, 0) == 0 && look(128) == (i < 2 ? EAGAIN : EIO), "try %u of a dead one", i);
		CHECK(sysctl_b2l_camera_lenses() == 0x0e, "a dead one still offered");
	} else if (SCENE("fails-then-hangs")) {
		/* the first start ends early and well, the next one reaches the hardware: were the phone to hang there the disk would say so (mark_there) */
		absent = true; CHECK(look(128) == EAGAIN, "a sensor that does not answer"); absent = false; CHECK(files[1][0] == 'N', "'%c'", files[1][0]);
		CHECK(look(128) == 0 && files[1][0] == 'S', "the next start leaves '%c'", files[1][0]); b2l_camera_close(); as_before("closed at once");
		CHECK(files[1][0] == 'N' && !marked[1], "a start of no time at all is taken for a good one: '%c'", files[1][0]);
	} else if (SCENE("goes-off-starting")) {
		/* another processor begins to switch the phone off at some moment of a start, or of the wait for a frame: who has the lock lets go of it soon, with everything off */
		unsigned in_start = 0; uint64_t longest = 0;
		for (uint64_t ms = 1; ms < 1200; ms += ms < 330 ? 7 : 47) {
			const unsigned marks = nhistory; const uint64_t at = now + ms * NSEC_PER_MSEC; int e = 0;
			lines_at = 0; lines[0] = '\0'; off_at = at; while (off_at != 0 && e == 0) e = look(128);
			in_start += !said("S5K2L4 on");
			longest = now - at > longest ? now - at : longest; CHECK(now >= at && now - at < 60 * NSEC_PER_MSEC, "%llu ms into a start: %llu ms more", (unsigned long long)ms, (unsigned long long)((now - at) / 1000000));
			b2l_camera_quiesce(); CHECK(now - at < 700 * NSEC_PER_MSEC && all_off() && live <= 2 && !held, "%llu ms into a start: a camera on in a phone that goes off", (unsigned long long)ms);
			CHECK(!said("not known to be off") && failures[1] == 0 && nhistory - marks <= 4, "it counts as a failure");
			for (unsigned i = 0; i < nblocks; i++) if (blocks[i].used && blocks[i].bytes > 1000000) { blocks[i].used = false; live--; } /* (the memory goes with the phone) */
			as_before("going off");
			halting = phone_going_off = false; now += NSEC_PER_SEC; if (nblocks > 50) nblocks = 1;
			memset(files, 0, sizeof files); memset(file_there, 0, sizeof file_there);
		}
		CHECK(in_start > 30, "%u of them during a start", in_start); printf("the longest until all is off: %llu ms; ", (unsigned long long)(longest / 1000000));
	} else if (SCENE("goes-off")) {
		CHECK(look(128) == 0, "a frame"); phone_going_off = true; const unsigned marks = nhistory; const uint64_t from = now;
		b2l_camera_quiesce(); CHECK(now - from < 600 * NSEC_PER_MSEC && nhistory == marks, "%llu ms", (unsigned long long)((now - from) / 1000000));
		bases_stay();
		CHECK(!memcmp(pmu0, hw_pmu, sizeof pmu0) && !memcmp(pb03_0, pb03, sizeof pb03) && !memcmp(pb02_0, pb02, sizeof pb02) && !dma_running, "a camera on in a phone that is off");
		{ const unsigned spoken = buses[0].messages, behind = behind_the_domain; CHECK(look(128) == EIO && buses[0].messages == spoken && behind_the_domain == behind, "switched on again"); }
	} else if (SCENE("goes-off-busy")) {
		CHECK(look(128) == 0, "a frame"); lock_kept = true; const uint64_t from = now; b2l_camera_quiesce(); CHECK(now - from < 700 * NSEC_PER_MSEC && now - from > 300 * NSEC_PER_MSEC, "the phone waits %llu ms for a camera", (unsigned long long)((now - from) / 1000000)); lock_kept = false;
	} else CHECK(false, "no scene %s", scene);
end:
	CHECK(checks > 10, "nothing was checked");
	if (wrong) printf("%s", lines);
	printf("%s: %u checks, %u wrong\n", scene, checks, wrong);
	return wrong != 0;
}
