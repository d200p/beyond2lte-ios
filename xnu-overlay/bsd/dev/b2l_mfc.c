// SPDX-License-Identifier: MIT-0
/*
 * S10 port, round 136: the Exynos 9820's video codec block (MFC, version 0x1300): switched on, its address tables made,
 * its firmware started. Decoding is b2l_mfc_dec.c, which owns /dev/hakios-mfc and calls b2l_mfc_start() here when the
 * device is first opened.
 *
 * Ported from Scion's driver of the Exynos 9810's block (Scion-Project/xnu, branch scion/xnu-12377 at 0c97181a,
 * bsd/dev/starlte_mfc.c, MIT-0): the order of the steps, the firmware's start and its checks are theirs. What is this
 * phone's own, read as facts in Samsung's kernel for it and in the phone's own device tree:
 *   - the addresses, one power bit instead of four, two clocks (the codec's and the wireless display's) and the secure
 *     monitor's call after the domain came on, which here ends in 2;
 *   - the block's two SysMMUs translate (mfc/b2l_sysmmu.h) where Scion lets addresses pass through: the block then
 *     needs no memory of a special kind, and cannot write to a page it was not given;
 *   - the firmware comes from the kernel image's slot (mfc/b2l_mfc_slot.h), filled on the owner's computer.
 *
 * At boot nothing of the hardware is touched. A phone that plays no video never switches the block on. At the first
 * open: the power domain, the monitor's call, the clocks, the tables, the SysMMUs on and read back, the firmware
 * copied, the block's processor started, SYS_INIT, the firmware's date. A step that fails ends there: the processor
 * is stopped if it ran, the SysMMUs let nothing through any more, and video stays in iOS's software decoders until the
 * next boot. Its clocks are asked for only while a client has the device, and since round 171 it has no power a little
 * after the last one went (b2l_mfc_stop(); b2l_mfc_rest=0: once on it stays on).
 *
 * Round 151: the same block encodes (b2l_mfc_enc.c, over the decoder's lock and this file's tables).
 *
 * Its rate comes from the firmware, with the voltage for it (round 174, b2l_rate_video() of B2LMali.cpp), and round 177 raises it
 * for a film of 4K (b2l_mfc_wants). Not here: the multimedia cache in front of the block (off: everything passes it), the
 * interrupt (answers are polled).
 * b2l_mfc=0 leaves all of it out, b2l_mfc=2 leaves HEVC out. Log lines start with "B2L MFC:".
 */
#if defined(ARM64_BOARD_CONFIG_B2L)
#include <kern/clock.h>
#include <libkern/libkern.h>
#include <pexpert/pexpert.h>
#include <sys/errno.h>
#include <sys/param.h>
#include <sys/systm.h>
#include <arm64/b2l_diag.h>
#include "mfc/b2l_mfc.h"
#include "mfc/b2l_mfc_rate.h"
#include "mfc/b2l_mfc_slot.h"
#include "mfc/b2l_sysmmu.h"
#include "mfc/hakios.mfc_fw.h"

extern vm_offset_t ml_io_map(vm_offset_t phys_addr, vm_size_t size);
extern bool b2l_rate_video(bool on);            /* iokit/Kernel/arm/B2LMali.cpp */
extern bool b2l_rate_video_at(uint32_t khz);
extern void delay(int usec);
extern void IOSleep(unsigned milliseconds);
extern void b2l_sha256(const void *, size_t, uint8_t[32]);

#define say(...)                b2l_diag_record("B2L MFC: " __VA_ARGS__)

/* this phone's places */
#define PMU_PA                  0x15860000UL
#define PMU_SIZE                0x3000UL
#define PMU_MFC_CONFIG          0x2600u         /* bit 0: on */
#define PMU_MFC_STATUS          0x2604u
#define CMU_TOP_PA              0x1A240000UL
#define CMU_SIZE                0x8000UL
#define TOP_MUX_MFC             0x109Cu
#define TOP_MUX_WFD             0x10A0u
#define TOP_DIV_MFC             0x188Cu
#define TOP_DIV_WFD             0x1890u
#define TOP_GATE_MFC            0x20A8u
#define TOP_GATE_WFD            0x20ACu
#define TOP_GATE_MANUAL         (1u << 20)
#define TOP_GATE_ON             (1u << 21)
#define CMU_MFC_PA              0x18800000UL
#define CMU_MFC_USER_MFC        0x0100u         /* bit 4: CMU_TOP's clock rather than the oscillator's; bit 7: busy */
#define CMU_MFC_USER_WFD        0x0120u
#define CMU_MFC_QCH_FIRST       0x300Cu         /* the domain's clock gates, one word each; bit 1: the clock is asked for */
#define CMU_MFC_QCH_LAST        0x305Cu
#define CMU_MFC_QCH_COUNT       ((CMU_MFC_QCH_LAST - CMU_MFC_QCH_FIRST) / 4 + 1)
#define QCH_REQ                 (1u << 1)
#define MFC_PA                  0x188D0000UL
#define MFC_SIZE                0x10000UL
#define SYSMMU0_PA              0x18890000UL
#define SYSMMU1_PA              0x188B0000UL
#define SYSMMU_SIZE             0x9000UL
#define SYSREG_MFC_PA           0x18810000UL
#define SYSREG_SIZE             0x1000UL
#define SYSREG_MFC_DRCG         0x0104u
#define SYSREG_MFC_MEMCLK       0x0108u         /* bit 0 */
#define MONITOR_DOMAIN          0x82000410u     /* the secure monitor's "a power domain came on (1), goes off (0)" call */
#define MONITOR_MFC             0x18820204u
#define MONITOR_GROUP           2u

