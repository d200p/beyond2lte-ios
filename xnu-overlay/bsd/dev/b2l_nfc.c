/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * Round 151: the S10's NFC controller (b2l_nfc.h has what it is and what is said to it): its wires.
 *
 * At every start it is switched off, as the stock kernel's driver does first of all: S-Boot leaves the pin that holds it off
 * alone, and a chip nobody speaks to must not listen for a card the whole day. Its line of 1.8 V stays on, as there: the pin that
 * holds it off is high, and would otherwise feed a chip without a supply. Once in the life of a build, a minute and a
 * half after the start, it is switched on, asked its name and its version, and switched off again: what is needed to know
 * before anything of iOS's can be put on top (docs/nfc.md). Nothing is ever written that the chip keeps: no program, no
 * radio setting.
 *
 * b2l_nfc=0: the chip and its pins are left alone. b2l_nfc=2: asked at every start.
 */
#if defined(ARM64_BOARD_CONFIG_B2L)
#include <kern/clock.h>
#include <kern/sched_prim.h>
#include <kern/thread.h>
#include <libkern/libkern.h>
#include <mach/mach_time.h>
#include <mach/mach_types.h>
#include <mach/thread_act.h>
#include <pexpert/pexpert.h>
#include <stdbool.h>
#include <stdint.h>
#include "b2l_nfc.h"
#include "b2l_try.h"

extern vm_offset_t ml_io_map(vm_offset_t phys_addr, vm_size_t size);
extern void delay(int usec);
extern void b2l_diag_record(const char *format, ...) __printflike(1, 2);
extern void b2l_pins_rmw(volatile uint32_t *reg, uint32_t mask, uint32_t value);        /* b2l_shub.c */
extern int b2l_pmic_rw(uint32_t type, uint32_t reg, uint32_t func, uint8_t *v);         /* B2LMali.cpp: func 0 reads, 1 writes; 0 is done */
void b2l_nfc_init(void);

#define MARK_PATH               "/usr/local/lib/.b2l-nfc"
#define AFTER_MS                90000u          /* the hub, the Wi-Fi and the codec have started by then */

/* S2MPS19: LDO22M, [7:6] = 3 on, [5:0] = 700 mV + 25 mV a step; the device tree wants 1.8 V */
#define PMIC_TYPE               1u
#define L22CTRL                 0x5Bu
#define L22_MV(v)               (700u + 25u * ((v) & 0x3fu))
#define L22_ON                  0xC0u
/* PMU: CLKOUT1, the 26 MHz the chip works on: [13:8] = 0 the crystal, bit 0 clear is on */
#define PMU_PA                  0x15860000ull
#define CLKOUT1                 0xA0C
#define CLKOUT1_BITS            0x3f01u
/* the pins: CON, DAT, PUD */
#define GPIO_PERIC1_PA          0x10830000ull
#define GPP5                    0x020           /* 0 SCL, 1 SDA: function 2, no pull */
#define GPP6                    0x040           /* 2 holds the chip off when high, 3 wakes it; 0 and 1 are the light's bus */
#define OFF_PIN                 2
#define WAKE_PIN                3
#define GPIO_ALIVE_PA           0x15850000ull
#define GPA1_DAT                0x024
#define GPA2_DAT                0x044
#define ASKS_PIN                2
#define CLOCK_PIN               6
/* PERIC1's clocks and the bus: USI08 */
#define CMU_PERIC1_PA           0x10800000ull
#define CMU_MUX                 0x0220          /* bit 4: CMU_TOP's clock rather than the oscillator's; bit 7: busy */
#define CMU_DIV                 0x1820
#define CMU_GATE_ON             ((1u << 20) | (1u << 21))
#define CMU_QCH_ON              3u
#define SYSREG_PERIC1_PA        0x10821000ull
#define USI08                   0x028           /* 4: the block is an I2C */
#define BUS_PA                  0x108E0000ull
#define OSC_HZ                  26000000u

/* what the pins and the modes need, and others use too: opened, never closed here */
static const uint32_t shared[][2] = { { 0x2030, CMU_GATE_ON }, { 0x2094, CMU_GATE_ON }, { 0x3010, CMU_QCH_ON }, { 0x3034, CMU_QCH_ON } };
/* the bus's own: its reset, its two clocks, its request */
static const uint32_t own[][2] = { { 0x2070, CMU_GATE_ON }, { 0x20C8, CMU_GATE_ON }, { 0x20CC, CMU_GATE_ON }, { 0x3050, CMU_QCH_ON } };

