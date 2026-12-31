// SPDX-License-Identifier: APSL-2.0
/*
 * S10 port, round 136: the Galaxy S10's sensor hub: the accelerometer, the gyroscope, the magnetometer and the barometer
 * as iOS's own sensors, and the interface turned with the phone.
 *
 * The sensors hang on a Broadcom BCM47752 (satellite navigation and a small processor in one chip), on an SPI bus of the
 * Exynos. At every start the chip runs its ROM and is given its program, Samsung's, from the kernel image's slot
 * (ssp/b2l_shub_slot.h, filled on the owner's computer; an empty slot: nothing of this runs).
 *
 * From Scion-Project/scion-kernel (main at b5d1759), whose drivers/ is under the Apple Public Source License 2.0:
 * drivers/input/ssp/hakios.ssp_{power,link,fw,proto,screen}.c and drivers/soc/exynos/hakios.exynos_spi.c, seen running
 * on a Galaxy S9. MODIFIED on 22 December 2026 and put in one file: the frames, the packets and their acknowledgements,
 * the sync with the ROM, the program's writing and the sensors' protocol are theirs. What is this phone's own, read as
 * facts in Samsung's kernel for it, in its device tree and on the phone itself:
 *   - the bus (USI16, spi@10970000, in PERIC1), its clocks and all the pins; the clock is the 26 MHz oscillator, so the
 *     wire runs at 6.5 MHz whatever CMU_TOP does (Samsung: up to 25);
 *   - the supply, LDO21 of the PMIC, is looked at before every start and switched on when nobody has (round 144: after a
 *     real power-on it is off; ssp/b2l_hub_supply.h); the bus's pins and AP_SLEEP wait for it; between two starts the
 *     chip is only held in standby, and a hub given up for good has its supply taken back if it was switched on here;
 *   - what the hub is told of the board: positions, thermistor, the magnetometer's matrix;
 *   - the sizes of the samples (ssp/hakios.bcm_shub.h).
 * And of this tree: sensors run only while somebody listens, slower or not at all with the screen dark; the phone's
 * orientation is worked out here and handed out on /dev/hakios-orientation, one number each time it changes, to the
 * library in backboardd (userspace/b2l-orientation.c), which therefore sleeps until the phone is turned; no console, no
 * raw device. The chip's other half, the satellite receiver, is ssp/b2l_shub_gnss.h's: off without b2l_gnss=1.
 *
 * A pin bank has no "set" register, and two of the hub's banks are other drivers' too (the amplifiers' bus on GPH0, the
 * Wi-Fi chip's power on GPG0): every change of a shared bank goes through b2l_pins_rmw() here.
 *
 * Boot arguments: b2l_shub=0 leaves the hub alone; b2l_shub_ldo=0 only looks at its supply; b2l_shub_hid= the sensors iOS
 * is given (1 accelerometer, 2 gyroscope, 4 magnetometer, 8 barometer, 0x10 light, 0x20 proximity; all by
 * itself; the light sensor runs while the screen is lit, the proximity sensor's lamp only while iOS wants it active); b2l_shub_turn=1 swaps the two landscapes, =2 leaves the orientation out. Log lines start with "B2L SHUB:".
 * b2l_motion= who is told that iOS's motion frameworks have sensors here (1 the apps, 2 locationd, 3 by itself): the
 * library in the apps (userspace/b2l-motion.h) reads the sysctl kern.b2l_sensors, the sensors in bits 0 to 3 and this
 * argument in bits 8 and 9; it is 0 until the hub has started and its sensors are known, and again when it is given up.
 * b2l_motion_early=0: locationd is told at the fourth minute in every start, and started again for it (tell_early()).
 * b2l_gnss=0 leaves the satellite receiver alone (docs/location.md).
 * b2l_shub_irq=0: the hub's line, HOST_REQ, is looked at every few milliseconds, as until round 177. Else the thread sleeps until
 * the line rises, by its interrupt (iokit/Kernel/arm/B2LWakePins.h), or until somebody calls: in the dark with every sensor off that
 * was four looks a second all night, for a hub that counts the steps by itself and says so when there were some.
 * b2l_raise= the hub's gestures that wake the phone when it is raised (1 "wake up motion", 2 "pick up", 3 by itself; 0: there is
 * no such thing, and Settings has no switch for it). Nothing of it runs until that switch is on (docs/raise-to-wake.md).
 */
#if defined(ARM64_BOARD_CONFIG_B2L)
#include <kern/clock.h>
#include <kern/locks.h>
#include <kern/sched_prim.h>
#include <kern/thread.h>
#include <libkern/libkern.h>
#include <mach/mach_time.h>
#include <mach/mach_types.h>
#include <mach/thread_act.h>
#include <miscfs/devfs/devfs.h>
#include <pexpert/pexpert.h>
#include <sys/conf.h>
#include <sys/errno.h>
#include <sys/fcntl.h>
#include <sys/kauth.h>
#include <sys/mount.h>
#include <sys/param.h>
#include <sys/proc.h>
#include <sys/sysctl.h>
#include <sys/systm.h>
#include <sys/uio.h>
#include <sys/vnode.h>
#include <sys/vnode_if.h>
#include <arm64/b2l_diag.h>
#include "mfc/b2l_mfc_mark.h"
#include "ssp/b2l_shub_model.h"
#include "ssp/b2l_moving.h"
#include "ssp/b2l_steps.h"
#include "ssp/b2l_raise.h"
#include "ssp/b2l_shub_slot.h"
#include "ssp/b2l_hub_supply.h"
#include "ssp/b2l_shub_told.h"
extern void thread_set_thread_name(thread_t, const char *);
/* a service nobody waits for: on the small cores, unless they are full (osfmk/arm64/b2l_acpm_dvfs.c; b2l_light=0) */
extern void b2l_light_thread(thread_t);

extern vm_offset_t ml_io_map(vm_offset_t phys_addr, vm_size_t size);
extern void delay(int usec);
extern void IOSleep(unsigned milliseconds);
extern void b2l_sha256(const void *, size_t, uint8_t[32]);
/* iokit/Kernel/arm/hid/B2LHIDSensors.h: the services made (bits by B2L_SENSOR_*), and one event of one of them */
extern void b2l_hid_sensors_publish(uint32_t mask);
extern void b2l_hid_sensor(int sensor, uint64_t time, const int32_t v[3]);
extern void b2l_hid_steps(uint64_t time, const uint8_t *message, uint32_t bytes);
/* iokit/Kernel/arm/B2LMali.cpp, which has the PMIC's channel: b2l_hub_supply.h's questions and answers; `was` and `is` the
 * register */
extern int b2l_hub_supply(int what, uint8_t *was, uint8_t *is);
/* bsd/kern/b2l_sandbox.c: how long the Home Screen's program has lived (0: there is none); locationd is ended, and launchd
 * starts it again: how many there were */
extern uint64_t b2l_home_screen_seconds(void);
/* iokit/Kernel/arm/B2LWakePins.h: asleep until the pin is high, somebody calls, or the time is over; its interrupt has been seen; it is
 * only looked at */
extern bool b2l_wake_pin_wait(unsigned pin, uint32_t ms);
extern void b2l_wake_pin_kick(unsigned pin);
extern bool b2l_wake_pin_tells(unsigned pin);
extern bool b2l_wake_pin_dead(unsigned pin);
extern int b2l_locationd_end(void);
extern void b2l_sleep_end(const char *why);             /* iokit/Kernel/arm/B2LSleep.h: the programs, stopped, go on */

void b2l_pins_rmw(volatile uint32_t *reg, uint32_t mask, uint32_t value);
void b2l_pins_low(volatile uint32_t *bank, unsigned pin);
void b2l_shub_init(void);
void b2l_shub_screen(int on);
void b2l_shub_interval(int sensor, uint32_t interval_us);
void b2l_shub_quiesce(void);
int b2l_shub_tells_locationd(void);
void b2l_shub_locationd_started(void);
int b2l_shub_raise_can(void);
void b2l_shub_raise_want(int on);
int b2l_shub_raise_wait(uint32_t *number);

#define say(...)                b2l_diag_record("B2L SHUB: " __VA_ARGS__)

/* PERIC1's clocks: the bus's gates, its divider, the choice of its source */
#define CMU_PERIC1_PA           0x10800000ull
#define CMU_SIZE                0x4000
#define CMU_BUS_MUX             0x02A0          /* bit 4: CMU_TOP's clock rather than the oscillator's; bit 7: busy */
#define CMU_BUS_DIV             0x1830          /* [3:0] ratio - 1; bit 16: busy */
#define CMU_GATE_BUS_RESET      0x2080
#define CMU_GATE_BUS_CLOCK      0x2108
#define CMU_GATE_BUS_PCLK       0x210C
#define CMU_QCH_BUS             0x3070
#define CMU_GATE_ON             ((1u << 20) | (1u << 21))       /* manual, open */
#define USI16_MODE_PA           0x10821048ull   /* 2: the block is an SPI */
#define USI_MODE_SPI            2u
#define SPI_PA                  0x10970000ull

#define CH_CFG                  0x00
#define  CH_TXCH_ON             (1u << 0)
#define  CH_RXCH_ON             (1u << 1)
#define  CH_CPHA                (1u << 2)
#define  CH_CPOL                (1u << 3)
#define  CH_SW_RST              (1u << 5)
#define MODE_CFG                0x08
#define  MODE_TRAILCNT          (0x3ffu << 19)
#define SLAVE_SEL               0x0C
#define INT_EN                  0x10
#define STATUS                  0x14
#define TX_DATA                 0x18
#define RX_DATA                 0x1C
#define PACKET_CNT              0x20
#define PENDING_CLR             0x24
#define  PND_ALL                0x1e
#define SWAP_CFG                0x28
#define FB_CLK                  0x2C
#define USI_CON                 0xC4
#define FIFO_LEVEL              0x7fu           /* a FIFO of 64 */
#define FIFO_LOAD               32u             /* half of it: the receive side never fills */

/* the pins; a bank is CON, DAT, PUD, DRV */
#define GPIO_PERIC1_PA          0x10830000ull
#define GPIO_PERIC0_PA          0x10430000ull
#define GPIO_ALIVE_PA           0x15850000ull
#define GPH0                    0x0E0           /* PERIC1: 0-3 the bus, 6 and 7 the amplifiers' */
#define GPG0                    0x080           /* PERIC0: 2 NSTDBY; the Wi-Fi chip's power beside it */
#define PIN_NSTDBY              2
#define GPG4                    0x0E0           /* PERIC0: 1 MCU_REQ, 2 MCU_RESP */
#define PIN_MCU_REQ             1
#define PIN_MCU_RESP            2
#define GPA0                    0x000           /* ALIVE: 5 AP_SLEEP, high while the phone runs */
#define PIN_AP_SLEEP            5
#define GPA1                    0x020           /* ALIVE: 7 HOST_REQ, high while the hub has something */
#define PIN_HOST_REQ            7
#define WAKE_HOST_REQ           15u             /* the same among the pins that wake: gpa0-0 is 0 */
#define PIN_CON                 0x0
#define PIN_DAT                 0x4
#define PIN_PUD                 0x8

/* what the board's device tree says of the sensors */
#define AP_TYPE                 1
#define AP_REVISION             26              /* the boot line's; the tree's ssp-ap-rev, 1, is read by nobody: that was a prototype with other glass */
#define ACCEL_POSITION          4
#define MAG_POSITION            7
static const uint8_t thermistor[4] = { 0x41, 0x04, 0x4a, 0x04 };        /* up 0x0441, sub 0x044a */
static const uint8_t mag_matrix[27] = {
	0x69, 0x53, 0xba, 0x25, 0x91, 0x0a, 0x00, 0xdb, 0xd3, 0x37, 0x5f, 0xee, 0xe1, 0x19,
	0x00, 0xa8, 0xff, 0x6c, 0x86, 0x07, 0xbf, 0xfd, 0x5c, 0x63, 0x0a, 0x99, 0x1c
};

