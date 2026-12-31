// SPDX-License-Identifier: BSD-2-Clause
/*
 * S10, round 144: iOS is told which motion sensors this phone has. Part of userspace/b2l-kbd.c, which is in every app;
 * locationd is given the same library for this alone (bsd/kern/b2l_exec_devices.h). SpringBoard is left as it is.
 *
 * CoreMotion, CoreLocation and locationd do not look for the sensors: each works out once, from the product's name, a
 * "hardware type", and that says which sensors there are and who runs them. This phone gives MobileGestalt no product
 * name, so the type is 0, "Unsupported HW type" in their log, and there is no accelerometer, gyroscope or compass for
 * any program, though the kernel has the HID services (boots 137 to 150: not one of them was ever asked for a report).
 *
 * The type is not the phone's name: it is a number for a set of parts. Two answers are worked out from it. One is the
 * set of sensors, and there 0x20 is what this phone has, among the ones iOS 27.2.1 knows: accelerometer, gyroscope,
 * compass and barometer as plain HID services, read and fused by the program itself. The other is a word of abilities,
 * and there 0x20 is a phone with Apple's motion coprocessor: walking and driving recognised, a phone felt on the body,
 * the fusion done beside the processor. Nothing here does any of that, and a program told so would wait for what never
 * comes, so the word is written down on its own: 0, what it is today (type 0 gives the same). Floors and activity stay
 * "not available", which is the truth: they are the coprocessor's work. The altimeter's relative height is not: the
 * program works it out from the barometer. Steps were not available either until round 159: the sensor hub counts them,
 * the kernel hands them to locationd (bsd/dev/ssp/b2l_steps.h), and CoreMotion is told so, with one bit (29:
 * CMPedometer's isStepCountingAvailable and isDistanceAvailable). Not the next one, pace and cadence as an app sees them:
 * locationd has to have both bits for that, and then also sets up a calibration of the step by satellite.
 *
 * locationd's word has one bit, 1: the object it talks to the coprocessor through is made. It wants it wherever there is
 * a barometer: most of its code uses the object without looking whether it is there. With 0 it fell four times in a row,
 * in both boots of round 144 (151 and 152): somebody asked for the absolute height, CLBarometerCalibration
 * registerClient:forNotification: reached for the object, null, and after four quick starts the kernel left locationd
 * without the library, so without a heading. The object alone promises nothing: no service of a coprocessor is found, what
 * is asked of it fails and is logged ("Failed to configure motion coprocessor"), and nothing is ever heard from it. That
 * is how the locationd without the library lived through the same two boots, that same request served. The apps' word
 * stays 0: it is there that a program is told what it can have.
 *
 * Each of the three images keeps each answer in a variable beside a dispatch_once token. Both are written here, before
 * anybody asked, when the image is loaded; then its own code finds the answer already there. Only for the very images
 * these addresses were read in (24B156, by UUID), only in memory the image itself writes to, only while both are still
 * untouched; anything else and nothing at all is written. Nothing of the image's code is changed. The abilities go
 * before the type: whoever finds the type finds them there.
 *
 * locationd has one more answer that hangs on the type: the set of its position providers. It is written down first:
 * none, or in a kernel that tells locationd the model (/product product-id) the ones an iPhone has but the cells, there
 * being no modem. Until round 172 it was Wi-Fi alone, from the days before the satellites (round 144): the locationd
 * that is started again for the sensors had no GPS and no accessory for the rest of the boot. Its gpsd was never asked
 * again after the fourth minute, in every boot that has a log, and a car that offers its own position to CarPlay
 * (26 times in one morning, boot 185) was not listened to. The bits, by who reads them in locationd.
 *
 * The kernel says whom to tell and what is there: the sysctl kern.b2l_sensors (bsd/dev/b2l_shub.c), 0 until the hub has
 * started and its sensors are found, and again when it is given up (locationd alone may be told before: round 177). It is read once, at a program's start: one that
 * was there before the sensors has none until it is started again. Boot argument b2l_motion: 1 the apps, 2 locationd,
 * 3 both (as it is by itself), 0 nobody.
 */
#ifndef B2L_MOTION_H
#define B2L_MOTION_H
#include <stdint.h>
#include <string.h>
#ifndef B2L_MOTION_HOST
#include <mach-o/dyld.h>
#include <mach-o/loader.h>
#endif

#define B2L_MOTION_TYPE 0x20u           /* its set of sensors: HID accelerometer, gyroscope, compass, barometer */
/*
 * locationd's own: the same four sensors and the same way of telling how the phone is held, and a satellite receiver. With 0x20, a
 * set of parts without one, it made a CLGnssUnknownDevice and never opened gpsd again (boot 187).
 * It was 0x23 in round 174, and locationd ended itself every four minutes ("Heartbeat underflow", boot 189): that type has a modem of
 * the kind whose controller waits in its constructor for the radio's own service, which never answers here, and the whole thread of the
 * satellites stood still in it. 0x9c has the receiver and no modem at all. Every question locationd asks of the type was run for
 * 0 to 0x13f, and what hangs on each answer followed: where 0x9c says something else than 0x20 it says what the model's own type
 * says, but for two flags sent to gpsd and one more notice asked of the telephone. Whether there is a compass it does not know by
 * itself and looks for a service of that name: the answer is given too.
 */
