/* SPDX-License-Identifier: BSD-2-Clause
 * Exynos 9820 eight-CPU A55/A75/M4 trial through the stock SMC conduit.
 * Firmware targets0..5 and0x100/0x101. No suspend or DVFS policy. Round 149: the four
 * larger ones go off and come back while the phone runs (b2l_cores.h). Round 151: all but the first go without power whenever
 * they wait for long enough (b2l_idle_down.h). Round 177: in the phone's sleep (B2LSleep.h) the first one too, and the chip around
 * them with the last (b2l_chip_rest.h).
 */
#include <pexpert/arm64/board_config.h>
#if defined(B2L)
#include <IOKit/IOCPU.h>
#include <IOKit/IOLib.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSNumber.h>
#include <arm64/proc_reg.h>
extern "C" int get_preemption_level(void);
#include <kern/clock.h>
#include <kern/processor.h>
#include <kern/thread.h>
#include <mach/mach_time.h>
#include <pexpert/pexpert.h>
#include <pexpert/device_tree.h>
#include "b2l_secondary.h"
#include "b2l_cpu_topology.h"
#include "b2l_cores.h"
#include "b2l_idle_down.h"
#include "b2l_chip_rest.h"
#include <arm64/b2l_cpu_affinity.h>

extern "C" void b2l_secondary_entry(void);
extern "C" uint64_t b2l_smp_progress(unsigned cpu);
extern "C" void b2l_early_trace(const char *, ...);
extern "C" void b2l_send_self_ipi(void);
extern "C" void b2l_send_ipi(unsigned cpu);
extern "C" bool b2l_cpu_ipi_ready(unsigned cpu);
extern "C" uint64_t b2l_cpu_irq_count(unsigned cpu, boolean_t timer);
extern "C" bool b2l_prepare_cpu_start(unsigned cpu);
extern "C" bool b2l_smp_rejected(void);
extern "C" processor_t b2l_bind_cpu(processor_t processor);
extern "C" processor_t cpu_to_processor(int cpu);
extern "C" void b2l_cpu_sleep_path(void);
extern "C" void b2l_diag_record(const char *, ...);

static_assert(MAX_CPUS == 8, "eight-CPU A55/A75/M4 experiment");
class B2LCPU;
static B2LCPU *b2l_cpus[MAX_CPUS];
static unsigned providers_ready, registered_cpus;
static uint64_t secondary_pa;
static volatile unsigned long long *secondary_page;
extern "C" vm_offset_t ml_io_map(vm_offset_t, vm_size_t);
static void prepareSecondaryPage(void)
{
    DTEntry chosen; const void *property; unsigned size; uint64_t range[2];
    if (SecureDTLookupEntry(nullptr,"/chosen",&chosen)!=kSuccess ||
        SecureDTGetProperty(chosen,"b2l,secondary-trampoline",&property,&size)!=kSuccess || size!=16)
        panic("B2L SMP: missing firmware-owned low entry");
    memcpy(range,property,sizeof(range));
    if (!b2l_secondary_address(range[0]) || range[1]!=B2L_SECONDARY_BYTES)
        panic("B2L SMP: invalid low secondary allocation");
    secondary_pa=range[0];
    secondary_page=(volatile unsigned long long *)ml_io_map(secondary_pa,B2L_SECONDARY_BYTES);
    if (!secondary_page || !b2l_secondary_template(secondary_page) ||
        secondary_page[B2L_SECONDARY_TARGET_WORD] || secondary_page[B2L_SECONDARY_STAGE_WORD])
        panic("B2L SMP: low entry template is not pristine");
    b2l_early_trace("B2L SMP: low entry prepared pa=0x%llx size=16KiB\n",secondary_pa);
}
static uint32_t xcall_observed[MAX_CPUS];

/* Observe context without changing IRQ state, binding or preemption counts.
 * Never repair an imbalance by forcibly enabling preemption. */
static void startupContext(const char *stage, unsigned target, bool sleepable)
{
    int level = get_preemption_level();
    boolean_t irq = ml_get_interrupts_enabled();
    b2l_early_trace("B2L CTX: %s target=%u current=%u preempt=%d irq=%u thread=%p\n",
        stage, target, (unsigned)cpu_number(), level, (unsigned)irq, current_thread());
    if (sleepable && (level != 0 || !irq))
        panic("B2L SMP: non-sleepable context at %s target=%u current=%u preempt=%d irq=%u",
            stage, target, (unsigned)cpu_number(), level, (unsigned)irq);
}


/* SMCCC v1.0 permits x0..x17 to change. No version/feature probe is needed:
 * the stock DT explicitly supplies this legacy CPU_ON ID and SMC conduit. */
static int32_t b2l_cpu_on(uint64_t target, uint64_t entry, uint64_t context)
{
    register uint64_t x0 __asm__("x0") = 0xc4000003ULL;
    register uint64_t x1 __asm__("x1") = target;
    register uint64_t x2 __asm__("x2") = entry;
    register uint64_t x3 __asm__("x3") = context;
    register uint64_t x4 __asm__("x4") = 0;
    register uint64_t x5 __asm__("x5") = 0;
    register uint64_t x6 __asm__("x6") = 0;
    register uint64_t x7 __asm__("x7") = 0;
    __asm__ volatile("smc #0" : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3),
        "+r"(x4), "+r"(x5), "+r"(x6), "+r"(x7) : :
        "x8", "x9", "x10", "x11", "x12", "x13",
        "x14", "x15", "x16", "x17", "cc", "memory");
    return (int32_t)x0;
}

/*
 * Round 149. A processor is put down by XNU's own way (sched_perfcontrol_update_powered_cores: threads and timers moved, the
 * wait for it, the start like at boot); quiesceCPU, startCPU and initCPU are the chip's part of it.
 */
static vm_offset_t cores_pmu, cores_groups;     /* mapped by the trial, before any of them ever goes */
static uint32_t cores_lock;                     /* the shared words; held for a few writes with interrupts off */
static uint32_t cores_gone;                     /* a bit for each that is down */
static uint32_t cores_kept_power;               /* a bit for each that was found with its power on when it was wanted back */
static uint64_t cores_wanted = B2L_CORES_ALL, cores_since, cores_slowest;
static unsigned cores_times;
static bool cores_allowed;                      /* the trial went well */
static bool cores_held;                         /* all of them, whatever is wanted: b2l_idle_trial */
static IOLock *cores_want_lock;

static uint32_t coresRead(void *, uint32_t at)
{
    return *(volatile uint32_t *)((at >= B2L_CORES_GROUPS ? cores_groups - B2L_CORES_GROUPS : cores_pmu - B2L_CORES_PMU) + at);
}
static void coresWrite(void *, uint32_t at, uint32_t value)
{
    *(volatile uint32_t *)((at >= B2L_CORES_GROUPS ? cores_groups - B2L_CORES_GROUPS : cores_pmu - B2L_CORES_PMU) + at) = value;
    __asm__ volatile("dsb sy":::"memory");
}
static const struct b2l_cores_io cores_io = { nullptr, coresRead, coresWrite };

