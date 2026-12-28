/* SPDX-License-Identifier: BSD-2-Clause
 * bsd/dev/b2l_haptic.c whole, its thread included, on a made-up phone: the PWM, the clocks and the pins are arrays, the
 * chip's bus a few bytes, time passes only when the driver waits. tests/test_haptic.py puts the driver's text below
 * (driver.h: the kernel's headers left out, the write barrier turned into host_wrote(), a thread that can end) and breaks it on purpose. */
#include "fakekernel.h"
#define driver_said(...) ((void)snprintf(last_line, sizeof(last_line), __VA_ARGS__), lines_said++)
#undef NSEC_PER_USEC
#define NSEC_PER_USEC 1000ull
#undef THREAD_UNINT
#define THREAD_UNINT 0
#define THREAD_AWAKENED 0
#define THREAD_CONTINUE_NULL NULL
#define KERN_SUCCESS 0
typedef int wait_result_t; typedef void *event_t; typedef int thread_t; typedef long long user_ssize_t;
struct uio { const int16_t *at; long long left; };
static char last_line[512];
static unsigned lines_said;
static unsigned checks, failures;
#define CHECK(cond, ...) do { checks++; if (!(cond)) { if (failures++ < 25) { printf("FAIL line %d: ", __LINE__); \
	printf(__VA_ARGS__); printf("\n"); } } } while (0)

static uint64_t clock_us;
uint64_t k_now(void) { return clock_us; }
void absolutetime_to_nanoseconds(uint64_t t, uint64_t *ns) { *ns = t * 1000; }

/* the blocks */
static uint32_t pwm_regs[0x400], cmu_regs[0x1000], gpio_regs[0x400];
static unsigned maps;
static vm_offset_t ml_io_map(vm_offset_t pa, vm_size_t bytes)
{
	maps++;
	CHECK((pa == 0x10510000 && bytes == 0x1000) || (pa == 0x10400000 && bytes == 0x4000) || (pa == 0x10430000 && bytes == 0x1000),
	    "a block that is not the motor's: %llx", (unsigned long long)pa);
	return (vm_offset_t)(pa == 0x10510000 ? pwm_regs : pa == 0x10400000 ? cmu_regs : gpio_regs);
}
#define PWM(o) pwm_regs[(o) / 4]
#define GPIO(o) gpio_regs[(o) / 4]
#define CMU(o) cmu_regs[(o) / 4]
#define BOOST_HIGH ((GPIO(0xA4) >> 7) & 1)
#define BOOST_IS_OUTPUT (((GPIO(0xA0) >> 28) & 0xf) == 1)
#define PIN_IS_PWM (((GPIO(0x60) >> 4) & 0xf) == 2)
#define PWM_RUNS ((PWM(8) >> 8) & 1)

/* the chip: its top block's 32 registers, and a bus that may fail */
static uint8_t top[32];
static int bus_fails, bus_lies;
static unsigned bus_uses;
static int b2l_max77705_top_read(uint8_t reg, uint8_t *value)
{
	bus_uses++;
	CHECK(reg == 0x02 || reg == 0x10, "register %x read", reg);
	if (bus_fails) return -1;
	*value = top[reg];
	return 0;
}
static int b2l_max77705_top_write(uint8_t reg, uint8_t value)
{
	bus_uses++;
	CHECK(reg == 0x02 || reg == 0x10, "register %x written", reg);
	CHECK(((value ^ top[reg]) & (reg == 0x02 ? 0x7f : 0x3d)) == 0, "register %x: %02x over %02x: a bit that is not the motor's", reg, value, top[reg]);
	if (bus_fails) return -1;
	if (!bus_lies) top[reg] = value;
	return 0;
}

