/* SPDX-License-Identifier: BSD-2-Clause
 * The chip's own safety nets, put up once a start and fed (b2l_guard.h; round 171).
 *
 * One thread. It says why the phone started, starts the watchdog, then, once its mark is on the disk (bsd/dev/b2l_try.h: a kernel that
 * stops under it twice leaves it out), the rest; and from then on it only feeds the watchdog, every 8 of its 30 seconds. A
 * processor, or all of them, that waits for ever ends in a restart, as on an iPhone, and the next start's log says so.
 *
 * Who runs with the interrupts off for long tells b2l_guard_feed(), or b2l_guard_stop() when nobody is to come back: the end
 * of a panic and a phone switched off on its charger.
 *
 * Boot arguments: b2l_watchdog=0, b2l_bus_watch=0 (1: only looked at), b2l_droop=0 (1: only looked at), b2l_llc=0 (the cache before the
 * memory left as it is; otherwise whose it is, 1: the small and middle processors', as stock).
 */
#include <IOKit/IOLib.h>
#include <kern/clock.h>
#include <kern/sched_prim.h>
#include <kern/thread.h>
#include <machine/machine_routines.h>
#include <pexpert/pexpert.h>
#include <arm64/b2l_diag.h>
#include <arm64/b2l_early.h>
#include "b2l_acpm.h"
#include "b2l_guard.h"
#include "b2l_power.h"

extern "C" vm_offset_t ml_io_map(vm_offset_t, vm_size_t);
extern "C" bool b2l_try_begin(const char *path);        /* bsd/dev/b2l_try.c */
extern "C" void b2l_try_end(const char *path);
extern "C" void thread_set_thread_name(thread_t, const char *);
extern "C" int b2l_fb_display_is_off(void);
extern "C" bool b2l_power_started(uint32_t was[3]);     /* B2LPower.cpp */
extern "C" int b2l_pmic_rw(uint32_t type, uint32_t reg, uint32_t func, uint8_t *v);
extern "C" int b2l_pmic_droop(bool set, uint8_t *was);  /* B2LMali.cpp */
extern "C" void b2l_guard_start(void);
extern "C" void b2l_guard_feed(void);
extern "C" void b2l_guard_stop(void);
extern "C" void b2l_guard_before_restart(void);
extern "C" void b2l_guard_panic(void);

#define B2L_GUARD_MARK          "/private/var/.b2l-guard"
#define B2L_GUARD_TRIAL_MS      5000
#define B2L_ACPM_SRAM           0x02039000u
#define B2L_ACPM_BOX            0x15900000u
#define B2L_HOLDERS             0x12c00u        /* in that memory: who keeps the chip and the memory awake */

/* Every page these registers are in, mapped before anything needs them: the end of a panic maps nothing. */
static struct { uint32_t page; vm_offset_t va; } gPages[96];

static uintptr_t
guardPlace(uint32_t at, bool may)
{
	const uint32_t page = at & ~0x3fffu;
	unsigned i = 0;

	while (i < sizeof(gPages) / sizeof(gPages[0]) && gPages[i].va != 0 && gPages[i].page != page) {
		i++;
	}
	if (i == sizeof(gPages) / sizeof(gPages[0]) || (gPages[i].va == 0 && !may)) {
		return 0;
	}
	if (gPages[i].va == 0) {
		gPages[i].page = page;
		gPages[i].va = ml_io_map(page, 0x4000);
	}
	return (uintptr_t)gPages[i].va + (at - page);
}

static uint32_t
guardRead(void *ctx, uint32_t at)
{
	const uintptr_t place = guardPlace(at, ctx == NULL);
	return place != 0 ? *(volatile uint32_t *)place : 0;
}

static void
guardWrite(void *ctx, uint32_t at, uint32_t value)
{
	const uintptr_t place = guardPlace(at, ctx == NULL);
	if (place != 0) {
		*(volatile uint32_t *)place = value;
		__asm__ volatile("dsb sy" ::: "memory");
	}
}

