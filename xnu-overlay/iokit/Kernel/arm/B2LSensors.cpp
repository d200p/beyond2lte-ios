/* SPDX-License-Identifier: BSD-2-Clause
 * Round 151: what the phone measures of itself, given to iOS: its temperatures, how hot that is in iOS's own words, and what
 * its parts draw.
 *
 *  - The temperatures: HID sensors (hid/B2LHIDHeat.h), and the level of heat through AppleSMCSensorDispatcher, the service
 *    iOS's thermalmonitord takes it from on this model (b2l_heat.h). That program looks for the service once, when it begins:
 *    it is made before any program runs.
 *  - The power: the PMICs' own meters (b2l_power_meter.h). iOS gets the GPU's on the accelerator (FilteredGPUPower, in
 *    milliwatts, the mean of the last seconds), and the energy of the processors, the GPU and the RAM as IOReport channels of
 *    the group iOS keeps them in ("Energy Model"), with how long the GPU was off and at work.
 *  - The log: what each supply drew, one line for each stretch of the display on or off, under B2L POWER. It says where the
 *    battery goes, which until now was worked out by turning things off.
 *
 * Nothing here is made up: a value that was not measured is not given. One thread, which reads every 5 s with the display on
 * and every 20 s in the dark; the chip's temperatures are the ones the clusters' thread reads anyway.
 *
 * Boot arguments: b2l_heat=0 no level of heat and no HID sensors, 2 the level is worked out and said but iOS is told 0;
 * b2l_meters=0 the meters are left alone; b2l_ioreport=0 no IOReportHub.
 */
#include <IOKit/IOService.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOUserClient.h>
#include <IOKit/IOKitKeys.h>
#include <IOKit/IOKitKeysPrivate.h>
#include <IOKit/IOKernelReporters.h>
#include <kern/clock.h>
#include <sys/proc.h>
#include <pexpert/pexpert.h>
#include <arm64/b2l_diag.h>
#include "b2l_acpm.h"
#include "b2l_power_meter.h"
#include "b2l_heat.h"
extern "C" void thread_set_thread_name(thread_t, const char *);
/* a service nobody waits for: on the small cores, unless they are full (osfmk/arm64/b2l_acpm_dvfs.c; b2l_light=0) */
extern "C" void b2l_light_thread(thread_t);

extern "C" int b2l_fb_display_is_off(void);
extern "C" bool b2l_battery_thermistors(int centi[3], bool known[3]);           /* B2LBattery.cpp */
extern "C" bool b2l_chip_temperatures(int to[B2L_TMU_COUNT]);                   /* B2LMali.cpp, and the three below */
extern "C" bool b2l_gpu_numbers(struct b2l_gpu_numbers *to);
extern "C" IOService *b2l_accelerator(void);
extern "C" int b2l_pmic_meter(void *ctx, uint8_t speedy, uint8_t reg, uint8_t value, uint8_t mask, uint8_t *read);
extern "C" void b2l_hid_heat_publish(void);                                     /* hid/B2LHIDHeat.h */
extern "C" void b2l_hid_heat(unsigned which, bool known, int centi);
extern "C" void b2l_reports_start(void);                                        /* B2LReports.cpp */
extern "C" bool b2l_modem_state(uint32_t state[3]);                             /* B2LPower.cpp */

#define B2L_SENSORS_EVERY_MS    5000
#define B2L_SENSORS_DARK_MS     20000
#define B2L_SENSORS_STRETCH_MS  1800000
#define B2L_SENSORS_EVERY_AFTER_MS      2400000 /* 40 min of dark: every rest of the night is in force */
#define B2L_SENSORS_ROUND_MS    45000           /* two rounds of the main chip's meter and a little */
#define B2L_SENSORS_AFTER_MS    10000           /* the ACPM's channels are opened by then */
#define B2L_SENSORS_MAIN_MS     20000           /* the main chip's meter, which needs some 16 s for a round */

/* The level of heat, for the dispatcher's clients. */
static uint32_t gB2LHeatLevel;

class AppleSMCSensorDispatcher : public IOService {
	OSDeclareDefaultStructors(AppleSMCSensorDispatcher);
};
OSDefineMetaClassAndStructors(AppleSMCSensorDispatcher, IOService);

