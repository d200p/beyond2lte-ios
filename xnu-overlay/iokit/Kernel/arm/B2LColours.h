/* SPDX-License-Identifier: BSD-2-Clause
 * AppleCLCD's part of the colours (b2l_colours.h, round 171): what iOS asks for, and when the controller gets it. Included by
 * B2LFramebuffer.cpp. b2l_colours=0: refused, as before round 171.
 */

static uint32_t
coloursGet(void *owner, bool channel, uint32_t at)
{
	AppleCLCD *const fb = (AppleCLCD *)owner;

	return (channel ? fb->fCmChannel : fb->fCm)[at / 4];
}

static void
coloursPut(void *owner, bool channel, uint32_t at, uint32_t value)
{
	AppleCLCD *const fb = (AppleCLCD *)owner;

	(channel ? fb->fCmChannel : fb->fCm)[at / 4] = value;
}

/* The block as iOS wants it, from the panel's next refresh on. Nothing is mapped nor read before somebody wants a colour changed. fRingLock
 * is held. False: it cannot be had. */
bool
AppleCLCD::coloursApply(void)
{
	if (fColoursOff || fDecon == NULL) {
		return false;
	}
	if (fCm == NULL) {
		if (!fColours.has_light && !fColours.has_need) {
			return true;
		}
		static const uint64_t at[2] = { B2L_CM_BASE, B2L_CM_CHANNEL_BASE };
		volatile uint32_t *seen[2] = { NULL, NULL };
		for (unsigned i = 0; i < 2; i++) {
			IOMemoryDescriptor *regs = IOMemoryDescriptor::withPhysicalAddress(at[i], 0x1000, kIODirectionInOut);
			IOMemoryMap *const map = regs != NULL ? regs->map(kIOMapInhibitCache) : NULL;      /* (kept) */
			OSSafeReleaseNULL(regs);
			seen[i] = map != NULL ? (volatile uint32_t *)map->getVirtualAddress() : NULL;
		}
		if (seen[0] == NULL || seen[1] == NULL) {
			fColoursOff = true;
			return false;
		}
		fCmChannel = seen[1];
		fCm = seen[0];
	}
	if (fPanelAsleep) {
		return true;            /* at the wake */
	}
	const struct b2l_cm_io io = { this, coloursGet, coloursPut };
	const int put = b2l_colours_put(&fColours, &io);
	if (put < 0) {
		fColoursOff = true;
		b2l_diag_record("B2L COLOURS: the controller's block does not take its tables: the picture stays as it comes\n");
		return false;
	}
	if (put > 0) {
		__asm__ volatile("dsb sy":::"memory");
		fDecon[B2L_DECON_UPDATE / 4] = B2L_DECON_UPDATE_ALL;
		__asm__ volatile("dsb sy":::"memory");
		stillTouch();
	}
	return true;
}

/* `need': the accessibility settings' (method 69), else the light's (method 55). */
IOReturn
AppleCLCD::coloursSet(bool need, const int64_t m[9])
{
	static unsigned said;

	if (!b2l_colour_sane(m)) {
		return kIOReturnBadArgument;
	}
	const bool same = b2l_colour_same(m);
	IOLockLock(fRingLock);
	memcpy(need ? fColours.need : fColours.light, m, B2L_COLOUR_BYTES);
	bool *const has = need ? &fColours.has_need : &fColours.has_light;
	const bool changes = *has == same;
	*has = !same;
	const bool done = coloursApply();
	IOLockUnlock(fRingLock);
	if (changes && said < 12) {
		int t[9];
		said++;
		for (unsigned i = 0; i < 9; i++) {
			t[i] = (int)(m[i] / (B2L_COLOUR_ONE / 1024) * 1000 / 1024);
		}
		b2l_diag_record("B2L COLOURS: %s %s (thousandths, a row for red, green, blue: %d %d %d / %d %d %d / %d %d %d): %s\n",
		    need ? "accessibility" : "the light's colour", same ? "as it comes" : "changed", t[0], t[1], t[2], t[3], t[4], t[5], t[6], t[7],
		    t[8], done ? "done" : "NOT to be had");
	}
	return done ? kIOReturnSuccess : kIOReturnUnsupported;
}