static struct b2l_idle_cpu idle_cpus[B2L_IDLE_CPUS];
static struct b2l_chip chip;                    /* round 177; under cores_lock */
static uint32_t cores_ask[MAX_CPUS];            /* what each is to ask the monitor for; its own */
static bool cores_stayed[MAX_CPUS];             /* the monitor returned to it */
static bool cores_big_off;                      /* the big ones' shared part went with the last of them */
static volatile uint32_t *cores_big_clocks;     /* a word of that part, lost with its power */
/* Round 183: boot 203 stopped here. The governor wanted them back while that part was on its way out; the monitor took the start and it never ended. */
static bool cores_deep;                         /* that part goes with them, or went: until the first of the two runs again */
static bool cores_stay;                         /* the chip rests: nobody has them back before b2l_chip_rest(false) */
static bool cores_owed;                         /* and somebody wanted them meanwhile */
static uint32_t cores_lost;                     /* left alone until the next start: their shared part never went off */
extern "C" uint32_t b2l_wake_pins_open(void);   /* B2LWakePins.h: those that somebody waits for */
extern "C" bool b2l_ufs_transport_asleep(void); /* the three that go to the memory by themselves: at rest */
extern "C" bool b2l_wifi_chip_asleep(void);
extern "C" bool b2l_bt_asleep(void);

/* Interrupts are off at both callers: on a processor that goes, and on one that is not taking any yet. `off': not for a wait. */
static void coresTell(unsigned id, bool going, bool off)
{
    while (__atomic_exchange_n(&cores_lock, 1, __ATOMIC_ACQUIRE)) __asm__ volatile("yield");
    __asm__ volatile("isb");
    const uint64_t now = __builtin_arm_rsr64("CNTVCT_EL0");
    if (going) {
        b2l_core_going(&cores_io, id);
        const bool quiet = chip.armed && b2l_ufs_transport_asleep() && b2l_wifi_chip_asleep() && b2l_bt_asleep();
        cores_ask[id] = b2l_chip_going(&cores_io, &chip, id, off, now, off ? UINT64_MAX : idle_cpus[id].alarm,
            B2L_CHIP_LEAST_US * (B2L_IDLE_HZ / 1000000), quiet ? b2l_wake_pins_open() : 0, quiet);
        if (cores_ask[id] == B2L_ASK_CLUSTER && id >= 6) cores_big_off = true;
        cores_stayed[id] = false;
    } else {
        if (cores_big_off && id >= 6) {         /* as the stock kernel does on the first one back */
            *cores_big_clocks = 0xffffffffu;
            cores_big_off = false;
        }
        if (id >= 6) __atomic_store_n(&cores_deep, false, __ATOMIC_RELEASE);
        b2l_chip_back(&cores_io, &chip, id, cores_stayed[id], now);
        b2l_core_back(&cores_io, id);
    }
    __atomic_store_n(&cores_lock, 0, __ATOMIC_RELEASE);
}
static void idleTell(unsigned id, bool going) { coresTell(id, going, false); }

/* The monitor's CPU_OFF; the number is the stock device tree's (/psci), the argument what the stock kernel gives. */
static int32_t b2l_cpu_off(uint32_t what)
{
    register uint64_t x0 __asm__("x0") = 0x84000002ULL;
    register uint64_t x1 __asm__("x1") = what;
    register uint64_t x2 __asm__("x2") = 0;
    register uint64_t x3 __asm__("x3") = 0;
    __asm__ volatile("smc #0" : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3) : :
        "x4", "x5", "x6", "x7", "x8", "x9", "x10", "x11", "x12", "x13",
        "x14", "x15", "x16", "x17", "cc", "memory");
    return (int32_t)x0;
}

/*
 * The two big ones may be started again only once their shared part is off. It goes by itself after the last of them; waited for
 * here. One that never goes: they are left where they are, and the phone goes on with the other six. Under cores_want_lock.
 */
static void coresBigSettle(void)
{
    if (!__atomic_load_n(&cores_deep, __ATOMIC_ACQUIRE) || cores_lost != 0) return;
    for (unsigned ms = 0; ms < 200; ++ms) {
        if ((__atomic_load_n(&cores_gone, __ATOMIC_ACQUIRE) & B2L_CHIP_BIG) == B2L_CHIP_BIG &&
            !(coresRead(nullptr, B2L_CORES_PMU + B2L_CLUSTER_BIG_STATE) & 1u)) return;
        IOSleep(1);
    }
    static const uint16_t at[] = { 0x1504, 0x1584, 0x1600, B2L_CLUSTER_BIG_STATE, 0x1608, 0x1640, 0x1644, 0x1c8c, B2L_CORE_HINT + 24, B2L_CORE_HINT + 28,
        B2L_CHIP_SEQUENCER };
    uint32_t w[sizeof(at) / sizeof(at[0])];
    for (unsigned i = 0; i < sizeof(at) / sizeof(at[0]); ++i) w[i] = coresRead(nullptr, B2L_CORES_PMU + at[i]);
    __atomic_store_n(&cores_lost, B2L_CHIP_BIG, __ATOMIC_RELEASE);
    b2l_diag_record("B2L CORES: THE BIG ONES' SHARED PART KEEPS ITS POWER (gone 0x%x; each 0x%x 0x%x; it 0x%x 0x%x 0x%x, 0x%x 0x%x, 0x%x; told %u %u; 0x%x): "
        "the two are left alone until the next start, the other six go on\n", __atomic_load_n(&cores_gone, __ATOMIC_RELAXED), w[0], w[1], w[2], w[3], w[4],
        w[5], w[6], w[7], w[8], w[9], w[10]);
}

static uint64_t coresMask(bool less)
{
    return less ? B2L_CORES_DARK : B2L_CORES_ALL & ~__atomic_load_n(&cores_lost, __ATOMIC_ACQUIRE);
}

/* Fewer or all of them, from now on. May wait for a lock; returns before the processors have gone or come. */
extern "C" void b2l_cores_want(bool less)
{
    if (!__atomic_load_n(&cores_allowed, __ATOMIC_ACQUIRE)) return;
    if (less && __atomic_load_n(&cores_held, __ATOMIC_ACQUIRE)) return;
    if (__atomic_load_n(&cores_wanted, __ATOMIC_ACQUIRE) == coresMask(less)) return;    /* nearly every look ends here */
    IOLockLock(cores_want_lock);
    if (less ? __atomic_load_n(&cores_held, __ATOMIC_ACQUIRE) : __atomic_load_n(&cores_stay, __ATOMIC_ACQUIRE)) {
        cores_owed = cores_owed || !less;
        IOLockUnlock(cores_want_lock);
        return;
    }
    if (!less) coresBigSettle();
    else if (chip.armed) __atomic_store_n(&cores_deep, true, __ATOMIC_RELEASE);
    const uint64_t mask = coresMask(less);
    if (mask != cores_wanted) {
        __atomic_store_n(&cores_wanted, mask, __ATOMIC_RELEASE);
        const uint64_t now = mach_absolute_time();
        if (!less) {
            uint64_t ns = 0;
            absolutetime_to_nanoseconds(now - cores_since, &ns);
            if (cores_times <= 6 || cores_times % 50 == 0)
                b2l_diag_record("B2L CORES: the four larger processors were down for %llu ms (%u times so far; power still on when "
                    "wanted back: 0x%x)\n", ns / NSEC_PER_MSEC, cores_times, __atomic_load_n(&cores_kept_power, __ATOMIC_RELAXED));
        } else {
            cores_times++;
        }
        cores_since = now;
        sched_perfcontrol_update_powered_cores(mask, REASON_CLPC_SYSTEM, 0);
    }
    IOLockUnlock(cores_want_lock);
}

