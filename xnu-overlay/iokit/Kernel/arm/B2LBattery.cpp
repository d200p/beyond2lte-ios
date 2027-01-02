/* SPDX-License-Identifier: BSD-2-Clause
 * Battery status for the S10+: read the MAX77705 fuel gauge and charger over
 * HSI2C45 (CMGP USI03, 0x15D60000; stock DT hsi2c_45 / max77705@66) and
 * publish an AppleSmartBattery IOPMPowerSource, which powerd matches.
 *
 * What is written to the MAX77705: the charger's mode and its three current
 * limits (b2l_charge.h, b2l_pad.h), its watchdog, the USB switch (b2l_socket_path.h) and
 * the gauge's temperature. Never a voltage, never the gauge's model. The bus itself is brought up exactly like the
 * platform UEFI HsI2cDxe does (pins GPM12-0/GPM13-0 function 2, USI mode I2C,
 * reset, 400 kHz timing from the 200 MHz input clock) unless the boot chain
 * already left it configured. Boot argument b2l_battery=0 disables the driver.
 *
 * Round 136: the battery's temperature is its thermistor's, measured with the
 * processor's converter as the stock phone does (b2l_thermistor.h), no longer
 * the gauge's Temp register that only Android writes. Boot argument
 * b2l_batt_adc: 0 the converter is never touched, 1 (the default) iOS is given
 * the thermistor's temperature when its first reading is within 20 C of that
 * register, 2 measured and said only, 3 given without the comparison.
 */
#include <IOKit/IOService.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOUserClient.h>
#include <IOKit/IOKitKeys.h>
#include <IOKit/IOKitKeysPrivate.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/pwr_mgt/IOPMPowerSource.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <pexpert/pexpert.h>
#include <sys/proc.h>
#include <libkern/OSAtomic.h>
#include <arm64/b2l_diag.h>
#include "b2l_socket_path.h"
#include "b2l_battery_model.h"
#include "b2l_thermistor.h"
#include "b2l_domains.h"
#include "b2l_blocks_off.h"
#include "b2l_clock_gates.h"
#include "b2l_dark.h"
#include "b2l_charge.h"
#include "b2l_pad.h"
#include "b2l_smc.h"
#include "b2l_bus_free.h"
#include "b2l_soc.h"

#define B2L_BAT_HSI2C        0x15D60000ull
#define B2L_BAT_GPIO         0x15C30000ull   /* pinctrl@15C30000 (CMGP) */
#define B2L_BAT_GPM12_CON    0x180
#define B2L_BAT_GPM13_CON    0x1A0
#define B2L_BAT_USI_PAGE     0x15C22000ull
#define B2L_BAT_USI_OFF      0x030           /* USI_CMGP03 configuration */
#define B2L_BAT_USI_I2C      0x4             /* I2C_SW_CONF */
#define B2L_BAT_CLOCK        200000000u
#define B2L_BAT_POLL_MS      20000
#define B2L_BAT_THERM_AFTER_US  90000000ull     /* round 136: the converter is first read a minute and a half in */
#define B2L_BAT_THERM_LINES  150
#define B2L_BLOCKS_AFTER_US  150000000ull       /* round 148: after the start, whose own marks are done by then */
#define B2L_BLOCKS_TRIAL_MS  60000
#define B2L_BLOCKS_MARK_PATH "/usr/local/lib/.b2l-blocks-off"
/* Round 149, what is less in the dark (b2l_dark.h): from here on, when the blocks above are off and their trial is over */
#define B2L_DARK_AFTER_US    240000000ull
#define B2L_DARK_TRIAL_MS    30000
#define B2L_DARK_ANSWER_MS   120000                     /* round 164: for one that another thread tries */
#define B2L_USB_REST_MARK_PATH "/usr/local/lib/.b2l-usb-rest"
#define B2L_PANEL_MARK_PATH  "/usr/local/lib/.b2l-panel-rest"   /* round 171 */
#define B2L_GATES_MARK_PATH  "/usr/local/lib/.b2l-clock-gates"
#define B2L_CORES_MARK_PATH  "/usr/local/lib/.b2l-cores-down"
#define B2L_DISK_MARK_PATH   "/usr/local/lib/.b2l-disk-rest"
#define B2L_WIFI_MARK_PATH   "/usr/local/lib/.b2l-wifi-rest"
#define B2L_TOUCH_MARK_PATH  "/usr/local/lib/.b2l-touch-rest"   /* round 164, these three */
#define B2L_GPU_MARK_PATH    "/usr/local/lib/.b2l-gpu-rest"
#define B2L_BT_MARK_PATH     "/usr/local/lib/.b2l-bt-rest"
#define B2L_IDLE_MARK_PATH   "/usr/local/lib/.b2l-idle-down"
#define B2L_CABLE_FRESH_US   15000000ull        /* what the charger said longer ago than this is not known any more */

/* The power source powerd matches by class name (IOServiceMatching). */
class AppleSmartBattery : public IOPMPowerSource {
	OSDeclareDefaultStructors(AppleSmartBattery);
	void setNumber(const char *key, int64_t value, unsigned bits = 32);
	void setBool(const char *key, bool value);
	void setPSObject(const char *key, OSObject *value);
	/* Boot 94: iOS still showed the 59 % read at publication while this
	 * read 60, then 61, up to 100 %, with UpdateTime moving. Who reads the
	 * properties, who registered for the messages, and what messageClients
	 * answered, so the next log says which side stops. */
	mutable volatile SInt32 reads, interests, messages, lastMessageResult;
	mutable char lastReader[24];
public:
	static void dictNumber(OSDictionary *d, const char *key, int64_t value);
	void apply(const struct b2l_battery_state *s);
	using IOService::registerInterest;
	IONotifier *registerInterest(const OSSymbol *typeOfInterest, IOServiceInterestHandler handler, void *target,
	    void *ref = NULL) APPLE_KEXT_OVERRIDE;
	bool serializeProperties(OSSerialize *s) const APPLE_KEXT_OVERRIDE;
	IOReturn messageClients(UInt32 type, void *argument = NULL, vm_size_t argSize = 0) APPLE_KEXT_OVERRIDE;
	void readers(char *out, size_t size);
};
OSDefineMetaClassAndStructors(AppleSmartBattery, IOPMPowerSource);

/*
 * iOS 27's powerd (24B156) still takes the level and the charger's state from
 * AppleSmartBattery, but the cell's capacities, voltage, current, cycles and
 * serial from a service of this class for each of BatteryPackCount packs (one
 * when absent, as here): it looks for the one whose "ID" is the pack's index
 * and reads its "BatteryData". Without it every pack field stays zero. iOS 26
 * never looks for this class.
 *
 * Round 169 (boot 179): the cell's resistance it takes from the pack's first
 * bank alone, a service of the class below attached to the pack, as many as
 * BankCount says, each with a "BatteryData" of its own. There were none here,
 * and Settings said that this iPhone cannot determine the battery's peak. The
 * one cell of this phone is one bank, with what the pack says.
 */
class AppleSmartBatteryBank : public IOService {
	OSDeclareDefaultStructors(AppleSmartBatteryBank);
};
OSDefineMetaClassAndStructors(AppleSmartBatteryBank, IOService);

class AppleSmartBatteryPack : public IOService {
	OSDeclareDefaultStructors(AppleSmartBatteryPack);
public:
	void apply(const struct b2l_battery_state *s);
	IOService *bank;                /* the registry keeps it */
};
OSDefineMetaClassAndStructors(AppleSmartBatteryPack, IOService);

/*
 * Round 153. An iPhone's battery has a chip that proves it is Apple's, and the driver that asks it leaves the answer here, below
 * the pack: powerd (24B156) takes a service of this class with a power source above it, the "ID" of the pack above it, and
 * "isTrustedForUI". Without a yes it works out no battery health at all, and Settings has no row for it. This phone's battery has
 * no such chip. The yes is the phone's owner's decision (25/12/2026): the capacity and the cycles shown are the fuel gauge's own.
 * Boot-arg b2l_batt_trust=0 leaves it out.
 *
 * Settings asks by itself too (BatteryUsageUI): it takes the relay below an AppleBatteryAuth whose "PackIndex" is the pack's, and
 * drops the pack without one. That one is the chip's own driver on an iPhone, and what the chip keeps signed (cycles, first use)
 * is there only with "TrustedBatteryEnabled": here it says no, so nobody asks for a signature this battery cannot give. It is
 * not registered: it stands there to be looked up from the relay, and powerd does not start asking the chip every day.
 */
class AppleBatteryAuth : public IOService {
	OSDeclareDefaultStructors(AppleBatteryAuth);
};
OSDefineMetaClassAndStructors(AppleBatteryAuth, IOService);

class AppleAuthCPRelay : public IOService {
	OSDeclareDefaultStructors(AppleAuthCPRelay);
};
OSDefineMetaClassAndStructors(AppleAuthCPRelay, IOService);

/*
 * Round 171: who tells the charger how far to go (b2l_smc.h). For powerd, and since round 174 for thermalmonitord, which leaves its
 * temperatures there (and powerexperienced its group, round 175): the chip of this name does much more in an iPhone, and whoever else looks for it finds, as before, that there is
 * none to be had. The limit does not outlive a restart: powerd brings it again.
 */
static struct b2l_smc_groups gB2LSMCGroups;
static struct b2l_smc_limit gB2LChargeLimit;
static uint32_t gB2LChargeUntil = 100;
static bool gB2LOnPad;                          /* round 177: fed by a wireless pad and by nothing else */
extern "C" bool b2l_pad_rx(uint16_t reg, uint8_t *v, bool write);       /* bsd/dev/b2l_pad.c */
extern "C" void b2l_pad_rx_rest(void);

class AppleSMC : public IOService {
	OSDeclareDefaultStructors(AppleSMC);
};
OSDefineMetaClassAndStructors(AppleSMC, IOService);

class AppleSMCClient : public IOUserClient {
	OSDeclareDefaultStructors(AppleSMCClient);
	bool fHeat;                     /* thermalmonitord's and powerexperienced's: the wide questions, and no others */
public:
	bool initWithTask(task_t owner, void *security, UInt32 type) APPLE_KEXT_OVERRIDE;
	bool start(IOService *provider) APPLE_KEXT_OVERRIDE;
	IOReturn clientClose(void) APPLE_KEXT_OVERRIDE;
	IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *args, IOExternalMethodDispatch *dispatch, OSObject *target,
	    void *reference) APPLE_KEXT_OVERRIDE;
};
OSDefineMetaClassAndStructors(AppleSMCClient, IOUserClient);

bool
AppleSMCClient::initWithTask(task_t owner, void *security, UInt32 type)
{
	char who[33] = "";

	proc_selfname(who, sizeof(who));
	const bool heat = strncmp(who, "thermalmonitord", sizeof("thermalmonitord")) == 0 ||
	    strncmp(who, "powerexperienced", sizeof("powerexperienced")) == 0;      /* round 175: a group of its own, b2l_smc.h */
	if ((!heat && strncmp(who, "powerd", sizeof("powerd")) != 0) || proc_selfppid() != 1 || !IOUserClient::initWithTask(owner, security, type)) {
		return false;
	}
	fHeat = heat;
	return true;
}

bool
AppleSMCClient::start(IOService *provider)
{
	if (!IOUserClient::start(provider)) {
		return false;
	}
	setProperty(kIOUserClientDefaultLockingKey, kOSBooleanTrue);
	setProperty(kIOUserClientDefaultLockingSetPropertiesKey, kOSBooleanTrue);
	setProperty(kIOUserClientDefaultLockingSingleThreadExternalMethodKey, kOSBooleanTrue);
	return true;
}

IOReturn
AppleSMCClient::clientClose(void)
{
	if (!isInactive()) {
		terminate();
	}
	return kIOReturnSuccess;
}

