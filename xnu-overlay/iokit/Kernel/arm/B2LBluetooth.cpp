/* SPDX-License-Identifier: BSD-2-Clause
 * From malthiscode/ios-b1lte (branch ios-27, commit 8063f4d, drivers/bluetooth/B2LBluetooth.cpp, BSD-2-Clause),
 * the same phone. Changed for this tree, each place marked "S10 port":
 *   - the patch RAM file does not come from a SYSTEM partition (this tree has none) but from a slot inside the
 *     kernel image, empty in every public build and filled on the owner's computer by
 *     scripts/attach-bt-firmware.py (b2l_bt_slot.h); it is checked by its length and SHA-256;
 *   - "Wi-Fi's firmware is in" is this tree's b2l_wifi_dma_live (osfmk/arm64/b2l_wifi_diag.c);
 *   - round 136: the H4 worker says each link's life (b2l_bt_links.h: made, ended and why, how long each side had
 *     been silent, sniff mode, supervision timeout) and which iAP2 messages pass with an accessory
 *     (b2l_iap2_trace.h: numbers and lengths, never a value); boot-arg b2l_bt_iap2=0 turns the second off.
 *   - round 144: what bluetoothd's socket has no room for is kept and given again, never dropped in the middle of
 *     the stream; a bluetoothd that comes back does not get the tail of a packet that began before it.
 *   - round 149: iOS's Low Energy scans are translated for this chip (b2l_bt_lescan.h), and the line goes at 921600
 *     baud once the chip runs its firmware (fasterLine), back at 115200 if the chip does not follow.
 *   - round 128: the H4 worker counts what passes (b2l_bt_traffic.h) and says the sums, and a refusal's line
 *     says the subcode the chip gives back and iOS's first parameter.
 * Everything else is as it was written there, log lines included.
 *
 * B2L Bluetooth, step 1 (B1L-0210): does the BCM4375's Bluetooth half answer HCI on its UART?
 *
 * The S10's BCM4375 runs Wi-Fi over PCIe (B2LWifi.cpp) and Bluetooth over the dedicated UART_BT
 * (uart@10840000, DT alias uart1, "samsung,rts-gpio-control", USI v2).  Values come from the S10's
 * live DTB and the Samsung 4.14 kernel (drivers/bluetooth/bcm43xx.c, drivers/tty/serial/samsung.c,
 * cal-if/exynos9820/cmucal-sfr.c, pinctrl-exynos-arm64.c):
 *   /bluetooth gpios = <gpm8 0>, <gpg2 0>, <gpa2 3>: BT_EN (pinctrl@15C30000 +0x100),
 *   BT_WAKE (pinctrl@10430000 +0xC0), HOST_WAKE (pinctrl@15850000 +0x40, input, read only).
 *   UART pins gpq0-0..3 (pinctrl@15850000 +0xA0), function 2, pull-up.
 *   Clock: CMU_PERIC1 UART_BT_USER mux (bit 4: 0 = OSCCLK 26 MHz) -> DIV_CLK_PERIC1_UART_BT -> gates.
 *
 * What it does, in a thread, never in start():
 *   A (always, read only): DT node, pin banks, CMU_PERIC1 mux/div/gates/QCH of UART_BT.
 *   B (b2l_bt>=2, default): only if the UART_BT gates are open, after B2LWifi's firmware seed is
 *     ready + 30 s (BT_REG_ON is not raised while WLAN comes up): the UART_BT user mux moved to
 *     OSCCLK (boot value 0x10 = CLKCMU_PERIC1_IP, rate unknown; restored at the end, step 1b),
 *     UART registers read, then UART at 115200 8N1 with RTS/CTS, BT_WAKE=1, BT_EN=1, 100 ms
 *     (bcm43xx.c), HCI_Reset and HCI_Read_Local_Version, the answers logged, then BT_EN=0 and
 *     BT_WAKE=0 again: the chip ends powered off as Android leaves it at boot (rfkill blocked).
 *   Every register written is logged with its value before.  Nothing writes storage.
 *   Build 0211 observed: HCI_Reset OK, ROM hci=9 lmp=9 manufacturer=0xf lmp_subver=0x1111.
 *   C (b2l_bt>=3, default; step 2): between the ROM version and power-off, Read_Local_Name, then the
 *     patch RAM as Linux btbcm_patchram: Download_Minidriver (0xfc2e), 50 ms, every .hcd record
 *     (Write_RAM 0xfc4c ... Launch_RAM 0xfc4e) each waiting for its Command Complete, 250 ms,
 *     HCI_Reset, version and name again.  The .hcd is bcm4375B1_semco.hcd, from the phone's vendor, kept
 *     out of git: S10 port, it is in the kernel image's slot (b2l_bt_slot.h), read by b2l_bt_fetch().
 *
 * Kill switch: b2l_bt=0 (nothing at all), b2l_bt=1 (A only), b2l_bt=2 (A+B, no firmware).
 * Log prefix "B2L BLUETOOTH" ("B2L BT" is the kernel backtrace marker).
 */
#include <pexpert/arm64/board_config.h>
#if defined(B2L)
#include <IOKit/IOService.h>
#include <IOKit/IOLib.h>
#include <pexpert/pexpert.h>
#include <pexpert/device_tree.h>
#include <arm64/b2l_diag.h>
#include <kern/thread.h>
#include <kern/clock.h>
#include <sys/errno.h>
#include <sys/kern_control.h>
#include <sys/kpi_mbuf.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOLocks.h>
#include <libkern/c++/OSData.h>
extern "C" void thread_set_thread_name(thread_t, const char *);

extern "C" vm_offset_t ml_io_map(vm_offset_t, vm_size_t);
extern "C" void b2l_pins_rmw(volatile uint32_t *reg, uint32_t mask, uint32_t value);     /* bsd/dev/b2l_shub.c */
extern "C" {
/* S10 port: 1 from the Wi-Fi firmware's download on (osfmk/arm64/b2l_wifi_diag.c); 0 while it has not started. */
extern volatile int b2l_wifi_dma_live;
extern void b2l_sha256(const void *, size_t, uint8_t[32]);
}
#define b2l_wifi_fw_state b2l_wifi_dma_live
#include "b2l_bt_slot.h"
#include "b2l_bt_traffic.h"   /* S10 port, round 128 */
#include "b2l_bt_lescan.h"    /* S10 port, round 149 */
#include "b2l_bt_links.h"     /* S10 port, round 136 */
#include "b2l_bt_rest.h"      /* S10 port, round 164 */
#include "b2l_iap2_trace.h"   /* S10 port, round 136 */

/* Step 2: patch RAM file. S10 port: the slot below is part of the kernel image; a public build has it empty
 * (length 0) and the chip then stays on its ROM, which bluetoothd does not accept. State: 0 pending, 1 ready,
 * <0 -errno. The copy is freed by the thread. */
#define BT_HCD_CAP B2L_BT_SLOT_CAP   /* bcm4375B1_semco.hcd is 176 645 bytes */
static uint8_t *b2l_bt_hcd;
static size_t b2l_bt_hcd_len;
static volatile int b2l_bt_fw_state;
/* volatile: the compiler must not take the bytes it sees here for the bytes that will be there. */
__attribute__((used, section("__DATA,__b2l_bthcd")))
volatile struct b2l_bt_slot b2l_bt_slot_image = { B2L_BT_SLOT_MAGIC_INIT, 0, 0, { 0 }, { 0 } };

static void
b2l_bt_fetch(void)
{
	int level = 4;
	PE_parse_boot_argn("b2l_bt", &level, sizeof(level));
	if (level < 3) {
		b2l_bt_fw_state = -1;
		return;
	}
	const volatile struct b2l_bt_slot *slot = &b2l_bt_slot_image;
	uint32_t len = slot->length;
	int e = 0;
	if (len == 0) {
		e = ENOENT;
	} else if (len > B2L_BT_SLOT_CAP) {
		e = EFBIG;
	} else if ((b2l_bt_hcd = (uint8_t *)IOMallocData(BT_HCD_CAP)) == nullptr) {
		e = ENOMEM;
	} else {
		uint8_t want[32], have[32];
		for (uint32_t i = 0; i < len; i++) {
			b2l_bt_hcd[i] = slot->data[i];
		}
		for (unsigned i = 0; i < 32; i++) {
			want[i] = slot->sha256[i];
		}
		b2l_sha256(b2l_bt_hcd, len, have);
		if (memcmp(want, have, sizeof(have)) != 0 || !b2l_bt_slot_records(b2l_bt_hcd, len)) {
			e = EBADMSG;
			IOFreeData(b2l_bt_hcd, BT_HCD_CAP);
			b2l_bt_hcd = nullptr;
		}
	}
	b2l_bt_hcd_len = e ? 0 : (size_t)len;
	__asm__ volatile("dmb ish" ::: "memory");
	b2l_bt_fw_state = e ? -e : 1;
	b2l_diag_record("B2L BLUETOOTH FW: patch RAM from the image's slot: %u bytes, error %d%s\n", len, e,
	    e == ENOENT ? " (empty: a public image, scripts/attach-bt-firmware.py fills it)" : "");
}
#include "b2l_soc.h"   /* S10 port: beside the drivers here, <pexpert/arm64/b2l_soc.h> there */
#define BT_PIN_ALIVE_PHYS   B2L_SOC_GPIO_ALIVE_PA   /* gpa0..4, gpq0 */
#define BT_PIN_PERI0_PHYS   B2L_SOC_GPIO_PERIC0_PA   /* gpp0..3, gpg0, gpg1, gpg2, gpg4 */
#define BT_PIN_CMGP_PHYS    0x15C30000ULL   /* gpm0..31, one pin each */
#define BT_GPA2             0x040u
#define BT_GPQ0             0x0A0u
#define BT_GPG2             0x0C0u
#define BT_GPM8             0x100u
#define BT_HOSTWAKE_PIN     3u
#define BT_HOST_WAKE        19u             /* gpa2-3: up while the chip has something for us (B2LWakePins.h) */
#define BT_REST_WAIT_MS     250u            /* round 171: at rest, until that pin rises; its FIFO is looked at this often all the same */
extern "C" bool b2l_wake_pin_wait(unsigned pin, uint32_t ms);
extern "C" void b2l_wake_pin_kick(unsigned pin);
#define BT_REST_POLL_MS     30u             /* round 164: the UART while the chip rests; RTS holds what is more than its FIFO */
#define PIN_CON 0x00u
#define PIN_DAT 0x04u
#define PIN_PUD 0x08u

