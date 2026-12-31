/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * S10 port, round 177. b2l-nfc-<hash>.dylib: iOS's nfcd reads tags with the phone's own NFC chip. docs/nfc.md.
 *
 * nfcd speaks to the NFC chip of an iPhone through eighty-nine functions of libPN548_API. The kernel gives this library to nfcd
 * alone (bsd/kern/b2l_exec_devices.h, but with b2l_nfc=0 to 2), and dyld puts the functions below in the place of those: the ones that
 * concern reading tags do it (nfcd_driver.c, over nci.c and ndef.c), all the others say no. Everything above - CoreNFC, its
 * sheet, who may read what - is Apple's and stays as it is, for every program asks nfcd and nobody else.
 *
 * nfcd also has to be told that this phone has a radio (NFProductHasNFCRadio, which looks for Apple's chip in the kernel's
 * registry) and that no secure element is not a broken one: refreshSecureElementInfo asks the payment chip what it is, and nfcd
 * refuses every reader as well while that has no answer. There is none on this phone that Apple's keys open; the method says
 * "done" and the information stays empty, which is the truth. Wallet, transit cards, car keys: not there, as before.
 *
 * Not nfcd of 24B156, no device, or not the method it looks for: nothing is replaced in effect, every function goes on to Apple's.
 */
#include <errno.h>
#include <fcntl.h>
#include <mach-o/dyld.h>
#include <mach-o/loader.h>
#include <objc/runtime.h>
#include <os/log.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "nfc_dev.h"
#include "nfcd_driver.h"

static int device = -1;
static bool ours;                       /* this library answers */
static struct nd driver;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t turn = PTHREAD_COND_INITIALIZER;
static atomic_uint asking;              /* who asks something goes before the thread that looks */
static bool poked, looking;
static unsigned lines;

static void
say(const char *line, long a, long b)
{
	char s[120] = "";

	if (lines++ >= 60) {
		return;
	}
	(void)snprintf(s, sizeof(s), line, a, b);
	os_log(OS_LOG_DEFAULT, "b2l-nfc: %{public}s", s);
	if (device >= 0) {
		(void)ioctl(device, B2L_NFC_SAY, s);
	}
}

/* ---- the chip ------------------------------------------------------------------------------------------------- */

static int
chip_send(void *ctx, const uint8_t *d, unsigned n)
{
	(void)ctx;
	return write(device, d, n) == (ssize_t)n ? 0 : -1;
}

static int
chip_receive(void *ctx, uint8_t *d)
{
	(void)ctx;
	const ssize_t n = read(device, d, NCI_PACKET);

	return n >= 0 ? (int)n : errno == EAGAIN ? 0 : -1;
}

static int
chip_wait(void *ctx, unsigned ms)
{
	uint32_t v = ms;

	(void)ctx;
	return ioctl(device, B2L_NFC_WAIT, &v) == 0 ? v != 0 : errno == EINTR ? 0 : -1;
}

static uint64_t
now_ms(void *ctx)
{
	(void)ctx;
	return clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1000000u;
}

static int
chip_on(void *ctx, struct nci_port *port)
{
	uint32_t on = 1;

	(void)ctx;
	*port = (struct nci_port){ .send = chip_send, .receive = chip_receive, .wait = chip_wait, .now_ms = now_ms };
	return ioctl(device, B2L_NFC_POWER, &on) == 0 ? 0 : -1;
}

static void
chip_off(void *ctx)
{
	uint32_t on = 0;

	(void)ctx;
	(void)ioctl(device, B2L_NFC_POWER, &on);
}

/* ---- one at a time -------------------------------------------------------------------------------------------- */

static void
take(void *ctx, bool looker)
{
	(void)ctx;
	if (!looker) {
		atomic_fetch_add(&asking, 1);
	}
	pthread_mutex_lock(&lock);
	if (!looker) {
		atomic_fetch_sub(&asking, 1);
		return;
	}
	while (atomic_load(&asking) != 0) {
		pthread_cond_wait(&turn, &lock);
	}
}

static void
leave(void *ctx)
{
	(void)ctx;
	if (atomic_load(&asking) == 0) {
		pthread_cond_broadcast(&turn);
	}
	pthread_mutex_unlock(&lock);
}

static void
wake(void *ctx)
{
	(void)ctx;
	pthread_mutex_lock(&lock);
	poked = true;
	pthread_cond_broadcast(&turn);
	pthread_mutex_unlock(&lock);
}

