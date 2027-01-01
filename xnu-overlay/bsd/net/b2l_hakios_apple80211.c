/*
 * SPDX-License-Identifier: APSL-2.0
 *
 * S10 port, round 111: Apple80211 (wifid's requests), answered in the kernel.
 * From malthiscode/ios-b1lte at 0dfd340 (drivers/wifi/b2l_hakios_apple80211.c), which ported it from HakiOS
 * (github.com/oosexgang/hakios-xnu-kernel, drivers/, APSL 2.0, commit of 2026-11-06). Changed here: the
 * include paths only; hakios_apple80211_ioctl's prototype is declared here instead of in hakios.net.h.
 * Round 114: the same project's 71ec7719 (a scan result has the channel flags the scan asked with).
 * Round 133: the event that ends a join has the form of the system that reads it (b2l_assoc_done.h).
 */
/* B1L-0152: ported from HakiOS (github.com/oosexgang/hakios-xnu-kernel, drivers/, APSL 2.0), commit of 2026-11-06. */
/*
 * Darwin-on-hakios: Apple80211, answered in the kernel.
 *
 * Darwin's Wi-Fi side -- wifid, and through it Settings and the status bar -- talks to a Wi-Fi
 * driver in requests that were once ioctls and are, where the driver offers no user client,
 * ioctls still: SIOCGA80211 and SIOCSA80211 on any socket, with a struct apple80211req that
 * names the interface, a request type, a value, and a buffer in the caller's memory
 * (IO80211.framework: Apple80211Get/Set and their kin all end there). XNU hands an interface
 * ioctl it does not know to the interface, so they arrive in drivers/net/hakios.net.c, which
 * passes them here when its link is a radio.
 *
 * What is asked is answered from the station boundary (sys/hakios.sta.h): the radio's power,
 * its channels, a scan and what it heard, the network joined. What happens there by itself is
 * told to Darwin the way a driver tells it: kernel events of class 6 (IEEE 802.11), subclass 1,
 * whose code is Apple80211's own event number and whose data begins with the interface's name
 * in 16 bytes (IO80211.framework reads them from a PF_SYSTEM socket and compares the name).
 *
 * Every request is still written to the log -- who asks, get or set, the type, the value, the
 * length -- because which of them wifid needs is found that way. Never what a request carries:
 * a network's name or its key may be in there.
 *
 * The request types and the layouts are Apple's. The old ones are as the headers of its open
 * IO80211 sources once described them (apple80211_ioctl.h, apple80211_var.h); where Darwin userland 16.5
 * differs the layout was read out of IO80211.framework of 16.5, which fills and reads the same
 * structures on the other side (Apple80211GetWithIOCTL, _getScanData, _addScanResultToList,
 * _performAssociation, _dispatchAsyncAssocEvent, _dispatchLinkChangedEvent).
 *
 * A join: ASSOCIATE (20) carries the network's name, perhaps its access point, and the
 * passphrase as typed (the framework does not make the key of it), and is answered at once;
 * when the station has joined or failed, event 9 says so, and ASSOCIATE_RESULT (21) gives the
 * outcome as one of Apple80211's result numbers, which the framework turns into its errors:
 * 1 success, 21 "invalid PMK" (a wrong passphrase), 9 a timeout, 2 anything else.
 */
#include <kern/clock.h>
#include <kern/kalloc.h>
#include <kern/locks.h>
#include <libkern/libkern.h>
#include <mach/mach_time.h>
#include <sys/errno.h>
#include <sys/kern_event.h>
#include <sys/kernel.h>
#include <sys/proc.h>
/* (B1L-0152: hakios.input.h not needed here) */
#include "b2l_assoc_done.h"
#include "b2l_hakios_sta.h"
#include "b2l_scan_result_time.h"
#include "b2l_wifi_scan_plan.h"
#include "b2l_wifi_signal.h"
errno_t hakios_apple80211_ioctl(u_long command, void *data);
extern char b2l_wifi_country[3];        /* b2l_wifi_sta.c */
#include "b2l_awdl.h"
errno_t b2l_awdl_apple80211(u_long command, void *data);
extern bool b2l_fence_refuses_setting(const char *what);         /* bsd/kern/b2l_sandbox.c: an app the owner installed */
#include <sys/sockio.h>
#include <sys/systm.h>

#define SIOCSA80211             0x802869c8u     /* _IOW('i', 200, struct apple80211req) */
#define SIOCGA80211             0xc02869c9u     /* _IOWR('i', 201, struct apple80211req) */

struct apple80211req {
	char req_if_name[16];
	int32_t req_type;
	int32_t req_val;
	uint32_t req_len;
	user_addr_t req_data __attribute__((aligned(8)));
};