/* the block's registers; 0xF000 and up is where the firmware takes commands and leaves answers */
#define RISC_ON                 0x0000u
#define RISC2HOST_INT           0x003Cu
#define HOST2RISC_INT           0x0044u
#define RISC_BASE_ADDRESS       0x0054u
#define MFC_RESET               0x1070u
#define HOST2RISC_CMD           0x1100u
#define RISC2HOST_CMD           0x1104u
#define MFC_OFF                 0x7120u
#define FW_VERSION              0xF000u
#define CONTEXT_MEM_ADDR        0xF014u
#define CONTEXT_MEM_SIZE        0xF018u
#define MFC_VERSION             0xF028u
#define ERROR_CODE              0xF074u
#define H2R_SYS_INIT            1u
#define R2H_MASK                0x1FFFFu
#define R2H_SYS_INIT            1u
#define R2H_FW_STATUS           12u
#define VERSION_9820            0x1300u

/* volatile: the compiler must not take the bytes it sees here for the bytes that will be there. */
__attribute__((used, section("__DATA,__b2l_mfcfw")))
volatile struct b2l_mfc_slot b2l_mfc_slot_image = { B2L_MFC_SLOT_MAGIC_INIT, 0, 0, { 0 }, { 0 } };

static volatile uint8_t *regs, *pmu, *cmu_top, *cmu_mfc, *mmu[2];
static uint32_t gate_found[CMU_MFC_QCH_COUNT];  /* the domain's clock gates as they came on */
static bool gates_known;
/* round 171: what the domain forgets without power beside its gates, as it was the first time it lost it */
static const uint16_t kept_at[] = { 0x1804, CMU_MFC_USER_WFD, CMU_MFC_USER_MFC, 0x0800 };
#define KEPT_CMU                (sizeof(kept_at) / sizeof(kept_at[0]))
static uint32_t kept[KEPT_CMU + 2], top_found[2];
static bool kept_known, top_known;
static bool reachable;                          /* the domain has power, the monitor's word and its clocks */
static uint32_t starts;                         /* how often the firmware was started; the first two are told in full */
static volatile uint8_t *sysreg;
#define told(...)               do { if (starts < 2) { say(__VA_ARGS__); } } while (0)
static uint8_t *window;
static uint32_t *tables;
static void *window_memory, *tables_memory;
static bool fresh;                              /* no firmware has had the window yet: every zero of it is still to go to RAM */
static bool translating;                        /* both SysMMUs read back as on */
static struct b2l_mfc_block block;

static inline uint32_t
rd(volatile uint8_t *b, uint32_t off)
{
	return *(volatile uint32_t *)((uintptr_t)b + off);
}

static inline void
wr(volatile uint8_t *b, uint32_t off, uint32_t v)
{
	__builtin_arm_dsb(15);
	*(volatile uint32_t *)((uintptr_t)b + off) = v;
	__builtin_arm_dsb(15);
}

static uint64_t
monitor(uint64_t function, uint64_t first, uint64_t second, uint64_t third)
{
	register uint64_t x0 __asm__("x0") = function;
	register uint64_t x1 __asm__("x1") = first;
	register uint64_t x2 __asm__("x2") = second;
	register uint64_t x3 __asm__("x3") = third;

	__asm__ volatile ("smc #0" : "+r" (x0), "+r" (x1), "+r" (x2), "+r" (x3) : :
	    "x4", "x5", "x6", "x7", "x8", "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17", "memory");
	return x0;
}

static bool
wait_bits(volatile uint8_t *b, uint32_t off, uint32_t mask, uint32_t want, uint32_t us)
{
	for (uint32_t i = 0; i < us; i += 10) {
		if ((rd(b, off) & mask) == want) {
			return true;
		}
		delay(10);
	}
	return (rd(b, off) & mask) == want;
}