class AppleSMCSensorDispatcherUserClient : public IOUserClient {
	OSDeclareDefaultStructors(AppleSMCSensorDispatcherUserClient);
public:
	bool start(IOService *provider) APPLE_KEXT_OVERRIDE;
	IOReturn clientClose(void) APPLE_KEXT_OVERRIDE;
	IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *args, IOExternalMethodDispatch *dispatch, OSObject *target,
	    void *reference) APPLE_KEXT_OVERRIDE;
};
OSDefineMetaClassAndStructors(AppleSMCSensorDispatcherUserClient, IOUserClient);

bool
AppleSMCSensorDispatcherUserClient::start(IOService *provider)
{
	if (!IOUserClient::start(provider)) {
		return false;
	}
	setProperty(kIOUserClientDefaultLockingKey, kOSBooleanTrue);
	setProperty(kIOUserClientDefaultLockingSetPropertiesKey, kOSBooleanTrue);
	setProperty(kIOUserClientDefaultLockingSingleThreadExternalMethodKey, kOSBooleanFalse);
	return true;
}

IOReturn
AppleSMCSensorDispatcherUserClient::clientClose(void)
{
	if (!isInactive()) {
		terminate();
	}
	return kIOReturnSuccess;
}

/* 0: how many values there are; 1: their names; 2: the values; each fifteen words, the ones without a value 0. */
IOReturn
AppleSMCSensorDispatcherUserClient::externalMethod(uint32_t selector, IOExternalMethodArguments *args,
    IOExternalMethodDispatch *dispatch __unused, OSObject *target __unused, void *reference __unused)
{
	static unsigned said;
	uint32_t words[B2L_SMC_WORDS] = { 0 };

	if (selector > 2) {
		return kIOReturnUnsupported;
	}
	if (selector == 0) {
		if (args->scalarOutputCount < 1) {
			return kIOReturnBadArgument;
		}
		args->scalarOutput[0] = 1;
		args->scalarOutputCount = 1;
		if (said++ < 4) {
			b2l_diag_record("B2L HEAT: pid %d asks for the level of heat\n", proc_selfpid());
		}
		return kIOReturnSuccess;
	}
	if (args->structureOutput == NULL || args->structureOutputSize < sizeof(words)) {
		return kIOReturnBadArgument;
	}
	words[0] = selector == 1 ? B2L_SMC_LEVEL : __atomic_load_n(&gB2LHeatLevel, __ATOMIC_RELAXED);
	memcpy(args->structureOutput, words, sizeof(words));
	args->structureOutputSize = sizeof(words);
	return kIOReturnSuccess;
}

/* The channels iOS's reports know. */
#define B2L_REPORT_CPU          IOREPORT_MAKEID('C', 'P', 'U', ' ', 'n', 'J', ' ', ' ')
#define B2L_REPORT_GPU          IOREPORT_MAKEID('G', 'P', 'U', ' ', 'n', 'J', ' ', ' ')
#define B2L_REPORT_RAM          IOREPORT_MAKEID('D', 'R', 'A', 'M', ' ', 'n', 'J', ' ')
#define B2L_REPORT_PHASE        IOREPORT_MAKEID('G', 'P', 'U', 'P', 'H', ' ', ' ', ' ')
#define B2L_REPORT_OFF          IOREPORT_MAKEID('O', 'F', 'F', ' ', ' ', ' ', ' ', ' ')
#define B2L_REPORT_ON           IOREPORT_MAKEID('P', '1', ' ', ' ', ' ', ' ', ' ', ' ')

/* The last reading of each chip, in mW, for the measures in the dark (b2l_dark.h): all that is followed, and the disk's supply. */
static uint32_t gB2LPowerWhole[B2L_METER_CHIPS], gB2LPowerDisk;
extern "C" uint32_t b2l_power_now(uint32_t *disk);
extern "C" uint32_t
b2l_power_now(uint32_t *disk)
{
	*disk = __atomic_load_n(&gB2LPowerDisk, __ATOMIC_RELAXED);
	return __atomic_load_n(&gB2LPowerWhole[B2L_METER_MAIN], __ATOMIC_RELAXED) + __atomic_load_n(&gB2LPowerWhole[B2L_METER_SUB], __ATOMIC_RELAXED);
}

