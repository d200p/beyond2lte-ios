/* SPDX-License-Identifier: MIT-0 */
/*
 * Round 136: the Galaxy S10's vibration motor, for iOS's haptics. Ported from Scion's driver for the Galaxy S9
 * (Scion-Project/xnu, bsd/dev/starlte_haptic.c, and the rules in haptic/, both MIT-0); the two phones have the same chip,
 * PWM channel and pins. Neither has run it on a phone when this was written.
 *
 * The motor is an LRA driven by the haptic block of the MAX77705 (I2C 0x66, the chip's "top"), its strength the duty of a
 * PWM of the SoC: channel 1 of pwm@10510000, on gpp3-1; its boost is switched by gpg1-7.
 *
 * THE MAX77705 IS ALSO THE PHONE'S CHARGER, FUEL GAUGE AND USB-C SWITCH, on the bus B2LBattery.cpp owns. This file changes
 * two registers of the top block, MAINCTRL1 (0x02) bit 7 and MCONFIG (0x10) bits 7, 6 and 1, and nothing else of the chip:
 * every change goes through max77705_haptic_set_bits(), which refuses anything else before the bus is touched, and the
 * battery driver's two functions for it (b2l_max77705_top_read/write) refuse any register but those two as well. They run
 * on the battery's own work loop, so a transfer of the motor's never falls inside one of the gauge's or the charger's.
 *
 * What iOS plays on the motor: the audio plug-in's "Actuator" device (userspace/hakios-audio/audio_plugin.c, in audiomxd)
 * writes the haptic waveform, 16-bit samples of one channel, to /dev/hakios-haptic. A write that is not silence keeps the
 * motor going for 30 ms, at a strength from the waveform's loudest sample; a run without a pause is cut at 500 ms, and the
 * motor then rests as long. write() never waits: it notes the time and the loudness and wakes the motor's thread.
 * Nothing is mapped, clocked or written before iOS plays something the first time.
 *
 * iOS plays haptics at all only when it is told that the phone has a motor of the iPhone's kind (B2LSound.cpp,
 * B2LSound::haptics). The server that does it lives inside audiomxd, the phone's sound: if audiomxd starts again and again
 * (four times, each within 30 s of the one before), the announcement is taken back for the rest of the boot
 * (b2l_haptic_audio_restarts, called by b2l_exec_devices.h).
 *
 * Boot arguments:
 *   b2l_haptics=1       the motor (the default); 0 no motor and nothing said to iOS; 2 a dry run: what iOS plays is counted
 *                       ("would buzz"), the motor never driven
 *   b2l_haptics_max=N   the strength's cap, 1-10000 (10000 = 75 % duty, Samsung's maximum; default 6000)
 *   b2l_haptics_ms=N    a run's cut, 20-1000 ms (default 500)
 */
#include <kern/clock.h>
#include <kern/sched_prim.h>
#include <kern/thread.h>
#include <libkern/libkern.h>
#include <mach/mach_time.h>
#include <mach/mach_types.h>
#include <miscfs/devfs/devfs.h>
#include <pexpert/pexpert.h>
#include <stdbool.h>
#include <stdint.h>
#include <sys/conf.h>
#include <sys/errno.h>
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/uio.h>
#include "haptic/hakios.max77705_haptic.h"

extern vm_offset_t ml_io_map(vm_offset_t phys_addr, vm_size_t size);
/* bsd/dev/b2l_shub.c: some bits of a shared pin bank, under the one lock its drivers have */
extern void b2l_pins_rmw(volatile uint32_t *reg, uint32_t mask, uint32_t value);
/* iokit/Kernel/arm/B2LBattery.cpp: one transfer each, on the battery's work loop; MAINCTRL1 and MCONFIG only */
extern int b2l_max77705_top_read(uint8_t reg, uint8_t *value);
extern int b2l_max77705_top_write(uint8_t reg, uint8_t value);
/* iokit/Kernel/arm/B2LSound.cpp: the announcement to iOS taken back */
extern void b2l_haptics_retract(void);
void b2l_haptic_init(void);
int b2l_haptic_mode(void);
void b2l_haptic_audio_restarts(void);
void b2l_haptic_quiesce(void);

