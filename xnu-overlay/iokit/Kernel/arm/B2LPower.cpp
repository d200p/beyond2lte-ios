/* SPDX-License-Identifier: BSD-2-Clause
 * Real power-off and restart for B2L: without this XNU stops at "CPU halted"
 * with the phone still on. A panic whose log was saved restarts into recovery (round 114); others stay halted.
 * Holding both volume buttons for 3 s syncs the disks and restarts into
 * recovery, so no key sequence has to be timed against the bootloader.
 * S10 port: b2l_recovery_after=<s> does the same by itself after s seconds.
 */
#include <IOKit/IOLib.h>
#include <IOKit/IOPlatformExpert.h>
#include <kern/thread.h>
#include <machine/machine_routines.h>
#include <pexpert/pexpert.h>
#include <sys/reboot.h>
#include <arm64/b2l_diag.h>
#include "b2l_power.h"

extern "C" vm_offset_t ml_io_map(vm_offset_t, vm_size_t);
extern "C" int reboot_kernel(int, char *);
extern "C" void b2l_power_request_recovery(void);
extern "C" void b2l_power_schedule_recovery(void);

#define B2L_POWER_PMU          0x15860000ull
#define B2L_POWER_GPIO         0x15850000ull
#define B2L_POWER_KEY_OFFSET   0x44            /* as B2LInput: low while pressed */
#define B2L_POWER_KEY_MASK     (1u << 4)
#define B2L_POWER_LOG_DRAIN_US 6000000         /* the persistent log drains every 5 s at most */
#define B2L_POWER_STEP_MS      100             /* "off" on a charger: power key poll */
#define B2L_POWER_KICK_MS      10000           /* and charger watchdog kick */
#define B2L_POWER_ON_HOLD_MS   1000            /* power key held this long starts the phone */
#define B2L_POWER_READ_S       30              /* the text of a panic that could not be saved stays this long */

extern "C" unsigned b2l_fb_panel_off_now(void);
extern "C" void b2l_pmic_power_off_prepare(void);
extern "C" void b2l_battery_halt_begin(void);
extern "C" int b2l_ufs_transport_sync(void);           /* bsd/dev/b2l_ufs_transport.h */
extern "C" void b2l_haptic_quiesce(void);               /* bsd/dev/b2l_haptic.c: the motor still, no bus used */
extern "C" void b2l_battery_halt_kick(void);
extern "C" void b2l_shub_quiesce(void);                 /* bsd/dev/b2l_shub.c: the sensor hub in standby */
extern "C" void b2l_camera_quiesce(void);               /* bsd/dev/b2l_camera.c: a camera still on is switched off */
extern "C" void b2l_mic_quiesce(void);                  /* B2LMic.h: the microphones off, if they are not already */
extern "C" void b2l_guard_feed(void);                   /* B2LGuard.cpp: the watchdog, fed and stopped; and what a restart waits for */
extern "C" void b2l_guard_stop(void);
extern "C" void b2l_guard_before_restart(void);

static volatile uint8_t *b2l_power_pmu, *b2l_power_gpio;
static volatile bool b2l_power_to_recovery, b2l_power_ending;
static uint32_t b2l_power_was[3];

extern "C" void b2l_pins_rmw(volatile uint32_t *reg, uint32_t mask, uint32_t value);   /* bsd/dev/b2l_shub.c */
extern "C" kern_return_t b2l_spi_attach(unsigned intid, int (*handler)(void *context, unsigned intid), void *context);
#include "B2LWakePins.h"

static uint32_t
pmu_read(void *ctx __unused, uint32_t offset)
{
	return *(volatile uint32_t *)(b2l_power_pmu + offset);
}

static void
pmu_write(void *ctx __unused, uint32_t offset, uint32_t value)
{
	*(volatile uint32_t *)(b2l_power_pmu + offset) = value;
	__builtin_arm_dsb(15);
}

static int
power_key_down(void *ctx __unused)
{
	return !(*(volatile uint32_t *)(b2l_power_gpio + B2L_POWER_KEY_OFFSET) & B2L_POWER_KEY_MASK);
}

static void
delay_ms(void *ctx __unused, uint32_t ms)
{
	IODelay(ms * 1000);
}

static const struct b2l_power_io b2l_power_ops = { NULL, pmu_read, pmu_write, power_key_down, delay_ms };

/* Mapped at start: the halt path must not depend on the VM still working. Since round 139 from arm64/b2l_early.c, as
 * soon as threads run and long before the platform expert, so that an early panic can restart the phone. */
