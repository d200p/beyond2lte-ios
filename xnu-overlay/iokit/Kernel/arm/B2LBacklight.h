/* SPDX-License-Identifier: BSD-2-Clause
 * Round 115: iOS's brightness slider drives the S10's panel. Included once, by
 * B2LFramebuffer.cpp, after AppleCLCD.
 *
 * What iOS wants is malthiscode/ios-b1lte's finding (BSD-2-Clause, B1L-0361 to
 * 0373, same iOS build 23G90 and same iPhone17,2 identity as here): a service
 * with backlight-control under the display, carrying IODisplayParameters, the
 * slider's table and the calibration. CoreBrightness, inside backboardd, crashes
 * if one of the three is missing, and launchd restarts the phone at backboardd's
 * second crash; so when backboardd ends in its first two minutes the service is
 * withdrawn until the next boot (b2l_backlight_backboardd_ended). Later than that
 * the service is not why, and it stays. Boot 120: withdrawn after a crash of the
 * GPU's memory 24 minutes in, it left iOS 27 without a way to switch the display
 * off, and every sleep of the screen ended SpringBoard ("BLS CB_DM watchdog:
 * transitionToDisplayMode:Off"). Boot 141: the same after a crash of our shader
 * code 103 s in. Round 138: nor is the service why once CoreBrightness has read
 * it and set a level through it; it stays then too, however early the end.
 *
 * The commands go through the framebuffer's own path to the panel, with its
 * frames held and never while it sleeps, so there is one user of DSIM0. Only
 * three packets besides reads: the level-2 key, the AOR inside the panel's
 * normal range, and the latch. Each fade's last value is read back; the first
 * one that does not match stops all writing for the boot.
 *
 * Round 148: the panel's own guard is on too, Samsung's automatic current limit
 * (ACL): b2l_backlight_model.h, currentLimit() below. Two packets more.
 *
 * Boot arguments: b2l_backlight=0 no service and no command; b2l_backlight=1
 * the service and the log, no command; 2 (default) everything. b2l_panel_acl=0
 * leaves the current limit as the boot loader left it.
 */
#include <libkern/c++/OSCollectionIterator.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSSymbol.h>
#include "b2l_backlight_model.h"
extern "C" void thread_set_thread_name(thread_t, const char *);
/* a service nobody waits for: on the small cores, unless they are full (osfmk/arm64/b2l_acpm_dvfs.c; b2l_light=0) */
extern "C" void b2l_light_thread(thread_t);

class AppleARMBacklight : public IOService {
	OSDeclareDefaultStructors(AppleARMBacklight);
	unsigned logged;
	void range(OSDictionary *parameters, const char *key, uint32_t lowest, uint32_t highest, uint32_t now);
public:
	bool describe(uint32_t start_permille);
	IOReturn setProperties(OSObject *properties) APPLE_KEXT_OVERRIDE;
};
OSDefineMetaClassAndStructors(AppleARMBacklight, IOService);

static AppleARMBacklight *gB2LBacklight;
static bool gB2LBacklightUsed;          /* iOS has set a level through it in this boot */

void
AppleARMBacklight::range(OSDictionary *parameters, const char *key, uint32_t lowest, uint32_t highest, uint32_t now)
{
	const struct { const char *name; uint32_t value; } entries[] = { { "min", lowest }, { "max", highest }, { "value", now } };
	OSDictionary *d = OSDictionary::withCapacity(3);
	for (unsigned i = 0; d != NULL && i < 3; i++) {
		OSNumber *n = OSNumber::withNumber(entries[i].value, 32);
		if (n != NULL) {
			d->setObject(entries[i].name, n);
			n->release();
		}
	}
	if (d != NULL) {
		parameters->setObject(key, d);
		d->release();
	}
}

