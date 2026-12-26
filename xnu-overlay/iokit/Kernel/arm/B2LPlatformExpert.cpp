/* SPDX-License-Identifier: BSD-2-Clause
 * Minimal non-Apple device-tree platform for the Exynos 9820 first boot.
 */
#include <pexpert/arm64/board_config.h>
#if defined(B2L)
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOKitKeys.h>
#include <IOKit/IOUserClient.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSString.h>
#include <pexpert/pexpert.h>
#include <uuid/uuid.h>
#include "b2l_platform_uuid.h"
#include <IOKit/IORegistryEntry.h>
#include <IOKit/IOService.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <kern/clock.h>
#include <kern/thread_call.h>
#include <mach/mach_time.h>
#include <arm64/b2l_diag.h>
#include "b2l_rtc.h"
extern "C" void b2l_early_trace(const char *fmt, ...);
/* configd's InterfaceNamer logs "timed out waiting for IOKit to quiesce" and
 * SystemConfiguration clients (Settings) wait on it. Report the root busy
 * state and every busy service so the holder can be identified. Read-only. */
extern "C" void
b2l_iokit_busy_report(void)
{
	IOService *root = IOService::getServiceRoot();
	if (!root) return;
	uint32_t busy = root->getBusyState();
	if (!busy) return;
	b2l_early_trace("B2L IOKIT: root busy=%u\n", busy);
	IORegistryIterator *it = IORegistryIterator::iterateOver(gIOServicePlane, kIORegistryIterateRecursively);
	if (!it) return;
	unsigned listed = 0;
	while (IORegistryEntry *e = it->getNextObject()) {
		IOService *s = OSDynamicCast(IOService, e);
		if (!s || !s->getBusyState() || listed >= 24) continue;
		listed++;
		b2l_early_trace("B2L IOKIT: busy=%u state=0x%llx %s (%s) depth=%u\n", s->getBusyState(),
		    (unsigned long long)s->getState(), s->getName(), s->getMetaClass()->getClassName(), e->getDepth(gIOServicePlane));
	}
	it->release();
}

class B2LPlatformExpert : public IODTPlatformExpert {
	OSDeclareDefaultStructors(B2LPlatformExpert);
public:
	bool start(IOService *provider) APPLE_KEXT_OVERRIDE;
	int haltRestart(unsigned int type) APPLE_KEXT_OVERRIDE;
	void processTopLevel(IORegistryEntry *root) APPLE_KEXT_OVERRIDE;
	const char *deleteList(void) APPLE_KEXT_OVERRIDE;
	const char *excludeList(void) APPLE_KEXT_OVERRIDE;
	long getGMTTimeOfDay(void) APPLE_KEXT_OVERRIDE;
	void setGMTTimeOfDay(long secs) APPLE_KEXT_OVERRIDE;
};
OSDefineMetaClassAndStructors(B2LPlatformExpert, IODTPlatformExpert);

/*
 * The calendar at boot from the S2MPS19 PMIC's RTC (b2l_rtc.h, after
 * malthiscode/ios-b1lte build 0207). Without it the clock starts at 1970 and
 * every TLS certificate looks not yet valid. The PMIC is read once; later
 * callers get that time plus the uptime since. b2l_rtc=0: it is not read.
 * Round 114: this phone's PMIC says 2019 (nothing has set it since), so the clock
 * starts no earlier than the build's commit (b2l_build_epoch.h, from
 * scripts/ci/kernel.sh); iOS corrects it once it reaches a time server.
 * ACPM channel 2 is used only here; B2LMali owns the DVFS and TMU channels.
 */
static volatile uint32_t *b2l_rtc_sram, *b2l_rtc_mbox;
static uint32_t b2l_rtc_sram_read(void *, uint32_t offset) { return b2l_rtc_sram[offset / 4]; }
static void b2l_rtc_sram_write(void *, uint32_t offset, uint32_t value)
{
	b2l_rtc_sram[offset / 4] = value;
	__builtin_arm_dsb(15);
}
static void b2l_rtc_mbox_write(void *, uint32_t offset, uint32_t value)
{
	b2l_rtc_mbox[offset / 4] = value;
	__builtin_arm_dsb(15);
}
static void b2l_rtc_delay(void *, uint32_t us) { IODelay(us); }

