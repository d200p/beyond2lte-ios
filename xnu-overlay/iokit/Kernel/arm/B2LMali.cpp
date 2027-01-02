/* SPDX-License-Identifier: BSD-2-Clause
 * First stage of the Mali-G76 driver: prove from XNU that the GPU answers and
 * renders in its own address space. About 30 s after boot one thread reads the
 * power domain, identifies the GPU, resets it, powers its cores, clears a
 * 1440x2904 buffer with a fragment job, then draws a textured layer, a solid
 * rectangle and a translucent layer through tiler and fragment jobs, checks
 * every pixel, and powers the cores down again. Nothing else uses the GPU yet.
 *
 * The bootloader leaves the G3D domain on (the stock kernel logs it on at
 * probe). This stage only reads the PMU and stops if the domain is off: no
 * PMU, clock, voltage or secure-monitor request is made. The GPU therefore
 * runs at whatever clock the boot chain left, which is measured and logged.
 * Interrupts stay masked and every wait is bounded. Boot argument b2l_gpu=0
 * skips the test.
 *
 * After the test the service stays up for one user client, backboardd's
 * translation layer. The client's first request powers the GPU and builds its
 * address space; closing powers it down. Buffers are cached kernel memory the
 * client maps; surfaces and client memory are mapped on demand into fixed
 * 32 MiB slots, oldest out first, and stay held while mapped. Before a job the
 * CPU cleans the pass, every source whose seed moved, and the target. Jobs are
 * polled. The cores power down 50 ms after the last job.
 *
 * ACPM sets the GPU clock: the sustained level while jobs run, the boot level
 * once idle, and the boot level again if the GPU sensor reaches its limit. ACPM
 * picks the voltage. Without a working sensor the target is lower still.
 */
#include <IOKit/IOService.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOUserClient.h>
#include <IOKit/IOKitKeys.h>
#include <kern/clock.h>
#include <kern/sched_prim.h>
#include <kern/thread.h>
#include <kern/thread_call.h>
#include <machine/machine_routines.h>
#include <pexpert/pexpert.h>
#include <arm64/b2l_diag.h>
#include "b2l_mali_core.h"
#include "b2l_mali_irq.h"
#include "b2l_heap_rest.h"
#include "b2l_gpu_ease.h"
#include "b2l_mali_ask.h"
#include "b2l_mali_draw.h"
#include "b2l_pixel_shift.h"
#include "b2l_mali_uapi.h"
#include "b2l_ahead.h"
#include "b2l_first.h"
#include "b2l_early.h"
#include "b2l_acpm.h"
#include "b2l_power_meter.h"
#include "b2l_touch_power.h"
#include "b2l_gpu_power.h"
#include "b2l_guard.h"
#include "b2l_cores.h"
#include "b2l_rtc.h"
#include "../../../bsd/dev/ssp/b2l_hub_supply.h"
#include "B2LSurface.h"
extern "C" void thread_set_thread_name(thread_t, const char *);
/* a service nobody waits for: on the small cores, unless they are full (osfmk/arm64/b2l_acpm_dvfs.c; b2l_light=0) */
extern "C" void b2l_light_thread(thread_t);

extern "C" void b2l_cores_want(bool less);            /* B2LCPU.cpp; nothing before its trial */
extern "C" bool b2l_cores_big_away(void);             /* the same: their block has no power */
extern "C" void b2l_bus_rests(void);
extern "C" unsigned b2l_cpu_load_each(uint64_t *busy, uint64_t *idle, unsigned slots);

/*
 * The boot chain's rates and the sustained ones. The targets are entries in the
 * device tree's tables that ask nothing of the memory clock, and big stops at the
 * rate Android boots with, the highest allowed without the overcurrent driver.
 */
/*
 * S10: standby_khz while the display is off and the load is low. Boot 31 (a
 * night in standby) drew 410-620 mA with about 2 s of CPU work per 30 s: the
 * clusters sat at their boot rates, and every burst of a daemon boosted them.
 * These are entries of the validated FVMAP tables of earlier boots (A55 130..
 * 2106, A75 377..2400, M4 520..3016 MHz).
 *
 * 2026-11-16: lower still (were 650, 650, 728 MHz). Boot 53's table: A55 130
 * 182 247 351 442 546 650..., A75 377 507 650..., M4 520 624 728... The middle
 * and big clusters go to their lowest entries; the little one, which carries
 * the daemons' standby work, to 442. Load still lifts all three to their boot
 * rates while the display is off.
 */
static const struct {
	const char *name;
	uint32_t domain, boot_khz, boost_khz, standby_khz, top_khz;     /* top: round 175, b2l_acpm_raised */
	uint32_t cpus;                  /* by XNU's numbers */
	bool touch;                     /* up at a touch: the two that run what is on the screen */
} b2l_cpu_clusters[] = {
	{ "cl0", B2L_DVFS_CPUCL0, 1053000, 1586000, 442000, 1950000, 0x0f, false },
	{ "cl1", B2L_DVFS_CPUCL1, 1222000, 2002000, 377000, 2314000, 0x30, true },
	{ "cl2", B2L_DVFS_CPUCL2, 1378000, 2080000, 520000, 0, 0xc0, true },
};
extern "C" int b2l_fb_display_is_off(void);
extern "C" uint32_t b2l_report_apart(uint32_t seconds);         /* osfmk/arm64/b2l_persistent_log.c: rarer in a long dark */
extern "C" vm_offset_t ml_io_map(vm_offset_t, vm_size_t);
/* Round 148, for the Wi-Fi radio's sleep (b2l_wifi_doze.h): something was drawn for another display, a car's, in the last
 * five minutes. A still picture there draws nothing, and its next touch must not wait for the network's beacon. */
extern "C" int b2l_dark_drew_lately(void);
static uint64_t gB2LDarkDrewAt;
static uint64_t gB2LDarkScreenNS;               /* in the dark: the last chain that was not a widget's (b2l_dark_widgets.h) */
int
b2l_dark_drew_lately(void)
{
	const uint64_t at = __atomic_load_n(&gB2LDarkDrewAt, __ATOMIC_RELAXED);
	uint64_t ns = 0;

	if (at == 0) {
		return 0;
	}
	absolutetime_to_nanoseconds(mach_absolute_time() - at, &ns);
	return ns < 300ull * NSEC_PER_SEC;
}
#define B2L_CPU_CLUSTERS (sizeof(b2l_cpu_clusters) / sizeof(b2l_cpu_clusters[0]))
/* The big cluster under load, fastest first; the last is its boot rate. */
static const uint32_t b2l_big_steps[] = { 2080000, 1820000, 1560000, 1378000 };
#define B2L_BIG_STEPS (sizeof(b2l_big_steps) / sizeof(b2l_big_steps[0]))
/*
 * Round 171: Low Power Mode, told by SpringBoard (bsd/dev/b2l_home_screen.c). On the phone iOS believes it is on, the governor's budget
 * falls to 2 W; here, with the display on, the two larger kinds of cores stay at the boot chain's clocks under any load, the small ones
 * do what they did, and the GPU stops at 572 MHz. Not while something is drawn for a car's screen.
 */
#define B2L_GPU_SAVING_KHZ     572000
extern "C" void b2l_low_power_set(int on);
extern "C" int b2l_low_power(void);
extern "C" int b2l_battery_weak(void);                  /* B2LBattery.cpp: 1 under 15 %, 2 about to give way */
extern "C" bool b2l_battery_temperature_centi(int *centi);
#define B2L_GPU_WEAK_KHZ       433000                  /* round 175: with a cell about to give way */
static int gB2LLowPower;
int
b2l_low_power(void)
{
	return __atomic_load_n(&gB2LLowPower, __ATOMIC_RELAXED);
}
void
b2l_low_power_set(int on)
{
	if (__atomic_exchange_n(&gB2LLowPower, on, __ATOMIC_RELAXED) != on) {
		b2l_diag_record("B2L POWER: Low Power Mode %s\n", on ? "on: lower clocks at most" : "off");
	}
}

extern "C" void flush_dcache64(addr64_t addr, unsigned count, int phys);
#define B2L_BO_CPU_PAGE        16384ull        /* user processes' page size: BOs come in whole ones */
#define B2L_JOBS_TOLD          5000            /* a line on the jobs, the interrupt and the chains each so many */
#define B2L_ACPM_CHANNEL_PMIC  2               /* DT s2mps19mfd acpm-ipc-channel */
#define B2L_PMIC_TYPE_RTC      2               /* s2mps19_core.c I2C_ADDR_RTC */
#define B2L_PMIC_TYPE_PM       1               /* the supplies' registers */
#include "b2l_idle_chips.h"
#include "b2l_card_power.h"
#define B2L_PMIC_L18CTRL       0x57            /* LDO18M: enable [7:6], 0.7 V + 12.5 mV a step [5:0] */
#define B2L_PMIC_L18_1V2       40
#define B2L_PMIC_L22CTRL       0x5b            /* LDO22M: enable [7:6], 0.7 V + 25 mV a step [5:0] */
#define B2L_PMIC_L22_1V8       44
#define B2L_PMIC_FUNC_READ     0               /* acpm_mfd.h FUNC_* */
#define B2L_PMIC_FUNC_WRITE    1
#define B2L_PMIC_FUNC_UPDATE   2
#define B2L_PMIC_RTC_WTSR_SMPL 0x01            /* rtc-s2mp.h */
#define B2L_PMIC_RTC_CAPSEL    0x03
#define B2L_PMIC_WTSR_SMPL_EN  0xc0            /* WTSR_EN bit 6, SMPL_EN bit 7 */
#define B2L_PMIC_SUB_SMPL_EN   0x08            /* SUB_SMPL_EN bit 3 */
extern "C" int proc_selfpid(void);
extern "C" int get_preemption_level(void);
extern "C" ppnum_t pmap_find_phys(pmap_t map, addr64_t va);
extern "C" pmap_t get_task_pmap(task_t task);
extern "C" void b2l_task_graphics_memory(task_t task);          /* patches/0091 */

#define B2L_GPU_PMU_PAGE       0x15862000ull
#define B2L_GPU_PMU_EMBEDDED   0x104           /* EMBEDDED_G3D_STATUS */
#define B2L_GPU_PMU_G3D        0x384           /* G3D_STATUS */
#define B2L_GPU_REGS           0x18500000ull
#define B2L_GPU_REGS_BYTES     0x5000
/*
 * Round 125: 2 s, it was 30. Build 0124 put the first touch of the GPU half a
 * minute into the boot, when nobody knew whether reading GPU_ID would stall the
 * bus and the log had to be on disk first. Since then the screen is drawn by the
 * GPU: backboardd was up at second 27 of boot 124 and waited until second 61 for
 * this thread (30 s here, 12 s of log drains in the runtime's start), and the
 * CPU and memory clocks, raised by the thread that ACPM's start creates, stayed
 * at the boot chain's rates (1053, 1222 and 1378 MHz) for that first minute, the
 * busiest of the boot. Two seconds are past the root's mount and the check of
 * the eight CPUs, and well before backboardd.
 */
#define B2L_GPU_START_DELAY_MS 2000
/*
 * Round 125: only before the first read of the GPU and in what runs on its own
 * thread (busyDump, memoryClock). Until boot 124 the runtime's start also waited
 * this long after each of eight groups of ACPM lines, and the first job once
 * more: "runtime started in 12108 ms", every boot since boot 91, with the lock
 * taken and every client of the GPU waiting behind it. ACPM has answered at
 * each of those boots; its lines are in the kept log the console replays.
 */
#define B2L_GPU_LOG_DRAIN_MS   1500            /* the persistent log drains each second */
#define B2L_GPU_BOOT_KHZ       156000          /* what the boot chain leaves */
#define B2L_GPU_WIDTH          1440
#define B2L_GPU_HEIGHT         2904
#define B2L_GPU_STRIDE         (B2L_GPU_WIDTH * 4)
#define B2L_GPU_RT_BYTES       (B2L_GPU_STRIDE * B2L_GPU_HEIGHT)
#define B2L_GPU_PT_TABLES      32
#define B2L_GPU_DRAWS          3
#define B2L_GPU_PASS_BYTES     ((B2L_MALI_PASS_BYTES(B2L_GPU_DRAWS) + 4095) & ~4095u)
#define B2L_GPU_MEM_BYTES      ((B2L_GPU_PT_TABLES + 1) * 4096 + B2L_GPU_PASS_BYTES + 4096)
#define B2L_GPU_PASS_OFFSET    ((B2L_GPU_PT_TABLES + 1) * 4096)
#define B2L_GPU_CODE_OFFSET    (B2L_GPU_PASS_OFFSET + B2L_GPU_PASS_BYTES)
#define B2L_GPU_HEAP_BYTES     (16u << 20)
#define B2L_GPU_TEX_SIZE       256
#define B2L_GPU_TEX_BYTES      (B2L_GPU_TEX_SIZE * B2L_GPU_TEX_SIZE * 4)
#define B2L_GPU_JOB_VA         0x10000000ull
#define B2L_GPU_RT_VA          0x20000000ull
#define B2L_GPU_PASS_VA        0x30000000ull
#define B2L_GPU_CODE_VA        0x30800000ull
#define B2L_GPU_TEX_VA         0x31000000ull
#define B2L_GPU_HEAP_VA        0x40000000ull
/* Shaders within the code page. */
#define B2L_GPU_CODE_TEXTURED  0x000
#define B2L_GPU_CODE_SOLID     0x100
#define B2L_GPU_CODE_MODULATED 0x200
#define B2L_GPU_RUNS           4
#define B2L_GPU_COLOUR         0xff2040c0u
#define B2L_GPU_SENTINEL       0x5aa55aa5u
#define B2L_GPU_ADDRESS_MASK   0x0000fffffffff000ull
/* Target is BGRA memory, as IOSurfaces: 0xAARRGGBB. */
#define B2L_GPU_PASS_CLEAR     0xff00ff00u     /* tile order: opaque green */
#define B2L_GPU_MEM_GREEN      0xff00ff00u
#define B2L_GPU_MEM_RED        0xffff0000u
#define B2L_GPU_MEM_HALF_WHITE 0xff80ff80u     /* 0.5 white over green */

/* Round 116 (boot 115): up to 3072 tables (12 MiB, about 6 GiB of 4 KiB
 * mappings) for the BO range's second window; 2048, then 1024 when that much
 * contiguous memory is not there (runtimeBegin). */
#define B2L_RT_TABLES          3072
#define B2L_RT_TABLES_LEAST    1024
#define B2L_RT_HEAP_BYTES      (4u << 20)      /* round 174 (32): for one quad, the picture's way onto the panel; Mesa's heaps are objects */
#define B2L_RT_HEAP_VA         0x40000000ull
#define B2L_RT_BUFFER_VA       0x80000000ull
#define B2L_RT_BUFFER_STEP     0x04000000ull   /* 64 MiB per buffer */
#define B2L_RT_BUFFER_MAX      (32u << 20)
#define B2L_RT_SURFACE_VA      0x100000000ull
#define B2L_RT_SLOT_LOG2       25              /* 32 MiB */
#define B2L_RT_SLOTS           128
#define B2L_RT_MAPPED_LIMIT    (256ull << 20)
#define B2L_RT_JOB_TIMEOUT_US  1000000
/* Boot 57: Core Animation's frames came 100-300 ms apart while in use, so with
 * 50 ms the cores went off and on (power-up and whole TLB flush) nearly every
 * frame; 500 ms keeps them on while the phone is in use.
 * Round 171: they come 17 ms apart since, or not at all, and a phone somebody reads on had the GPU on 26 to 99 % of the time for
 * 1 to 3 % of work, some 100 mW, and the memory's clock up with it. Power comes back in 0.3 ms. The stock kernel waits 50 ms. */
#define B2L_RT_IDLE_MS         60
#define B2L_GPU_CAR_REST_MS    3       /* round 177: between a car's pictures, never between the chains of one */
/* Boot 97: job chains queued at most when b2l_gpu_async is on. */
#define B2L_JOB_QUEUE          256
#define B2L_MALI_VA_LOG2       48              /* the whole GPU address space, for a full TLB flush */
#define B2L_MALI_LOCK_MIN_LOG2 15              /* the smallest region AS LOCK takes */
#define B2L_RT_BO_VA           0xa0000000ull   /* buffer objects: after the draw client's buffers, */
#define B2L_RT_BO_END          0x100000000ull  /* under 4 GiB like Linux panfrost's range */
/*
 * Round 116 (boot 115): after Safari and a video, backboardd held 813-860 MB
 * in 2300 objects, 223 MB of surfaces were imported, and the 1.5 GiB above
 * had no hole for a 7 MB texture: more than 8800 creates were refused and the
 * animations drew with textures missing (the app's picture in tiles, the home
 * screen zoomed out). A second window after the surfaces' slots takes data
 * objects and imports when the first has no room; code and heap objects stay
 * in the first (a blend shader shares its fragment shader's upper 32 bits, and
 * the tiler heap was only ever tried there). The MMU takes 48-bit addresses
 * (B2L_MALI_AS_TRANSCFG) and the surfaces already live above 4 GiB.
 */
#define B2L_RT_BO_HIGH_VA      0x200000000ull  /* B2L_RT_SURFACE_VA + B2L_RT_SLOTS << B2L_RT_SLOT_LOG2 */
#define B2L_RT_BO_HIGH_END     0x300000000ull  /* 4 GiB (2 until round 121) */
#define B2L_RT_BO_LOW_PAGES    ((B2L_RT_BO_END - B2L_RT_BO_VA) >> 12)
#define B2L_RT_BO_PAGES        (B2L_RT_BO_LOW_PAGES + ((B2L_RT_BO_HIGH_END - B2L_RT_BO_HIGH_VA) >> 12))
/*
 * Resident bytes of all buffer objects (boot 90: 768 MiB ran out under Metal;
 * boot 115: 946 of 1024 MiB used). Boot 120, iOS 27.2.1: backboardd alone held
 * 1466 MB in 3704 objects after 30 minutes and every create was refused. That
 * is how iOS 27 works, not something never let go: its Core Animation keeps
 * flattened layers up to 50 MB for each GB of memory (FlattenManager: 400 MB
 * here) on top of what iOS 26 kept. An 8 GB iPhone has room for it and so has
 * this phone, hence 2.5 GiB.
 *
 * Objects up to B2L_RT_BO_SMALL may go B2L_RT_BO_RESERVE past the limit: they
 * are Mesa's own (batch pools, descriptors). A texture refused is a texture
 * Core Animation does without; a pool refused was a NULL pointer in Mesa and
 * the end of backboardd (boot 120).
 */
#define B2L_RT_BO_LIMIT        (2560ull << 20)
#define B2L_RT_BO_RESERVE      (256ull << 20)
#define B2L_RT_BO_SMALL        (256ull << 10)
#define B2L_RT_BO_CODE_PAGES   4096            /* executable objects stay inside 16 MiB */
/*
 * Round 125 (boot 124): what an object is, for where it goes (boReserve), and
 * the most one object may be. Weather ended at every start: it was the eighth
 * client, and Panfrost's screen was not made. Every client asks for a tiler
 * heap of 128 MiB of addresses at its start, heaps and code have only the first
 * window (1.5 GiB for all the processes together), and data objects took the
 * first window first: with Maps open there was no 128 MiB hole left. Now data
 * objects larger than B2L_RT_BO_SMALL go to the second window first, which
 * leaves the first to code, heaps and Mesa's small pools, and a heap that finds
 * no hole in the first goes to the second rather than be refused.
 *
 * B2L_RT_BO_ONE: the Kaleidoscope wallpaper's extension asked for 1472 MiB in
 * one object at every picture. Whichever of its two processes came first got
 * it, 1.6 GiB stayed wired until it ended, and the others were refused what
 * they asked. A 16384 x 8192 texture of four bytes a pixel is 512 MiB.
 */
#define B2L_RT_BO_KIND_CODE    0
#define B2L_RT_BO_KIND_HEAP    1
#define B2L_RT_BO_KIND_DATA    2
#define B2L_RT_BO_ONE          (768ull << 20)
static_assert(B2L_RT_BO_HIGH_VA >= B2L_RT_SURFACE_VA + ((uint64_t)B2L_RT_SLOTS << B2L_RT_SLOT_LOG2),
    "the second BO window must not overlap the surfaces' slots");
static_assert(B2L_RT_BO_LOW_PAGES % B2L_RT_BO_CODE_PAGES == 0 && (B2L_RT_BO_HIGH_VA & 0x1fffff) == 0,
    "both BO windows keep the 2 MiB and 16 MiB alignments of their page numbers");

/* A page number of the BO range and its GPU address: the first window, then the second. */
static inline uint64_t
b2l_bo_page_va(uint64_t page)
{
	return page < B2L_RT_BO_LOW_PAGES ? B2L_RT_BO_VA + (page << 12) :
	       B2L_RT_BO_HIGH_VA + ((page - B2L_RT_BO_LOW_PAGES) << 12);
}

static inline uint64_t
b2l_bo_va_page(uint64_t va)
{
	return va < B2L_RT_BO_END ? (va - B2L_RT_BO_VA) >> 12 :
	       B2L_RT_BO_LOW_PAGES + ((va - B2L_RT_BO_HIGH_VA) >> 12);
}
#define B2L_GPU_BOOST_KHZ      433000          /* the stock tree's sustainable level */
#define B2L_GPU_UNGUARDED_KHZ  325000          /* the most without a temperature */
#define B2L_GPU_MAX_KHZ        702000
#define B2L_GPU_HOT_C          85              /* a step of b2lGpuHeat[] down at each look from here on */
#define B2L_GPU_COOL_C         80              /* and one up */
#define B2L_GPU_MOST_C         90              /* the boot chain's clock at once */
#define B2L_GPU_TEMP_HOT_NS    500000000ull    /* a look while it is hot or held */
/* What it may do at each step; 0: whatever is asked for; after them the boot chain's clock. Stock's steps, those its table has. */
static const uint32_t b2lGpuHeat[] = { 0, 650000, 572000, 433000, 325000 };
#define B2L_GPU_HEAT_LAST      ((unsigned)(sizeof(b2lGpuHeat) / sizeof(b2lGpuHeat[0])))
/* S10 port: 80 (fork: 76). Boot 17 reached 80 C and spent its busiest windows
 * at 1820 MHz; B2L_CPU_ALL_HOT_C still sends every cluster to boot rates. */
#define B2L_CPU_BIG_FIRST_C    80              /* the big sensor: that cluster steps down from here */
#define B2L_CPU_BIG_PER_C      4               /* and one more step for each of these */
#define B2L_MIF_KHZ            2093000         /* Android's boot memory clock; 0 leaves it */
/*
 * Round 141: the clock of the interconnect between the processors and the memory.
 * Nobody here ever asked for one. Android's device tree starts it at 534 MHz, its
 * highest (the others: 100, 200, 267, 400); 0 leaves what the boot chain left.
 */
#define B2L_INT_KHZ            534000
/*
 * Round 148: with the display off this one comes down too, and the display's own, which nobody ever asked for either:
 * Android has them at 200 and 134 MHz then, up again for whoever works. Its storage and its USB ask for 400 while they are
 * at work, and nothing here knows when they are: 400. 0 leaves a clock where it is.
 */
#define B2L_INT_STANDBY_KHZ    400000
/* Round 149: and to 200 as stock, once the dark's measures come to it (b2l_dark.h). The storage's 400 was asked for at a time
 * when it wrote all the time (docs/apfs-data-volume.md); what it still does then works at any of the table's rates. */
#define B2L_INT_REST_KHZ       200000
/*
 * Round 171: it was 640 MHz, the highest there is, whenever the display was on. One picture of 1440x3040 sixty times a second needs
 * 151.7 by the stock kernel's own sum, which gives it 200, the next of 134, 200, 333, 534 and 640. Here 333 while pictures move and
 * 200 while the same one stands; and should the link to the panel ever say that it was not fed in time, 640 until the restart.
 */
#define B2L_DISP_KHZ           333000
#define B2L_DISP_STILL_KHZ     200000
#define B2L_DISP_MOST_KHZ      640000
#define B2L_DISP_GRACE         10              /* looks after a wake: what is said until then is of before */
#define B2L_DISP_STANDBY_KHZ   134000
#define B2L_MIF_STANDBY_KHZ    421000          /* display off: the MIF table's lowest (421..2093 MHz; was 546) */
/* S10: on again (build 41). Builds 36-40 kept the memory clock up while the
 * panel slept and the stripes stayed: they were S-Boot's self mask losing its
 * SRAM in panel sleep (see B2LFramebuffer.cpp), not this switch. The clock
 * changes only while the panel sleeps; b2l_mif_standby=0 keeps it up. */
#define B2L_MIF_STANDBY_DEFAULT 1
/*
 * Round 151: and with the display on, while the picture on it does not change and nobody works. The controller fetches
 * nothing then (B2LFramebuffer.cpp, stillLook), so the clock changes with nobody reading; it is back before the GPU's first
 * job (coresUp), and with a finger or a load, which the clusters' thread sees. 676 MHz: the first step of stock's table for
 * a memory at work. b2l_mif_still is in kHz; 0 leaves it up.
 */
#define B2L_MIF_STILL_KHZ      676000
extern "C" bool b2l_camera_streams(void);      /* bsd/dev/b2l_camera.c */
extern "C" bool b2l_mfc_heavy(void);           /* bsd/dev/b2l_mfc.c */
#define B2L_MIF_STILL_AFTER_MS 200             /* (400 until round 171) */
#define B2L_MIF_TEST_BYTES     (8u << 20)
#define B2L_CPU_ALL_HOT_C      88              /* any sensor: every cluster goes to its boot rate */
#define B2L_CPU_ALL_COOL_C     78
/*
 * Round 124: 100 ms with the display on, and two more reasons to go up. The load
 * of all eight CPUs, looked at every 250 ms, stayed under B2L_CPU_LOAD_UP while
 * one thread drew the screen with a CPU of its own (one of eight is 12 %): the
 * phone answered a finger at 1378 MHz. Now a touch raises the two faster clusters
 * at once, and each cluster follows its busiest CPU.
 */
#define B2L_CPU_POLL_MS        100
#define B2L_CPU_STANDBY_POLL_MS 250
#define B2L_CPU_TOUCH_NS       1500000000ull   /* from the last touch event */
#define B2L_CPU_ONE_UP         70              /* percent of the busiest CPU in a cluster */
#define B2L_CPU_ONE_DOWN       40
#define B2L_CPU_ONE_QUIET      10              /* 1 s */
/*
 * Round 174: with its own display off the phone draws for the car alone. Boot 187, 15 minutes of it: 8 % of the processors used, 21
 * pictures a second, and the two faster clusters raised 97 % of the time, 550 mW: a busy tenth of a second came before the quiet second
 * was over, every time. There a cluster goes up for a busy processor of its own alone, and is back after 0.3 s. b2l_cpu_car=0: as before.
 */
#define B2L_CPU_CAR_QUIET      3
#define B2L_CPU_ONE_SOME       20              /* round 171: this busy a processor has a part in what the whole phone does */
#define B2L_CPU_ONE_LITTLE     10
#define B2L_CPU_CALM_FEW       25              /* the busiest of all, for the lowest clocks under a still picture (b2l_acpm_calm) */
#define B2L_CPU_CALM_MANY      60              /* and at those clocks: no longer */
#define B2L_CPU_CALM_LOOKS     5               /* half a second */
#define B2L_CPU_SLOTS          16
#define B2L_CPU_LOAD_UP        15              /* percent of all CPUs: about one core busy */
#define B2L_CPU_LOAD_DOWN      8
/*
 * Round 145: 1 s, as for one CPU below; it was 3. Boot 152, CarPlay trying again and again (a session every 4.4 s, 6 % of
 * the CPUs on average): some daemon's burst came before the 3 s were over, every time, and 13 of 14 readings found the
 * clusters raised, 10 of them with next to nothing running. Whatever draws keeps them up by itself: over the lower mark,
 * or 40 % of one CPU, there is no quiet to count; and a touch holds them on its own.
 */
#define B2L_CPU_QUIET_POLLS    10              /* 1 s under the lower mark */
#define B2L_CPU_STANDBY_QUIET  12              /* 3 s at the slower look */
#define B2L_CPU_STANDBY_UP     30              /* display off: percent of all CPUs to lift the rates */
#define B2L_CPU_STANDBY_DOWN   15
#define B2L_CPU_DRAWN_QUIET    30              /* display off: looks (100 ms) without a drawing before the phone is idle */
#define B2L_CPU_TEMP_NS        2000000000ull   /* between two temperature readings */
#define B2L_CPU_REPORT_READS   8               /* readings per log line */
#define B2L_GPU_TEMP_EVERY_NS  2000000000ull
#define B2L_GPU_STATS_EVERY    5               /* temperature readings per log line */

struct b2l_mali_slot {
	B2LSurface *surface;            /* retained while mapped */
	IOMemoryDescriptor *range;      /* or wired client memory */
	uint64_t range_va, range_bytes;
	ppnum_t range_first, range_last;
	uint64_t last_use;
	uint32_t cleaned_seed, cleaned;
};

/* S10 port: a Mesa buffer object (type 1 clients); handle = index + 1. */
struct b2l_mali_bo {
	IOMemoryDescriptor *memory;             /* NULL while the handle is free */
	void *owner;                            /* the B2LMaliUserClient */
	uint64_t va, bytes, resident;           /* VA range; memory behind its start */
	uint32_t flags;
	B2LSurface *surface;                    /* an imported IOSurface (kB2LMaliBoImport) */
	uint32_t cleanedSeed;                   /* the surface's seed at its last clean */
	bool cleaned;                           /* cleaned since the import */
	bool readOnly;                          /* round 139: B2L_MALI_IMPORT_READ */
	int pid;                                /* round 126: the process that made it */
	uint16_t importNext, importPrev;        /* round 174: the imports in a row, by their handles (boImports); 0: none */
};

/* Round 176 (b2l_heap_rest.h). Beside the class, as its queue is, and under queueLock like it. */
static struct b2l_gpu_ease gB2LEase;            /* round 176: the clock with little to do; under runtimeLock */
static int gB2LEaseOn = 1;                      /* b2l_gpu_ease=0, then the console's `ease` */
/* Round 177: the shader cores rest between the pictures of a car (b2l_gpu_car_rest=1; not by default). Written under runtimeLock. */
static uint32_t gB2LCarRest;
static uint64_t gB2LCarRests, gB2LCarRestsSaid, gB2LCarRestNS, gB2LCarBackNS, gB2LCarBackMax;
static uint32_t gB2LMemEase;                    /* round 177: the memory's clock follows (b2l_mem_ease, and not before its trial) */
static bool gB2LMemMay, gB2LVideoOn;            /* the clusters' thread allows it; the video block decodes */
static uint64_t gB2LMemTurns, gB2LMemTurnsSaid, gB2LMemLowNS;   /* changes down since the start, those of them told, and the time since then */
extern "C" uint32_t b2l_mfc_encoded_ms_ago(void);       /* bsd/dev/b2l_mfc_enc.c: a car's picture, or a film being made */
extern "C" int b2l_gpu_ease_set(int on, uint32_t *khz);
int
b2l_gpu_ease_set(int on, uint32_t *khz)
{
	if (on >= 0) {
		__atomic_store_n(&gB2LEaseOn, on != 0, __ATOMIC_RELAXED);
	}
	*khz = b2l_ease_khz[__atomic_load_n(&gB2LEase.step, __ATOMIC_RELAXED)];
	return __atomic_load_n(&gB2LEaseOn, __ATOMIC_RELAXED);
}
static struct b2l_heap gB2LHeaps[B2L_HEAPS];
static IOBufferMemoryDescriptor *gB2LHeapSpare; /* wired, for the next one that draws */
static IOBufferMemoryDescriptor *gB2LHeapStand; /* what an object without memory has in its place: a page, never the GPU's */
static bool gB2LHeapArmed;                      /* heapsCall comes */
static thread_call_t gB2LHeapCall;
static uint64_t gB2LHeapRests, gB2LHeapWakes, gB2LHeapSpares, gB2LHeapWorstNS;

/* Round 144 (b2l_mali_runner.h): somebody waits for runtimeLock, and has got it. */
static void b2l_chain_ask(void);
static void b2l_chain_got(void);

class B2LMali : public IOService {
	OSDeclareDefaultStructors(B2LMali);
	friend class B2LMaliUserClient;
	IOMemoryMap *regs;
	volatile uint32_t *base;
	IOBufferMemoryDescriptor *control, *target, *heap, *texture;
	struct b2l_mali_io io;
	struct b2l_mali_pt pt;

	static uint32_t ioRead(void *ctx, uint32_t offset);
	static void ioWrite(void *ctx, uint32_t offset, uint32_t value);
	static void ioDelay(void *ctx, uint32_t us);
	static uint64_t ioNow(void *ctx);
	static void ioJobWait(void *ctx, uint32_t finished);
	static int gpuInterrupt(void *ctx, unsigned intid);
	void interruptAttach();
	static void acpmDelay(void *ctx, uint32_t us);
	static void threadMain(void *owner, wait_result_t result);
	static void clusterMain(void *owner, wait_result_t result);
	static uint64_t nowNS();

	bool readPowerDomain();
	bool identify();
	bool allocate();
	bool buildAddressSpace();
	void measureClock();
	bool mapScattered(IOBufferMemoryDescriptor *memory, uint64_t va, IOByteCount bytes);
	void runTests();
	void runPass();
	void proveNext();
	void buildPass(bool fill);
	bool checkPass(uint64_t tilerNS, uint64_t fragmentNS);
	void reportFault(unsigned run);
	static int gpuRead(void *owner, uint64_t va, void *to, unsigned bytes);
	void chainNote(uint64_t jc, unsigned slot, bool kinds);
	uint64_t lastTilerChain;        /* the chain run just before, 0 after a fragment job */
	int lastTilerPid;
	unsigned gpuReadLast;           /* gpuRead: the object that held the last address, always below B2L_MALI_MAX_BOS */
	void selfTest();
	void teardown();

	/* Runtime: everything below is guarded by runtimeLock. */
	IOLock *runtimeLock;
	/*
	 * Round 124: whose turn it is. The queue's runner takes runtimeLock again as
	 * soon as it has let it go, chain after chain; now that several chains wait
	 * at once, whoever makes or frees a buffer object, or sets a clock, would
	 * wait for all of them. Through lockRuntime it waits for the one running.
	 */
	IOLock *turnLock;
	void lockRuntime()
	{
		IOLockLock(turnLock);
		b2l_chain_ask();
		IOLockLock(runtimeLock);
		b2l_chain_got();
		IOLockUnlock(turnLock);
	}
	bool selfTestPassed, runtimeReady, clientOpen, coresOn;
	thread_call_t idleCall;
	uint64_t lastJobNS;