#define PWM_PA                  0x10510000ull
#define PWM_TCFG0               0x00
#define PWM_TCFG1               0x04
#define PWM_TCON                0x08
#define PWM_TCNTB1              0x18
#define PWM_TCMPB1              0x1C
#define TCON1_START             (1u << 8)
#define TCON1_UPDATE            (1u << 9)
#define TCON1_INVERT            (1u << 10)
#define TCON1_RELOAD            (1u << 11)
#define OSC_HZ                  26000000u
/* PERIC0's clocks (the 9820's offsets: the S9's gate is at another place), as b2l_torch_model.h has the GPIO's */
#define CMU_PERIC0_PA           0x10400000ull
#define CMU_GATE_GPIO           0x2018
#define CMU_GATE_PWM            0x2020
#define CMU_QCH_GPIO            0x3008
#define CMU_QCH_PWM             0x3014
#define CMU_GATE_ON             ((1u << 20) | (1u << 21))       /* manual, open */
#define CMU_QCH_ON              3u
/* PERIC0's pins: CON, then DAT at +4. GPG1 is shared since round 144 (its pin 0 is the audio codec's reset, which the
 * microphones move while the motor may run: B2LMic.h), so it changes only through b2l_pins_rmw; GPP3 is the motor's alone */
#define GPIO_PERIC0_PA          0x10430000ull
#define GPP3                    0x060           /* pin 1: the PWM's output (function 2, TOUT1) */
#define GPG1                    0x0A0           /* pin 7: the motor's boost, an output */
#define TOUT1_PIN               1
#define BOOST_PIN               7
#define TICK_US                 2000u           /* the thread's step while the motor may run */

static int mode;                                /* b2l_haptics=: 0 off, 1 the motor, 2 a dry run */
static bool started;                            /* /dev/hakios-haptic made and the motor's thread running */
static vm_offset_t pwm, cmu, gpio;
static uint32_t pwm_count;
static bool motor_tried, motor_ready, motor_broken, motor_on;
static volatile bool stopped;                   /* the phone is being turned off: the motor stays still */
static volatile bool retract;                   /* audiomxd keeps starting again: take the announcement back */
static volatile uint64_t heard_us;
static volatile uint32_t heard_peak;
static volatile uint32_t writes;
static struct max77705_haptic_state st;
static int wake_event;

static uint64_t
now_us(void)
{
	uint64_t ns = 0;

	absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
	return ns / NSEC_PER_USEC;
}

static inline uint32_t
reg_get(vm_offset_t base, uint32_t off)
{
	return *(volatile uint32_t *)(base + off);
}

static inline void
reg_put(vm_offset_t base, uint32_t off, uint32_t value)
{
	*(volatile uint32_t *)(base + off) = value;
	__asm__ volatile("dsb oshst" ::: "memory");
}

/* ---- the chip ------------------------------------------------------------------------------------------------- */

static int
bus_read(__unused void *ctx, uint8_t addr, uint8_t reg, uint8_t *value)
{
	return addr == MAX77705_HAPTIC_TOP ? b2l_max77705_top_read(reg, value) : -1;
}

static int
bus_write(__unused void *ctx, uint8_t addr, uint8_t reg, uint8_t value)
{
	return addr == MAX77705_HAPTIC_TOP ? b2l_max77705_top_write(reg, value) : -1;
}

/* the bits of `mask` of a top-block register set to `value`, read back; false (and no motor for the boot) if not */
static bool
motor_bits(uint8_t reg, uint8_t mask, uint8_t value)
{
	const struct max77705_haptic_bus b = { .ctx = NULL, .read = bus_read, .write = bus_write };
	uint8_t was = 0, now = 0;
	int r;

	if (motor_broken) {
		return false;
	}
	r = max77705_haptic_set_bits(&b, MAX77705_HAPTIC_TOP, reg, mask, value, &was, &now);
	if (r != MAX77705_HAPTIC_OK) {
		printf("B2L HAPTIC: register 0x%02x bits 0x%02x to 0x%02x: %s (read 0x%02x, then 0x%02x): no motor for this boot\n",
		    reg, mask, value & mask, r == MAX77705_HAPTIC_REFUSED ? "refused" : r == MAX77705_HAPTIC_BUS ? "bus error" :
		    "did not read back", was, now);
		motor_broken = true;
		return false;
	}
	return true;
}

/* ---- the PWM and the boost ------------------------------------------------------------------------------------ */