static void *
looker(void *arg)
{
	(void)arg;
	pthread_setname_np("b2l-nfc: tags");
	for (;;) {
		pthread_mutex_lock(&lock);
		while (!poked) {
			pthread_cond_wait(&turn, &lock);
		}
		poked = false;
		pthread_mutex_unlock(&lock);
		while (nd_turn(&driver)) {
		}
	}
	return NULL;
}

/* ---- what nfcd's functions look like, as it calls them --------------------------------------------------------- */

/* of libnfshared: some bytes and how many */
struct nf_data { uint8_t *bytes; uint64_t length; };
extern struct nf_data *NFDataCreateWithBytes(const void *bytes, uint64_t length);
extern bool NFProductHasNFCRadio(void);
extern bool NFProductSupportsNFCReader(void);

/* who wants tags (4), and where a card's answers would go */
struct nf_looking { uint8_t field, pad[3]; uint32_t who; };
typedef void (*nf_callback)(void);

#define REPLACE(name, with) __attribute__((used, section("__DATA,__interpose"))) static const struct { const void *with_, *of; } \
	b2l_in_place_of_##name = { (const void *)with, (const void *)name }

#define ANSWER_MOST     4096u           /* the longest answer of a card is 256 and two; extended ones reach here */

static void *
b2l_open(void *how, bool *there)
{
	pthread_t thread;
	static const struct nd_host host = { .lock = take, .unlock = leave, .wake = wake, .on = chip_on, .off = chip_off, .say = say };
	uint32_t level = 0;

	(void)how;
	if (there != NULL) {
		*there = false;
	}
	if (ioctl(device, B2L_NFC_HOW, &level) != 0) {
		return NULL;
	}
	pthread_mutex_lock(&lock);
	nd_begin(&driver, &host, level >= 4);
	if (!looking && pthread_create(&thread, NULL, looker, NULL) == 0) {
		pthread_detach(thread);
		looking = true;
	}
	pthread_mutex_unlock(&lock);
	return looking ? &driver : NULL;
}

/* "Loaded": the chip is asked for its name, once, and put off again. */
static uint32_t
b2l_load(struct nd *d)
{
	return nd_try(d) ? ND_DONE : ND_FAILED;
}

static uint32_t b2l_unload(struct nd *d) { (void)nd_who(d, ND_NOBODY); return ND_DONE; }
static void b2l_close(struct nd *d) { nd_end(d); }

static bool
b2l_set_callback(struct nd *d, uint32_t which, nf_callback f, void *ctx)
{
	if (which == 0xb) {
		nd_listen(d, (nd_found)(void *)f, ctx);
	}
	return true;
}

/* An unknown chip of no version: nfcd then leaves alone everything that only Apple's own newer chips have. */
static bool
b2l_info(struct nd *d, uint8_t *info)
{
	(void)d;
	memset(info, 0, 0x4c);
	return true;
}

static uint32_t b2l_polling(struct nd *d, uint32_t kinds) { nd_kinds(d, kinds); return ND_DONE; }
static bool b2l_configure(struct nd *d, const struct nf_looking *l, const void *cards) { (void)cards; return nd_who(d, l != NULL ? l->who : ND_NOBODY); }
static bool b2l_again(struct nd *d) { return nd_again(d); }

static uint32_t b2l_connect(struct nd *d, void *tag, struct nd_told *now) { return (uint32_t)nd_connect(d, tag, now); }
static uint32_t b2l_disconnect(struct nd *d, void *tag, bool until_gone) { return (uint32_t)nd_disconnect(d, tag, until_gone); }
static uint32_t b2l_present(struct nd *d, void *tag) { return (uint32_t)nd_present(d, tag); }
static uint32_t b2l_check(struct nd *d, void *tag, struct nd_ndef *n) { return (uint32_t)nd_check(d, tag, n); }
static uint32_t b2l_card(struct nd *d, void *tag, uint32_t *card) { return (uint32_t)nd_card(d, tag, card); }

static uint32_t
b2l_read(struct nd *d, void *tag, struct nf_data *to, uint32_t *length)
{
	if (to == NULL || length == NULL) {
		return ND_WRONG_QUESTION;
	}
	return (uint32_t)nd_read(d, tag, to->bytes, to->length > NDEF_MOST ? NDEF_MOST : (uint32_t)to->length, length);
}