	/* ACPM; also under runtimeLock. */
	IOMemoryMap *acpmMailbox, *acpmSram;
	volatile uint32_t *acpmMailboxBase, *acpmSramBase;
	struct b2l_acpm_io acpm;
	struct b2l_acpm_channel acpmDvfs, acpmTmu, acpmPmic;
	bool acpmReady, tmuReady, clockChecked, pmicReady;
	unsigned heatStep, heatSaid;
	uint32_t gpuBaseKHz, gpuBoostKHz, gpuRateKHz, temperatureReads;         /* gpuRateKHz 0: not known */
	struct b2l_ask clockAsk, sensorAsk;     /* round 144: when to ask again after a lost reply */
	bool gpuBlind;                          /* the last look at the GPU's sensor got no answer */
	uint64_t lastTemperatureNS;
	static uint32_t acpmRead(void *ctx, uint32_t offset);
	static void acpmWrite(void *ctx, uint32_t offset, uint32_t value);
	static void acpmMailboxWrite(void *ctx, uint32_t offset, uint32_t value);
	void readTemperatures(int *temperatures);
	bool setRate(uint32_t domain, uint32_t khz);
	bool setCluster(unsigned cluster, uint32_t khz);
	void memoryClock();
	volatile uint32_t mifKHz;       /* the last memory clock asked for, 0 unknown */
	volatile bool panelSleeps;      /* round 147: the memory's clock may change; written under runtimeLock */
	uint32_t memoryFullKHz;         /* what it goes back up to */
	struct b2l_ask memoryAsk;
	void sleepMemory(bool busy);
	volatile bool memoryLow;        /* round 151: at the still picture's rate; written under runtimeLock */
	void stillMemory(bool rest);
	void stillChange(bool rest);
	uint32_t memoryWanted() const;  /* round 177: the memory's clock with the GPU's */
	void memoryFollows();
	void memoryLook(bool may);
	uint64_t memoryLooked, memoryEased;     /* when it was last looked at, and at a clock of the GPU's; ns */
	enum { restInterconnect, restDisplay, restCount };
	uint32_t restKHz[restCount];    /* round 148: the two clocks that rest with the display; the last asked for, 0 unknown */
	bool restAsked[restCount];
	volatile bool busLow;           /* round 149: the interconnect may go to its lower rate */
	bool restClock(unsigned which, bool full);
	bool displayFull;               /* round 171: the display's clock had to go back to its highest */
	unsigned displayLooks;
	struct b2l_ask displayAsk;
	void displayLook(bool still);
public:
	void displayMemory(bool on, bool cores);
	void busRests();
	bool blockTrial();
	bool blockRate(uint32_t domain, uint32_t khz);
	void pmicPowerOffPrepare();
	int hubSupply(int what, uint8_t *was, uint8_t *is);
	int pmicCall(uint8_t func, uint8_t type, uint8_t reg, uint8_t value, uint8_t mask, uint8_t *read, uint8_t speedy = 0);
	void gpuNumbers(struct b2l_gpu_numbers *to);
private:
	void clusterBoost();
	void acpmStart();
	void gpuClock(bool busy);
	void checkTemperature();
	IOBufferMemoryDescriptor *runtimeTables, *runtimeHeap;
	IOBufferMemoryDescriptor *buffers[B2L_MALI_MAX_BUFFERS];
	struct b2l_mali_slot slots[B2L_RT_SLOTS];
	uint64_t useClock, mappedBytes, cleanNS, submits;

	bool runtimeBegin();
	void runtimeEnd();
	bool mapMemory(IOMemoryDescriptor *memory, uint64_t va, IOByteCount bytes, bool code);
	void flushTables();
	static void idleExpired(thread_call_param_t owner, thread_call_param_t unused);
	bool coresUp();
	bool shadersBack();
	bool shadersRest;               /* round 177: the shader cores are off, all else is on */
	volatile bool working;          /* a job is on; its end asks for idleExpired() again */
	uint64_t restedSince;
	void coresOff();
	/* Round 164, b2l_gpu_power.h; under runtimeLock. */
	struct b2l_gpu_power block;
	bool blockPower(bool on);
	void blockRests();
	void recover();
	bool resetNeeded;               /* round 144: the last reset did not work, coresUp starts with one */
	void evictSlot(unsigned index);
	bool evictOldest();
	int slotFor(B2LSurface *surface);
	IOReturn createBuffer(uint64_t bytes, uint64_t flags, uint64_t *va, uint64_t *type);
	IOReturn mapSurface(uint32_t id, uint64_t *out);
	IOReturn mapRange(task_t task, uint64_t va, uint64_t bytes, uint64_t *gpu_va);
	static uint64_t lastJobTimeout();
	IOReturn submit(const struct b2l_mali_submit *request, uint64_t *out);
	/* S10 port: the framebuffer's scaled present (see presentScaled). Its two
	 * buffers live in buffers[] like a client's; runtimeEnd frees them. */
	int kernelPass = -1, kernelCode = -1;
	uint64_t kernelPassVA, kernelCodeVA, kernelPresents, kernelFailures;
	/* S10 port, Mesa Panfrost: GPU properties and the buffer objects of type 1
	 * clients, in their own VA range of the shared address space. The runtime
	 * runs while any client is open; one drawing client at a time. */
	struct b2l_mali_props props;
	struct b2l_mali_bo *bos;
	uint64_t *boPages;              /* one bit per 4 KiB page of the BO range */
	uint64_t boBytes, boJobs, boFaults;
	/*
	 * Round 126 (boot 126): whose jobs fault. The log had the first 16 of a
	 * boot, all from its first minute, and Maps drew one corner of its map an
	 * hour later with nothing to say why. The last entry is everyone else's.
	 */
#define B2L_FAULT_PIDS 12
	struct {
		int pid;
		uint32_t count, status;
	} faultBy[B2L_FAULT_PIDS];
	uint64_t boFaultsSaid;
	int jobPid;                             /* the process of the job that runs, 0 unknown */
	uint64_t boPeak, boRefusals;            /* most resident at once; creates refused */
	unsigned boFirstFree;                   /* round 121: no handle below it is free */
	void boRefused(void *owner, uint64_t bytes, uint64_t flags, const char *why);
	uint64_t boRunNS, boCleanBeforeNS, boCleanAfterNS, boCleanBytes, boCleanSkips, powerUps, powerUpNS;
	unsigned clients;
	bool drawOpen;
	void readProps();
	bool boReserve(uint64_t pages, unsigned kind, uint64_t *first);
	bool boReserveIn(uint64_t pages, bool exec, uint64_t from, uint64_t to, uint64_t *first);
	unsigned rtTables;                      /* round 116: the page tables runtimeBegin could get */
	uint64_t boHighObjects, boHighBytes, boImportRefusals;
	uint64_t boHighForced, boHighHeaps;     /* round 125: there because the first window had no room; heaps of them */
	const char *boRefusedWhy;               /* the reason of the last refusal the log has */
	void boRelease(uint64_t first, uint64_t pages);
	void flushRange(uint64_t va, uint64_t bytes);
	void unmapRange(uint64_t va, uint64_t bytes);
	void releaseBuffers();
	void boDrop(struct b2l_mali_bo *bo);
	IOBufferMemoryDescriptor *boPagesMake(uint64_t bytes, uint64_t flags);
	IOReturn boCreate(void *owner, uint64_t bytes, uint64_t flags, IOBufferMemoryDescriptor **made, uint64_t *handle,
	    uint64_t *va);
	IOReturn boFree(void *owner, uint64_t handle);
	void boFreeAll(void *owner);
	IOMemoryDescriptor *boMemory(void *owner, uint32_t handle);
	IOReturn boImport(void *owner, uint32_t id, bool readOnly, uint64_t *out);
	void boSurfacesClean(bool before);
	unsigned boSurfaces;            /* imported surfaces alive */
	unsigned boImports;             /* the handle of the last one made, 0: none; the others by importNext */
	IOReturn jobSubmit(uint64_t jc, uint64_t requirements, uint64_t *out);
	/*
	 * Boot 97: ASYNCHRONOUS JOB CHAINS (boot argument b2l_gpu_async, on by
	 * default). Panfrost's submit ran its chain to the end inside the call, so
	 * backboardd's render thread sat out every GPU job: about 9 s of draw_vbo
	 * in 600 command buffers was waiting. A submit now appends to a queue and
	 * returns a sequence number; queueMain runs the chains in order, each under
	 * runtimeLock exactly as jobSubmit always ran it, so page tables and buffer
	 * objects still change only while the GPU is idle. A wait (libdrm's sync
	 * objects and WAIT_BO) sleeps until a number is done, outside runtimeLock.
	 * Freeing a buffer object, or a client going away, first waits for every
	 * chain queued until then, which may still use its memory.
	 */
	IOLock *queueLock;
	typedef struct b2l_queued_chain queuedJob;
	/*
	 * Round 126: beside the class and not in it. A class of IOKit may be 16 KB
	 * at most (KALLOC_SAFE_ALLOC_SIZE), and with the process in each entry this
	 * one was past it. There when queueLock is; under it too.
	 */
	struct jobQueueMemory {
		queuedJob ring[B2L_JOB_QUEUE];
		uint32_t status[B2L_JOB_QUEUE]; /* by sequence number modulo B2L_JOB_QUEUE */
		uint64_t over[B2L_JOB_QUEUE];   /* the same: the last chain done that has this place */
	} *jobs;
	uint64_t queueHead, queueTail;          /* chains taken and put, counted */
	uint64_t queuedSeq, doneSeq;            /* the last chain queued; the last one with every chain up to it done */
	struct b2l_first first;                 /* round 159: whose chains go before the others' */
	uint64_t firstPassed, firstBefore;      /* since the last line: chains of its that went before others, and how many */
	uint64_t firstPlace(const queuedJob *job);
	void presentTakesBack(uint64_t seq);
	uint64_t queueMax, queueFullWaits, queueDrains;
	/* Round 148 (b2l_ahead.h), under queueLock: the last chain of the process that shows the pictures; the last chain of
	 * the picture that is to go onto the panel next, and since when a chain waits for that. */
	uint64_t drawnSeq, presentDue, presentHeldNS, presentsLate;
	bool queueHeld(const queuedJob *job, uint64_t *deadline);
	bool asyncJobs;
	static void queueMain(void *owner, wait_result_t result);
	static void chainStage(void *owner);
	static void chainTrial(void *owner, wait_result_t result);
	IOReturn jobQueue(const void *client, uint64_t jc, uint64_t requirements, uint64_t *seq);
	bool heapWake(const void *client);      /* round 176, b2l_heap_rest.h */
	void heapsRest();
	static void heapsCall(thread_call_param_t owner, thread_call_param_t unused);
	void jobWait(uint64_t seq, uint64_t timeoutUS, uint64_t *out, int pid);
	void jobDrain(uint64_t upTo);
	IOReturn clientBegin(bool draw);
	void clientEnd(bool draw, void *owner);
public:
	bool queueIdle(uint64_t milliseconds, uint64_t *waitedNS);
	uint64_t drawnChain(void);
	void presentIsDue(uint64_t seq);
	void presentIsOver(uint64_t seq);
	bool chainDone(uint64_t seq, uint64_t milliseconds);
	int presentScaled(uint32_t source_id, uint32_t panel_id, uint32_t width, uint32_t height, uint64_t *gpu_ns);
	bool start(IOService *provider) APPLE_KEXT_OVERRIDE;
};
OSDefineMetaClassAndStructors(B2LMali, IOService);

class B2LMaliUserClient : public IOUserClient {
	OSDeclareDefaultStructors(B2LMaliUserClient);
	B2LMali *owner;
	task_t clientTask;
	UInt32 clientType;              /* B2L_MALI_CLIENT_DRAW or B2L_MALI_CLIENT_BO */
	bool opened, closed;            /* under the owner's runtimeLock */
public:
	bool initWithTask(task_t task, void *security, UInt32 type) APPLE_KEXT_OVERRIDE;
	bool start(IOService *provider) APPLE_KEXT_OVERRIDE;
	IOReturn clientClose(void) APPLE_KEXT_OVERRIDE;
	IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *args,
	    IOExternalMethodDispatch *dispatch, OSObject *target, void *reference) APPLE_KEXT_OVERRIDE;
	IOReturn clientMemoryForType(UInt32 type, IOOptionBits *options,
	    IOMemoryDescriptor **memory) APPLE_KEXT_OVERRIDE;
private:
	IOReturn externalMethodLocked(uint32_t selector, IOExternalMethodArguments *args, IOBufferMemoryDescriptor **made);
};
OSDefineMetaClassAndStructors(B2LMaliUserClient, IOUserClient);

/*
 * S10 port: Metal milestone M1 (docs/metal-on-panfrost.md). Metal finds a
 * device by matching IOAcceleratorES services and reading two properties of
 * one: MetalPluginName, the bundle /System/Library/Extensions/<name>.bundle,
 * and MetalPluginClassName, its device class (-[MTLIOAccelServiceGlobalContext
 * init] and getMetalPluginClassForService in the 23G90 cache). With boot
 * argument b2l_metal=N (N >= 1) the GPU service gets such a nub once its self
 * test has passed. The bundle is published by the kernel under a name that
 * carries its hash (b2l_userspace_seed.h), and it decides itself which
 * processes are shown a device (userspace/b2l-metal.c). Without the argument
 * there is no IOAcceleratorES at all, as before.
 */
class IOAcceleratorES : public IOService {
	OSDeclareDefaultStructors(IOAcceleratorES);
};
OSDefineMetaClassAndStructors(IOAcceleratorES, IOService);

extern "C" const char *b2l_metal_plugin_name(void);

/* Round 151: the accelerator iOS sees, for the GPU's numbers (B2LSensors.cpp); there for as long as the phone runs. */
static IOAcceleratorES *gB2LAccelerator;
extern "C" IOService *b2l_accelerator(void);
extern "C" IOService *
b2l_accelerator(void)
{
	return __atomic_load_n(&gB2LAccelerator, __ATOMIC_ACQUIRE);
}

/* The chip's sensors as the clusters' thread last read them, every two seconds, for B2LSensors.cpp: no reading of its own. */
static int gB2LChipTemperatures[B2L_TMU_COUNT];
static uint64_t gB2LChipTemperaturesAt;
extern "C" bool b2l_chip_temperatures(int to[B2L_TMU_COUNT]);
extern "C" bool
b2l_chip_temperatures(int to[B2L_TMU_COUNT])
{
	const uint64_t at = __atomic_load_n(&gB2LChipTemperaturesAt, __ATOMIC_ACQUIRE);
	uint64_t now = 0;

	for (unsigned i = 0; i < B2L_TMU_COUNT; i++) {
		to[i] = __atomic_load_n(&gB2LChipTemperatures[i], __ATOMIC_RELAXED);
	}
	absolutetime_to_nanoseconds(mach_absolute_time(), &now);
	return at != 0 && now - at < 30000000000ull;
}

static void
b2l_metal_publish(IOService *gpu)
{
	int level = 0;
	PE_parse_boot_argn("b2l_metal", &level, sizeof(level));
	if (level < 1) {
		return;
	}
	const char *name = b2l_metal_plugin_name();
	if (name == NULL || name[0] == 0) {
		b2l_diag_record("B2L METAL: b2l_metal=%d, but this kernel carries no Metal plug-in\n", level);
		return;
	}
	IOAcceleratorES *nub = OSTypeAlloc(IOAcceleratorES);
	if (nub == NULL || !nub->init()) {
		OSSafeReleaseNULL(nub);
		b2l_diag_record("B2L METAL: no IOAcceleratorES (allocation)\n");
		return;
	}
	nub->setProperty("MetalPluginName", name);
	nub->setProperty("MetalPluginClassName", "B2LMetalDevice");
	nub->setProperty("B2LMetalLevel", (unsigned long long)level, 32);
	bool attached = nub->attach(gpu);
	if (attached) {
		nub->registerService();
		__atomic_store_n(&gB2LAccelerator, nub, __ATOMIC_RELEASE);
	}
	b2l_diag_record("B2L METAL: IOAcceleratorES %s, MetalPluginName %s, level %d\n",
	    attached ? "registered" : "not attached", name, level);
	nub->release();
}

uint32_t
B2LMali::ioRead(void *ctx, uint32_t offset)
{
	return ((B2LMali *)ctx)->base[offset / 4];
}

void
B2LMali::ioWrite(void *ctx, uint32_t offset, uint32_t value)
{
	((B2LMali *)ctx)->base[offset / 4] = value;
	__builtin_arm_dsb(15);
}

/*
 * S10: a GPU job takes milliseconds, and the thread waiting for it used to
 * spin in 10 us steps for all of it: the GPU's work still cost a CPU core.
 * From a thread that may block, the wait between two reads of the GPU's
 * status now sleeps for B2L_GPU_POLL_US, so that core runs other work (Core
 * Animation's other render threads, apps). Where blocking is not allowed
 * (interrupts off, preemption disabled) it spins as before. A wait only gets
 * longer, never shorter. b2l_gpu_poll_sleep=0 restores the spin.
 *
 * Round 124: 25 us, was 50. The chains of a frame are some 30, of 0.2 ms each.
 */
#define B2L_GPU_POLL_US 25
static int gB2LGpuPollSleep = 1;
/*
 * Round 136: flush reduction for the queued chains (b2l_mali_core.h; b2l_gpu_flushred=0 turns it off). The count
 * read when a chain is queued goes with it to the job; under runtimeLock from the queue's thread to the job.
 */
static uint32_t gB2LFlushReduce, gB2LJobFlush;
static bool gB2LJobFlushValid;
static uint64_t gB2LJobQueuedNS;                /* and when it was queued */

void
B2LMali::ioDelay(void *ctx __unused, uint32_t us)
{
	if (gB2LGpuPollSleep && ml_get_interrupts_enabled() && get_preemption_level() == 0) {
		uint64_t deadline = 0;
		clock_interval_to_deadline(us > B2L_GPU_POLL_US ? us : B2L_GPU_POLL_US, NSEC_PER_USEC, &deadline);
		assert_wait_deadline((event_t)&gB2LGpuPollSleep, THREAD_UNINT, deadline);
		thread_block(THREAD_CONTINUE_NULL);
		return;
	}
	IODelay(us);
}

/*
 * Round 136: THE END OF A JOB BY INTERRUPT.
 *
 * Boot 139: a job took some 28 of the sleeps above, 64 to 87 us each and not
 * the 25 asked, its end was found 75 to 97 us late, and a busy GPU meant some
 * 11 000 wake-ups a second. The GPU has a line for its jobs and one for its
 * address spaces, taken by nobody until now (SPI 288 and 287, the phone's own
 * device tree). The thread that waits for a job sets the masks for that job's
 * two bits and for a fault of address space 0, and sleeps; the handler clears
 * the masks, which takes the line down, and wakes it. The third line (289,
 * the GPU's own faults) stays off: b2l_mali_run_job_from does not look at
 * those and never clears them, so one old fault would wake every wait.
 *
 * What says that a job is done does not change: the raw status, read by
 * b2l_mali_run_job_from after each wait. The interrupt only ends the sleep. A
 * sleep lasts B2L_GPU_IRQ_SLEEP_US at most, so a lost interrupt costs that
 * once; sixteen lost in a row and the waits are the old ones again for a
 * while (b2l_mali_irq.h, from Scion). A line that stays up with nobody
 * waiting is turned off at the GIC (pexpert/arm/b2l_gic_spi.h), and on again
 * when the interrupt is tried again (round 148, b2l_irq_again).
 *
 * b2l_gpu_irq=0 never attaches it. Everything here but the handler runs under
 * runtimeLock, one wait at a time.
 */
#define B2L_GPU_IRQ_JOB         320u    /* SPI 288 */
#define B2L_GPU_IRQ_MMU         319u    /* SPI 287 */
#define B2L_GPU_IRQ_SLEEP_US    2000
extern "C" kern_return_t b2l_spi_attach(unsigned intid, int (*handler)(void *context, unsigned intid), void *context);
extern "C" uint64_t b2l_spi_count(unsigned intid, bool *off);
extern "C" bool b2l_spi_again(unsigned intid);
extern "C" bool b2l_try_begin(const char *path);        /* bsd/dev/b2l_try.c */
extern "C" bool b2l_fb_pace_queued(int pid, uint64_t now_ns);   /* B2LFramebuffer.cpp, b2l_pace.h */
extern "C" bool b2l_fb_ahead(int pid);                          /* there, b2l_ahead.h */
extern "C" void b2l_fb_pace_ran(int pid, uint64_t ran_ns);
extern "C" void b2l_try_end(const char *path);
extern "C" bool b2l_early(void);                         /* B2LFramebuffer.cpp, b2l_early.h */
static struct b2l_mali_irq gB2LGpuIrq;
static uint32_t gB2LGpuIrqArmed;                /* a wait set the masks and wants the interrupt */
static uint64_t gB2LGpuIrqCount, gB2LGpuIrqAt;  /* interrupts a wait had asked for; the last one's time */
static int gB2LGpuIrqEvent;
/* since the last log line: waits the interrupt ended, how long after it, sleeps that ran out */
static uint64_t gB2LIrqWoken, gB2LIrqLagNS, gB2LIrqLagMaxNS, gB2LIrqRanOut, gB2LIrqMissed;
#include "b2l_mali_runner.h"
#include "b2l_dark_widgets.h"
extern "C" void proc_name(int pid, char *buf, int size);

/* Interrupt context. With nobody waiting the GPU may be off, so its registers are not touched then. */
int
B2LMali::gpuInterrupt(void *ctx, unsigned intid __unused)
{
	volatile uint32_t *r = ((B2LMali *)ctx)->base;
	const uint32_t armed = __atomic_exchange_n(&gB2LGpuIrqArmed, 0, __ATOMIC_ACQ_REL);

	if (!armed) {
		return 0;
	}
	if (armed == B2L_GPU_ARMED_CHAINS) {
		b2l_chain_interrupt(&((B2LMali *)ctx)->io);     /* round 144: the next chain starts here */
	} else {
		r[B2L_MALI_JOB_IRQ_MASK / 4] = 0;
		r[B2L_MALI_MMU_IRQ_MASK / 4] = 0;
		(void)r[B2L_MALI_JOB_IRQ_MASK / 4];     /* the line is down before the interrupt is ended */
	}
	__builtin_arm_dsb(15);
	__atomic_store_n(&gB2LGpuIrqAt, mach_absolute_time(), __ATOMIC_RELAXED);
	__atomic_add_fetch(&gB2LGpuIrqCount, 1, __ATOMIC_RELEASE);
	thread_wakeup((event_t)&gB2LGpuIrqEvent);
	return 1;
}

void
B2LMali::ioJobWait(void *ctx, uint32_t finished)
{
	B2LMali *self = (B2LMali *)ctx;
	const struct b2l_mali_io *regsIO = &self->io;
	uint64_t deadline = 0;

	if (!gB2LGpuIrq.live && b2l_mali_irq_should_recover(&gB2LGpuIrq, nowNS())) {
		b2l_irq_again(regsIO);
	}
	if (!gB2LGpuIrq.live || !gB2LGpuPollSleep || !ml_get_interrupts_enabled() || get_preemption_level() != 0) {
		ioDelay(ctx, 10);
		return;
	}
	const uint64_t before = __atomic_load_n(&gB2LGpuIrqCount, __ATOMIC_ACQUIRE);
	clock_interval_to_deadline(B2L_GPU_IRQ_SLEEP_US, NSEC_PER_USEC, &deadline);
	/* The wait is there before the masks: an interrupt that comes at once still ends it. */
	assert_wait_deadline((event_t)&gB2LGpuIrqEvent, THREAD_UNINT, deadline);
	__atomic_store_n(&gB2LGpuIrqArmed, 1, __ATOMIC_RELEASE);
	b2l_mali_w(regsIO, B2L_MALI_MMU_IRQ_MASK, B2L_MALI_MMU_AS0_FAULT);
	b2l_mali_w(regsIO, B2L_MALI_JOB_IRQ_MASK, finished);
	const wait_result_t woke = thread_block(THREAD_CONTINUE_NULL);
	/* What the GPU says, before the masks go: a job done with no interrupt taken for it is a lost one. */
	const bool pending = (b2l_mali_r(regsIO, B2L_MALI_JOB_IRQ_RAWSTAT) & finished) ||
	    (b2l_mali_r(regsIO, B2L_MALI_MMU_IRQ_RAWSTAT) & B2L_MALI_MMU_AS0_FAULT);
	b2l_chain_disarm(regsIO);       /* the masks, then the armed word: round 148 */
	const uint64_t after = __atomic_load_n(&gB2LGpuIrqCount, __ATOMIC_ACQUIRE);
	b2l_irq_waited(b2l_mali_irq_on_wait(&gB2LGpuIrq, woke == THREAD_AWAKENED, after != before, pending, nowNS()),
	    __atomic_load_n(&gB2LGpuIrqAt, __ATOMIC_RELAXED));
}

/* Under runtimeLock, once, when the self test has passed. */
void
B2LMali::interruptAttach()
{
	int wanted = 1;
	kern_return_t job, mmu = KERN_FAILURE;

	PE_parse_boot_argn("b2l_gpu_irq", &wanted, sizeof(wanted));
	if (!wanted || base == NULL || gB2LGpuIrq.attached) {
		b2l_diag_record("B2L GPU IRQ: not used (b2l_gpu_irq=0): the end of a job is looked for every %u us\n", B2L_GPU_POLL_US);
		return;
	}
	job = b2l_spi_attach(B2L_GPU_IRQ_JOB, gpuInterrupt, this);
	if (job == KERN_SUCCESS) {
		/* Without this one a fault is seen when the sleep runs out, by the same look. */
		mmu = b2l_spi_attach(B2L_GPU_IRQ_MMU, gpuInterrupt, this);
	}
	b2l_mali_irq_init(&gB2LGpuIrq, job == KERN_SUCCESS);
	io.job_wait = job == KERN_SUCCESS ? ioJobWait : NULL;
	b2l_diag_record("B2L GPU IRQ: interrupt %u (jobs) %s (%d), %u (memory faults) %d; a wait sleeps %u us at most\n",
	    B2L_GPU_IRQ_JOB, job == KERN_SUCCESS ? "attached" : "NOT attached, jobs are looked at as before", job,
	    B2L_GPU_IRQ_MMU, mmu, B2L_GPU_IRQ_SLEEP_US);
}

/* Boot 91: the clock b2l_mali_wait ends its waits by (see now_us). */
uint64_t
B2LMali::ioNow(void *ctx __unused)
{
	uint64_t ns = 0;
	absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
	return ns / 1000;
}

/* ACPM mailbox waits: short, keep spinning. */
void
B2LMali::acpmDelay(void *ctx __unused, uint32_t us)
{
	IODelay(us);
}

uint64_t
B2LMali::nowNS()
{
	uint64_t ns = 0;
	absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
	return ns;
}

/* Read-only: a powered-down block must not be touched. */
bool
B2LMali::readPowerDomain()
{
	IOMemoryDescriptor *d = IOMemoryDescriptor::withPhysicalAddress(B2L_GPU_PMU_PAGE, 4096, kIODirectionIn);
	IOMemoryMap *m = d ? d->map(kIOMapInhibitCache) : NULL;
	OSSafeReleaseNULL(d);
	if (!m) {
		b2l_diag_record("B2L GPU: PMU map failed\n");
		return false;
	}
	volatile const uint32_t *pmu = (volatile const uint32_t *)m->getVirtualAddress();
	uint32_t embedded = pmu[B2L_GPU_PMU_EMBEDDED / 4], g3d = pmu[B2L_GPU_PMU_G3D / 4];
	OSSafeReleaseNULL(m);
	b2l_diag_record("B2L GPU: pmu embedded_g3d=0x%x g3d=0x%x\n", embedded, g3d);
	if (!(embedded & 1)) {
		b2l_diag_record("B2L GPU: power domain off, stopping\n");
		return false;
	}
	return true;
}

bool
B2LMali::identify()
{
	IOMemoryDescriptor *d = IOMemoryDescriptor::withPhysicalAddress(B2L_GPU_REGS, B2L_GPU_REGS_BYTES, kIODirectionInOut);
	regs = d ? d->map(kIOMapInhibitCache) : NULL;
	OSSafeReleaseNULL(d);
	if (!regs) {
		b2l_diag_record("B2L GPU: register map failed\n");
		return false;
	}
	base = (volatile uint32_t *)regs->getVirtualAddress();
	io = { this, ioRead, ioWrite, ioDelay, ioNow, NULL, 0 };

	/* A stall on this read means the block is unclocked: date it in the log. */
	b2l_diag_record("B2L GPU: reading GPU_ID\n");
	IOSleep(B2L_GPU_LOG_DRAIN_MS);
	uint32_t id = b2l_mali_r(&io, B2L_MALI_ID);
	b2l_diag_record("B2L GPU: id=0x%x status=0x%x l2=0x%x core=0x%x tiler=0x%x mem=0x%x mmu=0x%x\n",
	    id, b2l_mali_r(&io, B2L_MALI_GPU_STATUS), b2l_mali_r(&io, B2L_MALI_L2_FEATURES),
	    b2l_mali_r(&io, B2L_MALI_CORE_FEATURES), b2l_mali_r(&io, B2L_MALI_TILER_FEATURES),
	    b2l_mali_r(&io, B2L_MALI_MEM_FEATURES), b2l_mali_r(&io, B2L_MALI_MMU_FEATURES));
	b2l_diag_record("B2L GPU: as=0x%x js=0x%x shader=0x%x tiler=0x%x l2=0x%x coherency=0x%x\n",
	    b2l_mali_r(&io, B2L_MALI_AS_PRESENT), b2l_mali_r(&io, B2L_MALI_JS_PRESENT),
	    b2l_mali_r(&io, B2L_MALI_SHADER_PRESENT), b2l_mali_r(&io, B2L_MALI_TILER_PRESENT),
	    b2l_mali_r(&io, B2L_MALI_L2_PRESENT), b2l_mali_r(&io, B2L_MALI_COHERENCY));
	b2l_diag_record("B2L GPU: found with its memory limits at 0x%x (0xf0c; bits 12 to 17 are taken out) and coherency 0x%x (none is 0x1f)\n",
	    b2l_mali_r(&io, B2L_MALI_L2_MMU_CONFIG), b2l_mali_r(&io, B2L_MALI_COHERENCY_ENABLE));
	if (id != B2L_MALI_GPU_ID) {
		b2l_diag_record("B2L GPU: unexpected id, stopping\n");
		return false;
	}
	readProps();
	return true;
}

/* S10 port: what Panfrost asks with DRM_PANFROST_PARAM_*; fixed per GPU. */
void
B2LMali::readProps()
{
	props.gpu_id = b2l_mali_r(&io, B2L_MALI_ID);
	props.l2_features = b2l_mali_r(&io, B2L_MALI_L2_FEATURES);
	props.core_features = b2l_mali_r(&io, B2L_MALI_CORE_FEATURES);
	props.tiler_features = b2l_mali_r(&io, B2L_MALI_TILER_FEATURES);
	props.mem_features = b2l_mali_r(&io, B2L_MALI_MEM_FEATURES);
	props.mmu_features = b2l_mali_r(&io, B2L_MALI_MMU_FEATURES);
	props.as_present = b2l_mali_r(&io, B2L_MALI_AS_PRESENT);
	props.js_present = b2l_mali_r(&io, B2L_MALI_JS_PRESENT);
	props.thread_max_threads = b2l_mali_r(&io, B2L_MALI_THREAD_MAX_THREADS);
	props.thread_max_workgroup = b2l_mali_r(&io, B2L_MALI_THREAD_MAX_WORKGROUP);
	props.thread_max_barrier = b2l_mali_r(&io, B2L_MALI_THREAD_MAX_BARRIER);
	props.thread_features = b2l_mali_r(&io, B2L_MALI_THREAD_FEATURES);
	props.coherency_features = b2l_mali_r(&io, B2L_MALI_COHERENCY);
	props.thread_tls_alloc = b2l_mali_r(&io, B2L_MALI_THREAD_TLS_ALLOC);
	props.afbc_features = b2l_mali_r(&io, B2L_MALI_AFBC_FEATURES);
	for (unsigned i = 0; i < 4; i++) {
		props.texture_features[i] = b2l_mali_r(&io, B2L_MALI_TEXTURE_FEATURES(i));
	}
	for (unsigned i = 0; i < 16; i++) {
		props.js_features[i] = b2l_mali_r(&io, B2L_MALI_JS_FEATURES(i));
	}
	io.cores = b2l_mali_r(&io, B2L_MALI_SHADER_PRESENT);
	props.shader_present = io.cores |
	    (uint64_t)b2l_mali_r(&io, B2L_MALI_SHADER_PRESENT + 4) << 32;
	props.tiler_present = b2l_mali_r(&io, B2L_MALI_TILER_PRESENT) |
	    (uint64_t)b2l_mali_r(&io, B2L_MALI_TILER_PRESENT + 4) << 32;
	props.l2_present = b2l_mali_r(&io, B2L_MALI_L2_PRESENT) |
	    (uint64_t)b2l_mali_r(&io, B2L_MALI_L2_PRESENT + 4) << 32;
	props.stack_present = b2l_mali_r(&io, B2L_MALI_STACK_PRESENT) |
	    (uint64_t)b2l_mali_r(&io, B2L_MALI_STACK_PRESENT + 4) << 32;
	b2l_diag_record("B2L GPU: props threads=%u workgroup=%u barrier=%u thread=0x%x tls=%u "
	    "texture=0x%x,0x%x,0x%x,0x%x afbc=0x%x stack=0x%llx js0=0x%x js1=0x%x\n",
	    props.thread_max_threads, props.thread_max_workgroup, props.thread_max_barrier,
	    props.thread_features, props.thread_tls_alloc, props.texture_features[0],
	    props.texture_features[1], props.texture_features[2], props.texture_features[3],
	    props.afbc_features, props.stack_present, props.js_features[0], props.js_features[1]);
}

bool
B2LMali::allocate()
{
	control = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task,
	    kIOMemoryPhysicallyContiguous | kIODirectionInOut, B2L_GPU_MEM_BYTES, B2L_GPU_ADDRESS_MASK);
	target = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, kIODirectionInOut,
	    B2L_GPU_RT_BYTES, 4096);
	heap = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, kIODirectionInOut,
	    B2L_GPU_HEAP_BYTES, 4096);
	texture = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, kIODirectionInOut,
	    2 * B2L_GPU_TEX_BYTES, 4096);
	if (!control || !target || !heap || !texture) {
		b2l_diag_record("B2L GPU: allocation failed\n");
		return false;
	}
	return true;
}

bool
B2LMali::mapScattered(IOBufferMemoryDescriptor *memory, uint64_t va, IOByteCount bytes)
{
	for (IOByteCount off = 0; off < bytes; off += 4096) {
		IOByteCount length = 0;
		addr64_t pa = memory->getPhysicalSegment(off, &length, kIOMemoryMapperNone);
		if (!pa || !b2l_mali_pt_map(&pt, va + off, pa)) {
			b2l_diag_record("B2L GPU: mapping 0x%llx failed\n", va + off);
			return false;
		}
	}
	return true;
}