/* Everything CoreBrightness and BrightnessControl read. Any missing: do not publish. */
bool
AppleARMBacklight::describe(uint32_t permille)
{
	/* 16.16. The luminances are the ones that go with the 1060-nit range iOS is
	 * given below. The currents drive nothing here and are made up (ios-b1lte). */
	static const struct { const char *key; uint32_t value; } calibration[] = {
		{ "lMaxProduct", 2175u << 16 }, { "lMidProduct", 155u << 16 }, { "lMinProduct", 1u << 16 },
		{ "lMaxPanel", 2175u << 16 }, { "lMidPanel", 155u << 16 }, { "lMinPanel", 1u << 16 },
		{ "current-for-max-backlight", 20u << 16 }, { "current-for-mid-backlight", 2u << 16 },
		{ "hardware-max-current-limit", 25u << 16 }, { "milliAmps2NitsScaleFactor", 108u << 16 | 0xc000 },
	};
	uint32_t table[B2L_BL_TABLE_STEPS];
	for (uint32_t p = 0; p < B2L_BL_TABLE_STEPS; p++) {
		table[p] = b2l_bl_slider_nits(p);
	}
	const unsigned entries = sizeof(calibration) / sizeof(calibration[0]);
	OSDictionary *levels = OSDictionary::withCapacity(entries), *parameters = OSDictionary::withCapacity(3);
	for (unsigned i = 0; levels != NULL && i < entries; i++) {
		OSNumber *n = OSNumber::withNumber(calibration[i].value, 32);
		if (n != NULL) {
			levels->setObject(calibration[i].key, n);
			n->release();
		}
	}
	if (parameters != NULL) {
		range(parameters, "brightness", 0, 255, 255 * permille / 1000);
		range(parameters, "BrightnessMilliNits", 1000, 1060000, 1000 + 1059 * permille);
		range(parameters, "BrightnessMicroAmps", 0, 1000, permille);
	}
	const bool ok = levels != NULL && levels->getCount() == entries && parameters != NULL && parameters->getCount() == 3 &&
	    setProperty("IODisplayParameters", parameters) && setProperty("backlight-calibration-parameters", levels) &&
	    setProperty("backlight-marketing-table", (void *)table, sizeof(table)) && setProperty("backlight-control", true);
	OSSafeReleaseNULL(levels);
	OSSafeReleaseNULL(parameters);
	return ok;
}

/* backboardd: brightness-nits (16.16) as the slider moves, DisplayBrightnessNitsNVRAM
 * once at boot (the level kept from before). Only noted here, for the panel's thread. */
IOReturn
AppleARMBacklight::setProperties(OSObject *properties)
{
	OSDictionary *d = OSDynamicCast(OSDictionary, properties);
	if (d == NULL) {
		return kIOReturnBadArgument;
	}
	OSNumber *nits = OSDynamicCast(OSNumber, d->getObject("brightness-nits"));
	OSNumber *kept = OSDynamicCast(OSNumber, d->getObject("DisplayBrightnessNitsNVRAM"));
	AppleCLCD *fb = gB2LCLCD;
	if (nits != NULL || kept != NULL || d->getObject("DisplayBrightness") != NULL) {
		__atomic_store_n(&gB2LBacklightUsed, true, __ATOMIC_RELAXED);
	}
	if (fb != NULL && (nits != NULL || kept != NULL)) {
		fb->brightnessAsk(nits != NULL ? nits->unsigned32BitValue() : kept->unsigned32BitValue(), nits != NULL);
	} else if (logged < 12) {
		OSCollectionIterator *keys = OSCollectionIterator::withCollection(d);
		const OSSymbol *key = keys != NULL ? OSDynamicCast(OSSymbol, keys->getNextObject()) : NULL;
		logged++;
		b2l_diag_record("B2L BACKLIGHT: iOS also sets %s (%u keys)\n", key != NULL ? key->getCStringNoCopy() : "?",
		    d->getCount());
		OSSafeReleaseNULL(keys);
	}
	return kIOReturnSuccess;
}

/* bsd/kern/b2l_sandbox.c: backboardd ended, so many seconds after it was
 * started. Its own thread, before launchd hears of it. */