static uint32_t
b2l_transceive(struct nd *d, void *tag, const struct nf_data *ask, struct nf_data **answer, double seconds)
{
	uint8_t got[ANSWER_MOST];
	uint32_t length = 0;

	if (ask == NULL || answer == NULL) {
		return ND_WRONG_QUESTION;
	}
	*answer = NULL;
	const int e = nd_transceive(d, tag, ask->bytes, ask->length, got, sizeof(got), &length, seconds);

	if (e == ND_DONE && (*answer = NFDataCreateWithBytes(got, length)) == NULL) {
		return ND_FAILED;
	}
	return (uint32_t)e;
}

/* ---- and those that say no ------------------------------------------------------------------------------------- */

static uint32_t b2l_no(void) { return ND_FAILED; }              /* the functions whose 0 is "done" */
static uint64_t b2l_false(void) { return 0; }                   /* whose 0 is "no", "none" or nothing at all */
static uint32_t b2l_no_card_chip(void) { return ND_NO_SECURE_ELEMENT; }

static void *
b2l_ask_card_chip(struct nd *d, void *which, void *ask, void *from, uint32_t *error)
{
	(void)d, (void)which, (void)ask, (void)from;
	if (error != NULL) {
		*error = ND_NO_SECURE_ELEMENT;
	}
	return NULL;
}

static uint32_t
b2l_felica(struct nd *d, void *tag, const struct nf_data *ask, struct nf_data **answer)
{
	(void)d, (void)tag, (void)ask;
	if (answer != NULL) {
		*answer = NULL;
	}
	return ND_FAILED;
}

/* peer to peer is not there: nothing received, and why */
static void *
b2l_receive(struct nd *d, void *tag, uint32_t *error)
{
	(void)d, (void)tag;
	if (error != NULL) {
		*error = ND_FAILED;
	}
	return NULL;
}

static uint64_t
b2l_gave_up(struct nd *d, uint64_t code, const char *why)
{
	(void)d;
	say("nfcd gives up on its driver (%#lx)", (long)code, 0);
	if (why != NULL) {
		os_log(OS_LOG_DEFAULT, "b2l-nfc: %{public}s", why);
	}
	return 0;
}

static bool b2l_has_radio(void) { return ours || NFProductHasNFCRadio(); }
static bool b2l_reads_tags(void) { return ours || NFProductSupportsNFCReader(); }

REPLACE(NFProductHasNFCRadio, b2l_has_radio);
REPLACE(NFProductSupportsNFCReader, b2l_reads_tags);

/* In the place of Apple's `name`: `with` when this library answers, Apple's own when it does not. nfcd passes at most eight words and
 * one floating point number to any of them, all in registers; an answer is one word. */