static void
pwm_duty(uint32_t strength)
{
	uint32_t tcntb = 0, tcmpb = 0;

	if (max77705_haptic_pwm(strength, pwm_count, &tcntb, &tcmpb)) {
		reg_put(pwm, PWM_TCNTB1, tcntb);
		reg_put(pwm, PWM_TCMPB1, tcmpb);
	}
}

static void
boost(bool high)
{
	b2l_pins_rmw((volatile uint32_t *)(gpio + GPG1 + 4), 1u << BOOST_PIN, high ? 1u << BOOST_PIN : 0);
}

static void
motor_go(uint32_t strength)
{
	uint32_t tcon;

	pwm_duty(strength);
	if (motor_on) {
		return;
	}
	boost(true);
	tcon = (reg_get(pwm, PWM_TCON) & ~TCON1_START) | TCON1_UPDATE | TCON1_INVERT;
	reg_put(pwm, PWM_TCON, tcon);
	reg_put(pwm, PWM_TCON, (tcon & ~TCON1_UPDATE) | TCON1_START | TCON1_RELOAD);
	motor_on = true;
	if (!motor_bits(MAX77705_HAPTIC_MCONFIG, MAX77705_HAPTIC_LRA | MAX77705_HAPTIC_ENABLE,
	    MAX77705_HAPTIC_LRA | MAX77705_HAPTIC_ENABLE)) {
		pwm_duty(0);
		reg_put(pwm, PWM_TCON, reg_get(pwm, PWM_TCON) & ~(TCON1_START | TCON1_RELOAD));
		boost(false);
		motor_on = false;
	}
}

static void
motor_still(void)
{
	if (!motor_on) {
		return;
	}
	/* the PWM first (to 50 %, stopped): the motor is still even if the bus then fails */
	pwm_duty(0);
	reg_put(pwm, PWM_TCON, reg_get(pwm, PWM_TCON) & ~(TCON1_START | TCON1_RELOAD));
	boost(false);
	(void)motor_bits(MAX77705_HAPTIC_MCONFIG, MAX77705_HAPTIC_ENABLE, 0);
	motor_on = false;
}

/* The clocks, the pins, the PWM and the chip's haptic block; false (said) if any of it fails: the motor is never driven. */
static bool
motor_setup(void)
{
	uint32_t tcfg0, tick_hz, tcon;

	pwm = ml_io_map(PWM_PA, 0x1000);
	cmu = ml_io_map(CMU_PERIC0_PA, 0x4000);
	gpio = ml_io_map(GPIO_PERIC0_PA, 0x1000);
	if (pwm == 0 || cmu == 0 || gpio == 0) {
		printf("B2L HAPTIC: a block could not be mapped: no motor\n");
		return false;
	}
	reg_put(cmu, CMU_GATE_GPIO, reg_get(cmu, CMU_GATE_GPIO) | CMU_GATE_ON);
	reg_put(cmu, CMU_QCH_GPIO, reg_get(cmu, CMU_QCH_GPIO) | CMU_QCH_ON);
	reg_put(cmu, CMU_GATE_PWM, reg_get(cmu, CMU_GATE_PWM) | CMU_GATE_ON);
	reg_put(cmu, CMU_QCH_PWM, reg_get(cmu, CMU_QCH_PWM) | CMU_QCH_ON);
	/* channel 1's clock as it is set (timers 0 and 1 share the prescaler: left alone), its own divider 1 */
	tcfg0 = reg_get(pwm, PWM_TCFG0);
	reg_put(pwm, PWM_TCFG1, reg_get(pwm, PWM_TCFG1) & ~(0xfu << 4));
	tick_hz = OSC_HZ / ((tcfg0 & 0xff) + 1);
	pwm_count = max77705_haptic_count(tick_hz);
	if (pwm_count < MAX77705_HAPTIC_MIN_COUNT || (reg_get(pwm, PWM_TCFG1) & (0xfu << 4)) != 0) {
		printf("B2L HAPTIC: the PWM's clock cannot give the motor's period (TCFG0 0x%08x, TCFG1 0x%08x): no motor\n", tcfg0,
		    reg_get(pwm, PWM_TCFG1));
		return false;
	}
	/* still and at 50 % before its pin is the PWM's; the boost low before its pin is an output, and once more after it:
	 * b2l_pins_rmw() leaves out a write that changes nothing, and an input reads as its wire, not as its next level */
	pwm_duty(0);
	tcon = (reg_get(pwm, PWM_TCON) & ~(TCON1_START | TCON1_RELOAD)) | TCON1_UPDATE | TCON1_INVERT;
	reg_put(pwm, PWM_TCON, tcon);
	reg_put(pwm, PWM_TCON, tcon & ~TCON1_UPDATE);
	boost(false);
	b2l_pins_rmw((volatile uint32_t *)(gpio + GPG1), 0xfu << (4 * BOOST_PIN), 1u << (4 * BOOST_PIN));
	boost(false);
	reg_put(gpio, GPP3, (reg_get(gpio, GPP3) & ~(0xfu << (4 * TOUT1_PIN))) | (2u << (4 * TOUT1_PIN)));
	/* the bias on; MCONFIG: an LRA, PWM divided by 128, not enabled (bit 5, the internal PWM, is not ours to touch) */
	if (!motor_bits(MAX77705_HAPTIC_MAINCTRL1, MAX77705_HAPTIC_BIAS, MAX77705_HAPTIC_BIAS) ||
	    !motor_bits(MAX77705_HAPTIC_MCONFIG, MAX77705_HAPTIC_LRA | MAX77705_HAPTIC_ENABLE | MAX77705_HAPTIC_DIV128,
	    MAX77705_HAPTIC_LRA | MAX77705_HAPTIC_DIV128)) {
		return false;
	}
	printf("B2L HAPTIC: the motor is set up: PWM %u ticks of %u Hz a period, strength up to %u of 10000, runs cut at %u ms\n",
	    pwm_count, tick_hz, max77705_haptic_cap(st.cap), max77705_haptic_run_ms(st.run_ms));
	return true;
}

