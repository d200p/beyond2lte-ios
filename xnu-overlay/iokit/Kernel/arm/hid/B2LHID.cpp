/*
 * B2L: HID event services for the iOS userland (backboardd's HID event
 * system).
 *
 * backboardd watches for IOService objects with HIDServiceSupport = true,
 * opens them with IOServiceOpen type 'esuc' (IOHIDEventServiceUserClient,
 * compiled here from IOHIDFamily-1915.140.3, the version the iOS 16.7
 * userland ships) and reads serialized IOHIDEvents from the user client's
 * shared queue. This file has the minimal IOHIDEventService base class and
 * two services:
 *
 *   B2LHIDButtons  consumer-control keys (power, volume, home)
 *   B2LHIDTouch    the built-in touch screen (digitizer collections)
 *
 * and, from B2LHIDResource.h, IOHIDResource: the service through which user
 * space makes HID devices of its own (CarPlay's touch screen, knob, buttons).
 *
 * Hardware drivers feed them through the C entry points b2l_hid_key()
 * and b2l_hid_touch().
 */
#include <IOKit/IOLib.h>
#include <kern/clock.h>
#include <IOKit/IOService.h>
#include <libkern/c++/OSArray.h>
#include <pexpert/pexpert.h>

#include "IOHIDEventService.h"
#include "IOHIDEventServiceUserClient.h"
#include "IOHIDEvent.h"
#include "IOHIDKeys.h"
#include "IOHIDPrivateKeys.h"
#include "IOHIDUsageTables.h"
#include "b2l_touch_still.h"

extern "C" uint64_t mach_absolute_time(void);

/* The HID devices user space makes (B2LHIDResource.h, at the end of this file). */
static void b2l_hid_resource_publish(IOService *provider);

/*
 * One open client: the user client and its event callback. It holds the user
 * client: dispatchEvent calls it from a snapshot of the list without the lock,
 * and a backboardd or a hidd that ends just then would have freed it already.
 * handleClose takes the record out, so the two do not hold each other for ever.
 */
class IOHIDEventServiceClient : public OSObject {
	OSDeclareDefaultStructors(IOHIDEventServiceClient);
public:
	bool
	initClient(IOService *who)
	{
		if (!OSObject::init()) {
			return false;
		}
		client = who;
		if (client) {
			client->retain();
		}
		return true;
	}
	IOService                 *client;
	void                      *context;
	IOHIDEventService::Action  action;
protected:
	virtual void
	free(void) APPLE_KEXT_OVERRIDE
	{
		OSSafeReleaseNULL(client);
		OSObject::free();
	}
};
OSDefineMetaClassAndStructors(IOHIDEventServiceClient, OSObject);

#define super IOService
OSDefineMetaClassAndStructors(IOHIDEventService, IOService);

bool
IOHIDEventService::start(IOService *provider)
{
	if (!super::start(provider)) {
		return false;
	}
	_clientLock = IOLockAlloc();
	_clients = OSArray::withCapacity(2);
	_hidWorkLoop = IOWorkLoop::workLoop();
	if (!_clientLock || !_clients || !_hidWorkLoop) {
		return false;
	}
	_hidGate = IOCommandGate::commandGate(this);
	if (!_hidGate || _hidWorkLoop->addEventSource(_hidGate) != kIOReturnSuccess) {
		return false;
	}

	OSString *transport = getTransport();
	OSString *product = getProduct();
	setProperty(kIOHIDTransportKey, transport);
	setProperty(kIOHIDProductKey, product);
	setProperty(kIOHIDManufacturerKey, "Samsung");
	setProperty(kIOHIDVendorIDKey, getVendorID(), 32);
	setProperty(kIOHIDProductIDKey, getProductID(), 32);
	setProperty(kIOHIDLocationIDKey, (unsigned long long)getProductID(), 32);
	setProperty(kIOHIDReportIntervalKey, getReportInterval(), 32);
	setProperty(kIOHIDPrimaryUsagePageKey, getPrimaryUsagePage(), 32);
	setProperty(kIOHIDPrimaryUsageKey, getPrimaryUsage(), 32);
	setProperty(kIOHIDBuiltInKey, kOSBooleanTrue);
	OSSafeReleaseNULL(transport);
	OSSafeReleaseNULL(product);

	OSDictionary *pair = OSDictionary::withCapacity(2);
	OSArray *pairs = OSArray::withCapacity(1);
	OSNumber *page = OSNumber::withNumber(getPrimaryUsagePage(), 32);
	OSNumber *usage = OSNumber::withNumber(getPrimaryUsage(), 32);
	if (pair && pairs && page && usage) {
		pair->setObject(kIOHIDDeviceUsagePageKey, page);
		pair->setObject(kIOHIDDeviceUsageKey, usage);
		pairs->setObject(pair);
		setProperty(kIOHIDDeviceUsagePairsKey, pairs);
	}
	OSSafeReleaseNULL(pair);
	OSSafeReleaseNULL(pairs);
	OSSafeReleaseNULL(page);
	OSSafeReleaseNULL(usage);

	/* What IOHIDFamily's "IOHIDEventServiceUserClient" personality merges in. */
	setProperty("HIDServiceSupport", kOSBooleanTrue);
	setProperty("IOUserClientClass", "IOHIDEventServiceUserClient");
	return true;
}

