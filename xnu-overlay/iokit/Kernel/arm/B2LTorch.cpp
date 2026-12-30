/* SPDX-License-Identifier: BSD-2-Clause
 * The S10's flashlight: the rear LED on the S2MPB02's flash block (0x59 on
 * hsi2c@10920000, USI10 of PERIC1), lit by the torch pin gpg2-4 with the
 * flash pin gpg3-6 low, as Android's leds-s2mpb02 does it (its GPIO way).
 * Addresses, values and sources: b2l_torch_model.h. The same chip as Scion's
 * Galaxy S9 (Scion-Project/scion-kernel, drivers/camera/exynos/
 * hakios.s2mpb02_torch.c, APSL 2.0); its staged, read-back way is followed,
 * the code is ours.
 *
 * Writing to a PMIC is not like writing anywhere else: the S2MPB02 also makes
 * the cameras' supplies. Only the flash block's four registers (0x12-0x15)
 * are ever written, each read back; a write that does not read back ends all
 * writing for the run. The pins are the SoC's, so a restart puts the LED out
 * whatever happened.
 *
 * Boot argument b2l_torch=N (0 or none: nothing at all):
 *   1  look: the bus's clocks, its pins and mode, brought up; the chip's ID and
 *      the flash block's registers read; nothing written to the chip
 *   2  ... and the light on once, b2l_torch_secs (default 2, at most 10) at
 *      Android's 60 mA, b2l_torch_delay_s (default 15) after the driver
 *      starts, then off
 *   3  ... Android's setup written as in 2, and no light: ready for iOS
 *      (round 126, the loader's value from then on)
 * b2l_torch_code=C: the current code of the test, and the most iOS can ask
 * for (1 to 10, 20 mA a step; default 3). Off and staying off while the
 * battery is above 45 C, looked at when it is lit and every 20 s from then on.
 * The iOS side, round 126: Control Center's button and the Camera app reach
 * b2l_torch_set() through /dev/hakios-torch (bsd/kern/b2l_hakios_dev.h),
 * written by the camera library in cameracaptured (userspace/camera27), as on
 * malthiscode/ios-b1lte and Scion.
 *
 * Round 144: the chip has a second user, the camera driver (bsd/dev/b2l_camera.c),
 * whose sensors it feeds. It comes through b2l_s2mpb02_read() and _write():
 * the cameras' registers only, each at its one voltage (b2l_s2mpb02_model.h).
 * One lock for the bus, asked for a bounded time. And the pins' banks are
 * other drivers' too (GPG2: Bluetooth's wake line and two sensors' resets):
 * they are changed through b2l_pins_rmw() like everybody else's.
 */
#include <IOKit/IOService.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <kern/clock.h>
#include <pexpert/pexpert.h>
#include <arm64/b2l_diag.h>
#include "b2l_battery_model.h"
#include "b2l_s2mpb02_model.h"
#include "b2l_torch_model.h"

extern "C" bool b2l_battery_temperature_centi(int *centi);
extern "C" int b2l_torch_set(uint32_t permille);
extern "C" void b2l_pins_rmw(volatile uint32_t *reg, uint32_t mask, uint32_t value);     /* bsd/dev/b2l_shub.c */
#include "b2l_idle_chips.h"
extern "C" int b2l_pmic_rw(uint32_t type, uint32_t reg, uint32_t func, uint8_t *v);
extern "C" int b2l_s2mpb02_read(uint8_t reg, uint8_t *value);
extern "C" int b2l_s2mpb02_write(uint8_t reg, uint8_t value);
#define B2L_TORCH_LOCK_MS 200           /* the bus's: a message takes under one; no wait without an end, a restart may have stopped its holder */

class B2LTorch : public IOService {
	OSDeclareDefaultStructors(B2LTorch);
	IOMemoryMap *cmu0Map, *cmu1Map, *sysregMap, *gpio0Map, *gpio1Map, *i2cMap;
	volatile uint8_t *cmu0, *cmu1, *sysreg, *gpio0, *gpio1, *i2c;
	IOWorkLoop *loop;
	IOTimerEventSource *timer;
	IOLock *busLock;
	bool busUp;             /* the bus answered: the camera driver may use it */
	unsigned stage, secs, code, delayS, transferLogs;
	bool broken, ready, lit, testDone;

