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
 * The amplifiers' protection firmware is Samsung's and is not in this tree: since
 * round 151 the owner's own copy is put into the finished image on their computer
 * (scripts/attach-amp-firmware.py, b2l_amp_plan.h) and started by b2l_amp_guard.h.
 * An image without it has none (ios-b1lte's notes): the driver then keeps the
 * ceiling b2l_audio_max gives (eighths of a dB), filters what is too much for the
 * speakers (userspace/hakios-audio/b2l_speaker.h), and mutes on any error bit.
 * Round 130, the owner's decision: both speakers play (the earpiece is the top
 * one) and the amplifiers have the levels Android gives them: PCM gain 17, the
 * ceiling at 0 dB, the boost converters on. Without the firmware
 * B2LAudio.h (A6) says what stands guard instead. b2l_audio_top=0,
 * b2l_audio_boost=0, b2l_audio_max=48 and b2l_audio_gain=13 are the way back.
 *
 * Boot arguments, all ios-b1lte's: b2l_audio=0..7 (0 off, 1 to 5 the look and
 * the set-up stages, 6 an audible beep, 7 the default: iOS's path, silent
 * until iOS plays), b2l_audio_max, b2l_audio_adt=0 (no acoustic id).
 *
 * Round 144: the microphones, B2LMic.h (b2l_mic=0..2, b2l_mic_vol): nothing of
 * theirs runs until iOS opens /dev/hakios-mic2 (bsd/kern/b2l_mic_dev.h).
 * Round 151: the headphone jack, B2LJack.h (b2l_jack=0..2), on the same codec.
 *
 * What iOS needs to know (ios-b1lte builds 0273 to 0277):
 * - IODeviceTree:/product/audio acoustic-id: without it iOS's VirtualAudio
 *   has no routing for the phone ("Product with Acoustic ID '0' is not
 *   handled") and never starts the speaker. 8017 is the iPhone17,2's, the
 *   model this port presents.
 * - /product product-id, for audiomxd (and locationd): b2l_product_id_for() below.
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
#include "b2l_product_id.h"
#include "B2LMic.h"
#include "B2LJack.h"
extern "C" void thread_set_thread_name(thread_t, const char *);

extern "C" void proc_selfname(char *buf, int size);
extern "C" int proc_selfpid(void);

/* MobileGestalt's product type is found by /product product-id (20 bytes),
 * and audiomxd's VirtualAudio wants it (its ProductID) beside the acoustic
 * id. ios-b1lte sets the property and hides it from everyone else, because
 * backboardd ends once MobileGestalt knows a D94 ("CoreAnimation: Failed to
 * create SILManager", their build 0275). Here it is not in the registry at
 * all: a read of that one property by name, by audiomxd, is answered with it
 * (iokit/Kernel/IOUserClient.cpp, the four by-name reads), so that no other
 * process can come to see it, whole-dictionary reads included. The value is
 * the iPhone17,2's public per-model id, as ios-b1lte gives it.
 * locationd is the second one told (b2l_product_id.h says why, and when it is
 * told no more). Boot argument b2l_product_id: 1 audiomxd, 2 locationd, 3 both
 * (the default), 0 nobody. An object the caller releases, or NULL. */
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
		int v = B2L_PRODUCT_ID_DEFAULT;
		PE_parse_boot_argn("b2l_product_id", &v, sizeof(v));
		mode = v < 0 ? 0 : v;
	}
	if (mode == 0) {
		return nullptr;
	}
	char who[32];
	who[0] = 0;
	proc_selfname(who, sizeof(who));
	const unsigned one = b2l_product_id_who(who) & (unsigned)mode;
	if (one == 0) {
		return nullptr;
	}
	IORegistryEntry *product = IORegistryEntry::fromPath("/product", gIODTPlane);
	bool is_product = product == entry;
	OSSafeReleaseNULL(product);
	if (!is_product) {
		return nullptr;
	}
	if (one == B2L_PRODUCT_ID_LOCATION) {
		/* (Two threads of locationd asking at once can only miscount a start by one.) */
		static struct b2l_product_id_guard guard;
		static unsigned told, stopped;
		clock_sec_t s;
		clock_usec_t us;
		clock_get_system_microtime(&s, &us);
		const unsigned before = guard.starts;
		if (!b2l_product_id_tell(&guard, proc_selfpid(), (unsigned long long)s)) {
			if (stopped++ == 0) {
				b2l_diag_record("B2L LOCATION: locationd started %u times within %u s of the start before: "
				    "it is told no model any more (b2l_product_id=1 for never)\n", B2L_PRODUCT_ID_QUICK_MOST,
				    B2L_PRODUCT_ID_QUICK_S);
			}
			return nullptr;
		}
		if (guard.starts != before && told++ < 8) {
			b2l_diag_record("B2L LOCATION: locationd reads /product product-id: the iPhone17,2's (start %u, "
			    "quick ones in a row %u)\n", guard.starts, guard.quick);
		}
	} else {
		static unsigned said;
		if (said++ < 4) {
			b2l_diag_record("B2L AUDIO: audiomxd reads /product product-id: the iPhone17,2's\n");
		}
	}
	return OSData::withBytes(d94, sizeof(d94));
}

