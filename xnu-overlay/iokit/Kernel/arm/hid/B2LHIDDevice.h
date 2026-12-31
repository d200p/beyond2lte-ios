/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * S10 port, round 177: game pads as iOS wants to find them (IOHIDDevice).
 *
 * bluetoothd hands a Bluetooth pad to the kernel as a HID device of its own
 * making (B2LHIDResource.h). On an iPhone the kernel then shows two objects:
 *  - an IOHIDDevice, which a program opens to read the pad's reports as they
 *    are and to send it reports (its motors, its lights) or ask it for one
 *    (its calibration). The program speaks through IOKit's IOHIDLib, that is
 *    through a user client of the class IOHIDLibUserClient;
 *  - below it an event service of the class AppleGCHIDUserEventDriver with the
 *    property GameControllerCategory: "ps5", "ps4", "xbox", "switch"... By
 *    that word the event system in backboardd picks one of iOS's plug-ins for
 *    pads (/System/Library/HIDPlugins/ServicePlugins); the plug-in goes up
 *    from the service to the IOHIDDevice, opens it, and makes the events that
 *    GameController.framework gives to games. The kernel makes none.
 * A pad that has no plug-in of its own is for gamecontrollerd: iOS starts it
 * when an IOHIDDevice of a pad appears; it opens a third object, the
 * IOGCDynamicDeviceProbe, asks its data base of pads about the device, and
 * accepts or refuses it. A device accepted gets an event service with the word
 * "dynamic", which the plug-in for generic pads takes. The probe is there for
 * every pad, also for those with a word of their own, as on an iPhone.
 * Only the pads made for iPhone (MFi) have their events made by the kernel:
 * an event service of the class IOHIDEventDriver with the word "mfi".
 *
 * This kernel had none of these classes, so a pad could pair but no game saw
 * it. Here they are, for pads alone (b2l_pad_is): keyboards, mice, and what
 * CarPlay makes of a car's screen and knob go the way they went before.
 *
 * What a program and IOHIDLibUserClient say to each other was read in Apple's
 * published source (IOHIDFamily-2238: IOHIDLibUserClient.h, IOHIDDeviceClass.m,
 * IOHIDQueueClass.mm) and checked against the libraries of iOS 27.2.1; what
 * gamecontrollerd asks the probe, only there. In this file's words:
 *  - the device is opened with type 0x484944; methods, by number: 1 open,
 *    2 close, 3 make a queue (answers its token), 4 end it, 5 and 6 put an
 *    element in it and take it out, 7 is it in, 8 and 9 start and stop it,
 *    10 the present values of elements, 11 set values, 12 get a report, 13 set
 *    one (type, id, milliseconds; both also asynchronous), 14 how many
 *    elements there are, 15 their list (0 the elements, 1 the whole reports),
 *    16 the port that says a queue has something, 17 give back the memory of
 *    a report, 18 there is room in the queue again;
 *  - a queue is memory mapped under its token: 8 bytes of state, then a
 *    shared data queue whose entries are element values (b2l_hide_entry);
 *  - the answer to an asynchronous "get a report" is its length and the
 *    address at which the kernel mapped it for the program;
 *  - the probe is opened with type 0: method 0 answers the device's IOKit
 *    handle, 1 refuses the device, 2 accepts it; then the program sets
 *    IOHIDDeviceForceInterfaceRematch on its connection to the device.
 * Not there, and refused: setting single values (11), and reading a feature
 * value from the pad by its element (10); every plug-in of iOS uses reports.
 *
 * The boot argument b2l_gamepad=0 leaves all this out: a pad is then the event
 * service without events that it was. Lines in the log begin with "B2L PAD".
 */
#ifndef B2L_HID_DEVICE_H
#define B2L_HID_DEVICE_H

#include <kern/task.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODataQueueShared.h>

extern "C" {
#include "b2l_hid_elements.h"
}

#define B2L_PAD_OPEN_TYPE       0x484944u       /* kIOHIDLibUserClientConnectManager */
#define B2L_PAD_REPORT_MAX      (B2L_HIDE_BITS / 8)
#define B2L_PAD_QUEUES          8u              /* of one program */
#define B2L_PAD_QUEUE_BYTES     32768u
#define B2L_PAD_QUEUE_MOST      131072u         /* IOHIDFamily's limit for a program without a permit */
#define B2L_PAD_TOKEN           200u            /* the first queue's token, as in IOHIDFamily */
#define B2L_PAD_MAPS            32u             /* reports mapped for a program and not given back */
#define B2L_PAD_READERS         8u              /* programs that have one pad open */

class IOHIDUserDevice;
class IOHIDLibUserClient;

static SInt32 gB2LPadRefused;           /* lines said about programs refused; a program may try for ever */
#define B2L_PAD_SAY_REFUSED     8

/* A question for whoever made the device, answered by B2LHIDResource.h. */
struct b2l_pad_question {
	bool out;                       /* a report for the pad; else one is wanted from it */
	uint32_t type, id;              /* IOHIDReportType; the report's id */
	uint32_t timeout;               /* milliseconds; 0: the usual */
	uint8_t *bytes;                 /* the report, or room for it */
	uint32_t length;                /* its size, or the room; after an answer the size that came */
	IOHIDLibUserClient *reader;     /* whom to tell when the answer comes; NULL: wait for it here */
	io_user_reference_t *reference;
};
static IOReturn b2l_hidres_ask(IOService *owner, struct b2l_pad_question *question);

static bool
b2l_pad_wanted(void)
{
	uint32_t wanted = 1;

	PE_parse_boot_argn("b2l_gamepad", &wanted, sizeof(wanted));
	return wanted != 0;
}

/* The name programs look for. */
class IOHIDDevice : public IOService {
	OSDeclareDefaultStructors(IOHIDDevice);
};
OSDefineMetaClassAndStructors(IOHIDDevice, IOService);

/* The event service under a pad: the class name says who makes the events. */
class IOHIDEventDriver : public IOHIDEventService {
	OSDeclareDefaultStructors(IOHIDEventDriver);
public:
	bool startFor(IOHIDUserDevice *device, const char *category, struct b2l_mfi *mfi);
	void moved(const struct b2l_hide *elements, const uint32_t *values, uint64_t when);
	virtual void free(void) APPLE_KEXT_OVERRIDE;
	const char *category(void) { return fCategory; }
protected:
	virtual UInt32 getPrimaryUsagePage() APPLE_KEXT_OVERRIDE { return 1; }
	virtual UInt32 getPrimaryUsage() APPLE_KEXT_OVERRIDE { return 5; }
	virtual OSString *getTransport() APPLE_KEXT_OVERRIDE { return OSString::withCString("Bluetooth"); }
private:
	const char *fCategory;
	struct b2l_mfi *fMfi;
};
OSDefineMetaClassAndStructors(IOHIDEventDriver, IOHIDEventService);

class AppleGCHIDUserEventDriver : public IOHIDEventDriver {
	OSDeclareDefaultStructors(AppleGCHIDUserEventDriver);
};
OSDefineMetaClassAndStructors(AppleGCHIDUserEventDriver, IOHIDEventDriver);

/* gamecontrollerd's way to a pad. */
class IOGCDynamicDeviceProbe : public IOService {
	OSDeclareDefaultStructors(IOGCDynamicDeviceProbe);
public:
	virtual IOReturn newUserClient(task_t owningTask, void *securityID, UInt32 type, OSDictionary *properties,
	    IOUserClient **handler) APPLE_KEXT_OVERRIDE;
};
OSDefineMetaClassAndStructors(IOGCDynamicDeviceProbe, IOService);

class IOGCDynamicDeviceProbeUserClient : public IOUserClient2022 {
	OSDeclareDefaultStructors(IOGCDynamicDeviceProbeUserClient);
public:
	virtual bool initWithTask(task_t owningTask, void *securityID, UInt32 type) APPLE_KEXT_OVERRIDE;
	virtual bool start(IOService *provider) APPLE_KEXT_OVERRIDE;
	virtual void free(void) APPLE_KEXT_OVERRIDE;
	virtual IOReturn clientClose(void) APPLE_KEXT_OVERRIDE;
	virtual IOReturn externalMethod(uint32_t selector, IOExternalMethodArgumentsOpaque *args) APPLE_KEXT_OVERRIDE;
private:
	static const IOExternalMethodDispatch2022 sMethods[3];
	static IOReturn _device(IOGCDynamicDeviceProbeUserClient *target, void *reference, IOExternalMethodArguments *arguments);
	static IOReturn _refuse(IOGCDynamicDeviceProbeUserClient *target, void *reference, IOExternalMethodArguments *arguments);
	static IOReturn _accept(IOGCDynamicDeviceProbeUserClient *target, void *reference, IOExternalMethodArguments *arguments);
	task_t fTask;
	IOHIDUserDevice *fDevice;
};
OSDefineMetaClassAndStructors(IOGCDynamicDeviceProbeUserClient, IOUserClient2022);