/* `control` holds the page tables, job, pass and shaders, physically contiguous. */
bool
B2LMali::buildAddressSpace()
{
	IOByteCount length = 0;
	addr64_t tables_pa = control->getPhysicalSegment(0, &length, kIOMemoryMapperNone);
	if (!tables_pa || length < B2L_GPU_MEM_BYTES ||
	    !b2l_mali_pt_init(&pt, (uint64_t *)control->getBytesNoCopy(), tables_pa, B2L_GPU_PT_TABLES) ||
	    !b2l_mali_pt_map(&pt, B2L_GPU_JOB_VA, tables_pa + B2L_GPU_PT_TABLES * 4096)) {
		b2l_diag_record("B2L GPU: address space setup failed\n");
		return false;
	}
	for (uint32_t off = 0; off < B2L_GPU_PASS_BYTES; off += 4096) {
		if (!b2l_mali_pt_map(&pt, B2L_GPU_PASS_VA + off, tables_pa + B2L_GPU_PASS_OFFSET + off)) {
			b2l_diag_record("B2L GPU: mapping pass failed\n");
			return false;
		}
	}
	if (!b2l_mali_pt_map_code(&pt, B2L_GPU_CODE_VA, tables_pa + B2L_GPU_CODE_OFFSET)) {
		b2l_diag_record("B2L GPU: mapping shaders failed\n");
		return false;
	}
	if (!mapScattered(target, B2L_GPU_RT_VA, B2L_GPU_RT_BYTES) ||
	    !mapScattered(texture, B2L_GPU_TEX_VA, 2 * B2L_GPU_TEX_BYTES) ||
	    !mapScattered(heap, B2L_GPU_HEAP_VA, B2L_GPU_HEAP_BYTES)) {
		return false;
	}
	b2l_diag_record("B2L GPU: address space built, %u of %u tables\n", pt.used, pt.capacity);
	flush_dcache64((addr64_t)control->getBytesNoCopy(), B2L_GPU_MEM_BYTES, FALSE);
	return true;
}

void
B2LMali::measureClock()
{
	b2l_mali_w(&io, B2L_MALI_GPU_COMMAND, B2L_MALI_CMD_CYCLES_START);
	uint32_t first = b2l_mali_r(&io, B2L_MALI_CYCLE_COUNT_LO);
	uint64_t begin = nowNS();
	IODelay(10000);
	uint32_t cycles = b2l_mali_r(&io, B2L_MALI_CYCLE_COUNT_LO) - first;
	uint64_t elapsed = nowNS() - begin;
	b2l_mali_w(&io, B2L_MALI_GPU_COMMAND, B2L_MALI_CMD_CYCLES_STOP);
	b2l_diag_record("B2L GPU: clock %llu kHz (%u cycles in %llu ns)\n",
	    elapsed ? (uint64_t)cycles * 1000000ull / elapsed : 0, cycles, elapsed);
}

void
B2LMali::reportFault(unsigned run)
{
	b2l_diag_record("B2L GPU: run=%u js_status=0x%x job_irq=0x%x mmu_irq=0x%x as_fault=0x%x addr=0x%x%08x gpu_fault=0x%x\n",
	    run, b2l_mali_r(&io, B2L_MALI_JS0 + B2L_MALI_JS_STATUS), b2l_mali_r(&io, B2L_MALI_JOB_IRQ_RAWSTAT),
	    b2l_mali_r(&io, B2L_MALI_MMU_IRQ_RAWSTAT), b2l_mali_r(&io, B2L_MALI_AS0 + B2L_MALI_AS_FAULTSTATUS),
	    b2l_mali_r(&io, B2L_MALI_AS0 + B2L_MALI_AS_FAULTADDRESS_HI),
	    b2l_mali_r(&io, B2L_MALI_AS0 + B2L_MALI_AS_FAULTADDRESS_LO),
	    b2l_mali_r(&io, B2L_MALI_GPU_FAULTSTATUS));
}

void
B2LMali::runTests()
{
	uint8_t *job = (uint8_t *)control->getBytesNoCopy() + B2L_GPU_PT_TABLES * 4096;
	uint32_t *pixels = (uint32_t *)target->getBytesNoCopy();
	const size_t count = B2L_GPU_RT_BYTES / 4;

	for (unsigned run = 0; run < B2L_GPU_RUNS; run++) {
		for (size_t i = 0; i < count; i++) {
			pixels[i] = B2L_GPU_SENTINEL;
		}
		b2l_mali_clear_job(job, B2L_GPU_JOB_VA, B2L_GPU_RT_VA, B2L_GPU_WIDTH, B2L_GPU_HEIGHT,
		    B2L_GPU_STRIDE, B2L_GPU_COLOUR);
		flush_dcache64((addr64_t)job, B2L_MALI_JOB_BYTES, FALSE);
		flush_dcache64((addr64_t)pixels, B2L_GPU_RT_BYTES, FALSE);

		uint64_t begin = nowNS();
		uint32_t status = b2l_mali_run_job(&io, B2L_MALI_SLOT_FRAGMENT, B2L_GPU_JOB_VA, 2000000);
		uint64_t elapsed = nowNS() - begin;
		if (status != 1) {
			reportFault(run);
			return;
		}
		flush_dcache64((addr64_t)pixels, B2L_GPU_RT_BYTES, FALSE);
		size_t bad = 0;
		for (size_t i = 0; i < count; i++) {
			bad += pixels[i] != B2L_GPU_COLOUR;
		}
		b2l_diag_record("B2L GPU: run=%u job done ns=%llu bad_pixels=%llu first=0x%x\n",
		    run, elapsed, (uint64_t)bad, pixels[0]);
		if (bad) {
			return;
		}
	}
	runPass();
}

/* Every pixel of the frame runPass draws, in BGRA memory order. */
bool
B2LMali::checkPass(uint64_t tilerNS, uint64_t fragmentNS)
{
	const uint32_t *pixels = (const uint32_t *)target->getBytesNoCopy();
	size_t bad = 0;
	uint32_t got = 0, want = 0, badX = 0, badY = 0;

	flush_dcache64((addr64_t)pixels, B2L_GPU_RT_BYTES, FALSE);
	for (uint32_t y = 0; y < B2L_GPU_HEIGHT; y++) {
		for (uint32_t x = 0; x < B2L_GPU_WIDTH; x++) {
			uint32_t expect = B2L_GPU_MEM_GREEN;
			if (x >= 100 && x < 356 && y >= 200 && y < 456) {
				expect = 0xff000055u | ((x - 100) << 16) | ((y - 200) << 8);
			} else if (x >= 400 && x < 500 && y >= 800 && y < 900) {
				expect = B2L_GPU_MEM_RED;
			} else if (x >= 600 && x < 856 && y >= 1000 && y < 1256) {
				expect = B2L_GPU_MEM_HALF_WHITE;
			}
			uint32_t value = pixels[y * B2L_GPU_WIDTH + x], difference = 0;
			for (unsigned shift = 0; shift < 32; shift += 8) {
				uint32_t a = (value >> shift) & 255, b = (expect >> shift) & 255;
				difference |= (a > b ? a - b : b - a) > 2;
			}
			if (difference && !bad++) {
				got = value; want = expect; badX = x; badY = y;
			}
		}
	}
	b2l_diag_record("B2L GPU: pass tiler_ns=%llu fragment_ns=%llu bad_pixels=%llu\n",
	    tilerNS, fragmentNS, (uint64_t)bad);
	if (bad) {
		b2l_diag_record("B2L GPU: first bad x=%u y=%u got=0x%x want=0x%x\n", badX, badY, got, want);
	}
	return !bad;
}

/*
 * The UI's three kinds of layer in one pass: a textured BGRA copy, a solid
 * rectangle and a translucent layer, on a BGRA target.
 */
void
B2LMali::buildPass(bool fill)
{
	uint8_t *memory = (uint8_t *)control->getBytesNoCopy();
	uint8_t *code = memory + B2L_GPU_CODE_OFFSET;
	uint32_t *ramp = (uint32_t *)texture->getBytesNoCopy();
	uint32_t *white = ramp + B2L_GPU_TEX_BYTES / 4;
	uint32_t *pixels = (uint32_t *)target->getBytesNoCopy();
	const struct b2l_mali_target rt = { B2L_GPU_RT_VA, B2L_GPU_WIDTH, B2L_GPU_HEIGHT, B2L_GPU_STRIDE,
		B2L_GPU_PASS_CLEAR, B2L_RT_BGRA, B2L_GPU_HEAP_VA, B2L_GPU_HEAP_BYTES };
	const uint32_t one = B2L_FLOAT_ONE;
	struct b2l_mali_pass pass;

	bcopy(b2l_mali_shader_textured, code + B2L_GPU_CODE_TEXTURED, sizeof(b2l_mali_shader_textured));
	bcopy(b2l_mali_shader_solid, code + B2L_GPU_CODE_SOLID, sizeof(b2l_mali_shader_solid));
	bcopy(b2l_mali_shader_modulated, code + B2L_GPU_CODE_MODULATED, sizeof(b2l_mali_shader_modulated));
	for (uint32_t y = 0; fill && y < B2L_GPU_TEX_SIZE; y++) {
		for (uint32_t x = 0; x < B2L_GPU_TEX_SIZE; x++) {
			ramp[y * B2L_GPU_TEX_SIZE + x] = 0xff000055u | (x << 16) | (y << 8);
			white[y * B2L_GPU_TEX_SIZE + x] = 0xffffffffu;
		}
	}
	for (size_t i = 0; fill && i < B2L_GPU_RT_BYTES / 4; i++) {
		pixels[i] = B2L_GPU_SENTINEL;
	}

	b2l_mali_pass_begin(&pass, memory + B2L_GPU_PASS_OFFSET, B2L_GPU_PASS_VA, &rt);
	const struct b2l_mali_quad copy = {
		b2l_int_float(100), b2l_int_float(200), b2l_int_float(356), b2l_int_float(456),
		0, 0, one, one, { 0, 0, 0, 0 }, B2L_GPU_CODE_VA + B2L_GPU_CODE_TEXTURED, B2L_GPU_TEX_VA,
		B2L_GPU_TEX_SIZE, B2L_GPU_TEX_SIZE, B2L_GPU_TEX_SIZE * 4, B2L_FORMAT_BGRA8_UNORM,
		B2L_EQ_COPY, 0, 1, 0,
	};
	const struct b2l_mali_quad solid = {
		b2l_int_float(400), b2l_int_float(800), b2l_int_float(500), b2l_int_float(900),
		0, 0, one, one, { one, 0, 0, one }, B2L_GPU_CODE_VA + B2L_GPU_CODE_SOLID, 0, 0, 0, 0, 0,
		B2L_EQ_COPY, 2, 0, 0,
	};
	const struct b2l_mali_quad layer = {
		b2l_int_float(600), b2l_int_float(1000), b2l_int_float(856), b2l_int_float(1256),
		0, 0, one, one, { B2L_FLOAT_HALF, 0, 0, 0 }, B2L_GPU_CODE_VA + B2L_GPU_CODE_MODULATED,
		B2L_GPU_TEX_VA + B2L_GPU_TEX_BYTES, B2L_GPU_TEX_SIZE, B2L_GPU_TEX_SIZE,
		B2L_GPU_TEX_SIZE * 4, B2L_FORMAT_BGRA8_UNORM, B2L_EQ_SRC_OVER, 1, 0, 0,
	};
	b2l_mali_pass_add(&pass, &copy);
	b2l_mali_pass_add(&pass, &solid);
	b2l_mali_pass_add(&pass, &layer);

	flush_dcache64((addr64_t)(memory + B2L_GPU_PASS_OFFSET), B2L_GPU_PASS_BYTES + 4096, FALSE);
	if (fill) {
		flush_dcache64((addr64_t)ramp, 2 * B2L_GPU_TEX_BYTES, FALSE);
		flush_dcache64((addr64_t)pixels, B2L_GPU_RT_BYTES, FALSE);
	}
}

/*
 * Round 177: is it true of this GPU what b2l_mali_chain.h builds on? A whole target cleared in one colour, and behind it, in the slot's second
 * registers, in another: the second begins by itself, the state says so, and says when nothing is left; and one taken back before its turn
 * is not drawn. Some milliseconds, on the driver's own thread, once a start. Anything else than that: b2l_gpu_next stays off.
 */
static bool gB2LNextProven;

void
B2LMali::proveNext()
{
	uint8_t *const page = (uint8_t *)control->getBytesNoCopy() + B2L_GPU_PT_TABLES * 4096;
	const uint32_t js = B2L_MALI_JS0 + B2L_MALI_SLOT_FRAGMENT * B2L_MALI_JS_STRIDE, done = B2L_MALI_JOB_DONE(B2L_MALI_SLOT_FRAGMENT);
	const uint32_t failed = B2L_MALI_JOB_FAILED(B2L_MALI_SLOT_FRAGMENT);
	const uint32_t *const pixels = (const uint32_t *)target->getBytesNoCopy();
	const char *why = "not tried";
	uint32_t raw = 0, state[2] = { 0, 0 };

	/* (three times: this thread may be kept off the processor just while the second one is drawn) */
	for (unsigned tries = 0; tries < 3 && why != NULL; tries++)
	for (unsigned back = 0; back < 2; back++) {     /* the second time the second one is taken back */
		static const uint32_t colours[2][2] = { { 0xff102030u, 0xff405060u }, { 0xff708090u, 0xffa0b0c0u } };
		for (unsigned i = 0; i < 2; i++) {
			b2l_mali_clear_job(page + i * B2L_MALI_JOB_BYTES, B2L_GPU_JOB_VA + i * B2L_MALI_JOB_BYTES, B2L_GPU_RT_VA, B2L_GPU_WIDTH,
			    B2L_GPU_HEIGHT, B2L_GPU_STRIDE, colours[back][i]);
		}
		flush_dcache64((addr64_t)page, 2 * B2L_MALI_JOB_BYTES, FALSE);
		why = NULL;
		b2l_mali_start_job(&io, B2L_MALI_SLOT_FRAGMENT, B2L_GPU_JOB_VA, B2L_MALI_JS_CONFIG, 0);
		b2l_mali_slot_start(&io, B2L_MALI_SLOT_FRAGMENT, B2L_GPU_JOB_VA + B2L_MALI_JOB_BYTES, B2L_MALI_JS_CONFIG, 0);
		if (back) {
			b2l_mali_w(&io, js + B2L_MALI_JS_COMMAND_NEXT, B2L_MALI_JS_NOP);
			if ((b2l_mali_r(&io, js + B2L_MALI_JS_HEAD_NEXT_LO) | b2l_mali_r(&io, js + B2L_MALI_JS_HEAD_NEXT_HI)) == 0) {
				why = "the second could not be taken back";
			}
		}
		for (unsigned end = 0; end < 2 - back && why == NULL; end++) {
			raw = 0;
			for (uint64_t from = nowNS(); (raw & (done | failed)) == 0 && nowNS() - from < 50000000ull;) {
				raw = b2l_mali_r(&io, B2L_MALI_JOB_IRQ_RAWSTAT);
			}
			b2l_mali_w(&io, B2L_MALI_JOB_IRQ_CLEAR, done);
			state[end] = b2l_mali_r(&io, B2L_MALI_JOB_IRQ_JS_STATE) & (done | failed);
			if ((raw & (done | failed)) != done) {
				why = "one of them did not end";
			} else if ((state[end] != 0) != (end == 0 && !back)) {
				why = "the state does not tell";
			}
		}
		IODelay(back ? 2000 : 0);       /* time enough to be drawn all the same */
		if (why != NULL) {
			(void)b2l_mali_recover(&io, pt.tables_pa);
			break;
		}
		flush_dcache64((addr64_t)pixels, B2L_GPU_RT_BYTES, FALSE);
		for (size_t i = 0; i < B2L_GPU_RT_BYTES / 4 && why == NULL; i++) {
			why = pixels[i] != colours[back][back ? 0 : 1] ? "the picture is not the last one's" : NULL;
		}
		if (why != NULL) {
			break;
		}
	}
	gB2LNextProven = why == NULL;
	b2l_diag_record("B2L GPU NEXT: a chain in the slot's second registers %s%s (raw 0x%x, state 0x%x 0x%x)\n",
	    why == NULL ? "begins by itself and can be taken back" : "is not used: ", why == NULL ? "" : why, raw, state[0], state[1]);
}

void
B2LMali::runPass()
{
	buildPass(true);
	uint64_t begin = nowNS();
	uint32_t status = b2l_mali_run_job(&io, B2L_MALI_SLOT_TILER,
	    B2L_GPU_PASS_VA + B2L_MALI_PASS_DRAWS, 2000000);
	uint64_t tilerNS = nowNS() - begin;
	if (status != 1) {
		b2l_diag_record("B2L GPU: tiler job status=0x%x\n", status);
		reportFault(0);
		return;
	}
	begin = nowNS();
	status = b2l_mali_run_job(&io, B2L_MALI_SLOT_FRAGMENT,
	    B2L_GPU_PASS_VA + B2L_MALI_PASS_FRAGMENT, 2000000);
	uint64_t fragmentNS = nowNS() - begin;
	if (status != 1) {
		b2l_diag_record("B2L GPU: fragment job status=0x%x\n", status);
		reportFault(0);
		return;
	}
	if (checkPass(tilerNS, fragmentNS)) {
		selfTestPassed = true;
		b2l_diag_record("B2L GPU: self test passed\n");
		proveNext();
	}
}

void
B2LMali::selfTest()
{
	if (!readPowerDomain() || !identify()) {
		return;
	}
	if (!allocate() || !buildAddressSpace()) {
		return;
	}
	if (!b2l_mali_soft_reset(&io)) {
		b2l_diag_record("B2L GPU: soft reset timed out\n");
		return;
	}
	const char *failed = b2l_mali_power_on(&io);
	if (failed) {
		b2l_diag_record("B2L GPU: %s power-on timed out\n", failed);
		b2l_mali_power_off(&io);
		return;
	}
	b2l_diag_record("B2L GPU: cores ready shader=0x%x\n", b2l_mali_r(&io, B2L_MALI_SHADER_READY));
	measureClock();
	if (b2l_mali_set_as0(&io, pt.tables_pa)) {
		runTests();
	} else {
		b2l_diag_record("B2L GPU: address space update timed out\n");
	}
	b2l_mali_power_off(&io);
}

void
B2LMali::teardown()
{
	OSSafeReleaseNULL(control);
	OSSafeReleaseNULL(target);
	OSSafeReleaseNULL(heap);
	OSSafeReleaseNULL(texture);
}

void
B2LMali::threadMain(void *owner, wait_result_t result __unused)
{
	B2LMali *self = (B2LMali *)owner;

	IOSleep(B2L_GPU_START_DELAY_MS);
	self->selfTest();
	self->teardown();
	/* Round 125: ACPM here and not at the first client of the GPU, for the thread
	 * it starts: the CPU and memory clocks follow the load from now on, GPU or not.
	 * runtimeBegin finds the mailbox mapped and leaves it alone. */
	self->lockRuntime();
	if (self->acpmMailbox == NULL) {
		self->acpmStart();
	}
	IOLockUnlock(self->runtimeLock);
	if (self->selfTestPassed) {
		self->lockRuntime();
		self->interruptAttach();
		self->runtimeReady = true;
		IOLockUnlock(self->runtimeLock);
		self->setProperty(kIOUserClientClassKey, "B2LMaliUserClient");
		self->registerService();
		b2l_metal_publish(self);   /* S10 port: Metal M1, boot argument b2l_metal */
	}
	b2l_diag_record("B2L GPU: stage finished\n");
	self->release();
	thread_terminate(current_thread());
}

/*
 * Round 126 (boot 126): only the tables written since the last time. This
 * cleaned all of them, 6 MB with 1500 in use, for every object made or freed:
 * with boCreate and unmapRange above it, more than a third of the kernel time
 * sampled in backboardd, and all of it with the runtime lock held.
 */
void
B2LMali::flushTables()
{
	uint8_t *tables = (uint8_t *)runtimeTables->getBytesNoCopy();
	unsigned first = 0, count;

	while ((count = b2l_mali_pt_dirty_next(&pt, &first)) != 0) {
		flush_dcache64((addr64_t)(tables + (uint64_t)first * 4096), count * 4096, FALSE);
	}
}

bool
B2LMali::runtimeBegin()
{
	IOByteCount length = 0;

	kernelPass = kernelCode = -1;   /* S10 port: buffers[] starts empty */
	if (bos == NULL) {
		bos = IONewZero(b2l_mali_bo, B2L_MALI_MAX_BOS);
	}
	if (boPages == NULL) {
		boPages = (uint64_t *)IOMallocData(B2L_RT_BO_PAGES / 8);
	}
	if (bos == NULL || boPages == NULL) {
		return false;
	}
	bzero(boPages, B2L_RT_BO_PAGES / 8);
	boBytes = 0;
	boFirstFree = 0;

	/* Round 116: as many tables as contiguous memory allows, down to the 1024 of before. */
	static const unsigned tries[3] = { B2L_RT_TABLES, 2048, B2L_RT_TABLES_LEAST };
	OSSafeReleaseNULL(runtimeTables);
	for (unsigned i = 0; i < 3 && runtimeTables == NULL; i++) {
		rtTables = tries[i];
		runtimeTables = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task,
		    kIOMemoryPhysicallyContiguous | kIODirectionInOut, rtTables * 4096, B2L_GPU_ADDRESS_MASK);
	}
	runtimeHeap = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, kIODirectionInOut,
	    B2L_RT_HEAP_BYTES, 4096);
	if (runtimeTables == NULL || runtimeHeap == NULL) {
		return false;
	}
	b2l_diag_record("B2L GPU BO: %u page tables (%u MiB contiguous), objects at 0x%llx-0x%llx then 0x%llx-0x%llx, "
	    "at most %llu MiB resident\n", rtTables, rtTables / 256, B2L_RT_BO_VA, B2L_RT_BO_END, B2L_RT_BO_HIGH_VA,
	    B2L_RT_BO_HIGH_END, B2L_RT_BO_LIMIT >> 20);
	addr64_t tables_pa = runtimeTables->getPhysicalSegment(0, &length, kIOMemoryMapperNone);
	if (!tables_pa || length < rtTables * 4096ull ||
	    !b2l_mali_pt_init(&pt, (uint64_t *)runtimeTables->getBytesNoCopy(), tables_pa, rtTables) ||
	    !mapMemory(runtimeHeap, B2L_RT_HEAP_VA, B2L_RT_HEAP_BYTES, false)) {
		return false;
	}
	flushTables();
	/* (backboardd may start again in the dark) */
	if ((block.off && !blockPower(true)) || !b2l_mali_soft_reset(&io)) {
		return false;
	}
	coresOn = false;
	if (idleCall == NULL) {
		idleCall = thread_call_allocate(&B2LMali::idleExpired, this);
	}
	if (acpmMailbox == NULL) {
		acpmStart();
	}
	return idleCall != NULL;
}

uint32_t
B2LMali::acpmRead(void *ctx, uint32_t offset)
{
	return ((B2LMali *)ctx)->acpmSramBase[offset / 4];
}

void
B2LMali::acpmWrite(void *ctx, uint32_t offset, uint32_t value)
{
	((B2LMali *)ctx)->acpmSramBase[offset / 4] = value;
	__builtin_arm_dsb(15);
}

void
B2LMali::acpmMailboxWrite(void *ctx, uint32_t offset, uint32_t value)
{
	((B2LMali *)ctx)->acpmMailboxBase[offset / 4] = value;
	__builtin_arm_dsb(15);
}

/*
 * Ask ACPM for a rate; under runtimeLock. False when no reply came, or when
 * one did not a moment ago and it is not time to ask again (b2l_mali_ask.h).
 * After that the rate is not known: the firmware may have done what it was
 * asked all the same.
 */
bool
B2LMali::setRate(uint32_t domain, uint32_t khz)
{
	if (!acpmReady || !b2l_ask_due(&clockAsk, nowNS())) {
		return false;
	}
	if (b2l_ask_heard(&clockAsk, b2l_acpm_set_rate(&acpm, &acpmDvfs, domain, khz), nowNS())) {
		return true;
	}
	acpmReady = !b2l_ask_over(&clockAsk);
	b2l_diag_record("B2L ACPM: domain %u, %u kHz: no reply, %u in a row; %s\n", domain, khz, clockAsk.lost,
	    acpmReady ? "asked again after a pause" : "the clocks are left alone from now on");
	return false;
}

bool
B2LMali::setCluster(unsigned cluster, uint32_t khz)
{
	lockRuntime();
	const bool answered = setRate(b2l_cpu_clusters[cluster].domain, khz);
	IOLockUnlock(runtimeLock);
	return answered;
}

/* Bytes per second a kernel memcpy reaches; the best of three 8 MiB runs. */
static uint64_t
b2l_copy_bandwidth(void *from, void *to)
{
	uint64_t best = 0;

	for (int run = 0; run < 3; run++) {
		uint64_t began = mach_absolute_time();
		memcpy(to, from, B2L_MIF_TEST_BYTES);
		uint64_t ns = 0;
		absolutetime_to_nanoseconds(mach_absolute_time() - began, &ns);
		uint64_t rate = ns ? (uint64_t)B2L_MIF_TEST_BYTES * 2 * 1000000000ull / ns : 0;
		best = rate > best ? rate : best;
	}
	return best;
}

/*
 * Nanoseconds a processor waits for one line of memory: a walk through 8 MiB where
 * each line says which is next (x to 4213x + 2531 modulo their number goes through
 * all of them), so nothing is fetched ahead. A copy is measured in how much, and
 * programs that follow pointers, as iOS's do, wait for this instead. The best of three.
 */
static uint64_t
b2l_load_latency(void *buffer)
{
	const uint32_t lines = B2L_MIF_TEST_BYTES / 64, steps = lines / 2;
	volatile uint32_t *word = (volatile uint32_t *)buffer;
	uint64_t best = ~0ull;

	static_assert((B2L_MIF_TEST_BYTES / 64 & (B2L_MIF_TEST_BYTES / 64 - 1)) == 0, "the walk needs a power of two");
	for (uint32_t i = 0; i < lines; i++) {
		word[i * 16] = (i * 4213u + 2531u) & (lines - 1);
	}
	for (int run = 0; run < 3; run++) {
		uint32_t at = (uint32_t)run * (lines / 3);
		const uint64_t began = mach_absolute_time();
		for (uint32_t i = 0; i < steps; i++) {
			at = word[at * 16];
		}
		uint64_t ns = 0;
		absolutetime_to_nanoseconds(mach_absolute_time() - began, &ns);
		best = ns < best ? ns : best;
	}
	return (best + steps / 2) / steps;
}

/*
 * The memory clock: measure a copy, ask ACPM for Android's boot rate, measure
 * again. The two figures say whether the request did anything, since a rate read
 * returns 0. The display copy ran at about 5 GB/s in 0144, far under LPDDR4X.
 */
void
B2LMali::memoryClock()
{
	int khz = B2L_MIF_KHZ;
	PE_parse_boot_argn("b2l_mif_khz", &khz, sizeof(khz));
	if (khz <= 0) {
		b2l_diag_record("B2L ACPM: memory clock left alone\n");
		return;
	}
	void *from = IOMalloc(B2L_MIF_TEST_BYTES), *to = IOMalloc(B2L_MIF_TEST_BYTES);
	if (from == NULL || to == NULL) {
		if (from) IOFree(from, B2L_MIF_TEST_BYTES);
		if (to) IOFree(to, B2L_MIF_TEST_BYTES);
		return;
	}
	memset(from, 0x5a, B2L_MIF_TEST_BYTES);
	uint64_t before = b2l_copy_bandwidth(from, to);
	b2l_diag_record("B2L ACPM: copy %llu MB/s and %llu ns a load before, asking mif %d kHz\n", before >> 20, b2l_load_latency(to), khz);
	IOSleep(B2L_GPU_LOG_DRAIN_MS);
	lockRuntime();
	int answered = acpmReady && b2l_acpm_set_rate(&acpm, &acpmDvfs, B2L_DVFS_MIF, (uint32_t)khz);
	if (answered) {
		mifKHz = memoryFullKHz = (uint32_t)khz;
	}
	IOLockUnlock(runtimeLock);
	uint64_t after = b2l_copy_bandwidth(from, to);
	b2l_diag_record("B2L ACPM: mif reply=%d, copy %llu MB/s and %llu ns a load after\n", answered, after >> 20, b2l_load_latency(to));
	khz = B2L_INT_KHZ;
	PE_parse_boot_argn("b2l_int_khz", &khz, sizeof(khz));
	if (khz > 0) {
		lockRuntime();
		answered = acpmReady && b2l_acpm_set_rate(&acpm, &acpmDvfs, B2L_DVFS_INT, (uint32_t)khz);
		IOLockUnlock(runtimeLock);
		after = b2l_copy_bandwidth(from, to);
		b2l_diag_record("B2L ACPM: int %d kHz reply=%d, copy %llu MB/s and %llu ns a load after\n", khz, answered, after >> 20,
		    b2l_load_latency(to));
	}
	IOFree(from, B2L_MIF_TEST_BYTES);
	IOFree(to, B2L_MIF_TEST_BYTES);
}

/* Round 124: until when a touch keeps the CPUs up. Called from the touch driver's
 * thread at every event; only the first one of a run wakes the clusters' thread. */
extern "C" uint32_t b2l_fb_still_ms(void);      /* B2LFramebuffer.cpp */
static IOLock *gB2LBoostLock;
static uint64_t gB2LTouchedUntil;               /* ns of mach_absolute_time, as nowNS */
extern "C" void
b2l_cpu_touch_boost(void)
{
	if (gB2LBoostLock == NULL) {
		return;
	}
	uint64_t now = 0;
	absolutetime_to_nanoseconds(mach_absolute_time(), &now);
	IOLockLock(gB2LBoostLock);
	if (now >= gB2LTouchedUntil) {
		IOLockWakeup(gB2LBoostLock, &gB2LTouchedUntil, true);
	}
	__atomic_store_n(&gB2LTouchedUntil, now + B2L_CPU_TOUCH_NS, __ATOMIC_RELAXED);
	IOLockUnlock(gB2LBoostLock);
}

/* Round 171: how long ago a finger or a key was last there, in ms, for the Wi-Fi radio (b2l_wifi_diag.c). */
extern "C" uint32_t
b2l_touched_ms_ago(void)
{
	const uint64_t until = __atomic_load_n(&gB2LTouchedUntil, __ATOMIC_RELAXED);
	uint64_t now = 0;

	absolutetime_to_nanoseconds(mach_absolute_time(), &now);
	const uint64_t ms = until == 0 || now + B2L_CPU_TOUCH_NS < until ? 0 : (now + B2L_CPU_TOUCH_NS - until) / NSEC_PER_MSEC;
	return until == 0 ? UINT32_MAX : ms > UINT32_MAX ? UINT32_MAX : (uint32_t)ms;
}

/* The GPU's cores come on: a picture begins. If the processors are at their lowest clocks their thread is told now, and does
 * not find out at its next look. Under runtimeLock, which that thread never asks for with its own lock held. */
static bool gB2LCpusCalm;
static void
b2l_cpu_picture_begins(void)
{
	__atomic_thread_fence(__ATOMIC_SEQ_CST);        /* coresOn is out before gB2LCpusCalm is read; the thread does it the other way round */
	if (!__atomic_load_n(&gB2LCpusCalm, __ATOMIC_RELAXED) || gB2LBoostLock == NULL) {
		return;
	}
	IOLockLock(gB2LBoostLock);
	IOLockWakeup(gB2LBoostLock, &gB2LTouchedUntil, true);
	IOLockUnlock(gB2LBoostLock);
}

/*
 * The CPUs run fast only under load: left high, an idle phone reached 80 C in 0139.
 * Under load the big cores heat far faster than the rest, so they alone step down
 * when hot. Any sensor past the higher mark stops the boost until it cools, and a
 * lost sensor ends it.
 */