static const struct b2l_guard_io guardIO = { NULL, guardRead, guardWrite };
static const struct b2l_guard_io guardIOMapped = { &gPages, guardRead, guardWrite };    /* maps nothing new */

/* The power firmware's memory and its doorbell, for the one channel nobody else uses. */
static volatile uint8_t *gSram, *gBox;
static uint32_t sramRead(void *, uint32_t at) { return *(volatile uint32_t *)(gSram + at); }
static void sramWrite(void *, uint32_t at, uint32_t v) { *(volatile uint32_t *)(gSram + at) = v; __asm__ volatile("dsb sy" ::: "memory"); }
static void boxWrite(void *, uint32_t at, uint32_t v) { *(volatile uint32_t *)(gBox + at) = v; __asm__ volatile("dsb sy" ::: "memory"); }
static void boxWait(void *, uint32_t us) { IODelay(us); }
static const struct b2l_acpm_io acpmIO = { NULL, sramRead, sramWrite, boxWrite, boxWait };
static struct b2l_acpm_channel gLLC;
static volatile bool gLLCOpen, gLLCOn, gFed;

/* 0..: what it answered; -1: it did not, or it says no. */
static int
llcCall(uint32_t word)
{
	uint32_t cmd[4] = { word, 0, 0, 0 };

	if (!gLLCOpen || !b2l_acpm_call(&acpmIO, &gLLC, cmd) || b2l_llc_error(cmd[1]) != 0) {
		return -1;
	}
	return (int)b2l_llc_data(cmd[1]);
}

static void
cacheUp(int whose)
{
	gLLCOpen = b2l_acpm_open(&acpmIO, B2L_LLC_CHANNEL, &gLLC) != 0;
	const uint32_t before = guardRead(NULL, B2L_LLC_STATE);
	const int on = llcCall(B2L_LLC_ASK_ON), region = llcCall(B2L_LLC_ASK_WHOSE);
	int asked = 0, set = 0;

	if (gLLCOpen && whose > 0 && whose < 9 && (region != whose || on != 1)) {
		asked = 1;
		set = llcCall(B2L_LLC_WHOSE(whose)) >= 0 && llcCall(B2L_LLC_ON) >= 0;
	}
	gLLCOn = !(guardRead(NULL, B2L_LLC_STATE) & B2L_LLC_STATE_OFF);
	b2l_diag_record("B2L GUARD: the 2 MB before the memory: channel %s, it was %s (0x%x; the firmware says on %d, whose %d); %s, now %s, whose %d\n",
	    gLLCOpen ? "open" : "NOT THERE", before & B2L_LLC_STATE_OFF ? "OFF" : "on", before, on, region,
	    !asked ? "left so" : set ? "set as stock's" : "IT SAID NO", gLLCOn ? "on" : "off", llcCall(B2L_LLC_ASK_WHOSE));
}

static void
watchersUp(int may)
{
	unsigned from = 0, told = 0, on = 0;
	struct b2l_watch_said s;

	while (told < 6 && b2l_watch_next(&guardIO, &from, &s)) {
		told++;
		b2l_diag_record("B2L GUARD: kept by the interconnect from before this start: %s, %s: %s, address 0x%llx (0x%x 0x%x)\n", s.end, s.kind, s.why,
		    s.address, s.info, s.more);
	}
	for (unsigned i = 0; i < B2L_WATCH_ENDS; i++) {
		on += guardRead(NULL, b2l_watch_ends[i].at + B2L_WATCH_ON) & 1u;
	}
	if (may < 2) {
		b2l_diag_record("B2L GUARD: %u of the interconnect's %u ends count the time of an answer, left so\n", on, B2L_WATCH_ENDS);
		return;
	}
	const struct b2l_watch_end_found f = b2l_watch_start(&guardIO);
	b2l_diag_record("B2L GUARD: of the interconnect's %u ends %u counted the time of an answer as stock has them, %u do now, %u did not take it\n",
	    B2L_WATCH_ENDS, f.counted, f.set, f.refused);
}

