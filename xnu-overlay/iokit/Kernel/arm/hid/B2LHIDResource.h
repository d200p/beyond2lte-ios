/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * S10 port, round 130: the HID devices user space makes (IOHIDResource).
 *
 * On an iPhone a process that has an input device the kernel cannot see makes
 * a virtual one: IOKit's IOHIDUserDeviceCreate finds the service IOHIDResource,
 * opens it, hands over a dictionary of properties with the device's HID report
 * descriptor, and from then on gives it the device's reports. CarPlay is the
 * case that matters here: the car's touch screen, knob and buttons reach the
 * phone over the network as HID reports, and iOS turns each into such a
 * device. This kernel had no IOHIDResource, so that could not even begin.
 *
 * The interface is the one of Apple's IOHIDFamily, read in its published
 * source (IOHIDFamily-2238, IOHIDResourceUserClient) and checked against what
 * iOS 27.2.1's IOKit sends; it is said here in this file's words:
 *  - the service's class is IOHIDResource; it is opened with type 0, by a
 *    process entitled com.apple.hid.manager.user-access-device (or the
 *    developer's com.apple.developer.hid.virtual.device);
 *  - method 0 makes the device: one scalar of options (bit 0: do not announce
 *    the device before method 4), and the properties as serialized text that
 *    ends in a zero byte, in the call or as memory of the caller. A dictionary
 *    with IOUserClientClass, IOClass, IOProviderClass, IOKitDebug,
 *    IOServiceDEXTEntitlements or Privileged is refused;
 *  - method 1 ends the device; method 2 is a report (one scalar: its time, 0
 *    for now), also asynchronous: then an answer goes to the caller's port;
 *    method 3 is the caller's answer to a question of the kernel (two
 *    scalars), method 4 announces the device, method 5 gives back a token (one
 *    scalar);
 *  - the client maps one piece of memory, a shared queue on which the kernel
 *    would ask the device for a report, and sets the port that says the queue
 *    has something; IOKit asserts that the mapping works;
 *  - the client's service (IOConnectGetService) is the device;
 *  - properties set on the client (IOHIDUserDeviceSetProperty) are the
 *    device's, but for the six keys above, which are passed over. (IOHIDFamily
 *    has one more, which stops the reports for a while; its name is not in the
 *    published headers and no library of iOS 27.2.1 has one like it.)
 *
 * What is different here, and why. An iPhone puts three objects under the
 * client: the device, its interface, and the driver that reads the descriptor
 * and makes events. This kernel has neither IOHIDDevice nor IOHIDInterface,
 * and nothing in iOS that takes events needs them: the event system looks for
 * services that say HIDServiceSupport and opens those. So the device made here
 * is itself the event service (the minimal IOHIDEventService of B2LHID.cpp),
 * with the properties it was made with, and b2l_hid_report.h does the driver's
 * work. A consequence: the kernel never asks such a device for a report or
 * sets one. A process that opens the device itself as an IOHIDDevice
 * (IOHIDManager) does not find one.
 *
 * Game pads are the exception (round 177, B2LHIDDevice.h): they are shown as an
 * iPhone shows them, because iOS's own plug-ins for pads read and write their
 * reports. Only for them the queue is used: a question is 24 bytes (0 the
 * pad's report is wanted, 1 here is one for it; the report's type; its id over
 * 8 bits of flags; its length; a number of 8 bytes that names the question)
 * and then the report itself. The answer comes by method 3: the result, the
 * question's number, and the report that was wanted. Reports that do not fit
 * the queue are not sent, so method 5 still has nothing to do.
 *
 * In the car (boot 152, round 145): the touch screen and the buttons were made
 * and announced, then AirPlaySender set "restricted mode" on them, there was
 * nobody to take a property, and with that one error it ended the session the
 * moment it had begun: 64 times in 280 s. Hence setProperties below.
 *
 * Every step says what it did in a line that begins "B2L HID RES". The boot
 * argument b2l_hid_resource=0 leaves the service out.
 */
#ifndef B2L_HID_RESOURCE_H
#define B2L_HID_RESOURCE_H

#include <IOKit/IOUserClient.h>
#include <IOKit/IOKitKeys.h>          /* the four kIOUserClient... keys */
#include <IOKit/IOSharedDataQueue.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <libkern/OSAtomic.h>
#include <kern/thread_call.h>
#include <libkern/c++/OSCollectionIterator.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSSymbol.h>
#include <libkern/c++/OSUnserialize.h>
#include <string.h>

extern "C" {
#include "b2l_hid_report.h"
void proc_selfname(char *buf, int size);
}

#define B2L_HIDRES_ENTITLEMENT      "com.apple.hid.manager.user-access-device"
#define B2L_HIDRES_DEV_ENTITLEMENT  "com.apple.developer.hid.virtual.device"
#define B2L_HIDRES_PROPERTIES_MAX   (256u * 1024u)
#define B2L_HIDRES_REPORT_MAX       (64u * 1024u)
#define B2L_HIDRES_QUEUE            16384u      /* IOHIDFamily's size */
#define B2L_HIDRES_DEVICES          24          /* at once */

enum {
	kB2LHIDResCreate,
	kB2LHIDResTerminate,
	kB2LHIDResReport,
	kB2LHIDResAnswer,
	kB2LHIDResRegister,
	kB2LHIDResToken,
	kB2LHIDResMethods
};

static SInt32 gB2LHIDResDevices;        /* alive now */
static SInt32 gB2LHIDResMade;           /* since boot: the first ones are described in the log */

/* Round 179, for the phone's sleep (B2LSleep.h): a car is there as long as its touch screen and buttons are, whatever its picture does. */
extern "C" int b2l_hid_made_alive(void);
int
b2l_hid_made_alive(void)
{
	return gB2LHIDResDevices;
}

/* The keys IOHIDFamily refuses in a device's properties. */
static const char *const kB2LHIDResRefused[] = {
	"IOUserClientClass", "IOClass", "IOProviderClass", "IOKitDebug", "IOServiceDEXTEntitlements", "Privileged",
};
#define B2L_HIDRES_REFUSED      (sizeof(kB2LHIDResRefused) / sizeof(kB2LHIDResRefused[0]))

static bool
b2l_hidres_refused(OSDictionary *properties)
{
	for (unsigned i = 0; i < B2L_HIDRES_REFUSED; i++) {
		if (properties->getObject(kB2LHIDResRefused[i]) != NULL) {
			return true;
		}
	}
	return false;
}

static bool
b2l_hidres_refused_key(const OSSymbol *key)
{
	for (unsigned i = 0; i < B2L_HIDRES_REFUSED; i++) {
		if (key->isEqualTo(kB2LHIDResRefused[i])) {
			return true;
		}
	}
	return false;
}

/*
 * A device user space made: an event service whose events come from the
 * reports it is given.
 */