extern "C" void
b2l_backlight_backboardd_ended(uint64_t lived)
{
	const bool used = __atomic_load_n(&gB2LBacklightUsed, __ATOMIC_RELAXED);
	if (lived >= 120 || used) {
		b2l_diag_record("B2L BACKLIGHT: backboardd ended after %llu s%s: not the service's doing, it stays\n", lived,
		    used ? ", its level set before" : "");
		return;
	}
	AppleARMBacklight *service = (AppleARMBacklight *)__atomic_exchange_n(&gB2LBacklight, (AppleARMBacklight *)NULL, __ATOMIC_ACQ_REL);
	if (service == NULL) {
		return;
	}
	b2l_diag_record("B2L BACKLIGHT: backboardd ended after %llu s: the service is withdrawn for this boot, the slider does nothing from now on\n", lived);
	service->terminate();
	service->release();
}

/* The wish: newest wins. The value from NVRAM counts only until the slider speaks. */
void
AppleCLCD::brightnessAsk(uint32_t nits16, bool live)
{
	if (fBrightLock == NULL) {
		return;
	}
	IOLockLock(fBrightLock);
	if (live || !fBrightLive) {
		fBrightNits = nits16;
		uint64_t ns = 0;
		absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
		b2l_aon_lit(&fAonLight, nits16 >> 16, ns / NSEC_PER_USEC);
		fBrightLive = fBrightLive || live;
		fBrightAsked++;
		IOLockWakeup(fBrightLock, &fBrightAsked, false);
	}
	IOLockUnlock(fBrightLock);
}

/* The panel's AOR, with level 2 open; 0 when it does not answer. fPanelLock held, frames held. */
uint32_t
AppleCLCD::aorRead(void)
{
	uint8_t b[2] = { 0, 0 };
	unsigned got = 0;
	uint32_t intsrc = 0, report = 0;
	const bool ok = dsimRead(0xb1, b, 2, &got, &intsrc, &report) && got == 2 && report == 0;
	return ok ? (uint32_t)b[0] << 8 | b[1] : 0;
}

/*
 * One AOR to the panel: 1 sent (and, with verify, read back equal), 0 the panel
 * sleeps or is about to, -1 something is wrong. fPanelLock held.
 */
int
AppleCLCD::aorWrite(uint32_t aor, bool verify)
{
	if (!b2l_aor_allowed(aor) || !fPanelSleep) {
		return -1;
	}
	IOLockLock(fLock);
	while (fBusy) IOLockSleep(fLock, &fBusy, THREAD_UNINT);
	if (fBlanked || fPanelAsleep || __atomic_load_n(&fBlankWanted, __ATOMIC_ACQUIRE) == 1) {
		IOLockUnlock(fLock);
		return 0;
	}
	fBusy = true;           /* no swap moves the scanout while DECON is held */
	IOLockUnlock(fLock);
	const bool sent = aorPackets(aor);
	uint32_t back = aor;
	if (sent && verify) {
		dcsWrite(kPanelKey2On, sizeof(kPanelKey2On));
		back = aorRead();
		dcsWrite(kPanelKey2Off, sizeof(kPanelKey2Off));
	}
	holdFrames(false);
	IOLockLock(fLock);
	fBusy = false;
	IOLockWakeup(fLock, &fBusy, false);
	IOLockUnlock(fLock);
	if (!sent || back != aor) {
		b2l_diag_record("B2L BACKLIGHT: AOR %04x %s (read back %04x)\n", aor, sent ? "does not read back" : "not sent", back);
		return -1;
	}
	return 1;
}

/* Frames held, then key, AOR, latch, key. The caller lets the frames go again. */
bool
AppleCLCD::aorPackets(uint32_t aor)
{
	const uint8_t level[] = { 0xb1, (uint8_t)(aor >> 8), (uint8_t)aor };
	static const uint8_t latch[] = { 0xf7, 0x03 };
	holdFrames(true);
	const unsigned sent = dcsWrite(kPanelKey2On, sizeof(kPanelKey2On)) + dcsWrite(level, sizeof(level)) +
	    dcsWrite(latch, sizeof(latch)) + dcsWrite(kPanelKey2Off, sizeof(kPanelKey2Off));
	return sent == 4;
}

/*
 * Round 171: the panel corrects its supplies by the temperature it is told, in whole degrees, bit 7 for below zero; the stock kernel
 * says it with every level, and here it had the boot loader's word for ever. At each wake, frames held; the next latch makes it count.
 */