extern "C" void
b2l_power_init(void)
{
	if (b2l_power_gpio != NULL) {
		return;
	}
	b2l_power_pmu = (volatile uint8_t *)ml_io_map(B2L_POWER_PMU, B2L_PMU_BYTES);
	b2l_power_was[0] = pmu_read(NULL, B2L_PMU_RST_STAT);
	b2l_power_was[1] = pmu_read(NULL, B2L_PMU_INFORM2);
	b2l_power_was[2] = pmu_read(NULL, B2L_PMU_INFORM3);
	b2l_power_gpio = (volatile uint8_t *)ml_io_map(B2L_POWER_GPIO, 4096);
}

/* Round 171: why the chip started, as it was before anything here wrote there, and the two words the last kernel left for the boot chain. */
extern "C" bool
b2l_power_started(uint32_t was[3])
{
	for (unsigned i = 0; i < 3; i++) {
		was[i] = b2l_power_was[i];
	}
	return b2l_power_gpio != NULL;
}

/* Round 151: the telephone modem has a power switch of its own in the PMU: [0] what it is set to (bit 0 on), [1] what it is
 * (bit 0 on), [2] what it says (bit 4: it runs). Nobody starts it here, S-Boot neither as far as is known: only read. */
extern "C" bool
b2l_modem_state(uint32_t state[3])
{
	if (b2l_power_pmu == NULL) {
		return false;
	}
	state[0] = pmu_read(NULL, 0x3000);
	state[1] = pmu_read(NULL, 0x3004);
	state[2] = pmu_read(NULL, 0x3024);
	return true;
}

/* True if handled; only the two orderly requests are. */
extern "C" bool
b2l_power_halt_restart(unsigned int type)
{
	if ((type != kPEHaltCPU && type != kPERestartCPU) || b2l_power_pmu == NULL || b2l_power_gpio == NULL) {
		return false;
	}
	bool recovery = b2l_power_to_recovery;
	/* Off: the panel goes dark at once, not after the log has drained. */
	unsigned panel = type == kPEHaltCPU ? b2l_fb_panel_off_now() : 0;
	b2l_diag_record("B2L POWER: %s\n", type == kPEHaltCPU ? "powering off" :
	    (recovery ? "restarting into recovery" : "restarting"));
	if (type == kPEHaltCPU) {
		/* The PMIC must not start the phone again by itself (B2LMali.cpp,
		 * pmicPowerOffPrepare); both lines are let drain, power may go next. */
		b2l_pmic_power_off_prepare();
	}
	/* Round 140: what was written in the last half second and nobody asked to have on the flash
	 * (bsd/dev/b2l_ufs_queue.h). The volumes are already unmounted here, and that asks; this is for the rest. */
	static volatile UInt32 entered;         /* round 176: the second one is b2l_shutdown_watch, because the first is stuck in here */
	const bool first = OSCompareAndSwap(0, 1, &entered);
	if (first && ml_get_interrupts_enabled()) {
		(void)b2l_ufs_transport_sync();
		/* Round 144: the cameras' two power chips are not the main one: a restart would leave a sensor on. Usually there
		 * is nothing to do, the program that had the camera is gone. Not at the end of a panic, which comes here too
		 * (halt_all_cpus), with the interrupts off: it may be a camera's own registers that brought the kernel down. */
		b2l_camera_quiesce();
	}
	b2l_power_ending = true;        /* round 176: from here on nothing waits for anybody (b2l_shutdown_watch) */
	b2l_guard_feed();
	IODelay(B2L_POWER_LOG_DRAIN_US);
	b2l_guard_before_restart();
	if (type == kPEHaltCPU) {
		b2l_power_off(&b2l_power_ops);
		b2l_guard_stop();       /* nobody feeds it from here on, and off is to stay off */
		/*
		 * 2026-11-16: still powered, which a charger does (the phone is
		 * usually on USB). This used to restart, so iOS came straight back.
		 * Stay off instead, as a phone switched off on a charger: panel
		 * asleep, CPUs idle, the charger's watchdog kicked so it keeps
		 * charging; a 1 s press of the power key starts the phone.
		 * PS_HOLD is already low, so unplugging the charger cuts power.
		 */
		b2l_diag_record("B2L POWER: still powered after PS_HOLD (charger), panel off (%u DCS writes), "
		    "staying off; hold the power key to start\n", panel);
		IODelay(B2L_POWER_LOG_DRAIN_US);
		b2l_haptic_quiesce();
		b2l_shub_quiesce();
		b2l_mic_quiesce();
		b2l_battery_halt_begin();
		IODelay(200000);        /* a battery poll's I2C transfer in flight ends */
		uint32_t held = 0;
		for (uint32_t ms = 0;; ms += B2L_POWER_STEP_MS) {
			if (ms % B2L_POWER_KICK_MS == 0) {
				b2l_battery_halt_kick();
			}
			held = power_key_down(NULL) ? held + B2L_POWER_STEP_MS : 0;
			if (held >= B2L_POWER_ON_HOLD_MS) {
				break;
			}
			IODelay(B2L_POWER_STEP_MS * 1000);
		}
		recovery = false;
	}
	b2l_power_restart(&b2l_power_ops, recovery);
	for (;;) {
		__builtin_arm_wfi();
	}
}