class B2LHIDUserService : public IOHIDEventService {
	OSDeclareDefaultStructors(B2LHIDUserService);
public:
	bool initWithProperties(OSDictionary *properties);
	virtual bool start(IOService *provider) APPLE_KEXT_OVERRIDE;
	virtual void free(void) APPLE_KEXT_OVERRIDE;
	virtual IOReturn setProperties(OSObject *properties) APPLE_KEXT_OVERRIDE;
	void report(uint64_t timestamp, const uint8_t *bytes, size_t length);
	void letGo(void);
	void announce(void);
	void describe(const char *who);
protected:
	virtual UInt32 getPrimaryUsagePage() APPLE_KEXT_OVERRIDE { return fPage; }
	virtual UInt32 getPrimaryUsage() APPLE_KEXT_OVERRIDE { return fUsage; }
	virtual OSString *getTransport() APPLE_KEXT_OVERRIDE { return OSString::withCString("Virtual"); }
	virtual UInt32 getProductID() APPLE_KEXT_OVERRIDE { return 0x100; }
private:
	void tell(const struct b2l_hidr_out *out, uint64_t timestamp);
	IOLock *fLock;
	OSDictionary *fGiven;
	struct b2l_hidr_desc *fTable;
	struct b2l_hidr_state fState;
	UInt32 fPage, fUsage;
	uint32_t fDescriptorBytes;
	uint64_t fReports, fEvents, fUnknown, fCut, fLost, fSets;
	bool fAnnounced, fCounted, fGone;
};
OSDefineMetaClassAndStructors(B2LHIDUserService, IOHIDEventService);

bool
B2LHIDUserService::initWithProperties(OSDictionary *properties)
{
	OSData *descriptor;
	OSNumber *number;

	if (!IOHIDEventService::init() || properties == NULL) {
		return false;
	}
	descriptor = OSDynamicCast(OSData, properties->getObject(kIOHIDReportDescriptorKey));
	if (descriptor == NULL || descriptor->getLength() == 0) {
		return false;                   /* a device without a descriptor is none on an iPhone either */
	}
	fTable = (struct b2l_hidr_desc *)IOMallocData(sizeof(*fTable));
	if (fTable == NULL) {
		return false;
	}
	fDescriptorBytes = descriptor->getLength();
	b2l_hidr_parse((const uint8_t *)descriptor->getBytesNoCopy(), fDescriptorBytes, fTable);
	bzero(&fState, sizeof(fState));
	fPage = B2L_HIDR_PAGE(fTable->app);
	fUsage = B2L_HIDR_ID(fTable->app);
	if ((number = OSDynamicCast(OSNumber, properties->getObject(kIOHIDPrimaryUsagePageKey))) != NULL) {
		fPage = number->unsigned32BitValue();
	}
	if ((number = OSDynamicCast(OSNumber, properties->getObject(kIOHIDPrimaryUsageKey))) != NULL) {
		fUsage = number->unsigned32BitValue();
	}
	properties->retain();
	fGiven = properties;
	return true;
}

bool
B2LHIDUserService::start(IOService *provider)
{
	OSCollectionIterator *each;
	OSObject *next;

	fLock = IOLockAlloc();
	if (fLock == NULL || fGiven == NULL || !IOHIDEventService::start(provider)) {
		return false;
	}
	/* Not part of the phone, unless whoever made it says so. */
	setProperty(kIOHIDBuiltInKey, kOSBooleanFalse);
	setProperty(kIOHIDManufacturerKey, "Virtual");
	each = OSCollectionIterator::withCollection(fGiven);
	while (each != NULL && (next = each->getNextObject()) != NULL) {
		const OSSymbol *key = OSDynamicCast(OSSymbol, next);

		/* The two properties that make this an event service stay as they are. */
		if (key == NULL || key->isEqualTo("HIDServiceSupport") || key->isEqualTo("IOUserClientClass")) {
			continue;
		}
		setProperty(key, fGiven->getObject(key));
	}
	OSSafeReleaseNULL(each);
	setProperty("B2LVirtualHID", kOSBooleanTrue);
	OSIncrementAtomic(&gB2LHIDResDevices);
	fCounted = true;
	return true;
}

void
B2LHIDUserService::free(void)
{
	if (fCounted) {
		OSDecrementAtomic(&gB2LHIDResDevices);
		fCounted = false;
	}
	if (fTable != NULL) {
		IOFreeData(fTable, sizeof(*fTable));
		fTable = NULL;
	}
	OSSafeReleaseNULL(fGiven);
	if (fLock != NULL) {
		IOLockFree(fLock);
		fLock = NULL;
	}
	IOHIDEventService::free();
}

/* The event system's settings, and IOHIDUserDeviceSetProperty: taken, not kept. The first ones are named in the log. */
IOReturn
B2LHIDUserService::setProperties(OSObject *properties)
{
	OSDictionary *dictionary = OSDynamicCast(OSDictionary, properties);

	if (dictionary != NULL && fSets++ < 6) {
		OSCollectionIterator *each = OSCollectionIterator::withCollection(dictionary);
		OSObject *next;
		char names[160];
		char who[32];

		names[0] = 0;
		who[0] = 0;
		proc_selfname(who, sizeof(who));
		while (each != NULL && (next = each->getNextObject()) != NULL) {
			const OSSymbol *key = OSDynamicCast(OSSymbol, next);

			if (key != NULL) {
				strlcat(names, " ", sizeof(names));
				strlcat(names, key->getCStringNoCopy(), sizeof(names));
			}
		}
		OSSafeReleaseNULL(each);
		IOLog("B2L HID RES: device 0x%llx: %s sets%s (taken, not kept)\n", getRegistryEntryID(), who, names);
	}
	return IOHIDEventService::setProperties(properties);
}

void
B2LHIDUserService::announce(void)
{
	bool first;

	IOLockLock(fLock);
	first = !fAnnounced;
	fAnnounced = true;
	IOLockUnlock(fLock);
	if (first) {
		registerService();
		IOLog("B2L HID RES: device 0x%llx announced to the event system\n", getRegistryEntryID());
	}
}