/* the controller */
#define CTL                     0x00
#define  CTL_MASTER             (1u << 3)
#define  CTL_IN                 (1u << 6)
#define  CTL_OUT                (1u << 7)
#define  CTL_RESET              (1u << 31)
#define FIFO_CTL                0x04
#define TRAILING                0x08
#define INT_EN                  0x20
#define INT_STATUS              0x24
#define  INT_DONE               (1u << 7)
#define  INT_WRONG              (0xfu << 8)
#define FIFO_STATUS             0x30
#define  FIFO_IN_EMPTY          (1u << 24)
#define  FIFO_OUT_EMPTY         (1u << 8)
#define  FIFO_OUT_FULL          (1u << 7)
#define TX                      0x34
#define RX                      0x38
#define CONF                    0x40
#define AUTO                    0x44
#define TIMEOUT                 0x48
#define FS1                     0x60
#define FS2                     0x64
#define FS3                     0x68
#define ADDRESS                 0x70
#define USI_CON                 0xC4
/* 26 MHz / ((3 + 1) x 16): 400 kHz, as b2l_hsi2c.h works it out */
#define FS_DIV                  4u
#define FS_HIGH                 0xF0u
#define FS_START                0xF8u

static vm_offset_t pmu, gpio, alive, cmu, sysreg, bus;
static uint8_t l22_was;
static uint32_t clkout_was, own_was[4];
static bool powered, clocked;
static int nap_event;
static uint32_t address = B2L_NFC_ADDRESS;

static inline uint32_t
rd(vm_offset_t base, uint32_t off)
{
	const uint32_t v = *(volatile uint32_t *)(base + off);

	__asm__ volatile("dmb oshld" ::: "memory");
	return v;
}

static inline void
wr(vm_offset_t base, uint32_t off, uint32_t v)
{
	*(volatile uint32_t *)(base + off) = v;
	__asm__ volatile("dsb oshst" ::: "memory");
}

static void
nap(__unused void *ctx, unsigned ms)
{
	assert_wait_timeout((event_t)&nap_event, THREAD_UNINT, ms, NSEC_PER_MSEC);
	(void)thread_block(THREAD_CONTINUE_NULL);
}

/* one pin as an output: its level first, so that it never shows the other one */
static void
pin(unsigned number, bool high)
{
	b2l_pins_rmw((volatile uint32_t *)(gpio + GPP6 + 4), 1u << number, high ? 1u << number : 0);
	b2l_pins_rmw((volatile uint32_t *)(gpio + GPP6), 0xfu << (4 * number), 1u << (4 * number));
}

static void enable(__unused void *ctx, bool on) { pin(OFF_PIN, !on); }
static void wake(__unused void *ctx, bool on) { pin(WAKE_PIN, on); }
static bool asks(__unused void *ctx) { return (rd(alive, GPA1_DAT) >> ASKS_PIN & 1) != 0; }

/* the controller from its reset */
static void
bus_begin(void)
{
	wr(bus, USI_CON, 0);
	wr(bus, CTL, rd(bus, CTL) | CTL_RESET);
	wr(bus, CTL, rd(bus, CTL) & ~CTL_RESET);
	wr(bus, FS3, (rd(bus, FS3) & ~(0xffu << 16)) | FS_DIV << 16);
	wr(bus, FS2, (rd(bus, FS2) & ~0xffu) | FS_HIGH);
	wr(bus, FS1, (rd(bus, FS1) & ~(0xffu << 16)) | FS_START << 16);
	wr(bus, CTL, CTL_MASTER);
	wr(bus, TRAILING, 0xffffff);
	wr(bus, CONF, rd(bus, CONF) | 1u << 31);
	wr(bus, TIMEOUT, rd(bus, TIMEOUT) & ~(1u << 31));
	wr(bus, FIFO_CTL, 3u | 8u << 4 | 8u << 16);
	wr(bus, INT_EN, INT_DONE | INT_WRONG);          /* (the line itself is not taken: they show in the status) */
}

/* its clocks, its pins and the block turned into an I2C */
static bool
bus_open(void)
{
	for (unsigned i = 0; i < 4; i++) {
		wr(cmu, shared[i][0], rd(cmu, shared[i][0]) | shared[i][1]);
	}
	for (unsigned i = 0; i < 4; i++) {
		own_was[i] = rd(cmu, own[i][0]);
	}
	clocked = true;
	for (unsigned i = 0; i < 4; i++) {
		wr(cmu, own[i][0], own_was[i] | own[i][1]);
	}
	/* the crystal, undivided: nobody else is on this branch */
	wr(cmu, CMU_MUX, rd(cmu, CMU_MUX) & ~(1u << 4));
	wr(cmu, CMU_DIV, rd(cmu, CMU_DIV) & ~0xfu);
	nap(NULL, 1);
	if ((rd(cmu, CMU_MUX) & (1u << 7 | 1u << 4)) != 0 || (rd(cmu, CMU_DIV) & (1u << 16)) != 0) {
		return false;
	}
	if ((rd(sysreg, USI08) & 7) != 4) {
		wr(sysreg, USI08, 4);
	}
	b2l_pins_rmw((volatile uint32_t *)(gpio + GPP5), 0xffu, 0x22u);
	b2l_pins_rmw((volatile uint32_t *)(gpio + GPP5 + 8), 0xffu, 0);
	bus_begin();
	return true;
}