void
b2l_mfc_out(const void *memory, uint32_t bytes)
{
	const uintptr_t line = (uintptr_t)4 << ((__builtin_arm_rsr64("CTR_EL0") >> 16) & 0xf), end = (uintptr_t)memory + bytes;

	__builtin_arm_dsb(15);
	for (uintptr_t at = (uintptr_t)memory & ~(line - 1); at < end; at += line) {
		__asm__ volatile ("dc civac, %0" : : "r" (at) : "memory");
	}
	__builtin_arm_dsb(15);
}

/* ---- the address tables ---- */

static uint64_t
tables_pa(void *ctx, uint32_t offset)
{
	return b2l_mfc_memory_pa(ctx, offset);
}

static void
mmu_wr(void *ctx, uint32_t reg, uint32_t value)
{
	wr((volatile uint8_t *)ctx, reg, value);
}

static uint32_t
mmu_rd(void *ctx, uint32_t reg)
{
	return rd((volatile uint8_t *)ctx, reg);
}

/* the words changed for [at, at + bytes) to memory (the walk does not look into our caches), and the old ones forgotten */
static void
tables_changed(uint32_t at, uint32_t bytes)
{
	/* every MB that [at, at + bytes) touches: an encoder's buffers begin anywhere in one */
	for (uint32_t mb = at / B2L_SYSMMU_MB; mb <= (at + bytes - 1) / B2L_SYSMMU_MB; mb++) {
		const uint32_t *word = b2l_sysmmu_words(tables, mb * B2L_SYSMMU_MB);

		if (word != NULL) {
			b2l_mfc_out((const void *)((uintptr_t)word & ~(uintptr_t)(B2L_SYSMMU_L2_BYTES - 1)), B2L_SYSMMU_L2_BYTES);
		}
	}
	for (unsigned i = 0; translating && i < 2; i++) {
		wr(mmu[i], B2L_SYSMMU_FLUSH_ALL, 1);
		(void)rd(mmu[i], B2L_SYSMMU_STATUS);    /* the write is there before the block is spoken to */
	}
}

static int
give(uint32_t at, void *descriptor, uint32_t bytes)
{
	uint32_t done;

	for (done = 0; done < bytes; done += B2L_SYSMMU_PAGE) {
		if (!b2l_sysmmu_map(tables, at + done, b2l_mfc_memory_pa(descriptor, done))) {
			for (uint32_t back = 0; back < done; back += B2L_SYSMMU_PAGE) {
				b2l_sysmmu_unmap(tables, at + back);
			}
			tables_changed(at, bytes);
			return EINVAL;
		}
	}
	tables_changed(at, bytes);
	return 0;
}

int
b2l_mfc_give(uint32_t region, void *descriptor, uint32_t bytes)
{
	if (region >= B2L_MFC_REGIONS || bytes == 0 || bytes > (B2L_MFC_REGIONS - region) * B2L_MFC_FRAME_BYTES || tables == NULL) {
		return EINVAL;
	}
	return give(b2l_mfc_region_at(region), descriptor, bytes);
}

static void
take(uint32_t at, uint32_t bytes)
{
	for (uint32_t done = 0; done < bytes; done += B2L_SYSMMU_PAGE) {
		b2l_sysmmu_unmap(tables, at + done);
	}
	tables_changed(at, bytes);
}

void
b2l_mfc_take(uint32_t region, uint32_t bytes)
{
	if (region >= B2L_MFC_REGIONS || bytes > (B2L_MFC_REGIONS - region) * B2L_MFC_FRAME_BYTES || tables == NULL) {
		return;
	}
	take(b2l_mfc_region_at(region), bytes);
}

/* Round 151, for the encoder: memory at [at, at + bytes) of its place `place`, whole pages; and away again. */
static bool
place_holds(uint32_t place, uint32_t at, uint32_t bytes)
{
	return place < B2L_MFC_ENC_PLACES && (at & (B2L_SYSMMU_PAGE - 1)) == 0 && bytes != 0 && bytes <= B2L_MFC_ENC_BYTES &&
	    at <= B2L_MFC_ENC_BYTES - bytes && tables != NULL;
}

int
b2l_mfc_place(uint32_t place, uint32_t at, void *descriptor, uint32_t bytes)
{
	return place_holds(place, at, bytes) ? give(B2L_MFC_ENC_AT + place * B2L_MFC_ENC_BYTES + at, descriptor, bytes) : EINVAL;
}

void
b2l_mfc_unplace(uint32_t place, uint32_t at, uint32_t bytes)
{
	if (place_holds(place, at, bytes)) {
		take(B2L_MFC_ENC_AT + place * B2L_MFC_ENC_BYTES + at, bytes);
	}
}