void
B2LMali::clusterBoost()
{
	int enabled = 1;
	PE_parse_boot_argn("b2l_cpu_boost", &enabled, sizeof(enabled));
	lockRuntime();
	bool ready = acpmReady && tmuReady;
	IOLockUnlock(runtimeLock);
	if (!ready) {
		b2l_diag_record("B2L ACPM: CPU clocks left alone, no sensors\n");
		return;
	}
	memoryClock();
	struct b2l_acpm_load load = { 0, 0 };
	/* Boot 62: 4.4 h of standby read 16-17 % load (the touch reads and a profiler),
	 * just over B2L_CPU_LOAD_UP, so the standby rates hardly ever held. With the
	 * display off the lift to boot rates takes a load of its own. */
	struct b2l_acpm_load standbyLoad = { 0, 0 };
	struct b2l_acpm_load one[B2L_CPU_CLUSTERS] = {}, some[B2L_CPU_CLUSTERS] = {}, car[B2L_CPU_CLUSTERS] = {};
	struct b2l_acpm_calm calm = {};
	struct b2l_acpm_drawing drawing = {};
	struct b2l_cores_rule cores = {};
	unsigned bigStep = 0, told = 0;
	int holding = 0;
	bool wasStandby = false, touched = false, blind = false;
	unsigned changes = 0, reads = 0, percent = 0, touches = 0;
	uint32_t busiest[B2L_CPU_CLUSTERS] = {};
	uint32_t rates[B2L_CPU_CLUSTERS];

	for (unsigned i = 0; i < B2L_CPU_CLUSTERS; i++) {
		rates[i] = b2l_cpu_clusters[i].boot_khz;
	}
	uint64_t busy[B2L_CPU_SLOTS] = {}, idle[B2L_CPU_SLOTS] = {};
	uint64_t up[B2L_CPU_CLUSTERS] = {};     /* ns over the boot rate since the last line, and what it is a part of */
	uint64_t top[B2L_CPU_CLUSTERS] = {};    /* and at the fastest (round 175) */
	uint64_t low = 0;                       /* ns at the lowest with the display on */
	int calmly = 1, carly = 1, tops = 1, cool = 0;

	PE_parse_boot_argn("b2l_cpu_top", &tops, sizeof(tops));
	PE_parse_boot_argn("b2l_cpu_calm", &calmly, sizeof(calmly));
	PE_parse_boot_argn("b2l_cpu_car", &carly, sizeof(carly));

	b2l_cpu_load_each(busy, idle, B2L_CPU_SLOTS);
	uint64_t sampled = nowNS(), warmth = sampled, reported = sampled, passed = sampled;
	if (gB2LBoostLock == NULL) {
		gB2LBoostLock = IOLockAlloc();
	}
	for (;;) {
		const uint64_t every = wasStandby ? B2L_CPU_STANDBY_POLL_MS : B2L_CPU_POLL_MS;
		if (gB2LBoostLock != NULL) {
			IOLockLock(gB2LBoostLock);
			if ((touched || nowNS() >= gB2LTouchedUntil) && !(calm.on && coresOn)) {
				uint64_t deadline;
				clock_interval_to_deadline((uint32_t)every, kMillisecondScale, &deadline);
				IOLockSleepDeadline(gB2LBoostLock, &gB2LTouchedUntil, deadline, THREAD_UNINT);
			}
			const bool now = nowNS() < gB2LTouchedUntil;
			touches += now && !touched;
			touched = now;
			IOLockUnlock(gB2LBoostLock);
		} else {
			IOSleep((unsigned)every);
		}
		const uint64_t pass = nowNS();
		for (unsigned i = 0; i < B2L_CPU_CLUSTERS; i++) {
			up[i] += rates[i] > b2l_cpu_clusters[i].boot_khz ? pass - passed : 0;
			top[i] += rates[i] > b2l_cpu_clusters[i].boost_khz ? pass - passed : 0;
		}
		low += calm.on ? pass - passed : 0;
		const uint64_t looked = passed;
		passed = pass;
		blockRests();
		bool measured = false;
		/* A touch wakes this thread early: too short a time to measure a load. */
		if (nowNS() - sampled >= every * 750000ull) {
			uint64_t nowBusy[B2L_CPU_SLOTS] = {}, nowIdle[B2L_CPU_SLOTS] = {}, used = 0, total = 0;
			const unsigned cpus = b2l_cpu_load_each(nowBusy, nowIdle, B2L_CPU_SLOTS);
			for (unsigned i = 0; i < cpus; i++) {
				used += nowBusy[i] - busy[i];
				total += nowBusy[i] - busy[i] + nowIdle[i] - idle[i];
			}
			if (total != 0) {
				percent = (unsigned)(used * 100 / total);
				measured = true;
				/* (at the lowest clocks the same work is a larger part of the time: counted as it would be at the boot rates) */
				b2l_acpm_load_step(&load, calm.on ? b2l_acpm_at_boot(percent, rates[0], b2l_cpu_clusters[0].boot_khz) : percent,
				    B2L_CPU_LOAD_UP, B2L_CPU_LOAD_DOWN, B2L_CPU_QUIET_POLLS);
				b2l_acpm_load_step(&standbyLoad, percent, B2L_CPU_STANDBY_UP, B2L_CPU_STANDBY_DOWN, B2L_CPU_STANDBY_QUIET);
				for (unsigned i = 0; i < B2L_CPU_CLUSTERS; i++) {
					busiest[i] = b2l_acpm_busiest(busy, idle, nowBusy, nowIdle, cpus, b2l_cpu_clusters[i].cpus);
					const uint32_t its = calm.on ? b2l_acpm_at_boot(busiest[i], rates[i], b2l_cpu_clusters[i].boot_khz) : busiest[i];
					b2l_acpm_load_step(&one[i], its, B2L_CPU_ONE_UP, B2L_CPU_ONE_DOWN, B2L_CPU_ONE_QUIET);
					b2l_acpm_load_step(&some[i], its, B2L_CPU_ONE_SOME, B2L_CPU_ONE_LITTLE, B2L_CPU_ONE_QUIET);
					b2l_acpm_load_step(&car[i], its, B2L_CPU_ONE_UP, B2L_CPU_ONE_DOWN, B2L_CPU_CAR_QUIET);
				}
				memcpy(busy, nowBusy, sizeof(busy));
				memcpy(idle, nowIdle, sizeof(idle));
				sampled = nowNS();
			}
		}
		if (nowNS() - warmth >= B2L_CPU_TEMP_NS) {
			warmth = nowNS();
			int temperatures[B2L_TMU_COUNT], hottest = -1, lost = 0;
			lockRuntime();
			readTemperatures(temperatures);
			IOLockUnlock(runtimeLock);
			for (unsigned i = 0; i < B2L_TMU_COUNT; i++) {
				lost |= temperatures[i] < 0;
				hottest = temperatures[i] > hottest ? temperatures[i] : hottest;
			}
			/* Round 144: no boost while a sensor does not answer, and only so long: the reading
			 * goes on, after a pause that grows (readTemperatures). */
			if ((lost != 0) != blind) {
				blind = lost != 0;
				b2l_diag_record("B2L ACPM: %s\n", blind ? "sensor lost, CPUs back at boot clocks until it answers" :
				    "the sensors answer again");
			}
			if (!blind) {
				bigStep = b2l_acpm_big_step(bigStep, temperatures[B2L_TMU_BIG], B2L_CPU_BIG_FIRST_C, B2L_CPU_BIG_PER_C, B2L_BIG_STEPS);
			}
			int cell = INT32_MIN;
			(void)b2l_battery_temperature_centi(&cell);
			cool = b2l_acpm_cool(cool, blind ? -1 : hottest, cell);
			int hold = blind ? holding : b2l_acpm_thermal_hold(holding, hottest, B2L_CPU_ALL_HOT_C, B2L_CPU_ALL_COOL_C);
			if (hold != holding) {
				b2l_diag_record("B2L ACPM: hottest %d C, CPUs %s\n", hottest, hold ? "held at boot clocks" : "released");
				holding = hold;
			}
			if (++reads % B2L_CPU_REPORT_READS == 0 && passed - reported >= (b2l_report_apart(1) - 1) * 1000000000ull) {
				b2l_diag_record("B2L ACPM: cpu big %d mid %d little %d g3d %d C load %u%% big %u kHz changes=%u holding=%d "
				    "busiest %u %u %u%% mid %u little %u kHz touches=%u raised %llu %llu %llu%% of %llu s, at the lowest with the "
				    "display on %llu%%, at the fastest %llu %llu%%, weak %d\n",
				    temperatures[B2L_TMU_BIG], temperatures[B2L_TMU_MID], temperatures[B2L_TMU_LITTLE],
				    temperatures[B2L_TMU_G3D], percent, rates[B2L_CPU_CLUSTERS - 1], changes, holding,
				    busiest[2], busiest[1], busiest[0], rates[1], rates[0], touches,
				    up[2] * 100 / (passed - reported + 1), up[1] * 100 / (passed - reported + 1),
				    up[0] * 100 / (passed - reported + 1), (passed - reported) / 1000000000ull, low * 100 / (passed - reported + 1),
				    top[1] * 100 / (passed - reported + 1), top[0] * 100 / (passed - reported + 1), b2l_battery_weak());
				memset(up, 0, sizeof(up));
				memset(top, 0, sizeof(top));
				low = 0;
				reported = passed;
			}
		}
		/* Display off: standby rates, and boot rates at most under load. Round 147: not while the phone draws for another
		 * display, which would get 520 MHz to draw and encode with: then as with its own display on. */
		const bool dark = b2l_fb_display_is_off(), drew = drawing.on;
		b2l_acpm_drawing_step(&drawing, dark, gB2LChainEndNS >= looked, B2L_CPU_DRAWN_QUIET);
		if (drawing.on && __atomic_load_n(&gB2LDarkScreenNS, __ATOMIC_RELAXED) >= looked) {
			__atomic_store_n(&gB2LDarkDrewAt, mach_absolute_time(), __ATOMIC_RELAXED);
		}
		bool standby = enabled && dark && !drawing.on;
		if (standby != wasStandby) {
			if (drawing.on == drew || told++ < 40) {
				b2l_diag_record("B2L ACPM: display %s%s, CPUs %s\n", dark ? "off" : "on",
				    drawing.on ? " and drawing for another one" : dark && drew ? ", nothing drawn any more" : "",
				    standby ? "at standby clocks, no boost" : "back to load-driven clocks");
			}
			wasStandby = standby;
		}
		/* Before the clusters: whoever draws or works waits for the memory too. displayMemory follows the panel. */
		const bool film = b2l_mfc_heavy();              /* round 177: 4K and 60 a second read and write 3 GB of it a second */
		sleepMemory(drawing.on || standbyLoad.boosted || film);
		const bool still = enabled && !dark && !touched && !load.boosted && !one[0].boosted && !one[1].boosted && !one[2].boosted &&
		    b2l_fb_still_ms() >= B2L_MIF_STILL_AFTER_MS && !film && !b2l_camera_streams();    /* (its DMA writes 730 MB/s that cannot wait) */
		stillMemory(still);
		displayLook(still);
		/* Round 177: where a slower memory would be felt by somebody else than the GPU, it is at its highest. */
		memoryLook(enabled && !dark && !touched && !load.boosted && !one[0].boosted && !one[1].boosted && !one[2].boosted && !drawing.on &&
		    !b2l_camera_streams() && !__atomic_load_n(&gB2LVideoOn, __ATOMIC_RELAXED) && b2l_mfc_encoded_ms_ago() > 2000);
		/* Round 171: the same picture, and the processors with next to nothing to do: their lowest clocks. */
		const uint32_t most = busiest[0] > busiest[1] ? busiest[0] : busiest[1];
		(void)b2l_acpm_calm_step(&calm, calmly != 0 && enabled && !dark && !touched && !coresOn &&
		    b2l_fb_still_ms() >= B2L_MIF_STILL_AFTER_MS, measured, most > busiest[2] ? most : busiest[2], B2L_CPU_CALM_FEW,
		    B2L_CPU_CALM_MANY, B2L_CPU_CALM_LOOKS);
		__atomic_store_n(&gB2LCpusCalm, calm.on != 0, __ATOMIC_RELAXED);
		__atomic_thread_fence(__ATOMIC_SEQ_CST);        /* before coresOn is looked at again (b2l_cpu_picture_begins) */
		/* Round 149 (b2l_cores.h): the four larger ones without power while there is nothing for them; back before the rates. */
		b2l_cores_want(b2l_cores_step(&cores, standby && panelSleeps && !standbyLoad.boosted));
		const bool forCar = carly != 0 && drawing.on;
		for (unsigned i = 0; i < B2L_CPU_CLUSTERS; i++) {
			uint32_t want = b2l_cpu_clusters[i].boot_khz;
			if (standby) {
				want = standbyLoad.boosted ? b2l_cpu_clusters[i].boot_khz : b2l_cpu_clusters[i].standby_khz;
			} else {
				const enum b2l_acpm_level level = b2l_acpm_level(enabled && !holding && !blind, calm.on,
				    touched && b2l_cpu_clusters[i].touch, load.boosted && !forCar, some[i].boosted,
				    forCar ? car[i].boosted : one[i].boosted);
				if (level == B2L_ACPM_BOOST) {
					const struct b2l_acpm_clocks its = { b2l_cpu_clusters[i].boot_khz,
					    i == B2L_CPU_CLUSTERS - 1 ? b2l_big_steps[bigStep] : b2l_cpu_clusters[i].boost_khz,
					    tops != 0 ? b2l_cpu_clusters[i].top_khz : 0 };
					want = b2l_acpm_raised(&its, i == 0, one[i].boosted, cool, forCar, dark, b2l_low_power(), b2l_battery_weak());
				} else if (level == B2L_ACPM_LOWEST) {
					want = b2l_cpu_clusters[i].standby_khz;
				}
			}
			if (want != rates[i] && !(i == B2L_CPU_CLUSTERS - 1 && b2l_cores_big_away())) {
				if (!setCluster(i, want)) {
					if (!acpmReady) {
						return;         /* eight lost in a row: nobody is there */
					}
					rates[i] = 0;           /* not known: asked for again after a pause */
					continue;
				}
				rates[i] = want;
				changes++;
			}
		}
	}
}

void
B2LMali::clusterMain(void *owner, wait_result_t result __unused)
{
	B2LMali *self = (B2LMali *)owner;

	self->clusterBoost();
	self->release();
	thread_terminate(current_thread());
}

/* All of them, -1 each when one does not answer or it is not time to ask again; under runtimeLock. */
void
B2LMali::readTemperatures(int *temperatures)
{
	bool answered = b2l_ask_due(&sensorAsk, nowNS());

	if (answered) {
		for (unsigned i = 0; i < B2L_TMU_COUNT && answered; i++) {
			temperatures[i] = b2l_acpm_read_temp(&acpm, &acpmTmu, i);
			answered = temperatures[i] >= 0;
		}
		b2l_ask_heard(&sensorAsk, answered, nowNS());
		for (unsigned i = 0; i < B2L_TMU_COUNT && answered; i++) {
			__atomic_store_n(&gB2LChipTemperatures[i], temperatures[i], __ATOMIC_RELAXED);
		}
		if (answered) {
			__atomic_store_n(&gB2LChipTemperaturesAt, nowNS(), __ATOMIC_RELEASE);
		}
	}
	for (unsigned i = 0; i < B2L_TMU_COUNT && !answered; i++) {
		temperatures[i] = -1;
	}
}

/* Find the channels and log what the firmware reports. No clock is changed. */
void
B2LMali::acpmStart()
{
	int requested = B2L_GPU_BOOST_KHZ;
	PE_parse_boot_argn("b2l_gpu_khz", &requested, sizeof(requested));
	if (requested <= 0 || requested > B2L_GPU_MAX_KHZ) {
		b2l_diag_record("B2L ACPM: not used (b2l_gpu_khz=%d)\n", requested);
		return;
	}
	IOMemoryDescriptor *d = IOMemoryDescriptor::withPhysicalAddress(B2L_ACPM_MAILBOX, B2L_ACPM_MAILBOX_BYTES, kIODirectionInOut);
	acpmMailbox = d ? d->map(kIOMapInhibitCache) : NULL;
	OSSafeReleaseNULL(d);
	d = IOMemoryDescriptor::withPhysicalAddress(B2L_ACPM_SRAM, B2L_ACPM_SRAM_BYTES, kIODirectionInOut);
	acpmSram = d ? d->map(kIOMapInhibitCache) : NULL;
	OSSafeReleaseNULL(d);
	if (acpmMailbox == NULL || acpmSram == NULL) {
		b2l_diag_record("B2L ACPM: map failed\n");
		return;
	}
	acpmMailboxBase = (volatile uint32_t *)acpmMailbox->getVirtualAddress();
	acpmSramBase = (volatile uint32_t *)acpmSram->getVirtualAddress();
	acpm = { this, acpmRead, acpmWrite, acpmMailboxWrite, acpmDelay };

	b2l_diag_record("B2L ACPM: reading channel table\n");
	int temperatures[B2L_TMU_COUNT] = { -1, -1, -1, -1, -1 };
	if (b2l_acpm_open(&acpm, B2L_ACPM_CHANNEL_TMU, &acpmTmu)) {
		readTemperatures(temperatures);
		if (temperatures[B2L_TMU_G3D] <= 0) {
			b2l_diag_record("B2L ACPM: tmu init reply=%d\n", b2l_acpm_tmu_init(&acpm, &acpmTmu));
			readTemperatures(temperatures);
		}
	}
	tmuReady = temperatures[B2L_TMU_G3D] > 0 && temperatures[B2L_TMU_G3D] < 125;
	b2l_diag_record("B2L ACPM: temp big=%d mid=%d little=%d g3d=%d isp=%d guard=%d\n", temperatures[0], temperatures[1],
	    temperatures[2], temperatures[3], temperatures[4], tmuReady);

	if (!b2l_acpm_open(&acpm, B2L_ACPM_CHANNEL_DVFS, &acpmDvfs)) {
		b2l_diag_record("B2L ACPM: no DVFS channel\n");
		return;
	}
	b2l_diag_record("B2L ACPM: dvfs channel len=%u elem=%u queue tx %u/%u rx %u/%u\n", acpmDvfs.len, acpmDvfs.elem,
	    acpmRead(this, acpmDvfs.tx_rear), acpmRead(this, acpmDvfs.tx_front), acpmRead(this, acpmDvfs.rx_rear),
	    acpmRead(this, acpmDvfs.rx_front));
	static const char *const names[] = { "mif", "int", "cl0", "cl1", "cl2", "npu", "disp", "score", "aud", "cp", "g3d" };
	gpuBaseKHz = B2L_GPU_BOOT_KHZ;
	for (unsigned i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
		uint32_t reply[4];
		int answered = b2l_acpm_get_rate(&acpm, &acpmDvfs, i, reply);
		b2l_diag_record("B2L ACPM: %s reply=%d %u kHz (%x %x %x)\n", names[i], answered, reply[1], reply[0], reply[2], reply[3]);
		if (answered && i == B2L_DVFS_G3D && reply[1] != 0) {
			gpuBaseKHz = reply[1];
		}
	}
	b2l_diag_record("B2L ACPM: dvfs queue tx %u/%u rx %u/%u\n", acpmRead(this, acpmDvfs.tx_rear), acpmRead(this, acpmDvfs.tx_front),
	    acpmRead(this, acpmDvfs.rx_rear), acpmRead(this, acpmDvfs.rx_front));
	gpuRateKHz = gpuBaseKHz;
	gpuBoostKHz = (uint32_t)requested;
	PE_parse_boot_argn("b2l_gpu_ease", &gB2LEaseOn, sizeof(gB2LEaseOn));
	PE_parse_boot_argn("b2l_gpu_car_rest", &gB2LCarRest, sizeof(gB2LCarRest));
	if (!tmuReady && gpuBoostKHz > B2L_GPU_UNGUARDED_KHZ) {
		gpuBoostKHz = B2L_GPU_UNGUARDED_KHZ;
	}
	acpmReady = true;
	pmicReady = b2l_acpm_open(&acpm, B2L_ACPM_CHANNEL_PMIC, &acpmPmic) != 0;
	b2l_diag_record("B2L ACPM: PMIC channel %u %s (len=%u elem=%u)\n", B2L_ACPM_CHANNEL_PMIC,
	    pmicReady ? "open" : "not usable", acpmPmic.len, acpmPmic.elem);

	thread_t thread;
	retain();
	if (kernel_thread_start(&B2LMali::clusterMain, this, &thread) != KERN_SUCCESS) {
		release();
		return;
	}
	thread_set_thread_name(thread, "b2l clocks"); b2l_light_thread(thread);
	thread_deallocate(thread);
}

void
B2LMali::gpuClock(bool busy)
{
	if (!acpmReady) {
		return;
	}
	uint32_t most = gpuBlind && gpuBoostKHz > B2L_GPU_UNGUARDED_KHZ ? B2L_GPU_UNGUARDED_KHZ : gpuBoostKHz;
	if (heatStep > 0 && heatStep < B2L_GPU_HEAT_LAST && b2lGpuHeat[heatStep] < most) {
		most = b2lGpuHeat[heatStep];
	}
	const int weak = b2l_battery_weak();
	if (most > B2L_GPU_SAVING_KHZ && (b2l_low_power() || weak == 1) && !b2l_fb_display_is_off()) {
		most = B2L_GPU_SAVING_KHZ;
	}
	if (weak >= 2 && most > B2L_GPU_WEAK_KHZ) {
		most = B2L_GPU_WEAK_KHZ;
	}
	if (most > b2l_ease_khz[gB2LEase.step]) {
		most = b2l_ease_khz[gB2LEase.step];     /* round 176: little to do */
	}
	uint32_t want = busy && heatStep < B2L_GPU_HEAT_LAST ? most : gpuBaseKHz;
	if (want == gpuRateKHz || !b2l_ask_due(&clockAsk, nowNS())) {
		return;
	}
	gpuRateKHz = setRate(B2L_DVFS_G3D, want) ? want : 0;
}

/* Called between jobs. Over the limit, stay at the boot level until it cools. */
void
B2LMali::checkTemperature()
{
	uint64_t now = nowNS();

	if (!acpmReady || !tmuReady || now - lastTemperatureNS < (heatStep != 0 ? B2L_GPU_TEMP_HOT_NS : B2L_GPU_TEMP_EVERY_NS) || !b2l_ask_due(&sensorAsk, now)) {
		return;
	}
	lastTemperatureNS = now;
	int g3d = b2l_acpm_read_temp(&acpm, &acpmTmu, B2L_TMU_G3D);
	b2l_ask_heard(&sensorAsk, g3d >= 0, nowNS());
	if ((g3d < 0) != gpuBlind) {
		gpuBlind = g3d < 0;
		b2l_diag_record("B2L ACPM: %s\n", gpuBlind ? "the GPU's sensor lost, its clock capped until it answers" :
		    "the GPU's sensor answers again");
	}
	if (gpuBlind) {
		gpuClock(true);         /* down to what may run without a temperature, now and not at the next pause */
		return;
	}
	const unsigned step = b2l_acpm_heat_step(heatStep, g3d, B2L_GPU_HOT_C, B2L_GPU_COOL_C, B2L_GPU_MOST_C, B2L_GPU_HEAT_LAST);
	if (step != heatStep) {
		heatStep = step;
		if (heatSaid < 40) {
			heatSaid++;
			b2l_diag_record("B2L ACPM: g3d %d C, its clock held at step %u of %u\n", g3d, step, B2L_GPU_HEAT_LAST);
		}
	}
	if (++temperatureReads % B2L_GPU_STATS_EVERY == 0) {
		b2l_diag_record("B2L ACPM: g3d %d C big %d C rate %u kHz clean_ms %llu\n", g3d,
		    b2l_acpm_read_temp(&acpm, &acpmTmu, B2L_TMU_BIG), gpuRateKHz, cleanNS / 1000000);
	}
	gpuClock(true);
}

/* Round 151: what the GPU did since the start, for B2LSensors.cpp. Under runtimeLock, but for a reader, who may be a job late. */
static uint64_t gB2LGpuWorked[2];               /* ns of the tiler's jobs and of the fragments' */
static uint64_t gB2LGpuOnNS, gB2LGpuOnSince;    /* with its cores on: until the last end, and since when now (0: off) */
static uint32_t gB2LGpuRecovered;

void
B2LMali::coresOff()
{
	if (gB2LGpuOnSince != 0) {
		gB2LGpuOnNS += nowNS() - gB2LGpuOnSince;
		gB2LGpuOnSince = 0;
	}
	coresOn = shadersRest = false;
}

void
B2LMali::gpuNumbers(struct b2l_gpu_numbers *to)
{
	const uint64_t since = gB2LGpuOnSince, now = nowNS();

	to->tiler_ns = gB2LGpuWorked[0];
	to->fragment_ns = gB2LGpuWorked[1];
	to->on_ns = gB2LGpuOnNS + (since != 0 && now > since ? now - since : 0);
	to->khz = since != 0 ? gpuRateKHz : 0;
	to->bytes = boBytes;
	to->recovered = gB2LGpuRecovered;
}

bool
B2LMali::coresUp()
{
	if (memoryLow) {
		stillChange(false);
	}
	if (coresOn) {
		return !shadersRest || shadersBack();
	}
	uint64_t powerStart = nowNS();
	if (block.off && !blockPower(true)) {
		return false;
	}
	if (resetNeeded) {
		if (!b2l_mali_soft_reset(&io)) {
			return false;
		}
		resetNeeded = false;
	}
	/*
	 * S10: drop every GPU TLB entry after the address space is set again.
	 * evictSlot only flushes while the cores are on, but the cores go off
	 * after B2L_RT_IDLE_MS (then 50 ms) without a job, so most evictions happened
	 * with them off; AS UPDATE does not drop TLB entries, and a new client
	 * brings new tables. A stale entry sends a render target or texture to
	 * pages that are no longer it: thin wrong lines along live GPU draws, of
	 * any kind, that the shadow compare (fixed buffers) never sees.
	 */
	if (b2l_mali_power_on(&io) != NULL || !b2l_mali_set_as0(&io, pt.tables_pa) ||
	    !b2l_mali_flush_region(&io, 0, B2L_MALI_VA_LOG2)) {
		b2l_mali_cores_off(&io);
		return false;
	}
	coresOn = true;
	b2l_cpu_picture_begins();
	gB2LGpuOnSince = nowNS();
	if (!clockChecked && acpmReady) {
		b2l_diag_record("B2L ACPM: first change, %u to %u kHz\n", gpuBaseKHz, gpuBoostKHz);
	}
	uint64_t before = nowNS();
	gpuClock(true);
	if (!clockChecked && gpuRateKHz != 0 && gpuRateKHz != gpuBaseKHz) {
		clockChecked = true;    /* trust the cycle counter, not the reply */
		b2l_diag_record("B2L ACPM: change took %llu ns\n", nowNS() - before);
		measureClock();
	}
	powerUps++;
	powerUpNS += nowNS() - powerStart;
	return true;
}

/*
 * Round 177: before the next job. While a car's screen is drawn the GPU had power 95 % of the time for 27 % of work: its pictures come
 * closer together than B2L_RT_IDLE_MS, which has to stay (a whole power-up in every picture is what made it stutter). The shader cores
 * alone come back in microseconds. Should they not, the GPU is reset as after a fault, and they do not rest again until the next start.
 */
bool
B2LMali::shadersBack()
{
	const uint64_t from = nowNS();

	shadersRest = false;
	gB2LCarRestNS += from - restedSince;
	if (!b2l_mali_shaders(&io, 1)) {
		gB2LCarRest = 0;
		b2l_diag_record("B2L GPU CAR: OFF until the next start: the shader cores did not come back (0x%x)\n",
		    b2l_mali_r(&io, B2L_MALI_SHADER_READY));
		recover();
		return coresOn;
	}
	const uint64_t spent = nowNS() - from;
	gB2LCarBackNS += spent;
	gB2LCarBackMax = spent > gB2LCarBackMax ? spent : gB2LCarBackMax;
	return true;
}

#define B2L_GPU_BLOCK_IDLE_NS   (2ull * NSEC_PER_SEC)

/* The registers of b2l_gpu_power.h: five places, mapped once and kept. */
static uintptr_t
b2l_gpu_block_place(uint32_t at)
{
	static vm_offset_t maps[5];
	static const uint32_t places[5] = { B2L_GP_PMU, B2L_GP_TREE, 0x18420000u, 0x18430000u, B2L_GP_TOP };

	for (unsigned i = 0; i < 5; i++) {
		if ((at & 0xffff0000u) == places[i]) {
			if (maps[i] == 0) {
				maps[i] = ml_io_map(places[i], i == 0 ? 0x10000 : 0x4000);
			}
			return (uintptr_t)maps[i] + (at & 0xffffu);
		}
	}
	panic("B2L GPU: 0x%x is not one of its block's", at);
}

/*
 * After a job that faulted or did not end. Round 144: a reset that fails used
 * to be passed by, with coresOn left true, and every job after it waited out
 * its whole timeout on a GPU that was not there, about a second of the screen
 * each. Now the cores count as off, the next job resets first, and says
 * "not ready" when that fails too.
 */
void
B2LMali::recover()
{
	static unsigned said;

	gB2LGpuRecovered++;
	if (b2l_mali_recover(&io, pt.tables_pa)) {
		return;
	}
	coresOff();
	resetNeeded = true;
	if (said++ < 8) {
		b2l_diag_record("B2L GPU: the reset after a fault did not work (time %u); tried again before the next job\n", said);
	}
}

/*
 * Round 164: the GPU's whole block off in the dark, and on again before the first job (b2l_gpu_power.h). Under runtimeLock, the cores
 * off. After it the GPU has forgotten everything: `resetNeeded' says so.
 */
static uint32_t
gpuBlockRead(void *ctx __unused, uint32_t at)
{
	return *(volatile uint32_t *)b2l_gpu_block_place(at);
}

static void
gpuBlockWrite(void *ctx __unused, uint32_t at, uint32_t value)
{
	*(volatile uint32_t *)b2l_gpu_block_place(at) = value;
	__asm__ volatile("dsb sy" ::: "memory");
}

static uint32_t
gpuBlockMonitor(void *ctx __unused, bool on, uint32_t block)
{
	register uint64_t x0 __asm__("x0") = 0x82000410u;
	register uint64_t x1 __asm__("x1") = on;
	register uint64_t x2 __asm__("x2") = block;
	register uint64_t x3 __asm__("x3") = 2;

	__asm__ volatile("smc #0" : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3) : : "x4", "x5", "x6", "x7", "x8", "x9", "x10", "x11", "x12",
	    "x13", "x14", "x15", "x16", "x17", "memory");
	return (uint32_t)x0;
}

static void
gpuBlockDelay(void *ctx __unused, uint32_t us)
{
	IODelay(us);
}

static volatile bool gB2LGpuBlockRest;          /* tried, and good */
static uint32_t gB2LGpuBlockTimes, gB2LGpuBlockSlowest;

bool
B2LMali::blockPower(bool on)
{
	static const struct b2l_gp_io gp = { NULL, gpuBlockRead, gpuBlockWrite, gpuBlockMonitor, gpuBlockDelay };
	static unsigned said;
	const uint64_t from = nowNS();

	if (on) {
		bool came = false;
		for (unsigned i = 0; i < 3 && !came; i++) {
			came = b2l_gp_on(&block, &gp);
		}
		const uint32_t us = (uint32_t)((nowNS() - from) / 1000);
		if (!came && said++ < 8) {
			b2l_diag_record("B2L GPU: ITS BLOCK DID NOT GET ITS POWER BACK in %u us (%u times off so far); tried again at the next job\n", us,
			    gB2LGpuBlockTimes);
		} else if (came && us > gB2LGpuBlockSlowest) {
			gB2LGpuBlockSlowest = us;
			b2l_diag_record("B2L GPU: its block has power again after %u us, the slowest of %u times\n", us, gB2LGpuBlockTimes);
		}
		return came;
	}
	b2l_mali_quiet_irqs(&io);
	resetNeeded = true;
	const enum b2l_gp_end end = b2l_gp_off(&block, &gp);
	if (end == B2L_GP_OFF) {
		gB2LGpuBlockTimes++;
		return true;
	}
	gB2LGpuBlockRest = false;
	b2l_diag_record("B2L GPU: its block keeps its power from now on: %s\n", end == B2L_GP_REFUSED ? "the monitor says no" :
	    end == B2L_GP_ON_AGAIN ? "it did not go off, and is as it was" : "IT DID NOT GO OFF AND DOES NOT COME BACK");
	return false;
}

/*
 * From the clusters' thread at every look, one a second in the dark. Round 171: and under a picture that has stood for two seconds
 * (b2l_gpu_lit_rest=0 without that): the block draws 47 mW doing nothing, the stock kernel takes it away 50 ms after the last job,
 * and it is back in 1.4 ms at most (boots 180 to 183).
 */
void
B2LMali::blockRests()
{
	static int lit = -1;
	if (lit < 0) {
		lit = 1;
		PE_parse_boot_argn("b2l_gpu_lit_rest", &lit, sizeof(lit));
	}
	const bool still = panelSleeps || (lit != 0 && b2l_fb_still_ms() >= B2L_GPU_BLOCK_IDLE_NS / NSEC_PER_MSEC);
	if (!gB2LGpuBlockRest || block.off || coresOn || !still || nowNS() - lastJobNS < B2L_GPU_BLOCK_IDLE_NS) {
		return;
	}
	lockRuntime();
	if (gB2LGpuBlockRest && !block.off && !coresOn && (panelSleeps || b2l_fb_still_ms() != 0) && nowNS() - lastJobNS >= B2L_GPU_BLOCK_IDLE_NS) {
		(void)blockPower(false);
	}
	IOLockUnlock(runtimeLock);
}

/* Off and on, then as much of the GPU as a job needs, three times, before it is trusted with a night. */
bool
B2LMali::blockTrial()
{
	bool good = selfTestPassed && base != NULL;
	uint32_t id = 0;

	for (unsigned i = 0; i < 200 && coresOn; i++) {         /* (they go 50 ms after a job) */
		IOSleep(10);
	}
	lockRuntime();
	good = good && !coresOn && pt.tables_pa != 0;
	for (unsigned i = 0; i < 3 && good; i++) {
		b2l_diag_record("B2L GPU: its block off, and on again (%u of 3)\n", i + 1);
		good = blockPower(false);
		if (good) {
			IODelay(1000);
		}
		good = blockPower(true) && good;
		id = good ? b2l_mali_r(&io, B2L_MALI_ID) : 0;
		good = good && id == B2L_MALI_GPU_ID && coresUp();
		if (coresOn) {
			gpuClock(false);
			b2l_mali_power_off(&io);
			coresOff();
		}
	}
	gB2LGpuBlockRest = good;
	IOLockUnlock(runtimeLock);
	b2l_diag_record("B2L GPU: without power in the dark, tried: %s (id 0x%x)\n", good ? "it comes back as after a start" : "left as it is", id);
	return good;
}

/* Pictures for a car are being made. A film made here has the camera beside it, and is let alone. */
static bool
b2l_gpu_car_rests()
{
	return __atomic_load_n(&gB2LCarRest, __ATOMIC_RELAXED) != 0 && b2l_mfc_encoded_ms_ago() <= 2000 && !b2l_camera_streams();
}

/* The client has gone quiet: drop the L2, tiler and shader cores. */
void
B2LMali::idleExpired(thread_call_param_t owner, thread_call_param_t unused __unused)
{
	B2LMali *self = (B2LMali *)owner;
	const bool rests = b2l_gpu_car_rests();

	if (rests && self->working) {
		return;                 /* (the lock would take the GPU from a chain) */
	}
	self->lockRuntime();
	const uint64_t idle = nowNS() - self->lastJobNS;
	if (self->coresOn && idle >= B2L_RT_IDLE_MS * 1000000ull) {
		self->gpuClock(false);
		b2l_mali_power_off(&self->io);
		self->coresOff();
	} else if (self->coresOn && !self->working) {
		if (rests && !self->shadersRest && idle >= B2L_GPU_CAR_REST_MS * 1000000ull) {
			if (b2l_mali_shaders(&self->io, 0)) {
				gB2LCarRests++;
			} else {
				gB2LCarRest = 0;
				b2l_diag_record("B2L GPU CAR: OFF until the next start: the shader cores did not go off\n");
			}
			self->shadersRest = true;       /* in both cases they are asked for before the next job */
			self->restedSince = nowNS();
		}
		/* the rest of the way to B2L_RT_IDLE_MS */
		uint64_t deadline = 0;
		clock_interval_to_deadline((uint32_t)(B2L_RT_IDLE_MS + 1 - idle / 1000000), kMillisecondScale, &deadline);
		thread_call_enter_delayed(self->idleCall, deadline);
	}
	IOLockUnlock(self->runtimeLock);
}

static void
b2l_pages_drop(IOBufferMemoryDescriptor *memory)
{
	if (memory != NULL) {
		memory->complete();
		memory->release();
	}
}

void
B2LMali::runtimeEnd()
{
	if (idleCall != NULL) {
		thread_call_cancel(idleCall);
	}
	for (unsigned i = 0; i < B2L_RT_SLOTS; i++) {
		if (slots[i].range != NULL) {
			slots[i].range->complete();
			OSSafeReleaseNULL(slots[i].range);
		}
		OSSafeReleaseNULL(slots[i].surface);
		slots[i].last_use = 0;
	}
	for (unsigned i = 0; i < B2L_MALI_MAX_BUFFERS; i++) {
		OSSafeReleaseNULL(buffers[i]);
	}
	kernelPass = kernelCode = -1;
	if (queueLock != NULL) {
		IOLockLock(queueLock);
		bzero(gB2LHeaps, sizeof(gB2LHeaps));
		IOBufferMemoryDescriptor *spare = gB2LHeapSpare;
		gB2LHeapSpare = NULL;
		IOLockUnlock(queueLock);
		b2l_pages_drop(spare);
	}
	for (unsigned i = 0; bos != NULL && i < B2L_MALI_MAX_BOS; i++) {
		if (bos[i].memory != NULL) {
			bos[i].memory->complete();
			OSSafeReleaseNULL(bos[i].memory);
		}
		if (bos[i].surface != NULL && !bos[i].readOnly) {
			OSDecrementAtomic(&bos[i].surface->gpuImports);
		}
		OSSafeReleaseNULL(bos[i].surface);
		bzero(&bos[i], sizeof(bos[i]));
	}
	boBytes = 0;
	boSurfaces = boImports = 0;
	if (coresOn) {
		gpuClock(false);
		b2l_mali_power_off(&io);
		coresOff();
	}
	OSSafeReleaseNULL(runtimeTables);
	OSSafeReleaseNULL(runtimeHeap);
	mappedBytes = 0;
}