class B2LSensors : public IOService {
	OSDeclareDefaultStructors(B2LSensors);
	struct b2l_meter_sum sum;
	struct b2l_heat heat;
	struct b2l_gpu_numbers gpuBefore, gpuStretch;
	uint64_t readAt[B2L_METER_CHIPS];       /* ms; 0: not read yet, and no time to give a reading to */
	uint64_t stretchAt, startedAt, darkSince;
	/* round 171: the panel's own supplies over the stretch (b2l_panel_meter.h) */
	uint64_t panelAt, panelSum[8];
	unsigned panelReads;
	void panel(uint64_t now);
	bool everyDone;
	bool everySupply();
	unsigned heatSaid, lines, meterLost, ticks;
	int heatMode;
	bool meters, stretchDark;
	OSSet *reporters;
	IOSimpleReporter *energy;
	IOStateReporter *phases;
	IOLock *reportLock;

	static uint64_t nowMS() { uint64_t ns = 0; absolutetime_to_nanoseconds(mach_absolute_time(), &ns); return ns / 1000000; }
	static void wait(void *ctx __unused, uint32_t us) { IOSleep((us + 999) / 1000); }
	static void main(void *owner, wait_result_t result);
	void run();
	void temperatures(bool dark);
	void measure(uint64_t now, bool dark, bool all);
	void gpu(uint64_t now, uint32_t microwatts, bool measured);
	void stretch(uint64_t now, bool dark);
	bool makeReporters();
	void refreshReporters();
public:
	bool start(IOService *provider) APPLE_KEXT_OVERRIDE;
	IOReturn configureReport(IOReportChannelList *channels, IOReportConfigureAction action, void *result, void *destination) APPLE_KEXT_OVERRIDE;
	IOReturn updateReport(IOReportChannelList *channels, IOReportUpdateAction action, void *result, void *destination) APPLE_KEXT_OVERRIDE;
};
OSDefineMetaClassAndStructors(B2LSensors, IOService);

bool
B2LSensors::start(IOService *provider)
{
	int wanted = 1;

	if (!IOService::start(provider)) {
		return false;
	}
	heatMode = 1;
	PE_parse_boot_argn("b2l_heat", &heatMode, sizeof(heatMode));
	PE_parse_boot_argn("b2l_meters", &wanted, sizeof(wanted));
	meters = wanted != 0;
	b2l_reports_start();
	if (!makeReporters()) {
		b2l_diag_record("B2L REPORTS: the phone's own channels could not be made\n");
	}
	if (heatMode != 0) {
		AppleSMCSensorDispatcher *smc = OSTypeAlloc(AppleSMCSensorDispatcher);
		if (smc != NULL && smc->init() && smc->attach(this)) {
			smc->setProperty(kIOUserClientClassKey, "AppleSMCSensorDispatcherUserClient");
			if (smc->start(this)) {
				smc->registerService();
			} else {
				smc->detach(this);
			}
		}
		OSSafeReleaseNULL(smc);
		b2l_hid_heat_publish();
	}
	thread_t thread;
	retain();
	if (kernel_thread_start(&B2LSensors::main, this, &thread) != KERN_SUCCESS) {
		release();
		return false;
	}
	thread_set_thread_name(thread, "b2l meters"); b2l_light_thread(thread);
	thread_deallocate(thread);
	registerService();
	b2l_diag_record("B2L HEAT: iOS is %s; the power meters are %s\n", heatMode == 0 ? "not told the heat (b2l_heat=0)" :
	    heatMode == 2 ? "told it is cool whatever is measured (b2l_heat=2)" : "told the heat as it is measured", meters ? "used" : "left alone (b2l_meters=0)");
	return true;
}