/* 0 and 1: the beginning and the end of a talk; 2: a question. */
IOReturn
AppleSMCClient::externalMethod(uint32_t selector, IOExternalMethodArguments *args, IOExternalMethodDispatch *dispatch __unused,
    OSObject *target __unused, void *reference __unused)
{
	static unsigned said;
	uint8_t in[B2L_SMC_BYTES], out[B2L_SMC_BYTES];

	if (selector > 2) {
		return kIOReturnUnsupported;
	}
	if (selector < 2) {
		return kIOReturnSuccess;
	}
	if (fHeat) {
		uint8_t wide[B2L_SMC_WIDE_BYTES], answer[B2L_SMC_WIDE_BYTES];

		if (args->structureInput == NULL || args->structureInputSize != sizeof(wide) || args->structureOutput == NULL ||
		    args->structureOutputSize < sizeof(answer)) {
			return kIOReturnBadArgument;
		}
		memcpy(wide, args->structureInput, sizeof(wide));
		b2l_smc_ask_wide(&gB2LSMCGroups, wide, answer);
		memcpy(args->structureOutput, answer, sizeof(answer));
		args->structureOutputSize = sizeof(answer);
		return kIOReturnSuccess;
	}
	if (args->structureInput == NULL || args->structureInputSize != sizeof(in) || args->structureOutput == NULL ||
	    args->structureOutputSize < sizeof(out)) {
		return kIOReturnBadArgument;
	}
	memcpy(in, args->structureInput, sizeof(in));
	if (b2l_smc_ask(&gB2LChargeLimit, in, out)) {
		const uint32_t until = (uint32_t)b2l_smc_until(&gB2LChargeLimit);
		if (__atomic_exchange_n(&gB2LChargeUntil, until, __ATOMIC_RELAXED) != until && said++ < 20) {
			b2l_diag_record("B2L CHARGE: iOS wants the battery charged to %u%% (it says %u, %u)\n", until, gB2LChargeLimit.percent,
			    gB2LChargeLimit.how);
		}
	}
	memcpy(args->structureOutput, out, sizeof(out));
	args->structureOutputSize = sizeof(out);
	return kIOReturnSuccess;
}

void
AppleSmartBatteryPack::apply(const struct b2l_battery_state *s)
{
	OSDictionary *data = OSDictionary::withCapacity(12);
	if (data == NULL) return;
	AppleSmartBattery::dictNumber(data, "RemainingCapacity", s->remaining_mah);
	AppleSmartBattery::dictNumber(data, "MaxCapacity", s->full_mah);
	AppleSmartBattery::dictNumber(data, "NominalChargeCapacity", s->nominal_mah);
	if (s->design_mah) AppleSmartBattery::dictNumber(data, "DesignCapacity", s->design_mah);
	AppleSmartBattery::dictNumber(data, "Voltage", s->millivolts);
	AppleSmartBattery::dictNumber(data, "AverageCurrent", s->avg_milliamps);
	AppleSmartBattery::dictNumber(data, "CycleCount", s->cycles);
	/* Round 167: in thousandths of an ohm. powerd holds it against the limit thermalmonitord tells it, Apple's own for a
	 * battery it does not know (849), and Settings says from that whether the battery still gives the phone its peak. */
	if (s->milliohms) AppleSmartBattery::dictNumber(data, "WeightedRa", s->milliohms);
	AppleSmartBattery::dictNumber(data, "StateOfCharge", s->percent);
	AppleSmartBattery::dictNumber(data, "FullyCharged", s->full ? 1 : 0);
	if (s->temp_valid) {
		AppleSmartBattery::dictNumber(data, "Temperature", s->temp_centi_c);
		/* Round 122: iOS 27's dasd takes the battery's temperature from this
		 * property of the pack, and logged its absence 5700 times in boot 121. */
		AppleSmartBattery::dictNumber(data, "VirtualTemperature", s->temp_centi_c);
		OSNumber *temperature = OSNumber::withNumber((unsigned long long)s->temp_centi_c, 64);
		if (temperature != NULL) {
			setProperty("VirtualTemperature", temperature);
			temperature->release();
		}
	}
	OSString *serial = OSString::withCString("B2L-S10-BATTERY");  /* the phone's own is not read */
	if (serial != NULL) {
		data->setObject("Serial", serial);
		serial->release();
	}
	setProperty("BatteryData", data);
	if (bank != NULL) bank->setProperty("BatteryData", data);
	data->release();
}

IONotifier *
AppleSmartBattery::registerInterest(const OSSymbol *typeOfInterest, IOServiceInterestHandler handler, void *target,
    void *ref)
{
	char name[24] = "?";
	proc_selfname(name, sizeof(name));
	IONotifier *n = IOService::registerInterest(typeOfInterest, handler, target, ref);
	const SInt32 k = OSIncrementAtomic(&interests) + 1;
	if (k <= 8) {
		b2l_diag_record("B2L BATTERY: interest %d registered by %s (pid %d, %s): %s\n", (int)k, name,
		    proc_selfpid(), typeOfInterest ? typeOfInterest->getCStringNoCopy() : "?", n ? "ok" : "refused");
	}
	return n;
}

bool
AppleSmartBattery::serializeProperties(OSSerialize *s) const
{
	char name[24] = "?";
	proc_selfname(name, sizeof(name));
	snprintf(lastReader, sizeof(lastReader), "%s", name);
	const SInt32 k = OSIncrementAtomic(&reads) + 1;
	if (k <= 3) {
		b2l_diag_record("B2L BATTERY: properties read by %s (pid %d), read %d\n", name, proc_selfpid(), (int)k);
	}
	return IOPMPowerSource::serializeProperties(s);
}

IOReturn
AppleSmartBattery::messageClients(UInt32 type, void *argument, vm_size_t argSize)
{
	const IOReturn r = IOPMPowerSource::messageClients(type, argument, argSize);
	OSIncrementAtomic(&messages);
	lastMessageResult = (SInt32)r;
	return r;
}

/* Since the last call: properties read N times (last by whom), messages sent
 * and the last one's result, interests registered in all. */
void
AppleSmartBattery::readers(char *out, size_t size)
{
	const SInt32 n = OSBitAndAtomic(0, (volatile UInt32 *)&reads), m = OSBitAndAtomic(0, (volatile UInt32 *)&messages);
	snprintf(out, size, "read %d times since (last by %s), %d messages (last 0x%x), %d interests", (int)n,
	    n ? lastReader : "nobody", (int)m, (unsigned)lastMessageResult, (int)interests);
}

void
AppleSmartBattery::setNumber(const char *key, int64_t value, unsigned bits)
{
	const OSSymbol *k = OSSymbol::withCString(key);
	OSNumber *n = OSNumber::withNumber((unsigned long long)value, bits);
	if (k && n) setPSProperty(k, n);
	OSSafeReleaseNULL(n);
	OSSafeReleaseNULL(k);
}

/* Publish one decoded reading; updateStatus() notifies powerd on change. */
void
AppleSmartBattery::apply(const struct b2l_battery_state *s)
{
	setBatteryInstalled(true);
	setExternalConnected(s->external);
	setExternalChargeCapable(s->external);
	setIsCharging(s->charging);
	setBool("FullyCharged", s->full);
	setCurrentCapacity(s->percent);
	setMaxCapacity(100);
	setAtWarnLevel(!s->external && s->percent <= 10);
	/* Round 135: iOS turns the phone off at the critical level, so that is where the stock S10 turns off, not 5%
	 * (b2l_battery_model.h, b2l_battery_is_empty). */
	setAtCriticalLevel(s->empty);
	setVoltage(s->millivolts);
	/* round 144: the same gauge's reading; symptomsd and Settings ask for it by this name */
	setNumber("AppleRawBatteryVoltage", s->millivolts);
	setAmperage(s->avg_milliamps);
	setNumber("InstantAmperage", s->milliamps);
	setNumber("AppleRawCurrentCapacity", s->remaining_mah);
	setNumber("AppleRawMaxCapacity", s->full_mah);
	setNumber("NominalChargeCapacity", s->nominal_mah);   /* round 151: the cell's own, not the load's */
	if (s->design_mah) setNumber("DesignCapacity", s->design_mah);
	setCycleCount(s->cycles);
	if (s->temp_valid) {
		setNumber("Temperature", s->temp_centi_c);
		setNumber("VirtualTemperature", s->temp_centi_c);
	}
	int remaining = s->charging ? s->minutes_to_full : s->minutes_to_empty;
	setTimeRemaining(remaining >= 0 ? remaining : 0);
	setNumber("AvgTimeToEmpty", s->minutes_to_empty >= 0 ? s->minutes_to_empty : 65535);
	setNumber("AvgTimeToFull", s->minutes_to_full >= 0 ? s->minutes_to_full : 65535);
	/* Boot 93: iOS showed 11 % all afternoon on a charger while this read 45,
	 * 85, then 100 %: it kept the reading made when the source was published.
	 * Apple's own AppleSmartBattery stamps every reading (UpdateTime, in
	 * seconds); a source whose stamp never moves looks stale. */
	clock_sec_t secs = 0;
	clock_usec_t usecs = 0;
	clock_get_calendar_microtime(&secs, &usecs);
	setNumber("UpdateTime", (int64_t)secs, 64);
	/* Boot 95: powerd registered, got every message and read the
	 * properties after each change, and iOS's level still fell but never
	 * rose on a charger: iOS did not take it for one. powerd (23G90) reads
	 * AppleRawExternalConnected, ChargerData's NotChargingReason and
	 * AdapterDetails' FamilyCode and Watts, none of which this published.
	 * The charger's input is not measured, so the adapter is a dedicated
	 * USB charging port (kIOPSFamilyCodeUSBChargingPortDedicated) of 15 W (the user's choice)
	 * while one is connected, and FamilyCode 0 (disconnected) otherwise. */
	setBool("AppleRawExternalConnected", s->external);
	OSDictionary *charger = OSDictionary::withCapacity(3);
	if (charger) {
		dictNumber(charger, "NotChargingReason", 0);
		dictNumber(charger, "ChargingCurrent", s->charging && s->avg_milliamps > 0 ? s->avg_milliamps : 0);
		dictNumber(charger, "ChargingVoltage", s->millivolts);
		setPSObject("ChargerData", charger);
		charger->release();
	}
	OSDictionary *adapter = OSDictionary::withCapacity(3);
	if (adapter) {
		/* Round 177: a pad. powerd (24B156) takes 0xe0024003 and 0xe0024004 for the wireless ones (the battery's figures it keeps for
		 * each way of charging), and plays the chime for IsWireless. What a plain pad gives is 5 W. */
		const bool pad = s->external && gB2LOnPad;
		dictNumber(adapter, "FamilyCode", pad ? (int64_t)(int32_t)0xe0024003u : s->external ? (int64_t)(int32_t)0xe0004004u : 0);
		dictNumber(adapter, "Watts", pad ? 5 : s->external ? 15 : 0);
		adapter->setObject("IsWireless", pad ? kOSBooleanTrue : kOSBooleanFalse);
		setPSObject("AdapterDetails", adapter);
		adapter->release();
	}
	updateStatus();
}

void
AppleSmartBattery::dictNumber(OSDictionary *d, const char *key, int64_t value)
{
	OSNumber *n = OSNumber::withNumber((unsigned long long)value, 32);
	if (n) {
		d->setObject(key, n);
		n->release();
	}
}

void
AppleSmartBattery::setPSObject(const char *key, OSObject *value)
{
	const OSSymbol *k = OSSymbol::withCString(key);
	if (k) setPSProperty(k, value);
	OSSafeReleaseNULL(k);
}

void
AppleSmartBattery::setBool(const char *key, bool value)
{
	const OSSymbol *k = OSSymbol::withCString(key);
	if (k) setPSProperty(k, value ? kOSBooleanTrue : kOSBooleanFalse);
	OSSafeReleaseNULL(k);
}

