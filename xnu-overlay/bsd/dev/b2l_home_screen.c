/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * Round 167: what our library in SpringBoard asks the kernel for, and nobody else may.
 *
 * kern.b2l_side_key, written 1: the side button is pressed once (userspace/b2l-two-taps.h: two taps on an empty place turn the
 * display off).
 *
 * kern.b2l_low_power, written 0 or 1: Low Power Mode (userspace/b2l-low-power.h; what it does: iokit/Kernel/arm/B2LMali.cpp).
 *
 * kern.b2l_always_on: the time on a display that is off (iokit/Kernel/arm/b2l_always_on.h). A read waits until a picture is
 * wanted, half a second after the display went off and then once a minute, and says its number, its width and by how much it
 * stands aside this time; a write brings the picture. The wait sleeps for a whole minute, or for as long as the display is on:
 * it costs nothing. b2l_always_on=0 in the boot arguments: nothing is ever asked for.
 *
 * kern.b2l_weak_cell: a read waits until the user is to be told that the processors are slowed because the cell is about to
 * give way (iokit/Kernel/arm/b2l_weak_notice.h; userspace/b2l-weak-cell.h shows it).
 *
 * kern.b2l_island: where the camera's hole is, for the Dynamic Island around it (userspace/b2l-island.h; "island" on the USB console
 * changes it on the running phone, for the eye to judge).
 * kern.b2l_raise: raise to wake (bsd/dev/b2l_shub.c, userspace/b2l-raise.h). Written 1 while the switch in Settings is on; a read
 * waits until the phone is raised with its display off. kern.b2l_raise_can, for Settings too: is there a sensor hub that tells it?
 *
 * kern.b2l_home_start: a SpringBoard writes 1 as it starts and is told how many started before it that never wrote 0, which it does half a
 * minute later (userspace/b2l-safe-start.h).
 */
#if defined(ARM64_BOARD_CONFIG_B2L)
#include <kern/clock.h>
#include <kern/kalloc.h>
#include <kern/locks.h>
#include <mach/mach_time.h>
#include <pexpert/pexpert.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <sys/errno.h>
#include <sys/param.h>
#include <sys/proc.h>
#include <sys/sysctl.h>
#include <sys/systm.h>
#include <arm64/b2l_diag.h>
#include "../../iokit/Kernel/arm/b2l_always_on.h"
#include "../../iokit/Kernel/arm/b2l_weak_notice.h"

extern void b2l_touch_side_key(void);           /* iokit/Kernel/arm/B2LInput.cpp */
extern void b2l_low_power_set(int on);          /* iokit/Kernel/arm/B2LMali.cpp */
extern int b2l_low_power(void);
extern bool b2l_fb_always_on(const uint8_t *grey, uint32_t rows, uint32_t top);         /* B2LFramebuffer.cpp */
extern uint32_t b2l_fb_panel_rows(void);
extern int b2l_shub_raise_can(void);            /* bsd/dev/b2l_shub.c */
extern void b2l_shub_raise_want(int on);
extern int b2l_shub_raise_wait(uint32_t *number);
void b2l_home_screen_display(int off);          /* from there, at every change */
void b2l_home_screen_weak(int level);           /* B2LBattery.cpp, at every reading */

static LCK_GRP_DECLARE(home_group, "b2l_home_screen");
static LCK_MTX_DECLARE(home_lock, &home_group);
static struct b2l_always_on home;
static struct b2l_weak_notice weak;
static uint32_t home_answered, home_refused;    /* pictures brought; "not now" */

static bool
from_springboard(void)
{
	char who[33] = "";

	proc_selfname(who, sizeof(who));
	return strncmp(who, "SpringBoard", sizeof("SpringBoard")) == 0 && proc_selfppid() == 1;
}

static int
sysctl_side_key SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
	int press = 0;
	int error;

	if (req->newptr == USER_ADDR_NULL) {
		return SYSCTL_OUT(req, &press, sizeof(press));
	}
	if (!from_springboard()) {
		return EPERM;
	}
	error = SYSCTL_IN(req, &press, sizeof(press));
	if (error != 0) {
		return error;
	}
	if (press != 1) {
		return EINVAL;
	}
	b2l_touch_side_key();
	return 0;
}

SYSCTL_PROC(_kern, OID_AUTO, b2l_side_key, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_ANYBODY | CTLFLAG_LOCKED, 0, 0, sysctl_side_key, "I",
    "SpringBoard's side button");

static int home_starts;                         /* one SpringBoard at a time: nobody else writes it */

static int
sysctl_home_start SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
	const int before = home_starts;
	int starts = 0;
	int error;

	if (req->newptr == USER_ADDR_NULL) {
		return SYSCTL_OUT(req, &before, sizeof(before));
	}
	if (!from_springboard()) {
		return EPERM;
	}
	error = SYSCTL_IN(req, &starts, sizeof(starts));
	if (error != 0) {
		return error;
	}
	if (starts != 0 && starts != 1) {
		return EINVAL;
	}
	home_starts = starts == 0 ? 0 : before < 1000 ? before + 1 : before;
	return starts == 0 ? 0 : SYSCTL_OUT(req, &before, sizeof(before));
}

