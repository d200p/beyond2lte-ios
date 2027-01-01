/* SPDX-License-Identifier: BSD-2-Clause
 * The phone's sleep (round 177): the part of B2LPlatformExpert.cpp that does it. The rules, and why it is of this kind: b2l_sleep.h.
 *
 * The way is the kernel's own. iOS asks for it (powerd, some seconds after nothing holds the phone awake), the root domain tells the
 * programs and stops them, and calls sleepKernel(); on an iPhone that switches the processors off, here it waits. Whoever has a reason
 * calls b2l_sleep_end(), and the root domain wakes the system as it does on an iPhone. The programs see the time that has gone by as
 * one long wait: the clocks never stopped, so what was due in the meantime is due at once.
 *
 * The root domain's own watchdog is stopped for as long as this waits, as for an iPhone's sleep. The chip's (B2LGuard.cpp) is not: its
 * thread goes on feeding it, and if the kernel does not run any more it starts the phone again within 30 s. Programs that stay stopped
 * with a kernel that runs are looked for here (sleepStuck): a dark phone that answers nobody is worse than one that starts again.
 *
 * Whether it is wanted is chosen on the USB console and kept on the disk, with how well it goes: b2l_sleep_trial.h (round 179).
 */
#ifndef B2L_SLEEP_DRIVER_H
#define B2L_SLEEP_DRIVER_H
#include <IOKit/IOMessage.h>
#include <IOKit/pwr_mgt/IOPMPrivate.h>
#include <IOKit/pwr_mgt/RootDomain.h>
#include "b2l_sleep.h"
#include "b2l_sleep_trial.h"

#define B2L_SLEEP_READ_S        120u            /* the note is read so long after the start: the disk has less to do by then */
#define B2L_SLEEP_AFTER_S       10u             /* and the phone looked at so long after a sleep */
#define B2L_SLEEP_LIT_MS        3000u           /* the display has been on: so long */
#define B2L_SLEEP_STUCK_S       100u            /* the programs stopped and no sleep: written down after so long, and */
#define B2L_SLEEP_STUCK_END_S   140u            /* the phone started again after so long */
#define B2L_SLEEP_LINES_A_DAY   60u
#define B2L_CHIP_MARK_PATH      "/usr/local/lib/.b2l-chip-rest"

extern "C" {
int b2l_fb_display_is_off(void);                /* B2LFramebuffer.cpp */
int b2l_dark_drew_lately(void);                 /* B2LMali.cpp: a car's screen */
int b2l_battery_fed(void);                      /* B2LBattery.cpp: a cable or a pad */
int b2l_bt_linked(void);                        /* B2LBluetooth.cpp */
bool b2l_audio_rests(void);                     /* B2LAudio.h */
bool b2l_audio_memory(bool wanted);
bool b2l_camera_streams(void);                  /* bsd/dev/b2l_camera.c */
int b2l_hid_made_alive(void);                   /* hid/B2LHIDResource.h */
bool b2l_wifi_chip_lost(void);                  /* osfmk/arm64/b2l_wifi_diag.c */
void b2l_net_link_state(int *up, unsigned *links);      /* bsd/net/b2l_net.c */
bool b2l_chip_rest(bool on);                    /* B2LCPU.cpp */
void b2l_chip_rested(uint32_t out[5]);
bool b2l_try_begin(const char *path);           /* bsd/dev/b2l_try.c */
void b2l_try_end(const char *path);
bool b2l_try_done(const char *path);
void b2l_try_forget(const char *path);
bool b2l_try_keep(const char *path, char *text, unsigned bytes);
bool b2l_try_kept(const char *path, char *text, unsigned bytes);
int sync_internal(void);                        /* bsd/vfs/vfs_syscalls.c: 5 s at most */
extern boolean_t tasks_suspend_state;           /* osfmk/kern/task.c: the programs stand still */
void clock_get_calendar_microtime(clock_sec_t *secs, clock_usec_t *microsecs);

bool b2l_sleep_may(void);                       /* IOPMrootDomain.cpp asks, patch 0117 */
void b2l_sleep_end(const char *why);
void b2l_sleep_end_by_frame(uint32_t from);
bool b2l_sleeping(void);
void b2l_sleep_look(unsigned percent, unsigned milliwatts);
void b2l_sleep_glance(void);
void b2l_sleep_ask(uint32_t seconds, bool chip);
void b2l_sleep_switch(int what, char *out, size_t room);
}