#define START_AFTER_MS          40000u          /* after the device was made: iOS has started, the first Wi-Fi join is over */
#define LOCK_TRIES              1000000u
#define NSTDBY_LOW_MS           20
#define AFTER_POWER_MS          50
#define AUTOBAUD_BYTES          36
#define AUTOBAUD_MS             100
#define SYNC_TRIES              6
#define SYNC_EVERY_MS           100
#define AUTOBAUD_TRIES          5
#define VERSION_MS              250
#define VERSION_TRIES           5
#define RELIABLE_MS             500
#define RELIABLE_TRIES          10
#define START_MS                40
#define SSP_MS                  400
#define UNHEARD_MOST            3
#define TIME_MS                 20
#define INIT_DONE_MS            1000
#define ACK_EVERY               100
#define LIGHT_LATE_MS           150             /* iOS waits 250 ms for the light's first reading, then takes a warm white of its own */
#define LIGHT_OLD_MS            600000          /* a reading older than this says nothing of the room */
#define WAKE_SETTLE_MS          2000            /* the screen dark this long before the hub hears of it */
#define SILENT_MS               5000            /* an accelerometer that is on and says nothing this long: start again */
#define STARTS_MOST             3               /* in a row; then a rest */
#define REST_MS                 60000
#define RESTS_MOST              3
#define RAN_WELL_MS             600000          /* a hub that ran this long has all its starts again */
#define SUPPLY_MS               50              /* the rail's rise, and the chip's own start */
#define TELL_HOME_S             240             /* SpringBoard has lived this long: the start and its rush are over */
#define TELL_LOOK_MS            5000            /* how often that is asked */
#define TELL_LASTS_MS           120000          /* the phone has lived this long with it: the mark becomes "done" */
#define EARLY_STARTS_MOST       2u              /* locationd told at its first start: more starts in that time are too many */
#define COEF_AGAIN_MS           2500
#define TRY_LASTS_MS            5000            /* the mark on the disk becomes "done" after this much running */
#define TEXTS_SAID              24
#define TURNS_SAID              24
#define FIELDS_SAID             12
#define TWISTS_SAID             6u              /* lots of steps that told nothing of the gyroscope's axes */
#define GESTURES_SAID           12u

/* Filled by the script; volatile, because a compiler sees only zeros here. */
__attribute__((used, aligned(16)))
volatile struct b2l_shub_slot b2l_shub_slot_image = { B2L_SHUB_SLOT_MAGIC_INIT, 0, 0, { 0 }, { 0 } };

static vm_offset_t cmu, usi, spi, gpio1, gpio0, alive;
static uint32_t given = B2L_SENSORS_DEFAULT, turning, supply = 1;
static uint32_t motion = 3;                             /* b2l_motion= */
static uint32_t early = 1;                              /* b2l_motion_early= */
static bool early_told;                                 /* locationd is told since the start of the phone */
static bool all_there;                                  /* the hub runs and has the four sensors that are promised */
static uint32_t with_library;                           /* the starts of locationd that had the library */
static int sensors_told;                                /* kern.b2l_sensors */
static bool locationd_due;                              /* its next start is with the library */
static uint64_t told_at;                                /* its mark is open since then; 0: it is not */
static bool supply_ours;                                /* LDO21 was off and this driver switched it on */
static volatile uint32_t interval_us[B2L_SENSORS];      /* what iOS last asked of each */
static volatile bool stopped;                           /* the phone is being turned off */
static volatile uint64_t dark_since_ms;                 /* 0: the screen is lit */
static volatile bool screen_came;                       /* it has just been lit, or iOS asks for something else: the thread is to look at once */
static uint32_t by_pin = 1;                             /* b2l_shub_irq= */
static volatile uint64_t light_asked_ms;                /* iOS wants the light since then and has had no reading; 0: it has */
static uint64_t light_at_ms;                            /* the last reading and when; 0: none yet */
static int32_t light_last[3];
static bool light_old_sent;                             /* for want of a new one, once each time it asks */
static uint8_t kernel_digest[32];
static struct b2l_shub_cal cal;                         /* what the hub learned: b2l_shub_told.h */
static bool cal_new;                                    /* more than the disk has */
static uint64_t cal_after_ms;                           /* not written before this */
static uint64_t panel_now, panel_told;                  /* brightness << 32 | the dark part, 1/10000; 0: not known, not told */
static uint32_t raise_kinds = B2L_RAISE_DEFAULT;        /* b2l_raise= */
static volatile bool raise_can;                         /* the hub has such a gesture, or is not known yet not to */
static volatile bool raise_asked;                       /* SpringBoard's switch */
static struct b2l_raise lift;                           /* the hub's thread's */
static volatile bool lift_changed;                      /* what the hub is to look for is another now */

static LCK_GRP_DECLARE(shub_grp, "b2l_shub");
static LCK_SPIN_DECLARE(pins_lock, &shub_grp);
static LCK_MTX_DECLARE(turn_lock, &shub_grp);           /* the orientation: the hub's thread and the device's reader */
static int turn_now, turn_told;
static LCK_MTX_DECLARE(raise_lock, &shub_grp);          /* the raises: the hub's thread and SpringBoard's reader */
static uint32_t raise_number, raise_told;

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

static uint64_t
now_ms(void)
{
	uint64_t ns = 0;

	absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
	return ns / NSEC_PER_MSEC;
}

static uint64_t
deadline(uint32_t n, uint32_t scale)
{
	uint64_t at = 0;

	clock_interval_to_deadline(n, scale, &at);
	return at;
}

/* ---- the pins ------------------------------------------------------------------------------------------------- */

/*
 * A register of a pin bank, some bits of it changed, in one hold of the one lock every driver of a shared bank uses. It
 * is asked for a bounded number of times: nobody holds it for longer than a read and a write, so a lock that cannot be
 * had is held by a processor that was stopped (a restart stops the others where they are), and waiting would hang that.
 */
static boolean_t
pins_hold(void)
{
	boolean_t held = FALSE;

	for (uint32_t tries = 0; tries < LOCK_TRIES && !held; tries++) {
		held = lck_spin_try_lock(&pins_lock);
	}
	return held;
}

/* (written even when nothing seems to change: of a pin that is an input the data register reads the wire, not the level it
 * is going to have as an output) */
void
b2l_pins_rmw(volatile uint32_t *reg, uint32_t mask, uint32_t value)
{
	const boolean_t held = pins_hold();

	reg_put((vm_offset_t)reg, 0, (reg_get((vm_offset_t)reg, 0) & ~mask) | (value & mask));
	if (held) {
		lck_spin_unlock(&pins_lock);
	}
}

/*
 * A wire of a bus moved by hand, pulled down: the pin's level first, then the pin an output, in one hold of the lock. The
 * level is told every time. A bank has one data register for its eight pins: whoever changes a pin of it writes all of
 * them as they read, and a wire that is let go reads high. Told low once, as it was, such a pin drove its wire up after
 * that: the iris's bus, on two pins of GPH0, silenced the loudspeakers' on two others (round 156, boots 163 to 166).
 */
void
b2l_pins_low(volatile uint32_t *bank, unsigned pin)
{
	const boolean_t held = pins_hold();

	reg_put((vm_offset_t)bank, PIN_DAT, reg_get((vm_offset_t)bank, PIN_DAT) & ~(1u << pin));
	reg_put((vm_offset_t)bank, PIN_CON, (reg_get((vm_offset_t)bank, PIN_CON) & ~(0xfu << (4 * pin))) | 1u << (4 * pin));
	if (held) {
		lck_spin_unlock(&pins_lock);
	}
}

static void
pin_field(vm_offset_t bank, uint32_t reg, unsigned pin, uint32_t value)
{
	b2l_pins_rmw((volatile uint32_t *)(bank + reg), 0xfu << (4 * pin), value << (4 * pin));
}

static void
pin_set(vm_offset_t bank, unsigned pin, bool high)
{
	b2l_pins_rmw((volatile uint32_t *)(bank + PIN_DAT), 1u << pin, high ? 1u << pin : 0);
}

/* an output: the level first, so that it never drives the other one */
static void
pin_out(vm_offset_t bank, unsigned pin, bool high)
{
	pin_set(bank, pin, high);
	pin_field(bank, PIN_CON, pin, 1);
}

static bool
host_req(void)
{
	return ((reg_get(alive, GPA1 + PIN_DAT) >> PIN_HOST_REQ) & 1) != 0;
}

/* ---- the bus: Scion's Exynos SPI master, polled, the chip select by hand ---------------------------------------- */

static void
bus_flush(void)
{
	const uint32_t ch = reg_get(spi, CH_CFG) & ~(CH_TXCH_ON | CH_RXCH_ON);
	const uint64_t end = deadline(1, NSEC_PER_MSEC);

	reg_put(spi, PACKET_CNT, 0);
	reg_put(spi, CH_CFG, ch);
	reg_put(spi, CH_CFG, ch | CH_SW_RST);
	while (((reg_get(spi, STATUS) >> 6) & FIFO_LEVEL) != 0 && mach_absolute_time() < end) {
	}
	while (((reg_get(spi, STATUS) >> 15) & FIFO_LEVEL) != 0 && mach_absolute_time() < end) {
		(void)reg_get(spi, RX_DATA);
	}
	reg_put(spi, CH_CFG, ch);
	reg_put(spi, PENDING_CLR, PND_ALL);
	reg_put(spi, PENDING_CLR, 0);
}

static bool
bus_start(void)
{
	static const uint16_t gates[] = { CMU_GATE_BUS_PCLK, CMU_GATE_BUS_CLOCK, CMU_GATE_BUS_RESET };
	uint64_t end;

	for (unsigned i = 0; i < sizeof(gates) / sizeof(gates[0]); i++) {
		reg_put(cmu, gates[i], reg_get(cmu, gates[i]) | CMU_GATE_ON);
		if ((reg_get(cmu, gates[i]) & CMU_GATE_ON) != CMU_GATE_ON) {
			say("a gate of the bus's clocks stays shut (%04x: %08x): the block is not touched\n", gates[i], reg_get(cmu, gates[i]));
			return false;
		}
	}
	reg_put(cmu, CMU_QCH_BUS, reg_get(cmu, CMU_QCH_BUS) | 3);
	reg_put(cmu, CMU_BUS_MUX, reg_get(cmu, CMU_BUS_MUX) & ~(1u << 4));
	reg_put(cmu, CMU_BUS_DIV, reg_get(cmu, CMU_BUS_DIV) & ~0xfu);
	end = deadline(1, NSEC_PER_MSEC);
	while (((reg_get(cmu, CMU_BUS_MUX) & (1u << 7)) != 0 || (reg_get(cmu, CMU_BUS_DIV) & (1u << 16)) != 0) && mach_absolute_time() < end) {
	}
	reg_put(usi, USI16_MODE_PA & 0xfff, USI_MODE_SPI);
	reg_put(spi, USI_CON, 0);                               /* its reset value holds the block in reset */
	reg_put(spi, SLAVE_SEL, 1);                             /* nobody selected, by hand */
	reg_put(spi, INT_EN, 0);
	reg_put(spi, MODE_CFG, 0);
	reg_put(spi, PACKET_CNT, 0);
	reg_put(spi, SWAP_CFG, 0);
	reg_put(spi, CH_CFG, CH_CPOL | CH_CPHA);
	reg_put(spi, MODE_CFG, MODE_TRAILCNT);                  /* bytes, no DMA */
	reg_put(spi, FB_CLK, 0);
	bus_flush();
	say("bus: clocks mux %08x divider %08x, mode %x, pins as found %08x\n", reg_get(cmu, CMU_BUS_MUX), reg_get(cmu, CMU_BUS_DIV),
	    reg_get(usi, USI16_MODE_PA & 0xfff), reg_get(gpio1, GPH0 + PIN_CON));
	return true;
}

static uint8_t txf[SHUB_SSI_FRAME + 8], rxf[SHUB_SSI_FRAME + 8];
static uint32_t bus_errors;

/* txf's first bytes out, as many back into rxf */
static bool
xfer(uint32_t len)
{
	uint32_t done = 0;

	reg_put(spi, SLAVE_SEL, 0);
	while (done < len) {
		const uint32_t n = len - done > FIFO_LOAD ? FIFO_LOAD : len - done;
		const uint64_t end = deadline(10, NSEC_PER_MSEC);
		uint32_t got = 0;

		bus_flush();
		for (uint32_t i = 0; i < n; i++) {
			reg_put(spi, TX_DATA, txf[done + i]);
		}
		reg_put(spi, CH_CFG, reg_get(spi, CH_CFG) | CH_TXCH_ON | CH_RXCH_ON);
		while (got < n) {
			if (((reg_get(spi, STATUS) >> 15) & FIFO_LEVEL) != 0) {
				rxf[done + got++] = (uint8_t)reg_get(spi, RX_DATA);
			} else if (mach_absolute_time() > end) {
				break;
			}
		}
		reg_put(spi, CH_CFG, reg_get(spi, CH_CFG) & ~(CH_TXCH_ON | CH_RXCH_ON));
		if (got != n) {
			if (bus_errors++ < 3) {
				say("bus: a transfer of %u bytes stopped at %u (status %08x)\n", len, done + got, reg_get(spi, STATUS));
			}
			bus_flush();
			break;
		}
		done += n;
	}
	reg_put(spi, SLAVE_SEL, 1);
	return done == len;
}

