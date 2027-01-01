#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 144, beside tests/test_shub.py: the sensor hub's supply on a made-up PMIC (bsd/dev/ssp/b2l_hub_supply.h), a
sample's time and a field's strength (b2l_shub_model.h), and the sensors' HID services on a made-up IOKit
(B2LHIDSensors.h whole): the proximity sensor's lamp follows backboardd's DetectionMode and nothing else, and the service
goes when backboardd ends because of it. Each rule is then broken once: the test has to notice."""
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import subprocess, sys, tempfile
ROOT = Path(__file__).resolve().parents[1]
SUPPLY = (ROOT / "xnu-overlay/bsd/dev/ssp/b2l_hub_supply.h").read_text(encoding="utf-8")
MODEL = (ROOT / "xnu-overlay/bsd/dev/ssp/b2l_shub_model.h").read_text(encoding="utf-8")
HID = (ROOT / "xnu-overlay/iokit/Kernel/arm/hid/B2LHIDSensors.h").read_text(encoding="utf-8")
COLOUR = (ROOT / "xnu-overlay/iokit/Kernel/arm/hid/b2l_light_colour.h").read_text(encoding="utf-8")
RULES = r"""
#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include "supply.h"
#include "model.h"
static struct { uint8_t reg[256]; int writes, dead_from, calls, stuck; uint8_t enabled_at; } pmic;
static int call(void *ctx, uint8_t reg, uint8_t value, uint8_t mask, uint8_t *read)
{
	assert(ctx == &pmic && reg == 0x5a && (mask == 0) == (read != NULL));
	if (++pmic.calls >= pmic.dead_from) return -1;
	if (mask == 0) { *read = pmic.reg[reg]; return 0; }
	pmic.writes++;
	if (pmic.stuck) return 0;
	const uint8_t was = pmic.reg[reg];
	pmic.reg[reg] = (uint8_t)((was & ~mask) | (value & mask));
	if ((was & 0xc0) == 0 && (pmic.reg[reg] & 0xc0) != 0) pmic.enabled_at = pmic.reg[reg] & 0x3f;
	return 0;
}
static uint8_t was, is;
static int supply(uint8_t now, int what, int dead_from)
{
	memset(&pmic, 0, sizeof(pmic)); memset(pmic.reg, 0x77, sizeof(pmic.reg));
	pmic.reg[0x5a] = now; pmic.dead_from = dead_from;
	return b2l_hub_supply_check(call, &pmic, what, &was, &is);
}
int main(void)
{
	for (int v = 0; v < 256; v++) {
		const int answer = supply((uint8_t)v, B2L_HUB_SUPPLY_WANTED, 1000);
		assert(was == v);
		if (v & 0xc0) assert(answer == B2L_HUB_SUPPLY_ON && pmic.writes == 0 && is == v);                    /* on, at any level: not ours to change */
		else assert(answer == B2L_HUB_SUPPLY_SWITCHED && pmic.reg[0x5a] == 0xec && is == 0xec && pmic.enabled_at == 44 && pmic.writes == (v == 44 ? 1 : 2));
		for (int i = 0; i < 256; i++) assert(i == 0x5a || pmic.reg[i] == 0x77);
		assert(supply((uint8_t)v, B2L_HUB_SUPPLY_LOOK, 1000) == (v & 0xc0 ? B2L_HUB_SUPPLY_ON : B2L_HUB_SUPPLY_OFF) && pmic.writes == 0);
		/* off again: the mode alone, and nothing written when it is off already */
		assert(supply((uint8_t)v, B2L_HUB_SUPPLY_BACK, 1000) == B2L_HUB_SUPPLY_OFF && was == v && is == (v & 0x3f) && pmic.reg[0x5a] == (v & 0x3f) && pmic.writes == (v & 0xc0 ? 1 : 0));
	}
	/* the PMIC gone from the start: nothing is known; gone later: it was off, and is not to be counted on */
	assert(supply(0x10, B2L_HUB_SUPPLY_WANTED, 1) == B2L_HUB_SUPPLY_FAILED && pmic.writes == 0 && supply(0x10, B2L_HUB_SUPPLY_LOOK, 1) == B2L_HUB_SUPPLY_FAILED);
	for (int dead = 2; dead < 6; dead++) assert(supply(0x10, B2L_HUB_SUPPLY_WANTED, dead) == B2L_HUB_SUPPLY_REFUSED && was == 0x10);
	assert(supply(0x10, B2L_HUB_SUPPLY_WANTED, 2) == B2L_HUB_SUPPLY_REFUSED && pmic.writes == 0);
	assert(supply(0xec, B2L_HUB_SUPPLY_BACK, 1) == B2L_HUB_SUPPLY_FAILED && supply(0xec, B2L_HUB_SUPPLY_BACK, 2) == B2L_HUB_SUPPLY_REFUSED && supply(0xec, B2L_HUB_SUPPLY_BACK, 3) == B2L_HUB_SUPPLY_REFUSED);
	memset(&pmic, 0, sizeof(pmic)); pmic.dead_from = 1000; pmic.stuck = 1;                                 /* it says yes and does nothing: not switched on */
	pmic.reg[0x5a] = 0x10;
	assert(b2l_hub_supply_check(call, &pmic, B2L_HUB_SUPPLY_WANTED, &was, &is) == B2L_HUB_SUPPLY_REFUSED && pmic.writes == 1);
	pmic.reg[0x5a] = 44; pmic.writes = 0;
	assert(b2l_hub_supply_check(call, &pmic, B2L_HUB_SUPPLY_WANTED, &was, &is) == B2L_HUB_SUPPLY_REFUSED && pmic.writes == 1 && is == 44);
	pmic.reg[0x5a] = 0xec; pmic.writes = 0;
	assert(b2l_hub_supply_check(call, &pmic, B2L_HUB_SUPPLY_BACK, &was, &is) == B2L_HUB_SUPPLY_REFUSED && pmic.writes == 1 && is == 0xec);
	assert(700 + 25 * B2L_HUB_LDO_1V8 == 1800);

	const uint64_t s = 1000000000ull;
	assert(b2l_shub_taken(10 * s, 10 * s - 4000000, 9 * s) == 10 * s - 4000000);                    /* the hub's */
	assert(b2l_shub_taken(10 * s, 10 * s, 9 * s) == 10 * s);
	assert(b2l_shub_taken(10 * s, 10 * s + 1, 9 * s) == 10 * s);                                    /* of the future */
	assert(b2l_shub_taken(10 * s, 9 * s, 8 * s) == 10 * s && b2l_shub_taken(10 * s, 0, 0) == 10 * s);       /* too old, none */
	assert(b2l_shub_taken(10 * s, 10 * s - 4000000, 10 * s - 4000000) == 10 * s);                   /* not after the one before */
	const int32_t a[3] = { 3 * 65536, -4 * 65536, 0 }, b[3] = { 25 * 65536, -20 * 65536, -33 * 65536 }, c[3] = { 0, 0, 0 },
	    most[3] = { 2147483647, (-2147483647 - 1), 2147483647 };
	assert(b2l_shub_strength(a) == 5 && b2l_shub_strength(b) == 46 && b2l_shub_strength(c) == 0 && b2l_shub_strength(most) <= 57000);
	/* the lamp: only for who asked, at its own pace, lit or dark; the light sensor never in the dark */
	assert(b2l_shub_period(B2L_SENSOR_PROXIMITY, 0, 0x3f, false) == 0 && b2l_shub_period(B2L_SENSOR_PROXIMITY, 0, 0x3f, true) == 0);
	assert(b2l_shub_period(B2L_SENSOR_PROXIMITY, 200000, 0x3f, true) == 200 && b2l_shub_period(B2L_SENSOR_PROXIMITY, 1, 0x3f, false) == 200);
	assert(b2l_shub_period(B2L_SENSOR_PROXIMITY, 200000, 0x1f, false) == 0);
	assert(b2l_shub_period(B2L_SENSOR_LIGHT, 0, 0x3f, true) == 0 && b2l_shub_period(B2L_SENSOR_LIGHT, 0, B2L_SENSORS_DEFAULT, false) == 100 && b2l_shub_period(B2L_SENSOR_LIGHT, 99000, 0x7f, false) == 100);
	assert(b2l_shub_period(B2L_SENSOR_LIGHT, 0, 0x2f, false) == 0);
	assert(B2L_SENSORS_DEFAULT == 0x7f && B2L_SENSORS_MOTION == 0xf);
	/* the steps are counted in a pocket too, and make the thread look no more often */
	assert(b2l_shub_period(B2L_SENSOR_STEPS, 0, 0x7f, true) == 200 && b2l_shub_period(B2L_SENSOR_STEPS, 1000, 0x7f, false) == 200 && b2l_shub_period(B2L_SENSOR_STEPS, 1000, 0x3f, false) == 0);
	{ uint32_t p[B2L_SENSORS] = { 0 }; p[B2L_SENSOR_STEPS] = 200; assert(b2l_shub_look_ms(p, false) == B2L_SHUB_IDLE_MS && b2l_shub_look_ms(p, true) == B2L_SHUB_IDLE_MS); p[0] = 60; assert(b2l_shub_look_ms(p, false) == 15 && b2l_shub_look_ms(p, true) == 30);
	  p[0] = 200; assert(b2l_shub_look_ms(p, false) == 25 && b2l_shub_look_ms(p, true) == 100); p[0] = 1000; assert(b2l_shub_look_ms(p, true) == 100); p[0] = 5; assert(b2l_shub_look_ms(p, true) == 3); }
	/* round 149, the panel's own light: in a dim room the lowest of 1.6 s; by day the last; dark at once. Round 172: more than the panel can add counts at once */
	struct b2l_lux l = { { 0 }, 0, 0, 0 };
	uint64_t ms = 5000;
	const uint32_t dim[] = { 9, 4, 11, 5, 12, 10 }, still[] = { 9, 4, 4, 4, 4, 4 };
	for (unsigned i = 0; i < 6; i++) assert(b2l_lux_outside(&l, dim[i], ms += 100) == still[i]);
	for (unsigned i = 0; i < 16; i++) assert(b2l_lux_outside(&l, 28, ms += 100) == (i < 11 ? 4 : i < 13 ? 5 : i < 15 ? 10 : 28));
	assert(b2l_lux_outside(&l, 20, ms += 100) == 20 && b2l_lux_outside(&l, 44, ms += 100) == 20 && b2l_lux_outside(&l, 45, ms += 100) == 45);
	assert(b2l_lux_outside(&l, 44, ms += 100) == 44 && b2l_lux_outside(&l, 300, ms += 100) == 300 && b2l_lux_outside(&l, 290, ms += 100) == 290);
	assert(b2l_lux_outside(&l, 711, ms += 100) == 711 && b2l_lux_outside(&l, 3, ms += 100) == 3 && b2l_lux_outside(&l, 700, ms += 100) == 700);
	assert(b2l_lux_outside(&l, 250, ms += 60000) == 250 && b2l_lux_outside(&l, 0, ms += 60000) == 0);      /* the screen was dark between */
	return 0;
}
"""
SERVICE = r"""
#include <cassert>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
typedef uint32_t UInt32; typedef int32_t SInt32, IOFixed; typedef int IOReturn; typedef unsigned IOOptionBits, IOHIDEventType, IOHIDProximityDetectionMask;
#define APPLE_KEXT_OVERRIDE override
#undef __unused
#define __unused __attribute__((unused))
#define NSEC_PER_SEC 1000000000ull
enum { kIOReturnSuccess, kIOReturnBadArgument };
#define kIOHIDReportIntervalKey "ReportInterval"
struct OSObject { int refs = 1; static void *operator new(size_t n) { return calloc(1, n); } static void operator delete(void *p) { ::free(p); } virtual ~OSObject() {} void retain() { refs++; } void release() { if (--refs == 0) { free(); } } virtual bool init() { return true; } virtual void free() { delete this; } };
struct OSNumber : OSObject { uint32_t v = 0; uint32_t unsigned32BitValue() { return v; } };
struct OSArray : OSObject { unsigned getCount() { return 1; } };
struct OSDictionary : OSObject { const char *key[2] = { "", "" }; OSNumber n[2]; OSDictionary *in = nullptr; OSObject *getObject(const char *k) { return in && !strcmp(k, "Shake") ? (OSObject *)in : !strcmp(k, key[0]) ? &n[0] : !strcmp(k, key[1]) ? &n[1] : nullptr; } };
#define OSDynamicCast(type, x) dynamic_cast<type *>((OSObject *)(x))
#define OSSafeReleaseNULL(x) do { if (x) (x)->release(); (x) = nullptr; } while (0)
#define OSDeclareDefaultStructors(c) public: c() = default
#define OSDefineMetaClassAndStructors(c, base)
#define OSTypeAlloc(c) new c()          /* zeroed, as the kernel's */
struct IOLock {}; static IOLock *IOLockAlloc() { static IOLock l; return &l; } static void IOLockFree(IOLock *) {} static void IOLockLock(IOLock *) {} static void IOLockUnlock(IOLock *) {}
static char said[8192];
static void IOLog(const char *f, ...) { va_list a; va_start(a, f); const size_t n = strlen(said); vsnprintf(said + n, sizeof(said) - n, f, a); va_end(a); }
static uint64_t now = 1000 * NSEC_PER_SEC; static unsigned coloured;
static uint64_t mach_absolute_time() { return now; }
static void absolutetime_to_nanoseconds(uint64_t a, uint64_t *b) { *b = a; }
struct IOHIDEvent;
static OSObject really; static OSObject *const kOSBooleanTrue = &really; static unsigned told;
struct IOService : OSObject { int attached = 0; static IOService *getResourceService() { static IOService s; return &s; } bool attach(IOService *) { attached = 1; return true; } void detach(IOService *) { attached = 0; } virtual bool start(IOService *) { return true; }
	void setProperty(const char *k, uint64_t w, unsigned) { if (!strcmp(k, "crgb") && w == 1) coloured++; if (!strcmp(k, "SensorLocation") && w == 0x101) told |= 2; if (!strcmp(k, "ALSSensorType")) told |= 4; } void setProperty(const char *k, OSObject *o) { if (o == kOSBooleanTrue && !strcmp(k, "HIDServiceSupport")) told |= 1; } void registerService() {} int ended = 0; void terminate() { ended++; } virtual IOReturn setProperties(OSObject *) { return 0; } };
