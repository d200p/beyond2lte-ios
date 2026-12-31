/* SPDX-License-Identifier: BSD-2-Clause
 * AppleCLCD's part of the panel without power (round 171; b2l_panel_power.h says what and why). Included by
 * B2LFramebuffer.cpp, and as it is by tests/test_panel_power.py. Everything here with fPanelLock held and the frames held.
 */
extern "C" void b2l_pins_rmw(volatile uint32_t *reg, uint32_t mask, uint32_t value);   /* bsd/dev/b2l_shub.c */
extern "C" void b2l_pins_low(volatile uint32_t *bank, unsigned pin);
extern "C" vm_offset_t ml_io_map(vm_offset_t, vm_size_t);

#define B2L_PP_WIRES_PA         0x15c30140ull   /* GPM10, and GPM11 0x20 above: a pin each */
#define B2L_PP_RESET_PA         0x15850060ull   /* GPA3; the panel's reset is its pin 4 */
#define B2L_PP_RESET_PIN        4u
#define B2L_PP_PLL_PA           0x19161000ull
#define B2L_PP_PIN_LEVEL        1u              /* a bank's words: 0 the pins' functions, 1 their levels */

static void
panelPowerWire(void *owner, unsigned which, bool free)
{
	AppleCLCD *const fb = (AppleCLCD *)owner;

	if (free) {
		b2l_pins_rmw(fb->fPowerWire[which], 0xfu, 0);
	} else {
		b2l_pins_low(fb->fPowerWire[which], 0);
	}
}

static bool
panelPowerHigh(void *owner, unsigned which)
{
	return (((AppleCLCD *)owner)->fPowerWire[which][B2L_PP_PIN_LEVEL] & 1u) != 0;
}

static void
panelPowerBus(void *owner, bool ours)
{
	AppleCLCD *const fb = (AppleCLCD *)owner;

	for (unsigned i = 0; i < 2; i++) {
		b2l_pins_rmw(fb->fPowerWire[i], 0xfu, ours ? 0 : fb->fPowerWireWas[i]);
	}
}

static uint32_t
panelPowerRead(void *owner, bool pll, uint32_t at)
{
	AppleCLCD *const fb = (AppleCLCD *)owner;

	return (pll ? fb->fPowerPll : fb->fDsim)[at / 4];
}

static void
panelPowerWrite(void *owner, bool pll, uint32_t at, uint32_t value)
{
	AppleCLCD *const fb = (AppleCLCD *)owner;

	(pll ? fb->fPowerPll : fb->fDsim)[at / 4] = value;
	__asm__ volatile("dsb sy" ::: "memory");
}

static void
panelPowerReset(void *owner, bool up)
{
	b2l_pins_rmw(((AppleCLCD *)owner)->fPowerReset + B2L_PP_PIN_LEVEL, 1u << B2L_PP_RESET_PIN, up ? 1u << B2L_PP_RESET_PIN : 0);
}

static void
panelPowerWait(void *owner __unused, uint32_t us)
{
	if (us >= 1000) {
		IOSleep((us + 999) / 1000);
	} else {
		IODelay(us);
	}
}

static bool
panelPowerSend(void *owner, const uint8_t *bytes, uint32_t n)
{
	return ((AppleCLCD *)owner)->dcsWrite(bytes, n);
}

static uint32_t
panelPowerAsk(void *owner, uint8_t reg, uint8_t *bytes, uint32_t n)
{
	unsigned got = 0;
	uint32_t intsrc = 0, report = 0;

	return ((AppleCLCD *)owner)->dsimRead(reg, bytes, n, &got, &intsrc, &report) && report == 0 ? got : 0;
}

#define B2L_PP_IO(owner)        { owner, panelPowerWire, panelPowerHigh, panelPowerBus, panelPowerRead, panelPowerWrite, panelPowerReset, \
				  panelPowerWait, panelPowerSend, panelPowerAsk }