static void
heatLook(void)
{
	static const struct { uint32_t unit; uint8_t sensor; const char *name; } of[] = {
		{ B2L_TMU_CPUS, 6, "the large processors" }, { B2L_TMU_CPUS, 5, "the middle ones" }, { B2L_TMU_CPUS, 4, "the small ones" },
		{ B2L_TMU_REST, 1, "the GPU" },
	};
	for (unsigned i = 0; i < sizeof(of) / sizeof(of[0]); i++) {
		const struct b2l_tmu_state s = b2l_tmu_look(&guardIO, of[i].unit, of[i].sensor);
		b2l_diag_record("B2L GUARD: %s: %d degrees, the last mark %d, the unit %s, its own switch-off %s (0x%x)\n", of[i].name, s.now_c, s.hottest_c,
		    s.on ? "runs" : "IS OFF", s.trips ? "armed" : "NOT ARMED", s.control);
	}
}

static void
droopUp(int may)
{
	uint8_t was = 0;
	const int chip = b2l_pmic_droop(may > 1, &was);
	const bool before = b2l_droop_armed(&guardIO);
	const uint32_t w[4] = { guardRead(NULL, b2l_droop_at[0]), guardRead(NULL, b2l_droop_at[1]), guardRead(NULL, b2l_droop_at[2]),
		                guardRead(NULL, b2l_droop_at[3]) };
	const bool now = before || (may > 1 && chip == 0 && b2l_droop_arm(&guardIO));

	b2l_diag_record("B2L GUARD: the clocks halved when the battery's voltage falls: it was %s (the chip 0x%x, 0x%x 0x%x 0x%x 0x%x), now %s%s\n",
	    before ? "on" : "OFF", was, w[0], w[1], w[2], w[3], now ? "on" : "off", chip == 0 ? "" : "; THE POWER CHIP DID NOT ANSWER");
}

/* Who keeps the memory awake, by the power firmware's own count: audio, voice and modem have a line each. */
static void
holders(const char *when)
{
	static const struct { uint8_t line; const char *name; } who[] = { { 42, "modem" }, { 44, "audio" }, { 46, "voice" }, { 48, "processors" } };
	uint32_t flags = sramRead(NULL, B2L_HOLDERS + 10 * 16 + 12);

	b2l_diag_record("B2L GUARD: %s: the chip went down %u times (%u cut short), the memory %u; asking for the memory now: %u (mask 0x%x)\n", when,
	    sramRead(NULL, B2L_HOLDERS + 16 * 16 + 12), sramRead(NULL, B2L_HOLDERS + 16 * 16 + 8), sramRead(NULL, B2L_HOLDERS + 17 * 16 + 12),
	    flags >> 24, flags >> 16 & 0xffu);
	for (unsigned i = 0; i < sizeof(who) / sizeof(who[0]); i++) {
		const uint32_t at = B2L_HOLDERS + who[i].line * 16u;
		b2l_diag_record("B2L GUARD: %s's hold on the memory: since %u, let go at %u, %u times, %u ticks in all\n", who[i].name, sramRead(NULL, at + 8),
		    sramRead(NULL, at + 12), sramRead(NULL, at + 24), sramRead(NULL, at + 28));
	}
}

static uint64_t
nowS(void)
{
	uint64_t ns = 0;
	absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
	return ns / NSEC_PER_SEC;
}