/* after every write of a register: what must hold at all times */
static uint64_t on_since, longest, driven;
static bool was_on, pins_held, wire_high;
static void host_wrote(vm_offset_t base, uint32_t off)
{
	const uint32_t *word = (const uint32_t *)(base + off);
	/* GPG1 is not the motor's alone (the audio codec's reset is its pin 0) */
	CHECK((word != &GPIO(0xA0) && word != &GPIO(0xA4)) || pins_held, "the shared pin bank changed without its lock");
	if (word >= gpio_regs && word < gpio_regs + 0x400) {
		CHECK(off == 0x60 || off == 0xA0 || off == 0xA4, "pin bank at %x", off);
		CHECK((GPIO(0x60) & ~0xf0u) == 0x12345608u && (GPIO(0xA0) & ~0xf0000000u) == 0x01111111u && (GPIO(0xA4) & ~0x80u) == 0x15u,
		    "another pin's bits changed");
		CHECK(!(off == 0x60 && PWM_RUNS), "the pin given to a PWM that already runs");
		CHECK(!(off == 0xA0 && BOOST_HIGH && wire_high), "the boost made an output while its level is high");
		CHECK(!(off == 0x60 && BOOST_HIGH), "the boost left high once its pin is an output");
	}
	if (word >= pwm_regs && word < pwm_regs + 0x400) {
		CHECK((PWM(8) & ~0xf00u) == 0x500007u, "another timer's bits of TCON changed: %x", PWM(8));
		if (off == 0x18 || off == 0x1C) {
			/* inverted: the output is high for TCNTB - TCMPB ticks of TCNTB + 1 */
			CHECK((uint64_t)(PWM(0x18) - PWM(0x1C)) * 1000 <= (uint64_t)(PWM(0x18) + 1) * 751 || off == 0x18, "duty over 75 %%: %u of %u",
			    PWM(0x18) - PWM(0x1C), PWM(0x18) + 1);
		}
	}
}
/* as the real one: a write that changes nothing is left out, and the boost's pin, while an input, reads as its wire */
static void b2l_pins_rmw(volatile uint32_t *reg, uint32_t mask, uint32_t value)
{
	const uint32_t reads = reg != &GPIO(0xA4) || BOOST_IS_OUTPUT ? *reg : (*reg & ~0x80u) | (wire_high ? 0x80u : 0);

	if (((reads & ~mask) | (value & mask)) == reads) return;
	pins_held = true;
	*reg = (*reg & ~mask) | (value & mask);
	host_wrote((vm_offset_t)gpio_regs, (uint32_t)((const volatile uint8_t *)reg - (const volatile uint8_t *)gpio_regs));
	pins_held = false;
}
static void look(void)
{
	const bool on = PWM_RUNS && BOOST_HIGH && (top[0x10] & 0x40) != 0;
	if (on && !was_on) on_since = clock_us;
	if (on && clock_us - on_since > longest) longest = clock_us - on_since;
	was_on = on;
}