void
IOHIDEventService::free(void)
{
	if (_hidGate && _hidWorkLoop) {
		_hidWorkLoop->removeEventSource(_hidGate);
	}
	OSSafeReleaseNULL(_hidGate);
	OSSafeReleaseNULL(_hidWorkLoop);
	OSSafeReleaseNULL(_clients);
	if (_clientLock) {
		IOLockFree(_clientLock);
		_clientLock = NULL;
	}
	super::free();
}

bool
IOHIDEventService::open(IOService *client, IOOptionBits options, void *context, Action action)
{
	IOHIDEventServiceClient *data = OSTypeAlloc(IOHIDEventServiceClient);
	bool ok = false;

	if (data && data->initClient(client)) {
		data->context = context;
		data->action = action;
		ok = super::open(client, options, data);
	}
	OSSafeReleaseNULL(data);
	IOLog("B2L HID: %s open by %s -> %d\n", getName(), client ? client->getName() : "?", ok);
	return ok;
}

void
IOHIDEventService::close(IOService *forClient, IOOptionBits options)
{
	super::close(forClient, options);
}

bool
IOHIDEventService::handleOpen(IOService *client, IOOptionBits options __unused, void *argument)
{
	IOHIDEventServiceClient *data = OSDynamicCast(IOHIDEventServiceClient, (OSObject *)argument);
	bool ok = false;

	if (!data) {
		return false;
	}
	IOLockLock(_clientLock);
	if (!handleIsOpenLocked(client)) {
		/* Copy on write: dispatchEvent iterates a snapshot without the lock. */
		OSArray *next = OSArray::withArray(_clients, _clients->getCount() + 1);
		if (next && next->setObject(data)) {
			_clients->release();
			_clients = next;
			ok = true;
		} else {
			OSSafeReleaseNULL(next);
		}
	}
	IOLockUnlock(_clientLock);
	return ok;
}

void
IOHIDEventService::handleClose(IOService *client, IOOptionBits options __unused)
{
	IOLockLock(_clientLock);
	OSArray *next = OSArray::withCapacity(_clients->getCount());
	if (next) {
		for (unsigned int i = 0; i < _clients->getCount(); i++) {
			IOHIDEventServiceClient *data = (IOHIDEventServiceClient *)_clients->getObject(i);
			if (data->client != client) {
				next->setObject(data);
			}
		}
		_clients->release();
		_clients = next;
	}
	IOLockUnlock(_clientLock);
}

bool
IOHIDEventService::handleIsOpenLocked(const IOService *client) const
{
	for (unsigned int i = 0; i < _clients->getCount(); i++) {
		IOHIDEventServiceClient *data = (IOHIDEventServiceClient *)_clients->getObject(i);
		if (client == NULL || data->client == client) {
			return true;
		}
	}
	return false;
}

bool
IOHIDEventService::handleIsOpen(const IOService *client) const
{
	IOLockLock(_clientLock);
	bool open = handleIsOpenLocked(client);
	IOLockUnlock(_clientLock);
	return open;
}