/*
 * Round 151: a picture is read in whole blocks and a little ahead, and a surface may end with its last page. The page after a
 * frame's `bytes` is the window's last one while the encoder reads the frame: a read ahead finds something there, whatever it
 * is (it is thrown away), and is no fault. Nothing is written to it: this is for pictures that are only read.
 */
bool
b2l_mfc_tail(uint32_t region, uint32_t bytes, bool there)
{
	const uint32_t at = b2l_mfc_region_at(region) + (bytes + B2L_SYSMMU_PAGE - 1) / B2L_SYSMMU_PAGE * B2L_SYSMMU_PAGE;

	if (region >= B2L_MFC_REGIONS || bytes == 0 || bytes > B2L_MFC_FRAME_BYTES - B2L_SYSMMU_PAGE || tables == NULL) {
		return false;
	}
	if (!there) {
		take(at, B2L_SYSMMU_PAGE);
		return true;
	}
	if (!b2l_sysmmu_map(tables, at, b2l_mfc_memory_pa(window_memory, B2L_MFC_WINDOW_BYTES - B2L_SYSMMU_PAGE))) {
		return false;
	}
	tables_changed(at, B2L_SYSMMU_PAGE);
	return true;
}

bool
b2l_mfc_faults(const char *when)
{
	bool any = false;

	for (unsigned i = 0; translating && i < 2; i++) {
		const uint32_t status = rd(mmu[i], B2L_SYSMMU_INT_STATUS);

		if (status != 0) {
			const uint32_t info = rd(mmu[i], B2L_SYSMMU_FAULT_INFO);

			any = true;
			say("%s: SysMMU %u says %#x: a %s at %#x (%#x), which no table has\n", when, i, status, (info & (1u << 20)) ? "write" : "read",
			    rd(mmu[i], B2L_SYSMMU_FAULT_AT), info);
			wr(mmu[i], B2L_SYSMMU_INT_CLEAR, status);
		}
	}
	return any;
}

void
b2l_mfc_shut(void)
{
	for (unsigned i = 0; translating && i < 2; i++) {
		wr(mmu[i], B2L_SYSMMU_CTRL, B2L_SYSMMU_BLOCKED);
	}
}

static bool
tables_make(void)
{
	tables_memory = b2l_mfc_memory(B2L_MFC_TABLE_BYTES, (uint8_t **)&tables);
	window_memory = b2l_mfc_memory(B2L_MFC_WINDOW_BYTES, &window);
	if (tables_memory == NULL || window_memory == NULL) {
		say("tables: no memory for them (%u KB) or for the window (%u MB)\n", B2L_MFC_TABLE_BYTES >> 10, B2L_MFC_WINDOW_BYTES >> 20);
		return false;
	}
	if (!b2l_sysmmu_name_tables(tables, tables_pa, tables_memory)) {
		say("tables: their memory will not do (the first page at %#llx)\n", b2l_mfc_memory_pa(tables_memory, 0));
		return false;
	}
	if (give(B2L_MFC_WINDOW_AT, window_memory, B2L_MFC_WINDOW_BYTES) != 0) {
		say("tables: the window's pages will not do\n");
		return false;
	}
	b2l_mfc_out(tables, B2L_MFC_TABLE_BYTES);
	fresh = true;
	return true;
}

/* given back; the block does not run, or never had it */
static void
tables_end(void)
{
	if (tables_memory != NULL) {
		b2l_mfc_memory_free(tables_memory);
	}
	if (window_memory != NULL) {
		b2l_mfc_memory_free(window_memory);
	}
	tables = NULL;
	window = NULL;
	tables_memory = window_memory = NULL;
}

bool
b2l_mfc_room(void)
{
	if (tables == NULL && !tables_make()) {
		tables_end();
		return false;
	}
	return true;
}

/* ---- round 177: the clock, by what there is to do ---- */

static uint32_t wanted[B2L_MFC_WORKERS], rate_now;      /* kHz; under the lock of whoever has the block (b2l_mfc_lock) */
static uint64_t worked_at;                              /* the last picture; read without the lock */
static uint32_t rate_changes;

static void
rate_follow(void)
{
	uint32_t khz = B2L_MFC_KHZ_LEAST;

	for (uint32_t i = 0; i < B2L_MFC_WORKERS; i++) {
		khz = wanted[i] > khz ? wanted[i] : khz;
	}
	if (!reachable || khz == rate_now) {
		return;
	}
	/* between two of the block's commands, as every caller is; unanswered, or a rate of the owner's (b2l_mfc_khz): not asked again for this one */
	const bool done = b2l_rate_video_at(khz);

	if (rate_changes++ < 12) {
		say("the block's clock: %u MHz%s\n", khz / 1000, done ? "" : " asked for, and NOT given (b2l_mfc_khz holds it, or nobody answered)");
	}
	__atomic_store_n(&rate_now, khz, __ATOMIC_RELAXED);
}

