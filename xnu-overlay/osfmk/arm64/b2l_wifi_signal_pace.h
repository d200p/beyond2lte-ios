/*
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * S10 port, round 144: when the chip is asked how strongly the network joined is heard, and when iOS is told
 * (b2l_wifi_diag.c; bsd/net/b2l_wifi_signal.h has why, and the record iOS reads).
 *
 * Asking costs a turn of the chip's control ring, so it is done every 10 s while nothing moves, every 25 s while
 * something does. iOS is told when the signal has moved by 3 dB, or after 25 s: with every record it looks at the frames
 * received since the one before, and a run of records with next to none (ten or fewer) while an app wants its data at
 * once makes it take the link for stuck, so not oftener.
 *
 * Round 175: with the display off too, every 200 s. Until then it was not asked at all then, and symptomsd, which wants a
 * word within a minute of asking for them and then at least one every five minutes (-[WiFiShim _checkForLQMAsystole],
 * 24B156), took the reports for dead ("Wi-Fi LQM Asystole!", 49 times in boot 189): it left and joined them again once a
 * minute all the time the display was off, and when wifid took the leaving after the joining it had none with the
 * display on either. The chip is not woken for it: it sleeps a minute at most (b2l_wifi_sleep.h), and is asked at the
 * first look after one of those, which leaves 40 s to spare.
 *
 * Nothing but C's own types: tests/test_wifi_signal.py compiles this file as it is.
 */
#ifndef B2L_WIFI_SIGNAL_PACE_H
#define B2L_WIFI_SIGNAL_PACE_H

#include <stdint.h>

/* A signal or a noise a receiver can have, in dBm. The chip says 0 for "none". */
static inline int
b2l_wifi_signal_real(int32_t dbm)
{
	return dbm < 0 && dbm >= -110;
}

/* When to ask the chip and when to tell iOS. Times in milliseconds of a clock that goes round. */
#define B2L_WIFI_SIGNAL_REST_MS         10000u  /* asked: nothing moves, */
#define B2L_WIFI_SIGNAL_LIVELY_MS       25000u  /* something does, */
#define B2L_WIFI_SIGNAL_DARK_MS         200000u /* the display is off */
#define B2L_WIFI_SIGNAL_TOLD_MS         25000u  /* told although it is as before */

struct b2l_wifi_signal_pace {
	uint32_t asked, told;
	int32_t rssi;                   /* as last told */
	uint8_t begun, any;
};

static inline int
b2l_wifi_signal_due(struct b2l_wifi_signal_pace *p, uint32_t now, int lively, int dark)
{
	if (!p->begun) {
		p->begun = 1;           /* the first time 5 s after the link's start: until then iOS has the scan's */
		p->asked = now - 5000u;
	}
	if (now - p->asked < (dark && p->any ? B2L_WIFI_SIGNAL_DARK_MS : lively ? B2L_WIFI_SIGNAL_LIVELY_MS : B2L_WIFI_SIGNAL_REST_MS)) {
		return 0;
	}
	p->asked = now;
	return 1;
}

static inline int
b2l_wifi_signal_tell(struct b2l_wifi_signal_pace *p, uint32_t now, int32_t rssi)
{
	const int32_t moved = rssi > p->rssi ? rssi - p->rssi : p->rssi - rssi;
	if (!b2l_wifi_signal_real(rssi) || (p->any && moved < 3 && now - p->told < B2L_WIFI_SIGNAL_TOLD_MS)) {
		return 0;
	}
	p->any = 1;
	p->rssi = rssi;
	p->told = now;
	return 1;
}

#endif