#if __has_include("b2l_build_epoch.h")
#include "b2l_build_epoch.h"
#endif
#ifndef B2L_BUILD_EPOCH
#define B2L_BUILD_EPOCH 0LL
#endif

/* Round 122: the PMIC's counter itself, whatever date it says, and when it was
 * read; see b2l_monotonic_seconds. */
static int64_t b2l_rtc_counter;
static uint64_t b2l_rtc_counter_at;

/*
 * Round 157: what iOS's clocks count from, in seconds since 2000: the PMIC's counter; and when that was not read, or says
 * a date from before this kernel was made, this kernel's date. Never the start of the phone: PowerlogCore keeps one archive
 * for each day between the first and the last row of its battery table, by that clock. With rows of a count from the start
 * and rows of one from 2000 in it (the start that brought round 149) that was 9856 days: boots 168 and 169 made one after
 * the other, 10 MB/s and three quarters of a CPU for some 19 hours to come.
 */
static int64_t
b2l_count_from(void)
{
	const int64_t least = B2L_BUILD_EPOCH - 946684800;

	return b2l_rtc_counter > least ? b2l_rtc_counter : least > 0 ? least : 0;
}

static int64_t
b2l_pmic_rtc_seconds(void)
{
	static const char *const steps[] = { "ok", "no ACPM channel 2", "update register not read", "latch refused",
		                             "bulk read refused", "implausible date" };
	int enabled = 1, why = 1;
	uint8_t d[B2L_RTC_NREGS] = {};
	PE_parse_boot_argn("b2l_rtc", &enabled, sizeof(enabled));
	if (!enabled) {
		IOLog("B2L RTC: not read (b2l_rtc=0)\n");
		return 0;
	}
	IOMemoryDescriptor *m = IOMemoryDescriptor::withPhysicalAddress(B2L_ACPM_MAILBOX, B2L_ACPM_MAILBOX_BYTES, kIODirectionInOut);
	IOMemoryMap *mbox = m ? m->map(kIOMapInhibitCache) : NULL;
	OSSafeReleaseNULL(m);
	m = IOMemoryDescriptor::withPhysicalAddress(B2L_ACPM_SRAM, B2L_ACPM_SRAM_BYTES, kIODirectionInOut);
	IOMemoryMap *sram = m ? m->map(kIOMapInhibitCache) : NULL;
	OSSafeReleaseNULL(m);
	if (mbox == NULL || sram == NULL) {
		IOLog("B2L RTC: ACPM not mapped\n");
		OSSafeReleaseNULL(mbox);
		OSSafeReleaseNULL(sram);
		return 0;
	}
	b2l_rtc_mbox = (volatile uint32_t *)mbox->getVirtualAddress();
	b2l_rtc_sram = (volatile uint32_t *)sram->getVirtualAddress();
	struct b2l_acpm_io io = { NULL, b2l_rtc_sram_read, b2l_rtc_sram_write, b2l_rtc_mbox_write, b2l_rtc_delay };
	int64_t t = b2l_rtc_read(&io, d, &why);
	if (why == 0 || why == 5) {
		b2l_rtc_counter_at = mach_continuous_time();
		b2l_rtc_counter = b2l_rtc_to_epoch(d) - 946684800;     /* from 2000, where the chip starts */
	}
	b2l_rtc_sram = b2l_rtc_mbox = NULL;
	OSSafeReleaseNULL(mbox);
	OSSafeReleaseNULL(sram);
	/* The date is the user's: only its year and whether it was taken are logged. */
	IOLog("B2L RTC: %s, year 20%02u, %s\n", steps[why < 6 ? why : 1], (unsigned)(d[6] & 0x7f), t ? "calendar set from the PMIC" : "not used");
	return t;
}

