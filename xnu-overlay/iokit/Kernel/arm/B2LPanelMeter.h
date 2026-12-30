/* SPDX-License-Identifier: BSD-2-Clause
 * AppleCLCD's part of the meter in the panel's supply chip (round 171). Included by B2LFramebuffer.cpp after B2LPanelPower.h.
 */
#include "b2l_panel_meter.h"

static bool
panelMeterOne(void *owner, uint8_t reg, uint8_t *value, bool put)
{
	const struct b2l_pp_io io = B2L_PP_IO(owner);

	return b2l_pp_supply(&io, reg, value, put) || b2l_pp_supply(&io, reg, value, put);
}

/*
 * What the panel's eight supplies draw, in microwatts (b2l_panel_meter.h), and the chip's faults. The first call starts the meter, and
 * its numbers stand some 20 s later. 1: read; 0: not yet, or its supplies are off now; -1: not to be had. Some 40 questions of a tenth
 * of a millisecond, by hand on two wires: from a thread that may take its time.
 */
extern "C" int b2l_fb_panel_meter(uint32_t uw[8], uint8_t *faults);
int
b2l_fb_panel_meter(uint32_t uw[8], uint8_t *faults)
{
	static bool started;
	static unsigned missed;
	AppleCLCD *const fb = gB2LCLCD;
	int answer = 0;

	if (fb == NULL || fb->fPanelLock == NULL || missed >= 5) {
		return -1;
	}
	const struct b2l_pp_io io = B2L_PP_IO(fb);
	const struct b2l_pm_io meter = { fb, panelMeterOne, panelPowerWait };

	IOLockLock(fb->fPanelLock);
	if (!fb->fPower.cut) {
		*faults = 0;
		if (!fb->powerMap() || !b2l_pp_find(&fb->fPower, &io)) {
			answer = -1;
		} else if (!started) {
			started = b2l_pm_start(&meter);
			answer = started ? 0 : -1;
		} else {
			answer = b2l_pm_read(&meter, uw);
			(void)panelMeterOne(fb, B2L_PM_FAULTS, faults, false);
			*faults &= B2L_PM_FAULT_BITS;
		}
		missed = answer < 0 ? missed + 1 : 0;
	}
	IOLockUnlock(fb->fPanelLock);
	return answer;
}
