/* SPDX-License-Identifier: BSD-2-Clause
 * Raise to wake on tests/ssp/driver_test.c's made-up hub (tests/test_raise.py): SpringBoard's switch, the display, and somebody
 * who raises the phone, in steps between two moments of the hub's thread. */
#define MOTION 36
#define PICKUP 27
static uint64_t raised_at, looks_then;
static unsigned raises;
static bool told(void)                  /* what SpringBoard's thread would read now; it would sleep if not */
{
	uint32_t n = 0;
	const int e = b2l_shub_raise_wait(&n);

	CHECK(e == 0 || e == EINTR, "a read that gives %d", e);
	CHECK(e != 0 || n == raises + 1, "raise %u after %u", n, raises);
	raises += e == 0;
	return e == 0;
}
static bool listens(void) { return PERIOD(MOTION) || PERIOD(PICKUP); }
static void gesture(int s) { gestures |= 1ull << s; raised_at = now; woken_at = 0; }
static void raise_steps(void)
{
	const bool one = SCENE("raise-one"), pick = SCENE("raise-pick"), looks = SCENE("raise-looks");
	const unsigned motion = pick ? 0 : 200, pickup = one ? 0 : 200;

	switch (step++) {
	case 1000:
		CHECK(hub.app && b2l_shub_raise_can() == (SCENE("raise-none") || SCENE("raise-arg") ? 0 : 1), "can it? %d", b2l_shub_raise_can());
		b2l_shub_screen(0);
		if (SCENE("raise-none") || SCENE("raise-arg")) { b2l_shub_raise_want(1); step = 1100; }
		AFTER(6000);
	case 1001:
		CHECK(hub.asleep && !listens() && !PERIOD(SSP_ACCEL), "listened to though the switch is off");
		b2l_shub_screen(1);
		b2l_shub_raise_want(1);
		AFTER(3000);
	case 1002: CHECK(!listens(), "listened to with the display on"); b2l_shub_screen(0); AFTER(1500);
	case 1003: CHECK(!listens(), "listened to while the display goes off"); AFTER(1500);
	case 1004:
		CHECK(PERIOD(MOTION) == motion && PERIOD(PICKUP) == pickup && !PERIOD(SSP_ACCEL) && hub.asleep, "asked for: %u %u, accelerometer %u", PERIOD(MOTION), PERIOD(PICKUP), PERIOD(SSP_ACCEL));
		CHECK((gpa1_con >> 28) == (looks ? 0u : 0xfu), "the wire's function %x", gpa1_con >> 28);
		looks_then = naps; waits_then = pin_waits;
		AFTER(30000);
	case 1005:                                              /* what the dark costs: a wait each quarter of a minute, no other look */
		CHECK(looks ? naps - looks_then <= 125 && pin_waits == waits_then : naps == looks_then && pin_waits - waits_then <= 4,
		    "in half a minute %llu looks, %u waits", (unsigned long long)(naps - looks_then), pin_waits - waits_then);
		CHECK(!told(), "raised by nobody");
		if (!pick) gesture(MOTION);
		else step = 1010;
		AFTER(600);
	case 1006:
		CHECK(sleep_ends == 1, "the programs' sleep ended %u times", sleep_ends);
		CHECK(told() && !told() && woken_at && woken_at - raised_at < (looks ? 470000000ull : 210000000ull), "told after %llu us", (unsigned long long)(woken_at - raised_at) / 1000);
		CHECK(!listens() && !PERIOD(SSP_ACCEL), "still listened to after it: %u %u", PERIOD(MOTION), PERIOD(PICKUP));
		sample(MOTION);                                 /* one more that was on its way */
		AFTER(1000);
	case 1007: CHECK(!told() && !listens(), "told twice"); AFTER(3000);
	case 1008:                                              /* the display stayed off: again */
		CHECK(PERIOD(MOTION) == motion && PERIOD(PICKUP) == pickup, "not listened to again");
		b2l_shub_screen(1);
		looks_then = now; wire_left = 0;
		AFTER(300);
	case 1009:
		CHECK(!listens(), "listened to with the display on again");
		CHECK(looks || wire_left - looks_then < 2000000, "the display lit, and the thread at the wire for %llu us", (unsigned long long)(wire_left - looks_then) / 1000);
		sample(MOTION);
		b2l_shub_screen(0);
		AFTER(4000);
	case 1010:
		CHECK(!told(), "a gesture made with the display on");
		if (one) { step = 1020; break; }
		hold(0, 100, G);                                /* taken up, and put down flat */
		gesture(PICKUP);
		AFTER(700);
	case 1011:
		CHECK(!told() && !listens() && PERIOD(SSP_ACCEL) == 50, "the pose is not looked at: %u ms", PERIOD(SSP_ACCEL));
		AFTER(1200);
	case 1012: CHECK(!told() && !PERIOD(SSP_ACCEL) && hub.asleep, "a phone that lies flat"); AFTER(3000);
	case 1013:
		CHECK(PERIOD(PICKUP) == 200, "not listened to after the table");
		hold(0, 2800, 2800);                            /* before the eyes */
		gesture(PICKUP);
		AFTER(700);
	case 1014:
		CHECK(told() && woken_at - raised_at < 600000000ull && !PERIOD(SSP_ACCEL), "taken up to be looked at: %llu us", (unsigned long long)(woken_at - raised_at) / 1000);
		hold(0, G, 0);
		step = 1020;
		AFTER(4000);
	case 1020:                                              /* the hub falls in the dark, and starts again */
		CHECK(PERIOD(PICKUP) == pickup && PERIOD(MOTION) == motion, "before the fall");
		if (looks) { step = 1022; break; }
		out_rpc(SHUB_RPC_EXCEPTION, (const uint8_t *)"\1", 1, true);
		AFTER(20000);
	case 1021:
		CHECK(hub.starts == 2 && PERIOD(PICKUP) == pickup && PERIOD(MOTION) == motion && (gpa1_con >> 28) == 0xf, "after the fall: %u starts, %u %u, the wire %x", hub.starts,
		    PERIOD(MOTION), PERIOD(PICKUP), gpa1_con >> 28);
		if (!pick) gesture(MOTION);
		AFTER(600);
	case 1022:
		CHECK(pick || looks || told(), "not told after the fall");
		b2l_shub_raise_want(0);                         /* the switch off, with the display off */
		AFTER(4000);
	case 1023:
		CHECK(!listens(), "listened to after the switch went off");
		if (pick) { step = 1100; break; }
		b2l_shub_raise_want(1);
		hasty = true;                                   /* a hub that speaks as soon as it is asked */
		AFTER(14500);
	case 1024:
		CHECK(!told() && !PERIOD(MOTION) && PERIOD(PICKUP) == pickup && hub.sent[MOTION] >= 4, "a gesture told at once counts: %u of them, %u %u", hub.sent[MOTION], PERIOD(MOTION), PERIOD(PICKUP));
		CHECK(strstr(lines, "left alone until the next boot") != NULL, "not said");
		looks_then = hub.sent[MOTION];
		AFTER(20000);
	case 1025: CHECK(!told() && hub.sent[MOTION] == looks_then, "and again"); step = 1100; AFTER(1);
	default:
		if (SCENE("raise-none") || SCENE("raise-arg")) CHECK(!listens() && !told(), "listened to without the gesture, or against the argument");
		quiesced = true;
		b2l_shub_quiesce();
		AFTER(60000);
	}
}