bool
B2LSensors::makeReporters()
{
	static const struct { uint64_t id; const char *name; } supplies[] = {
		{ B2L_REPORT_CPU, "CPU Energy" }, { B2L_REPORT_GPU, "GPU Energy" }, { B2L_REPORT_RAM, "DRAM" } };

	reportLock = IOLockAlloc();
	reporters = OSSet::withCapacity(2);
	/* "Field" too: analyticsd reads the plain numbers of that sort, which every iPhone has. With none to be had its subscription
	 * fails, it takes the sample as made all the same, and reads a dictionary that is not there: three deaths at each start. */
	energy = IOSimpleReporter::with(this, kIOReportCategoryPower | kIOReportCategoryField, kIOReportUnit_nJ);
	phases = IOStateReporter::with(this, kIOReportCategoryPerformance, 2, kIOReportUnit_ns);
	if (reportLock == NULL || reporters == NULL || energy == NULL || phases == NULL) {
		OSSafeReleaseNULL(reporters);           /* nothing is told then */
		return false;
	}
	for (unsigned i = 0; i < sizeof(supplies) / sizeof(supplies[0]); i++) {
		(void)energy->addChannel(supplies[i].id, supplies[i].name);
	}
	(void)phases->addChannel(B2L_REPORT_PHASE, "GPUPH");
	(void)phases->setStateID(B2L_REPORT_PHASE, 0, B2L_REPORT_OFF);
	(void)phases->setStateID(B2L_REPORT_PHASE, 1, B2L_REPORT_ON);
	reporters->setObject(energy);
	reporters->setObject(phases);
	return IOReportLegend::addReporterLegend(this, energy, "Energy Model", NULL) == kIOReturnSuccess &&
	    IOReportLegend::addReporterLegend(this, phases, "GPU Stats", "GPU Performance States") == kIOReturnSuccess;
}

/* What the reporters hold, at the moment somebody reads them. */
void
B2LSensors::refreshReporters()
{
	struct b2l_gpu_numbers g = {};

	IOLockLock(reportLock);
	(void)energy->setValue(B2L_REPORT_CPU, (int64_t)(sum.total_nj[B2L_METER_MAIN][1] + sum.total_nj[B2L_METER_MAIN][2] +
	    sum.total_nj[B2L_METER_MAIN][3]));
	(void)energy->setValue(B2L_REPORT_GPU, (int64_t)sum.total_nj[B2L_METER_SUB][B2L_METER_GPU]);
	(void)energy->setValue(B2L_REPORT_RAM, (int64_t)sum.total_nj[B2L_METER_SUB][1]);
	if (b2l_gpu_numbers(&g)) {
		const uint64_t up = nowMS() * 1000000;
		(void)phases->overrideChannelState(B2L_REPORT_PHASE, B2L_REPORT_OFF, up > g.on_ns ? up - g.on_ns : 0, 0, 0);
		(void)phases->overrideChannelState(B2L_REPORT_PHASE, B2L_REPORT_ON, g.on_ns, 0, 0);
	}
	IOLockUnlock(reportLock);
}

IOReturn
B2LSensors::configureReport(IOReportChannelList *channels, IOReportConfigureAction action, void *result, void *destination)
{
	const IOReturn e = reporters != NULL ? IOReporter::configureAllReports(reporters, channels, action, result, destination) : kIOReturnSuccess;
	return e == kIOReturnSuccess ? IOService::configureReport(channels, action, result, destination) : e;
}

IOReturn
B2LSensors::updateReport(IOReportChannelList *channels, IOReportUpdateAction action, void *result, void *destination)
{
	IOReturn e = kIOReturnSuccess;

	if (reporters != NULL) {
		refreshReporters();
		e = IOReporter::updateAllReports(reporters, channels, action, result, destination);
	}
	return e == kIOReturnSuccess ? IOService::updateReport(channels, action, result, destination) : e;
}

void
B2LSensors::temperatures(bool dark)
{
	int centi[3] = { 0, 0, 0 }, chip[B2L_TMU_COUNT], hottest = -1;
	bool known[3] = { false, false, false };

	(void)b2l_battery_thermistors(centi, known);
	const bool chipKnown = b2l_chip_temperatures(chip);
	for (unsigned i = 0; i < 3; i++) {
		b2l_hid_heat(i, known[i], centi[i]);
	}
	for (unsigned i = 0; i < B2L_TMU_COUNT; i++) {
		b2l_hid_heat(3 + i, chipKnown, chip[i] * 100);
		hottest = chipKnown && chip[i] > hottest ? chip[i] : hottest;
	}
	const unsigned level = b2l_heat_step(&heat, known[0], centi[0], hottest);
	__atomic_store_n(&gB2LHeatLevel, heatMode == 2 ? 0 : level, __ATOMIC_RELAXED);
	if (level != heatSaid) {
		b2l_diag_record("B2L HEAT: iOS's level %u, it was %u: the battery is at %d.%02d C%s, the chip's hottest sensor at %d, the display %s\n",
		    level, heatSaid, centi[0] / 100, centi[0] < 0 ? 0 : centi[0] % 100, known[0] ? "" : " (NOT MEASURED)", hottest, dark ? "off" : "on");
		heatSaid = level;
	}
}

