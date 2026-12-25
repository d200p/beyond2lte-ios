/* SPDX-License-Identifier: BSD-2-Clause
 * S10 port, round 151: what is in the headphone jack, for iOS. Part of audio_plugin.c.
 *
 * The kernel (iokit/Kernel/arm/B2LJack.h) says what is in the jack; a thread here waits for it to say something new, and
 * then the plug-in has one device more, or one less: "HakiosPhones", an output, or "HakiosHeadset", an output and a
 * microphone. iOS takes them as it takes headphones on an iPhone's own port: a device of the transport 'usb ' whose output
 * ends in 'hdph' (and whose input in 'hmic') and which says, in the custom property 'uAFC', that it is a headset (4), gets
 * VirtualAudio's port for wired headphones, with everything that hangs from that: the route changes by itself, music stops
 * when they are pulled out, the volume is their own, Control Center shows them.
 *
 * The samples go to /dev/hakios-phones as they are: iOS sets the volume on them itself, for the device has no control of
 * its own. The microphone's come from /dev/hakios-headset, opened when iOS first reads the input, closed when the device
 * stops.
 */
#define JACK_FORM_HEADSET       4               /* 'uAFC': what iOS's own USB driver says of a headset */
#define CUSTOM_FORM             'uAFC'
struct b2l_jack_answer { uint32_t gen, ms, state; };    /* bsd/kern/b2l_jack_dev.h */
#define B2L_JACK_WAIT           _IOWR('j', 1, struct b2l_jack_answer)

static uint32_t jack_state;                     /* bit 0 something is in, bit 1 with a microphone (atomic) */
static int phones = -1, headset = -1;           /* the two devices, while they run */
static UInt64 phones_frames, phones_refused, headset_heard, headset_short;
static int headset_peak;
static bool headset_tried;

static bool
jack_has(AudioObjectID device)
{
	const uint32_t state = __atomic_load_n(&jack_state, __ATOMIC_ACQUIRE);

	return device == OBJECT_PHONES ? state == 1 : device == OBJECT_HEADSET ? state == 3 : true;
}

static void
phones_open(void)
{
	phones = open("/dev/hakios-phones", O_WRONLY);
	const int e = errno;
	phones_frames = phones_refused = headset_heard = headset_short = 0;
	headset_peak = 0;
	headset_tried = false;
	say("hakios: audio: the headphones play (/dev/hakios-phones: %s)\n", phones < 0 ? strerror(e) : "open");
}

static void
phones_close(void)
{
	say("hakios: audio: the headphones stop: %llu.%02llu s (%llu frames not taken); of their microphone %llu.%02llu s, peak %d, %llu reads short\n",
	    phones_frames / HAKIOS_AUDIO_RATE, phones_frames % HAKIOS_AUDIO_RATE * 100 / HAKIOS_AUDIO_RATE, phones_refused,
	    headset_heard / HAKIOS_AUDIO_RATE, headset_heard % HAKIOS_AUDIO_RATE * 100 / HAKIOS_AUDIO_RATE, headset_peak, headset_short);
	if (phones >= 0) {
		close(phones);
	}
	if (headset >= 0) {
		close(headset);
	}
	phones = headset = -1;
}

/* (the I/O thread: nothing here waits, and nothing is said) */
static void
phones_write(const void *samples, UInt32 frames)
{
	if (phones < 0 || write(phones, samples, (size_t)frames * 4) < 0) {
		phones_refused += frames;
	}
	phones_frames += frames;
}

static void
headset_read(int16_t *samples, UInt32 frames)
{
	static int16_t pair[2 * 4096];

	if (!headset_tried) {           /* (open() only asks the kernel's thread to begin) */
		headset_tried = true;
		headset = open("/dev/hakios-headset", O_RDONLY | O_NONBLOCK);
	}
	while (frames > 0) {
		const UInt32 n = frames < 4096 ? frames : 4096;
		const ssize_t got = headset >= 0 ? read(headset, pair, (size_t)n * 4) : -1;
		const UInt32 have = got > 0 ? (UInt32)got / 4 : 0;

		for (UInt32 i = 0; i < n; i++) {
			const int16_t v = i < have ? pair[2 * i] : 0;

			samples[i] = v;
			headset_peak = (v < 0 ? -v : v) > headset_peak ? (v < 0 ? -v : v) : headset_peak;
		}
		headset_short += have < n && headset_heard > 0;
		headset_heard += have;
		samples += n;
		frames -= n;
	}
}

/* what iOS shows beside the volume and in Control Center */
static CFStringRef
jack_name(void)
{
	static CFStringRef name;

	if (name == NULL) {
		CFArrayRef languages = CFLocaleCopyPreferredLanguages();
		const bool italian = languages != NULL && CFArrayGetCount(languages) > 0 &&
		    CFStringHasPrefix(CFArrayGetValueAtIndex(languages, 0), CFSTR("it"));

		if (languages != NULL) {
			CFRelease(languages);
		}
		name = italian ? CFSTR("Cuffie") : CFSTR("Headphones");
	}
	return name;
}

/* What the kernel says of the jack is what the plug-in shows from now on. */
static void
jack_is(uint32_t state)
{
	const AudioObjectPropertyAddress changed[2] = {
		{ kAudioPlugInPropertyDeviceList, kAudioObjectPropertyScopeGlobal, 0 },
		{ kAudioObjectPropertyOwnedObjects, kAudioObjectPropertyScopeGlobal, 0 },
	};

	if (state == __atomic_load_n(&jack_state, __ATOMIC_ACQUIRE)) {
		return;
	}
	/* a device that comes back begins anew, whatever the HAL left running when it was pulled out */
	pthread_mutex_lock(&io_lock);
	for (unsigned i = 0; i < DEVICES; i++) {
		if ((devices[i].object == OBJECT_PHONES || devices[i].object == OBJECT_HEADSET) && devices[i].running != 0 && state != 0) {
			say("hakios: audio: the headphones were left running (%u)\n", devices[i].running);
			pthread_mutex_lock(&lock);
			devices[i].running = 0;
			pthread_mutex_unlock(&lock);
			phones_close();
		}
	}
	pthread_mutex_unlock(&io_lock);
	__atomic_store_n(&jack_state, state, __ATOMIC_RELEASE);
	say("hakios: audio: the jack: %s: iOS is told\n", state == 0 ? "empty" : state == 1 ? "headphones" : "a headset");
	if (host != NULL) {
		host->PropertiesChanged(host, OBJECT_PLUGIN, 2, changed);
	}
}

static void clock_correct(void);

static void *
jack_watch(__unused void *nothing)
{
	struct b2l_jack_answer now = { 0, 0, 0 };
	int fd;

	sleep(2);                       /* the HAL takes the devices of the start first */
	clock_correct();                /* (once more: the virtual audio device's own library may have come since) */
	fd = open("/dev/hakios-jack", O_RDONLY);
	if (fd < 0) {
		say("hakios: audio: no headphone jack (/dev/hakios-jack: %s)\n", strerror(errno));
		return NULL;
	}
	for (;;) {
		now.ms = 300000;
		if (ioctl(fd, B2L_JACK_WAIT, &now) == 0) {
			jack_is((now.state & 1) != 0 ? now.state & 3 : 0);
		} else if (errno != EINTR) {
			say("hakios: audio: the jack is not watched any more: %s\n", strerror(errno));
			close(fd);
			return NULL;
		}
	}
}

static void
jack_begin(void)
{
	pthread_t thread;

	if (pthread_create(&thread, NULL, jack_watch, NULL) == 0) {
		pthread_detach(thread);
	}
}