static volatile uint32_t *
panelPowerPlace(uint64_t at)
{
	const uint64_t page = at & ~0x3fffull;
	const vm_offset_t va = ml_io_map((vm_offset_t)page, 0x4000);

	return va != 0 ? (volatile uint32_t *)(va + (vm_offset_t)(at - page)) : NULL;
}

/* The registers it takes, mapped once; false: they are not as they are known. */
bool
AppleCLCD::powerMap(void)
{
	if (fPowerPll != NULL) {
		return true;
	}
	volatile uint32_t *const wires = panelPowerPlace(B2L_PP_WIRES_PA), *const reset = panelPowerPlace(B2L_PP_RESET_PA);
	volatile uint32_t *const pll = panelPowerPlace(B2L_PP_PLL_PA);

	if (wires == NULL || reset == NULL || pll == NULL) {
		return false;
	}
	fPowerWire[0] = wires;
	fPowerWire[1] = wires + 0x20 / 4;
	fPowerWireWas[0] = wires[0] & 0xfu;
	fPowerWireWas[1] = wires[0x20 / 4] & 0xfu;
	fPowerReset = reset;
	/* the reset an output, and up; the clock source running and locked */
	if ((reset[0] >> (4 * B2L_PP_RESET_PIN) & 0xfu) != 1 || (reset[B2L_PP_PIN_LEVEL] >> B2L_PP_RESET_PIN & 1u) == 0 ||
	    (pll[B2L_PP_PLL_CONTROL / 4] & B2L_PP_PLL_ON) == 0) {
		fPower.why = "the panel's reset or the link's PLL is not as the boot loader leaves it";
		return false;
	}
	fPowerDeep = (pll[B2L_PP_PLL_STATE / 4] & B2L_PP_PLL_LOCKED) != 0;      /* else its state cannot be told: it stays on */
	fPowerPll = pll;
	return true;
}

/* The panel sleeps: its power goes, if that is in force. */
void
AppleCLCD::powerCut(void)
{
	const struct b2l_pp_io io = B2L_PP_IO(this);

	if ((fPower.answer != B2L_PP_DEEP && fPower.answer != B2L_PP_PLAIN) || !fPanelAsleep || fAonShown || !fHeldForPanel || fPower.cut) {
		return;
	}
	fPower.why = NULL;
	if (!b2l_pp_cut(&fPower, &io, fPower.answer == B2L_PP_DEEP)) {
		powerFailed("off");
	}
}

void
AppleCLCD::powerFailed(const char *when)
{
	if (++fPower.bad >= B2L_PP_FAILURES) {
		fPower.answer = B2L_PP_NEVER;
	}
	b2l_diag_record("B2L PANEL POWER: %s: %s (time %u, failure %u)%s\n", when, fPower.why != NULL ? fPower.why : "the panel does not have its setup",
	    fPower.times, fPower.bad, fPower.answer == B2L_PP_NEVER ? ": IT KEEPS ITS POWER for the rest of the boot" : "");
}

/* After the setup of every wake: what the boot loader had set, given back and read again. */
bool
AppleCLCD::powerGiven(void)
{
	const struct b2l_pp_io io = B2L_PP_IO(this);

	for (unsigned tries = 0; tries < 3; tries++) {
		if (b2l_pp_give(&fPower, &io) && b2l_pp_missing(&fPower, &io) == 0) {
			return true;
		}
	}
	return false;
}

/* Awake, and it says so itself; `whole': with everything the boot loader had set. */
bool
AppleCLCD::powerAnswers(bool whole)
{
	const struct b2l_pp_io io = B2L_PP_IO(this);
	uint8_t mode = 0;

	return panelPowerAsk(this, 0x0a, &mode, 1) == 1 && (mode & 0x10u) != 0 && (!whole || b2l_pp_missing(&fPower, &io) == 0);
}

/* Round 175: a panel that does not come back is brought back, whatever happened to it: its reset and the link first, and from the
 * second time on its power taken away for good before that, the third in the stock kernel's order. True: awake, set up, with all it had. */