SYSCTL_PROC(_kern, OID_AUTO, b2l_home_start, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_ANYBODY | CTLFLAG_LOCKED, 0, 0, sysctl_home_start, "I",
    "SpringBoards that started and never said that it went well");

static int
sysctl_low_power SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
	int on = b2l_low_power();
	int error;

	if (req->newptr == USER_ADDR_NULL) {
		return SYSCTL_OUT(req, &on, sizeof(on));
	}
	if (!from_springboard()) {
		return EPERM;
	}
	error = SYSCTL_IN(req, &on, sizeof(on));
	if (error != 0) {
		return error;
	}
	if (on != 0 && on != 1) {
		return EINVAL;
	}
	b2l_low_power_set(on);
	return 0;
}

SYSCTL_PROC(_kern, OID_AUTO, b2l_low_power, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_ANYBODY | CTLFLAG_LOCKED, 0, 0, sysctl_low_power, "I",
    "Low Power Mode, as SpringBoard says");

static int
sysctl_raise SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
	uint32_t number = 0;
	int on = 0;
	int error;

	if (!from_springboard()) {
		return EPERM;
	}
	if (req->newptr != USER_ADDR_NULL) {
		error = SYSCTL_IN(req, &on, sizeof(on));
		if (error != 0) {
			return error;
		}
		if (on != 0 && on != 1) {
			return EINVAL;
		}
		b2l_shub_raise_want(on);
		return 0;
	}
	if (req->oldptr == USER_ADDR_NULL || req->oldlen < sizeof(number)) {
		return EINVAL;          /* (a question for the size alone does not wait) */
	}
	error = b2l_shub_raise_wait(&number);
	return error != 0 ? error : SYSCTL_OUT(req, &number, sizeof(number));
}

SYSCTL_PROC(_kern, OID_AUTO, b2l_raise, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_ANYBODY | CTLFLAG_LOCKED, 0, 0, sysctl_raise, "I",
    "raise to wake: the switch, and the raises");

static int
sysctl_raise_can SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
	const int can = b2l_shub_raise_can();

	return req->newptr != USER_ADDR_NULL ? EPERM : SYSCTL_OUT(req, &can, sizeof(can));
}

SYSCTL_PROC(_kern, OID_AUTO, b2l_raise_can, CTLTYPE_INT | CTLFLAG_RD | CTLFLAG_ANYBODY | CTLFLAG_LOCKED, 0, 0, sysctl_raise_can, "I",
    "the sensor hub tells when the phone is raised");

static uint64_t
now_us(void)
{
	uint64_t ns = 0;

	absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
	return ns / NSEC_PER_USEC;
}

void
b2l_home_screen_display(int off)
{
	lck_mtx_lock(&home_lock);
	b2l_aon_screen(&home, off != 0, now_us());
	wakeup(&home);
	if (weak.holds) {
		wakeup(&weak);
	}
	lck_mtx_unlock(&home_lock);
}

void
b2l_home_screen_weak(int level)
{
	lck_mtx_lock(&home_lock);
	b2l_weak_notice_level(&weak, level);
	if (weak.holds && !weak.told) {
		wakeup(&weak);          /* (at every reading: the half hour may be over) */
	}
	lck_mtx_unlock(&home_lock);
}

static int
sysctl_weak_cell SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
	int level = 2;
	int error = 0;

	if (!from_springboard()) {
		return EPERM;
	}
	if (req->newptr != USER_ADDR_NULL) {
		return EPERM;
	}
	if (req->oldptr == USER_ADDR_NULL || req->oldlen < sizeof(level)) {
		return EINVAL;          /* (a question for the size alone does not wait) */
	}
	lck_mtx_lock(&home_lock);
	while (error == 0 && !b2l_weak_notice_due(&weak, home.dark, now_us())) {
		error = msleep(&weak, &home_lock, PZERO | PCATCH, "b2l_weak", NULL);
	}
	lck_mtx_unlock(&home_lock);
	return error != 0 ? error : SYSCTL_OUT(req, &level, sizeof(level));
}

SYSCTL_PROC(_kern, OID_AUTO, b2l_weak_cell, CTLTYPE_INT | CTLFLAG_RD | CTLFLAG_ANYBODY | CTLFLAG_LOCKED, 0, 0, sysctl_weak_cell, "I",
    "the cell is about to give way: the user is to be told");

/* The next question, waited for. 0, or why the wait ended (never EAGAIN: sysctl would come again by itself). */
static int
always_on_ask(struct b2l_aon_ask *ask)
{
	int error = 0;

	memset(ask, 0, sizeof(*ask));
	ask->width = B2L_AON_WIDTH;
	lck_mtx_lock(&home_lock);
	for (;;) {
		clock_sec_t s;
		clock_usec_t us;
		uint64_t wait = 0;

		clock_get_calendar_microtime(&s, &us);
		if (b2l_aon_wants(&home, now_us(), (uint64_t)s * USEC_PER_SEC + us, &wait)) {
			ask->number = home.number;
			b2l_aon_moves(home.minute, &ask->move_x, &ask->move_y);
			break;
		}
		struct timespec ts = { .tv_sec = (long)(wait / USEC_PER_SEC), .tv_nsec = (long)(wait % USEC_PER_SEC * NSEC_PER_USEC) };
		error = msleep(&home, &home_lock, PZERO | PCATCH, "b2l_time", wait != 0 ? &ts : NULL);
		if (error != 0 && error != EWOULDBLOCK) {
			break;
		}
		error = 0;
	}
	lck_mtx_unlock(&home_lock);
	return error == EWOULDBLOCK ? 0 : error;
}