/* What was made, for the log: the names of the properties (never their values), and the descriptor itself. */
void
B2LHIDUserService::describe(const char *who)
{
	OSCollectionIterator *each = OSCollectionIterator::withCollection(fGiven);
	OSData *descriptor = OSDynamicCast(OSData, fGiven->getObject(kIOHIDReportDescriptorKey));
	OSObject *next;
	char names[320];

	names[0] = 0;
	while (each != NULL && (next = each->getNextObject()) != NULL) {
		const OSSymbol *key = OSDynamicCast(OSSymbol, next);

		if (key != NULL) {
			strlcat(names, " ", sizeof(names));
			strlcat(names, key->getCStringNoCopy(), sizeof(names));
		}
	}
	OSSafeReleaseNULL(each);
	IOLog("B2L HID RES: %s made device 0x%llx, usage %x:%x, descriptor of %u bytes: %u fields of touch in %u transducers, "
	    "%u of keys, %u of scroll, %u of axes, %u not understood, %u reports (ids %s), %u past the tables, %u malformed\n",
	    who, getRegistryEntryID(), (unsigned)fPage, (unsigned)fUsage, (unsigned)fDescriptorBytes, (unsigned)fTable->touch,
	    (unsigned)fTable->groups, (unsigned)fTable->keys, (unsigned)fTable->scroll, (unsigned)fTable->axes,
	    (unsigned)fTable->other, (unsigned)fTable->reports, fTable->ids ? "yes" : "no", (unsigned)fTable->dropped,
	    (unsigned)fTable->bad);
	IOLog("B2L HID RES: device 0x%llx properties:%s\n", getRegistryEntryID(), names);
	if (descriptor != NULL) {
		const uint8_t *bytes = (const uint8_t *)descriptor->getBytesNoCopy();
		const unsigned length = descriptor->getLength() < 384 ? descriptor->getLength() : 384;

		for (unsigned at = 0; at < length; at += 48) {
			char hex[48 * 2 + 1];
			unsigned n = 0;

			for (unsigned i = at; i < length && i < at + 48; i++) {
				hex[n++] = "0123456789abcdef"[bytes[i] >> 4];
				hex[n++] = "0123456789abcdef"[bytes[i] & 15];
			}
			hex[n] = 0;
			IOLog("B2L HID RES: device 0x%llx descriptor +%u: %s\n", getRegistryEntryID(), at, hex);
		}
	}
}

/* Events for what a report changed. Called with the lock held, so that two reports stay in their order. */
void
B2LHIDUserService::tell(const struct b2l_hidr_out *out, uint64_t now)
{
	for (unsigned i = 0; i < out->keys; i++) {
		IOHIDEvent *event = IOHIDEvent::keyboardEvent(now, B2L_HIDR_PAGE(out->key[i].usage),
		    B2L_HIDR_ID(out->key[i].usage), out->key[i].down != 0);

		if (event != NULL) {
			dispatchEvent(event);
			event->release();
			fEvents++;
		}
	}
	if (out->touch_changed && out->touches != 0) {
		/* A hand with a finger for every contact, as B2LHIDTouch builds it for the phone's own screen. */
		IOHIDEvent *hand = IOHIDEvent::digitizerEvent(now, 0, kIOHIDDigitizerTransducerTypeHand, false, 0, 0, 0);
		int64_t touchX = 0, touchY = 0, rangeX = 0, rangeY = 0;
		unsigned touching = 0, ranged = 0;
		UInt32 all = 0;

		if (hand != NULL) {
			hand->setIntegerValue(kIOHIDEventFieldDigitizerCollection, TRUE);
			for (unsigned i = 0; i < out->touches && i < B2L_HIDR_CONTACTS; i++) {
				const struct b2l_hidr_touch *t = &out->touch[i];
				IOHIDEvent *finger = IOHIDEvent::digitizerEvent(now, (UInt32)t->slot + 2,
				    kIOHIDDigitizerTransducerTypeFinger, t->in_range != 0, t->touching ? 1 : 0, (IOFixed)t->x, (IOFixed)t->y);
				UInt32 mask = 0;

				if (finger == NULL) {
					continue;
				}
				if (t->touching != t->was_touching) {
					mask |= kIOHIDDigitizerEventTouch;
				}
				if (t->in_range != t->was_in_range) {
					mask |= kIOHIDDigitizerEventRange;
				}
				if (t->moved) {
					mask |= kIOHIDDigitizerEventPosition;
				}
				if (t->in_range && !t->was_in_range) {
					mask |= kIOHIDDigitizerEventIdentity;
				}
				finger->setIntegerValue(kIOHIDEventFieldDigitizerIndex, t->slot);
				finger->setIntegerValue(kIOHIDEventFieldDigitizerIdentity, t->slot + 2);
				finger->setIntegerValue(kIOHIDEventFieldDigitizerTouch, t->touching);
				finger->setIntegerValue(kIOHIDEventFieldDigitizerEventMask, mask);
				hand->appendChild(finger);
				finger->release();
				all |= mask;
				if (t->touching) {
					touchX += t->x;
					touchY += t->y;
					touching++;
				}
				if (t->in_range) {
					rangeX += t->x;
					rangeY += t->y;
					ranged++;
				}
			}
			/* The hand is where its touching fingers are on average, else the ones in range. */
			if (touching != 0) {
				hand->setFixedValue(kIOHIDEventFieldDigitizerX, (IOFixed)(touchX / touching));
				hand->setFixedValue(kIOHIDEventFieldDigitizerY, (IOFixed)(touchY / touching));
			} else if (ranged != 0) {
				hand->setFixedValue(kIOHIDEventFieldDigitizerX, (IOFixed)(rangeX / ranged));
				hand->setFixedValue(kIOHIDEventFieldDigitizerY, (IOFixed)(rangeY / ranged));
			} else {
				hand->setFixedValue(kIOHIDEventFieldDigitizerX, (IOFixed)out->touch[0].x);
				hand->setFixedValue(kIOHIDEventFieldDigitizerY, (IOFixed)out->touch[0].y);
			}
			hand->setIntegerValue(kIOHIDEventFieldDigitizerRange, ranged != 0);
			hand->setIntegerValue(kIOHIDEventFieldDigitizerTouch, touching != 0);
			hand->setIntegerValue(kIOHIDEventFieldDigitizerEventMask, all);
			hand->setIntegerValue(kIOHIDEventFieldDigitizerButtonMask, touching != 0 ? 1 : 0);
			dispatchEvent(hand);
			hand->release();
			fEvents++;
		}
	}
	if (out->scroll_v != 0 || out->scroll_h != 0) {
		IOHIDEvent *event = IOHIDEvent::scrollEventWithFixed(now, (IOFixed)out->scroll_h, (IOFixed)out->scroll_v, 0);

		if (event != NULL) {
			dispatchEvent(event);
			event->release();
			fEvents++;
		}
	}
	if (out->axes) {
		IOHIDEvent *event = IOHIDEvent::multiAxisPointerEvent(now, (IOFixed)out->axis[0], (IOFixed)out->axis[1],
		    (IOFixed)out->axis[2], (IOFixed)out->axis[3], (IOFixed)out->axis[4], (IOFixed)out->axis[5], out->buttons,
		    out->buttons_before);

		if (event != NULL) {
			dispatchEvent(event);
			event->release();
			fEvents++;
		}
	}
}

void
B2LHIDUserService::report(uint64_t timestamp, const uint8_t *bytes, size_t length)
{
	struct b2l_hidr_out out;
	uint64_t count, events, unknown, cut, lost;
	int some;

	IOLockLock(fLock);
	if (fGone) {                        /* a report that was on its way when the device ended */
		IOLockUnlock(fLock);
		return;
	}
	some = b2l_hidr_report(fTable, &fState, bytes, length, &out);
	count = ++fReports;
	unknown = fUnknown += out.unknown;
	cut = fCut += out.cut;
	lost = fLost += out.lost;
	if (some) {
		tell(&out, timestamp);
	}
	events = fEvents;
	IOLockUnlock(fLock);
	/* Sizes and counts, never what a report holds. */
	if (count <= 4 || count % 2000 == 0) {
		IOLog("B2L HID RES: device 0x%llx report %llu of %u bytes: %u contacts, %u keys, scroll %s, axes %s; so far %llu events, "
		    "%llu reports of an id the descriptor has not, %llu too short, %llu with more than fits\n", getRegistryEntryID(),
		    count, (unsigned)length, out.touches, out.keys, out.scroll_v != 0 || out.scroll_h != 0 ? "yes" : "no",
		    out.axes ? "yes" : "no", events, unknown, cut, lost);
	}
}