/*
 * Round 122: kern.monotonicclock (bsd/kern/b2l_diag.c), the seconds of a clock
 * that is never set while the phone runs and goes on across sleeps and restarts. locationd keeps its
 * times in it and logged a fault 93 times in boot 121 because it was missing.
 * The PMIC's counter plus the time since it was read (b2l_count_from).
 */
extern "C" uint32_t
b2l_monotonic_seconds(void)
{
	const uint64_t now = mach_continuous_time();
	uint64_t ns;
	absolutetime_to_nanoseconds(now - b2l_rtc_counter_at, &ns);
	const uint64_t seconds = (uint64_t)b2l_count_from() + ns / NSEC_PER_SEC;
	return seconds > INT32_MAX ? INT32_MAX : (uint32_t)seconds;
}

/*
 * Round 149: kern.monotonicclock_usecs goes on from the PMIC's counter too, as an iPhone's does from its power chip's, so
 * that what timed kept on the disk holds at the next start (bsd/kern/b2l_timed_pair.h). b2l_clock_kept=0: from the start
 * of the phone, as before.
 */
static bool
b2l_count_wanted(void)
{
	static int wanted = -1;

	if (wanted < 0) {
		int on = 1;
		PE_parse_boot_argn("b2l_clock_kept", &on, sizeof(on));
		wanted = on != 0;
	}
	return wanted != 0;
}

/* It is the PMIC's own count, which the next start goes on with; not this kernel's date in its place (b2l_count_from). */
extern "C" bool
b2l_clock_kept(void)
{
	return b2l_count_wanted() && b2l_rtc_counter > 0 && b2l_count_from() == b2l_rtc_counter;
}

extern "C" uint64_t
b2l_monotonic_usecs(uint64_t continuous)
{
	const bool on = b2l_count_wanted();
	uint64_t ns;

	absolutetime_to_nanoseconds(on ? continuous - b2l_rtc_counter_at : continuous, &ns);
	return (on ? (uint64_t)b2l_count_from() * USEC_PER_SEC : 0) + ns / NSEC_PER_USEC;
}

/* The calendar less the time since the start, in nanoseconds; 0: not known yet. One word, so that whoever reads it while
 * it is set has the one or the other. */
static int64_t b2l_calendar_ns;

/* The PMIC had a date to believe when the phone started. */
static bool b2l_date_known;

static int64_t
b2l_uptime_ns(void)
{
	uint64_t ns;
	absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
	return (int64_t)ns;
}

long
B2LPlatformExpert::getGMTTimeOfDay(void)
{
	static bool read;
	if (!read) {
		read = true;
		int64_t base = b2l_pmic_rtc_seconds();
		if (base < B2L_BUILD_EPOCH) {
			base = B2L_BUILD_EPOCH;
			IOLog("B2L RTC: the clock starts at the build's date\n");
		} else {
			b2l_date_known = base != 0;
		}
		if (base != 0) {
			__atomic_store_n(&b2l_calendar_ns, base * (int64_t)NSEC_PER_SEC - b2l_uptime_ns(), __ATOMIC_RELEASE);
		}
	}
	const int64_t calendar = __atomic_load_n(&b2l_calendar_ns, __ATOMIC_ACQUIRE);
	return calendar ? (long)((calendar + b2l_uptime_ns()) / (int64_t)NSEC_PER_SEC) : 0;
}

/* Round 145, for b2l_data_volume.c: iOS starts with a date that needs nobody's correction. */
extern "C" bool
b2l_clock_date_known(void)
{
	return b2l_date_known;
}

/*
 * Round 145, for kern.monotoniclock_offset_usecs until timed has set it: what the microseconds of
 * kern.monotonicclock_usecs want added to be the date. 0, "not known", when the PMIC had no date.
 */