#define BT_CMU_PHYS         0x10800000ULL   /* CMU_PERIC1 */
#define BT_CMU_MUX          0x01c0u         /* PLL_CON0_MUX_CLKCMU_PERIC1_UART_BT_USER: bit 4 sel, bit 7 busy */
#define BT_CMU_MUX2         0x01c8u
#define BT_CMU_DIV          0x1814u         /* DIV_CLK_PERIC1_UART_BT: ratio bits 0..3 */
#define BT_CMU_GATE_RST     0x2020u         /* gates: bit 20 manual, bit 21 value, bit 28 auto */
#define BT_CMU_GATE_IPCLK   0x2098u
#define BT_CMU_GATE_PCLK    0x209cu
#define BT_CMU_QCH          0x3038u         /* QCH_CON_UART_BT_QCH: bit 0 hw enable, bit 1 clock req */
#define BT_OSCCLK_HZ        26000000u       /* DT oscclk clock-frequency 0x18cba80 */

#define BT_UART_PHYS        0x10840000ULL
#define U_LCON    0x00u
#define U_CON     0x04u
#define U_FCON    0x08u
#define U_MCON    0x0Cu
#define U_TRSTAT  0x10u
#define U_ERSTAT  0x14u
#define U_FSTAT   0x18u
#define U_MSTAT   0x1Cu
#define U_TXH     0x20u
#define U_RXH     0x24u
#define U_BRDIV   0x28u
#define U_FRACVAL 0x2Cu
#define U_INTP    0x30u
#define U_INTM    0x38u
#define USI_CON   0xC4u
#define USI_OPT   0xC8u
#define UFSTAT_TXFULL (1u << 24)
#define UFSTAT_RXFULL (1u << 8)
#define UTRSTAT_TXE   (1u << 2)

/* samsung.c with has_fracval: div = rate/baud rounded, UBRDIV = div/16 - 1, UFRACVAL = div % 16. */
static constexpr uint32_t bt_div(uint32_t rate, uint32_t baud) { return (rate + baud / 2) / baud; }
static_assert(bt_div(BT_OSCCLK_HZ, 115200) / 16 - 1 == 13 && bt_div(BT_OSCCLK_HZ, 115200) % 16 == 2,
    "26 MHz / 115200 must give UBRDIV 13, UFRACVAL 2 as Linux");

class B2LBluetooth : public IOService {
	OSDeclareDefaultStructors(B2LBluetooth);
	volatile uint8_t *alive, *peri0, *cmgp, *cmu, *uart;
	IOService *btEntry;      /* the registry entry "bluetooth", there from the start (round 135) */
	int level;
	uint32_t muxBoot;

	static uint32_t rd(volatile uint8_t *b, unsigned o) {
		uint32_t v = *(volatile uint32_t *)(b + o);
		__asm__ volatile("dmb oshld" ::: "memory");
		return v;
	}
	static void wr(volatile uint8_t *b, unsigned o, uint32_t v) {
		*(volatile uint32_t *)(b + o) = v;
		__asm__ volatile("dsb oshst" ::: "memory");
	}
	/* Logged write: the value before is in the log (owner's rule for unknown blocks). */
	static void wrl(const char *what, volatile uint8_t *b, unsigned o, uint32_t v) {
		uint32_t before = rd(b, o);
		wr(b, o, v);
		b2l_diag_record("B2L BLUETOOTH: write %s +%#x %#x -> %#x (read back %#x)\n", what, o, before, v, rd(b, o));
	}
	static void setPinFunc(const char *what, volatile uint8_t *b, unsigned bank, unsigned pin, uint32_t func) {
		pinBits(what, b, bank + PIN_CON, 0xfu << (pin * 4), func << (pin * 4));
	}
	/* Round 144: GPG2 is the torch's and two cameras' too, and a bank has no "set" register: the one lock of all of them. */
	static void pinBits(const char *what, volatile uint8_t *b, unsigned o, uint32_t mask, uint32_t value) {
		uint32_t before = rd(b, o);
		b2l_pins_rmw((volatile uint32_t *)(b + o), mask, value);
		b2l_diag_record("B2L BLUETOOTH: write %s +%#x %#x: bits %#x to %#x (read back %#x)\n", what, o, before, mask, value, rd(b, o));
	}
	static void setPinOut(const char *what, volatile uint8_t *b, unsigned bank, unsigned pin, bool high) {
		pinBits(what, b, bank + PIN_DAT, 1u << pin, high ? 1u << pin : 0);
		setPinFunc(what, b, bank, pin, 1);   /* function 1 = output */
	}
	void auditPins(const char *when);
	bool clockUsable(uint32_t *rateOut);
	unsigned otherEvents;
	bool sendCmd(uint16_t op, const uint8_t *p, uint8_t n);
	bool setAddress(void);
	void lineRate(uint32_t baud);
	int fasterLine(void);
	uint32_t clockHz;        /* the UART's clock, for lineRate() */
	bool lineLost;           /* round 149: the chip did not follow a faster line: once more, at 115200 */
	bool publishEntry(const uint8_t address[6], bool ready);
	void h4Serve(void);
	void wakePin(bool up);          /* S10 port, round 164 */
	int readEvent(uint8_t *buf, int max, unsigned ms);
	int cmd(uint16_t op, const uint8_t *p, uint8_t n, unsigned ms, uint8_t *ev, int *evLen);
	int64_t logVersion(const char *when);
	void logName(const char *when);
	bool patchram(void);
	bool hciTest(uint32_t rate, bool faster);
	static void btThread(void *arg, wait_result_t);
public:
	bool start(IOService *provider) APPLE_KEXT_OVERRIDE;
};
OSDefineMetaClassAndStructors(B2LBluetooth, IOService);

bool
B2LBluetooth::start(IOService *provider)
{
	if (!IOService::start(provider)) {
		return false;
	}
	level = 4;
	otherEvents = 0;
	btEntry = nullptr;
	PE_parse_boot_argn("b2l_bt", &level, sizeof(level));
	if (level <= 0) {
		b2l_diag_record("B2L BLUETOOTH: off (b2l_bt=0)\n");
		return true;
	}
	/* S10 port, round 135 (boot 138): the registry entry "bluetooth" is there from the start, as the device tree
	 * node of an iPhone is. MobileBluetooth's session attach looks for a service of that name (or "marconi-bt")
	 * before anything else and, finding none, refuses at once (error 9, "no server found"); BluetoothManager's
	 * shared object is then not made at all, and nothing tries again. The entry used to be published when the chip
	 * was up, about 105 s into the boot: SpringBoard had asked at 43 and 72 s, so Control Centre kept no object and
	 * showed Bluetooth struck out for the whole boot, and carkitd had asked at 30 s, so the first pairing a car
	 * asked for failed. With the entry there the attach is taken, and MobileBluetooth tries it again by itself (10 s
	 * apart at most) until bluetoothd answers. Until the chip is up the entry's address is six zeros: bluetoothd
	 * reads that as "no address" and ends, as it did when it found no entry, and launchd starts it again every
	 * 10 s, as before (since round 150 it waits for the chip instead: userspace/b2l-bluetool.c, plat_init). Nothing about when the chip is powered changes. b2l_bt_early=0: the entry only when the chip
	 * is up, as before. */
	int early = 1;
	static const uint8_t none[6] = { 0 };
	PE_parse_boot_argn("b2l_bt_early", &early, sizeof(early));
	if (early) {
		b2l_diag_record("B2L BLUETOOTH: registry \"bluetooth\" %s from the start, without an address until the chip is up\n",
		    publishEntry(none, false) ? "published" : "MISSING");
	}
	thread_t th;
	retain();
	if (kernel_thread_start(&B2LBluetooth::btThread, this, &th) == KERN_SUCCESS) {
		thread_set_thread_name(th, "b2l bluetooth");
		thread_deallocate(th);
	} else {
		release();
		b2l_diag_record("B2L BLUETOOTH: thread start failed\n");
	}
	return true;   /* never on the boot path */
}

void
B2LBluetooth::auditPins(const char *when)
{
	b2l_diag_record("B2L BLUETOOTH PINS[%s]: gpm8 con=%#x dat=%#x pud=%#x | gpg2 con=%#x dat=%#x pud=%#x | "
	    "gpa2 con=%#x dat=%#x pud=%#x hostwake=%u | gpq0 con=%#x dat=%#x pud=%#x\n", when,
	    rd(cmgp, BT_GPM8 + PIN_CON), rd(cmgp, BT_GPM8 + PIN_DAT), rd(cmgp, BT_GPM8 + PIN_PUD),
	    rd(peri0, BT_GPG2 + PIN_CON), rd(peri0, BT_GPG2 + PIN_DAT), rd(peri0, BT_GPG2 + PIN_PUD),
	    rd(alive, BT_GPA2 + PIN_CON), rd(alive, BT_GPA2 + PIN_DAT), rd(alive, BT_GPA2 + PIN_PUD),
	    (rd(alive, BT_GPA2 + PIN_DAT) >> BT_HOSTWAKE_PIN) & 1,
	    rd(alive, BT_GPQ0 + PIN_CON), rd(alive, BT_GPQ0 + PIN_DAT), rd(alive, BT_GPQ0 + PIN_PUD));
}