static void
guardMain(void *unused __unused, wait_result_t result __unused)
{
	int dog = 1, bus = 2, droop = 2, cache = B2L_LLC_SMALL_AND_MIDDLE;
	uint32_t was[3] = { 0, 0, 0 };
	uint64_t dark = 0;
	unsigned told = 0;

	PE_parse_boot_argn("b2l_watchdog", &dog, sizeof(dog));
	PE_parse_boot_argn("b2l_bus_watch", &bus, sizeof(bus));
	PE_parse_boot_argn("b2l_droop", &droop, sizeof(droop));
	PE_parse_boot_argn("b2l_llc", &cache, sizeof(cache));
	gSram = (volatile uint8_t *)ml_io_map(B2L_ACPM_SRAM, B2L_ACPM_SRAM_BYTES);
	gBox = (volatile uint8_t *)ml_io_map(B2L_ACPM_BOX, 0x4000);
	if (b2l_power_started(was)) {
		b2l_diag_record("B2L GUARD: why this start: %s (0x%x; left for the boot chain 0x%x 0x%x)\n", b2l_reset_cause(was[0]), was[0], was[1], was[2]);
	}
	{
		uint8_t on = 0, off = 0;
		char came[120], went[120];
		if (b2l_pmic_rw(1, B2L_POWER_ON_WHY, 0, &on) == 0 && b2l_pmic_rw(1, B2L_POWER_OFF_WHY, 0, &off) == 0) {
			b2l_power_why(on, false, came, sizeof(came));
			b2l_power_why(off, true, went, sizeof(went));
			b2l_diag_record("B2L GUARD: the power chip: switched on by%s (0x%02x); before that off by%s (0x%02x)\n", on ? came : " nothing it says", on,
			    off ? went : " nothing it says", off);
		}
	}
	if (dog) {
		const bool runs = b2l_wdt_start(&guardIO);
		__atomic_store_n(&gFed, runs, __ATOMIC_RELEASE);
		IOSleep(1000);
		const uint32_t left = guardRead(NULL, B2L_WDT_COUNT);
		b2l_diag_record("B2L GUARD: the watchdog %s, %u s; after one second it counts %u of %u\n", !runs ? "DOES NOT TAKE IT" :
		    left < B2L_WDT_TICKS ? "runs" : "IS SET BUT STANDS STILL", B2L_WDT_SECONDS, left, B2L_WDT_TICKS);
		b2l_guard_feed();
	}
	if (b2l_try_begin(B2L_GUARD_MARK)) {
		heatLook();
		if (bus) {
			watchersUp(bus);
		}
		if (droop) {
			droopUp(droop);
		}
		cacheUp(cache);
		holders("at the start");
		IOSleep(B2L_GUARD_TRIAL_MS);
		b2l_try_end(B2L_GUARD_MARK);
	} else {
		b2l_diag_record("B2L GUARD: left out but for the watchdog: this kernel stopped under it twice\n");
	}
	for (;;) {
		b2l_guard_feed();
		if (!b2l_fb_display_is_off()) {
			dark = 0;
		} else if (dark == 0) {
			dark = nowS();
		} else if ((told == 0 && nowS() - dark > 60) || (told == 1 && nowS() - dark > 900)) {
			holders(told++ == 0 ? "after a minute in the dark" : "after a quarter of an hour in the dark");
		}
		/* (seconds early or late are the same to it: woken together with whoever else is) */
		assert_wait_timeout_with_leeway((event_t)&gFed, THREAD_UNINT, TIMEOUT_URGENCY_SYS_BACKGROUND, B2L_WDT_FEED_SECONDS, 6, NSEC_PER_SEC);
		thread_block(THREAD_CONTINUE_NULL);
	}
}

extern "C" void
b2l_guard_start(void)
{
	static volatile UInt32 started;
	thread_t thread;

	if (OSCompareAndSwap(0, 1, &started) && kernel_thread_start(&guardMain, NULL, &thread) == KERN_SUCCESS) {
		thread_set_thread_name(thread, "b2l guard");
		thread_deallocate(thread);
	}
}

/* From anywhere, with the interrupts off too. */
extern "C" void
b2l_guard_feed(void)
{
	if (__atomic_load_n(&gFed, __ATOMIC_ACQUIRE)) {
		b2l_wdt_feed(&guardIOMapped);
	}
}

extern "C" void
b2l_guard_stop(void)
{
	if (__atomic_exchange_n(&gFed, false, __ATOMIC_ACQ_REL)) {
		b2l_wdt_stop(&guardIOMapped);
	}
}

