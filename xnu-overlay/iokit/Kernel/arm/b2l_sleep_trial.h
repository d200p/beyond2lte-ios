/* SPDX-License-Identifier: BSD-2-Clause
 * What is written down about the phone's sleep (round 179): whether it is wanted, and how well it went so far.
 *
 * The sleep is switched on by a word on the USB console, for every start from then on. It has to earn its length: first a minute at
 * most, then five, then as long as iOS wants, each three times over. Before the phone goes to sleep "it sleeps" is written on the
 * disk. In the trial that is taken away when the display has been lit afterwards, and later as soon as the programs, the disk and the
 * radio were seen to work again. A start that finds it there came out of a sleep that had no end: somebody held two keys down, or the
 * chip's watchdog bit. Then the sleep is off, until the console is told `sleep on' again, and the log says why.
 *
 * An empty battery in the dark of the trial looks the same and ends it too: better once too often.
 *
 * Nothing but C's own types: tests/test_sleep.py compiles this file as it is.
 */
#ifndef B2L_SLEEP_TRIAL_H
#define B2L_SLEEP_TRIAL_H
#include <stdbool.h>
#include <stdint.h>

#define B2L_SLEEP_NOTE_PATH     "/usr/local/lib/.b2l-sleep"
#define B2L_SLEEP_NOTE_BYTES    12u             /* "s1120100 b7\n" */
#define B2L_SLEEP_NOTE_FIELDS   7u
#define B2L_SLEEP_STEPS         3u              /* the last one has no limit of its own */
#define B2L_SLEEP_STEP_TIMES    3u
#define B2L_SLEEP_COUNTS_S      10u             /* a shorter one proves little */

struct b2l_sleep_trial {
	uint8_t wish;           /* 0 off, 1 the programs, 2 and the chip around the processors */
	uint8_t of;             /* which of the two this trial is of: with the chip there is a new one */
	uint8_t step, good;     /* where it is; how many of this step went well */
	bool lit;               /* and the display was on after one of them */
	bool asleep;            /* the phone sleeps, or has not shown yet that it came back */
	bool fell;              /* it did not come back once: off */
};

/* The longest sleep that the trial allows, in seconds; 0: it has no say any more. */
static inline uint32_t
b2l_sleep_trial_most(const struct b2l_sleep_trial *t)
{
	return t->step == 0 ? 60 : t->step == 1 ? 300 : 0;
}

/* What is in force. `argument': the boot argument b2l_sleep, -1 if there was none. 0 is stronger than any wish, and nothing but a word on the
 * console is stronger than a sleep that had no end. */
static inline unsigned
b2l_sleep_trial_level(const struct b2l_sleep_trial *t, int argument)
{
	if (argument == 0 || t->fell) {
		return 0;
	}
	return argument > 0 ? (argument > 2 ? 2 : (unsigned)argument) : t->wish;
}

/* The word on the console. */
static inline void
b2l_sleep_trial_choose(struct b2l_sleep_trial *t, unsigned wish)
{
	t->wish = (uint8_t)(wish > 2 ? 2 : wish);
	if (wish != 0) {
		t->fell = false;
	}
}

static inline void
b2l_sleep_trial_anew(struct b2l_sleep_trial *t, unsigned of)
{
	t->of = (uint8_t)of;
	t->step = t->good = 0;
	t->lit = false;
}

/* The phone goes to sleep. `once': for the console, outside of the trial. */
static inline void
b2l_sleep_trial_begin(struct b2l_sleep_trial *t, unsigned level, bool once)
{
	if (!once && level > t->of) {
		b2l_sleep_trial_anew(t, level);
	}
	t->asleep = true;
}

static inline void
b2l_sleep_trial_turn(struct b2l_sleep_trial *t)
{
	if (t->step < B2L_SLEEP_STEPS - 1 && t->good >= B2L_SLEEP_STEP_TIMES && t->lit) {
		t->step++;
		t->good = 0;
		t->lit = false;
	}
}