/* The GPU's numbers on the service iOS knows it by, under the names Apple's own driver gives them. */
void
B2LSensors::gpu(uint64_t now, uint32_t microwatts, bool measured)
{
	IOService *const nub = b2l_accelerator();
	struct b2l_gpu_numbers g = {};
	const uint64_t ms = now - stretchAt;    /* (only for the first time) */

	if (nub == NULL || !b2l_gpu_numbers(&g)) {
		return;
	}
	static uint64_t lastAt;
	const uint64_t since = lastAt != 0 && now > lastAt ? now - lastAt : ms;
	const struct { const char *name; uint64_t value; } all[] = {
		{ "Device Utilization %", b2l_gpu_percent(g.tiler_ns + g.fragment_ns - gpuBefore.tiler_ns - gpuBefore.fragment_ns, since) },
		{ "Renderer Utilization %", b2l_gpu_percent(g.fragment_ns - gpuBefore.fragment_ns, since) },
		{ "Tiler Utilization %", b2l_gpu_percent(g.tiler_ns - gpuBefore.tiler_ns, since) },
		{ "In use system memory", g.bytes },
		{ "Alloc system memory", g.bytes },
		{ "recoveryCount", g.recovered },
		{ "Clock kHz", g.khz },
	};
	OSDictionary *const d = OSDictionary::withCapacity(sizeof(all) / sizeof(all[0]));
	for (unsigned i = 0; d != NULL && i < sizeof(all) / sizeof(all[0]); i++) {
		OSNumber *const n = OSNumber::withNumber(all[i].value, 64);
		if (n != NULL) {
			d->setObject(all[i].name, n);
			n->release();
		}
	}
	if (d != NULL) {
		nub->setProperty("PerformanceStatistics", d);
		d->release();
	}
	if (measured) {
		nub->setProperty("FilteredGPUPower", (unsigned long long)(microwatts / 1000), 32);
	}
	gpuBefore = g;
	lastAt = now;
}

void
B2LSensors::measure(uint64_t now, bool dark, bool all)
{
	uint32_t uw[B2L_METER_RAILS] = {};
	bool second = false;

	if (meters && startedAt != 0 && now - startedAt >= B2L_METER_FIRST_MS) {
		for (unsigned c = 0; c < B2L_METER_CHIPS && meters; c++) {
			if (c == B2L_METER_MAIN && !all && readAt[c] != 0 && now - readAt[c] < B2L_SENSORS_MAIN_MS) {
				continue;
			}
			const unsigned rails = b2l_meter_chips[c].rails;
			if (!b2l_meter_read(c, rails, b2l_pmic_meter, wait, NULL, uw)) {
				if (++meterLost == 5) {
					meters = false;
					b2l_diag_record("B2L POWER: the meters do not answer: left alone for the rest of the boot\n");
				}
				readAt[c] = 0;          /* what was drawn in between is not known */
				continue;
			}
			meterLost = 0;
			uint32_t whole = 0;
			for (unsigned i = 0; i < rails; i++) {
				whole += uw[i];
			}
			__atomic_store_n(&gB2LPowerWhole[c], whole / 1000, __ATOMIC_RELAXED);
			if (c == B2L_METER_MAIN) {
				__atomic_store_n(&gB2LPowerDisk, uw[B2L_METER_DISK] / 1000, __ATOMIC_RELAXED);
			}
			if (readAt[c] != 0) {
				IOLockLock(reportLock);
				b2l_meter_add(&sum, c, rails, uw, (uint32_t)(now - readAt[c]));
				IOLockUnlock(reportLock);
			}
			readAt[c] = now;
			second = c == B2L_METER_SUB;
		}
	}
	/* uw is the second chip's now, when it was read: it is the last of the two */
	if (!dark || second) {
		gpu(now, uw[B2L_METER_GPU], second);
	}
}