typedef uint64_t (*nf_any)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, double);
#define ANSWERED_BY(name, with) \
	extern void name(void); \
	static uint64_t instead_##name(uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e, uint64_t f, uint64_t g, uint64_t h, double t) { \
		return (ours ? (nf_any)(void *)with : (nf_any)(void *)name)(a, b, c, d, e, f, g, h, t); \
	} \
	REPLACE(name, instead_##name);

ANSWERED_BY(NFDriverOpen, b2l_open)
ANSWERED_BY(NFDriverClose, b2l_close)
ANSWERED_BY(NFDriverLoadStack, b2l_load)
ANSWERED_BY(NFDriverUnloadStack, b2l_unload)
ANSWERED_BY(NFDriverSetCallback, b2l_set_callback)
ANSWERED_BY(NFDriverGetControllerInfo, b2l_info)
ANSWERED_BY(NFDriverSetPollingConfig, b2l_polling)
ANSWERED_BY(NFDriverSetConfiguration, b2l_configure)
ANSWERED_BY(NFDriverRestartDiscovery, b2l_again)
ANSWERED_BY(NFDriverRemoteDevConnect, b2l_connect)
ANSWERED_BY(NFDriverRemoteDevDisconnect, b2l_disconnect)
ANSWERED_BY(NFDriverRemoteDevCheckPresence, b2l_present)
ANSWERED_BY(NFDriverRemoteDevCheckNdef, b2l_check)
ANSWERED_BY(NFDriverRemoteDevReadNdef, b2l_read)
ANSWERED_BY(NFDriverRemoteDevGetMiFareInfo, b2l_card)
ANSWERED_BY(NFDriverRemoteDeviceIso14443Transceive, b2l_transceive)
ANSWERED_BY(NFDriverRemoteDeviceIso15693Transceive, b2l_transceive)

/* not there, and said so */
ANSWERED_BY(NFDriverRemoteDeviceFelicaTransceive, b2l_felica)
ANSWERED_BY(NFDriverRemoteDevWriteNdef, b2l_no)
ANSWERED_BY(NFDriverRemoteDevWriteLockNdef, b2l_no)
ANSWERED_BY(NFDriverRemoteDevFormatNdef, b2l_no)
ANSWERED_BY(NFDriverRemoteDevSend, b2l_no)
ANSWERED_BY(NFDriverRemoteDevReceive, b2l_receive)
ANSWERED_BY(NFDriverRemoteDevReceiveAsync, b2l_false)
ANSWERED_BY(NFDriverSecureElementTransceive, b2l_ask_card_chip)
ANSWERED_BY(NFDriverGetSecureElementInfo, b2l_false)
ANSWERED_BY(NFDriverSetSecureElementPower, b2l_false)
ANSWERED_BY(NFDriverSetSecureElementAlwaysOn, b2l_false)
ANSWERED_BY(NFDriverSecureElementGetAttackCounterLog, b2l_false)
ANSWERED_BY(NFDriverSecureElementGetPresenceOfAttackLog, b2l_no_card_chip)
ANSWERED_BY(NFDriverHCISoftReset, b2l_no_card_chip)
ANSWERED_BY(NFDriverCopySEIDFromFDR, b2l_false)
ANSWERED_BY(NFDriverSetExpressConfig, b2l_false)
ANSWERED_BY(NFDriverConfigureExpressFelicaEntry, b2l_false)
ANSWERED_BY(NFDriverSetHeadlessMode, b2l_false)
ANSWERED_BY(NFDriverEnableHeadlessModeMiniNV, b2l_false)
ANSWERED_BY(NFDriverDisableHeadlessModeMiniNV, b2l_false)
ANSWERED_BY(NFDriverEnableHeadlessTestMode, b2l_false)
ANSWERED_BY(NFDriverGetHeadlessModeFlags, b2l_false)
ANSWERED_BY(NFDriverSupportsSecureTimersInOFF, b2l_false)
ANSWERED_BY(NFDriverIsHostWakeCapable, b2l_false)
ANSWERED_BY(NFDriverPreventReset, b2l_false)
ANSWERED_BY(NFDriverGetBootMeasurements, b2l_no)
ANSWERED_BY(NFDriverGetFactoryPage, b2l_no)
ANSWERED_BY(NFDriverGetFlashWriteCounter, b2l_no)
ANSWERED_BY(NFDriverReadPageEraseCounter, b2l_no)
ANSWERED_BY(NFDriverPrintPageEraseCounter, b2l_no)
ANSWERED_BY(NFDriverGetPowerCounter, b2l_no)
ANSWERED_BY(NFDriverGetSWIOTemperature, b2l_no)
ANSWERED_BY(NFDriverReadATETrimVersion, b2l_no)
ANSWERED_BY(NFDriverReadDieID, b2l_false)
ANSWERED_BY(NFDriverGetUniqueFDRKey, b2l_false)
ANSWERED_BY(NFDriverGetUnlockRequestInfo, b2l_false)
ANSWERED_BY(NFDriverGetOSUpdateLog, b2l_false)
ANSWERED_BY(NFDriverSetRFState, b2l_no)
ANSWERED_BY(NFDriverGetRFState, b2l_no)
ANSWERED_BY(NFDriverContinuousWave, b2l_no)
ANSWERED_BY(NFDriverEnableAutomaticRFOverride, b2l_no)
ANSWERED_BY(NFDriverEnableAntiRelay, b2l_no)
ANSWERED_BY(NFDriverSetReaderModeDynamicBBA, b2l_no)
ANSWERED_BY(NFDriverConfigureReaderModeRFForTransitPartner, b2l_false)
ANSWERED_BY(NFDriverRFSettingsCopy, b2l_false)
ANSWERED_BY(NFDriverRFSettingsPushSetting, b2l_false)
ANSWERED_BY(NFDriverRFSettingsReadSetting, b2l_false)
ANSWERED_BY(NFDriverSetFelicaSystemCode, b2l_false)
ANSWERED_BY(NFDriverEnableFelicaTxEndPatternV2, b2l_false)
ANSWERED_BY(NFDriverEnableGreenCarThreshold, b2l_false)
ANSWERED_BY(NFDriverSetPollingProfile, b2l_no)
ANSWERED_BY(NFDriverSetTemporaryPollingPeriod, b2l_no)
ANSWERED_BY(NFDriverSetTypeATagDataRate, b2l_no)
ANSWERED_BY(NFDriverISO15693SetDataRate, b2l_no)
ANSWERED_BY(NFDriverConfigureAutomaticMultiTagPolling, b2l_no)
ANSWERED_BY(NFDriverClearAutomaticMultiTagPollingState, b2l_no)
ANSWERED_BY(NFDriverGetMultiTagState, b2l_no)
ANSWERED_BY(NFDriverSendMFGCommand, b2l_no)
ANSWERED_BY(NFDriverSetChipscope, b2l_false)
ANSWERED_BY(NFDriverToggleGPIO, b2l_false)
ANSWERED_BY(NFDriverTriggerCoreDump, b2l_no)
ANSWERED_BY(NFDriverTriggerDelayedWake, b2l_false)
ANSWERED_BY(NFDriverCrashNFCC, b2l_false)
ANSWERED_BY(NFDriverSimulateCrash, b2l_gave_up)
ANSWERED_BY(NFDriverCopyAndClearAssertion, b2l_false)
/* and what only concerns the library's own logs */
ANSWERED_BY(NFDriverRedactLogging, b2l_false)
ANSWERED_BY(NFDriverCopySMBLog, b2l_false)
ANSWERED_BY(NFDriverEnableSMBLogging, b2l_no)
ANSWERED_BY(NFDriverEnableSPMIEventLogging, b2l_false)
ANSWERED_BY(NFDriverDumpSPMIEventLog, b2l_false)
ANSWERED_BY(NFDriverDumpLPMDebugLog, b2l_false)
/* (NFDriverCreateErrorCode only turns a number into words: Apple's stays) */

/* ---- the start ------------------------------------------------------------------------------------------------- */

static BOOL
no_secure_element(id self, SEL selector)
{
	(void)self, (void)selector;
	return YES;
}

/* b2l_nfc=3: iOS does not look for tags by itself. Its manager of that then stays "not started", which is what it says of itself. */
static void
not_started(id self, SEL selector)
{
	(void)self, (void)selector;
}

/* the nfcd whose calls and structures these are */
static bool
known_nfcd(void)
{
	static const uint8_t uuid[16] = { 0x2f, 0xac, 0x4a, 0xfe, 0xa2, 0xd0, 0x33, 0xdb, 0x98, 0xc1, 0x0f, 0xa4, 0xfa, 0x2b, 0x82, 0x82 };
	const struct mach_header_64 *h = NULL;

	for (uint32_t i = 0; i < _dyld_image_count() && h == NULL; i++) {
		const struct mach_header *m = _dyld_get_image_header(i);

		h = m != NULL && m->filetype == MH_EXECUTE ? (const struct mach_header_64 *)m : NULL;
	}
	if (h == NULL) {
		return false;
	}
	const uint8_t *p = (const uint8_t *)(h + 1), *end = p + h->sizeofcmds;

	for (uint32_t i = 0; i < h->ncmds && p + sizeof(struct load_command) <= end; i++) {
		const struct load_command *c = (const struct load_command *)(const void *)p;

		if (c->cmd == LC_UUID && c->cmdsize >= sizeof(struct uuid_command)) {
			return memcmp(((const struct uuid_command *)(const void *)c)->uuid, uuid, sizeof(uuid)) == 0;
		}
		if (c->cmdsize == 0) {
			break;
		}
		p += c->cmdsize;
	}
	return false;
}

__attribute__((constructor)) static void
b2l_nfc_begin(void)
{
	uint32_t level = 0;

	if (!known_nfcd()) {
		os_log(OS_LOG_DEFAULT, "b2l-nfc: another nfcd than the one it was written for: nothing changed");
		return;
	}
	device = open(B2L_NFC_DEVICE, O_RDWR | O_CLOEXEC);
	if (device < 0 || ioctl(device, B2L_NFC_HOW, &level) != 0) {
		os_log(OS_LOG_DEFAULT, "b2l-nfc: no " B2L_NFC_DEVICE " (%d): nothing changed", errno);
		return;
	}
	const Class c = objc_getClass("_NFHardwareManager");
	const Method m = c != Nil ? class_getInstanceMethod(c, sel_registerName("refreshSecureElementInfo")) : NULL;

	const Class b = objc_getClass("NFBackgroundTagReadingManager");
	const Method s = b != Nil ? class_getInstanceMethod(b, sel_registerName("start")) : NULL;

	if (m == NULL || s == NULL) {
		say("nfcd has not the methods looked for: nothing changed", 0, 0);
		return;
	}
	(void)method_setImplementation(m, (IMP)no_secure_element);
	if (level < 4) {
		(void)method_setImplementation(s, (IMP)not_started);
	}
	ours = true;
	say("nfcd reads tags with this phone's chip (b2l_nfc=%ld)", (long)level, 0);
}