bool
B2LMali::mapMemory(IOMemoryDescriptor *memory, uint64_t va, IOByteCount bytes, bool code)
{
	/* Round 174: asked once for all the pages that follow each other; each answer walks to their end. */
	for (IOByteCount off = 0; off < bytes;) {
		IOByteCount length = 0, done = 0;
		addr64_t pa = memory->getPhysicalSegment(off, &length, kIOMemoryMapperNone);
		if (!pa) {
			return false;
		}
		do {
			if (!(code ? b2l_mali_pt_map_code(&pt, va + off, pa + done) :
			    b2l_mali_pt_map(&pt, va + off, pa + done))) {
				return false;
			}
			off += 4096;
			done += 4096;
		} while (done < length && off < bytes);
	}
	return true;
}

void
B2LMali::evictSlot(unsigned index)
{
	struct b2l_mali_slot *slot = &slots[index];
	uint64_t va = B2L_RT_SURFACE_VA + ((uint64_t)index << B2L_RT_SLOT_LOG2);
	IOByteCount bytes = slot->range ? slot->range_bytes : round_page(slot->surface->allocSize);

	for (IOByteCount off = 0; off < bytes; off += 4096) {
		b2l_mali_pt_unmap(&pt, va + off);
	}
	flushTables();
	flushRange(va, bytes);          /* round 144: a region's flush leaves entries behind (see there) */
	mappedBytes -= bytes;
	if (slot->range != NULL) {
		slot->range->complete();
		OSSafeReleaseNULL(slot->range);
	}
	OSSafeReleaseNULL(slot->surface);
	slot->last_use = 0;
}

bool
B2LMali::evictOldest()
{
	unsigned oldest = B2L_RT_SLOTS;

	for (unsigned i = 0; i < B2L_RT_SLOTS; i++) {
		if ((slots[i].surface != NULL || slots[i].range != NULL) &&
		    (oldest == B2L_RT_SLOTS || slots[i].last_use < slots[oldest].last_use)) {
			oldest = i;
		}
	}
	if (oldest == B2L_RT_SLOTS) {
		return false;
	}
	evictSlot(oldest);
	return true;
}

/* The surface's slot, mapping it first if needed. Consumes nothing; -1 on failure. */
int
B2LMali::slotFor(B2LSurface *surface)
{
	IOByteCount bytes = round_page(surface->allocSize);
	int free_slot = -1;

	for (unsigned i = 0; i < B2L_RT_SLOTS; i++) {
		if (slots[i].surface == surface) {
			slots[i].last_use = ++useClock;
			return (int)i;
		}
		if (slots[i].surface == NULL && slots[i].range == NULL && free_slot < 0) {
			free_slot = (int)i;
		}
	}
	if (surface->memory == NULL || bytes > (1ull << B2L_RT_SLOT_LOG2) || bytes > B2L_RT_MAPPED_LIMIT) {
		return -1;
	}
	while (free_slot < 0 || mappedBytes + bytes > B2L_RT_MAPPED_LIMIT) {
		if (!evictOldest()) {
			return -1;
		}
		for (unsigned i = 0; free_slot < 0 && i < B2L_RT_SLOTS; i++) {
			if (slots[i].surface == NULL && slots[i].range == NULL) {
				free_slot = (int)i;
			}
		}
	}
	uint64_t va = B2L_RT_SURFACE_VA + ((uint64_t)free_slot << B2L_RT_SLOT_LOG2);
	if (!mapMemory(surface->memory, va, bytes, false)) {
		unmapRange(va, bytes);
		return -1;
	}
	flushTables();
	surface->retain();
	slots[free_slot].surface = surface;
	slots[free_slot].last_use = ++useClock;
	slots[free_slot].cleaned = 0;
	mappedBytes += bytes;
	return free_slot;
}

IOReturn
B2LMali::createBuffer(uint64_t bytes, uint64_t flags, uint64_t *va, uint64_t *type)
{
	if (bytes == 0 || bytes > B2L_RT_BUFFER_MAX || (flags & ~(uint64_t)B2L_MALI_BUFFER_CODE)) {
		return kIOReturnBadArgument;
	}
	bytes = round_page(bytes);
	for (unsigned i = 0; i < B2L_MALI_MAX_BUFFERS; i++) {
		if (buffers[i] != NULL) {
			continue;
		}
		buffers[i] = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task,
		    kIODirectionInOut | kIOMemoryKernelUserShared, bytes, 4096);
		if (buffers[i] == NULL) {
			return kIOReturnNoMemory;
		}
		bzero(buffers[i]->getBytesNoCopy(), bytes);
		uint64_t base_va = B2L_RT_BUFFER_VA + i * B2L_RT_BUFFER_STEP;
		if (!mapMemory(buffers[i], base_va, bytes, flags & B2L_MALI_BUFFER_CODE)) {
			unmapRange(base_va, bytes);
			OSSafeReleaseNULL(buffers[i]);
			return kIOReturnNoSpace;
		}
		flushTables();
		flush_dcache64((addr64_t)buffers[i]->getBytesNoCopy(), (unsigned)bytes, FALSE);
		*va = base_va;
		*type = i;
		return kIOReturnSuccess;
	}
	return kIOReturnNoResources;
}

IOReturn
B2LMali::mapSurface(uint32_t id, uint64_t *out)
{
	B2LSurface *surface = b2l_surface_copy(id);
	if (surface == NULL) {
		return kIOReturnNotFound;
	}
	int slot = slotFor(surface);
	if (slot >= 0) {
		out[0] = B2L_RT_SURFACE_VA + ((uint64_t)slot << B2L_RT_SLOT_LOG2) + surface->offset;
		out[1] = surface->bytesPerRow;
		out[2] = surface->width;
		out[3] = surface->height;
		out[4] = surface->pixelFormat;
	}
	surface->release();
	return slot >= 0 ? kIOReturnSuccess : kIOReturnNoSpace;
}

/*
 * Client memory, wired while mapped. The same range is reused only while its
 * first and last pages are still the ones wired: freed and reallocated memory
 * at the same address must not reach the old pages.
 */
IOReturn
B2LMali::mapRange(task_t task, uint64_t va, uint64_t bytes, uint64_t *gpu_va)
{
	uint64_t base = trunc_page_64(va), end = round_page_64(va + bytes), length = end - base;
	pmap_t map = get_task_pmap(task);
	int free_slot = -1;

	if (bytes == 0 || end < base || length > (1ull << B2L_RT_SLOT_LOG2) || length > B2L_RT_MAPPED_LIMIT) {
		return kIOReturnBadArgument;
	}
	ppnum_t first = pmap_find_phys(map, base), last = pmap_find_phys(map, end - 4096);
	for (unsigned i = 0; i < B2L_RT_SLOTS; i++) {
		struct b2l_mali_slot *slot = &slots[i];
		if (slot->range != NULL && slot->range_va == base && slot->range_bytes == length) {
			if (slot->range_first == first && slot->range_last == last) {
				slot->last_use = ++useClock;
				*gpu_va = B2L_RT_SURFACE_VA + ((uint64_t)i << B2L_RT_SLOT_LOG2) + (va - base);
				return kIOReturnSuccess;
			}
			evictSlot(i);
		}
	}
	IOMemoryDescriptor *memory = IOMemoryDescriptor::withAddressRange(base, length, kIODirectionInOut, task);
	if (memory == NULL) {
		return kIOReturnNoMemory;
	}
	if (memory->prepare() != kIOReturnSuccess) {
		memory->release();
		return kIOReturnVMError;
	}
	while (mappedBytes + length > B2L_RT_MAPPED_LIMIT) {
		if (!evictOldest()) {
			break;
		}
	}
	for (unsigned i = 0; free_slot < 0 && i < B2L_RT_SLOTS; i++) {
		if (slots[i].surface == NULL && slots[i].range == NULL) {
			free_slot = (int)i;
		}
	}
	if (free_slot < 0 && evictOldest()) {
		for (unsigned i = 0; free_slot < 0 && i < B2L_RT_SLOTS; i++) {
			if (slots[i].surface == NULL && slots[i].range == NULL) {
				free_slot = (int)i;
			}
		}
	}
	uint64_t slot_va = B2L_RT_SURFACE_VA + ((uint64_t)free_slot << B2L_RT_SLOT_LOG2);
	if (free_slot < 0 || !mapMemory(memory, slot_va, length, false)) {
		if (free_slot >= 0) {
			unmapRange(slot_va, length);
		}
		memory->complete();
		memory->release();
		return kIOReturnNoSpace;
	}
	flushTables();
	struct b2l_mali_slot *slot = &slots[free_slot];
	slot->range = memory;
	slot->range_va = base;
	slot->range_bytes = length;
	slot->range_first = pmap_find_phys(map, base);
	slot->range_last = pmap_find_phys(map, end - 4096);
	slot->last_use = ++useClock;
	mappedBytes += length;
	*gpu_va = slot_va + (va - base);
	return kIOReturnSuccess;
}

IOReturn
B2LMali::submit(const struct b2l_mali_submit *request, uint64_t *out)
{
	uint32_t ids[B2L_MALI_MAX_SUBMIT + 1];
	uint32_t count = request->source_count;

	if (count > B2L_MALI_MAX_SUBMIT || request->pass_buffer >= B2L_MALI_MAX_BUFFERS ||
	    buffers[request->pass_buffer] == NULL ||
	    request->pass_bytes > buffers[request->pass_buffer]->getLength()) {
		return kIOReturnBadArgument;
	}
	bcopy(request->sources, ids, count * sizeof(ids[0]));
	uint64_t begin = nowNS();
	flush_dcache64((addr64_t)buffers[request->pass_buffer]->getBytesNoCopy(), request->pass_bytes, FALSE);
	if (request->target) {
		ids[count++] = request->target;
	}
	/* Sources clean only when written since; the target always: the CPU may
	 * hold dirty lines there, and must not read stale ones afterwards. */
	for (uint32_t i = 0; i < count; i++) {
		B2LSurface *surface = b2l_surface_copy(ids[i]);
		if (surface == NULL) {
			return kIOReturnNotFound;
		}
		int slot = slotFor(surface);
		uint32_t seed = b2l_surface_current_seed(surface);
		bool is_target = request->target && i == count - 1;
		if (slot >= 0 && (is_target || !slots[slot].cleaned || slots[slot].cleaned_seed != seed)) {
			uintptr_t address = surface->kernelAddress();
			if (address != 0) {
				flush_dcache64((addr64_t)address, surface->usedBytes, FALSE);
				slots[slot].cleaned = 1;
				slots[slot].cleaned_seed = seed;
			}
		}
		surface->release();
		if (slot < 0) {
			return kIOReturnNoSpace;
		}
	}
	uint64_t cleaned = nowNS();
	cleanNS += cleaned - begin;

	if (!coresUp()) {
		return kIOReturnNotReady;
	}
	working = true;
	checkTemperature();
	uint32_t status = B2L_MALI_STATUS_DONE;
	uint64_t tiler = 0;
	if (request->tiler_va) {
		status = b2l_mali_run_job(&io, B2L_MALI_SLOT_TILER, request->tiler_va, B2L_RT_JOB_TIMEOUT_US);
		tiler = nowNS() - cleaned;
	}
	uint64_t fragment_begin = nowNS();
	if (status == B2L_MALI_STATUS_DONE) {
		status = b2l_mali_run_job(&io, B2L_MALI_SLOT_FRAGMENT, request->fragment_va, B2L_RT_JOB_TIMEOUT_US);
	}
	out[0] = status;
	out[1] = tiler;
	out[2] = nowNS() - fragment_begin;
	if (status != B2L_MALI_STATUS_DONE) {
		reportFault((unsigned)submits);
		recover();
	} else if (request->target) {
		B2LSurface *surface = b2l_surface_copy(request->target);
		if (surface != NULL) {
			uintptr_t address = surface->kernelAddress();
			if (address != 0) {
				flush_dcache64((addr64_t)address, surface->usedBytes, FALSE);
			}
			surface->release();
		}
	}
	submits++;
	lastJobNS = nowNS();
	working = false;
	if (idleCall != NULL) {
		thread_call_enter_delayed(idleCall, lastJobTimeout());
	}
	return kIOReturnSuccess;
}

/*
 * S10 port, Mesa Panfrost buffer objects. All under runtimeLock; jobs are
 * synchronous, so the GPU is idle whenever these run.
 */
/*
 * Boot 39: Mesa's probe lost a clear or a triangle exactly where new buffer
 * objects took VAs just freed (each screen's start, each first draw with new
 * shaders), with every job DONE: the GPU kept using the old pages, as the
 * stripes of boot 30 did until coresUp flushed the whole TLB. A region flush
 * here evidently does not drop those entries; the whole-space flush that
 * coresUp uses does. Buffer objects change rarely (Mesa caches them).
 */
void
B2LMali::flushRange(uint64_t va, uint64_t bytes)
{
	(void)va;
	(void)bytes;
	if (coresOn) {          /* otherwise coresUp flushes everything */
		b2l_mali_flush_region(&io, 0, B2L_MALI_VA_LOG2);
	}
}

void
B2LMali::unmapRange(uint64_t va, uint64_t bytes)
{
	for (uint64_t off = 0; off < bytes; off += 4096) {
		b2l_mali_pt_unmap(&pt, va + off);
	}
	flushTables();
	flushRange(va, bytes);
}

/*
 * First fit. Code: the first window only (a blend shader shares its fragment
 * shader's upper 32 bits), never across 16 MiB (the shader program counter).
 * A heap, and a data object up to B2L_RT_BO_SMALL: the first window, then the
 * second. A larger data object, or an import: the second, then the first
 * (round 125, see B2L_RT_BO_KIND_CODE). Objects of 2 MiB and more start on
 * 2 MiB.
 */
bool
B2LMali::boReserve(uint64_t pages, unsigned kind, uint64_t *first)
{
	const bool code = kind == B2L_RT_BO_KIND_CODE;
	const bool highFirst = kind == B2L_RT_BO_KIND_DATA && pages > (B2L_RT_BO_SMALL >> 12);

	if (!highFirst && boReserveIn(pages, code, 0, B2L_RT_BO_LOW_PAGES, first)) {
		return true;
	}
	if (code) {
		return false;
	}
	if (!boReserveIn(pages, false, B2L_RT_BO_LOW_PAGES, B2L_RT_BO_PAGES, first)) {
		return highFirst && boReserveIn(pages, false, 0, B2L_RT_BO_LOW_PAGES, first);
	}
	boHighObjects++;
	boHighBytes += pages << 12;
	if (highFirst) {
		return true;
	}
	boHighForced++;
	const bool heap = kind == B2L_RT_BO_KIND_HEAP;
	boHighHeaps += heap;
	if (boHighForced == 1 || boHighForced % 1000 == 0 || (heap && boHighHeaps <= 8)) {
		b2l_diag_record("B2L GPU BO: the first window is full: %s at 0x%llx (%llu KB) is object %llu that "
		    "went to the second for that; %llu objects, %llu MB placed there so far; page tables %u of %u\n",
		    heap ? "a tiler heap" : "a small object", b2l_bo_page_va(*first), pages << 2, boHighForced,
		    boHighObjects, boHighBytes >> 20, pt.used, pt.capacity);
	}
	return true;
}

bool
B2LMali::boReserveIn(uint64_t pages, bool exec, uint64_t from, uint64_t to, uint64_t *first)
{
	const uint64_t align = !exec && pages >= 512 ? 512 : 1;
	uint64_t start = from;

	if (pages == 0 || pages > to - from || (exec && pages > B2L_RT_BO_CODE_PAGES)) {
		return false;
	}
	for (;;) {
		while (start < to && !(start & 63) && boPages[start >> 6] == ~0ull) {
			start += 64;    /* whole words in use */
		}
		start = (start + align - 1) & ~(align - 1);
		if (exec && start / B2L_RT_BO_CODE_PAGES != (start + pages - 1) / B2L_RT_BO_CODE_PAGES) {
			start = (start / B2L_RT_BO_CODE_PAGES + 1) * B2L_RT_BO_CODE_PAGES;
			continue;
		}
		if (start + pages > to) {
			return false;
		}
		uint64_t p = start, end = start + pages;
		while (p < end) {
			uint64_t word = boPages[p >> 6];
			if (!(p & 63) && word == 0 && p + 64 <= end) {
				p += 64;
			} else if (word & (1ull << (p & 63))) {
				break;
			} else {
				p++;
			}
		}
		if (p == end) {
			for (p = start; p < end; p++) {
				boPages[p >> 6] |= 1ull << (p & 63);
			}
			*first = start;
			return true;
		}
		start = p + 1;
	}
}

void
B2LMali::boRelease(uint64_t first, uint64_t pages)
{
	for (uint64_t p = first; p < first + pages; p++) {
		boPages[p >> 6] &= ~(1ull << (p & 63));
	}
}

/* What of an object is there from the start, in whole pages of the CPU's (boCreate). */
static uint64_t
b2l_bo_resident(uint64_t bytes, uint64_t flags)
{
	bytes = (bytes + B2L_BO_CPU_PAGE - 1) & ~(B2L_BO_CPU_PAGE - 1);
	return (flags & B2L_MALI_BO_HEAP) != 0 && bytes > B2L_MALI_BO_HEAP_RESIDENT ? B2L_MALI_BO_HEAP_RESIDENT : bytes;
}

/*
 * The pages of a new object, wired and clean, or NULL.
 *
 * Round 144: made before runtimeLock is taken. Finding, wiring and cleaning
 * the pages took up to 13 ms (boot 150, a third of a millisecond on average),
 * and every process's job chains waited for it; with little memory left the
 * wait for a free page also kept a process that ended from giving its own
 * back. Nothing of the driver's is changed here; the limit is looked at
 * without the lock, and once more under it (boCreate).
 *
 * Write-combined everywhere, as IOSurface does it: pageable memory makes
 * its own VM object, created with that cache mode, so no mapping of these
 * pages (kernel or client) is cacheable; prepare() wires them for the
 * GPU. The zero fill went through the cacheable physical aperture: clean
 * it out once by physical address.
 *
 * Round 121 (boot 120): no task, so no mapping in the kernel, which never
 * reads an object. With kernel_task each one took its size of IOKit's one
 * pageable map, 16 x 96 MiB for every driver together: at 1523 MB here
 * creates well under the limit were refused, and an IOSurface would have
 * been too.
 */
static IOBufferMemoryDescriptor *
b2l_pages_make(uint64_t resident)
{
	IOBufferMemoryDescriptor *memory = IOBufferMemoryDescriptor::inTaskWithOptions((task_t)NULL,
	    kIODirectionInOut | kIOMemoryPageable | kIOMapWriteCombineCache, resident, 4096);
	if (memory == NULL || memory->prepare() != kIOReturnSuccess) {
		OSSafeReleaseNULL(memory);
		return NULL;
	}
	for (uint64_t off = 0, run; off < resident; off += run) {
		IOByteCount length = 0;
		addr64_t pa = memory->getPhysicalSegment(off, &length, kIOMemoryMapperNone);
		run = length > 4096 ? length : 4096;    /* round 174: all that follow each other at once (mapMemory) */
		if (pa) {
			flush_dcache64(pa, (unsigned)run, TRUE);
		}
	}
	return memory;
}

/* Round 176: the piece kept for a heap, the caller's from here on; NULL: none is. */
static IOBufferMemoryDescriptor *
b2l_heap_spare(IOLock *lock)
{
	if (lock == NULL) {
		return NULL;
	}
	IOLockLock(lock);
	IOBufferMemoryDescriptor *memory = gB2LHeapSpare;
	gB2LHeapSpare = NULL;
	gB2LHeapSpares += memory != NULL;
	IOLockUnlock(lock);
	return memory;
}

IOBufferMemoryDescriptor *
B2LMali::boPagesMake(uint64_t bytes, uint64_t flags)
{
	if (bytes == 0 || bytes > B2L_RT_BO_ONE) {
		return NULL;
	}
	const uint64_t resident = b2l_bo_resident(bytes, flags);
	if (boBytes + resident > B2L_RT_BO_LIMIT + B2L_RT_BO_RESERVE) {
		return NULL;
	}
	if ((flags & B2L_MALI_BO_HEAP) != 0 && resident == B2L_MALI_BO_HEAP_RESIDENT) {
		IOBufferMemoryDescriptor *spare = b2l_heap_spare(queueLock);
		if (spare != NULL) {
			return spare;
		}
	}
	return b2l_pages_make(resident);
}

/* *made: boPagesMake's, or NULL; taken when the object is there, the caller's otherwise. */
IOReturn
B2LMali::boCreate(void *owner, uint64_t bytes, uint64_t flags, IOBufferMemoryDescriptor **made, uint64_t *handle, uint64_t *va)
{
	const uint64_t known = B2L_MALI_BO_NOEXEC | B2L_MALI_BO_HEAP;

	if (bos == NULL || bytes == 0 || bytes > B2L_RT_BO_LIMIT || (flags & ~known)) {
		return kIOReturnBadArgument;
	}
	if (bytes > B2L_RT_BO_ONE) {
		boRefused(owner, bytes, flags, "more than one object may be");
		return kIOReturnNoMemory;
	}
	/*
	 * Boot 62: backboardd died in Mesa's pan_preload_fb_part writing at
	 * 0x12f9c0068, 0x68 past a 16 KiB boundary (an earlier crash: 0x127300068).
	 * A process maps memory in 16 KiB pages, so a BO of 4 KiB granularity got
	 * a CPU mapping that stopped at the last 16 KiB boundary below its end,
	 * and Mesa's pool wrote into the unmapped tail. BOs now come in whole
	 * 16 KiB pages (the GPU side keeps its 4 KiB pages within them).
	 */
	bytes = (bytes + B2L_BO_CPU_PAGE - 1) & ~(B2L_BO_CPU_PAGE - 1);
	bool heap = (flags & B2L_MALI_BO_HEAP) != 0;
	bool exec = !heap && !(flags & B2L_MALI_BO_NOEXEC);
	uint64_t resident = b2l_bo_resident(bytes, flags);
	if (boBytes + resident > B2L_RT_BO_LIMIT + (bytes <= B2L_RT_BO_SMALL ? B2L_RT_BO_RESERVE : 0)) {
		boRefused(owner, bytes, flags, "over the limit");
		return kIOReturnNoMemory;
	}
	unsigned index = boFirstFree;   /* no handle below it is free */
	while (index < B2L_MALI_MAX_BOS && bos[index].memory != NULL) {
		index++;
	}
	boFirstFree = index;
	uint64_t first = 0;
	if (index == B2L_MALI_MAX_BOS) {
		boRefused(owner, bytes, flags, "no free handle");
		return kIOReturnNoResources;
	}
	if (!boReserve(bytes >> 12, exec ? B2L_RT_BO_KIND_CODE : heap ? B2L_RT_BO_KIND_HEAP : B2L_RT_BO_KIND_DATA,
	    &first)) {
		boRefused(owner, bytes, flags, "no free GPU address range");
		return kIOReturnNoSpace;
	}
	uint64_t base = b2l_bo_page_va(first);
	/* (There was no room a moment ago and there is now: here after all.) */
	if (*made == NULL) {
		*made = boPagesMake(bytes, flags);
	}
	IOBufferMemoryDescriptor *memory = *made;
	if (memory == NULL) {
		boRelease(first, bytes >> 12);
		boRefused(owner, bytes, flags, "no memory object, or its pages could not be wired");
		return kIOReturnNoMemory;
	}
	if (!mapMemory(memory, base, resident, exec)) {
		unmapRange(base, resident);
		boRelease(first, bytes >> 12);
		boRefused(owner, bytes, flags, "GPU page tables full");
		return kIOReturnNoSpace;
	}
	flushTables();
	flushRange(base, bytes);
	struct b2l_mali_bo *bo = &bos[index];
	bo->memory = memory;
	*made = NULL;
	bo->owner = owner;
	bo->pid = proc_selfpid();
	bo->va = base;
	bo->bytes = bytes;
	bo->resident = resident;
	bo->flags = (uint32_t)flags;
	boBytes += resident;
	if (boBytes > boPeak) {
		boPeak = boBytes;
	}
	*handle = index + 1;
	*va = base;
	if (heap && resident == B2L_MALI_BO_HEAP_RESIDENT && gB2LHeapCall != NULL) {
		IOLockLock(queueLock);
		(void)b2l_heap_add(gB2LHeaps, owner, index + 1, bo->pid, nowNS());
		IOLockUnlock(queueLock);
	}
	return kIOReturnSuccess;
}

/*
 * Boot 91: backboardd's textures were refused (resource_create), Mesa then
 * wrote descriptors with a NULL buffer and the GPU faulted at 0, and nothing
 * said why. Which limit, how much the caller holds and how much everyone
 * does: the first 12 refusals, then every 100th.
 */
void
B2LMali::boRefused(void *owner, uint64_t bytes, uint64_t flags, const char *why)
{
	boRefusals++;
	/* Round 125: also the first of another reason (boot 124: the two refusals
	 * that ended Weather were the 19th and the 20th, and the log had neither). */
	if (boRefusals > 12 && boRefusals % 20 != 0 && why == boRefusedWhy) {
		return;
	}
	boRefusedWhy = why;
	uint64_t mine = 0, imported = 0;
	unsigned objects = 0, mineObjects = 0;
	for (unsigned i = 0; bos != NULL && i < B2L_MALI_MAX_BOS; i++) {
		if (bos[i].memory == NULL) {
			continue;
		}
		objects++;
		if (bos[i].surface != NULL) {
			imported += bos[i].resident;
		}
		if (bos[i].owner == owner) {
			mineObjects++;
			mine += bos[i].surface == NULL ? bos[i].resident : 0;
		}
	}
	b2l_diag_record("B2L GPU BO: create of %llu KB (flags 0x%llx) refused, %s (%llu so far): pid %d holds %llu MB "
	    "in %u objects; all %llu MB of %llu MB in %u objects (peak %llu MB), %llu MB of surfaces imported; "
	    "second window %llu objects, page tables %u of %u\n",
	    bytes >> 10, flags, why, boRefusals, proc_selfpid(), mine >> 20, mineObjects, boBytes >> 20,
	    (uint64_t)B2L_RT_BO_LIMIT >> 20, objects, boPeak >> 20, imported >> 20, boHighObjects, pt.used, pt.capacity);
	/*
	 * Round 126 (boot 126): and who holds the rest. 2560 MB were full from the
	 * fifth minute, 1130 of them backboardd's; the line above could not say
	 * whose the other 1400 were.
	 */
	struct {
		int pid;
		uint64_t bytes;
		unsigned objects;
	} held[24];
	unsigned holders = 0;
	bzero(held, sizeof(held));
	for (unsigned i = 0; bos != NULL && i < B2L_MALI_MAX_BOS; i++) {
		if (bos[i].memory == NULL || bos[i].surface != NULL) {
			continue;
		}
		unsigned k = 0;
		while (k < holders && held[k].pid != bos[i].pid) {
			k++;
		}
		if (k == holders) {
			if (holders == 24) {
				k = 23;                 /* the last one takes whoever is left */
				held[k].pid = -1;
			} else {
				held[holders++].pid = bos[i].pid;
			}
		}
		held[k].bytes += bos[i].resident;
		held[k].objects++;
	}
	char text[256];
	size_t at = 0;
	text[0] = 0;
	for (unsigned shown = 0; shown < 8; shown++) {
		unsigned most = holders;
		for (unsigned k = 0; k < holders; k++) {
			if (held[k].bytes != 0 && (most == holders || held[k].bytes > held[most].bytes)) {
				most = k;
			}
		}
		if (most == holders || at + 48 >= sizeof(text)) {
			break;
		}
		at += (size_t)snprintf(text + at, sizeof(text) - at, " pid %d: %llu MB in %u;", held[most].pid,
		    held[most].bytes >> 20, held[most].objects);
		held[most].bytes = 0;
	}
	b2l_diag_record("B2L GPU BO: held by %u processes, the most first (-1 the rest):%s\n", holders, text);
}

/* A client mapping keeps the memory alive; the GPU loses it here. */
void
B2LMali::boDrop(struct b2l_mali_bo *bo)
{
	if (bo->resident != 0) {                /* (a heap at rest has nothing there) */
		unmapRange(bo->va, bo->resident);
	}
	boRelease(b2l_bo_va_page(bo->va), bo->bytes >> 12);
	if ((bo->flags & B2L_MALI_BO_HEAP) != 0 && queueLock != NULL) {
		IOLockLock(queueLock);
		b2l_heap_gone(gB2LHeaps, (uint32_t)(bo - bos) + 1);
		IOLockUnlock(queueLock);
	}
	if (bo->surface == NULL) {
		boBytes -= bo->resident;        /* imports never counted (boImport) */
	}
	bo->memory->complete();
	OSSafeReleaseNULL(bo->memory);
	if (bo->surface != NULL) {
		if (!bo->readOnly) {
			OSDecrementAtomic(&bo->surface->gpuImports);
		}
		OSSafeReleaseNULL(bo->surface);
		boSurfaces--;
		if (bo->importNext != 0) {
			bos[bo->importNext - 1].importPrev = bo->importPrev;
		}
		if (bo->importPrev != 0) {
			bos[bo->importPrev - 1].importNext = bo->importNext;
		} else {
			boImports = bo->importNext;
		}
	}
	bzero(bo, sizeof(*bo));
	if ((unsigned)(bo - bos) < boFirstFree) {
		boFirstFree = (unsigned)(bo - bos);
	}
}

IOReturn
B2LMali::boFree(void *owner, uint64_t handle)
{
	if (bos == NULL || handle == 0 || handle > B2L_MALI_MAX_BOS) {
		return kIOReturnBadArgument;
	}
	struct b2l_mali_bo *bo = &bos[handle - 1];
	if (bo->memory == NULL || bo->owner != owner) {
		return kIOReturnNotFound;
	}
	boDrop(bo);
	return kIOReturnSuccess;
}

void
B2LMali::boFreeAll(void *owner)
{
	unsigned freed = 0;

	for (unsigned i = 0; bos != NULL && i < B2L_MALI_MAX_BOS; i++) {
		if (bos[i].memory != NULL && bos[i].owner == owner) {
			boDrop(&bos[i]);
			freed++;
		}
	}
	if (freed) {
		b2l_diag_record("B2L GPU BO: %u objects freed with their client, %llu bytes still resident\n",
		    freed, boBytes);
	}
}

IOMemoryDescriptor *
B2LMali::boMemory(void *owner, uint32_t handle)
{
	if (bos == NULL || handle == 0 || handle > B2L_MALI_MAX_BOS) {
		return NULL;
	}
	struct b2l_mali_bo *bo = &bos[handle - 1];
	if (bo->memory == NULL || bo->owner != owner || (bo->flags & B2L_MALI_BO_HEAP)) {
		return NULL;
	}
	bo->memory->retain();
	return bo->memory;
}

/*
 * S10 port: an IOSurface as a buffer object (Mesa's resource_from_handle,
 * through libdrm's drmPrimeFDToHandle). Its pages are wired and mapped at a
 * fresh GPU address like a buffer object's; the surface stays retained until
 * the handle is freed. IOSurface memory is cacheable for the CPU, so every
 * imported surface is cleaned before and invalidated after each job
 * (boSurfacesClean). out: handle, GPU VA, bytes, bytes per row, width,
 * height, pixel format, offset of the pixels.
 * Round 139, readOnly: the client only samples it (a video frame's planes,
 * b2l_mtl.c's ycc_plane). The CPU's writes are cleaned before a job like any
 * other's, but no job is taken to have written it, and the decoder's lock of
 * the next frame does not wait for the GPU to be idle: whoever shows a frame
 * holds its use count until the GPU is done with it.
 */
IOReturn
B2LMali::boImport(void *owner, uint32_t id, bool readOnly, uint64_t *out)
{
	if (bos == NULL) {
		return kIOReturnNotReady;
	}
	B2LSurface *surface = b2l_surface_copy(id);
	if (surface == NULL) {
		return kIOReturnNotFound;
	}
	IOMemoryDescriptor *memory = surface->memory;
	uint64_t bytes = round_page_64(surface->allocSize);
	/*
	 * Boot 58: with 50 surfaces imported (several whole-screen app snapshots,
	 * 12 MB each) the next import was refused with kIOReturnNoMemory, as the
	 * imports counted against B2L_RT_BO_LIMIT, the limit on the memory Mesa's
	 * own buffer objects allocate. An import allocates nothing (it maps the
	 * surface's pages), so only the GPU address range bounds it now.
	 */
	if (memory == NULL || bytes == 0 || bytes > memory->getLength() + PAGE_MASK) {
		surface->release();
		return memory == NULL || bytes == 0 ? kIOReturnBadArgument : kIOReturnNoMemory;
	}
	unsigned index = boFirstFree;
	while (index < B2L_MALI_MAX_BOS && bos[index].memory != NULL) {
		index++;
	}
	uint64_t first = 0;
	if (index == B2L_MALI_MAX_BOS || !boReserve(bytes >> 12, B2L_RT_BO_KIND_DATA, &first)) {
		/* Round 116: refused imports said nothing before. */
		boImportRefusals++;
		boRefused(owner, bytes, B2L_MALI_BO_NOEXEC, index == B2L_MALI_MAX_BOS ? "an import: no free handle" :
		    "an import: no free GPU address range");
		surface->release();
		return kIOReturnNoSpace;
	}
	uint64_t base = b2l_bo_page_va(first);
	if (memory->prepare() != kIOReturnSuccess) {
		boRelease(first, bytes >> 12);
		surface->release();
		return kIOReturnNoMemory;
	}
	if (!mapMemory(memory, base, (IOByteCount)bytes, false)) {
		unmapRange(base, bytes);
		boRelease(first, bytes >> 12);
		memory->complete();
		surface->release();
		return kIOReturnNoSpace;
	}
	flushTables();
	flushRange(base, bytes);
	memory->retain();
	struct b2l_mali_bo *bo = &bos[index];
	bo->memory = memory;
	bo->owner = owner;
	bo->pid = proc_selfpid();
	bo->va = base;
	bo->bytes = bytes;
	bo->resident = bytes;
	bo->flags = B2L_MALI_BO_NOEXEC;
	bo->surface = surface;          /* keeps b2l_surface_copy's reference */
	bo->readOnly = readOnly;
	if (!readOnly) {
		OSIncrementAtomic(&surface->gpuImports);
	}
	boSurfaces++;
	bo->importPrev = 0;
	bo->importNext = (uint16_t)boImports;
	if (boImports != 0) {
		bos[boImports - 1].importPrev = (uint16_t)(index + 1);
	}
	boImports = index + 1;
	out[0] = index + 1;
	out[1] = base;
	out[2] = bytes;
	out[3] = surface->bytesPerRow;
	out[4] = surface->width;
	out[5] = surface->height;
	out[6] = surface->pixelFormat;
	out[7] = surface->offset;
	static unsigned notes;
	if (notes++ < 8) {
		b2l_diag_record("B2L GPU BO: surface %u %ux%u bpr %u fmt 0x%x imported as handle %u at 0x%llx (%llu KiB)\n",
		    id, surface->width, surface->height, surface->bytesPerRow, surface->pixelFormat, index + 1, base,
		    bytes >> 10);
	}
	return kIOReturnSuccess;
}

