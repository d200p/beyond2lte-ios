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
	b2l_wifi_signal_put(out + 0x64, s->failed, 4);
	b2l_wifi_signal_put(out + 0x6c, s->sent, 4);
	b2l_wifi_signal_put(out + 0x74, s->heard, 4);
	b2l_wifi_signal_put(out + 0x90, s->rate, 4);
	return B2L_WIFI_SIGNAL_SIZE;
}

#endif