	static uint32_t rd(volatile uint8_t *b, unsigned off) { uint32_t v = *(volatile uint32_t *)(b + off); __asm__ volatile("dmb oshld" ::: "memory"); return v; }
	static void wr(volatile uint8_t *b, unsigned off, uint32_t v) { *(volatile uint32_t *)(b + off) = v; __asm__ volatile("dsb oshst" ::: "memory"); }
	/* Round 174: 400 kHz at most, as fields of 0x60, 0x64 and 0x68. The controller's reset, and every message begins with one, puts
	 * its own back: 26 MHz by 3840, 6.8 kHz, 5 ms for a register and up to 0.15 s for a camera's start. slowBus: left at that. */
	uint32_t timing[3];
	bool slowBus;
	uint32_t r(unsigned off) { return rd(i2c, off); }
	void w(unsigned off, uint32_t v) { wr(i2c, off, v); }
	static uint64_t uptimeUS() { uint64_t ns = 0; absolutetime_to_nanoseconds(mach_absolute_time(), &ns); return ns / 1000; }
	static IOMemoryMap *mapRange(uint64_t phys, IOByteCount length);
	void quiesce() { w(0x20, 0); w(0x24, r(0x24)); w(0x44, r(0x44) & ~(1u << 31)); w(0, r(0) & ~0xc0u); }
	void busTiming() { if (!slowBus) { w(0x68, (r(0x68) & ~0x00ff0000u) | timing[2]); w(0x64, (r(0x64) & ~0x000000ffu) | timing[1]); w(0x60, (r(0x60) & ~0x00ff0000u) | timing[0]); } }
	void resetController() { w(0, r(0) | (1u << 31)); w(0, r(0) & ~(1u << 31)); busTiming(); w(0, 8); w(8, 0x00ffffff); w(0x40, r(0x40) | (1u << 31)); }
	bool message(uint8_t *buf, unsigned n, bool read);
	bool lockBus();
	bool fetch(uint8_t reg, uint8_t *value);
	bool store(uint8_t reg, uint8_t value, uint8_t *back);
	bool get(uint8_t reg, uint8_t *value);
	bool put(uint8_t reg, uint8_t value);
	bool clocksOn();
	bool look();
	void restIdleChips();
	void pin(volatile uint8_t *bank, unsigned number, bool high);
	static void pins(volatile uint8_t *bank, unsigned off, uint32_t mask, uint32_t value) { b2l_pins_rmw((volatile uint32_t *)(bank + off), mask, value); }
	void dark();
	bool tooHot(int *centi);
	static void fire(OSObject *owner, IOTimerEventSource *sender);
public:
	bool start(IOService *provider) APPLE_KEXT_OVERRIDE;
	IOReturn setLevel(uint32_t permille);
	/* the same from a program's thread: not while the timer is at work */
	static IOReturn asked(OSObject *me, void *permille, void *, void *, void *) { return ((B2LTorch *)me)->setLevel((uint32_t)(uintptr_t)permille); }
	IOReturn ask(uint32_t permille) { return loop->runAction(&B2LTorch::asked, this, (void *)(uintptr_t)permille); }
	IOReturn cameraRead(uint8_t reg, uint8_t *value);
	IOReturn cameraWrite(uint8_t reg, uint8_t value);
};
OSDefineMetaClassAndStructors(B2LTorch, IOService);

static B2LTorch *gB2LTorch;             /* the light may be set */
static B2LTorch *gB2LPowerChip;         /* the chip answers: the cameras' supplies may be set */

IOMemoryMap *
B2LTorch::mapRange(uint64_t phys, IOByteCount length)
{
	IOMemoryDescriptor *d = IOMemoryDescriptor::withPhysicalAddress(phys, length, kIODirectionInOut);
	IOMemoryMap *m = d ? d->map(kIOMapInhibitCache) : NULL;
	OSSafeReleaseNULL(d);
	return m;
}

