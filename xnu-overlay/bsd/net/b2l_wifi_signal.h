/*
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * S10 port, round 144: how strongly the network joined is heard, told to iOS while the link lasts.
 *
 * The signal iOS knew was the one of the moment the network was joined: wifid asks a handful of times at the start
 * (Apple80211 request 16) and then waits for an event that never came. So the bars stood still wherever the phone was
 * carried, and symptomsd wrote "Wi-Fi LQM Asystole! There hasn't been an LQM Callback since monitoring started".
 *
 * The event is APPLE80211_M_RSSI_CHANGED, 39, with a record of at least 592 bytes, as iOS 27.2.1 reads it. In its
 * first part a value has a byte before it that says whether it is there; the counts and the speeds further on are
 * read as they are. What is not known is left as "not there" or zero, never made up. The speeds are in kbit/s.
 *
 * How often the chip is asked and iOS told: osfmk/arm64/b2l_wifi_signal_pace.h. Boot-arg b2l_wifi_signal=0: never.
 *
 * Nothing but C's own types: tests/test_wifi_signal.py compiles this file as it is.
 */
#ifndef B2L_WIFI_SIGNAL_H
#define B2L_WIFI_SIGNAL_H

#include <stddef.h>
#include <stdint.h>

#define B2L_WIFI_SIGNAL_EVENT   39u     /* APPLE80211_M_RSSI_CHANGED */
#define B2L_WIFI_SIGNAL_SIZE    592u

struct b2l_wifi_signal {
	int32_t rssi;                   /* dBm */
	int32_t noise;                  /* dBm; 0: not known */
	uint32_t rate;                  /* the speed of what is sent, kbit/s; 0: not known */
	uint32_t sent, failed, heard;   /* frames since iOS was last told */
	int8_t antenna[2];              /* what each of the two antennas hears, dBm; 0: not known. Round 175 */
	uint32_t channel;               /* the network's; 0: not known */
	uint32_t channel_flags;         /* as in every other channel iOS is told of (b2l_hakios_apple80211.c) */
};

/* A signal a receiver can have. The chip says 0 for "no signal". */
static inline int
b2l_wifi_signal_possible(int32_t dbm)
{
	return dbm < 0 && dbm >= -110;
}

static inline void
b2l_wifi_signal_put(uint8_t *out, uint32_t value, unsigned bytes)
{
	for (unsigned i = 0; i < bytes; i++) {
		out[i] = (uint8_t)(value >> (8 * i));
	}
}

/*
 * Round 175: what each antenna hears, out of the firmware's answer about "phy_rssi_ant" (wl_rssi_ant_t: a version, how many
 * there are, a signed byte each). 1: both are known.
 */
static inline int
b2l_wifi_signal_antennas(const uint8_t *answer, size_t bytes, int8_t antenna[2])
{
	antenna[0] = antenna[1] = 0;
	if (answer == NULL || bytes < 10 || answer[4] < 2 || answer[4] > 8 || (answer[5] | answer[6] | answer[7]) != 0) {
		return 0;
	}
	const int8_t first = (int8_t)answer[8], second = (int8_t)answer[9];
	if (!b2l_wifi_signal_possible(first) || !b2l_wifi_signal_possible(second)) {
		return 0;
	}
	antenna[0] = first;
	antenna[1] = second;
	return 1;
}

/*
 * Round 175: how the network and this radio speak, out of the elements of its beacon: iOS's own words for the ways (IO80211:
 * APPLE80211_MODE_11A 0x2, _11B 0x4, _11G 0x8, _11N 0x10, _11AC 0x80, _11AX 0x100). The radio has them all, so it is the
 * best the network has; and the streams, two at most here.
 */
#define B2L_WIFI_MODES          0x19eu          /* what the radio can, on its two bands */

