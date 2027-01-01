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
 * (degrees a second), 0x0A the magnetometer (uT); the barometer from the sensor page, 0x20/0x31 (kPa). Nothing is sent before a
 * client sets "ReportInterval" (microseconds; 0 stops it), and the hub does not run the sensor either. Light
 * (0xFF00/4, lux) is read without asking, as on an iPhone. Since round 149 it is given (the readings of boot 157, by day,
 * were what was missing): the brightness follows it. backboardd is who reads it, so it goes until the next boot when
 * backboardd ends within two minutes of getting it, or twice within one.
 *
 * Proximity (0xFF00/8; round 144) is asked for otherwise: backboardd writes "DetectionMode" (read in iOS 27.2.1's own:
 * 0 off, 1 passive, 2 active, 3 pocket, 4 monitoring, 5 passive pocket; 2 is what a call and an app that watches the
 * sensor come to). This sensor is a lamp and has one way of working: it is lit at 2 and dark at every other. Should
 * backboardd end soon after it was given the service, right after it asked for the lamp, or right after an event of it, the
 * service goes until the next boot, as the brightness does (B2LBacklight.h): without backboardd there is no interface.
 *
 * Since round 171 the light has its colour too, for True Tone (b2l_light_colour.h; boot-arg b2l_true_tone=0: lux and the hub's
 * temperature alone, as before, and no True Tone in Settings).
 *
 * The accelerometer has a second wish of iOS's (round 179): backboardd writes "Shake", a dictionary of thresholds in g, while an app is on
 * the screen. Apple's sensor then tells of a jolt even with nobody listening; backboardd passes it to the app, and only then does UIKit ask for
 * the readings and look whether the phone is being shaken (shake to undo, and the motion events of UIResponder). Until
 * round 179 the wish was taken and nothing came of it. The hub runs this sensor anyway while the display is lit, so it costs nothing.
 *
 * The steps (0xFF0C/1; round 159) are not a reading but a message of Apple's motion coprocessor, made by the hub's driver
 * (bsd/dev/ssp/b2l_steps.h). locationd looks for the service by this page and usage and listens without asking for an
 * interval. It also tries to open it as a device, to send the coprocessor its settings: there is none, and it goes on as
 * it does on a phone whose coprocessor does not answer yet.
 *
 * SPDX-License-Identifier: MIT-0
 */
#include "IOHIDEventTypes.h"
#include "b2l_light_colour.h"

extern "C" void b2l_hid_sensors_publish(uint32_t mask);
extern "C" void b2l_hid_sensor(int sensor, uint64_t time, const int32_t v[3]);
extern "C" void b2l_hid_steps(uint64_t time, const uint8_t *message, uint32_t bytes);
extern "C" void b2l_shub_interval(int sensor, uint32_t interval_us);
extern "C" void b2l_shub_shake(int on);

#define B2L_HID_SENSORS 7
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
	{ "step counter", 0xFF0C, 0x01, kIOHIDEventTypeVendorDefined, 2560000 },
};

class B2LHIDSensor : public IOHIDEventService {
	OSDeclareDefaultStructors(B2LHIDSensor);
public:
	virtual bool start(IOService *provider) APPLE_KEXT_OVERRIDE;
	virtual void free(void) APPLE_KEXT_OVERRIDE;
	virtual IOReturn setProperties(OSObject *properties) APPLE_KEXT_OVERRIDE;
	virtual IOHIDEvent *copyEvent(IOHIDEventType type, IOHIDEvent *matching = 0, IOOptionBits options = 0) APPLE_KEXT_OVERRIDE;
	virtual IOHIDEvent *copyMatchingEvent(OSDictionary *matching) APPLE_KEXT_OVERRIDE;
	void value(uint64_t time, const int32_t v[3]);
	void message(uint64_t time, const uint8_t *data, uint32_t bytes);
	void detect(uint32_t mode);
	int fKind;                      /* set before start() */
protected:
	virtual UInt32 getPrimaryUsagePage() APPLE_KEXT_OVERRIDE { return b2l_hid_sensor_kinds[fKind].page; }
	virtual UInt32 getPrimaryUsage() APPLE_KEXT_OVERRIDE { return b2l_hid_sensor_kinds[fKind].usage; }
	virtual UInt32 getProductID() APPLE_KEXT_OVERRIDE { return 3 + (UInt32)fKind; }
	virtual UInt32 getReportInterval() APPLE_KEXT_OVERRIDE { return b2l_hid_sensor_kinds[fKind].interval_us; }
private:
	void send(IOHIDEvent *event);
	IOLock *fLastLock;
	IOHIDEvent *fLast;              /* the last event sent, for a client that asks rather than listens */
	uint32_t fInterval, fSent, fLogged, fMode;
	bool fAnswers;                  /* round 176: copyMatchingEvent has an answer */
	bool fColour;                   /* the light sensor: iOS is given the light's colour */
	struct b2l_light_colour fLight;
};
OSDefineMetaClassAndStructors(B2LHIDSensor, IOHIDEventService);