/* Read only.  A gate is off when manual (bit 20) with value 0 (bit 21); the QCH is off when
 * neither hardware-controlled (bit 0) nor requested (bit 1).  Touching UART_BT then would hang the bus. */
bool
B2LBluetooth::clockUsable(uint32_t *rateOut)
{
	uint32_t mux = rd(cmu, BT_CMU_MUX), mux2 = rd(cmu, BT_CMU_MUX2), div = rd(cmu, BT_CMU_DIV);
	uint32_t gr = rd(cmu, BT_CMU_GATE_RST), gi = rd(cmu, BT_CMU_GATE_IPCLK), gp = rd(cmu, BT_CMU_GATE_PCLK);
	uint32_t q = rd(cmu, BT_CMU_QCH);
	b2l_diag_record("B2L BLUETOOTH CMU: mux=%#x mux2=%#x div=%#x gate rst=%#x ipclk=%#x pclk=%#x qch=%#x\n",
	    mux, mux2, div, gr, gi, gp, q);
	auto gateOff = [](uint32_t g) { return (g & (1u << 20)) && !(g & (1u << 21)); };
	if (gateOff(gr) || gateOff(gi) || gateOff(gp) || !(q & 3u)) {
		b2l_diag_record("B2L BLUETOOTH: UART_BT clock off, UART left alone (no CMU write in this step)\n");
		return false;
	}
	/* Build 0210: boot value mux=0x10 (CLKCMU_PERIC1_IP, rate unknown).  hciTest() moves this user
	 * mux, which feeds UART_BT alone, to OSCCLK and puts it back at the end. */
	muxBoot = mux;
	*rateOut = BT_OSCCLK_HZ / ((div & 0xfu) + 1);
	b2l_diag_record("B2L BLUETOOTH: UART_BT gates open, %u Hz once on OSCCLK (mux now %s)\n", *rateOut,
	    (mux & (1u << 4)) ? "CLKCMU_PERIC1_IP" : "OSCCLK");
	return true;
}

bool
B2LBluetooth::sendCmd(uint16_t op, const uint8_t *p, uint8_t n)
{
	uint8_t pkt[4 + 255] = { 0x01, (uint8_t)op, (uint8_t)(op >> 8), n };
	if (n) {
		memcpy(pkt + 4, p, n);
	}
	for (unsigned i = 0; i < 4u + n; i++) {
		unsigned spins = 0;
		while ((rd(uart, U_FSTAT) & UFSTAT_TXFULL) && spins++ < 2000) {
			IODelay(10);
		}
		wr(uart, U_TXH, pkt[i]);
	}
	for (unsigned t = 0; t < 200; t++) {   /* a full 259-byte packet takes 22.5 ms at 115200 */
		if (rd(uart, U_TRSTAT) & UTRSTAT_TXE) {
			return true;
		}
		IOSleep(1);
	}
	b2l_diag_record("B2L BLUETOOTH: HCI %#06x not sent (CTS from the chip? umstat=%#x ufstat=%#x)\n",
	    op, rd(uart, U_MSTAT), rd(uart, U_FSTAT));
	return false;
}

/* Collects bytes until one complete H4 event (0x04 code len ...) or the timeout; returns the count.
 * Bytes before an 0x04 are dropped (resync). */
int
B2LBluetooth::readEvent(uint8_t *buf, int max, unsigned ms)
{
	int n = 0;
	for (unsigned t = 0; t <= ms; t++) {
		uint32_t fs = rd(uart, U_FSTAT);
		unsigned avail = (fs & UFSTAT_RXFULL) ? 256u : (fs & 0xffu);
		while (avail-- && n < max) {
			buf[n] = (uint8_t)rd(uart, U_RXH);
			if (n > 0 || buf[0] == 0x04) {
				n++;
			}
			if (n >= 3 && n >= 3 + buf[2]) {
				return n;   /* never read past one event: the next stays in the FIFO */
			}
		}
		if (n >= max) {
			return n;
		}
		IOSleep(1);   /* 256-byte FIFO = 22 ms at 115200: 1 ms polls cannot overrun */
	}
	return n;
}

static void
bt_hex(char *out, size_t cap, const uint8_t *b, int n)
{
	size_t at = 0;
	out[0] = 0;
	for (int i = 0; i < n && at + 4 < cap; i++) {
		at += snprintf(out + at, cap - at, "%02x ", b[i]);
	}
}

/* Sends one command and waits for its Command Complete (status = ev[6]) or Command Status
 * (status = ev[3]); other events are counted and skipped.  -1 = no answer, -2 = not sent. */
int
B2LBluetooth::cmd(uint16_t op, const uint8_t *p, uint8_t n, unsigned ms, uint8_t *ev, int *evLen)
{
	if (!sendCmd(op, p, n)) {
		return -2;
	}
	uint64_t deadline, now;
	clock_interval_to_deadline(ms, kMillisecondScale, &deadline);
	while ((now = mach_absolute_time()) < deadline) {
		uint64_t ns;
		absolutetime_to_nanoseconds(deadline - now, &ns);
		int got = readEvent(ev, 3 + 255, (unsigned)(ns / 1000000));
		if (got < 3 || got < 3 + ev[2]) {
			break;
		}
		*evLen = got;
		if (ev[1] == 0x0e && ev[2] >= 4 && (ev[4] | (ev[5] << 8)) == op) {
			return ev[6];
		}
		if (ev[1] == 0x0f && ev[2] >= 4 && (ev[5] | (ev[6] << 8)) == op) {
			return ev[3];
		}
		otherEvents++;
	}
	return -1;
}

/* Read_Local_Version, logged; returns lmp_subver << 16 | HCI revision, or -1. */
int64_t
B2LBluetooth::logVersion(const char *when)
{
	uint8_t ev[3 + 255];
	int n = 0;
	int st = cmd(0x1001, nullptr, 0, 1000, ev, &n);
	if (st != 0 || n != 15) {
		b2l_diag_record("B2L BLUETOOTH[%s]: Read_Local_Version status %d (%d bytes)\n", when, st, n);
		return -1;
	}
	b2l_diag_record("B2L BLUETOOTH[%s]: hci=%u rev=%#x lmp=%u manufacturer=%#x lmp_subver=%#x\n", when,
	    ev[7], ev[8] | (ev[9] << 8), ev[10], ev[11] | (ev[12] << 8), ev[13] | (ev[14] << 8));
	/* Build 0212: the patch leaves lmp_subver (0x1111) and moves the HCI revision (0 -> 0xad): both count. */
	return (int64_t)(ev[13] | (ev[14] << 8)) << 16 | (ev[8] | (ev[9] << 8));
}

/* Read_Local_Name: the ROM gives the chip name (BCM4375B1 expected), the patch its config name. */
void
B2LBluetooth::logName(const char *when)
{
	uint8_t ev[3 + 255];
	int n = 0;
	int st = cmd(0x0c14, nullptr, 0, 1000, ev, &n);
	char name[49] = { 0 };
	for (int i = 0; st == 0 && i < 48 && 7 + i < n && ev[7 + i]; i++) {
		name[i] = (ev[7 + i] >= 0x20 && ev[7 + i] < 0x7f) ? (char)ev[7 + i] : '?';
	}
	b2l_diag_record("B2L BLUETOOTH[%s]: Read_Local_Name status %d \"%s\"\n", when, st, name);
}

/* Linux btbcm_patchram: minidriver, every .hcd record answered, launch, 250 ms. */
bool
B2LBluetooth::patchram(void)
{
	uint8_t ev[3 + 255];
	int n = 0;
	uint64_t t0 = mach_absolute_time(), ns;
	int st = cmd(0xfc2e, nullptr, 0, 1000, ev, &n);
	b2l_diag_record("B2L BLUETOOTH FW: Download_Minidriver status %d\n", st);
	if (st != 0) {
		return false;
	}
	IOSleep(50);
	const uint8_t *f = b2l_bt_hcd;
	size_t len = b2l_bt_hcd_len, off = 0;
	unsigned recs = 0;
	bool launched = false;
	while (off + 3 <= len && !launched) {
		uint16_t op = (uint16_t)(f[off] | (f[off + 1] << 8));
		uint8_t pl = f[off + 2];
		if (off + 3 + pl > len) {
			b2l_diag_record("B2L BLUETOOTH FW: record %u truncated at %zu/%zu\n", recs, off, len);
			return false;
		}
		launched = op == 0xfc4e;
		st = cmd(op, f + off + 3, pl, 1000, ev, &n);
		/* tolerated: the chip may restart before it answers Launch_RAM */
		if (st != 0 && !(launched && st == -1)) {
			b2l_diag_record("B2L BLUETOOTH FW: record %u op %#06x (%u bytes) status %d\n", recs, op, pl, st);
			return false;
		}
		recs++;
		off += 3u + pl;
	}
	absolutetime_to_nanoseconds(mach_absolute_time() - t0, &ns);
	b2l_diag_record("B2L BLUETOOTH FW: %u records, %zu/%zu bytes, launch %s, %llu ms, %u other events\n",
	    recs, off, len, launched ? "sent" : "MISSING", ns / 1000000, otherEvents);
	IOSleep(250);
	return launched;
}