static inline uint32_t
b2l_wifi_signal_mode(const uint8_t *elements, size_t length, uint32_t mhz, uint32_t *streams)
{
	uint32_t mode = mhz > 5000 ? 0x2 : 0x4;

	*streams = 1;
	for (size_t at = 0; at + 2 <= length && at + 2 + elements[at + 1] <= length; at += 2u + elements[at + 1]) {
		const uint8_t *body = elements + at + 2;
		const uint8_t id = elements[at], size = elements[at + 1];

		if (id == 50 && mode == 0x4) {                  /* more rates than 802.11b's four */
			mode = 0x8;
		} else if (id == 1 && mode == 0x4) {
			for (unsigned i = 0; i < size; i++) {
				if ((body[i] & 0x7f) == 12) {   /* 6 Mbit/s: the first of the ways after b */
					mode = 0x8;
				}
			}
		} else if (id == 45 && size >= 7) {             /* HT capabilities: the rates of each stream are a byte */
			mode = mode < 0x10 ? 0x10 : mode;
			*streams = body[4] != 0 ? 2 : 1;
		} else if (id == 191 && size >= 12 && mhz > 5000) {
			mode = mode < 0x80 ? 0x80 : mode;
		} else if (id == 255 && size >= 1 && body[0] == 35) {
			mode = 0x100;
		}
	}
	return mode;
}

/*
 * How the network joined is protected, in Apple80211's word for it (the "upper" type of request 2): 8 is WPA2 with a
 * passphrase, 0 nothing. Round 179: a network without a key can be joined since round 171, and iOS was told WPA2 of it
 * too. Nothing only when its beacon was heard (the interval) and says so (the privacy bit); not known is as before.
 */
static inline uint32_t
b2l_wifi_signal_protection(uint16_t beacon_interval, uint16_t capability)
{
	return beacon_interval != 0 && !(capability & 0x10) ? 0 : 8;
}

/* The event's data; its size, or 0 when there is no room or no signal. */
static inline size_t
b2l_wifi_signal_fill(uint8_t *out, size_t room, const struct b2l_wifi_signal *s)
{
	if (room < B2L_WIFI_SIGNAL_SIZE || !b2l_wifi_signal_possible(s->rssi)) {
		return 0;
	}
	for (size_t i = 0; i < B2L_WIFI_SIGNAL_SIZE; i++) {
		out[i] = 0;
	}
	out[0x00] = 1;
	b2l_wifi_signal_put(out + 0x04, (uint32_t)s->rssi, 4);
	if (b2l_wifi_signal_possible(s->noise) && s->noise < s->rssi) {
		out[0x0b] = 1;
		b2l_wifi_signal_put(out + 0x0c, (uint32_t)(s->rssi - s->noise), 2);
		out[0x0e] = 1;
		b2l_wifi_signal_put(out + 0x10, (uint32_t)s->noise, 2);
	}
	if (b2l_wifi_signal_possible(s->antenna[0]) && b2l_wifi_signal_possible(s->antenna[1])) {
		out[0x08] = 1;                  /* round 175: "Core0-RSSI", "Core1-RSSI", a byte each */
		out[0x09] = (uint8_t)s->antenna[0];
		out[0x0a] = (uint8_t)s->antenna[1];
	}
	b2l_wifi_signal_put(out + 0x64, s->failed, 4);
	b2l_wifi_signal_put(out + 0x6c, s->sent, 4);
	b2l_wifi_signal_put(out + 0x74, s->heard, 4);
	b2l_wifi_signal_put(out + 0x90, s->rate, 4);
	if (s->channel != 0) {          /* round 151: without it wifid keeps its measurements under "Channel:0 Band:Unknown" */
		b2l_wifi_signal_put(out + 0x244, s->channel, 4);
		b2l_wifi_signal_put(out + 0x248, s->channel_flags, 4);
	}
	return B2L_WIFI_SIGNAL_SIZE;
}

/*
 * How good the link is, in the steps XNU has for an interface (IFNET_LQM_THRESH_GOOD, _POOR, _MINIMALLY_VIABLE), or -1:
 * not known. Without it dasd, which decides when work in the background may use the network, counts the Wi-Fi as no
 * network at all: in boot 147 one download of 600 went through (voices, dictionaries, wallpapers, the apps' own).
 * BEFORE is the step it was at: a better one is given 3 dB later than it is taken away, or a phone at the edge would
 * change every minute. The step below, 10, is not a worse signal but an order: XNU closes every connection of the
 * interface. It is never given.
 */
static inline int
b2l_wifi_signal_quality(int32_t dbm, int before)
{
	if (!b2l_wifi_signal_possible(dbm)) {
		return -1;
	}
	if (dbm >= -72 + (before >= 0 && before < 100 ? 3 : 0)) {
		return 100;
	}
	return dbm >= -82 + (before >= 0 && before < 50 ? 3 : 0) ? 50 : 20;
}

#endif