/* ---- frames and packets: Scion's hakios.ssp_link.c ---------------------------------------------------------------- */

static struct shub_tl_rx tlrx;
static struct {
	uint8_t tx_seq, tx_rel;                 /* next to send */
	uint8_t rx_seq, rx_rel;                 /* last received */
	bool rx_rel_any, rel_ack_seen, rel_nacked, synced;
	uint8_t rel_acked;
	uint32_t unacked, packets, bad;
} tl;
static struct {                                 /* the acknowledgement owed to the hub, paid once a frame has been read */
	bool want;
	uint16_t flags;
	uint8_t rel;
} owed;
static struct { bool seen; uint32_t asic, rom, patch; } hubver;
static struct shub_ssp_rx ssprx;
static uint8_t last_status;
static uint64_t bytes_in;
static uint32_t look_ms;                        /* the thread's sleep between two looks; 0: loading, 0.5 ms and awake */
static bool hub_fell;                           /* the hub reported an exception of its own, or answers no command any more */
static uint32_t texts_said;

static bool pay_ack(void);
static void handle_packet(const uint8_t *raw, size_t len);
static void ssp_stream(void);
static bool gnss_heard(uint16_t id, const uint8_t *d, uint16_t len);

static void
feed(const uint8_t *p, size_t n)
{
	bytes_in += n;
	for (size_t i = 0; i < n; i++) {
		if (shub_tl_byte(&tlrx, p[i]) == SHUB_TL_PACKET) {
			handle_packet(tlrx.buf, tlrx.len);
		}
	}
}

/* one frame of the hub's */
static bool
ssi_rx(void)
{
	uint32_t len, len2;

	memset(txf, 0, 3);
	txf[0] = SHUB_SSI_RX;
	if (!xfer(3)) {
		return false;
	}
	last_status = rxf[0];
	len = shub_le16(rxf + 1);
	if (len == 0) {
		len = 254;              /* no length: read anyway, as Samsung's driver does */
	}
	if (len > SHUB_SSI_FRAME - 3) {
		len = SHUB_SSI_FRAME - 3;
	}
	memset(txf, 0, (size_t)len + 3);
	txf[0] = SHUB_SSI_RX;
	if (!xfer(len + 3)) {
		return false;
	}
	last_status = rxf[0];
	len2 = shub_le16(rxf + 1);
	feed(rxf + 3, len2 < len ? len2 : len);
	return true;
}

/* m bytes to the hub, what it did not take sent again, three times at most; what it says meanwhile is heard */
static bool
ssi_tx(const uint8_t *p, uint32_t m)
{
	static uint8_t pending[SHUB_SSI_PAYLOAD];
	uint32_t left = m;

	if (m > sizeof(pending)) {
		return false;
	}
	memcpy(pending, p, m);
	if (shub_ssi_room(last_status) != 0 && m > shub_ssi_room(last_status)) {
		IOSleep(1);
	}
	for (int tries = 0; tries < 3 && left > 0; tries++) {
		uint32_t nread, taken;

		txf[0] = SHUB_SSI_TX;
		txf[1] = (uint8_t)left;
		txf[2] = (uint8_t)(left >> 8);
		memcpy(txf + 3, pending, left);
		txf[3 + left] = 0;
		txf[4 + left] = 0;
		if (!xfer(left + 5)) {
			return false;
		}
		last_status = rxf[0];
		nread = shub_le16(rxf + 1);
		taken = shub_le16(rxf + 3 + left);
		if (nread > 0) {
			feed(rxf + 3, nread < left ? nread : left);
		}
		if (taken >= left) {
			return true;
		}
		memmove(pending, pending + taken, left - taken);
		left -= taken;
	}
	return left == 0;
}

/* one exchange: the hub woken with MCU_REQ, what it has read, then ours written */
static bool
exchange(const uint8_t *p, uint32_t n)
{
	bool ok = true;
	int frames = 0;

	pin_set(gpio0 + GPG4, PIN_MCU_REQ, true);
	IOSleep(1);
	while (ok && host_req() && frames++ < 64) {
		ok = ssi_rx() && pay_ack();
	}
	for (uint32_t at = 0; ok && at < n;) {
		const uint32_t chunk = n - at > SHUB_SSI_PAYLOAD - 8 ? SHUB_SSI_PAYLOAD - 8 : n - at;

		ok = ssi_tx(p + at, chunk) && pay_ack();
		at += chunk;
		while (ok && host_req() && frames++ < 64) {
			ok = ssi_rx() && pay_ack();
		}
	}
	pin_set(gpio0 + GPG4, PIN_MCU_REQ, false);
	return ok;
}

/* `ms` asleep, or until somebody calls; or, once the pin is asked for its interrupt, until the hub has something */
static void
nap(uint32_t ms)
{
	if (by_pin != 0 && !b2l_wake_pin_dead(WAKE_HOST_REQ)) {
		(void)b2l_wake_pin_wait(WAKE_HOST_REQ, ms);
		return;
	}
	assert_wait_timeout((event_t)&screen_came, THREAD_UNINT, ms, NSEC_PER_MSEC);
	(void)thread_block(THREAD_CONTINUE_NULL);
}

/* the hub's line has woken this thread before, so there is no need to look at it */
static bool
line_tells(void)
{
	return by_pin != 0 && b2l_wake_pin_tells(WAKE_HOST_REQ);
}

/* from any thread, after what it is about has been written: the thread is to look at once */
static void
call_thread(void)
{
	if (by_pin != 0) {
		b2l_wake_pin_kick(WAKE_HOST_REQ);
	}
	thread_wakeup((event_t)&screen_came);
}

/* what is left of a pump's time, for a sleep that the hub's line ends; no longer than the look for a light that is late */
static uint32_t
pump_ms(uint64_t end)
{
	const uint64_t now = mach_absolute_time();
	uint64_t ns = 0;

	absolutetime_to_nanoseconds(end > now ? end - now : 0, &ns);
	ns = ns / NSEC_PER_MSEC + 1;
	return light_asked_ms != 0 && !light_old_sent && ns > B2L_SHUB_LATE_MS ? B2L_SHUB_LATE_MS : (uint32_t)ns;
}

/* the hub listened to for `ms`, or until done() is true */
static void
pump(uint32_t ms, bool (*done)(void))
{
	const uint64_t end = deadline(ms, NSEC_PER_MSEC);

	do {
		if (stopped || (done != NULL && done())) {
			return;
		}
		if (host_req()) {
			(void)exchange(NULL, 0);
		} else if (look_ms != 0) {
			nap(line_tells() ? pump_ms(end) : look_ms);
		} else {
			delay(500);
		}
	} while (mach_absolute_time() < end);
}

static bool
send_packet(uint16_t flags, const uint8_t *payload, uint16_t size, bool reliable)
{
	static uint8_t framed[2 * SHUB_TL_MAX + 64];
	struct shub_pkt p = { .seq = tl.tx_seq, .flags = flags, .payload = payload, .size = size };
	size_t n;

	if (!(flags & SHUB_F_INTERNAL)) {
		if (tl.unacked > 0) {
			p.flags |= SHUB_F_ACK;
			p.detail[0] = tl.rx_seq;
			tl.unacked = 0;
		}
		if (reliable) {
			p.flags |= SHUB_F_RELIABLE;
			p.detail[1] = tl.tx_rel;
		}
	}
	n = shub_tl_build(framed, sizeof(framed), &p);
	if (n == 0) {
		return false;
	}
	tl.tx_seq++;
	return exchange(framed, (uint32_t)n);
}

static void
owe(uint16_t flags, uint8_t rel)
{
	owed.want = true;
	owed.flags = flags;
	owed.rel = rel;
}

static bool
pay_ack(void)
{
	struct shub_pkt p = { .seq = tl.tx_seq, .flags = (uint16_t)(SHUB_F_ACK | owed.flags) };
	uint8_t b[32];
	size_t n;

	if (!owed.want) {
		return true;
	}
	owed.want = false;
	p.detail[0] = tl.rx_seq;
	p.detail[2] = owed.rel;
	p.detail[3] = owed.rel;
	tl.unacked = 0;
	n = shub_tl_build(b, sizeof(b), &p);
	if (n == 0) {
		return false;
	}
	tl.tx_seq++;
	return ssi_tx(b, (uint32_t)n);
}

static void
hub_text(const char *what, const uint8_t *d, size_t n)
{
	char text[140];
	size_t k = 0;

	if (texts_said++ >= TEXTS_SAID) {
		return;
	}
	for (size_t i = 0; i < n && k + 1 < sizeof(text); i++) {
		text[k++] = d[i] >= 0x20 && d[i] < 0x7f ? (char)d[i] : '.';
	}
	text[k] = 0;
	say("the hub's %s: %s\n", what, text);
}

static void
deliver_rpcs(const uint8_t *p, size_t n)
{
	size_t at = 0;
	uint16_t id, len;
	const uint8_t *d;
	int r;

	while ((r = shub_rpc_next(p, n, &at, &id, &d, &len)) == 1) {
		if (id != SHUB_RPC_SENSOR_RSP && gnss_heard(id, d, len)) {
			continue;
		}
		switch (id) {
		case SHUB_RPC_VERSION:
			if (len >= 12) {
				hubver.asic = shub_le32(d);
				hubver.rom = shub_le32(d + 4);
				hubver.patch = shub_le32(d + 8);
				hubver.seen = true;
			}
			break;
		case SHUB_RPC_SENSOR_RSP:
			if (len >= 2 && shub_le16(d) <= len - 2) {
				shub_ssp_rx_add(&ssprx, d + 2, shub_le16(d));
				ssp_stream();
			}
			break;
		case SHUB_RPC_EXCEPTION:
		case SHUB_RPC_EXCEPTION_TEXT:
			hub_fell = hub_fell || id == SHUB_RPC_EXCEPTION;
			hub_text("exception", d, len);
			break;
		case SHUB_RPC_LOG:
		case SHUB_RPC_LOG2:
			if (len > 2) {
				hub_text("log", d + 2, (size_t)len - 2);
			}
			break;
		default:
			break;                  /* the satellites' side of the chip: gnss_heard() had it */
		}
	}
	if (r < 0) {
		tl.bad++;
	}
}

static void
handle_packet(const uint8_t *raw, size_t len)
{
	struct shub_pkt p;

	if (shub_tl_parse(raw, len, &p) != SHUB_TL_OK) {
		tl.bad++;
		return;
	}
	tl.packets++;
	if (p.flags & SHUB_F_RELIABLE_ACK) {
		tl.rel_acked = p.detail[2];
		tl.rel_ack_seen = true;
	}
	if (p.flags & SHUB_F_RELIABLE_NACK) {
		tl.rel_nacked = true;
	}
	if (p.flags & SHUB_F_INTERNAL) {
		if (p.size >= 8 && p.payload[0] == SHUB_TLI_SEQ_RESPONSE) {
			tl.tx_seq = (uint8_t)(p.payload[2] + 1);
			tl.tx_rel = (uint8_t)(p.payload[4] + 1);
			tl.rx_seq = p.payload[5];
			tl.rx_rel = (uint8_t)(p.payload[6] - 1);
			tl.rx_rel_any = true;
			tl.synced = true;
		}
		return;
	}
	tl.rx_seq = p.seq;
	if (p.flags & SHUB_F_RELIABLE) {
		const uint8_t rel = p.detail[1];

		if (tl.rx_rel_any && rel == tl.rx_rel) {
			owe(SHUB_F_RELIABLE_ACK, rel);
			return;                 /* heard before */
		}
		if (tl.rx_rel_any && rel != (uint8_t)(tl.rx_rel + 1)) {
			owe(SHUB_F_RELIABLE_NACK, tl.rx_rel);
			return;
		}
		tl.rx_rel = rel;
		tl.rx_rel_any = true;
		owe(SHUB_F_RELIABLE_ACK, rel);
	} else if (p.size > 0 && ++tl.unacked >= ACK_EVERY) {
		owe(0, 0);
	}
	if (p.size > 0) {
		deliver_rpcs(p.payload, p.size);
	}
}

static bool
is_synced(void)
{
	return tl.synced;
}

