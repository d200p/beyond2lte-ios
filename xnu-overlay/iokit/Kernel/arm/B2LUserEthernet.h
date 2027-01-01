/*
 * SPDX-License-Identifier: APSL-2.0
 *
 * Round 176: IOUserEthernetResource, the service by which a program asks for a network interface and is its other end. Included
 * by B2LNetRegistry.cpp, whose classes the interface's entries are made of. What for, and whose an interface is:
 * bsd/net/b2l_user_ethernet.h; its frames: bsd/net/b2l_user_ethernet_if.h.
 *
 * The questions, as IOKit.framework of 24B156 puts them (IOEthernetControllerCreate and those after it, 0x18f163ba8):
 *   0  a dictionary, serialized: HardwareAddress, and IOUserEthernetInterfaceMergeProperties for the interface's own entry.
 *      The answer is the number of that entry, an IONetworkInterface, by which IOKit finds it and the socket is tied to it
 *   1  the link is up, or down
 *   2  is the interface up?
 *   4  save power: there is nothing here that could, and that is the answer
 * An empty message goes to the port when it has its name, and when it goes up or down; IOKit then asks.
 */
#include <IOKit/IOKitKeysPrivate.h>
#include <libkern/c++/OSCollectionIterator.h>
#include <libkern/c++/OSUnserialize.h>
#include <libkern/c++/OSDictionary.h>
#include <kern/ipc_mig.h>
#include <net/if.h>
#include <sys/proc.h>

extern "C" int b2l_ueth_make(void * client, const uint8_t address[6], uint32_t mtu, char * name, size_t room, unsigned * unit);
extern "C" void b2l_ueth_known(int place, uint64_t id);
extern "C" void b2l_ueth_link(int place, int up);
extern "C" int b2l_ueth_enabled(int place);
extern "C" void b2l_ueth_leave(int place);
extern "C" void b2l_user_ethernet_changed(void * client);
extern "C" bool b2l_user_ethernet_address(const void * address, size_t bytes);

#define B2L_UETH_MAY            "com.apple.networking.ethernet.user-access"
#define B2L_UETH_WORDS_MAX      16384u

class IOUserEthernetResource : public IOService
{
	OSDeclareDefaultStructors(IOUserEthernetResource);
};
OSDefineMetaClassAndStructors(IOUserEthernetResource, IOService);

class IOUserEthernetController : public IOEthernetController
{
	OSDeclareDefaultStructors(IOUserEthernetController);
};
OSDefineMetaClassAndStructors(IOUserEthernetController, IOEthernetController);

class IOUserEthernetInterface : public IOEthernetInterface
{
	OSDeclareDefaultStructors(IOUserEthernetInterface);
};
OSDefineMetaClassAndStructors(IOUserEthernetInterface, IOEthernetInterface);

class IOUserEthernetResourceUserClient : public IOUserClient
{
	OSDeclareDefaultStructors(IOUserEthernetResourceUserClient);
	IOLock * fLock;                 /* the port: the network's own thread may use it while the program goes */
	mach_port_t fPort;
	int fPlace;                     /* -1: no interface */
	IOService * fController;
	IOReturn make(IOExternalMethodArguments * args);
	void leave(void);
public:
	void changed(void);
	bool initWithTask(task_t owner, void * security, UInt32 type) APPLE_KEXT_OVERRIDE;
	bool start(IOService * provider) APPLE_KEXT_OVERRIDE;
	void stop(IOService * provider) APPLE_KEXT_OVERRIDE;
	void free(void) APPLE_KEXT_OVERRIDE;
	IOReturn clientClose(void) APPLE_KEXT_OVERRIDE;
	IOReturn registerNotificationPort(mach_port_t port, UInt32 type, UInt32 refCon) APPLE_KEXT_OVERRIDE;
	IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments * args, IOExternalMethodDispatch * dispatch, OSObject * target,
	    void * reference) APPLE_KEXT_OVERRIDE;
};
OSDefineMetaClassAndStructors(IOUserEthernetResourceUserClient, IOUserClient);

bool
IOUserEthernetResourceUserClient::initWithTask(task_t owner, void * security, UInt32 type)
{
	OSObject * may = copyClientEntitlement(owner, B2L_UETH_MAY);
	const bool allowed = may == kOSBooleanTrue;

	OSSafeReleaseNULL(may);
	if (!allowed || !IOUserClient::initWithTask(owner, security, type)) {
		return false;
	}
	fPort = MACH_PORT_NULL;
	fPlace = -1;
	fController = NULL;
	fLock = IOLockAlloc();
	return fLock != NULL;
}