/* ---- Step 3: what iOS needs (B1L after 0212) ----
 * bluetoothd's POSIX H4 driver opens a stream kernel control (socket(AF_SYSTEM) + CTLIOCGINFO); its
 * default name in 23G90 is Apple's own UART one, kept here.  bluetoothd is told to use it by
 * BT_HCI_TRANSPORT (b2l_exec_bluetooth.h).  The kernel control is a byte pipe: what bluetoothd writes
 * goes to the UART as is, what the chip sends goes back as is.  The H4 framing is only followed to
 * log the commands and every refusal.  Registry entry "bluetooth" = who the controller is. */
/* B1L-0276: not "com.apple.uart.sk.bluetooth" -- for that exact name bluetoothd 23G90 (0x100193170) opens a Skywalk
 * os_channel (setsockopt 0x5414, getsockopt 0x5412 = channel UUID) that this control does not provide, and aborts
 * (0275, OS_REASON_LIBSYSTEM). Any other name takes the plain socket path: termios by get/setsockopt, unchecked. */
#define BT_CTL_NAME   "com.b2l.bluetooth"
/* The old name stays registered for b2l-bluetool-v3.dylib only (BlueTool stand-in: chip-ready wait and log lines,
 * userspace/b2l-bluetool.c BT_CTL_NAME), so no new dylib has to be published: log setsockopt only, no data. */
#define BT_LOG_CTL_NAME "com.apple.uart.sk.bluetooth"
#define BT_CTL_LOGOPT 0xb2
/* bluetoothd's POSIX driver: termios by getsockopt/setsockopt(SYSPROTO_CONTROL, TIOCGETA/TIOCSETA), 64-bit layout */
#define BT_TIOCGETA_64  0x40487413u
#define BT_TIOCSETA_64  0x80487414u
#define BT_TIOCSETAW_64 0x80487415u
#define BT_TIOCSETAF_64 0x80487416u                /* setsockopt from our BlueTool stand-in: one log line */
#define BT_TX_RING    16384u
static const uint8_t bt_addr[6] = { 0x02, 0x42, 0x32, 0x4c, 0x10, 0x02 };   /* B2LPlatformExpert's synthetic, display order */
static kern_ctl_ref bt_ctl, bt_log_ctl;
static IOLock *bt_lock;
static uint8_t bt_tx[BT_TX_RING];
static uint32_t bt_tx_head, bt_tx_tail;   /* bytes in = head - tail, under bt_lock */
static volatile uint32_t bt_unit;         /* the client that last wrote: bluetoothd */
static volatile uint32_t bt_tx_drop, bt_rx_drop;
static volatile uint32_t bt_session;
#define BT_LINE_SLOW 115200u
static uint32_t bt_line = BT_LINE_SLOW;   /* round 149: the rate in force: bluetoothd's own request is held to it */
static int bt_vsc_answer = 1;             /* boot-arg b2l_bt_vsc */      /* bumped per client: the worker logs each bluetoothd's first commands */

static errno_t
bt_ctl_connect(kern_ctl_ref, struct sockaddr_ctl *sac, void **)
{
	b2l_diag_record("B2L BLUETOOTH H4: client connected (unit %u)\n", sac->sc_unit);
	bt_session++;
	return 0;
}

static errno_t
bt_ctl_disconnect(kern_ctl_ref, u_int32_t unit, void *)
{
	if (unit == bt_unit) {
		bt_unit = 0;
		b2l_diag_record("B2L BLUETOOTH H4: bluetoothd disconnected (unit %u, dropped tx %u rx %u)\n",
		    unit, bt_tx_drop, bt_rx_drop);
	}
	return 0;
}

static errno_t
bt_log_ctl_connect(kern_ctl_ref, struct sockaddr_ctl *, void **)
{
	return 0;
}

static errno_t
bt_log_ctl_disconnect(kern_ctl_ref, u_int32_t, void *)
{
	return 0;   /* its units are not bt_unit's (each control numbers its own) */
}

static errno_t
bt_log_ctl_send(kern_ctl_ref, u_int32_t, void *, mbuf_t m, int)
{
	mbuf_freem(m);
	return ENOTSUP;
}

static errno_t
bt_ctl_send(kern_ctl_ref, u_int32_t unit, void *, mbuf_t m, int)
{
	errno_t e = 0;
	/* B1L-0277, as Jesvi-iOS (redwood_exynos_bt.c, working A2DP on an S20's BCM4375): bluetoothd's Broadcom
	 * Update_UART_Baud_Rate (0xfc18, rate LE at bytes 6..9) would move the chip off the UART's rate (bt_line). */
	uint8_t *h = (uint8_t *)mbuf_data(m);
	if (mbuf_len(m) >= 10 && h[0] == 0x01 && h[1] == 0x18 && h[2] == 0xfc && h[3] >= 6) {
		uint32_t want = h[6] | (h[7] << 8) | (h[8] << 16) | ((uint32_t)h[9] << 24);
		h[6] = (uint8_t)bt_line; h[7] = (uint8_t)(bt_line >> 8); h[8] = (uint8_t)(bt_line >> 16); h[9] = (uint8_t)(bt_line >> 24);
		b2l_diag_record("B2L BLUETOOTH H4: bluetoothd asks for UART speed %u: kept at %u\n", want, bt_line);
	}
	size_t total = 0;
	for (mbuf_t n = m; n; n = mbuf_next(n)) {
		total += mbuf_len(n);
	}
	IOLockLock(bt_lock);
	/* B1L-0278: a write goes in whole or not at all, so a bluetoothd that dies never leaves the chip half a packet
	 * (its H4 parser would stay out of step for the next bluetoothd). */
	if (total > BT_TX_RING - (bt_tx_head - bt_tx_tail)) {
		e = ENOBUFS;
		bt_tx_drop += (uint32_t)total;
	} else {
		for (mbuf_t n = m; n; n = mbuf_next(n)) {
			const uint8_t *p = (const uint8_t *)mbuf_data(n);
			for (size_t i = 0, len = mbuf_len(n); i < len; i++) {
				bt_tx[bt_tx_head++ % BT_TX_RING] = p[i];
			}
		}
	}
	bt_unit = unit;
	IOLockUnlock(bt_lock);
	b2l_wake_pin_kick(BT_HOST_WAKE);        /* S10 port, round 171: its thread may sleep with the chip */
	mbuf_freem(m);   /* ours in every case (kern_control.h) */
	return e;
}

static errno_t
bt_ctl_setopt(kern_ctl_ref, u_int32_t, void *, int opt, void *data, size_t len)
{
	if ((uint32_t)opt == BT_TIOCSETA_64 || (uint32_t)opt == BT_TIOCSETAW_64 || (uint32_t)opt == BT_TIOCSETAF_64) {
		return 0;   /* the UART's speed is ours; the chip's moves only by 0xfc18 (bt_ctl_send) */
	}
	if (opt != BT_CTL_LOGOPT || !data) {
		return ENOTSUP;
	}
	char line[160];
	size_t n = len < sizeof(line) - 1 ? len : sizeof(line) - 1;
	for (size_t i = 0; i < n; i++) {
		char c = ((const char *)data)[i];
		line[i] = (c >= 0x20 && c < 0x7f) ? c : ' ';
	}
	line[n] = 0;
	b2l_diag_record("B2L BLUETOOTH TOOL: %s\n", line);
	return 0;
}

static errno_t
bt_ctl_getopt(kern_ctl_ref, u_int32_t, void *, int opt, void *data, size_t *len)
{
	if ((uint32_t)opt == BT_TIOCGETA_64 && data && *len >= 72) {   /* a 64-bit process's struct termios */
		uint64_t *t = (uint64_t *)data;
		bzero(data, 72);
		t[0] = 0x4;                                      /* c_iflag IGNPAR */
		t[2] = 0x300 | 0x800 | 0x8000 | 0x10000 | 0x20000; /* c_cflag CS8 CREAD CLOCAL CCTS_OFLOW CRTS_IFLOW */
		t[7] = t[8] = 115200;                            /* c_ispeed, c_ospeed */
		*len = 72;
		return 0;
	}
	*len = 0;
	return 0;
}

/* Follows one direction of the H4 stream: captures the first 12 bytes of each packet (8 until round 136: a mode
 * change's interval and a role change's role are past the eighth). */
struct bt_h4 {
	uint8_t cap[12];
	uint32_t used, need;
};
static const uint8_t bt_h4_hdr[6] = { 0, 4, 5, 4, 3, 5 };   /* header size by type: cmd, acl, sco, evt, iso */
static bool
bt_h4_push(struct bt_h4 *p, uint8_t b)
{
	if (p->used == 0) {
		p->need = (b >= 1 && b <= 5) ? bt_h4_hdr[b] : 1;     /* anything else: a lone byte, skipped */
	}
	if (p->used < sizeof(p->cap)) {
		p->cap[p->used] = b;
	}
	p->used++;
	/* B1L-0279: the length is added once, at the end of the header. Up to 0278 it was added again whenever
	 * used == need, so a packet of <= 8 bytes (the 7-byte refusal of 0xfd23) was taken 4 bytes too long. */
	if (p->need > 1 && p->used == bt_h4_hdr[p->cap[0]]) {
		uint8_t t = p->cap[0];
		uint32_t plen = (t == 1 || t == 3) ? p->cap[3] : t == 4 ? p->cap[2] : (p->cap[3] | (p->cap[4] << 8)) & 0x3fff;
		p->need += plen;
	}
	if (p->used >= p->need) {
		p->used = 0;
		return true;
	}
	return false;
}