void
IOHIDEventService::dispatchEvent(IOHIDEvent *event, IOOptionBits options)
{
	OSArray *clients;

	event->setSenderID(getRegistryEntryID());
	IOLockLock(_clientLock);
	clients = _clients;
	clients->retain();
	IOLockUnlock(_clientLock);

	for (unsigned int i = 0; i < clients->getCount(); i++) {
		IOHIDEventServiceClient *data = (IOHIDEventServiceClient *)clients->getObject(i);
		if (data->action) {
			(*data->action)(data->client, this, data->context, event, options);
		}
	}
	clients->release();
}

IOHIDEvent *
IOHIDEventService::copyEvent(IOHIDEventType type __unused, IOHIDEvent *matching __unused, IOOptionBits options __unused)
{
	return NULL;
}

IOHIDEvent *
IOHIDEventService::copyMatchingEvent(OSDictionary *matching __unused)
{
	return NULL;
}

IOReturn
IOHIDEventService::setElementValue(UInt32 usagePage __unused, UInt32 usage __unused, UInt32 value __unused)
{
	return kIOReturnUnsupported;
}

IOReturn
IOHIDEventService::setProperties(OSObject *properties)
{
	/* The event system pushes its settings here; nothing to configure. */
	return OSDynamicCast(OSDictionary, properties) ? kIOReturnSuccess : kIOReturnBadArgument;
}

UInt32
IOHIDEventService::getPrimaryUsagePage()
{
	return 0;
}

UInt32
IOHIDEventService::getPrimaryUsage()
{
	return 0;
}

OSString *
IOHIDEventService::getTransport()
{
	return OSString::withCString("SPU");
}

OSString *
IOHIDEventService::getProduct()
{
	return OSString::withCString(getName());
}

UInt32
IOHIDEventService::getVendorID()
{
	return 0x05ac;
}

UInt32
IOHIDEventService::getProductID()
{
	return 0;
}

UInt32
IOHIDEventService::getReportInterval()
{
	return 10000;	/* us */
}