/* (as far as they have come by: the names help reading the log) */
static const char *
type_name(int32_t type)
{
	static const struct {
		int32_t type;
		const char *name;
	} names[] = {
		{ 1, "SSID" }, { 2, "AUTH_TYPE" }, { 3, "CIPHER_KEY" }, { 4, "CHANNEL" }, { 5, "POWERSAVE" }, { 6, "PROTMODE" },
		{ 7, "TXPOWER" }, { 8, "RATE" }, { 9, "BSSID" }, { 10, "SCAN_REQ" }, { 11, "SCAN_RESULT" }, { 12, "CARD_CAPABILITIES" },
		{ 13, "STATE" }, { 14, "PHY_MODE" }, { 15, "OP_MODE" }, { 16, "RSSI" }, { 17, "NOISE" }, { 18, "INT_MIT" }, { 19, "POWER" },
		{ 20, "ASSOCIATE" }, { 21, "ASSOCIATE_RESULT" }, { 22, "DISASSOCIATE" }, { 23, "STATUS_DEV_NAME" }, { 24, "IBSS_MODE" },
		{ 25, "HOST_AP_MODE" }, { 26, "AP_MODE" }, { 27, "SUPPORTED_CHANNELS" }, { 28, "LOCALE" }, { 29, "DEAUTH" },
		{ 30, "COUNTERMEASURES" }, { 32, "RATE_SET" }, { 42, "STATION_LIST" }, { 43, "DRIVER_VERSION" },
		{ 44, "HARDWARE_VERSION" }, { 46, "RSN_IE" }, { 47, "BACKGROUND_SCAN" }, { 48, "AP_IE_LIST" }, { 49, "STATS" },
		{ 50, "ASSOCIATION_STATUS" }, { 51, "COUNTRY_CODE" }, { 54, "RADIO_INFO" }, { 57, "MCS" }, { 66, "MCS_INDEX_SET" },
		{ 79, "STA_STATS" }, { 80, "ROAM_THRESH" }, { 85, "IE" }, { 86, "SCAN_REQ_MULTIPLE" }, { 87, "BTCOEX_MODE" },
		{ 90, "SCANCACHE_CLEAR" }, { 94, "VIRTUAL_IF_CREATE" }, { 95, "VIRTUAL_IF_DELETE" }, { 103, "CURRENT_NETWORK" },
		{ 106, "RSSI_BOUNDS" }, { 107, "ROAM" }, { 207, "CHANNELS_INFO" }, { 254, "HW_SUPPORTED_CHANNELS" },
		/*
		 * S10 port, round 130: the requests iOS 27.2.1 sent in boot 130 that had no name here. The names
		 * are the ones its IO80211.framework has for these numbers (a table of 591, in the order of the
		 * numbers). None of them is answered yet: the names are for reading the log.
		 */
		{ 96, "VIRTUAL_IF_ROLE" }, { 97, "VIRTUAL_IF_PARENT" }, { 115, "POWER_DEBUG_INFO" }, { 346, "BEACON_INFO" }, { 353, "NSS" },
		{ 365, "DISPLAY_STATE" }, { 386, "LQM_SUMMARY" }, { 387, "COLOCATED_NETWORK_SCOPE_ID" },
		{ 470, "DHCP_RENEWAL_DATA" }, { 471, "MOVING_NETWORK" }, { 473, "MIMO_CONFIG" }, { 479, "POWER_PROFILE" },
		{ 480, "FASTLANE_PROFILE_STATE" }, { 481, "HEARTBEAT" }, { 482, "INTERFACE_SETTING" },
		{ 483, "EXTERNAL_POWER_STATE" }, { 485, "APP_STATE" }, { 489, "IPV4_PARAMS" }, { 510, "IPV6_PARAMS" },
		{ 512, "INFRA_ENUMERATED" }, { 531, "ROAM_PARAMS" }, { 552, "DEVICE_TYPE_IN_DHCP_ALLOW" },
		{ 560, "PROTOCOL_CLEANUP_COMPLETE" }, { 563, "CONNECTION_ID" }, { 564, "FILTER_MONITOR_EVENTS" },
		{ 571, "DEVICE_ORIENTATION" }, { 572, "ACCESSORY_STATE" }, { 582, "REAL_TIME_3PARTY_APP" },
	};

	for (unsigned i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
		if (names[i].type == type) {
			return names[i].name;
		}
	}
	return "?";
}

/* ---- the layouts ------------------------------------------------------------------------------------------ */

#define CHANNEL_20MHZ           0x2u
#define CHANNEL_2GHZ            0x8u
#define CHANNEL_5GHZ            0x10u
#define CHANNEL_ACTIVE          0x80u           /* the radio may send there */
#define CHANNEL_DFS             0x100u

struct apple80211_channel {
	uint32_t version, channel, flags;
};

/* SUPPORTED_CHANNELS (27) and HW_SUPPORTED_CHANNELS (254): 4824 bytes */
struct apple80211_channels {
	uint32_t version, count;
	struct apple80211_channel channels[401];
	uint32_t unused;
};

/* CHANNELS_INFO (207): 10016 bytes; of each channel a byte in each of several rows, and a word of flags */
struct apple80211_channels_info {
	uint8_t unknown_0[12];
	uint16_t count;
	uint8_t unknown_1[800];
	uint8_t number[400], indoor[400], dfs[400], passive[400], wide_40[400], wide_80[400];
	uint8_t unknown_2[1602];
	uint32_t flags[400];
	uint8_t unknown_3[3600];
} __attribute__((packed));

/* SCAN_REQ (10): 5456 bytes */
struct apple80211_scan_request {
	uint32_t version, bss_type;
	uint8_t bssid[6], unused_0[2];
	uint32_t ssid_length;
	uint8_t ssid[32];
	uint32_t scan_type;                     /* 1: asking, 2: listening only, 3: what is known already will do */
	uint32_t phy_mode;
	uint16_t dwell_ms, unused_1;
	uint32_t rest_ms;
	uint32_t channel_count;
	struct apple80211_channel channels[400];
	uint64_t flags;
	uint32_t unused_2;
	uint32_t name_count;                    /* networks asked for by name, each in 56 bytes */
	uint8_t names[10][56];
	uint32_t short_ssid, unused_3;
};

/* SCAN_RESULT (11) and CURRENT_NETWORK (103): 1164 bytes in 16.5. iOS 26 (23G90) asks for 2272 and 27.2.1 (24B156)
 * for 2280: the same fields at the same places up to the elements, which may be 2048 bytes long, then a tail that has
 * the timestamp (0x8d0) and the RSN priority (0x8d8, 0x8dc), and in 27 also the PHY mode (0x8e0) and whether the
 * connection is MRSNO, MLO and EMLSR (0x8e4 to 0x8e6). The framework fills its buffer with 0xaa before it asks, so a
 * tail not written reads as "a multi-link network": it is given as zeroes, but for the timestamp (round 132: with
 * zero there iOS takes every network as heard at boot and its auto-join drops them all, b2l_scan_result_time.h). */
#define SCAN_RESULT_MOST        4096
struct apple80211_scan_result {
	uint32_t version;
	struct apple80211_channel channel;
	uint16_t noise_known;
	int16_t noise, snr, rssi;
	uint16_t beacon_interval, capability;
	uint8_t bssid[6];
	uint8_t rate_count, unused_0;
	uint32_t rates[15];                     /* Mbit/s */
	uint8_t ssid_length, ssid[32], unused_1[3];
	uint32_t age_ms;
	uint8_t flags, unused_2;
	uint16_t elements_length;               /* comes in as the room there is */
	uint8_t elements[1024];
};

/* ASSOCIATE (20): 908 bytes on iOS 26 (IO80211 builder at 0x25d48006c in 23G90): the 16.5 layout with 32-bit
 * authentication fields, so everything after them moves by 4; only the head up to the key is read */
struct apple80211_assoc {
	uint32_t version;
	uint16_t mode, unused_0;
	uint32_t auth_lower, auth_upper;
	uint32_t ssid_length;
	uint8_t ssid[32];
	uint8_t bssid[6], unused_1[2];
	uint32_t key_version, key_length, key_cipher;   /* cipher 10: a passphrase as typed; 6: the key (from 64 hex digits) */
	uint16_t key_flags, key_index;
	uint8_t key[64];
	uint8_t rest[908 - 0x8c];
};