class B2LSound : public IOService {
	OSDeclareDefaultStructors(B2LSound);
	static void soundThread(void *arg, wait_result_t);
	static void acousticId(void);
	static void haptics(void);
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

/*
 * Round 136: haptics: iOS told that the phone has a motor (bsd/dev/b2l_haptic.c drives it; b2l_haptics=0 is none,
 * b2l_haptics=2 a dry run). What iOS wants before it plays anything on the plug-in's "Actuator" device, as the iPhone17,2's own device tree
 * has it and as Scion's notes for the Galaxy S9 say (docs/ios27/HAPTICS.md there; not tried on a phone either):
 *  - IODeviceTree:/product/haptics with closed-loop and supports-3rd-party-haptics (1 each) and
 *    power-control-features (2): MobileGestalt's DeviceSupportsClosedLoopHaptics. The iPhone's fourth property,
 *    the name of its calibration in syscfg, is not copied: there is no such calibration here;
 *  - a service AHSFirmwareReadyNotifier on IOResources, which the haptic server inside audiomxd waits for; that
 *    it is there is all the server asks of it (24B156).
 * The haptic server lives inside audiomxd: if it stumbled over something else that is missing here, the phone's
 * sound would stop with it. So audiomxd's starts are counted (bsd/kern/b2l_exec_devices.h), and both are taken
 * back for the rest of the boot when it keeps starting again: b2l_haptics_retract(), from the motor's thread.
 */
class AHSFirmwareReadyNotifier : public IOService {
	OSDeclareDefaultStructors(AHSFirmwareReadyNotifier);
};
OSDefineMetaClassAndStructors(AHSFirmwareReadyNotifier, IOService);

extern "C" int b2l_haptic_mode(void);
extern "C" void b2l_haptics_retract(void);
/* what was made for iOS, kept so that it can be taken back */
static IORegistryEntry *gB2LHapticNode;
static AHSFirmwareReadyNotifier *gB2LHapticReady;

void
B2LSound::haptics(void)
{
	static const struct {
		const char *name;
		uint32_t value;
	} facts[] = { { "closed-loop", 1 }, { "supports-3rd-party-haptics", 1 }, { "power-control-features", 2 } };
	const int mode = b2l_haptic_mode();
	int ios = 1;
	PE_parse_boot_argn("b2l_audio_ios", &ios, sizeof(ios));
	if (mode == 0 || ios != 1) {
		b2l_diag_record("B2L AUDIO: haptics: no motor for iOS (%s)\n", mode == 0 ? "b2l_haptics=0" : "b2l_audio_ios=0");
		return;
	}
	IORegistryEntry *product = IORegistryEntry::fromPath("/product", gIODTPlane);
	IORegistryEntry *node = product ? IORegistryEntry::fromPath("/product/haptics", gIODTPlane) : nullptr;
	bool made = false, published = false;
	if (product && !node) {
		node = new IORegistryEntry;
		if (node && !node->init()) {
			OSSafeReleaseNULL(node);
		}
		if (node) {
			node->setName("haptics");
			OSData *name = OSData::withBytes("haptics", 8);
			if (name) {
				node->setProperty("name", name);
				name->release();
			}
			for (unsigned i = 0; i < sizeof(facts) / sizeof(facts[0]); i++) {
				OSData *v = OSData::withBytes(&facts[i].value, sizeof(facts[i].value));
				if (v) {
					node->setProperty(facts[i].name, v);
					v->release();
				}
			}
			if (node->attachToParent(product, gIODTPlane)) {
				made = true;
			} else {
				OSSafeReleaseNULL(node);
			}
		}
	}
	IOService *resources = IOService::getResourceService();
	AHSFirmwareReadyNotifier *ready = node && resources ? OSTypeAlloc(AHSFirmwareReadyNotifier) : nullptr;
	if (ready && ready->init() && ready->attach(resources)) {
		ready->setName("AHSFirmwareReadyNotifier");
		ready->registerService();
		published = true;
	}
	b2l_diag_record("B2L AUDIO: haptics: device tree /product/haptics %s; AHSFirmwareReadyNotifier %s%s\n",
	    !product ? "FAILED: no /product" : made ? "made" : node ? "as found" : "FAILED",
	    published ? "published" : "NOT published", mode == 2 ? "; a dry run, the motor is not driven (b2l_haptics=2)" : "");
	if (made) {
		gB2LHapticNode = node;
	} else {
		OSSafeReleaseNULL(node);
	}
	if (published) {
		gB2LHapticReady = ready;
	} else {
		OSSafeReleaseNULL(ready);
	}
	OSSafeReleaseNULL(product);
}

/* Once, from the motor's thread (bsd/dev/b2l_haptic.c), never from audiomxd's own exec. */
extern "C" void
b2l_haptics_retract(void)
{
	AHSFirmwareReadyNotifier *ready = gB2LHapticReady;
	IORegistryEntry *node = gB2LHapticNode;
	gB2LHapticReady = nullptr;
	gB2LHapticNode = nullptr;
	if (ready) {
		ready->terminate();
		ready->release();
	}
	if (node) {
		node->detachAll(gIODTPlane);
		node->release();
	}
	b2l_diag_record("B2L AUDIO: haptics: taken back: service %s, device tree node %s\n", ready ? "ended" : "none",
	    node ? "removed" : "none");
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
		haptics();
	}
	thread_t th;
	retain();
	if (kernel_thread_start(&B2LSound::soundThread, this, &th) == KERN_SUCCESS) {
		thread_set_thread_name(th, "b2l sound start");
		thread_deallocate(th);
	} else {
		release();
		b2l_diag_record("B2L AUDIO: thread start failed\n");
	}
	return true;   /* never on the boot path */
}
#endif /* B2L */