/* 0 awake, 1 the programs are being told, 2 they stand still */
static volatile uint32_t gSleepStage;
static const char *volatile gSleepEnd;          /* why it is over; set once */
static int gSleepArgument = -1;                 /* b2l_sleep: 0 never, 1 the programs, 2 and the chip; -1: not given, as chosen */
static volatile uint32_t gSleepLow, gSleepDarkAt, gSleepAskedAt, gSleepAskedFor, gSleepAskedChip, gSleepStirredAt, gSleepFrom;
static bool gSleepOnce;                         /* the one under way is the console's */
static bool gSleepTold;                         /* the root domain said that one begins (sleepStep) */
static uint32_t gSleepOverAt, gSleepApart = B2L_SLEEP_APART_S, gSleeps;
static int64_t gSleepWake[B2L_WAKES];           /* seconds since 1970, as powerd gave them */
static uint32_t gSleepAfter;
static uint64_t gSleepDrawn;                    /* the gauge's readings of one sleep, added up; under no lock: the battery's timer alone writes */
static volatile uint32_t gSleepReadings;
static unsigned gSleepBefore[3], gSleepBefores; /* and its last ones awake in the dark: the battery's timer's alone */

/* The note, and the sum of the day. The file's lock is taken first, and by nobody who may not wait for the disk. */
static IOLock *gSleepLock, *gSleepFile;
static thread_call_t gSleepCall;
static struct b2l_sleep_trial gSleepTrial;
static struct b2l_sleep_day gSleepDay;
static volatile bool gSleepKnown, gSleepKept = true;    /* the note was read; and the last one written is on the disk */
static volatile bool gSleepAwaitsLight, gSleepSeen;     /* since the last sleep: the display was not on yet; it was, and nobody wrote it down */

/* The last one, for whoever looks whether the phone is well after it. Written by the root domain's thread, then `owed'. */
static struct {
	volatile bool owed;
	bool once, whole, network;
	uint32_t number, lasted, of, before, milliwatts, readings;
	int up;                 /* Wi-Fi, before it */
	unsigned links;
	bool lost;
	char end[72];
} gSleepLast;

static const char gSleepNetwork[] = "the network has something for a program";

static uint32_t
sleepUptime(void)
{
	uint64_t ns = 0;

	absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
	return (uint32_t)(ns / NSEC_PER_SEC);
}

static unsigned
sleepLevel(void)
{
	return gSleepKnown ? b2l_sleep_trial_level(&gSleepTrial, gSleepArgument) : 0;
}

static const char *
sleepNot(void)
{
	if (!gSleepKnown) {
		return "what was chosen is not read yet";       /* (and a note written now would be over it) */
	}
	const uint32_t now = sleepUptime(), dark = gSleepDarkAt, asked = gSleepAskedAt, stirred = gSleepStirredAt;
	const struct b2l_sleep_state s = {
		.on = sleepLevel() != 0,
		.asked = gSleepOnce || (asked != 0 && now - asked < B2L_SLEEP_ASKED_FOR_S),
		.lit = !b2l_fb_display_is_off(),
		.car = b2l_dark_drew_lately() != 0,
		.linked = b2l_bt_linked() != 0,
		.sound = !b2l_audio_rests(),
		.camera = b2l_camera_streams(),
		.low = gSleepLow != 0,
		.made = b2l_hid_made_alive() > 0,
		.cable = b2l_battery_fed(),
		.up_s = now,
		.dark_s = dark != 0 ? now - dark : 0,
		.stirred_s = stirred != 0 ? now - stirred : UINT32_MAX,
		.since_s = gSleepLast.owed ? 0 : gSleepOverAt != 0 ? now - gSleepOverAt : UINT32_MAX,  /* (none before the last one was looked at) */
		.apart_s = gSleepApart,
	};

	return b2l_sleep_not(&s);
}

bool
b2l_sleep_may(void)
{
	return sleepNot() == nullptr;
}

/*
 * The programs hear nothing: from the moment the root domain has stopped them, not only once it waits. What comes in between, a call, is
 * not to be found an hour later: b2l_sleep_end keeps its time, and the sleep does not begin. (Out of a wake in the dark the root domain
 * goes to sleep again without a word, so the stage is no help here.)
 */