extern "C" bool b2l_battery_temperature_centi(int *centi);
void
AppleCLCD::tellPanelWarmth(void)
{
	int centi = 0;

	if (!b2l_battery_temperature_centi(&centi) || centi < -2000 || centi > 7000) {
		return;
	}
	const uint8_t degrees = (uint8_t)(centi < 0 ? 0x80 | -centi / 100 : centi / 100);
	const uint8_t word[] = { 0xb5, degrees };
	(void)(dcsWrite(kPanelKey2On, sizeof(kPanelKey2On)) + dcsWrite(word, sizeof(word)) + dcsWrite(kPanelKey2Off, sizeof(kPanelKey2Off)));
}

/* Round 171: the light sensor's hub hears of the panel above it. b2l_panel_told=0: neither the count nor the brightness. */
extern "C" void b2l_shub_panel(uint32_t brightness, uint32_t dark);
static bool
panelTells(void)
{
	static int tells = -1;
	if (tells < 0) {
		tells = 1;
		PE_parse_boot_argn("b2l_panel_told", &tells, sizeof(tells));
	}
	return tells != 0;
}
void
AppleCLCD::tellPanelCount(void)         /* frames held */
{
	if (panelTells()) {
		(void)(dcsWrite(kPanelKey2On, sizeof(kPanelKey2On)) + dcsWrite(b2l_panel_count, sizeof(b2l_panel_count)) +
		    dcsWrite(kPanelKey2Off, sizeof(kPanelKey2Off)));
	}
}
static void
tellHub(uint32_t aor)
{
	uint32_t brightness = 0, dark = 0;
	if (panelTells()) {
		b2l_panel_told(aor, &brightness, &dark);
		b2l_shub_panel(brightness, dark);
	}
}

/*
 * The panel's current limit switched on, frames held: key, control, on, latch,
 * key. Once a boot (look) what was there is read first and what is there after;
 * a control that does not read back is switched off again and not sent any more.
 */
bool
AppleCLCD::currentLimit(bool look)
{
	static const uint8_t on[] = { 0x55, B2L_ACL_ON }, off[] = { 0x55, B2L_ACL_OFF }, latch[] = { 0xf7, 0x03 };
	uint8_t before[B2L_ACL_BYTES] = { 0 }, after[B2L_ACL_BYTES] = { 0 };
	unsigned had = 0, got = 0;
	uint32_t intsrc = 0, report = 0;

	unsigned sent = dcsWrite(kPanelKey2On, sizeof(kPanelKey2On));
	if (look) {
		(void)dsimRead(b2l_acl_control[0], before, sizeof(before), &had, &intsrc, &report);
	}
	sent += dcsWrite(b2l_acl_control, sizeof(b2l_acl_control)) + dcsWrite(on, sizeof(on)) + dcsWrite(latch, sizeof(latch));
	bool good = sent == 4;
	if (look) {
		(void)dsimRead(b2l_acl_control[0], after, sizeof(after), &got, &intsrc, &report);
		good = good && b2l_acl_reads_back(after, got);
		if (!good) {
			(void)(dcsWrite(off, sizeof(off)) + dcsWrite(latch, sizeof(latch)));
		}
		b2l_diag_record("B2L BACKLIGHT: the panel's current limit: %02x%02x%02x%02x%02x%02x (%u) before, "
		    "%02x%02x%02x%02x%02x%02x (%u) after: %s\n", before[0], before[1], before[2], before[3], before[4], before[5], had,
		    after[0], after[1], after[2], after[3], after[4], after[5], got, good ? "on, 15 % at most" : "NOT taken, switched off");
	}
	return (dcsWrite(kPanelKey2Off, sizeof(kPanelKey2Off)) == 1) && good;
}

void
AppleCLCD::brightnessMain(void *owner, wait_result_t result __unused)
{
	((AppleCLCD *)owner)->brightnessRun();
	((AppleCLCD *)owner)->release();
}