class B2LBattery : public IOService {
	OSDeclareDefaultStructors(B2LBattery);
	IOMemoryMap *i2cMap, *gpioMap, *usiMap;
	volatile uint8_t *i2c;
	IOWorkLoop *loop;
	IOTimerEventSource *timer;
	AppleSmartBattery *battery;
	AppleSmartBatteryPack *pack;    /* may be missing: iOS 27 only */
	AppleAuthCPRelay *relay;        /* the same */
	unsigned failures, logs, transferLogs, keepAliveLogs;
	struct b2l_battery_state last;
	struct b2l_battery_empty_watch emptyWatch;      /* round 135: empty as the stock phone has it */
	bool published, keepAlive;
	/* Round 136: the battery's real temperature, from its thermistor (b2l_thermistor.h). */
	IOMemoryMap *adcMap, *gateMap, *qchMap;
	volatile uint8_t *adc, *gate, *qch;
	int thermMode;                  /* boot-arg b2l_batt_adc: 0 off, 1 used when it agrees, 2 said only, 3 used */
	struct b2l_therm_watch thermWatch;
	unsigned thermLines, thermMissed;
	bool thermHave, thermSaid;
	int thermLast, thermSaidCenti;
	/* Round 136: what the phone draws in each stretch of display on or off. */
	struct b2l_power_period period;
	volatile uint8_t *pmu;                  /* round 147: which blocks have power, only read here */
	bool blocksAsked;                       /* round 148: blocksOffMain was started */
	uint32_t chargerSeen;                   /* round 149: b2l_chg_seen() of the last whole reading */
	uint64_t sampledUS;                     /* when that was; 0: none yet */
	unsigned chargerLines;
	struct b2l_charge charge;               /* round 171: the cable's and the battery's most (b2l_charge.h) */
	int chargeMode;                         /* boot-arg b2l_charge: 0 as the boot loader left it, 1 only said, 2 set */
	unsigned chargeLines, gaugeLines;
	struct b2l_pad pad;                     /* round 177: a wireless pad (b2l_pad.h) */
	int padMode;                            /* boot-arg b2l_pad: 0 as the boot loader left it, 1 all of it, 2 the receiver is not spoken to */
	unsigned padLines;
	static bool padReceiver(void *ctx, uint16_t reg, uint8_t *v, bool write);
	unsigned padStep(const struct b2l_charge_seen *seen);
	bool cellNew, haltLeft;
	static bool chargeRead(void *ctx, uint8_t chip, uint8_t reg, uint8_t *to);
	static bool chargeWrite(void *ctx, uint8_t chip, uint8_t reg, uint8_t value);
	static bool chargeKeep(void *ctx);
	static void chargeWait(void *ctx, unsigned ms);
	static void chargeDelay(void *ctx, unsigned ms);
	unsigned chargeStep(const uint8_t c[3]);
	void gaugeWarmth();
	struct b2l_dark dark;                   /* round 149: one measure after the other */
	struct b2l_dark_reading darkBefore;     /* the mean of the stretch before, 0: none */
	volatile bool darkDone;                 /* darkMain put the next one in force, or found that it is not to be */
	volatile unsigned darkRefused;          /* a bit for each that is not */
	uint8_t darkNext;
	uint32_t darkProven;
	struct b2l_path path;                   /* round 151: the switch on the socket's data wires */
	unsigned pathLines;
	static bool pathRead(void *ctx, uint8_t reg, uint8_t *to, unsigned n);
	static bool pathWrite(void *ctx, const uint8_t *bytes, unsigned n);
	static void pathSay(void *ctx, const char *what, uint8_t a, uint8_t b);
	void darkStep(const struct b2l_battery_state *s);
	static void darkMain(void *owner, wait_result_t result);
	void seeCharger(const uint8_t c[3]);
	uint32_t poweredSaid[2];                /* with the display on, off: what was said last, and 1 << 31 */
	unsigned poweredLines;
	uint64_t periodBusy, periodIdle;
	uint64_t periodPhone;           /* round 164: the sum of the readings of what the whole phone draws, mW */
	unsigned periodLines;
public:
	volatile bool halting;          /* the power-off path owns the bus: the poll stands down */
	void haltKick();
	/* Round 136: the vibration motor's two registers of the chip's top block (bsd/dev/b2l_haptic.c). */
	IOReturn motorTransfer(uint8_t reg, uint8_t *value, bool write);
	static IOReturn motorGate(OSObject *owner, void *reg, void *value, void *write, void *unused);
private:

	/* Round 174: 400 kHz, as fields of 0x60, 0x64 and 0x68. The controller's reset, and every message begins with one, puts its own
	 * back: 52 kHz (b2l_touch_bus.h), at which a look at the gauge spun for 16 ms. slowBus: left at that, a gauge that is silent. */
	uint32_t timing[3];
	bool slowBus;
	uint32_t r(unsigned off) { uint32_t v = *(volatile uint32_t *)(i2c + off); __asm__ volatile("dmb oshld" ::: "memory"); return v; }
	void w(unsigned off, uint32_t v) { *(volatile uint32_t *)(i2c + off) = v; __asm__ volatile("dsb oshst" ::: "memory"); }
	static uint64_t uptimeUS() { uint64_t ns = 0; absolutetime_to_nanoseconds(mach_absolute_time(), &ns); return ns / 1000; }
	static IOMemoryMap *mapPage(uint64_t phys);
	void quiesce() { w(0x20, 0); w(0x24, r(0x24)); w(0x44, r(0x44) & ~(1u << 31)); w(0, r(0) & ~0xc0u); }
	void busTiming() { if (!slowBus) { w(0x68, (r(0x68) & ~0x00ff0000u) | timing[2]); w(0x64, (r(0x64) & ~0x000000ffu) | timing[1]); w(0x60, (r(0x60) & ~0x00ff0000u) | timing[0]); } }
	void resetController() { w(0, r(0) | (1u << 31)); w(0, r(0) & ~(1u << 31)); busTiming(); w(0, 8); w(8, 0x00ffffff); w(0x40, r(0x40) | (1u << 31)); }
	bool message(uint8_t addr, uint8_t *buf, unsigned n, bool read);
	bool readRegs(uint8_t addr, uint8_t reg, uint8_t *buf, unsigned n);
	bool readFG(uint8_t reg, uint16_t *out);
	bool writeReg(uint8_t addr, uint8_t reg, uint8_t value);
	void chargerKeepAlive(uint8_t int_ok, uint8_t details01);
	const char *bringUpBus();
	void sample();
	static uint32_t adcRead(void *ctx, unsigned off);
	static void adcWrite(void *ctx, unsigned off, uint32_t value);
	static void adcWait(void *ctx, unsigned us);
	void thermistor(struct b2l_battery_state *s);
	static void thermTell(const struct b2l_therm_reading *got);
	static void poll(OSObject *owner, IOTimerEventSource *sender);
public:
	bool start(IOService *provider) APPLE_KEXT_OVERRIDE;
};
OSDefineMetaClassAndStructors(B2LBattery, IOService);

IOMemoryMap *
B2LBattery::mapPage(uint64_t phys)
{
	IOMemoryDescriptor *d = IOMemoryDescriptor::withPhysicalAddress(phys, 4096, kIODirectionInOut);
	IOMemoryMap *m = d ? d->map(kIOMapInhibitCache) : NULL;
	OSSafeReleaseNULL(d);
	return m;
}

/* One HSI2C transaction with a STOP, as B2LInput's touch transfer. */
bool
B2LBattery::message(uint8_t addr, uint8_t *buf, unsigned n, bool read)
{
	if (!buf || !n || n > 8) return false;
	const unsigned budgetUS = 20000;
	const uint64_t begin = uptimeUS();
	resetController();
	w(0x48, r(0x48) & ~(1u << 31));
	w(4, 3u | (n << 4) | (n << 16));
	w(0, (r(0) & ~0xc0u) | 8u | (read ? 0x40u : 0x80u));
	w(0x40, r(0x40) | (1u << 31));
	w(0x70, (r(0x70) & ~0xff0fffffu) | ((uint32_t)addr << 10));
	w(0x24, r(0x24)); w(0x20, 0x80);
	w(0x44, (r(0x44) & ~0x8003ffffu) | 0x80020000u | (read ? 0x10000u : 0) | n);
	unsigned at = 0;
	/* (looked at once more when the time is up: this thread may have been kept waiting itself, boot 157, and the bus long done) */
	for (bool last = false; !last;) {
		last = uptimeUS() - begin >= budgetUS;
		while (at < n) {
			uint32_t fifo = r(0x30);
			if (read) {
				if (fifo & (1u << 24)) break;
				buf[at++] = (uint8_t)r(0x38);
			} else {
				if ((fifo & 0x7f) >= 16) break;
				w(0x34, buf[at++]);
			}
		}
		if (at == n && (r(0x24) & 0x80) && (read || (r(0x30) & 0x100))) {
			bool nack = (r(0x24) & (1u << 10)) != 0;      /* no device */
			quiesce();
			return !nack;
		}
		IODelay(5);
	}
	if (transferLogs++ < 8) {
		b2l_diag_record("B2L BATTERY I2C: addr=0x%x read=%d n=%u done=%u int=0x%x trans=0x%x fifo=0x%x\n",
		    addr, read, n, at, r(0x24), r(0x50), r(0x30));
	}
	resetController(); quiesce();
	return false;
}

bool
B2LBattery::readRegs(uint8_t addr, uint8_t reg, uint8_t *buf, unsigned n)
{
	return message(addr, &reg, 1, false) && message(addr, buf, n, true);
}

bool
B2LBattery::writeReg(uint8_t addr, uint8_t reg, uint8_t value)
{
	uint8_t b[2] = { reg, value };
	return message(addr, b, 2, false);
}

/* S10 port: kick the MAX77705 charger watchdog on every poll (Android's battery
 * monitor does the same) and restart charging if it already expired. */
void
B2LBattery::chargerKeepAlive(uint8_t int_ok, uint8_t details01)
{
	uint8_t cnfg06 = 0, cnfg00 = 0;
	bool kicked = readRegs(B2L_CHG_ADDR, B2L_CHG_CNFG_06, &cnfg06, 1) &&
	    writeReg(B2L_CHG_ADDR, B2L_CHG_CNFG_06, b2l_chg_kick_value(cnfg06));
	if (!kicked) {
		if (keepAliveLogs++ < 8) b2l_diag_record("B2L BATTERY: charger watchdog kick failed\n");
		return;
	}
	if (!b2l_chg_needs_restart(int_ok, details01) || charge.stopped || pad.stopped) return;
	bool restarted = readRegs(B2L_CHG_ADDR, B2L_CHG_CNFG_00, &cnfg00, 1) &&
	    writeReg(B2L_CHG_ADDR, B2L_CHG_CNFG_00, b2l_chg_charge_mode_value(cnfg00));
	if (keepAliveLogs++ < 64) {
		b2l_diag_record("B2L BATTERY: charger watchdog had expired (dtls=0x%x), charge mode 0x%x -> 0x%x %s\n",
		    details01 & 0x0F, cnfg00, b2l_chg_charge_mode_value(cnfg00), restarted ? "restored" : "write failed");
	}
}

bool
B2LBattery::readFG(uint8_t reg, uint16_t *out)
{
	uint8_t b[2];
	if (!readRegs(B2L_FG_ADDR, reg, b, 2)) return false;
	*out = (uint16_t)(b[0] | (b[1] << 8));
	return true;
}

/* Returns "reused" or "configured", or the failing stage. */
const char *
B2LBattery::bringUpBus()
{
	gpioMap = mapPage(B2L_BAT_GPIO);
	usiMap = mapPage(B2L_BAT_USI_PAGE);
	i2cMap = mapPage(B2L_BAT_HSI2C);
	if (!gpioMap || !usiMap || !i2cMap) return "map";
	i2c = (volatile uint8_t *)i2cMap->getVirtualAddress();
	volatile uint32_t *usi = (volatile uint32_t *)(usiMap->getVirtualAddress() + B2L_BAT_USI_OFF);
	volatile uint32_t *gpm12 = (volatile uint32_t *)(gpioMap->getVirtualAddress() + B2L_BAT_GPM12_CON);
	volatile uint32_t *gpm13 = (volatile uint32_t *)(gpioMap->getVirtualAddress() + B2L_BAT_GPM13_CON);

	uint32_t div, t, t1;
	b2l_hsi2c_fast_timing(B2L_BAT_CLOCK, &div, &t, &t1);
	timing[0] = t1 << 16;
	timing[1] = t;
	timing[2] = div << 16;
	bool pins = (*gpm12 & 0xF) == 2 && (*gpm13 & 0xF) == 2;
	bool mode = (*usi & 0x7) == B2L_BAT_USI_I2C;
	bool timed = r(0x60) && r(0x64) && ((r(0x68) >> 16) & 0xFF);
	b2l_diag_record("B2L BATTERY BUS: gpm12=0x%x gpm13=0x%x usi=0x%x fs1=0x%x fs2=0x%x fs3=0x%x conf=0x%x\n",
	    *gpm12, *gpm13, *usi, r(0x60), r(0x64), r(0x68), r(0x40));
	if (pins && mode && timed) return "reused";

	if (!pins) {
		*gpm12 = (*gpm12 & ~0xFu) | 2u;
		*gpm13 = (*gpm13 & ~0xFu) | 2u;
	}
	if (!mode) *usi = B2L_BAT_USI_I2C;
	__asm__ volatile("dsb sy" ::: "memory");
	w(0xC4, 0);                                    /* usi_con */
	w(0, r(0) | (1u << 31)); w(0, r(0) & ~(1u << 31));
	busTiming();
	w(0, 8);                                       /* HSI2C_MASTER */
	w(8, 0x00FFFFFF);                              /* trailing count */
	w(0x40, r(0x40) | (1u << 31));                 /* auto mode */
	return "configured";
}

