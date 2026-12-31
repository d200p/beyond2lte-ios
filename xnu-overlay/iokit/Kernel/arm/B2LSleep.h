/* SPDX-License-Identifier: BSD-2-Clause
 * The phone's sleep (round 177): the part of B2LPlatformExpert.cpp that does it. The rules, and why it is of this kind: b2l_sleep.h.
 *
 * The way is the kernel's own. iOS asks for it (powerd, some seconds after nothing holds the phone awake), the root domain tells the
 * programs and stops them, and calls sleepKernel(); on an iPhone that switches the processors off, here it waits. Whoever has a reason
 * calls b2l_sleep_end(), and the root domain wakes the system as it does on an iPhone. The programs see the time that has gone by as
 * one long wait: the clocks never stopped, so what was due in the meantime is due at once.
 *
 * The root domain's own watchdog is stopped for as long as this waits, as for an iPhone's sleep. The chip's (B2LGuard.cpp) is not: its
 * thread goes on feeding it, and if the kernel does not run any more it starts the phone again within 30 s.
 */
#ifndef B2L_SLEEP_DRIVER_H
#define B2L_SLEEP_DRIVER_H
#include <IOKit/IOMessage.h>
#include <IOKit/pwr_mgt/IOPMPrivate.h>
#include <IOKit/pwr_mgt/RootDomain.h>
#include "b2l_sleep.h"

#define B2L_CHIP_MARK_PATH      "/usr/local/lib/.b2l-chip-rest"

extern "C" {
int b2l_fb_display_is_off(void);                /* B2LFramebuffer.cpp */
int b2l_dark_drew_lately(void);                 /* B2LMali.cpp: a car's screen */
int b2l_battery_cable(void);                    /* B2LBattery.cpp */
int b2l_bt_linked(void);                        /* B2LBluetooth.cpp */
bool b2l_audio_rests(void);                     /* B2LAudio.h */
bool b2l_audio_memory(bool wanted);
bool b2l_camera_streams(void);                  /* bsd/dev/b2l_camera.c */
bool b2l_chip_rest(bool on);                    /* B2LCPU.cpp */
void b2l_chip_rested(uint32_t out[5]);
bool b2l_try_begin(const char *path);           /* bsd/dev/b2l_try.c */
void b2l_try_end(const char *path);
bool b2l_try_done(const char *path);
void b2l_try_forget(const char *path);
void clock_get_calendar_microtime(clock_sec_t *secs, clock_usec_t *microsecs);

bool b2l_sleep_may(void);                       /* IOPMrootDomain.cpp asks, patch 0117 */
void b2l_sleep_end(const char *why);
bool b2l_sleeping(void);
void b2l_sleep_look(unsigned percent, unsigned milliwatts);
void b2l_sleep_ask(uint32_t seconds, bool chip);
}

/* 0 awake, 1 the programs are being told, 2 they stand still */
static volatile uint32_t gSleepStage;
static const char *volatile gSleepEnd;          /* why it is over; set once */
static uint32_t gSleepOn;                       /* b2l_sleep: 0 never, 1 the programs, 2 and the chip */
static volatile uint32_t gSleepLow, gSleepDarkAt, gSleepAskedAt, gSleepAskedFor, gSleepAskedChip;
static bool gSleepOnce;                         /* the one under way is the console's */
static uint32_t gSleepOverAt, gSleepApart = B2L_SLEEP_APART_S, gSleeps;
static int64_t gSleepWake[B2L_WAKES];           /* seconds since 1970, as powerd gave them */
static uint32_t gSleepAfter;
static uint64_t gSleepDrawn;                    /* the gauge's readings of one sleep, added up; under no lock: the battery's timer alone writes */
static volatile uint32_t gSleepReadings;

static uint32_t
sleepUptime(void)
{
	uint64_t ns = 0;

	absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
	return (uint32_t)(ns / NSEC_PER_SEC);
}

static const char *
sleepNot(void)
{
	const uint32_t now = sleepUptime(), dark = gSleepDarkAt, asked = gSleepAskedAt;
	const struct b2l_sleep_state s = {
		.on = gSleepOn != 0,
		.asked = gSleepOnce || (asked != 0 && now - asked < B2L_SLEEP_ASKED_FOR_S),
		.lit = !b2l_fb_display_is_off(),
		.car = b2l_dark_drew_lately() != 0,
		.linked = b2l_bt_linked() != 0,
		.sound = !b2l_audio_rests(),
		.camera = b2l_camera_streams(),
		.low = gSleepLow != 0,
		.cable = b2l_battery_cable(),
		.up_s = now,
		.dark_s = dark != 0 ? now - dark : 0,
		.since_s = gSleepOverAt != 0 ? now - gSleepOverAt : UINT32_MAX,
		.apart_s = gSleepApart,
	};

	return b2l_sleep_not(&s);
}

bool
b2l_sleep_may(void)
{
	return sleepNot() == nullptr;
}

bool
b2l_sleeping(void)
{
	return __atomic_load_n(&gSleepStage, __ATOMIC_ACQUIRE) == 2;
}