static bool
autobaud_and_sync(const char *who)
{
	uint8_t burst[AUTOBAUD_BYTES];

	memset(burst, 0x80, sizeof(burst));
	tl.synced = false;
	for (int a = 0; a < AUTOBAUD_TRIES && !stopped; a++) {
		(void)exchange(burst, sizeof(burst));
		pump(AUTOBAUD_MS, NULL);
		for (int s = 1; s <= SYNC_TRIES; s++) {
			const uint8_t req[2] = { SHUB_TLI_SEQ_REQUEST, (uint8_t)s };

			(void)send_packet(SHUB_F_INTERNAL | SHUB_F_IGNORE_SEQID, req, 2, false);
			pump(SYNC_EVERY_MS, is_synced);
			if (tl.synced) {
				return true;
			}
		}
	}
	say("%s does not answer (%llu bytes read, %u packets, %u refused, %u of garbage, status %02x, HOST_REQ %u, MCU_RESP %u)\n", who,
	    bytes_in, tl.packets, tl.bad, tlrx.garbage, last_status, host_req(), (reg_get(gpio0, GPG4 + PIN_DAT) >> PIN_MCU_RESP) & 1);
	return false;
}

static bool
rel_heard(void)
{
	return tl.rel_ack_seen || tl.rel_nacked;
}

/* sent again until the hub has acknowledged it */
static bool
send_reliable(const uint8_t *payload, uint16_t size)
{
	const uint8_t rel = tl.tx_rel;
	bool taken = false;

	for (int t = 0; t < RELIABLE_TRIES && !taken && !stopped; t++) {
		tl.rel_ack_seen = false;
		tl.rel_nacked = false;
		tl.tx_rel = rel;
		if (send_packet(0, payload, size, true)) {
			pump(RELIABLE_MS, rel_heard);
			taken = tl.rel_ack_seen && tl.rel_acked == rel;
		}
	}
	tl.tx_rel = (uint8_t)(rel + 1);
	return taken;
}

static bool
version_seen(void)
{
	return hubver.seen;
}

static bool
ask_version(const char *who)
{
	static const uint8_t req[2] = { SHUB_RPC_VERSION_REQ, 0 };

	hubver.seen = false;
	for (int t = 0; t < VERSION_TRIES && !hubver.seen && !stopped; t++) {
		(void)send_reliable(req, sizeof(req));
		pump(VERSION_MS, version_seen);
	}
	say("%s: %s, chip %08x, ROM %08x, patch level %08x\n", who, hubver.seen ? "answers" : "no version", hubver.asic, hubver.rom,
	    hubver.patch);
	return hubver.seen;
}

static void
link_forget(void)
{
	memset(&tl, 0, sizeof(tl));
	memset(&tlrx, 0, sizeof(tlrx));
	memset(&owed, 0, sizeof(owed));
	memset(&ssprx, 0, sizeof(ssprx));
}

/* ---- the program ------------------------------------------------------------------------------------------------- */

static bool
load_program(void)
{
	static uint8_t body[4 + 2 + SHUB_PATCH_MAX_RECORD], pay[SHUB_TL_MAX];
	const uint8_t *program = (const uint8_t *)(uintptr_t)b2l_shub_slot_image.data;
	const uint32_t bytes = b2l_shub_slot_image.length, entry = b2l_shub_slot_image.entry;
	const uint64_t from = now_ms();
	const uint8_t *data;
	size_t at = 0;
	uint32_t addr, sent = 0;
	uint16_t n;

	while (shub_patch_next(program, bytes, &at, &addr, &data, &n) == 1) {
		shub_put32(body, addr);
		body[4] = (uint8_t)n;
		body[5] = (uint8_t)(n >> 8);
		memcpy(body + 6, data, n);
		if (!send_reliable(pay, (uint16_t)shub_rpc_put(pay, SHUB_RPC_WRITE_MEM, body, (uint16_t)(6 + n)))) {
			say("the program's write %u (%08x, %u bytes) is not acknowledged\n", sent + 1, addr, n);
			return false;
		}
		sent++;
	}
	say("the program is written: %u writes in %llu ms; started at %08x\n", sent, now_ms() - from, entry);
	shub_put32(body, entry);
	(void)send_packet(0, pay, (uint16_t)shub_rpc_put(pay, SHUB_RPC_START_APP, body, 4), false);
	IOSleep(START_MS);
	link_forget();
	return autobaud_and_sync("the program") && ask_version("the program");
}

/* what the slot holds is what was put there, and a program of writes only; said once */
static bool
program_whole(void)
{
	const uint32_t bytes = b2l_shub_slot_image.length;
	const uint8_t *program = (const uint8_t *)(uintptr_t)b2l_shub_slot_image.data;
	struct shub_patch_info info;
	uint8_t have[32];
	bool same = true;

	if (bytes > B2L_SHUB_SLOT_CAP) {
		say("not a slot this kernel reads\n");
		return false;
	}
	b2l_sha256(program, bytes, have);
	for (unsigned i = 0; i < 32; i++) {
		same = same && have[i] == b2l_shub_slot_image.sha256[i];
	}
	if (!same || !shub_patch_check(program, bytes, &info)) {
		say("the slot's %u bytes are %s: the hub stays off\n", bytes, same ? "not a program of writes" : "not the ones that were put there");
		return false;
	}
	say("the program: %u writes, %u bytes, %08x-%08x\n", info.records, info.bytes, info.lo, info.hi);
	return true;
}

/* ---- the sensors' protocol: Scion's hakios.ssp_proto.c --------------------------------------------------------------- */

static struct {
	uint32_t init_done, frames, frame_errors;
	unsigned unheard;               /* commands in a row without an answer */
	bool answered;
	uint16_t answer_opts, answer_len;
	uint8_t answer[64];
	uint64_t found;
	uint32_t fw_rev;
	uint8_t accel_range;
} ssp;
static uint32_t period[B2L_SENSORS];            /* what the hub was told, in ms; 0: off */
static struct shub_hid_als als;
static struct shub_hid_prox prox;
static struct b2l_turn turn;
static struct b2l_twist twist;
static struct b2l_lux lux;
static uint64_t accel_at_ms;
static uint32_t samples[B2L_SENSORS];
static struct b2l_moving moving;                /* round 176: that one walks or runs, told beside the steps */
static struct b2l_steps walk;                   /* counted since the phone started, through every start of the hub */
static uint64_t taken_ns[B2L_SENSORS];           /* the time given to each sensor's last sample */

static void
on_turn(int now)
{
	static unsigned said;

	if (said < TURNS_SAID) {
		said++;
		say("the phone is %s\n", now == 1 ? "upright" : now == 2 ? "upside down" : now == 3 ? "on its left side" :
		    now == 4 ? "on its right side" : now == 5 ? "lying, face up" : "lying, face down");
	}
	lck_mtx_lock(&turn_lock);
	turn_now = now;
	wakeup(&turn_now);
	lck_mtx_unlock(&turn_lock);
}

/* the magnetometer's axes and strength, now and then: the earth's field is the one ruler this phone has for it */
static void
on_field(const int32_t v[3], uint64_t ms)
{
	static unsigned said;
	static uint64_t at;

	if (said >= FIELDS_SAID || (said >= 3 && ms - at < 30000)) {
		return;
	}
	said++;
	at = ms;
	say("field: %d %d %d uT, strength %u\n", v[0] / 65536, v[1] / 65536, v[2] / 65536, b2l_shub_strength(v));
}

/* the gyroscope's axes, against the accelerometer's: b2l_twist_accel() */
static void
on_twist(void)
{
	if (twist.answer != B2L_TWIST_ASKED || twist.unclear <= TWISTS_SAID) {
		say("the gyroscope's axes: %s (the reading moved %llu, of it %llu left as sent, %llu half a turn about the phone's length)\n",
		    twist.answer == B2L_TWIST_AS_SENT ? "as the accelerometer's" : twist.answer == B2L_TWIST_TURNED ?
		    "THE OTHER WAY ROUND in x and z, corrected from here on" : "not clear from these steps", twist.moved, twist.sent, twist.turned);
	}
	b2l_twist_again(&twist);
}

/*
 * Round 172, once a boot: a second or two of a phone being turned, as the two sensors saw it. Build 160's level is not right, and
 * fourteen lots of steps said only that the hand moves the reading five times as much as the turn does. With the samples in a row
 * the turn's scale, its axes and how late it comes can be worked out. To go once they are known.
 */
#define SWING_SAMPLES           160
#define SWING_FROM              (25 * 256)      /* 25 degrees a second about any axis */
#define SWING_FRESH_NS          100000000ll
#define SWING_TURNED            60
#define SWING_G                 65536ll         /* what v counts in one g */
static int16_t swing[SWING_SAMPLES][8];         /* 4096 a g; 16 a degree a second; ms since the sample before, and since the turn's */
static unsigned swinging, swung;                /* samples kept, and those of them that turned */

static void
swing_note(const int32_t v[3], uint64_t ns)
{
	static uint64_t before;
	const uint64_t since = ns - before;

	if (swinging >= SWING_SAMPLES || !twist.have_w || period[B2L_SENSOR_GYRO] == 0) {
		return;
	}
	before = ns;
	/* Round 173: boot 185's was a phone being picked up, up to 3 g of the hand's own, and nothing could be made of it. The
	 * accelerometer is to feel the ground and little else from the first sample to the last; else it is begun again. */
	const int64_t square = (int64_t)v[0] * v[0] + (int64_t)v[1] * v[1] + (int64_t)v[2] * v[2];
	if (square < SWING_G * SWING_G / 100 * 85 || square > SWING_G * SWING_G / 100 * 115) {
		swinging = swung = 0;
		return;
	}
	/* Round 174: and with a turn read now. Boot 187's began with one of the gyroscope's last time on, seconds old, and was 160
	 * samples of a phone lying still: a stale reading ends it, and one in which the phone hardly turned is begun again. */
	const int64_t old = (int64_t)(ns - twist.w_ns);
	if (old > SWING_FRESH_NS || old < -SWING_FRESH_NS) {
		swinging = swung = 0;
		return;
	}
	const bool turns = twist.w[0] >= SWING_FROM || twist.w[0] <= -SWING_FROM || twist.w[1] >= SWING_FROM || twist.w[1] <= -SWING_FROM ||
	    twist.w[2] >= SWING_FROM || twist.w[2] <= -SWING_FROM;
	if (swinging == 0 && !turns) {
		return;
	}
	swung += turns;
	for (int i = 0; i < 3; i++) {
		swing[swinging][i] = (int16_t)(v[i] / 16);
		swing[swinging][3 + i] = (int16_t)(twist.w[i] / 16);
	}
	swing[swinging][6] = (int16_t)(since / 1000000 > 999 ? 999 : since / 1000000);
	swing[swinging][7] = (int16_t)((int64_t)(ns - twist.w_ns) / 1000000);
	if (++swinging < SWING_SAMPLES) {
		return;
	}
	if (swung < SWING_TURNED) {
		swinging = swung = 0;
		return;
	}
	for (unsigned k = 0; k < SWING_SAMPLES; k += 2) {
		const int16_t *a = swing[k], *b = swing[k + 1];

		say("a turn, %u: %d %d %d, %d %d %d, %d %d; %d %d %d, %d %d %d, %d %d\n", k, a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7],
		    b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7]);
	}
}

/* a sample's time for iOS, from the hub's: b2l_shub_taken() */
static uint64_t
when_taken(unsigned sensor, uint64_t hub_ns)
{
	static bool said;
	const uint64_t now = mach_absolute_time();
	uint64_t now_ns = 0, back = 0;

	absolutetime_to_nanoseconds(now, &now_ns);
	if (!said) {
		said = true;
		say("the first sample's time is %lld us before ours\n", (int64_t)(now_ns - hub_ns) / 1000);
	}
	taken_ns[sensor] = b2l_shub_taken(now_ns, hub_ns, taken_ns[sensor]);
	nanoseconds_to_absolutetime(now_ns - taken_ns[sensor], &back);
	return now - back;
}

/* the proximity sensor is off: nothing is near any more, as far as anybody can tell. A screen kept dark by its last word
 * would stay dark */
static void
proximity_off(void)
{
	static const int32_t nothing[3] = { 0, 0, 0 };

	if (prox.have && prox.mask != 0) {
		b2l_hid_sensor(B2L_SENSOR_PROXIMITY, mach_absolute_time(), nothing);
	}
	prox.have = false;
}

static void
moving_tell(uint64_t now)
{
	uint8_t message[B2L_MOVING_BYTES];
	static uint32_t said, last = B2L_MOVING_UNKNOWN;

	b2l_moving_message(&moving, now, message);
	b2l_hid_steps(mach_absolute_time(), message, sizeof(message));
	if (moving.kind != last && said < 8) {
		said++;
		say("whoever carries the phone %s\n", moving.kind == B2L_MOVING_WALKS ? "walks" : moving.kind == B2L_MOVING_RUNS ? "runs" : "takes no more steps");
	}
	last = moving.kind;
}

