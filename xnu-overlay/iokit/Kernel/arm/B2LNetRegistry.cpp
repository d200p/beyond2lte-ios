/*
 * SPDX-License-Identifier: APSL-2.0
 *
 * S10 port, round 110: the registry entries by which Darwin finds en0 (bsd/net/b2l_net.c).
 *
 * Adapted from Scion's drivers/wifi/hakios.wlan.cpp (github.com/Scion-Project/scion-kernel, APSL-2.0, "Claudius
 * for Scion"; it credits the ios-sapphire port, github.com/Angelpro09xd/ios-sapphire, APSL 2.0, for the
 * MobileGestalt finding).
 *
 * en0 is made with the BSD interface KPI and has no IOKit object of its own. SystemConfiguration
 * (SCNetworkInterfaceCopyAll) lists as network interfaces the objects of the class IONetworkInterface; type, unit,
 * name and built-in-ness are properties of the interface, the hardware address one of its parent controller.
 * configd's InterfaceNamer takes an interface that already has IOInterfaceUnit as named (it does not ask
 * IONetworkStack to name it), and configd makes a network service (DHCP and the rest) for an interface it has
 * listed; only an interface with a service can be the one the system routes through.
 *
 * So: a controller of the class IOEthernetController (an IONetworkController, as in IONetworkingFamily) under the
 * platform, the radio's address on it as IOMACAddress, and below it one IONetworkInterface (an
 * IOEthernetInterface) with en0's properties. The classes are ours, named as IONetworkingFamily names its own,
 * which this kernel does not have; none has anything but properties.
 *
 * Wired Ethernet for now: under an IO80211Controller, with IO80211InterfaceRole, it would be a Wi-Fi interface,
 * and wifid and IO80211.framework would then expect the Apple80211 ioctls (Scion's hakios.apple80211.c): a later
 * step.
 */

#include <IOKit/IOLib.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSNumber.h>

extern "C" void B2LNetRegistryStart(const char * name, const uint8_t * address);

class IONetworkController : public IOService
{
	OSDeclareDefaultStructors(IONetworkController);
};

OSDefineMetaClassAndStructors(IONetworkController, IOService);

class IOEthernetController : public IONetworkController
{
	OSDeclareDefaultStructors(IOEthernetController);
};

OSDefineMetaClassAndStructors(IOEthernetController, IONetworkController);

class IONetworkInterface : public IOService
{
	OSDeclareDefaultStructors(IONetworkInterface);
};

OSDefineMetaClassAndStructors(IONetworkInterface, IOService);

class IOEthernetInterface : public IONetworkInterface
{
	OSDeclareDefaultStructors(IOEthernetInterface);
};

OSDefineMetaClassAndStructors(IOEthernetInterface, IONetworkInterface);

class B2LWiFiController : public IOEthernetController
{
	OSDeclareDefaultStructors(B2LWiFiController);
};

OSDefineMetaClassAndStructors(B2LWiFiController, IOEthernetController);

class B2LWiFiInterface : public IOEthernetInterface
{
	OSDeclareDefaultStructors(B2LWiFiInterface);

public:
	virtual IOReturn newUserClient(task_t owningTask, void * securityID, UInt32 type, OSDictionary * properties,
	    IOUserClient ** handler) APPLE_KEXT_OVERRIDE;
};

OSDefineMetaClassAndStructors(B2LWiFiInterface, IOEthernetInterface);

/* There is none; that somebody asked shows that the service was found. */
IOReturn
B2LWiFiInterface::newUserClient(task_t owningTask, void * securityID, UInt32 type, OSDictionary * properties,
    IOUserClient ** handler)
{
	static unsigned said;

	(void) owningTask;
	(void) securityID;
	(void) properties;
	(void) handler;
	if (said++ < 8) {
		IOLog("B2L NET: a user client of type %u is asked of en0's registry entry: there is none\n", (unsigned) type);
	}
	return kIOReturnUnsupported;
}

/* attach, start, register: the service, or NULL */
static IOService *
publish(IOService * service, IOService * provider, const char * name)
{
	if (service == NULL || !service->attach(provider)) {
		OSSafeReleaseNULL(service);
		return NULL;
	}
	service->setName(name);
	if (!service->start(provider)) {
		service->detach(provider);
		service->release();
		return NULL;
	}
	service->registerService();
	return service;
}

static void
setNumber(IOService * service, const char * key, unsigned long long value)
{
	OSNumber * number = OSNumber::withNumber(value, 32);

	if (number != NULL) {
		service->setProperty(key, number);
		number->release();
	}
}

/* Once, when en0 exists. The address goes into the registry only, never the log. */
void
B2LNetRegistryStart(const char * name, const uint8_t * address)
{
	IOService * platform = IOService::getPlatform();
	B2LWiFiController * controller = OSTypeAlloc(B2LWiFiController);
	B2LWiFiInterface * interface = OSTypeAlloc(B2LWiFiInterface);
	OSData * mac;

	if (platform == NULL || controller == NULL || interface == NULL || !controller->init() || !interface->init()) {
		OSSafeReleaseNULL(controller);
		OSSafeReleaseNULL(interface);
		IOLog("B2L NET: en0's registry entries cannot be made\n");
		return;
	}
	if ((mac = OSData::withBytes(address, 6)) != NULL) {
		controller->setProperty("IOMACAddress", mac);
		mac->release();
	}
	controller->setProperty("IOBuiltin", true);
	controller->setProperty("IOVendor", "Broadcom");
	controller->setProperty("IOModel", "BCM4375");
	controller = (B2LWiFiController *) publish(controller, platform, "B2LWiFiController");
	if (controller == NULL) {
		interface->release();
		IOLog("B2L NET: en0's controller entry did not start\n");
		return;
	}
	interface->setProperty("IOInterfaceName", name);
	interface->setProperty("BSD Name", name);
	interface->setProperty("IOInterfaceNamePrefix", "en");
	setNumber(interface, "IOInterfaceType", 6);                             /* IFT_ETHER */
	setNumber(interface, "IOInterfaceUnit", (unsigned long long) (name[2] - '0'));
	setNumber(interface, "IOMaxTransferUnit", 1500);
	interface->setProperty("IOBuiltin", true);
	interface->setProperty("IOPrimaryInterface", true);
	if (publish(interface, controller, "B2LWiFiInterface") == NULL) {
		IOLog("B2L NET: en0's interface entry did not start\n");
	} else {
		interface->release();
		IOLog("B2L NET: en0's registry entries published (an Ethernet controller and interface)\n");
	}
	controller->release();
}