/* what iOS plays: a write every `every` us from `from` to `until`, whose loudest sample is `loud` */
static struct { uint64_t from, until, every, next; int16_t loud; } play;
static uint64_t end_us;
static bool motor_ready, motor_broken;  /* the driver's own */
static bool thread_over;                /* the thread's loop ends when it looks at this next */
static void (*thread_body)(void *, wait_result_t);
static int thread_fails, woken, wakeups, retracted;
static int haptic_write(k_dev_t dev, struct uio *uio, int ioflag);
static void plays(void)
{
	while (play.every != 0 && play.next <= clock_us && play.next < play.until) {
		int16_t s[480];
		for (int i = 0; i < 480; i++) s[i] = (int16_t)(i / 120 % 2 ? play.loud : play.loud == -32768 ? 32767 : -play.loud);     /* 200 Hz */
		struct uio u = { s, sizeof(s) };
		CHECK(haptic_write(0, &u, 0) == 0 && u.left == 0, "a write not taken");
		play.next += play.every;
	}
}
static long long uio_resid(struct uio *u) { return u->left; }
static int uiomove(k_caddr_t to, int n, struct uio *u) { memcpy(to, u->at, (size_t)n); u->at += n / 2; u->left -= n; return 0; }
static void delay_for_interval(uint32_t n, uint64_t scale)
{
	look();
	if (was_on) driven += n;
	CHECK(!motor_broken || (!PWM_RUNS && !BOOST_HIGH), "the PWM or the boost on for a chip that does not answer");
	CHECK(scale == NSEC_PER_USEC && n > 0, "no wait");
	clock_us += n;
	if (clock_us >= end_us) {
		thread_over = true;
		return;
	}
	plays();
}
static bool waiting;
static void assert_wait(event_t e, int how) { (void)e; (void)how; CHECK(!waiting, "a second wait"); waiting = true; woken = 0; }
static void clear_wait(int t, int r)
{
	static uint64_t at;
	static unsigned again;
	(void)t; (void)r;
	CHECK(waiting, "no wait to clear");
	waiting = false;
	again = at == clock_us ? again + 1 : 0;
	at = clock_us;
	if (again > 100) {
		CHECK(false, "the thread goes round without ever sleeping");
		thread_over = true;
	}
}
#define current_thread() 0
static void thread_wakeup(event_t e) { (void)e; wakeups++; woken = 1; }
static int thread_block(void *k)
{
	(void)k;
	look();
	CHECK(waiting, "blocked without a wait");
	CHECK(!was_on && !PWM_RUNS && (!BOOST_HIGH || !motor_ready), "asleep with the motor on");
	/* time passes to the next thing played, or to the end */
	while (!woken) {
		if (play.every == 0 || play.next >= play.until || play.next >= end_us) {
			thread_over = true;
			break;
		}
		clock_us = play.next > clock_us ? play.next : clock_us;
		plays();
	}
	waiting = false;
	return 0;
}
static int kernel_thread_start(void (*body)(void *, wait_result_t), void *arg, thread_t *t)
{
	(void)arg; *t = 1; thread_body = body;
	return thread_fails;
}
static void thread_deallocate(thread_t t) { (void)t; }
static void b2l_haptics_retract(void) { retracted++; }

/* the device */
static unsigned nodes;
static const struct cdevsw *table;
int cdevsw_add(int major, const struct cdevsw *t) { CHECK(major == -1, "major"); table = t; return 40; }
void *devfs_make_node(k_dev_t dev, int type, int uid, int gid, int mode, const char *fmt, ...)
{
	(void)dev; (void)type; (void)uid; (void)gid;
	CHECK(mode == 0666 && !strcmp(fmt, "hakios-haptic"), "node %s", fmt);
	nodes++;
	return &nodes;
}
static int arg_mode = -1, arg_max, arg_ms;
int PE_parse_boot_argn(const char *name, void *value, int size)
{
	const int v = !strcmp(name, "b2l_haptics") ? arg_mode : !strcmp(name, "b2l_haptics_max") ? arg_max : !strcmp(name, "b2l_haptics_ms") ? arg_ms : -9;
	CHECK(v != -9 && size == 4, "argument %s", name);
	if (v == (name[11] == 0 ? -1 : 0)) return 0;
	memcpy(value, &v, 4);
	return 1;
}

#define eno_ioctl NULL
#include "driver.h"

static void fresh(int m, int cap, int ms)
{
	memset(pwm_regs, 0, sizeof(pwm_regs)); memset(cmu_regs, 0, sizeof(cmu_regs)); memset(gpio_regs, 0, sizeof(gpio_regs));
	PWM(0) = 0x0101; PWM(4) = 0x00000120; PWM(8) = 0x00500007;           /* timer 1's divider is not 1 at first */
	GPIO(0x60) = 0x12345608; GPIO(0xA0) = 0x01111111; GPIO(0xA4) = 0x15 | 0x80;  /* the boost's level high, as S-Boot may leave it */
	memset(top, 0, sizeof(top)); top[0x02] = 0x35; top[0x10] = 0x25;
	bus_fails = bus_lies = 0; bus_uses = maps = 0; nodes = 0; table = NULL; lines_said = 0;
	mode = 0; started = false; pwm = cmu = gpio = 0; pwm_count = 0; motor_tried = motor_ready = motor_broken = motor_on = false;
	stopped = retract = false; heard_us = 0; memset(&shape, 0, sizeof(shape)); writes = 0; memset(&st, 0, sizeof(st));
	was_on = waiting = false; longest = driven = 0; retracted = 0; thread_body = NULL; thread_fails = 0;
	wire_high = true;                                                    /* so that the driver can see it */
	arg_mode = m; arg_max = cap; arg_ms = ms; clock_us = 5000000; memset(&play, 0, sizeof(play));
	b2l_haptic_init();
}
static void run(uint64_t from, uint64_t length, uint64_t every, int16_t loud, uint64_t until)
{
	play.from = play.next = clock_us + from; play.until = play.from + length; play.every = every; play.loud = loud;
	end_us = clock_us + until; waiting = false;
	thread_over = false;
	thread_body(NULL, 0);
	if (clock_us < end_us) clock_us = end_us;
}