/* the steps counted since the last message, to locationd; every 2.56 s while one walks */
static void
steps_tell(uint64_t now)
{
	uint8_t message[B2L_STEPS_BYTES];

	if (b2l_steps_due(&walk, now)) {
		const uint32_t steps = walk.waiting;
		const uint64_t took = walk.waiting_ms;

		b2l_steps_message(&walk, message);
		/* what one does first: whoever hears of the steps then knows already what they are of */
		if (b2l_moving_steps(&moving, steps, took, now)) {
			moving_tell(now);
		}
		b2l_hid_steps(mach_absolute_time(), message, sizeof(message));
	} else if (b2l_moving_ended(&moving, now)) {
		moving_tell(now);
	}
}

/* the phone was raised: to who waits for it */
static void
raise_tell(void)
{
	lck_mtx_lock(&raise_lock);
	raise_number++;
	wakeup(&raise_number);
	lck_mtx_unlock(&raise_lock);
	b2l_sleep_end("the phone was raised");
}

/* the hub speaks of a gesture */
static void
on_gesture(unsigned kind, uint8_t value, uint64_t ms)
{
	static uint32_t said;
	const uint64_t after = ms - lift.on_ms[kind];
	const uint32_t before = lift.given_up;
	const bool raised = b2l_raise_event(&lift, kind, value, dark_since_ms != 0, ms);

	lift_changed = true;
	if (raised) {
		raise_tell();
	}
	if (said < GESTURES_SAID) {
		said++;
		say("raise to wake: \"%s\", value %u, %llu ms after it was asked for: %s\n", kind == 0 ? "wake up motion" : "pick up", value, after,
		    raised ? "raised" : lift.pose_ms != 0 ? "how is it held?" : "not counted");
	}
	if (lift.given_up != before) {
		say("raise to wake: that gesture is told as soon as it is asked for, %u times: left alone until the next boot\n", B2L_RAISE_HASTY_MOST);
	}
}

/* the accelerometer after a "pick up" */
static void
on_pose(const int32_t v[3], uint64_t ms)
{
	static uint32_t said;
	const bool raised = b2l_raise_pose(&lift, v, ms);

	if (raised) {
		raise_tell();
	}
	lift_changed |= lift.pose_ms == 0;
	if (lift.pose_ms == 0 && said < GESTURES_SAID) {
		said++;
		say("raise to wake: held at %d %d %d /1000 g: %s\n", v[0] * 125 / 8192, v[1] * 125 / 8192, v[2] * 125 / 8192, raised ? "raised" : "not looked at");
	}
}

static void
on_sample(void *ctx __unused, const struct shub_sample *s)
{
	const uint64_t ms = now_ms();
	unsigned sensor = 0;
	int32_t v[3];
	bool due = true;

	while (sensor < B2L_SENSORS && b2l_sensor_ssp[sensor] != s->sensor) {
		sensor++;
	}
	for (unsigned kind = 0; kind < B2L_RAISE_KINDS; kind++) {
		if (b2l_raise_ssp[kind] == s->sensor) {
			on_gesture(kind, s->data[0], ms);
			return;
		}
	}
	if (sensor == B2L_SENSORS) {
		return;
	}
	samples[sensor]++;
	if (sensor == B2L_SENSOR_STEPS) {
		const uint32_t more = s->data[0] | (uint32_t)s->data[1] << 8 | (uint32_t)s->data[2] << 16 | (uint32_t)s->data[3] << 24;

		if (samples[sensor] == 1) {
			say("the hub counts steps: %u in its first report\n", more);
		}
		if ((given & (1u << sensor)) != 0) {
			b2l_steps_add(&walk, more, ms);
		}
		return;
	}
	if (sensor == B2L_SENSOR_ACCEL) {
		accel_at_ms = ms;
	}
	if (!b2l_shub_event(sensor, s->data, ssp.accel_range != 0 ? ssp.accel_range : SSP_ACCEL_RANGE_DEFAULT, v)) {
		return;
	}
	if (sensor == B2L_SENSOR_GYRO) {
		b2l_twist_gyro(&twist, v, s->time);
	}
	if (sensor == B2L_SENSOR_ACCEL && b2l_twist_accel(&twist, v, s->time)) {
		on_twist();
	}
	if (sensor == B2L_SENSOR_ACCEL) {
		swing_note(v, s->time);
		if (lift.pose_ms != 0) {
			on_pose(v, ms);
		}
	}
	if (sensor == B2L_SENSOR_ACCEL && turning < 2 && b2l_turn_step(&turn, v, ms, turning == 1)) {
		on_turn(turn.now);
	}
	if ((given & (1u << sensor)) == 0) {
		return;
	}
	switch (sensor) {
	case B2L_SENSOR_LIGHT:
		v[0] = (int32_t)b2l_lux_outside(&lux, (uint32_t)v[0], ms);
		memcpy(light_last, v, sizeof(light_last));
		light_at_ms = ms;
		/* Round 172: every reading, as on an iPhone, once iOS asks for them. What followed the light was fed only readings that
		 * differed, or one a second: boot 184, one in a whole look at the phone, and a brightness slow to follow the room. */
		due = interval_us[sensor] != 0 || shub_hid_als_due(&als, (uint32_t)v[0], ms * 1000);
		if (due) {
			shub_hid_als_sent(&als, (uint32_t)v[0], ms * 1000);
			light_asked_ms = 0;
		}
		break;
	case B2L_SENSOR_PROXIMITY:
		due = period[sensor] != 0 && shub_hid_prox_due(&prox, (uint32_t)v[0]);  /* a last one may come after the lamp went out */
		if (due) {
			shub_hid_prox_sent(&prox, (uint32_t)v[0]);
		}
		break;
	default:
		due = interval_us[sensor] != 0; /* as on an iPhone: nothing before somebody asks */
		break;
	}
	if (due) {
		if (sensor == B2L_SENSOR_COMPASS) {
			on_field(v, ms);
		}
		b2l_hid_sensor((int)sensor, when_taken(sensor, s->time), v);
	}
}

static void
on_text(void *ctx __unused, const uint8_t *p, size_t n)
{
	hub_text("words", p, n);
}

static void
ssp_stream(void)
{
	uint16_t opts;
	const uint8_t *d;
	size_t n, used;
	int k;

	while ((k = shub_ssp_rx_peek(&ssprx, &opts, &d, &n, &used)) != SSP_RX_NONE) {
		if (k == SSP_RX_DATA) {
			struct shub_frame_counts c = { 0 };

			if (shub_ssp_frame(d, n, &c, NULL, on_sample, on_text) != SSP_FRAME_OK && ssp.frame_errors++ < 8) {
				char hex[3 * 40 + 1];
				size_t w = 0;

				for (size_t i = c.stopped_at; i < n && i < c.stopped_at + 40; i++) {
					w += (size_t)snprintf(hex + w, sizeof(hex) - w, "%02x ", d[i]);
				}
				hex[w] = 0;
				say("a frame of %zu bytes is not understood from byte %zu: %s\n", n, c.stopped_at, hex);
			}
			ssp.frames++;
			ssp.init_done += c.init_done;
			cal_new |= b2l_shub_cal_learn(cal.gyro, &cal.has_gyro, c.gyro_cal, sizeof(cal.gyro));
			cal_new |= b2l_shub_cal_learn(cal.mag, &cal.has_mag, c.mag_cal, sizeof(cal.mag));
		} else {
			ssp.answered = true;
			ssp.answer_opts = opts;
			ssp.answer_len = (uint16_t)(n < sizeof(ssp.answer) ? n : sizeof(ssp.answer));
			memcpy(ssp.answer, d, ssp.answer_len);
			ssprx.want_read = 0;
		}
		shub_ssp_rx_consume(&ssprx, used);
	}
}

static bool
ssp_answered(void)
{
	return ssp.answered;
}

static bool
ssp_send(const uint8_t *p, uint16_t n)
{
	uint8_t pay[8 + 2 + 48], body[2 + 48];

	if (n > 48) {
		return false;
	}
	body[0] = (uint8_t)n;
	body[1] = 0;
	memcpy(body + 2, p, n);
	return send_packet(0, pay, (uint16_t)shub_rpc_put(pay, SHUB_RPC_SENSOR_REQ, body, (uint16_t)(n + 2)), false);
}

/* one command: its 9-byte head, then the hub's answer (a read), or its go-ahead and our bytes (a write) */
static bool
ssp_cmd(uint8_t cmd, uint16_t type, uint8_t *buf, uint16_t len)
{
	const uint32_t look = look_ms;
	uint8_t h[9];

	shub_ssp_header(h, cmd, len, type, 0);
	ssp.answered = false;
	ssprx.want_read = type == SSP_AP2HUB_READ ? len : 0;
	if (!ssp_send(h, sizeof(h))) {
		return false;
	}
	if (len == 0) {
		return true;
	}
	look_ms = look_ms > 2 ? 2 : look_ms;
	pump(SSP_MS, ssp_answered);
	look_ms = look;
	if (ssp.answered) {
		ssp.unheard = 0;
	} else if (++ssp.unheard > UNHEARD_MOST) {
		hub_fell = true;        /* its samples may still come: started again all the same, as Samsung's driver does */
	}
	if (!ssp.answered || ssp.answer_opts != type) {
		say("command %02x: %s (options %x)\n", cmd, ssp.answered ? "another answer" : "no answer", ssp.answered ? ssp.answer_opts : 0);
		ssprx.want_read = 0;
		return false;
	}
	if (type == SSP_AP2HUB_READ) {
		memcpy(buf, ssp.answer, len < ssp.answer_len ? len : ssp.answer_len);
		return true;
	}
	return ssp_send(buf, len);
}

static bool
init_seen(void)
{
	return ssp.init_done > 0;
}

/* the phone's clock to the hub, in ns: head and bytes in one packet; a go-ahead, if one comes, is not the next command's */
static void
send_time(void)
{
	uint8_t m[9 + 8];
	uint64_t ns = 0;

	absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
	shub_ssp_header(m, SSP_CURRENT_TIMESTAMP, 8, SSP_AP2HUB_WRITE, 0);
	for (int i = 0; i < 8; i++) {
		m[9 + i] = (uint8_t)(ns >> (8 * i));
	}
	ssp.answered = false;
	if (ssp_send(m, sizeof(m))) {
		pump(TIME_MS, ssp_answered);
	}
}

/* the light sensor's own numbers: read, and written if they are others (Samsung's driver writes them at each start, and again soon) */
static void
light_coef(void)
{
	static unsigned said;
	uint8_t want[28], b[28] = { 0 };
	bool asked, taken = false;

	b2l_shub_coef_bytes(want);
	asked = ssp_cmd(SSP_GET_LIGHT_COEF, SSP_AP2HUB_READ, b, sizeof(b));
	const bool same = asked && b2l_shub_cal_same(b, want, sizeof(b));

	if (!same) {
		uint8_t out[28];

		memcpy(out, want, sizeof(out));
		taken = ssp_cmd(SSP_SET_LIGHT_COEF, SSP_AP2HUB_WRITE, out, sizeof(out));
	}
	if (said++ < 4) {
		say("light: its numbers were %d %d %d %d %d %d %d: %s\n", (int)shub_le32(b), (int)shub_le32(b + 4), (int)shub_le32(b + 8),
		    (int)shub_le32(b + 12), (int)shub_le32(b + 16), (int)shub_le32(b + 20), (int)shub_le32(b + 24), same ? "right" :
		    taken ? "Samsung's sent" : "Samsung's not taken");
	}
}

/* what it had learned before its supply went, or before the phone was started */
static void
cal_back(void)
{
	uint8_t b[13];
	bool gyro = false, mag = false;

	if (cal.has_gyro) {
		memcpy(b, cal.gyro, sizeof(cal.gyro));
		gyro = ssp_cmd(SSP_SET_GYRO_CAL, SSP_AP2HUB_WRITE, b, sizeof(cal.gyro));
	}
	if (cal.has_mag && (ssp.found & (1ull << SSP_MAG)) != 0) {
		memcpy(b, cal.mag, sizeof(cal.mag));
		mag = ssp_cmd(SSP_SET_MAG_CAL, SSP_AP2HUB_WRITE, b, sizeof(cal.mag));
	}
	say("what it had learned: gyroscope %s, compass %s\n", gyro ? "given back" : cal.has_gyro ? "NOT TAKEN" : "nothing yet",
	    mag ? "given back" : cal.has_mag ? "NOT TAKEN" : "nothing yet");
}