static B2LHIDSensor *gB2LSensors[B2L_HID_SENSORS];
#define B2L_HID_ACCELEROMETER   0
#define B2L_HID_LIGHT           4
#define B2L_HID_PROXIMITY       5
#define B2L_HID_STEPS           6
#define B2L_HID_DETECT_ACTIVE   2
/* when the service was given, the lamp last asked for and an event last sent, for b2l_hid_sensors_backboardd_ended(); 0: never */
static uint64_t gB2LProximityGiven, gB2LProximityLit, gB2LProximitySent;
static uint64_t gB2LLightGiven, gB2LBackboarddEnded;    /* round 149: and the light sensor's; backboardd's last end */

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
	if (b2l_hid_sensor_kinds[fKind].type == kIOHIDEventTypeAmbientLightSensor) {
		int wanted = 1;
		PE_parse_boot_argn("b2l_true_tone", &wanted, sizeof(wanted));
		fColour = wanted != 0;
		if (fColour) {
			setProperty("crgb", 1ULL, 32);
		}
		/*
		 * Round 176 (after Scion's ea89663ec9, SweetHIDSensors.cpp, MIT-0): what CoreBrightness asks this service for, and did
		 * not find in any start. b2l_light_keys: 0 nothing of it; 1 (and without it) where the sensor is, and the last reading to
		 * whoever asks for it rather than waits (copyMatchingEvent), which is what iOS does when the display comes on; 2 also
		 * what kind of sensor: that one is not for a sensor that tells the light's colour (crgb), so not by itself.
		 */
		int keys = 1;
		PE_parse_boot_argn("b2l_light_keys", &keys, sizeof(keys));
		fAnswers = keys != 0;
		if (keys != 0) {
			setProperty("HIDServiceSupport", kOSBooleanTrue);
			setProperty("Placement", 1ULL, 32);
			setProperty("Orientation", 1ULL, 32);
			setProperty("SensorLocation", 0x101ULL, 32);
		}
		if (keys == 2) {
			setProperty("ALSSensorType", 8ULL, 32);
			setProperty("ALSFastIntegrationTime", 100000ULL, 32);
			setProperty("ALSSuperFastIntegrationTime", 99000ULL, 32);
			setProperty("ALSSlowIntegrationTime", 250000ULL, 32);
			setProperty("SensorPropertySupported", 1ULL, 32);
		}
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

/* backboardd's wish for the proximity sensor */
void
B2LHIDSensor::detect(uint32_t mode)
{
	if (mode == fMode) {
		return;
	}
	if (fLogged++ < 24) {
		IOLog("B2L HID: proximity: mode %u asked (%u before): %s; %u events so far\n", mode, fMode, mode == B2L_HID_DETECT_ACTIVE ? "lit" : "dark",
		    fSent);
	}
	fMode = mode;
	if (mode == B2L_HID_DETECT_ACTIVE) {
		__atomic_store_n(&gB2LProximityLit, mach_absolute_time(), __ATOMIC_RELAXED);
	}
	b2l_shub_interval(fKind, mode == B2L_HID_DETECT_ACTIVE ? b2l_hid_sensor_kinds[fKind].interval_us : 0);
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
		if (fKind != B2L_HID_PROXIMITY) {
			b2l_shub_interval(fKind, us);
		}
	}
	if (fKind == B2L_HID_ACCELEROMETER) {
		OSDictionary *shake = OSDynamicCast(OSDictionary, dict->getObject("Shake"));
		if (shake != NULL) {
			/* 1.9 g for each axis, or 0 for none: whether, not how much, for backboardd measures the jolt again for each app */
			static const char *const axes[3] = { "ThresholdX", "ThresholdY", "ThresholdZ" };
			bool on = false;
			for (unsigned i = 0; i < 3; i++) {
				OSNumber *g = OSDynamicCast(OSNumber, shake->getObject(axes[i]));
				on = on || (g != NULL && g->unsigned32BitValue() != 0);
			}
			b2l_shub_shake(on);
		}
	}
	if (fKind == B2L_HID_PROXIMITY) {
		OSNumber *mode = OSDynamicCast(OSNumber, dict->getObject("DetectionMode"));
		if (mode != NULL) {
			detect(mode->unsigned32BitValue());
		}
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

/* The same for whoever describes the event it wants (IOHIDServiceClientCopyMatchingEvent). */
IOHIDEvent *
B2LHIDSensor::copyMatchingEvent(OSDictionary *matching)
{
	const IOHIDEventType type = b2l_hid_sensor_kinds[fKind].type;
	OSNumber *const wanted = matching != NULL ? OSDynamicCast(OSNumber, matching->getObject("EventType")) : NULL;

	if (!fAnswers || (wanted != NULL && wanted->unsigned32BitValue() != (uint32_t)type)) {
		return NULL;
	}
	return copyEvent(type);
}

/* the hub's thread: an event, which this lets go of */
void
B2LHIDSensor::send(IOHIDEvent *event)
{
	IOHIDEvent *old;

	event->retain();
	IOLockLock(fLastLock);
	old = fLast;
	fLast = event;
	IOLockUnlock(fLastLock);
	OSSafeReleaseNULL(old);
	dispatchEvent(event);
	event->release();
}

/* the hub's thread: one message of the coprocessor's */
void
B2LHIDSensor::message(uint64_t time, const uint8_t *data, uint32_t bytes)
{
	IOHIDEvent *event = IOHIDEvent::vendorDefinedEvent(time, b2l_hid_sensor_kinds[fKind].page, b2l_hid_sensor_kinds[fKind].usage, 0,
	    const_cast<UInt8 *>(data), bytes);

	if (event == NULL) {
		return;
	}
	if (fSent++ == 0) {
		IOLog("B2L HID: %s's first message (%u bytes; %u clients)\n", b2l_hid_sensor_kinds[fKind].name, bytes, _clients ? _clients->getCount() : 0);
	}
	send(event);
}

/* the hub's thread: one reading */
void
B2LHIDSensor::value(uint64_t time, const int32_t v[3])
{
	IOHIDEvent *event = NULL;

	switch (b2l_hid_sensor_kinds[fKind].type) {
	case kIOHIDEventTypeAccelerometer:
		/* with nobody listening it is a jolt, and says so: CoreMotion leaves those alone */
		event = IOHIDEvent::accelerometerEvent(time, (IOFixed)v[0], (IOFixed)v[1], (IOFixed)v[2],
		    fInterval != 0 ? kIOHIDMotionTypeNormal : kIOHIDMotionTypeShake);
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
			if (fColour) {
				static const IOHIDEventField part[3] = { kIOHIDEventFieldAmbientLightColorComponent0,
				    kIOHIDEventFieldAmbientLightColorComponent1, kIOHIDEventFieldAmbientLightColorComponent2 };
				int64_t xyz[3];
				const int32_t kelvin = b2l_light_xyz(&fLight, v[0], v[1], xyz);
				event->setIntegerValue(kIOHIDEventFieldAmbientLightColorSpace, 1);
				for (unsigned i = 0; i < 3; i++) {      /* in the sun they are more than sixteen bits hold */
					if (v[0] < 20000) {
						event->setFixedValue(part[i], (IOFixed)xyz[i]);
					} else {
						event->setIntegerValue(part[i], (SInt32)(xyz[i] >> 16));
					}
				}
				event->setIntegerValue(kIOHIDEventFieldAmbientLightSensorColorTemperature, (SInt32)kelvin);
			} else if (v[1] != 0) {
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
	if (fKind == B2L_HID_PROXIMITY) {
		__atomic_store_n(&gB2LProximitySent, mach_absolute_time(), __ATOMIC_RELAXED);
	}
	send(event);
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
		if (i == B2L_HID_PROXIMITY) {
			__atomic_store_n(&gB2LProximityGiven, mach_absolute_time(), __ATOMIC_RELAXED);
		}
		if (i == B2L_HID_LIGHT) {
			__atomic_store_n(&gB2LLightGiven, mach_absolute_time(), __ATOMIC_RELAXED);
		}
		if (!sensor->start(provider)) {
			sensor->detach(provider);
			sensor->release();
			continue;
		}
		__atomic_store_n(&gB2LSensors[i], sensor, __ATOMIC_RELEASE);    /* for as long as the phone runs */
	}
}

/* less than `seconds` between the two; never happened: no */
static bool
b2lProximityJust(uint64_t then, uint64_t now, uint64_t seconds)
{
	uint64_t ns = 0;

	if (then == 0) {
		return false;
	}
	if (now > then) {                               /* an event may be sent this very moment */
		absolutetime_to_nanoseconds(now - then, &ns);
	}
	return ns < seconds * NSEC_PER_SEC;
}

/* bsd/kern/b2l_sandbox.c: backboardd ended. Its own thread, before launchd hears of it. */
extern "C" void b2l_hid_sensors_backboardd_ended(void);
extern "C" void
b2l_hid_sensors_backboardd_ended(void)
{
	const uint64_t now = mach_absolute_time(), given = __atomic_load_n(&gB2LProximityGiven, __ATOMIC_RELAXED);
	/* read before the lamp goes out below: the hub's thread then sends a last event, which this backboardd never saw */
	const bool fresh = b2lProximityJust(given, now, 120), lit = b2lProximityJust(__atomic_load_n(&gB2LProximityLit, __ATOMIC_RELAXED), now, 10),
	    told = b2lProximityJust(__atomic_load_n(&gB2LProximitySent, __ATOMIC_RELAXED), now, 10);
	/* round 149: the light sensor speaks every second, so "just heard of it" says nothing; two ends in a minute do */
	const uint64_t light = __atomic_load_n(&gB2LLightGiven, __ATOMIC_RELAXED), before = __atomic_exchange_n(&gB2LBackboarddEnded, now, __ATOMIC_RELAXED);
	B2LHIDSensor *sensor;

	if (light != 0 && (b2lProximityJust(light, now, 120) || b2lProximityJust(before, now, 60))) {
		sensor = __atomic_exchange_n(&gB2LSensors[B2L_HID_LIGHT], (B2LHIDSensor *)NULL, __ATOMIC_ACQ_REL);
		if (sensor != NULL) {
			IOLog("B2L HID: backboardd ended soon after it was given the light sensor, or twice in a minute: withdrawn for this boot, the brightness is the slider's alone\n");
			sensor->terminate();
		}
	}
	if (given == 0) {
		return;
	}
	sensor = __atomic_load_n(&gB2LSensors[B2L_HID_PROXIMITY], __ATOMIC_ACQUIRE);
	if (sensor != NULL) {
		sensor->detect(0);                      /* whoever asked is gone; the next one asks anew */
	}
	if (!fresh && !lit && !told) {
		return;
	}
	sensor = __atomic_exchange_n(&gB2LSensors[B2L_HID_PROXIMITY], (B2LHIDSensor *)NULL, __ATOMIC_ACQ_REL);
	if (sensor != NULL) {
		IOLog("B2L HID: backboardd ended right after it was given the proximity sensor (%d), asked for its lamp (%d) or heard of it (%d): withdrawn for this boot\n",
		    fresh, lit, told);
		sensor->terminate();                    /* not released: the hub's thread may be in the middle of an event */
	}
}

extern "C" void
b2l_hid_sensor(int sensor, uint64_t time, const int32_t v[3])
{
	B2LHIDSensor *service = sensor >= 0 && sensor < B2L_HID_SENSORS ? __atomic_load_n(&gB2LSensors[sensor], __ATOMIC_ACQUIRE) : NULL;

	if (service != NULL) {
		service->value(time, v);
	}
}

extern "C" void
b2l_hid_steps(uint64_t time, const uint8_t *message, uint32_t bytes)
{
	B2LHIDSensor *service = __atomic_load_n(&gB2LSensors[B2L_HID_STEPS], __ATOMIC_ACQUIRE);

	if (service != NULL) {
		service->message(time, message, bytes);
	}
}
