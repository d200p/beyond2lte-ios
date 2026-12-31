#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Asleep until a chip raises its pin (iokit/Kernel/arm/B2LWakePins.h, round 171), with real threads.

The pin's block here is a model: its level, the kind of interrupt, the mask, what is pending; a thread of its own is the processor
that takes the interrupt, again and again for as long as the line is up. What must hold: the wait ends when the pin rises, also when
it rose before the wait or between its steps; a call made at any moment ends it; a pin that stays up does not keep a processor
in the handler; a dead interrupt is noticed and the pin is looked at instead.
And the pins that are only watched (round 177), one step after the other: each move tells once until the pin is opened again, what moved
while the pins were being shut is told too, and nobody else's pin in the same words is touched.
"""
import os
from pathlib import Path
import shlex
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
PART = (ROOT / "xnu-overlay/iokit/Kernel/arm/B2LWakePins.h").read_text(encoding="utf-8")
SRC = r'''
#define restrict __restrict
extern "C" {
#include <assert.h>
#include <pthread.h>
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
}
#define __unused __attribute__((unused))
typedef int kern_return_t;
typedef int wait_result_t;
typedef const void *event_t;
#define KERN_SUCCESS 0
#define THREAD_UNINT 0
#define THREAD_AWAKENED 0
#define THREAD_TIMED_OUT 1
#define THREAD_CONTINUE_NULL 0
#define NSEC_PER_MSEC 1000000
#define __builtin_arm_dsb(x) __atomic_thread_fence(__ATOMIC_SEQ_CST)
typedef int boolean_t;
#define FALSE 0
static boolean_t ml_set_interrupts_enabled(boolean_t) { return 1; }

/* the clock is this program's own: a turn of the sleeper is a millisecond of it (and a tenth of a real one, or more) */
static uint64_t clock_now;
static uint64_t now_ms(void) { return clock_now; }
static void clock_interval_to_deadline(uint32_t ms, uint32_t, uint64_t *d) { *d = now_ms() + ms; }
static void rest(void) { usleep(100); clock_now++; }

/* the scheduler's part of it */
static volatile int asleep;             /* 0 not waiting, 1 waiting, 2 woken */
static uint64_t until;
static void assert_wait_deadline(event_t, int, uint64_t d) { assert(__atomic_load_n(&asleep, __ATOMIC_SEQ_CST) == 0); until = d; __atomic_store_n(&asleep, 1, __ATOMIC_SEQ_CST); }
static void thread_wakeup(event_t) { int one = 1; __atomic_compare_exchange_n(&asleep, &one, 2, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST); }
static int current_thread(void) { return 0; }
static void clear_wait(int, int) { thread_wakeup(NULL); }
static wait_result_t thread_block(int)
{
	while (__atomic_load_n(&asleep, __ATOMIC_SEQ_CST) == 1 && now_ms() < until) rest();
	const int was = __atomic_exchange_n(&asleep, 0, __ATOMIC_SEQ_CST);
	return was == 2 ? THREAD_AWAKENED : THREAD_TIMED_OUT;
}
static unsigned slept;
static void IOSleep(uint32_t ms) { slept += ms; }
static int argument = 1;
static bool PE_parse_boot_argn(const char *n, void *v, size_t s) { assert(!strcmp(n, "b2l_wake_pins") && s == 4); memcpy(v, &argument, 4); return true; }
static char said[300];
#define b2l_diag_record(...) (void)snprintf(said, sizeof(said), __VA_ARGS__)

/* the pins' block */
static volatile uint32_t block[0x400] __attribute__((aligned(16)));
static volatile uint8_t *b2l_power_gpio = (volatile uint8_t *)block;
static int (*handler)(void *, unsigned);
static void *handler_context;
static volatile int dead, stop, refuses;
static volatile uint32_t taken;
static void b2l_pins_rmw(volatile uint32_t *r, uint32_t m, uint32_t v)
{
	const size_t at = (size_t)(r - block) * 4;
	assert(at == 0 || at == 0x20 || at == 0x40 || at == 0x700 || at == 0x704 || at == 0x708);
	*r = (*r & ~m) | (v & m);
}
static struct { int (*h)(void *, unsigned); void *c; } attached[32];
static bool watching;
static kern_return_t b2l_spi_attach(unsigned intid, int (*h)(void *, unsigned), void *c)
{
	if (watching) {
		assert(intid >= 37 && intid < 69 && !attached[intid - 37].h);
		if (intid == 37 + 6) return 5;          /* one that is not to be had */
		attached[intid - 37].h = h; attached[intid - 37].c = c;
		return KERN_SUCCESS;
	}
	assert(intid == 44 || intid == 56);             /* gpa0-7, gpa2-3: as the device tree has them */
	if (refuses) return 5;
	handler_context = c;
	__atomic_store_n(&handler, h, __ATOMIC_SEQ_CST);
	return KERN_SUCCESS;
}
static void level(int up) { if (up) __atomic_or_fetch(&block[0x04 / 4], 0x80, __ATOMIC_SEQ_CST); else __atomic_and_fetch(&block[0x04 / 4], ~0x80u, __ATOMIC_SEQ_CST); }
static void *processor(void *)
{
	while (!stop) {
		if (!dead && __atomic_load_n(&handler, __ATOMIC_SEQ_CST) != NULL && (block[4 / 4] & 0x80) && !(__atomic_load_n(&block[0x900 / 4], __ATOMIC_SEQ_CST) & 0x80)) {
			assert(block[0] >> 28 == 0xf && block[0x700 / 4] >> 28 == 1);
			(void)handler(handler_context, 44);
			__atomic_add_fetch(&taken, 1, __ATOMIC_SEQ_CST);
		} else {
			sched_yield();
		}
	}
	return NULL;
}
PART
static void again(void) { memset(b2l_wake_pins, 0, sizeof(b2l_wake_pins)); memset((void *)block, 0, sizeof(block)); handler = NULL; taken = 0; slept = 0; said[0] = 0; }

/* ---- the watched ones, one step after the other ---- */
static unsigned told;
static void tell(void *who) { assert(who == &told); told++; }
/* a pin moves: marked in the block whether it is shut or not; its interrupt comes when it is open. Whether anybody had asked for it. */
static int moves(unsigned pin, bool deliver = true)
{
	volatile uint32_t *const dat = &block[(pin / 8 * 0x20 + 4) / 4], *const mask = &block[0x900 / 4 + pin / 8], *const pend = &block[0xa00 / 4 + pin / 8];
	*dat = *dat ^ 1u << pin % 8;
	*pend = 1u << pin % 8;                  /* (the model's word: what was written last) */
	if ((*mask >> pin % 8 & 1) || !deliver) return -1;
	return attached[pin].h(attached[pin].c, 37 + pin);
}
static void watched(void)
{
	const uint32_t pins = 1u << 3 | 1u << 4 | 1u << 6 | 1u << 8 | 1u << 18 | 1u << 20, got = pins & ~(1u << 6);
	memset((void *)block, 0, sizeof(block));
	block[0x900 / 4] = 0x80; block[0x700 / 4] = 0x10000000;         /* the radio's pin, in the same words, is let alone */
	watching = true;
	assert(b2l_pins_shut() == 0 && b2l_pins_watch(pins, tell, &told) == got && b2l_pins_watch(pins, tell, &told) == 0);
	assert(block[0] == 0x0f0ff000 && block[0x20 / 4] == 0xf && block[0x40 / 4] == 0x000f0f00);
	assert(block[0x700 / 4] == 0x14044000 && block[0x704 / 4] == 4 && block[0x708 / 4] == 0x00040400);
	assert(block[0x900 / 4] == 0xd8 && block[0x904 / 4] == 1 && block[0x908 / 4] == 0x14);
	/* shut: nothing is told. Open: once each, in both directions, and not again before it is opened again */
	assert(moves(20) == -1 && !told && b2l_pins_shut() == 0);
	b2l_pins_open(pins);
	assert(block[0x900 / 4] == 0xc0 && !block[0x904 / 4] && !block[0x908 / 4]);
	assert(moves(20) == 1 && told == 1 && moves(20) == -1 && moves(3) == 1 && told == 2 && block[0x900 / 4] == 0xc8 && block[0x908 / 4] == 0x10);
	block[0xa00 / 4] = block[0xa04 / 4] = block[0xa08 / 4] = 0;  /* (a word that is written what it is to forget) */
	assert(b2l_pins_shut() == (1u << 20 | 1u << 3) && block[0x900 / 4] == 0xd8 && block[0x904 / 4] == 1 && block[0x908 / 4] == 0x14);
	assert(b2l_pins_shut() == 0 && b2l_pins_levels() == (1u << 20 | 1u << 3));
	/* what moved before the opening is forgotten; an interrupt on its way while the pins are shut is told by what the block marked */
	block[0xa08 / 4] = 0x10; b2l_pins_open(1u << 20 | 1u << 7); assert(block[0x900 / 4] == 0xd8 && b2l_pins_watched.open == 1u << 20);
	block[0xa08 / 4] = 0;
	(void)moves(20, false);
	assert(told == 2 && b2l_pins_shut() == 1u << 20);
	/* one that comes although nobody asked says so: the distributor counts those */
	assert(attached[20].h(attached[20].c, 57) == 0 && told == 2 && b2l_pins_shut() == 0);
	assert(!b2l_wake_pin_tells(7)); b2l_wake_pins[7].ready = 1; b2l_wake_pins[7].came = 1; assert(b2l_wake_pin_tells(7)); b2l_wake_pins[7].ready = 2; assert(!b2l_wake_pin_tells(7));
	watching = false;
}

static volatile int go;
static void *later(void *what)
{
	while (!go) sched_yield();
	usleep(3000);
	if (what != NULL) b2l_wake_pin_kick(7);
	else level(1);
	return NULL;
}

int main(void)
{
	pthread_t cpu, other;
	watched();
	assert(!pthread_create(&cpu, NULL, processor, NULL));
	/* the clock, the pin while asleep, a call while asleep */
	again();
	uint64_t at = now_ms();
	assert(!b2l_wake_pin_wait(7, 40) && now_ms() - at >= 39 && strstr(said, "gpa0-7: it tells by its interrupt") && !taken);
	assert(block[0x900 / 4] & 0x80);                /* masked while nobody waits */
	for (int call = 0; call < 2; call++) {
		go = 0;
		assert(!pthread_create(&other, NULL, later, call ? (void *)&go : NULL));
		go = 1;
		at = now_ms();
		assert(b2l_wake_pin_wait(7, 20000) == !call && now_ms() - at < 10000);
		pthread_join(other, NULL);
		level(0);
	}
	/* up before the wait, and up for ever: each wait ends at once, one interrupt a wait, none in between */
	level(1);
	const uint32_t before = taken;
	for (int i = 0; i < 200; i++) {
		at = now_ms();
		assert(b2l_wake_pin_wait(7, 20000) && now_ms() - at < 10000);
	}
	usleep(20000);          /* (the count is written after the handler) */
	assert(taken - before == 200 && !b2l_wake_pins[7].missed);
	level(0);
	/* called before the wait: it does not sleep, and the next one does */
	b2l_wake_pin_kick(7);
	at = now_ms();
	assert(!b2l_wake_pin_wait(7, 20000) && now_ms() - at < 10000);
	at = now_ms();
	assert(!b2l_wake_pin_wait(7, 40) && now_ms() - at >= 39);
	/* the interrupt is dead: noticed after three waits that ended with the pin up, then looked at every 30 ms at most */
	dead = 1;
	level(1);
	for (int i = 0; i < 3; i++) assert(b2l_wake_pins[7].ready == 1 && b2l_wake_pin_wait(7, 5));
	assert(b2l_wake_pins[7].ready == 2 && strstr(said, "without its interrupt") && !slept);
	assert(b2l_wake_pin_wait(7, 1000) && slept == 30 && b2l_wake_pin_wait(7, 10) && slept == 40);
	/* not to be had, or not wanted; a pin that is none */
	dead = 0;
	again(); refuses = 1;
	assert(!b2l_wake_pin_wait(7, 1000) && slept == 30 && b2l_wake_pins[7].ready == 2);
	again(); refuses = 0; argument = 0;
	assert(!b2l_wake_pin_wait(7, 1000) && slept == 30 && !handler && !block[0] && !block[0x700 / 4]);
	assert(!b2l_wake_pin_wait(77, 5) && slept == 35);
	/* the other pin's places */
	argument = 1; again();
	assert(!b2l_wake_pin_wait(19, 1) && block[0x40 / 4] == 0xf000 && block[0x708 / 4] == 0x1000 && block[0x908 / 4] == 8 && !block[0x900 / 4]);
	stop = 1;
	pthread_join(cpu, NULL);
	return 0;
}
'''
BROKEN = [
    ("	const unsigned pin = (unsigned)(p - b2l_wake_pins);\n\n	wakePinMask(pin, true);\n", "	const unsigned pin = (unsigned)(p - b2l_wake_pins);\n\n"),
    ("	thread_wakeup((event_t)&p->waiting);\n	return asked != 0;", "	return asked != 0;"),
    ("__atomic_exchange_n(&p->kicked, 0, __ATOMIC_SEQ_CST)", "0"),
    ("		wakePinMask(pin, false);\n", ""),
    ("&& ++p->missed >= 3", "&& ++p->missed >= 300"),
    ("b2l_spi_attach(32 + 5 + pin, wakePinCame,", "b2l_spi_attach(32 + pin, wakePinCame,"),
    ("	if (__atomic_load_n(&p->waiting, __ATOMIC_SEQ_CST)) {\n		thread_wakeup((event_t)&p->waiting);\n	}\n", ""),
    # the watched ones
    ("	wakePinsMask(bit, true);\n", ""),
    ("		return 0;               /* nobody had asked", "		return 1;               /* nobody had asked"),
    ("	b2l_pins_watched.tell(b2l_pins_watched.who);\n", ""),
    ("(*wakePinWord(B2L_WAKE_PENDING, 8 * bank) & open >> 8 * bank & 0xffu) << 8 * bank", "0"),
    ("	pins &= b2l_pins_watched.pins;\n", ""),
    ("B2L_WAKE_EITHER << pin % 8 * 4", "1u << pin % 8 * 4"),
    ("*word | bits : *word & ~bits", "bits : 0"),
    ("	if (open != 0) {\n		wakePinsMask(open, true);", "	if (open != 0) {"),
]


def build(folder, name, part):
    source, binary = Path(folder, name + ".cpp"), Path(folder, name)
    source.write_text(SRC.replace("PART", part), encoding="utf-8")
    subprocess.run(shlex.split(os.environ.get("CXX", "c++")) + ["-std=c++17", "-O1", "-g", "-Wall", "-Wextra", "-Wno-unused-function",
                   str(source), "-o", str(binary), "-lpthread"], check=True)
    try:
        return subprocess.run([str(binary)], capture_output=name != "whole", timeout=60 if name == "whole" else 15).returncode
    except subprocess.TimeoutExpired:
        return -1


with tempfile.TemporaryDirectory() as d:
    assert build(d, "whole", PART) == 0
    for k, (old, new) in enumerate(BROKEN):
        assert PART.count(old) == 1, old
        assert build(d, "broken%d" % k, PART.replace(old, new)) != 0, (old, new)
for name, what in (("bsd/net/b2l_net.c", "b2l_wake_pin_kick(7);"), ("bsd/net/b2l_wifi_sta.c", "b2l_wake_pin_kick(7);"),
                   ("iokit/Kernel/arm/B2LBluetooth.cpp", "b2l_wake_pin_kick(BT_HOST_WAKE);"), ("iokit/Kernel/arm/B2LFramebuffer.cpp", "b2l_wake_pin_kick(19);")):
    assert what in (ROOT / "xnu-overlay" / name).read_text(encoding="utf-8"), name
print("test_wake_pins: PASS (%d broken variants noticed)" % len(BROKEN))