static int sent[16]; static int32_t last[16];
struct IOHIDEventService : IOService { OSArray *_clients = nullptr; void dispatchEvent(IOHIDEvent *); virtual UInt32 getPrimaryUsagePage() = 0; virtual UInt32 getPrimaryUsage() = 0; virtual UInt32 getProductID() = 0; virtual UInt32 getReportInterval() = 0;
	virtual IOHIDEvent *copyEvent(IOHIDEventType, IOHIDEvent *, IOOptionBits) = 0; virtual IOHIDEvent *copyMatchingEvent(OSDictionary *) = 0; };
enum { kIOHIDEventTypeAccelerometer = 1, kIOHIDEventTypeGyro, kIOHIDEventTypeCompass, kIOHIDEventTypeAtmosphericPressure, kIOHIDEventTypeAmbientLightSensor, kIOHIDEventTypeProximity, kIOHIDEventTypeVendorDefined };
typedef uint8_t UInt8;
typedef int IOHIDEventField;
enum { kIOHIDEventFieldAmbientLightSensorIlluminance, kIOHIDEventFieldAmbientLightSensorColorTemperature, kIOHIDEventFieldAmbientLightColorSpace,
	kIOHIDEventFieldAmbientLightColorComponent0, kIOHIDEventFieldAmbientLightColorComponent1, kIOHIDEventFieldAmbientLightColorComponent2 };