#define CIPHER_PMK              6
#define CIPHER_PASSPHRASE       10

/* the link event's data (at least 32 bytes, or the framework drops the event) */
struct apple80211_link_changed {
	uint8_t down, unused_0[3];
	int32_t rssi;
	uint16_t snr, noise;
	uint8_t unused_1[4];
	uint8_t involuntary, unused_2[3];
	uint32_t reason, subreason;
	uint8_t unused_3[4];
};

_Static_assert(sizeof(struct apple80211_assoc) == 908 && offsetof(struct apple80211_assoc, ssid_length) == 0x10 &&
    offsetof(struct apple80211_assoc, key_length) == 0x40 && offsetof(struct apple80211_assoc, key) == 0x4c,
    "the association request as iOS 26 wifid builds it");
_Static_assert(sizeof(struct apple80211_link_changed) == 32 && offsetof(struct apple80211_link_changed, reason) == 0x14,
    "the link event as Darwin userland 16.5 reads it");
_Static_assert(sizeof(struct apple80211_channels) == 4824, "the channel list as Darwin userland 16.5 has it");
_Static_assert(sizeof(struct apple80211_channels_info) == 10016 && offsetof(struct apple80211_channels_info, number) == 0x32e &&
    offsetof(struct apple80211_channels_info, flags) == 0x12d0, "the channels' description as Darwin userland 16.5 has it");
_Static_assert(sizeof(struct apple80211_scan_request) == 5456 && offsetof(struct apple80211_scan_request, channels) == 0x48 &&
    offsetof(struct apple80211_scan_request, flags) == 0x1308 && offsetof(struct apple80211_scan_request, names) == 0x1318,
    "the scan request as Darwin userland 16.5 has it");
_Static_assert(sizeof(struct apple80211_scan_result) == 1164 && offsetof(struct apple80211_scan_result, ssid_length) == 0x60 &&
    offsetof(struct apple80211_scan_result, age_ms) == 0x84 && offsetof(struct apple80211_scan_result, elements) == 0x8c,
    "a scan's result as Darwin userland 16.5 has it");

/* Apple80211's events (APPLE80211_M_...) */
enum { EVENT_POWER_CHANGED = 1, EVENT_SSID_CHANGED = 2, EVENT_BSSID_CHANGED = 3, EVENT_LINK_CHANGED = 4, EVENT_ASSOC_DONE = 9,
       EVENT_SCAN_DONE = 10 };

static const char interface_name[16] = "en0";   /* (drivers/net/hakios.net.c makes one interface, and that is its name) */

static LCK_GRP_DECLARE(apple80211_lock_group, "hakios-apple80211");
static LCK_MTX_DECLARE(apple80211_lock, &apple80211_lock_group);
static unsigned result_next;                    /* which of what the last scan heard a SCAN_RESULT request gets next */
/* Round 114: the channels the last scan asked for, as asked. CoreWiFi drops a result whose channel is not one of them,
 * flags included ("All scan results are filtered out" on every auto-join scan, so the last network is never joined
 * again by itself); a tap joins without that filter. */
static struct apple80211_channel asked_channels[64];
static unsigned asked_channel_count;
static uint32_t join_result;                    /* of the last join asked for: 0 while it runs, then Apple80211's number */
static unsigned stamped;                        /* scan results given with the moment they were heard (round 132) */
/* Round 133: which system's framework asks (0: not known yet, 26, 27), from the sizes of its requests; the data of
 * the event that ends a join is laid out for it (b2l_assoc_done.h). */
static unsigned asks_as;
/* Round 144: what the radio last said of the network joined (rssi 0: nothing yet), b2l_wifi_signal.h */
static struct b2l_wifi_signal signal_now;

/* ---- channels ---------------------------------------------------------------------------------------- */

static unsigned
channel_number(unsigned frequency)
{
	return frequency == 2484 ? 14 : frequency < 4000 ? (frequency - 2407) / 5 : (frequency - 5000) / 5;
}

static unsigned
channel_frequency(const struct apple80211_channel *channel)
{
	bool low = channel->flags & CHANNEL_2GHZ ? true : channel->flags & CHANNEL_5GHZ ? false : channel->channel <= 14;

	if (channel->channel == 0 || channel->channel > 196 || (channel->flags & 0x2000)) {     /* (0x2000: 6 GHz) */
		return 0;
	}
	return low ? (channel->channel == 14 ? 2484 : 2407 + 5 * channel->channel) : 5000 + 5 * channel->channel;
}

static void
channel_fill(struct apple80211_channel *channel, unsigned frequency, unsigned flags)
{
	channel->version = 1;
	channel->channel = channel_number(frequency);
	channel->flags = CHANNEL_20MHZ | (frequency < 4000 ? CHANNEL_2GHZ : CHANNEL_5GHZ) | (flags & HAKIOS_STA_CHANNEL_PASSIVE ?
	    0 : CHANNEL_ACTIVE) | (flags & HAKIOS_STA_CHANNEL_RADAR ? CHANNEL_DFS : 0);
}

/* ---- what the caller is given back ------------------------------------------------------------------- */

/* At most as many bytes as it has room for. */
static int
give(const struct apple80211req *request, const void *data, size_t length)
{
	return request->req_data == USER_ADDR_NULL ? 0 : copyout(data, request->req_data, length < request->req_len ? length :
	       request->req_len);
}