/* One HSI2C transaction with a STOP, as B2LBattery's. */
bool
B2LTorch::message(uint8_t *buf, unsigned n, bool read)
{
	if (!buf || !n || n > 8) return false;
	const unsigned budgetUS = 20000;
	const uint64_t begin = uptimeUS();
	resetController();
	w(0x48, r(0x48) & ~(1u << 31));
	w(4, 3u | (n << 4) | (n << 16));
	w(0, (r(0) & ~0xc0u) | 8u | (read ? 0x40u : 0x80u));
	w(0x40, r(0x40) | (1u << 31));
	w(0x70, (r(0x70) & ~0xff0fffffu) | ((uint32_t)B2L_TORCH_CHIP << 10));
	w(0x24, r(0x24)); w(0x20, 0x80);
	w(0x44, (r(0x44) & ~0x8003ffffu) | 0x80020000u | (read ? 0x10000u : 0) | n);
	unsigned at = 0;
	/* (looked at once more when the time is up: this thread may have been kept waiting itself, boot 157, and the bus long done) */
	for (bool last = false; !last;) {
		last = uptimeUS() - begin >= budgetUS;
		while (at < n) {
			uint32_t fifo = r(0x30);
			if (read) {
				if (fifo & (1u << 24)) break;
				buf[at++] = (uint8_t)r(0x38);
			} else {
				if ((fifo & 0x7f) >= 16) break;
				w(0x34, buf[at++]);
			}
		}
		if (at == n && (r(0x24) & 0x80) && (read || (r(0x30) & 0x100))) {
			bool nack = (r(0x24) & (1u << 10)) != 0;      /* no device */
			quiesce();
			return !nack;
		}
		IODelay(5);
	}
	if (transferLogs++ < 8) {
		b2l_diag_record("B2L TORCH I2C: read=%d n=%u done=%u int=0x%x trans=0x%x fifo=0x%x\n",
		    read, n, at, r(0x24), r(0x50), r(0x30));
	}
	resetController(); quiesce();
	return false;
}

bool
B2LTorch::lockBus()
{
	for (unsigned ms = 0; ms < B2L_TORCH_LOCK_MS; ms++) {
		if (IOLockTryLock(busLock)) return true;
		IODelay(1000);
	}
	b2l_diag_record("B2L TORCH I2C: the bus is not given back\n");
	return false;
}

/* with the bus held: a register read is two messages, a write and its check four */
bool
B2LTorch::fetch(uint8_t reg, uint8_t *value)
{
	return message(&reg, 1, false) && message(value, 1, true);
}

bool
B2LTorch::store(uint8_t reg, uint8_t value, uint8_t *back)
{
	uint8_t b[2] = { reg, value };
	return message(b, 2, false) && fetch(reg, back) && *back == value;
}

bool
B2LTorch::get(uint8_t reg, uint8_t *value)
{
	if (!lockBus()) return false;
	const bool ok = fetch(reg, value);
	IOLockUnlock(busLock);
	return ok;
}

/* The flash block's registers only, every write read back. */
bool
B2LTorch::put(uint8_t reg, uint8_t value)
{
	if (broken || !b2l_torch_writable(reg)) return false;
	uint8_t back = 0;
	if (!lockBus()) return false;
	const bool ok = store(reg, value, &back);
	IOLockUnlock(busLock);
	if (ok) return true;
	b2l_diag_record("B2L TORCH: register 0x%x: wrote 0x%x, read back 0x%x: no more writing for this run\n",
	    reg, value, back);
	broken = true;
	return false;
}

/* The camera driver's: its registers and no other, each write read back. What fails is said to it: the light is not its business. */
IOReturn
B2LTorch::cameraRead(uint8_t reg, uint8_t *value)
{
	if (!busUp || value == NULL || !b2l_pb02_camera_reads(reg)) return kIOReturnNotPermitted;
	return get(reg, value) ? kIOReturnSuccess : kIOReturnIOError;
}