/* Broadcom Write_BD_ADDR (0xfc01, HCI order) with the synthetic address; never the phone's. */
bool
B2LBluetooth::setAddress(void)
{
	uint8_t le[6], ev[3 + 255];
	int n = 0;
	for (int i = 0; i < 6; i++) {
		le[i] = bt_addr[5 - i];
	}
	int st = cmd(0xfc01, le, 6, 1000, ev, &n);
	int rs = cmd(0x1009, nullptr, 0, 1000, ev, &n);
	bool same = rs == 0 && n == 13 && !memcmp(ev + 7, le, 6);
	/* the chip's own address is never printed: it could be the phone's real one */
	b2l_diag_record("B2L BLUETOOTH: Write_BD_ADDR status %d, Read_BD_ADDR status %d, synthetic address %s\n",
	    st, rs, same ? "in place" : "NOT in place");
	return st == 0;
}

/*
 * S10 port, round 149: 115200 baud are 11 KB a second, enough for HCI, HID and CarPlay's iAP2; music for headphones
 * takes 30 to 40 (A2DP). The chip changes its side with Broadcom's Update_UART_Baud_Rate (0xfc18: two bytes 0, the rate
 * in four), answering at the old one; then the UART's, and the chip must answer three times at the new rate. Returns 1: at
 * the new rate; 0: still at 115200, the chip refused; -1: the chip is silent (hciTest() switches it off, and begins again
 * without this).
 *
 * Round 150 (boot 159): at 921600 the chip was silent. From 26 MHz that is 28 sixteenths, a divider of 0 and a fraction of
 * 12, and this UART does not count the fraction when the divider is 0 (Samsung's Exynos manuals say so of UFRACVAL): the line
 * was at 1625000. The fastest that has a divider is 812500; 750000 is one the chip makes exactly from its 24 MHz, 35
 * sixteenths here (0.95 % off, a third of what an 8N1 line bears), and 73 KB a second.
 */
void
B2LBluetooth::lineRate(uint32_t baud)
{
	for (unsigned t = 0; t < 200 && !(rd(uart, U_TRSTAT) & UTRSTAT_TXE); t++) {
		IODelay(100);
	}
	const uint32_t div = bt_div(clockHz, baud);
	wrl("ubrdiv", uart, U_BRDIV, div / 16 - 1);
	wrl("ufrac", uart, U_FRACVAL, div % 16);
	wrl("ufcon", uart, U_FCON, 0x7);        /* both FIFOs emptied: what came meanwhile was at another rate */
	bt_line = baud;
}

int
B2LBluetooth::fasterLine(void)
{
	uint32_t want = 750000;
	PE_parse_boot_argn("b2l_bt_speed", &want, sizeof(want));
	const uint32_t div = want ? bt_div(clockHz, want) : 0, have = div >= 32 ? clockHz / div : 0;
	if (want <= BT_LINE_SLOW || div < 32 || have > want + want / 66 || have < want - want / 66) {
		b2l_diag_record("B2L BLUETOOTH: the line stays at 115200 baud (b2l_bt_speed %u)\n", want);
		return 0;
	}
	const uint8_t p[6] = { 0, 0, (uint8_t)want, (uint8_t)(want >> 8), (uint8_t)(want >> 16), (uint8_t)(want >> 24) };
	uint8_t ev[3 + 255];
	int n = 0;
	const int st = cmd(0xfc18, p, sizeof(p), 1000, ev, &n);
	if (st > 0) {
		b2l_diag_record("B2L BLUETOOTH: %u baud refused by the chip (%#x): the line stays at 115200\n", want, st);
		return 0;
	}
	/* (no answer at all: it may have come at the new rate, so the new rate is tried all the same) */
	IOSleep(5);
	lineRate(want);
	unsigned good = 0;
	for (unsigned i = 0; i < 5 && good < 3; i++) {
		good += cmd(0x1009, nullptr, 0, 200, ev, &n) == 0 && n == 13;
	}
	b2l_diag_record("B2L BLUETOOTH: the line at %u baud (the UART at %u): %s, %u good answers, uerstat %#x\n", want, have,
	    good >= 3 ? "THE CHIP FOLLOWS" : "the chip is silent", good, rd(uart, U_ERSTAT));
	if (good >= 3) {
		return 1;
	}
	lineRate(BT_LINE_SLOW);
	for (unsigned i = 0; i < 3; i++) {
		if (cmd(0x1009, nullptr, 0, 200, ev, &n) == 0) {
			b2l_diag_record("B2L BLUETOOTH: it still answers at 115200: the line stays there\n");
			return 0;
		}
	}
	return -1;
}

/* The registry entry "bluetooth": who the controller is, for bluetoothd and for MobileBluetooth's attach. Made once;
 * called again it only gives the entry its address and says whether the chip is up. */
bool
B2LBluetooth::publishEntry(const uint8_t address[6], bool ready)
{
	OSData *d = OSData::withBytes(address, 6);
	if (btEntry) {
		btEntry->setProperty("local-mac-address", d);
		btEntry->setProperty("B2LBluetoothReady", ready);
		OSSafeReleaseNULL(d);
		return true;
	}
	IOService *platform = IOService::getPlatform();
	IOService *entry = new IOService;
	if (platform && entry && entry->init()) {
		static const uint8_t speed[4] = { 0x00, 0xc2, 0x01, 0x00 };   /* 115200 LE: bluetoothd reads 4 bytes (ios-pipa 0142) */
		static const uint8_t h4[4] = { 1, 0, 0, 0 };   /* transport-encoding 1 = H4, as Jesvi-iOS publishes */
		entry->setName("bluetooth");
		entry->setProperty("local-mac-address", d);
		OSData *v = OSData::withBytes(speed, 4);
		entry->setProperty("transport-speed", v);
		OSSafeReleaseNULL(v);
		v = OSData::withBytes(h4, 4);
		entry->setProperty("transport-encoding", v);
		OSSafeReleaseNULL(v);
		entry->setProperty("compatible", "brcm,bcm4375");
		entry->setProperty("B2LBluetoothReady", ready);
		if (entry->attach(platform)) {
			entry->registerService();
			btEntry = entry;        /* kept for as long as the system runs */
			entry = nullptr;
		}
	}
	OSSafeReleaseNULL(entry);
	OSSafeReleaseNULL(d);
	return btEntry != nullptr;
}

/* S10 port, round 136: the links' lives and the iAP2 messages (b2l_bt_links.h, b2l_iap2_trace.h). Static: the second
 * is about 5 KB, too much for the worker's stack; the worker alone touches them (the transmit side under bt_lock). */
static struct b2l_bt_links bt_links;
static struct b2l_iap2 bt_iap2;
static int bt_iap2_on = 1;                /* boot-arg b2l_bt_iap2 */
static uint64_t
bt_now_ms(void)
{
	uint64_t ns;
	absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
	return ns / 1000000;
}
static void
bt_iap2_say(void *, const char *line)
{
	const uint64_t now = bt_now_ms();       /* round 144: beside the times of en0's link, seconds since the start */
	b2l_diag_record("B2L BLUETOOTH IAP2: %u.%03u %s\n", (unsigned)(now / 1000), (unsigned)(now % 1000), line);
}

/*
 * S10 port, round 149: iOS's Low Energy scans go to the chip in its own language (b2l_bt_lescan.h). A command that is
 * to be rewritten must be whole in the ring first; the others go byte by byte as they always did. Called with bt_lock
 * held at a packet's first byte; false: not yet. Boot-arg b2l_bt_lescan=0: as before, answered here and never made.
 */
static int bt_lescan_on = 1;
static struct b2l_bt_lescan bt_lescan;
/* Round 164: the chip at rest in the dark (b2l_bt_rest.h). Asked for by B2LBattery.cpp, which waits for the answer. */
extern "C" {
volatile uint32_t b2l_bt_rest_asked, b2l_bt_rest_answer;
int b2l_bt_linked(void);
int b2l_fb_display_is_off(void);
int b2l_dark_drew_lately(void);
}
static struct b2l_bt_rest bt_rest;

/* How many links there are, of either kind: read by the radio's thread too. */
int
b2l_bt_linked(void)
{
	int n = 0;
	for (unsigned i = 0; i < B2L_BT_LINKS; i++) {
		n += bt_links.link[i].used != 0;
	}
	return n;
}

static bool
bt_tx_ready(void)
{
	static unsigned waited;
	const uint32_t have = bt_tx_head - bt_tx_tail;
	if (!bt_lescan_on || bt_tx[bt_tx_tail % BT_TX_RING] != 1) {
		return true;
	}
	uint8_t whole[4 + 255];
	unsigned len = 4;
	bool all = have >= len;
	for (unsigned i = 0; all && i < len; i++) {
		whole[i] = bt_tx[(bt_tx_tail + i) % BT_TX_RING];
		if (i == 3) {
			if (!b2l_bt_lescan_mine(whole[1] | (unsigned)whole[2] << 8)) {
				waited = 0;
				return true;
			}
			len += whole[3];
			all = have >= len;
		}
	}
	if (!all) {
		return ++waited > 100;          /* bluetoothd writes whole packets; one cut for ever is not held for ever */
	}
	waited = 0;
	const unsigned now = b2l_bt_lescan_out(&bt_lescan, whole, len);
	bt_tx_tail += len - now;                /* never longer than it was: it is put where the old one ends */
	for (unsigned i = 0; i < now; i++) {
		bt_tx[(bt_tx_tail + i) % BT_TX_RING] = whole[i];
	}
	return true;
}