/* how bright the panel is, and how much of the time it is dark: the light sensor is under it (from the panel's thread) */
void
b2l_shub_panel(uint32_t brightness, uint32_t dark)
{
	__atomic_store_n(&panel_now, (uint64_t)brightness << 32 | dark, __ATOMIC_RELAXED);
}

static void
panel_tell(void)
{
	const uint64_t is = __atomic_load_n(&panel_now, __ATOMIC_RELAXED);
	uint8_t b[8];

	if (is == panel_told) {
		return;
	}
	shub_put32(b, (uint32_t)(is >> 32));
	shub_put32(b + 4, (uint32_t)is);
	(void)ssp_cmd(SSP_PANEL_INFORMATION, SSP_AP2HUB_WRITE, b, sizeof(b));
	panel_told = is;                /* (one that was not taken is told with the next change) */
}

/* the protocol's start, in the order Samsung's driver has for this phone */
static bool
ssp_start(void)
{
	uint8_t b[27] = { 0 };
	unsigned taken = 0;

	memset(&ssp, 0, sizeof(ssp));
	memset(period, 0, sizeof(period));
	b2l_raise_forget(&lift);
	pump(INIT_DONE_MS, init_seen);
	if (!ssp_cmd(SSP_WHOAMI, SSP_AP2HUB_READ, b, 1) || b[0] != SSP_WHOAMI_ANSWER) {
		say("the program is not the sensors' (%02x, not 55)\n", b[0]);
		return false;
	}
	b[0] = AP_TYPE;
	b[1] = AP_REVISION;
	taken += ssp_cmd(SSP_AP_INFORMATION, SSP_AP2HUB_WRITE, b, 2);
	b[0] = b[1] = ACCEL_POSITION;
	b[2] = MAG_POSITION;
	taken += ssp_cmd(SSP_SENSOR_FORMATION, SSP_AP2HUB_WRITE, b, 3);
	b[0] = 0;
	taken += ssp_cmd(SSP_GLASS_TYPE, SSP_AP2HUB_WRITE, b, 1);
	memset(b, 0, sizeof(b));
	if (ssp_cmd(SSP_SENSOR_SCANNING, SSP_AP2HUB_READ, b, 8)) {
		ssp.found = (uint64_t)shub_le32(b) | (uint64_t)shub_le32(b + 4) << 32;
	}
	light_coef();
	if ((ssp.found & (1ull << SSP_MAG)) != 0) {
		memcpy(b, mag_matrix, sizeof(mag_matrix));
		taken += ssp_cmd(SSP_SET_MAG_MATRIX, SSP_AP2HUB_WRITE, b, sizeof(mag_matrix));
	}
	memcpy(b, thermistor, sizeof(thermistor));
	taken += ssp_cmd(SSP_SET_THERMISTOR, SSP_AP2HUB_WRITE, b, sizeof(thermistor));
	cal_back();
	panel_told = 0;
	if (ssp_cmd(SSP_FIRMWARE_REV, SSP_AP2HUB_READ, b, 4)) {
		ssp.fw_rev = shub_le32(b);
	}
	if (ssp_cmd(SSP_GET_ACCEL_RANGE, SSP_AP2HUB_READ, b, 1)) {
		ssp.accel_range = b[0] <= 16 ? b[0] : 0;
	}
	(void)ssp_cmd(SSP_AP_STATUS_WAKEUP, SSP_AP2HUB_WRITE, NULL, 0);
	(void)ssp_cmd(SSP_AP_STATUS_RESUME, SSP_AP2HUB_WRITE, NULL, 0);
	say("the sensors found: %016llx; program %u, accelerometer range %u g, %u of 5 settings taken\n", ssp.found, ssp.fw_rev, ssp.accel_range,
	    taken);
	send_time();
	return ssp.found != 0;
}

/* ---- the hub's life -------------------------------------------------------------------------------------------------- */

static void
hub_off(void)
{
	pin_set(gpio0 + GPG0, PIN_NSTDBY, false);
	pin_set(gpio0 + GPG4, PIN_MCU_REQ, false);
}

/*
 * The pins that are high while the hub runs or rests (the bus's clock and its select, AP_SLEEP) are driven only once the
 * chip has its supply: without one, current would flow from them into the chip through its inputs.
 */
static void
pins_drive(void)
{
	b2l_pins_rmw((volatile uint32_t *)(gpio1 + GPH0 + PIN_PUD), 0xffffu, 0);
	b2l_pins_rmw((volatile uint32_t *)(gpio1 + GPH0 + PIN_CON), 0xffffu, 0x2222u);
	pin_out(alive + GPA0, PIN_AP_SLEEP, true);
}

/* all of them low, for a chip without a supply */
static void
pins_park(void)
{
	hub_off();
	pin_out(alive + GPA0, PIN_AP_SLEEP, false);
	b2l_pins_rmw((volatile uint32_t *)(gpio1 + GPH0 + PIN_CON), 0xffffu, 0);          /* inputs, pulled down */
	b2l_pins_rmw((volatile uint32_t *)(gpio1 + GPH0 + PIN_PUD), 0xffffu, 0x1111u);
}

/*
 * The chip's supply, with the chip in standby: on already, or switched on now. False: it is off, and the chip is not to be
 * touched. A PMIC that has never answered says nothing of the rail, and then the start is tried as it was before round 144.
 */
static bool
supply_check(void)
{
	static unsigned said;
	static bool off;
	uint8_t was = 0, is = 0;
	const int answer = b2l_hub_supply(supply != 0 ? B2L_HUB_SUPPLY_WANTED : B2L_HUB_SUPPLY_LOOK, &was, &is);

	if (said < 6 || answer == B2L_HUB_SUPPLY_SWITCHED) {
		said++;
		say("supply: LDO21 %02x%s (%02x)\n", was, answer == B2L_HUB_SUPPLY_ON ? ", on" : answer == B2L_HUB_SUPPLY_SWITCHED ?
		    ", off: switched on at 1.8 V" : answer == B2L_HUB_SUPPLY_OFF ? ", off, and left so (b2l_shub_ldo=0): no start" :
		    answer == B2L_HUB_SUPPLY_REFUSED ? ", off, and the PMIC did not take the change: no start" : ": the PMIC does not answer", is);
	}
	if (answer == B2L_HUB_SUPPLY_SWITCHED || answer == B2L_HUB_SUPPLY_REFUSED) {
		supply_ours = true;
	}
	if (answer != B2L_HUB_SUPPLY_FAILED) {
		off = answer == B2L_HUB_SUPPLY_OFF || answer == B2L_HUB_SUPPLY_REFUSED;
	}
	if (answer == B2L_HUB_SUPPLY_SWITCHED) {
		IOSleep(SUPPLY_MS);
	}
	return !off;
}

/* the hub is given up for this boot: its supply is again as the start left it, if it was switched on here */
static void
supply_back(void)
{
	uint8_t was = 0, is = 0;
	int answer;

	if (!supply_ours || stopped) {
		return;
	}
	pins_park();
	answer = b2l_hub_supply(B2L_HUB_SUPPLY_BACK, &was, &is);
	say("supply: LDO21 %02x, switched off again (%02x)%s\n", was, is, answer == B2L_HUB_SUPPLY_OFF ? "" : ": the PMIC did not take it");
}

/* out of standby; but not once the phone goes off, whichever of the two comes first (b2l_shub_quiesce(), another thread's:
 * the lock of the pins puts the two in a row) */
static bool
hub_let_go(void)
{
	if (stopped) {
		return false;
	}
	pin_set(gpio0 + GPG0, PIN_NSTDBY, true);
	if (stopped) {
		hub_off();
		return false;
	}
	return true;
}

static bool
bring_up(void)
{
	look_ms = 0;
	hub_fell = false;
	last_status = 0;
	link_forget();
	pin_field(gpio0 + GPG4, PIN_CON, PIN_MCU_RESP, 0);
	pin_out(gpio0 + GPG4, PIN_MCU_REQ, false);
	pin_field(alive + GPA1, PIN_PUD, PIN_HOST_REQ, 1);      /* pulled down, as the device tree has it */
	if (((reg_get(alive, GPA1 + PIN_CON) >> (4 * PIN_HOST_REQ)) & 0xf) != 0xf) {   /* (that is its interrupt, and an input too) */
		pin_field(alive + GPA1, PIN_CON, PIN_HOST_REQ, 0);
	}
	pin_out(gpio0 + GPG0, PIN_NSTDBY, false);
	if (!supply_check()) {
		pins_park();
		return false;
	}
	if (stopped) {
		return false;
	}
	pins_drive();
	IOSleep(NSTDBY_LOW_MS);
	if (!hub_let_go()) {
		return false;
	}
	IOSleep(AFTER_POWER_MS);
	(void)exchange(NULL, 0);
	return autobaud_and_sync("the ROM") && ask_version("the ROM") && load_program() && ssp_start();
}

/* each sensor at the period it is to have now; true if the hub took every change */
static bool
set_rates(bool dark)
{
	const bool looks = b2l_raise_looks(&lift, dark, now_ms());
	bool all = true;

	for (unsigned n = 0; n < B2L_SENSORS; n++) {
		/* the light first: iOS waits for it with the display just lit */
		const unsigned i = n == 0 ? B2L_SENSOR_LIGHT : n <= B2L_SENSOR_LIGHT ? n - 1 : n;
		const uint8_t id = b2l_sensor_ssp[i];
		const uint32_t asked = b2l_shub_period(i, interval_us[i], given, dark);
		const uint32_t ms = (ssp.found & (1ull << id)) == 0 ? 0 :
		    i == B2L_SENSOR_ACCEL && looks && (asked == 0 || asked > B2L_RAISE_POSE_MS) ? B2L_RAISE_POSE_MS : asked;
		uint8_t b[10] = { id };
		bool ok;

		if (ms == period[i]) {
			continue;
		}
		if (i == B2L_SENSOR_PROXIMITY && period[i] == 0) {
			uint8_t limits[8];

			memcpy(limits, b2l_shub_prox_limits, sizeof(limits));
			(void)ssp_cmd(SSP_PROX_THRESHOLD, SSP_AP2HUB_WRITE, limits, sizeof(limits));
		}
		shub_put32(b + 1, ms);
		ok = ms == 0 ? ssp_cmd(SSP_SENSOR_REMOVE, SSP_AP2HUB_WRITE, b, 5) :
		    ssp_cmd(period[i] != 0 ? SSP_CHANGE_DELAY : SSP_SENSOR_ADD, SSP_AP2HUB_WRITE, b, sizeof(b));
		if (!ok) {
			all = false;
			continue;
		}
		period[i] = ms;
		if (i == B2L_SENSOR_ACCEL) {
			accel_at_ms = now_ms();
			turn.primed = false;
		}
		if (i == B2L_SENSOR_PROXIMITY && ms == 0) {
			proximity_off();
		}
	}
	/* (dark because the phone is at an ear is no rest: the hub says when the ear is gone) */
	look_ms = b2l_shub_look_ms(period, dark && period[B2L_SENSOR_PROXIMITY] == 0);
	return all;
}

/* the gestures the hub looks for by itself: only in the dark, and only while the switch in Settings is on */
static bool
raise_rates(bool dark)
{
	static bool said;
	const uint32_t want = b2l_raise_wants(&lift, raise_asked, dark, now_ms());
	bool all = true;

	for (unsigned kind = 0; kind < B2L_RAISE_KINDS; kind++) {
		uint8_t b[10] = { b2l_raise_ssp[kind] };
		const bool on = (want >> kind & 1) != 0;

		if (on == ((lift.on >> kind & 1) != 0)) {
			continue;
		}
		shub_put32(b + 1, B2L_RAISE_PERIOD_MS);
		if (ssp_cmd(on ? SSP_SENSOR_ADD : SSP_SENSOR_REMOVE, SSP_AP2HUB_WRITE, b, on ? sizeof(b) : 5)) {
			b2l_raise_told(&lift, kind, on, now_ms());
		} else {
			all = false;
		}
	}
	if (lift.on != 0 && !said) {
		said = true;
		say("raise to wake: with the display off the hub looks for %s%s%s\n", (lift.on & B2L_RAISE_MOTION) != 0 ? "its \"wake up motion\"" : "",
		    lift.on == B2L_RAISE_DEFAULT ? " and " : "", (lift.on & B2L_RAISE_PICK_UP) != 0 ? "\"pick up\"" : "");
	}
	return all;
}