static double field[6]; static bool field_set[6]; static int true_tone = -1, light_keys = -1;
static bool PE_parse_boot_argn(const char *n, void *to, int) { if (!strcmp(n, "b2l_light_keys") && light_keys >= 0) { memcpy(to, &light_keys, 4); return true; } if (strcmp(n, "b2l_true_tone") || true_tone < 0) return false; memcpy(to, &true_tone, 4); return true; }
enum { kIOHIDMotionTypeNormal, kIOHIDMotionTypeShake }; static int motion = -1;
struct IOHIDEvent : OSObject { int type; int32_t v; static IOHIDEvent *of(int t, int32_t v) { IOHIDEvent *e = new IOHIDEvent; e->type = t; e->v = v; return e; }
	static IOHIDEvent *accelerometerEvent(uint64_t, IOFixed x, IOFixed, IOFixed, int kind) { motion = kind; return of(1, x); } static IOHIDEvent *gyroEvent(uint64_t, IOFixed x, IOFixed, IOFixed) { return of(2, x); }
	static IOHIDEvent *compassEvent(uint64_t, IOFixed x, IOFixed, IOFixed) { return of(3, x); } static IOHIDEvent *atmosphericPressureEvent(uint64_t, IOFixed x, uint32_t) { return of(4, x); }
	static IOHIDEvent *ambientLightSensorEvent(uint64_t, UInt32 x) { return of(5, (int32_t)x); } static IOHIDEvent *proximityEvent(uint64_t, unsigned x, int) { return of(6, (int32_t)x); }
	static IOHIDEvent *vendorDefinedEvent(uint64_t t, UInt32 page, UInt32 usage, UInt32 version, UInt8 *d, UInt32 n) { return t == 77 && page == 0xFF0C && usage == 1 && version == 0 ? of(7, (int32_t)(n * 256 + d[0])) : nullptr; }
	void setIntegerValue(int f, SInt32 w) { field[f] = w; field_set[f] = true; } void setFixedValue(int f, IOFixed w) { field[f] = w / 65536.0; field_set[f] = true; } };