bool
AppleCLCD::powerRevived(const char *when)
{
	const struct b2l_pp_io io = B2L_PP_IO(this);
	unsigned tries = 0;
	bool good = false;

	if (!fPower.known || !fPower.kept || fPowerPll == NULL) {
		return false;
	}
	while (!good && tries < 3) {
		fPower.why = NULL;
		good = b2l_pp_revive(&fPower, &io, tries++);
		good = panelSetUp() == B2L_PANEL_ON_PACKETS - 3 && good;
		good = powerGiven() && powerAnswers(true) && good;
	}
	b2l_diag_record("B2L PANEL POWER: %s: the panel did not answer: %s after %u%s%s\n", when, good ? "BROUGHT BACK" : "STILL SILENT", tries,
	    fPower.why != NULL ? ": " : "", fPower.why != NULL ? fPower.why : "");
	return good;
}

/* What else a panel has, 16 bytes of each of the maker's registers: whether anything is lost that nobody gives back. Numbers
 * of registers are said, not what is in them. Read twice in a trial of a new kernel, `before' the first time. */
void
AppleCLCD::powerSurvey(bool before)
{
	static uint8_t had[0x50][16];
	static uint8_t many[0x50];
	char line[160];
	int n = 0;
	unsigned lost = 0, silent = 0;

	line[0] = '\0';
	(void)dcsWrite(kPanelKey2On, sizeof(kPanelKey2On));
	for (unsigned i = 0; i < 0x50 && silent < 4; i++) {
		const uint8_t reg = (uint8_t)(0xb0 + i);
		uint8_t now[16] = { 0 };
		unsigned got = 0;
		uint32_t intsrc = 0, report = 0;

		/* the addresses' own register, the keys, the display's memory check, the error flags and counters */
		if (reg == 0xb0 || reg == 0xaf || reg == 0xcd || reg == 0xea || reg == 0xeb || reg == 0xec || reg == 0xee || reg == 0xf0 || reg == 0xf1 ||
		    reg == 0xf7 || reg == 0xfb || reg == 0xfc) {
			continue;
		}
		if (!dsimRead(reg, now, sizeof(now), &got, &intsrc, &report) || report != 0) {
			silent++;
			got = 0;
		}
		if (before) {
			memcpy(had[i], now, sizeof(now));
			many[i] = (uint8_t)got;
		} else if (got != 0 && many[i] == got && memcmp(had[i], now, got) != 0) {
			lost++;
			if (n < (int)sizeof(line) - 8) {
				n += snprintf(line + n, sizeof(line) - n, " %02x", reg);
			}
		}
	}
	(void)dcsWrite(kPanelKey2Off, sizeof(kPanelKey2Off));
	if (!before) {
		b2l_diag_record("B2L PANEL POWER: of the maker's other registers %u read differently after it%s%s\n", lost, line,
		    silent >= 4 ? " (not all answered)" : "");
	}
}

/*
 * Tried in the dark, `first': by a kernel that never did. The display may be wanted meanwhile: it waits for fPanelLock, and the
 * trial ends at its next step, with the panel powered and asleep, as the wake expects it. 1: in force; 0: it is not to be; -1: not
 * now (the display is on, or shows the time).
 */