/* ---- the thread: sleeps while nothing is played, steps every 2 ms while the motor may run ------------------- */

/* one step at `now`: what the motor does; true while it may run or iOS has just played */
static bool
haptic_step_now(uint64_t now)
{
	const uint64_t heard = __atomic_load_n(&heard_us, __ATOMIC_ACQUIRE);
	uint32_t strength = 0;
	const int a = max77705_haptic_step(&st, now, heard, heard_peak, &strength);

	if (a == MAX77705_HAPTIC_GO && mode == 1 && !stopped) {
		if (!motor_tried) {
			motor_tried = true;
			motor_ready = motor_setup();
		}
		if (motor_ready && !motor_broken) {
			motor_go(strength);
		}
	} else {
		motor_still();          /* nothing when the motor is not on (a dry run never turns it on) */
	}
	return st.on || (heard != 0 && heard <= now && now - heard < MAX77705_HAPTIC_ACTIVE_US);
}

static void __attribute__((noreturn))
haptic_thread(__unused void *arg, __unused wait_result_t result)
{
	uint32_t runs_said = 0, lines = 0;
	uint64_t line_at = 0;
	bool retracted = false;

	for (;;) {
		const uint64_t heard = __atomic_load_n(&heard_us, __ATOMIC_ACQUIRE), now = now_us();
		const bool busy = haptic_step_now(now);

		if (retract && !retracted) {
			retracted = true;
			b2l_haptics_retract();
		}
		if (st.runs != runs_said && now >= line_at && lines < 60) {
			/* the first run, then at most a line a minute that had one, sixty in all */
			printf("B2L HAPTIC: %u writes from iOS so far, %u runs %s, %u cut\n", writes, st.runs,
			    mode == 2 ? "would buzz (b2l_haptics=2)" : motor_ready && !motor_broken ? "felt" : "not felt (no motor)", st.cuts);
			runs_said = st.runs;
			line_at = now + 60000000ull;
			lines++;
		}
		if (busy) {
			delay_for_interval(TICK_US, NSEC_PER_USEC);
			continue;
		}
		assert_wait((event_t)&wake_event, THREAD_UNINT);
		if (__atomic_load_n(&heard_us, __ATOMIC_ACQUIRE) != heard || (retract && !retracted)) {
			clear_wait(current_thread(), THREAD_AWAKENED);
		} else {
			(void)thread_block(THREAD_CONTINUE_NULL);
		}
	}
}

/* ---- /dev/hakios-haptic ----------------------------------------------------------------------------------------- */