extern "C" int64_t
b2l_clock_offset_usecs(void)
{
	const int64_t calendar = __atomic_load_n(&b2l_calendar_ns, __ATOMIC_ACQUIRE);

	if (!b2l_date_known || calendar == 0) {
		return 0;
	}
	return (calendar + b2l_uptime_ns()) / (int64_t)NSEC_PER_USEC - (int64_t)b2l_monotonic_usecs(mach_continuous_time());
}

/*
 * Round 144: iOS has set the time (settimeofday, once the network has told it; XNU calls this after it with no lock held).
 * The PMIC counts through restarts and with the phone off, but nobody had ever told it the date: every start was at the
 * build's date until the Wi-Fi was there, 65 to 72 s in, and stayed there without a network: a wrong clock in the car,
 * certificates judged on a wrong day, and then a jump of hours. Now it is told, when it is 2 s off or more, and the
 * next start reads it (b2l_pmic_rtc_seconds). Registers fed by the battery, not a memory that wears; at most 32 times
 * a start all the same. b2l_rtc_set=0: never.
 *
 * kern.monotonicclock counts from the PMIC as this start found it, so it does not jump now; with the next start it goes
 * on from the date given here, once by years, from then on by what the clock was off.
 *
 * Round 149: the pairs timed keeps are on that count, so a chip that is set is told to the next start first
 * (b2l_clock_moves: a mark on the disk, without which the chip stays as it is). That start has to wait for the network
 * again, so it is done at 5 s off, not 2: the chip's crystal is a second or two a day at most, and timed's own pair has
 * the date to the second meanwhile. A chip that had no date to believe is set in any case, and the mark is made then too:
 * the pairs of this start are on a count from this kernel's date (b2l_count_from), near enough to be taken for the chip's.
 */
extern "C" int b2l_pmic_clock_set(int64_t seconds);     /* B2LMali.cpp */
extern "C" bool b2l_clock_moves(void);                  /* bsd/kern/b2l_data_volume.c */

void
B2LPlatformExpert::setGMTTimeOfDay(long secs)
{
	static int64_t chip_ns;         /* the chip's date less the uptime, as last written here; 0: not yet */
	static volatile UInt32 writing;
	static unsigned times;
	int on = 1;

	if (secs < B2L_RTC_FLOOR || secs < B2L_BUILD_EPOCH) {
		return;                 /* a date from before this kernel was made is not one to keep */
	}
	const int64_t uptime = b2l_uptime_ns(), want = secs * (int64_t)NSEC_PER_SEC - uptime;
	__atomic_store_n(&b2l_calendar_ns, want, __ATOMIC_RELEASE);
	PE_parse_boot_argn("b2l_rtc_set", &on, sizeof(on));
	if (!on || !OSCompareAndSwap(0, 1, &writing)) {
		return;
	}
	int64_t chip = chip_ns;
	if (chip == 0 && b2l_rtc_counter > 0) {
		uint64_t since;
		absolutetime_to_nanoseconds(mach_continuous_time() - b2l_rtc_counter_at, &since);
		chip = (b2l_rtc_counter + 946684800) * (int64_t)NSEC_PER_SEC + (int64_t)since - uptime;
	}
	const int64_t off = (want - chip) / (int64_t)NSEC_PER_SEC, most = b2l_clock_kept() && b2l_date_known ? 5 : 2;
	if ((chip == 0 || off >= most || off <= -most) && times < 32) {
		times++;
		const int e = b2l_count_wanted() && !b2l_clock_moves() ? -2 : b2l_pmic_clock_set(secs);
		if (e == 0) {
			chip_ns = want;
		}
		/* how far off it was, not the date, which is the user's */
		b2l_diag_record("B2L RTC: iOS has set the time; the PMIC's clock was %lld s off: %s (%d)\n",
		    chip == 0 ? 0LL : (long long)off, e == 0 ? "set, the next start has the date" : "not set", e);
	}
	OSCompareAndSwap(1, 0, &writing);
}