/* An access point in the form a scan's result has; the caller has said how much room for elements there is. */
static int
give_network(const struct apple80211req *request, const struct hakios_sta_bss *bss)
{
	size_t size = request->req_len <= sizeof(struct apple80211_scan_result) ? sizeof(struct apple80211_scan_result) :
	    request->req_len < SCAN_RESULT_MOST ? request->req_len : SCAN_RESULT_MOST;
	struct apple80211_scan_result *result = kalloc_data(size, Z_WAITOK | Z_ZERO);
	unsigned room = sizeof(result->elements);
	uint64_t now = 0, heard;
	int error;

	if (result == NULL) {
		return ENOMEM;
	}
	if (request->req_len >= sizeof(*result) && copyin(request->req_data, result, offsetof(struct apple80211_scan_result,
	    elements)) == 0 && result->elements_length < room) {
		room = result->elements_length;
	}
	bzero(result, sizeof(*result));
	absolutetime_to_nanoseconds(mach_continuous_time(), &now);
	heard = b2l_scan_result_heard(now, bss->heard_ns);
	result->version = 1;
	channel_fill(&result->channel, bss->frequency, 0);
	lck_mtx_lock(&apple80211_lock);
	for (unsigned i = 0; i < asked_channel_count; i++) {
		if (channel_frequency(&asked_channels[i]) == bss->frequency) {
			result->channel.flags = asked_channels[i].flags;
			break;
		}
	}
	lck_mtx_unlock(&apple80211_lock);
	result->rssi = bss->rssi;
	result->beacon_interval = bss->beacon_interval;
	result->capability = bss->capability;
	memcpy(result->bssid, bss->bssid, sizeof(result->bssid));
	result->ssid_length = bss->ssid_length;
	memcpy(result->ssid, bss->ssid, bss->ssid_length);
	result->age_ms = b2l_scan_result_age_ms(now, heard);
	if (b2l_scan_result_stamp((uint8_t *)result, size, heard) && bss->heard_ns != 0) {
		/* (the network that is joined has no such moment: it is heard all the time, and is given as heard now) */
		unsigned nth;

		lck_mtx_lock(&apple80211_lock);
		nth = ++stamped;
		lck_mtx_unlock(&apple80211_lock);
		if (nth <= 4 || nth % 500 == 0) {
			printf("apple80211: a scan's network is given with the moment it was heard, %u ms ago (%u so far)\n",
			    result->age_ms, nth);
		}
	}
	result->elements_length = (uint16_t)(bss->elements_length <= room ? bss->elements_length : 0);
	memcpy(result->elements, bss->elements, result->elements_length);
	/* the rates it says it has (elements 1 and 50: units of 500 kbit/s, the top bit marks the ones everybody must have) */
	for (unsigned at = 0; at + 2 <= bss->elements_length && at + 2 + bss->elements[at + 1] <= bss->elements_length;
	    at += 2 + bss->elements[at + 1]) {
		for (unsigned i = 0; (bss->elements[at] == 1 || bss->elements[at] == 50) && i < bss->elements[at + 1]; i++) {
			unsigned rate = (bss->elements[at + 2 + i] & 0x7f) / 2;

			if (rate != 0 && rate <= 54 && result->rate_count < 15) {
				result->rates[result->rate_count++] = rate;
			}
		}
	}
	error = give(request, result, size);
	kfree_data(result, size);
	return error;
}

/* ---- get ---------------------------------------------------------------------------------------------- */