/*
 * Imported surfaces: CPU lines written back and dropped (clean + invalidate).
 * Boot 56: every submission cleaned every imported surface whole, before and
 * after the job (the two display buffers alone are 12 MB each), and the
 * GPU's share of even a trivial frame stayed 25-70 ms. Before a job only
 * surfaces the CPU may have written since their last clean (their seed
 * moved: CPU writes go through IOSurface locks, which move it) can hold
 * dirty lines, so only those are cleaned. Boot 57: the pass after the job
 * (every surface whole, so CPU readers would see the GPU's writes) still
 * took 1.3 s of every 500 jobs against 70-130 ms of GPU work; now it only
 * marks the surfaces (b2l_surface_gpu_wrote) and a CPU reader drops the
 * stale lines when it locks the surface (b2l_surface_cpu_access). Both
 * passes are timed and logged every 500 jobs. Round 174: only the imports are
 * gone through; it was every object there is, thousands of them, twice a job.
 */
void
B2LMali::boSurfacesClean(bool before)
{
	uint64_t start = nowNS();
	for (unsigned at = boImports; at != 0; at = bos[at - 1].importNext) {
		struct b2l_mali_bo *bo = &bos[at - 1];
		B2LSurface *surface = bo->surface;
		if (!before) {
			if (!bo->readOnly) {
				b2l_surface_gpu_wrote(surface);
			}
			continue;
		}
		uint32_t seed = b2l_surface_current_seed(surface);
		if (bo->cleaned && bo->cleanedSeed == seed) {
			boCleanSkips++;
			continue;
		}
		uintptr_t address = surface->kernelAddress();
		if (address != 0) {
			flush_dcache64((addr64_t)address, surface->usedBytes, FALSE);
			boCleanBytes += surface->usedBytes;
			/* Round 137: only when it was: without a mapping it is tried again at the next job. */
			bo->cleaned = true;
			bo->cleanedSeed = seed;
		}
	}
	if (before) {
		boCleanBeforeNS += nowNS() - start;
	} else {
		boCleanAfterNS += nowNS() - start;
	}
}

/* The client's memory as the GPU sees it, for the log after a fault. */
int
B2LMali::gpuRead(void *owner, uint64_t va, void *to, unsigned bytes)
{
	B2LMali *self = (B2LMali *)owner;
	/* (round 128: the object of the read before first; a pass's descriptors are in a few of them) */
	for (unsigned n = 0; n <= B2L_MALI_MAX_BOS; n++) {
		const unsigned i = n == 0 ? self->gpuReadLast : n - 1;
		const struct b2l_mali_bo *bo = &self->bos[i];
		if (bo->memory != NULL && bo->surface == NULL && va >= bo->va && va - bo->va < bo->bytes &&
		    bo->bytes - (va - bo->va) >= bytes) {
			self->gpuReadLast = i;
			return bo->memory->readBytes(va - bo->va, to, bytes) == bytes;
		}
	}
	return 0;
}

/* `n` words in hexadecimal, for a line of the log. */
static void
b2l_mali_words(char *to, size_t size, const uint32_t *w, unsigned n)
{
	size_t at = 0;
	to[0] = 0;
	for (unsigned i = 0; i < n && at + 10 < size; i++) {
		at += (size_t)snprintf(to + at, size - at, i != 0 ? " %08x" : "%08x", w[i]);
	}
}

/* Round 127: which job failed and what its draw points at (b2l_mali_chain_walk).
 * A fragment job is one for the whole pass: then the pass's draws, which came
 * in the chain before it, are counted instead.
 * Round 128: for a fragment job also what the GPU left in its header (where
 * it stopped, and the address it gives), its framebuffer, and the draws of the
 * pass by what their tables hold (b2l_mali_draws_look); `kinds`: each kind on
 * a line of its own (the first two faults of a process). */
void
B2LMali::chainNote(uint64_t jc, unsigned slot, bool kinds)
{
	struct b2l_mali_chain c;
	struct b2l_mali_draws p;
	const bool fragment = slot == B2L_MALI_SLOT_FRAGMENT;
	const bool pass = fragment && lastTilerChain != 0 && lastTilerPid == jobPid;
	const uint64_t chain = pass ? lastTilerChain : jc;
	uint64_t fault = 0;
	b2l_mali_chain_walk(gpuRead, this, chain, &c);
	b2l_diag_record("B2L GPU FAULT: pid %d %s: %u jobs, %u with a draw; no uniform table %u, no push constants %u, no state"
	    " %u\n", jobPid, pass ? "fragment, its pass" : "its chain", c.jobs, c.draws, c.no_ubos,
	    c.no_push, c.no_state);
	if (fragment) {
		uint32_t j[16] = {}, f[16] = {};
		const bool got = gpuRead(this, jc, j, sizeof(j));
		const uint64_t fbd = ((uint64_t)j[10] | (uint64_t)j[11] << 32) & ~0x3full;
		const bool have = got && gpuRead(this, fbd, f, sizeof(f));
		const uint64_t shaders = (uint64_t)f[6] | (uint64_t)f[7] << 32;
		fault = (uint64_t)j[2] | (uint64_t)j[3] << 32;
		b2l_diag_record("B2L GPU FAULT: fragment job 0x%llx%s: status 0x%x, first task not done %u, fault pointer 0x%llx;"
		    " framebuffer 0x%llx%s: words 0 0x%x, 11 0x%x, 12 0x%x, sample positions 0x%x%08x, frame shaders 0x%llx,"
		    " tiler 0x%x%08x\n", jc, got ? "" : " (not read)", j[0], j[1], fault, fbd, have ? "" : " (not read)", f[0],
		    f[11], f[12], f[5], f[4], shaders, f[15], f[14]);
		for (unsigned i = 0; have && shaders != 0 && i < 3; i++) {
			uint32_t draw[32];
			struct b2l_mali_look l;
			if ((f[0] >> (3 * i) & 7) == 0 || !gpuRead(this, shaders + 128 * i, draw, sizeof(draw))) {
				continue;
			}
			b2l_mali_draw_look(gpuRead, this, draw, &l);
			b2l_diag_record("B2L GPU FAULT: frame shader %u (mode %u): UBOs %u (no address 0x%x), textures %u (not there"
			    " 0x%x), samplers %u, missing 0x%x, program 0x%llx\n", i, f[0] >> (3 * i) & 7, l.ubos, l.ubo_zero,
			    l.textures, l.texture_zero, l.samplers, l.missing, l.program);
		}
	} else if (c.found) {
		fault = c.fault;
	}
	if (!kinds) {           /* the walk reads every table of the pass: twice a process is enough */
		goto job;
	}
	b2l_mali_draws_look(gpuRead, this, chain, fragment ? 1u << 7 : 1u << 4 | 1u << 5, fault, &p);
	char where[72];
	if (fault == 0) {
		snprintf(where, sizeof(where), "none given");
	} else if (p.fault_job != 0) {
		snprintf(where, sizeof(where), "job %u of the pass, the one being shaded", p.fault_job);
	} else if (p.near_bytes == ~0ull) {
		snprintf(where, sizeof(where), "in no table of these draws");
	} else {
		snprintf(where, sizeof(where), "%llu bytes into word %u of the draw of job %u", p.near_bytes, p.near_word,
		    p.near_draw);
	}
	b2l_diag_record("B2L GPU FAULT: %u %s draws looked at, of %u kinds (%u more draws of others); storage %08x %08x at"
	    " 0x%x%08x; fault pointer: %s\n", p.draws, fragment ? "fragment" : "vertex", p.kinds, p.more, p.storage[0],
	    p.storage[1], p.storage[3], p.storage[2], where);
	for (unsigned k = 0; k < p.kinds; k++) {
		const struct b2l_mali_look *l = &p.kind[k].look;
		b2l_diag_record("B2L GPU FAULT: kind %u: %u draws from job %u: UBOs %u (no address 0x%x), textures %u (not there"
		    " 0x%x), samplers %u, varyings %u (no buffer 0x%x), missing 0x%x, program 0x%llx\n", k, p.kind[k].count,
		    p.kind[k].first, l->ubos, l->ubo_zero, l->textures, l->texture_zero, l->samplers, l->varyings,
		    l->varying_zero, l->missing, l->program);
	}
	/*
	 * Round 129: the draw the GPU names, whole. Boot 129's 0x5a faults named
	 * the first draw of the widgets' pass every time and the lines above could
	 * only count what its tables hold: the draw's 32 words, its state's 16 and
	 * the blend descriptors of three colour targets that follow the state
	 * (Draw, Renderer State and Blend of v7.xml).
	 */
	if (fragment && p.fault_job != 0 && p.fault_type == 7) {        /* a tiler job: its draw is 128 bytes in */
		uint32_t d[32] = {}, s[28] = {};
		char text[300];
		if (gpuRead(this, fault + 128, d, sizeof(d))) {
			const uint64_t at = b2l_mali_draw_pointer(d, B2L_MALI_DRAW_STATE);
			const bool blends = at != 0 && gpuRead(this, at, s, sizeof(s));
			const bool state = blends || (at != 0 && gpuRead(this, at, s, 16 * sizeof(s[0])));
			b2l_mali_words(text, sizeof(text), d, 32);
			b2l_diag_record("B2L GPU FAULT: job %u's draw: %s\n", p.fault_job, text);
			b2l_mali_words(text, sizeof(text), s, state ? 16 : 0);
			b2l_diag_record("B2L GPU FAULT: job %u's state at 0x%llx%s: %s\n", p.fault_job, at,
			    state ? "" : " (not read)", text);
			b2l_mali_words(text, sizeof(text), s + 16, blends ? 12 : 0);
			b2l_diag_record("B2L GPU FAULT: job %u's blend descriptors 0 to 2%s: %s\n", p.fault_job,
			    blends ? "" : " (not read)", text);
		}
	}
job:
	if (!c.found || !c.has_draw) {
		return;
	}
	const uint64_t ubos = b2l_mali_draw_pointer(c.draw, B2L_MALI_DRAW_UBOS),
	    push = b2l_mali_draw_pointer(c.draw, B2L_MALI_DRAW_PUSH),
	    state = b2l_mali_draw_pointer(c.draw, B2L_MALI_DRAW_STATE);
	uint32_t u[8] = {}, pu[8] = {}, s[4] = {};
	gpuRead(this, ubos, u, sizeof(u));
	gpuRead(this, push, pu, sizeof(pu));
	gpuRead(this, state, s, sizeof(s));
	b2l_diag_record("B2L GPU FAULT: job %u type %u status 0x%x at 0x%llx, fault pointer 0x%llx; program 0x%08x%08x, storage"
	    " 0x%llx\n", c.position, c.type, c.status, c.va, c.fault, s[1], s[0],
	    b2l_mali_draw_pointer(c.draw, B2L_MALI_DRAW_STORAGE));
	b2l_diag_record("B2L GPU FAULT: uniform table 0x%llx: %08x%08x %08x%08x %08x%08x %08x%08x; push 0x%llx: %08x %08x %08x"
	    " %08x %08x %08x %08x %08x\n", ubos, u[1], u[0], u[3], u[2], u[5], u[4], u[7], u[6], push, pu[0], pu[1], pu[2],
	    pu[3], pu[4], pu[5], pu[6], pu[7]);
}

/* One job chain, as DRM_IOCTL_PANFROST_SUBMIT, awaited here. */
IOReturn
B2LMali::jobSubmit(uint64_t jc, uint64_t requirements, uint64_t *out)
{
	if (jc == 0 || (requirements & ~(uint64_t)B2L_MALI_REQ_KNOWN)) {
		return kIOReturnBadArgument;
	}
	__asm__ volatile("dsb sy" ::: "memory");        /* the client's write-combined stores */
	if (!coresUp()) {
		return kIOReturnNotReady;
	}
	working = true;
	if (boJobs == 0) {
		/* Boot 44: IDVS lost its positions; the IDVS group size lives here. */
		b2l_diag_record("B2L GPU BO: jm_config=0x%x shader_config=0x%x tiler_config=0x%x at the first job\n",
		    b2l_mali_r(&io, B2L_MALI_JM_CONFIG), b2l_mali_r(&io, B2L_MALI_SHADER_CONFIG),
		    b2l_mali_r(&io, B2L_MALI_SHADER_CONFIG + 4));
	}
	if (requirements & B2L_MALI_REQ_FLUSH) {
		static unsigned flushNotes;
		int flushed = b2l_mali_flush_everything(&io, B2L_MALI_VA_LOG2);
		if (flushNotes++ < 4 || !flushed) {
			b2l_diag_record("B2L GPU BO: caches cleaned and TLB dropped before job 0x%llx: %s\n", jc,
			    flushed ? "done" : "TIMED OUT");
		}
	}
	/* Round 144: begun already, behind the chain before it: what follows was done before that (chainStage). */
	const bool chained = gB2LChainOn != 0 && gB2LJobFlushValid;
	const bool begun = chained && b2l_mali_chain_ahead(&gB2LChains);
	if (!begun) {
		checkTemperature();
	}
	unsigned slot = (requirements & B2L_MALI_REQ_FS) ? B2L_MALI_SLOT_FRAGMENT : B2L_MALI_SLOT_TILER;
	if (!begun) {
		boSurfacesClean(true);          /* the CPU's writes reach memory */
	}
	const bool queued = gB2LJobFlushValid, reduce = gB2LFlushReduce != 0 && queued;
	gB2LJobFlushValid = false;
	uint64_t begin = nowNS(), ran, ended = 0;
	uint32_t status;
	bool reset = false;
	if (chained) {
		struct b2l_mali_chain_job record;
		status = b2l_chain_run(&io, slot, jc, reduce ? 1 : 0, gB2LJobFlush, b2l_chain_marks(requirements), jobPid,
		    __atomic_load_n(&first.pid, __ATOMIC_RELAXED), B2L_RT_JOB_TIMEOUT_US, chainStage, this, &record, &reset);
		begin = record.from;
		ran = record.spent;                     /* the GPU's own time: without the thread's wake-up, nor what it shared */
		gB2LChainFollowed += record.followed;
		if (status != B2L_MALI_STATUS_DONE && (record.beside || b2l_mali_chain_ahead(&gB2LChains)) &&
		    __atomic_exchange_n(&gB2LChainBeside, 0, __ATOMIC_RELEASE) != 0) {
			b2l_diag_record("B2L GPU BESIDE: OFF until the next start: a chain went wrong (0x%x) with another beside it\n",
			    status);
		}
		if (status != B2L_MALI_STATUS_DONE && (record.next || b2l_mali_chain_ahead(&gB2LChains)) &&
		    __atomic_exchange_n(&gB2LChainNext, 0, __ATOMIC_RELEASE) != 0) {
			b2l_diag_record("B2L GPU NEXT: OFF until the next start: a chain went wrong (0x%x) with others on the GPU\n", status);
		}
		if ((status & B2L_MALI_STATUS_MMU_FAULT) && __atomic_exchange_n(&gB2LChainKeep, 0, __ATOMIC_RELEASE) != 0) {
			b2l_diag_record("B2L GPU TABLES: OFF until the next start: a chain ended on a fault of its memory (0x%x)\n", status);
		}
	} else {
		status = b2l_mali_run_job_from(&io, slot, jc, B2L_RT_JOB_TIMEOUT_US, reduce ? 1 : 0, gB2LJobFlush);
		ran = nowNS() - begin;
		absolutetime_to_nanoseconds(__atomic_load_n(&gB2LGpuIrqAt, __ATOMIC_RELAXED), &ended);
	}
	if (queued) {
		b2l_fb_pace_ran(jobPid, ran);
	}
	if (queued) {   /* the interrupt says when the GPU was done; `ran` also has the thread's wake-up when not chained */
		b2l_chain_still(gB2LJobQueuedNS, begin, ended > begin && ended < begin + ran ? ended : begin + ran);
		static struct b2l_dark_known known;     /* (under runtimeLock) */
		if (b2l_fb_display_is_off() && !b2l_dark_pid_for_later(&known, jobPid, proc_name)) {
			__atomic_store_n(&gB2LDarkScreenNS, gB2LChainEndNS, __ATOMIC_RELAXED);
		}
	}
	boSurfacesClean(false);         /* CPU readers will drop stale lines first */
	out[0] = status;
	out[1] = ran;
	boRunNS += ran;
	gB2LGpuWorked[slot == B2L_MALI_SLOT_FRAGMENT] += ran;
	const uint64_t over = nowNS();
	if (b2l_ease_ran(&gB2LEase, over, ran, gpuRateKHz, __atomic_load_n(&gB2LEaseOn, __ATOMIC_RELAXED) != 0 && over >= __atomic_load_n(&gB2LTouchedUntil, __ATOMIC_RELAXED) &&
	    !b2l_fb_display_is_off() && b2l_mfc_encoded_ms_ago() > 2000)) {
		const bool up = b2l_ease_khz[gB2LEase.step] > gpuRateKHz;
		if (up) {
			memoryFollows();        /* before the GPU's, and after it on the way down */
		}
		gpuClock(true);                 /* (with a chain on it too, as the stock driver does) */
		if (!up) {
			memoryFollows();
		}
	}
	boJobs++;
	if (boJobs % B2L_JOBS_TOLD == 0) {
		b2l_diag_record("B2L GPU BO: %llu jobs: last 5000 ran %llu ms, surface cleaning %llu ms before + %llu ms after"
		    " (%llu MB, %llu skipped unchanged), %u surfaces imported, %llu power-ups (%llu ms); %llu MB resident"
		    " (peak %llu MB, %llu creates refused)\n", boJobs,
		    boRunNS / 1000000, boCleanBeforeNS / 1000000, boCleanAfterNS / 1000000, boCleanBytes >> 20, boCleanSkips,
		    boSurfaces, powerUps, powerUpNS / 1000000, boBytes >> 20, boPeak >> 20, boRefusals);
		if (gB2LGpuIrq.attached) {
			bool off = false;
			const uint64_t taken = b2l_spi_count(B2L_GPU_IRQ_JOB, &off);
			b2l_diag_record("B2L GPU IRQ: %llu waits ended by the interrupt, %llu us after it on average (longest %llu us);"
			    " %llu sleeps ran out with the job still running, %llu with the job done and no interrupt; %u raced;"
			    " %llu taken since the start%s%s\n", gB2LIrqWoken, gB2LIrqWoken ? gB2LIrqLagNS / gB2LIrqWoken / 1000 : 0,
			    gB2LIrqLagMaxNS / 1000, gB2LIrqRanOut, gB2LIrqMissed, gB2LGpuIrq.raced_total, taken,
			    gB2LGpuIrq.live ? "" : "; NOT in use now", off ? "; the line was turned off, it came unasked" : "");
		}
		/* Round 144: what the interrupt's start is worth: how long the GPU did nothing with a chain waiting. */
		b2l_diag_record("B2L GPU CHAINS: %llu of 5000 chains started by the interrupt of the one before (%s); with a chain"
		    " waiting the GPU stood still %llu us in all, %llu at most; %llu handed over and taken back\n", gB2LChainFollowed,
		    gB2LChainOn ? "on" : "off", gB2LStillNS / 1000, gB2LStillMaxNS / 1000, gB2LChainBack);
		if (gB2LBesideRuns != 0) {
			b2l_diag_record("B2L GPU BESIDE: of 5000 chains %llu were a pass's geometry drawn beside the pixels of the pass before:"
			    " %llu ms of the GPU's time saved\n", gB2LBesideRuns, gB2LBesideNS / 1000000);
			gB2LBesideEver += gB2LBesideRuns;
			gB2LBesideRuns = gB2LBesideNS = 0;
		}
		if (gB2LNextRuns + gB2LKeepRuns != 0) {
			b2l_diag_record("B2L GPU NEXT: of 5000 chains %llu waited in the GPU's own registers behind the one before; %llu began with the"
			    " address caches as they were\n", gB2LNextRuns, gB2LKeepRuns);
			gB2LNextEver += gB2LNextRuns;
			gB2LKeepEver += gB2LKeepRuns;
			gB2LNextRuns = gB2LKeepRuns = 0;
		}
		if (gB2LEase.downs != 0) {
			b2l_diag_record("B2L GPU EASE: %llu ms at 702 MHz, %llu at 572, %llu at 433; down %u times, up at once for a heavy picture %u\n",
			    gB2LEase.spent[0] / 1000000, gB2LEase.spent[1] / 1000000, gB2LEase.spent[2] / 1000000, gB2LEase.downs, gB2LEase.bursts);
			bzero(gB2LEase.spent, sizeof(gB2LEase.spent));
			gB2LEase.downs = gB2LEase.bursts = 0;
		}
		if (gB2LCarRests != gB2LCarRestsSaid) {
			const uint64_t rests = gB2LCarRests - gB2LCarRestsSaid;
			b2l_diag_record("B2L GPU CAR: the shader cores rested %llu times, %llu ms; back in %llu us, %llu at the most\n", rests,
			    gB2LCarRestNS / 1000000, gB2LCarBackNS / rests / 1000, gB2LCarBackMax / 1000);
			gB2LCarRestsSaid = gB2LCarRests;
			gB2LCarRestNS = gB2LCarBackNS = gB2LCarBackMax = 0;
		}
		if (gB2LMemTurns != gB2LMemTurnsSaid) {
			b2l_diag_record("B2L GPU MEMORY: %llu ms below its highest clock with the display on and the GPU at work, down %llu times\n",
			    gB2LMemLowNS / 1000000, gB2LMemTurns - gB2LMemTurnsSaid);
			gB2LMemTurnsSaid = gB2LMemTurns;
			gB2LMemLowNS = 0;
		}
		gB2LChainFollowedEver += gB2LChainFollowed;
		gB2LChainFollowed = gB2LChainBack = gB2LStillNS = gB2LStillMaxNS = 0;
		gB2LIrqWoken = gB2LIrqLagNS = gB2LIrqLagMaxNS = gB2LIrqRanOut = gB2LIrqMissed = 0;
		boRunNS = boCleanBeforeNS = boCleanAfterNS = boCleanBytes = boCleanSkips = powerUps = powerUpNS = 0;
		if (boFaults != boFaultsSaid) {
			char text[224];
			size_t at = 0;
			text[0] = 0;
			for (unsigned i = 0; i < B2L_FAULT_PIDS && faultBy[i].count != 0 && at + 40 < sizeof(text); i++) {
				at += (size_t)snprintf(text + at, sizeof(text) - at, " pid %d: %u (last 0x%x);", faultBy[i].pid,
				    faultBy[i].count, faultBy[i].status);
			}
			b2l_diag_record("B2L GPU BO: %llu job faults so far, %llu since the last line; by process (-1 the rest):%s\n",
			    boFaults, boFaults - boFaultsSaid, text);
			boFaultsSaid = boFaults;
		}
	}
	if (status != B2L_MALI_STATUS_DONE) {
		unsigned who = 0;
		while (who < B2L_FAULT_PIDS - 1 && faultBy[who].count != 0 && faultBy[who].pid != jobPid) {
			who++;
		}
		if (faultBy[who].count == 0) {
			faultBy[who].pid = who == B2L_FAULT_PIDS - 1 ? -1 : jobPid;
		}
		faultBy[who].count++;
		faultBy[who].status = status;
		/* The first 16 of the boot, and the first 4 of each process. */
		if (boFaults++ < 16 || (faultBy[who].count <= 4 && who < B2L_FAULT_PIDS - 1)) {
			b2l_diag_record("B2L GPU BO: job 0x%llx slot %u status 0x%x js_status=0x%x after %llu us%s; pid %d, "
			    "its fault %u, %llu in all\n", jc, slot,
			    status, b2l_mali_r(&io, B2L_MALI_JS0 + slot * B2L_MALI_JS_STRIDE + B2L_MALI_JS_STATUS), ran / 1000,
			    (status & B2L_MALI_STATUS_MMU_FAULT) ? ", stopped on an MMU fault" : status == 0 ? ", timed out" : "",
			    jobPid, faultBy[who].count, boFaults);
			reportFault((unsigned)boJobs);
			chainNote(jc, slot, faultBy[who].count <= 2);
		}
		recover();
	} else if (reset) {             /* round 177: one behind it went wrong, and one before that is still to be drawn */
		reportFault((unsigned)boJobs);
		recover();
	}
	lastTilerChain = slot == B2L_MALI_SLOT_FRAGMENT ? 0 : jc;
	lastTilerPid = jobPid;
	lastJobNS = nowNS();
	working = false;
	if (idleCall != NULL) {
		thread_call_enter_delayed(idleCall, lastJobTimeout());
	}
	return kIOReturnSuccess;
}

/* The drawing client's buffers, when it closes while other clients stay. */
void
B2LMali::releaseBuffers()
{
	for (unsigned i = 0; i < B2L_MALI_MAX_BUFFERS; i++) {
		if (buffers[i] != NULL) {
			unmapRange(B2L_RT_BUFFER_VA + i * B2L_RT_BUFFER_STEP, buffers[i]->getLength());
			OSSafeReleaseNULL(buffers[i]);
		}
	}
	kernelPass = kernelCode = -1;
}

IOReturn
B2LMali::clientBegin(bool draw)
{
	if (!runtimeReady || (draw && drawOpen)) {
		return kIOReturnExclusiveAccess;
	}
	/* Boot 91: the first call of every boot waited about 12 s for the
	 * runtime lock, which the first client holds while the runtime starts
	 * (tables, reset, ACPM): how long that takes. Round 125: it was
	 * B2L_GPU_LOG_DRAIN_MS, eight times. */
	const uint64_t begun = nowNS();
	if (clients == 0 && !runtimeBegin()) {
		runtimeEnd();
		b2l_diag_record("B2L GPU: runtime start failed\n");
		return kIOReturnNotReady;
	}
	if (clients == 0) {
		b2l_diag_record("B2L GPU: runtime started in %llu ms\n", (nowNS() - begun) / 1000000);
	}
	clients++;
	clientOpen = true;
	drawOpen |= draw;
	b2l_diag_record("B2L GPU: %s client opened by pid %d, %u open\n", draw ? "drawing" : "buffer-object",
	    proc_selfpid(), clients);
	return kIOReturnSuccess;
}

/*
 * Round 144: the chains that wait behind the one that runs are handed to its
 * interrupt (b2l_mali_chain.h). The queue's thread, under runtimeLock, once
 * the GPU is at a chain. The queue keeps them until the thread comes to them.
 * Their surfaces are cleaned now, for all of them: what a chain reads was
 * written before it was queued. Not handed over: a chain that asks for a flush
 * of everything first (diagnostics); any while somebody waits for runtimeLock,
 * or after B2L_CHAIN_GROUP in a row (the temperature is looked at with the GPU
 * still).
 */
#define B2L_CHAIN_GROUP         128u
#define B2L_CHAIN_AFTER_JOBS    10000u          /* some 1400 pictures: a minute or more after the home screen */
#define B2L_CHAIN_TRIAL         5000u           /* chains started by the interrupt, and the mark goes */
static unsigned gB2LChainGroup;
static uint64_t gB2LChainOrder;                 /* under gB2LChainLock: how often the order to come was changed (firstPlace) */

void
B2LMali::chainStage(void *owner)
{
	B2LMali *self = (B2LMali *)owner;
	queuedJob next[B2L_MALI_CHAIN_DEPTH];
	unsigned found = 0;

	if (!gB2LGpuIrq.live || __atomic_load_n(&gB2LChainWanted, __ATOMIC_SEQ_CST) != 0) {
		return;
	}
	IOLockLock(self->queueLock);
	const uint64_t ahead = gB2LChains.staged - gB2LChains.taken, order = gB2LChainOrder;
	struct b2l_first seen = self->first;    /* as it will be when the thread comes to each of them */
	for (uint64_t at = self->queueHead; at < self->queueTail && ahead + found + 1 < B2L_MALI_CHAIN_DEPTH &&
	    gB2LChainGroup + ahead + found < B2L_CHAIN_GROUP; at++) {
		const queuedJob *job = &self->jobs->ring[at % B2L_JOB_QUEUE];
		if (at >= self->queueHead + ahead) {
			if ((job->requirements & B2L_MALI_REQ_FLUSH) || b2l_first_holds(&seen, self->presentDue, job)) {
				break;
			}
			next[found++] = *job;
		}
		b2l_first_took(&seen, job);
	}
	IOLockUnlock(self->queueLock);
	if (found == 0) {
		return;
	}
	self->boSurfacesClean(true);
	IOInterruptState s = IOSimpleLockLockDisableInterrupt(gB2LChainLock);
	if (__atomic_load_n(&gB2LChainWanted, __ATOMIC_SEQ_CST) == 0 && gB2LChains.staged - gB2LChains.taken == ahead &&
	    gB2LChainOrder == order) {
		for (unsigned i = 0; i < found; i++) {
			(void)b2l_mali_chain_stage(&gB2LChains, (next[i].requirements & B2L_MALI_REQ_FS) ? B2L_MALI_SLOT_FRAGMENT :
			    B2L_MALI_SLOT_TILER, next[i].jc, gB2LFlushReduce != 0, next[i].flush, b2l_chain_marks(next[i].requirements),
			    next[i].pid);
		}
	}
	IOSimpleLockUnlockEnableInterrupt(gB2LChainLock, s);
}

/*
 * Round 170: geometry beside pixels (b2l_mali_chain.h), when the chains above have gone well: behind a mark of its own, taken away
 * after so many of them. b2l_gpu_beside=0: never. Off by itself as soon as a chain goes wrong with another beside it.
 */
#define B2L_BESIDE_MARK_PATH    "/usr/local/lib/.b2l-gpu-beside"
#define B2L_BESIDE_TRIAL        5000u

static void
besideTrial(void)
{
	int wanted = 1;

	PE_parse_boot_argn("b2l_gpu_beside", &wanted, sizeof(wanted));
	if (!wanted) {
		b2l_diag_record("B2L GPU BESIDE: off (b2l_gpu_beside=0): one chain at a time\n");
		return;
	}
	if (!b2l_try_begin(B2L_BESIDE_MARK_PATH)) {
		b2l_diag_record("B2L GPU BESIDE: off: TWO TRIES NEVER ENDED (%s); another build tries again\n", B2L_BESIDE_MARK_PATH);
		return;
	}
	b2l_diag_record("B2L GPU BESIDE: from now on a pass's geometry may be drawn beside the pixels of the pass before\n");
	__atomic_store_n(&gB2LChainBeside, 1, __ATOMIC_RELEASE);
	for (unsigned tries = 0; gB2LBesideEver < B2L_BESIDE_TRIAL && __atomic_load_n(&gB2LChainBeside, __ATOMIC_ACQUIRE) != 0 && tries < 600;
	    tries++) {
		IOSleep(1000);
	}
	b2l_try_end(B2L_BESIDE_MARK_PATH);
	b2l_diag_record("B2L GPU BESIDE: the trial is over after %llu: %s\n", gB2LBesideEver,
	    __atomic_load_n(&gB2LChainBeside, __ATOMIC_ACQUIRE) != 0 ? "it stays" : "off");
}

/*
 * Round 177: the display's chains in the slots' second registers, and geometry two passes ahead (b2l_mali_chain.h), when the above has
 * gone well and proveNext() has seen the GPU do it: behind a mark of its own. b2l_gpu_next=0: never. Then the address caches, kept from
 * one chain to the next: b2l_gpu_tables=0: emptied at every start, as until now. Each goes off by itself, until the next start, with the first
 * chain that says it may be its fault.
 */
#define B2L_NEXT_MARK_PATH      "/usr/local/lib/.b2l-gpu-next"
#define B2L_TABLES_MARK_PATH    "/usr/local/lib/.b2l-gpu-tables"
#define B2L_MEMORY_MARK_PATH    "/usr/local/lib/.b2l-mem-ease"  /* round 177: memoryFollows() */

static void
aheadTrial(const char *name, const char *arg, const char *mark, bool can, const char *what, uint32_t *on, const uint64_t *ever, uint64_t enough)
{
	int wanted = 1;

	PE_parse_boot_argn(arg, &wanted, sizeof(wanted));
	if (!wanted || !can) {
		b2l_diag_record("B2L GPU %s: off (%s%s)\n", name, wanted ? "what it needs is not there or is off" : arg, wanted ? "" : "=0");
		return;
	}
	if (!b2l_try_begin(mark)) {
		b2l_diag_record("B2L GPU %s: off: TWO TRIES NEVER ENDED (%s); another build tries again\n", name, mark);
		return;
	}
	b2l_diag_record("B2L GPU %s: from now on %s\n", name, what);
	__atomic_store_n(on, 1, __ATOMIC_RELEASE);
	for (unsigned tries = 0; *(const volatile uint64_t *)ever < enough && __atomic_load_n(on, __ATOMIC_ACQUIRE) != 0 && tries < 600; tries++) {
		IOSleep(1000);
	}
	b2l_try_end(mark);
	b2l_diag_record("B2L GPU %s: the trial is over after %llu: %s\n", name, *ever, __atomic_load_n(on, __ATOMIC_ACQUIRE) != 0 ? "it stays" : "off");
}

/*
 * Round 144: chains are not handed over while iOS starts, and a kernel that
 * hung or fell twice in the first ones leaves it alone (bsd/dev/b2l_try.c).
 * Round 151: from the first chains on when this build has got through all its
 * trials in a start before (b2l_early.h).
 * b2l_gpu_chain=0: never.
 */