/*
 * For whoever reads or writes the block of the two big ones from outside. 1: it keeps its power until b2l_cores_big_block_end().
 * 0: it has none or is about to lose it, and the access would never end; later. -1: not before the next start. On one of the
 * battery's threads, as coresMap().
 */
extern "C" int b2l_cores_big_block(void)
{
    if (cores_want_lock == nullptr) return 1;
    IOLockLock(cores_want_lock);
    if (!__atomic_load_n(&cores_deep, __ATOMIC_ACQUIRE)) return 1;
    const int when = cores_lost != 0 ? -1 : 0;
    IOLockUnlock(cores_want_lock);
    return when;
}
extern "C" void b2l_cores_big_block_end(void)
{
    if (cores_want_lock != nullptr) IOLockUnlock(cores_want_lock);
}
/* Their clock is not asked for meanwhile, as the stock kernel does not. */
extern "C" bool b2l_cores_big_away(void)
{
    return __atomic_load_n(&cores_deep, __ATOMIC_ACQUIRE);
}

static bool coresAre(uint32_t gone, unsigned ms)
{
    uint64_t deadline;
    nanoseconds_to_deadline((uint64_t)ms * NSEC_PER_MSEC, &deadline);
    while (__atomic_load_n(&cores_gone, __ATOMIC_ACQUIRE) != gone) {
        if (mach_absolute_time() > deadline) return false;
        IOSleep(1);
    }
    return true;
}

/* From the battery's thread alone. */
static bool coresMap(void)
{
    if (cores_pmu == 0) cores_pmu = ml_io_map(B2L_CORES_PMU, 0x4000);
    if (cores_groups == 0) cores_groups = ml_io_map(B2L_CORES_GROUPS, 0x4000);
    if (cores_want_lock == nullptr) cores_want_lock = IOLockAlloc();
    return cores_pmu != 0 && cores_groups != 0 && cores_want_lock != nullptr;
}

/*
 * Three times down and up again, a mark on the disk around it (the caller's). True: b2l_cores_want() works from now on.
 * What is not as it was at boot is found out before the first one goes: one that does not come back stops the phone.
 */
extern "C" bool b2l_cores_trial(void)
{
    const vm_offset_t entry = ml_static_vtop((vm_offset_t)&b2l_secondary_entry);
    if (__atomic_load_n(&registered_cpus, __ATOMIC_ACQUIRE) != MAX_CPUS || !secondary_page || !b2l_secondary_template(secondary_page) ||
        secondary_page[B2L_SECONDARY_TARGET_WORD] != entry) {
        b2l_diag_record("B2L CORES: the way a processor starts is not as it was at boot: all eight stay\n");
        return false;
    }
    if (!coresMap()) return false;
    uint32_t power = 0, after = 0;
    unsigned looked = 0;
    for (unsigned i = 0; i < MAX_CPUS; ++i) power |= (uint32_t)b2l_core_has_power(&cores_io, i) << i;
    b2l_diag_record("B2L CORES: processors with power: 0x%x (all eight run); the four larger ones go down for a second, three times\n", power);
    if (power != B2L_CORES_ALL) return false;       /* not the words this thinks they are */
    __atomic_store_n(&cores_allowed, true, __ATOMIC_RELEASE);
    for (unsigned i = 0; i < 3; ++i) {
        b2l_cores_want(true);
        const bool down = coresAre(B2L_CORES_ALL & ~B2L_CORES_DARK, 2000);
        IOSleep(1000);
        power = 0;
        for (unsigned c = 0; c < MAX_CPUS; ++c) power |= (uint32_t)b2l_core_has_power(&cores_io, c) << c;
        /* Work that came meanwhile has them back (b2l_cores_want from the governor): then there is nothing to look at (round 183). */
        if (__atomic_load_n(&cores_gone, __ATOMIC_ACQUIRE) == (B2L_CORES_ALL & ~B2L_CORES_DARK)) {
            after |= power;
            looked++;
        }
        const uint64_t before = mach_absolute_time();
        b2l_cores_want(false);
        const bool up = coresAre(0, 3000);
        uint64_t ns = 0;
        absolutetime_to_nanoseconds(mach_absolute_time() - before, &ns);
        cores_slowest = ns > cores_slowest ? ns : cores_slowest;
        if (!down || !up) {
            __atomic_store_n(&cores_allowed, false, __ATOMIC_RELEASE);
            b2l_diag_record("B2L CORES: they did not %s (down now: 0x%x): all eight stay\n", down ? "come back" : "go",
                __atomic_load_n(&cores_gone, __ATOMIC_RELAXED));
            return false;
        }
        IOSleep(500);
    }
    b2l_diag_record("B2L CORES: gone and back three times, back in %llu us at most; power while they were down: 0x%x, seen %u times of 3%s\n",
        cores_slowest / 1000, after, looked, (after & ~B2L_CORES_DARK) != 0 ? " (NOT TAKEN AWAY: they only wait)" :
        looked == 0 ? " (work had them back each time before the look)" : "");
    return true;
}

/*
 * Round 151: without power whenever they wait for long enough (b2l_idle_down.h). What touches the chip, for the plain C there.
 */
extern "C" bool b2l_idle_ready(unsigned cpu);           /* osfmk/arm64/cpu.c: its way back leads through the kernel's own */
extern "C" void b2l_idle_clean(void);                   /* the same: this processor's words, out to the memory */
extern "C" bool b2l_gic_back(void);                     /* pexpert/arm/pe_fiq.c: true, it had lost this processor's part */
extern "C" kern_return_t b2l_spi_attach_to(unsigned intid, int (*handler)(void *, unsigned), void *context, unsigned cpu);
static vm_offset_t idle_mct;
static uint64_t idle_ticked[B2L_IDLE_CPUS];             /* when its timer's interrupt was last taken */
static_assert(B2L_IDLE_CPUS == MAX_CPUS && B2L_IDLE_HZ == B2L_COUNTER_HZ, "b2l_idle_down.h");

