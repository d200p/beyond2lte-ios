/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * S10 port, Wi-Fi, round 134: the channels and the time of a scan iOS asks for, as the BCM4375's firmware takes
 * them.
 *
 * Boot 134, the fourth try with a car. For CarPlay iOS asks for one channel, 40 ms on it: the car has told it,
 * over Bluetooth, where its network is. The Apple80211 side has passed the channels and the time on since round
 * 111, and the station side dropped them: every scan was one of every channel, about 2.4 s. (That scan also
 * waited 23 s for its turn, which is the other half of this round: b2l_wifi_sta.c.)
 *
 * The firmware's scan request ends with a list of channels, each a "chanspec" (sixteen bits: the channel, 20 MHz
 * wide, and the band), after a count; no count means every channel. Its times are in ms for each channel, all
 * ones for "your own".
 *
 * Decided here, so that it can be run on a host:
 *   - a list is given only when every channel iOS names is one this radio has, and there are no more than
 *     B2L_SCAN_PLAN_MOST of them once doubles are left out; anything else is a scan of every channel, as before;
 *   - the time: iOS's own, but no less than 80 ms (one channel is cheap, and a probe's answer that comes late is
 *     a network not found: CarPlay does not ask twice) and no more than 200; 0 is the firmware's own;
 *   - a list is believed once a scan with a list has heard a network. Until then a scan with a list that hears
 *     nothing is done once more on every channel, B2L_SCAN_AGAIN_MOST times in a boot. (Round 149: it was without an
 *     end, for want of a phone's word on what the firmware makes of a list. Ten boots have given it since: a list
 *     takes the time of its channels and hears who is on them. Boot 157, out of doors with nobody to hear, did its
 *     first 24 scans twice.)
 *
 * Round 149, the scan that is none. Before each step of an auto-join iOS asks what is already known ("cache only"):
 * the request's type is 3, and the public headers of Apple80211 say of it that results heard before will do. This
 * port made a scan of every channel named, 24 of them, 2.6 s: 295 times in the 3 h 48 min of boot 157, every one of
 * the 295, 803 s of radio; an auto-join out of doors was 7 s of which 5.2 were those, and in the car (boot 158) 11 of
 * 11. iOS reads the moment each network was heard (b2l_scan_result_time.h) and drops what is too old for it, and it
 * makes its real scan next, so what is known is the whole answer. Two cases stay scans:
 *   - nothing has been scanned since the radio came on: there is nothing known to give;
 *   - every channel is asked for (a list to show, not a step of an auto-join: those name 24 at most) and the last
 *     scan ended more than B2L_SCAN_KNOWN_MS ago.
 *
 * Header-only, nothing logged, no state. tests/test_wifi_scan_plan.py.
 */
#ifndef B2L_WIFI_SCAN_PLAN_H
#define B2L_WIFI_SCAN_PLAN_H

#define B2L_SCAN_PLAN_MOST      32u
#define B2L_SCAN_AGAIN_MOST     3u
#define B2L_SCAN_KNOWN_MS       20000u          /* what iOS itself calls recent: it allows 5, 10 or 20 s */
#define B2L_SCAN_TYPE_KNOWN     3u              /* a request's type: results heard before will do */

/* A frequency in MHz as the chanspec of that channel, 20 MHz wide. 0: no channel of this radio's. */
static inline unsigned
b2l_wifi_scan_chanspec(unsigned mhz)
{
	unsigned channel;

	if (mhz >= 2412 && mhz <= 2472 && (mhz - 2407) % 5 == 0) {
		channel = (mhz - 2407) / 5;
	} else if (mhz == 2484) {
		channel = 14;
	} else if (mhz >= 5180 && mhz <= 5825 && mhz % 5 == 0) {
		channel = (mhz - 5000) / 5;
	} else {
		return 0;
	}
	/* bits 11 to 13: the width (2: 20 MHz); bits 14 and 15: the band (3: 5 GHz, 0: 2.4 GHz) */
	return channel | 0x1000u | (channel > 14 ? 0xc000u : 0u);
}

/*
 * The list for the firmware out of the frequencies iOS named: how many chanspecs were written (most: the room).
 * 0: no list, every channel.
 */
static inline unsigned
b2l_wifi_scan_plan(const uint16_t *mhz, unsigned count, uint16_t *chanspecs, unsigned most)
{
	unsigned n = 0;

	for (unsigned i = 0; i < count; i++) {
		const unsigned chanspec = b2l_wifi_scan_chanspec(mhz[i]);
		unsigned k = 0;

		if (chanspec == 0) {
			return 0;
		}
		while (k < n && chanspecs[k] != chanspec) {
			k++;
		}
		if (k < n) {
			continue;               /* named twice */
		}
		if (n == most || n == B2L_SCAN_PLAN_MOST) {
			return 0;
		}
		chanspecs[n++] = (uint16_t)chanspec;
	}
	return n;
}

/* The time on each channel of a list, in ms; 0: the firmware's own. */
static inline unsigned
b2l_wifi_scan_dwell(unsigned asked_ms)
{
	return asked_ms == 0 ? 0 : asked_ms < 80 ? 80 : asked_ms > 200 ? 200 : asked_ms;
}

/* The bytes a list of that many chanspecs adds to the request: whole words. */
static inline unsigned
b2l_wifi_scan_plan_bytes(unsigned chanspecs)
{
	return (2 * chanspecs + 3) & ~3u;
}

/*
 * After a scan with a list: 1 when it is to be done once more on every channel. believed: a scan with a list has
 * heard a network before, in this boot; so_far: how many were done once more for this in this boot.
 */
static inline int
b2l_wifi_scan_plan_again(unsigned chanspecs, unsigned networks_heard, int believed, unsigned so_far)
{
	return chanspecs != 0 && networks_heard == 0 && !believed && so_far < B2L_SCAN_AGAIN_MOST;
}

/*
 * 1: a request that what was heard before answers, without the radio. named: the channels it names (0: every one);
 * all: how many the radio has; ended_ns: when the last scan ended (0: none since the radio came on).
 */
static inline int
b2l_wifi_scan_known(int known_will_do, unsigned named, unsigned all, uint64_t now_ns, uint64_t ended_ns)
{
	if (!known_will_do || ended_ns == 0) {
		return 0;
	}
	if (named != 0 && named < all) {
		return 1;
	}
	return now_ns < ended_ns || now_ns - ended_ns <= B2L_SCAN_KNOWN_MS * 1000000ull;
}

#endif /* B2L_WIFI_SCAN_PLAN_H */