/* The device goes: no finger stays on the screen and no key stays down. */
void
B2LHIDUserService::letGo(void)
{
	struct b2l_hidr_out out;
	const uint64_t now = mach_absolute_time();
	unsigned turns = 0;

	IOLockLock(fLock);
	while (turns++ < 64 && b2l_hidr_release(fTable, &fState, &out)) {
		tell(&out, now);
	}
	fGone = true;
	IOLockUnlock(fLock);
}

/* The game pads, which are devices of another kind. */
#include "B2LHIDDevice.h"

/* The device a client made: one of the two kinds. */
static void
b2l_hidres_report(IOService *device, uint64_t timestamp, const uint8_t *bytes, size_t length)
{
	B2LHIDUserService *service = OSDynamicCast(B2LHIDUserService, device);
	IOHIDUserDevice *pad = OSDynamicCast(IOHIDUserDevice, device);

	if (service != NULL) {
		service->report(timestamp, bytes, length);
	} else if (pad != NULL) {
		pad->report(timestamp, bytes, length);
	}
}

static void
b2l_hidres_letgo(IOService *device)
{
	B2LHIDUserService *service = OSDynamicCast(B2LHIDUserService, device);
	IOHIDUserDevice *pad = OSDynamicCast(IOHIDUserDevice, device);

	if (service != NULL) {
		service->letGo();
	} else if (pad != NULL) {
		pad->letGo();
	}
}

static void
b2l_hidres_announce(IOService *device)
{
	B2LHIDUserService *service = OSDynamicCast(B2LHIDUserService, device);
	IOHIDUserDevice *pad = OSDynamicCast(IOHIDUserDevice, device);

	if (service != NULL) {
		service->announce();
	} else if (pad != NULL) {
		pad->announce();
	}
}

/* A question to the process that made a device: where its answer goes, and until when it is waited for. */
#define B2L_HIDRES_ASKS         16      /* open at once */
#define B2L_HIDRES_ASK_HEAD     24u
#define B2L_HIDRES_ASK_MS       1000u   /* IOHIDFamily's time for an answer */
#define B2L_HIDRES_ASK_LEAST    50u     /* and its limits for one a program names */
#define B2L_HIDRES_ASK_MOST     1200000u
struct b2l_hidres_open {
	bool used, done, out;
	uint64_t number, deadline;
	IOReturn result;
	uint8_t *bytes;                         /* room for the report that is wanted */
	uint32_t room, length;
	IOHIDLibUserClient *reader;             /* who asked without waiting, held; NULL: a thread waits here */
	OSAsyncReference64 reference;
};

/* The connection of the process that makes one device. */
class IOHIDResourceDeviceUserClient : public IOUserClient2022 {
	OSDeclareDefaultStructors(IOHIDResourceDeviceUserClient);
private:
	static const IOExternalMethodDispatch2022 sMethods[kB2LHIDResMethods];
	IOLock *fLock;
	IOService *fDevice;             /* a B2LHIDUserService, or for a game pad an IOHIDUserDevice */
	IOSharedDataQueue *fQueue;
	struct b2l_hidres_open fOpen[B2L_HIDRES_ASKS];
	uint64_t fNumber;
	thread_call_t fTimer;           /* ends the questions nobody answers */
	bool fEnding;
	bool fCar;                      /* airplayd: what it makes are a car's screen, knob and buttons, never game pads */
	mach_port_t fPort;
	bool fWait;                     /* the device is announced by method 4, not when it is made */
	uint64_t fAnswers, fTokens, fSets;
	char fWho[32];

	IOReturn create(IOExternalMethodArguments *arguments);
	IOReturn endDevice(void);
	IOReturn handleReport(IOExternalMethodArguments *arguments);
	bool queueLocked(void);
	void armLocked(void);
	void endAsks(void);
	void finish(struct b2l_hidres_open *open);
	static void late(thread_call_param_t self, thread_call_param_t unused);
	static IOReturn _create(IOHIDResourceDeviceUserClient *target, void *reference, IOExternalMethodArguments *arguments);
	static IOReturn _terminate(IOHIDResourceDeviceUserClient *target, void *reference, IOExternalMethodArguments *arguments);
	static IOReturn _report(IOHIDResourceDeviceUserClient *target, void *reference, IOExternalMethodArguments *arguments);
	static IOReturn _answer(IOHIDResourceDeviceUserClient *target, void *reference, IOExternalMethodArguments *arguments);
	static IOReturn _register(IOHIDResourceDeviceUserClient *target, void *reference, IOExternalMethodArguments *arguments);
	static IOReturn _token(IOHIDResourceDeviceUserClient *target, void *reference, IOExternalMethodArguments *arguments);
protected:
	virtual IOReturn clientClose(void) APPLE_KEXT_OVERRIDE;
	virtual void stop(IOService *provider) APPLE_KEXT_OVERRIDE;
	virtual IOService *getService(void) APPLE_KEXT_OVERRIDE;
	virtual IOReturn registerNotificationPort(mach_port_t port, UInt32 type, UInt32 refCon) APPLE_KEXT_OVERRIDE;
	virtual IOReturn clientMemoryForType(UInt32 type, IOOptionBits *options, IOMemoryDescriptor **memory) APPLE_KEXT_OVERRIDE;
	virtual IOReturn externalMethod(uint32_t selector, IOExternalMethodArgumentsOpaque *args) APPLE_KEXT_OVERRIDE;
public:
	virtual bool initWithTask(task_t owningTask, void *securityID, UInt32 type) APPLE_KEXT_OVERRIDE;
	virtual bool start(IOService *provider) APPLE_KEXT_OVERRIDE;
	virtual void free(void) APPLE_KEXT_OVERRIDE;
	virtual IOReturn setProperties(OSObject *properties) APPLE_KEXT_OVERRIDE;
	IOReturn ask(struct b2l_pad_question *question);
};
OSDefineMetaClassAndStructors(IOHIDResourceDeviceUserClient, IOUserClient2022);