#define B2L_MOTION_TYPE_GNSS 0x9cu
#define B2L_MOTION_COMPASS 1u           /* there is a compass */
#define B2L_MOTION_ABILITIES 0u         /* the word of abilities: none of the motion coprocessor's */
#define B2L_MOTION_COUNTS 0xfffffffeu   /* in the table: motion_counts, below */
#define B2L_MOTION_STEPS_BIT 0x20000000u /* the ability to count steps */
#define B2L_MOTION_OBJECT 0x2u          /* and locationd's: none either, but the object they are asked of is made */
#define B2L_MOTION_STEPS 0x10           /* kern.b2l_sensors, beside the sensors in bits 0 to 3: the steps are counted */
#define B2L_MOTION_APPS 0x100           /* the apps are to be told */
#define B2L_MOTION_LOCATIOND 0x200
#define B2L_MOTION_PROVIDERS 0xffffffffu /* in the table: motion_providers, below */
#define B2L_MOTION_WIFI 0x2u            /* the providers' bit of the Wi-Fi one ("@ClxWifi, supported"); 0x1 is the cells' */
#define B2L_MOTION_GPS 0x8u             /* the satellites, by gpsd */
#define B2L_MOTION_ACCESSORY 0x10u      /* an accessory's position: a car's, in CarPlay */
#define B2L_MOTION_FENCES 0xa500u       /* 8 places to be told about, 10 the networks joined kept with their place, 13 and 15 as every iPhone */
#define B2L_MOTION_SOURCES (B2L_MOTION_WIFI | B2L_MOTION_GPS | B2L_MOTION_ACCESSORY | B2L_MOTION_FENCES)
#define B2L_MOTION_NEEDED 0xf           /* accelerometer, gyroscope, magnetometer and barometer: the type promises all four */

struct motion_answer {
	uint64_t token, at;             /* unslid addresses: the dispatch_once token, the variable it guards */
	uint32_t bytes, value;          /* the variable's size, 4 or 8, and what goes there */
};
struct motion_image {
	const char *name;
	uint64_t base;                  /* unslid address of the header */
	uint8_t uuid[16];
	unsigned answers;
	struct motion_answer answer[4]; /* in the order they are written */
};

static const struct motion_image motion_images[] = {
	{ "CoreMotion", 0x1a8404000, { 0xf6, 0xdf, 0xd6, 0xeb, 0xc2, 0x3c, 0x36, 0xcf, 0xaf, 0xa3, 0x11, 0xe0, 0xbc, 0xa0, 0x8e, 0x16 },
	    2, { { 0x1ee1caf78, 0x1ee1caf80, 8, B2L_MOTION_COUNTS }, { 0x1ee1caef0, 0x1ee1caed4, 4, B2L_MOTION_TYPE } } },
	{ "CoreLocation", 0x1a7b82000, { 0xb3, 0xfb, 0x74, 0x82, 0x6f, 0xa8, 0x3c, 0x0b, 0x9a, 0x02, 0x59, 0x1b, 0xaa, 0xdb, 0x87, 0xaa },
	    2, { { 0x1edf2a090, 0x1edf2a098, 8, B2L_MOTION_ABILITIES }, { 0x1edf2a018, 0x1edf2a000, 4, B2L_MOTION_TYPE } } },
	{ "locationd", 0x100000000, { 0x41, 0xb9, 0x46, 0xf0, 0xa9, 0x84, 0x3d, 0x21, 0xbc, 0x0e, 0xc9, 0x43, 0xa4, 0x04, 0x6f, 0xf7 },
	    4, { { 0x1025c0f70, 0x1025c0f68, 4, B2L_MOTION_PROVIDERS }, { 0x1025c10c0, 0x1025c10c8, 4, B2L_MOTION_COMPASS },
	    { 0x1025c10d0, 0x1025c10d8, 8, B2L_MOTION_OBJECT }, { 0x1025c1118, 0x1025c1110, 4, B2L_MOTION_TYPE_GNSS } } },
};
#define MOTION_IMAGES (sizeof(motion_images) / sizeof(motion_images[0]))

static unsigned motion_told, motion_refused;    /* bits by motion_images[] */
static uint32_t motion_providers;
static uint32_t motion_counts;                  /* CoreMotion's word of abilities: B2L_MOTION_STEPS_BIT or none */
static void (*motion_heard)(void);              /* called when one of the two above has changed; dyld's locks may be held */