static void
mark_write(const char *path, char state)
{
	const vfs_context_t ctx = vfs_context_kernel();
	char text[B2L_MFC_MARK_BYTES];
	vnode_t vp = NULLVP;
	int resid = 0;

	if (vnode_open(path, FREAD | FWRITE | O_CREAT, 0644, VNODE_LOOKUP_NOFOLLOW, &vp, ctx) != 0) {
		return;
	}
	b2l_mfc_mark_make(text, state, kernel_digest);
	if (vnode_isreg(vp) && vn_rdwr(UIO_WRITE, vp, text, (int)sizeof(text), 0, UIO_SYSSPACE, IO_SYNC, vfs_context_ucred(ctx), &resid,
	    vfs_context_proc(ctx)) == 0) {
		(void)VNOP_IOCTL(vp, F_FULLFSYNC, NULL, 0, ctx);
	}
	(void)vnode_close(vp, FREAD | FWRITE, ctx);
}

/* the letter this kernel left on the disk, or '\0' */
static char
mark_read(const char *path)
{
	const vfs_context_t ctx = vfs_context_kernel();
	char text[B2L_MFC_MARK_BYTES], mine[B2L_MFC_MARK_BYTES];
	vnode_t vp = NULLVP;
	int resid = 0;
	char left = '\0';

	if (vnode_open(path, FREAD, 0, VNODE_LOOKUP_NOFOLLOW, &vp, ctx) != 0) {
		return left;
	}
	if (vnode_isreg(vp) && vn_rdwr(UIO_READ, vp, text, (int)sizeof(text), 0, UIO_SYSSPACE, 0, vfs_context_ucred(ctx), &resid,
	    vfs_context_proc(ctx)) == 0 && resid == 0) {
		b2l_mfc_mark_make(mine, text[0], kernel_digest);
		left = memcmp(text, mine, sizeof(text)) == 0 ? text[0] : '\0';
	}
	(void)vnode_close(vp, FREAD, ctx);
	return left;
}

/* what the hub learned, on the disk: read once a start of the phone, written seldom */
static void
cal_load(void)
{
	const vfs_context_t ctx = vfs_context_kernel();
	uint8_t b[B2L_SHUB_CAL_BYTES + 1];
	vnode_t vp = NULLVP;
	int resid = 0;

	cal_after_ms = now_ms() + B2L_SHUB_CAL_FIRST_MS;
	if (vnode_open(B2L_SHUB_CAL_PATH, FREAD, 0, VNODE_LOOKUP_NOFOLLOW, &vp, ctx) != 0) {
		return;
	}
	if (vnode_isreg(vp) && vn_rdwr(UIO_READ, vp, (caddr_t)b, (int)sizeof(b), 0, UIO_SYSSPACE, 0, vfs_context_ucred(ctx), &resid,
	    vfs_context_proc(ctx)) == 0 && resid >= 0 && resid <= (int)sizeof(b)) {
		(void)b2l_shub_cal_read(&cal, b, sizeof(b) - (size_t)resid);
	}
	(void)vnode_close(vp, FREAD, ctx);
}

static void
cal_save(uint64_t now)
{
	const vfs_context_t ctx = vfs_context_kernel();
	uint8_t b[B2L_SHUB_CAL_BYTES];
	vnode_t vp = NULLVP;
	int resid = 0;

	if (!cal_new || now < cal_after_ms) {
		return;
	}
	cal_new = false;
	cal_after_ms = now + B2L_SHUB_CAL_EVERY_MS;
	b2l_shub_cal_write(b, &cal);
	if (vnode_open(B2L_SHUB_CAL_PATH, FREAD | FWRITE | O_CREAT, 0644, VNODE_LOOKUP_NOFOLLOW, &vp, ctx) != 0) {
		return;
	}
	if (vnode_isreg(vp)) {
		(void)vn_rdwr(UIO_WRITE, vp, (caddr_t)b, (int)sizeof(b), 0, UIO_SYSSPACE, 0, vfs_context_ucred(ctx), &resid, vfs_context_proc(ctx));
	}
	(void)vnode_close(vp, FREAD | FWRITE, ctx);
}

/*
 * locationd, told of the sensors (userspace/b2l-motion.h). It starts with the phone, and that start is as it always was
 * (but see tell_early()); once SpringBoard has lived four minutes, with the hub running, it is ended once and launchd starts it again, now with
 * the library. Not by the phone's clock: a slow start (boot 150: the Home Screen's work until about 90 s, locationd asked
 * for at 105 s; a first one after the data has moved takes longer) would have locationd taken away in the middle of it,
 * and a SpringBoard that starts again starts the count again. Should the phone not live two minutes with that, twice, this
 * kernel leaves locationd alone.
 */
static void
tell_locationd(uint64_t now)
{
	static uint64_t looked;
	static bool done;
	char mark;

	if (done || (sensors_told & 0x200) == 0 || now - looked < TELL_LOOK_MS) {
		return;
	}
	if (early_told && __atomic_load_n(&with_library, __ATOMIC_RELAXED) != 0) {
		done = true;            /* it knows */
		return;
	}
	looked = now;
	if (b2l_home_screen_seconds() < TELL_HOME_S) {
		return;
	}
	done = true;
	mark = b2l_shub_mark_next(mark_read(B2L_MOTION_MARK_PATH));
	if (mark == '\0') {
		say("locationd is not told of the sensors: two tries never ended (%s)\n", B2L_MOTION_MARK_PATH);
		return;
	}
	mark_write(B2L_MOTION_MARK_PATH, mark);
	told_at = now;
	locationd_due = true;
	say("locationd is told of the sensors: %d started again\n", b2l_locationd_end());
}

/*
 * Round 177: told at its first start. Ended at the fourth minute it writes 55 MB again, takes nine seconds of a processor,
 * opens the satellites a second time (boot 192), and whoever drives with a map has no position meanwhile. The hub comes
 * forty seconds after the phone, but locationd takes a sensor's service whenever it comes: the first one of boot 190 asked
 * for the steps' from the 45th second and had it as soon as it was there, at the 62nd.
 * Only when a start of this very kernel has lived with a locationd told in the old way, and with a mark of its own: two
 * starts of the phone that do not live two minutes, a locationd that starts more than twice in them, or a hub without the
 * four sensors that were promised, and this kernel does it in the old way for good. The apps are told by the hub alone, as ever.
 */
static void
tell_early(void)
{
	char mark;

	if (early != 1 || (motion & 2) == 0 || (given & B2L_SENSORS_MOTION) != B2L_SENSORS_MOTION ||
	    mark_read(B2L_MOTION_MARK_PATH) != B2L_SHUB_MARK_DONE) {
		return;
	}
	mark = mark_read(B2L_EARLY_MARK_PATH);
	if (mark == B2L_SHUB_MARK_NEVER || (mark = b2l_shub_mark_next(mark)) == '\0') {
		say("locationd is told of the sensors at the fourth minute: earlier did not go well (%s)\n", B2L_EARLY_MARK_PATH);
		return;
	}
	mark_write(B2L_EARLY_MARK_PATH, mark);
	told_at = now_ms() + 1;         /* (never 0) */
	early_told = true;
	sensors_told = (int)(B2L_SENSORS_MOTION | ((given & (1u << B2L_SENSOR_STEPS)) != 0 ? 0x10 : 0) | 0x200);
	locationd_due = true;
}

/* its two minutes are over: the mark is closed, whatever has become of the hub meanwhile */
static void
tell_lasted(void)
{
	static bool closed;

	if (told_at == 0 || now_ms() < told_at + TELL_LASTS_MS) {
		return;
	}
	told_at = 0;
	if (early_told && !closed) {
		const uint32_t starts = __atomic_load_n(&with_library, __ATOMIC_RELAXED);
		const bool well = starts <= EARLY_STARTS_MOST && all_there;

		closed = true;
		mark_write(B2L_EARLY_MARK_PATH, well || starts == 0 ? B2L_SHUB_MARK_DONE : B2L_SHUB_MARK_NEVER);
		say("locationd told of the sensors at its first start: %u starts in two minutes, the sensors %s%s\n", starts,
		    all_there ? "are there" : "did not come", starts == 0 ? ": it had no library, the fourth minute tells it" :
		    well ? "; it is not started again" : "; not so early again with this kernel");
		return;
	}
	mark_write(B2L_MOTION_MARK_PATH, B2L_SHUB_MARK_DONE);
}

#include "ssp/b2l_shub_gnss.h"

static bool
light_late(uint64_t now)
{
	const uint64_t asked = light_asked_ms;

	return asked != 0 && !light_old_sent && now - asked >= LIGHT_LATE_MS && light_at_ms != 0 && now - light_at_ms <= LIGHT_OLD_MS;
}

/* what ends the thread's listening: the display lit, a gesture, a light reading that iOS waits for, the satellites' work */
static bool
thread_wanted(void)
{
	return screen_came || lift_changed || light_late(now_ms()) || gnss_wants();
}

/*
 * Round 177: in the dark, with the hub's line believed. Asleep until the line rises or somebody calls, or until the steps are to be told,
 * a walk is over, a gesture is to be asked for again, or a change the hub did not take is to be tried again (`tried`); then what the hub has is read, and that is all.
 */
static void
dark_rest(uint64_t tried)
{
	const uint64_t now = now_ms();
	uint64_t at = now + B2L_SHUB_REST_MS;

	if (tried != 0 && tried + 1000 < at) {
		at = tried + 1000;
	}
	if (walk.waiting != 0 && walk.first_ms + B2L_STEPS_TELL_MS < at) {
		at = walk.first_ms + B2L_STEPS_TELL_MS;
	}
	if (moving.kind != B2L_MOVING_UNKNOWN && moving.last_ms + B2L_MOVING_END_MS < at) {
		at = moving.last_ms + B2L_MOVING_END_MS;
	}
	at = b2l_raise_next(&lift, raise_asked, now, at);
	if (!host_req() && !thread_wanted() && !stopped) {
		nap(at > now ? (uint32_t)(at - now) + 1 : 1);
	}
	for (unsigned i = 0; i < 8 && host_req() && !stopped; i++) {
		(void)exchange(NULL, 0);
	}
}

/* the hub running, until it falls silent or the phone goes off */
static void
run(bool *marked)
{
	const uint64_t from = now_ms();
	uint64_t timed = from, tried = 0;
	bool coef_again = false;
	bool told_dark = false, told_sleep = false;

	gnss_hub_runs();
	while (!stopped) {
		screen_came = lift_changed = false;     /* before what they are about is read */
		const uint64_t off = dark_since_ms, now = now_ms();
		const bool dark = off != 0 && now >= off + WAKE_SETTLE_MS;
		/* a screen dark because the phone is at an ear is no sleep: the hub has to say when the ear is gone */
		const bool sleep = dark && interval_us[B2L_SENSOR_PROXIMITY] == 0;

		if (sleep != told_sleep) {
			(void)ssp_cmd(sleep ? SSP_AP_STATUS_SLEEP : SSP_AP_STATUS_WAKEUP, SSP_AP2HUB_WRITE, NULL, 0);
			told_sleep = sleep;
		}
		if (dark != told_dark) {
			told_dark = dark;
			tried = 0;
			accel_at_ms = now;
		}
		if (tried == 0 || now - tried >= 1000) {
			const bool all = set_rates(dark);

			tried = raise_rates(dark) && all ? 0 : now;
		}
		if (light_late(now)) {
			/* The sensor needs its time after the dark. The last reading, minutes old at most, is nearer the room than
			 * what iOS takes when nothing comes: boot 183 showed a warm white for the second until the first one. */
			light_old_sent = true;
			b2l_hid_sensor(B2L_SENSOR_LIGHT, mach_absolute_time(), light_last);
		}
		if (!dark) {
			panel_tell();
			if (!coef_again && now - from >= COEF_AGAIN_MS) {
				coef_again = true;
				light_coef();
			}
		}
		look_ms = gnss_look(look_ms);
		if (dark && line_tells() && !gnss_listens()) {
			dark_rest(tried);
		} else {
			pump(look_ms >= B2L_SHUB_IDLE_MS ? 2 * B2L_SHUB_IDLE_MS : 100, thread_wanted);
		}
		gnss_turn();
		steps_tell(now_ms());
		const uint64_t away = now_ms();

		if (!*marked && now - from >= TRY_LASTS_MS) {
			*marked = true;
			mark_write(B2L_SHUB_MARK_PATH, B2L_SHUB_MARK_DONE);
			say("running: %u accelerometer samples in the first %llu ms, %u frames not understood\n", samples[B2L_SENSOR_ACCEL], now - from,
			    ssp.frame_errors);
		}
		if (*marked) {
			tell_locationd(now);
			cal_save(now);
		}
		tell_lasted();
		/* Round 152: what this thread did not listen to is no silence of the hub's. In boots 161 and 162 the look for the Home
		 * Screen above held it for sixteen seconds of the start's rush, and a hub that was well was started again for it. */
		accel_at_ms += now_ms() - away;
		if (now - timed >= 60000) {
			timed = now;
			send_time();

		}
		if (hub_fell || (!dark && period[B2L_SENSOR_ACCEL] != 0 && now_ms() - accel_at_ms > SILENT_MS)) {
			say("%s after %llu s\n", hub_fell ? "the hub's program fell" : "the accelerometer says nothing any more", (now - from) / 1000);
			return;
		}
	}
}