/* From StachowiakDawid/beyond2lte-ios (B2LPower.cpp): real power-off and restart
 * through the PMU instead of "CPU halted" / "Halt/Restart Timed Out". */
extern "C" void b2l_power_init(void);
extern "C" bool b2l_power_halt_restart(unsigned int type);

int
B2LPlatformExpert::haltRestart(unsigned int type)
{
	return b2l_power_halt_restart(type) ? 0 : IODTPlatformExpert::haltRestart(type);
}

/*
 * From StachowiakDawid/beyond2lte-ios build 0142.
 * configd's InterfaceNamer reports nothing until it has opened this service, or
 * until its timeout passes, and everything that lists network interfaces waits for
 * that report: Settings froze behind it. The real class lives in IONetworkingFamily,
 * which this kernel does not have. configd only uses the connection to register
 * interfaces, and this port has none, so the user client has no methods.
 */
class IONetworkStack : public IOService {
	OSDeclareDefaultStructors(IONetworkStack);
};
OSDefineMetaClassAndStructors(IONetworkStack, IOService);

class IONetworkStackUserClient : public IOUserClient {
	OSDeclareDefaultStructors(IONetworkStackUserClient);
public:
	bool start(IOService *provider) APPLE_KEXT_OVERRIDE;
	IOReturn clientClose(void) APPLE_KEXT_OVERRIDE;
	IOReturn setProperties(OSObject *properties) APPLE_KEXT_OVERRIDE;
};
OSDefineMetaClassAndStructors(IONetworkStackUserClient, IOUserClient);

/*
 * Round 111: boot 110 had en0 up for a minute and iOS never asked it for an address. Whether and
 * when configd's interface namer opened this (it waits for it before it reports the registry quiet,
 * malthiscode/ios-b1lte B1L-0156), and whether it asked to name an interface, go in the log.
 */
static uint64_t
b2l_seconds_since_boot(void)
{
	uint64_t ns;
	absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
	return ns / NSEC_PER_SEC;
}

bool
IONetworkStackUserClient::start(IOService *provider)
{
	if (!IOUserClient::start(provider)) {
		return false;
	}
	IOLog("B2L: IONetworkStack opened (configd's interface namer) at %llu s; registry busy %u\n",
	    b2l_seconds_since_boot(), (unsigned)IOService::getServiceRoot()->getBusyState());
	return true;
}

IOReturn
IONetworkStackUserClient::clientClose(void)
{
	IOLog("B2L: IONetworkStack closed at %llu s\n", b2l_seconds_since_boot());
	if (!isInactive()) {
		terminate();
	}
	return kIOReturnSuccess;
}

/* configd names an interface that has no unit through this; en0 is born named, so it is refused */
IOReturn
IONetworkStackUserClient::setProperties(OSObject *properties)
{
	static unsigned said;
	(void)properties;
	if (said++ < 4) {
		IOLog("B2L: IONetworkStack: configd asked to name an interface; refused (interfaces here are born named)\n");
	}
	return kIOReturnUnsupported;
}

/*
 * Round 144, for CarPlay without a cable. A phone tells the car two names of its own over Bluetooth, so that the car
 * knows it again on the other road: its Bluetooth address and the serial number it has on USB. accessoryd reads the
 * second one here, "serialNumber" in the "DeviceDescription" of a service of class IOUSBDeviceController; this kernel
 * has no such class, so every car got the message with half of it missing (0x4e0e, 28 bytes, boots 139 to 150).
 * The number is made up (b2l_platform_uuid.h) and never goes in the log. The service has nothing else: no user client,
 * and what somebody wants to set in it is refused, as an IOService does.
 * It comes B2L_USB_NAME_SECONDS after the start and not with the others: lockdownd looks for the class for 30 s at its
 * own start, to describe the phone on a USB controller that is not there. b2l_usb_name=0: no service, as before.
 */
#define B2L_USB_NAME_SECONDS 100