static int
always_on_answer(struct sysctl_req *req)
{
	struct b2l_aon_answer w = {};
	uint8_t *grey = NULL;
	const size_t bytes = req->newlen;
	size_t size = 0;
	int error = bytes < sizeof(w) ? EINVAL : SYSCTL_IN(req, &w, sizeof(w));

	if (error != 0) {
		return error;
	}
	if (!b2l_aon_answer_is_well(&w, bytes, b2l_fb_panel_rows())) {
		return EINVAL;
	}
	if (w.rows != 0) {
		size = (size_t)w.rows * w.width;
		grey = kalloc_data(size, Z_WAITOK);
		if (grey == NULL) {
			return ENOMEM;
		}
		error = SYSCTL_IN(req, grey, size);
	}
	if (error == 0) {
		lck_mtx_lock(&home_lock);
		const bool stale = !home.dark || w.number != home.number;
		lck_mtx_unlock(&home_lock);
		if (stale) {
			error = ESTALE;
		} else {
			(void)b2l_fb_always_on(grey, w.rows, w.top);    /* (looks for itself whether the display is still off) */
			const uint32_t n = w.rows != 0 ? ++home_answered : ++home_refused;
			if (n <= 2) {
				b2l_diag_record("B2L ALWAYS ON: SpringBoard %s for question %u (%u rows from %u)\n",
				    w.rows != 0 ? "brought the time" : "wants a dark display", w.number, w.rows, w.top);
			}
		}
	}
	if (grey != NULL) {
		kfree_data(grey, size);
	}
	return error;
}

static int
sysctl_always_on SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
	static int wanted = -1;

	if (wanted < 0) {
		int on = 1;
		PE_parse_boot_argn("b2l_always_on", &on, sizeof(on));
		wanted = on != 0;
	}
	if (!wanted) {
		return ENOTSUP;
	}
	if (!from_springboard()) {
		return EPERM;
	}
	if (req->newptr != USER_ADDR_NULL) {
		return always_on_answer(req);
	}
	struct b2l_aon_ask ask;
	if (req->oldptr == USER_ADDR_NULL || req->oldlen < sizeof(ask)) {
		return EINVAL;          /* (a question for the size alone does not wait) */
	}
	const int error = always_on_ask(&ask);
	return error != 0 ? error : SYSCTL_OUT(req, &ask, sizeof(ask));
}

SYSCTL_PROC(_kern, OID_AUTO, b2l_always_on, CTLTYPE_OPAQUE | CTLFLAG_RW | CTLFLAG_ANYBODY | CTLFLAG_LOCKED, 0, 0, sysctl_always_on, "S",
    "the time on a display that is off");

/* on; the hole's middle across and down, its width; what iOS is told of its width; the content's way out; the dot. Tenths of a point.
 * Samsung's own words for it (a cutout of 203 x 149 of 1440 x 3040 pixels at the right corner) give the middle and the width. */
#define ISLAND_WORDS 7
static int32_t island_words[ISLAND_WORDS] = { 1, 3540, 243, 325, 440, 310, 3765 };

/* "", "on", "off", or up to six numbers for all but the first. How many are in force, or -1 for what was not understood. */
int b2l_island_change(const char *arg, int32_t now[ISLAND_WORDS]);
int
b2l_island_change(const char *arg, int32_t now[ISLAND_WORDS])
{
	int32_t v[ISLAND_WORDS];
	unsigned n = 1;

	memcpy(v, island_words, sizeof(v));
	if (strcmp(arg, "on") == 0 || strcmp(arg, "off") == 0) {
		v[0] = strcmp(arg, "on") == 0;
	} else {
		while (*arg != 0) {
			int32_t x = 0;

			if (n == ISLAND_WORDS || *arg < '0' || *arg > '9') {
				return -1;
			}
			for (; *arg >= '0' && *arg <= '9'; arg++) {
				x = x * 10 + (*arg - '0');
				if (x > 4000) {
					return -1;
				}
			}
			v[n++] = x;
			while (*arg == ' ') {
				arg++;
			}
		}
	}
	memcpy(island_words, v, sizeof(v));
	memcpy(now, v, sizeof(v));
	return ISLAND_WORDS;
}

SYSCTL_OPAQUE(_kern, OID_AUTO, b2l_island, CTLFLAG_RD | CTLFLAG_ANYBODY | CTLFLAG_LOCKED, island_words, sizeof(island_words), "S",
    "where the camera's hole is, for the island around it");
#endif /* ARM64_BOARD_CONFIG_B2L */