static uint64_t idleNow(void)
{
    __asm__ volatile("isb");
    return __builtin_arm_rsr64("CNTVCT_EL0");
}
static uint64_t idleAlarm(void)
{
    return (__builtin_arm_rsr64("CNTV_CTL_EL0") & 3) == 1 ? __builtin_arm_rsr64("CNTV_CVAL_EL0") : UINT64_MAX;
}
static void idleSetAlarm(uint64_t at)
{
    if (at != UINT64_MAX) __builtin_arm_wsr64("CNTV_CVAL_EL0", at);
    __asm__ volatile("isb");
}
static void idleWait(void) { __asm__ volatile("dsb sy\n\twfi":::"memory"); }
static bool idlePending(void) { __asm__ volatile("isb"); return (__builtin_arm_rsr64("ISR_EL1") & 0x1c0) != 0; }
static uint32_t idleMctRead(uint32_t at) { return *(volatile uint32_t *)(idle_mct + at); }
static void idleMctWrite(uint32_t at, uint32_t value)
{
    *(volatile uint32_t *)(idle_mct + at) = value;
    __asm__ volatile("dsb sy":::"memory");
}
/* The monitor's CPU_SUSPEND: number, state and the third argument are the stock tree's and what the stock kernel gives. The way
 * back is the one of a processor that starts: the low page, b2l_secondary_entry, and there resume_idle_cpu for this one. */
static int32_t idleAway(void)
{
    b2l_idle_clean();
    const unsigned id = (unsigned)cpu_number();
    register uint64_t x0 __asm__("x0") = 0xc4000001ULL;
    register uint64_t x1 __asm__("x1") = cores_ask[id];     /* 0x10000, or the chip with it (b2l_chip_rest.h) */
    register uint64_t x2 __asm__("x2") = secondary_pa;
    register uint64_t x3 __asm__("x3") = 0;
    __asm__ volatile("dsb sy\n\tsmc #0" : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3) : :
        "x4", "x5", "x6", "x7", "x8", "x9", "x10", "x11", "x12", "x13",
        "x14", "x15", "x16", "x17", "cc", "memory");
    cores_stayed[id] = true;
    return (int32_t)x0;
}
static const struct b2l_idle_ops idle_ops = { idleNow, idleAlarm, idleSetAlarm, idleWait, idlePending, idleMctRead, idleMctWrite,
    idleTell, idleAway };

/* From cpu_idle(), in place of its wait. */
extern "C" void b2l_idle_wait(void)
{
    const unsigned id = (unsigned)cpu_number();
    if (id >= MAX_CPUS || !idle_cpus[id].allowed) idleWait();
    else b2l_idle_run(&idle_ops, &idle_cpus[id], id);
}

/* From arm_init_idle_cpu(): it has its power back. */
extern "C" void b2l_idle_back(void)
{
    const unsigned id = (unsigned)cpu_number();
    const bool lost = b2l_gic_back();
    b2l_idle_resumed(&idle_ops, &idle_cpus[id], id, lost);
}

/* The timer's interrupt itself, on its own processor: one that was not asleep any more when it came. */
static int idleTick(void *, unsigned intid)
{
    const unsigned id = intid - B2L_MCT_INTID;
    if (id >= MAX_CPUS) return 0;
    __atomic_store_n(&idle_ticked[id], idleNow(), __ATOMIC_RELEASE);
    (void)b2l_mct_quiet(&idle_ops, id);
    return 1;
}

/* What is asked of one processor before the first time, by a thread that runs on it: ten short sleeps. */
static struct {
    volatile unsigned id, done;         /* `done' is the number of the processor that ended its sleeps */
    uint64_t longest;                   /* ns, of a sleep of 20 ms */
    uint32_t unify;                     /* so many levels of its cache Apple's wait used to write out every time */
} idle_try;

static void idleSleeper(void *, wait_result_t)
{
    const unsigned id = idle_try.id;
    processor_t previous = b2l_bind_cpu(cpu_to_processor((int)id));
    thread_block(THREAD_CONTINUE_NULL);
    idle_try.unify = (uint32_t)(__builtin_arm_rsr64("CLIDR_EL1") >> 21) & 7;
    uint64_t longest = 0;
    for (unsigned i = 0; i < 10; ++i) {
        const uint64_t from = mach_absolute_time();
        IOSleep(20);
        uint64_t ns = 0;
        absolutetime_to_nanoseconds(mach_absolute_time() - from, &ns);
        longest = ns > longest ? ns : longest;
    }
    b2l_bind_cpu(previous);
    idle_try.longest = longest;
    __atomic_store_n(&idle_try.done, id, __ATOMIC_RELEASE);
    thread_terminate(current_thread());
}

/* One processor's timer, while it runs: one interrupt, on that processor, when it was asked for. */
static bool idleTimerWorks(unsigned id)
{
    const kern_return_t kr = b2l_spi_attach_to(B2L_MCT_INTID + id, idleTick, nullptr, id);
    if (kr != KERN_SUCCESS && kr != KERN_NAME_EXISTS) return false;
    __atomic_store_n(&idle_ticked[id], 0, __ATOMIC_RELEASE);
    const boolean_t were = ml_set_interrupts_enabled(FALSE);
    const uint64_t from = idleNow();
    const bool set = b2l_mct_begin(&idle_ops, id) && b2l_mct_set(&idle_ops, id, 5 * (B2L_IDLE_HZ / 1000));
    ml_set_interrupts_enabled(were);
    IOSleep(30);
    const uint64_t came = __atomic_load_n(&idle_ticked[id], __ATOMIC_ACQUIRE), us = came > from ? (came - from) / (B2L_IDLE_HZ / 1000000) : 0;
    if (!set || us < 4900 || us > 8000) {
        b2l_diag_record("B2L IDLE: processor %u's timer outside of it: %s, 5000 us came after %llu\n", id,
            set ? "set" : "does not take what it is told", us);
        (void)b2l_mct_quiet(&idle_ops, id);
        return false;
    }
    return true;
}

/*
 * One processor after the other, a mark on the disk around it (the caller's): its timer while it runs, then ten sleeps of a
 * thread that is bound to it, each of which ends by that timer. True: at least one of them goes without power from now on.
 * One that does not come back would stop the phone sooner or later wherever it is waited for: that is said, at once.
 */