class IOUSBDeviceController : public IOService {
	OSDeclareDefaultStructors(IOUSBDeviceController);
};
OSDefineMetaClassAndStructors(IOUSBDeviceController, IOService);

static char b2l_usb_name[B2L_USB_SERIAL_DIGITS + 1];

static void
b2l_usb_name_publish(thread_call_param_t owner, thread_call_param_t)
{
	IOUSBDeviceController *controller = OSTypeAlloc(IOUSBDeviceController);
	OSDictionary *description = OSDictionary::withCapacity(1);
	OSString *serial = OSString::withCString(b2l_usb_name);
	bool there = false;

	if (controller != nullptr && description != nullptr && serial != nullptr && description->setObject("serialNumber", serial) &&
	    controller->init() && controller->setProperty("DeviceDescription", description) &&
	    controller->attach((IOService *)owner)) {
		controller->registerService();
		there = true;
	}
	IOLog("B2L: the phone's name on USB, for a car's second road: %s\n", there ? "published" : "could not be published");
	OSSafeReleaseNULL(serial);
	OSSafeReleaseNULL(description);
	OSSafeReleaseNULL(controller);
}

static void
b2l_usb_name_later(IOService *owner, const void *id, size_t length)
{
	int on = 1;
	uint64_t when;

	PE_parse_boot_argn("b2l_usb_name", &on, sizeof(on));
	if (on == 0) {
		IOLog("B2L: the phone's name on USB: left out (b2l_usb_name=0)\n");
		return;
	}
	b2l_usb_serial(id, length, b2l_usb_name);
	thread_call_t call = thread_call_allocate(b2l_usb_name_publish, owner);
	if (call != nullptr) {
		clock_interval_to_deadline(B2L_USB_NAME_SECONDS, NSEC_PER_SEC, &when);
		thread_call_enter_delayed(call, when);
	}
}

/*
 * Round 139: the model's internal name. hw.model (IODTPlatformExpert::getModelName) is the first "compatible" of the
 * root, and MobileGestalt's HWModelStr is hw.model. Here it was "samsung,beyond2lte", and what iOS keeps in a folder of
 * the model's name was not found: the haptic server in audiomxd looked for /Library/Audio/Tunings/samsung,beyond2lte/
 * Haptics/hapticengineconfig.plist and gave up ("Haptic Engine & Server Failure", boot 142), so the phone never
 * vibrated and every feedback kept SpringBoard waiting for a server that was not there. As in an iPhone17,2's own
 * device tree the root says "D94AP", "iPhone17,2" now, and "D94AP" as its target-sub-type; the Samsung name stays after
 * them for this port's drivers, which have matched by now. The way of malthiscode/ios-b1lte (B1L-0274, BSD-2-Clause),
 * on this same phone. b2l_hw_model=0 leaves the root as it was. MobileGestalt keeps the old name on the disk:
 * bsd/kern/b2l_persona_seed.c sets that file aside once more.
 */
static void
b2l_model_name(IOService *root)
{
	static const char names[] = "D94AP\0iPhone17,2"; /* and the last one's end */
	int on = 1;
	PE_parse_boot_argn("b2l_hw_model", &on, sizeof(on));
	OSData *have = OSDynamicCast(OSData, root->getProperty("compatible"));
	bool changed = false;
	if (on != 0 && have != nullptr && have->getLength() >= sizeof("D94AP") &&
	    memcmp(have->getBytesNoCopy(), "D94AP", sizeof("D94AP")) != 0) {
		OSData *all = OSData::withCapacity((unsigned)sizeof(names) + have->getLength());
		if (all != nullptr && all->appendBytes(names, sizeof(names)) && all->appendBytes(have)) {
			changed = root->setProperty("compatible", all);
		}
		OSSafeReleaseNULL(all);
	}
	if (changed && root->getProperty("target-sub-type") == nullptr) {
		OSData *type = OSData::withBytes("D94AP", sizeof("D94AP"));
		if (type != nullptr) {
			root->setProperty("target-sub-type", type);
			type->release();
		}
	}
	IOLog("B2L: the model's internal name: %s\n", changed ? "D94AP (hw.model), the Samsung name after it" :
	    on == 0 ? "left alone (b2l_hw_model=0)" : "left alone");
}