/* Round 171: the panel's own supplies, every 20 s while they are on; the numbers are means over some 16 s. */
extern "C" int b2l_fb_panel_meter(uint32_t uw[8], uint8_t *faults);     /* B2LPanelPower.h */
void
B2LSensors::panel(uint64_t now)
{
	static unsigned faulty;
	uint32_t uw[8] = { 0 };
	uint8_t faults = 0;

	if (now - panelAt < 20000) {
		return;
	}
	panelAt = now;
	if (b2l_fb_panel_meter(uw, &faults) != 1) {
		return;
	}
	panelReads++;
	for (unsigned i = 0; i < 8; i++) {
		panelSum[i] += uw[i];
	}
	if (faults != 0 && faulty++ < 10) {
		b2l_diag_record("B2L POWER: THE PANEL'S SUPPLY CHIP SAYS %02x (1 too much current, 2 too low, 4 a short, 8 a short at the start, 16 too "
		    "hot, 32 its meter)\n", faults);
	}
}

/* What a stretch of the display on or off drew, when it ends, and every half an hour of a long one; not of a short one. */
void
B2LSensors::stretch(uint64_t now, bool dark)
{
	if (sum.stretch_ms[0] >= 40000 && sum.stretch_ms[1] >= 40000 && lines < 120) {
		char text[2][200];
		struct b2l_gpu_numbers g = {};
		uint32_t whole = 0;
		lines++;
		for (unsigned c = 0; c < B2L_METER_CHIPS; c++) {
			size_t at = 0;
			text[c][0] = 0;
			for (unsigned i = 0; i < b2l_meter_chips[c].rails && at < sizeof(text[c]); i++) {
				const uint32_t t = b2l_meter_mean_tenths(&sum, c, i);
				whole += t;
				at += (size_t)scnprintf(text[c] + at, sizeof(text[c]) - at, "%s %s %u.%u", i != 0 ? "," : "", b2l_meter_chips[c].rail[i].name, t / 10, t % 10);
			}
		}
		(void)b2l_gpu_numbers(&g);
		b2l_diag_record("B2L POWER: the display was %s for %llu s; mW:%s\n", stretchDark ? "off" : "on", (now - stretchAt) / 1000, text[0]);
		b2l_diag_record("B2L POWER: and:%s; together %u; the GPU was on %u%% of the time and at work %u%%\n", text[1], whole / 10,
		    b2l_gpu_percent(g.on_ns - gpuStretch.on_ns, now - stretchAt), b2l_gpu_percent(g.tiler_ns + g.fragment_ns - gpuStretch.tiler_ns -
		    gpuStretch.fragment_ns, now - stretchAt));
		if (panelReads != 0) {
			static const char *const names[8] = { "light+", "light-", "analog", "core", "io", "ldo2", "ldo3", "drive" };
			uint64_t all = 0;
			size_t at = 0;
			for (unsigned i = 0; i < 8; i++) {
				const uint32_t mean = (uint32_t)(panelSum[i] / panelReads);
				all += mean;
				at += (size_t)scnprintf(text[0] + at, sizeof(text[0]) - at, "%s %s %u.%u", i != 0 ? "," : "", names[i], mean / 1000, mean / 100 % 10);
			}
			b2l_diag_record("B2L POWER: the panel's own, straight from the battery, %u readings; mW:%s; together %llu\n", panelReads, text[0], all / 1000);
		}
	}
	IOLockLock(reportLock);
	b2l_meter_stretch_ends(&sum);
	IOLockUnlock(reportLock);
	(void)b2l_gpu_numbers(&gpuStretch);
	stretchAt = now;
	stretchDark = dark;
	panelReads = 0;
	memset(panelSum, 0, sizeof(panelSum));
}

/*
 * Round 171: every supply of the two power chips, once, in a dark that has lasted (b2l_power_meter.h). Counts are said, as the
 * chips give them: what one is worth in milliwatts differs from supply to supply, and a meter that measures nothing does not say
 * nought. The display coming on ends it; the next long dark begins again. The temperatures are looked at all the while.
 */