/* The pad. */
class IOHIDUserDevice : public IOHIDDevice {
	OSDeclareDefaultStructors(IOHIDUserDevice);
public:
	bool initWithProperties(OSDictionary *properties, struct b2l_hide_dev *read);
	virtual bool start(IOService *provider) APPLE_KEXT_OVERRIDE;
	virtual void free(void) APPLE_KEXT_OVERRIDE;
	virtual bool matchPropertyTable(OSDictionary *table) APPLE_KEXT_OVERRIDE;
	virtual IOReturn newUserClient(task_t owningTask, void *securityID, UInt32 type, OSDictionary *properties,
	    IOUserClient **handler) APPLE_KEXT_OVERRIDE;
	/* What the maker of the device calls. */
	void report(uint64_t timestamp, const uint8_t *bytes, size_t length);
	void letGo(void);
	void announce(void);
	void describe(const char *who);
	/* What its programs call. */
	bool addReader(IOHIDLibUserClient *reader);
	void removeReader(IOHIDLibUserClient *reader);
	IOReturn ask(struct b2l_pad_question *question);
	IOReturn present(uint32_t cookie, uint8_t *to, uint32_t room, uint32_t *size);
	void accept(void);
	IOReturn rematch(void);
	const struct b2l_hide *elements(uint32_t *count) { *count = fRead->elements; return fElements; }
	uint32_t inputBytes(void) { return fMost[B2L_HIDE_IN]; }
	OSDictionary *given(void) { return fGiven; }
private:
	bool matchPairs(OSDictionary *table);
	void drive(const char *category);
	IOLock *fLock;
	OSDictionary *fGiven;
	struct b2l_hide_dev *fRead;
	struct b2l_hide *fElements;
	uint32_t *fValues;
	uint32_t fRoom, fWords, fTurn;
	uint32_t fMost[3];              /* bytes of the longest report of each kind */
	uint32_t fDescriptorBytes, fVendor, fProduct;
	uint64_t fWhen;                 /* of the last report */
	uint8_t fNews[B2L_HIDE_ELEMENTS / 8];
	IOHIDLibUserClient *fReaders[B2L_PAD_READERS];
	IOHIDEventDriver *fDriver;
	IOGCDynamicDeviceProbe *fProbe;
	uint64_t fReports, fUnknown, fShort, fAsked, fFailed;
	bool fAnnounced, fGone, fAccepted;
};
OSDefineMetaClassAndStructors(IOHIDUserDevice, IOHIDDevice);

/* A program's queue: a shared data queue with 8 bytes of state before it. */
class B2LPadQueue : public IOSharedDataQueue {
	OSDeclareDefaultStructors(B2LPadQueue);
public:
	static B2LPadQueue *withRoom(UInt32 size);
	virtual OSPtr<IOMemoryDescriptor> getMemoryDescriptor() APPLE_KEXT_OVERRIDE;
	bool put(void *entry, uint32_t size);
	bool has(uint32_t cookie) { return (fWants[cookie >> 3] >> (cookie & 7)) & 1; }
	void want(uint32_t cookie, bool yes);
	bool fStarted;
	uint64_t fLost;
	mach_port_t fPort;
protected:
	virtual void free() APPLE_KEXT_OVERRIDE;
private:
	uint64_t *fState;
	uint8_t fWants[B2L_HIDE_ELEMENTS / 8];
};
OSDefineMetaClassAndStructors(B2LPadQueue, IOSharedDataQueue);

/* The connection of a program that opened the pad. */
class IOHIDLibUserClient : public IOUserClient2022 {
	OSDeclareDefaultStructors(IOHIDLibUserClient);
public:
	virtual bool initWithTask(task_t owningTask, void *securityID, UInt32 type) APPLE_KEXT_OVERRIDE;
	virtual bool start(IOService *provider) APPLE_KEXT_OVERRIDE;
	virtual void stop(IOService *provider) APPLE_KEXT_OVERRIDE;
	virtual void free(void) APPLE_KEXT_OVERRIDE;
	virtual IOReturn clientClose(void) APPLE_KEXT_OVERRIDE;
	virtual IOService *getService(void) APPLE_KEXT_OVERRIDE;
	virtual IOReturn setProperties(OSObject *properties) APPLE_KEXT_OVERRIDE;
	virtual IOReturn clientMemoryForType(UInt32 type, IOOptionBits *options, IOMemoryDescriptor **memory) APPLE_KEXT_OVERRIDE;
	virtual IOReturn externalMethod(uint32_t selector, IOExternalMethodArgumentsOpaque *args) APPLE_KEXT_OVERRIDE;
	void deliver(const struct b2l_hide *elements, uint32_t count, const uint32_t *values, const uint8_t *news, int id,
	    const uint8_t *bytes, uint32_t length, uint64_t when, uint32_t turn);
	void answered(OSAsyncReference64 reference, IOReturn result, bool out, const uint8_t *bytes, uint32_t length);
private:
	enum { kMethods = 19 };
	static const IOExternalMethodDispatch2022 sMethods[kMethods];
#define B2L_PAD_METHOD(name) \
	static IOReturn name(IOHIDLibUserClient *target, void *reference, IOExternalMethodArguments *arguments)
	B2L_PAD_METHOD(_open);
	B2L_PAD_METHOD(_close);
	B2L_PAD_METHOD(_make);
	B2L_PAD_METHOD(_end);
	B2L_PAD_METHOD(_add);
	B2L_PAD_METHOD(_remove);
	B2L_PAD_METHOD(_in);
	B2L_PAD_METHOD(_start);
	B2L_PAD_METHOD(_stop);
	B2L_PAD_METHOD(_values);
	B2L_PAD_METHOD(_setValues);
	B2L_PAD_METHOD(_get);
	B2L_PAD_METHOD(_set);
	B2L_PAD_METHOD(_count);
	B2L_PAD_METHOD(_list);
	B2L_PAD_METHOD(_port);
	B2L_PAD_METHOD(_giveBack);
	B2L_PAD_METHOD(_room);
	B2L_PAD_METHOD(_valid);
#undef B2L_PAD_METHOD
	B2LPadQueue *queueLocked(uint64_t token);
	IOReturn element(IOExternalMethodArguments *arguments, int what);
	void leave(void);
	IOLock *fLock;
	task_t fTask;
	IOHIDUserDevice *fDevice;
	B2LPadQueue *fQueue[B2L_PAD_QUEUES];
	IOMemoryMap *fMap[B2L_PAD_MAPS];
	uint8_t *fEntry;
	uint32_t fEntryRoom, fWantCount, fWantSize;
	bool fOpened, fListed, fLeft;
	char fWho[32];
};
OSDefineMetaClassAndStructors(IOHIDLibUserClient, IOUserClient2022);

/* ---- the event service ---- */

bool
IOHIDEventDriver::startFor(IOHIDUserDevice *device, const char *category, struct b2l_mfi *mfi)
{
	static const char *const made[] = {
		kIOHIDDeviceUsagePairsKey, kIOHIDPrimaryUsagePageKey, kIOHIDPrimaryUsageKey, kIOHIDVirtualHIDevice,
		kIOHIDMaxInputReportSizeKey, kIOHIDMaxOutputReportSizeKey, kIOHIDMaxFeatureReportSizeKey,
	};
	OSCollectionIterator *each;
	OSObject *next;

	fCategory = category;
	fMfi = mfi;                     /* ours from here on, also when this fails */
	if (!IOHIDEventService::start(device)) {
		return false;
	}
	/* The device's own properties, but for what says how it is opened. */
	setProperty(kIOHIDBuiltInKey, kOSBooleanFalse);
	each = OSCollectionIterator::withCollection(device->given());
	while (each != NULL && (next = each->getNextObject()) != NULL) {
		const OSSymbol *key = OSDynamicCast(OSSymbol, next);

		if (key != NULL && !key->isEqualTo("HIDServiceSupport") && !key->isEqualTo("IOUserClientClass") &&
		    !key->isEqualTo("IOCFPlugInTypes")) {
			setProperty(key, device->given()->getObject(key));
		}
	}
	OSSafeReleaseNULL(each);
	for (unsigned i = 0; i < sizeof(made) / sizeof(made[0]); i++) {
		OSObject *value = device->copyProperty(made[i]);

		if (value != NULL) {
			setProperty(made[i], value);
			value->release();
		}
	}
	setProperty("GameControllerSupport", kOSBooleanTrue);
	setProperty("GameControllerCategory", category);
	if (fMfi != NULL) {
		setProperty(kIOHIDGameControllerTypeKey, kIOHIDGameControllerTypeExtended, 32);
	}
	return true;
}

void
IOHIDEventDriver::free(void)
{
	if (fMfi != NULL) {
		IOFreeData(fMfi, sizeof(*fMfi));
		fMfi = NULL;
	}
	IOHIDEventService::free();
}

/* A pad made for iPhone moved: the event of a game pad with its two sticks, and its menu button as the key it is. */
void
IOHIDEventDriver::moved(const struct b2l_hide *elements, const uint32_t *values, uint64_t when)
{
	const int32_t *v;
	int news;

	if (fMfi == NULL || (news = b2l_mfi_take(fMfi, elements, values)) == 0) {
		return;
	}
	v = fMfi->now;
	if ((news & 1) != 0) {
		const int32_t *b = &v[B2L_MFI_B1 - 1];          /* b[1] is button 1 */
		IOHIDEvent *event = IOHIDEvent::extendedGameControllerEvent(when, v[B2L_MFI_UP], v[B2L_MFI_DOWN], v[B2L_MFI_LEFT],
		    v[B2L_MFI_RIGHT], b[3], b[4], b[1], b[2], b[5], b[6], b[7], b[8], v[B2L_MFI_X], v[B2L_MFI_Y], v[B2L_MFI_Z],
		    v[B2L_MFI_RZ]);

		if (event != NULL) {
			event->setIntegerValue(kIOHIDEventFieldGameControllerThumbstickButtonLeft, b[9] != 0);
			event->setIntegerValue(kIOHIDEventFieldGameControllerThumbstickButtonRight, b[10] != 0);
			dispatchEvent(event);
			event->release();
		}
	}
	if ((news & 2) != 0) {
		IOHIDEvent *event = IOHIDEvent::keyboardEvent(when, 0xc, 0x223, v[B2L_MFI_HOME] != 0);

		if (event != NULL) {
			dispatchEvent(event);
			event->release();
		}
	}
}

