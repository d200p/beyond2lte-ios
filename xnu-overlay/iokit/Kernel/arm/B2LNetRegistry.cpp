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
 * Mode 25: wired Ethernet. Round 111, mode 26 (wireless): as malthiscode/ios-b1lte's drivers/wifi/B2LHakiosWLAN.cpp
 * (APSL-2.0, from HakiOS) makes them: the controller is an IO80211Controller named AppleWLANDriver with the
 * property WiFiHardwareHealthy (iOS 26's wifid waits for both before it powers the radio), under the device tree's
 * "wlan" node (the platform when there is none), with the radio's address on that node as local-mac-address (where
 * MobileGestalt reads it first); the interface has IO80211InterfaceRole "Infrastructure", by which wifid finds its
 * device. wifid then talks Apple80211 through en0's ioctls (bsd/net/b2l_net.c -> b2l_hakios_apple80211.c).
 */

#include <IOKit/IOLib.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSNumber.h>

extern "C" void B2LNetRegistryStart(const char * name, const uint8_t * address, int wireless);
extern "C" void B2LNetRegistryVirtual(const char * name, const char * prefix, const char * role, const uint8_t * address,
    unsigned mtu);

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
class IO80211Controller : public IOEthernetController
{
	OSDeclareDefaultStructors(IO80211Controller);
};
OSDefineMetaClassAndStructors(IO80211Controller, IOEthernetController);
class B2LWLANController : public IO80211Controller
{
	OSDeclareDefaultStructors(B2LWLANController);
};
OSDefineMetaClassAndStructors(B2LWLANController, IO80211Controller);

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
publish(IOService * service, IOService * provider, const char * name, IOOptionBits how = 0)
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
	service->registerService(how);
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

#include "B2LUserEthernet.h"

static IOService * gB2LNetController;   /* en0's, for the ones that come after it. Never taken away. */

/* Once, when en0 exists. The address goes into the registry only, never the log. */
void
B2LNetRegistryStart(const char * name, const uint8_t * address, int wireless)
{
	IOService * platform = IOService::getPlatform();
	OSDictionary * match = wireless ? IOService::nameMatching("wlan") : NULL;
	IOService * node = match != NULL ? IOService::copyMatchingService(match) : NULL;   /* the device tree's */
	IOService * controller = wireless ? (IOService *) OSTypeAlloc(B2LWLANController) :
	    (IOService *) OSTypeAlloc(B2LWiFiController);
	B2LWiFiInterface * interface = OSTypeAlloc(B2LWiFiInterface);
	OSData * mac;

	OSSafeReleaseNULL(match);
	if (platform == NULL || controller == NULL || interface == NULL || !controller->init() || !interface->init()) {
		OSSafeReleaseNULL(controller);
		OSSafeReleaseNULL(interface);
		OSSafeReleaseNULL(node);
		IOLog("B2L NET: en0's registry entries cannot be made\n");
		return;
	}
	if ((mac = OSData::withBytes(address, 6)) != NULL) {
		controller->setProperty("IOMACAddress", mac);
		if (node != NULL) {
			node->setProperty("local-mac-address", mac);
		}
		mac->release();
	}
	controller->setProperty("IOBuiltin", true);
	controller->setProperty("IOVendor", "Broadcom");
	controller->setProperty("IOModel", "BCM4375");
	if (wireless) {
		controller->setProperty("WiFiHardwareHealthy", true);
	}
	IOLog("B2L NET: en0's controller goes under %s\n", node != NULL ? "the device tree's wlan node" :
	    "the platform (no wlan node)");
	controller = publish(controller, node != NULL ? node : platform, wireless ? "AppleWLANDriver" :
	    "B2LWiFiController");
	OSSafeReleaseNULL(node);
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
	if (wireless) {
		interface->setProperty("IO80211InterfaceRole", "Infrastructure");
	}
	if (publish(interface, controller, "B2LWiFiInterface") == NULL) {
		IOLog("B2L NET: en0's interface entry did not start\n");
	} else {
		interface->release();
		IOLog("B2L NET: en0's registry entries published (%s)\n", wireless ?
		    "an IO80211Controller, AppleWLANDriver, and its Infrastructure interface" :
		    "an Ethernet controller and interface");
	}
	gB2LNetController = controller;         /* (kept) */
	userEthernetStart(platform);
}

/*
 * Round 171: another interface of the same radio (awdl0, bsd/net/b2l_awdl.h). IO80211.framework finds it by IOInterfaceName and
 * takes it for a virtual one by IO80211VirtualInterfaceRole ("AirLink"); SystemConfiguration, which would list it among the
 * networks a person can choose, leaves those with such a role out.
 */
void
B2LNetRegistryVirtual(const char * name, const char * prefix, const char * role, const uint8_t * address, unsigned mtu)
{
	B2LWiFiInterface * interface = gB2LNetController != NULL ? OSTypeAlloc(B2LWiFiInterface) : NULL;
	OSData * mac;

	if (interface == NULL || !interface->init()) {
		OSSafeReleaseNULL(interface);
		IOLog("B2L NET: %s's registry entry cannot be made\n", name);
		return;
	}
	if ((mac = OSData::withBytes(address, 6)) != NULL) {
		interface->setProperty("IOMACAddress", mac);
		mac->release();
	}
	interface->setProperty("IOInterfaceName", name);
	interface->setProperty("BSD Name", name);
	interface->setProperty("IOInterfaceNamePrefix", prefix);
	setNumber(interface, "IOInterfaceType", 6);                             /* IFT_ETHER */
	setNumber(interface, "IOInterfaceUnit", 0);
	setNumber(interface, "IOMaxTransferUnit", mtu);
	interface->setProperty("IOBuiltin", true);
	interface->setProperty("IOPrimaryInterface", false);
	interface->setProperty("IO80211VirtualInterfaceRole", role);
	if (publish(interface, gB2LNetController, "B2LWiFiInterface") == NULL) {
		IOLog("B2L NET: %s's registry entry did not start\n", name);
	} else {
		interface->release();
		IOLog("B2L NET: %s's registry entry published (%s)\n", name, role);
	}
}
