/*
 * SPDX-License-Identifier: APSL-2.0
 *
 * S10 port, round 177: the flash in the registry, as iOS looks for it.
 *
 * The flash is read by the port's own block devices (bsd/dev/b2l_ufs_disk.c), without IOStorageFamily, and had no entry in the
 * registry. iOS 27 asks the registry, not the devices, how large it is, and every answer was "no such disk":
 *
 *   - MobileGestalt's NANDSize, CacheDelete, SoftwareUpdateServices: the service whose BSD Name is "disk0", its Size. Without it the
 *     capacity in Settings > General > iPhone Storage was zero, and what was used a negative number;
 *   - spaceattributiond, which measures each app for the same page: the volume whose Role is System, two parents above it a disk with a
 *     name, above that an IOBlockStorageDevice, and of this one's first IOMedia the Size.
 *
 * So: one IOBlockStorageDevice, under it the IOMedia "disk0" with what the flash says of itself, under it the disk of the volumes,
 * its container and the system volume. None has anything but properties: nothing can be opened, mounted or ejected through them. Whole,
 * not a leaf, and with a partition table as its content, disk0 is nothing that DiskArbitration would probe for a volume, and it is not
 * removable, which is what diskarbitrationd is started for. The volume has no BSD Name and no RoleValue: APFS's tools look for the
 * volumes by these and would then ask the container for what only Apple's driver does.
 *
 * And launchd's question. It starts spaceattributiond only where the device tree's node "filesystems" has "e-apfs": iOS's data is on
 * APFS. Here it is, but the tree must not say it to everybody: the key store, usermanagerd and mount read the same property and would
 * expect an encrypted volume with its keys. launchd asks with a call of its own, by name (IOUserClient.cpp), and that one is answered.
 *
 * The classes are ours, named as IOStorageFamily and Apple's APFS name theirs, which this kernel has not. Boot-arg b2l_disk0=0: none
 * of this, as before the round; b2l_app_sizes=0: the disk, but launchd is told that there is no APFS.
 */

#include <IOKit/IOLib.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOService.h>
#include <libkern/c++/OSArray.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
#include <pexpert/pexpert.h>

extern "C" void B2LStoragePublish(unsigned long long bytes, unsigned block, int major, int minor, int systemVolume, int dataVolume);
extern "C" int B2LStorageAnswers(const char * name);

class IOBlockStorageDevice : public IOService
{
	OSDeclareDefaultStructors(IOBlockStorageDevice);
};
OSDefineMetaClassAndStructors(IOBlockStorageDevice, IOService);

class IOMedia : public IOService
{
	OSDeclareDefaultStructors(IOMedia);
};
OSDefineMetaClassAndStructors(IOMedia, IOService);

class B2LVolumesDisk : public IOService
{
	OSDeclareDefaultStructors(B2LVolumesDisk);
};
OSDefineMetaClassAndStructors(B2LVolumesDisk, IOService);

class AppleAPFSContainer : public IOService
{
	OSDeclareDefaultStructors(AppleAPFSContainer);
};
OSDefineMetaClassAndStructors(AppleAPFSContainer, IOService);

class AppleAPFSVolume : public IOService
{
	OSDeclareDefaultStructors(AppleAPFSVolume);
};
OSDefineMetaClassAndStructors(AppleAPFSVolume, IOService);

static bool gB2LAppSizes;       /* the data is on APFS, and spaceattributiond finds its disk: it can be started */

static void
setNumber(IOService * service, const char * key, unsigned long long value, unsigned bits)
{
	OSNumber * number = OSNumber::withNumber(value, bits);

	if (number != NULL) {
		service->setProperty(key, number);
		number->release();
	}
}

static void
setString(IOService * service, const char * dictionary, const char * key, const char * value)
{
	OSDictionary * all = OSDictionary::withCapacity(1);
	OSString * string = OSString::withCString(value);

	if (all != NULL && string != NULL && all->setObject(key, string)) {
		service->setProperty(dictionary, all);
	}
	OSSafeReleaseNULL(string);
	OSSafeReleaseNULL(all);
}