extern "C" bool b2l_idle_trial(void)
{
    const vm_offset_t entry = ml_static_vtop((vm_offset_t)&b2l_secondary_entry);
    if (__atomic_load_n(&registered_cpus, __ATOMIC_ACQUIRE) != MAX_CPUS || !secondary_page || !b2l_secondary_template(secondary_page) ||
        secondary_page[B2L_SECONDARY_TARGET_WORD] != entry || !coresMap()) {
        b2l_diag_record("B2L IDLE: the way a processor starts is not as it was at boot: they only wait\n");
        return false;
    }
    if (idle_mct == 0) idle_mct = ml_io_map(B2L_MCT_PA, 0x4000);
    if (idle_mct == 0) return false;
    /* The four larger ones may be down for the dark: up, and kept so for as long as this lasts. */
    __atomic_store_n(&cores_held, true, __ATOMIC_RELEASE);
    b2l_cores_want(false);
    unsigned good = 0;
    if (!coresAre(0, 3000)) goto over;
    for (unsigned i = 1; i < MAX_CPUS; ++i) {
        static const uint8_t order[MAX_CPUS] = { 0, 3, 2, 1, 5, 4, 7, 6 };
        const unsigned id = order[i];
        struct b2l_idle_cpu *c = &idle_cpus[id];
        const uint32_t hint = coresRead(nullptr, B2L_CORES_PMU + B2L_CORE_HINT + 4 * id);
        if (!b2l_idle_ready(id) || !b2l_core_has_power(&cores_io, id) || hint != B2L_CORE_HINT_RUNS || !idleTimerWorks(id)) {
            b2l_diag_record("B2L IDLE: processor %u is not as this thinks (power %u, hint %u): it only waits\n", id,
                b2l_core_has_power(&cores_io, id), hint);
            continue;
        }
        b2l_diag_record("B2L IDLE: processor %u goes without power for the first time\n", id);
        IOSleep(200);                   /* that line is on the disk before */
        thread_t sleeper;
        idle_try.id = id;
        idle_try.done = 0;
        c->allowed = 1;
        if (kernel_thread_start(&idleSleeper, nullptr, &sleeper) != KERN_SUCCESS) {
            c->allowed = 0;
            break;
        }
        thread_deallocate(sleeper);
        for (unsigned ms = 0; __atomic_load_n(&idle_try.done, __ATOMIC_ACQUIRE) != id; ms += 10) {
            if (ms == 3000) b2l_send_ipi(id);
            if (ms >= 5000)
                panic("B2L IDLE: processor %u does not come back from a wait without power (down %u, power %u, times %u, back %u, "
                    "stayed %u, refused %u with %d)", id, c->down, b2l_core_has_power(&cores_io, id), c->times, c->by_reset,
                    c->stayed, c->failed, c->error);
            IOSleep(10);
        }
        const bool gone = c->by_reset != 0;
        b2l_diag_record("B2L IDLE: processor %u: %u times, back through the start %u, power kept %u, refused %u (%d); a sleep of "
            "20 ms took %llu us at most; its interrupts' part was lost %u times; %u levels of its cache were written out at every wait until now\n",
            id, c->times, c->by_reset, c->stayed, c->failed, c->error, idle_try.longest / 1000, c->controller_lost, idle_try.unify);
        if (!gone || !c->allowed) {     /* nothing gained by it */
            c->allowed = 0;
            continue;
        }
        good++;
    }
over:
    __atomic_store_n(&cores_held, false, __ATOMIC_RELEASE);
    return good != 0;
}

/* Since the last time, for one processor: ms without power, how often, and of those how many too short to pay. False: it only waits. */
extern "C" bool b2l_idle_snapshot(unsigned id, uint64_t out[4])
{
    static uint64_t before[MAX_CPUS][3];
    if (id >= MAX_CPUS || idle_cpus[id].times == 0) return false;
    const struct b2l_idle_cpu *c = &idle_cpus[id];
    const uint64_t now[3] = { c->away / (B2L_IDLE_HZ / 1000), c->by_reset, c->early };
    for (unsigned i = 0; i < 3; ++i) {
        out[i] = now[i] - before[id][i];
        before[id][i] = now[i];
    }
    out[3] = c->latest / (B2L_IDLE_HZ / 1000000);
    return true;
}

/*
 * Round 177: the chip with its processors, for as long as the phone sleeps (B2LSleep.h; from that thread alone). The four larger ones
 * come up once more and go again, now with their shared parts, and the first one may go too. False: it is not to be had, and all
 * is as it was. Whoever calls has a mark on the disk around it the first time: nothing here says whether the chip will come back.
 */
extern "C" bool b2l_chip_rest(bool on)
{
    static bool first_works;
    if (!on) {
        idle_cpus[0].allowed = 0;
        const boolean_t were = ml_set_interrupts_enabled(FALSE);
        while (__atomic_exchange_n(&cores_lock, 1, __ATOMIC_ACQUIRE)) __asm__ volatile("yield");
        chip.armed = false;
        __atomic_store_n(&cores_lock, 0, __ATOMIC_RELEASE);
        ml_set_interrupts_enabled(were);
        __atomic_store_n(&cores_stay, false, __ATOMIC_RELEASE);
        if (cores_owed) b2l_cores_want(false);
        cores_owed = false;
        return true;
    }
    const char *no = nullptr;
    if (!__atomic_load_n(&cores_allowed, __ATOMIC_ACQUIRE) || idle_mct == 0 || !idle_cpus[1].allowed || !idle_cpus[2].allowed || !idle_cpus[3].allowed)
        no = "the processors do not all go without power";
    else if (cores_lost != 0) no = "the two big ones are away until the next start";
    else if (!b2l_idle_ready(0)) no = "the first processor's way back is not there";
    else if (!first_works && !(first_works = idleTimerWorks(0))) no = "the first processor's timer does not work";
    if (no == nullptr && cores_big_clocks == nullptr) cores_big_clocks = (volatile uint32_t *)(ml_io_map(0x1d100000, 0x4000) + 0x104);
    if (no == nullptr && __atomic_exchange_n(&cores_held, true, __ATOMIC_ACQ_REL)) no = "the processors are being tried";
    else if (no == nullptr) {
        b2l_cores_want(false);
        if (!coresAre(0, 3000)) no = "the four larger ones do not come up";
        chip.times = chip.cut_short = chip.busy = chip.soon = 0;
        chip.ticks = 0;
        /* Before anybody may have them go: the governor looks four times a second, and had them back in the middle of it (boot 203) */
        cores_owed = false;
        __atomic_store_n(&cores_stay, no == nullptr, __ATOMIC_RELEASE);
        __atomic_store_n(&chip.armed, no == nullptr, __ATOMIC_RELEASE);
        __atomic_store_n(&cores_held, false, __ATOMIC_RELEASE);
    }
    if (no == nullptr) {
        b2l_cores_want(true);
        if (!coresAre(B2L_CORES_ALL & ~B2L_CORES_DARK, 3000)) no = "the four larger ones do not go";
        IOLockLock(cores_want_lock);
        coresBigSettle();
        IOLockUnlock(cores_want_lock);
        if (no == nullptr && cores_lost != 0) no = "the big ones' shared part keeps its power";
    }
    if (no != nullptr) {
        (void)b2l_chip_rest(false);
        b2l_diag_record("B2L SLEEP: the chip stays awake: %s\n", no);
        return false;
    }
    idle_cpus[0].allowed = 1;
    return true;
}

/* Of the last of them: how often it went, how often the monitor cut it short, ms in all; how often not: something ran, a timer was too near. */
extern "C" void b2l_chip_rested(uint32_t out[5])
{
    out[0] = chip.times;
    out[1] = chip.cut_short;
    out[2] = (uint32_t)(chip.ticks / (B2L_IDLE_HZ / 1000));
    out[3] = chip.busy;
    out[4] = chip.soon;
}