IOReturn
B2LTorch::cameraWrite(uint8_t reg, uint8_t value)
{
	uint8_t ctrlAt = 0, voltsAt = 0, ctrl = 0, volts = 0, back = 0;
	IOReturn result = kIOReturnIOError;
	if (!busUp || !b2l_pb02_camera_reads(reg)) return kIOReturnNotPermitted;
	if (!lockBus()) return kIOReturnTimeout;
	if (!b2l_pb02_buck_of(reg, &ctrlAt, &voltsAt) || (fetch(ctrlAt, &ctrl) && fetch(voltsAt, &volts))) {
		result = !b2l_pb02_camera_may(reg, value, ctrl, volts) ? kIOReturnNotPermitted :
		    store(reg, value, &back) ? kIOReturnSuccess : kIOReturnIOError;
	}
	IOLockUnlock(busLock);
	if (result != kIOReturnSuccess) {
		b2l_diag_record("B2L TORCH: the cameras' register 0x%x: 0x%x %s (reads 0x%x)\n", reg, value,
		    result == kIOReturnNotPermitted ? "is not for it" : "did not take", back);
	}
	return result;
}

/* The clocks of USI10, of PERIC1's GPIO and SYSREG, and of PERIC0's GPIO:
 * forced on; the controller's input clock taken from OSCCLK when the mux
 * had CMU_TOP's branch (whose rate is not known here). */
bool
B2LTorch::clocksOn()
{
	static const unsigned gates1[] = { B2L_TORCH_GATE_GPIO1, B2L_TORCH_GATE_SYSREG1, B2L_TORCH_GATE_RSTN10,
	    B2L_TORCH_GATE_IPCLK10, B2L_TORCH_GATE_PCLK10 };
	static const unsigned qchs1[] = { B2L_TORCH_QCH_GPIO1, B2L_TORCH_QCH_SYSREG1, B2L_TORCH_QCH_USI10 };
	b2l_diag_record("B2L TORCH CMU: peric1 mux 0x%x div 0x%x gates gpio 0x%x sysreg 0x%x rstn 0x%x ipclk 0x%x pclk 0x%x "
	    "qch gpio 0x%x sysreg 0x%x usi10 0x%x; peric0 gpio gate 0x%x qch 0x%x\n",
	    rd(cmu1, B2L_TORCH_MUX_USI10), rd(cmu1, B2L_TORCH_DIV_USI10), rd(cmu1, B2L_TORCH_GATE_GPIO1),
	    rd(cmu1, B2L_TORCH_GATE_SYSREG1), rd(cmu1, B2L_TORCH_GATE_RSTN10), rd(cmu1, B2L_TORCH_GATE_IPCLK10),
	    rd(cmu1, B2L_TORCH_GATE_PCLK10), rd(cmu1, B2L_TORCH_QCH_GPIO1), rd(cmu1, B2L_TORCH_QCH_SYSREG1),
	    rd(cmu1, B2L_TORCH_QCH_USI10), rd(cmu0, B2L_TORCH_GATE_GPIO0), rd(cmu0, B2L_TORCH_QCH_GPIO0));
	for (unsigned i = 0; i < sizeof(gates1) / sizeof(gates1[0]); i++) {
		wr(cmu1, gates1[i], b2l_torch_gate_on(rd(cmu1, gates1[i])));
	}
	for (unsigned i = 0; i < sizeof(qchs1) / sizeof(qchs1[0]); i++) {
		wr(cmu1, qchs1[i], b2l_torch_qch_on(rd(cmu1, qchs1[i])));
	}
	wr(cmu0, B2L_TORCH_GATE_GPIO0, b2l_torch_gate_on(rd(cmu0, B2L_TORCH_GATE_GPIO0)));
	wr(cmu0, B2L_TORCH_QCH_GPIO0, b2l_torch_qch_on(rd(cmu0, B2L_TORCH_QCH_GPIO0)));
	uint32_t mux = rd(cmu1, B2L_TORCH_MUX_USI10);
	if (mux & (1u << 4)) {
		wr(cmu1, B2L_TORCH_MUX_USI10, mux & ~(1u << 4));
		const uint64_t begin = uptimeUS();
		while ((rd(cmu1, B2L_TORCH_MUX_USI10) & (1u << 7)) && uptimeUS() - begin < 1000) IODelay(1);
		b2l_diag_record("B2L TORCH CMU: USI10's mux moved to OSCCLK (0x%x -> 0x%x)\n", mux, rd(cmu1, B2L_TORCH_MUX_USI10));
	}
	return b2l_torch_ipclk(rd(cmu1, B2L_TORCH_MUX_USI10), rd(cmu1, B2L_TORCH_DIV_USI10)) != 0;
}