/* Below PROVIDER, for good: the service, or NULL (and then nothing is left of it). Its reference is the caller's, who keeps it. */
static IOService *
publish(IOService * service, IOService * provider, const char * name)
{
	if (service == NULL) {
		return NULL;
	}
	if (provider == NULL || !service->attach(provider)) {
		service->release();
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

template <class T> static T *
made(void)
{
	T * service = OSTypeAlloc(T);

	if (service != NULL && !service->init()) {
		OSSafeReleaseNULL(service);
	}
	return service;
}

/* Once, from b2l_data_volume_mount: the volumes are mounted, no program runs yet. */
void
B2LStoragePublish(unsigned long long bytes, unsigned block, int major, int minor, int systemVolume, int dataVolume)
{
	int wanted = 1, sizes = 1;
	IOService * device, * flash, * volumes, * container, * volume = NULL;

	(void) PE_parse_boot_argn("b2l_disk0", &wanted, sizeof(wanted));
	(void) PE_parse_boot_argn("b2l_app_sizes", &sizes, sizeof(sizes));
	if (!wanted) {
		IOLog("B2L STORAGE: disk0 is not wanted\n");
		return;
	}
	if ((device = made<IOBlockStorageDevice>()) != NULL) {
		setString(device, "Device Characteristics", "Medium Type", "Solid State");
		setString(device, "Protocol Characteristics", "Physical Interconnect Location", "Internal");
	}
	device = publish(device, IOService::getPlatform(), "B2LFlash");
	if ((flash = made<IOMedia>()) != NULL) {
		flash->setProperty("BSD Name", "disk0");
		setNumber(flash, "BSD Unit", 0, 32);
		setNumber(flash, "BSD Major", (unsigned long long) major, 32);
		setNumber(flash, "BSD Minor", (unsigned long long) minor, 32);
		setNumber(flash, "Size", bytes, 64);
		setNumber(flash, "Preferred Block Size", block, 64);
		flash->setProperty("Content", "GUID_partition_scheme");
		flash->setProperty("Content Hint", "");
		flash->setProperty("Whole", true);
		flash->setProperty("Leaf", false);
		flash->setProperty("Writable", false);          /* (whole; each volume is written through its own device) */
		flash->setProperty("Removable", false);
		flash->setProperty("Ejectable", false);
	}
	flash = publish(flash, device, "B2LFlash Media");
	if (flash == NULL) {
		IOLog("B2L STORAGE: disk0's registry entry cannot be made\n");
		return;
	}
	if (systemVolume) {
		OSString * role = OSString::withCString("System");
		const OSObject * list[1] = { role };
		OSArray * roles = role != NULL ? OSArray::withObjects(list, 1) : NULL;

		if ((volumes = made<B2LVolumesDisk>()) != NULL) {
			volumes->setProperty("BSD Name", "disk1");
		}
		volumes = publish(volumes, flash, "B2LVolumes");
		container = publish(made<AppleAPFSContainer>(), volumes, "AppleAPFSContainer");
		if (roles != NULL && (volume = made<AppleAPFSVolume>()) != NULL) {
			volume->setProperty("Role", roles);
		}
		volume = publish(volume, container, "System");
		OSSafeReleaseNULL(roles);
		OSSafeReleaseNULL(role);
	}
	gB2LAppSizes = sizes != 0 && dataVolume && volume != NULL;
	IOLog("B2L STORAGE: disk0 of %llu MB in the registry%s; the sizes of the apps %s\n", bytes / 1000000,
	    volume != NULL ? ", with the system volume" : "", gB2LAppSizes ? "are measured" : "are not");
}

/* From is_io_device_tree_entry_exists_with_name: launchd's _LimitLoadToDeviceTree. Only this one question. */
int
B2LStorageAnswers(const char * name)
{
	return gB2LAppSizes && strncmp(name, "filesystems:e-apfs", sizeof(io_name_t)) == 0;
}