void
B2LBluetooth::h4Serve(void)
{
	bt_lock = IOLockAlloc();
	struct kern_ctl_reg reg;
	bzero(&reg, sizeof(reg));
	strlcpy(reg.ctl_name, BT_CTL_NAME, sizeof(reg.ctl_name));
	reg.ctl_flags = CTL_FLAG_REG_SOCK_STREAM;
	reg.ctl_sendsize = 64 * 1024;
	reg.ctl_recvsize = 64 * 1024;
	reg.ctl_connect = bt_ctl_connect;
	reg.ctl_disconnect = bt_ctl_disconnect;
	reg.ctl_send = bt_ctl_send;
	reg.ctl_setopt = bt_ctl_setopt;
	reg.ctl_getopt = bt_ctl_getopt;
	errno_t e = bt_lock ? ctl_register(&reg, &bt_ctl) : ENOMEM;
	if (!e) {
		strlcpy(reg.ctl_name, BT_LOG_CTL_NAME, sizeof(reg.ctl_name));
		reg.ctl_connect = bt_log_ctl_connect;
		reg.ctl_disconnect = bt_log_ctl_disconnect;
		reg.ctl_send = bt_log_ctl_send;
		errno_t le = ctl_register(&reg, &bt_log_ctl);
		if (le) {
			b2l_diag_record("B2L BLUETOOTH: log control %s not registered (%d)\n", BT_LOG_CTL_NAME, le);
		}
	}

	/* round 135: the entry is there since start() (or is made now, with b2l_bt_early=0); now it has its address */
	const bool published = !e && publishEntry(bt_addr, true);
	b2l_diag_record("B2L BLUETOOTH: THE RADIO IS UP for iOS: H4 control %s errno %d, registry \"bluetooth\" %s\n",
	    BT_CTL_NAME, e, published ? "published" : "MISSING");
	if (e) {
		return;
	}

	/* Worker: UART <-> kernel control, polled every 1 ms (256-byte RX FIFO = 22 ms at 115200). Round 137: every 8 ms
	 * once nothing has passed for a quarter of a second (it woke a processor a thousand times a second for as long as
	 * the phone was on); the first byte either way brings it back to 1 ms, and RTS holds the chip meanwhile. */
	struct bt_h4 tx = {}, rx = {};
	uint8_t buf[1536];       /* a held-back event (<= 258) + one FIFO (256) + answers' growth (250 each) */
	unsigned carry = 0;      /* bytes of an unfinished event kept at buf[0] from the last poll */
	/* S10 port, round 144: the bytes before carry's that bluetoothd's socket had no room for (or the kernel no mbuf).
	 * They are given again each pass, and the UART is not read meanwhile: RTS holds the chip. They were thrown away,
	 * and nothing in H4 tells where the next packet begins: bluetoothd stayed out of step until it was restarted. */
	unsigned owed = 0, held = 0;
	uint32_t reader = 0;     /* round 144: who the bytes go to (bt_unit as this pass began) ... */
	bool tail = false;       /* ... and the rest of a data packet that began before it came: for nobody */
	unsigned cmds = 0, refused = 0, answered = 0;
	uint32_t session = bt_session;
	PE_parse_boot_argn("b2l_bt_vsc", &bt_vsc_answer, sizeof(bt_vsc_answer));
	uint16_t vsc_op = 0;     /* the last vendor command sent, and its first parameter byte */
	uint8_t vsc_p0 = 0;
	/* S10 port, round 128: the sums of b2l_bt_traffic.h, said each half minute in which something passed
	 * (120 lines a boot at most; the passes of this loop are about a millisecond each). */
	struct b2l_bt_traffic traffic = {}, said = {};
	unsigned passes = 0, sums = 0;
	unsigned quiet = 0;      /* milliseconds since a byte passed */
	/* S10 port, round 136 */
	PE_parse_boot_argn("b2l_bt_iap2", &bt_iap2_on, sizeof(bt_iap2_on));
	PE_parse_boot_argn("b2l_bt_lescan", &bt_lescan_on, sizeof(bt_lescan_on));
	b2l_iap2_begin(&bt_iap2, bt_iap2_say, NULL);
	uint32_t iap2_said = 0;
	char words[256];
	/* S10 port, round 164 */
	uint8_t ours[16];
	uint32_t restSaid = 0;
	b2l_bt_rest_begin(&bt_rest, (uint32_t)bt_now_ms());
	unsigned waited = 1;    /* S10 port, round 171: ms of the last pause; and the pin was up at its end */
	bool raised = false;
	for (;;) {
		if (session != bt_session) {
			session = bt_session;
			cmds = 0;
		}
		const unsigned pause = waited;
		if ((passes += pause) >= 30000) {
			passes = 0;
			if (b2l_bt_traffic_moved(&traffic, &said) && sums < 120) {
				sums++;
				b2l_diag_record("B2L BLUETOOTH H4: so far iOS sent %u commands (%u vendor) and %u data packets; the chip %u events"
				    " and %u data packets; LE scan asked %u times (now %s), devices heard %u; inquiries %u, results %u;"
				    " connections asked %u, made %u, failed %u, ended %u; advertising asked %u times (now %s)\n",
				    traffic.commands, traffic.vendor, traffic.data_out, traffic.events, traffic.data_in, traffic.scans,
				    traffic.scanning ? "on" : "off", traffic.reports, traffic.inquiries, traffic.inquiry_results,
				    traffic.connects, traffic.connected, traffic.failed, traffic.disconnected, traffic.advertises,
				    traffic.advertising ? "on" : "off");
				if (bt_lescan.refused) {        /* S10 port, round 149 */
					b2l_diag_record("B2L BLUETOOTH LE: scans asked %u, begun %u; refusals %u (last %#x)\n",
					    bt_lescan.asked, bt_lescan.done, bt_lescan.refused, bt_lescan.why);
				}
				if (bt_rest.times != restSaid) {        /* S10 port, round 164 */
					restSaid = bt_rest.times;
					b2l_diag_record("B2L BLUETOOTH: the chip was let rest %u times, %u s in all; scans cut to a tenth of the time %u\n",
					    bt_rest.times, bt_rest.rested_ms / 1000, bt_rest.scans);
				}
				said = traffic;
			}
			/* S10 port, round 136: and iAP2's sums, when a link packet passed since they were last said */
			const uint32_t iap2_now = bt_iap2.packets[0] + bt_iap2.packets[1] + bt_iap2.unsaid;
			if (iap2_now != iap2_said && sums < 120) {
				iap2_said = iap2_now;
				char all[400];
				(void)b2l_iap2_sums(&bt_iap2, all, sizeof(all));
				b2l_diag_record("B2L BLUETOOTH IAP2: %s; links: %u lines said, %u only counted\n", all, bt_links.lines,
				    bt_links.unsaid);
			}
		}
		const uint32_t unit = bt_unit;
		if (unit != reader) {
			reader = unit;
			tail = rx.used != 0 && rx.cap[0] != 4;   /* (an event is held back whole: it is given whole) */
			if (owed) {
				bt_rx_drop += owed;      /* the one before's */
				memmove(buf, buf + owed, carry);
				owed = 0;
			}
		}
		uint32_t fs = rd(uart, U_FSTAT);
		unsigned avail = owed ? 0 : (fs & UFSTAT_RXFULL) ? 256u : (fs & 0xffu), got = owed + carry, start = owed;
		for (unsigned k = 0; k < avail; k++) {
			uint8_t b = (uint8_t)rd(uart, U_RXH);
			if (rx.used == 0) {
				start = got;     /* where this packet begins in buf */
			}
			buf[got++] = b;
			if (bt_iap2_on) {       /* S10 port, round 136: before the push, which forgets where the byte is */
				b2l_iap2_h4(&bt_iap2, B2L_IAP2_IN, rx.used ? rx.cap[0] : b, rx.used, b);
			}
			const bool whole = bt_h4_push(&rx, b);
			if (whole) {
				b2l_bt_traffic_in(&traffic, rx.cap);    /* S10 port, round 128 */
				if (b2l_bt_links_in(&bt_links, rx.cap, bt_now_ms(), words, sizeof(words))) {
					b2l_diag_record("B2L BLUETOOTH LINK: %s\n", words);
				}
			}
			if (tail) {             /* round 144 */
				got--;
				tail = !whole;
			}
			if (whole && rx.cap[0] == 4 && b2l_bt_rest_heard(&bt_rest, &bt_lescan, rx.cap, (uint32_t)bt_now_ms())) {
				got = start;            /* S10 port, round 164: the answer to a command of ours */
			} else if (whole && rx.cap[0] == 4) {
				const uint8_t *c = rx.cap;
				int op = c[1] == 0x0e ? (c[4] | (c[5] << 8)) : c[1] == 0x0f ? (c[5] | (c[6] << 8)) : -1;
				int st = c[1] == 0x0e ? c[6] : c[1] == 0x0f ? c[3] : 0;
				/* B1L-0278: a vendor command (OGF 0x3f) the BCM4375 does not know (Command Complete, status 0x01):
				 * 0277's bluetoothd restarted after 0xfd23 got this. Answered as dada (iOS 26, hakios-arm64e-dada) and
				 * ios-pipa 0141 do: Command Complete, status 0, first parameter byte echoed, 8 zeros (an empty answer
				 * asserts in bluetoothd's aci_vsc.c). An event split over two polls is held back whole (carry, below).
				 * Boot-arg b2l_bt_vsc=0: pass all refusals. */
				/* B1L-0279: 0278 never answered 0xfd23 -- the refusal is evidently a Command Status (04 0f 04 01 n op),
				 * which this first took only as a Command Complete (04 0e 04 n op 01). Both 7-byte forms now. */
				/* B1L-0280: 0279 answered with 9 bytes after the status, and bluetoothd aborted on the next one, 0xfe3b
				 * (_BCM_LowPowerCoreStatsEventParser reads ~60 fields; bcm_vsc.c:1019 "NumReadBytesAvail >= 4").
				 * Its parsers only check ">= n", so the answer is now the longest event: 255 parameter bytes, zeros after
				 * the echoed first byte. 0xfd23 is refused in 8 bytes (status 0x01 + 1), so 7 or 8 bytes are taken.
				 * 0xfce9 (LE meta) stays refused: its 701/717 tell bluetoothd which controller features are missing
				 * (Jesvi leaves it so too). */
				/* B1L-0281: 0280 stopped Bluetooth from turning on: its answer to 0xfd23 (refused in 8 bytes) went to
				 * _BCM_ReadLocalControllerCachedInfoEventParser, which asserts "length == remaining" (bcm_vsc.c:939);
				 * the chip's own refusal is harmless there (status 701 in 0279). Back to 0279 -- 7-byte refusals only,
				 * 13 parameter bytes -- except 0xfe3b: 255, its parser reads ~60 fields (bcm_vsc.c:1019 in 0279). */
				int ncmd = c[1] == 0x0e ? c[3] : c[4];
				unsigned zeros = op == 0xfe3b ? 250 : 8;
				if ((c[1] == 0x0e || c[1] == 0x0f) && c[2] == 4 && st == 0x01 && (op >> 10) == 0x3f && got - start == 7 &&
				    bt_vsc_answer && start + 258 + (avail - k - 1) <= sizeof(buf)) {
					got = start;
					const uint8_t cc[7] = { 0x04, 0x0e, (uint8_t)(5 + zeros), (uint8_t)ncmd, (uint8_t)op, (uint8_t)(op >> 8), 0x00 };
					memcpy(buf + got, cc, sizeof(cc));
					got += sizeof(cc);
					buf[got++] = op == vsc_op ? vsc_p0 : 0;
					memset(buf + got, 0, zeros);
					got += zeros;
					if (answered++ < 100) {
						b2l_diag_record("B2L BLUETOOTH H4: vendor HCI %#06x unknown to the chip (%s): answered here (status 0)\n",
						    op, c[1] == 0x0e ? "complete" : "status");
					}
				} else if (op > 0 && st && refused < 200) {
					refused++;
					/* S10 port, round 128: with what follows the status (the chip gives a meta command's subcode
					 * back there: 0xfce9, Apple's LE Meta, was refused 73 times in boot 128 and nothing said
					 * which of its forty commands) and the first parameter iOS sent */
					b2l_diag_record("B2L BLUETOOTH H4: HCI %#06x refused by the chip: status %#x (%s, %u bytes in this poll),"
					    " then %#x; iOS's first parameter %#x\n", op, st, c[1] == 0x0e ? "complete" : "status", got - start,
					    c[1] == 0x0e && c[2] >= 5 ? c[7] : 0xfff, op == vsc_op ? vsc_p0 : 0xfff);
				}
				/* S10 port, round 149: the answer to a translated command takes the name iOS asked with */
				if ((op == (int)B2L_LESCAN_PARAMETERS || op == (int)B2L_LESCAN_ENABLE) &&
				    start + B2L_LESCAN_ANSWER + (avail - k - 1) <= sizeof(buf)) {
					got = start + b2l_bt_lescan_in(&bt_lescan, buf + start, got - start, B2L_LESCAN_ANSWER);
				}
			}
		}
		/* B1L-0279: an event still arriving stays here for the next poll (a 7-byte refusal takes 0.6 ms, the poll is 1 ms),
		 * so it is always seen whole above. ACL/SCO data goes on as it comes. */
		unsigned keep = (rx.used != 0 && rx.cap[0] == 4) ? got - start : 0;
		const unsigned give = got - keep;
		const errno_t no = give && unit ? ctl_enqueuedata(bt_ctl, unit, buf, give, 0) : 0;
		if (no == ENOBUFS || no == ENOMEM) {     /* all of it or nothing: kept as it is (round 144) */
			if (!owed && held++ < 20) {
				b2l_diag_record("B2L BLUETOOTH H4: no room for %u bytes of the chip's (%d): kept, the chip waits\n", give, no);
			}
			owed = give;
		} else {
			if (no) {
				bt_rx_drop += give;      /* it has just gone */
			}
			if (keep) {
				memmove(buf, buf + give, keep);
			}
			owed = 0;
		}
		carry = keep;
		quiet = avail != 0 || owed || rx.used != 0 ? 0 : quiet < 250 ? quiet + pause : quiet;
		/* TX: as much as the FIFO takes now; RTS/CTS by hardware (UMCON AFC). */
		bool hold = false;
		if (tx.used == 0) {     /* S10 port, round 164 */
			const uint8_t before = bt_rest.wake, answer = bt_rest.answer;
			const unsigned n = b2l_bt_rest_step(&bt_rest, &bt_lescan, (uint32_t)bt_now_ms(), b2l_bt_rest_asked && bt_lescan_on &&
			    b2l_fb_display_is_off() && !b2l_dark_drew_lately() && !b2l_bt_linked(), bt_tx_head != bt_tx_tail, quiet == 0, ours, &hold);
			if (bt_rest.wake != before) {
				wakePin(bt_rest.wake != 0);
			}
			for (unsigned i = 0; i < n; i++) {
				for (unsigned k = 0; k < 1000 && (rd(uart, U_FSTAT) & UFSTAT_TXFULL); k++) {
					IODelay(10);
				}
				wr(uart, U_TXH, ours[i]);
			}
			if (bt_rest.answer != answer || b2l_bt_rest_answer != bt_rest.answer) {
				b2l_bt_rest_answer = bt_rest.answer;
				b2l_diag_record("B2L BLUETOOTH: the chip's rest in the dark: %s\n", bt_rest.answer != B2L_BT_REFUSED ?
				    bt_rest.never ? "it does not know how to sleep by a pin; only its scans are cut" : "it sleeps, wakes and answers: in force" : "IT REFUSED, OR DID NOT ANSWER: awake until the phone starts again");
			}
		}
		IOLockLock(bt_lock);
		while (!hold && bt_tx_head != bt_tx_tail && !(rd(uart, U_FSTAT) & UFSTAT_TXFULL)) {
			if (tx.used == 0 && !bt_tx_ready()) {
				break;
			}
			uint8_t b = bt_tx[bt_tx_tail++ % BT_TX_RING];
			quiet = 0;
			if (bt_iap2_on) {       /* S10 port, round 136 */
				b2l_iap2_h4(&bt_iap2, B2L_IAP2_OUT, tx.used ? tx.cap[0] : b, tx.used, b);
			}
			wr(uart, U_TXH, b);
			const bool sent = bt_h4_push(&tx, b);
			if (sent) {
				b2l_bt_traffic_out(&traffic, tx.cap);   /* S10 port, round 128 */
				if (b2l_bt_links_out(&bt_links, tx.cap, bt_now_ms(), words, sizeof(words))) {
					b2l_diag_record("B2L BLUETOOTH LINK: %s\n", words);
				}
			}
			if (sent && tx.cap[0] == 1) {
				uint16_t op = (uint16_t)(tx.cap[1] | (tx.cap[2] << 8));
				b2l_bt_rest_sent(&bt_rest, &bt_lescan, op, (uint32_t)bt_now_ms());      /* S10 port, round 164 */
				if ((op >> 10) == 0x3f) {
					vsc_op = op;
					vsc_p0 = tx.cap[3] ? tx.cap[4] : 0;
				}
				if (cmds < 80) {   /* per bluetoothd (bt_session) */
					cmds++;
					b2l_diag_record("B2L BLUETOOTH H4: iOS sends HCI %#06x\n", op);
				}
			}
		}
		IOLockUnlock(bt_lock);
		/* Round 171: at rest until the chip raises its pin, iOS has a command, or the display is on again. (Up with nothing to
		 * read: the pin says something else than was thought, or it stays up; then as before.) */
		waited = quiet >= 250 ? 8 : 1;
		if (bt_rest.wake || (raised && quiet != 0)) {
			raised = false;
			waited = bt_rest.wake ? waited : BT_REST_POLL_MS;
			IOSleep(waited);
		} else {
			const uint64_t began = bt_now_ms();
			raised = b2l_wake_pin_wait(BT_HOST_WAKE, BT_REST_WAIT_MS);
			waited = (unsigned)(bt_now_ms() - began);
		}
	}
}