/* From anywhere, an interrupt too. `why' stays: a constant. */
void
b2l_sleep_end(const char *why)
{
	const char *none = nullptr;

	if (__atomic_load_n(&gSleepStage, __ATOMIC_ACQUIRE) != 0 &&
	    __atomic_compare_exchange_n(&gSleepEnd, &none, why, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
		thread_wakeup((event_t)&gSleepEnd);
	}
}

/* The console's `sleep': once, when the cable is out and the display dark. */
void
b2l_sleep_ask(uint32_t seconds, bool chip)
{
	const uint32_t now = sleepUptime();

	gSleepAskedFor = seconds;
	gSleepAskedChip = chip;
	gSleepAskedAt = now != 0 ? now : 1;
}

/* The battery's reading, every 20 s: the one clock that this needs. The root domain asks only when something changed. */
void
b2l_sleep_look(unsigned percent, unsigned milliwatts)
{
	static bool could;
	static uint32_t told;
	IOPMrootDomain *const root = IOService::getPMRootDomain();

	if (gSleepOn == 0 && gSleepAskedAt == 0) {
		return;
	}
	gSleepLow = percent <= B2L_SLEEP_LOW_PERCENT;
	if (!b2l_fb_display_is_off()) {
		gSleepDarkAt = 0;
	} else if (gSleepDarkAt == 0) {
		gSleepDarkAt = sleepUptime();
	}
	if (b2l_sleeping()) {
		gSleepDrawn += milliwatts;
		gSleepReadings = gSleepReadings + 1;
		const char *const no = sleepNot();
		if (no != nullptr) {
			b2l_sleep_end(no);
		}
		return;
	}
	const uint32_t asked = gSleepAskedAt;
	if (asked != 0 && sleepUptime() - asked >= B2L_SLEEP_ASKED_FOR_S) {
		const char *const no = sleepNot();
		b2l_diag_record("B2L SLEEP: asked for, and not to be had: %s\n", no != nullptr ? no : "the root domain did not do it");
		gSleepAskedAt = 0;
	}
	const bool can = b2l_sleep_may();
	if (can && gSleepAskedAt != 0 && root != nullptr) {
		/* (not again while the programs are being told: it would go to sleep a second time) */
		if (gSleepStage == 0 && (told == 0 || sleepUptime() - told > 90)) {
			told = sleepUptime();
			(void)root->sleepSystem();
		}
	} else if (can != could && root != nullptr) {
		(void)root->receivePowerNotification(0);
	}
	could = can;
}

static IOReturn
sleepSetting(OSObject *, const OSSymbol *, OSObject *value, uintptr_t which)
{
	OSData *const data = OSDynamicCast(OSData, value);
	OSNumber *const number = OSDynamicCast(OSNumber, value);

	if (which >= B2L_WAKES) {
		gSleepAfter = number != nullptr ? number->unsigned32BitValue() : 0;
	} else {
		IOPMCalendarStruct date = {};
		if (data != nullptr && data->getLength() >= sizeof(date)) {
			memcpy(&date, data->getBytesNoCopy(), sizeof(date));
		}
		gSleepWake[which] = b2l_sleep_date(date.year, date.month, date.day, date.hour, date.minute, date.second);
	}
	return kIOReturnSuccess;
}

/* The steps the root domain tells of: from the first on, what comes in ends the sleep, even before it has begun. */
static IOReturn
sleepStep(void *, void *, UInt32 type, IOService *, void *, vm_size_t)
{
	if (type == kIOMessageSystemWillSleep) {
		__atomic_store_n(&gSleepEnd, nullptr, __ATOMIC_RELEASE);
		__atomic_store_n(&gSleepStage, 1, __ATOMIC_RELEASE);
	} else if (type == kIOMessageSystemWillNotSleep || type == kIOMessageSystemHasPoweredOn) {
		__atomic_store_n(&gSleepStage, 0, __ATOMIC_RELEASE);
	}
	return kIOPMAckImplied;
}

static void
sleepStart(void)
{
	static const char *const names[B2L_WAKES + 1] = {
		kIOPMSettingAutoWakeCalendarKey, kIOPMSettingMaintenanceWakeCalendarKey, kIOPMSettingSleepServiceWakeCalendarKey,
		kIOPMSettingDebugWakeRelativeKey,
	};
	IOPMrootDomain *const root = IOService::getPMRootDomain();
	bool all = root != nullptr && registerPrioritySleepWakeInterest(sleepStep, nullptr) != nullptr;

	for (uintptr_t i = 0; all && i <= B2L_WAKES; i++) {
		const OSSymbol *one[2] = { OSSymbol::withCString(names[i]), nullptr };
		OSObject *handle = nullptr;
		all = one[0] != nullptr && root->registerPMSettingController(one, sleepSetting, nullptr, i, &handle) == kIOReturnSuccess;
		OSSafeReleaseNULL(one[0]);
	}
	if (!all) {
		b2l_diag_record("B2L SLEEP: the root domain does not say when iOS wants to be woken: never\n");
		return;
	}
	PE_parse_boot_argn("b2l_sleep", &gSleepOn, sizeof(gSleepOn));
	b2l_diag_record("B2L SLEEP: %s\n", gSleepOn == 0 ? "off (b2l_sleep=1; the console's `sleep' does it once)" :
	    gSleepOn == 1 ? "in the dark the programs are stopped when iOS asks for it" : "in the dark the programs are stopped, and the chip rests with them");
}

/* On the root domain's thread, the programs stopped. */
void
B2LPlatformExpert::sleepKernel(void)
{
	static bool chipProved;
	IOPMrootDomain *const root = IOService::getPMRootDomain();
	const uint32_t began = sleepUptime(), asked = gSleepAskedAt;
	const bool chip = gSleepOn >= 2 || (asked != 0 && gSleepAskedChip);
	const char *no = sleepNot();
	bool rests = false, marked = false;
	uint32_t rested[5] = {};
	clock_sec_t now = 0;
	clock_usec_t us = 0;
	unsigned first = B2L_WAKES;

	clock_get_calendar_microtime(&now, &us);
	const uint32_t seconds = b2l_sleep_for((int64_t)now, gSleepWake, gSleepAfter, asked != 0 ? gSleepAskedFor : 0, &first);
	gSleepAfter = 0;                /* (it is meant for one) */
	gSleepOnce = no == nullptr && asked != 0;
	gSleepAskedAt = 0;
	if (no == nullptr && seconds == 0) {
		no = "iOS wants to be awake in a moment";
	}
	if (no != nullptr) {
		if (gSleeps < 60) {
			b2l_diag_record("B2L SLEEP: not begun: %s\n", no);
		}
		gSleepOnce = false;
		gSleepOverAt = began;
		gSleepApart = b2l_sleep_apart(gSleepApart, 0);
		return;
	}
	root->stop_watchdog_timer();
	gSleepDrawn = 0;
	gSleepReadings = 0;
	__atomic_store_n(&gSleepStage, 2, __ATOMIC_SEQ_CST);
	if (chip) {
		/* The first time that it goes there is written down on the disk first: a phone that does not come back is not asked again */
		if (!chipProved && !(chipProved = b2l_try_done(B2L_CHIP_MARK_PATH))) {
			marked = b2l_try_begin(B2L_CHIP_MARK_PATH);
			if (!marked) {
				b2l_diag_record("B2L SLEEP: the chip's rest is left out: this build tried it twice and never came back\n");
			}
		}
		if ((chipProved || marked) && b2l_audio_memory(false)) {
			rests = b2l_chip_rest(true);
		}
	}

	uint64_t until;
	clock_interval_to_deadline(seconds, NSEC_PER_SEC, &until);
	for (;;) {
		assert_wait_deadline((event_t)&gSleepEnd, THREAD_UNINT, until);
		if (__atomic_load_n(&gSleepEnd, __ATOMIC_ACQUIRE) != nullptr) {
			clear_wait(current_thread(), THREAD_AWAKENED);
		}
		const wait_result_t how = thread_block(THREAD_CONTINUE_NULL);
		if (how == THREAD_TIMED_OUT || __atomic_load_n(&gSleepEnd, __ATOMIC_ACQUIRE) != nullptr) {
			break;
		}
	}

	if (chip) {
		if (rests) {
			(void)b2l_chip_rest(false);
			b2l_chip_rested(rested);
		}
		(void)b2l_audio_memory(true);
		if (marked && rested[0] != 0) {
			chipProved = true;
			b2l_try_end(B2L_CHIP_MARK_PATH);
		} else if (marked) {
			b2l_try_forget(B2L_CHIP_MARK_PATH);     /* it never went: nothing is known yet */
		}
	}
	__atomic_store_n(&gSleepStage, 1, __ATOMIC_SEQ_CST);    /* (0 once the programs run) */
	root->start_watchdog_timer();

	gSleepOnce = false;
	const uint32_t over = sleepUptime(), lasted = over - began, readings = gSleepReadings;
	const char *const end = __atomic_load_n(&gSleepEnd, __ATOMIC_ACQUIRE);
	static const char *const who[B2L_WAKES + 1] = { "an alarm or a timer is near", "iOS's own upkeep is due", "iOS's mail is due", "it was long enough" };
	gSleepOverAt = over != 0 ? over : 1;
	gSleepApart = b2l_sleep_apart(gSleepApart, lasted);
	if (gSleeps++ < 200) {
		b2l_diag_record("B2L SLEEP: the %u. of them: %u s of %u, ended by: %s; the whole phone %u mW on average over %u readings\n", gSleeps,
		    lasted, seconds, end != nullptr ? end : who[first], readings != 0 ? (unsigned)(gSleepDrawn / readings) : 0, readings);
		if (rests) {
			b2l_diag_record("B2L SLEEP: the chip rested %u times, %u.%u s in all (%u cut short); not: %u times something ran, %u a timer was near\n",
			    rested[0], rested[2] / 1000, rested[2] % 1000 / 100, rested[1], rested[3], rested[4]);
		}
	}
}
#endif