static void
bus_close(void)
{
	for (unsigned i = 4; clocked && i > 0; i--) {
		wr(cmu, own[i - 1][0], own_was[i - 1]);
	}
	clocked = false;
}

/* its own line of the PMIC, its clock, its bus; off: everything as it was found */
static bool
power(__unused void *ctx, bool on)
{
	uint8_t v = 0;

	if (!on) {
		if (powered) {
			wr(pmu, CLKOUT1, clkout_was);
			bus_close();
			(void)b2l_pmic_rw(PMIC_TYPE, L22CTRL, 1, &l22_was);
			powered = false;
		}
		return true;
	}
	if (b2l_pmic_rw(PMIC_TYPE, L22CTRL, 0, &l22_was) != 0) {
		return false;
	}
	if (L22_MV(l22_was) != 1800) {
		b2l_diag_record("B2L NFC: its supply is set to %u mV, not 1800: left alone\n", L22_MV(l22_was));
		return false;
	}
	clkout_was = rd(pmu, CLKOUT1);
	powered = true;
	v = l22_was | L22_ON;
	if (b2l_pmic_rw(PMIC_TYPE, L22CTRL, 1, &v) != 0 || b2l_pmic_rw(PMIC_TYPE, L22CTRL, 0, &v) != 0 || v != (l22_was | L22_ON)) {
		return false;
	}
	wr(pmu, CLKOUT1, clkout_was & ~CLKOUT1_BITS);
	return bus_open();
}

/* one message; the bytes go through a FIFO of 64, looked at every 20 us (a byte takes 23) */
static bool
message(const uint8_t *out, uint8_t *in, unsigned n)
{
	const uint32_t what = n | (in != NULL ? 1u << 16 : 0) | 1u << 17;
	unsigned at = 0;

	wr(bus, INT_STATUS, rd(bus, INT_STATUS));
	wr(bus, ADDRESS, 7u << 24 | address << 10);
	wr(bus, CTL, CTL_MASTER | (in != NULL ? CTL_IN : CTL_OUT));
	wr(bus, AUTO, what);
	wr(bus, AUTO, what | 1u << 31);
	for (unsigned looks = 0; looks < 4000; looks++) {
		const uint32_t status = rd(bus, INT_STATUS);

		while (at < n && (rd(bus, FIFO_STATUS) & (in != NULL ? FIFO_IN_EMPTY : FIFO_OUT_FULL)) == 0) {
			if (in != NULL) {
				in[at++] = (uint8_t)rd(bus, RX);
			} else {
				wr(bus, TX, out[at++]);
			}
		}
		if ((status & INT_WRONG) != 0) {
			break;
		}
		if (at == n && (status & INT_DONE) != 0 && (in != NULL || (rd(bus, FIFO_STATUS) & FIFO_OUT_EMPTY) != 0)) {
			return true;
		}
		delay(20);
	}
	/* nobody answered, or the bus is held: the controller from its reset, for the next message */
	bus_begin();
	return false;
}

static bool send(__unused void *ctx, const uint8_t *d, unsigned n) { return message(d, NULL, n); }
static bool receive(__unused void *ctx, uint8_t *d, unsigned n) { return message(NULL, d, n); }

static void
look(void)
{
	static const struct b2l_nfc_wires wires = {
		.power = power, .enable = enable, .wake = wake, .asks = asks, .send = send, .receive = receive, .wait_ms = nap
	};
	struct b2l_nfc_found f;
	char words[2 * sizeof(f.words) + 1] = "";

	b2l_nfc_look(&wires, &f);
	for (unsigned i = 0; i < f.told; i++) {
		snprintf(words + 2 * i, sizeof(words) - 2 * i, "%02x", f.words[i]);
	}
	b2l_diag_record("B2L NFC: L22 %02x, CLKOUT1 %x, clock asked %u; CORE_RESET %s, CORE_INIT %s (status %x), %u messages\n", l22_was,
	    clkout_was, rd(alive, GPA2_DAT) >> CLOCK_PIN & 1, b2l_nfc_says(f.reset), b2l_nfc_says(f.init), f.status, f.messages);
	if (f.reset == B2L_NFC_OK) {
		b2l_diag_record("B2L NFC: NCI %u.%u, maker %02x, its program %s, features %08x, %u interfaces; off again\n", f.nci >> 4,
		    f.nci & 15, f.maker, words, f.features, f.interfaces);
	}
}