int main(void)
{
	/* off: nothing at all */
	fresh(0, 0, 0);
	CHECK(!nodes && !thread_body && !maps && !lines_said, "b2l_haptics=0 did something");
	b2l_haptic_audio_restarts();
	CHECK(!retract, "nothing to take back");
	b2l_haptic_quiesce();
	/* no thread, no device */
	thread_fails = 0;
	/* the motor is the default; nothing is touched before iOS plays, silence included */
	fresh(-1, 0, 0);
	CHECK(nodes == 1 && thread_body && table && !maps && !bus_uses, "the start");
	run(1000, 500000, 10000, 256, 1000000);
	CHECK(!maps && !bus_uses && st.runs == 0 && writes == 100, "silence touched the hardware (%u writes)", writes);
	/* one tap: 40 ms of sound */
	run(1000, 40000, 10000, 16384, 1000000);
	CHECK(maps == 3 && motor_ready && st.runs == 1 && st.cuts == 0, "a tap: %u maps, %u runs", maps, st.runs);
	CHECK(longest >= 40000 + 8000 && longest <= 48000 + 8000, "a tap of 40 ms: the motor ran %llu us", (unsigned long long)longest);
	CHECK(PIN_IS_PWM && BOOST_IS_OUTPUT && !BOOST_HIGH && !PWM_RUNS, "after the tap");
	CHECK(top[0x02] == (0x35 | 0x80) && top[0x10] == (0x25 | 0x80 | 0x02), "the chip after the tap: %02x %02x", top[0x02], top[0x10]);
	CHECK((CMU(0x2018) & 0x300000) == 0x300000 && (CMU(0x2020) & 0x300000) == 0x300000 && (CMU(0x3008) & 3) == 3 && (CMU(0x3014) & 3) == 3, "the clocks");
	CHECK((PWM(4) & 0xf0) == 0 && (PWM(4) & 0xf0f) == 0x100, "timer 1's divider only: %x", PWM(4));
	CHECK(pwm_count == 635 && (PWM(8) & 0x400), "a period of 48828 ns at 13 MHz: %u", pwm_count);
	/* the strength: half as loud as can be is 5000 of 10000, 62.5 % */
	pwm_duty(5000);
	CHECK(PWM(0x18) == 634 && PWM(0x18) - PWM(0x1C) == 397, "duty at 5000: %u of 635", PWM(0x18) - PWM(0x1C));
	pwm_duty(10000);
	CHECK(PWM(0x18) - PWM(0x1C) == 476, "duty at the most: %u of 635", PWM(0x18) - PWM(0x1C));
	pwm_duty(-5000);
	CHECK(PWM(0x18) == 634 && PWM(0x18) - PWM(0x1C) == 635 - 397, "held back at 5000: %u of 635", PWM(0x18) - PWM(0x1C));
	pwm_duty(-10000);
	CHECK(PWM(0x18) - PWM(0x1C) == 635 - 476, "held back at the most: %u of 635", PWM(0x18) - PWM(0x1C));
	pwm_duty(0);
	CHECK(PWM(0x18) - PWM(0x1C) == 317 || PWM(0x18) - PWM(0x1C) == 318, "still is 50 %%: %u", PWM(0x18) - PWM(0x1C));
	/* iOS playing for ten seconds without a pause: cut at two, half of one to rest */
	longest = driven = 0;
	run(1000, 10000000, 10000, -32768, 11000000);
	CHECK(longest >= 1998000 && longest <= 2012000 && st.cuts == 4, "ten seconds: the longest run %llu us, %u cuts", (unsigned long long)longest, st.cuts);
	CHECK(driven >= 7900000 && driven <= 8100000, "ten seconds: driven %llu us", (unsigned long long)driven);
	CHECK(maps == 3, "set up more than once");
	/* the caps asked for */
	fresh(1, 2000, 100);
	longest = 0;
	run(1000, 1000000, 10000, 32767, 2000000);
	CHECK(longest <= 112000 && longest >= 98000, "b2l_haptics_ms=100: %llu us", (unsigned long long)longest);
	CHECK(max77705_haptic_cap(st.cap) == 2000, "b2l_haptics_max=2000");
	/* the bus fails at the set-up: no motor, still, never tried again */
	fresh(1, 0, 0); bus_fails = 1;
	run(1000, 200000, 10000, 20000, 1000000);
	CHECK(motor_broken && !PWM_RUNS && !BOOST_HIGH && maps == 3 && bus_uses == 1, "no answer at the set-up: %u uses", bus_uses);
	run(1000, 200000, 10000, 20000, 1000000);
	CHECK(bus_uses == 1 && maps == 3, "tried again");
	/* ... and in the middle of a run */
	fresh(1, 0, 0);
	run(1000, 40000, 10000, 20000, 1000000);
	bus_fails = 1;
	run(1000, 40000, 10000, 20000, 1000000);
	CHECK(motor_broken && !PWM_RUNS && !BOOST_HIGH && !motor_on, "no answer at a run");
	/* a register that does not take what is written */
	fresh(1, 0, 0); bus_lies = 1;
	run(1000, 40000, 10000, 20000, 1000000);
	CHECK(motor_broken && !PWM_RUNS && !BOOST_HIGH, "a write that did not take");
	/* the boost's pin an input whose wire is low, with a high level behind it: nobody can see that before it is an output */
	fresh(1, 0, 0); wire_high = false;
	run(1000, 40000, 10000, 20000, 1000000);
	CHECK(motor_ready && BOOST_IS_OUTPUT && !BOOST_HIGH && !PWM_RUNS && st.runs == 1, "after a tap on a pin found low");
	/* a clock too slow for the period */
	fresh(1, 0, 0); PWM(0) = 0x01ff; PWM(4) = 0;
	run(1000, 40000, 10000, 20000, 1000000);
	CHECK(!motor_ready && !bus_uses && !PWM_RUNS && !PIN_IS_PWM, "too coarse a period");
	/* a dry run counts and touches nothing */
	fresh(2, 0, 0);
	run(1000, 40000, 10000, 20000, 1000000);
	CHECK(st.runs == 1 && !maps && !bus_uses && nodes == 1, "a dry run");
	/* audiomxd starting again and again: the announcement goes, once, by the thread */
	fresh(1, 0, 0);
	b2l_haptic_audio_restarts();
	CHECK(!retracted && retract, "taken back by the wrong thread");
	run(1000, 40000, 10000, 20000, 1000000);
	b2l_haptic_audio_restarts();
	CHECK(retracted == 1, "taken back %d times", retracted);
	/* the phone goes off in the middle of a run */
	fresh(1, 0, 0);
	run(1000, 200000, 10000, 20000, 100000);
	CHECK(PWM_RUNS && BOOST_HIGH, "the run");
	b2l_haptic_quiesce();
	CHECK(!PWM_RUNS && !BOOST_HIGH, "going off");
	memset(&shape, 0, sizeof(shape));
	longest = 0; was_on = false;
	run(1000, 3000000, 10000, 20000, 4000000);
	CHECK(longest == 0 && !PWM_RUNS && !BOOST_HIGH, "the motor after the phone went off");
	printf("the vibration motor's driver on a made-up phone: %u checks, %u failed\n", checks, failures);
	return failures != 0;
}