/*
 * Round 136: the battery's thermistor, read with the processor's own converter as the stock phone does
 * (b2l_thermistor.h has the facts). Until now iOS was told the gauge's Temp register, which only Android
 * writes: the same number for a whole boot. The converter's clock (two gates and two Q-channel words of
 * CMU_CMGP) is opened the stock kernel's way for the reading and put back as it was; twenty conversions,
 * each a few microseconds.
 */
uint32_t
B2LBattery::adcRead(void *ctx, unsigned off)
{
	const uint32_t v = *(volatile uint32_t *)(((B2LBattery *)ctx)->adc + off);
	__asm__ volatile("dmb oshld" ::: "memory");
	return v;
}

void
B2LBattery::adcWrite(void *ctx, unsigned off, uint32_t value)
{
	*(volatile uint32_t *)(((B2LBattery *)ctx)->adc + off) = value;
	__asm__ volatile("dsb oshst" ::: "memory");
}

void
B2LBattery::adcWait(void *ctx, unsigned us)
{
	(void)ctx;
	IODelay(us);
}

/* One thermistor's reading in words. */
static void
b2l_therm_words(char *to, size_t room, const struct b2l_therm_reading *r)
{
	if (!r->converted) {
		snprintf(to, room, "no end of conversion after %u us", r->waited);
	} else if (!r->steady) {
		snprintf(to, room, "unsteady (raw %u..%u)", r->lowest, r->highest);
	} else if (!r->valid) {
		snprintf(to, room, "no thermistor answers (raw %u)", r->raw);
	} else {
		const int c = r->centi < 0 ? -r->centi : r->centi;
		snprintf(to, room, "%s%d.%02d C (raw %u, %u..%u)", r->centi < 0 ? "-" : "", c / 100, c % 100, r->raw, r->lowest,
		    r->highest);
	}
}

void
B2LBattery::thermistor(struct b2l_battery_state *s)
{
	const struct b2l_adc_io io = { &B2LBattery::adcRead, &B2LBattery::adcWrite, &B2LBattery::adcWait, this };
	volatile uint32_t *const word[B2L_ADC_CLOCK_WORDS] = {
		(volatile uint32_t *)(gate + B2L_ADC_GATE_OFF), (volatile uint32_t *)(gate + B2L_ADC_GATE2_OFF),
		(volatile uint32_t *)(qch + B2L_ADC_QCH_OFF), (volatile uint32_t *)(qch + B2L_ADC_QCH2_OFF),
	};
	struct b2l_adc_clock words4;
	uint32_t now[B2L_ADC_CLOCK_WORDS];
	struct b2l_therm_reading got[B2L_THERM_KINDS];
	char words[B2L_THERM_KINDS][64];
	const bool first = !thermWatch.decided && thermWatch.failures == 0 && thermLines == 0;

	for (unsigned i = 0; i < B2L_ADC_CLOCK_WORDS; i++) {
		now[i] = *word[i];              /* (the clock controller's own words: they answer whatever the gates hold) */
	}
	const bool change = b2l_adc_clock_plan(&words4, now);
	if (first) {
		/* Said before the converter is touched, so that the log holds it whatever follows. */
		thermLines++;
		b2l_diag_record("B2L BATTERY: thermistor: reading the converter for the first time; its clock gates hold 0x%x "
		    "0x%x and its Q-channels 0x%x 0x%x, %s\n", words4.was[0], words4.was[1], words4.was[2], words4.was[3],
		    change ? "opened for the reading and put back after" : "which lets the clock pass");
	}
	if (change) {
		for (unsigned i = 0; i < B2L_ADC_CLOCK_WORDS; i++) {
			if (words4.opened[i] != words4.was[i]) {
				*word[i] = words4.opened[i];
			}
		}
		__asm__ volatile("dsb oshst" ::: "memory");
		IODelay(50);
	}
	bzero(got, sizeof(got));
	for (unsigned k = 0; k < B2L_THERM_KINDS; k++) {
		b2l_therm_read(&io, k, &got[k]);
		if (!got[k].converted) {
			break;                  /* the others would wait as long for nothing */
		}
	}
	if (change) {
		for (unsigned i = B2L_ADC_CLOCK_WORDS; i-- > 0;) {
			if (words4.opened[i] != words4.was[i]) {
				*word[i] = words4.was[i];
			}
		}
		__asm__ volatile("dsb oshst" ::: "memory");
	}
	for (unsigned k = 0; k < B2L_THERM_KINDS; k++) {
		b2l_therm_words(words[k], sizeof(words[k]), &got[k]);
	}

	const struct b2l_therm_reading *b = &got[B2L_THERM_BATTERY];
	thermTell(got);
	const bool was_decided = thermWatch.decided;
	const int gauge = s->temp_valid ? s->temp_centi_c : 0;
	const bool give = b2l_therm_trust(&thermWatch, thermMode, b, s->temp_valid, s->temp_centi_c);
	if (b->valid) {
		thermLast = b->centi;
		thermHave = true;
		thermMissed = 0;
	} else {
		thermMissed++;
	}
	if (thermWatch.decided && !was_decided) {
		b2l_diag_record("B2L BATTERY: thermistor: battery %s, charger %s, USB port %s; the conversions took up to %u us "
		    "(DAT's bit 31 %s); the gauge's register, which Android last wrote, says %d.%02d C: %s\n", words[0], words[1],
		    words[2], b->waited, b->flag ? "set" : "clear", gauge / 100, (gauge < 0 ? -gauge : gauge) % 100,
		    give ? "iOS is given the thermistor's temperature from now on" :
		    thermMode == 2 ? "measured and said only (b2l_batt_adc=2); iOS keeps the register's value" :
		    "too far apart, or no register to compare with: iOS keeps the register's value this boot");
		thermSaid = true;
		thermSaidCenti = b->centi;
	} else if (!b->valid) {
		if (thermMissed <= 3 || thermMissed == 15) {
			b2l_diag_record("B2L BATTERY: thermistor: no reading (%u in a row): battery %s; clock gate 0x%x%s\n", thermMissed,
			    words[0], words4.was[0], thermWatch.off ? "; the converter is left alone for the rest of the boot" :
			    thermWatch.trusted ? "; iOS keeps the last one" : "");
		}
	} else if (thermLines < B2L_BAT_THERM_LINES &&
	    (!thermSaid || b->centi - thermSaidCenti >= 200 || thermSaidCenti - b->centi >= 200)) {
		thermLines++;
		thermSaid = true;
		thermSaidCenti = b->centi;
		b2l_diag_record("B2L BATTERY: thermistor: battery %s, charger %s, USB port %s, board %s\n", words[0], words[1], words[2],
		    words[3]);
	}
	if (thermWatch.trusted && thermHave) {
		s->temp_centi_c = thermLast;
		s->temp_valid = true;
	}
}

extern "C" int b2l_fb_display_is_off(void);
extern "C" vm_offset_t ml_io_map(vm_offset_t, vm_size_t);
extern "C" void b2l_cpu_load_sample(uint64_t *busy, uint64_t *idle);
extern "C" bool b2l_try_begin(const char *path);        /* bsd/dev/b2l_try.c */
extern "C" void b2l_guard_start(void);                  /* B2LGuard.cpp */
extern "C" void b2l_try_end(const char *path);
extern "C" void b2l_try_refuse(const char *path);
extern "C" void b2l_try_forget(const char *path);
extern "C" bool b2l_try_done(const char *path);
extern "C" bool b2l_try_known(const char *path);
extern "C" uint32_t b2l_power_now(uint32_t *disk);      /* B2LSensors.cpp */
extern "C" int b2l_dark_drew_lately(void);              /* B2LMali.cpp */
extern "C" void b2l_bus_rests(void);
extern "C" bool b2l_cores_trial(void);                  /* B2LCPU.cpp */
extern "C" int b2l_cores_big_block(void);
extern "C" void b2l_cores_big_block_end(void);
extern "C" bool b2l_idle_trial(void);
extern "C" int b2l_ufs_transport_rest(void);            /* bsd/dev/b2l_ufs_queue.h */
extern "C" volatile uint32_t b2l_wifi_sleep_asked, b2l_wifi_sleep_answer;      /* osfmk/arm64/b2l_wifi_diag.c, b2l_wifi_sleep.h */
extern "C" volatile uint32_t b2l_bt_rest_asked, b2l_bt_rest_answer;            /* B2LBluetooth.cpp, b2l_bt_rest.h */
extern "C" bool b2l_touch_rest_trial(void);             /* B2LInput.cpp */
extern "C" bool b2l_gpu_rest_trial(void);               /* B2LMali.cpp */
extern "C" int b2l_panel_rest_trial(bool first);         /* B2LFramebuffer.cpp; -1: not now */
extern "C" void b2l_usb_rest_allow(void);               /* bsd/dev/b2l_usb_gadget.c */

/* Round 148 (b2l_blocks_off.h): the blocks that nothing here uses, off for the rest of the boot. */
static uint32_t
blocksRead(void *pmu, uint32_t offset)
{
	return *(volatile uint32_t *)((uintptr_t)pmu + offset);
}

static void
blocksWrite(void *pmu, uint32_t offset, uint32_t value)
{
	*(volatile uint32_t *)((uintptr_t)pmu + offset) = value;
	__asm__ volatile("dsb sy" ::: "memory");
}

/* The secure monitor's call, as b2l_camera.c's. Said before it: should the phone stop, the last line names the block. */
static uint32_t
blocksMonitor(void *ctx __unused, bool on, const struct b2l_block *block)
{
	register uint64_t x0 __asm__("x0") = 0x82000410u;
	register uint64_t x1 __asm__("x1") = on;
	register uint64_t x2 __asm__("x2") = block->monitor;
	register uint64_t x3 __asm__("x3") = 2;

	for (unsigned i = 0; i < B2L_DOMAINS_COUNT; i++) {
		if (b2l_domains[i].at == block->at) {
			b2l_diag_record("B2L BLOCKS: %s %s\n", b2l_domains[i].name, on ? "on again" : "off");
		}
	}
	__asm__ volatile("smc #0" : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3) : : "x4", "x5", "x6", "x7", "x8", "x9", "x10", "x11", "x12",
	    "x13", "x14", "x15", "x16", "x17", "memory");
	return (uint32_t)x0;
}

static void
blocksDelay(void *ctx __unused, uint32_t us)
{
	IODelay(us);
}

/*
 * Round 171: the video block has a user, now and then, and keeps its power only while it has it (bsd/dev/b2l_mfc.c). The first time
 * is tried like the others, with a mark of its own; from then on poll() looks every twenty seconds. Boot-arg b2l_mfc_rest=0: never.
 */
extern "C" int b2l_mfc_rest(void);
extern "C" int b2l_mfc_rest_would(void);
#define B2L_VIDEO_MARK_PATH     "/usr/local/lib/.b2l-video-off"
static volatile bool gB2LVideoRests;

static void
videoRestTry()
{
	int wanted = 1, r;

	PE_parse_boot_argn("b2l_mfc_rest", &wanted, sizeof(wanted));
	if (!wanted) {
		return;
	}
	while ((r = b2l_mfc_rest_would()) == 0) {
		IOSleep(20000);
	}
	if (r < 0) {
		return;                 /* no video block here, or one that is not understood */
	}
	if (!b2l_try_begin(B2L_VIDEO_MARK_PATH)) {
		b2l_diag_record("B2L BLOCKS: mfc keeps its power: TWO TRIES NEVER ENDED (%s); another build tries again\n", B2L_VIDEO_MARK_PATH);
		return;
	}
	(void)b2l_mfc_rest();
	r = b2l_mfc_rest();             /* the second look in a row is the one that counts */
	b2l_diag_record("B2L BLOCKS: mfc, the video's, %s\n", r == 1 ? "has no power until somebody wants it" : r == 0 ? "was wanted just now" :
	    "KEEPS ITS POWER");
	IOSleep(B2L_BLOCKS_TRIAL_MS);
	b2l_try_end(B2L_VIDEO_MARK_PATH);
	gB2LVideoRests = r >= 0;
}