bool
B2LSensors::everySupply()
{
	static uint16_t counts[B2L_METER_CHIPS][B2L_METER_EVERY + B2L_METER_RAILS];
	bool good = true;

	for (unsigned at = 0; good && at < B2L_METER_EVERY; at += b2l_meter_chips[B2L_METER_MAIN].rails) {
		const unsigned from[B2L_METER_CHIPS] = { at, at / b2l_meter_chips[B2L_METER_MAIN].rails * b2l_meter_chips[B2L_METER_SUB].rails };
		for (unsigned c = 0; c < B2L_METER_CHIPS && good; c++) {
			good = b2l_meter_number(c, from[c]) == 0 || b2l_meter_start_at(c, (int)from[c], b2l_pmic_meter, NULL);
		}
		for (unsigned s = 0; s < B2L_SENSORS_ROUND_MS / 1000 && good; s++) {
			IOSleep(1000);
			good = b2l_fb_display_is_off() != 0;
			if (heatMode != 0 && s % 20 == 19) {
				temperatures(true);
			}
		}
		for (unsigned c = 0; c < B2L_METER_CHIPS && good; c++) {
			good = b2l_meter_number(c, from[c]) == 0 ||
			    b2l_meter_counts(c, b2l_meter_chips[c].rails, b2l_pmic_meter, wait, NULL, &counts[c][from[c]]);
		}
	}
	/* theirs again; what was drawn meanwhile is not known */
	meters = b2l_meter_start(B2L_METER_MAIN, b2l_pmic_meter, NULL) && b2l_meter_start(B2L_METER_SUB, b2l_pmic_meter, NULL);
	startedAt = nowMS();
	readAt[0] = readAt[1] = 0;
	for (unsigned c = 0; c < B2L_METER_CHIPS && good; c++) {
		char text[200];
		size_t n = 0;
		for (unsigned i = 0; b2l_meter_number(c, i) != 0; i++) {
			n += (size_t)scnprintf(text + n, sizeof(text) - n, " %x:%u", b2l_meter_number(c, i), counts[c][i]);
			if (n > sizeof(text) - 24 || b2l_meter_number(c, i + 1) == 0) {
				b2l_diag_record("B2L RAILS: the %s chip in the dark, supply:counts%s\n", c == B2L_METER_MAIN ? "main" : "second", text);
				n = 0;
			}
		}
	}
	return good;
}

void
B2LSensors::run()
{
	IOSleep(B2L_SENSORS_AFTER_MS);
	stretchAt = darkSince = nowMS();
	stretchDark = b2l_fb_display_is_off() != 0;
	if (meters) {
		meters = b2l_meter_start(B2L_METER_MAIN, b2l_pmic_meter, NULL) && b2l_meter_start(B2L_METER_SUB, b2l_pmic_meter, NULL);
		startedAt = nowMS();
		b2l_diag_record("B2L POWER: the two PMICs' meters %s\n", meters ? "are measuring" : "could not be started: left alone");
		uint32_t modem[3];
		if (b2l_modem_state(modem)) {
			b2l_diag_record("B2L POWER: the telephone modem is %s (set %x, is %x, says %x)\n",
			    (modem[1] & 1) != 0 ? "ON, and nobody uses it" : "off", modem[0], modem[1], modem[2]);
		}
	}
	for (;;) {
		const bool dark = b2l_fb_display_is_off() != 0;
		const uint64_t now = nowMS();
		const bool ends = dark != stretchDark || now - stretchAt >= B2L_SENSORS_STRETCH_MS;
		if (heatMode != 0) {
			temperatures(dark);
		}
		measure(now, dark, ends);
		if (meters && !ends) {
			panel(now);
		}
		if (ends) {
			stretch(now, dark);
		}
		if (!dark) {
			darkSince = now;
		} else if (meters && !everyDone && now - darkSince >= B2L_SENSORS_EVERY_AFTER_MS) {
			everyDone = everySupply();
			darkSince = nowMS();
		}
		ticks++;
		IOSleep(dark ? B2L_SENSORS_DARK_MS : B2L_SENSORS_EVERY_MS);
	}
}

void
B2LSensors::main(void *owner, wait_result_t result __unused)
{
	((B2LSensors *)owner)->run();
	thread_terminate(current_thread());
}
