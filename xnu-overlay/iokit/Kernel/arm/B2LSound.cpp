/* SPDX-License-Identifier: BSD-2-Clause
 * The S10's loudspeaker for iOS: this tree's place for the audio driver of
 * malthiscode/ios-b1lte (B2LAudio.h, BSD-2-Clause, the same phone), and the
 * two things iOS's own audio needs to know of the phone before it starts it.
 *
 * B2LAudio.h does all the hardware: it reads what S-Boot left (power domain,
 * clocks, pins), asks the two CS35L40 amplifiers who they are over a
 * bit-banged I2C, sets them up as Samsung's driver does for this board, makes
 * the ABOX play a ring of samples on UAIF1, and then serves the frames iOS
 * writes to /dev/hakios-audio (bsd/kern/b2l_hakios_dev.h) through
 * b2l_audio_sink(). Each stage runs only if the one before worked, and every
 * register it changes is logged with its value before. There it is called
 * from the CPU coordinator's thread; here from this service's own thread, a
 * few seconds after the drivers start, never on the boot path.
 *
 * The amplifiers have no protection firmware (ios-b1lte's notes): the driver
 * keeps the speaker's ceiling 6 dB under full scale (b2l_audio_max, eighths of
 * a dB, never less than 3 dB) and mutes on any error bit.
 * Round 130, the owner's decision: both speakers play (the earpiece is the top
 * one) and the amplifiers have the levels Android gives them: PCM gain 17, the
 * ceiling at 0 dB, the boost converters on. The firmware is still not there;
 * B2LAudio.h (A6) says what stands guard instead. b2l_audio_top=0,
 * b2l_audio_boost=0, b2l_audio_max=48 and b2l_audio_gain=13 are the way back.
 *
 * Boot arguments, all ios-b1lte's: b2l_audio=0..7 (0 off, 1 to 5 the look and
 * the set-up stages, 6 an audible beep, 7 the default: iOS's path, silent
 * until iOS plays), b2l_audio_max, b2l_audio_adt=0 (no acoustic id).
 *
 * What iOS needs to know (ios-b1lte builds 0273 to 0277):
 * - IODeviceTree:/product/audio acoustic-id: without it iOS's VirtualAudio
 *   has no routing for the phone ("Product with Acoustic ID '0' is not
 *   handled") and never starts the speaker. 8017 is the iPhone17,2's, the
 *   model this port presents.
 * - /product product-id, for audiomxd alone: b2l_product_id_for() below.
 */
#include <pexpert/arm64/board_config.h>
#if defined(B2L)
#include <IOKit/IOService.h>
#include <IOKit/IOLib.h>
#include <IOKit/IORegistryEntry.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <libkern/c++/OSData.h>
#include <pexpert/pexpert.h>
#include <kern/thread.h>
#include <kern/clock.h>
#include <sys/errno.h>
#include <string.h>
#include "B2LAudio.h"

extern "C" void proc_selfname(char *buf, int size);

/* MobileGestalt's product type is found by /product product-id (20 bytes),
 * and audiomxd's VirtualAudio wants it (its ProductID) beside the acoustic
 * id. ios-b1lte sets the property and hides it from everyone else, because
 * backboardd ends once MobileGestalt knows a D94 ("CoreAnimation: Failed to
 * create SILManager", their build 0275). Here it is not in the registry at
 * all: a read of that one property by name, by audiomxd, is answered with it
 * (iokit/Kernel/IOUserClient.cpp, the four by-name reads), so that no other
 * process can come to see it, whole-dictionary reads included. The value is
 * the iPhone17,2's public per-model id, as ios-b1lte gives it.
 * Boot argument b2l_product_id=0: nobody gets it. An object the caller
 * releases, or NULL. */