/* ---- the pad ---- */

/* read comes from b2l_pad_read, and is the device's when this succeeds. */
bool
IOHIDUserDevice::initWithProperties(OSDictionary *properties, struct b2l_hide_dev *read)
{
	OSData *descriptor = OSDynamicCast(OSData, properties->getObject(kIOHIDReportDescriptorKey));
	OSNumber *number;

	if (descriptor == NULL || !IOHIDDevice::init()) {
		return false;
	}
	fDescriptorBytes = descriptor->getLength();
	fRoom = read->elements;
	fWords = read->words + 1;
	fElements = (struct b2l_hide *)IOMallocZeroData(fRoom * sizeof(*fElements));
	fValues = (uint32_t *)IOMallocZeroData(fWords * sizeof(uint32_t));
	if (fElements == NULL || fValues == NULL ||
	    b2l_hide_read(read, (const uint8_t *)descriptor->getBytesNoCopy(), fDescriptorBytes, fElements, fRoom) != 0 ||
	    read->elements > fRoom || read->words >= fWords) {
		return false;
	}
	for (unsigned kind = 0; kind < 3; kind++) {
		for (unsigned id = 0; id < 256; id++) {
			const uint32_t bytes = (read->bits[kind][id] + 7) / 8;

			if (read->seen[id] && bytes > fMost[kind] && bytes > (read->with_ids ? 1u : 0u)) {
				fMost[kind] = bytes;
			}
		}
	}
	number = OSDynamicCast(OSNumber, properties->getObject(kIOHIDVendorIDKey));
	fVendor = number != NULL ? number->unsigned32BitValue() : 0;
	number = OSDynamicCast(OSNumber, properties->getObject(kIOHIDProductIDKey));
	fProduct = number != NULL ? number->unsigned32BitValue() : 0;
	properties->retain();
	fGiven = properties;
	fRead = read;
	return true;
}

/* The way to IOKit's plug-in for HID devices: the three kinds it is asked for, as an iPhone's IOHIDFamily says them. */
static OSDictionary *
b2l_pad_plugins(void)
{
	static const char *const kinds[] = {
		"40A57A4E-26A0-11D8-9295-000A958A2C78", "7DDEECA8-A7B4-11DA-8A0E-0014519758EF",
		"FA12FA38-6F1A-11D4-BA0C-0005028F18D5",
	};
	OSDictionary *types = OSDictionary::withCapacity(3);
	OSString *where = OSString::withCString("IOHIDFamily.kext/PlugIns/IOHIDLib.plugin");

	for (unsigned i = 0; types != NULL && where != NULL && i < 3; i++) {
		types->setObject(kinds[i], where);
	}
	OSSafeReleaseNULL(where);
	return types;
}

/* The usages of the top collections, as programs look for them. */
static OSArray *
b2l_pad_pairs(const struct b2l_hide *e, uint32_t n)
{
	OSArray *pairs = OSArray::withCapacity(2);

	for (uint32_t i = 1; pairs != NULL && i < n; i++) {
		OSDictionary *pair;
		OSNumber *page, *usage;

		if (e[i].type != B2L_HIDE_COLLECTION || e[i].parent != 0) {
			continue;
		}
		pair = OSDictionary::withCapacity(2);
		page = OSNumber::withNumber(e[i].page, 32);
		usage = OSNumber::withNumber(e[i].usage, 32);
		if (pair != NULL && page != NULL && usage != NULL) {
			pair->setObject(kIOHIDDeviceUsagePageKey, page);
			pair->setObject(kIOHIDDeviceUsageKey, usage);
			pairs->setObject(pair);
		}
		OSSafeReleaseNULL(pair);
		OSSafeReleaseNULL(page);
		OSSafeReleaseNULL(usage);
	}
	return pairs;
}

bool
IOHIDUserDevice::start(IOService *provider)
{
	OSCollectionIterator *each;
	OSDictionary *plugins = b2l_pad_plugins();
	OSObject *next;
	OSArray *pairs;

	fLock = IOLockAlloc();
	if (fLock == NULL || plugins == NULL || !IOHIDDevice::start(provider)) {
		OSSafeReleaseNULL(plugins);
		return false;
	}
	setProperty(kIOHIDBuiltInKey, kOSBooleanFalse);
	setProperty(kIOHIDVirtualHIDevice, kOSBooleanTrue);     /* what IOHIDFamily says of a device that does not say */
	setProperty(kIOHIDPrimaryUsagePageKey, fRead->page, 32);
	setProperty(kIOHIDPrimaryUsageKey, fRead->usage, 32);
	pairs = b2l_pad_pairs(fElements, fRead->elements);
	if (pairs != NULL) {
		setProperty(kIOHIDDeviceUsagePairsKey, pairs);
		pairs->release();
	}
	each = OSCollectionIterator::withCollection(fGiven);
	while (each != NULL && (next = each->getNextObject()) != NULL) {
		const OSSymbol *key = OSDynamicCast(OSSymbol, next);

		if (key != NULL) {
			setProperty(key, fGiven->getObject(key));
		}
	}
	OSSafeReleaseNULL(each);
	setProperty(kIOHIDMaxInputReportSizeKey, fMost[B2L_HIDE_IN], 32);
	setProperty(kIOHIDMaxOutputReportSizeKey, fMost[B2L_HIDE_OUT], 32);
	setProperty(kIOHIDMaxFeatureReportSizeKey, fMost[B2L_HIDE_FEAT], 32);
	setProperty("IOCFPlugInTypes", plugins);
	setProperty("IOUserClientClass", "IOHIDLibUserClient");
	setProperty("HIDDefaultBehavior", kOSBooleanTrue);
	plugins->release();
	OSIncrementAtomic(&gB2LHIDResDevices);
	return true;
}

void
IOHIDUserDevice::free(void)
{
	if (fLock != NULL) {
		if (getProperty("HIDDefaultBehavior") != NULL) {        /* it had started */
			OSDecrementAtomic(&gB2LHIDResDevices);
		}
		IOLockFree(fLock);
		fLock = NULL;
	}
	OSSafeReleaseNULL(fDriver);
	OSSafeReleaseNULL(fProbe);
	if (fElements != NULL) {
		IOFreeData(fElements, fRoom * sizeof(*fElements));
		fElements = NULL;
	}
	if (fValues != NULL) {
		IOFreeData(fValues, fWords * sizeof(uint32_t));
		fValues = NULL;
	}
	if (fRead != NULL) {
		IOFreeData(fRead, sizeof(*fRead));
		fRead = NULL;
	}
	OSSafeReleaseNULL(fGiven);
	IOHIDDevice::free();
}

/* Is one of the usages a program looks for one of the device's? */
bool
IOHIDUserDevice::matchPairs(OSDictionary *table)
{
	OSObject *mine = copyProperty(kIOHIDDeviceUsagePairsKey);
	OSArray *have = OSDynamicCast(OSArray, mine);
	OSArray *wanted = OSDynamicCast(OSArray, table->getObject(kIOHIDDeviceUsagePairsKey));
	const unsigned many = wanted != NULL ? wanted->getCount() : 1;
	bool found = false;

	if (wanted == NULL && table->getObject(kIOHIDDeviceUsageKey) == NULL && table->getObject(kIOHIDDeviceUsagePageKey) == NULL) {
		OSSafeReleaseNULL(mine);
		return true;                            /* it does not ask */
	}
	for (unsigned w = 0; have != NULL && w < many && !found; w++) {
		OSDictionary *one = wanted != NULL ? OSDynamicCast(OSDictionary, wanted->getObject(w)) : table;

		for (unsigned h = 0; one != NULL && h < have->getCount() && !found; h++) {
			OSDictionary *pair = OSDynamicCast(OSDictionary, have->getObject(h));

			if (pair != NULL) {
				OSObject *page = one->getObject(kIOHIDDeviceUsagePageKey), *usage = one->getObject(kIOHIDDeviceUsageKey);

				found = (page == NULL || page->isEqualTo(pair->getObject(kIOHIDDeviceUsagePageKey))) &&
				    (usage == NULL || usage->isEqualTo(pair->getObject(kIOHIDDeviceUsageKey)));
			}
		}
	}
	OSSafeReleaseNULL(mine);
	return found;
}

/* A program that looks for a keyboard, or for one maker's device, must not find a pad. */
bool
IOHIDUserDevice::matchPropertyTable(OSDictionary *table)
{
	static const char *const keys[] = {
		kIOHIDTransportKey, kIOHIDVendorIDKey, kIOHIDProductIDKey, kIOHIDVersionNumberKey, kIOHIDManufacturerKey, kIOHIDProductKey,
		kIOHIDSerialNumberKey, kIOHIDLocationIDKey, kIOHIDPrimaryUsageKey, kIOHIDPrimaryUsagePageKey,
	};

	if (!IOHIDDevice::matchPropertyTable(table)) {
		return false;
	}
	for (unsigned i = 0; i < sizeof(keys) / sizeof(keys[0]); i++) {
		if (!compareProperty(table, keys[i])) {
			return false;
		}
	}
	return matchPairs(table);
}

