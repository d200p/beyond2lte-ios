/* SPDX-License-Identifier: BSD-2-Clause
 * AppleCLCD's part of the time on a display that is off (round 167; b2l_always_on.h says what and why). Included by
 * B2LFramebuffer.cpp, and as it is by tests/test_always_on.py. For iOS the display stays off: b2l_fb_display_is_off() says so,
 * its frames go to the shadow, and every measure of the dark goes on.
 */

/* Both with the frames held. */
unsigned
AppleCLCD::alwaysOnEnter(unsigned level)
{
	unsigned sent = 0;
	sent += B2L_DCS(kPanelKey2On);
	sent += B2L_DCS(b2l_aon_aor);
	sent += B2L_DCS(b2l_aon_update);
	sent += B2L_DCS(kPanelKey2Off);
	IOSleep(17);                            /* one refresh, as Samsung's has it */
	sent += B2L_DCS(kPanelKey2On);
	sent += B2L_DCS(b2l_aon_nit[level]);
	sent += B2L_DCS(b2l_aon_mode[level]);
	sent += B2L_DCS(b2l_aon_avc_off);
	sent += B2L_DCS(b2l_aon_update);
	sent += B2L_DCS(kPanelKey2Off);
	return sent;            /* 10 */
}

unsigned
AppleCLCD::alwaysOnLeave(void)
{
	unsigned sent = 0;
	sent += B2L_DCS(kPanelKey2On);
	sent += B2L_DCS(b2l_aon_nit_off);
	sent += B2L_DCS(b2l_aon_avc_on);
	sent += B2L_DCS(b2l_aon_mode_off);
	sent += B2L_DCS(kPanelKey2Off);
	return sent;            /* 5 */
}

/* The rows of the last picture black, the new ones drawn. The panel reads whole rows: whole rows are written. */
void
AppleCLCD::alwaysOnDraw(const uint8_t *grey, uint32_t rows, uint32_t top)
{
	const uint32_t black = b2l_aon_pixel(0), first = fAonRows != 0 && fAonTop < top ? fAonTop : top;
	uint32_t last = top + rows;

	if (fAonRows != 0 && fAonTop + fAonRows > last) last = fAonTop + fAonRows;
	/* the first of this dark: the whole panel is really black, not the sleep's paint */
	for (uint32_t y = fAonShown ? first : 0; y < (fAonShown ? last : fOutHeight); y++) {
		volatile uint64_t *row = (volatile uint64_t *)(fPixels + (uintptr_t)y * fRowBytes);
		const uint8_t *from = y >= top && y - top < rows ? grey + (size_t)(y - top) * B2L_AON_WIDTH : NULL;
		for (uint32_t x = 0; x < fRowBytes / 8; x++) {
			const bool in = from != NULL && 2 * x + 1 < B2L_AON_WIDTH;
			row[x] = in ? (uint64_t)b2l_aon_pixel(from[2 * x + 1]) << 32 | b2l_aon_pixel(from[2 * x]) : (uint64_t)black << 32 | black;
		}
	}
	__asm__ volatile("dsb sy":::"memory");
	fAonTop = top;
	fAonRows = rows;
}

/* The frames go for as long as the panel needs to have the picture, three of its refreshes, and are held again. */
void
AppleCLCD::alwaysOnSend(void)
{
	(void)holdFrames(false);
	IOSleep(110);
	(void)holdFrames(true);
}

/* Round 171, a wake: the light comes after the first picture, as the stock kernel has it: a panel that was without its power has
 * nothing sensible in its memory. Two of its refreshes, then the frames are held once more for the order. */
bool
AppleCLCD::firstLight(void)
{
	(void)holdFrames(false);
	IOSleep(36);
	(void)holdFrames(true);
	panelRested(50);
	for (unsigned attempt = 0; attempt < 3; attempt++) {
		if (panelLit() == 3) {
			return true;
		}
		IOSleep(20);
	}
	return false;
}

/* A picture (rows of B2L_AON_WIDTH bytes) or, with none, dark again. False: not now. fPanelLock is held. Not while the panel
 * still has the boot loader's level (fAorWanted 0): the low power mode writes over it, and nobody could put it back. */
bool
AppleCLCD::alwaysOnShow(const uint8_t *grey, uint32_t rows, uint32_t top, unsigned level)
{
	if (!fBlanked || __atomic_load_n(&fBlankWanted, __ATOMIC_ACQUIRE) != 1 || fAonFailures >= B2L_AON_FAILURES ||
	    !fPanelInit || !fPanelSleep || !fHoldFrames || fAorWanted == 0 || fOutWidth != B2L_AON_WIDTH ||
	    (!fAonShown && (!fPanelAsleep || rows == 0))) {
		return false;
	}
	b2l_mif_for_display(2);
	alwaysOnDraw(grey, rows, top);
	if (rows == 0) {
		alwaysOnSend();
		alwaysOnDark();
		b2l_mif_for_display(0);
		return true;
	}
	if (!fAonShown) {
		const unsigned on = panelOn();
		panelRested(124);                       /* the stock driver's, before this mode */
		const unsigned low = alwaysOnEnter(level);

		fPanelAsleep = false;
		fAonShown = true;
		if (on != B2L_PANEL_ON_PACKETS - 3 || low != B2L_AON_ENTER_PACKETS) {
			fAonFailures++;
			b2l_diag_record("B2L ALWAYS ON: the panel took %u of %u and %u of %u packets: dark again\n", on, B2L_PANEL_ON_PACKETS - 3, low,
			    B2L_AON_ENTER_PACKETS);
			alwaysOnDark();
			b2l_mif_for_display(0);
			return false;
		}
		if (__atomic_load_n(&fBlankWanted, __ATOMIC_ACQUIRE) != 1) {
			(void)panelLit();       /* somebody wants the display meanwhile: alwaysOnWake() does the rest */
			return false;
		}
		alwaysOnSend();
		(void)panelLit();
		fAonTimes++;
		if (fAonTimes <= 4) {
			b2l_diag_record("B2L ALWAYS ON: the time is shown in the panel's low power mode, level %u of 0 to 3 (time %u)\n", level, fAonTimes);
		}
	} else {
		alwaysOnSend();
	}
	fAonPictures++;
	b2l_mif_for_display(0);
	return true;
}

/* Out of the low power mode, off and asleep, as the display's off leaves it. The frames are held. */
void
AppleCLCD::alwaysOnDark(void)
{
	(void)alwaysOnLeave();
	(void)panelOff();
	IOSleep(120);
	fPanelAsleep = true;
	fAonShown = false;
	fAonRows = 0;
	powerCut();                             /* round 171 */
}

/* The display comes on again: the panel is awake and has its setup, so it is the low power mode alone that ends. The memory
 * keeps the time where the lock screen will have it, until iOS's first frame. False: the long way, from its sleep. */
bool
AppleCLCD::alwaysOnWake(void)
{
	if (!fAonShown) {
		return false;
	}
	const bool well = alwaysOnLeave() == B2L_AON_LEAVE_PACKETS;

	fAonShown = false;
	fAonRows = 0;
	if (!well) {
		fAonFailures++;
		b2l_diag_record("B2L ALWAYS ON: the panel did not leave its low power mode: off and on again\n");
		(void)panelOff();
		IOSleep(120);
		fPanelAsleep = true;
	}
	return well;
}