int
AppleCLCD::powerTrial(bool first)
{
	const struct b2l_pp_io io = B2L_PP_IO(this);
	const char *end = NULL;
	bool now = false;
	uint32_t lost = 0, left = 0;

	IOLockLock(fPanelLock);
	if (fPower.answer == B2L_PP_NOT_TRIED && fBlanked && fPanelAsleep && !fAonShown && fPanelInit && fPanelSleep && fHoldFrames && fHeldForPanel &&
	    fAorWanted != 0 && __atomic_load_n(&fBlankWanted, __ATOMIC_ACQUIRE) == 1) {
		now = true;
		fPower.why = NULL;
		if (!powerMap() || !b2l_pp_find(&fPower, &io)) {
			end = fPower.why != NULL ? fPower.why : "its registers cannot be mapped";
		}
		if (end == NULL) {              /* awake, but dark: what it has is read from a panel that works */
			(void)panelOn();
			(void)aorPackets(fAorWanted);           /* (a fade's last step may have come when it slept already) */
			if (!b2l_pp_keep(&fPower, &io, fAorWanted)) {
				end = fPower.why;
			} else if (first) {
				powerSurvey(true);
			}
			(void)panelOff();
			IOSleep(120);
		}
		/* The least first: the link alone, the power, the power and the link's PLL. What was good before a step that is not stays good,
		 * once the panel is back. */
		static const char *const steps[] = { "the link down and up", "without its power", "and the link's PLL off too" };
		uint8_t good_for = B2L_PP_NOT_TRIED;
		for (unsigned step = 0; end == NULL && step < (fPowerDeep ? 3u : 2u); step++) {
			if (__atomic_load_n(&fBlankWanted, __ATOMIC_ACQUIRE) != 1) {
				now = good_for != B2L_PP_NOT_TRIED;     /* else another time */
				break;
			}
			fPower.why = NULL;
			bool good = step == 0 ? b2l_pp_link_trial(&fPower, &io) : b2l_pp_cut(&fPower, &io, step == 2);
			if (good && step != 0) {
				for (unsigned i = 0; i < B2L_PP_CUT_US / 50000 && __atomic_load_n(&fBlankWanted, __ATOMIC_ACQUIRE) == 1; i++) {
					IOSleep(50);
				}
			}
			if (fPower.cut) {
				good = b2l_pp_back(&fPower, &io) && good;
			}
			const char *const why = fPower.why;
			good = panelSetUp() == B2L_PANEL_ON_PACKETS - 3 && good;
			lost = b2l_pp_missing(&fPower, &io);
			const uint32_t gone = fPower.gone;
			good = powerGiven() && good;            /* after the first step too: the panel's sleep alone costs it two of them */
			left = b2l_pp_missing(&fPower, &io);
			good = left == 0 && powerAnswers(false) && good;
			if (good && first && step != 0) {
				powerSurvey(false);
			}
			b2l_diag_record("B2L PANEL POWER: tried, %s: %s; %u of its %u bytes were gone (registers %#x), %u are missing now%s%s\n", steps[step],
			    good ? "it comes back as it was" : "IT DOES NOT COME BACK AS IT WAS", lost, B2L_PP_KEPT, gone, left, why != NULL ? ": " : "",
			    why != NULL ? why : "");
			if (!good && !powerAnswers(true) && !powerRevived("the trial")) {
				good_for = B2L_PP_NOT_TRIED;            /* nothing more is asked of it */
				end = "it does not come back as it was, nor when it is started anew";
			}
			(void)panelOff();
			IOSleep(120);
			if (!good) {
				break;
			}
			good_for = step == 2 ? B2L_PP_DEEP : step == 1 ? B2L_PP_PLAIN : B2L_PP_NOT_TRIED;
		}
		if (now) {
			fPower.answer = good_for;
		}
		if (now && fPower.answer == B2L_PP_NOT_TRIED) {
			fPower.answer = B2L_PP_NEVER;
			end = end != NULL ? end : "it does not come back as it was";
		}
		if (__atomic_load_n(&fBlankWanted, __ATOMIC_ACQUIRE) == 1) {
			powerCut();
		}
	}
	const uint8_t answer = fPower.answer;
	IOLockUnlock(fPanelLock);
	if (end != NULL) {
		b2l_diag_record("B2L PANEL POWER: it keeps its power, as before: %s (register %#x gave %u bytes)\n", end,
		    fPower.unread >> 16, fPower.unread & 0xffffu);
	}
	return answer == B2L_PP_NOT_TRIED ? -1 : answer != B2L_PP_NEVER;
}