/* Scalars in, structure in (any size where it says so), scalars out, structure out, may be asynchronous. */
const IOExternalMethodDispatch2022 IOHIDResourceDeviceUserClient::sMethods[kB2LHIDResMethods] = {
	{ (IOExternalMethodAction) &IOHIDResourceDeviceUserClient::_create, 1, kIOUCVariableStructureSize, 0, 0, false },
	{ (IOExternalMethodAction) &IOHIDResourceDeviceUserClient::_terminate, 0, 0, 0, 0, false },
	{ (IOExternalMethodAction) &IOHIDResourceDeviceUserClient::_report, 1, kIOUCVariableStructureSize, 0, 0, true },
	{ (IOExternalMethodAction) &IOHIDResourceDeviceUserClient::_answer, 2, kIOUCVariableStructureSize, 0, 0, false },
	{ (IOExternalMethodAction) &IOHIDResourceDeviceUserClient::_register, 0, 0, 0, 0, false },
	{ (IOExternalMethodAction) &IOHIDResourceDeviceUserClient::_token, 1, 0, 0, 0, false },
};

bool
IOHIDResourceDeviceUserClient::initWithTask(task_t owningTask, void *securityID, UInt32 type)
{
	OSObject *entitlement;
	bool entitled = false;

	if (!IOUserClient2022::initWithTask(owningTask, securityID, type)) {
		return false;
	}
	fWho[0] = 0;
	proc_selfname(fWho, sizeof(fWho));
	fCar = strcmp(fWho, "airplayd") == 0;
	entitlement = copyClientEntitlement(owningTask, B2L_HIDRES_ENTITLEMENT);
	entitled = entitlement == kOSBooleanTrue;
	OSSafeReleaseNULL(entitlement);
	if (!entitled) {
		entitlement = copyClientEntitlement(owningTask, B2L_HIDRES_DEV_ENTITLEMENT);
		entitled = entitlement == kOSBooleanTrue;
		OSSafeReleaseNULL(entitlement);
	}
	if (!entitled) {
		IOLog("B2L HID RES: %s may not make HID devices (no entitlement): refused\n", fWho);
		return false;
	}
	return true;
}

bool
IOHIDResourceDeviceUserClient::start(IOService *provider)
{
	fLock = IOLockAlloc();
	fTimer = thread_call_allocate(&IOHIDResourceDeviceUserClient::late, this);
	if (fLock == NULL || fTimer == NULL || !IOUserClient2022::start(provider)) {
		return false;
	}
	/* What XNU asks of every client of this kind, with IOHIDFamily's answers. */
	setProperty(kIOUserClientDefaultLockingKey, kOSBooleanTrue);
	setProperty(kIOUserClientDefaultLockingSetPropertiesKey, kOSBooleanTrue);
	setProperty(kIOUserClientDefaultLockingSingleThreadExternalMethodKey, kOSBooleanFalse);
	setProperty(kIOUserClientEntitlementsKey, kOSBooleanFalse);
	return true;
}

void
IOHIDResourceDeviceUserClient::stop(IOService *provider)
{
	IOService *device = NULL;

	if (fLock != NULL) {
		endAsks();
		IOLockLock(fLock);
		device = fDevice;
		fDevice = NULL;
		releaseNotificationPort(fPort);
		fPort = MACH_PORT_NULL;
		if (fQueue != NULL) {
			fQueue->setNotificationPort(MACH_PORT_NULL);
		}
		IOLockUnlock(fLock);
	}
	OSSafeReleaseNULL(device);
	IOUserClient2022::stop(provider);
}

void
IOHIDResourceDeviceUserClient::free(void)
{
	OSSafeReleaseNULL(fDevice);
	OSSafeReleaseNULL(fQueue);
	if (fTimer != NULL) {
		thread_call_free(fTimer);       /* not pending: a pending one holds this object */
		fTimer = NULL;
	}
	if (fLock != NULL) {
		IOLockFree(fLock);
		fLock = NULL;
	}
	IOUserClient2022::free();
}

/* The process closed the connection or died: its device goes with it, the client's whole branch of the registry. */
IOReturn
IOHIDResourceDeviceUserClient::clientClose(void)
{
	IOService *device;

	IOLockLock(fLock);
	device = fDevice;
	if (device != NULL) {
		device->retain();
	}
	IOLockUnlock(fLock);
	if (device != NULL) {
		b2l_hidres_letgo(device);
		endAsks();
		IOLog("B2L HID RES: %s closed: device 0x%llx ends\n", fWho, device->getRegistryEntryID());
		device->release();
	}
	terminate();
	return kIOReturnSuccess;
}

IOService *
IOHIDResourceDeviceUserClient::getService(void)
{
	return fDevice;
}

bool
IOHIDResourceDeviceUserClient::queueLocked(void)
{
	if (fQueue == NULL) {
		fQueue = IOSharedDataQueue::withCapacity(B2L_HIDRES_QUEUE);
	}
	return fQueue != NULL;
}

/*
 * IOHIDUserDeviceSetProperty, with IOHIDFamily's answers: nothing wrong with what is no dictionary, offline without a
 * device. The names set go in the log the first times, never the values.
 */
IOReturn
IOHIDResourceDeviceUserClient::setProperties(OSObject *properties)
{
	OSDictionary *wanted = OSDynamicCast(OSDictionary, properties);
	OSCollectionIterator *keys;
	IOService *device;
	OSSymbol *key;

	if (isInactive()) {
		return kIOReturnOffline;
	}
	if (wanted == NULL) {
		return kIOReturnSuccess;
	}
	IOLockLock(fLock);
	device = fDevice;
	if (device != NULL) {
		device->retain();
	}
	IOLockUnlock(fLock);
	if (device == NULL) {
		return kIOReturnOffline;
	}
	keys = OSCollectionIterator::withCollection(wanted);
	if (keys == NULL) {
		device->release();
		return kIOReturnNoMemory;
	}
	while ((key = OSDynamicCast(OSSymbol, keys->getNextObject())) != NULL) {
		const bool refused = b2l_hidres_refused_key(key);

		if (!refused) {
			device->setProperty(key, wanted->getObject(key));
		}
		if (OSIncrementAtomic64((SInt64 *)&fSets) < 8) {
			IOLog("B2L HID RES: %s sets %s on device 0x%llx%s\n", fWho, key->getCStringNoCopy(),
			    device->getRegistryEntryID(), refused ? ": passed over" : "");
		}
	}
	keys->release();
	device->release();
	return kIOReturnSuccess;
}

/* The port that would say the queue has a question. IOKit sets it when the device is activated and clears it at the end. */
IOReturn
IOHIDResourceDeviceUserClient::registerNotificationPort(mach_port_t port, UInt32 type __unused, UInt32 refCon __unused)
{
	IOReturn result = kIOReturnNoMemory;

	if (isInactive()) {
		return kIOReturnOffline;
	}
	IOLockLock(fLock);
	if (queueLocked()) {
		releaseNotificationPort(fPort);
		fPort = port;
		fQueue->setNotificationPort(port);
		result = kIOReturnSuccess;
	}
	IOLockUnlock(fLock);
	return result;
}