void
AppleCLCD::brightnessRun(void)
{
	/* The level the boot loader left is where the first fade starts. Unknown: hands off. */
	IOSleep(2000);
	IOLockLock(fPanelLock);
	uint32_t start = 0;
	if (!fPanelAsleep && !fBlanked) {
		holdFrames(true);
		dcsWrite(kPanelKey2On, sizeof(kPanelKey2On));
		start = aorRead();
		dcsWrite(kPanelKey2Off, sizeof(kPanelKey2Off));
		int limit = 1;
		PE_parse_boot_argn("b2l_panel_acl", &limit, sizeof(limit));
		fPanelLimit = limit != 0 && b2l_aor_allowed(start) && currentLimit(true);
		tellPanelCount();
		holdFrames(false);
	}
	IOLockUnlock(fPanelLock);
	b2l_diag_record("B2L BACKLIGHT: the boot loader left AOR %04x: %s\n", start,
	    b2l_aor_allowed(start) ? "the slider drives the panel" : "not a normal level, the panel is left alone");
	if (!b2l_aor_allowed(start)) {
		return;
	}
	uint32_t now = start, seen = 0, notes = 0;
	tellHub(now);
	for (;;) {
		IOLockLock(fBrightLock);
		while (fBrightAsked == seen) IOLockSleep(fBrightLock, &fBrightAsked, THREAD_UNINT);
		seen = fBrightAsked;
		const uint32_t nits16 = fBrightNits;
		IOLockUnlock(fBrightLock);
		const uint32_t target = b2l_aor_for_nits(nits16);
		unsigned steps = 0;
		bool asleep = false;
		while (now != target) {
			const uint32_t next = b2l_aor_fade(now, target);
			IOLockLock(fPanelLock);
			const int sent = aorWrite(next, next == target);
			if (sent == 0) {        /* asleep: light() sends it when the panel wakes */
				fAorWanted = target;
				now = target;
				asleep = true;
			} else if (sent == 1) {
				fAorWanted = now = next;
			}
			IOLockUnlock(fPanelLock);
			if (sent < 0) {
				fAorWanted = 0;
				b2l_diag_record("B2L BACKLIGHT: no more commands this boot, the panel stays as it is\n");
				return;
			}
			steps++;
			if (now != target) {
				IOSleep(16);
			}
			if (__atomic_load_n(&fBrightAsked, __ATOMIC_RELAXED) != seen) {
				break;          /* a newer wish: aim again from here */
			}
		}
		tellHub(now);
		if (now == target && notes < 100) {
			notes++;
			b2l_diag_record("B2L BACKLIGHT: %u.%02u nits: AOR %04x in %u steps%s\n", nits16 >> 16,
			    (nits16 & 0xffff) * 100 >> 16, target, steps, asleep ? ", sent when the panel wakes" : "");
		}
	}
}

void
AppleCLCD::brightnessStart(void)
{
	int mode = 2;
	PE_parse_boot_argn("b2l_backlight", &mode, sizeof(mode));
	if (mode < 1 || gB2LCLCD != this) {
		b2l_diag_record("B2L BACKLIGHT: off\n");
		return;
	}
	if (mode >= 2 && fPanelSleep) {
		fBrightLock = IOLockAlloc();
		thread_t thread;
		retain();
		if (fBrightLock != NULL && kernel_thread_start(&AppleCLCD::brightnessMain, this, &thread) == KERN_SUCCESS) {
			thread_set_thread_name(thread, "b2l brightness"); b2l_light_thread(thread);
			thread_deallocate(thread);
		} else {
			release();
		}
	}
	AppleARMBacklight *service = OSTypeAlloc(AppleARMBacklight);
	bool ok = service != NULL && service->init() && service->describe(500) && service->attach(this);
	if (ok) {
		service->retain();
		__atomic_store_n(&gB2LBacklight, service, __ATOMIC_RELEASE);
		service->registerService();
	}
	b2l_diag_record("B2L BACKLIGHT: AppleARMBacklight %s, commands to the panel %s\n", ok ? "published" : "NOT published",
	    fBrightLock != NULL ? "on" : "off");
	OSSafeReleaseNULL(service);
}