void
b2l_mfc_wants(uint32_t who, uint32_t khz)
{
	if (who < B2L_MFC_WORKERS && wanted[who] != khz) {
		wanted[who] = khz;
		rate_follow();
	}
}

void
b2l_mfc_worked(void)
{
	__atomic_store_n(&worked_at, mach_absolute_time(), __ATOMIC_RELAXED);
	if (rate_now == 0) {
		rate_follow();                  /* back after a pause (b2l_mfc_paused) */
	}
}

/* a film that stands still keeps its session, and need not keep the voltage of its clock: looked at now and then */
void
b2l_mfc_paused(void)
{
	uint64_t ns;

	absolutetime_to_nanoseconds(mach_absolute_time() - __atomic_load_n(&worked_at, __ATOMIC_RELAXED), &ns);
	if (reachable && rate_now > B2L_MFC_KHZ_LEAST && ns > 2000000000ull && b2l_rate_video_at(B2L_MFC_KHZ_LEAST)) {
		__atomic_store_n(&rate_now, 0, __ATOMIC_RELAXED);
	}
}

/* is a film of the large kind being decoded? Then the memory is not to rest, whatever the screen does. Any thread, no lock. */
bool
b2l_mfc_heavy(void)
{
	uint64_t ns;

	if (__atomic_load_n(&rate_now, __ATOMIC_RELAXED) < B2L_MFC_KHZ_FAST) {
		return false;
	}
	absolutetime_to_nanoseconds(mach_absolute_time() - __atomic_load_n(&worked_at, __ATOMIC_RELAXED), &ns);
	return ns < 500000000ull;
}

/* ---- the block on ---- */

void
b2l_mfc_clocks(bool on)
{
	if (!reachable) {
		return;
	}
	for (uint32_t i = 0; i < CMU_MFC_QCH_COUNT; i++) {
		wr(cmu_mfc, CMU_MFC_QCH_FIRST + 4 * i, on ? gate_found[i] | QCH_REQ : gate_found[i]);
	}
	if (on) {
		delay(20);
	}
}