void
B2LMali::chainTrial(void *owner, wait_result_t result __unused)
{
	B2LMali *self = (B2LMali *)owner;
	int wanted = 1;

	PE_parse_boot_argn("b2l_gpu_chain", &wanted, sizeof(wanted));
	while (wanted && self->boJobs < B2L_EARLY_CHAINS) {
		IOSleep(250);
	}
	const bool early = wanted && b2l_early();
	while (wanted && !early && self->boJobs < B2L_CHAIN_AFTER_JOBS) {
		IOSleep(2000);
	}
	if (!wanted || !gB2LGpuIrq.live) {
		b2l_diag_record("B2L GPU CHAINS: off (%s): each chain is started by the queue's thread\n",
		    wanted ? "no interrupt" : "b2l_gpu_chain=0");
	} else if (!early && !b2l_try_begin(B2L_CHAIN_MARK_PATH)) {
		b2l_diag_record("B2L GPU CHAINS: off: TWO TRIES NEVER ENDED (%s); another build tries again\n", B2L_CHAIN_MARK_PATH);
	} else {
		b2l_diag_record("B2L GPU CHAINS: from now on a chain's interrupt starts the next one\n");
		__atomic_store_n(&gB2LChainOn, 1, __ATOMIC_RELEASE);
		for (unsigned tries = 0; gB2LChainFollowedEver < B2L_CHAIN_TRIAL && tries < 600; tries++) {
			IOSleep(1000);
		}
		if (!early) {
			b2l_try_end(B2L_CHAIN_MARK_PATH);
		}
		b2l_diag_record("B2L GPU CHAINS: the trial is over, %llu started by the interrupt\n", gB2LChainFollowedEver);
		besideTrial();
		aheadTrial("NEXT", "b2l_gpu_next", B2L_NEXT_MARK_PATH, gB2LNextProven && __atomic_load_n(&gB2LChainBeside, __ATOMIC_ACQUIRE) != 0,
		    "the display's chains wait in the GPU's own registers, and geometry may be two passes ahead", &gB2LChainNext, &gB2LNextEver,
		    B2L_BESIDE_TRIAL);
		aheadTrial("TABLES", "b2l_gpu_tables", B2L_TABLES_MARK_PATH, true, "a chain behind another keeps the address caches", &gB2LChainKeep,
		    &gB2LKeepEver, B2L_BESIDE_TRIAL);
		aheadTrial("MEMORY", "b2l_mem_ease", B2L_MEMORY_MARK_PATH, __atomic_load_n(&gB2LEaseOn, __ATOMIC_RELAXED) != 0,
		    "the memory's clock follows the GPU's when that has little to do", &gB2LMemEase, &gB2LMemTurns, 20);
	}
	self->release();
	thread_terminate(current_thread());
}

/* Boot 97: the queue's runner. One chain at a time, in the ring's order, under runtimeLock. */
void
B2LMali::queueMain(void *owner, wait_result_t result __unused)
{
	B2LMali *self = (B2LMali *)owner;
	bool kept = false;                      /* round 144: the GPU is at the next chain already, runtimeLock stays */
	for (;;) {
		IOLockLock(self->queueLock);
		for (uint64_t deadline;;) {
			if (self->queueHead == self->queueTail) {
				IOLockSleep(self->queueLock, &self->queueTail, THREAD_UNINT);
			} else if (!kept && self->queueHeld(&self->jobs->ring[self->queueHead % B2L_JOB_QUEUE], &deadline)) {
				IOLockSleepDeadline(self->queueLock, &self->queueTail, deadline, THREAD_UNINT);
			} else {
				break;
			}
		}
		const queuedJob job = self->jobs->ring[self->queueHead % B2L_JOB_QUEUE];
		self->queueHead++;
		b2l_first_took(&self->first, &job);
		IOLockWakeup(self->queueLock, &self->queueHead, false);         /* room for a waiting submit */
		IOLockUnlock(self->queueLock);

		uint64_t out[2] = { 0, 0 };
		if (!kept) {
			self->lockRuntime();
			gB2LChainGroup = 0;
		}
		gB2LChainGroup++;
		self->jobPid = job.pid;
		gB2LJobQueuedNS = job.queuedNS;
		gB2LJobFlush = job.flush;
		gB2LJobFlushValid = true;
		IOReturn ret = self->jobSubmit(job.jc, job.requirements, out);
		gB2LJobFlushValid = false;      /* (a chain that was not run leaves nothing for the next job) */
		kept = b2l_mali_chain_ahead(&gB2LChains) != 0;
		if (!kept) {
			IOLockUnlock(self->runtimeLock);
		}
		const uint32_t status = ret == kIOReturnSuccess ? (uint32_t)out[0] : 0xffffffffu;
		if (ret != kIOReturnSuccess) {
			static unsigned said;
			if (said++ < 8) {
				b2l_diag_record("B2L GPU QUEUE: chain %llu (jc 0x%llx) not run: 0x%x\n", job.seq, job.jc, ret);
			}
		}

		IOLockLock(self->queueLock);
		self->jobs->status[job.seq % B2L_JOB_QUEUE] = status;
		self->jobs->over[job.seq % B2L_JOB_QUEUE] = job.seq;
		b2l_first_ended(&self->first, &job);
		/* Round 137: whoever waits for this chain (jobWait), not every waiter at every chain: a frame is some
		 * thirty chains and its thread waits for the last one. */
		IOLockWakeup(self->queueLock, &self->jobs->status[job.seq % B2L_JOB_QUEUE], false);
		/* Round 159: a chain that was passed by is over: so is all up to the last of those that passed it, and whoever
		 * waits for everything up to one of them sleeps at that one's place. */
		while (self->jobs->over[(self->doneSeq + 1) % B2L_JOB_QUEUE] == self->doneSeq + 1) {
			self->doneSeq++;
			if (self->doneSeq != job.seq) {
				IOLockWakeup(self->queueLock, &self->jobs->status[self->doneSeq % B2L_JOB_QUEUE], false);
			}
		}
		const bool note = job.seq % 5000 == 0;
		const uint64_t most = self->queueMax, full = self->queueFullWaits, drains = self->queueDrains,
		    passed = self->firstPassed, before = self->firstBefore;
		if (note) {
			/* (round 144: queueMax was set to 0 at every chain, and the line said 0 or 1) */
			self->queueMax = self->firstPassed = self->firstBefore = 0;
		}
		IOLockUnlock(self->queueLock);
		if (note) {
			b2l_diag_record("B2L GPU QUEUE: %llu chains so far; in the last 5000 at most %llu waiting at once, %llu of the "
			    "display's went before %llu of others; %llu submits waited for room, %llu buffer frees or closes waited "
			    "for the queue\n", job.seq, most, passed, before, full, drains);
		}
	}
}

/* Round 148 (b2l_ahead.h): is this chain to wait for the picture before it, and until when at most? Under queueLock,
 * from the queue's thread, which comes to it only when every chain of that picture is done. */
bool
B2LMali::queueHeld(const queuedJob *job, uint64_t *deadline)
{
	if (!b2l_first_holds(&first, presentDue, job)) {
		return false;
	}
	const uint64_t now = nowNS();
	if (presentHeldNS == 0) {
		presentHeldNS = now;
	}
	if (now - presentHeldNS >= B2L_AHEAD_HOLD_NS) {
		presentDue = presentHeldNS = 0;
		if (presentsLate++ < 8) {
			b2l_diag_record("B2L GPU QUEUE: chain %llu waited %llu ms for the picture before it and goes first\n", job->seq,
			    B2L_AHEAD_HOLD_NS / 1000000);
		}
		return false;
	}
	clock_interval_to_deadline((uint32_t)((B2L_AHEAD_HOLD_NS - (now - presentHeldNS)) / 1000 + 1), kMicrosecondScale, deadline);
	return true;
}

/* The last chain queued by the process that shows the pictures; 0 when it is done: nothing to wait for. */
uint64_t
B2LMali::drawnChain(void)
{
	if (!asyncJobs) {
		return 0;
	}
	IOLockLock(queueLock);
	const uint64_t seq = drawnSeq > b2l_first_done(&first, first.pid, doneSeq) ? drawnSeq : 0;
	IOLockUnlock(queueLock);
	return seq;
}

/*
 * Round 159: chains that are to wait for this picture may have been handed over before anybody knew of it (chainStage):
 * the interrupt would have started them behind its last chain. Taken back; the thread hands over again what may go.
 * Under queueLock.
 */
void
B2LMali::presentTakesBack(uint64_t seq)
{
	if (__atomic_load_n(&gB2LChainOn, __ATOMIC_ACQUIRE) == 0) {
		return;
	}
	IOInterruptState s = IOSimpleLockLockDisableInterrupt(gB2LChainLock);
	const uint64_t ahead = gB2LChains.staged - gB2LChains.taken;
	struct b2l_first seen = first;
	bool held = false;
	for (uint64_t at = queueHead; at < queueTail && at < queueHead + ahead && !held; at++) {
		const queuedJob *job = &jobs->ring[at % B2L_JOB_QUEUE];
		held = b2l_first_holds(&seen, seq, job);
		b2l_first_took(&seen, job);
	}
	if (held) {
		gB2LChainBack += gB2LChains.staged - gB2LChains.run;
		b2l_mali_chain_withdraw(&gB2LChains);
	}
	gB2LChainOrder++;                       /* nor what is on its way there now */
	IOSimpleLockUnlockEnableInterrupt(gB2LChainLock, s);
}

/* The picture whose last chain is `seq` is the next to go onto the panel: what was queued after it waits. */
void
B2LMali::presentIsDue(uint64_t seq)
{
	IOLockLock(queueLock);
	presentDue = seq;
	presentHeldNS = 0;
	presentTakesBack(seq);
	IOLockUnlock(queueLock);
}

/* It is there, or will not get there. */
void
B2LMali::presentIsOver(uint64_t seq)
{
	IOLockLock(queueLock);
	if (presentDue == seq) {
		presentDue = presentHeldNS = 0;
		IOLockWakeup(queueLock, &queueTail, true);
	}
	IOLockUnlock(queueLock);
}

/* `seq` is one of the process that shows the pictures: its own chains up to that one, whoever else still waits. */
bool
B2LMali::chainDone(uint64_t seq, uint64_t milliseconds)
{
	uint64_t out[3] = { 0, 0, 0 };
	jobWait(seq, milliseconds * 1000, out, __atomic_load_n(&first.pid, __ATOMIC_RELAXED));
	return out[0] >= seq;
}

/*
 * Round 159 (b2l_first.h): the place in the ring of a chain of the process that shows the pictures. Under queueLock.
 * Chains it goes before may have been handed over to the interrupt's side already, or be on their way there
 * (chainStage): the first are taken back, the second not handed over (gB2LChainOrder). One the GPU has begun keeps its
 * place, and so does the one after it when the thread has not come to the one that runs yet.
 */
static int gB2LGpuFirst = 1;                    /* b2l_gpu_first=0: in the order they came, whoever they are from */

uint64_t
B2LMali::firstPlace(const queuedJob *job)
{
	if (!gB2LGpuFirst || __atomic_load_n(&gB2LChainOn, __ATOMIC_ACQUIRE) == 0) {
		return queueTail;
	}
	uint64_t at = b2l_first_place(jobs->ring, B2L_JOB_QUEUE, queueHead, queueTail, job);
	if (at == queueTail) {
		return at;
	}
	IOInterruptState s = IOSimpleLockLockDisableInterrupt(gB2LChainLock);
	if (at < queueHead + (gB2LChains.staged - gB2LChains.taken)) {
		gB2LChainBack += gB2LChains.staged - gB2LChains.run;
		b2l_mali_chain_withdraw(&gB2LChains);
		const uint64_t begun = queueHead + (gB2LChains.run > gB2LChains.taken ? gB2LChains.run - gB2LChains.taken : 0);
		if (at < begun) {
			at = begun < queueTail ? begun : queueTail;
		}
	}
	gB2LChainOrder++;
	IOSimpleLockUnlockEnableInterrupt(gB2LChainLock, s);
	if (at != queueTail) {
		firstPassed++;
		firstBefore += queueTail - at;
	}
	return at;
}

/*
 * Round 176 (b2l_heap_rest.h): the memory back behind this client's heaps, from the one that is to queue a chain and before it
 * does. The piece kept ready makes it a matter of page tables; without one the pages are made first, with no lock held.
 */
bool
B2LMali::heapWake(const void *client)
{
	const uint64_t begun = nowNS();
	IOBufferMemoryDescriptor *memory = NULL;
	bool good = true;

	for (;;) {
		if (memory == NULL && (memory = b2l_heap_spare(queueLock)) == NULL &&
		    (memory = b2l_pages_make(B2L_MALI_BO_HEAP_RESIDENT)) == NULL) {
			good = false;
			break;
		}
		lockRuntime();
		IOLockLock(queueLock);
		const int which = b2l_heap_asleep(gB2LHeaps, client);
		IOLockUnlock(queueLock);
		if (which < 0) {                /* all of them, by this thread or another of the client's */
			IOLockUnlock(runtimeLock);
			break;
		}
		struct b2l_mali_bo *bo = &bos[gB2LHeaps[which].handle - 1];
		if (!mapMemory(memory, bo->va, B2L_MALI_BO_HEAP_RESIDENT, false)) {
			unmapRange(bo->va, B2L_MALI_BO_HEAP_RESIDENT);
			IOLockUnlock(runtimeLock);
			good = false;
			break;
		}
		flushTables();
		flushRange(bo->va, B2L_MALI_BO_HEAP_RESIDENT);
		bo->memory->complete();
		bo->memory->release();
		bo->memory = memory;
		memory = NULL;
		bo->resident = B2L_MALI_BO_HEAP_RESIDENT;
		boBytes += bo->resident;
		if (boBytes > boPeak) {
			boPeak = boBytes;
		}
		IOLockLock(queueLock);
		gB2LHeaps[which].asleep = false;
		gB2LHeaps[which].used_ns = nowNS();
		gB2LHeapWakes++;
		IOLockUnlock(queueLock);
		IOLockUnlock(runtimeLock);
	}
	if (memory != NULL) {
		IOLockLock(queueLock);
		if (gB2LHeapSpare == NULL) {
			gB2LHeapSpare = memory;
			memory = NULL;
		}
		IOLockUnlock(queueLock);
		b2l_pages_drop(memory);
	}
	const uint64_t took = nowNS() - begun;
	if (took > gB2LHeapWorstNS) {
		gB2LHeapWorstNS = took;
	}
	if (!good || gB2LHeapWakes <= 4 || gB2LHeapWakes % 100 == 0) {
		b2l_diag_record("B2L GPU HEAPS: pid %d draws again: its heap's memory %s after %llu us (worst %llu); %llu given back so far, "
		    "%llu taken again, %llu from the piece kept ready\n", proc_selfpid(), good ? "is there" : "COULD NOT BE HAD",
		    took / 1000, gB2LHeapWorstNS / 1000, gB2LHeapRests, gB2LHeapWakes, gB2LHeapSpares);
	}
	return good;
}

/* The programs that have not drawn for a while. */
void
B2LMali::heapsRest()
{
	IOBufferMemoryDescriptor *drop[8];
	unsigned dropped = 0, given = 0;
	bool more = false;
	int last = 0;

	lockRuntime();
	for (;;) {
		IOLockLock(queueLock);
		const int which = bos == NULL || dropped == 8 ? -1 : b2l_heap_due(gB2LHeaps, first.pid, doneSeq, nowNS());
		if (which < 0) {
			more = gB2LHeapArmed = b2l_heap_more(gB2LHeaps, first.pid);
			IOLockUnlock(queueLock);
			break;
		}
		struct b2l_mali_bo *bo = &bos[gB2LHeaps[which].handle - 1];
		last = gB2LHeaps[which].pid;
		gB2LHeapRests++;
		IOLockUnlock(queueLock);
		/* From here on a chain of its client's waits in heapWake() for runtimeLock. */
		unmapRange(bo->va, bo->resident);
		IOBufferMemoryDescriptor *memory = (IOBufferMemoryDescriptor *)bo->memory;
		gB2LHeapStand->retain();
		(void)gB2LHeapStand->prepare();
		bo->memory = gB2LHeapStand;
		boBytes -= bo->resident;
		bo->resident = 0;
		given++;
		IOLockLock(queueLock);
		if (gB2LHeapSpare == NULL) {
			gB2LHeapSpare = memory;
		} else {
			drop[dropped++] = memory;
		}
		IOLockUnlock(queueLock);
	}
	const uint64_t held = boBytes;
	IOLockUnlock(runtimeLock);
	for (unsigned i = 0; i < dropped; i++) {
		b2l_pages_drop(drop[i]);
	}
	if (more) {
		uint64_t deadline;
		clock_interval_to_deadline((uint32_t)(B2L_HEAP_REST_NS / 1000000), kMillisecondScale, &deadline);
		thread_call_enter_delayed(gB2LHeapCall, deadline);
	}
	if (given != 0 && (gB2LHeapRests <= 12 || gB2LHeapRests % 100 < given)) {
		b2l_diag_record("B2L GPU HEAPS: %u gave their memory back, the last of pid %d, which had drawn nothing for %llu s; %llu so far, "
		    "%llu MB of objects are left\n", given, last, B2L_HEAP_REST_NS / 1000000000ull, gB2LHeapRests, held >> 20);
	}
}

void
B2LMali::heapsCall(thread_call_param_t owner, thread_call_param_t unused __unused)
{
	((B2LMali *)owner)->heapsRest();
}

IOReturn
B2LMali::jobQueue(const void *client, uint64_t jc, uint64_t requirements, uint64_t *seq)
{
	if (jc == 0 || (requirements & ~(uint64_t)B2L_MALI_REQ_KNOWN)) {
		return kIOReturnBadArgument;
	}
	__asm__ volatile("dsb sy" ::: "memory");        /* the client's write-combined stores, from its own CPU */
	IOLockLock(queueLock);
	for (;;) {
		while (queueTail - queueHead >= B2L_JOB_QUEUE) {
			queueFullWaits++;
			IOLockSleep(queueLock, &queueHead, THREAD_UNINT);
		}
		/* round 176: from here to its place in the ring the lock is not let go, so its heap cannot be taken either */
		if (gB2LHeapCall == NULL || b2l_heap_use(gB2LHeaps, client, queuedSeq + 1, nowNS())) {
			break;
		}
		IOLockUnlock(queueLock);
		if (!heapWake(client)) {
			return kIOReturnNoMemory;
		}
		IOLockLock(queueLock);
	}
	if (gB2LHeapCall != NULL && !gB2LHeapArmed && b2l_heap_more(gB2LHeaps, first.pid)) {
		uint64_t deadline;
		gB2LHeapArmed = true;
		clock_interval_to_deadline((uint32_t)(B2L_HEAP_REST_NS / 1000000), kMillisecondScale, &deadline);
		thread_call_enter_delayed(gB2LHeapCall, deadline);
	}
	queuedJob job;
	job.jc = jc;
	job.requirements = requirements;
	job.pid = proc_selfpid();
	/* The client has written the chain and everything it names (the dsb above): what the GPU flushes from here
	 * on, it flushes after those writes. Nothing to compare with while the cores are off: 0, as Linux has it. */
	/* Round 164: between the question and the register nothing may come: some time after its cores the block goes without power, and
	 * a register of it stops the phone then. The way there is a hundred times longer than these two steps. */
	const boolean_t heard = ml_set_interrupts_enabled(FALSE);
	job.flush = gB2LFlushReduce != 0 && coresOn ? b2l_mali_r(&io, B2L_MALI_LATEST_FLUSH) : 0;
	ml_set_interrupts_enabled(heard);
	job.queuedNS = nowNS();
	job.seq = ++queuedSeq;
	uint64_t at = queueTail;
	if (b2l_fb_pace_queued(job.pid, job.queuedNS)) {
		b2l_first_is(&first, job.pid);
		drawnSeq = job.seq;
		at = firstPlace(&job);
	}
	b2l_first_put(jobs->ring, B2L_JOB_QUEUE, at, queueTail, &job);
	*seq = job.seq;
	queueTail++;
	if (queueTail - queueHead > queueMax) {
		queueMax = queueTail - queueHead;
	}
	IOLockWakeup(queueLock, &queueTail, true);
	IOLockUnlock(queueLock);
	return kIOReturnSuccess;
}

/* Until chain `seq` is done or timeoutUS has passed (0: just ask): out[0] the last
 * chain done (of process `pid`'s own; pid 0: with every chain of everybody's up to
 * it), out[1] that chain's status when it is known, out[2] whether chains
 * are queued at all (libdrm asks with seq 0 when it opens), and whether the
 * asking process may go on while its picture is being drawn (b2l_ahead.h). */
void
B2LMali::jobWait(uint64_t seq, uint64_t timeoutUS, uint64_t *out, int pid)
{
	uint64_t deadline = 0;
	if (timeoutUS != 0) {
		clock_interval_to_deadline((uint32_t)(timeoutUS < 60000000ull ? timeoutUS : 60000000ull), kMicrosecondScale,
		    &deadline);
	}
	IOLockLock(queueLock);
	while (b2l_first_done(&first, pid, doneSeq) < seq && timeoutUS != 0) {
		/* the chain's own place: one 256 chains before it wakes this thread too, which looks and waits again */
		assert_wait_deadline((event_t)&jobs->status[seq % B2L_JOB_QUEUE], THREAD_UNINT, deadline);
		IOLockUnlock(queueLock);
		wait_result_t waited = thread_block(THREAD_CONTINUE_NULL);
		IOLockLock(queueLock);
		if (waited == THREAD_TIMED_OUT) {
			break;
		}
	}
	out[0] = b2l_first_done(&first, pid, doneSeq);
	out[1] = seq != 0 && jobs->over[seq % B2L_JOB_QUEUE] == seq ? jobs->status[seq % B2L_JOB_QUEUE] : 0;
	out[2] = !asyncJobs ? 0 : B2L_MALI_QUEUES | B2L_MALI_BESIDE | (b2l_fb_ahead(proc_selfpid()) ? B2L_MALI_AHEAD : 0);
	IOLockUnlock(queueLock);
}

/* Every chain queued until now done, or until `upTo` when the client says which is the last one to use it: before
 * memory a chain may use goes away. (A client that is wrong has its own chain end with a fault: the object leaves the
 * GPU's tables between two chains, before its pages are free.) */
void
B2LMali::jobDrain(uint64_t upTo)
{
	if (!asyncJobs) {
		return;
	}
	IOLockLock(queueLock);
	const uint64_t last = upTo < queuedSeq ? upTo : queuedSeq;
	const bool busy = doneSeq < last;
	if (busy) {
		queueDrains++;
	}
	IOLockUnlock(queueLock);
	for (unsigned tries = 0; busy && tries < 30; tries++) {
		uint64_t out[3];
		jobWait(last, 1000000, out, 0);
		if (out[0] >= last) {
			return;
		}
		b2l_diag_record("B2L GPU QUEUE: still waiting for chain %llu (done %llu) after %u s\n", last, out[0],
		    tries + 1);
	}
}

/* Round 115: what a surface's lock waits for (b2l_surface_gpu_wait, B2LSurface.cpp). */
bool
B2LMali::queueIdle(uint64_t milliseconds, uint64_t *waitedNS)
{
	*waitedNS = 0;
	if (!asyncJobs) {
		return true;            /* a submit that runs its chain itself is over when it returns */
	}
	IOLockLock(queueLock);
	const uint64_t last = queuedSeq;
	const bool busy = doneSeq < last;
	IOLockUnlock(queueLock);
	if (!busy) {
		return true;
	}
	const uint64_t begin = nowNS();
	uint64_t out[3] = { 0, 0, 0 };
	jobWait(last, milliseconds * 1000, out, 0);
	const uint64_t waited = nowNS() - begin;
	*waitedNS = waited ? waited : 1;
	return out[0] >= last;
}

void
B2LMali::clientEnd(bool draw, void *owner)
{
	if (draw) {
		releaseBuffers();
		drawOpen = false;
	} else {
		boFreeAll(owner);
	}
	if (clients > 0 && --clients == 0) {
		runtimeEnd();
		clientOpen = false;
	}
}

uint64_t
B2LMali::lastJobTimeout()
{
	uint64_t deadline = 0;
	clock_interval_to_deadline(b2l_gpu_car_rests() ? B2L_GPU_CAR_REST_MS : B2L_RT_IDLE_MS + 1, kMillisecondScale, &deadline);
	return deadline;
}

bool
B2LMaliUserClient::initWithTask(task_t task, void *security, UInt32 type)
{
	if (type != B2L_MALI_CLIENT_DRAW && type != B2L_MALI_CLIENT_BO) {
		return false;
	}
	clientTask = task;
	clientType = type;
	return IOUserClient::initWithTask(task, security, type);
}

bool
B2LMaliUserClient::start(IOService *provider)
{
	owner = OSDynamicCast(B2LMali, provider);
	if (owner == NULL || !IOUserClient::start(provider)) {
		return false;
	}
	b2l_task_graphics_memory(clientTask);
	return true;
}

IOReturn
B2LMaliUserClient::clientClose(void)
{
	if (opened) {
		owner->jobDrain(UINT64_MAX);
	}
	owner->lockRuntime();
	/* Round 137: closed for good. A call of another thread still on its way opened the client again, and nobody
	 * would have closed it: its objects and the GPU's runtime stayed for the rest of the boot. */
	closed = true;
	if (opened) {
		owner->clientEnd(clientType == B2L_MALI_CLIENT_DRAW, this);
		opened = false;
	}
	IOLockUnlock(owner->runtimeLock);
	terminate();
	return kIOReturnSuccess;
}

/*
 * S10 port: the framebuffer's scaled present on the GPU. One textured quad,
 * bilinear, from the swapped surface onto the panel surface, through the
 * runtime the backboardd client brought up and under the same lock. Without
 * a client, or for anything unusual, it returns 0 and the framebuffer copies
 * on the CPU. The panel is not cleaned: the CPU never reads it.
 */
static B2LMali *gB2LMaliPresent;

int
B2LMali::presentScaled(uint32_t source_id, uint32_t panel_id, uint32_t width, uint32_t height, uint64_t *gpu_ns)
{
	int done = 0;
	uint64_t src[5] = { 0, 0, 0, 0, 0 }, dst[5] = { 0, 0, 0, 0, 0 };
	lockRuntime();
	if (!clientOpen || runtimeTables == NULL) {
		IOLockUnlock(runtimeLock);
		return 0;
	}
	if (kernelPass < 0 || buffers[kernelPass] == NULL || kernelCode < 0 || buffers[kernelCode] == NULL) {
		uint64_t va = 0, type = 0;
		kernelPass = kernelCode = -1;
		if (createBuffer(B2L_MALI_PASS_BYTES(2), 0, &va, &type) == kIOReturnSuccess) {
			kernelPass = (int)type;
			kernelPassVA = va;
			if (createBuffer(4096, B2L_MALI_BUFFER_CODE, &va, &type) == kIOReturnSuccess) {
				kernelCode = (int)type;
				kernelCodeVA = va;
				uint8_t *code = (uint8_t *)buffers[kernelCode]->getBytesNoCopy();
				bcopy(b2l_mali_shader_textured, code, sizeof(b2l_mali_shader_textured));
				flush_dcache64((addr64_t)code, 4096, FALSE);
			}
		}
		b2l_diag_record("B2L GPU PRESENT: buffers pass=%d code=%d\n", kernelPass, kernelCode);
	}
	if (kernelPass >= 0 && kernelCode >= 0 &&
	    mapSurface(source_id, src) == kIOReturnSuccess && mapSurface(panel_id, dst) == kIOReturnSuccess &&
	    src[4] == 0x42475241 && dst[4] == 0x42475241 && !(src[0] & 63) && !(dst[0] & 63) &&
	    !(src[1] & 63) && !(dst[1] & 63) && src[2] && src[3] && width && height &&
	    width <= dst[2] && height <= dst[3]) {
		struct b2l_mali_target rt = { dst[0], width, height, (uint32_t)dst[1], 0, B2L_RT_BGRA,
			B2L_RT_HEAP_VA, B2L_RT_HEAP_BYTES };
		struct b2l_mali_pass pass;
		b2l_mali_pass_begin(&pass, (uint8_t *)buffers[kernelPass]->getBytesNoCopy(), kernelPassVA, &rt);
		b2l_mali_pass_bounds(&pass, 0, 0, width, height);
		/* Round 148: the picture a point or two beside its place, against burnt-in ones (b2l_pixel_shift.h). */
		static int shifting = -1;
		if (shifting < 0) {
			int on = 1;
			(void)PE_parse_boot_argn("b2l_pixel_shift", &on, sizeof(on));
			shifting = on != 0;
		}
		struct b2l_shift away = { 0, 0 };
		if (shifting) {
			away = b2l_pixel_shift(nowNS());
		}
		struct b2l_mali_quad q = {
			b2l_int_float(0), b2l_int_float(0), b2l_int_float(width), b2l_int_float(height),
			b2l_ratio_float(away.x, width), b2l_ratio_float(away.y, height),
			b2l_ratio_float((int)width + away.x, width), b2l_ratio_float((int)height + away.y, height),
			{ 0, 0, 0, 0 }, kernelCodeVA, src[0], (uint32_t)src[2], (uint32_t)src[3], (uint32_t)src[1],
			B2L_FORMAT_BGRA8_UNORM, B2L_EQ_COPY, 0, 1, 1, 0,
		};
		b2l_mali_pass_add(&pass, &q);
		struct b2l_mali_submit request = { kernelPassVA + B2L_MALI_PASS_DRAWS, kernelPassVA + B2L_MALI_PASS_FRAGMENT,
			(uint32_t)kernelPass, (uint32_t)B2L_MALI_PASS_BYTES(pass.draws), 0, 1, { source_id } };
		uint64_t out[3] = { 0, 0, 0 };
		IOReturn ret = submit(&request, out);
		done = ret == kIOReturnSuccess && out[0] == B2L_MALI_STATUS_DONE;
		if (gpu_ns != NULL) {
			*gpu_ns = out[1] + out[2];
		}
		if (done) {
			kernelPresents++;
		} else if (kernelFailures++ < 8) {
			b2l_diag_record("B2L GPU PRESENT: failed ret=0x%x status=%llu\n", ret, out[0]);
		}
	}
	gB2LChainEndNS = nowNS();       /* the GPU was at this: a chain that waited did not see it idle */
	IOLockUnlock(runtimeLock);
	return done;
}

/* Round 148: one of the two clocks beside the memory's, up or at rest; asked twice, as the memory's. Under runtimeLock.
 * False when nobody answered: then it is not known, and asked for again at the next change. */
bool
B2LMali::restClock(unsigned which, bool full)
{
	static const struct {
		uint32_t domain, full, rest;
		const char *full_arg, *rest_arg;
	} clocks[restCount] = {
		{ B2L_DVFS_INT, B2L_INT_KHZ, B2L_INT_STANDBY_KHZ, "b2l_int_khz", "b2l_int_standby_khz" },
		{ B2L_DVFS_DISP, B2L_DISP_KHZ, B2L_DISP_STANDBY_KHZ, "b2l_disp_khz", "b2l_disp_standby_khz" },
	};
	uint32_t up = clocks[which].full, down = clocks[which].rest;
	PE_parse_boot_argn(clocks[which].full_arg, &up, sizeof(up));
	PE_parse_boot_argn(clocks[which].rest_arg, &down, sizeof(down));
	up = which == restDisplay && displayFull ? B2L_DISP_MOST_KHZ : up;
	down = which == restInterconnect && busLow && down > B2L_INT_REST_KHZ ? B2L_INT_REST_KHZ : down;
	const uint32_t want = full ? up : down;
	if (!acpmReady || up == 0 || down == 0 || want == restKHz[which] || (full && restKHz[which] == 0 && !restAsked[which])) {
		return true;            /* (the last: never brought down, so where the start left it) */
	}
	restAsked[which] = true;
	const bool answered = b2l_acpm_set_rate(&acpm, &acpmDvfs, clocks[which].domain, want) ||
	    b2l_acpm_set_rate(&acpm, &acpmDvfs, clocks[which].domain, want);
	restKHz[which] = answered ? want : 0;
	return answered;
}

/* Round 171: the display's clock while it is on, from the clusters' thread at every look. */
extern "C" uint32_t b2l_fb_link_errors(void);  /* B2LFramebuffer.cpp: what its link and its controller complained of since the last */
void
B2LMali::displayLook(bool still)
{
	static uint32_t moving = 1, resting;
	static unsigned said;

	if (moving == 1) {
		uint32_t up = B2L_DISP_KHZ, low = B2L_DISP_STILL_KHZ;
		PE_parse_boot_argn("b2l_disp_khz", &up, sizeof(up));
		PE_parse_boot_argn("b2l_disp_still_khz", &low, sizeof(low));
		resting = low != 0 && low < up ? low : up;
		moving = up;
	}
	if (panelSleeps || !acpmReady || moving == 0) {
		displayLooks = 0;
		return;
	}
	const uint32_t errors = b2l_fb_link_errors();
	if (displayLooks < B2L_DISP_GRACE) {
		displayLooks++;
	} else if (errors != 0 && said < 20) {
		said++;
		b2l_diag_record("B2L FB: THE LINK TO THE PANEL COMPLAINED: %x (1 not fed in time, 2 two wanted the same, 4 a time ran out), its clock at %u "
		    "kHz%s\n", errors, restKHz[restDisplay], displayFull ? "" : "; at its highest from now on");
		displayFull = true;
	}
	if (errors != 0 && displayLooks >= B2L_DISP_GRACE && memoryEased != 0 && nowNS() - memoryEased < 1000000000ull &&
	    __atomic_exchange_n(&gB2LMemEase, 0, __ATOMIC_ACQ_REL) != 0) {
		b2l_diag_record("B2L GPU MEMORY: OFF until the next start: the link to the panel complained (%x) with the memory slower\n", errors);
	}
	const uint32_t want = displayFull ? B2L_DISP_MOST_KHZ : still ? resting : moving;
	if (want == restKHz[restDisplay] || !b2l_ask_due(&displayAsk, nowNS())) {
		return;
	}
	lockRuntime();
	if (!panelSleeps) {
		const bool answered = b2l_ask_heard(&displayAsk, b2l_acpm_set_rate(&acpm, &acpmDvfs, B2L_DVFS_DISP, want), nowNS());
		restAsked[restDisplay] = true;
		restKHz[restDisplay] = answered ? want : 0;
	}
	IOLockUnlock(runtimeLock);
}

/* Round 149: from the dark's measures; at once when the interconnect is at its first resting rate, else from the next rest. */
void
B2LMali::busRests()
{
	busLow = true;
	lockRuntime();
	const bool now = panelSleeps && restKHz[restInterconnect] == B2L_INT_STANDBY_KHZ, answered = now && restClock(restInterconnect, false);
	IOLockUnlock(runtimeLock);
	b2l_diag_record("B2L ACPM: the interconnect rests at %u kHz from now on%s\n", B2L_INT_REST_KHZ, !now ? "" : answered ? ", now too" : ", no answer now");
}

extern "C" void
b2l_bus_rests(void)
{
	B2LMali *mali = gB2LMaliPresent;
	if (mali != NULL) {
		mali->busRests();
	}
}

/*
 * S10: the memory clock for the display state, from the framebuffer while the
 * panel sleeps (see AppleCLCD::applyBlank): S-Boot leaves it at its top rate
 * and nothing lowered it (boot 31 standby: 410-620 mA); 546 MHz is an entry of
 * the MIF FVMAP table boot 32 logged (421..2093).
 */