bool
IOUserEthernetResourceUserClient::start(IOService * provider)
{
	if (!IOUserClient::start(provider)) {
		return false;
	}
	setProperty(kIOUserClientDefaultLockingKey, kOSBooleanTrue);
	setProperty(kIOUserClientDefaultLockingSetPropertiesKey, kOSBooleanTrue);
	setProperty(kIOUserClientDefaultLockingSingleThreadExternalMethodKey, kOSBooleanTrue);
	return true;
}

void
IOUserEthernetResourceUserClient::leave(void)
{
	const int place = fPlace;

	fPlace = -1;
	if (place >= 0) {
		b2l_ueth_leave(place);          /* from here on nobody calls changed() */
	}
	if (fController != NULL) {
		fController->terminate();       /* the interface's entry goes with it */
		OSSafeReleaseNULL(fController);
	}
}

IOReturn
IOUserEthernetResourceUserClient::clientClose(void)
{
	if (!isInactive()) {
		terminate();
	}
	return kIOReturnSuccess;
}

void
IOUserEthernetResourceUserClient::stop(IOService * provider)
{
	leave();
	IOUserClient::stop(provider);
}

void
IOUserEthernetResourceUserClient::free(void)
{
	if (fPort != MACH_PORT_NULL) {
		releaseNotificationPort(fPort);
		fPort = MACH_PORT_NULL;
	}
	if (fLock != NULL) {
		IOLockFree(fLock);
		fLock = NULL;
	}
	IOUserClient::free();
}

IOReturn
IOUserEthernetResourceUserClient::registerNotificationPort(mach_port_t port, UInt32 type, UInt32 refCon)
{
	(void) type;
	(void) refCon;
	IOLockLock(fLock);
	const mach_port_t old = fPort;
	fPort = port;
	IOLockUnlock(fLock);
	if (old != MACH_PORT_NULL) {
		releaseNotificationPort(old);
	}
	return kIOReturnSuccess;
}

/* One empty message, and none waited for: a port that is full has one there already, which says the same. */
void
IOUserEthernetResourceUserClient::changed(void)
{
	IOLockLock(fLock);
	if (fPort != MACH_PORT_NULL) {
		mach_msg_header_t message = {};

		message.msgh_bits = MACH_MSGH_BITS(MACH_MSG_TYPE_COPY_SEND, 0);
		message.msgh_size = sizeof(message);
		message.msgh_remote_port = fPort;
		(void) mach_msg_send_from_kernel_with_options(&message, sizeof(message), MACH64_SEND_TIMEOUT, MACH_MSG_TIMEOUT_NONE);
	}
	IOLockUnlock(fLock);
}

extern "C" void
b2l_user_ethernet_changed(void * client)
{
	((IOUserEthernetResourceUserClient *) client)->changed();
}