/* The domain with power, open and with its clocks: after this its registers may be touched. */
static bool
domain_open(void)
{
	uint64_t answer;

	if (pmu == NULL) {
		pmu = (volatile uint8_t *)ml_io_map(PMU_PA, PMU_SIZE);
		cmu_top = (volatile uint8_t *)ml_io_map(CMU_TOP_PA, CMU_SIZE);
	}
	if (pmu == NULL || cmu_top == NULL) {
		say("power: the power and clock registers could not be mapped\n");
		return false;
	}
	if (!top_known) {
		top_found[0] = rd(cmu_top, TOP_GATE_MFC);
		top_found[1] = rd(cmu_top, TOP_GATE_WFD);
		top_known = true;
		say("as found: the domain's config %#x, status %#x (bit 0: on); CMU_TOP: MFC mux %#x, divider %#x, gate %#x; WFD %#x, %#x, %#x\n",
		    rd(pmu, PMU_MFC_CONFIG), rd(pmu, PMU_MFC_STATUS), rd(cmu_top, TOP_MUX_MFC), rd(cmu_top, TOP_DIV_MFC), top_found[0],
		    rd(cmu_top, TOP_MUX_WFD), rd(cmu_top, TOP_DIV_WFD), top_found[1]);
	}
	if ((rd(pmu, PMU_MFC_STATUS) & 1) == 0) {
		wr(pmu, PMU_MFC_CONFIG, rd(pmu, PMU_MFC_CONFIG) | 1);
		if (!wait_bits(pmu, PMU_MFC_STATUS, 1, 1, 20000)) {
			say("power: the domain did not come on (status %#x)\n", rd(pmu, PMU_MFC_STATUS));
			return false;
		}
	}
	/* before any register of the domain: without it the first access is an SError */
	answer = monitor(MONITOR_DOMAIN, 1, MONITOR_MFC, MONITOR_GROUP);
	told("power: the domain is on; the monitor's call answered %#llx\n", answer);
	if ((uint32_t)answer != 0) {
		say("power: the monitor did not open the domain: nothing of the block is touched\n");
		return false;
	}
	(void)b2l_rate_video(true);             /* (unanswered: the boot chain's 134 MHz, which will do) */
	__atomic_store_n(&rate_now, B2L_MFC_KHZ_LEAST, __ATOMIC_RELAXED);
	wr(cmu_top, TOP_GATE_MFC, rd(cmu_top, TOP_GATE_MFC) | TOP_GATE_MANUAL | TOP_GATE_ON);
	wr(cmu_top, TOP_GATE_WFD, rd(cmu_top, TOP_GATE_WFD) | TOP_GATE_MANUAL | TOP_GATE_ON);
	if (cmu_mfc == NULL) {
		cmu_mfc = (volatile uint8_t *)ml_io_map(CMU_MFC_PA, CMU_SIZE);
		sysreg = (volatile uint8_t *)ml_io_map(SYSREG_MFC_PA, SYSREG_SIZE);
		regs = (volatile uint8_t *)ml_io_map(MFC_PA, MFC_SIZE);
		mmu[0] = (volatile uint8_t *)ml_io_map(SYSMMU0_PA, SYSMMU_SIZE);
		mmu[1] = (volatile uint8_t *)ml_io_map(SYSMMU1_PA, SYSMMU_SIZE);
	}
	if (cmu_mfc == NULL || sysreg == NULL || regs == NULL || mmu[0] == NULL || mmu[1] == NULL) {
		say("power: the block's registers could not be mapped\n");
		return false;
	}
	for (unsigned i = 0; kept_known && i < KEPT_CMU; i++) {
		wr(cmu_mfc, kept_at[i], kept[i]);
	}
	wr(cmu_mfc, CMU_MFC_USER_MFC, rd(cmu_mfc, CMU_MFC_USER_MFC) | (1u << 4));
	wr(cmu_mfc, CMU_MFC_USER_WFD, rd(cmu_mfc, CMU_MFC_USER_WFD) | (1u << 4));
	if (!wait_bits(cmu_mfc, CMU_MFC_USER_MFC, 1u << 7, 0, 1000) || !wait_bits(cmu_mfc, CMU_MFC_USER_WFD, 1u << 7, 0, 1000)) {
		say("power: a clock's switch stays busy (%#x, %#x)\n", rd(cmu_mfc, CMU_MFC_USER_MFC), rd(cmu_mfc, CMU_MFC_USER_WFD));
		return false;
	}
	for (uint32_t i = 0; !gates_known && i < CMU_MFC_QCH_COUNT; i++) {
		gate_found[i] = rd(cmu_mfc, CMU_MFC_QCH_FIRST + 4 * i);
	}
	gates_known = reachable = true;
	b2l_mfc_clocks(true);
	delay(100);
	if (kept_known) {
		wr(sysreg, SYSREG_MFC_DRCG, kept[KEPT_CMU]);
		wr(sysreg, SYSREG_MFC_MEMCLK, (rd(sysreg, SYSREG_MFC_MEMCLK) & ~1u) | (kept[KEPT_CMU + 1] & 1u));
	}
	told("power: clocks: MFC %#x, WFD %#x; the first gates %#x, %#x as found\n", rd(cmu_mfc, CMU_MFC_USER_MFC), rd(cmu_mfc, CMU_MFC_USER_WFD),
	    gate_found[0], gate_found[1]);
	return true;
}

static bool
block_on(void)
{
	const struct b2l_sysmmu_port *const ports[2] = { b2l_mfc_mmu0_ports, b2l_mfc_mmu1_ports };
	const uint32_t counts[2] = { sizeof(b2l_mfc_mmu0_ports) / sizeof(b2l_mfc_mmu0_ports[0]),
		sizeof(b2l_mfc_mmu1_ports) / sizeof(b2l_mfc_mmu1_ports[0]) };
	const uint64_t base = b2l_mfc_memory_pa(tables_memory, 0);

	if (!domain_open()) {
		return false;
	}
	/* the SysMMUs before anything of the block runs, and read back: one that did not take it would let addresses through as they are */
	for (unsigned i = 0; i < 2; i++) {
		const uint32_t found = rd(mmu[i], B2L_SYSMMU_CTRL);

		b2l_sysmmu_start((void *)(uintptr_t)mmu[i], mmu_wr, mmu_rd, ports[i], counts[i], base);
		if (rd(mmu[i], B2L_SYSMMU_CTRL) != B2L_SYSMMU_ON || rd(mmu[i], B2L_SYSMMU_BASE) != (uint32_t)(base >> 12)) {
			say("power: SysMMU %u (version %#x) did not take its table: control %#x, base %#x: the block is not started\n", i,
			    rd(mmu[i], B2L_SYSMMU_VERSION), rd(mmu[i], B2L_SYSMMU_CTRL), rd(mmu[i], B2L_SYSMMU_BASE));
			return false;
		}
		told("power: SysMMU %u: version %#x, control %#x as found, now it translates (config %#x)\n", i, rd(mmu[i], B2L_SYSMMU_VERSION), found,
		    rd(mmu[i], B2L_SYSMMU_CFG));
	}
	translating = true;
	return true;
}