static void
blocksOffMain(void *pmu, wait_result_t result __unused)
{
	static const char *const ends[] = { "all went", "all were off", "the monitor said no to the last one", "the last one did not go off and is on again",
		"THE LAST ONE IS NEITHER ON NOR OFF" };
	const struct b2l_blocks_io io = { pmu, blocksRead, blocksWrite, blocksMonitor, blocksDelay };
	int wanted = 1;

	PE_parse_boot_argn("b2l_blocks_off", &wanted, sizeof(wanted));
	if (!wanted) {
		b2l_diag_record("B2L BLOCKS: left as found (b2l_blocks_off=0)\n");
	} else if (!b2l_try_begin(B2L_BLOCKS_MARK_PATH)) {
		b2l_diag_record("B2L BLOCKS: left as found: TWO TRIES NEVER ENDED (%s); another build tries again\n", B2L_BLOCKS_MARK_PATH);
	} else {
		enum b2l_block_end last;
		unsigned left = 0;
		char names[128];
		b2l_domains_names(b2l_blocks_off_all(&io, &last, &left), names, sizeof(names));
		b2l_diag_record("B2L BLOCKS: without power now:%s; %s, %u not tried\n", names, ends[last], left);
		IOSleep(B2L_BLOCKS_TRIAL_MS);
		b2l_try_end(B2L_BLOCKS_MARK_PATH);
		b2l_domains_names(~b2l_domains_read((const volatile uint8_t *)pmu), names, sizeof(names));
		b2l_diag_record("B2L BLOCKS: a minute later without power:%s\n", names);
		videoRestTry();
	}
	thread_terminate(current_thread());
}

/*
 * Round 149: whether something is in the USB socket, for the USB's own rest (bsd/dev/b2l_usb_gadget.c), from the charger's
 * bytes: its input has a voltage, whatever it thinks of it. 1, 0, or -1 while the charger has not been heard for a while.
 */
static volatile uint64_t gB2LChargerAtUS;
static volatile bool gB2LSocketHasVolts;

void
B2LBattery::seeCharger(const uint8_t c[3])
{
	gB2LSocketHasVolts = b2l_chg_socket(c);
	__atomic_store_n(&gB2LChargerAtUS, uptimeUS(), __ATOMIC_RELEASE);
}

extern "C" void b2l_sleep_look(unsigned percent, unsigned milliwatts);  /* B2LSleep.h, round 177 */
extern "C" void b2l_sleep_end(const char *why);
extern "C" void b2l_sleep_glance(void);
extern "C" int b2l_battery_cable(void);
extern "C" int b2l_battery_fed(void);
extern "C" int
b2l_battery_cable(void)
{
	uint64_t ns = 0;
	const uint64_t at = __atomic_load_n(&gB2LChargerAtUS, __ATOMIC_ACQUIRE);

	absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
	return at == 0 || ns / 1000 - at > B2L_CABLE_FRESH_US ? -1 : gB2LSocketHasVolts;
}

/* Round 179: and a wireless pad. iOS has to hear of both, and looks after the charge: no sleep on either. */
int
b2l_battery_fed(void)
{
	const int cable = b2l_battery_cable();

	return cable == 0 && gB2LOnPad ? 1 : cable;
}

/* The registers of b2l_clock_gates.h, each page mapped the first time it is met and kept. */
static uint32_t *
gatePlace(uint32_t at)
{
	static struct { uint32_t page; vm_offset_t va; } maps[80];
	const uint32_t page = at & ~0x3fffu;
	unsigned i = 0;

	while (i < sizeof(maps) / sizeof(maps[0]) && maps[i].va != 0 && maps[i].page != page) {
		i++;
	}
	if (i == sizeof(maps) / sizeof(maps[0])) {
		panic("B2L REST: more pages than thought");
	}
	if (maps[i].va == 0) {
		maps[i].page = page;
		maps[i].va = ml_io_map(page, 0x4000);
	}
	return (uint32_t *)(maps[i].va + (at - page));
}

static uint32_t
gateRead(void *ctx __unused, uint32_t at)
{
	return *(volatile uint32_t *)gatePlace(at);
}

static void
gateWrite(void *ctx __unused, uint32_t at, uint32_t value)
{
	*(volatile uint32_t *)gatePlace(at) = value;
	__asm__ volatile("dsb sy" ::: "memory");
}

static const struct { const char *name, *arg, *mark; } darkOf[B2L_DARK_MEASURES] = {
	{ "the disk's link asleep when nothing is asked of it", "b2l_ufs_rest", B2L_DISK_MARK_PATH },
	{ "the clocks that stop by themselves", "b2l_gates", B2L_GATES_MARK_PATH },
	{ "the interconnect at 200 MHz", "b2l_bus_rest", NULL },
	{ "the four larger processors down", "b2l_cores", B2L_CORES_MARK_PATH },
	{ "the processors without power while they wait", "b2l_idle_down", B2L_IDLE_MARK_PATH },
	{ "the touch chip at rest", "b2l_touch_rest", B2L_TOUCH_MARK_PATH },
	{ "the GPU's block without power", "b2l_gpu_rest", B2L_GPU_MARK_PATH },
	{ "the radio's chip asleep", "b2l_wifi_rest", B2L_WIFI_MARK_PATH },
	{ "the Bluetooth chip asleep between two messages", "b2l_bt_rest", B2L_BT_MARK_PATH },
	{ "the panel without power", "b2l_panel_rest", B2L_PANEL_MARK_PATH },
	{ "the USB at rest without a cable", "b2l_usb_rest", B2L_USB_REST_MARK_PATH } };

/* What another thread says of its own trial: 0, it has not come to the end of it. The radio's takes six sleeps of ten seconds at most. */
static uint32_t
darkAnswer(const volatile uint32_t *answer)
{
	for (unsigned i = 0; i < B2L_DARK_ANSWER_MS / 100 && *answer == 0; i++) {
		IOSleep(100);
	}
	return *answer;
}

/* On a thread of its own: the marks are written to the disk, and the processors take their time. */
void
B2LBattery::darkMain(void *owner, wait_result_t result __unused)
{
	B2LBattery *const self = (B2LBattery *)owner;
	const unsigned m = self->darkNext;
	int wanted = 1;
	bool done = false;

	if (m == B2L_DARK_LOOK) {
		/* (the interconnect has no mark: it is as good as proven once the others are) */
		uint32_t proven = 0;
		for (unsigned i = 0; i < B2L_DARK_MEASURES; i++) {
			if (darkOf[i].mark != NULL && b2l_try_done(darkOf[i].mark)) {
				proven |= 1u << i | 1u << B2L_DARK_BUS;
				b2l_diag_record("B2L REST: %s: tried by this kernel in an earlier start: in force at once\n", darkOf[i].name);
			} else if (i == B2L_DARK_DISK && b2l_try_known(darkOf[i].mark)) {
				/* Round 171: until here a new build had the disk's link awake, 400 mW, until the phone had lain in the dark for some
				 * minutes, however long it was in use before that (boot 182: 10 and 11 minutes, the disk's supply at 540 mW). The
				 * code is the one of the build before. The mark is this kernel's own all the same: below, as in the dark. */
				proven |= 1u << i;
				b2l_diag_record("B2L REST: %s: tried by the build before this one: tried now, without waiting for the dark\n", darkOf[i].name);
			}
		}
		b2l_guard_start();              /* the disk is there: its marks, and a log that is kept */
		self->darkProven = proven;
		__atomic_store_n(&self->darkDone, true, __ATOMIC_RELEASE);
		thread_terminate(current_thread());
	}
	PE_parse_boot_argn(darkOf[m].arg, &wanted, sizeof(wanted));
	if (!wanted) {
		b2l_diag_record("B2L REST: %s: left out (%s=0)\n", darkOf[m].name, darkOf[m].arg);
	} else if (m == B2L_DARK_USB && b2l_try_begin(B2L_USB_REST_MARK_PATH)) {
		b2l_usb_rest_allow();
		IOSleep(B2L_DARK_TRIAL_MS);
		b2l_try_end(B2L_USB_REST_MARK_PATH);
		done = true;
	} else if (m == B2L_DARK_GATES && b2l_try_begin(B2L_GATES_MARK_PATH)) {
		const struct b2l_gates_io io = { NULL, gateRead, gateWrite };
		int may;
		while ((may = b2l_cores_big_block()) == 0) {    /* the phone sleeps, and the big processors' block with it */
			IOSleep(2000);
		}
		if (may < 0) {
			b2l_diag_record("B2L REST: %s: the big processors' block does not answer: left out until the next start\n", darkOf[m].name);
			b2l_try_forget(B2L_GATES_MARK_PATH);
		} else {
			const uint32_t on = b2l_domains_read((const volatile uint8_t *)self->pmu);
			char awake[128];
			const unsigned units = b2l_clock_units_awake(&io, on, awake, sizeof(awake));
			const struct b2l_gates_end end = b2l_gates_apply(&io, on);
			b2l_cores_big_block_end();
			b2l_diag_record("B2L REST: %u clock units do not stop by themselves:%s\n", units, awake);
			b2l_diag_record("B2L REST: of %u gates %u were as wanted, %u are now, %u did not take it (the first at 0x%x), %u in blocks "
			    "without power\n", B2L_GATES_COUNT, end.had, end.set, end.refused, end.first_refused, end.dark);
			IOSleep(B2L_DARK_TRIAL_MS);
			b2l_try_end(B2L_GATES_MARK_PATH);
			done = true;
		}
	} else if (m == B2L_DARK_BUS) {
		b2l_bus_rests();
		done = true;
	} else if (m == B2L_DARK_CORES && b2l_try_begin(B2L_CORES_MARK_PATH)) {
		done = b2l_cores_trial();
		b2l_try_end(B2L_CORES_MARK_PATH);
	} else if (m == B2L_DARK_DISK && b2l_try_begin(B2L_DISK_MARK_PATH)) {
		done = b2l_ufs_transport_rest() == 0;
		IOSleep(B2L_DARK_TRIAL_MS);
		b2l_try_end(B2L_DISK_MARK_PATH);
	} else if (m == B2L_DARK_WIFI && b2l_try_begin(B2L_WIFI_MARK_PATH)) {
		/* The radio's own thread does it, when a network is joined and nothing passes; it answers after its first sleeps. */
		b2l_wifi_sleep_asked = 1;
		if (darkAnswer(&b2l_wifi_sleep_answer) == 0) {
			b2l_wifi_sleep_asked = 0;               /* never without the mark */
			b2l_diag_record("B2L REST: %s: no network was joined, or something always passed: left out until the next start\n", darkOf[m].name);
		}
		done = b2l_wifi_sleep_answer == 1;
		if (b2l_wifi_sleep_answer != 3) {               /* 3: the chip did not come back; twice, and it is not tried again */
			b2l_try_end(B2L_WIFI_MARK_PATH);
		}
	} else if (m == B2L_DARK_BT && b2l_try_begin(B2L_BT_MARK_PATH)) {
		b2l_bt_rest_asked = 1;
		if (darkAnswer(&b2l_bt_rest_answer) == 0) {
			b2l_bt_rest_asked = 0;
			b2l_diag_record("B2L REST: %s: something was linked, or always passed: left out until the next start\n", darkOf[m].name);
		}
		done = b2l_bt_rest_answer == 1;
		b2l_try_end(B2L_BT_MARK_PATH);
	} else if (m == B2L_DARK_TOUCH && b2l_try_begin(B2L_TOUCH_MARK_PATH)) {
		done = b2l_touch_rest_trial();
		b2l_try_end(B2L_TOUCH_MARK_PATH);
	} else if (m == B2L_DARK_GPU && b2l_try_begin(B2L_GPU_MARK_PATH)) {
		done = b2l_gpu_rest_trial();
		if (done) {
			IOSleep(B2L_DARK_TRIAL_MS);
		}
		b2l_try_end(B2L_GPU_MARK_PATH);
	} else if (m == B2L_DARK_PANEL && b2l_try_begin(B2L_PANEL_MARK_PATH)) {
		/* (a display that comes on, or shows the time, puts it off: looked at again for five minutes) */
		int now = -1;
		for (unsigned i = 0; i < 20 && (now = b2l_panel_rest_trial((self->darkProven >> m & 1u) == 0)) < 0; i++) {
			IOSleep(15000);
		}
		done = now == 1;
		if (now < 0) {
			b2l_diag_record("B2L REST: %s: no dark to try it in: left out until the next start\n", darkOf[m].name);
		} else if (done) {
			IOSleep(B2L_DARK_TRIAL_MS);
		}
		if (now == 0) {
			b2l_try_refuse(B2L_PANEL_MARK_PATH);    /* it said no: this build does not ask again */
		} else {
			b2l_try_end(B2L_PANEL_MARK_PATH);
		}
	} else if (m == B2L_DARK_IDLE && b2l_try_begin(B2L_IDLE_MARK_PATH)) {
		done = b2l_idle_trial();
		if (done) {
			IOSleep(B2L_DARK_TRIAL_MS);
		}
		b2l_try_end(B2L_IDLE_MARK_PATH);
	} else {
		b2l_diag_record("B2L REST: %s: left out: this build tried twice and never ended, or the answer was no (%s); another build tries again\n", darkOf[m].name, darkOf[m].mark);
	}
	if (!done) {
		self->darkRefused |= 1u << m;
	}
	__atomic_store_n(&self->darkDone, true, __ATOMIC_RELEASE);
	thread_terminate(current_thread());
}

