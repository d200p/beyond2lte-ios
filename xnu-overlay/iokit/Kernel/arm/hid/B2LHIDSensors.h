/*
 * S10 port, round 136: the phone's sensors as iOS's HID event services. Included at the end of B2LHID.cpp, whose
 * IOHIDEventService is the base class.
 *
 * After Scion-Project/xnu (branch scion/xnu-12377 at 0c97181a), iokit/Kernel/arm/hid/SweetHIDSensors.cpp, MIT-0: the
 * pages, usages and events are theirs, as are the rules below. One class here in the place of their six: a sensor is a
 * line of the table. The hub's driver (bsd/dev/b2l_shub.c) turns its samples into events' values and calls
 * b2l_hid_sensor(); it makes the services, once, when the hub has said which sensors it found, so a phone whose hub does
 * not start has no sensor that never speaks.
 *
 * iOS reads the motion sensors from built-in services of Apple's vendor page: 3 the accelerometer (g), 9 the gyroscope
 * (rad/s), 0x0A the magnetometer (uT); the barometer from the sensor page, 0x20/0x31 (kPa). Nothing is sent before a
 * client sets "ReportInterval" (microseconds; 0 stops it), and the hub does not run the sensor either. Light
 * (0xFF00/4, lux) and proximity (0xFF00/8) are read without asking, as on an iPhone; the driver does not make them by
 * itself.
 *
 * SPDX-License-Identifier: MIT-0
 */
#include "IOHIDEventTypes.h"

extern "C" void b2l_hid_sensors_publish(uint32_t mask);
extern "C" void b2l_hid_sensor(int sensor, uint64_t time, const int32_t v[3]);
extern "C" void b2l_shub_interval(int sensor, uint32_t interval_us);

#define B2L_HID_SENSORS 6
/* in the order of bsd/dev/ssp/b2l_shub_model.h's B2L_SENSOR_* */
static const struct {
	const char *name;
	uint32_t page, usage;
	IOHIDEventType type;
	uint32_t interval_us;
} b2l_hid_sensor_kinds[B2L_HID_SENSORS] = {
	{ "accelerometer", 0xFF00, 0x03, kIOHIDEventTypeAccelerometer, 20000 },
	{ "gyroscope", 0xFF00, 0x09, kIOHIDEventTypeGyro, 20000 },
	{ "magnetometer", 0xFF00, 0x0A, kIOHIDEventTypeCompass, 20000 },
	{ "barometer", 0x20, 0x31, kIOHIDEventTypeAtmosphericPressure, 200000 },
	{ "ambient light sensor", 0xFF00, 0x04, kIOHIDEventTypeAmbientLightSensor, 200000 },
	{ "proximity sensor", 0xFF00, 0x08, kIOHIDEventTypeProximity, 200000 },
};

class B2LHIDSensor : public IOHIDEventService {
	OSDeclareDefaultStructors(B2LHIDSensor);
public:
	virtual bool start(IOService *provider) APPLE_KEXT_OVERRIDE;
	virtual void free(void) APPLE_KEXT_OVERRIDE;
	virtual IOReturn setProperties(OSObject *properties) APPLE_KEXT_OVERRIDE;
	virtual IOHIDEvent *copyEvent(IOHIDEventType type, IOHIDEvent *matching = 0, IOOptionBits options = 0) APPLE_KEXT_OVERRIDE;
	void value(uint64_t time, const int32_t v[3]);
	int fKind;                      /* set before start() */
protected:
	virtual UInt32 getPrimaryUsagePage() APPLE_KEXT_OVERRIDE { return b2l_hid_sensor_kinds[fKind].page; }
	virtual UInt32 getPrimaryUsage() APPLE_KEXT_OVERRIDE { return b2l_hid_sensor_kinds[fKind].usage; }
	virtual UInt32 getProductID() APPLE_KEXT_OVERRIDE { return 3 + (UInt32)fKind; }
	virtual UInt32 getReportInterval() APPLE_KEXT_OVERRIDE { return b2l_hid_sensor_kinds[fKind].interval_us; }
private:
	IOLock *fLastLock;
	IOHIDEvent *fLast;              /* the last event sent, for a client that asks rather than listens */
	uint32_t fInterval, fSent, fLogged;
};
OSDefineMetaClassAndStructors(B2LHIDSensor, IOHIDEventService);

static B2LHIDSensor *gB2LSensors[B2L_HID_SENSORS];

bool
B2LHIDSensor::start(IOService *provider)
{
	fLastLock = IOLockAlloc();
	if (!fLastLock || !IOHIDEventService::start(provider)) {
		return false;
	}
	if (b2l_hid_sensor_kinds[fKind].type == kIOHIDEventTypeProximity) {
		setProperty("Placement", 1ULL, 32);     /* backboardd takes the one at the top */
	}
	registerService();
	IOLog("B2L HID: %s registered\n", b2l_hid_sensor_kinds[fKind].name);
	return true;
}