/*
 * Round 171: and off. The boot chain leaves the domain with power, so it had it from the start to the end whether a film was ever
 * played or not; Samsung's kernel takes it away at the last client's end. Nobody has the block and its sessions are closed: its
 * processor stops, the SysMMUs let nothing through, what the domain forgets is kept (the list is Samsung's), the monitor is told and
 * the power goes. False: it has its power still, and is not asked again. The next b2l_mfc_start() begins from nothing: so the window's
 * 32 MB and the tables go back as well (round 174), once nothing is left that could reach them.
 */
bool
b2l_mfc_stop(void)
{
	uint32_t answer;

	if (!reachable && (!domain_open() || !reachable)) {
		return false;
	}
	b2l_mfc_clocks(true);
	if (translating) {
		wr(regs, RISC_ON, 0);
		delay(100);
		b2l_mfc_shut();
		translating = false;
	}
	if (!kept_known) {
		for (unsigned i = 0; i < KEPT_CMU; i++) {
			kept[i] = rd(cmu_mfc, kept_at[i]);
		}
		kept[KEPT_CMU] = rd(sysreg, SYSREG_MFC_DRCG);
		kept[KEPT_CMU + 1] = rd(sysreg, SYSREG_MFC_MEMCLK);
		kept_known = true;
	}
	b2l_mfc_clocks(false);
	reachable = false;
	answer = (uint32_t)monitor(MONITOR_DOMAIN, 0, MONITOR_MFC, MONITOR_GROUP);
	if (answer == 0) {
		wr(pmu, PMU_MFC_CONFIG, rd(pmu, PMU_MFC_CONFIG) & ~1u);
		if (wait_bits(pmu, PMU_MFC_STATUS, 1, 0, 20000)) {
			wr(cmu_top, TOP_GATE_MFC, top_found[0]);
			wr(cmu_top, TOP_GATE_WFD, top_found[1]);
			(void)b2l_rate_video(false);
			__atomic_store_n(&rate_now, 0, __ATOMIC_RELAXED);
			tables_end();
			return true;
		}
		wr(pmu, PMU_MFC_CONFIG, rd(pmu, PMU_MFC_CONFIG) | 1);
	}
	say("power: THE DOMAIN DID NOT GO OFF (the monitor said %#x, status %#x): it keeps its power until the next boot\n", answer,
	    rd(pmu, PMU_MFC_STATUS));
	return false;
}

/* ---- the firmware ---- */

/* the image's slot into the window; its size, or 0 with the reason said */
static uint32_t
firmware_read(uint8_t *dst)
{
	const volatile struct b2l_mfc_slot *slot = &b2l_mfc_slot_image;
	const uint32_t size = slot->length;
	uint8_t want[32], have[32];
	enum mfc_fw_fault fault;

	if (size == 0 || size > B2L_MFC_SLOT_CAP) {
		say("firmware: the image's slot is %s\n", size == 0 ? "empty (scripts/attach-mfc-firmware.py fills it)" : "not a slot this kernel reads");
		return 0;
	}
	for (uint32_t i = 0; i < size; i++) {
		dst[i] = slot->data[i];
	}
	for (unsigned i = 0; i < 32; i++) {
		want[i] = slot->sha256[i];
	}
	b2l_sha256(dst, size, have);
	if (memcmp(want, have, sizeof(have)) != 0) {
		say("firmware: the slot's %u bytes are not the ones that were put there\n", size);
		return 0;
	}
	fault = mfc_fw_check(dst, size);
	if (fault != MFC_FW_OK) {
		say("firmware: %u bytes, %s: not used\n", size, mfc_fw_fault_name(fault));
		return 0;
	}
	return size;
}

/* what the block's processor answers within `ms`, or 0 */
static uint32_t
wait_answer(uint32_t ms, uint32_t *error)
{
	for (uint32_t i = 0; i < ms + 50; i++) {
		if (rd(regs, RISC2HOST_INT) != 0) {
			const uint32_t answer = rd(regs, RISC2HOST_CMD) & R2H_MASK;

			*error = rd(regs, ERROR_CODE);
			wr(regs, RISC2HOST_CMD, 0);
			wr(regs, RISC2HOST_INT, 0);
			return answer;
		}
		if (i < 50) {
			delay(200);
		} else {
			IOSleep(1);
		}
	}
	*error = rd(regs, ERROR_CODE);
	return 0;
}