/* S10 port, round 164: BT_WAKE. */
void
B2LBluetooth::wakePin(bool up)
{
	b2l_pins_rmw((volatile uint32_t *)(peri0 + BT_GPG2 + PIN_DAT), 1u, up ? 1u : 0);
}

bool
B2LBluetooth::hciTest(uint32_t rate, bool faster)
{
	clockHz = rate;
	bt_line = BT_LINE_SLOW;
	lineLost = false;
	if (muxBoot & (1u << 4)) {
		wrl("cmu uart_bt mux", cmu, BT_CMU_MUX, muxBoot & ~(1u << 4));
		for (unsigned i = 0; i < 100 && (rd(cmu, BT_CMU_MUX) & (1u << 7)); i++) {   /* BUSY */
			IODelay(10);
		}
	}
	b2l_diag_record("B2L BLUETOOTH UART[before]: ulcon=%#x ucon=%#x ufcon=%#x umcon=%#x utrstat=%#x uerstat=%#x "
	    "ufstat=%#x umstat=%#x ubrdiv=%#x ufrac=%#x usi_con=%#x usi_opt=%#x\n",
	    rd(uart, U_LCON), rd(uart, U_CON), rd(uart, U_FCON), rd(uart, U_MCON), rd(uart, U_TRSTAT),
	    rd(uart, U_ERSTAT), rd(uart, U_FSTAT), rd(uart, U_MSTAT), rd(uart, U_BRDIV), rd(uart, U_FRACVAL),
	    rd(uart, USI_CON), rd(uart, USI_OPT));

	/* Pins: UART function 2 with pull-up on gpq0-0..3 (DT uart1-bus). */
	uint32_t con = rd(alive, BT_GPQ0 + PIN_CON), pud = rd(alive, BT_GPQ0 + PIN_PUD);
	wrl("gpq0 con", alive, BT_GPQ0 + PIN_CON, (con & ~0xffffu) | 0x2222u);
	wrl("gpq0 pud", alive, BT_GPQ0 + PIN_PUD, (pud & ~0xffffu) | 0x3333u);

	/* USI v2 (exynos_usi_init), then the port as samsung.c leaves it for 115200 8N1 CRTSCTS, polled. */
	wrl("usi_con", uart, USI_CON, 1);
	IODelay(5);
	wrl("usi_con", uart, USI_CON, 0);
	wrl("usi_opt", uart, USI_OPT, 2);       /* HWACG CLKREQ_ON */
	wrl("uintm", uart, U_INTM, 0xf);        /* no interrupt: we poll */
	wr(uart, U_INTP, 0xf);
	uint32_t div = bt_div(rate, 115200);
	wrl("ulcon", uart, U_LCON, 3);
	wrl("ubrdiv", uart, U_BRDIV, div / 16 - 1);
	wrl("ufrac", uart, U_FRACVAL, div % 16);
	wrl("ucon", uart, U_CON, 0x305);        /* TX/RX level, TX/RX polling mode */
	wrl("ufcon", uart, U_FCON, 0x7);        /* FIFO on, both reset */
	IODelay(10);
	/* AFC: RTS/CTS by hardware. Round 149: RTS stops the chip at three quarters of the FIFO (bits 5-7 = 2), not when it is
	 * full: at 921600 baud a pass of 8 ms finds it there, and a byte or two still come after RTS. */
	wrl("umcon", uart, U_MCON, 1u << 4 | 2u << 5);

	/* Power on as bcm43xx_bt_rfkill_set_power: BT_WAKE high, BT_EN high, 100 ms. */
	setPinOut("bt_wake", peri0, BT_GPG2, 0, true);
	setPinOut("bt_en", cmgp, BT_GPM8, 0, true);
	IOSleep(100);
	auditPins("on");
	uint8_t junk[32];
	int j = readEvent(junk, sizeof(junk), 20);
	b2l_diag_record("B2L BLUETOOTH: %d byte(s) waiting after power-on, uerstat=%#x umstat=%#x\n",
	    j, rd(uart, U_ERSTAT), rd(uart, U_MSTAT));

	uint8_t ev[3 + 255];
	char hex[3 * 32 + 1];
	int n = 0;
	int st = cmd(0x0c03, nullptr, 0, 1000, ev, &n);
	bt_hex(hex, sizeof(hex), ev, n < 32 ? n : 32);
	b2l_diag_record("B2L BLUETOOTH: HCI_Reset status %d -> %d byte(s): %s\n", st, n, hex);
	if (st == 0) {
		b2l_diag_record("B2L BLUETOOTH: THE CHIP ANSWERS (HCI_Reset OK at 115200)\n");
		int64_t rom = logVersion("rom");
		logName("rom");
		if (level >= 3 && b2l_bt_fw_state == 1) {
			/* Round 150: the firmware too goes over the faster line, as on Android (17 s of 176 KB at 115200): the chip
			 * starts it at 115200 again. A chip lost on the way is begun again without any of this (btThread). */
			const int fast = faster ? fasterLine() : 0;
			bool ok = fast >= 0 && patchram();
			if (fast > 0) {
				lineRate(BT_LINE_SLOW);
			}
			int left = readEvent(junk, sizeof(junk), 20);   /* anything the restart printed */
			st = cmd(0x0c03, nullptr, 0, 1000, ev, &n);
			b2l_diag_record("B2L BLUETOOTH FW: HCI_Reset after launch status %d (%d leftover byte(s))\n", st, left);
			int64_t now = st == 0 ? logVersion("patched") : -1;
			if (st == 0) {
				logName("patched");
			}
			if (ok && now >= 0 && now != rom) {
				b2l_diag_record("B2L BLUETOOTH FW: THE FIRMWARE RUNS (subver/rev %#llx -> %#llx)\n", rom, now);
				if (level >= 4 && setAddress()) {
					lineLost = faster && fasterLine() < 0;      /* S10 port, round 149 */
					if (!lineLost) {
						return true;   /* chip stays on, mux stays on OSCCLK: h4Serve() takes over */
					}
				}
			} else {
				b2l_diag_record("B2L BLUETOOTH FW: firmware not confirmed (ok %d, subver/rev %#llx -> %#llx)\n", ok, rom, now);
				lineLost = fast != 0;
			}
		} else {
			b2l_diag_record("B2L BLUETOOTH FW: no download (level %d, fetch state %d)\n", level, b2l_bt_fw_state);
		}
	} else {
		b2l_diag_record("B2L BLUETOOTH: no HCI answer, uerstat=%#x ufstat=%#x umstat=%#x\n",
		    rd(uart, U_ERSTAT), rd(uart, U_FSTAT), rd(uart, U_MSTAT));
	}

	/* Back to rfkill-blocked: chip off, as Android leaves it at boot. */
	setPinOut("bt_en", cmgp, BT_GPM8, 0, false);
	setPinOut("bt_wake", peri0, BT_GPG2, 0, false);
	auditPins("off");
	if (muxBoot & (1u << 4)) {
		wrl("cmu uart_bt mux", cmu, BT_CMU_MUX, muxBoot);
	}
	return false;
}