bool
B2LPlatformExpert::start(IOService *provider)
{
	b2l_power_init();
	IOLog("B2L: starting device-tree platform expert\n");
	if (!IODTPlatformExpert::start(provider)) {
		return false;
	}
	b2l_model_name(provider);
    IORegistryEntry *chosen=IORegistryEntry::fromPath("/chosen",gIODTPlane);
    OSData *wifi=chosen?OSDynamicCast(OSData,chosen->getProperty("mac-address-wifi0")):nullptr;
    bool wifiPresent=wifi&&wifi->getLength()==6;
    IOLog("B2L: WiFi MAC metadata %s (address redacted)\n",wifiPresent?"present, 6 bytes":"absent");
    /* From StachowiakDawid/beyond2lte-ios build 0138: gethostuuid() (configd,
     * timed, rapportd) waits with no timeout for IOPlatformUUID, which XNU only
     * derives from iBoot's chip ids. Publish a stable one when XNU has not. */
    if(provider->getProperty(kIOPlatformUUIDKey)==nullptr){
        uint8_t uuid[16];
        uuid_string_t text;
        b2l_platform_uuid(wifiPresent?wifi->getBytesNoCopy():nullptr,wifiPresent?wifi->getLength():0,uuid);
        uuid_unparse(uuid,text);
        OSString *string=OSString::withCString(text);
        provider->setProperty(kIOPlatformUUIDKey,string);
        publishResource(kIOPlatformUUIDKey,string);
        OSSafeReleaseNULL(string);
        IOLog("B2L: IOPlatformUUID published, %s\n",wifiPresent?"unit-specific":"constant");
    }
    b2l_usb_name_later(this,wifiPresent?wifi->getBytesNoCopy():nullptr,wifiPresent?wifi->getLength():0);
    if(chosen)chosen->release();
    uint32_t sleepDisabled=0;
    if(PE_get_default("sleep-disabled",&sleepDisabled,sizeof(sleepDisabled)) && sleepDisabled)
        IOLog("B2L PM: system sleep disabled until CPU suspend/resume support is available\n");
	registerService();
	IONetworkStack *stack = OSTypeAlloc(IONetworkStack);
	if (stack != nullptr && stack->init() && stack->attach(this)) {
		stack->setProperty(kIOUserClientClassKey, "IONetworkStackUserClient");
		stack->registerService();
		IOLog("B2L: IONetworkStack published for configd (no interfaces)\n");
	}
	OSSafeReleaseNULL(stack);
	IOLog("B2L: platform expert registered; software product iPhone17,2, Samsung B2L hardware\n");
	return true;
}

const char *B2LPlatformExpert::deleteList(void) { return "()"; }
const char *B2LPlatformExpert::excludeList(void)
{
	return "('chosen', 'defaults', 'cpus', 'options')";
}

void
B2LPlatformExpert::processTopLevel(IORegistryEntry *root)
{
	/* There is no Apple NVRAM /options service.  Publish the real boot CPU
	 * without fabricating a firmware NVRAM device. */
	IORegistryEntry *cpus = root->childFromPath("cpus", gIODTPlane);
	if (cpus != nullptr) {
		createNubs(this, IODTFindMatchingEntries(cpus, kIODTExclusive, nullptr));
		cpus->release();
	}
	createNubs(this, IODTFindMatchingEntries(root, kIODTExclusive, excludeList()));
    IORegistryEntry *armio=root->childFromPath("arm-io",gIODTPlane);
    if(armio){createNubs(this,IODTFindMatchingEntries(armio,kIODTExclusive,"('gic')"));armio->release();}

}
#endif