/* does the image write to all of [at, at + bytes) itself? */
static int
motion_writable(const struct mach_header_64 *h, uint64_t at, uint64_t bytes)
{
	const uint8_t *c = (const uint8_t *)(h + 1), *end = c + h->sizeofcmds;

	for (uint32_t i = 0; i < h->ncmds && c + sizeof(struct load_command) <= end; i++) {
		const struct load_command *l = (const struct load_command *)(const void *)c;

		if (l->cmdsize < sizeof(*l) || l->cmdsize > (uint64_t)(end - c)) {
			return 0;
		}
		if (l->cmd == LC_SEGMENT_64 && l->cmdsize >= sizeof(struct segment_command_64)) {
			const struct segment_command_64 *s = (const struct segment_command_64 *)(const void *)c;

			if (at >= s->vmaddr && at - s->vmaddr < s->vmsize && bytes <= s->vmsize - (at - s->vmaddr)) {
				/* 2: VM_PROT_WRITE; 0x10: SG_READ_ONLY, closed again once its pointers are set */
				return (s->initprot & 2) != 0 && (s->flags & 0x10) == 0;
			}
		}
		c += l->cmdsize;
	}
	return 0;
}

static int
motion_uuid(const struct mach_header_64 *h, const uint8_t uuid[16])
{
	const uint8_t *c = (const uint8_t *)(h + 1), *end = c + h->sizeofcmds;

	for (uint32_t i = 0; i < h->ncmds && c + sizeof(struct load_command) <= end; i++) {
		const struct load_command *l = (const struct load_command *)(const void *)c;

		if (l->cmdsize < sizeof(*l) || l->cmdsize > (uint64_t)(end - c)) {
			return 0;
		}
		if (l->cmd == LC_UUID && l->cmdsize >= sizeof(struct uuid_command)) {
			return memcmp(((const struct uuid_command *)(const void *)c)->uuid, uuid, 16) == 0;
		}
		c += l->cmdsize;
	}
	return 0;
}

/* One image: 1 told, 0 none of ours, -1 it is, and something is not as it was read. */
static int
motion_image_tell(const struct motion_image *image, const struct mach_header_64 *h, intptr_t slide)
{
	if ((uint64_t)(uintptr_t)h - (uint64_t)slide != image->base || !motion_uuid(h, image->uuid)) {
		return 0;
	}
	for (unsigned i = 0; i < image->answers; i++) {
		const struct motion_answer *a = &image->answer[i];

		if (!motion_writable(h, a->token, 8) || !motion_writable(h, a->at, a->bytes) ||
		    *(const volatile uint64_t *)(uintptr_t)(a->token + (uint64_t)slide) != 0 ||
		    *(const volatile uint32_t *)(uintptr_t)(a->at + (uint64_t)slide) != 0 ||
		    (a->bytes == 8 && *(const volatile uint32_t *)(uintptr_t)(a->at + 4 + (uint64_t)slide) != 0)) {
			return -1;
		}
	}
	for (unsigned i = 0; i < image->answers; i++) {
		const struct motion_answer *a = &image->answer[i];

		/* the upper half of an 8-byte one is 0 and stays it */
		*(volatile uint32_t *)(uintptr_t)(a->at + (uint64_t)slide) = a->value == B2L_MOTION_PROVIDERS ? motion_providers :
		    a->value == B2L_MOTION_COUNTS ? motion_counts : a->value;
		/* ~0: done, for whoever asks from now on, on any processor */
		__atomic_store_n((uint64_t *)(uintptr_t)(a->token + (uint64_t)slide), ~0ull, __ATOMIC_RELEASE);
	}
	return 1;
}

/* dyld, at every image: those there are at once, the later ones when they are loaded, before their own initialisers.
 * Only memory is looked at: the Objective-C runtime may be locked here. */
static void
motion_image_loaded(const struct mach_header *h, intptr_t slide)
{
	for (unsigned i = 0; i < MOTION_IMAGES; i++) {
		if ((uint64_t)(uintptr_t)h - (uint64_t)slide == motion_images[i].base) {
			const int answer = motion_image_tell(&motion_images[i], (const struct mach_header_64 *)(const void *)h, slide);

			if (answer != 0) {
				__atomic_fetch_or(answer > 0 ? &motion_told : &motion_refused, 1u << i, __ATOMIC_RELAXED);
				if (motion_heard != NULL) {
					motion_heard();
				}
			}
		}
	}
}

/* is this program to be told? `sensors` is kern.b2l_sensors */
static int
motion_wanted(const char *program, int sensors)
{
	if ((sensors & B2L_MOTION_NEEDED) != B2L_MOTION_NEEDED || !strcmp(program, "SpringBoard")) {
		return 0;
	}
	return (sensors & (!strcmp(program, "locationd") ? B2L_MOTION_LOCATIOND : B2L_MOTION_APPS)) != 0;
}
#endif