IOReturn
IOHIDResourceDeviceUserClient::clientMemoryForType(UInt32 type __unused, IOOptionBits *options, IOMemoryDescriptor **memory)
{
	IOMemoryDescriptor *shared = NULL;

	if (isInactive()) {
		return kIOReturnOffline;
	}
	IOLockLock(fLock);
	if (queueLocked()) {
		shared = fQueue->getMemoryDescriptor();     /* a new descriptor, the caller's to release */
	}
	IOLockUnlock(fLock);
	*options = 0;
	*memory = shared;
	return shared != NULL ? kIOReturnSuccess : kIOReturnNoMemory;
}

IOReturn
IOHIDResourceDeviceUserClient::externalMethod(uint32_t selector, IOExternalMethodArgumentsOpaque *args)
{
	if (isInactive()) {
		return kIOReturnOffline;
	}
	return dispatchExternalMethod(selector, args, sMethods, sizeof(sMethods) / sizeof(sMethods[0]), this, NULL);
}

IOReturn
IOHIDResourceDeviceUserClient::create(IOExternalMethodArguments *arguments)
{
	IOMemoryDescriptor *mapped = arguments->structureInputDescriptor;
	const uint64_t length = mapped != NULL ? mapped->getLength() : arguments->structureInputSize;
	B2LHIDUserService *service = NULL;
	IOHIDUserDevice *pad = NULL;
	IOService *device = NULL;
	OSDictionary *properties = NULL;
	OSObject *object = NULL;
	IOReturn result = kIOReturnInternalError;
	const char *why = "";
	char *text;

	if (length == 0 || length > B2L_HIDRES_PROPERTIES_MAX || (mapped == NULL && arguments->structureInput == NULL)) {
		IOLog("B2L HID RES: %s: properties of %llu bytes: refused\n", fWho, length);
		return kIOReturnNoResources;
	}
	text = (char *)IOMallocData((vm_size_t)length);
	if (text == NULL) {
		return kIOReturnNoMemory;
	}
	if (mapped == NULL) {
		bcopy(arguments->structureInput, text, (size_t)length);
		result = kIOReturnSuccess;
	} else if ((result = mapped->prepare()) == kIOReturnSuccess) {
		result = mapped->readBytes(0, text, (IOByteCount)length) == length ? kIOReturnSuccess : kIOReturnVMError;
		mapped->complete();
	}
	if (result != kIOReturnSuccess) {
		why = "its memory could not be read";
	} else if (strnlen(text, (size_t)length) >= length) {
		result = kIOReturnInternalError;
		why = "the properties do not end";
	} else if ((object = OSUnserializeXML(text, (size_t)length)) == NULL ||
	    (properties = OSDynamicCast(OSDictionary, object)) == NULL) {
		result = kIOReturnInternalError;
		why = "the properties are no dictionary";
	} else if (b2l_hidres_refused(properties)) {
		result = kIOReturnBadArgument;
		why = "a property no device may carry";
	} else if (gB2LHIDResDevices >= B2L_HIDRES_DEVICES) {
		result = kIOReturnNoResources;
		why = "too many devices";
	} else {
		IOLockLock(fLock);
		if (fDevice != NULL) {
			result = kIOReturnInternalError;
			why = "this connection has its device";
		} else if ((device = pad = fCar ? NULL : b2l_pad_make(properties)) == NULL &&
		    (device = service = OSTypeAlloc(B2LHIDUserService)) == NULL) {
			result = kIOReturnNoMemory;
		} else if (service != NULL && !service->initWithProperties(properties)) {
			result = kIOReturnInternalError;
			why = "no report descriptor";
		} else if (!device->attach(this)) {
			result = kIOReturnInternalError;
			why = "attach";
		} else if (!device->start(this)) {
			device->detach(this);
			result = kIOReturnInternalError;
			why = "start";
		} else {
			fDevice = device;
			fDevice->retain();
			fWait = (arguments->scalarInput[0] & 1) != 0;
			result = kIOReturnSuccess;
		}
		IOLockUnlock(fLock);
	}
	if (result == kIOReturnSuccess) {
		if (OSIncrementAtomic(&gB2LHIDResMade) < 40) {
			if (pad != NULL) {
				pad->describe(fWho);
			} else {
				service->describe(fWho);
			}
		}
		if (!fWait) {
			b2l_hidres_announce(device);
		}
	} else {
		IOLog("B2L HID RES: %s: no device made (0x%x) %s\n", fWho, (unsigned)result, why);
	}
	OSSafeReleaseNULL(device);
	OSSafeReleaseNULL(object);
	IOFreeData(text, (vm_size_t)length);
	return result;
}

IOReturn
IOHIDResourceDeviceUserClient::endDevice(void)
{
	IOService *device;

	IOLockLock(fLock);
	device = fDevice;
	fDevice = NULL;
	IOLockUnlock(fLock);
	if (device != NULL) {
		b2l_hidres_letgo(device);
		IOLog("B2L HID RES: %s ends device 0x%llx\n", fWho, device->getRegistryEntryID());
		device->terminate();
		device->release();
	}
	return kIOReturnSuccess;
}

IOReturn
IOHIDResourceDeviceUserClient::handleReport(IOExternalMethodArguments *arguments)
{
	IOMemoryDescriptor *mapped = arguments->structureInputDescriptor;
	const uint64_t length = mapped != NULL ? mapped->getLength() : arguments->structureInputSize;
	const uint64_t timestamp = arguments->scalarInput[0] != 0 ? arguments->scalarInput[0] : mach_absolute_time();
	IOService *device;
	IOReturn result = kIOReturnSuccess;

	IOLockLock(fLock);
	device = fDevice;
	if (device != NULL) {
		device->retain();
	}
	IOLockUnlock(fLock);
	if (device == NULL) {
		return kIOReturnNotOpen;
	}
	if (mapped == NULL) {
		if (arguments->structureInput != NULL || length == 0) {
			b2l_hidres_report(device, timestamp, (const uint8_t *)arguments->structureInput, (size_t)length);
		} else {
			result = kIOReturnBadArgument;
		}
	} else if (length > B2L_HIDRES_REPORT_MAX) {
		result = kIOReturnBadArgument;
	} else {
		uint8_t *bytes = (uint8_t *)IOMallocData((vm_size_t)length);

		if (bytes == NULL) {
			result = kIOReturnNoMemory;
		} else {
			if ((result = mapped->prepare()) == kIOReturnSuccess) {
				result = mapped->readBytes(0, bytes, (IOByteCount)length) == length ? kIOReturnSuccess : kIOReturnVMError;
				mapped->complete();
			}
			if (result == kIOReturnSuccess) {
				b2l_hidres_report(device, timestamp, bytes, (size_t)length);
			}
			IOFreeData(bytes, (vm_size_t)length);
		}
	}
	device->release();
	/*
	 * An asynchronous report wants an answer on the caller's port when the
	 * report has been taken, which is now. IOHIDFamily sends it and leaves the
	 * port's right where the call put it; so does this.
	 */
	if (result == kIOReturnSuccess && arguments->asyncWakePort != MACH_PORT_NULL) {
		OSAsyncReference64 reference;
		io_user_reference_t none[1] = { 0 };

		bcopy(arguments->asyncReference, reference, sizeof(reference));
		sendAsyncResult64(reference, kIOReturnSuccess, none, 0);
	}
	return result;
}