IOReturn
IOUserEthernetResourceUserClient::make(IOExternalMethodArguments * args)
{
	IOService * controller = OSTypeAlloc(IOUserEthernetController);
	IOUserEthernetInterface * interface = OSTypeAlloc(IOUserEthernetInterface);
	OSObject * words = NULL;
	IOReturn result = kIOReturnBadArgument;

	if (args->structureInput != NULL && args->structureInputSize != 0 && args->structureInputSize <= B2L_UETH_WORDS_MAX) {
		words = OSUnserializeXML((const char *) args->structureInput, args->structureInputSize, (OSString **) NULL);
	}
	OSDictionary * const wanted = OSDynamicCast(OSDictionary, words);
	OSData * const mac = wanted != NULL ? OSDynamicCast(OSData, wanted->getObject("HardwareAddress")) : NULL;
	OSDictionary * const more = wanted != NULL ?
	    OSDynamicCast(OSDictionary, wanted->getObject("IOUserEthernetInterfaceMergeProperties")) : NULL;
	OSNumber * const mtu = more != NULL ? OSDynamicCast(OSNumber, more->getObject("MaxTransferUnit")) : NULL;
	char name[IFNAMSIZ] = "";
	unsigned unit = 0;
	bool found = false;

	if (mac == NULL || !b2l_user_ethernet_address(mac->getBytesNoCopy(), mac->getLength())) {
		IOLog("B2L BT NET: an interface without an address of its own is asked for: refused\n");
	} else if (controller == NULL || interface == NULL || !controller->init() || !interface->init()) {
		result = kIOReturnNoMemory;
	} else if ((fPlace = b2l_ueth_make(this, (const uint8_t *) mac->getBytesNoCopy(), mtu != NULL ? mtu->unsigned32BitValue() : 0, name,
	    sizeof(name), &unit)) < 0) {
		result = kIOReturnNoResources;
	} else {
		result = kIOReturnError;
		controller->setProperty("IOMACAddress", mac);
		controller->setProperty("IOBuiltin", true);
		/*
		 * Round 177: both on this very thread. IOKit's library looks the interface up by its number as soon as this call has returned
		 * (IOServiceGetMatchingService), and that finds only what has been through its matching; left to a thread of its own, as
		 * registerService() does, it was not there yet, and bluetoothd gave the interface up each time (boot 193, five of five).
		 */
		controller = publish(controller, getProvider(), "IOUserEthernetController", kIOServiceSynchronous);
		if (controller != NULL) {
			if (more != NULL) {
				OSCollectionIterator * keys = OSCollectionIterator::withCollection(more);
				OSSymbol * key;
				while (keys != NULL && (key = OSDynamicCast(OSSymbol, keys->getNextObject())) != NULL) {
					interface->setProperty(key, more->getObject(key));
				}
				OSSafeReleaseNULL(keys);
			}
			interface->setProperty("IOInterfaceName", name);
			interface->setProperty("BSD Name", name);
			interface->setProperty("IOInterfaceNamePrefix", "en");
			setNumber(interface, "IOInterfaceType", 6);             /* IFT_ETHER */
			setNumber(interface, "IOInterfaceUnit", unit);
			setNumber(interface, "IOMaxTransferUnit", mtu != NULL ? mtu->unsigned32BitValue() : 1500);
			interface->setProperty("IOBuiltin", true);
			interface->setProperty("IOPrimaryInterface", false);
			/*
			 * Round 179: an entry has its number from the moment it is attached, and not before. Written down earlier it was 0, and the
			 * program's socket, which names the interface by that number, was refused (boot 197: "Could not get interface").
			 */
			if (publish(interface, controller, "IOUserEthernetInterface", kIOServiceSynchronous) != NULL) {
				b2l_ueth_known(fPlace, interface->getRegistryEntryID());
				found = (interface->getState() & kIOServiceMatchedState) != 0;
				args->scalarOutput[0] = interface->getRegistryEntryID();
				args->scalarOutputCount = 1;
				result = kIOReturnSuccess;
			} else {
				interface = NULL;       /* (publish() let go of it) */
			}
			fController = controller;       /* leave() ends it */
			controller = NULL;
		}
	}
	OSSafeReleaseNULL(words);
	OSSafeReleaseNULL(controller);
	OSSafeReleaseNULL(interface);
	if (result != kIOReturnSuccess) {
		leave();
	} else {
		IOLog("B2L BT NET: %s is there for a program (pid %d)%s\n", name, proc_selfpid(), found ? "" :
		    ", BUT NOT YET TO BE FOUND: it will give it up");            /* never its address */
		changed();
	}
	return result;
}

IOReturn
IOUserEthernetResourceUserClient::externalMethod(uint32_t selector, IOExternalMethodArguments * args, IOExternalMethodDispatch * dispatch,
    OSObject * target, void * reference)
{
	(void) dispatch;
	(void) target;
	(void) reference;
	if (isInactive()) {
		return kIOReturnOffline;
	}
	switch (selector) {
	case 0:
		return args->scalarOutput == NULL || args->scalarOutputCount < 1 ? kIOReturnBadArgument :
		       fPlace >= 0 ? kIOReturnBusy : make(args);
	case 1:
		if (args->scalarInputCount != 1 || fPlace < 0) {
			return kIOReturnBadArgument;
		}
		b2l_ueth_link(fPlace, args->scalarInput[0] != 0);
		return kIOReturnSuccess;
	case 2:
		if (args->scalarOutput == NULL || args->scalarOutputCount < 1 || fPlace < 0) {
			return kIOReturnBadArgument;
		}
		args->scalarOutput[0] = (uint64_t) b2l_ueth_enabled(fPlace);
		args->scalarOutputCount = 1;
		return kIOReturnSuccess;
	default:
		return kIOReturnUnsupported;
	}
}

/* Once, with en0's entries. */
static void
userEthernetStart(IOService * platform)
{
	IOService * resource = OSTypeAlloc(IOUserEthernetResource);
	int on = 1;

	PE_parse_boot_argn("b2l_bt_net", &on, sizeof(on));
	if (on == 0 || resource == NULL || !resource->init()) {
		OSSafeReleaseNULL(resource);
		IOLog("B2L BT NET: no network over Bluetooth%s\n", on == 0 ? " (b2l_bt_net=0)" : "");
		return;
	}
	resource->setProperty("IOUserClientClass", "IOUserEthernetResourceUserClient");
	if (publish(resource, platform, "IOUserEthernetResource") != NULL) {    /* (kept) */
		IOLog("B2L BT NET: a program may ask for a network interface\n");
	}
}