static void xcall_proof(void *arg)
{
    /* XNU uses a non-NULL parameter as the xcall publication sentinel. */
    uintptr_t encoded = (uintptr_t)arg;
    if (!encoded || encoded > MAX_CPUS)
        panic("B2L CPU: invalid xcall proof parameter");
    unsigned expected = (unsigned)(encoded - 1);
    if ((unsigned)cpu_number() != expected)
        panic("B2L CPU: xcall ran on unexpected CPU");
    __atomic_store_n(&xcall_observed[expected], 1, __ATOMIC_RELEASE);
}

class B2LCPU : public IOCPU {
    OSDeclareDefaultStructors(B2LCPU);
    const OSSymbol *cpuName = nullptr;
    unsigned cpuInitialized = 0;
    bool startedBefore = false;
    kern_return_t startAgain(unsigned, vm_offset_t);
public:
    bool start(IOService *) APPLE_KEXT_OVERRIDE;
    void registerProcessor(void);
    void free(void) APPLE_KEXT_OVERRIDE;
    void initCPU(bool) APPLE_KEXT_OVERRIDE;
    kern_return_t startCPU(vm_offset_t, vm_offset_t) APPLE_KEXT_OVERRIDE;
    void signalCPU(IOCPU *) APPLE_KEXT_OVERRIDE;
    void quiesceCPU(void) APPLE_KEXT_OVERRIDE;
    void haltCPU(void) APPLE_KEXT_OVERRIDE;
    const OSSymbol *getCPUName(void) APPLE_KEXT_OVERRIDE;
    static void finishStartup(void *, wait_result_t);
    static void waitForStartup(unsigned);
};
OSDefineMetaClassAndStructors(B2LCPU, IOCPU);

bool B2LCPU::start(IOService *provider)
{
    const ml_topology_info_t *top = ml_get_topology_info();
    OSNumber *logical = OSDynamicCast(OSNumber, provider->getProperty("logical-cpu-id"));
    OSData *reg = OSDynamicCast(OSData, provider->getProperty("reg"));
    if (!logical || !reg || reg->getLength() != sizeof(uint32_t) ||
        top->num_cpus != MAX_CPUS || top->num_clusters != 3 || top->boot_cpu != &top->cpus[0] ||
        top->cpus[0].phys_id != 0 ||
        logical->unsigned32BitValue() >= MAX_CPUS) return false;
    unsigned id = logical->unsigned32BitValue();
    const ml_topology_cpu_t *cpu = &top->cpus[id];
    const cluster_type_t expectedType = id < 4 ? CLUSTER_TYPE_E : id < 6 ? CLUSTER_TYPE_M : CLUSTER_TYPE_P;
    if (cpu->phys_id != (unsigned)b2l_cpu_firmware_id(id) ||
        cpu->cluster_id != b2l_cpu_cluster(id) || cpu->cluster_type != expectedType ||
        cpu->cluster_core_id != b2l_cpu_cluster_core(id) ||
        top->clusters[0].cpu_mask != 0x0f || top->clusters[1].cpu_mask != 0x30 || top->clusters[2].cpu_mask != 0xc0 ||
        *(const uint32_t *)reg->getBytesNoCopy() != cpu->phys_id) return false;
    if (!IOCPU::start(provider)) return false;
    cpuName = OSSymbol::withCStringNoCopy(id < 4 ? "Exynos 9820 Cortex-A55" : id < 6 ? "Exynos 9820 Cortex-A75" : "Exynos 9820 Samsung M4");
    if (!cpuName) return false;
    setCPUNumber(id);
    /* IOService matching is asynchronous. Collect all providers before a
     * single coordinator registers CPU0 first, then the secondaries. */
    B2LCPU *expected = nullptr;
    if (!__atomic_compare_exchange_n(&b2l_cpus[id], &expected, this, false,
            __ATOMIC_RELEASE, __ATOMIC_RELAXED))
        panic("B2L SMP: duplicate CPU provider %u", id);
    unsigned count = __atomic_add_fetch(&providers_ready, 1, __ATOMIC_ACQ_REL);
    b2l_early_trace("B2L SMP: provider CPU%u ready (%u/8)\n", id, count);
    if (count == MAX_CPUS) {
        thread_t coordinator;
        kern_return_t kr = kernel_thread_start(&B2LCPU::finishStartup, nullptr, &coordinator);
        if (kr != KERN_SUCCESS) panic("B2L CPU: coordinator failed (%d)", kr);
        thread_deallocate(coordinator);
    }
    return true;
}

void B2LCPU::registerProcessor(void)
{
    unsigned id = getCPUNumber();
    const ml_topology_cpu_t *cpu = &ml_get_topology_info()->cpus[id];
    startupContext("register-enter", id, true);
    ml_processor_info_t info = {};
    info.cpu_id = reinterpret_cast<cpu_id_t>(this);
    info.phys_id = cpu->phys_id;
    info.log_id = id;
    info.cluster_id = cpu->cluster_id;
    info.cluster_type = cpu->cluster_type;
    info.l2_cache_id = cpu->l2_cache_id;
    info.l2_cache_size = cpu->l2_cache_size;
    info.l3_cache_id = cpu->l3_cache_id;
    info.l3_cache_size = cpu->l3_cache_size;
    perfmon_interrupt_handler_func pmi = nullptr;
    /* XNU 12377 invokes processor_boot inside registration. Never call
     * processor_start again: that would violate its boot state machine. */
    b2l_early_trace("B2L SMP: register CPU%u begin\n", id);
    kern_return_t kr = ml_processor_register(&info, &machProcessor, &ipi_handler, &pmi);
    startupContext("native-register-return", id, true);
    if (kr != KERN_SUCCESS || pmi)
        panic("B2L CPU: registration failed (%d), PMI=%p", kr, pmi);
    b2l_early_trace("B2L SMP: register CPU%u returned\n", id);
    __atomic_add_fetch(&registered_cpus, 1, __ATOMIC_ACQ_REL);
    startupContext("publish-begin", id, true);
    registerService();
    startupContext("publish-return", id, true);
}