bool
b2l_sleeping(void)
{
	return __atomic_load_n(&tasks_suspend_state, __ATOMIC_ACQUIRE) != 0 || __atomic_load_n(&gSleepStage, __ATOMIC_ACQUIRE) == 2;
}

/* From anywhere, an interrupt too. `why' stays: a constant. When it came is kept: it may be for a sleep that is about to begin. */
void
b2l_sleep_end(const char *why)
{
	const char *none = nullptr;
	const uint32_t now = sleepUptime();

	gSleepStirredAt = now != 0 ? now : 1;
	if (__atomic_load_n(&gSleepStage, __ATOMIC_ACQUIRE) != 0 &&
	    __atomic_compare_exchange_n(&gSleepEnd, &none, why, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
		thread_wakeup((event_t)&gSleepEnd);
	}
}

/* The network's: what it was is said in the log (b2l_sleep_frame_from). */
void
b2l_sleep_end_by_frame(uint32_t from)
{
	gSleepFrom = from;
	b2l_sleep_end(gSleepNetwork);
}

/* The console's `sleep 60': once, when the cable is out and the display dark. */
void
b2l_sleep_ask(uint32_t seconds, bool chip)
{
	const uint32_t now = sleepUptime();

	if (gSleepCall == nullptr) {
		return;                 /* (the log says why) */
	}
	gSleepAskedFor = seconds;
	gSleepAskedChip = chip;
	gSleepAskedAt = now != 0 ? now : 1;
}

/* The note as it is now, to the disk: not from where nobody may wait. */
static bool
sleepKeep(void)
{
	char text[B2L_SLEEP_NOTE_BYTES];

	IOLockLock(gSleepFile);
	IOLockLock(gSleepLock);
	b2l_sleep_trial_write(&gSleepTrial, text);
	IOLockUnlock(gSleepLock);
	gSleepKept = b2l_try_keep(B2L_SLEEP_NOTE_PATH, text, sizeof(text));
	IOLockUnlock(gSleepFile);
	return gSleepKept;
}

/* The note of the starts before this one, once. */
static void
sleepKnow(void)
{
	char text[B2L_SLEEP_NOTE_BYTES] = {};
	struct b2l_sleep_trial t;
	bool fell = false, strange = false;

	IOLockLock(gSleepFile);
	const bool now = !gSleepKnown;
	if (now) {
		const bool there = b2l_try_kept(B2L_SLEEP_NOTE_PATH, text, sizeof(text));
		strange = !b2l_sleep_trial_read(text, there ? sizeof(text) : 0, &t) && there;
		fell = b2l_sleep_trial_start(&t);
		IOLockLock(gSleepLock);
		gSleepTrial = t;
		IOLockUnlock(gSleepLock);
		gSleepKnown = true;
	}
	IOLockUnlock(gSleepFile);
	if (fell) {
		(void)sleepKeep();
		b2l_diag_record("B2L SLEEP: SWITCHED OFF: the phone slept, and started again without having shown that it was back. `sleep on' or `sleep chip' on "
		    "the console begins anew\n");
	} else if (strange) {
		b2l_diag_record("B2L SLEEP: its note on the disk makes no sense: off\n");
	} else if (now && sleepLevel() != 0) {
		b2l_diag_record("B2L SLEEP: on, %s; the trial's step %u of %u, %u well in it\n", sleepLevel() > 1 ? "the programs and the chip" : "the programs",
		    t.step + 1u, B2L_SLEEP_STEPS, t.good);
	}
}

/* On a thread of its own: the battery's timer may not wait for the disk. */
static void
sleepCalled(thread_call_param_t, thread_call_param_t)
{
	if (!gSleepKnown) {
		sleepKnow();
	} else if (!sleepKeep()) {
		IOLockLock(gSleepLock);
		b2l_sleep_trial_fail(&gSleepTrial);
		IOLockUnlock(gSleepLock);
		b2l_diag_record("B2L SLEEP: SWITCHED OFF: the disk does not take its note\n");
	}
}

/* The day so far, in a line. */
static void
sleepSum(const struct b2l_sleep_day *d, char *out, size_t room)
{
	snprintf(out, room, "asleep %u s of %u in the dark on the battery, %u times (%u to the end, %u the network); iOS had nothing against it for %u; "
	    "%u mW asleep, %u awake in the dark", d->asleep_s, d->dark_s, d->times, d->whole, d->network, d->let_s,
	    d->asleep_n != 0 ? (unsigned)(d->asleep_mw / d->asleep_n) : 0, d->awake_n != 0 ? (unsigned)(d->awake_mw / d->awake_n) : 0);
}

/* The console's `sleep' (what -1: how it is), `sleep off', `sleep on', `sleep chip'. */
void
b2l_sleep_switch(int what, char *out, size_t room)
{
	struct b2l_sleep_trial t;
	struct b2l_sleep_day d;
	char sum[240];

	if (gSleepCall == nullptr) {
		snprintf(out, room, "not to be had in this start (see the log)");
		return;
	}
	if (!gSleepKnown && sleepUptime() < B2L_SLEEP_READ_S) {
		snprintf(out, room, "ask again %u s after the start: the disk has enough to do until then", B2L_SLEEP_READ_S);
		return;
	}
	sleepKnow();
	if (what >= 0) {
		if (gSleepArgument > 0) {
			gSleepArgument = -1;    /* what is typed now is newer than what the start was given; 0 stays */
		}
		IOLockLock(gSleepLock);
		b2l_sleep_trial_choose(&gSleepTrial, (unsigned)what);
		IOLockUnlock(gSleepLock);
		(void)sleepKeep();
	}
	IOLockLock(gSleepLock);
	t = gSleepTrial;
	d = gSleepDay;
	IOLockUnlock(gSleepLock);
	const unsigned level = sleepLevel();
	const char *const against = sleepNot();
	snprintf(out, room, "%s%s%s%s\nstep %u of %u, %u of %u well%s; now: %s\n", level == 0 ? "off" : level == 1 ? "on, the programs" : "on, the programs and the chip",
	    gSleepArgument == 0 ? " (b2l_sleep=0 has the last word)" : gSleepArgument > 0 ? " (by b2l_sleep=)" : "", t.fell ? "; IT SWITCHED ITSELF OFF, the phone did not come back from one" : "",
	    gSleepKept ? "" : "; NOT KEPT ON THE DISK", t.step + 1u, B2L_SLEEP_STEPS, t.good, B2L_SLEEP_STEP_TIMES,
	    t.asleep ? ", the display not seen yet" : "", against != nullptr ? against : "it may");
	sleepSum(&d, sum, sizeof(sum));
	strlcat(out, sum, room);
}

/* The charger's look, once or twice a second: has the display been on since the last sleep? */
void
b2l_sleep_glance(void)
{
	static uint64_t since;
	uint64_t ns = 0;

	if (!gSleepAwaitsLight || b2l_fb_display_is_off()) {
		since = 0;
		return;
	}
	absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
	if (since == 0) {
		since = ns;
	} else if (ns - since >= B2L_SLEEP_LIT_MS * (uint64_t)NSEC_PER_MSEC) {
		gSleepAwaitsLight = false;
		gSleepSeen = true;
	}
}

/* The programs stand still, and this is not the sleep: on the way into it or out of it nobody takes so long. */
static void
sleepStuck(uint32_t now)
{
	static uint32_t since;
	static bool told;

	if (tasks_suspend_state == 0 || __atomic_load_n(&gSleepStage, __ATOMIC_ACQUIRE) == 2) {
		since = 0;
		told = false;
	} else if (since == 0) {
		since = now != 0 ? now : 1;
	} else if (now - since >= B2L_SLEEP_STUCK_END_S) {
		panic("B2L SLEEP: the programs have been stopped for %u s and nobody lets them go on", now - since);
	} else if (!told && now - since >= B2L_SLEEP_STUCK_S) {
		told = true;
		b2l_diag_record("B2L SLEEP: the programs are stopped and nobody lets them go on: the phone starts again\n");
		IOLockLock(gSleepLock);
		gSleepTrial.asleep = true;
		IOLockUnlock(gSleepLock);
		thread_call_enter(gSleepCall);
	}
}

/* After a sleep: is the phone well? Then its line, and the note. */
static void
sleepAfter(uint32_t now, unsigned milliwatts)
{
	static uint32_t day, lines;
	bool write = false;

	if (gSleepLast.owed && now - gSleepOverAt >= B2L_SLEEP_AFTER_S && tasks_suspend_state == 0) {
		int up = 0;
		unsigned links = 0;
		const bool well = gSleepLast.lost || !b2l_wifi_chip_lost();

		b2l_net_link_state(&up, &links);
		gSleepLast.owed = false;
		IOLockLock(gSleepLock);
		if (well) {
			b2l_sleep_trial_well(&gSleepTrial, gSleepLast.lasted, gSleepLast.once);
		} else {
			b2l_sleep_trial_fail(&gSleepTrial);
		}
		b2l_sleep_day_slept(&gSleepDay, gSleepLast.lasted, gSleepLast.whole, gSleepLast.network);
		const struct b2l_sleep_trial t = gSleepTrial;
		IOLockUnlock(gSleepLock);
		write = true;
		if (now / B2L_SLEEP_DAY_S != day) {
			day = now / B2L_SLEEP_DAY_S;
			lines = 0;
		}
		if (lines++ < B2L_SLEEP_LINES_A_DAY) {
			b2l_diag_record("B2L SLEEP: the %u. of them: %u s of %u, ended by: %s; %u mW before, %u in it (%u readings), %u after%s; Wi-Fi %s; step %u, %u well\n",
			    gSleepLast.number, gSleepLast.lasted, gSleepLast.of, gSleepLast.end, gSleepLast.before, gSleepLast.milliwatts, gSleepLast.readings,
			    milliwatts, b2l_fb_display_is_off() ? "" : " with the display on",
			    !gSleepLast.up ? "had no link" : up && links == gSleepLast.links ? "as it was" : up ? "has a NEW link" : "LOST ITS LINK", t.step + 1u, t.good);
		}
		/* (after a wake in the dark nobody says that the phone is up; from here on it is) */
		uint32_t one = 1;
		(void)__atomic_compare_exchange_n(&gSleepStage, &one, 0, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
		if (!well) {
			b2l_diag_record("B2L SLEEP: SWITCHED OFF: the Wi-Fi chip did not come back after it\n");
		}
	}
	if (gSleepSeen && !gSleepLast.owed) {
		gSleepSeen = false;
		IOLockLock(gSleepLock);
		b2l_sleep_trial_seen(&gSleepTrial);
		IOLockUnlock(gSleepLock);
		write = true;
	}
	if (write) {
		thread_call_enter(gSleepCall);
	}
}

/* The battery's reading, every 20 s: the one clock that this needs. The root domain asks only when something changed. */
void
b2l_sleep_look(unsigned percent, unsigned milliwatts)
{
	static bool could;
	static uint32_t told;
	static bool asksNote;
	IOPMrootDomain *const root = IOService::getPMRootDomain();
	const uint32_t now = sleepUptime();
	const bool off = b2l_fb_display_is_off(), asleep = __atomic_load_n(&gSleepStage, __ATOMIC_ACQUIRE) == 2;
	unsigned long minutes = 0;

	if (gSleepCall == nullptr || root == nullptr) {
		return;
	}
	if (!gSleepKnown && !asksNote && now >= B2L_SLEEP_READ_S) {
		asksNote = true;
		thread_call_enter(gSleepCall);
	}
	gSleepLow = percent <= B2L_SLEEP_LOW_PERCENT;
	if (!off) {
		gSleepDarkAt = 0;
	} else if (gSleepDarkAt == 0) {
		gSleepDarkAt = now != 0 ? now : 1;
	}
	/* Whether iOS itself would sleep now: powerd sets the time to an idle sleep to none as long as a program holds the phone awake. */
	const bool dark = off && b2l_battery_fed() == 0;
	const bool let = dark && !asleep && root->getAggressiveness(kPMMinutesToSleep, &minutes) == kIOReturnSuccess && minutes != 0;
	struct b2l_sleep_day full = {};
	IOLockLock(gSleepLock);
	b2l_sleep_day_look(&gSleepDay, now, dark, asleep, let, milliwatts);
	if (b2l_sleep_day_over(&gSleepDay, now)) {
		full = gSleepDay;
		gSleepDay = {};
		gSleepDay.since_s = gSleepDay.last_s = now;
	}
	IOLockUnlock(gSleepLock);
	if (full.dark_s != 0) {
		char sum[240];
		sleepSum(&full, sum, sizeof(sum));
		b2l_diag_record("B2L SLEEP: a day: %s\n", sum);
	}
	if (asleep) {
		gSleepDrawn += milliwatts;
		gSleepReadings = gSleepReadings + 1;
		const char *const no = sleepNot();
		if (no != nullptr) {
			b2l_sleep_end(no);
		}
		return;
	}
	sleepStuck(now);
	sleepAfter(now, milliwatts);
	if (!dark) {
		gSleepBefores = 0;
	} else if (now - gSleepOverAt >= 2 * B2L_SLEEP_AFTER_S || gSleepOverAt == 0) {
		gSleepBefore[2] = gSleepBefore[1];
		gSleepBefore[1] = gSleepBefore[0];
		gSleepBefore[0] = milliwatts;
		gSleepBefores += gSleepBefores < 3;
	}
	if (sleepLevel() == 0 && gSleepAskedAt == 0) {
		could = false;
		return;
	}
	const uint32_t asked = gSleepAskedAt;
	if (asked != 0 && now - asked >= B2L_SLEEP_ASKED_FOR_S) {
		const char *const no = sleepNot();
		b2l_diag_record("B2L SLEEP: asked for, and not to be had: %s\n", no != nullptr ? no : "the root domain did not do it");
		gSleepAskedAt = 0;
	}
	const bool can = b2l_sleep_may();
	if (can && gSleepAskedAt != 0) {
		/* (not again while the programs are being told: it would go to sleep a second time) */
		if (told == 0 || now - told > 90) {
			told = now != 0 ? now : 1;
			(void)root->sleepSystem();
		}
	} else if (can != could) {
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
		gSleepTold = true;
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
	gSleepLock = IOLockAlloc();
	gSleepFile = IOLockAlloc();
	if (!PE_parse_boot_argn("b2l_sleep", &gSleepArgument, sizeof(gSleepArgument)) || gSleepArgument < 0) {
		gSleepArgument = -1;
	}
	if (!all || gSleepLock == nullptr || gSleepFile == nullptr) {
		b2l_diag_record("B2L SLEEP: the root domain does not say when iOS wants to be woken: never\n");
		return;
	}
	gSleepCall = thread_call_allocate(sleepCalled, nullptr);
	b2l_diag_record("B2L SLEEP: %s\n", gSleepArgument < 0 ? "as chosen on the console (`sleep on', `sleep chip', `sleep off'): known in two minutes" :
	    gSleepArgument == 0 ? "off, by b2l_sleep=0" : gSleepArgument == 1 ? "in the dark the programs are stopped when iOS asks for it (b2l_sleep=1)" :
	    "in the dark the programs are stopped, and the chip rests with them (b2l_sleep=2)");
}

/* For the log: in how long iOS wants to be woken, -1 if it does not. */
static long
sleepIn(int64_t now, unsigned i)
{
	return gSleepWake[i] != 0 && gSleepWake[i] >= now - 60 ? (long)(gSleepWake[i] - now) : -1;
}

/* On the root domain's thread, the programs stopped. */
void
B2LPlatformExpert::sleepKernel(void)
{
	static bool chipProved;
	static uint32_t refused;
	IOPMrootDomain *const root = IOService::getPMRootDomain();
	const uint32_t began = sleepUptime(), asked = gSleepAskedAt;
	const unsigned level = sleepLevel();
	const bool once = asked != 0, chip = once ? gSleepAskedChip != 0 : level >= 2;
	if (!gSleepTold) {
		__atomic_store_n(&gSleepEnd, nullptr, __ATOMIC_RELEASE);        /* what is there is from before */
		__atomic_store_n(&gSleepStage, 1, __ATOMIC_RELEASE);
	}
	gSleepTold = false;
	const char *no = sleepNot(), *const came = __atomic_load_n(&gSleepEnd, __ATOMIC_ACQUIRE);
	if (no == nullptr) {
		no = came;              /* while the programs were being told */
	}
	bool rests = false, marked = false;
	uint32_t rested[5] = {};
	clock_sec_t now = 0;
	clock_usec_t us = 0;
	unsigned first = B2L_WAKES;

	clock_get_calendar_microtime(&now, &us);
	/* (a longer trial begins with its first sleep: with a new level the note is still the old one's) */
	const uint32_t most = once ? gSleepAskedFor : level > gSleepTrial.of ? 60 : b2l_sleep_trial_most(&gSleepTrial);
	const uint32_t seconds = b2l_sleep_for((int64_t)now, gSleepWake, gSleepAfter, most, &first);
	gSleepAfter = 0;                /* (it is meant for one) */
	gSleepOnce = no == nullptr && once;
	gSleepAskedAt = 0;
	if (no == nullptr && seconds == 0) {
		no = "iOS wants to be awake in a moment";
	}
	if (no == nullptr) {
		/* All that the programs wrote is on the disk, and the note that the phone sleeps: if it does not come back nothing is lost, and it
		 * is not asked again. */
		(void)sync_internal();
		IOLockLock(gSleepLock);
		const bool noted = gSleepTrial.asleep && gSleepKept && (once || level <= gSleepTrial.of);
		b2l_sleep_trial_begin(&gSleepTrial, level, once);
		IOLockUnlock(gSleepLock);
		if (!noted && !sleepKeep()) {
			no = "the disk does not take the note of it";
			IOLockLock(gSleepLock);
			gSleepTrial.asleep = false;
			IOLockUnlock(gSleepLock);
		}
	}
	if (no != nullptr) {
		if (refused++ < 60) {
			b2l_diag_record("B2L SLEEP: not begun: %s\n", no);
		}
		gSleepOnce = false;
		gSleepOverAt = began != 0 ? began : 1;
		gSleepApart = b2l_sleep_apart(gSleepApart, 0, false);
		return;
	}
	const bool tells = once || gSleepTrial.step < B2L_SLEEP_STEPS - 1;
	if (tells) {
		b2l_diag_record("B2L SLEEP: begins, for %u s at most; iOS wants to be woken in: an alarm %ld s, its upkeep %ld, its mail %ld (-1: not)\n", seconds,
		    sleepIn(now, B2L_WAKE_ALARM), sleepIn(now, B2L_WAKE_MAINTENANCE), sleepIn(now, B2L_WAKE_SERVICE));
	}
	gSleepLast.owed = false;
	gSleepLast.lost = b2l_wifi_chip_lost();
	gSleepLast.before = 0;
	for (unsigned i = 0; i < gSleepBefores; i++) {
		gSleepLast.before += gSleepBefore[i] / gSleepBefores;
	}
	b2l_net_link_state(&gSleepLast.up, &gSleepLast.links);
	root->stop_watchdog_timer();
	gSleepDrawn = 0;
	gSleepReadings = 0;
	__atomic_store_n(&gSleepStage, 2, __ATOMIC_SEQ_CST);
	if (chip && __atomic_load_n(&gSleepEnd, __ATOMIC_ACQUIRE) == nullptr) {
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
	const uint32_t over = sleepUptime(), lasted = over - began, readings = gSleepReadings, from = gSleepFrom;
	const char *const end = __atomic_load_n(&gSleepEnd, __ATOMIC_ACQUIRE);
	static const char *const who[B2L_WAKES + 1] = { "an alarm or a timer is near", "iOS's own upkeep is due", "iOS's mail is due", "it was long enough" };
	gSleepApart = b2l_sleep_apart(gSleepApart, lasted, end == nullptr);
	gSleepLast.once = once;
	gSleepLast.whole = end == nullptr;
	gSleepLast.network = end == gSleepNetwork;
	gSleepLast.number = ++gSleeps;
	gSleepLast.lasted = lasted;
	gSleepLast.of = seconds;
	gSleepLast.readings = readings;
	gSleepLast.milliwatts = readings != 0 ? (uint32_t)(gSleepDrawn / readings) : 0;
	if (gSleepLast.network) {
		snprintf(gSleepLast.end, sizeof(gSleepLast.end), "%s (%s from port %u)", end, from >> 16 == 6 ? "TCP" : from >> 16 == 17 ? "UDP" : "a part", from & 0xffffu);
	} else {
		strlcpy(gSleepLast.end, end != nullptr ? end : who[first], sizeof(gSleepLast.end));
	}
	gSleepOverAt = over != 0 ? over : 1;
	gSleepAwaitsLight = true;
	__atomic_store_n(&gSleepLast.owed, true, __ATOMIC_RELEASE);
	if (tells) {
		b2l_diag_record("B2L SLEEP: awake after %u s: %s\n", lasted, gSleepLast.end);
	}
	if (rests && gSleeps < 200) {
		b2l_diag_record("B2L SLEEP: the chip rested %u times, %u.%u s in all (%u cut short); not: %u times something ran, %u a timer was near\n",
		    rested[0], rested[2] / 1000, rested[2] % 1000 / 100, rested[1], rested[3], rested[4]);
	}
}
#endif