/* Step 1: the bus up and the chip read; nothing written to the chip. */
bool
B2LTorch::look()
{
	cmu0Map = mapRange(B2L_TORCH_CMU_PERIC0_PA, 0x4000);
	cmu1Map = mapRange(B2L_TORCH_CMU_PERIC1_PA, 0x4000);
	sysregMap = mapRange(B2L_TORCH_SYSREG1_PA, 0x1000);
	gpio0Map = mapRange(B2L_TORCH_GPIO0_PA, 0x1000);
	gpio1Map = mapRange(B2L_TORCH_GPIO1_PA, 0x1000);
	i2cMap = mapRange(B2L_TORCH_HSI2C_PA, 0x1000);
	if (!cmu0Map || !cmu1Map || !sysregMap || !gpio0Map || !gpio1Map || !i2cMap) {
		b2l_diag_record("B2L TORCH: a block could not be mapped\n");
		return false;
	}
	cmu0 = (volatile uint8_t *)cmu0Map->getVirtualAddress();
	cmu1 = (volatile uint8_t *)cmu1Map->getVirtualAddress();
	sysreg = (volatile uint8_t *)sysregMap->getVirtualAddress();
	gpio0 = (volatile uint8_t *)gpio0Map->getVirtualAddress();
	gpio1 = (volatile uint8_t *)gpio1Map->getVirtualAddress();
	i2c = (volatile uint8_t *)i2cMap->getVirtualAddress();

	if (!clocksOn()) {
		b2l_diag_record("B2L TORCH: USI10's input clock is not known (mux 0x%x): the bus is left alone\n",
		    rd(cmu1, B2L_TORCH_MUX_USI10));
		return false;
	}
	const uint32_t ipclk = b2l_torch_ipclk(rd(cmu1, B2L_TORCH_MUX_USI10), rd(cmu1, B2L_TORCH_DIV_USI10));
	const uint32_t usi = rd(sysreg, B2L_TORCH_USI10_OFF), pinsNow = rd(gpio1, B2L_TORCH_GPP6);
	b2l_diag_record("B2L TORCH BUS: usi10 0x%x (4 is I2C), gpp6 CON 0x%x PUD 0x%x, input clock %u Hz; torch pin gpg2-4 "
	    "CON %x DAT %u, flash pin gpg3-6 CON %x DAT %u\n", usi, pinsNow, rd(gpio1, B2L_TORCH_GPP6 + 8), ipclk,
	    (rd(gpio0, B2L_TORCH_GPG2) >> (4 * B2L_TORCH_PIN)) & 0xF, (rd(gpio0, B2L_TORCH_GPG2 + 4) >> B2L_TORCH_PIN) & 1,
	    (rd(gpio1, B2L_TORCH_GPG3) >> (4 * B2L_TORCH_FLASH_PIN)) & 0xF,
	    (rd(gpio1, B2L_TORCH_GPG3 + 4) >> B2L_TORCH_FLASH_PIN) & 1);
	if ((usi & 0x7) != B2L_TORCH_USI_I2C) wr(sysreg, B2L_TORCH_USI10_OFF, B2L_TORCH_USI_I2C);
	if (!b2l_torch_bus_pins_ok(pinsNow)) pins(gpio1, B2L_TORCH_GPP6, 0xFFu, b2l_torch_bus_pins(pinsNow));
	pins(gpio1, B2L_TORCH_GPP6 + 8, 0xFFu, 0);       /* no pull: the DT's pin-pud 0 */
	__asm__ volatile("dsb sy" ::: "memory");

	uint32_t div, t, t1;
	b2l_hsi2c_fast_timing(ipclk, &div, &t, &t1);
	timing[0] = t1 << 16;
	timing[1] = t;
	timing[2] = div << 16;
	w(0xC4, 0);                                    /* usi_con: out of reset */
	w(0, r(0) | (1u << 31)); w(0, r(0) & ~(1u << 31));
	busTiming();
	w(0, 8);                                       /* HSI2C_MASTER */
	w(8, 0x00FFFFFF);                              /* trailing count */
	w(0x40, r(0x40) | (1u << 31));                 /* auto mode */

	uint8_t id = 0;
	struct b2l_torch_regs now = {};
	bool there = get(B2L_TORCH_REG_ID, &id);
	if (!there) {
		slowBus = true;         /* as slow as it always answered */
		there = get(B2L_TORCH_REG_ID, &id);
	}
	if (!there) {
		b2l_diag_record("B2L TORCH: no answer at 0x%x (fs3 0x%x fs2 0x%x fs1 0x%x)\n", B2L_TORCH_CHIP, r(0x68), r(0x64),
		    r(0x60));
		return false;
	}
	bool all = get(B2L_TORCH_FLED_CTRL1, &now.ctrl1) && get(B2L_TORCH_FLED_CTRL2, &now.ctrl2) &&
	    get(B2L_TORCH_FLED_CUR1, &now.cur1) && get(B2L_TORCH_FLED_TIME1, &now.time1);
	b2l_diag_record("B2L TORCH: S2MPB02 ID 0x%x; FLED_CTRL1 0x%x CTRL2 0x%x CUR1 0x%x TIME1 0x%x%s\n", id, now.ctrl1,
	    now.ctrl2, now.cur1, now.time1, all ? "" : " (not all read)");
	busUp = all;
	__asm__ volatile("dmb ish" ::: "memory");
	if (all) {
		gB2LPowerChip = this;
		restIdleChips();
	}
	return all;
}