IOReturn
IOHIDResourceDeviceUserClient::_create(IOHIDResourceDeviceUserClient *target, void *reference __unused,
    IOExternalMethodArguments *arguments)
{
	return target->create(arguments);
}

IOReturn
IOHIDResourceDeviceUserClient::_terminate(IOHIDResourceDeviceUserClient *target, void *reference __unused,
    IOExternalMethodArguments *arguments __unused)
{
	return target->endDevice();
}

IOReturn
IOHIDResourceDeviceUserClient::_report(IOHIDResourceDeviceUserClient *target, void *reference __unused,
    IOExternalMethodArguments *arguments)
{
	return target->handleReport(arguments);
}

/* The timer looks after the first question whose time ends; only those nobody waits for need it. */
void
IOHIDResourceDeviceUserClient::armLocked(void)
{
	uint64_t first = UINT64_MAX;

	for (unsigned i = 0; i < B2L_HIDRES_ASKS; i++) {
		if (fOpen[i].used && fOpen[i].reader != NULL && fOpen[i].deadline < first) {
			first = fOpen[i].deadline;
		}
	}
	if (first != UINT64_MAX) {
		retain();                       /* a pending call holds this object, once */
		if (thread_call_enter_delayed(fTimer, first)) {
			release();              /* it was pending already */
		}
	}
}

/* An answer, or the lack of one, to a program that did not wait. Without the lock: it sends a message and maps memory. */
void
IOHIDResourceDeviceUserClient::finish(struct b2l_hidres_open *open)
{
	open->reader->answered(open->reference, open->result, open->out, open->bytes, open->length);
	open->reader->release();
	if (open->bytes != NULL) {
		IOFreeData(open->bytes, open->room);
	}
}

void
IOHIDResourceDeviceUserClient::late(thread_call_param_t self, thread_call_param_t unused __unused)
{
	IOHIDResourceDeviceUserClient *me = (IOHIDResourceDeviceUserClient *)self;

	for (unsigned i = 0; i < B2L_HIDRES_ASKS; i++) {
		struct b2l_hidres_open over;

		IOLockLock(me->fLock);
		over = me->fOpen[i];
		if (!over.used || over.reader == NULL || over.deadline > mach_absolute_time()) {
			IOLockUnlock(me->fLock);
			continue;
		}
		me->fOpen[i].used = false;
		IOLockUnlock(me->fLock);
		over.result = kIOReturnTimeout;
		over.length = 0;
		me->finish(&over);
	}
	IOLockLock(me->fLock);
	if (!me->fEnding) {
		me->armLocked();
	}
	IOLockUnlock(me->fLock);
	me->release();
}

/* Nobody is left to answer: whoever waits goes on, whoever does not wait is told. */
void
IOHIDResourceDeviceUserClient::endAsks(void)
{
	bool pending;

	IOLockLock(fLock);
	fEnding = true;
	for (unsigned i = 0; i < B2L_HIDRES_ASKS; i++) {
		if (fOpen[i].used && fOpen[i].reader == NULL) {
			IOLockWakeup(fLock, &fOpen[i], false);
		}
	}
	pending = thread_call_cancel(fTimer);
	IOLockUnlock(fLock);
	for (unsigned i = 0; i < B2L_HIDRES_ASKS; i++) {
		struct b2l_hidres_open over;

		IOLockLock(fLock);
		over = fOpen[i];
		if (!over.used || over.reader == NULL) {
			IOLockUnlock(fLock);
			continue;
		}
		fOpen[i].used = false;
		IOLockUnlock(fLock);
		over.result = kIOReturnAborted;
		over.length = 0;
		finish(&over);
	}
	if (pending) {
		release();
	}
}

/* The kernel asks the process that made the device, for a game pad's plug-in: waits for the answer, or lets it come later. */
IOReturn
IOHIDResourceDeviceUserClient::ask(struct b2l_pad_question *question)
{
	const uint32_t carried = question->out ? question->length : 0;
	const uint32_t size = (B2L_HIDRES_ASK_HEAD + carried + 3) & ~3u;
	struct b2l_hidres_open *open = NULL;
	uint32_t head[4], timeout = B2L_HIDRES_ASK_MS;
	IOReturn result = kIOReturnSuccess;
	uint8_t *message, *room = NULL;
	uint64_t number;

	message = (uint8_t *)IOMallocZeroData(size);
	if (message == NULL) {
		return kIOReturnNoMemory;
	}
	if (question->reader != NULL && !question->out) {
		room = (uint8_t *)IOMallocZeroData(question->length);
		if (room == NULL) {
			IOFreeData(message, size);
			return kIOReturnNoMemory;
		}
	}
	if (question->timeout >= B2L_HIDRES_ASK_LEAST && question->timeout <= B2L_HIDRES_ASK_MOST) {
		timeout = question->timeout;
	}
	head[0] = question->out ? 1 : 0;
	head[1] = question->type;
	head[2] = question->id << 8;
	head[3] = question->length;
	bcopy(head, message, sizeof(head));
	if (carried != 0) {
		bcopy(question->bytes, message + B2L_HIDRES_ASK_HEAD, carried);
	}

	IOLockLock(fLock);
	for (unsigned i = 0; i < B2L_HIDRES_ASKS && open == NULL; i++) {
		if (!fOpen[i].used) {
			open = &fOpen[i];
		}
	}
	if (fEnding || fDevice == NULL || fQueue == NULL || fPort == MACH_PORT_NULL) {
		result = kIOReturnOffline;              /* the process does not listen (yet) */
	} else if (open == NULL) {
		result = kIOReturnBusy;
	} else {
		bzero(open, sizeof(*open));
		number = ++fNumber;
		bcopy(&number, message + sizeof(head), sizeof(number));
		open->number = number;
		open->out = question->out;
		clock_interval_to_deadline(timeout, kMillisecondScale, &open->deadline);
		open->bytes = question->reader != NULL ? room : question->bytes;
		open->room = question->out ? 0 : question->length;
		if (!fQueue->enqueue(message, size)) {
			result = kIOReturnNoSpace;
		} else {
			open->used = true;
		}
	}
	if (result == kIOReturnSuccess && question->reader != NULL) {
		open->reader = question->reader;
		open->reader->retain();
		bcopy(question->reference, open->reference, sizeof(open->reference));
		room = NULL;                            /* the question's now */
		armLocked();
	} else if (result == kIOReturnSuccess) {
		while (!open->done && !fEnding) {
			const int woke = IOLockSleepDeadline(fLock, open, open->deadline, THREAD_ABORTSAFE);

			if (open->done || woke == THREAD_AWAKENED) {
				continue;
			}
			open->result = woke == THREAD_TIMED_OUT ? kIOReturnTimeout : kIOReturnAborted;
			break;
		}
		result = open->done || !fEnding ? open->result : kIOReturnAborted;
		question->length = open->done && !question->out ? open->length : 0;
		open->used = false;
	}
	IOLockUnlock(fLock);
	IOFreeData(message, size);
	if (room != NULL) {
		IOFreeData(room, question->length);
	}
	return result;
}