extern "C" OSObject *
b2l_product_id_for(IORegistryEntry *entry, const char *name)
{
	static int mode = -1;
	static const uint8_t d94[20] = { 0x4f, 0xcb, 0x57, 0xa0, 0xbb, 0x4e, 0x68, 0xfc, 0x2a, 0xe7,
		                         0x03, 0x83, 0x73, 0x52, 0x95, 0xe2, 0xa9, 0xbc, 0x69, 0x19 };
	if (entry == nullptr || name == nullptr) {
		return nullptr;
	}
	if (strcmp(name, "product-id") != 0) {
		/* Round 126: every other property read by name that its entry does not
		 * have passes here and nowhere else: counted (bsd/kern/b2l_miss.h). */
		b2l_miss("property", entry->getMetaClass()->getClassName(), name, 0, 0);
		return nullptr;
	}
	if (mode < 0) {
		int v = 1;
		PE_parse_boot_argn("b2l_product_id", &v, sizeof(v));
		mode = v;
	}
	if (mode == 0) {
		return nullptr;
	}
	char who[32];
	who[0] = 0;
	proc_selfname(who, sizeof(who));
	if (strcmp(who, "audiomxd") != 0) {
		return nullptr;
	}
	IORegistryEntry *product = IORegistryEntry::fromPath("/product", gIODTPlane);
	bool is_product = product == entry;
	OSSafeReleaseNULL(product);
	if (!is_product) {
		return nullptr;
	}
	static unsigned said;
	if (said++ < 4) {
		b2l_diag_record("B2L AUDIO: audiomxd reads /product product-id: the iPhone17,2's\n");
	}
	return OSData::withBytes(d94, sizeof(d94));
}

class B2LSound : public IOService {
	OSDeclareDefaultStructors(B2LSound);
	static void soundThread(void *arg, wait_result_t);
	static void acousticId(void);
public:
	bool start(IOService *provider) APPLE_KEXT_OVERRIDE;
};
OSDefineMetaClassAndStructors(B2LSound, IOService);

/* /product is the loader's (uefi/XnuLoader/DeviceTree.c); only the child and
 * its one property are added, and only if they are not there. */
void
B2LSound::acousticId(void)
{
	int on = 1;
	PE_parse_boot_argn("b2l_audio_adt", &on, sizeof(on));
	IORegistryEntry *product = on ? IORegistryEntry::fromPath("/product", gIODTPlane) : nullptr;
	IORegistryEntry *audio = product ? IORegistryEntry::fromPath("/product/audio", gIODTPlane) : nullptr;
	bool made = false;
	if (product && !audio) {
		audio = new IORegistryEntry;
		if (audio && !audio->init()) {
			OSSafeReleaseNULL(audio);
		}
		if (audio) {
			audio->setName("audio");
			OSData *name = OSData::withBytes("audio", 6);
			if (name) {
				audio->setProperty("name", name);
				name->release();
			}
			if (audio->attachToParent(product, gIODTPlane)) {
				made = true;
			} else {
				OSSafeReleaseNULL(audio);
			}
		}
	}
	if (audio && !audio->getProperty("acoustic-id")) {
		const uint32_t id = 8017;
		OSData *v = OSData::withBytes(&id, sizeof(id));
		if (v) {
			audio->setProperty("acoustic-id", v);
			v->release();
		}
	}
	b2l_diag_record("B2L AUDIO: device tree /product/audio acoustic-id=8017 %s (node %s)\n",
	    !on ? "off (b2l_audio_adt=0)" : !product ? "FAILED: no /product" : audio ? "set" : "FAILED",
	    made ? "made" : "as found");
	OSSafeReleaseNULL(audio);
	OSSafeReleaseNULL(product);
}

void
B2LSound::soundThread(void *arg, wait_result_t)
{
	B2LSound *self = (B2LSound *)arg;
	/* after the first rush of the drivers; iOS's audio starts tens of seconds later */
	IOSleep(4000);
	b2l_audio_probe();
	self->release();
}

bool
B2LSound::start(IOService *provider)
{
	if (!IOService::start(provider)) {
		return false;
	}
	uint32_t level = 7;
	PE_parse_boot_argn("b2l_audio", &level, sizeof(level));
	if (level != 0) {
		acousticId();   /* before audiomxd can ask */
	}
	thread_t th;
	retain();
	if (kernel_thread_start(&B2LSound::soundThread, this, &th) == KERN_SUCCESS) {
		thread_deallocate(th);
	} else {
		release();
		b2l_diag_record("B2L AUDIO: thread start failed\n");
	}
	return true;   /* never on the boot path */
}
#endif /* B2L */
