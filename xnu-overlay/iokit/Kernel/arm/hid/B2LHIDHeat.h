/* SPDX-License-Identifier: BSD-2-Clause
 * S10 port, round 151: the phone's temperatures as iOS's HID sensors. Included at the end of B2LHID.cpp, whose
 * IOHIDEventService is the base class.
 *
 * iOS and its programs read temperatures from services of the vendor page 0xFF00, usage 5, by asking each for an event of type
 * temperature (IOHIDServiceClientCopyEvent); nothing is sent unasked, so a sensor nobody reads costs nothing. The names are
 * those an iPhone's own sensors have, so that a program that knows them finds them, and the number of the place is, as there,
 * four letters. Only what is measured is here: the battery's, the charger's and the socket's thermistors and the chip's five.
 *
 * Round 177: and one that never has a reading. thermalmonitord goes through the sensors of the iPhone this phone says it is every
 * five seconds, and wrote an error for each one that it did not find: "Tarc" and the storage's, 1308 lines an hour. Tarc is a chip that
 * rests on an iPhone too: iOS's own list says what to take when it has nothing to tell, and takes it without a word when the
 * service is there and gives no event. That is what this one does, always: there is no such chip here, and no number is made up.
 * Boot-arg b2l_hid_tarc=0: not this one either.
 *
 * Round 181: and the storage's. This flash (UFS 2.1) tells no temperature: the standard has that since 3.0. But the board has a
 * thermistor beside the processor, where the storage is, and that is what "NAND CH0 temp" says here: a temperature that is
 * measured, of the board at that place, not of the inside of the flash. iOS's list marks this sensor "for information only": it goes
 * into what iOS writes down about heat and into no decision of its. Without a reading there is no event, as for the others.
 * Boot-arg b2l_hid_nand=0: not there.
 */
#include "../b2l_heat.h"

extern "C" void b2l_hid_heat_publish(void);
extern "C" void b2l_hid_heat(unsigned which, bool known, int centi);

#define B2L_HID_HEATS 10
#define B2L_HID_HEATS_NAND 8
#define B2L_HID_HEATS_READ 9    /* those that B2LSensors.cpp gives readings of */
/* in the order of B2LSensors.cpp's */
static const struct {
	const char *name;
	uint32_t place;
} b2l_hid_heats[B2L_HID_HEATS] = {
	{ "gas gauge battery", B2L_SMC_LETTERS('T', 'G', '0', 'B') },
	{ "charger", B2L_SMC_LETTERS('T', 'C', '0', 'c') },
	{ "USB port", B2L_SMC_LETTERS('T', 'U', '0', 'p') },
	{ "pACC MTR Temp Sensor0", B2L_SMC_LETTERS('T', 'p', '0', '1') },
	{ "pACC MTR Temp Sensor1", B2L_SMC_LETTERS('T', 'p', '0', '5') },
	{ "eACC MTR Temp Sensor0", B2L_SMC_LETTERS('T', 'e', '0', '5') },
	{ "GPU MTR Temp Sensor1", B2L_SMC_LETTERS('T', 'g', '0', '5') },
	{ "ISP MTR Temp Sensor5", B2L_SMC_LETTERS('T', 's', '0', '5') },
	{ "NAND CH0 temp", B2L_SMC_LETTERS('T', 'N', '0', 'n') },
	{ "Tarc", B2L_SMC_LETTERS('T', 'a', 'r', 'c') },
};

class B2LHIDHeat : public IOHIDEventService {
	OSDeclareDefaultStructors(B2LHIDHeat);
public:
	virtual bool start(IOService *provider) APPLE_KEXT_OVERRIDE;
	virtual IOHIDEvent *copyEvent(IOHIDEventType type, IOHIDEvent *matching = 0, IOOptionBits options = 0) APPLE_KEXT_OVERRIDE;
	unsigned fWhich;                /* set before start() */
	uint64_t fValue;                /* bit 32: known; below it the temperature, 16.16 */
protected:
	virtual UInt32 getPrimaryUsagePage() APPLE_KEXT_OVERRIDE { return 0xFF00; }
	virtual UInt32 getPrimaryUsage() APPLE_KEXT_OVERRIDE { return 5; }
	virtual UInt32 getProductID() APPLE_KEXT_OVERRIDE { return 0x20 + fWhich; }
	virtual OSString *getProduct() APPLE_KEXT_OVERRIDE { return OSString::withCString(b2l_hid_heats[fWhich].name); }
};
OSDefineMetaClassAndStructors(B2LHIDHeat, IOHIDEventService);

static B2LHIDHeat *gB2LHeats[B2L_HID_HEATS];

bool
B2LHIDHeat::start(IOService *provider)
{
	if (!IOHIDEventService::start(provider)) {
		return false;
	}
	setProperty(kIOHIDLocationIDKey, (unsigned long long)b2l_hid_heats[fWhich].place, 32);
	registerService();
	return true;
}

/* An unknown temperature is no event at all, never a number that stands for one. */
IOHIDEvent *
B2LHIDHeat::copyEvent(IOHIDEventType type, IOHIDEvent *matching __unused, IOOptionBits options __unused)
{
	const uint64_t v = __atomic_load_n(&fValue, __ATOMIC_ACQUIRE);

	return type == kIOHIDEventTypeTemperature && (v >> 32) != 0 ?
	    IOHIDEvent::temperatureEvent(mach_absolute_time(), (IOFixed)(int32_t)(uint32_t)v) : NULL;
}

extern "C" void
b2l_hid_heat(unsigned which, bool known, int centi)
{
	B2LHIDHeat *const sensor = which < B2L_HID_HEATS_READ ? __atomic_load_n(&gB2LHeats[which], __ATOMIC_ACQUIRE) : NULL;

	if (sensor != NULL) {
		__atomic_store_n(&sensor->fValue, known ? 1ull << 32 | (uint32_t)b2l_heat_fixed(centi) : 0, __ATOMIC_RELEASE);
	}
}

extern "C" void
b2l_hid_heat_publish(void)
{
	IOService *const provider = IOService::getResourceService();
	int tarc = 1, nand = 1;

	(void)PE_parse_boot_argn("b2l_hid_tarc", &tarc, sizeof(tarc));
	(void)PE_parse_boot_argn("b2l_hid_nand", &nand, sizeof(nand));
	for (unsigned i = 0; i < (tarc ? B2L_HID_HEATS : B2L_HID_HEATS_READ) && provider != NULL; i++) {
		if (i == B2L_HID_HEATS_NAND && nand == 0) {
			continue;
		}
		B2LHIDHeat *sensor = OSTypeAlloc(B2LHIDHeat);
		if (sensor == NULL) {
			continue;
		}
		sensor->fWhich = i;
		sensor->fValue = 0;
		if (!sensor->init() || !sensor->attach(provider)) {
			sensor->release();
			continue;
		}
		if (!sensor->start(provider)) {
			sensor->detach(provider);
			sensor->release();
			continue;
		}
		__atomic_store_n(&gB2LHeats[i], sensor, __ATOMIC_RELEASE);     /* for as long as the phone runs */
	}
}