/* What that cache holds goes to the memory before the chip restarts, as stock does. It answers within milliseconds or not at all. */
extern "C" void
b2l_guard_before_restart(void)
{
	b2l_guard_feed();
	if (gLLCOn) {
		(void)llcCall(B2L_LLC_EMPTY);
	}
}

/*
 * In a panic whose first record is on the disk already: what the hardware kept of it. The M4's own error registers are read only on
 * one, the standard ones only on the others.
 */
extern "C" void
b2l_guard_panic(void)
{
	unsigned from = 0;
	struct b2l_watch_said s;
	uint64_t midr = 0, a = 0, b = 0, c = 0;

	b2l_guard_feed();
	for (unsigned told = 0; told < 6 && b2l_watch_next(&guardIOMapped, &from, &s); told++) {
		b2l_early_trace("B2L PANIC BUS: %s, %s: %s, address 0x%llx (0x%x 0x%x)\n", s.end, s.kind, s.why, s.address, s.info, s.more);
	}
	__asm__ volatile("mrs %0, midr_el1" : "=r"(midr));
	if ((midr >> 24 & 0xff) == 0x53) {
#define B2L_M4(x, y) __asm__ volatile("mrs %0, " x "\n\tmrs %1, " y : "=r"(a), "=r"(b))
		B2L_M4("S3_1_C15_C2_0", "S3_1_C15_C2_4");
		b2l_early_trace("B2L PANIC M4: fetch %llx %llx", a, b);
		B2L_M4("S3_1_C15_C2_1", "S3_1_C15_C2_5");
		b2l_early_trace(" load/store %llx %llx", a, b);
		B2L_M4("S3_1_C15_C2_2", "S3_1_C15_C2_6");
		b2l_early_trace(" table walk %llx %llx", a, b);
		B2L_M4("S3_1_C15_C2_3", "S3_1_C15_C2_7");
		b2l_early_trace(" L2 %llx %llx\n", a, b);
#undef B2L_M4
	} else {
		for (uint64_t which = 0; which < 2; which++) {
			__asm__ volatile("msr S3_0_C5_C3_1, %3\n\tisb\n\tmrs %0, S3_0_C5_C4_2\n\tmrs %1, S3_0_C5_C4_3\n\tmrs %2, S3_0_C5_C5_0" : "=r"(a),
			    "=r"(b), "=r"(c) : "r"(which));
			b2l_early_trace("B2L PANIC %s: status %llx address %llx more %llx\n", which == 0 ? "CORE" : "CLUSTER", a, b, c);
		}
	}
	/* the power firmware's own last words: a head, some text, a number */
	if (gSram != NULL) {
		const uint32_t front = sramRead(NULL, B2L_ACPM_INITDATA + 0x38), data = sramRead(NULL, B2L_ACPM_INITDATA + 0x3c),
		    size = sramRead(NULL, B2L_ACPM_INITDATA + 0x40), many = sramRead(NULL, B2L_ACPM_INITDATA + 0x44);
		if (size >= 12 && size <= 64 && (size & 3) == 0 && many != 0 && many <= 4096 && (data & 3) == 0 &&
		    (uint64_t)data + (uint64_t)size * many <= B2L_ACPM_SRAM_BYTES && front < B2L_ACPM_SRAM_BYTES - 4 && (front & 3) == 0) {
			const uint32_t at = sramRead(NULL, front) % many;
			for (unsigned i = many < 12 ? many : 12; i > 0; i--) {
				const uint32_t e = data + (at + many - i) % many * size;
				char text[57];
				unsigned n = 0;
				for (; n < size - 8 && n < sizeof(text) - 1; n++) {
					const char ch = (char)(sramRead(NULL, (e + 4 + n) & ~3u) >> (n % 4 * 8));
					text[n] = ch >= 32 && ch < 127 ? ch : ' ';
				}
				text[n] = '\0';
				b2l_early_trace("B2L PANIC POWER: %x %s %x\n", sramRead(NULL, e), text, sramRead(NULL, e + size - 4));
			}
		}
	}
}