void B2LCPU::initCPU(bool boot)
{
    unsigned id = getCPUNumber();
    if (id >= MAX_CPUS || (unsigned)cpu_number() != id || boot == startedBefore)
        panic("B2L CPU: unsupported resume or wrong startup CPU");
    uint64_t raw=__builtin_arm_rsr64("MPIDR_EL1"),midr=__builtin_arm_rsr64("MIDR_EL1");
    if(b2l_cpu_from_identity(raw,midr)!=(int)id || !b2l_cpu_midr_matches(id,midr))
        panic("B2L CPU: identity mismatch CPU%u MPIDR=0x%llx MIDR=0x%llx",id,raw,midr);
    if (!boot) {
        coresTell(id, false, true);
        ml_broadcast_cpu_event(CPU_BOOTED, id);
        b2l_send_self_ipi();
        setCPUState(kIOCPUStateRunning);
        __atomic_store_n(&cpuInitialized, 1, __ATOMIC_RELEASE);
        __atomic_fetch_and(&cores_gone, ~(1u << id), __ATOMIC_ACQ_REL);
        return;
    }
    startedBefore = true;
    startupContext("initCPU-enter", id, false);
    ml_broadcast_cpu_event(CPU_BOOTED, id);
    /* Secondary init runs at splsched with IRQs masked. Queue self-SGI
     * and return; waiting here would deadlock before secondary_cpu_main. */
    b2l_send_self_ipi();
    setCPUState(kIOCPUStateRunning);
    __atomic_store_n(&cpuInitialized, 1, __ATOMIC_RELEASE);
    startupContext("initCPU-return", id, false);
    b2l_early_trace("B2L CPU: cpu=%u entered initCPU, MPIDR=0x%llx\n", id,
        __builtin_arm_rsr64("MPIDR_EL1") & 0xffffULL);
}

kern_return_t B2LCPU::startCPU(vm_offset_t start, vm_offset_t arg)
{
    if (start || arg || getCPUNumber() == 0 || getCPUNumber() >= MAX_CPUS ||
        __atomic_load_n(&cpuInitialized, __ATOMIC_ACQUIRE))
        panic("B2L CPU: unsupported CPU_ON request");
    vm_offset_t entry = ml_static_vtop((vm_offset_t)&b2l_secondary_entry);
    if (!entry || (entry & 3)) panic("B2L CPU: invalid secondary entry");
    /* Secondaries start with caches off. Publish every reset input explicitly to
     * PoC rather than relying on a coherent-IO flush wrapper being active. */
    unsigned target = getCPUNumber();
    if (startedBefore) return startAgain(target, entry);
    if (!b2l_prepare_cpu_start(target))
        panic("B2L CPU: secondary reset data incomplete");
    if (!secondary_page || !b2l_secondary_template(secondary_page) ||
        (secondary_page[B2L_SECONDARY_TARGET_WORD] && secondary_page[B2L_SECONDARY_TARGET_WORD]!=entry))
        panic("B2L SMP: secondary trampoline changed");
    secondary_page[B2L_SECONDARY_TARGET_WORD]=entry;
    secondary_page[B2L_SECONDARY_STAGE_WORD]=0;
    for(unsigned i=0;i<3;++i)secondary_page[B2L_SECONDARY_IDENTITY_WORD+i]=0;
    __asm__ volatile("dsb sy":::"memory");
    if (secondary_page[B2L_SECONDARY_TARGET_WORD]!=entry)
        panic("B2L SMP: low entry target readback failed");
    b2l_early_trace("B2L SMP: CPU_ON begin target=%u firmware=0x%x entry=0x%llx destination=0x%llx\n",
        target,(unsigned)b2l_cpu_firmware_id(target),secondary_pa,(uint64_t)entry);
    startupContext("CPU_ON-enter", target, false);
    int32_t result = b2l_cpu_on((uint64_t)b2l_cpu_firmware_id(target), secondary_pa, 0);
    startupContext("CPU_ON-return", target, false);
    b2l_early_trace("B2L SMP: CPU_ON result=%d low-stage=%llu secondary-stage=%llu\n",
        result,secondary_page[B2L_SECONDARY_STAGE_WORD],b2l_smp_progress(target));
    /* XNU discards the startCPU return. Fail explicitly on real EL3 errors. */
    if (result != 0) panic("B2L CPU: CPU%u CPU_ON failed (%d)", target, result);
    return KERN_SUCCESS;
}

/* One that XNU put down: the low entry stays as the first start left it, and nothing is said (this runs in the dark, often).
 * XNU counts it gone a moment before the monitor has it: waited for, a little. One whose power does not go only waits inside
 * the monitor, and comes back all the same. */
kern_return_t B2LCPU::startAgain(unsigned target, vm_offset_t entry)
{
    uint64_t deadline;
    nanoseconds_to_deadline(2 * NSEC_PER_MSEC, &deadline);
    while (b2l_core_has_power(&cores_io, target)) {
        if (mach_absolute_time() > deadline) {
            __atomic_fetch_or(&cores_kept_power, 1u << target, __ATOMIC_RELAXED);
            break;
        }
        IODelay(10);
    }
    if (secondary_page[B2L_SECONDARY_TARGET_WORD] != entry || !b2l_prepare_cpu_start(target))
        panic("B2L CPU: CPU%u cannot start again", target);
    int32_t result;
    nanoseconds_to_deadline(100 * NSEC_PER_MSEC, &deadline);
    /* -4 and -5: the monitor still has it on, or on its way */
    while ((result = b2l_cpu_on((uint64_t)b2l_cpu_firmware_id(target), secondary_pa, 0)) == -4 || result == -5) {
        if (mach_absolute_time() > deadline) break;
        IODelay(100);
    }
    if (result != 0) panic("B2L CPU: CPU%u does not start again (%d)", target, result);
    return KERN_SUCCESS;
}

void B2LCPU::signalCPU(IOCPU *target)
{
    if (!target || target->getCPUNumber() >= MAX_CPUS)
        panic("B2L CPU: invalid IPI target");
    b2l_send_ipi(target->getCPUNumber());
}

void B2LCPU::waitForStartup(unsigned id)
{
    B2LCPU *c=__atomic_load_n(&b2l_cpus[id],__ATOMIC_ACQUIRE);
    uint64_t deadline,lastStage=UINT64_MAX,lastLow=UINT64_MAX,lastLog=0;
    nanoseconds_to_deadline(5*NSEC_PER_SEC,&deadline);
    for(;;){
        uint64_t low=secondary_page[B2L_SECONDARY_STAGE_WORD];
        uint64_t stage=b2l_smp_progress(id),now=mach_absolute_time();
        unsigned initialized=__atomic_load_n(&c->cpuInitialized,__ATOMIC_ACQUIRE);
        bool ipi=b2l_cpu_ipi_ready(id);
        uint64_t timer=b2l_cpu_irq_count(id,TRUE);
        if(stage!=lastStage || low!=lastLow || !lastLog || now-lastLog>=gPEClockFrequencyInfo.timebase_frequency_hz){
            b2l_early_trace("B2L SMP WAIT: cpu=%u low=%llu secondary=%llu EL=%llu MPIDR=0x%llx MIDR=0x%llx init=%u ipi=%u timer=%llu\n",
                id,low,stage,secondary_page[B2L_SECONDARY_IDENTITY_WORD]>>2,
                secondary_page[B2L_SECONDARY_IDENTITY_WORD+1],secondary_page[B2L_SECONDARY_IDENTITY_WORD+2],
                initialized,(unsigned)ipi,timer);
            lastStage=stage;lastLow=low;lastLog=now;
        }
        if(b2l_smp_rejected())panic("B2L SMP: CPU%u rejected affinity before next CPU_ON",id);
        /* Idle CPUs need not have an armed timer yet. Timer proof runs
         * below while the coordinator is explicitly bound to each CPU. */
        if(initialized && ipi)break;
        if(now>deadline)panic("B2L SMP: CPU%u incomplete low=%llu secondary=%llu init=%u ipi=%u timer=%llu\n"
            "B2L LOW: EL=%llu MPIDR=0x%llx MIDR=0x%llx target=0x%llx before next CPU_ON",
            id,low,stage,initialized,(unsigned)ipi,timer,
            secondary_page[B2L_SECONDARY_IDENTITY_WORD]>>2,
            secondary_page[B2L_SECONDARY_IDENTITY_WORD+1],
            secondary_page[B2L_SECONDARY_IDENTITY_WORD+2],
            secondary_page[B2L_SECONDARY_TARGET_WORD]);
        IOSleep(1);
    }
    b2l_early_trace("B2L SMP: CPU%u startup acknowledged before next CPU_ON\n",id);
}