IOReturn
IOHIDUserDevice::newUserClient(task_t owningTask, void *securityID, UInt32 type, OSDictionary *properties __unused,
    IOUserClient **handler)
{
	IOHIDLibUserClient *client;

	if (type != B2L_PAD_OPEN_TYPE) {
		return kIOReturnUnsupported;
	}
	client = OSTypeAlloc(IOHIDLibUserClient);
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

/* What was made: sizes and counts, the maker's and the model's numbers, never a name or an address. */
void
IOHIDUserDevice::describe(const char *who)
{
	const char *category = b2l_pad_category(fVendor, fProduct);

	IOLog("B2L PAD: %s made pad 0x%llx, maker 0x%04x model 0x%04x, usage %x:%x, descriptor of %u bytes: %u elements in %u "
	    "collections, %u reports, the longest %u bytes in, %u out, %u feature; iOS has %s%s\n", who, getRegistryEntryID(),
	    (unsigned)fVendor, (unsigned)fProduct, (unsigned)fRead->page, (unsigned)fRead->usage, (unsigned)fDescriptorBytes,
	    (unsigned)fRead->elements, (unsigned)fRead->collections - 1, (unsigned)fRead->reports, (unsigned)fMost[B2L_HIDE_IN],
	    (unsigned)fMost[B2L_HIDE_OUT], (unsigned)fMost[B2L_HIDE_FEAT], category != NULL ? "a plug-in for it: " :
	    "no plug-in of its own for it", category != NULL ? category : "");
}

/* The event service of a pad, in the place of the one it had. */
void
IOHIDUserDevice::drive(const char *category)
{
	IOHIDEventDriver *driver = NULL, *before;
	struct b2l_mfi *mfi = NULL;
	bool good = false;

	if (category == NULL) {
		mfi = (struct b2l_mfi *)IOMallocZeroData(sizeof(*mfi));
		if (mfi == NULL || !b2l_mfi_find(mfi, fElements, fRead->elements)) {
			if (mfi != NULL) {
				IOFreeData(mfi, sizeof(*mfi));
			}
			return;                         /* gamecontrollerd may know it */
		}
		driver = OSTypeAlloc(IOHIDEventDriver);
	} else {
		driver = OSTypeAlloc(AppleGCHIDUserEventDriver);
	}
	if (driver == NULL || !driver->init()) {
		if (mfi != NULL) {
			IOFreeData(mfi, sizeof(*mfi));
		}
		OSSafeReleaseNULL(driver);
		return;
	}
	if (driver->attach(this)) {
		good = driver->startFor(this, category != NULL ? category : "mfi", mfi);
		mfi = NULL;
		if (!good) {
			driver->detach(this);
		}
	}
	if (mfi != NULL) {
		IOFreeData(mfi, sizeof(*mfi));
	}
	if (!good) {
		IOLog("B2L PAD: pad 0x%llx: no event service\n", getRegistryEntryID());
		driver->release();
		return;
	}
	IOLockLock(fLock);
	before = fDriver;
	good = !fGone;
	fDriver = good ? driver : NULL;
	if (good) {
		driver->retain();
	}
	IOLockUnlock(fLock);
	if (before != NULL) {
		before->terminate();
		before->release();
	}
	if (good) {
		driver->registerService();
		IOLog("B2L PAD: pad 0x%llx has the event service 0x%llx, \"%s\"\n", getRegistryEntryID(), driver->getRegistryEntryID(),
		    driver->category());
	} else {
		driver->terminate();
	}
	driver->release();
}

void
IOHIDUserDevice::announce(void)
{
	IOGCDynamicDeviceProbe *probe;
	bool first;

	IOLockLock(fLock);
	first = !fAnnounced && !fGone;
	fAnnounced = true;
	IOLockUnlock(fLock);
	if (!first) {
		return;
	}
	registerService();
	drive(b2l_pad_category(fVendor, fProduct));
	probe = OSTypeAlloc(IOGCDynamicDeviceProbe);
	if (probe != NULL && probe->init() && probe->attach(this)) {
		if (probe->start(this)) {
			IOLockLock(fLock);
			fProbe = probe;
			probe->retain();
			IOLockUnlock(fLock);
			probe->registerService();
		} else {
			probe->detach(this);
		}
	}
	OSSafeReleaseNULL(probe);
}

/* gamecontrollerd knows the pad. Its event service changes when the program asks for it. */
void
IOHIDUserDevice::accept(void)
{
	IOLockLock(fLock);
	fAccepted = true;
	IOLockUnlock(fLock);
	setProperty("GameControllerSupportedHIDDevice", kOSBooleanTrue);
	setProperty("GameControllerCategory", "dynamic");
}

IOReturn
IOHIDUserDevice::rematch(void)
{
	bool accepted, gone;

	IOLockLock(fLock);
	accepted = fAccepted;
	gone = fGone;
	IOLockUnlock(fLock);
	if (gone) {
		return kIOReturnOffline;
	}
	drive(accepted ? "dynamic" : b2l_pad_category(fVendor, fProduct));
	return kIOReturnSuccess;
}

bool
IOHIDUserDevice::addReader(IOHIDLibUserClient *reader)
{
	bool added = false;

	IOLockLock(fLock);
	for (unsigned i = 0; !fGone && !added && i < B2L_PAD_READERS; i++) {
		if (fReaders[i] == NULL) {
			fReaders[i] = reader;           /* no reference: it takes itself out before it ends */
			added = true;
		}
	}
	IOLockUnlock(fLock);
	return added;
}

void
IOHIDUserDevice::removeReader(IOHIDLibUserClient *reader)
{
	IOLockLock(fLock);
	for (unsigned i = 0; i < B2L_PAD_READERS; i++) {
		if (fReaders[i] == reader) {
			fReaders[i] = NULL;
		}
	}
	IOLockUnlock(fLock);
}

/* A report of the pad: the new values, then every program's queue. The device's lock comes before a program's. */
void
IOHIDUserDevice::report(uint64_t timestamp, const uint8_t *bytes, size_t length)
{
	IOHIDEventDriver *driver = NULL;
	uint64_t count;
	unsigned told = 0;
	int id;

	IOLockLock(fLock);
	if (fGone) {
		IOLockUnlock(fLock);
		return;
	}
	count = ++fReports;
	id = b2l_hide_check(fRead, bytes, length);
	if (id >= 0) {
		bzero(fNews, sizeof(fNews));
		fWhen = timestamp;
		fTurn += 2;                     /* even: the value is whole */
		for (uint32_t i = fRead->collections; i < fRead->elements; i++) {
			const struct b2l_hide *e = &fElements[i];

			if ((e->type == B2L_HIDE_MISC || e->type == B2L_HIDE_BUTTON) && !e->whole && e->report == (uint32_t)id &&
			    b2l_hide_take(e, bytes, length, fValues)) {
				fNews[i >> 3] |= (uint8_t)(1u << (i & 7));
			}
		}
		for (unsigned i = 0; i < B2L_PAD_READERS; i++) {
			if (fReaders[i] != NULL) {
				fReaders[i]->deliver(fElements, fRead->elements, fValues, fNews, id, bytes, (uint32_t)length, timestamp,
				    fTurn);
				told++;
			}
		}
		driver = fDriver;
		if (driver != NULL) {
			driver->moved(fElements, fValues, timestamp);
		}
	} else if (id == -1) {
		fUnknown++;
	} else {
		fShort++;
	}
	IOLockUnlock(fLock);
	if (count <= 3 || (id < 0 && fUnknown + fShort <= 4)) {
		IOLog("B2L PAD: pad 0x%llx report %llu of %u bytes: %s, %u programs read it\n", getRegistryEntryID(), count,
		    (unsigned)length, id >= 0 ? "good" : id == -1 ? "an id the descriptor has not" : "shorter than the descriptor says", told);
	}
}

/* The pad goes: nobody waits for it any more. */
void
IOHIDUserDevice::letGo(void)
{
	IOHIDEventDriver *driver;
	IOGCDynamicDeviceProbe *probe;
	bool first;

	IOLockLock(fLock);
	first = !fGone;
	fGone = true;
	driver = fDriver;
	fDriver = NULL;
	probe = fProbe;
	fProbe = NULL;
	IOLockUnlock(fLock);
	OSSafeReleaseNULL(driver);              /* they end with the device, which is theirs in the registry */
	OSSafeReleaseNULL(probe);
	if (first) {
		IOLog("B2L PAD: pad 0x%llx goes after %llu reports, %llu of an unknown id, %llu too short; %llu asked of it, %llu not "
		    "answered or refused\n", getRegistryEntryID(), fReports, fUnknown, fShort, fAsked, fFailed);
	}
}

/* Asks the pad through whoever made the device. No lock is held while it waits. */
IOReturn
IOHIDUserDevice::ask(struct b2l_pad_question *question)
{
	IOService *owner = NULL;
	IOReturn result;
	uint64_t count, failed;
	const uint32_t id = question->id, length = question->length;
	const bool out = question->out;

	IOLockLock(fLock);
	if (!fGone && (owner = getProvider()) != NULL) {
		owner->retain();
	}
	count = ++fAsked;
	IOLockUnlock(fLock);
	result = owner != NULL ? b2l_hidres_ask(owner, question) : kIOReturnOffline;
	OSSafeReleaseNULL(owner);
	IOLockLock(fLock);
	failed = result != kIOReturnSuccess ? ++fFailed : 0;
	IOLockUnlock(fLock);
	if (count <= 6 || (failed != 0 && failed <= 6)) {
		IOLog("B2L PAD: pad 0x%llx: %s report %u of %u bytes: 0x%x\n", getRegistryEntryID(), out ? "set" : "get", (unsigned)id,
		    (unsigned)length, (unsigned)result);
	}
	return result;
}

/* An element's value as it is now, in the form of a queue's entry. */
IOReturn
IOHIDUserDevice::present(uint32_t cookie, uint8_t *to, uint32_t room, uint32_t *size)
{
	const struct b2l_hide *e;
	IOReturn result = kIOReturnSuccess;
	uint32_t zero = 0;

	*size = 0;
	IOLockLock(fLock);
	if (fGone) {
		result = kIOReturnOffline;
	} else if (cookie >= fRead->elements || fElements[cookie].type == B2L_HIDE_COLLECTION) {
		result = kIOReturnBadArgument;
	} else {
		e = &fElements[cookie];
		if ((e->type == B2L_HIDE_MISC || e->type == B2L_HIDE_BUTTON) && !e->whole) {
			*size = b2l_hide_entry(cookie, fWhen, fTurn, &fValues[e->value], (e->bits + 7) / 8, to, room);
		} else if (e->type == B2L_HIDE_NULL) {
			*size = b2l_hide_entry(cookie, fWhen, fTurn, &zero, 0, to, room);
		} else {
			result = kIOReturnUnsupported;  /* an output or feature value: only as a report */
		}
		if (result == kIOReturnSuccess && *size == 0) {
			result = kIOReturnBadArgument;
		}
	}
	IOLockUnlock(fLock);
	return result;
}

/* ---- the queue ---- */

B2LPadQueue *
B2LPadQueue::withRoom(UInt32 size)
{
	B2LPadQueue *queue = OSTypeAlloc(B2LPadQueue);

	if (queue == NULL) {
		return NULL;
	}
	if (!queue->initWithCapacity(size + sizeof(uint64_t))) {
		queue->release();
		return NULL;
	}
	/* The state takes the first 8 bytes, the queue begins after it: IOKit's layout. */
	queue->fState = (uint64_t *)(void *)queue->dataQueue;
	*queue->fState = 0;
	queue->dataQueue = (IODataQueueMemory *)(void *)(queue->fState + 1);
	queue->setQueueSize(size);
	queue->dataQueue->queueSize = size;
	queue->dataQueue->head = 0;
	queue->dataQueue->tail = 0;
	return queue;
}

void
B2LPadQueue::free()
{
	if (fState != NULL) {                   /* as it was allocated, for whoever frees it */
		setQueueSize(getQueueSize() + sizeof(uint64_t));
		dataQueue = (IODataQueueMemory *)(void *)fState;
		fState = NULL;
	}
	IOSharedDataQueue::free();
}

OSPtr<IOMemoryDescriptor>
B2LPadQueue::getMemoryDescriptor()
{
	return fState == NULL ? NULL : IOMemoryDescriptor::withAddress(fState, sizeof(uint64_t) + getQueueSize() +
	           DATA_QUEUE_MEMORY_HEADER_SIZE + DATA_QUEUE_MEMORY_APPENDIX_SIZE, kIODirectionOutIn);
}

bool
B2LPadQueue::put(void *entry, uint32_t size)
{
	if (enqueue(entry, size)) {
		return true;
	}
	fLost++;
	sendDataAvailableNotification();        /* full: perhaps the program missed the last word */
	return false;
}

void
B2LPadQueue::want(uint32_t cookie, bool yes)
{
	if (yes) {
		fWants[cookie >> 3] |= (uint8_t)(1u << (cookie & 7));
	} else {
		fWants[cookie >> 3] &= (uint8_t)~(1u << (cookie & 7));
	}
}

/* ---- a program's connection ---- */

/* Scalars in, structure in (any size where it says so), scalars out, structure out, may be asynchronous. */
const IOExternalMethodDispatch2022 IOHIDLibUserClient::sMethods[IOHIDLibUserClient::kMethods] = {
	{ (IOExternalMethodAction) &IOHIDLibUserClient::_valid, 0, 0, 2, 0, false },
	{ (IOExternalMethodAction) &IOHIDLibUserClient::_open, 1, 0, 0, 0, false },
	{ (IOExternalMethodAction) &IOHIDLibUserClient::_close, 0, 0, 0, 0, false },
	{ (IOExternalMethodAction) &IOHIDLibUserClient::_make, 2, 0, 1, 0, false },
	{ (IOExternalMethodAction) &IOHIDLibUserClient::_end, 1, 0, 0, 0, false },
	{ (IOExternalMethodAction) &IOHIDLibUserClient::_add, 3, 0, 1, 0, false },
	{ (IOExternalMethodAction) &IOHIDLibUserClient::_remove, 2, 0, 1, 0, false },
	{ (IOExternalMethodAction) &IOHIDLibUserClient::_in, 2, 0, 1, 0, false },
	{ (IOExternalMethodAction) &IOHIDLibUserClient::_start, 1, 0, 0, 0, false },
	{ (IOExternalMethodAction) &IOHIDLibUserClient::_stop, 1, 0, 0, 0, false },
	{ (IOExternalMethodAction) &IOHIDLibUserClient::_values, 3, kIOUCVariableStructureSize, 0, kIOUCVariableStructureSize, false },
	{ (IOExternalMethodAction) &IOHIDLibUserClient::_setValues, 1, kIOUCVariableStructureSize, 0, 0, false },
	{ (IOExternalMethodAction) &IOHIDLibUserClient::_get, 3, 0, 0, kIOUCVariableStructureSize, true },
	{ (IOExternalMethodAction) &IOHIDLibUserClient::_set, 3, kIOUCVariableStructureSize, 0, 0, true },
	{ (IOExternalMethodAction) &IOHIDLibUserClient::_count, 0, 0, 2, 0, false },
	{ (IOExternalMethodAction) &IOHIDLibUserClient::_list, 1, 0, 0, kIOUCVariableStructureSize, false },
	{ (IOExternalMethodAction) &IOHIDLibUserClient::_port, 1, 0, 0, 0, true },
	{ (IOExternalMethodAction) &IOHIDLibUserClient::_giveBack, 1, 0, 0, 0, false },
	{ (IOExternalMethodAction) &IOHIDLibUserClient::_room, 0, 0, 0, 0, false },
};

static bool
b2l_pad_entitled(task_t task, const char *name)
{
	OSObject *entitlement = IOUserClient::copyClientEntitlement(task, name);
	const bool yes = entitlement == kOSBooleanTrue;

	OSSafeReleaseNULL(entitlement);
	return yes;
}

/* What XNU asks of every client of this kind, with IOHIDFamily's answers. */
static void
b2l_pad_locking(IOUserClient *client)
{
	client->setProperty(kIOUserClientDefaultLockingKey, kOSBooleanTrue);
	client->setProperty(kIOUserClientDefaultLockingSetPropertiesKey, kOSBooleanTrue);
	client->setProperty(kIOUserClientDefaultLockingSingleThreadExternalMethodKey, kOSBooleanFalse);
	client->setProperty(kIOUserClientEntitlementsKey, kOSBooleanFalse);
}

/*
 * On an iPhone the sandbox keeps an app from opening this class at all; here
 * the entitlements of iOS's own programs decide: backboardd (the event
 * system), gamecontrollerd, bluetoothd and whoever may read HID devices.
 */
bool
IOHIDLibUserClient::initWithTask(task_t owningTask, void *securityID, UInt32 type)
{
	static const char *const names[] = {
		"com.apple.iohideventsystem.server", "com.apple.hid.manager.user-access", "com.apple.hid.manager.user-access-privileged",
		"com.apple.hid.manager.user-access-protected", B2L_HIDRES_ENTITLEMENT,
	};
	bool may = false;

	if (!IOUserClient2022::initWithTask(owningTask, securityID, type)) {
		return false;
	}
	fWho[0] = 0;
	proc_selfname(fWho, sizeof(fWho));
	for (unsigned i = 0; i < sizeof(names) / sizeof(names[0]) && !may; i++) {
		may = b2l_pad_entitled(owningTask, names[i]);
	}
	if (!may) {
		if (OSIncrementAtomic(&gB2LPadRefused) < B2L_PAD_SAY_REFUSED) {
			IOLog("B2L PAD: %s may not open HID devices (no entitlement): refused\n", fWho);
		}
		return false;
	}
	fTask = owningTask;
	task_reference(fTask);
	return true;
}

bool
IOHIDLibUserClient::start(IOService *provider)
{
	fDevice = OSDynamicCast(IOHIDUserDevice, provider);
	fLock = IOLockAlloc();
	if (fDevice == NULL || fLock == NULL) {
		fDevice = NULL;
		return false;
	}
	fDevice->retain();
	fEntryRoom = B2L_HIDE_HEAD + fDevice->inputBytes() + 8;
	fEntry = (uint8_t *)IOMallocData(fEntryRoom);
	if (fEntry == NULL || !IOUserClient2022::start(provider)) {
		return false;
	}
	b2l_pad_locking(this);
	return true;
}

/* Out of the device's list: from here on nothing is delivered. */
void
IOHIDLibUserClient::leave(void)
{
	bool listed;

	if (fLock == NULL || fDevice == NULL) {
		return;
	}
	IOLockLock(fLock);
	listed = fListed;
	fListed = false;
	fOpened = false;
	IOLockUnlock(fLock);
	if (listed) {
		fDevice->removeReader(this);
	}
}

void
IOHIDLibUserClient::stop(IOService *provider)
{
	leave();
	IOUserClient2022::stop(provider);
}

IOReturn
IOHIDLibUserClient::clientClose(void)
{
	leave();
	IOLockLock(fLock);
	fLeft = true;                           /* an answer still to come is not mapped any more */
	IOLockUnlock(fLock);
	terminate();
	return kIOReturnSuccess;
}

void
IOHIDLibUserClient::free(void)
{
	leave();
	for (unsigned i = 0; i < B2L_PAD_QUEUES; i++) {
		if (fQueue[i] != NULL) {
			releaseNotificationPort(fQueue[i]->fPort);
			fQueue[i]->fPort = MACH_PORT_NULL;
			OSSafeReleaseNULL(fQueue[i]);
		}
	}
	for (unsigned i = 0; i < B2L_PAD_MAPS; i++) {
		OSSafeReleaseNULL(fMap[i]);
	}
	if (fEntry != NULL) {
		IOFreeData(fEntry, fEntryRoom);
		fEntry = NULL;
	}
	OSSafeReleaseNULL(fDevice);
	if (fTask != TASK_NULL) {
		task_deallocate(fTask);
		fTask = TASK_NULL;
	}
	if (fLock != NULL) {
		IOLockFree(fLock);
		fLock = NULL;
	}
	IOUserClient2022::free();
}

IOService *
IOHIDLibUserClient::getService(void)
{
	return fDevice;
}

IOReturn
IOHIDLibUserClient::setProperties(OSObject *properties)
{
	OSDictionary *wanted = OSDynamicCast(OSDictionary, properties);
	OSNumber *number;
	IOReturn result = kIOReturnUnsupported;

	if (isInactive()) {
		return kIOReturnOffline;
	}
	if (wanted == NULL) {
		return kIOReturnBadArgument;
	}
	if ((number = OSDynamicCast(OSNumber, wanted->getObject(kIOHIDMaxReportBufferCountKey))) != NULL) {
		fWantCount = number->unsigned32BitValue();
		result = kIOReturnSuccess;
	}
	if ((number = OSDynamicCast(OSNumber, wanted->getObject(kIOHIDReportBufferEntrySizeKey))) != NULL) {
		fWantSize = number->unsigned32BitValue();
		result = kIOReturnSuccess;
	}
	if (wanted->getObject("IOHIDDeviceForceInterfaceRematch") == kOSBooleanTrue) {
		if (!b2l_pad_entitled(fTask, "com.apple.hid.manager.user-access-interface-rematch")) {
			return kIOReturnNotPrivileged;
		}
		IOLog("B2L PAD: %s asks for the pad's event service anew\n", fWho);
		result = fDevice->rematch();
	}
	return result;
}

IOReturn
IOHIDLibUserClient::externalMethod(uint32_t selector, IOExternalMethodArgumentsOpaque *args)
{
	if (isInactive()) {
		return kIOReturnOffline;
	}
	return dispatchExternalMethod(selector, args, sMethods, sizeof(sMethods) / sizeof(sMethods[0]), this, NULL);
}

B2LPadQueue *
IOHIDLibUserClient::queueLocked(uint64_t token)
{
	return token >= B2L_PAD_TOKEN && token < B2L_PAD_TOKEN + B2L_PAD_QUEUES ? fQueue[token - B2L_PAD_TOKEN] : NULL;
}

IOReturn
IOHIDLibUserClient::clientMemoryForType(UInt32 type, IOOptionBits *options, IOMemoryDescriptor **memory)
{
	IOMemoryDescriptor *shared = NULL;
	B2LPadQueue *queue;

	if (isInactive()) {
		return kIOReturnOffline;
	}
	IOLockLock(fLock);
	queue = queueLocked(type);
	if (queue != NULL) {
		shared = queue->getMemoryDescriptor();          /* a new descriptor, the caller's to release */
	}
	IOLockUnlock(fLock);
	*options = 0;
	*memory = shared;
	return queue == NULL ? kIOReturnBadArgument : shared == NULL ? kIOReturnNoMemory : kIOReturnSuccess;
}

/* Called by the device with its lock held. */
void
IOHIDLibUserClient::deliver(const struct b2l_hide *elements, uint32_t count, const uint32_t *values, const uint8_t *news, int id,
    const uint8_t *bytes, uint32_t length, uint64_t when, uint32_t turn)
{
	IOLockLock(fLock);
	for (unsigned q = 0; fOpened && q < B2L_PAD_QUEUES; q++) {
		B2LPadQueue *queue = fQueue[q];

		if (queue == NULL || !queue->fStarted) {
			continue;
		}
		for (uint32_t i = count; i-- > 1;) {    /* from the last: the whole report first, as in IOHIDFamily */
			const struct b2l_hide *e = &elements[i];
			uint32_t size, much = (e->bits + 7) / 8;

			if (!queue->has(i) || e->report != (uint32_t)id) {
				continue;
			}
			if (e->whole) {
				size = b2l_hide_entry(i, when, turn, bytes, much < length ? much : length, fEntry, fEntryRoom);
			} else if ((news[i >> 3] >> (i & 7)) & 1) {
				size = b2l_hide_entry(i, when, turn, &values[e->value], much, fEntry, fEntryRoom);
			} else {
				continue;
			}
			if (size != 0) {
				queue->put(fEntry, size);
			}
		}
	}
	IOLockUnlock(fLock);
}

/*
 * The answer to an asynchronous question. The program gets a report in memory
 * mapped for it, which it gives back with method 17. The port's right that
 * came with the question goes back here.
 */
void
IOHIDLibUserClient::answered(OSAsyncReference64 reference, IOReturn result, bool out, const uint8_t *bytes, uint32_t length)
{
	io_user_reference_t args[2] = { 0, 0 };
	IOBufferMemoryDescriptor *memory;
	IOMemoryMap *map = NULL;
	bool left, kept = false;

	IOLockLock(fLock);
	left = fLeft;
	IOLockUnlock(fLock);
	if (!left && !out && result == kIOReturnSuccess && length != 0) {
		result = kIOReturnNoMemory;
		/* Whole pages, cleared: the program sees all that is on them. */
		memory = IOBufferMemoryDescriptor::withOptions(kIODirectionInOut | kIOMemoryKernelUserShared, round_page(length), PAGE_SIZE);
		if (memory != NULL) {
			bzero(memory->getBytesNoCopy(), memory->getLength());
			bcopy(bytes, memory->getBytesNoCopy(), length);
			map = memory->createMappingInTask(fTask, 0, kIOMapAnywhere | kIOMapReadOnly);
			memory->release();              /* the map holds it */
		}
		if (map != NULL) {
			IOLockLock(fLock);
			for (unsigned i = 0; i < B2L_PAD_MAPS && !kept && !fLeft; i++) {
				if (fMap[i] == NULL) {
					fMap[i] = map;
					kept = true;
				}
			}
			IOLockUnlock(fLock);
			if (kept) {
				args[0] = length;
				args[1] = map->getAddress();
				result = kIOReturnSuccess;
			} else {
				map->release();
			}
		}
	}
	if (!left) {
		sendAsyncResult64(reference, result, args, 2);
	}
	releaseAsyncReference64(reference);
}

/* 0: IOHIDFamily does not answer it either. */
IOReturn
IOHIDLibUserClient::_valid(IOHIDLibUserClient *, void *, IOExternalMethodArguments *)
{
	return kIOReturnUnsupported;
}

IOReturn
IOHIDLibUserClient::_open(IOHIDLibUserClient *target, void *, IOExternalMethodArguments *arguments)
{
	bool listed;

	/* To have a pad for itself alone (bit 0) is nothing any program of iOS asks. */
	if ((arguments->scalarInput[0] & 1) != 0) {
		return kIOReturnNotPrivileged;
	}
	IOLockLock(target->fLock);
	listed = target->fListed;
	IOLockUnlock(target->fLock);
	if (!listed && !target->fDevice->addReader(target)) {
		return kIOReturnNoResources;
	}
	IOLockLock(target->fLock);
	target->fListed = true;
	target->fOpened = true;
	IOLockUnlock(target->fLock);
	if (!listed) {
		IOLog("B2L PAD: %s opens pad 0x%llx\n", target->fWho, target->fDevice->getRegistryEntryID());
	}
	return kIOReturnSuccess;
}

IOReturn
IOHIDLibUserClient::_close(IOHIDLibUserClient *target, void *, IOExternalMethodArguments *)
{
	uint64_t lost = 0;

	IOLockLock(target->fLock);
	for (unsigned i = 0; i < B2L_PAD_QUEUES; i++) {
		lost += target->fQueue[i] != NULL ? target->fQueue[i]->fLost : 0;
	}
	IOLockUnlock(target->fLock);
	target->leave();
	IOLog("B2L PAD: %s closes pad 0x%llx, %llu values did not fit its queues\n", target->fWho,
	    target->fDevice->getRegistryEntryID(), lost);
	return kIOReturnSuccess;
}

IOReturn
IOHIDLibUserClient::_make(IOHIDLibUserClient *target, void *, IOExternalMethodArguments *arguments)
{
	const uint64_t asked = (uint64_t)target->fWantCount * (target->fWantSize != 0 ? target->fWantSize : target->fDevice->inputBytes());
	const uint32_t size = asked <= B2L_PAD_QUEUE_BYTES ? B2L_PAD_QUEUE_BYTES :
	    asked >= B2L_PAD_QUEUE_MOST ? B2L_PAD_QUEUE_MOST : ((uint32_t)asked + 3) & ~3u;
	B2LPadQueue *queue = B2LPadQueue::withRoom(size);
	IOReturn result = kIOReturnNoResources;

	if (queue == NULL) {
		return kIOReturnNoMemory;
	}
	IOLockLock(target->fLock);
	for (unsigned i = 0; i < B2L_PAD_QUEUES; i++) {
		if (target->fQueue[i] == NULL) {
			target->fQueue[i] = queue;
			queue = NULL;
			arguments->scalarOutput[0] = B2L_PAD_TOKEN + i;
			result = kIOReturnSuccess;
			break;
		}
	}
	IOLockUnlock(target->fLock);
	OSSafeReleaseNULL(queue);
	return result;
}

IOReturn
IOHIDLibUserClient::_end(IOHIDLibUserClient *target, void *, IOExternalMethodArguments *arguments)
{
	B2LPadQueue *queue;

	IOLockLock(target->fLock);
	queue = target->queueLocked(arguments->scalarInput[0]);
	if (queue != NULL) {
		target->fQueue[arguments->scalarInput[0] - B2L_PAD_TOKEN] = NULL;
	}
	IOLockUnlock(target->fLock);
	if (queue == NULL) {
		return kIOReturnBadArgument;
	}
	releaseNotificationPort(queue->fPort);
	queue->fPort = MACH_PORT_NULL;
	queue->release();
	return kIOReturnSuccess;
}

/* what: 1 put the element in the queue, 0 take it out, 2 is it there? */
IOReturn
IOHIDLibUserClient::element(IOExternalMethodArguments *arguments, int what)
{
	const uint64_t cookie = arguments->scalarInput[1];
	B2LPadQueue *queue;
	uint32_t count;

	fDevice->elements(&count);
	arguments->scalarOutput[0] = 0;         /* the queue's size never changes */
	if (cookie >= count) {
		return kIOReturnBadArgument;
	}
	IOLockLock(fLock);
	queue = queueLocked(arguments->scalarInput[0]);
	if (queue != NULL) {
		if (what == 2) {
			arguments->scalarOutput[0] = queue->has((uint32_t)cookie);
		} else {
			queue->want((uint32_t)cookie, what != 0);
		}
	}
	IOLockUnlock(fLock);
	return queue != NULL ? kIOReturnSuccess : kIOReturnBadArgument;
}

IOReturn
IOHIDLibUserClient::_add(IOHIDLibUserClient *target, void *, IOExternalMethodArguments *arguments)
{
	return target->element(arguments, 1);
}

IOReturn
IOHIDLibUserClient::_remove(IOHIDLibUserClient *target, void *, IOExternalMethodArguments *arguments)
{
	return target->element(arguments, 0);
}

IOReturn
IOHIDLibUserClient::_in(IOHIDLibUserClient *target, void *, IOExternalMethodArguments *arguments)
{
	return target->element(arguments, 2);
}

IOReturn
IOHIDLibUserClient::_start(IOHIDLibUserClient *target, void *, IOExternalMethodArguments *arguments)
{
	B2LPadQueue *queue;

	IOLockLock(target->fLock);
	queue = target->queueLocked(arguments->scalarInput[0]);
	if (queue != NULL) {
		queue->fStarted = true;
	}
	IOLockUnlock(target->fLock);
	return queue != NULL ? kIOReturnSuccess : kIOReturnBadArgument;
}

IOReturn
IOHIDLibUserClient::_stop(IOHIDLibUserClient *target, void *, IOExternalMethodArguments *arguments)
{
	B2LPadQueue *queue;

	IOLockLock(target->fLock);
	queue = target->queueLocked(arguments->scalarInput[0]);
	if (queue != NULL) {
		queue->fStarted = false;
	}
	IOLockUnlock(target->fLock);
	return queue != NULL ? kIOReturnSuccess : kIOReturnBadArgument;
}

/* The present value of elements, by number. Bit 0 of the options: do not ask the pad, which is all there is here. */
IOReturn
IOHIDLibUserClient::_values(IOHIDLibUserClient *target, void *, IOExternalMethodArguments *arguments)
{
	const uint32_t *cookies = (const uint32_t *)arguments->structureInput;
	const uint32_t count = arguments->structureInputSize / sizeof(uint32_t);
	uint8_t *to = (uint8_t *)arguments->structureOutput;
	uint32_t at = 0;
	bool opened;

	IOLockLock(target->fLock);
	opened = target->fOpened;
	IOLockUnlock(target->fLock);
	if (!opened) {
		return kIOReturnNotOpen;
	}
	/* Only values that fit the call itself: a pad has none longer. */
	if (cookies == NULL || to == NULL || count == 0 || count > B2L_HIDE_ELEMENTS) {
		return kIOReturnBadArgument;
	}
	for (uint32_t i = 0; i < count; i++) {
		uint32_t size;
		const IOReturn result = target->fDevice->present(cookies[i], to + at, arguments->structureOutputSize - at, &size);

		if (result != kIOReturnSuccess) {
			return result;
		}
		at += size;
	}
	arguments->structureOutputSize = at;
	return kIOReturnSuccess;
}

IOReturn
IOHIDLibUserClient::_setValues(IOHIDLibUserClient *target, void *, IOExternalMethodArguments *)
{
	if (OSIncrementAtomic(&gB2LPadRefused) < B2L_PAD_SAY_REFUSED) {
		IOLog("B2L PAD: %s sets a single value of pad 0x%llx: refused, only whole reports are taken\n", target->fWho,
		    target->fDevice->getRegistryEntryID());
	}
	return kIOReturnUnsupported;
}

IOReturn
IOHIDLibUserClient::_get(IOHIDLibUserClient *target, void *, IOExternalMethodArguments *arguments)
{
	IOMemoryDescriptor *mapped = arguments->structureOutputDescriptor;
	const uint64_t room = mapped != NULL ? arguments->structureOutputDescriptorSize : arguments->structureOutputSize;
	struct b2l_pad_question question = {};
	IOReturn result;
	bool opened;

	IOLockLock(target->fLock);
	opened = target->fOpened;
	IOLockUnlock(target->fLock);
	if (!opened) {
		return kIOReturnNotOpen;
	}
	if (room == 0 || room > B2L_PAD_REPORT_MAX || arguments->scalarInput[0] > 2 || arguments->scalarInput[1] > 255) {
		return kIOReturnBadArgument;
	}
	question.type = (uint32_t)arguments->scalarInput[0];
	question.id = (uint32_t)arguments->scalarInput[1];
	question.length = (uint32_t)room;
	if (arguments->asyncWakePort != MACH_PORT_NULL) {
		question.timeout = (uint32_t)arguments->scalarInput[2];
		question.reader = target;
		question.reference = arguments->asyncReference;
		if (mapped == NULL) {
			bzero(arguments->structureOutput, arguments->structureOutputSize);      /* goes back as it is */
		}
		return target->fDevice->ask(&question);
	}
	question.bytes = (uint8_t *)IOMallocZeroData((vm_size_t)room);
	if (question.bytes == NULL) {
		return kIOReturnNoMemory;
	}
	result = target->fDevice->ask(&question);
	if (result == kIOReturnSuccess) {
		if (mapped == NULL) {
			bcopy(question.bytes, arguments->structureOutput, question.length);
			arguments->structureOutputSize = question.length;
		} else if ((result = mapped->prepare()) == kIOReturnSuccess) {
			mapped->writeBytes(0, question.bytes, question.length);
			mapped->complete();
			arguments->structureOutputDescriptorSize = question.length;
		}
	}
	IOFreeData(question.bytes, (vm_size_t)room);
	return result;
}

IOReturn
IOHIDLibUserClient::_set(IOHIDLibUserClient *target, void *, IOExternalMethodArguments *arguments)
{
	IOMemoryDescriptor *mapped = arguments->structureInputDescriptor;
	const uint64_t length = mapped != NULL ? mapped->getLength() : arguments->structureInputSize;
	struct b2l_pad_question question = {};
	IOReturn result = kIOReturnSuccess;
	bool opened;

	IOLockLock(target->fLock);
	opened = target->fOpened;
	IOLockUnlock(target->fLock);
	if (!opened) {
		return kIOReturnNotOpen;
	}
	if (length == 0 || length > B2L_PAD_REPORT_MAX || arguments->scalarInput[0] > 2 || arguments->scalarInput[1] > 255 ||
	    (mapped == NULL && arguments->structureInput == NULL)) {
		return kIOReturnBadArgument;
	}
	question.out = true;
	question.type = (uint32_t)arguments->scalarInput[0];
	question.id = (uint32_t)arguments->scalarInput[1];
	question.length = (uint32_t)length;
	question.bytes = (uint8_t *)IOMallocData((vm_size_t)length);
	if (question.bytes == NULL) {
		return kIOReturnNoMemory;
	}
	if (mapped == NULL) {
		bcopy(arguments->structureInput, question.bytes, (size_t)length);
	} else if ((result = mapped->prepare()) == kIOReturnSuccess) {
		result = mapped->readBytes(0, question.bytes, (IOByteCount)length) == length ? kIOReturnSuccess : kIOReturnVMError;
		mapped->complete();
	}
	if (result == kIOReturnSuccess) {
		if (arguments->asyncWakePort != MACH_PORT_NULL) {
			question.timeout = (uint32_t)arguments->scalarInput[2];
			question.reader = target;
			question.reference = arguments->asyncReference;
		}
		result = target->fDevice->ask(&question);
	}
	IOFreeData(question.bytes, (vm_size_t)length);
	return result;
}

IOReturn
IOHIDLibUserClient::_count(IOHIDLibUserClient *target, void *, IOExternalMethodArguments *arguments)
{
	uint32_t count, whole = 0, tree = 0;
	const struct b2l_hide *e = target->fDevice->elements(&count);

	for (uint32_t i = b2l_hide_after(e, count, 0); i != 0; i = b2l_hide_after(e, count, i)) {
		tree++;
	}
	for (uint32_t i = 1; i < count; i++) {
		whole += e[i].whole;
	}
	arguments->scalarOutput[0] = tree;
	arguments->scalarOutput[1] = whole;
	return kIOReturnSuccess;
}

IOReturn
IOHIDLibUserClient::_list(IOHIDLibUserClient *target, void *, IOExternalMethodArguments *arguments)
{
	IOMemoryDescriptor *mapped = arguments->structureOutputDescriptor;
	const uint32_t room = mapped != NULL ? (uint32_t)mapped->getLength() : arguments->structureOutputSize;
	const uint32_t each = B2L_HIDE_WORDS * sizeof(uint32_t);
	const bool whole = arguments->scalarInput[0] == 1;
	uint32_t count, at = 0, i;
	const struct b2l_hide *e = target->fDevice->elements(&count);
	IOReturn result = kIOReturnSuccess;

	if (arguments->scalarInput[0] > 1 || room == 0 || room % each != 0) {
		return kIOReturnBadArgument;
	}
	if (mapped != NULL && (result = mapped->prepare()) != kIOReturnSuccess) {
		return result;
	}
	for (i = whole ? 1 : b2l_hide_after(e, count, 0); i != 0 && i < count && at + each <= room;
	    i = whole ? i + 1 : b2l_hide_after(e, count, i)) {
		uint32_t words[B2L_HIDE_WORDS];

		if (whole && !e[i].whole) {
			continue;
		}
		b2l_hide_tell(&e[i], words);
		if (mapped != NULL) {
			if (mapped->writeBytes(at, words, each) != each) {
				result = kIOReturnVMError;
				break;
			}
		} else {
			bcopy(words, (uint8_t *)arguments->structureOutput + at, each);
		}
		at += each;
	}
	if (mapped != NULL) {
		mapped->complete();
		arguments->structureOutputDescriptorSize = at;
	} else {
		arguments->structureOutputSize = at;
	}
	return result;
}

IOReturn
IOHIDLibUserClient::_port(IOHIDLibUserClient *target, void *, IOExternalMethodArguments *arguments)
{
	mach_port_t before = MACH_PORT_NULL;
	B2LPadQueue *queue;

	if (arguments->asyncWakePort == MACH_PORT_NULL) {
		return kIOReturnBadArgument;
	}
	IOLockLock(target->fLock);
	queue = target->queueLocked(arguments->scalarInput[0]);
	if (queue != NULL) {
		before = queue->fPort;
		queue->fPort = arguments->asyncWakePort;        /* its right is ours when this succeeds */
		queue->setNotificationPort(queue->fPort);
	}
	IOLockUnlock(target->fLock);
	releaseNotificationPort(before);
	return queue != NULL ? kIOReturnSuccess : kIOReturnBadArgument;
}

IOReturn
IOHIDLibUserClient::_giveBack(IOHIDLibUserClient *target, void *, IOExternalMethodArguments *arguments)
{
	IOMemoryMap *map = NULL;

	IOLockLock(target->fLock);
	for (unsigned i = 0; i < B2L_PAD_MAPS && map == NULL; i++) {
		if (target->fMap[i] != NULL && target->fMap[i]->getAddress() == arguments->scalarInput[0]) {
			map = target->fMap[i];
			target->fMap[i] = NULL;
		}
	}
	IOLockUnlock(target->fLock);
	OSSafeReleaseNULL(map);
	return kIOReturnSuccess;
}

/* Reports are never held back for a full queue, so there is none to let go on. */
IOReturn
IOHIDLibUserClient::_room(IOHIDLibUserClient *, void *, IOExternalMethodArguments *)
{
	return kIOReturnSuccess;
}

/* ---- the probe ---- */

IOReturn
IOGCDynamicDeviceProbe::newUserClient(task_t owningTask, void *securityID, UInt32 type, OSDictionary *properties __unused,
    IOUserClient **handler)
{
	IOGCDynamicDeviceProbeUserClient *client;

	if (type != 0) {
		return kIOReturnUnsupported;
	}
	client = OSTypeAlloc(IOGCDynamicDeviceProbeUserClient);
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

const IOExternalMethodDispatch2022 IOGCDynamicDeviceProbeUserClient::sMethods[3] = {
	{ (IOExternalMethodAction) &IOGCDynamicDeviceProbeUserClient::_device, 0, 0, 1, 0, false },
	{ (IOExternalMethodAction) &IOGCDynamicDeviceProbeUserClient::_refuse, 0, 0, 0, 0, false },
	{ (IOExternalMethodAction) &IOGCDynamicDeviceProbeUserClient::_accept, 0, 0, 0, 0, false },
};

bool
IOGCDynamicDeviceProbeUserClient::initWithTask(task_t owningTask, void *securityID, UInt32 type)
{
	if (!IOUserClient2022::initWithTask(owningTask, securityID, type) ||
	    !b2l_pad_entitled(owningTask, "com.apple.private.game-controller.dynamic-device-manager")) {
		return false;
	}
	fTask = owningTask;
	task_reference(fTask);
	return true;
}

bool
IOGCDynamicDeviceProbeUserClient::start(IOService *provider)
{
	IOService *above = provider->getProvider();

	fDevice = OSDynamicCast(IOHIDUserDevice, above);
	if (fDevice == NULL) {
		return false;
	}
	fDevice->retain();
	if (!IOUserClient2022::start(provider)) {
		return false;
	}
	b2l_pad_locking(this);
	return true;
}

void
IOGCDynamicDeviceProbeUserClient::free(void)
{
	OSSafeReleaseNULL(fDevice);
	if (fTask != TASK_NULL) {
		task_deallocate(fTask);
		fTask = TASK_NULL;
	}
	IOUserClient2022::free();
}

IOReturn
IOGCDynamicDeviceProbeUserClient::clientClose(void)
{
	terminate();
	return kIOReturnSuccess;
}

IOReturn
IOGCDynamicDeviceProbeUserClient::externalMethod(uint32_t selector, IOExternalMethodArgumentsOpaque *args)
{
	if (isInactive()) {
		return kIOReturnOffline;
	}
	return dispatchExternalMethod(selector, args, sMethods, sizeof(sMethods) / sizeof(sMethods[0]), this, NULL);
}

IOReturn
IOGCDynamicDeviceProbeUserClient::_device(IOGCDynamicDeviceProbeUserClient *target, void *, IOExternalMethodArguments *arguments)
{
	io_object_t handle = MACH_PORT_NULL;
	IOReturn result;

	target->fDevice->retain();              /* the export takes one */
	result = target->exportObjectToClient(target->fTask, target->fDevice, &handle);
	arguments->scalarOutput[0] = (uint64_t)(uintptr_t)handle;
	return result != kIOReturnSuccess ? result : handle == MACH_PORT_NULL ? kIOReturnNoResources : kIOReturnSuccess;
}

IOReturn
IOGCDynamicDeviceProbeUserClient::_refuse(IOGCDynamicDeviceProbeUserClient *target, void *, IOExternalMethodArguments *)
{
	IOLog("B2L PAD: iOS's data base of pads does not have pad 0x%llx\n", target->fDevice->getRegistryEntryID());
	return kIOReturnSuccess;
}

IOReturn
IOGCDynamicDeviceProbeUserClient::_accept(IOGCDynamicDeviceProbeUserClient *target, void *, IOExternalMethodArguments *)
{
	IOLog("B2L PAD: iOS's data base of pads has pad 0x%llx\n", target->fDevice->getRegistryEntryID());
	target->fDevice->accept();
	return kIOReturnSuccess;
}

/*
 * Is what a program makes a game pad? Then the device for it, with its first
 * reference the caller's; NULL when it is something else, or when b2l_gamepad=0,
 * or without memory: the device is then made as before.
 */
static IOHIDUserDevice *
b2l_pad_make(OSDictionary *properties)
{
	OSData *descriptor = OSDynamicCast(OSData, properties->getObject(kIOHIDReportDescriptorKey));
	OSNumber *vendor = OSDynamicCast(OSNumber, properties->getObject(kIOHIDVendorIDKey));
	OSNumber *product = OSDynamicCast(OSNumber, properties->getObject(kIOHIDProductIDKey));
	struct b2l_hide_dev *read;
	IOHIDUserDevice *device = NULL;

	if (!b2l_pad_wanted() || descriptor == NULL || descriptor->getLength() == 0) {
		return NULL;
	}
	read = (struct b2l_hide_dev *)IOMallocData(sizeof(*read));
	if (read == NULL) {
		return NULL;
	}
	if (b2l_hide_read(read, (const uint8_t *)descriptor->getBytesNoCopy(), descriptor->getLength(), NULL, 0) == 0 &&
	    b2l_pad_is(read, vendor != NULL ? vendor->unsigned32BitValue() : 0, product != NULL ? product->unsigned32BitValue() : 0)) {
		device = OSTypeAlloc(IOHIDUserDevice);
		if (device != NULL && device->initWithProperties(properties, read)) {
			return device;          /* read is the device's now */
		}
		OSSafeReleaseNULL(device);
	}
	IOFreeData(read, sizeof(*read));
	return NULL;
}

#endif /* B2L_HID_DEVICE_H */
