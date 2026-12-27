// SPDX-License-Identifier: BSD-2-Clause
/*
 * Round 167: from which inner resistance on the battery no longer gives the phone its peak.
 *
 * Settings said "this iPhone cannot determine" below the battery's peak performance. powerd (24B156) works that out: it holds
 * the cell's resistance (`WeightedRa`, which the kernel takes from the fuel gauge) against a limit, and takes the limit from the
 * state of the notification below; on an iPhone the peak power manager says it, a chip this phone does not have. With the limit
 * at 0 powerd's answer is "cannot be determined" (its service flag 0x2000000, state 5).
 *
 * The limit here is this phone's: with every processor at the highest frequency this port uses and the display bright, it draws
 * about 10 W, 2.7 A at the 3.65 V of a cell with a tenth of its charge; the cell must stay above 3.3 V then, a tenth of a volt
 * more than where the stock phone calls it empty. 0.35 V at 2.7 A are 130 thousandths of an ohm.
 *
 * Names below com.apple.system belong to root (notify.conf): locationd says it, the one root program with a library of ours, and
 * backboardd tries as well. Both live as long as the phone runs, and the state with their registration.
 */
#ifndef B2L_PEAK_H
#define B2L_PEAK_H
#include <notify.h>
#include <stdint.h>

#define B2L_PEAK_NAME           "com.apple.system.batteryHealth.p0Threshold"
#define B2L_PEAK_MILLIOHMS      130             /* the first pack's in the low half; there is no second */

/* 0: said (the registration is kept: the state goes with it) */
static inline uint32_t
b2l_peak_say(void)
{
	int token;
	uint32_t status = notify_register_check(B2L_PEAK_NAME, &token);

	if (status == NOTIFY_STATUS_OK) {
		status = notify_set_state(token, B2L_PEAK_MILLIOHMS);
	}
	return status == NOTIFY_STATUS_OK ? notify_post(B2L_PEAK_NAME) : status;
}
#endif