static int
get(struct apple80211req *request)
{
	struct hakios_sta_state *state;
	int error = 0;

	switch (request->req_type) {
	case 43:
	case 44: {                              /* the driver's and the hardware's name: the text alone, in 256 bytes */
		static const char name[256] = "b2l: the radio of a Galaxy S10";

		return give(request, name, sizeof(name));
	}
	case 12: {
		/*
		 * What the card can do, a bit each (apple80211_var.h: APPLE80211_CAP_*): the 13 bytes are the
		 * bits alone, from the first (the framework hands in a buffer that begins after the old
		 * header's version word). AES, AES-CCM, power management, short slot and preamble, WPA2, WME,
		 * short guard interval at 20 MHz. Read wrong, the framework sees no WPA2 and builds no join
		 * for a WPA2 network ("Unable to join").
		 */
		uint8_t bits[13] = { 0 };
		static const uint8_t has[] = { 2, 3, 6, 9, 10, 14, 17, 19 };

		for (unsigned i = 0; i < sizeof(has); i++) {
			bits[has[i] / 8] |= (uint8_t)(1u << (has[i] % 8));
		}
		return give(request, bits, sizeof(bits));
	}
	case 19: {                              /* the radio's power: one radio. Until the driver is up it counts as on: it */
		struct {                        /* is being brought up, and Darwin asks this once, early */
			uint32_t version, radios, state[4];
		} answer = { .version = 1, .radios = 1, .state = { !hakios_sta_present() || hakios_sta_powered() } };

		return give(request, &answer, sizeof(answer));
	}
	case 15:                                /* the mode: a station (APPLE80211_M_STA) */
		request->req_val = 1;
		return 0;
	case 27:
	case 254: {                             /* the channels the radio may tune to */
		struct apple80211_channels *answer;
		struct hakios_sta_channel channels[96];
		unsigned count = hakios_sta_channels(channels, 96);

		if (count == 0 || (answer = kalloc_data(sizeof(*answer), Z_WAITOK | Z_ZERO)) == NULL) {
			return count == 0 ? ENXIO : ENOMEM;
		}
		answer->version = 1;
		answer->count = count;
		for (unsigned i = 0; i < count; i++) {
			channel_fill(&answer->channels[i], channels[i].frequency, channels[i].flags);
		}
		error = give(request, answer, sizeof(*answer));
		kfree_data(answer, sizeof(*answer));
		return error;
	}
	case 207: {                             /* ... and more of each */
		struct apple80211_channels_info *answer;
		struct hakios_sta_channel channels[96];
		unsigned count = hakios_sta_channels(channels, 96);

		if (count == 0 || (answer = kalloc_data(sizeof(*answer), Z_WAITOK | Z_ZERO)) == NULL) {
			return count == 0 ? ENXIO : ENOMEM;
		}
		answer->count = (uint16_t)count;
		for (unsigned i = 0; i < count; i++) {
			struct apple80211_channel channel;

			channel_fill(&channel, channels[i].frequency, channels[i].flags);
			answer->number[i] = (uint8_t)channel.channel;
			answer->dfs[i] = (channels[i].flags & HAKIOS_STA_CHANNEL_RADAR) != 0;
			answer->passive[i] = (channels[i].flags & HAKIOS_STA_CHANNEL_PASSIVE) != 0;
			answer->flags[i] = channel.flags;
		}
		error = give(request, answer, sizeof(*answer));
		kfree_data(answer, sizeof(*answer));
		return error;
	}
	case 51:                                /* round 148: the country the radio runs with, two letters and a zero */
		return b2l_wifi_country[0] == 0 ? ENXIO : give(request, b2l_wifi_country, sizeof(b2l_wifi_country));
	case 106: {                             /* B1L-0162 (ios-pipa 0132): the range a signal is put in, dBm */
		struct {
			uint32_t version;
			int32_t min, max, threshold;
		} answer = { .version = 1, .min = -90, .max = -40, .threshold = -80 };

		return give(request, &answer, sizeof(answer));
	}
	case 423: {                             /* round 174: which bands more the country allows, a word (wifid, 0x100039eb8): */
		const uint32_t none = 0;        /* no 6 GHz, which this radio has not. Refused, it was an error at each look. */

		return give(request, &none, sizeof(none));
	}
	case 14:                                /* round 175: the ways the radio can speak; of the network joined, below */
		if (request->req_len < 12) {
			return EINVAL;
		}
		break;
	case 21:                                /* how the last join went (0: not over yet) */
		lck_mtx_lock(&apple80211_lock);
		request->req_val = (int32_t)join_result;
		lck_mtx_unlock(&apple80211_lock);
		return 0;
	case 11: {                              /* what the last scan heard, one access point a request; EIO: that was all */
		struct hakios_sta_bss *bss = kalloc_data(sizeof(*bss), Z_WAITOK);
		unsigned index;
		bool there;

		if (bss == NULL) {
			return ENOMEM;
		}
		lck_mtx_lock(&apple80211_lock);
		index = result_next++;
		lck_mtx_unlock(&apple80211_lock);
		there = hakios_sta_heard(index, bss);
		error = there ? give_network(request, bss) : EIO;
		kfree_data(bss, sizeof(*bss));
		return error;
	}
	default:
		break;
	}

	/* the rest is about the network joined, and there is none unless the station says so */
	if ((state = kalloc_data(sizeof(*state), Z_WAITOK)) == NULL) {
		return ENOMEM;
	}
	hakios_sta_state(state);
	lck_mtx_lock(&apple80211_lock);
	const int32_t noise = signal_now.noise;
	const uint32_t rate = signal_now.rate;
	lck_mtx_unlock(&apple80211_lock);
	switch (request->req_type) {
	case 8:                                 /* round 144: the speed of what is sent, Mbit/s, once the radio has said it */
		if (state->phase != HAKIOS_STA_JOINED || rate == 0) {
			error = state->phase != HAKIOS_STA_JOINED ? ENXIO : EOPNOTSUPP;
		} else {
			request->req_val = (int32_t)(rate / 1000);
		}
		break;
	case 17: {                              /* round 144: the noise, laid out as the signal is (16) */
		struct {
			uint32_t version, radios, unit;
			int32_t each[4], all, each_ext[4], all_ext;
		} answer = { .version = 1, .radios = 1, .each = { noise }, .all = noise, .each_ext = { noise }, .all_ext = noise };

		error = state->phase != HAKIOS_STA_JOINED ? ENXIO : noise == 0 ? EOPNOTSUPP :
		    give(request, &answer, sizeof(answer));
		break;
	}
	case 13:                                /* the state: APPLE80211_S_INIT 0, _SCAN 1, _AUTH 2, _ASSOC 3, _RUN 4 */
		request->req_val = state->phase == HAKIOS_STA_JOINED ? 4 : state->phase == HAKIOS_STA_JOINING ? 2 :
		    state->phase == HAKIOS_STA_SCANNING ? 1 : 0;
		break;
	case 1:                                 /* its name; the length goes back in the request */
		if (state->phase != HAKIOS_STA_JOINED) {
			error = ENXIO;
		} else if ((error = give(request, state->bss.ssid, state->bss.ssid_length)) == 0) {
			request->req_len = state->bss.ssid_length;
		}
		break;
	case 9:                                 /* its access point's address */
		error = state->phase != HAKIOS_STA_JOINED ? ENXIO : give(request, state->bss.bssid, 6);
		break;
	case 4: {                               /* its channel */
		struct {
			uint32_t version;
			struct apple80211_channel channel;
		} answer = { .version = 1 };

		if (state->phase != HAKIOS_STA_JOINED) {
			error = ENXIO;
		} else {
			channel_fill(&answer.channel, state->bss.frequency, 0);
			error = give(request, &answer, sizeof(answer));
		}
		break;
	}
	case 16: {                              /* how strongly it is heard: dBm, per radio and all together, twice over */
		struct {
			uint32_t version, radios, unit;
			int32_t each[4], all, each_ext[4], all_ext;
		} answer = { .version = 1, .radios = 1, .each = { state->bss.rssi }, .all = state->bss.rssi,
			     .each_ext = { state->bss.rssi }, .all_ext = state->bss.rssi };

		error = state->phase != HAKIOS_STA_JOINED ? ENXIO : give(request, &answer, sizeof(answer));
		break;
	}
	case 14: {                              /* round 175: refused, two errors with every word on the signal */
		uint32_t streams;
		const struct {
			uint32_t version, can, now;
		} answer = { .version = 1, .can = B2L_WIFI_MODES, .now = state->phase != HAKIOS_STA_JOINED ? 0 :
			     b2l_wifi_signal_mode(state->bss.elements, state->bss.elements_length, state->bss.frequency, &streams) };

		error = give(request, &answer, sizeof(answer));
		break;
	}
	case 353: {                             /* round 175: how many streams at once, with the network joined */
		uint32_t streams;

		(void)b2l_wifi_signal_mode(state->bss.elements, state->bss.elements_length, state->bss.frequency, &streams);
		request->req_val = (int32_t)streams;
		error = state->phase != HAKIOS_STA_JOINED ? ENXIO : 0;
		break;
	}
	case 103:                               /* all of it, as a scan's result */
		error = state->phase != HAKIOS_STA_JOINED ? ENXIO : give_network(request, &state->bss);
		break;
	case 2: {                               /* how it was joined: open system, then WPA2 with a passphrase, or nothing */
		struct {
			uint32_t version, lower, upper, extended;
		} answer = { .version = 1, .lower = 1,
			.upper = b2l_wifi_signal_protection(state->bss.beacon_interval, state->bss.capability) };

		error = state->phase != HAKIOS_STA_JOINED ? ENXIO : give(request, &answer, sizeof(answer));
		break;
	}
	default:
		error = EOPNOTSUPP;
		break;
	}
	kfree_data(state, sizeof(*state));
	return error;
}

/* ---- set ---------------------------------------------------------------------------------------------- */