IOReturn
IOHIDEventService::newUserClient(task_t owningTask, void *securityID, UInt32 type,
    OSDictionary *properties, IOUserClient **handler)
{
	IOUserClient *client;

	if (type != kIOHIDEventServiceUserClientType) {
		IOLog("B2L HID: %s user client type 0x%x unsupported\n", getName(), (unsigned)type);
		return super::newUserClient(owningTask, securityID, type, properties, handler);
	}
	client = OSTypeAlloc(IOHIDEventServiceUserClient);
	if (!client) {
		return kIOReturnNoMemory;
	}
	if (!client->initWithTask(owningTask, securityID, type)) {
		client->release();
		IOLog("B2L HID: %s user client init refused\n", getName());
		return kIOReturnBadArgument;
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

/*
 * Buttons. iOS takes the side/volume/home buttons as consumer-control
 * keyboard events (AppleM68Buttons publishes the same usage pair).
 */
class B2LHIDButtons : public IOHIDEventService {
	OSDeclareDefaultStructors(B2LHIDButtons);
public:
	virtual bool start(IOService *provider) APPLE_KEXT_OVERRIDE;
	void key(UInt32 page, UInt32 usage, bool down);
protected:
	virtual UInt32 getPrimaryUsagePage() APPLE_KEXT_OVERRIDE { return kHIDPage_Consumer; }
	virtual UInt32 getPrimaryUsage() APPLE_KEXT_OVERRIDE { return kHIDUsage_Csmr_ConsumerControl; }
	virtual UInt32 getProductID() APPLE_KEXT_OVERRIDE { return 1; }
};
OSDefineMetaClassAndStructors(B2LHIDButtons, IOHIDEventService);

/*
 * Touch screen: digitizer collection events with finger children,
 * coordinates normalized to 0..1 like IOHIDEventDriver produces for
 * absolute digitizers.
 */
#define B2L_TOUCH_FINGERS 10
/* A touch beginning this close to an edge comes "from the edge" (0..4095:
 * about 2.7 %, 69 pixels of the height, 32 of the width). Boot 58's swipes
 * up from the bottom began 17-93 units from it. */
#define B2L_TOUCH_EDGE    110
class B2LHIDTouch : public IOHIDEventService {
	OSDeclareDefaultStructors(B2LHIDTouch);
public:
	virtual bool start(IOService *provider) APPLE_KEXT_OVERRIDE;
	void touch(int finger, bool down, int x, int y);
protected:
	virtual UInt32 getPrimaryUsagePage() APPLE_KEXT_OVERRIDE { return kHIDPage_Digitizer; }
	virtual UInt32 getPrimaryUsage() APPLE_KEXT_OVERRIDE { return kHIDUsage_Dig_TouchScreen; }
	virtual UInt32 getProductID() APPLE_KEXT_OVERRIDE { return 2; }
private:
	IOLock *fLock;
	bool fDown[B2L_TOUCH_FINGERS];
	bool fEdge[B2L_TOUCH_FINGERS];          /* the touch began at a screen edge */
	IOFixed fX[B2L_TOUCH_FINGERS];
	IOFixed fY[B2L_TOUCH_FINGERS];
	struct b2l_touch_still fStill[B2L_TOUCH_FINGERS];       /* round 139: a tap's tremble is no movement */
	int fStillUM;                           /* boot-arg b2l_touch_still, in micrometres; 0: off */
};
OSDefineMetaClassAndStructors(B2LHIDTouch, IOHIDEventService);

static B2LHIDButtons *gB2LButtons;
static B2LHIDTouch *gB2LTouch;

bool
B2LHIDButtons::start(IOService *provider)
{
	if (!IOHIDEventService::start(provider)) {
		return false;
	}

	gB2LButtons = this;
	registerService();
	IOLog("B2L HID: buttons registered (physical GPIO)\n");
	return true;
}

void
B2LHIDButtons::key(UInt32 page, UInt32 usage, bool down)
{
	IOHIDEvent *event = IOHIDEvent::keyboardEvent(mach_absolute_time(), page, usage, down);

	if (event) {
		IOLog("B2L HID: key 0x%x of page 0x%x %s (%u clients)\n", (unsigned)usage, (unsigned)page, down ? "down" : "up",
		    _clients ? _clients->getCount() : 0);
		dispatchEvent(event);
		event->release();
	}
}

bool
B2LHIDTouch::start(IOService *provider)
{
	fLock = IOLockAlloc();
	if (!fLock || !IOHIDEventService::start(provider)) {
		return false;
	}
	/* The digitizer covers the main display (backboardd maps it 1:1). */
	setProperty("DisplayIntegrated", kOSBooleanTrue);
	setProperty("SurfaceWidth", (unsigned long long)(68 << 16), 32);	/* mm, 16.16 */
	setProperty("SurfaceHeight", (unsigned long long)(151 << 16), 32);
	fStillUM = B2L_TOUCH_STILL_UM;
	PE_parse_boot_argn("b2l_touch_still", &fStillUM, sizeof(fStillUM));
	gB2LTouch = this;
	registerService();
	IOLog("B2L HID: touch registered; a finger is still within %d um of where it came down\n", fStillUM);
	b2l_hid_resource_publish(provider);
	return true;
}

void
B2LHIDTouch::touch(int finger, bool down, int x, int y)
{
	uint64_t now = mach_absolute_time();
	IOHIDEvent *collection;
	bool any = false;

	if (finger < 0 || finger >= B2L_TOUCH_FINGERS) {
		return;
	}
	x = x < 0 ? 0 : (x > 4095 ? 4095 : x);
	y = y < 0 ? 0 : (y > 4095 ? 4095 : y);

	IOLockLock(fLock);
	bool was = fDown[finger];
	b2l_touch_still_report(&fStill[finger], was, down, fStillUM, &x, &y);
	IOFixed nx = (IOFixed)(((int64_t)x << 16) / 4095);
	IOFixed ny = (IOFixed)(((int64_t)y << 16) / 4095);
	bool moved = down && (nx != fX[finger] || ny != fY[finger]);
	if (was == down && !moved) {
		IOLockUnlock(fLock);
		return;
	}
	/*
	 * The home and app switcher gestures (swipe up from the bottom, and pause)
	 * never worked, while Control Center's pull did. UIKit gives each touch
	 * an edge type from its HID event mask (_UIEventHIDTouchEdgeTypeForHIDEvent:
	 * FromEdgeTip 1, FromCorner 2, SwipePending 3, SwipeLocked 4, else 0), and
	 * the screen-edge gesture features fail a touch whose first sample has
	 * type 0 and recognize one with type 1 (_UISEEdgeTypeFail/Recognize
	 * GestureFeature). An iPhone's touch firmware marks a touch that comes in
	 * from an edge; ours did not, so every bottom swipe failed. A touch that
	 * begins within B2L_TOUCH_EDGE of an edge (0..4095 display coordinates)
	 * now carries FromEdgeTip in all its events; UIKit still applies its own
	 * edge regions by position.
	 */
	if (down && !was) {
		fEdge[finger] = x < B2L_TOUCH_EDGE || x > 4095 - B2L_TOUCH_EDGE || y < B2L_TOUCH_EDGE ||
		    y > 4095 - B2L_TOUCH_EDGE;
	}

	collection = IOHIDEvent::digitizerEvent(now, 0, kIOHIDDigitizerTransducerTypeHand, false, 0, 0, 0);
	if (!collection) {
		IOLockUnlock(fLock);
		return;
	}
	collection->setIntegerValue(kIOHIDEventFieldDigitizerCollection, TRUE);

	UInt32 cmask = 0;
	for (int i = 0; i < B2L_TOUCH_FINGERS; i++) {
		bool d = (i == finger) ? down : fDown[i];
		if (i != finger && !d) {
			continue;
		}
		IOFixed fx = (i == finger && down) ? nx : fX[i];
		IOFixed fy = (i == finger && down) ? ny : fY[i];
		IOHIDEvent *child = IOHIDEvent::digitizerEvent(now, (UInt32)i + 2, kIOHIDDigitizerTransducerTypeFinger,
		    d, d ? 1 : 0, fx, fy);
		if (!child) {
			continue;
		}
		UInt32 mask = 0;
		if (i == finger) {
			if (was != down) {
				mask |= kIOHIDDigitizerEventTouch | kIOHIDDigitizerEventRange;
			}
			if (moved) {
				mask |= kIOHIDDigitizerEventPosition;
			}
			if (!was && down) {
				mask |= kIOHIDDigitizerEventIdentity;
			}
		}
		if (fEdge[i]) {
			mask |= kIOHIDDigitizerEventFromEdgeTip;
		}
		child->setIntegerValue(kIOHIDEventFieldDigitizerIndex, i);
		child->setIntegerValue(kIOHIDEventFieldDigitizerIdentity, i + 2);
		child->setIntegerValue(kIOHIDEventFieldDigitizerTouch, d);
		child->setIntegerValue(kIOHIDEventFieldDigitizerEventMask, mask);
		collection->appendChild(child);
		child->release();
		cmask |= mask;
		any |= d;
	}
	fDown[finger] = down;
	if (down) {
		fX[finger] = nx;
		fY[finger] = ny;
	} else {
		fEdge[finger] = false;
	}
	collection->setFixedValue(kIOHIDEventFieldDigitizerX, nx);
	collection->setFixedValue(kIOHIDEventFieldDigitizerY, ny);
	collection->setIntegerValue(kIOHIDEventFieldDigitizerRange, any);
	collection->setIntegerValue(kIOHIDEventFieldDigitizerTouch, any);
	collection->setIntegerValue(kIOHIDEventFieldDigitizerEventMask, cmask);
	collection->setIntegerValue(kIOHIDEventFieldDigitizerButtonMask, any ? 1 : 0);
	IOLockUnlock(fLock);

	dispatchEvent(collection);
	uint64_t dispatchNS=0;
	absolutetime_to_nanoseconds(mach_absolute_time()-now,&dispatchNS);
	if(dispatchNS>=50000000){
		static unsigned slowSamples;
		if(__atomic_fetch_add(&slowSamples,1,__ATOMIC_RELAXED)<16)
			IOLog("B2L HID: slow touch dispatch us=%llu sender=0x%llx\n",dispatchNS/1000,getRegistryEntryID());
	}
	collection->release();
}

extern "C" void b2l_sleep_end(const char *why);

/*
 * key: 0 power (side button), 1 volume up, 2 volume down, 3 the key below them (Bixby), 4 play/pause (a headset's button: B2LJack.h), 5 home (only
 * from the USB console).
 *
 * Round 177: the key below volume is the iPhone's Action button. It tells of itself as "ring enable" of the telephony page, the ring switch's old
 * usage (SpringBoard takes nothing else there: -[SBActionHardwareButton handleRingerButtonEvent:]); that this phone has a button and not a switch
 * is said by /buttons (uefi/XnuLoader/DeviceTree.c). What it does is chosen in Settings. b2l_action_key=0: Home, as before.
 */
extern "C" void
b2l_hid_key(int key, int down)
{
	static const struct { UInt32 page, usage; } keys[] = {
		{ kHIDPage_Consumer, kHIDUsage_Csmr_Power }, { kHIDPage_Consumer, kHIDUsage_Csmr_VolumeIncrement },
		{ kHIDPage_Consumer, kHIDUsage_Csmr_VolumeDecrement }, { kHIDPage_Telephony, kHIDUsage_Tfon_RingEnable },
		{ kHIDPage_Consumer, kHIDUsage_Csmr_PlayOrPause }, { kHIDPage_Consumer, kHIDUsage_Csmr_Menu },
	};
	static int action = -1;

	if (action < 0) {
		int asked = 1;

		(void)PE_parse_boot_argn("b2l_action_key", &asked, sizeof(asked));
		action = asked != 0;
	}
	if (key == 3 && action == 0) {
		key = 5;
	}
	b2l_sleep_end("a key, or two taps");            /* B2LSleep.h, round 177; let go too: it may have gone down just before the sleep */
	if (gB2LButtons && key >= 0 && key < (int)(sizeof(keys) / sizeof(keys[0]))) {
		gB2LButtons->key(keys[key].page, keys[key].usage, down != 0);
	}
}

/* Rows of the panel hidden above the presented display (camera band),
 * set once by the framebuffer before userspace runs. */
static uint32_t gB2LTouchInset, gB2LTouchPanelRows;

extern "C" void
b2l_hid_set_display_inset(uint32_t inset_rows, uint32_t panel_rows)
{
	if (panel_rows && inset_rows < panel_rows) {
		gB2LTouchInset = inset_rows;
		gB2LTouchPanelRows = panel_rows;
	}
}

/* Raw 0..4095 panel Y to 0..4095 across the presented area below the band;
 * a touch inside the band lands on the top edge. */
extern "C" int
b2l_hid_touch_display_y(int y, uint32_t inset, uint32_t rows)
{
	if (!inset || !rows || inset >= rows) return y;
	int64_t pixel = ((int64_t)y * (int64_t)rows) / 4095 - (int64_t)inset;
	if (pixel < 0) pixel = 0;
	int64_t out = (pixel * 4095) / (int64_t)(rows - inset);
	return (int)(out > 4095 ? 4095 : out);
}

extern "C" void
b2l_hid_touch(int finger, int down, int x, int y)
{
	y = b2l_hid_touch_display_y(y, gB2LTouchInset, gB2LTouchPanelRows);
	if (gB2LTouch) {
		gB2LTouch->touch(finger, down != 0, x, y);
	}
}

/* Round 158: the last finger, and for a pinch the one before it, of the USB console (bsd/dev/b2l_usb_remote.h), already 0..4095 across what iOS shows. The
 * panel numbers its fingers from 0, and ten at once are nobody's. */
extern "C" void
b2l_hid_touch_shown(int second, int down, int x, int y)
{
	if (gB2LTouch) {
		gB2LTouch->touch(B2L_TOUCH_FINGERS - (second != 0 ? 2 : 1), down != 0, x, y);
	}
}

/*
 * IOHIDResource: the HID devices user space makes, CarPlay's above all. In
 * this file because the classes above are its base and no list of the build
 * has to change for it.
 */
#include "B2LHIDResource.h"

/* The sensor hub's sensors (round 136): in this file for the same reason. */
#include "B2LHIDSensors.h"

/* The temperatures (round 151): in this file for the same reason. */
#include "B2LHIDHeat.h"