/*
 * Round 114: the end of a panic whose log is on disk (arm64/b2l_early.c): into recovery at once, where the log is read.
 * Interrupts are off and nothing is locked or printed. b2l_panic_recovery=0, or no registers mapped: it returns, and
 * the phone stays halted as before.
 */
extern "C" void
b2l_power_panic_recovery(void)
{
	int wanted = 1;

	(void)PE_parse_boot_argn("b2l_panic_recovery", &wanted, sizeof(wanted));
	if (!wanted || b2l_power_pmu == NULL || b2l_power_gpio == NULL) {
		b2l_guard_stop();
		return;
	}
	b2l_guard_before_restart();
	b2l_power_restart(&b2l_power_ops, true);
	for (;;) {
		__builtin_arm_wfi();
	}
}

/*
 * Round 139: a panic before the log has its disk used to end with the text on the screen and a phone that only the
 * side and volume keys could restart. The text stays B2L_POWER_READ_S seconds, long enough for a picture of it, then
 * the phone goes into recovery as after any other panic. That a panic this early should restart at all is Scion's idea
 * (docs/third-party.md); there it starts iOS again, which here would only meet the same panic.
 * b2l_panic_recovery=0, or no registers yet: it returns, and the phone stays halted as before.
 */
extern "C" void
b2l_power_panic_unsaved(void)
{
	int wanted = 1;

	(void)PE_parse_boot_argn("b2l_panic_recovery", &wanted, sizeof(wanted));
	if (!wanted || b2l_power_pmu == NULL || b2l_power_gpio == NULL) {
		b2l_guard_stop();
		return;
	}
	for (unsigned s = 0; s < B2L_POWER_READ_S; s++) {
		b2l_guard_feed();
		IODelay(1000000);
	}
	b2l_power_panic_recovery();
}

enum { B2L_RECOVERY_KEYS = 1, B2L_RECOVERY_TIMER = 2 };
#define B2L_RECOVERY_MOST_S     45      /* the orderly way has taken 10 to 15 */
#define B2L_RECOVERY_SAVE_S     8       /* for the disks, then: a volume that does not answer is given up after 5 */
extern "C" void b2l_power_save_now(void);

/*
 * Round 173: once in some twenty times (boot 184) the orderly way never came to its end: every program was gone, the kernel
 * went on, and the owner had to hold the side and volume keys. After this long the disks are brought up to date as those keys do
 * and the phone goes into recovery all the same. The thread is not there any more once the orderly way has restarted the phone.
 */
static void
recovery_late_thread(void *unused __unused, wait_result_t result __unused)
{
	IOSleep(B2L_RECOVERY_MOST_S * 1000);
	b2l_diag_record("B2L POWER: %u s and still here: the disks are brought up to date, then recovery without waiting any more\n",
	    B2L_RECOVERY_MOST_S);
	b2l_power_save_now();
	IOSleep(B2L_RECOVERY_SAVE_S * 1000);
	(void)b2l_ufs_transport_sync();
	b2l_guard_before_restart();
	b2l_power_restart(&b2l_power_ops, true);
	for (;;) {
		IOSleep(1000);
	}
}

static void
recovery_thread(void *why, wait_result_t result __unused)
{
	char message[] = "B2L recovery request";

	b2l_power_to_recovery = true;
	b2l_diag_record("B2L POWER: %s, syncing for recovery\n",
	    (uintptr_t)why == B2L_RECOVERY_TIMER ? "b2l_recovery_after reached" : "volume keys held");
	reboot_kernel(RB_AUTOBOOT, message);
	thread_terminate(current_thread());
}

/*
 * Round 176 (the idea is Scion's 9966aec8c): the same for every shutdown and restart, iOS's own too, which had no end but the one it comes to by
 * itself. reboot_kernel calls it (patch 0114), once. After B2L_RECOVERY_MOST_S the log gets where the shutdown stands and which programs are
 * left (osfmk/arm64/b2l_task_dump.h); then the disks are brought up to date and the phone goes off, or starts again, as it was asked to. When
 * it is on its way into recovery the thread above does that part.
 */