static int
set_scan(const struct apple80211req *request, char *said, size_t said_size)
{
	struct apple80211_scan_request *asked;
	struct hakios_sta_scan *what;
	unsigned unknown = 0;
	int error;

	/* B1L-0162: iOS 26 (23G90) sends 5528 bytes: the 16.5 layout unchanged, 72 bytes added at the end (IO80211 0x25d4780b8) */
	if (request->req_len < sizeof(*asked)) {
		return EINVAL;
	}
	if (!hakios_sta_present()) {
		return EBUSY;                   /* (the radio is still being brought up: the framework tries again) */
	}
	asked = kalloc_data(sizeof(*asked), Z_WAITOK);
	what = kalloc_data(sizeof(*what), Z_WAITOK | Z_ZERO);
	if (asked == NULL || what == NULL || (error = copyin(request->req_data, asked, sizeof(*asked))) != 0) {
		error = asked == NULL || what == NULL ? ENOMEM : error;
		goto out;
	}
	if (asked->ssid_length <= sizeof(what->ssid)) {
		what->ssid_length = (uint8_t)asked->ssid_length;
		memcpy(what->ssid, asked->ssid, asked->ssid_length);
	}
	what->passive = asked->scan_type == 2;
	what->known = asked->scan_type == B2L_SCAN_TYPE_KNOWN;
	what->dwell_ms = asked->dwell_ms;
	/* (more channels than there is room to name: every channel) */
	for (unsigned i = 0; i < asked->channel_count && i < 400 && asked->channel_count <= 64; i++) {
		unsigned frequency = channel_frequency(&asked->channels[i]);

		if (frequency != 0) {
			what->frequencies[what->frequency_count++] = (uint16_t)frequency;
		} else {
			unknown++;
		}
	}
	snprintf(said, said_size, " (a scan: type %u, %u channels of which %u are not the radio's, %u ms on each, a name of %u bytes, "
	    "%u more names, flags %#llx)", asked->scan_type, asked->channel_count, unknown, asked->dwell_ms, asked->ssid_length,
	    asked->name_count, asked->flags);
	if (asked->channel_count != 0 && asked->channel_count <= 64 && what->frequency_count == 0) {
		error = EINVAL;                 /* (nothing of what is asked for is a channel of this radio's) */
	} else {
		lck_mtx_lock(&apple80211_lock);
		result_next = 0;
		/* (more channels than there is room to name: every channel, and a result keeps its own flags) */
		asked_channel_count = asked->channel_count <= 64 ? asked->channel_count : 0;
		memcpy(asked_channels, asked->channels, asked_channel_count * sizeof(asked_channels[0]));
		lck_mtx_unlock(&apple80211_lock);
		error = hakios_sta_ask_scan(what);
	}
out:
	if (asked != NULL) {
		kfree_data(asked, sizeof(*asked));
	}
	if (what != NULL) {
		kfree_data(what, sizeof(*what));
	}
	return error;
}

static int
set_join(const struct apple80211req *request, char *said, size_t said_size)
{
	struct apple80211_assoc *asked;
	struct hakios_sta_join *what;
	int error;

	if (request->req_len < offsetof(struct apple80211_assoc, rest)) {
		return EINVAL;
	}
	asked = kalloc_data(sizeof(*asked), Z_WAITOK | Z_ZERO);
	what = kalloc_data(sizeof(*what), Z_WAITOK | Z_ZERO);
	if (asked == NULL || what == NULL || (error = copyin(request->req_data, asked, offsetof(struct apple80211_assoc, rest))) != 0) {
		error = asked == NULL || what == NULL ? ENOMEM : error;
		goto out;
	}
	/* (lengths and kinds only: the name, the access point and the key stay out of the log) */
	snprintf(said, said_size, " (a join: a name of %u bytes, %s access point, authentication %#x/%#x, a key of %u bytes of kind %u)",
	    asked->ssid_length, asked->bssid[0] | asked->bssid[1] | asked->bssid[2] | asked->bssid[3] | asked->bssid[4] |
	    asked->bssid[5] ? "a given" : "any", asked->auth_lower, asked->auth_upper, asked->key_length, asked->key_cipher);
	if (asked->ssid_length == 0 || asked->ssid_length > sizeof(what->ssid)) {
		error = EINVAL;
		goto out;
	}
	what->ssid_length = (uint8_t)asked->ssid_length;
	memcpy(what->ssid, asked->ssid, asked->ssid_length);
	memcpy(what->bssid, asked->bssid, sizeof(what->bssid));
	if (asked->key_length == 0) {
		what->security = HAKIOS_STA_OPEN;
	} else if (asked->key_cipher == CIPHER_PASSPHRASE && asked->key_length >= 8 && asked->key_length <= 63) {
		what->security = HAKIOS_STA_WPA2_PSK;
		what->passphrase_length = (uint8_t)asked->key_length;
		memcpy(what->passphrase, asked->key, asked->key_length);
	} else if (asked->key_cipher == CIPHER_PMK && asked->key_length == sizeof(what->pmk)) {
		what->security = HAKIOS_STA_WPA2_PSK;
		memcpy(what->pmk, asked->key, sizeof(what->pmk));
	} else {
		error = EINVAL;
		goto out;
	}
	lck_mtx_lock(&apple80211_lock);
	join_result = 0;
	lck_mtx_unlock(&apple80211_lock);
	error = hakios_sta_ask_join(what);
out:
	if (asked != NULL) {
		memset_s(asked, sizeof(*asked), 0, sizeof(*asked));
		kfree_data(asked, sizeof(*asked));
	}
	if (what != NULL) {
		memset_s(what, sizeof(*what), 0, sizeof(*what));
		kfree_data(what, sizeof(*what));
	}
	return error;
}

static int
set(const struct apple80211req *request, char *said, size_t said_size)
{
	switch (request->req_type) {
	case 20:
		return set_join(request, said, said_size);
	case 22:                                /* leave the network */
		return hakios_sta_ask_leave();
	case 19: {                              /* the radio's power */
		struct {
			uint32_t version, radios, state[4];
		} asked;
		int error;

		if (request->req_len < sizeof(asked) || (error = copyin(request->req_data, &asked, sizeof(asked))) != 0) {
			return request->req_len < sizeof(asked) ? EINVAL : error;
		}
		snprintf(said, said_size, " (power: %s)", asked.state[0] ? "on" : "off");
		return hakios_sta_ask_power(asked.state[0] != 0);
	}
	case 10:
		return set_scan(request, said, said_size);
	case 51: {                              /* round 148: the country iOS found out it is in (boot 156: refused, and
		                                 * wifid came back with it every few seconds for all the time the phone was on) */
		struct {
			uint32_t version;
			char country[4];
		} asked;
		int error;

		if (request->req_len < sizeof(asked) || (error = copyin(request->req_data, &asked, sizeof(asked))) != 0) {
			return request->req_len < sizeof(asked) ? EINVAL : error;
		}
		/* The radio has one country, set with its regulatory table when it starts. That one asked for is done; any
		 * other is refused as before: nothing here changes the firmware's rules while it serves a network. */
		const bool same = b2l_wifi_country[0] != 0 && asked.country[0] == b2l_wifi_country[0] &&
		    asked.country[1] == b2l_wifi_country[1];
		snprintf(said, said_size, " (country: %s)", same ? "the radio's" : "another one than the radio's");
		return same ? 0 : EOPNOTSUPP;
	}
	case 564:                               /* B1L-0209: APPLE80211_IOC_FILTER_MONITOR_EVENTS. Refused, wifid's */
		return 0;                       /* WiFiDeviceScheduleWithQueue stops before its configd store: no IPv4 seen, "not routable" */
	/*
	 * Round 176: two things wifid only tells, every 20 and 30 seconds: that it is alive, and whether a charger is attached. Nobody
	 * waits for them here -- there is no watch over wifid, and the kernel knows of the charger before it does --, and refused they
	 * were hundreds of errors a night in its log and in ours (boot 190).
	 */
	case 481:                               /* APPLE80211_IOC_HEARTBEAT */
	case 483:                               /* APPLE80211_IOC_EXTERNAL_POWER_STATE, a byte */
		return 0;
	default:
		return EOPNOTSUPP;
	}
}