/* A reading of the battery, every 20 s. */
void
B2LBattery::darkStep(const struct b2l_battery_state *s)
{
	struct b2l_dark_said said;
	struct b2l_dark_reading now = {};

	if (__atomic_load_n(&darkDone, __ATOMIC_ACQUIRE)) {
		darkDone = false;
		b2l_dark_done(&dark, darkNext, darkProven);
	}
	if (pmu == NULL || uptimeUS() < B2L_DARK_AFTER_US) {
		return;
	}
	now.battery = s->avg_milliamps;
	now.whole = b2l_power_now(&now.disk);
	now.phone = s->system_milliamps * s->millivolts / 1000;
	if (!b2l_dark_feed(&dark, b2l_fb_display_is_off() && !b2l_dark_drew_lately(), s->external, &now, &said)) {
		return;
	}
	if (said.measured) {
		const bool refused = said.last != B2L_DARK_NONE && (darkRefused >> said.last & 1u) != 0;
		char battery[48] = "a cable is in";
		if (!said.cable) {
			snprintf(battery, sizeof(battery), "%d mA into the battery", said.mean.battery);
		}
		b2l_diag_record("B2L REST: in the dark for %u s, after %s%s: the whole phone %u mW, %u by its power chips, %u on the disk's supply; "
		    "%s; before that %u, %u and %u\n", B2L_DARK_READINGS * 20, said.last == B2L_DARK_NONE ? "nothing yet" : darkOf[said.last].name,
		    refused ? " (LEFT OUT)" : "", said.mean.phone, said.mean.whole, said.mean.disk, battery, darkBefore.phone, darkBefore.whole,
		    darkBefore.disk);
		darkBefore = said.mean;
	}
	if (said.next != B2L_DARK_NONE) {
		thread_t thread;
		darkNext = said.next;
		if (kernel_thread_start(darkMain, this, &thread) == KERN_SUCCESS) {
			thread_deallocate(thread);
		}
	}
}

/* The last plausible battery temperature, for B2LTorch's heat guard. */
static struct b2l_battery_weak_watch gB2LWeakWatch;      /* the poll's */
static int gB2LWeak;                                    /* round 175: b2l_battery_model.h */
extern "C" void b2l_home_screen_weak(int level);        /* bsd/dev/b2l_home_screen.c: the notice */
extern "C" int b2l_battery_weak(void);
extern "C" int
b2l_battery_weak(void)
{
	return __atomic_load_n(&gB2LWeak, __ATOMIC_RELAXED);
}
static volatile int gB2LBatteryTempCenti;
static volatile bool gB2LBatteryTempValid;

static void
busWait(unsigned us)
{
	IODelay(us);
}

void
B2LBattery::sample()
{
	struct b2l_battery_raw raw = {};
	bool ok = readFG(B2L_FG_REPSOC, &raw.repsoc) && readFG(B2L_FG_VCELL, &raw.vcell);
	uint16_t v = 0;
	if (ok) {
		if (readFG(B2L_FG_REPCAP, &raw.repcap) && readFG(B2L_FG_FULLCAPREP, &raw.fullcaprep) &&
		    readFG(B2L_FG_DESIGNCAP, &raw.designcap) && readFG(B2L_FG_CYCLES, &raw.cycles) &&
		    readFG(B2L_FG_TTE, &raw.tte) && readFG(B2L_FG_TTF, &raw.ttf)) {
			if (readFG(B2L_FG_FULLCAPNOM, &v)) raw.fullcapnom = v;
			if (readFG(B2L_FG_CURRENT, &v)) raw.current = (int16_t)v;
			if (readFG(B2L_FG_AVGCURRENT, &v)) raw.avgcurrent = (int16_t)v;
			if (readFG(B2L_FG_TEMP, &v)) raw.temp = (int16_t)v;
			if (readFG(B2L_FG_AVGSYSTEM, &v)) raw.avgsystem = v;
			if (readFG(B2L_FG_RCELL, &v)) raw.rcell = v;
		}
		uint8_t c[3];
		if (readRegs(B2L_CHG_ADDR, B2L_CHG_INT_OK, c, 3)) {
			raw.charger_ok = true;
			raw.int_ok = c[0]; raw.details00 = c[1]; raw.details01 = c[2];
			chargerSeen = b2l_chg_seen(c);
			seeCharger(c);
			gB2LOnPad = b2l_pad_there(c[0], c[1]);
			if (keepAlive) chargerKeepAlive(c[0], c[2]);
		}
	}
	struct b2l_battery_state s;
	b2l_battery_decode(&raw, &s);
	if (!ok || !s.valid) {
		if (failures++ < 8) {
			b2l_diag_record("B2L BATTERY: fuel gauge %s (repsoc=0x%x vcell=0x%x)\n",
			    ok ? "implausible" : "unreadable", raw.repsoc, raw.vcell);
		}
		if (!ok && failures % 4 == 2) {
			/* Round 171: a chip that holds the data wire since a transfer that was cut off holds it until it has its clocks. */
			volatile uint32_t *const gpm12 = (volatile uint32_t *)(gpioMap->getVirtualAddress() + B2L_BAT_GPM12_CON);
			volatile uint32_t *const gpm13 = (volatile uint32_t *)(gpioMap->getVirtualAddress() + B2L_BAT_GPM13_CON);
			const struct b2l_bus bus = { { gpm12, gpm12 + 1, 0 }, { gpm13, gpm13 + 1, 0 }, busWait, NULL };
			quiesce();
			const int how = b2l_bus_free(&bus);
			slowBus = true;
			resetController();
			if (failures < 40) {
				b2l_diag_record("B2L BATTERY: the bus after %u failures: %s (%d clocks)\n", failures, b2l_bus_words(how), how);
			}
		}
		return;
	}
	failures = 0;
	if (adc != NULL && gate != NULL && qch != NULL && !thermWatch.off && uptimeUS() >= B2L_BAT_THERM_AFTER_US) {
		thermistor(&s);         /* round 136: the real temperature, in place of the gauge's stale register */
	}
	s.empty = b2l_battery_is_empty(&emptyWatch, &raw, &s);
	{
		const int before = gB2LWeakWatch.level, weak = b2l_battery_weak_step(&gB2LWeakWatch, &s);
		static unsigned weakLines;

		__atomic_store_n(&gB2LWeak, weak, __ATOMIC_RELAXED);
		if (weak == 2 || before == 2) {
			b2l_home_screen_weak(weak);
		}
		if (weak != before && weakLines++ < 60) {
			b2l_diag_record("B2L BATTERY: %u%%, %u mV at %d mA: %d mV left at 2.9 A: the processors %s\n", s.percent, s.millivolts,
			    s.milliamps, b2l_battery_under_load(&s), weak == 2 ? "at the boot chain's clocks, the cell is about to give way" :
			    weak == 1 ? "slower, under 15 %" : "as fast as they may again");
		}
	}
	if (s.empty != last.empty || !published) {
		/* Round 135: said whenever it changes, and once at the start with the gauge's own empty voltage (read only). */
		uint16_t vempty = 0;
		const bool read = !published && readFG(B2L_FG_VEMPTY, &vempty);
		if (read) {
			b2l_diag_record("B2L BATTERY: the gauge's own empty voltage is %u mV, taken back at %u mV (register 0x3a = 0x%x); "
			    "empty for iOS is the stock phone's 0%%: under 1%% reported, or the cell under %u mV twice in a row\n",
			    b2l_fg_vempty_millivolts(vempty), b2l_fg_vempty_recover_millivolts(vempty), vempty,
			    B2L_BATT_EMPTY_MILLIVOLTS);
		}
		if (s.empty || published) {
			b2l_diag_record("B2L BATTERY: %s: reported charge 0x%x (0x100 is 1%%), %u mV%s; iOS is told the critical level is %s\n",
			    s.empty ? "empty, as the stock phone has it" : "no longer empty", raw.repsoc, s.millivolts,
			    emptyWatch.held ? ", held by the cell's voltage" : "", s.empty ? "reached" : "not reached");
		}
	}
	if (!published || s.percent != last.percent || s.external != last.external ||
	    s.charging != last.charging || s.full != last.full) {
		if (logs++ < 200) {
			b2l_diag_record("B2L BATTERY: %u%% %umV %dmA avg=%dmA %u/%umAh design=%umAh temp=%d cycles=%u ext=%d charging=%d full=%d chg=%d int_ok=0x%x d00=0x%x d01=0x%x\n",
			    s.percent, s.millivolts, s.milliamps, s.avg_milliamps, s.remaining_mah, s.full_mah,
			    s.design_mah, s.temp_valid ? s.temp_centi_c : 0, s.cycles, s.external, s.charging, s.full,
			    raw.charger_ok, raw.int_ok, raw.details00, raw.details01);
			if (published) {
				char who[160];
				battery->readers(who, sizeof(who));
				b2l_diag_record("B2L BATTERY: since the last change: %s\n", who);
			}
		}
	}
	{
		/* Round 136: the drain of each stretch of display on or off, with the CPUs' load over it. */
		struct b2l_power_period done = {};
		unsigned seconds = 0;
		uint64_t busy = 0, idle = 0;
		b2l_cpu_load_sample(&busy, &idle);
		if (b2l_power_period_feed(&period, b2l_fb_display_is_off() != 0, uptimeUS() / 1000000, s.avg_milliamps, s.external,
		    &done, &seconds) && periodLines < 150) {
			const uint64_t ticks = (busy - periodBusy) + (idle - periodIdle);
			const int t = s.temp_valid ? s.temp_centi_c : 0;
			periodLines++;
			b2l_diag_record("B2L BATTERY: the display was %s for %u s: %d mA on average into the battery (between %d and %d), "
			    "the whole phone %u mW, %s; the CPUs were busy %u%% of that time; the battery is at %d.%02d C%s\n",
			    done.off ? "off" : "on", seconds, b2l_power_period_mean(&done), done.lowest, done.highest,
			    done.samples != 0 ? (unsigned)(periodPhone / done.samples) : 0,
			    done.external ? "a charger was attached" : "no charger", ticks != 0 ? (unsigned)(((busy - periodBusy) * 100) / ticks) : 0,
			    t / 100, (t < 0 ? -t : t) % 100, thermWatch.trusted ? "" : " by the gauge's old register");
		}
		if (pmu == NULL) {
			pmu = (volatile uint8_t *)ml_io_map(B2L_SOC_PMU_PA, B2L_DOMAINS_BYTES);
		}
		if (gB2LVideoRests && b2l_mfc_rest() < 0) {
			gB2LVideoRests = false;
		}
		if (pmu != NULL && !blocksAsked && uptimeUS() >= B2L_BLOCKS_AFTER_US) {
			thread_t thread;
			blocksAsked = true;             /* (a thread of its own: the mark is written to the disk) */
			if (kernel_thread_start(blocksOffMain, (void *)(uintptr_t)pmu, &thread) == KERN_SUCCESS) {
				thread_deallocate(thread);
			}
		}
		/* Round 147: a minute into a stretch, when what follows the change of display is over, and only when it is news. */
		if (period.samples == 4 && poweredLines < 40) {
			const uint32_t on = pmu != NULL ? b2l_domains_read(pmu) : 0;
			if (pmu != NULL && poweredSaid[period.off] != (on | 1u << 31)) {
				char have[128], lack[128];
				poweredSaid[period.off] = on | 1u << 31;
				poweredLines++;
				b2l_domains_names(on, have, sizeof(have));
				b2l_domains_names(~on, lack, sizeof(lack));
				b2l_diag_record("B2L BATTERY: with the display %s, %d mA on average: blocks with power:%s; without:%s\n",
				    period.off ? "off" : "on", s.avg_milliamps, have, lack);
			}
		}
		darkStep(&s);
		b2l_sleep_look(s.percent, s.system_milliamps * s.millivolts / 1000);
		if (period.samples == 1) {
			periodBusy = busy;
			periodIdle = idle;
			periodPhone = 0;
		}
		periodPhone += s.system_milliamps * s.millivolts / 1000;
	}
	last = s;
	cellNew = true;
	gaugeWarmth();
	if (s.temp_valid) {
		gB2LBatteryTempCenti = s.temp_centi_c;
		gB2LBatteryTempValid = true;
	}

	if (pack != NULL) pack->apply(&s);      /* first: battery->apply() makes powerd read both */
	battery->apply(&s);
	if (!published) {
		published = true;
		b2l_diag_record("B2L BATTERY: the cell holds %u mAh when full of the %u it had new (%u%%), %s; at the load of now the gauge "
		    "reckons %u\n", s.nominal_mah, s.design_mah, s.design_mah != 0 ? s.nominal_mah * 100 / s.design_mah : 0,
		    s.nominal_known ? "the gauge's own nominal capacity" : "THE LOAD'S OWN, the nominal one is not to be believed", s.full_mah);
		b2l_diag_record("B2L BATTERY: the cell's inner resistance is %u mOhm (register 0x14 = 0x%x%s)\n", s.milliohms, raw.rcell,
		    s.milliohms != 0 ? "" : ": not believed");
		if (pack != NULL) pack->registerService();
		if (relay != NULL) relay->registerService();
		battery->registerService();
		b2l_diag_record("B2L BATTERY: AppleSmartBattery published\n");
	}
}