extern "C" void b2l_shutdown_watch(int howto);
extern "C" void b2l_shutdown_look(thread_t who);
static thread_t b2l_shutdown_who;

static void
shutdown_late_thread(void *howto, wait_result_t result __unused)
{
	IOSleep((B2L_RECOVERY_MOST_S - 3) * 1000);
	if (!b2l_power_ending) {
		b2l_diag_record("B2L POWER: %u s after it was asked for, the shutdown (0x%x) has not come to its end\n", B2L_RECOVERY_MOST_S - 3,
		    (unsigned)(uintptr_t)howto);
		b2l_shutdown_look(b2l_shutdown_who);
	}
	IOSleep(3000);
	if (!b2l_power_ending && !b2l_power_to_recovery) {
		b2l_diag_record("B2L POWER: the disks are brought up to date, then without waiting any more\n");
		b2l_power_save_now();
		IOSleep(B2L_RECOVERY_SAVE_S * 1000);
		if (!b2l_power_ending) {
			(void)b2l_power_halt_restart(((uintptr_t)howto & RB_HALT) != 0 ? kPEHaltCPU : kPERestartCPU);
		}
	}
	thread_terminate(current_thread());
}

extern "C" void
b2l_shutdown_watch(int howto)
{
	thread_t thread;

	b2l_shutdown_who = current_thread();
	thread_reference(b2l_shutdown_who);     /* (never given back: the kernel ends) */
	if (kernel_thread_start(&shutdown_late_thread, (void *)(uintptr_t)(unsigned)howto, &thread) == KERN_SUCCESS) {
		thread_deallocate(thread);
	}
}

/* Must not block. One request is enough, whoever makes it. */
static void
request_recovery(uintptr_t why)
{
	static volatile SInt32 requested;
	thread_t thread;

	if (OSCompareAndSwap(0, 1, (volatile UInt32 *)&requested) &&
	    kernel_thread_start(&recovery_thread, (void *)why, &thread) == KERN_SUCCESS) {
		thread_deallocate(thread);
		if (kernel_thread_start(&recovery_late_thread, NULL, &thread) == KERN_SUCCESS) {
			thread_deallocate(thread);
		}
	}
}

/* Called from the input poll. */
extern "C" void
b2l_power_request_recovery(void)
{
	request_recovery(B2L_RECOVERY_KEYS);
}

/*
 * Round 171: the side key with volume down, held on, ends in the power chip's own cut (about seven seconds), which asks nobody. What
 * the file systems and the disk's own memory still hold is sent on after the first second, once for each hold, as Samsung's kernel does.
 * Called from the input poll: it must not block.
 */
extern "C" int sync_internal(void);
static volatile UInt32 b2l_power_saving;

static void
save_thread(void *unused __unused, wait_result_t result __unused)
{
	(void)sync_internal();
	(void)b2l_ufs_transport_sync();
	b2l_diag_record("B2L POWER: side key and volume down held: the disks are up to date\n");
	OSCompareAndSwap(1, 0, &b2l_power_saving);
	thread_terminate(current_thread());
}

extern "C" void
b2l_power_save_now(void)
{
	thread_t thread;

	if (!OSCompareAndSwap(0, 1, &b2l_power_saving)) {
		return;
	}
	if (kernel_thread_start(&save_thread, NULL, &thread) == KERN_SUCCESS) {
		thread_deallocate(thread);
	} else {
		OSCompareAndSwap(1, 0, &b2l_power_saving);
	}
}

/*
 * S10 port: b2l_recovery_after=<seconds> restarts into recovery that long
 * after start, the same synced way as the volume keys, so a test boot comes
 * back to TWRP for its log with nobody at the phone. Absent or 0: never;
 * at least 120 s.
 */
static uint32_t b2l_recovery_after_s;

static void
recovery_timer_thread(void *unused __unused, wait_result_t result __unused)
{
	b2l_diag_record("B2L POWER: restart into recovery scheduled in %u s (b2l_recovery_after)\n",
	    b2l_recovery_after_s);
	IOSleep(b2l_recovery_after_s * 1000u);
	request_recovery(B2L_RECOVERY_TIMER);
	thread_terminate(current_thread());
}

extern "C" void
b2l_power_schedule_recovery(void)
{
	uint32_t seconds = 0;
	thread_t thread;

	if (!PE_parse_boot_argn("b2l_recovery_after", &seconds, sizeof(seconds)) || seconds == 0) {
		return;
	}
	b2l_recovery_after_s = seconds < 120 ? 120 : seconds;
	if (kernel_thread_start(&recovery_timer_thread, NULL, &thread) == KERN_SUCCESS) {
		thread_deallocate(thread);
	}
}