/* ---- events -------------------------------------------------------------------------------------------- */

static void
post(uint32_t code, const void *data, uint32_t length)
{
	struct kev_msg message = { .vendor_code = KEV_VENDOR_APPLE, .kev_class = KEV_IEEE80211_CLASS, .kev_subclass = 1,
		                   .event_code = code };
	char name[16];

	memcpy(name, interface_name, sizeof(name));
	message.dv[0].data_length = sizeof(name);
	message.dv[0].data_ptr = name;
	if (length != 0) {
		message.dv[1].data_length = length;
		message.dv[1].data_ptr = __DECONST(void *, data);
	}
	kev_post_msg(&message);
}

/* What the station side says has happened (drivers/wifi/hakios.sta.c calls this, on its thread or the station's). */
void
hakios_apple80211_event(enum hakios_sta_event event, int status)
{
	static unsigned said;

	if (said < 200) {
		said++;
		printf("apple80211: the station says: %s, %d\n", event == HAKIOS_STA_POWER ? "power" : event == HAKIOS_STA_SCAN_DONE ?
		    "a scan is over" : event == HAKIOS_STA_JOIN_DONE ? "a join is over" : "the link", status);
	}
	switch (event) {
	case HAKIOS_STA_POWER:
		post(EVENT_POWER_CHANGED, NULL, 0);
		break;
	case HAKIOS_STA_SCAN_DONE:
		lck_mtx_lock(&apple80211_lock);
		result_next = 0;
		lck_mtx_unlock(&apple80211_lock);
		post(EVENT_SCAN_DONE, NULL, 0);
		break;
	case HAKIOS_STA_JOIN_DONE:
		lck_mtx_lock(&apple80211_lock);
		join_result = status == 0 ? 1 : status == EAUTH ? 21 : status == ETIMEDOUT ? 9 : 2;
		lck_mtx_unlock(&apple80211_lock);
		{
			/*
			 * B1L-0204: iOS ends an asynchronous join (wifid's Apple80211AssociateAsync) with this event's data
			 * (IO80211 __eventRead -> __dispatchAsyncAssocEvent): 10 tries, then a tail with a status (1000..1010),
			 * the join's result (as ASSOCIATE_RESULT: 1 = joined, which __errorForAssociateResult makes 0) and a
			 * word "the result is here". Without that word it asks for the result through the user client we do
			 * not have, and the join is said to have failed. Round 133: a try is 44 bytes in iOS 26 (23G90: the
			 * result at 452, the word at 456, 464 bytes) and 52 in iOS 27 (24B156: 532, 536, 544 bytes); given
			 * the shorter form, iOS 27 read both past the end and called a join that had worked "unknown error"
			 * (boot 133, CarPlay's network). The form is the asking system's (b2l_assoc_done.h).
			 */
			static unsigned told;
			uint8_t done[B2L_ASSOC_DONE_MOST];
			unsigned form;
			size_t size;

			lck_mtx_lock(&apple80211_lock);
			form = asks_as;
			size = b2l_assoc_done_fill(done, sizeof(done), form, join_result);
			lck_mtx_unlock(&apple80211_lock);
			if (told < 20) {
				told++;
				printf("apple80211: a join's end is told in the form of %s, %u bytes\n", form == B2L_ASSOC_DONE_IOS27 ?
				    "iOS 27" : form == B2L_ASSOC_DONE_IOS26 ? "iOS 26" : "iOS 26 (who asks is not known yet)", (unsigned)size);
			}
			post(EVENT_ASSOC_DONE, done, (uint32_t)size);
		}
		break;
	case HAKIOS_STA_LINK: {
		lck_mtx_lock(&apple80211_lock);
		bzero(&signal_now, sizeof(signal_now));
		lck_mtx_unlock(&apple80211_lock);
		struct apple80211_link_changed link = { .down = status != 1, .involuntary = status != 1 && status != 0,
			                                .reason = status != 1 && status != 0 ? 4 : 0 };      /* (4: gone, not asked) */
		struct hakios_sta_state *state = kalloc_data(sizeof(*state), Z_WAITOK | Z_ZERO);

		if (state != NULL) {
			hakios_sta_state(state);
			link.rssi = status == 1 ? state->bss.rssi : 0;
			kfree_data(state, sizeof(*state));
		}
		post(EVENT_SSID_CHANGED, NULL, 0);
		post(EVENT_BSSID_CHANGED, NULL, 0);
		post(EVENT_LINK_CHANGED, &link, sizeof(link));
		break;
	}
	}
}