/*
 * Round 171: how much the charger asks of the cable and gives the battery (b2l_charge.h), a step at each look of the timer. Boot-args:
 * b2l_charge=0 as the boot loader left it, 1 only says what it would do; b2l_charge_most the most of either in mA, 1500 without it.
 */
extern "C" int b2l_usb_has_pc(void);    /* bsd/dev/b2l_usb_gadget.c */
extern "C" bool b2l_battery_thermistors(int centi[4], bool known[4]);

bool
B2LBattery::chargeRead(void *ctx, uint8_t chip, uint8_t reg, uint8_t *to)
{
	B2LBattery *const s = (B2LBattery *)ctx;
	return s->readRegs(chip, reg, to, 1) || s->readRegs(chip, reg, to, 1);
}

bool
B2LBattery::chargeWrite(void *ctx, uint8_t chip, uint8_t reg, uint8_t value)
{
	return ((B2LBattery *)ctx)->writeReg(chip, reg, value);
}

/* A command to the USB block, between two of b2l_socket_path.h's; its answer is read away by the next of those. */
bool
B2LBattery::chargeKeep(void *ctx)
{
	B2LBattery *const s = (B2LBattery *)ctx;
	uint8_t send[3] = { 0x21, 0x57, 0x01 }, end[2] = { 0x41, 0 };

	return s->path.step == B2L_PATH_REST && s->message(B2L_PATH_ADDR, send, 3, false) && s->message(B2L_PATH_ADDR, end, 2, false);
}

void
B2LBattery::chargeWait(void *, unsigned ms)
{
	IOSleep(ms);
}

void
B2LBattery::chargeDelay(void *, unsigned ms)
{
	IODelay(ms * 1000);
}

unsigned
B2LBattery::chargeStep(const uint8_t c[3])
{
	const struct b2l_charge_io io = { this, chargeRead, chargeWrite, chargeKeep, chargeWait };
	int centi[4] = { 0, 0, 0, 0 };
	bool known[4] = { false, false, false, false }, told = false;
	struct b2l_charge_seen seen = {};

	(void)b2l_battery_thermistors(centi, known);
	seen.now_ms = uptimeUS() / 1000;
	seen.ok = c[0];
	seen.cable = c[1];
	seen.doing = c[2];
	seen.pc = b2l_usb_has_pc() != 0;
	seen.lit = b2l_fb_display_is_off() == 0;
	seen.warmth = thermWatch.trusted && known[0] && known[1] && known[2];
	seen.battery_c100 = centi[0];
	seen.charger_c100 = centi[1];
	seen.socket_c100 = centi[2];
	seen.cell_mv = (int)last.millivolts;
	seen.cell_new = cellNew;
	seen.percent = published ? (int)last.percent : -1;
	seen.until = (int)__atomic_load_n(&gB2LChargeUntil, __ATOMIC_RELAXED);
	cellNew = false;
	/* a pad that has gone leaves the battery's limit as a cable's begins with; one that is there has the last word */
	const bool pads = padMode != 0 && chargeMode == 2, there = pads && b2l_pad_there(c[0], c[1]);
	unsigned soon = pads && !there ? padStep(&seen) : 0;
	const unsigned next = b2l_charge_step(&charge, &io, &seen, chargeMode == 2, &told);
	if (there) {
		soon = padStep(&seen);
	}
	if (told && chargeLines < 120) {
		chargeLines++;
		b2l_diag_record("B2L CHARGE: %s%s: %u mA of the cable at most, %u to the battery%s (%s)%s; battery %d, charger %d, socket %d hundredths of a "
		    "degree%s, %u mV\n", chargeMode == 2 ? "" : "WOULD BE ", b2l_charge_port_name((enum b2l_charge_port)charge.port), charge.cable, charge.battery,
		    charge.stopped ? ", STOPPED" : "", charge.why != NULL ? charge.why : "", charge.gave_up ? "; THE CHIP DOES NOT TAKE IT: hands off" : "",
		    centi[0], centi[1], centi[2], seen.warmth ? "" : " (not trusted)", last.millivolts);
	}
	return soon != 0 && (next == 0 || soon < next) ? soon : next;
}

/*
 * Round 177: a wireless pad under the phone (b2l_pad.h). Boot-arg b2l_pad: 0, it charges as the boot loader left it, 525 mA and nobody
 * looks at the temperature; 2, the receiver is not spoken to, and the 525 mA stay the most.
 */
bool
B2LBattery::padReceiver(void *, uint16_t reg, uint8_t *v, bool write)
{
	return b2l_pad_rx(reg, v, write) || b2l_pad_rx(reg, v, write);
}

unsigned
B2LBattery::padStep(const struct b2l_charge_seen *seen)
{
	const struct b2l_pad_io io = { { this, chargeRead, chargeWrite, chargeKeep, chargeWait }, padMode == 1 ? padReceiver : NULL };
	bool told = false;
	const unsigned meetings = pad.meetings;
	const unsigned next = b2l_pad_step(&pad, &io, seen, &told);

	b2l_pad_rx_rest();
	if (padLines < 80 && pad.meetings > meetings && (pad.met || pad.meetings == B2L_PAD_MEETINGS)) {
		padLines++;
		b2l_diag_record("B2L PAD: the receiver %s (it says %02x %02x, the pad is of kind %u): %u mV out, %u mV from the coil\n", pad.met ?
		    "knows this phone's figures" : padMode == 1 ? "DOES NOT ANSWER as it should: 525 mA at most" : "is not spoken to", pad.who[0], pad.who[1],
		    pad.mode >> 5, pad.vout_mv, pad.vrect_mv);
	}
	if (told && padLines < 80) {
		padLines++;
		if (!pad.on) {
			b2l_diag_record("B2L PAD: gone\n");
		} else {
			b2l_diag_record("B2L PAD: %u mA of the pad now, %u to the battery%s (%s)%s; battery %d hundredths of a degree%s, %u mV\n", pad.line, pad.battery,
			    pad.stopped ? ", STOPPED" : "", pad.why != NULL ? pad.why : "", pad.gave_up ? "; THE CHIP DOES NOT TAKE IT: hands off" : "",
			    seen->battery_c100, seen->warmth ? "" : " (not trusted)", last.millivolts);
		}
	}
	return next;
}

/* The gauge reckons the cell's resistance and what is left by its temperature, and has none of its own: Android writes it. */
void
B2LBattery::gaugeWarmth()
{
	if (!thermWatch.trusted || !thermHave || thermLast < 0 || thermLast > 6000 || chargeMode == 0) {
		return;
	}
	const unsigned value = (unsigned)thermLast * 256u / 100u;
	uint8_t b[3] = { B2L_FG_TEMP, (uint8_t)value, (uint8_t)(value >> 8) };
	uint16_t back = 0;
	const bool done = message(B2L_FG_ADDR, b, 3, false) && readFG(B2L_FG_TEMP, &back) && back == value;

	if (gaugeLines < 2 || (!done && gaugeLines < 6)) {
		gaugeLines++;
		b2l_diag_record("B2L BATTERY: the gauge is told the battery's temperature, %d hundredths of a degree: %s (0x%x)\n", thermLast,
		    done ? "taken" : "NOT TAKEN", back);
	}
}

/*
 * Round 151: the chip's switch on D+ and D- (b2l_socket_path.h). Everything is on this timer's work loop, like every other
 * transfer on this bus. Boot-arg b2l_usb_path: 1 closes it for a cable on which no PC is heard, 2 only says how it is, 0 neither.
 */
extern "C" int b2l_usb_has_pc(void);    /* bsd/dev/b2l_usb_gadget.c */

bool
B2LBattery::pathRead(void *ctx, uint8_t reg, uint8_t *to, unsigned n)
{
	return ((B2LBattery *)ctx)->readRegs(B2L_PATH_ADDR, reg, to, n);
}

bool
B2LBattery::pathWrite(void *ctx, const uint8_t *bytes, unsigned n)
{
	uint8_t b[8];
	if (n > sizeof(b)) return false;
	memcpy(b, bytes, n);
	return ((B2LBattery *)ctx)->message(B2L_PATH_ADDR, b, n, false);
}

void
B2LBattery::pathSay(void *ctx, const char *what, uint8_t a, uint8_t b)
{
	if (((B2LBattery *)ctx)->pathLines++ < 60) {
		b2l_diag_record("B2L USB PATH: %s (0x%02x, 0x%02x)\n", what, a, b);
	}
}

void
B2LBattery::poll(OSObject *owner, IOTimerEventSource *sender)
{
	B2LBattery *const s = (B2LBattery *)owner;
	if (s->halting) {
		return;                 /* powered off on a charger: B2LPower kicks the charger */
	}
	/* Round 149 (b2l_chg_seen): everything every 20 s as before, and at once when the charger's own bytes changed. */
	const uint64_t now = uptimeUS(), since = now - s->sampledUS;
	bool whole = s->sampledUS == 0 || since >= B2L_BAT_POLL_MS * 1000ull;
	uint8_t c[3];
	const bool heard = !whole && s->readRegs(B2L_CHG_ADDR, B2L_CHG_INT_OK, c, 3);
	if (heard) {
		s->seeCharger(c);
		if (gB2LSocketHasVolts) {
			b2l_sleep_end("a cable");
		}
	}
	b2l_sleep_glance();
	if (heard && b2l_chg_seen(c) != s->chargerSeen) {
		whole = true;
		b2l_sleep_end("the charger says something new");        /* (a pad: round 179) */
		if (s->chargerLines++ < 60) {
			b2l_diag_record("B2L BATTERY: the charger's state changed (0x%x, now 0x%x): iOS is told now, not %u s later\n",
			    s->chargerSeen, b2l_chg_seen(c), (unsigned)((B2L_BAT_POLL_MS * 1000ull - since) / 1000000));
			uint8_t battery = 0, wire = 0;
			if (b2l_chg_socket(c) && s->readRegs(B2L_CHG_ADDR, B2L_CHG_CNFG_02, &battery, 1) &&
			    s->readRegs(B2L_CHG_ADDR, B2L_CHG_CNFG_09, &wire, 1)) {
				b2l_diag_record("B2L BATTERY: the charger may ask the cable for %u mA and give the battery %u mA\n",
				    b2l_chg_cable_most(wire), b2l_chg_battery_most(battery));
			}
		}
	}
	if (whole) {
		s->sampledUS = now;
		s->sample();
	}
	unsigned next = b2l_fb_display_is_off() ? B2L_CHG_LOOK_DARK_MS : B2L_CHG_LOOK_MS;
	if (heard && s->chargeMode != 0) {
		const unsigned soon = s->chargeStep(c);
		next = soon != 0 && soon < next ? soon : next;
	}
	const int cable = s->path.read != NULL ? b2l_battery_cable() : -1;
	if (cable >= 0) {
		const unsigned soon = b2l_path_step(&s->path, uptimeUS() / 1000, cable != 0, b2l_usb_has_pc() != 0);
		next = soon != 0 && soon < next ? soon : next;
	}
	sender->setTimeoutMS(next);
}