/* once RISC_ON has been written 1: every ending but a running firmware stops the processor again */
static bool
firmware_ended(enum mfc_start end)
{
	if (mfc_start_must_stop(end)) {
		(void)b2l_mfc_faults("firmware");
		wr(regs, RISC_ON, 0);
		say("firmware: %s: the block's processor stopped again (%#x)\n", mfc_start_name(end), rd(regs, RISC_ON));
	}
	return end == MFC_START_RUNS;
}

static bool
firmware_start(uint32_t size)
{
	struct mfc_fw_layout layout;
	struct mfc_fw_version v;
	uint32_t answer, error = 0;

	if (!mfc_fw_layout(B2L_MFC_WINDOW_AT, B2L_MFC_WINDOW_BYTES, &layout)) {
		return false;
	}
	/* the firmware, and every zero around it; the second time what a session has of its own is no news to it */
	b2l_mfc_out(window, fresh ? B2L_MFC_WINDOW_BYTES : MFC_FW_ROOM + MFC_FW_DEV_CONTEXT);
	fresh = false;
	starts++;
	wr(regs, RISC2HOST_CMD, 0);
	wr(regs, HOST2RISC_CMD, 0);
	for (uint32_t i = 0; i < 1024; i++) {
		wr(regs, 0xF000 + 4 * i, 0);
	}
	wr(regs, MFC_RESET, 0x1FFF);
	wr(regs, MFC_RESET, 0);
	wr(regs, RISC_BASE_ADDRESS, layout.image);
	wr(regs, RISC2HOST_CMD, 0);
	wr(regs, RISC2HOST_INT, 0);
	wr(regs, RISC_ON, 1);
	wr(regs, MFC_OFF, 0);
	answer = wait_answer(2000, &error);
	if (answer != R2H_FW_STATUS) {
		say("firmware: started, and answered %u where %u was due (error %#x)\n", answer, R2H_FW_STATUS, error);
		return firmware_ended(MFC_START_SILENT);
	}
	wr(regs, CONTEXT_MEM_ADDR, layout.context);
	wr(regs, CONTEXT_MEM_SIZE, MFC_FW_DEV_CONTEXT);
	wr(regs, RISC2HOST_CMD, 0);
	wr(regs, HOST2RISC_CMD, H2R_SYS_INIT);
	wr(regs, HOST2RISC_INT, 1);
	answer = wait_answer(2000, &error);
	if (answer != R2H_SYS_INIT) {
		say("firmware: SYS_INIT answered %u where %u was due (error %#x)\n", answer, R2H_SYS_INIT, error);
		return firmware_ended(MFC_START_NO_INIT);
	}
	v = mfc_fw_version(rd(regs, FW_VERSION));
	told("firmware: it runs: %u bytes, its date %02u-%02u-%02u%s, the block's version %#x%s\n", size, v.year, v.month, v.day,
	    v.plausible ? "" : " (NO DATE)", rd(regs, MFC_VERSION), (rd(regs, MFC_VERSION) & 0xFFFF) == VERSION_9820 ? "" : " (not this phone's 0x1300)");
	block.regs = regs;
	block.window = window;
	block.window_at = B2L_MFC_WINDOW_AT;
	block.window_bytes = B2L_MFC_WINDOW_BYTES;
	block.sessions = layout.sessions;
	block.sessions_bytes = layout.sessions_bytes;
	return firmware_ended(mfc_start_end(true, true, v.plausible));
}

const struct b2l_mfc_block *
b2l_mfc_start(void)
{
	uint32_t size;

	/* the memory and the file first: nothing of the hardware is touched for a phone without either */
	if (tables != NULL && !fresh) {
		bzero(window, MFC_FW_ROOM + MFC_FW_DEV_CONTEXT);
	}
	if (!b2l_mfc_room() || (size = firmware_read(window)) == 0) {
		tables_end();
		say("the block is not switched on; video stays in software\n");
		return NULL;
	}
	if (!block_on() || !firmware_start(size)) {
		b2l_mfc_shut();
		b2l_mfc_clocks(false);
		say("A STEP FAILED: the block's processor is not running; video stays in software until the next boot\n");
		return NULL;            /* the memory stays the block's: nothing says for certain it has let go of it */
	}
	return &block;
}

void
b2l_mfc_init(void)
{
	int on = 1;

	PE_parse_boot_argn("b2l_mfc", &on, sizeof(on));
	if (on < 1 || on > 2 || b2l_mfc_slot_image.length == 0) {
		say("%s: no device, video is decoded as before\n", on < 1 || on > 2 ? "b2l_mfc=0" : "the image's firmware slot is empty (a public image)");
		return;
	}
	b2l_mfc_decoder_init();
}
#endif /* ARM64_BOARD_CONFIG_B2L */