/* Round 144: how the network joined is heard now (b2l_wifi_sta.c, on the radio's thread). */
void
hakios_apple80211_signal(const struct b2l_wifi_signal *heard)
{
	static unsigned said;
	uint8_t *data;
	size_t size = 0;
	struct b2l_wifi_signal mine = *heard;
	const struct b2l_wifi_signal *now = &mine;

	if (heard->channel != 0) {              /* (it comes as a frequency) */
		struct apple80211_channel channel;

		channel_fill(&channel, heard->channel, 0);
		mine.channel = channel.channel;
		mine.channel_flags = channel.flags;
	}

	lck_mtx_lock(&apple80211_lock);
	signal_now = *now;
	const unsigned form = asks_as;
	lck_mtx_unlock(&apple80211_lock);
	if (form == B2L_ASSOC_DONE_IOS27 && (data = kalloc_data(B2L_WIFI_SIGNAL_SIZE, Z_WAITOK)) != NULL) {
		if ((size = b2l_wifi_signal_fill(data, B2L_WIFI_SIGNAL_SIZE, now)) != 0) {
			post(B2L_WIFI_SIGNAL_EVENT, data, (uint32_t)size);
		}
		kfree_data(data, B2L_WIFI_SIGNAL_SIZE);
	}
	if (said < 60) {
		said++;
		printf("apple80211: the signal is %d dBm, the noise %d, %u Mbit/s; since the last time %u frames sent (%u not "
		    "taken), %u heard: iOS %s\n", now->rssi, now->noise, now->rate / 1000, now->sent, now->failed, now->heard,
		    size != 0 ? "told" : "not told");
	}
}

/* ---- the requests as they arrive --------------------------------------------------------------------- */

/*
 * How often each kind of request came and how it fared: said when the run ends, because the
 * lines said along the way can be lost with the middle of a long log.
 */
static struct {
	int32_t type;
	bool set;
	unsigned times, answered;
	int last_error;
	int outcome;            /* how the last one of this kind ended */
	unsigned same;          /* and how many in a row ended so */
} kinds[96];
static unsigned kind_count;

/*
 * Round 136 (boot 139): the 800 lines a run may say were spent in minutes, 615 of them on one request that wifid
 * repeats while no network is joined (103, refused with 6 each time), and nothing was said of the requests of the
 * test in the car a quarter of an hour later. A request is said the first three times it ends one way, then every
 * two hundredth time; a different ending starts the count again. Returns how many in a row, or 0 for "not said".
 */
static unsigned
note(const struct apple80211req *request, bool is_set, int error)
{
	unsigned i, row = 1;

	/* Round 174: 5 is how a scan's list ends (get(), 11), not a refusal: counted as one, its ending was another than the
	 * networks' before it, and each time iOS read the list the count began again, with four lines more. */
	if (!is_set && request->req_type == 11 && error == EIO) {
		error = 0;
	}
	lck_mtx_lock(&apple80211_lock);
	for (i = 0; i < kind_count && !(kinds[i].type == request->req_type && kinds[i].set == is_set); i++) {
	}
	if (i < sizeof(kinds) / sizeof(kinds[0])) {
		if (i == kind_count) {
			kinds[kind_count++] = (typeof(kinds[0])) { .type = request->req_type, .set = is_set };
		}
		kinds[i].times++;
		kinds[i].answered += error == 0;
		kinds[i].last_error = error != 0 ? error : kinds[i].last_error;
		kinds[i].same = kinds[i].times > 1 && kinds[i].outcome == error ? kinds[i].same + 1 : 1;
		kinds[i].outcome = error;
		row = kinds[i].same <= 3 || kinds[i].same % 200 == 0 ? kinds[i].same : 0;
	}
	lck_mtx_unlock(&apple80211_lock);
	return row;
}

void
hakios_apple80211_summary(void)
{
	static bool said;

	if (said) {
		return;
	}
	said = true;
	for (unsigned i = 0; i < kind_count; i++) {
		printf("apple80211: in this run: %s %d (%s) %u times, answered %u times%s", kinds[i].set ? "set" : "get", kinds[i].type,
		    type_name(kinds[i].type), kinds[i].times, kinds[i].answered, kinds[i].last_error == 0 ? "\n" : "");
		if (kinds[i].last_error != 0) {
			printf("; the last refusal: %d%s\n", kinds[i].last_error, kinds[i].last_error == EOPNOTSUPP ? " (not built)" : "");
		}
	}
}

/* Round 171: the same for awdl0 (b2l_awdl.h): what it is and whose. Every other request is refused, and named for a while. */
errno_t
b2l_awdl_apple80211(u_long command, void *data)
{
	static unsigned said;
	struct apple80211req *request = data;
	const bool is_set = command == SIOCSA80211;
	uint8_t bytes[16] = { 0 };
	uint32_t length = 0;
	int error = EOPNOTSUPP;

	if (command != SIOCSA80211 && command != SIOCGA80211) {
		return EOPNOTSUPP;
	}
	switch (is_set ? B2L_AWDL_REFUSED : b2l_awdl_get(request->req_type, request->req_len, &request->req_val, bytes, &length)) {
	case B2L_AWDL_VALUE:
		error = 0;
		break;
	case B2L_AWDL_DATA:
		error = give(request, bytes, length);
		break;
	default:
		break;
	}
	if (said < 60) {
		char who[32] = "?";
		said++;
		proc_selfname(who, sizeof(who));
		printf("apple80211: awdl0: %s %s %d (%s), value %d, %u bytes: %s\n", who, is_set ? "sets" : "gets", request->req_type,
		    type_name(request->req_type), request->req_val, request->req_len, error == 0 ? "answered" : "refused");
	}
	return error;
}

/* An Apple80211 request for the radio's interface, from the process that is running now. */
errno_t
hakios_apple80211_ioctl(u_long command, void *data)
{
	static unsigned said;
	struct apple80211req *request = data;
	char who[32] = "?", what[200] = "";
	bool is_set = command == SIOCSA80211;
	int error;

	if (command != SIOCSA80211 && command != SIOCGA80211) {
		return EOPNOTSUPP;
	}
	if (is_set && b2l_fence_refuses_setting("Wi-Fi")) {
		return EPERM;
	}
	proc_selfname(who, sizeof(who));
	lck_mtx_lock(&apple80211_lock);
	asks_as = b2l_assoc_done_reader(asks_as, request->req_type, request->req_len);
	lck_mtx_unlock(&apple80211_lock);
	error = is_set ? set(request, what, sizeof(what)) : get(request);
	const unsigned row = note(request, is_set, error);
	/* (a request that is repeated for ever is said three times, then every two hundredth) */
	if (row != 0 && said < 2000) {
		said++;
		printf("apple80211: %s %s %d (%s), value %d, %u bytes%s: %s", who, is_set ? "sets" : "gets", request->req_type,
		    type_name(request->req_type), request->req_val, request->req_len, what, error == 0 ? "answered" : error ==
		    EOPNOTSUPP ? "REFUSED" : "");
		if (error != 0 && error != EOPNOTSUPP) {
			printf("error %d", error);
		}
		if (row > 3) {
			printf(" (%u times in a row)", row);
		}
		printf("\n");
	}
	return error;
}