void B2LCPU::finishStartup(void *, wait_result_t)
{
    if (cpu_number() != 0 || __atomic_load_n(&providers_ready, __ATOMIC_ACQUIRE) != MAX_CPUS)
        panic("B2L SMP: coordinator before complete CPU provider topology");
    /* Announce known topology, without claiming any secondary is online. */
    ml_set_max_cpus(MAX_CPUS);
    prepareSecondaryPage();
    for (unsigned id = 0; id < MAX_CPUS; ++id) {
        B2LCPU *c = __atomic_load_n(&b2l_cpus[id], __ATOMIC_ACQUIRE);
        if (!c) panic("B2L SMP: missing provider %u", id);
        c->registerProcessor();
        /* Do not overwrite the shared low-entry diagnostic or start the next
         * M4 until this core has reached C and serviced its self-SGI. */
        if(id)waitForStartup(id);
    }
    uint64_t deadline, last_stage[MAX_CPUS];
    for (unsigned i = 0; i < MAX_CPUS; ++i) last_stage[i] = UINT64_MAX;
    nanoseconds_to_deadline(20 * NSEC_PER_SEC, &deadline);
    for (;;) {
        if (b2l_smp_rejected()) panic("B2L SMP: unexpected secondary affinity rejected before CPU-data lookup");
        for (unsigned i = 1; i < MAX_CPUS; ++i) {
            uint64_t stage = b2l_smp_progress(i);
            if (stage != last_stage[i]) {
                b2l_early_trace("B2L SMP: CPU%u secondary-stage=%llu\n", i, stage);
                last_stage[i] = stage;
            }
        }
        bool ready = __atomic_load_n(&registered_cpus, __ATOMIC_ACQUIRE) == MAX_CPUS;
        for (unsigned i = 0; ready && i < MAX_CPUS; ++i) {
            B2LCPU *c = __atomic_load_n(&b2l_cpus[i], __ATOMIC_ACQUIRE);
            ready = c && __atomic_load_n(&c->cpuInitialized, __ATOMIC_ACQUIRE) &&
                b2l_cpu_ipi_ready(i);
        }
        if (ready) break;
        if (mach_absolute_time() > deadline)
            panic("B2L CPU: CPU registration/reset/MMU/timer/SGI startup timed out");
        IOSleep(1);
    }
    /* Real timers on every CPU, plus CPU0 -> each secondary and each -> CPU0.
     * Only one xcall is outstanding; reset its acknowledgement before send. */
    for (unsigned sender = 0; sender < MAX_CPUS; ++sender) {
        processor_t previous = b2l_bind_cpu(b2l_cpus[sender]->machProcessor);
        thread_block(THREAD_CONTINUE_NULL);
        if ((unsigned)cpu_number() != sender) panic("B2L CPU: IPI proof thread not bound");
        IOSleep(20);
        nanoseconds_to_deadline(NSEC_PER_SEC, &deadline);
        while (!b2l_cpu_irq_count(sender, TRUE)) {
            if (mach_absolute_time() > deadline) panic("B2L CPU: per-CPU timer proof timeout");
            IOSleep(1);
        }
        unsigned first = sender ? 0 : 1, end = sender ? 1 : MAX_CPUS;
        for (unsigned target = first; target < end; ++target) {
            __atomic_store_n(&xcall_observed[target], 0, __ATOMIC_RELEASE);
            kern_return_t kr = cpu_xcall((int)target, (broadcastFunc)xcall_proof,
                (void *)(uintptr_t)(target + 1));
            if (kr != KERN_SUCCESS) panic("B2L CPU: remote xcall rejected (%d)", kr);
            nanoseconds_to_deadline(NSEC_PER_SEC, &deadline);
            while (!__atomic_load_n(&xcall_observed[target], __ATOMIC_ACQUIRE)) {
                if (mach_absolute_time() > deadline) panic("B2L CPU: remote xcall timeout");
                IOSleep(1);
            }
        }
        b2l_early_trace("B2L SMP: CPU%u timer and remote xcall verified\n", sender);
        b2l_bind_cpu(previous);
    }
    ml_cpu_init_completed();
    b2l_cpus[0]->cpusRunning();
    IOService::publishResource(gIOAllCPUInitializedKey, kOSBooleanTrue);
    b2l_early_trace("B2L CPU: 8/8 CPUs initialized, per-CPU timer and bidirectional SGI1 verified\n");
    IOLog("B2L CPU: 8/8 CPUs initialized, per-CPU timer and bidirectional SGI1 verified\n");
    thread_terminate(current_thread());
}

void B2LCPU::free(void) { OSSafeReleaseNULL(cpuName); IOCPU::free(); }
/* On the processor that goes, on its interrupt stack with interrupts off, the scheduler done with it: no log, no lock that
 * another one could hold. The monitor writes this processor's caches out itself. */
void B2LCPU::quiesceCPU(void)
{
    const unsigned id = getCPUNumber();
    if (id < B2L_CORES_FIRST || id >= MAX_CPUS || (unsigned)cpu_number() != id || !cores_pmu || !cores_groups)
        panic("B2L CPU: suspend is not implemented");
    __asm__ volatile("msr CNTV_CTL_EL0, xzr\n\tisb");
    ml_broadcast_cpu_event(CPU_DOWN, id);
    setCPUState(kIOCPUStateUninitalized);
    __atomic_store_n(&cpuInitialized, 0, __ATOMIC_RELEASE);
    coresTell(id, true, true);
    __atomic_fetch_or(&cores_gone, 1u << id, __ATOMIC_ACQ_REL);
    b2l_cpu_sleep_path();                       /* whoever waits for this one to be gone goes on */
    const int32_t result = b2l_cpu_off(cores_ask[id]);
    panic("B2L CPU: the monitor does not take CPU%u's power (%d)", id, result);
}
void B2LCPU::haltCPU(void) { panic("B2L CPU: halt is not implemented"); }
const OSSymbol *B2LCPU::getCPUName(void) { return cpuName; }
#endif