/*
 * 2026-11-16: "off" while a charger keeps the phone powered (B2LPower.cpp):
 * the MAX77705 stops charging when its watchdog is not kicked, so the
 * power-off path kicks it, and restores charging if it had expired, the
 * poll's own way. Polled I2C only (IODelay), no sleeping.
 */
static B2LBattery *gB2LBatteryForHalt;

extern "C" bool b2l_battery_temperature_centi(int *centi);

/* Round 151: the thermistors for B2LSensors.cpp (round 181: and the board's, beside the processor), each as it was last read; not known when the last reading had none, or
 * is older than two of them. The battery's is what iOS is given: the gauge's register where the thermistor is not trusted is
 * not a temperature of now, and is not told here. */
static int gB2LTherm[B2L_THERM_KINDS];
static uint32_t gB2LThermKnown;
static uint64_t gB2LThermAt;

void
B2LBattery::thermTell(const struct b2l_therm_reading *got)
{
	static const unsigned order[B2L_THERM_KINDS] = { B2L_THERM_BATTERY, B2L_THERM_CHARGER, B2L_THERM_USB, B2L_THERM_BOARD };
	uint32_t known = 0;

	for (unsigned i = 0; i < B2L_THERM_KINDS; i++) {
		if (got[order[i]].valid) {
			__atomic_store_n(&gB2LTherm[i], got[order[i]].centi, __ATOMIC_RELAXED);
			known |= 1u << i;
		}
	}
	__atomic_store_n(&gB2LThermKnown, known, __ATOMIC_RELAXED);
	__atomic_store_n(&gB2LThermAt, uptimeUS(), __ATOMIC_RELEASE);
}

extern "C" bool b2l_battery_thermistors(int centi[4], bool known[4]);
extern "C" bool
b2l_battery_thermistors(int centi[4], bool known[4])
{
	const uint64_t at = __atomic_load_n(&gB2LThermAt, __ATOMIC_ACQUIRE);
	const uint32_t have = __atomic_load_n(&gB2LThermKnown, __ATOMIC_RELAXED);
	uint64_t ns = 0;

	absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
	const bool fresh = at != 0 && ns / 1000 - at < 3 * B2L_BAT_POLL_MS * 1000ull;
	for (unsigned i = 0; i < B2L_THERM_KINDS; i++) {
		centi[i] = __atomic_load_n(&gB2LTherm[i], __ATOMIC_RELAXED);
		known[i] = fresh && (have >> i & 1u) != 0;
	}
	return fresh && have != 0;
}

extern "C" bool
b2l_battery_temperature_centi(int *centi)
{
	if (!gB2LBatteryTempValid) return false;
	*centi = gB2LBatteryTempCenti;
	return true;
}

void
B2LBattery::haltKick()
{
	uint8_t c[3];
	if (i2c != NULL && chargeMode == 2 && !haltLeft) {
		const struct b2l_charge_io io = { this, chargeRead, chargeWrite, chargeKeep, chargeDelay };
		haltLeft = true;                /* nobody looks at the temperatures from here on: a computer's limits */
		if (padMode != 0 && !pad.hot && !pad.frozen && !pad.over) {
			b2l_pad_leave(&pad, &io);
		}
		b2l_charge_leave(&charge, &io);
	}
	if (i2c != NULL && readRegs(B2L_CHG_ADDR, B2L_CHG_INT_OK, c, 3)) {
		chargerKeepAlive(c[0], c[2]);
	}
}

/* Stops the poll; the caller waits out a transfer in flight before the kicks. */
extern "C" void
b2l_battery_halt_begin(void)
{
	if (gB2LBatteryForHalt != NULL) {
		gB2LBatteryForHalt->halting = true;
	}
}

extern "C" void
b2l_battery_halt_kick(void)
{
	if (gB2LBatteryForHalt != NULL && gB2LBatteryForHalt->halting) {
		gB2LBatteryForHalt->haltKick();
	}
}

/*
 * Round 136: one transfer for the vibration motor (bsd/dev/b2l_haptic.c), on this driver's work loop, so that it never
 * falls inside one of the gauge's or the charger's. The motor's two registers of the MAX77705's top block and no other;
 * the caller changes only its own bits of them. 0, or -1 with nothing sent or the transfer failed.
 */
static B2LBattery *gB2LBatteryBus;

IOReturn
B2LBattery::motorGate(OSObject *owner, void *reg, void *value, void *write, void *)
{
	B2LBattery *me = (B2LBattery *)owner;
	const uint8_t r = (uint8_t)(uintptr_t)reg;
	if (me->halting || me->i2c == NULL) return kIOReturnNotReady;
	const bool done = write != NULL ? me->writeReg(B2L_MAX77705_TOP_ADDR, r, *(uint8_t *)value) :
	    me->readRegs(B2L_MAX77705_TOP_ADDR, r, (uint8_t *)value, 1);
	return done ? kIOReturnSuccess : kIOReturnIOError;
}

IOReturn
B2LBattery::motorTransfer(uint8_t reg, uint8_t *value, bool write)
{
	if (reg != B2L_MAX77705_TOP_MAINCTRL1 && reg != B2L_MAX77705_TOP_MCONFIG) return kIOReturnNotPermitted;
	return loop->runAction(&B2LBattery::motorGate, this, (void *)(uintptr_t)reg, value, write ? this : NULL, NULL);
}

extern "C" int b2l_max77705_top_read(uint8_t reg, uint8_t *value);
extern "C" int b2l_max77705_top_write(uint8_t reg, uint8_t value);

extern "C" int
b2l_max77705_top_read(uint8_t reg, uint8_t *value)
{
	return gB2LBatteryBus != NULL && gB2LBatteryBus->motorTransfer(reg, value, false) == kIOReturnSuccess ? 0 : -1;
}

extern "C" int
b2l_max77705_top_write(uint8_t reg, uint8_t value)
{
	return gB2LBatteryBus != NULL && gB2LBatteryBus->motorTransfer(reg, &value, true) == kIOReturnSuccess ? 0 : -1;
}

bool
B2LBattery::start(IOService *provider)
{
	if (!IOService::start(provider)) return false;
	int enabled = 1;
	if (PE_parse_boot_argn("b2l_battery", &enabled, sizeof(enabled)) && !enabled) {
		b2l_diag_record("B2L BATTERY: disabled by boot argument\n");
		return false;
	}
	int kick = 1;
	PE_parse_boot_argn("b2l_charge_keepalive", &kick, sizeof(kick));
	keepAlive = kick != 0;
	chargeMode = 2;
	PE_parse_boot_argn("b2l_charge", &chargeMode, sizeof(chargeMode));
	charge.most = B2L_CHARGE_MOST;
	PE_parse_boot_argn("b2l_charge_most", &charge.most, sizeof(charge.most));
	padMode = 1;
	PE_parse_boot_argn("b2l_pad", &padMode, sizeof(padMode));
	pad.most = charge.most;
	const char *bus = bringUpBus();
	b2l_diag_record("B2L BATTERY: HSI2C45 %s, charger watchdog keep-alive %s\n", bus, keepAlive ? "on" : "off");
	if (!i2c) return false;
	{
		/* Round 171: the charger's own settings as the boot loader left them, 0xb7 to 0xc3, once. */
		uint8_t set[13] = {};
		if (readRegs(B2L_CHG_ADDR, B2L_CHG_CNFG_00, set, 8) && readRegs(B2L_CHG_ADDR, B2L_CHG_CNFG_00 + 8, set + 8, 5)) {
			b2l_diag_record("B2L CHARGE: the boot loader left 0xb7: %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x: %u mA of the "
			    "cable, %u to the battery\n", set[0], set[1], set[2], set[3], set[4], set[5], set[6], set[7], set[8], set[9], set[10], set[11],
			    set[12], b2l_chg_cable_most(set[9]), b2l_chg_battery_most(set[2]));
		}
	}
	thermMode = 1;
	PE_parse_boot_argn("b2l_batt_adc", &thermMode, sizeof(thermMode));
	if (thermMode != 0) {
		adcMap = mapPage(B2L_ADC_PHYS);
		gateMap = mapPage(B2L_ADC_GATE_PAGE);
		qchMap = mapPage(B2L_ADC_QCH_PAGE);
		adc = adcMap ? (volatile uint8_t *)adcMap->getVirtualAddress() : NULL;
		gate = gateMap ? (volatile uint8_t *)gateMap->getVirtualAddress() : NULL;
		qch = qchMap ? (volatile uint8_t *)qchMap->getVirtualAddress() : NULL;
	}
	b2l_diag_record("B2L BATTERY: thermistor: %s\n", thermMode == 0 ? "not read (b2l_batt_adc=0)" :
	    (adc == NULL || gate == NULL || qch == NULL) ? "the converter could not be mapped; not read" :
	    "the converter is first read a minute and a half after the start");
	battery = OSTypeAlloc(AppleSmartBattery);
	if (!battery || !battery->init() || !battery->attach(this) || !battery->start(this)) {
		OSSafeReleaseNULL(battery);
		return false;
	}
	pack = OSTypeAlloc(AppleSmartBatteryPack);
	if (pack != NULL && (!pack->init() || !pack->attach(battery) || !pack->start(battery))) {
		OSSafeReleaseNULL(pack);
	}
	if (pack != NULL) {
		pack->setProperty("ID", 0ull, 32);
		AppleSmartBatteryBank *bank = OSTypeAlloc(AppleSmartBatteryBank);
		if (bank != NULL && bank->init() && bank->attach(pack)) {
			pack->bank = bank;
		}
		OSSafeReleaseNULL(bank);        /* the pack keeps it */
		pack->setProperty("BankCount", pack->bank != NULL ? 1ull : 0ull, 32);
	}
	int trust = 1;
	PE_parse_boot_argn("b2l_batt_trust", &trust, sizeof(trust));
	if (pack != NULL && trust != 0) {
		AppleBatteryAuth *auth = OSTypeAlloc(AppleBatteryAuth);
		relay = OSTypeAlloc(AppleAuthCPRelay);
		if (auth != NULL && (!auth->init() || !auth->attach(pack) || !auth->start(pack))) {
			OSSafeReleaseNULL(auth);
		}
		if (auth != NULL) {
			auth->setProperty("PackIndex", 0ull, 32);
			auth->setProperty("TrustedBatteryEnabled", kOSBooleanFalse);
		}
		if (relay != NULL && (auth == NULL || !relay->init() || !relay->attach(auth) || !relay->start(auth))) {
			OSSafeReleaseNULL(relay);
		}
		OSSafeReleaseNULL(auth);        /* the pack keeps it */
		if (relay != NULL) {
			relay->setProperty("isTrustedForUI", kOSBooleanTrue);
		}
	}
	if (chargeMode == 2) {          /* round 171: only where the charger does as it is told */
		AppleSMC *smc = OSTypeAlloc(AppleSMC);
		if (smc != NULL && smc->init() && smc->attach(this)) {
			smc->setProperty("IOUserClientClass", "AppleSMCClient");
			if (smc->start(this)) {
				smc->registerService();
			}
		}
		OSSafeReleaseNULL(smc);         /* the registry keeps it */
	}
	int wires = 1;                  /* round 151 */
	PE_parse_boot_argn("b2l_usb_path", &wires, sizeof(wires));
	if (wires != 0) {
		path.read = &B2LBattery::pathRead;
		path.write = &B2LBattery::pathWrite;
		path.say = &B2LBattery::pathSay;
		path.ctx = this;
		path.only_look = wires == 2;
	}
	loop = IOWorkLoop::workLoop();
	timer = IOTimerEventSource::timerEventSource(this, &B2LBattery::poll);
	if (!loop || !timer || loop->addEventSource(timer) != kIOReturnSuccess) return false;
	if (keepAlive) gB2LBatteryForHalt = this;
	gB2LBatteryBus = this;
	timer->setTimeoutMS(1);
	return true;
}
