/*
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * S10 port, round 144: when the chip is asked how strongly the network joined is heard, and when iOS is told
 * (b2l_wifi_diag.c; bsd/net/b2l_wifi_signal.h has why, and the record iOS reads).
 *
 * Asking costs a turn of the chip's control ring, so it is done every 10 s while nothing moves, every 30 s while
 * something does, and not at all with the display off. iOS is told when the signal has moved by 3 dB, or once a
 * minute: with every record it looks at the frames received since the one before, and a run of records with next to
 * none (ten or fewer) while an app wants its data at once makes it take the link for stuck.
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
	if (dark || now - p->asked < (lively ? 30000u : 10000u)) {
		return 0;
	}
	p->asked = now;
	return 1;
}

static inline int
b2l_wifi_signal_tell(struct b2l_wifi_signal_pace *p, uint32_t now, int32_t rssi)
{
	const int32_t moved = rssi > p->rssi ? rssi - p->rssi : p->rssi - rssi;
	if (!b2l_wifi_signal_real(rssi) || (p->any && moved < 3 && now - p->told < 60000u)) {
		return 0;
	}
	p->any = 1;
	p->rssi = rssi;
	p->told = now;
	return 1;
}

#endif