/* Round 171 (b2l_idle_chips.h): each looked at, told of, and put to rest if it is not. b2l_idle_chips=1: only looked at. */
void
B2LTorch::restIdleChips()
{
	uint32_t how = 2;
	PE_parse_boot_argn("b2l_idle_chips", &how, sizeof(how));
	if (how == 0) return;
	for (unsigned i = 0; i < B2L_IDLE_PINS; i++) {
		const struct b2l_idle_pin *const p = &b2l_idle_pins[i];
		volatile uint8_t *const bank = (p->block ? gpio1 : gpio0) + p->bank;
		const uint32_t con = rd(bank, 0), level = rd(bank, 4), pull = rd(bank, 8);
		const bool rests = b2l_idle_pin_rests(p, con, level, pull);
		if (!rests && how >= 2) {
			if (p->out) pin(bank, p->pin, false);
			else pins(bank, 0, 0xFu << (4 * p->pin), 0);
			pins(bank, 8, 0xFu << (4 * p->pin), 1u << (4 * p->pin));
		}
		b2l_diag_record("B2L IDLE: %s: its switch was CON %x, level %u, pull %x%s\n", p->what, con >> (4 * p->pin) & 0xF, level >> p->pin & 1,
		    pull >> (4 * p->pin) & 0xF, rests ? ": at rest" : how < 2 ? "" : ": off now");
	}
	uint8_t v = 0, back = 0;
	if (get(B2L_IDLE_GRIP_REG, &v)) {
		bool done = true;
		if ((v & B2L_IDLE_GRIP_ON) && how >= 2) {
			const uint8_t off = (uint8_t)(v & ~B2L_IDLE_GRIP_ON);
			done = b2l_idle_grip_may(B2L_IDLE_GRIP_REG, off) && lockBus();
			if (done) {
				done = store(B2L_IDLE_GRIP_REG, off, &back);
				IOLockUnlock(busLock);
			}
		}
		b2l_diag_record("B2L IDLE: the grip sensor's supply (LDO17) was %x: %s\n", v, !(v & B2L_IDLE_GRIP_ON) ? "off already" :
		    how < 2 ? "on" : done ? "off now" : "it did not take");
	}
	if (b2l_pmic_rw(1, B2L_IDLE_CARD_REG, 0, &v) == 0) {
		bool done = true;
		if ((v & B2L_IDLE_CARD_ON) && how >= 2) {
			back = (uint8_t)(v & ~B2L_IDLE_CARD_ON);
			done = b2l_pmic_rw(1, B2L_IDLE_CARD_REG, 1, &back) == 0;
		}
		b2l_diag_record("B2L IDLE: the secure element's supply (LDO28M) was %x: %s\n", v, !(v & B2L_IDLE_CARD_ON) ? "off already" :
		    how < 2 ? "on" : done ? "off now" : "it did not take");
	}
}

