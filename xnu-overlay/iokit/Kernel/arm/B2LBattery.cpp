/* SPDX-License-Identifier: BSD-2-Clause
 * Battery status for the S10+: read the MAX77705 fuel gauge and charger over
 * HSI2C45 (CMGP USI03, 0x15D60000; stock DT hsi2c_45 / max77705@66) and
 * publish an AppleSmartBattery IOPMPowerSource, which powerd matches.
 *
 * Only reads go to the MAX77705: no charger, regulator or fuel-gauge model
 * register is ever written. The bus itself is brought up exactly like the
 * platform UEFI HsI2cDxe does (pins GPM12-0/GPM13-0 function 2, USI mode I2C,
 * reset, 400 kHz timing from the 200 MHz input clock) unless the boot chain
 * already left it configured. Boot argument b2l_battery=0 disables the driver.
 */
#include <IOKit/IOService.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/pwr_mgt/IOPMPowerSource.h>
#include <kern/clock.h>
#include <pexpert/pexpert.h>
#include <sys/proc.h>
#include <libkern/OSAtomic.h>
#include <arm64/b2l_diag.h>
#include "b2l_battery_model.h"

#define B2L_BAT_HSI2C        0x15D60000ull
#define B2L_BAT_GPIO         0x15C30000ull   /* pinctrl@15C30000 (CMGP) */
#define B2L_BAT_GPM12_CON    0x180
#define B2L_BAT_GPM13_CON    0x1A0
#define B2L_BAT_USI_PAGE     0x15C22000ull
#define B2L_BAT_USI_OFF      0x030           /* USI_CMGP03 configuration */
#define B2L_BAT_USI_I2C      0x4             /* I2C_SW_CONF */
#define B2L_BAT_CLOCK        200000000u
#define B2L_BAT_POLL_MS      20000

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
 * and reads its "BatteryData". Without it every pack field stays zero. No banks
 * below it: BankCount 0 is taken as such. iOS 26 never looks for this class.
 */
class AppleSmartBatteryPack : public IOService {
	OSDeclareDefaultStructors(AppleSmartBatteryPack);
public:
	void apply(const struct b2l_battery_state *s);
};
OSDefineMetaClassAndStructors(AppleSmartBatteryPack, IOService);