/* From the audio server's I/O thread: never waits. */
static int
haptic_write(__unused dev_t dev, struct uio *uio, __unused int ioflag)
{
	int16_t samples[256];
	int error = 0;

	while (uio_resid(uio) >= 2) {
		user_ssize_t bytes = uio_resid(uio);
		uint32_t peak;

		bytes = bytes > (user_ssize_t)sizeof(samples) ? (user_ssize_t)sizeof(samples) : bytes & ~(user_ssize_t)1;
		if ((error = uiomove((caddr_t)samples, (int)bytes, uio)) != 0) {
			break;
		}
		writes++;
		peak = max77705_haptic_peak(samples, (uint32_t)(bytes / 2));
		if (peak > MAX77705_HAPTIC_SILENT_BELOW) {
			heard_peak = peak;
			__atomic_store_n(&heard_us, now_us(), __ATOMIC_RELEASE);
			thread_wakeup((event_t)&wake_event);
		}
	}
	return error;
}

static int
haptic_open(__unused dev_t dev, __unused int flags, __unused int type, __unused struct proc *p)
{
	return 0;
}

static int
haptic_close(__unused dev_t dev, __unused int flags, __unused int type, __unused struct proc *p)
{
	return 0;
}

static const struct cdevsw haptic_cdevsw = {
	.d_open = haptic_open, .d_close = haptic_close, .d_read = eno_rdwrt, .d_write = haptic_write,
	.d_ioctl = eno_ioctl, .d_stop = eno_stop, .d_reset = eno_reset, .d_ttys = NULL, .d_select = eno_select,
	.d_mmap = eno_mmap, .d_strategy = eno_strat, .d_reserved_1 = eno_getc, .d_reserved_2 = eno_putc, .d_type = 0,
};

/* ---- start --------------------------------------------------------------------------------------------------- */

/* b2l_haptics= as every part of the port takes it (B2LSound.cpp asks too): anything but 0 and 2 is the motor */
int
b2l_haptic_mode(void)
{
	int v = 1;

	(void)PE_parse_boot_argn("b2l_haptics", &v, sizeof(v));
	return v == 0 || v == 2 ? v : 1;
}

void
b2l_haptic_init(void)
{
	uint32_t v = 0;
	thread_t thread;
	int major;

	mode = b2l_haptic_mode();
	if (mode == 0 || started) {
		return;
	}
	(void)PE_parse_boot_argn("b2l_haptics_max", &v, sizeof(v));
	st.cap = max77705_haptic_cap(v);
	v = 0;
	(void)PE_parse_boot_argn("b2l_haptics_ms", &v, sizeof(v));
	st.run_ms = max77705_haptic_run_ms(v);
	/* the thread first: without it what iOS plays would go nowhere, and the plug-in says so when there is no device */
	if (kernel_thread_start(haptic_thread, NULL, &thread) != KERN_SUCCESS) {
		printf("B2L HAPTIC: no thread: no /dev/hakios-haptic\n");
		return;
	}
	thread_deallocate(thread);
	started = true;
	major = cdevsw_add(-1, &haptic_cdevsw);
	if (major < 0 || devfs_make_node(makedev(major, 0), DEVFS_CHAR, UID_ROOT, GID_WHEEL, 0666, "hakios-haptic") == NULL) {
		printf("B2L HAPTIC: /dev/hakios-haptic could not be made\n");
		return;
	}
	printf("B2L HAPTIC: /dev/hakios-haptic made (%s)\n",
	    mode == 1 ? "the motor, set up when iOS first plays on it" : "b2l_haptics=2: a dry run, the motor never driven");
}

/* audiomxd has started four times in a row, each soon after the last (b2l_exec_devices.h): the haptic server is suspected */
void
b2l_haptic_audio_restarts(void)
{
	if (started && !retract) {
		printf("B2L HAPTIC: audiomxd keeps starting again: iOS is no longer told of a motor for this boot\n");
		retract = true;
		thread_wakeup((event_t)&wake_event);
	}
}

/* The phone goes off (B2LPower.cpp): the PWM stopped and the boost low at once; no bus here, the battery's is being handed over. */
void
b2l_haptic_quiesce(void)
{
	stopped = true;
	if (motor_ready) {
		reg_put(pwm, PWM_TCON, reg_get(pwm, PWM_TCON) & ~(TCON1_START | TCON1_RELOAD));
		boost(false);
	}
}