/* A pin: an output at the level given (DAT first, then CON). */
void
B2LTorch::pin(volatile uint8_t *bank, unsigned number, bool high)
{
	pins(bank, 4, 1u << number, b2l_torch_dat(0, number, high));
	pins(bank, 0, 0xFu << (4 * number), b2l_torch_con_output(0, number));
}

void
B2LTorch::dark()
{
	if (gpio0 == NULL || gpio1 == NULL) return;
	pin(gpio0 + B2L_TORCH_GPG2, B2L_TORCH_PIN, false);
	pin(gpio1 + B2L_TORCH_GPG3, B2L_TORCH_FLASH_PIN, false);
	lit = false;
}

bool
B2LTorch::tooHot(int *centi)
{
	*centi = 0;
	return b2l_battery_temperature_centi(centi) && *centi > B2L_TORCH_HOT_CENTI_C;
}

/* For the iOS side to come: 0 off, 1 to 1000 lit (at most the test's code). */
IOReturn
B2LTorch::setLevel(uint32_t permille)
{
	int centi;
	if (!ready) return kIOReturnNotReady;
	if (permille == 0) {
		dark();
		return kIOReturnSuccess;
	}
	if (tooHot(&centi)) {
		dark();
		b2l_diag_record("B2L TORCH: the battery is at %d.%02d C: the light stays off\n", centi / 100, centi % 100);
		return kIOReturnBusy;
	}
	uint8_t cur = 0;
	const uint8_t c = b2l_torch_code(permille, code);
	if (!get(B2L_TORCH_FLED_CUR1, &cur) || !put(B2L_TORCH_FLED_CUR1, (uint8_t)((cur & 0xF0u) | c))) {
		dark();
		return kIOReturnIOError;
	}
	pin(gpio1 + B2L_TORCH_GPG3, B2L_TORCH_FLASH_PIN, false);
	pin(gpio0 + B2L_TORCH_GPG2, B2L_TORCH_PIN, true);
	lit = true;
	if (testDone) timer->setTimeoutMS(B2L_TORCH_WATCH_MS);
	return kIOReturnSuccess;
}

extern "C" int
b2l_torch_set(uint32_t permille)
{
	return gB2LTorch != NULL ? (int)gB2LTorch->ask(permille) : (int)kIOReturnNotReady;
}

/* 0: done; anything else: the chip did not answer, or this is not a register of the cameras' */
extern "C" int
b2l_s2mpb02_read(uint8_t reg, uint8_t *value)
{
	return gB2LPowerChip != NULL ? (int)gB2LPowerChip->cameraRead(reg, value) : (int)kIOReturnNotReady;
}

extern "C" int
b2l_s2mpb02_write(uint8_t reg, uint8_t value)
{
	return gB2LPowerChip != NULL ? (int)gB2LPowerChip->cameraWrite(reg, value) : (int)kIOReturnNotReady;
}