void
B2LMali::displayMemory(bool on, bool cores)
{
	int mif = B2L_MIF_KHZ;
	PE_parse_boot_argn("b2l_mif_khz", &mif, sizeof(mif));
	if (mif <= 0) {
		return;
	}
	int standby = B2L_MIF_STANDBY_DEFAULT;
	PE_parse_boot_argn("b2l_mif_standby", &standby, sizeof(standby));
	if (!standby) {
		return;
	}
	/*
	 * Round 113 kept the clock up while the Wi-Fi chip had memory, suspected of boot 112's stop. Boot 113 stopped all
	 * the same with the clock left alone: it was SHA-1 through a NULL table (round 114, docs/wifi-bringup.md). The rule
	 * outlived its reason until round 147: boot 155 drew 430 mA with the display off and nothing running.
	 */
	uint32_t want = on ? (uint32_t)mif : B2L_MIF_STANDBY_KHZ;
	if (runtimeLock == NULL) {
		return;         /* before start() finished: ACPM is not up either */
	}
	if (on && cores) {
		b2l_cores_want(false);          /* round 149: they are back by the time the panel is on */
	}
	lockRuntime();
	memoryFullKHz = (uint32_t)mif;
	panelSleeps = !on;
	const bool screen = restClock(restDisplay, on), rest = restClock(restInterconnect, on);
	bool ready = acpmReady && want != mifKHz;
	/* Once a display change, so asked twice rather than after a pause. Without a reply the clock is not known. */
	int answered = ready && (b2l_acpm_set_rate(&acpm, &acpmDvfs, B2L_DVFS_MIF, want) ||
	    b2l_acpm_set_rate(&acpm, &acpmDvfs, B2L_DVFS_MIF, want));
	if (ready) {
		mifKHz = answered ? want : 0;
	}
	memoryLow = false;
	IOLockUnlock(runtimeLock);
	static unsigned said;
	if (ready && (said++ < 8 || !answered)) {
		b2l_diag_record("B2L ACPM: memory %u kHz, interconnect %u, display %u, %s, reply=%d %d %d\n", want,
		    restKHz[restInterconnect], restKHz[restDisplay], on ? "before the panel wakes" : "panel asleep", answered, rest, screen);
	}
}

/*
 * Round 147, from the clusters' thread at every look: with the panel asleep the memory is slow only while nothing needs it.
 * What needs it is the same that lifts the CPUs then: a load, or a picture drawn for another display. Never while the panel
 * is awake or waking, where its own rule holds (still pictures, stillMemory()): displayMemory(true) ends it first.
 */
void
B2LMali::sleepMemory(bool busy)
{
	static unsigned said;
	/* Looked at without the lock, which asks the GPU's runner for its turn: nearly every look ends here. */
	if (!panelSleeps || mifKHz == (busy ? memoryFullKHz : B2L_MIF_STANDBY_KHZ)) {
		return;
	}
	lockRuntime();
	const uint32_t want = busy ? memoryFullKHz : B2L_MIF_STANDBY_KHZ;
	if (panelSleeps && acpmReady && want != mifKHz && b2l_ask_due(&memoryAsk, nowNS())) {
		const bool answered = b2l_ask_heard(&memoryAsk, b2l_acpm_set_rate(&acpm, &acpmDvfs, B2L_DVFS_MIF, want), nowNS());
		mifKHz = answered ? want : 0;
		(void)restClock(restInterconnect, busy);
		if (said++ < 40 || !answered) {
			b2l_diag_record("B2L ACPM: memory %u kHz, panel asleep and %s, reply=%d\n", want,
			    busy ? "work to do" : "nothing to do", answered);
		}
	}
	IOLockUnlock(runtimeLock);
}

/*
 * Round 177: the memory's clock with the GPU's (b2l_gpu_ease.h). The GPU steps down when it has little to do; the memory stayed at its
 * highest whenever anything moved. Only with the display on, and only where nobody else would feel it: no finger on the glass or
 * lately, no processor loaded, no camera, no video, no car's picture (clusterBoost says so at every look, and at once when a finger comes).
 * Up again with the GPU, before it. What the controller reads is no part of the choice: the lowest step has twenty times that; should its link
 * complain all the same, this goes off until the next start (displayLook).
 */
uint32_t
B2LMali::memoryWanted() const
{
	const uint32_t with = b2l_ease_memory_khz[gB2LEase.step];

	return __atomic_load_n(&gB2LMemEase, __ATOMIC_ACQUIRE) != 0 && __atomic_load_n(&gB2LMemMay, __ATOMIC_RELAXED) && with < memoryFullKHz &&
	    nowNS() >= __atomic_load_n(&gB2LTouchedUntil, __ATOMIC_RELAXED) ? with : memoryFullKHz;
}

/* Under runtimeLock. The still picture's clock and the dark's are not touched. Asked twice on the way up. */
void
B2LMali::memoryFollows()
{
	const uint32_t want = memoryWanted(), was = mifKHz;

	if (panelSleeps || memoryLow || !acpmReady || memoryFullKHz == 0 || want == was || !b2l_ask_due(&memoryAsk, nowNS())) {
		return;
	}
	const bool answered = b2l_ask_heard(&memoryAsk, b2l_acpm_set_rate(&acpm, &acpmDvfs, B2L_DVFS_MIF, want) ||
	    ((was == 0 || want > was) && b2l_acpm_set_rate(&acpm, &acpmDvfs, B2L_DVFS_MIF, want)), nowNS());
	mifKHz = answered ? want : 0;
	gB2LMemTurns += want < was;
	if (want < memoryFullKHz) {
		memoryEased = nowNS();
	}
}

/* From the clusters' thread at every look. */
void
B2LMali::memoryLook(bool may)
{
	const uint64_t now = nowNS(), since = now - memoryLooked;

	memoryLooked = now;
	__atomic_store_n(&gB2LMemMay, may, __ATOMIC_RELAXED);
	if (panelSleeps || memoryLow) {
		return;
	}
	if (mifKHz != 0 && mifKHz < memoryFullKHz) {
		memoryEased = now;
		gB2LMemLowNS += since < 1000000000ull ? since : 0;
	}
	if (mifKHz == memoryWanted()) {         /* (without the lock, which asks the GPU's runner for its turn) */
		return;
	}
	lockRuntime();
	memoryFollows();
	IOLockUnlock(runtimeLock);
}

/* The still picture's clock, down or back up. Under runtimeLock, with the display on. Up is asked for twice, and again at
 * the next occasion as long as nobody answers. */
void
B2LMali::stillChange(bool rest)
{
	static unsigned said;
	int still = B2L_MIF_STILL_KHZ;

	PE_parse_boot_argn("b2l_mif_still", &still, sizeof(still));
	if (panelSleeps || !acpmReady || memoryFullKHz == 0 || memoryLow == rest || still <= 0 || (uint32_t)still >= memoryFullKHz) {
		return;
	}
	const uint32_t want = rest ? (uint32_t)still : memoryWanted();
	const bool answered = b2l_acpm_set_rate(&acpm, &acpmDvfs, B2L_DVFS_MIF, want) ||
	    (!rest && b2l_acpm_set_rate(&acpm, &acpmDvfs, B2L_DVFS_MIF, want));
	mifKHz = answered ? want : 0;
	memoryLow = rest || !answered;  /* (one that was not answered may have been done: up again before any work) */
	if (said++ < 12 || !answered) {
		b2l_diag_record("B2L ACPM: memory %u kHz, the display on and %s, reply=%d\n", want,
		    rest ? "its picture still" : "work to do", answered);
	}
}

/* From the clusters' thread at every look. The GPU's cores off: no picture is being made. */
void
B2LMali::stillMemory(bool rest)
{
	if (panelSleeps || memoryLow == rest || (rest && coresOn)) {
		return;
	}
	lockRuntime();
	if (!rest || (!coresOn && b2l_fb_still_ms() != 0)) {
		stillChange(rest);
	}
	IOLockUnlock(runtimeLock);
}

extern "C" bool b2l_gpu_rest_trial(void);
extern "C" bool
b2l_gpu_rest_trial(void)
{
	return gB2LMaliPresent != NULL && gB2LMaliPresent->blockTrial();
}

extern "C" void
b2l_mif_for_display(int on)
{
	B2LMali *mali = gB2LMaliPresent;
	if (mali != NULL) {
		mali->displayMemory(on != 0, on != 2);
	}
}

/*
 * Round 174: a clock and the voltage it needs, for the two blocks that work now and then. Until then the cameras' bus was made fast by
 * its multiplexer alone, and nobody was told: at 666 MHz it wants 0.72 V, and had them from the display's clock, which stood at 640
 * MHz (0.71 V) until round 171 brought it down to 333 (0.58 V). From there on sites were written wrong now and then, eight in a row with
 * the odd ones a copy of the even: dashes all over a photograph (boot 185). The firmware sets clock and voltage, and undoes both.
 *
 * The voltages are this phone's own, as its firmware's table has them: cameras 650 and 660 MHz 581 mV, 670 and 680 638, 690 719; video 134
 * and 267 MHz 581 mV, 400 613, 534 675, 666 744. So the video block does its work in half the time for the same voltage.
 */
#define B2L_CAMERA_KHZ         690000
#define B2L_CAMERA_REST_KHZ    650000          /* the boot chain's, and stock's when no camera is open */
#define B2L_VIDEO_KHZ          267000          /* b2l_mfc_khz: 0 leaves the boot chain's */
#define B2L_VIDEO_REST_KHZ     134000

/* asked twice; false: nobody answered, and it is not known. Never under a lock that may not sleep */
bool
B2LMali::blockRate(uint32_t domain, uint32_t khz)
{
	if (runtimeLock == NULL) {
		return false;
	}
	lockRuntime();
	const bool answered = acpmReady && (b2l_acpm_set_rate(&acpm, &acpmDvfs, domain, khz) || b2l_acpm_set_rate(&acpm, &acpmDvfs, domain, khz));
	IOLockUnlock(runtimeLock);
	return answered;
}

extern "C" bool b2l_rate_camera(bool on);      /* bsd/dev/b2l_camera.c */
extern "C" bool
b2l_rate_camera(bool on)
{
	return gB2LMaliPresent != NULL && gB2LMaliPresent->blockRate(B2L_DVFS_CAM, on ? B2L_CAMERA_KHZ : B2L_CAMERA_REST_KHZ);
}

extern "C" bool b2l_rate_video(bool on);       /* bsd/dev/b2l_mfc.c */
extern "C" bool
b2l_rate_video(bool on)
{
	uint32_t khz = B2L_VIDEO_KHZ;

	__atomic_store_n(&gB2LVideoOn, on, __ATOMIC_RELAXED);   /* round 177: the memory stays fast */
	PE_parse_boot_argn("b2l_mfc_khz", &khz, sizeof(khz));
	return khz != 0 && gB2LMaliPresent != NULL && gB2LMaliPresent->blockRate(B2L_DVFS_MFC, on ? khz : B2L_VIDEO_REST_KHZ);
}

/* Round 177: another rate while the block is on, for a film of 4K (bsd/dev/mfc/b2l_mfc_rate.h). b2l_mfc_khz given: its rate stays. */
extern "C" bool b2l_rate_video_at(uint32_t khz);
extern "C" bool
b2l_rate_video_at(uint32_t khz)
{
	uint32_t held = 0;

	return !PE_parse_boot_argn("b2l_mfc_khz", &held, sizeof(held)) && gB2LMaliPresent != NULL &&
	    gB2LMaliPresent->blockRate(B2L_DVFS_MFC, khz);
}

/*
 * 2026-11-16: switched off from iOS (no cable), boot 62 came straight back on.
 * Samsung's S2MPS19 RTC driver clears WTSR (bit 6) and SMPL (bit 7) of RTC
 * register 0x01 and SUB_SMPL (bit 3) of 0x03 in its shutdown callback, which
 * the power-off path runs before PS_HOLD drops; left on, the PMIC can start
 * the phone again. The PMIC is reached through ACPM: the device tree's
 * s2mps19mfd has acpm-ipc-channel 2 and speedy channel 0, and acpm_mfd.c packs
 * cmd[0] = type << 8 | reg | channel << 12 (RTC type 2) and cmd[1] = func |
 * value << 8 | mask << 16 (read 0, update 2), the reply's status in cmd[1] bits
 * 31:24 and a read value in bits 15:8. Polled IPC on its own channel, no lock
 * of its own: the power-off path may not sleep. Since round 144 four callers use
 * it (the power-off, the sensor hub's supply, the microphones', the clock), each after b2l_pmic_take().
 */
int
B2LMali::pmicCall(uint8_t func, uint8_t type, uint8_t reg, uint8_t value, uint8_t mask, uint8_t *read, uint8_t speedy)
{
	uint32_t cmd[4] = { (uint32_t)(speedy & 0xf) << 12 | (uint32_t)(type & 0xf) << 8 | reg, (uint32_t)func | (uint32_t)value << 8 | (uint32_t)mask << 16, 0, 0 };
	if (!pmicReady || !b2l_acpm_call(&acpm, &acpmPmic, cmd)) {
		return -1;
	}
	if (read != NULL) {
		*read = (uint8_t)(cmd[1] >> 8);
	}
	return (int)((cmd[1] >> 24) & 0xff);
}

/*
 * Round 144: the microphones and the sensor hub ask the PMIC too, and two callers at once would take each other's place in the
 * channel's queue. The channel is taken by turning a flag, with a bounded wait and no sleep. A call ends within 50 ms by
 * itself, so a flag that stays up for 100 ms belongs to somebody who was stopped for good, the phone going off. Then the
 * power-off goes on without it, for nobody else can go on either (a reply is known by its number: the other's is not
 * taken for its own), and leaves it as it is; the microphones give up.
 */
static bool b2l_pmic_busy;

static bool
b2l_pmic_take(void)
{
	for (uint32_t us = 0; us < 100000; us += 10) {
		if (!__atomic_exchange_n(&b2l_pmic_busy, true, __ATOMIC_ACQUIRE)) {
			return true;
		}
		IODelay(10);
	}
	return false;
}

static void
b2l_pmic_drop(bool taken)
{
	if (taken) {
		__atomic_store_n(&b2l_pmic_busy, false, __ATOMIC_RELEASE);
	}
}

void
B2LMali::pmicPowerOffPrepare()
{
	uint8_t before = 0, after = 0, capsel = 0;
	const bool taken = b2l_pmic_take();     /* once for all five */
	int r0 = pmicCall(B2L_PMIC_FUNC_READ, B2L_PMIC_TYPE_RTC, B2L_PMIC_RTC_WTSR_SMPL, 0, 0, &before);
	int r1 = pmicCall(B2L_PMIC_FUNC_UPDATE, B2L_PMIC_TYPE_RTC, B2L_PMIC_RTC_WTSR_SMPL, 0, B2L_PMIC_WTSR_SMPL_EN, NULL);
	int r2 = pmicCall(B2L_PMIC_FUNC_UPDATE, B2L_PMIC_TYPE_RTC, B2L_PMIC_RTC_CAPSEL, 0, B2L_PMIC_SUB_SMPL_EN, NULL);
	int r3 = pmicCall(B2L_PMIC_FUNC_READ, B2L_PMIC_TYPE_RTC, B2L_PMIC_RTC_WTSR_SMPL, 0, 0, &after);
	int r4 = pmicCall(B2L_PMIC_FUNC_READ, B2L_PMIC_TYPE_RTC, B2L_PMIC_RTC_CAPSEL, 0, 0, &capsel);
	b2l_pmic_drop(taken);
	b2l_diag_record("B2L POWER: PMIC WTSR/SMPL 0x%02x -> 0x%02x, CAPSEL 0x%02x (replies %d %d %d %d %d)\n",
	    before, after, capsel, r0, r1, r2, r3, r4);
}

/*
 * Round 144: the sensor hub's supply (b2l_hub_supply.h), for bsd/dev/b2l_shub.c, from its own thread, 40 s and more
 * after the start.
 */
static int
b2lPmicMainRegister(void *ctx, uint8_t reg, uint8_t value, uint8_t mask, uint8_t *read)
{
	return ((B2LMali *)ctx)->pmicCall(mask != 0 ? B2L_PMIC_FUNC_UPDATE : B2L_PMIC_FUNC_READ, B2L_PMIC_TYPE_MAIN, reg, value, mask, read);
}

int
B2LMali::hubSupply(int what, uint8_t *was, uint8_t *is)
{
	if (!b2l_pmic_take()) {                 /* once for all it asks */
		return B2L_HUB_SUPPLY_FAILED;
	}
	const int answer = b2l_hub_supply_check(&b2lPmicMainRegister, this, what, was, is);
	b2l_pmic_drop(true);
	return answer;
}

extern "C" int b2l_hub_supply(int what, uint8_t *was, uint8_t *is);
extern "C" int
b2l_hub_supply(int what, uint8_t *was, uint8_t *is)
{
	B2LMali *mali = gB2LMaliPresent;

	*was = *is = 0;
	return mali != NULL ? mali->hubSupply(what, was, is) : B2L_HUB_SUPPLY_FAILED;
}

extern "C" void
b2l_pmic_power_off_prepare(void)
{
	B2LMali *mali = gB2LMaliPresent;
	if (mali != NULL) {
		mali->pmicPowerOffPrepare();
	}
}

extern "C" bool b2l_gpu_numbers(struct b2l_gpu_numbers *to);
extern "C" bool
b2l_gpu_numbers(struct b2l_gpu_numbers *to)
{
	B2LMali *mali = gB2LMaliPresent;

	if (mali != NULL) {
		mali->gpuNumbers(to);
	}
	return mali != NULL;
}

/*
 * Round 171 (b2l_guard.h): the mark under which the power chip says that the battery's voltage falls, as stock has it. was: what
 * stood there. 0: done; -1: no answer.
 */
extern "C" int b2l_pmic_droop(bool set, uint8_t *was);
extern "C" int
b2l_pmic_droop(bool set, uint8_t *was)
{
	B2LMali *mali = gB2LMaliPresent;
	if (mali == NULL || !b2l_pmic_take()) {
		return -1;
	}
	int e = mali->pmicCall(B2L_PMIC_FUNC_READ, B2L_PMIC_TYPE_PM, B2L_DROOP_CHIP, 0, 0, was);
	if (e == 0 && set && (*was & B2L_DROOP_CHIP_MASK) != B2L_DROOP_CHIP_VALUE) {
		e = mali->pmicCall(B2L_PMIC_FUNC_UPDATE, B2L_PMIC_TYPE_PM, B2L_DROOP_CHIP, B2L_DROOP_CHIP_VALUE, B2L_DROOP_CHIP_MASK, NULL);
	}
	b2l_pmic_drop(true);
	return e;
}

/*
 * Round 144, for the microphones (B2LMic.h): one register of the PMIC's supplies (type 1), read (func 0) or written
 * (func 1). The only ones that may be written are LDO18M's, "vdd_codec_1p2", the audio codec's core, never above the
 * 1.2 V the device tree gives it, and (round 151, bsd/dev/b2l_nfc.c) LDO22M's, "VDD_NFC_1P8", at 1.8 V exactly, on or
 * off, and (round 164, b2l_touch_power.h) the touch chip's two, each at the voltage it is made for, on or off: a wrong number here must
 * not reach another supply. (Round 171: and LDO28M's, the secure element's, off only: b2l_idle_chips.h. Round 177: and the memory card's two,
 * at 2.8 V, on or off: b2l_card_power.h.) 0: done; -1: refused, no answer, or
 * the channel is somebody else's for longer than a call can take.
 */
static bool
b2l_pmic_may_write(uint32_t reg, uint8_t v)
{
	return (reg == B2L_PMIC_L18CTRL && (v & 0x3f) <= B2L_PMIC_L18_1V2) || (reg == B2L_PMIC_L22CTRL && (v & 0x3f) == B2L_PMIC_L22_1V8) ||
	       b2l_tp_may_write(reg, v) || b2l_idle_card_may(reg, v) || b2l_card_may_write(reg, v);
}
extern "C" int
b2l_pmic_rw(uint32_t type, uint32_t reg, uint32_t func, uint8_t *v)
{
	B2LMali *mali = gB2LMaliPresent;
	if (mali == NULL || v == NULL || type != B2L_PMIC_TYPE_PM || reg > 0xff ||
	    (func != B2L_PMIC_FUNC_READ && (func != B2L_PMIC_FUNC_WRITE || !b2l_pmic_may_write(reg, *v)))) {
		return -1;
	}
	if (!b2l_pmic_take()) {
		return -1;
	}
	const int e = mali->pmicCall((uint8_t)func, (uint8_t)type, (uint8_t)reg, func == B2L_PMIC_FUNC_WRITE ? *v : 0, 0,
	        func == B2L_PMIC_FUNC_READ ? v : NULL);
	b2l_pmic_drop(true);
	return e;
}

/*
 * Round 151: the two PMICs' power meters (b2l_power_meter.h), for B2LSensors.cpp. Any other register is refused, on either
 * chip. The channel is taken for one register at a time: a reading is some forty of them, and nobody waits for all.
 */
extern "C" int b2l_pmic_meter(void *ctx, uint8_t speedy, uint8_t reg, uint8_t value, uint8_t mask, uint8_t *read);
extern "C" int
b2l_pmic_meter(void *ctx __unused, uint8_t speedy, uint8_t reg, uint8_t value, uint8_t mask, uint8_t *read)
{
	B2LMali *mali = gB2LMaliPresent;

	if (mali == NULL || !b2l_meter_may_write(speedy, reg) || (mask == 0 && read == NULL) || !b2l_pmic_take()) {
		return -1;
	}
	const int e = mali->pmicCall(mask != 0 ? B2L_PMIC_FUNC_UPDATE : B2L_PMIC_FUNC_READ, B2L_PMIC_TYPE_PM, reg, value, mask, read, speedy);
	b2l_pmic_drop(true);
	return e;
}

/*
 * Round 144: the PMIC's clock, set from the time iOS has got (B2LPlatformExpert.cpp). Its answer is b2l_rtc_set()'s;
 * -1: no channel, or somebody else has it. A register that does not answer ends it there.
 */
static int
b2lPmicClockRegister(void *ctx, uint8_t reg, int value)
{
	uint8_t v = 0;
	const int e = value < 0 ? ((B2LMali *)ctx)->pmicCall(B2L_PMIC_FUNC_READ, B2L_PMIC_TYPE_RTC, reg, 0, 0, &v) :
	    ((B2LMali *)ctx)->pmicCall(B2L_PMIC_FUNC_WRITE, B2L_PMIC_TYPE_RTC, reg, (uint8_t)value, 0, NULL);
	return e != 0 ? -1 : v;
}

static void
b2lPmicClockDelay(void *, uint32_t us)
{
	IODelay(us);
}

extern "C" int b2l_pmic_clock_set(int64_t seconds);
extern "C" int
b2l_pmic_clock_set(int64_t seconds)
{
	B2LMali *mali = gB2LMaliPresent;

	if (mali == NULL || !b2l_pmic_take()) {
		return -1;
	}
	const int e = b2l_rtc_set(&b2lPmicClockRegister, mali, &b2lPmicClockDelay, seconds);
	b2l_pmic_drop(true);
	return e;
}

bool
b2l_mali_queue_idle(uint64_t milliseconds, uint64_t *waitedNS)
{
	B2LMali *mali = gB2LMaliPresent;
	*waitedNS = 0;
	return mali == NULL || mali->queueIdle(milliseconds, waitedNS);
}

/* Round 148 (b2l_ahead.h): for the framebuffer. */
extern "C" uint64_t
b2l_mali_drawn_chain(void)
{
	B2LMali *mali = gB2LMaliPresent;
	return mali != NULL ? mali->drawnChain() : 0;
}

extern "C" bool
b2l_mali_chain_done(uint64_t seq, uint64_t milliseconds)
{
	B2LMali *mali = gB2LMaliPresent;
	return mali == NULL || mali->chainDone(seq, milliseconds);
}

extern "C" void
b2l_mali_picture_due(uint64_t seq, bool due)
{
	B2LMali *mali = gB2LMaliPresent;
	if (mali != NULL && due) {
		mali->presentIsDue(seq);
	} else if (mali != NULL) {
		mali->presentIsOver(seq);
	}
}

extern "C" int
b2l_mali_present_scaled(uint32_t source_id, uint32_t panel_id, uint32_t width, uint32_t height, uint64_t *gpu_ns)
{
	B2LMali *mali = gB2LMaliPresent;
	return mali != NULL ? mali->presentScaled(source_id, panel_id, width, height, gpu_ns) : 0;
}

IOReturn
B2LMaliUserClient::clientMemoryForType(UInt32 type, IOOptionBits *options, IOMemoryDescriptor **memory)
{
	bool bo = clientType == B2L_MALI_CLIENT_BO;
	if (!opened || (bo ? (type & ~0xffffu) != B2L_MALI_BO_MEMORY(0) : type >= B2L_MALI_MAX_BUFFERS)) {
		return kIOReturnBadArgument;
	}
	owner->lockRuntime();
	IOMemoryDescriptor *buffer = bo ? owner->boMemory(this, type & 0xffffu) : owner->buffers[type];
	if (buffer != NULL && !bo) {
		buffer->retain();
	}
	IOLockUnlock(owner->runtimeLock);
	if (buffer == NULL) {
		return kIOReturnNotFound;
	}
	*options = 0;
	*memory = buffer;
	return kIOReturnSuccess;
}

IOReturn
B2LMaliUserClient::externalMethod(uint32_t selector, IOExternalMethodArguments *args,
    __unused IOExternalMethodDispatch *dispatch, __unused OSObject *target, __unused void *reference)
{
	if (selector == kB2LMaliLog) {
		char text[B2L_MALI_MAX_LOG];
		size_t n = args->structureInputSize;
		if (args->structureInput == NULL || n >= sizeof(text)) {
			return kIOReturnBadArgument;
		}
		bcopy(args->structureInput, text, n);
		text[n] = 0;
		b2l_diag_record("B2L GPU UI: %s\n", text);
		return kIOReturnSuccess;
	}

	/* Boot 97: the queue's selectors take no runtimeLock: the runner holds it
	 * while a chain runs, and a wait must not keep it from running. */
	if (selector == kB2LMaliJobWait) {
		if (args->scalarInputCount != 2 || args->scalarOutputCount != 3) {
			return kIOReturnBadArgument;
		}
		if (owner->queueLock == NULL) {
			args->scalarOutput[0] = args->scalarOutput[1] = args->scalarOutput[2] = 0;
			return kIOReturnSuccess;
		}
		owner->jobWait(args->scalarInput[0], args->scalarInput[1], args->scalarOutput, proc_selfpid());
		return kIOReturnSuccess;
	}
	if (selector == kB2LMaliJobQueue) {
		if (args->scalarInputCount != 2 || args->scalarOutputCount != 1) {
			return kIOReturnBadArgument;
		}
		if (!owner->asyncJobs || !opened || clientType != B2L_MALI_CLIENT_BO) {
			return kIOReturnNotReady;
		}
		return owner->jobQueue(this, args->scalarInput[0], args->scalarInput[1], &args->scalarOutput[0]);
	}
	if (selector == kB2LMaliBoFree) {
		owner->jobDrain(args->scalarInputCount == 2 ? args->scalarInput[1] : UINT64_MAX);
	}
	IOBufferMemoryDescriptor *made = NULL;
	if (selector == kB2LMaliBoCreate && args->scalarInputCount == 2 && clientType == B2L_MALI_CLIENT_BO) {
		made = owner->boPagesMake(args->scalarInput[0], args->scalarInput[1]);
	}
	const IOReturn ret = externalMethodLocked(selector, args, &made);
	if (made != NULL) {             /* no object came of them */
		made->complete();
		made->release();
	}
	return ret;
}

IOReturn
B2LMaliUserClient::externalMethodLocked(uint32_t selector, IOExternalMethodArguments *args, IOBufferMemoryDescriptor **made)
{
	IOReturn ret = kIOReturnUnsupported;
	owner->lockRuntime();
	bool draw = clientType == B2L_MALI_CLIENT_DRAW;
	if (closed) {
		IOLockUnlock(owner->runtimeLock);
		return kIOReturnNotOpen;
	}
	if (!opened) {
		ret = owner->clientBegin(draw);
		if (ret != kIOReturnSuccess) {
			IOLockUnlock(owner->runtimeLock);
			return ret;
		}
		opened = true;
		ret = kIOReturnUnsupported;
	}
	/* Drawing selectors for the drawing client, buffer objects for the others. */
	bool drawing = selector == kB2LMaliCreateBuffer || selector == kB2LMaliMapSurface ||
	    selector == kB2LMaliMapRange || selector == kB2LMaliSubmit;
	bool objects = selector == kB2LMaliBoCreate || selector == kB2LMaliBoFree || selector == kB2LMaliJobSubmit ||
	    selector == kB2LMaliBoImport;
	if ((drawing && !draw) || (objects && draw)) {
		IOLockUnlock(owner->runtimeLock);
		return kIOReturnUnsupported;
	}
	switch (selector) {
	case kB2LMaliCreateBuffer:
		if (args->scalarInputCount == 2 && args->scalarOutputCount == 2) {
			ret = owner->createBuffer(args->scalarInput[0], args->scalarInput[1],
			    &args->scalarOutput[0], &args->scalarOutput[1]);
		} else {
			ret = kIOReturnBadArgument;
		}
		break;
	case kB2LMaliMapSurface:
		if (args->scalarInputCount == 1 && args->scalarOutputCount == 5) {
			ret = owner->mapSurface((uint32_t)args->scalarInput[0], args->scalarOutput);
		} else {
			ret = kIOReturnBadArgument;
		}
		break;
	case kB2LMaliMapRange:
		if (args->scalarInputCount == 2 && args->scalarOutputCount == 1) {
			ret = owner->mapRange(clientTask, args->scalarInput[0], args->scalarInput[1], args->scalarOutput);
		} else {
			ret = kIOReturnBadArgument;
		}
		break;
	case kB2LMaliSubmit:
		if (args->structureInputSize == sizeof(struct b2l_mali_submit) && args->scalarOutputCount == 3 &&
		    args->structureInput != NULL) {
			struct b2l_mali_submit request;
			bcopy(args->structureInput, &request, sizeof(request));
			ret = owner->submit(&request, args->scalarOutput);
		} else {
			ret = kIOReturnBadArgument;
		}
		break;
	case kB2LMaliProps:
		if (args->structureOutput != NULL && args->structureOutputSize >= sizeof(owner->props)) {
			bcopy(&owner->props, args->structureOutput, sizeof(owner->props));
			args->structureOutputSize = sizeof(owner->props);
			ret = kIOReturnSuccess;
		} else {
			ret = kIOReturnBadArgument;
		}
		break;
	case kB2LMaliBoCreate:
		if (args->scalarInputCount == 2 && args->scalarOutputCount == 2) {
			ret = owner->boCreate(this, args->scalarInput[0], args->scalarInput[1], made,
			    &args->scalarOutput[0], &args->scalarOutput[1]);
		} else {
			ret = kIOReturnBadArgument;
		}
		break;
	case kB2LMaliBoFree:
		ret = args->scalarInputCount == 1 || args->scalarInputCount == 2 ? owner->boFree(this, args->scalarInput[0]) :
		    kIOReturnBadArgument;
		break;
	case kB2LMaliBoImport:
		if (args->scalarInputCount == 1 && args->scalarOutputCount == 8) {
			ret = owner->boImport(this, (uint32_t)args->scalarInput[0],
			    (args->scalarInput[0] & B2L_MALI_IMPORT_READ) != 0, args->scalarOutput);
		} else {
			ret = kIOReturnBadArgument;
		}
		break;
	case kB2LMaliJobSubmit:
		if (args->scalarInputCount == 2 && args->scalarOutputCount == 2) {
			owner->jobPid = proc_selfpid();
			ret = owner->jobSubmit(args->scalarInput[0], args->scalarInput[1], args->scalarOutput);
		} else {
			ret = kIOReturnBadArgument;
		}
		break;
	case kB2LMaliInfo:
		if (args->scalarOutputCount == 3) {
			args->scalarOutput[0] = B2L_RT_HEAP_VA;
			args->scalarOutput[1] = B2L_RT_HEAP_BYTES;
			args->scalarOutput[2] = owner->cleanNS;
			ret = kIOReturnSuccess;
		} else {
			ret = kIOReturnBadArgument;
		}
		break;
	default:
		break;
	}
	IOLockUnlock(owner->runtimeLock);
	return ret;
}

bool
B2LMali::start(IOService *provider)
{
	gB2LMaliPresent = this;     /* S10 port: framebuffer present, see presentScaled */
	if (!IOService::start(provider)) {
		return false;
	}
	int enabled = 1;
	if (PE_parse_boot_argn("b2l_gpu", &enabled, sizeof(enabled)) && !enabled) {
		b2l_diag_record("B2L GPU: disabled by boot argument\n");
		return false;
	}
	PE_parse_boot_argn("b2l_gpu_poll_sleep", &gB2LGpuPollSleep, sizeof(gB2LGpuPollSleep));
	b2l_diag_record("B2L GPU: waits for jobs %s\n", gB2LGpuPollSleep ? "sleep between polls" : "spin");
	turnLock = IOLockAlloc();
	runtimeLock = IOLockAlloc();    /* last: others take it to mean both are there */
	if (runtimeLock == NULL || turnLock == NULL) {
		return false;
	}
	thread_t thread;
	int async = 1;
	PE_parse_boot_argn("b2l_gpu_async", &async, sizeof(async));
	jobs = async ? (struct jobQueueMemory *)IOMallocZeroData(sizeof(*jobs)) : NULL;
	queueLock = jobs != NULL ? IOLockAlloc() : NULL;
	if (queueLock != NULL) {
		retain();
		if (kernel_thread_start(&B2LMali::queueMain, this, &thread) == KERN_SUCCESS) {
			thread_set_thread_name(thread, "b2l gpu queue");
			thread_deallocate(thread);
			asyncJobs = true;
		} else {
			release();
		}
	}
	int heaps = 1;
	PE_parse_boot_argn("b2l_heap_rest", &heaps, sizeof(heaps));
	if (asyncJobs && heaps != 0) {
		gB2LHeapStand = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, kIODirectionInOut, PAGE_SIZE, PAGE_SIZE);
		gB2LHeapCall = gB2LHeapStand != NULL ? thread_call_allocate(&B2LMali::heapsCall, (thread_call_param_t)this) : NULL;
	}
	b2l_diag_record("B2L GPU HEAPS: a program that does not draw %s\n", gB2LHeapCall != NULL ?
	    "lends its heap's memory to those that do" : "keeps its heap's memory (b2l_heap_rest=0)");
	gB2LChainLock = IOSimpleLockAlloc();
	if (asyncJobs && gB2LChainLock != NULL) {
		retain();
		if (kernel_thread_start(&B2LMali::chainTrial, this, &thread) == KERN_SUCCESS) {
			thread_deallocate(thread);
		} else {
			release();
		}
	}
	PE_parse_boot_argn("b2l_gpu_first", &gB2LGpuFirst, sizeof(gB2LGpuFirst));
	int flushred = 1;
	PE_parse_boot_argn("b2l_gpu_flushred", &flushred, sizeof(flushred));
	gB2LFlushReduce = asyncJobs && flushred != 0;
	b2l_diag_record("B2L GPU: job chains %s; %s\n", asyncJobs ? "queued and run by a thread of their own (b2l_gpu_async)" :
	    "run inside each submit (synchronous)", gB2LFlushReduce ? "a queued job skips the cache flush at its start when "
	    "the GPU has flushed since it was queued (b2l_gpu_flushred)" : "every job starts with a cache flush");
	retain();
	if (kernel_thread_start(&B2LMali::threadMain, this, &thread) != KERN_SUCCESS) {
		release();
		return false;
	}
	thread_set_thread_name(thread, "b2l gpu start");
	thread_deallocate(thread);
	return true;
}