static IOReturn
b2l_hidres_ask(IOService *owner, struct b2l_pad_question *question)
{
	IOHIDResourceDeviceUserClient *client = OSDynamicCast(IOHIDResourceDeviceUserClient, owner);

	return client != NULL ? client->ask(question) : kIOReturnOffline;
}

/* The answer to a question on the queue: the result, the question's number, and the report if one was wanted. */
IOReturn
IOHIDResourceDeviceUserClient::_answer(IOHIDResourceDeviceUserClient *target, void *reference __unused,
    IOExternalMethodArguments *arguments)
{
	IOMemoryDescriptor *mapped = arguments->structureInputDescriptor;
	const uint64_t length = mapped != NULL ? mapped->getLength() : arguments->structureInputSize;
	struct b2l_hidres_open over = {};
	IOReturn result = kIOReturnNotFound;
	uint8_t *copy = NULL;

	if (mapped != NULL && length != 0 && length <= B2L_PAD_REPORT_MAX) {    /* read before the lock: it may wait for a page */
		copy = (uint8_t *)IOMallocData((vm_size_t)length);
		if (copy == NULL) {
			return kIOReturnNoMemory;
		}
		result = mapped->prepare();
		if (result == kIOReturnSuccess) {
			result = mapped->readBytes(0, copy, (IOByteCount)length) == length ? kIOReturnNotFound : kIOReturnVMError;
			mapped->complete();
		}
		if (result != kIOReturnNotFound) {
			IOFreeData(copy, (vm_size_t)length);
			return result;
		}
	}
	IOLockLock(target->fLock);
	for (unsigned i = 0; i < B2L_HIDRES_ASKS; i++) {
		struct b2l_hidres_open *open = &target->fOpen[i];
		const uint8_t *from = copy != NULL ? copy : (const uint8_t *)arguments->structureInput;

		if (!open->used || open->done || open->number != arguments->scalarInput[1]) {
			continue;
		}
		open->result = (IOReturn)arguments->scalarInput[0];
		result = kIOReturnSuccess;
		if (!open->out && length > open->room) {
			open->result = result = kIOReturnOverrun;       /* longer than what was asked for */
		} else if (!open->out && length != 0 && from != NULL) {
			bcopy(from, open->bytes, (size_t)length);
			open->length = (uint32_t)length;
		}
		open->done = true;
		if (open->reader != NULL) {
			over = *open;
			open->used = false;
		} else {
			IOLockWakeup(target->fLock, open, true);
		}
		break;
	}
	IOLockUnlock(target->fLock);
	if (copy != NULL) {
		IOFreeData(copy, (vm_size_t)length);
	}
	if (over.used) {
		target->finish(&over);
	} else if (result == kIOReturnNotFound && target->fAnswers++ < 4) {
		IOLog("B2L HID RES: %s answers a question nobody asked, or whose time was over (method 3)\n", target->fWho);
	}
	return result;
}

IOReturn
IOHIDResourceDeviceUserClient::_register(IOHIDResourceDeviceUserClient *target, void *reference __unused,
    IOExternalMethodArguments *arguments __unused)
{
	IOService *device;

	IOLockLock(target->fLock);
	device = target->fDevice;
	if (device != NULL) {
		device->retain();
	}
	IOLockUnlock(target->fLock);
	if (device == NULL) {
		return kIOReturnOffline;
	}
	b2l_hidres_announce(device);
	device->release();
	return kIOReturnSuccess;
}

IOReturn
IOHIDResourceDeviceUserClient::_token(IOHIDResourceDeviceUserClient *target, void *reference __unused,
    IOExternalMethodArguments *arguments __unused)
{
	if (target->fTokens++ < 4) {
		IOLog("B2L HID RES: %s gives back a token nobody gave (method 5)\n", target->fWho);
	}
	return kIOReturnSuccess;
}

/* The service user space looks for by its class name. */
class IOHIDResource : public IOService {
	OSDeclareDefaultStructors(IOHIDResource);
public:
	virtual bool start(IOService *provider) APPLE_KEXT_OVERRIDE;
	virtual IOReturn newUserClient(task_t owningTask, void *securityID, UInt32 type, OSDictionary *properties,
	    IOUserClient **handler) APPLE_KEXT_OVERRIDE;
};
OSDefineMetaClassAndStructors(IOHIDResource, IOService);

bool
IOHIDResource::start(IOService *provider)
{
	if (!IOService::start(provider)) {
		return false;
	}
	setProperty("IOUserClientClass", "IOHIDResourceDeviceUserClient");
	return true;
}

IOReturn
IOHIDResource::newUserClient(task_t owningTask, void *securityID, UInt32 type, OSDictionary *properties __unused,
    IOUserClient **handler)
{
	IOHIDResourceDeviceUserClient *client;
	char who[32];

	who[0] = 0;
	proc_selfname(who, sizeof(who));
	if (type != 0) {
		IOLog("B2L HID RES: %s opens IOHIDResource with type %u: only 0 (a device) is known\n", who, (unsigned)type);
		return kIOReturnBadArgument;
	}
	client = OSTypeAlloc(IOHIDResourceDeviceUserClient);
	if (client == NULL) {
		return kIOReturnNoMemory;
	}
	if (!client->initWithTask(owningTask, securityID, type)) {
		client->release();
		return kIOReturnNotPrivileged;
	}
	if (!client->attach(this)) {
		client->release();
		return kIOReturnUnsupported;
	}
	if (!client->start(this)) {
		client->detach(this);
		client->release();
		return kIOReturnUnsupported;
	}
	*handler = client;
	return kIOReturnSuccess;
}

/* Called once, when the phone's own touch screen starts: IOHIDResource under the same provider, as on an iPhone. */
static void
b2l_hid_resource_publish(IOService *provider)
{
	IOHIDResource *resource;
	uint32_t wanted = 1;

	PE_parse_boot_argn("b2l_hid_resource", &wanted, sizeof(wanted));
	if (!wanted || provider == NULL) {
		IOLog("B2L HID RES: IOHIDResource left out (b2l_hid_resource=0)\n");
		return;
	}
	resource = OSTypeAlloc(IOHIDResource);
	if (resource == NULL) {
		return;
	}
	if (!resource->init() || !resource->attach(provider)) {
		IOLog("B2L HID RES: IOHIDResource not attached\n");
		resource->release();
		return;
	}
	if (!resource->start(provider)) {
		IOLog("B2L HID RES: IOHIDResource did not start\n");
		resource->detach(provider);
		resource->release();
		return;
	}
	resource->registerService();
	IOLog("B2L HID RES: IOHIDResource published: user space can make HID devices (CarPlay's touch screen, knob and buttons)\n");
	resource->release();            /* the registry keeps it */
}

#endif /* B2L_HID_RESOURCE_H */