void
B2LTorch::fire(OSObject *owner, IOTimerEventSource *sender)
{
	B2LTorch *me = (B2LTorch *)owner;
	if (me->testDone) {
		/* lit for iOS: a light left on is looked at again, not only the asking for one */
		int centi;
		if (!me->lit) return;
		if (me->tooHot(&centi)) {
			me->dark();
			b2l_diag_record("B2L TORCH: the battery is at %d.%02d C: the light goes out\n", centi / 100, centi % 100);
			return;
		}
		sender->setTimeoutMS(B2L_TORCH_WATCH_MS);
		return;
	}
	if (me->lit) {
		me->dark();
		me->testDone = true;
		b2l_diag_record("B2L TORCH: 2: off after %u s (torch and flash pins low)\n", me->secs);
		return;
	}
	if (!me->look()) {
		me->testDone = true;
		return;
	}
	if (me->stage < 2) {
		me->testDone = true;
		b2l_diag_record("B2L TORCH: 1: looked only (b2l_torch=1)\n");
		return;
	}
	struct b2l_torch_regs now = {};
	if (!me->get(B2L_TORCH_FLED_CTRL1, &now.ctrl1) || !me->get(B2L_TORCH_FLED_CTRL2, &now.ctrl2) ||
	    !me->get(B2L_TORCH_FLED_CUR1, &now.cur1) || !me->get(B2L_TORCH_FLED_TIME1, &now.time1)) {
		me->testDone = true;
		return;
	}
	const struct b2l_torch_regs want = b2l_torch_setup(now, (uint8_t)me->code);
	bool ok = (want.ctrl1 == now.ctrl1 || me->put(B2L_TORCH_FLED_CTRL1, want.ctrl1)) &&
	    (want.cur1 == now.cur1 || me->put(B2L_TORCH_FLED_CUR1, want.cur1)) &&
	    (want.time1 == now.time1 || me->put(B2L_TORCH_FLED_TIME1, want.time1)) &&
	    (want.ctrl2 == now.ctrl2 || me->put(B2L_TORCH_FLED_CTRL2, want.ctrl2));
	b2l_diag_record("B2L TORCH: 2: Android's setup %s: CTRL1 0x%x CTRL2 0x%x CUR1 0x%x TIME1 0x%x\n",
	    ok ? "written and read back" : "FAILED", want.ctrl1, want.ctrl2, want.cur1, want.time1);
	if (!ok) {
		me->dark();
		me->testDone = true;
		return;
	}
	me->ready = true;
	gB2LTorch = me;
	if (me->stage >= 3) {
		me->dark();
		me->testDone = true;
		b2l_diag_record("B2L TORCH: 3: ready for iOS, dark; at most code %u (%u mA)\n", me->code,
		    b2l_torch_milliamps((uint8_t)me->code));
		return;
	}
	const IOReturn result = me->setLevel(1000);
	b2l_diag_record("B2L TORCH: 2: the light %s for %u s at code %u (%u mA)\n", result == kIOReturnSuccess ? "on" :
	    "NOT on", me->secs, me->code, b2l_torch_milliamps((uint8_t)me->code));
	if (result != kIOReturnSuccess) {
		me->testDone = true;
		return;
	}
	sender->setTimeoutMS(me->secs * 1000);
}

bool
B2LTorch::start(IOService *provider)
{
	if (!IOService::start(provider)) return false;
	stage = 0;
	if (!PE_parse_boot_argn("b2l_torch", &stage, sizeof(stage)) || stage == 0) {
		return false;            /* nothing at all */
	}
	if (stage > 3) stage = 3;
	secs = 2; code = B2L_TORCH_CODE_DEFAULT; delayS = 15;
	PE_parse_boot_argn("b2l_torch_secs", &secs, sizeof(secs));
	PE_parse_boot_argn("b2l_torch_code", &code, sizeof(code));
	PE_parse_boot_argn("b2l_torch_delay_s", &delayS, sizeof(delayS));
	secs = secs == 0 ? 2 : secs > 10 ? 10 : secs;
	code = code == 0 ? B2L_TORCH_CODE_DEFAULT : code > B2L_TORCH_CODE_CAP ? B2L_TORCH_CODE_CAP : code;
	delayS = delayS > 120 ? 120 : delayS;
	loop = IOWorkLoop::workLoop();
	timer = IOTimerEventSource::timerEventSource(this, &B2LTorch::fire);
	busLock = IOLockAlloc();
	if (!loop || !timer || !busLock || loop->addEventSource(timer) != kIOReturnSuccess) return false;
	b2l_diag_record("B2L TORCH: b2l_torch=%u: in %u s, %s\n", stage, delayS,
	    stage >= 3 ? "the bus, the chip, Android's setup, and no light: ready for iOS" :
	    stage == 2 ? "the bus, the chip, then the rear light for a moment" : "the bus and the chip, read only");
	timer->setTimeoutMS(delayS * 1000 + 1);
	registerService();
	return true;
}