/* It is awake, and the programs, the disk and the radio work. */
static inline void
b2l_sleep_trial_well(struct b2l_sleep_trial *t, uint32_t lasted, bool once)
{
	if (!once && lasted >= B2L_SLEEP_COUNTS_S && t->step < B2L_SLEEP_STEPS - 1 && t->good < B2L_SLEEP_STEP_TIMES) {
		t->good++;
	}
	b2l_sleep_trial_turn(t);
	if (!once && t->step == B2L_SLEEP_STEPS - 1) {
		t->asleep = false;
	}
}

/* And the display has been on since. */
static inline void
b2l_sleep_trial_seen(struct b2l_sleep_trial *t)
{
	t->asleep = false;
	t->lit = t->good != 0;
	b2l_sleep_trial_turn(t);
}

/* It is not: off. */
static inline void
b2l_sleep_trial_fail(struct b2l_sleep_trial *t)
{
	b2l_sleep_trial_anew(t, 0);
	t->wish = 0;
	t->asleep = false;
	t->fell = true;
}

/* What the last start left is read. True: it ended in a sleep, or before the phone had shown that it was back. */
static inline bool
b2l_sleep_trial_start(struct b2l_sleep_trial *t)
{
	if (!t->asleep) {
		return false;
	}
	b2l_sleep_trial_fail(t);
	return true;
}

static inline uint8_t
b2l_sleep_note_sum(const char *text)
{
	uint8_t sum = 0x5a;

	for (unsigned i = 0; i < 1 + B2L_SLEEP_NOTE_FIELDS; i++) {
		sum = (uint8_t)((sum << 1 | sum >> 7) ^ (uint8_t)text[i]);
	}
	return sum;
}

static inline void
b2l_sleep_trial_write(const struct b2l_sleep_trial *t, char out[B2L_SLEEP_NOTE_BYTES])
{
	static const char hex[] = "0123456789abcdef";
	const uint8_t field[B2L_SLEEP_NOTE_FIELDS] = { t->wish, t->of, t->step, t->good, t->lit, t->asleep, t->fell };

	out[0] = 's';
	for (unsigned i = 0; i < B2L_SLEEP_NOTE_FIELDS; i++) {
		out[1 + i] = (char)('0' + field[i]);
	}
	const uint8_t sum = b2l_sleep_note_sum(out);
	out[8] = ' ';
	out[9] = hex[sum >> 4];
	out[10] = hex[sum & 15];
	out[11] = '\n';
}

/* False: it is none of ours, and nothing is chosen. */
static inline bool
b2l_sleep_trial_read(const char *text, uint32_t bytes, struct b2l_sleep_trial *t)
{
	static const char most[B2L_SLEEP_NOTE_FIELDS] = { '2', '2', '0' + B2L_SLEEP_STEPS - 1, '0' + B2L_SLEEP_STEP_TIMES, '1', '1', '1' };
	char again[B2L_SLEEP_NOTE_BYTES];

	b2l_sleep_trial_anew(t, 0);
	t->wish = 0;
	t->asleep = t->fell = false;
	if (bytes != B2L_SLEEP_NOTE_BYTES) {
		return false;
	}
	for (unsigned i = 0; i < B2L_SLEEP_NOTE_FIELDS; i++) {
		if (text[1 + i] < '0' || text[1 + i] > most[i]) {
			return false;
		}
	}
	struct b2l_sleep_trial is = *t;
	is.wish = (uint8_t)(text[1] - '0');
	is.of = (uint8_t)(text[2] - '0');
	is.step = (uint8_t)(text[3] - '0');
	is.good = (uint8_t)(text[4] - '0');
	is.lit = text[5] == '1';
	is.asleep = text[6] == '1';
	is.fell = text[7] == '1';
	b2l_sleep_trial_write(&is, again);
	for (unsigned i = 0; i < B2L_SLEEP_NOTE_BYTES; i++) {
		if (again[i] != text[i]) {
			return false;
		}
	}
	*t = is;
	return true;
}
#endif