/* the hub in standby for a while, or until the phone goes off */
static void
rest(void)
{
	for (uint32_t ms = 0; ms < REST_MS && !stopped; ms += 500) {
		IOSleep(500);
		tell_lasted();
	}
}

/*
 * What kern.b2l_sensors says: the sensors there are, once there are any. The library in the apps reads it once, at the
 * app's start: an app that is there before the hub (the first 45 s, among them those iOS starts by itself) has no motion
 * sensors until it is started again, as in every build before; told of sensors that never come it would wait for them.
 * 0x10 (round 159): the steps are counted.
 */
static void
tell_motion(bool runs)
{
	const uint32_t sensors = runs ? given & B2L_SENSORS_MOTION : 0;

	const uint32_t counted = (given & (1u << B2L_SENSOR_STEPS)) != 0 ? 0x10 : 0;

	all_there = (sensors & B2L_SENSORS_MOTION) == B2L_SENSORS_MOTION;
	sensors_told = sensors == 0 || (motion & 3) == 0 ? 0 : (int)(sensors | counted | (motion & 3) << 8);
}

/*
 * Started, and started again when it falls silent: three times in a row, then a minute's rest, and that three times. MARK
 * is this start's (b2l_shub_mark_next): three starts that fail do no harm and close it, but each three after a rest are a
 * try again. It stayed closed, and a phone that stopped in one of those was counted by nobody.
 */
static void
live(const char mark)
{
	bool marked = false, published = false;

	cal_load();
	for (unsigned failed = 0, rests = 0; !stopped;) {
		const uint64_t from = now_ms();

		if (bring_up()) {
			if (!published) {
				uint32_t have = 0;

				for (unsigned i = 0; i < B2L_SENSORS; i++) {
					have |= (ssp.found & (1ull << b2l_sensor_ssp[i])) != 0 ? 1u << i : 0;
				}
				given &= have;
				published = true;
				for (unsigned kind = 0; kind < B2L_RAISE_KINDS; kind++) {
					lift.may |= (ssp.found & (1ull << b2l_raise_ssp[kind])) != 0 ? raise_kinds & 1u << kind : 0;
				}
				raise_can = lift.may != 0;
				tell_motion(true);
				b2l_hid_sensors_publish(given);
			}
			run(&marked);
			proximity_off();
			if (now_ms() - from >= RAN_WELL_MS) {
				failed = rests = 0;
			}
			if (!stopped && gnss_hub_fell()) {
				continue;       /* the satellite receiver was in use: the sensors do not pay for it (once a boot) */
			}
		}
		if (stopped || ++failed < STARTS_MOST) {
			continue;
		}
		hub_off();
		const bool again = !marked;
		if (again) {
			mark_write(B2L_SHUB_MARK_PATH, B2L_SHUB_MARK_DONE);         /* it did not work, and did no harm */
		}
		if (rests++ >= RESTS_MOST) {
			say("the hub is left in standby: no sensors until the next boot\n");
			supply_back();
			return;
		}
		say("the hub is left in standby for a minute, then tried again (%u of %u)\n", rests, RESTS_MOST);
		failed = 0;
		rest();
		if (again && !stopped) {
			mark_write(B2L_SHUB_MARK_PATH, mark);
		}
	}
}

static void
hub_thread(void *arg __unused, wait_result_t wait __unused)
{
	const char mark = b2l_shub_mark_next(mark_read(B2L_SHUB_MARK_PATH));

	if (mark != '\0') {
		tell_early();           /* launchd is not there yet: locationd comes some seconds from now */
	}
	IOSleep(START_AFTER_MS);
	if (mark == '\0') {
		say("TWO TRIES NEVER ENDED (%s): this kernel leaves the hub alone; another build tries again\n", B2L_SHUB_MARK_PATH);
	} else if (!stopped && program_whole()) {
		mark_write(B2L_SHUB_MARK_PATH, mark);
		cmu = ml_io_map(CMU_PERIC1_PA, CMU_SIZE);
		usi = ml_io_map(USI16_MODE_PA & ~0xfffull, 0x1000);
		spi = ml_io_map(SPI_PA, 0x1000);
		gpio1 = ml_io_map(GPIO_PERIC1_PA, 0x1000);
		alive = ml_io_map(GPIO_ALIVE_PA, 0x1000);
		gpio0 = ml_io_map(GPIO_PERIC0_PA, 0x1000);
		if (cmu == 0 || usi == 0 || spi == 0 || gpio1 == 0 || gpio0 == 0 || alive == 0) {
			say("a block could not be mapped\n");
			mark_write(B2L_SHUB_MARK_PATH, B2L_SHUB_MARK_DONE);
		} else if (!bus_start()) {
			mark_write(B2L_SHUB_MARK_PATH, B2L_SHUB_MARK_DONE);
		} else {
			live(mark);
		}
	}
	raise_can = false;
	tell_motion(false);
	while (told_at != 0 && !stopped) {
		IOSleep(500);
		tell_lasted();
	}
	thread_terminate(current_thread());
	/* NOTREACHED */
}

/* ---- what the rest of the kernel tells it ------------------------------------------------------------------------------- */

/* iokit/Kernel/arm/B2LFramebuffer.cpp, from any thread: the panel went dark (0) or came back */
void
b2l_shub_screen(int on)
{
	const uint64_t ms = on ? 0 : now_ms();

	dark_since_ms = on || ms != 0 ? ms : 1;
	if (on) {
		screen_came = true;
		call_thread();
	}
}

/* ---- raise to wake: bsd/dev/b2l_home_screen.c, for SpringBoard ---- */

/* Is there such a thing? From the phone's start until the hub is known not to have it, or is given up. */
int
b2l_shub_raise_can(void)
{
	return raise_can;
}

void
b2l_shub_raise_want(int on)
{
	lck_mtx_lock(&raise_lock);
	raise_asked = on != 0;
	raise_told = raise_number;              /* (one from before is over) */
	lck_mtx_unlock(&raise_lock);
	lift_changed = true;
	call_thread();                          /* (in the dark it sleeps up to a quarter of a minute) */
}

/* Asleep until the phone is raised. 0, or why the wait ended */
int
b2l_shub_raise_wait(uint32_t *number)
{
	int error = 0;

	lck_mtx_lock(&raise_lock);
	while (error == 0 && raise_number == raise_told) {
		error = msleep(&raise_number, &raise_lock, PZERO | PCATCH, "b2l_raise", NULL);
	}
	if (error == 0) {
		raise_told = raise_number;
	}
	*number = raise_number;
	lck_mtx_unlock(&raise_lock);
	return error;
}

/* iokit/Kernel/arm/hid/B2LHIDSensors.h: the shortest interval any client of a service wants, in microseconds; 0: none */
void
b2l_shub_interval(int sensor, uint32_t us)
{
	if (sensor >= 0 && sensor < B2L_SENSORS) {
		if (sensor == B2L_SENSOR_LIGHT && (us != 0) != (interval_us[sensor] != 0)) {
			light_old_sent = false;
			light_asked_ms = us != 0 ? now_ms() : 0;
		}
		if (interval_us[sensor] != us) {
			interval_us[sensor] = us;
			screen_came = true;
			call_thread();
		}
	}
}

/* the phone goes off: the hub in standby, no bus used */
void
b2l_shub_quiesce(void)
{
	stopped = true;
	if (gpio0 != 0) {
		hub_off();
	}
}

/* bsd/kern/b2l_exec_devices.h and b2l_amfi_constraint.h: is locationd given the library that tells it of the sensors? */
int
b2l_shub_tells_locationd(void)
{
	return locationd_due && (sensors_told & 0x200) != 0;
}

/* bsd/kern/b2l_exec_devices.h: a locationd starts, and has it */
void
b2l_shub_locationd_started(void)
{
	__atomic_fetch_add(&with_library, 1, __ATOMIC_RELAXED);
}

/* ---- /dev/hakios-orientation ------------------------------------------------------------------------------------------------ */

/* one reader, backboardd: read() waits until the orientation is another than the one it was last given, and gives it */
static int
turn_open(dev_t dev __unused, int flags __unused, int type __unused, struct proc *p)
{
	lck_mtx_lock(&turn_lock);
	turn_told = 0;
	lck_mtx_unlock(&turn_lock);
	say("the orientation is read by pid %d\n", p != NULL ? proc_pid(p) : -1);
	return 0;
}

static int
turn_close(dev_t dev __unused, int flags __unused, int type __unused, struct proc *p __unused)
{
	return 0;
}

static int
turn_read(dev_t dev __unused, struct uio *uio, int ioflag __unused)
{
	int32_t now;
	int error = 0;

	if (uio_resid(uio) < (user_ssize_t)sizeof(now)) {
		return EINVAL;
	}
	lck_mtx_lock(&turn_lock);
	while (error == 0 && turn_now == turn_told) {
		error = msleep(&turn_now, &turn_lock, PZERO | PCATCH, "b2l_turn", NULL);
	}
	now = turn_now;
	if (error == 0) {
		turn_told = now;
	}
	lck_mtx_unlock(&turn_lock);
	return error != 0 ? error : uiomove((caddr_t)&now, (int)sizeof(now), uio);
}

static const struct cdevsw turn_cdevsw = {
	.d_open = turn_open, .d_close = turn_close, .d_read = turn_read,
	.d_write = eno_rdwrt, .d_ioctl = eno_ioctl, .d_stop = eno_stop,
	.d_reset = eno_reset, .d_ttys = NULL, .d_select = eno_select,
	.d_mmap = eno_mmap, .d_strategy = eno_strat, .d_reserved_1 = eno_getc,
	.d_reserved_2 = eno_putc, .d_type = 0,
};

SYSCTL_INT(_kern, OID_AUTO, b2l_sensors, CTLFLAG_RD | CTLFLAG_LOCKED, &sensors_told, 0, "the motion sensors iOS is given");

/* bsd/kern/b2l_hakios_dev.h, once, before launchd: the device is there when backboardd starts, the hub later */
void
b2l_shub_init(void)
{
	thread_t thread = THREAD_NULL;
	int on = 1, major;

	PE_parse_boot_argn("b2l_shub", &on, sizeof(on));
	PE_parse_boot_argn("b2l_shub_ldo", &supply, sizeof(supply));
	PE_parse_boot_argn("b2l_shub_hid", &given, sizeof(given));
	PE_parse_boot_argn("b2l_shub_turn", &turning, sizeof(turning));
	PE_parse_boot_argn("b2l_motion", &motion, sizeof(motion));
	PE_parse_boot_argn("b2l_shub_irq", &by_pin, sizeof(by_pin));
	PE_parse_boot_argn("b2l_motion_early", &early, sizeof(early));
	PE_parse_boot_argn("b2l_raise", &raise_kinds, sizeof(raise_kinds));
	raise_kinds &= B2L_RAISE_DEFAULT;
	if (on != 1 || b2l_shub_slot_image.length == 0) {
		say("%s: no sensors, as before\n", on != 1 ? "b2l_shub=0" : "the image's firmware slot is empty (a public image)");
		return;
	}
	b2l_sha256(version, strlen(version), kernel_digest);
	if (turning < 2) {
		major = cdevsw_add(-1, &turn_cdevsw);
		if (major < 0 || devfs_make_node(makedev(major, 0), DEVFS_CHAR, UID_ROOT, GID_WHEEL, 0666, "hakios-orientation") == NULL) {
			say("/dev/hakios-orientation could not be made: the interface will not turn\n");
		}
	}
	gnss_init();
	if (kernel_thread_start(hub_thread, NULL, &thread) != KERN_SUCCESS) {
		say("no thread: no sensors\n");
		return;
	}
	raise_can = raise_kinds != 0;
	thread_set_thread_name(thread, "b2l sensors"); b2l_light_thread(thread);
	thread_deallocate(thread);
}
#endif /* ARM64_BOARD_CONFIG_B2L */