void
AppleSmartBatteryPack::apply(const struct b2l_battery_state *s)
{
	OSDictionary *data = OSDictionary::withCapacity(12);
	if (data == NULL) return;
	AppleSmartBattery::dictNumber(data, "RemainingCapacity", s->remaining_mah);
	AppleSmartBattery::dictNumber(data, "MaxCapacity", s->full_mah);
	AppleSmartBattery::dictNumber(data, "NominalChargeCapacity", s->full_mah);
	if (s->design_mah) AppleSmartBattery::dictNumber(data, "DesignCapacity", s->design_mah);
	AppleSmartBattery::dictNumber(data, "Voltage", s->millivolts);
	AppleSmartBattery::dictNumber(data, "AverageCurrent", s->avg_milliamps);
	AppleSmartBattery::dictNumber(data, "CycleCount", s->cycles);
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
	setAmperage(s->avg_milliamps);
	setNumber("InstantAmperage", s->milliamps);
	setNumber("AppleRawCurrentCapacity", s->remaining_mah);
	setNumber("AppleRawMaxCapacity", s->full_mah);
	setNumber("NominalChargeCapacity", s->full_mah);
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
		dictNumber(adapter, "FamilyCode", s->external ? (int64_t)(int32_t)0xe0004004u : 0);
		dictNumber(adapter, "Watts", s->external ? 15 : 0);
		adapter->setObject("IsWireless", kOSBooleanFalse);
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
	unsigned failures, logs, transferLogs, keepAliveLogs;
	struct b2l_battery_state last;
	struct b2l_battery_empty_watch emptyWatch;      /* round 135: empty as the stock phone has it */
	bool published, keepAlive;
public:
	volatile bool halting;          /* the power-off path owns the bus: the poll stands down */
	void haltKick();
private:

	uint32_t r(unsigned off) { uint32_t v = *(volatile uint32_t *)(i2c + off); __asm__ volatile("dmb oshld" ::: "memory"); return v; }
	void w(unsigned off, uint32_t v) { *(volatile uint32_t *)(i2c + off) = v; __asm__ volatile("dsb oshst" ::: "memory"); }
	static uint64_t uptimeUS() { uint64_t ns = 0; absolutetime_to_nanoseconds(mach_absolute_time(), &ns); return ns / 1000; }
	static IOMemoryMap *mapPage(uint64_t phys);
	void quiesce() { w(0x20, 0); w(0x24, r(0x24)); w(0x44, r(0x44) & ~(1u << 31)); w(0, r(0) & ~0xc0u); }
	void resetController() { w(0, r(0) | (1u << 31)); w(0, r(0) & ~(1u << 31)); w(0, 8); w(8, 0x00ffffff); w(0x40, r(0x40) | (1u << 31)); }
	bool message(uint8_t addr, uint8_t *buf, unsigned n, bool read);
	bool readRegs(uint8_t addr, uint8_t reg, uint8_t *buf, unsigned n);
	bool readFG(uint8_t reg, uint16_t *out);
	bool writeReg(uint8_t addr, uint8_t reg, uint8_t value);
	void chargerKeepAlive(uint8_t int_ok, uint8_t details01);
	const char *bringUpBus();
	void sample();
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
	while (uptimeUS() - begin < budgetUS) {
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
	if (!b2l_chg_needs_restart(int_ok, details01)) return;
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
	bool pins = (*gpm12 & 0xF) == 2 && (*gpm13 & 0xF) == 2;
	bool mode = (*usi & 0x7) == B2L_BAT_USI_I2C;
	bool timing = r(0x60) && r(0x64) && ((r(0x68) >> 16) & 0xFF);
	b2l_diag_record("B2L BATTERY BUS: gpm12=0x%x gpm13=0x%x usi=0x%x fs1=0x%x fs2=0x%x fs3=0x%x conf=0x%x\n",
	    *gpm12, *gpm13, *usi, r(0x60), r(0x64), r(0x68), r(0x40));
	if (pins && mode && timing) return "reused";

	if (!pins) {
		*gpm12 = (*gpm12 & ~0xFu) | 2u;
		*gpm13 = (*gpm13 & ~0xFu) | 2u;
	}
	if (!mode) *usi = B2L_BAT_USI_I2C;
	__asm__ volatile("dsb sy" ::: "memory");
	w(0xC4, 0);                                    /* usi_con */
	w(0, r(0) | (1u << 31)); w(0, r(0) & ~(1u << 31));
	w(0x68, (r(0x68) & ~0x00FF0000u) | (div << 16));
	w(0x64, (r(0x64) & ~0x000000FFu) | t);
	w(0x60, (r(0x60) & ~0x00FF0000u) | (t1 << 16));
	w(0, 8);                                       /* HSI2C_MASTER */
	w(8, 0x00FFFFFF);                              /* trailing count */
	w(0x40, r(0x40) | (1u << 31));                 /* auto mode */
	return "configured";
}

/* The last plausible battery temperature, for B2LTorch's heat guard. */
static volatile int gB2LBatteryTempCenti;
static volatile bool gB2LBatteryTempValid;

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
			if (readFG(B2L_FG_CURRENT, &v)) raw.current = (int16_t)v;
			if (readFG(B2L_FG_AVGCURRENT, &v)) raw.avgcurrent = (int16_t)v;
			if (readFG(B2L_FG_TEMP, &v)) raw.temp = (int16_t)v;
		}
		uint8_t c[3];
		if (readRegs(B2L_CHG_ADDR, B2L_CHG_INT_OK, c, 3)) {
			raw.charger_ok = true;
			raw.int_ok = c[0]; raw.details00 = c[1]; raw.details01 = c[2];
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
		return;
	}
	failures = 0;
	s.empty = b2l_battery_is_empty(&emptyWatch, &raw, &s);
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
	last = s;
	if (s.temp_valid) {
		gB2LBatteryTempCenti = s.temp_centi_c;
		gB2LBatteryTempValid = true;
	}

	if (pack != NULL) pack->apply(&s);      /* first: battery->apply() makes powerd read both */
	battery->apply(&s);
	if (!published) {
		published = true;
		if (pack != NULL) pack->registerService();
		battery->registerService();
		b2l_diag_record("B2L BATTERY: AppleSmartBattery published\n");
	}
}

void
B2LBattery::poll(OSObject *owner, IOTimerEventSource *sender)
{
	if (((B2LBattery *)owner)->halting) {
		return;                 /* powered off on a charger: B2LPower kicks the charger */
	}
	((B2LBattery *)owner)->sample();
	sender->setTimeoutMS(B2L_BAT_POLL_MS);
}

/*
 * 2026-11-16: "off" while a charger keeps the phone powered (B2LPower.cpp):
 * the MAX77705 stops charging when its watchdog is not kicked, so the
 * power-off path kicks it, and restores charging if it had expired, the
 * poll's own way. Polled I2C only (IODelay), no sleeping.
 */
static B2LBattery *gB2LBatteryForHalt;

extern "C" bool b2l_battery_temperature_centi(int *centi);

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
	const char *bus = bringUpBus();
	b2l_diag_record("B2L BATTERY: HSI2C45 %s, charger watchdog keep-alive %s\n", bus, keepAlive ? "on" : "off");
	if (!i2c) return false;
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
		pack->setProperty("BankCount", 0ull, 32);
	}
	loop = IOWorkLoop::workLoop();
	timer = IOTimerEventSource::timerEventSource(this, &B2LBattery::poll);
	if (!loop || !timer || loop->addEventSource(timer) != kIOReturnSuccess) return false;
	if (keepAlive) gB2LBatteryForHalt = this;
	timer->setTimeoutMS(1);
	return true;
}