void
B2LBluetooth::btThread(void *arg, wait_result_t)
{
	B2LBluetooth *self = (B2LBluetooth *)arg;
	DTEntry node;
	const void *prop = nullptr;
	unsigned size = 0;
	bool dt = SecureDTLookupEntry(nullptr, "/bluetooth", &node) == kSuccess;
	uint32_t g[9] = { 0 };
	if (dt && SecureDTGetProperty(node, "gpios", &prop, &size) == kSuccess && size == sizeof(g)) {
		memcpy(g, prop, sizeof(g));
	}
	b2l_diag_record("B2L BLUETOOTH: /bluetooth %s, gpios <%#x %u %#x %#x %u %#x %#x %u %#x> level %d\n",
	    dt ? "present" : "missing", g[0], g[1], g[2], g[3], g[4], g[5], g[6], g[7], g[8], self->level);

	self->alive = (volatile uint8_t *)ml_io_map(BT_PIN_ALIVE_PHYS, 0x1000);
	self->peri0 = (volatile uint8_t *)ml_io_map(BT_PIN_PERI0_PHYS, 0x1000);
	self->cmgp = (volatile uint8_t *)ml_io_map(BT_PIN_CMGP_PHYS, 0x1000);
	self->cmu = (volatile uint8_t *)ml_io_map(BT_CMU_PHYS, 0x4000);
	if (!self->alive || !self->peri0 || !self->cmgp || !self->cmu) {
		b2l_diag_record("B2L BLUETOOTH: map failed\n");
		self->release();
		return;
	}
	self->auditPins("boot");
	uint32_t rate = 0;
	bool clk = self->clockUsable(&rate), running = false;
	/* The iOS DT is built by XnuLoader (DeviceTree.c) and has no /bluetooth: addresses come from
	 * the live Android DTB (docs/bluetooth-plan.md), so the node is only reported. */
	if (self->level >= 2 && clk) {
		unsigned waited = 0;
		b2l_bt_fetch();   /* S10 port: no seed step, the slot is read here */
		while (b2l_wifi_fw_state == 0 && waited < 600000) {
			IOSleep(250);
			waited += 250;
		}
		IOSleep(30000);
		while (self->level >= 3 && b2l_bt_fw_state == 0 && waited < 660000) {   /* fetched just after wifi */
			IOSleep(250);
			waited += 250;
		}
		b2l_diag_record("B2L BLUETOOTH: start after wifi seed %d (%u ms) + 30 s, bt.hcd state %d (%zu bytes)\n",
		    b2l_wifi_fw_state, waited, b2l_bt_fw_state, b2l_bt_hcd_len);
		self->uart = (volatile uint8_t *)ml_io_map(BT_UART_PHYS, 0x1000);
		running = self->uart && self->hciTest(rate, true);
		if (!running && self->uart && self->lineLost) {         /* S10 port, round 149 */
			b2l_diag_record("B2L BLUETOOTH: the chip did not follow a faster line: begun again at 115200\n");
			IOSleep(100);
			running = self->hciTest(rate, false);
		}
	}
	if (b2l_bt_hcd) {
		IOFreeData(b2l_bt_hcd, BT_HCD_CAP);
		b2l_bt_hcd = nullptr;
	}
	b2l_diag_record("B2L BLUETOOTH: bring-up done, chip %s\n", running ? "ON for iOS" : "off");
	if (running) {
		self->h4Serve();   /* returns only if the kernel control could not be registered */
	}
	self->release();
}
#endif /* B2L */