void IOHIDEventService::dispatchEvent(IOHIDEvent *e) { sent[e->type]++; last[e->type] = e->v; }
#include "sensors.h"
static uint32_t asked[7]; static int asks;
static bool last_word;
extern "C" void b2l_shub_interval(int sensor, uint32_t us) { asked[sensor] = us; asks++; const int32_t none[3] = { 0, 0, 0 }; if (last_word && us == 0) b2l_hid_sensor(sensor, 1, none); }
static int shaking = -1; extern "C" void b2l_shub_shake(int on) { shaking = on; }
static void shake(int sensor, const char *axis, uint32_t g) { OSDictionary in, d; in.key[0] = axis; in.n[0].v = g; in.key[1] = "ThresholdPeriod"; in.n[1].v = 1; d.in = &in; assert(gB2LSensors[sensor]->setProperties(&d) == kIOReturnSuccess); }
static void set(int sensor, const char *key, uint32_t v, const char *other = "", uint32_t w = 0)
{ OSDictionary d; d.key[0] = key; d.n[0].v = v; d.key[1] = other; d.n[1].v = w; assert(gB2LSensors[sensor]->setProperties(&d) == kIOReturnSuccess); }
static void anew() { for (auto &s : gB2LSensors) s = nullptr; memset(asked, 0, sizeof(asked)); gB2LProximityGiven = gB2LProximityLit = gB2LProximitySent = gB2LLightGiven = gB2LBackboarddEnded = 0; asks = 0; said[0] = 0; }
int main()
{
	const int32_t near[3] = { 0x40, 0, 0 };
	b2l_hid_sensors_backboardd_ended();                     /* before there is any service */
	b2l_hid_sensor(5, 1, near);
	assert(asks == 0 && sent[6] == 0);
	b2l_hid_sensors_publish(0x2f);
	assert(gB2LSensors[0] && gB2LSensors[3] && !gB2LSensors[4] && gB2LSensors[5]);
	/* an interval is not a wish for the lamp; the motion sensors' is */
	set(5, "ReportInterval", 100000); assert(asked[5] == 0);
	/* round 179: "Shake" is asked of the accelerometer alone; on for a threshold on any axis, off for none; what comes of it is a jolt */
	shake(1, "ThresholdX", 1); assert(shaking == -1); set(0, "ReportInterval", 0); assert(shaking == -1);
	shake(0, "ThresholdX", 1); assert(shaking == 1 && asked[0] == 0); shake(0, "ThresholdX", 0); assert(shaking == 0);
	shake(0, "ThresholdZ", 1); assert(shaking == 1); b2l_hid_sensor(0, 1, near); assert(motion == kIOHIDMotionTypeShake);
	set(0, "ReportInterval", 10000); assert(asked[0] == 10000 && shaking == 1); b2l_hid_sensor(0, 1, near); assert(motion == kIOHIDMotionTypeNormal);
	set(0, "DetectionMode", 2); assert(asked[0] == 10000);
	const uint32_t others[] = { 1, 3, 4, 5, 0, 9 };
	for (uint32_t mode : others) { set(5, "DetectionMode", mode); assert(asked[5] == 0); }
	set(5, "ScreenUnlocked", 1, "DetectionMode", 2); assert(asked[5] == 200000);
	const int then = asks; set(5, "DetectionMode", 2); set(5, "ScreenUnlocked", 0); assert(asks == then && asked[5] == 200000);
	b2l_hid_sensor(5, 1, near); assert(sent[6] == 1 && last[6] == 0x40);
	set(5, "DetectionMode", 4); assert(asked[5] == 0);
	/* backboardd ends for a reason of its own, in the middle of a call: the lamp goes out, the service stays, the next one can ask */
	set(5, "DetectionMode", 2);
	now += 500 * NSEC_PER_SEC;
	b2l_hid_sensors_backboardd_ended();
	assert(asked[5] == 0 && gB2LSensors[5] != nullptr && !strstr(said, "withdrawn"));
	set(5, "DetectionMode", 2); assert(asked[5] == 200000);
	/* right after the lamp was asked for: the service goes, the other sensors stay */
	now += 5 * NSEC_PER_SEC;
	B2LHIDSensor *gone = gB2LSensors[5];
	b2l_hid_sensors_backboardd_ended();
	assert(asked[5] == 0 && gB2LSensors[5] == nullptr && gone->ended == 1 && gone->refs >= 1 && strstr(said, "withdrawn") && gB2LSensors[0] && gB2LSensors[0]->ended == 0);
	b2l_hid_sensor(5, 1, near); assert(sent[6] == 1);
	b2l_hid_sensors_backboardd_ended(); assert(gone->ended == 1);
	/* right after an event of it, though the lamp has long been asked for: the second time the ear came near */
	anew(); b2l_hid_sensors_publish(0x21); now += 500 * NSEC_PER_SEC; set(5, "DetectionMode", 2);
	now += 60 * NSEC_PER_SEC; b2l_hid_sensor(5, 1, near); now += 11 * NSEC_PER_SEC;
	b2l_hid_sensors_backboardd_ended(); assert(gB2LSensors[5] != nullptr && !strstr(said, "withdrawn"));
	set(5, "DetectionMode", 2); now += 60 * NSEC_PER_SEC; b2l_hid_sensor(0, 1, near); now += NSEC_PER_SEC;          /* another sensor's event says nothing of it */
	b2l_hid_sensors_backboardd_ended(); assert(gB2LSensors[5] != nullptr);
	set(5, "DetectionMode", 2); now += 60 * NSEC_PER_SEC; b2l_hid_sensor(5, 1, near); now += 9 * NSEC_PER_SEC;
	b2l_hid_sensors_backboardd_ended(); assert(asked[5] == 0 && gB2LSensors[5] == nullptr && gB2LSensors[0] != nullptr && strstr(said, "withdrawn"));
	/* the lamp's last word, sent because backboardd is gone, is not held against it: made here in the same moment */
	anew(); b2l_hid_sensors_publish(0x20); now += 500 * NSEC_PER_SEC; set(5, "DetectionMode", 2); now += 60 * NSEC_PER_SEC; last_word = true;
	b2l_hid_sensors_backboardd_ended(); last_word = false; assert(gB2LSensors[5] != nullptr && last[6] == 0 && gB2LProximitySent == now);
	/* soon after it was given */
	anew(); b2l_hid_sensors_publish(0x20); now += 60 * NSEC_PER_SEC; b2l_hid_sensors_backboardd_ended(); assert(gB2LSensors[5] == nullptr);
	anew(); b2l_hid_sensors_publish(0x20); now += 121 * NSEC_PER_SEC; b2l_hid_sensors_backboardd_ended(); assert(gB2LSensors[5] != nullptr);
	/* round 149, the light sensor: soon after it was given, or twice within a minute; the others stay */
	anew(); b2l_hid_sensors_publish(0x3f); now += 119 * NSEC_PER_SEC; gone = gB2LSensors[4]; b2l_hid_sensors_backboardd_ended();
	assert(gB2LSensors[4] == nullptr && gone->ended == 1 && gB2LSensors[0] && strstr(said, "light sensor")); b2l_hid_sensor(4, 1, near); assert(sent[5] == 0);
	anew(); b2l_hid_sensors_publish(0x3f); b2l_hid_sensor(4, 1, near); assert(sent[5] == 1 && last[5] == 0x40);
	now += 121 * NSEC_PER_SEC; b2l_hid_sensors_backboardd_ended(); assert(gB2LSensors[4] != nullptr);
	now += 61 * NSEC_PER_SEC; b2l_hid_sensors_backboardd_ended(); assert(gB2LSensors[4] != nullptr);
	now += 59 * NSEC_PER_SEC; b2l_hid_sensors_backboardd_ended(); assert(gB2LSensors[4] == nullptr && gB2LSensors[5] != nullptr);
	/* round 171: the light's colour, for True Tone; and none of it where it is not wanted */
	for (true_tone = 1; true_tone >= 0; true_tone--) {
		const int32_t lamp[3] = { 300, 2856, 0 }, noon[3] = { 90000, 5503, 0 }, dim[3] = { 9, 7000, 0 };
		anew(); coloured = 0; b2l_hid_sensors_publish(0x1f); assert(coloured == (unsigned)true_tone);
		memset(field, 0, sizeof(field)); memset(field_set, 0, sizeof(field_set));
		b2l_hid_sensor(0, 1, lamp); assert(!field_set[0]);
		b2l_hid_sensor(4, 1, lamp); assert(field[0] == 300 && field[1] == 2856 && field_set[2] == (true_tone == 1) && field_set[5] == (true_tone == 1));
		if (true_tone == 0) { b2l_hid_sensor(4, 1, dim); assert(field[1] == 7000 && !field_set[3]); continue; }
		assert(field[2] == 1 && field[4] == 300 && field[3] > 328 && field[3] < 331 && field[5] > 105 && field[5] < 108);     /* CIE A: 109.85, 100, 35.58 */
		b2l_hid_sensor(4, 1, noon); assert(field[0] == 90000 && field[4] == 90000 && field[3] > 85500 && field[3] < 87000 && field[5] > 82000 && field[5] < 84000 && field[1] == 5503);
		b2l_hid_sensor(4, 1, dim); assert(field[0] == 9 && field[4] == 9 && field[1] == 5503);        /* the last good colour */
	}
	true_tone = -1; anew(); coloured = 0; b2l_hid_sensors_publish(0x1f); assert(coloured == 1);
	/* round 176: where the light sensor is, and its last reading to who asks and does not wait; the others' answer nothing */
	for (light_keys = 2; light_keys >= -1; light_keys--) {
		anew(); told = 0; b2l_hid_sensors_publish(0x1f); assert(told == (light_keys == 2 ? 7u : light_keys == 0 ? 0u : 3u));
		OSDictionary d; d.key[0] = "EventType"; d.n[0].v = kIOHIDEventTypeAmbientLightSensor; d.key[1] = "Other";
		assert(gB2LSensors[4]->copyMatchingEvent(&d) == nullptr && gB2LSensors[4]->copyMatchingEvent(nullptr) == nullptr);      /* nothing read yet */
		b2l_hid_sensor(4, 1, near); b2l_hid_sensor(0, 1, near);
		IOHIDEvent *e = gB2LSensors[4]->copyMatchingEvent(&d), *any = gB2LSensors[4]->copyMatchingEvent(nullptr);
		assert((e != nullptr) == (light_keys != 0) && e == any && gB2LSensors[0]->copyMatchingEvent(nullptr) == nullptr);
		if (e) { assert(e->v == 0x40 && e->refs == 3); e->release(); e->release(); }
		d.n[0].v = kIOHIDEventTypeProximity; assert(gB2LSensors[4]->copyMatchingEvent(&d) == nullptr);
	}
	light_keys = -1;
	/* round 159, the steps: a message goes out as it is, and is there for who asks later */
	const uint8_t steps[64] = { 4 };
	anew(); b2l_hid_sensors_publish(0x3f); b2l_hid_steps(77, steps, 64); assert(sent[7] == 0);
	anew(); b2l_hid_sensors_publish(0x40); b2l_hid_steps(77, steps, 64); assert(sent[7] == 1 && last[7] == 64 * 256 + 4 && strstr(said, "step counter's first message (64 bytes"));
	b2l_hid_steps(77, steps, 64); assert(sent[7] == 2);
	{ IOHIDEvent *e = gB2LSensors[6]->copyEvent(kIOHIDEventTypeVendorDefined); assert(e && e->refs == 2 && e->v == 64 * 256 + 4); e->release(); assert(gB2LSensors[6]->copyEvent(kIOHIDEventTypeGyro) == nullptr); }
	set(6, "ReportInterval", 2560000);                      /* it may be asked for; the driver counts anyway */
	/* without the service nothing of this happens */
	anew(); b2l_hid_sensors_publish(0x0f); b2l_hid_sensors_backboardd_ended(); assert(asks == 0 && gB2LSensors[0] && said[0]);
	return 0;
}
"""
BROKEN = [      # which text, what, with what
    ("supply", "if ((v & B2L_HUB_LDO_MODE) != 0) {", "if ((v & B2L_HUB_LDO_MODE) == B2L_HUB_LDO_MODE) {"),
    ("supply", "|| v != B2L_HUB_LDO_1V8) {", ") {"),
    ("supply", "B2L_HUB_LDO_1V8, B2L_HUB_LDO_LEVEL, NULL", "0xec, 0xff, NULL"),
    ("supply", "if (what != B2L_HUB_SUPPLY_WANTED) {", "if (what == 7) {"),
    ("supply", "#define B2L_HUB_LDO_1V8         44u", "#define B2L_HUB_LDO_1V8         45u"),
    ("model", "hub_ns > last_ns && ", ""),
    ("model", "hub_ns <= now_ns && now_ns - hub_ns <= B2L_SHUB_TAKEN_NS", "true"),
    ("model", "return ms != 0 ? B2L_SHUB_DARK_MS : 0;", "return B2L_SHUB_DARK_MS;"),
    ("model", "return (given & (1u << sensor)) != 0 ? B2L_SHUB_DARK_MS : 0;\n\tdefault", "return dark ? 0 : B2L_SHUB_DARK_MS;\n\tdefault"),
    ("model", "i != B2L_SENSOR_STEPS && period[i] != 0", "period[i] != 0"),
    ("sensors", "\tsend(event);\n}\n\n/* the hub's thread: one reading */", "\tevent->release();\n}\n\n/* the hub's thread: one reading */"),
    ("sensors", "0xFF0C, 0x01, kIOHIDEventTypeVendorDefined", "0xFF00, 0x01, kIOHIDEventTypeVendorDefined"),
    ("sensors", "\tevent->retain();\n\tIOLockLock(fLastLock);\n\told = fLast;", "\tIOLockLock(fLastLock);\n\told = fLast;"),
    ("sensors", "if (fKind != B2L_HID_PROXIMITY) {", "if (true) {"),
    ("sensors", "mode == B2L_HID_DETECT_ACTIVE ? b2l_hid", "mode != 0 ? b2l_hid"),
    ("sensors", "\t\tsensor->detect(0);", "\t\tb2l_shub_interval(5, 0);"),
    ("sensors", "!fresh && !lit && !told", "!fresh && !told"),
    ("sensors", "!fresh && !lit && !told", "!lit && !told"),
    ("sensors", "!fresh && !lit && !told", "!fresh && !lit"),
    ("sensors", "\tif (fKind == B2L_HID_PROXIMITY) {\n\t\t__atomic_store_n(&gB2LProximitySent", "\tif (true) {\n\t\t__atomic_store_n(&gB2LProximitySent"),
    ("sensors", "\tif (!fresh && !lit && !told) {", "\tif (!fresh && !lit && !b2lProximityJust(gB2LProximitySent, now, 10)) {"),
    ("sensors", "setProperty(\"crgb\", 1ULL, 32);", ";"),
    ("sensors", "if (v[0] < 20000) {", "if (true) {"),
    ("sensors", "fColour = wanted != 0;", "fColour = true;"),
    ("sensors", "kIOHIDEventFieldAmbientLightColorSpace, 1)", "kIOHIDEventFieldAmbientLightColorSpace, 0)"),
    ("sensors", "if (!fAnswers || ", "if ("),
    ("sensors", "b2l_shub_shake(on);", "b2l_shub_shake(true);"),
    ("sensors", "fInterval != 0 ? kIOHIDMotionTypeNormal : kIOHIDMotionTypeShake", "kIOHIDMotionTypeNormal"),
    ("sensors", "if (fKind == B2L_HID_ACCELEROMETER) {", "if (true) {"),
    ("sensors", "wanted->unsigned32BitValue() != (uint32_t)type", "false"),
    ("sensors", "if (keys == 2) {", "if (keys != 0) {"),
    ("supply", "if (what == B2L_HUB_SUPPLY_BACK) {", "if (what == 7) {"),
    ("supply", "call(ctx, B2L_HUB_LDO_REG, 0, B2L_HUB_LDO_MODE, NULL)", "call(ctx, B2L_HUB_LDO_REG, 0, 0xff, NULL)"),
    ("supply", "return (v & B2L_HUB_LDO_MODE) == 0 ? B2L_HUB_SUPPLY_OFF : B2L_HUB_SUPPLY_REFUSED;", "return B2L_HUB_SUPPLY_OFF;"),
    ("supply", "if (call(ctx, B2L_HUB_LDO_REG, 0, 0, &v) != 0) {\n\t\treturn B2L_HUB_SUPPLY_FAILED;", "if (call(ctx, B2L_HUB_LDO_REG, 0, 0, &v) != 0) {\n\t\treturn B2L_HUB_SUPPLY_REFUSED;"),
]
with tempfile.TemporaryDirectory() as d:
    d = Path(d)
    def tried(number):
        texts = {"supply": SUPPLY, "model": MODEL, "sensors": HID.replace('#include "IOHIDEventTypes.h"\n', "").replace('"b2l_light_colour.h"', '"colour.h"'),
                 "colour": COLOUR}
        if number >= 0:
            which, old, new = BROKEN[number]
            assert texts[which].count(old) == 1, (old, texts[which].count(old))
            texts[which] = texts[which].replace(old, new)
        folder = d / f"v{number}"
        folder.mkdir()
        for name, text in texts.items():
            (folder / f"{name}.h").write_text(text, encoding="utf-8")
        (folder / "rules.c").write_text(RULES, encoding="utf-8")
        (folder / "service.cpp").write_text(SERVICE, encoding="utf-8")
        good = []
        for cc, std, source in (("clang", "gnu11", "rules.c"), ("clang++", "gnu++17", "service.cpp")):
            exe = folder / (source + ".exe")
            subprocess.run([cc, f"-std={std}", "-O1", "-Wall", "-Wextra", "-Werror", "-Wno-unused", "-Wno-unused-parameter", "-Wno-format", "-I", str(folder),
                            "-I", str(ROOT / "xnu-overlay/bsd/dev/ssp"), str(folder / source), "-o", str(exe)], check=True)
            r = subprocess.run([str(exe)], capture_output=True, text=True, errors="replace")
            good.append(r.returncode == 0)
            if number < 0 and r.returncode:
                sys.exit(f"{source}: {r.stdout}{r.stderr}")
        return all(good)
    assert tried(-1)
    with ThreadPoolExecutor(4) as pool:
        missed = [BROKEN[i][1] for i, ok in enumerate(pool.map(tried, range(len(BROKEN)))) if ok]
    assert not missed, missed
print(f"sensors: the hub's supply, the samples' times, the proximity's lamp and its service, {len(BROKEN)} variants broken on purpose caught: PASS")