/*
 * Round 171: the heart rate sensor (MAX86915) hangs on the same two wires and the same supply, which is on for the wires' sake. Nobody
 * asks it anything here. Samsung's kernel starts it afresh and shuts it down before anything else: register 9, bit 6, then bit 7. Its
 * name (0xff: 0x2b) is asked first. Each start, for whoever lost the supply forgot.
 */
#define HEART_ADDRESS           0x57u
#define HEART_NAME              0x2bu
static void
heart_rest(void)
{
	static const uint8_t who = 0xff, mode = 0x09, afresh[2] = { 0x09, 0x40 }, rest[2] = { 0x09, 0x80 };
	uint8_t name = 0, was = 0, now = 0;
	const char *said = "its bus could not be had";
	uint8_t supply = 0;

	if (b2l_pmic_rw(PMIC_TYPE, L22CTRL, 0, &supply) != 0 || (supply & L22_ON) != L22_ON || L22_MV(supply) != 1800) {
		return;         /* it has no supply, or not its own */
	}
	address = HEART_ADDRESS;
	if (bus_open()) {
		said = "no answer";
		if (message(&who, NULL, 1) && message(NULL, &name, 1)) {
			said = "not the chip this is for";
			if (name == HEART_NAME && message(&mode, NULL, 1) && message(NULL, &was, 1)) {
				(void)message(afresh, NULL, 2);
				nap(NULL, 2);
				said = message(rest, NULL, 2) && message(&mode, NULL, 1) && message(NULL, &now, 1) && (now & 0x80) != 0 ?
				    "shut down" : "it did not take it";
			}
		}
	}
	bus_close();
	address = B2L_NFC_ADDRESS;
	b2l_diag_record("B2L IDLE: the heart rate sensor (%02x, its mode %02x): %s\n", name, was, said);
}

static bool look_owed;

static void
nfc_thread(__unused void *arg, __unused wait_result_t wait)
{
	nap(NULL, AFTER_MS);
	if (look_owed && b2l_try_begin(MARK_PATH)) {
		look();
		b2l_try_end(MARK_PATH);
	}
	uint32_t how = 2;
	PE_parse_boot_argn("b2l_idle_chips", &how, sizeof(how));
	if (how >= 2) {
		heart_rest();
	}
	thread_terminate(current_thread());
	/* NOTREACHED */
}

void
b2l_nfc_init(void)
{
	thread_t thread;
	uint8_t supply = 0;
	int on = 1;

	PE_parse_boot_argn("b2l_nfc", &on, sizeof(on));
	gpio = on == 0 ? 0 : ml_io_map(GPIO_PERIC1_PA, 0x1000);
	if (gpio == 0) {
		return;
	}
	const uint32_t con = rd(gpio, GPP6), dat = rd(gpio, GPP6 + 4);

	enable(NULL, false);
	wake(NULL, false);
	const bool known = b2l_pmic_rw(PMIC_TYPE, L22CTRL, 0, &supply) == 0;
	printf("B2L NFC: switched off (its pins were gpp6 CON %x DAT %x, its supply %s%02x)\n", con >> 8 & 0xff, dat >> 2 & 3,
	    known ? "" : "not read, ", supply);
	if (known && (supply & L22_ON) == 0 && L22_MV(supply) == 1800) {
		supply |= L22_ON;
		(void)b2l_pmic_rw(PMIC_TYPE, L22CTRL, 1, &supply);
	}
	/* asked once by each build: b2l_try_done reads the disk, there by now (as everything b2l_hakios_dev.h makes) */
	look_owed = on == 2 || !b2l_try_done(MARK_PATH);
	pmu = ml_io_map(PMU_PA, 0x1000);
	alive = ml_io_map(GPIO_ALIVE_PA, 0x1000);
	cmu = ml_io_map(CMU_PERIC1_PA, 0x4000);
	sysreg = ml_io_map(SYSREG_PERIC1_PA, 0x1000);
	bus = ml_io_map(BUS_PA, 0x1000);
	if (pmu != 0 && alive != 0 && cmu != 0 && sysreg != 0 && bus != 0 && kernel_thread_start(nfc_thread, NULL, &thread) == KERN_SUCCESS) {
		thread_deallocate(thread);
	}
}
#endif