void
B2LHIDSensor::free(void)
{
	OSSafeReleaseNULL(fLast);
	if (fLastLock) {
		IOLockFree(fLastLock);
		fLastLock = NULL;
	}
	IOHIDEventService::free();
}

/* what the event system sets: the interval is the hub's business, everything else is taken and has no effect */
IOReturn
B2LHIDSensor::setProperties(OSObject *properties)
{
	OSDictionary *dict = OSDynamicCast(OSDictionary, properties);
	OSNumber *interval;

	if (dict == NULL) {
		return kIOReturnBadArgument;
	}
	interval = OSDynamicCast(OSNumber, dict->getObject(kIOHIDReportIntervalKey));
	if (interval != NULL) {
		const uint32_t us = interval->unsigned32BitValue();
		if ((us != 0) != (fInterval != 0) && fLogged++ < 12) {
			IOLog("B2L HID: %s's reports %s (%u us asked, %u events so far)\n", b2l_hid_sensor_kinds[fKind].name, us ? "on" : "off",
			    us, fSent);
		}
		fInterval = us;
		setProperty(kIOHIDReportIntervalKey, interval);
		b2l_shub_interval(fKind, us);
	}
	return kIOReturnSuccess;
}

IOHIDEvent *
B2LHIDSensor::copyEvent(IOHIDEventType type, IOHIDEvent *matching __unused, IOOptionBits options __unused)
{
	IOHIDEvent *event = NULL;

	if (type == b2l_hid_sensor_kinds[fKind].type && fLastLock != NULL) {
		IOLockLock(fLastLock);
		event = fLast;
		if (event != NULL) {
			event->retain();
		}
		IOLockUnlock(fLastLock);
	}
	return event;
}

/* the hub's thread: one reading */
void
B2LHIDSensor::value(uint64_t time, const int32_t v[3])
{
	IOHIDEvent *event = NULL, *old;

	switch (b2l_hid_sensor_kinds[fKind].type) {
	case kIOHIDEventTypeAccelerometer:
		event = IOHIDEvent::accelerometerEvent(time, (IOFixed)v[0], (IOFixed)v[1], (IOFixed)v[2]);
		break;
	case kIOHIDEventTypeGyro:
		event = IOHIDEvent::gyroEvent(time, (IOFixed)v[0], (IOFixed)v[1], (IOFixed)v[2]);
		break;
	case kIOHIDEventTypeCompass:
		event = IOHIDEvent::compassEvent(time, (IOFixed)v[0], (IOFixed)v[1], (IOFixed)v[2]);
		break;
	case kIOHIDEventTypeAtmosphericPressure:
		event = IOHIDEvent::atmosphericPressureEvent(time, (IOFixed)v[0], fSent);
		break;
	case kIOHIDEventTypeAmbientLightSensor:
		event = IOHIDEvent::ambientLightSensorEvent(time, (UInt32)v[0]);
		if (event != NULL) {
			event->setIntegerValue(kIOHIDEventFieldAmbientLightSensorIlluminance, (SInt32)v[0]);
			if (v[1] != 0) {
				event->setIntegerValue(kIOHIDEventFieldAmbientLightSensorColorTemperature, (SInt32)v[1]);
			}
		}
		break;
	case kIOHIDEventTypeProximity:
		event = IOHIDEvent::proximityEvent(time, (IOHIDProximityDetectionMask)v[0], 0);
		break;
	default:
		break;
	}
	if (event == NULL) {
		return;
	}
	if (fSent++ == 0) {
		IOLog("B2L HID: %s's first event (%d %d %d; %u clients)\n", b2l_hid_sensor_kinds[fKind].name, v[0], v[1], v[2],
		    _clients ? _clients->getCount() : 0);
	}
	event->retain();
	IOLockLock(fLastLock);
	old = fLast;
	fLast = event;
	IOLockUnlock(fLastLock);
	OSSafeReleaseNULL(old);
	dispatchEvent(event);
	event->release();
}

extern "C" void
b2l_hid_sensors_publish(uint32_t mask)
{
	IOService *provider = IOService::getResourceService();

	for (int i = 0; i < B2L_HID_SENSORS && provider != NULL; i++) {
		B2LHIDSensor *sensor;
		if ((mask & (1u << i)) == 0 || gB2LSensors[i] != NULL) {
			continue;
		}
		sensor = OSTypeAlloc(B2LHIDSensor);
		if (sensor == NULL) {
			continue;
		}
		sensor->fKind = i;
		if (!sensor->init()) {
			sensor->release();
			continue;
		}
		if (!sensor->attach(provider)) {
			sensor->release();
			continue;
		}
		if (!sensor->start(provider)) {
			sensor->detach(provider);
			sensor->release();
			continue;
		}
		gB2LSensors[i] = sensor;        /* for as long as the phone runs */
	}
}

extern "C" void
b2l_hid_sensor(int sensor, uint64_t time, const int32_t v[3])
{
	if (sensor >= 0 && sensor < B2L_HID_SENSORS && gB2LSensors[sensor] != NULL) {
		gB2LSensors[sensor]->value(time, v);
	}
}
