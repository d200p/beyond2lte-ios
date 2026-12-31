/* SPDX-License-Identifier: BSD-2-Clause
 * From malthiscode/ios-b1lte (branch ios-27, commit 8063f4d, drivers/audio/B2LAudio.h, BSD-2-Clause), the same
 * phone, unchanged but for what is marked "S10 port" (where b2l_soc.h is included from, round 127's analog gain).
 * Here it is part of B2LSound.cpp, whose
 * thread calls b2l_audio_probe() once.
 *
 * B2L audio, called once from B2LCPU's coordinator thread right after b2l_gpu_probe().
 *
 * Stage A0 (B1L-0210): read-only audit of what S-Boot leaves for the speaker path.
 * Stage A1 (B1L-0211): ask both CS35L40 amplifiers who they are (DEVID/REVID, I2C
 * reads only), then put every pin touched back exactly as it was found.
 *
 * Speaker path on beyond1lte (live DTB): ABOX UAIF1 (format dsp_a, bit clock
 * inverted) feeds both Cirrus CS35L40 amplifiers on hsi2c@109A0000 (USI17_I2C,
 * PERIC1): 0x40 = cs35l40-bot (speaker), 0x41 = cs35l40-rcv (earpiece).  Their
 * resets are gph1-1 / gph1-2 (active low), the bus pins gph0-6 (SCL) / gph0-7
 * (SDA), I2C function 3, no internal pull (pull-ups on the board).  The headphone
 * codec CS47L93 sits on spi@10470000, reset gpg1-0 (PERIC0), IRQ on the ALIVE gpa2
 * bank.  ABOX itself is inside pd-aud (PMU 0x15861900).
 *
 * A0 read order, a clock-gated SFR may stall the bus: PMU and CMU_CMU (always on)
 * first; CMU_PERIC1 only if CMU_CMU's PERIC1 bus gate is open; the PERIC1 pins and
 * the I2C controller only if their own gate and Q-channel are open.  Nothing inside
 * pd-aud (ABOX, CMU_AUD, AUD pinctrl) is read.
 *
 * A1 (0210 found: gph0-6/7 and gph1-1/2 in function 0 = input, level 0; the USI
 * of USI17_I2C in reset, usi_con=1).  So the controller is left alone and I2C is
 * bit-banged on the two pins, as ios-pipa does for its CS35L41: a line is released
 * by making it an input (the board pulls it up) and pulled low by making it an
 * output whose data latch is 0.  If either line is not high once released, nothing
 * is driven.  Reset sequence of Samsung's cs35l41-core.c: reset low 1 ms, high,
 * 2 ms, then DEVID (0x0, expect 0x35a40) and REVID (0x4); registers and values are
 * 32 bits, big endian (cs35l41-i2c.c).  The amplifiers are never enabled (no write
 * over I2C at all).  At the end gph1 then gph0 get their start CON/DAT bits back,
 * so the reset lines float low again as S-Boot left them.
 *
 * 0211: both answered, DEVID 0x35a40 REVID 0xa0, pins restored.
 *
 * Stage A2 (B1L-0212): read-only audit of the ABOX side, now that 0211 showed
 * pd-aud on and CMU_CMU's AUD_CPU gate open: CMU_AUD (PLL_AUD0, the clocks of
 * ABOX, UAIF1 and GPIO_AUD), then -- each only if its own gate and Q-channel are
 * open -- the ABOX system/route/SPUS registers, UAIF0..3 and RDMA0
 * (abox_soc.h, ABOX v2), and the AUD pin banks gpb0..2 (UAIF1 = gpb1-0..3,
 * function 2, DTB aud-i2s1-bus).  No write anywhere.
 *
 * Addresses: cal-if/exynos9820/cmucal-sfr.c (CMU), pinctrl-exynos-arm64.c
 * (bank offsets; CON 0x00, DAT 0x04, PUD 0x08, DRV 0x0c), i2c-exynos5.c (HSI2C).
 * Gates: bit 20 manual, bit 21 value, bit 28 automatic.  QCH: bit 0 hardware
 * Q-channel, bit 1 software clock request (same reading as B2LWifi.cpp).
 *
 * A2 only reads the ABOX registers when PLL_AUD0 is enabled and locked (its
 * output feeds the ABOX bus divider); it now runs before A1 and hands A3/A4 the
 * PLL rate and the mapped CMU_AUD / ABOX / AUD pin windows.
 *
 * Grouped batch (owner's OK, B1L-0213), each stage only if the previous one worked:
 * Stage A3: with both amplifiers out of reset (A1), program them as Samsung's
 * cs35l41.c does for this board, every write as read-before / write / read-back,
 * logged: rev A0 errata, OTP boot done, boost peak 4100 mA (DTB), ASP dsp_a slave
 * with the bit clock inverted (IB_NF), 32-bit slots, RX1 slot 1 for the right
 * channel amplifier (bot) and 0 for rcv, 48 kHz, PLL from SCLK 6.144 MHz (DTB
 * cirrus,ampclk, table value 0x28), PCM volume muted, and PWR_CTRL2 amplifier
 * and boost off: nothing reaches the speaker before A5.
 * Stage A4: UAIF1 clock out of the ABOX (6.144 MHz = 48 kHz x 4 slots x 32 bits):
 * PMU ABOX pad retention released (0x1920 bit 11, abox.c for 9820), CMU_AUD
 * DIV_UAIF1 from DIV_AUDIF (only if 6.144 MHz divides it within 0.1 %), MUX_UAIF1
 * on the divider, UAIF1 CTRL1/CTRL0 as abox_if.c (dsp_a, IB_NF, master, 4 x 32),
 * gpb1-0..3 in function 2, the UAIF1 bit-clock Q-channel disabled (set_tristate
 * 0), SPK_ENABLE.  Then GLOBAL_EN on both amplifiers with their power-up patch:
 * PUP_DONE proves the amplifier found its clocks.  Then everything is undone in
 * reverse (power-down patch, PDN_DONE, ABOX/CMU/pins back to their start values)
 * and the amplifiers go back into reset with the pins.
 *
 * Batch 2 (first beep): A3 also copies the factory trims from the amplifier's OTP
 * into its registers (cs35l41_otp_unpack, right after OTP_BOOT_DONE as in probe).
 * Stage A5 plays a 1 kHz tone on the loudspeaker amplifier (bot@40) only.  Under
 * Android the Calliope firmware drives the RDMA; its accessors (vendor
 * calliope_dram.bin) give the fields, and here the AP writes them itself, the ABOX
 * SysMMU being left as reset left it (never enabled: bypass), so the RDMA reads a
 * physical address:
 *  - ABOX SYSPOWER_CTRL bit 0 (DRAM request, wait for STATUS), SBANK RDMA0 512 B
 *    at 0 and mixer 512 B at 0x3000 (firmware values), SPUS_CTRL0 channel 0 =
 *    RDMA -> SIFS0 without ASRC, MIXP format 32 bit x 4, SIFS0 counter 0 (paced by
 *    UAIF1), ROUTE_CTRL0 UAIF1 SPK = SIFS0 (abox_soc.h, ABOX 2.0.0 layout);
 *  - RDMA0: VOL_FACTOR 0x800000 (unity), BUF_STR/BUF_END/STR_POINT on a 65280 byte
 *    ring (85 ms, 4 slots x 32 bit, tone in slot 1 = right = bot, -20 dBFS),
 *    BUF_OFFSET = one 4080-byte period, CTRL0 FORMAT 0x1b, bit 5, BURST 8, ENABLE;
 *    the tone goes on only if the RDMA read pointer moves;
 *  - bot@40 before GLOBAL_EN, as DAPM would: DAC source ASPRX1, CLASS H on, output
 *    unmuted, AMP_EN; the boost stays off (VBST from the battery through the
 *    inductor, as the earpiece path runs).  After PUP_DONE: PCM volume -10 dB with
 *    the soft ramp for 700 ms, IRQ1 error bits polled every 100 ms (any error: mute
 *    at once), mute, power down.  rcv@41 never gets AMP_EN or a volume.
 * The RDMA is stopped before UAIF1, everything A5 writes in the ABOX goes back to
 * its start value (SYSPOWER last), and the ring is freed only once the RDMA is idle.
 *
 * Batch 3 (A6, iOS): after a clean silent check the path stays up -- UAIF1 clocking, RDMA0 looping over a silent
 * 85 ms ring, both amplifiers configured, powered down, out of reset -- and a kernel thread serves the frames
 * iOS writes to /dev/hakios-audio (HakiOS's AudioServerPlugIn, published by bsd/kern/b2l_audio_seed.h); see A6.
 *
 * Boot-arg b2l_audio: 0 off, 1 A0 only (read only), 2 A0 + A1, 3 A0 + A1 + A2,
 * 4 + A3, 5 + A4, 6 + A5 audible beep (all undone after it), 7 (default) + A6 iOS: the A5 path with a silent
 * ring and no volume (no boot beep, B1L-0245), kept up if the RDMA moves and bot@40 powers up cleanly.
 * Boot-arg b2l_audio_max: the speakers' ceiling, eighths of a dB under 0 dB (S10 port, round 130: default 0, as
 * Android has it; it was 48 and never under 24).  S10 port, round 130 also: b2l_audio_top=0 leaves the earpiece's
 * amplifier off (one speaker, as before), b2l_audio_boost=0 leaves the boost converters off (battery voltage only).
 * b2l_audio_rest=0: the service thread never rests (see b2l_aud_idle).  Round 151: b2l_audio_dsp=0: the protection
 * program is not loaded (b2l_amp_guard.h).
 * Log lines go through b2l_diag_record (one reserved range per line, never mixed
 * with another CPU's output, unlike b2l_early_trace's byte-by-byte writes).
 */
#ifndef B2L_AUDIO_H
#define B2L_AUDIO_H
#include "b2l_soc.h"   /* S10 port: beside the drivers here, <pexpert/arm64/b2l_soc.h> there */
#define B2L_AUD_PMU_PA          B2L_SOC_PMU_PA
#define B2L_AUD_PMU_PD_AUD      0x1900u    /* pd-aud: +0 configuration, +4 status */
#define B2L_AUD_PMU_CORE0       0x2d80u    /* abox-core@18c55000 samsung,pmu_power */
#define B2L_AUD_PMU_CORE1       0x2e00u    /* abox-core@18c55080 */
#define B2L_AUD_CMU_TOP_PA      0x1a240000ULL
#define B2L_AUD_TOP_AUD_CPU     0x201cu    /* GATE_CLKCMU_AUD_CPU */
#define B2L_AUD_TOP_PERIC1_BUS  0x20c4u    /* GATE_CLKCMU_PERIC1_BUS */
#define B2L_AUD_TOP_PERIC1_IP   0x20c8u    /* GATE_CLKCMU_PERIC1_IP */
#define B2L_AUD_CMU_PERIC1_PA   0x10800000ULL
#define B2L_AUD_P1_MUX_I2C      0x02e0u    /* PLL_CON0_MUX_CLKCMU_PERIC1_USI_I2C_USER */
#define B2L_AUD_P1_DIV_I2C      0x1838u    /* DIV_CLK_PERIC1_USI_I2C */
#define B2L_AUD_P1_GPIO_PCLK    0x2030u
#define B2L_AUD_P1_I2C_IPCLK    0x2110u    /* USI17_I2C */
#define B2L_AUD_P1_I2C_PCLK     0x2114u
#define B2L_AUD_P1_GPIO_QCH     0x3010u
#define B2L_AUD_P1_I2C_QCH      0x3074u
#define B2L_AUD_PERIC1_PIN_PA   B2L_SOC_GPIO_PERIC1_PA
#define B2L_AUD_GPH0            0x0e0u
#define B2L_AUD_GPH1            0x100u
#define B2L_AUD_PERIC0_PIN_PA   B2L_SOC_GPIO_PERIC0_PA
#define B2L_AUD_GPG1            0x0a0u
#define B2L_AUD_ALIVE_PIN_PA    B2L_SOC_GPIO_ALIVE_PA
#define B2L_AUD_GPA2            0x040u
#define B2L_AUD_AMP_I2C_PA      0x109a0000ULL
#define B2L_AUD_SCL             6u         /* gph0 */
#define B2L_AUD_SDA             7u         /* gph0 */
#define B2L_AUD_RST_BOT         1u         /* gph1, amplifier 0x40 */
#define B2L_AUD_RST_RCV         2u         /* gph1, amplifier 0x41 */
#define B2L_AUD_CS35L40_ID      0x35a40u
#define B2L_AUD_CMU_AUD_PA      0x18c00000ULL  /* inside pd-aud */
#define B2L_AUD_A_MUX_CPU_USER  0x0100u
#define B2L_AUD_A_PLL_AUD0      0x0120u    /* CON0: ENABLE 31, STABLE 29, M 25:16, P 13:8, S 2:0 */
#define B2L_AUD_A_PLL_AUD0_K    0x012cu    /* CON3: K 15:0, signed */
#define B2L_AUD_A_MUX_UAIF1     0x1010u    /* select 0 = DIV_CLK_AUD_UAIF1, 1 = CLKIO */
#define B2L_AUD_A_DIV_AUDIF     0x1800u    /* ratio 8:0, parent PLL_AUD0 */
#define B2L_AUD_A_DIV_BUS       0x1804u
#define B2L_AUD_A_DIV_UAIF1     0x1830u
#define B2L_AUD_A_ABOX_ACLK     0x2010u
#define B2L_AUD_A_BCLK_UAIF1    0x2024u
#define B2L_AUD_A_GPIO_PCLK     0x205cu
#define B2L_AUD_A_SYSREG_PCLK   0x20b8u
#define B2L_AUD_A_QCH_ACLK      0x3020u
#define B2L_AUD_A_QCH_BCLK1     0x3028u
#define B2L_AUD_A_QCH_GPIO      0x304cu
#define B2L_AUD_ABOX_SFR_PA     0x18c50000ULL
#define B2L_AUD_AUD_PIN_PA      0x18c60000ULL  /* gpb0 0x00, gpb1 0x20, gpb2 0x40 */
#define B2L_AUD_PMU_ABOX_PAD    0x1920u    /* ABOX_PAD_NORMAL, mask 0x800 on 9820 */
#define B2L_AUD_X_SYSPOWER      0x0010u    /* bit 0 asks for the memory; the next word says that it is there */
#define B2L_AUD_X_QCH_DISABLE   0x0038u    /* bit 3 = BCLK_UAIF1 */
#define B2L_AUD_X_UAIF1_CTRL0   0x0510u    /* SPK_ENABLE 0, MODE 2 (1 = master) */
#define B2L_AUD_X_UAIF1_CTRL1   0x0514u
#define B2L_AUD_X_UAIF1_STATUS  0x051cu
/* abox_if.c for dsp_a IB_NF, 32 bits, 4 channels: FORMAT abox_get_format(32,4)=0x1b,
 * BCLK_POLARITY 0, WS_MODE 1, WS_POLAR 0, SLOT_MAX 3, SBIT_MAX 31, VALID_STR/END 31. */
#define B2L_AUD_UAIF1_CTRL1     0x1b4df7dfu
#define B2L_AUD_BCLK_HZ         6144000u
/* CS35L41 registers (cs35l41_user.h) */
#define B2L_CS_TEST_KEY         0x00040u
#define B2L_CS_PWR_CTRL1        0x02014u   /* GLOBAL_EN bit 0 */
#define B2L_CS_PLL_CLK_CTRL     0x02c04u
#define B2L_CS_IRQ1_STATUS1     0x10010u   /* PUP_DONE bit 24, PDN_DONE bit 23 */
#define B2L_CS_IRQ1_STATUS4     0x1001cu   /* OTP_BOOT_DONE bit 1 */
#define B2L_CS_ERR_BITS         0x800201c0u /* AMP_SHORT, TEMP_ERR, BST_SHORT, BST_DCM_UVP, BST_OVP */
#define B2L_CS_WARM             0x00008000u /* round 171: TEMP_WARN: a word, not an error. It was among the errors, and a warm speaker
                                             * was silent for 30 s, at the third time until the next boot; stock lets go of it and plays on */
#define B2L_CS_VOL              0x06000u   /* AMP_DIG_VOL_CTRL: PCM volume 13:3 (1/8 dB, 0x4cf mute), ramp 2:0 */
#define B2L_CS_VOL_BEEP         0x7b0u     /* -10 dB */
#define B2L_AUD_X_RDMA0         0x1000u    /* CTRL0; STATUS at +0x30: PROGRESS 31, RBUF_OFFSET 27:16 */
/* 8160 frames x 4 slots x 32 bit (170 ms, 170 periods of the 1 kHz beep), in 32 RDMA periods of 4080 bytes:
 * RBUF_CNT (11:0) counts the bytes of a period, so a period must stay under 4096 bytes (abox_rdma_pointer).
 * B1L-0279: 4080 -> 8160 frames; with 4080 the HAL's late cycles and catch-up bursts at boot lost a third
 * of the first sound (0278: in=107520 lost=37220 resyncs=22, "saccadé au début"). */
#define B2L_AUD_RING_BYTES      130560u
#define B2L_AUD_RING_FRAMES     (B2L_AUD_RING_BYTES / 16)
#define B2L_AUD_PERIOD_BYTES    4080u

#ifndef B2L_AUDIO_HOST_TEST
#include <arm64/b2l_diag.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOLib.h>
extern "C" vm_offset_t ml_io_map(vm_offset_t, vm_size_t);
extern "C" void FlushPoC_DcacheRegion(vm_offset_t va, size_t length);
/* A5 ring: physically contiguous, page aligned, below 4 GB (RDMA addresses are 32 bit). */
static void *b2l_aud_dma_alloc(size_t len, int32_t **va, uint64_t *pa)
{
    IOBufferMemoryDescriptor *m = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task,
        kIODirectionInOut | kIOMemoryPhysicallyContiguous, len, 0x00000000fffff000ULL);
    if (!m) return nullptr;
    IOByteCount seg = 0;
    *pa = m->getPhysicalSegment(0, &seg, kIOMemoryMapperNone);
    *va = (int32_t *)m->getBytesNoCopy();
    if (!*va || !*pa || seg < len || (*pa & 0xfff) || *pa + len > 0x100000000ULL) { m->release(); return nullptr; }
    return m;
}
static void b2l_aud_dma_free(void *m) { ((IOBufferMemoryDescriptor *)m)->release(); }
static void b2l_aud_dma_clean(int32_t *va, size_t len) { FlushPoC_DcacheRegion((vm_offset_t)va, len); }
/* S10 port, round 151: the protection program's place in the image (b2l_amp_plan.h), and a copy of what the script put
 * there, checked.  Volatile: the compiler must not take the bytes it sees here for the ones that will be there. */
#include "b2l_amp_plan.h"
extern "C" void b2l_sha256(const void *, size_t, uint8_t[32]);
__attribute__((used, section("__DATA,__b2l_ampdsp")))
volatile struct b2l_amp_slot b2l_amp_slot_image = { B2L_AMP_SLOT_MAGIC_INIT, 0, 0, { 0 }, { 0 } };
static const uint8_t *b2l_aud_plan(uint32_t *length)
{
    const volatile struct b2l_amp_slot *slot = &b2l_amp_slot_image;
    const uint32_t n = slot->length;
    uint8_t want[32], have[32];
    const char *why = "";
    *length = 0;
    uint8_t *plan = n && n <= B2L_AMP_SLOT_CAP ? (uint8_t *)IOMallocData(n) : nullptr;
    if (plan) {
        for (uint32_t i = 0; i < n; ++i) plan[i] = slot->data[i];
        for (unsigned i = 0; i < 32; ++i) want[i] = slot->sha256[i];
        b2l_sha256(plan, n, have);
        if (memcmp(want, have, sizeof(have)) != 0) why = "its sum is wrong";
        else if (!b2l_amp_plan_good(plan, n)) why = "it is no plan";
        if (*why) { IOFreeData(plan, n); plan = nullptr; }
    } else why = !n ? "empty: a public image, scripts/attach-amp-firmware.py fills it" : n > B2L_AMP_SLOT_CAP ? "too long" : "no memory";
    if (plan) *length = n;
    b2l_diag_record("B2L AUDIO: guard: the protection program in the image: %u bytes%s%s%s\n", n, *why ? " (" : "", why, *why ? ")" : "");
    return plan;
}
static void b2l_aud_plan_free(const uint8_t *plan, uint32_t length) { IOFreeData((void *)(uintptr_t)plan, length); }
#endif

#ifndef B2L_AUDIO_HOST_TEST   /* the host test supplies both with a simulated I2C bus */
static inline uint32_t b2l_aud_rd(volatile uint8_t *b, uint32_t off) { return *(volatile uint32_t *)(b + off); }
static inline void b2l_aud_wr(volatile uint8_t *b, uint32_t off, uint32_t v)
{
    *(volatile uint32_t *)(b + off) = v;
    __asm__ volatile("dsb sy" ::: "memory");
}
#endif
/* Closed only when software forced the gate shut (manual, value 0). */
static inline bool b2l_aud_gate_open(uint32_t g) { return !((g & (1u << 20)) && !(g & (1u << 21))); }
static inline bool b2l_aud_qch_open(uint32_t q) { return (q & 3u) != 0; }
static inline unsigned b2l_aud_pin_fn(uint32_t con, unsigned pin) { return (con >> (pin * 4)) & 0xfu; }

/* Bank: CON, DAT, PUD, DRV.  Returns CON and DAT for the verdict. */
static void b2l_aud_bank(volatile uint8_t *pin, uint32_t off, const char *name, uint32_t *con, uint32_t *dat)
{
    *con = b2l_aud_rd(pin, off);
    *dat = b2l_aud_rd(pin, off + 0x4);
    b2l_diag_record("B2L AUDIO: %s con=%08x dat=%02x pud=%08x drv=%08x\n",
        name, *con, *dat, b2l_aud_rd(pin, off + 0x8), b2l_aud_rd(pin, off + 0xc));
}

/* ---- A1: bit-banged I2C on gph0 (open drain: input = released, output 0 = low) ---- */
/* S10 port, round 151: `quick`: 1 us for each part of a bit instead of 5, near the 400 kHz of this bus on Android
 * (device tree, clock-frequency); see b2l_aud_quicken. */
struct b2l_aud_bus { volatile uint8_t *p1; bool stuck, quick; };
static inline void b2l_aud_part(const struct b2l_aud_bus *b) { IODelay(b->quick ? 1 : 5); }

/* gph0-0 to -3 are the sensor hub's bus (round 136): a pin register is changed under the lock its driver takes too
 * (b2l_pins_rmw, bsd/dev/b2l_shub.c). The host test's pins are not memory, and nobody else's. */
#ifdef B2L_AUDIO_HOST_TEST
static void b2l_aud_bits(volatile uint8_t *p1, uint32_t off, uint32_t mask, uint32_t value)
{
    b2l_aud_wr(p1, off, (b2l_aud_rd(p1, off) & ~mask) | value);
}
static void b2l_aud_pull(volatile uint8_t *p1, uint32_t bank, unsigned pin)
{
    b2l_aud_bits(p1, bank + 4, 1u << pin, 0);
    b2l_aud_bits(p1, bank, 0xfu << (pin * 4), 1u << (pin * 4));
}
#else
extern "C" void b2l_pins_rmw(volatile uint32_t *reg, uint32_t mask, uint32_t value);
extern "C" void b2l_pins_low(volatile uint32_t *bank, unsigned pin);
/* S10 port, round 156: a wire pulled down, its level told every time: the bank's other users write what this pin reads */
static inline void b2l_aud_pull(volatile uint8_t *p1, uint32_t bank, unsigned pin) { b2l_pins_low((volatile uint32_t *)(p1 + bank), pin); }
static inline void b2l_aud_bits(volatile uint8_t *p1, uint32_t off, uint32_t mask, uint32_t value)
{
    b2l_pins_rmw((volatile uint32_t *)(p1 + off), mask, value);
}
#endif
static void b2l_aud_pin_mode(volatile uint8_t *p1, uint32_t bank, unsigned pin, unsigned fn)
{
    b2l_aud_bits(p1, bank, 0xfu << (pin * 4), fn << (pin * 4));
}
static void b2l_aud_pin_dat(volatile uint8_t *p1, uint32_t bank, unsigned pin, unsigned v)
{
    b2l_aud_bits(p1, bank + 4, 1u << pin, v ? 1u << pin : 0);
}
static inline unsigned b2l_aud_pin_get(volatile uint8_t *p1, unsigned pin) { return (b2l_aud_rd(p1, B2L_AUD_GPH0 + 4) >> pin) & 1u; }
static inline void b2l_aud_low(struct b2l_aud_bus *b, unsigned pin) { b2l_aud_pull(b->p1, B2L_AUD_GPH0, pin); b2l_aud_part(b); }
static inline void b2l_aud_sda_rel(struct b2l_aud_bus *b) { b2l_aud_pin_mode(b->p1, B2L_AUD_GPH0, B2L_AUD_SDA, 0); b2l_aud_part(b); }
/* Release SCL and wait for it (a slave may stretch the clock), at most 1 ms. */
static void b2l_aud_scl_rel(struct b2l_aud_bus *b)
{
    b2l_aud_pin_mode(b->p1, B2L_AUD_GPH0, B2L_AUD_SCL, 0);
    for (unsigned i = 0; i < 1000 && !b2l_aud_pin_get(b->p1, B2L_AUD_SCL); ++i) IODelay(1);
    if (!b2l_aud_pin_get(b->p1, B2L_AUD_SCL)) b->stuck = true;
    b2l_aud_part(b);
}
static void b2l_aud_start(struct b2l_aud_bus *b)
{
    b2l_aud_sda_rel(b); b2l_aud_scl_rel(b);
    b2l_aud_low(b, B2L_AUD_SDA); b2l_aud_low(b, B2L_AUD_SCL);
}
static void b2l_aud_stop(struct b2l_aud_bus *b)
{
    b2l_aud_low(b, B2L_AUD_SDA); b2l_aud_scl_rel(b); b2l_aud_sda_rel(b);
}
/* S10 port: a wire that stayed low once is asked again.  `stuck` was for good: every register after it answered 7,
 * the ones that mute and power down among them, and three faults later the speakers were off until the next boot.
 * Both wires let go, up to nine clocks for an amplifier that still holds the data of a byte, a stop.  False: still
 * held, and nothing is worth sending. */
static bool b2l_aud_bus_free(struct b2l_aud_bus *b)
{
    if (!b->stuck) return true;
    b->stuck = false;
    b2l_aud_sda_rel(b); b2l_aud_scl_rel(b);
    for (unsigned i = 0; i < 9 && !b->stuck && !b2l_aud_pin_get(b->p1, B2L_AUD_SDA); ++i) {
        b2l_aud_low(b, B2L_AUD_SCL); b2l_aud_scl_rel(b);
    }
    if (!b->stuck) { b2l_aud_low(b, B2L_AUD_SCL); b2l_aud_stop(b); }
    if (!b2l_aud_pin_get(b->p1, B2L_AUD_SDA)) b->stuck = true;
    return !b->stuck;
}
/* Returns true on ACK. */
static bool b2l_aud_put(struct b2l_aud_bus *b, uint8_t v)
{
    for (int i = 7; i >= 0; --i) {
        if ((v >> i) & 1) b2l_aud_sda_rel(b); else b2l_aud_low(b, B2L_AUD_SDA);
        b2l_aud_scl_rel(b); b2l_aud_low(b, B2L_AUD_SCL);
    }
    b2l_aud_sda_rel(b); b2l_aud_scl_rel(b);
    bool ack = !b2l_aud_pin_get(b->p1, B2L_AUD_SDA);
    b2l_aud_low(b, B2L_AUD_SCL);
    return ack;
}
static uint8_t b2l_aud_get(struct b2l_aud_bus *b, bool ack)
{
    uint8_t v = 0;
    b2l_aud_sda_rel(b);
    for (int i = 0; i < 8; ++i) {
        b2l_aud_scl_rel(b);
        v = (uint8_t)((v << 1) | b2l_aud_pin_get(b->p1, B2L_AUD_SDA));
        b2l_aud_low(b, B2L_AUD_SCL);
    }
    if (ack) b2l_aud_low(b, B2L_AUD_SDA);
    b2l_aud_scl_rel(b); b2l_aud_low(b, B2L_AUD_SCL);
    b2l_aud_sda_rel(b);
    return v;
}
/* 32-bit register read.  0 = done, else the step that was not acknowledged:
 * 1 address+write, 2..5 register bytes, 6 address+read, 7 clock stuck. */
static unsigned b2l_aud_read32(struct b2l_aud_bus *b, uint8_t addr, uint32_t reg, uint32_t *out)
{
    unsigned step = 0;
    b2l_aud_start(b);
    if (!b2l_aud_put(b, (uint8_t)(addr << 1))) step = 1;
    for (unsigned i = 0; !step && i < 4; ++i)
        if (!b2l_aud_put(b, (uint8_t)(reg >> (24 - 8 * i)))) step = 2 + i;
    if (!step) {
        b2l_aud_start(b);    /* repeated start */
        if (!b2l_aud_put(b, (uint8_t)((addr << 1) | 1))) step = 6;
    }
    if (!step) {
        uint32_t v = 0;
        for (unsigned i = 0; i < 4; ++i) v = (v << 8) | b2l_aud_get(b, i < 3);
        *out = v;
    }
    b2l_aud_stop(b);
    return b->stuck ? 7 : step;
}

/* 32-bit register write.  0 = done, 1 address, 2..5 register bytes, 10..13 data bytes, 7 clock stuck. */
static unsigned b2l_aud_write32(struct b2l_aud_bus *b, uint8_t addr, uint32_t reg, uint32_t v)
{
    unsigned step = 0;
    b2l_aud_start(b);
    if (!b2l_aud_put(b, (uint8_t)(addr << 1))) step = 1;
    for (unsigned i = 0; !step && i < 8; ++i)
        if (!b2l_aud_put(b, (uint8_t)((i < 4 ? reg : v) >> (24 - 8 * (i & 3))))) step = i < 4 ? 2 + i : 6 + i;
    b2l_aud_stop(b);
    return b->stuck ? 7 : step;
}

/* One log line built piece by piece (b2l_diag_record takes at most 640 bytes). */
struct b2l_aud_txt { char s[600]; unsigned n; };
static void b2l_aud_ts(struct b2l_aud_txt *t, const char *s)
{
    while (*s && t->n + 2 < sizeof(t->s)) t->s[t->n++] = *s++;
    t->s[t->n] = 0;
}
static void b2l_aud_tx(struct b2l_aud_txt *t, uint32_t v, unsigned digits)
{
    char h[9];
    for (unsigned i = 0; i < digits; ++i) h[i] = "0123456789abcdef"[(v >> (4 * (digits - 1 - i))) & 0xfu];
    h[digits] = 0;
    b2l_aud_ts(t, h);
}
/* Read before, write (before & ~mask) | val, read back; logs " reg:before>after".
 * 0 = done and the masked bits hold val, 1 = written but read back different, 2 = I2C error. */
static unsigned b2l_aud_upd(struct b2l_aud_bus *b, uint8_t addr, uint32_t reg, uint32_t mask, uint32_t val, struct b2l_aud_txt *t)
{
    uint32_t before = 0, after = 0;
    unsigned e = b2l_aud_read32(b, addr, reg, &before);
    if (!e) e = b2l_aud_write32(b, addr, reg, (before & ~mask) | val);
    if (!e) e = b2l_aud_read32(b, addr, reg, &after);
    if (t) {
        b2l_aud_ts(t, " "); b2l_aud_tx(t, reg, 5); b2l_aud_ts(t, ":");
        if (e) { b2l_aud_ts(t, "e="); b2l_aud_tx(t, e, 2); }
        else { b2l_aud_tx(t, before, 8); b2l_aud_ts(t, ">"); b2l_aud_tx(t, after, 8); }
    }
    return e ? 2 : (after & mask) != val;
}
static bool b2l_aud_seq(struct b2l_aud_bus *b, uint8_t addr, const uint32_t (*s)[2], unsigned n)
{
    for (unsigned i = 0; i < n; ++i) if (b2l_aud_write32(b, addr, s[i][0], s[i][1])) return false;
    return true;
}
/* Poll a status bit every 1 ms, at most ms_max; returns the milliseconds waited or ms_max + 1. */
static unsigned b2l_aud_poll(struct b2l_aud_bus *b, uint8_t addr, uint32_t reg, uint32_t bit, unsigned ms_max, uint32_t *v)
{
    for (unsigned ms = 0; ms <= ms_max; ++ms) {
        if (b2l_aud_read32(b, addr, reg, v)) return ms_max + 1;
        if (*v & bit) return ms;
        IODelay(1000);
    }
    return ms_max + 1;
}

#include "b2l_amp_guard.h"   /* S10 port, round 151 */

static const char *const b2l_aud_name[2] = { "bot@40", "rcv@41" };

/* cs35l41.c, rev A0 errata (test registers between the 0x40 key writes). */
static const uint32_t b2l_aud_errata[7][2] = {
    { 0x03854, 0x05180240 }, { 0x07418, 0x9091a1c8 } /* OTP_TRIM_30 */, { 0x03014, 0x0200ee0e },
    { 0x0381c, 0x00000051 } /* BSTCVRT_DCM_CTRL */, { 0x00054, 0x00000004 },
    { 0x10318, 0x00000000 } /* IRQ1_DB3 */, { 0x10b18, 0x00000000 } /* IRQ2_DB3 */,
};
static const uint32_t b2l_aud_unlock[2][2] = { { B2L_CS_TEST_KEY, 0x5555 }, { B2L_CS_TEST_KEY, 0xaaaa } };
static const uint32_t b2l_aud_lock[2][2] = { { B2L_CS_TEST_KEY, 0xcccc }, { B2L_CS_TEST_KEY, 0x3333 } };
/* cs35l41_pup_patch / cs35l41_pdn_patch around GLOBAL_EN. */
static const uint32_t b2l_aud_pup[5][2] = { { 0x40, 0x55 }, { 0x40, 0xaa }, { 0x2084, 0x002f1aa0 }, { 0x40, 0xcc }, { 0x40, 0x33 } };
static const uint32_t b2l_aud_pdn[5][2] = { { 0x40, 0x55 }, { 0x40, 0xaa }, { 0x2084, 0x002f1aa3 }, { 0x40, 0xcc }, { 0x40, 0x33 } };

/* cs35l41-tables.c otp_map_2 (OTPID 2 and 3); otp_map_1 differs only by entry 93, which it skips.
 * {register, shift, size}; the packed fields start at OTP word 2, bit 16. */
struct b2l_aud_otp { uint32_t reg; uint8_t shift, size; };
static const struct b2l_aud_otp b2l_aud_otp_map[99] = {
    {0x02030,0,4}, {0x02030,7,1}, {0x0208c,24,6}, {0x02090,14,4}, {0x02090,10,4}, {0x0300c,11,4},
    {0x0394c,23,2}, {0x03950,0,7}, {0x03950,8,7}, {0x03950,16,8}, {0x03950,24,8}, {0x03954,0,7},
    {0x03954,8,7}, {0x03954,16,8}, {0x03954,24,8}, {0x03958,0,7}, {0x03958,8,7}, {0x03958,16,8},
    {0x03958,24,8}, {0x0395c,0,7}, {0x0395c,8,7}, {0x0395c,16,8}, {0x0395c,24,8}, {0x0416c,0,8},
    {0x04160,0,7}, {0x0416c,8,8}, {0x04160,16,10}, {0x0416c,16,12}, {0x0416c,28,1}, {0x04170,0,6},
    {0x04170,6,1}, {0x04170,8,6}, {0x04170,14,1}, {0x04170,16,9}, {0x04360,0,5}, {0x04360,6,9},
    {0x04448,0,8}, {0x04448,8,8}, {0x04448,16,8}, {0x04448,24,8}, {0x0444c,0,3}, {0x06e30,0,5},
    {0x06e30,8,5}, {0x06e30,16,5}, {0x06e30,24,5}, {0x06e34,0,5}, {0x06e34,8,5}, {0x06e34,16,5},
    {0x06e34,24,5}, {0x06e38,0,5}, {0x06e38,8,5}, {0x06e38,16,5}, {0x06e38,24,5}, {0x06e3c,0,5},
    {0x06e3c,8,5}, {0x06e3c,16,5}, {0x06e3c,24,5}, {0x06e40,0,5}, {0x06e40,8,5}, {0x06e40,16,5},
    {0x06e40,24,5}, {0x06e44,0,5}, {0x06e48,0,10}, {0x06e48,10,10}, {0x06e48,20,10}, {0x06e4c,0,10},
    {0x06e4c,10,10}, {0x06e4c,20,10}, {0x06e50,0,10}, {0x06e50,10,10}, {0x06e50,20,10}, {0x06e54,0,10},
    {0x06e54,10,10}, {0x06e54,20,10}, {0x06e58,0,10}, {0x06e58,10,10}, {0x06e58,20,10}, {0x06e5c,0,10},
    {0x06e5c,10,10}, {0x06e5c,20,10}, {0x06e60,0,10}, {0x06e60,10,10}, {0x06e60,20,10}, {0x06e64,0,10},
    {0x07418,7,5}, {0x0741c,0,5}, {0x0741c,11,4}, {0x0741c,19,4}, {0x07434,17,1}, {0x07434,18,7},
    {0x07068,0,9}, {0x0410c,7,1}, {0x0400c,0,7}, {0x04000,11,1}, {0x17040,0,8}, {0x17040,8,8},
    {0x17040,16,8}, {0x17040,24,8}, {0x17044,0,24},
};

/* cs35l41_otp_unpack: factory trims, read-modify-write of each field (values never logged:
 * 0x17040/0x17044 hold the die's lot and wafer data).  0 ok, 1 bad header, 2 unknown
 * OTPID, 3 I2C error. */
static unsigned b2l_audio_amp_otp(struct b2l_aud_bus *b, uint8_t addr, uint32_t *otpid, unsigned *writes)
{
    uint32_t mem[32];
    *writes = 0;
    if (!b2l_aud_seq(b, addr, b2l_aud_unlock, 2)) return 3;
    unsigned r = b2l_aud_read32(b, addr, 0x10, otpid) ? 3 : 0;
    for (unsigned i = 0; !r && i < 32; ++i) if (b2l_aud_read32(b, addr, 0x400 + 4 * i, &mem[i])) r = 3;
    if (!r && ((mem[1] & 0xfffffffeu) != 0x1500 || (mem[2] & 0xffffu) != 0x300)) r = 1;
    if (!r && (*otpid < 1 || *otpid > 3)) r = 2;
    for (unsigned i = 0, w = 2, bit = 16; !r && i < 99; ++i) {
        const struct b2l_aud_otp e = b2l_aud_otp_map[i];
        const uint64_t pair = mem[w] | (w < 31 ? (uint64_t)mem[w + 1] << 32 : 0);
        const uint32_t val = (uint32_t)(pair >> bit) & ((1u << e.size) - 1);
        bit += e.size; w += bit / 32; bit %= 32;
        if (i == 93 && *otpid == 1) continue;
        const uint32_t mask = ((1u << e.size) - 1) << e.shift;
        uint32_t old = 0;
        if (b2l_aud_read32(b, addr, e.reg, &old)) { r = 3; break; }
        const uint32_t nv = (old & ~mask) | (val << e.shift);
        if (nv == old) continue;
        if (b2l_aud_write32(b, addr, e.reg, nv)) { r = 3; break; }
        ++*writes;
    }
    if (!b2l_aud_seq(b, addr, b2l_aud_lock, 2)) r = 3;
    return r;
}

/* S10 port, round 127 (boot 127: "the sound is there, but of low quality"): the analog gain of the PCM path.
 * Nobody set it, so it stayed at what the chip starts with. cs35l41.c: AMP_GAIN_CTRL, PCM gain in bits 9:5, code n
 * is n + 0.5 dB, up to 20; Android uses 17 on this speaker, with the boost converter giving the amplifier up to
 * 11 V and the protection firmware watching. Here the boost is off and the amplifier has the battery's voltage,
 * about 3.8 V: taking full scale at 0 dB as 1 V rms (1.41 V peak), full scale under the ceiling of -6 dB may have
 * 13.5 dB (3.4 V peak) before its tops are cut. The gain is only ever turned down: a chip that starts lower than
 * this keeps its own. b2l_audio_gain=0..20 for another limit, above 20 (say 99) to leave the register alone.
 * Round 130 (the owner: "for the amplifiers use Samsung's limits"): 17, what Android's mixer gives both amplifiers
 * when the two speakers play ("AMP PCM Gain" 17 in gain-media-dual-speaker), now that the boost converter runs
 * as it does there (see A6). b2l_audio_gain=13 with b2l_audio_boost=0 and b2l_audio_max=48 is round 127 again. */
#define B2L_CS_AMP_GAIN         0x06c04u
#define B2L_AUD_GAIN            17u
static unsigned b2l_audio_amp_gain(struct b2l_aud_bus *b, unsigned a)
{
    const uint8_t addr = (uint8_t)(0x40 + a);
    uint32_t limit = B2L_AUD_GAIN, v = 0, after = 0;
    PE_parse_boot_argn("b2l_audio_gain", &limit, sizeof(limit));
    if (b2l_aud_read32(b, addr, B2L_CS_AMP_GAIN, &v)) return 2;
    const uint32_t start = (v >> 5) & 0x1fu;
    unsigned r = 0;
    if (limit <= 20 && start > limit) r = b2l_aud_upd(b, addr, B2L_CS_AMP_GAIN, 0x1fu << 5, limit << 5, nullptr);
    if (b2l_aud_read32(b, addr, B2L_CS_AMP_GAIN, &after)) r = 2;
    b2l_diag_record("B2L AUDIO: amp-gain %s 06c04:%08x>%08x: the chip starts at %u.5 dB, now %u.5 dB%s\n", b2l_aud_name[a],
        v, after, start, (after >> 5) & 0x1fu, r ? " | FAILED" : "");
    return r;
}

/* S10 port, round 130: what Samsung's driver also gives each amplifier on this board, and this one never did. From
 * the phone's device tree (read on the phone, the same for both): the class H algorithm that makes the boost
 * converter follow the sound (cirrus,classh-internal-algo: headroom 0x0b, release rate 4, memory depth 5, weak FET
 * delay 4 and threshold 1) and the hardware noise gate (select 0x3f, threshold 6, delay 2). From Android's first
 * mixer settings, the same for both: the limiter that turns the sound down when the battery's voltage falls under
 * the boost converter's draw ("VPBR": threshold 2.687 V, at most 2 steps, 1 dB a step, attack 2.5 us, wait 10 ms,
 * release 5 ms, enabled). Registers and fields as cs35l41.c has them (facts; no code taken). None of it makes a
 * sound, and a field that reads back differently is said and nothing more: 0 = done, 1 = some differ, 2 = I2C error. */
static unsigned b2l_audio_amp_board(struct b2l_aud_bus *b, unsigned a)
{
    const uint8_t addr = (uint8_t)(0x40 + a);
    const uint32_t board[5][3] = {
        { 0x06800, 0x007fff07u, 0x000b0405u },    /* CLASSH_CFG: headroom 22:16, release rate 15:8, memory depth 2:0 */
        { 0x06804, 0x00000f1cu, 0x00000110u },    /* WKFET_CFG: threshold 11:8, delay 4:2 */
        { 0x06808, 0x00003f77u, 0x00003f26u },    /* NG_CFG: select 13:8, delay 6:4, threshold 2:0 */
        { 0x06404, 0x00ff7f1fu, 0x00005206u },    /* VPBR_CFG: release 23:21, wait 20:19, attack rate 18:16 and volume
                                                    * 14:12, most attenuation 11:8, threshold 4:0 */
        { 0x0201c, 0x00001000u, 0x00001000u },    /* PWR_CTRL3: VPBR_EN */
    };
    struct b2l_aud_txt t = { {0}, 0 };
    uint32_t v1 = 0, v2 = 0;
    unsigned differ = 0;
    b2l_aud_ts(&t, "B2L AUDIO: amp-board "); b2l_aud_ts(&t, b2l_aud_name[a]);
    for (unsigned i = 0; i < 5; ++i) {
        const unsigned r = b2l_aud_upd(b, addr, board[i][0], board[i][1], board[i][2], &t);
        if (r == 2) { b2l_aud_ts(&t, " | i2c-error\n"); b2l_diag_record("%s", t.s); return 2; }
        differ += r;
    }
    /* what the boost converter's voltage is taken from, never written here: said for the log */
    if (b2l_aud_read32(b, addr, 0x03800, &v1) || b2l_aud_read32(b, addr, 0x03804, &v2)) differ |= 0x100;
    b2l_aud_ts(&t, " bst_vctrl="); b2l_aud_tx(&t, v1, 8); b2l_aud_ts(&t, "/"); b2l_aud_tx(&t, v2, 8);
    b2l_aud_ts(&t, differ ? " | readback-differs\n" : " | as-android\n");
    b2l_diag_record("%s", t.s);
    return differ ? 1 : 0;
}

/* ---- A3: amplifier set-up, output stage and boost kept off, volume muted ---- */
static bool b2l_audio_amp_prep(struct b2l_aud_bus *b, unsigned a, uint32_t rev, bool *otp_ok)
{
    const uint8_t addr = (uint8_t)(0x40 + a);
    struct b2l_aud_txt t = { {0}, 0 };
    bool io = true;
    unsigned off = 0;

    b2l_aud_ts(&t, "B2L AUDIO: amp-errata "); b2l_aud_ts(&t, b2l_aud_name[a]);
    if (rev == 0xa0) {
        io = b2l_aud_seq(b, addr, b2l_aud_unlock, 2);
        for (unsigned i = 0; io && i < 7; ++i) {
            unsigned r = b2l_aud_upd(b, addr, b2l_aud_errata[i][0], 0xffffffffu, b2l_aud_errata[i][1], &t);
            if (r == 2) io = false; else off += r;   /* a test register may read back differently */
        }
        io = b2l_aud_seq(b, addr, b2l_aud_lock, 2) && io;
        b2l_aud_ts(&t, off ? " readback-differs=" : " readback-same"); if (off) b2l_aud_tx(&t, off, 1);
    } else b2l_aud_ts(&t, " not-rev-a0 skipped");
    b2l_aud_ts(&t, io ? " i2c=ok\n" : " i2c=FAILED\n");
    b2l_diag_record("%s", t.s);
    if (!io) return false;

    uint32_t s4 = 0;
    const unsigned boot_ms = b2l_aud_poll(b, addr, B2L_CS_IRQ1_STATUS4, 0x2, 100, &s4);
    *otp_ok = false;
    if (boot_ms <= 100) {
        uint32_t otpid = 0;
        unsigned writes = 0;
        const unsigned r = b2l_audio_amp_otp(b, addr, &otpid, &writes);
        static const char *const res[4] = { "ok", "bad-header", "unknown-id", "i2c-error" };
        b2l_diag_record("B2L AUDIO: amp-otp %s otpid=%x result=%s writes=%u\n", b2l_aud_name[a], otpid, res[r], writes);
        if (r == 3) return false;
        *otp_ok = !r;
    }

    /* reg, mask, value: cs35l41.c probe/set_sysclk/set_dai_fmt/hw_params for this board */
    const uint32_t prep[9][3] = {
        { 0x03808, 0x7f, 0x42 },                  /* BSTCVRT_PEAK_CUR: (4100 - 1600) / 50 + 0x10 */
        { 0x0480c, 0x03, 0x03 },                  /* SP_HIZ_CTRL: cirrus,asp-sdout-hiz = 3 */
        { 0x04808, 0xffff0755u, 0x20200040u },    /* SP_FORMAT: slave, dsp_a, SCLK_INV, RX/TX width 32 */
        { 0x04820, 0x3f3f, a ? 0x0100u : 0x0001u },/* FRAME_RX_SLOT: right channel (bot) RX1 = slot 1 */
        { 0x02c0c, 0x1f, 0x03 },                  /* GLOBAL_CLK_CTRL: GLOBAL_FS 48 kHz */
        { 0x04804, 0x3f, 0x28 },                  /* SP_RATE_CTRL: SCLK 6.144 MHz */
        { 0x02018, 0x31, 0x00 },                  /* PWR_CTRL2: AMP_EN and BST_EN off */
        { 0x06000, 0x7ffu << 3, 0x4cfu << 3 },    /* AMP_DIG_VOL_CTRL: PCM volume = mute */
        { 0x04800, 1u << 16, 1u << 16 },          /* SP_ENABLES: ASPRX1 */
    };
    t.n = 0; t.s[0] = 0;
    b2l_aud_ts(&t, "B2L AUDIO: amp-prep "); b2l_aud_ts(&t, b2l_aud_name[a]);
    b2l_aud_ts(&t, boot_ms <= 100 ? " otp_boot=1" : " otp_boot=0");
    unsigned bad = boot_ms <= 100 ? 0 : 1;
    for (unsigned i = 0; !(bad & 0x100) && i < 9; ++i) {
        unsigned r = b2l_aud_upd(b, addr, prep[i][0], prep[i][1], prep[i][2], &t);
        bad |= r == 2 ? 0x100 : r;
    }
    if (!(bad & 0x100) && b2l_audio_amp_gain(b, a) == 2) bad |= 0x100;      /* S10 port, round 127 */
    if (!(bad & 0x100) && b2l_audio_amp_board(b, a) == 2) bad |= 0x100;     /* S10 port, round 130 */
    /* set_sysclk order: open loop, REFCLK_FREQ, disable, source SCLK, closed loop, enable. */
    uint32_t pll0 = 0, pll1 = 0;
    if (!(bad & 0x100) && !b2l_aud_read32(b, addr, B2L_CS_PLL_CLK_CTRL, &pll0)) {
        const uint32_t steps[6][2] = { { 0x800, 0x800 }, { 0x7e0, 0x28u << 5 }, { 0x10, 0 }, { 0x07, 0 }, { 0x800, 0 }, { 0x10, 0x10 } };
        for (unsigned i = 0; !(bad & 0x100) && i < 6; ++i)
            if (b2l_aud_upd(b, addr, B2L_CS_PLL_CLK_CTRL, steps[i][0], steps[i][1], nullptr) == 2) bad |= 0x100;
        if (!(bad & 0x100) && b2l_aud_read32(b, addr, B2L_CS_PLL_CLK_CTRL, &pll1)) bad |= 0x100;
        if (!(bad & 0x100) && (pll1 & 0xfff) != ((0x28u << 5) | 0x10)) bad |= 1;
        b2l_aud_ts(&t, " 02c04:"); b2l_aud_tx(&t, pll0, 8); b2l_aud_ts(&t, ">"); b2l_aud_tx(&t, pll1, 8);
    } else bad |= 0x100;
    b2l_aud_ts(&t, bad ? ((bad & 0x100) ? " | i2c-error\n" : " | readback-mismatch\n") : " | ready\n");
    b2l_diag_record("%s", t.s);
    return !bad;
}

struct b2l_aud_abox { volatile uint8_t *cmu, *abox, *pins; uint64_t pll_hz; };

/* ---- A5: RDMA0 -> SPUS -> SIFS0 -> UAIF1, registers in the order the firmware writes them ---- */
static const uint32_t b2l_aud_path_reg[13] = {
    0x0010 /* SYSPOWER_CTRL */, 0x0220 /* SBANK_RDMA0 */, 0x0280 /* SBANK_MIXP */, 0x0200 /* SPUS_CTRL0 */,
    0x0204 /* SPUS_CTRL1 */, 0x0290 /* SIFS0_CNT */, 0x0040 /* ROUTE_CTRL0 */, 0x1018 /* RDMA0 VOL_FACTOR */,
    0x1008 /* BUF_STR */, 0x100c /* BUF_END */, 0x1014 /* STR_POINT */, 0x1010 /* BUF_OFFSET */, 0x1000 /* CTRL0 */,
};
/* 1 kHz at 48 kHz, -20 dBFS of a 32-bit sample */
static const int32_t b2l_aud_sine[48] = {
    0, 28030286, 55580967, 82180641, 107374182, 130730521, 151850025, 170371332, 185977539, 198401619,
    207430992, 212911163, 214748365, 212911163, 207430992, 198401619, 185977539, 170371332, 151850025,
    130730521, 107374182, 82180641, 55580967, 28030286, 0, -28030286, -55580967, -82180641, -107374182,
    -130730521, -151850025, -170371332, -185977539, -198401619, -207430992, -212911163, -214748365,
    -212911163, -207430992, -198401619, -185977539, -170371332, -151850025, -130730521, -107374182,
    -82180641, -55580967, -28030286,
};
struct b2l_aud_path { void *mem; int32_t *va; uint64_t pa; uint32_t save[13], st0, st1; bool on, moving; };

static uint32_t b2l_aud_path_val(unsigned i, uint32_t v, uint32_t pa)
{
    switch (i) {
    case 0: return v | 1u;                                          /* DRAM request */
    case 1: return (v & ~0x3ff03ff0u) | (0x20u << 20);              /* SBANK 512 B at 0 */
    case 2: return (v & ~0x3ff03ff0u) | (0x20u << 20) | 0x3000u;    /* SBANK 512 B at 0x3000 */
    case 3: return (v & ~0xfu) | 0x2u;                              /* ch 0: in RDMA, out SIFS0, no ASRC */
    case 4: return (v & ~0x1fu) | 0x1bu;                            /* MIXP 32 bit x 4 */
    case 5: return v & ~0xffffffu;                                  /* SIFS0 paced by UAIF1 */
    case 6: return (v & ~0xf0u) | 0x10u;                            /* UAIF1 SPK = SIFS0 */
    case 7: return (v & 0xff000000u) | 0x800000u;                   /* unity */
    case 8: case 10: return (v & 0xfu) | pa;
    case 9: return (v & 0xfu) | (pa + B2L_AUD_RING_BYTES);
    case 11: return (v & ~0xfff0u) | B2L_AUD_PERIOD_BYTES;
    default: return (v & ~0x007f3f21u) | (0x1bu << 8) | (1u << 5) | (8u << 19);  /* CTRL0: FORMAT, b5, BURST 8; b4 kept */
    }
}

/* Path up and RDMA0 started; true only if its read pointer moves.  On false the caller still
 * calls b2l_aud_path_off, which undoes whatever was written. */
static bool b2l_aud_path_on(volatile uint8_t *x, struct b2l_aud_path *p, bool tone)
{
    const uint32_t c0 = b2l_aud_rd(x, B2L_AUD_X_RDMA0), st = b2l_aud_rd(x, B2L_AUD_X_RDMA0 + 0x30);
    if ((c0 & 1u) || (st >> 31)) {
        b2l_diag_record("B2L AUDIO: beep skipped (rdma0 busy ctrl0=%08x status=%08x)\n", c0, st);
        return false;
    }
    int32_t *va = nullptr;
    p->mem = b2l_aud_dma_alloc(B2L_AUD_RING_BYTES, &va, &p->pa);
    if (!p->mem) { b2l_diag_record("B2L AUDIO: beep skipped (no contiguous ring below 4 GB)\n"); return false; }
    p->va = va;
    for (unsigned f = 0; f < B2L_AUD_RING_FRAMES; ++f) {
        va[4 * f] = 0; va[4 * f + 1] = tone ? b2l_aud_sine[f % 48] : 0; va[4 * f + 2] = 0; va[4 * f + 3] = 0;
    }
    b2l_aud_dma_clean(va, B2L_AUD_RING_BYTES);

    for (unsigned i = 0; i < 13; ++i) p->save[i] = b2l_aud_rd(x, b2l_aud_path_reg[i]);
    p->on = true;
    b2l_aud_wr(x, 0x10, b2l_aud_path_val(0, p->save[0], 0));
    unsigned us = 0;
    for (; us < 10000 && !(b2l_aud_rd(x, 0x14) & 1u); us += 10) IODelay(10);
    const bool dram = b2l_aud_rd(x, 0x14) & 1u;
    if (dram) {
        for (unsigned i = 1; i < 13; ++i) b2l_aud_wr(x, b2l_aud_path_reg[i], b2l_aud_path_val(i, p->save[i], (uint32_t)p->pa));
        b2l_aud_wr(x, B2L_AUD_X_RDMA0, b2l_aud_rd(x, B2L_AUD_X_RDMA0) | 1u);
        /* Sample the read pointer every 0.5 ms for 3 ms (0213: 80000000>80000058 after 0.5 ms). */
        p->st0 = p->st1 = b2l_aud_rd(x, B2L_AUD_X_RDMA0 + 0x30);
        for (unsigned i = 0; i < 6 && p->st1 == p->st0; ++i) { IODelay(500); p->st1 = b2l_aud_rd(x, B2L_AUD_X_RDMA0 + 0x30); }
        p->moving = p->st1 != p->st0;
    }
    struct b2l_aud_txt t = { {0}, 0 };
    b2l_aud_ts(&t, "B2L AUDIO: beep-path ring_pa="); b2l_aud_tx(&t, (uint32_t)p->pa, 8);
    b2l_aud_ts(&t, dram ? " dram=ok" : " dram=TIMEOUT");
    for (unsigned i = 0; i < 13; ++i) {
        b2l_aud_ts(&t, " "); b2l_aud_tx(&t, b2l_aud_path_reg[i], 4); b2l_aud_ts(&t, ":");
        b2l_aud_tx(&t, p->save[i], 8); b2l_aud_ts(&t, ">"); b2l_aud_tx(&t, b2l_aud_rd(x, b2l_aud_path_reg[i]), 8);
    }
    b2l_aud_ts(&t, " status="); b2l_aud_tx(&t, p->st0, 8); b2l_aud_ts(&t, ">"); b2l_aud_tx(&t, p->st1, 8);
    b2l_aud_ts(&t, p->moving ? " | rdma-moving\n" : " | rdma-NOT-moving\n");
    b2l_diag_record("%s", t.s);
    return p->moving;
}

/* RDMA0 stopped (UAIF1 still clocking it), then every path register back, SYSPOWER last.
 * Returns true if the ring could be freed. */
static bool b2l_aud_path_off(volatile uint8_t *x, struct b2l_aud_path *p, bool *restored)
{
    *restored = true;
    if (!p->mem) return true;
    bool idle = true;
    if (p->on) {
        b2l_aud_wr(x, B2L_AUD_X_RDMA0, b2l_aud_rd(x, B2L_AUD_X_RDMA0) & ~1u);
        for (unsigned i = 0; i < 100 && (b2l_aud_rd(x, B2L_AUD_X_RDMA0 + 0x30) >> 31); ++i) IODelay(100);
        idle = !(b2l_aud_rd(x, B2L_AUD_X_RDMA0 + 0x30) >> 31);
        for (unsigned i = 13; i-- > 0;) b2l_aud_wr(x, b2l_aud_path_reg[i], p->save[i]);
        for (unsigned i = 0; i < 13; ++i) *restored = *restored && b2l_aud_rd(x, b2l_aud_path_reg[i]) == p->save[i];
    }
    // shortcut: an RDMA that never goes idle keeps its 4 KB ring for good (it may still read it).
    if (idle) b2l_aud_dma_free(p->mem);
    return idle;
}

/* ---- A6: iOS's sound.  /dev/hakios-audio (bsd/kern/b2l_audio_seed.h) hands b2l_audio_sink() the frames HakiOS's
 * AudioServerPlugIn writes (s16 stereo 48 kHz); they go, mixed to mono, into slot 1 of the ring the RDMA keeps
 * reading.  A kernel thread, every 10 ms, zeroes what the RDMA has played (so nothing is ever played twice), powers
 * the speaker amplifier (bot@40) up when sound arrives and down after 3 s of silence, follows iOS's volume and
 * reads the amplifier's error bits.  Level guard: the amplifier never plays louder than b2l_audio_max eighths of a
 * dB under 0 dB (default 48 = -6 dB, at least 24), the boost stays off (battery voltage only), and after an error
 * it stays off 30 s; after 3 errors, until the next boot.
 *
 * S10 port, round 130.  Two things the owner decided ("can both speakers of the phone really be used?", "for the
 * amplifiers use Samsung's limits"):
 * - both speakers play, as in Android's "dual speaker": the plug-in's first channel is the bottom speaker's
 *   (slot 1, bot@40) and its second the top speaker's, the earpiece (slot 0, rcv@41); they are no longer added.
 *   rcv@41 goes up one step (10 ms) after bot@40 and down with it.  Whatever goes wrong with it puts it out until
 *   the next boot and the bottom speaker plays on alone, as it did before this round.
 * - the levels are Android's for that path, for both amplifiers: PCM gain 17 (B2L_AUD_GAIN), the volume's ceiling
 *   at 0 dB ("Digital PCM Volume" 817), the boost converter on ("Boost Enable"; its peak current, 4100 mA, was
 *   set by A3 all along), with the class H and battery settings of b2l_audio_amp_board().
 * What Android had and this had not until round 151: the protection program in the amplifiers' own processor ("DSP1
 * Firmware" Protection, the sound passing through it), which knows how warm the coil is and how far the membrane
 * moves, and turns the sound down by that (b2l_amp_guard.h: from the image's slot, if the owner's script filled it).
 * Without it the amplifier plays what it is given.  What still stands guard then: the error bits, read
 * ten times a second (an error of the boost converter also leaves the converter off until the next boot: the
 * sound goes on from the battery's voltage), and the plug-in's filters (b2l_speaker.h). ---- */
#define B2L_AUD_LEAD            2048u   /* frames written ahead of the RDMA after a (re)start: 43 ms (B1L-0279: was 21) */
#define B2L_AUD_GUARD           512u    /* frames the writer never fills just behind the RDMA */
#define B2L_AUD_LAG             256u    /* the zeroing stays this far behind the read pointer */
struct b2l_aud_svc {
    IOSimpleLock *lock;
    struct b2l_aud_bus bus;
    volatile uint8_t *x;
    int32_t *ring;
    uint32_t wpos, zpos, below, muted, max_below, faults, hurt, cool, vol_seen;     /* hurt: the faults an amplifier told of */
    volatile uint32_t tick, sound_tick, vol_gen;
    uint64_t in, lost, resyncs, played;
    uint32_t peak;     /* iOS 27 diagnostic: the largest sample (32 bit) of the bottom speaker since the amplifier went on */
    volatile bool running;
    uint32_t wahead;   /* frames the writer was ahead of the RDMA when last seen; only shrinks until a write */
    bool wvalid, amp_on, dead;
    /* S10 port, round 130 */
    volatile uint32_t amps;    /* the amplifiers that play: bit 0 bot@40, bit 1 rcv@41 (out until the next boot once cleared) */
    bool boost;                /* the boost converter on while they play; off until the next boot after an error of its own */
    bool top_on;               /* rcv@41 is up: it goes up one step after bot@40, so that no step keeps the thread longer than before */
    uint32_t peak_top, top_faults;
    uint32_t clean;            /* frames zeroed one after the other since the last write: a whole ring of them is silence */
    bool asleep;               /* the thread waits for a write */
    bool rest;                 /* it may: b2l_audio_rest=0 has it look every 10 ms for ever, as before */
    /* S10 port, round 151 */
    struct b2l_aud_guard guard;
    bool soft;                 /* iOS's volume is in the samples and the amplifiers stay at their ceiling: from the moment the
                                * protection program runs in one of them, for good */
    uint32_t gain, gain_to;    /* in 2^23rds: the volume of the last frame written, and the one asked for */
    /* S10 port, round 171 */
    uint32_t stride;           /* tens of ms since the step before (0: one) */
    uint32_t look, guard_at;   /* when the amplifiers' errors, and their programs, are read next */
    uint32_t boost_at, top_at, boost_falls, warm;   /* when what an error put out is tried again (0: not), how often it fell */
    volatile bool loud;        /* a write that is not silence came since the last step */
    uint8_t nap;               /* enum b2l_aud_nap */
    uint8_t quiet, tries;      /* looks, a second apart, that found nothing to do; and steps of the way down or up */
    bool naps, fresh;          /* it may (b2l_audio_nap=0: never); the bit clock has only just come back */
    bool starting;             /* RDMA0 was told to go and does not say yet that it does: it will begin at 0 */
    uint32_t napped;
};
/* Round 171: nothing plays: RDMA0 read a ring of silence out of the memory, 512 bytes every 0.67 ms, and UAIF1 clocked it
 * out to two amplifiers in standby, day and night. Stock stops both with the last sound. Here after five seconds; what the
 * microphones and the jack stand on (the domain, the PLL, the way to the memory) stays. The write that ends it starts them itself. */
enum b2l_aud_nap { B2L_AUD_UP, B2L_AUD_STOPPING, B2L_AUD_NAP };
#define B2L_AUD_QUIET           5u      /* looks */
static struct b2l_aud_svc b2l_aud_svc;

/* RDMA read pointer in frames, as abox_rdma_pointer() reads it on ABOX 2.0.1 (version 02000100 in 0212):
 * RBUF_OFFSET 27:12 in 16-byte units, rounded down to the period, plus RBUF_CNT 11:0 bytes.
 * B2L_AUD_RING_FRAMES when the RDMA is not in progress or the value is out of the ring. */
static uint32_t b2l_aud_rpos(volatile uint8_t *x)
{
    const uint32_t st = b2l_aud_rd(x, B2L_AUD_X_RDMA0 + 0x30), off = ((st >> 12) & 0xffffu) << 4;
    const uint32_t p = off - off % B2L_AUD_PERIOD_BYTES + (st & 0xfffu);
    return (st >> 31) && p < B2L_AUD_RING_BYTES ? p / 16 : B2L_AUD_RING_FRAMES;
}
static void b2l_aud_ring_clean(int32_t *ring, uint32_t from, uint32_t n)
{
    const uint32_t first = n < B2L_AUD_RING_FRAMES - from ? n : B2L_AUD_RING_FRAMES - from;
    if (first) b2l_aud_dma_clean(ring + 4 * from, first * 16);
    if (n > first) b2l_aud_dma_clean(ring, (n - first) * 16);
}
/* AMP_DIG_VOL_CTRL PCM volume (1/8 dB, two's complement) for iOS's setting under the guard's ceiling. */
static uint32_t b2l_aud_vol_code(const struct b2l_aud_svc *s)
{
    const uint32_t total = s->max_below + (s->soft ? 0 : s->below);
    return s->muted || total >= 816 ? 0x4cfu : (0x800u - total) & 0x7ffu;
}

/* S10 port, round 151: a volume of so many eighths of a dB under the loudest, as a factor in 2^23rds: the product of
 * 10^(-2^k / 160) for the bits of `below`, each kept in 2^30ths. */
#define B2L_AUD_UNITY           (1u << 23)
static uint32_t b2l_aud_gain_of(uint32_t below)
{
    static const uint32_t part[10] = { 1058400094u, 1043277569u, 1013677647u, 956973408u, 852903448u, 677485290u, 427464319u,
        170176611u, 26971175u, 677485u };
    uint64_t g = 1u << 30;
    if (below >= 816) return 0;
    for (unsigned k = 0; k < 10; ++k) if (below >> k & 1) g = (g * part[k] + (1u << 29)) >> 30;
    return (uint32_t)((g + 64) >> 7);
}
/* One frame nearer to the volume asked for: a 256th of the way (5 ms or so to get there), so that a change is not
 * heard as a click. */
static inline void b2l_aud_gain_step(struct b2l_aud_svc *s)
{
    const int32_t way = (int32_t)(s->gain_to - s->gain);
    if (way) s->gain += (uint32_t)(way / 256 ? way / 256 : way > 0 ? 1 : -1);
}

#ifndef B2L_AUDIO_HOST_TEST
static void b2l_aud_wake(struct b2l_aud_svc *s) { thread_wakeup((event_t)&s->asleep); }
#else
static void b2l_aud_wake(struct b2l_aud_svc *s);
#endif

/* How far ahead of the RDMA a (re)start puts a write of `n` frames.  Round 137 (boot 140): with cycles of 4096 frames iOS writes
 * the second one 30 ms after the first, not 85 (it starts by filling two), and 2048 frames ahead those two did not fit:
 * every sound longer than a cycle lost 1170 frames, 24 ms, just after it began.  A long write is its own reserve, so
 * the lead gives way to the second one; short ones keep it whole. */
#define B2L_AUD_LEAD_MIN        512u
static uint32_t b2l_aud_lead(uint32_t n)
{
    const uint32_t hold = B2L_AUD_RING_FRAMES - B2L_AUD_GUARD;
    if (n <= (hold - B2L_AUD_LEAD) / 2) return B2L_AUD_LEAD;
    return n >= (hold - B2L_AUD_LEAD_MIN) / 2 ? B2L_AUD_LEAD_MIN : hold - 2 * n;   /* two of them just fit */
}

/* The bits of QCH_DISABLE are the microphones' (UAIF0) too: changed under the service's lock only. Called with it held. */
static inline void b2l_aud_qch_bits(volatile uint8_t *x, uint32_t mask, uint32_t value)
{
    b2l_aud_wr(x, B2L_AUD_X_QCH_DISABLE, (b2l_aud_rd(x, B2L_AUD_X_QCH_DISABLE) & ~mask) | value);
}
/* UAIF1's bit clock and RDMA0 on again, from the start of the ring, which is silent. With the lock held; no wait. */
static void b2l_aud_nap_end(struct b2l_aud_svc *s)
{
    b2l_aud_qch_bits(s->x, 1u << 3, 1u << 3);
    b2l_aud_wr(s->x, B2L_AUD_X_UAIF1_CTRL0, b2l_aud_rd(s->x, B2L_AUD_X_UAIF1_CTRL0) | 1u);
    b2l_aud_wr(s->x, B2L_AUD_X_RDMA0, b2l_aud_rd(s->x, B2L_AUD_X_RDMA0) | 1u);
    s->nap = B2L_AUD_UP; s->quiet = s->tries = 0; s->fresh = s->starting = true;
    s->zpos = B2L_AUD_RING_FRAMES - B2L_AUD_LAG;
}
/* One step of the way down: RDMA0 told to stop, then, once it has (its clock still there), the clock. From the service's thread. */
static void b2l_aud_nap_step(struct b2l_aud_svc *s)
{
    IOSimpleLockLock(s->lock);
    if (s->nap == B2L_AUD_UP) {
        b2l_aud_wr(s->x, B2L_AUD_X_RDMA0, b2l_aud_rd(s->x, B2L_AUD_X_RDMA0) & ~1u);
        s->nap = B2L_AUD_STOPPING; s->tries = 0; s->wvalid = false;
    } else if (!(b2l_aud_rd(s->x, B2L_AUD_X_RDMA0 + 0x30) >> 31)) {
        b2l_aud_wr(s->x, B2L_AUD_X_UAIF1_CTRL0, b2l_aud_rd(s->x, B2L_AUD_X_UAIF1_CTRL0) & ~1u);
        b2l_aud_qch_bits(s->x, 1u << 3, 0);
        s->nap = B2L_AUD_NAP; s->napped++;
        if (s->wvalid) b2l_aud_nap_end(s);   /* written meanwhile, as from the start of the ring (b2l_audio_sink) */
    } else if (++s->tries >= 5) {   /* it does not stop: on it goes, and no more of this until the next boot */
        b2l_aud_wr(s->x, B2L_AUD_X_RDMA0, b2l_aud_rd(s->x, B2L_AUD_X_RDMA0) | 1u);
        s->nap = B2L_AUD_UP; s->naps = false;
    }
    const uint32_t napped = s->napped; const bool gone = s->nap == B2L_AUD_NAP, off = !s->naps;
    IOSimpleLockUnlock(s->lock);
    if (off || (gone && napped <= 3)) b2l_diag_record("B2L AUDIO: nothing plays: %s\n", off ? "the ring's reader does not stop, it stays on" :
        "the ring is not read and the speakers' clock is off until the next sound");
}

/* Round 177, for the phone's sleep (B2LSleep.h).  Nothing is played or recorded: the ring is not read, its clock is off, and WDMA1
 * (B2LMic.h) does not write. */
#define B2L_AUD_X_WDMA1         0x3100u
extern "C" bool b2l_audio_rests(void)
{
    const struct b2l_aud_svc *s = &b2l_aud_svc;
    return !s->running || (s->nap == B2L_AUD_NAP && !(b2l_aud_rd(s->x, B2L_AUD_X_WDMA1) & 1u));
}
/* The block's word that it needs the memory: with it the power firmware never lets the memory rest. Taken back only while nothing is
 * read or recorded, and given again before a program runs.  False: something is, or the block did not say so. */
extern "C" bool b2l_audio_memory(bool wanted)
{
    struct b2l_aud_svc *s = &b2l_aud_svc;
    if (!s->running) return true;
    IOSimpleLockLock(s->lock);
    bool may = wanted || b2l_audio_rests();
    if (may) b2l_aud_wr(s->x, B2L_AUD_X_SYSPOWER, (b2l_aud_rd(s->x, B2L_AUD_X_SYSPOWER) & ~1u) | (wanted ? 1u : 0u));
    IOSimpleLockUnlock(s->lock);
    for (unsigned i = 0; may && (b2l_aud_rd(s->x, B2L_AUD_X_SYSPOWER + 4) & 1u) != (wanted ? 1u : 0u); ++i) {
        if (i == 100) { b2l_diag_record("B2L AUDIO: the block's word about the memory is not taken (%u)\n", wanted); may = false; }
        else IODelay(10);
    }
    return may;
}

/* Called from write() on any thread; never waits.  `whole` is what is left of the write these `n` frames begin (it
 * comes in pieces).  Returns the frames taken (the rest are lost). */
extern "C" uint32_t b2l_audio_sink(const int16_t *lr, uint32_t n, uint32_t whole)
{
    struct b2l_aud_svc *s = &b2l_aud_svc;
    if (!s->running) return 0;
    IOSimpleLockLock(s->lock);
    const uint32_t N = B2L_AUD_RING_FRAMES;
    uint32_t r = b2l_aud_rpos(s->x);
    if (s->nap == B2L_AUD_NAP) b2l_aud_nap_end(s);
    if (s->nap == B2L_AUD_STOPPING || (s->starting && r >= N)) r = 0;     /* it starts there, and does not say so yet */
    else s->starting = false;
    uint32_t taken = 0;
    if (r < N) {
        uint32_t ahead = (s->wpos + N - r) % N;
        if (!s->wvalid || ahead > s->wahead || ahead < 64 || ahead > N - B2L_AUD_GUARD) {   /* first write, or the RDMA caught up: restart ahead of it */
            ahead = b2l_aud_lead(whole); s->wpos = (r + ahead) % N; s->wvalid = true; s->resyncs++;
            s->gain = s->gain_to;
        }
        const uint32_t room = N - B2L_AUD_GUARD - ahead;
        taken = n < room ? n : room;
        bool loud = false;
        const bool top = (s->amps & 2u) != 0;
        for (uint32_t i = 0; i < taken; ++i) {
            int32_t *f = s->ring + 4 * ((s->wpos + i) % N);
            /* S10 port, round 130: the first channel to the bottom speaker (slot 1), the second to the top one
             * (slot 0) while its amplifier plays; it was (L + R) / 2 into slot 1 */
            const int32_t m = (int32_t)lr[2 * i] * 65536, h = top ? (int32_t)lr[2 * i + 1] * 65536 : 0;
            if (s->soft && (s->gain != B2L_AUD_UNITY || s->gain_to != B2L_AUD_UNITY)) {
                b2l_aud_gain_step(s);
                f[0] = (int32_t)(((int64_t)h * s->gain) >> 23); f[1] = (int32_t)(((int64_t)m * s->gain) >> 23);
            } else { f[0] = h; f[1] = m; }
            f[2] = 0; f[3] = 0;
            loud = loud || m || h;
            const uint32_t a = m < 0 ? (uint32_t)-(int64_t)m : (uint32_t)m, c = h < 0 ? (uint32_t)-(int64_t)h : (uint32_t)h;
            if (a > s->peak) s->peak = a;
            if (c > s->peak_top) s->peak_top = c;
        }
        b2l_aud_ring_clean(s->ring, s->wpos, taken);
        s->wpos = (s->wpos + taken) % N; s->wahead = ahead + taken;
        if (loud) s->loud = true;   /* the step gives it its time: the thread may have slept, and its count with it */
    }
    s->in += n; s->lost += n - taken;
    s->clean = 0;
    const bool wake = s->asleep;
    s->asleep = false;
    IOSimpleLockUnlock(s->lock);
    if (wake) b2l_aud_wake(s);
    return taken;
}
/* HAKIOS_AUDIO_SET_VOLUME: eighths of a dB under the loudest, and muted. */
extern "C" void b2l_audio_volume_set(uint32_t below, uint32_t muted)
{
    struct b2l_aud_svc *s = &b2l_aud_svc;
    s->below = below > 816 ? 816 : below; s->muted = muted != 0; s->vol_gen++;
    s->gain_to = b2l_aud_gain_of(s->below);
}
/* S10 port, round 151: whether the sound of amplifier `a` goes through the protection program. */
static inline bool b2l_aud_guarded(const struct b2l_aud_svc *s, unsigned a)
{
    return s->soft && s->guard.state[a] == B2L_GUARD_READY;
}
/* For the plug-in (/dev/hakios-audio, ioctl 'r' 4), which filters what goes to a speaker nothing looks after
 * (userspace/hakios-audio/b2l_speaker.h) and leaves the others' alone: bit 0 the bottom one, bit 1 the top one. */
extern "C" uint32_t b2l_audio_guarded(void)
{
    const struct b2l_aud_svc *s = &b2l_aud_svc;
    return (b2l_aud_guarded(s, 0) ? 1u : 0) | (b2l_aud_guarded(s, 1) ? 2u : 0);
}
/* The sound of one amplifier from the bus again, until the next boot. */
static void b2l_aud_guard_out(struct b2l_aud_svc *s, unsigned a, const char *what, unsigned e, uint32_t v)
{
    s->guard.state[a] = B2L_GUARD_OUT;
    b2l_aud_upd(&s->bus, (uint8_t)(0x40 + a), B2L_CS_PCM_SOURCE, 0x7f, 0x08, nullptr);
    b2l_diag_record("B2L AUDIO: guard: %s: %s failed (step %u, value %08x): the sound goes straight to the amplifier until reboot\n",
        b2l_aud_name[a], what, e, v);
}

#define B2L_CS_ERR_RELEASE      0x02034u   /* PROTECT_REL_ERR_IGN: 6:1 let go of what an error latched */
#define B2L_CS_ERR_BOOST        0x000001c0u /* BST_SHORT, BST_DCM_UVP, BST_OVP */
/* One amplifier up to PUP_DONE, its volume still muted: what a fault latched let go (set and cleared, as
 * cs35l41.c does when it sees one), then the DAPM order (PCM source ASP, CLASS H, output unmuted, AMP_EN, and the
 * boost converter on or off: PWR_CTRL2 5:4 = 2 is on), power-up patch, GLOBAL_EN, PUP_DONE.
 * 0 = up, else the step that failed.  S10 port, round 130: it was bot@40 alone, the boost off. */
static unsigned b2l_aud_amp_up1(struct b2l_aud_svc *s, unsigned a)
{
    struct b2l_aud_bus *b = &s->bus;
    const uint8_t addr = (uint8_t)(0x40 + a);
    uint32_t v = 0;
    /* S10 port, round 151: through the protection program when it is there, with the converters it measures with on
     * (voltage 12, current 13, battery 8, boost 9, temperature 10) */
    const bool guarded = b2l_aud_guarded(s, a);
    const uint32_t dapm[4][3] = { { B2L_CS_PCM_SOURCE, 0x7f, guarded ? 0x32u : 0x08u }, { 0x0201c, 0x10, 0x10 }, { 0x02024, 0x10, 0 },
                                  { 0x02018, guarded ? 0x3731u : 0x31u, (guarded ? 0x3700u : 0) | (s->boost ? 0x21u : 0x01u) } };
    if ((s->faults || s->top_faults) && (b2l_aud_upd(b, addr, B2L_CS_ERR_RELEASE, 0x7eu, 0x7eu, nullptr) == 2 ||
        b2l_aud_upd(b, addr, B2L_CS_ERR_RELEASE, 0x7eu, 0, nullptr) == 2)) return 7;
    for (unsigned i = 0; i < 4; ++i) if (b2l_aud_upd(b, addr, dapm[i][0], dapm[i][1], dapm[i][2], nullptr)) return 1;
    if (b2l_aud_write32(b, addr, B2L_CS_IRQ1_STATUS1, (3u << 23) | B2L_CS_ERR_BITS | B2L_CS_WARM)) return 2;   /* sticky bits cleared (W1C) */
    if (!b2l_aud_seq(b, addr, b2l_aud_pup, 5) || b2l_aud_upd(b, addr, B2L_CS_PWR_CTRL1, 1, 1, nullptr)) return 3;
    if (b2l_aud_poll(b, addr, B2L_CS_IRQ1_STATUS1, 1u << 24, 20, &v) > 20) return 4;
    if (v & B2L_CS_ERR_BITS) return 5;
    if (guarded) {
        const unsigned e = b2l_aud_guard_order(b, addr, 2, 0, &v);
        if (e) b2l_aud_guard_out(s, a, "going on", e, v);   /* the volume is still muted: nothing was heard */
    }
    return 0;
}
/* One amplifier down, its volume muted and ramped down before: GLOBAL_EN off, power-down patch, PDN_DONE, then the
 * output stage and the boost converter off (as A3 left them). */
static void b2l_aud_amp_down1(struct b2l_aud_svc *s, unsigned a)
{
    struct b2l_aud_bus *b = &s->bus;
    const uint8_t addr = (uint8_t)(0x40 + a);
    uint32_t v = 0;
    if (b2l_aud_guarded(s, a) && !b->stuck && b2l_aud_guard_order(b, addr, 1, 1, &v)) s->guard.late++;
    b2l_aud_write32(b, addr, B2L_CS_IRQ1_STATUS1, 1u << 23);
    b2l_aud_upd(b, addr, B2L_CS_PWR_CTRL1, 1, 0, nullptr);
    IODelay(1000);
    b2l_aud_seq(b, addr, b2l_aud_pdn, 5);
    b2l_aud_poll(b, addr, B2L_CS_IRQ1_STATUS1, 1u << 23, 20, &v);
    b2l_aud_upd(b, addr, 0x02018, 0x31, 0, nullptr);
}
/* An error that may be the boost converter's own, with the converter on: it goes off. */
static const char *b2l_aud_boost_drop(struct b2l_aud_svc *s, uint32_t v, bool its)
{
    if (!its || !s->boost) return "";
    s->boost = false;
    /* round 171: stock starts it again on the spot. Here 30 s later, twice; a short of the converter's is the end of it at once */
    if ((v & 0x100u) || ++s->boost_falls >= 3) return " boost-off-until-reboot";
    s->boost_at = s->tick + 3000;
    return " boost-off-30s";
}
/* The top speaker's amplifier out, for 30 s (round 171; at the third time until the next boot); the bottom one is not touched. */
static void b2l_aud_top_off(struct b2l_aud_svc *s, const char *what, uint32_t v, bool boost)
{
    s->amps = s->amps & ~2u;   /* the writer gives slot 0 nothing from now on */
    s->top_on = !b2l_aud_bus_free(&s->bus);   /* not heard: it is still up (see b2l_aud_svc_step) */
    b2l_aud_upd(&s->bus, 0x41, B2L_CS_VOL, 0x7ffu << 3, 0x4cfu << 3, nullptr);
    IOSleep(20);   /* the ramp down; it was a wait with the processor kept busy */
    b2l_aud_amp_down1(s, 1);
    ++s->top_faults;
    s->top_at = s->top_faults < 3 ? s->tick + 3000 : 0;
    b2l_diag_record("B2L AUDIO: ios-top-off %s value=%08x | rcv@41 off %s, the bottom speaker alone%s\n", what, v,
        s->top_at ? "for 30 s" : "until reboot", b2l_aud_boost_drop(s, v, boost));
}
/* One amplifier up and playing: to PUP_DONE, then its volume with the soft ramp.  0 = playing, else the step
 * that failed. */
static unsigned b2l_aud_amp_up(struct b2l_aud_svc *s, unsigned a)
{
    const unsigned e = b2l_aud_amp_up1(s, a);
    if (e) return e;
    return b2l_aud_upd(&s->bus, (uint8_t)(0x40 + a), B2L_CS_VOL, (0x7ffu << 3) | 7u, (b2l_aud_vol_code(s) << 3) | 3u, nullptr) ? 6 : 0;
}
/* Whatever is up, or was being brought up, down. */
static void b2l_aud_amp_down(struct b2l_aud_svc *s)
{
    const bool top = s->top_on;
    b2l_aud_upd(&s->bus, 0x40, B2L_CS_VOL, 0x7ffu << 3, 0x4cfu << 3, nullptr);
    if (top) b2l_aud_upd(&s->bus, 0x41, B2L_CS_VOL, 0x7ffu << 3, 0x4cfu << 3, nullptr);
    IOSleep(20);   /* the ramp down */
    b2l_aud_amp_down1(s, 0);
    if (top) b2l_aud_amp_down1(s, 1);
    s->top_on = top && s->bus.stuck;
}
/* S10 port, round 156: `wires`: the bus did not carry it, and no amplifier said anything was wrong.  That is tried again
 * every thirty seconds for as long as something plays: three times and it was silence until the next boot. */
static void b2l_aud_fault(struct b2l_aud_svc *s, const char *what, uint32_t v, bool boost, bool wires)
{
    b2l_aud_bus_free(&s->bus);   /* or they would go on playing */
    b2l_aud_amp_down(s);
    s->amp_on = false;
    s->cool = s->tick + 3000;
    ++s->faults;
    if (!wires) ++s->hurt;
    s->dead = s->hurt >= 3;
    b2l_diag_record("B2L AUDIO: ios-fault %s value=%08x faults=%u | %s%s\n", what, v, s->faults,
        s->dead ? "speaker-off-until-reboot" : "speaker-off-30s", b2l_aud_boost_drop(s, v, boost));
}
/* S10 port, round 151: one step of giving the amplifiers their program: a piece, or the start once all of it is there,
 * or the turn of the other one.  Only while nothing plays. */
static bool b2l_aud_guard_pending(const struct b2l_aud_svc *s) { return s->guard.plan && s->guard.amp < 2; }
static void b2l_aud_guard_step(struct b2l_aud_svc *s)
{
    struct b2l_aud_guard *g = &s->guard;
    if (!b2l_aud_guard_pending(s) || s->bus.stuck) return;
    const unsigned a = g->amp;
    const uint8_t addr = (uint8_t)(0x40 + a);
    if (g->state[a] == B2L_GUARD_WAITS && (s->amps >> a & 1)) {
        struct b2l_amp_piece p = { 0, 0, 0, nullptr };
        uint32_t at = g->at;
        if (!g->bytes && !g->done) g->began = s->tick;
        while (b2l_amp_plan_next(g->plan, g->length, &at, &p) == 1 && !(p.who >> a & 1)) { g->at = at; p.data = nullptr; }
        if (p.data) {
            const uint32_t n = p.bytes - g->done < B2L_GUARD_PIECE ? p.bytes - g->done : B2L_GUARD_PIECE;
            const unsigned e = b2l_aud_block(&s->bus, addr, p.reg + g->done, p.data + g->done, n);
            if (e) {
                b2l_aud_bus_free(&s->bus);
                if (++g->tries >= 3) b2l_aud_guard_out(s, a, "loading", e, p.reg + g->done);
                return;
            }
            g->tries = 0; g->bytes += n; g->done += n;
            if (g->done == p.bytes) { g->at = at; g->done = 0; }
            return;
        }
        uint32_t id[2] = { 0, 0 }, state = 0;
        const unsigned e = b2l_aud_guard_start(&s->bus, a, id);
        if (e == 1 && ++g->tries < 3) { b2l_aud_bus_free(&s->bus); return; }   /* the bus: from the first register again */
        if (e) b2l_aud_guard_out(s, a, "starting", e, id[0]);
        else {
            g->state[a] = B2L_GUARD_READY;
            b2l_aud_read32(&s->bus, addr, B2L_CS_STATE, &state);
            b2l_diag_record("B2L AUDIO: guard: %s: program %x, algorithm %x, %u bytes in %u ms: started, its state is %u\n",
                b2l_aud_name[a], id[0], id[1], g->bytes, (s->tick - g->began) * 10, state);
        }
    }
    g->amp++; g->at = g->done = g->bytes = 0; g->tries = 0;
    if (g->amp == 2 && (g->state[0] == B2L_GUARD_READY || g->state[1] == B2L_GUARD_READY)) {
        IOSimpleLockLock(s->lock);
        s->gain = s->gain_to; s->soft = true;
        IOSimpleLockUnlock(s->lock);
        b2l_diag_record("B2L AUDIO: guard: the speakers' protection is on: bottom %s, top %s; the volume is in the samples from now on\n",
            g->state[0] == B2L_GUARD_READY ? "yes" : "no", g->state[1] == B2L_GUARD_READY ? "yes" : "no");
    }
    if (g->amp == 2) {   /* it is loaded once: the copy is not looked at again */
        b2l_aud_plan_free(g->plan, g->length);
        g->plan = nullptr;
    }
}
/* Once a second while an amplifier plays: the program still runs.  The first time, whether its heartbeat moves. */
static void b2l_aud_guard_look(struct b2l_aud_svc *s, unsigned a)
{
    struct b2l_aud_guard *g = &s->guard;
    const uint8_t addr = (uint8_t)(0x40 + a);
    uint32_t v = 0, w = 0;
    if (b2l_aud_read32(&s->bus, addr, B2L_CS_MBOX_STATE, &v)) return;   /* the bus: the look at the errors says so */
    if (v != 0) {
        b2l_aud_upd(&s->bus, addr, B2L_CS_VOL, 0x7ffu << 3, 0x4cfu << 3, nullptr);
        IOSleep(20);
        b2l_aud_guard_out(s, a, "running", 0, v);
        b2l_aud_upd(&s->bus, addr, B2L_CS_VOL, 0x7ffu << 3, b2l_aud_vol_code(s) << 3, nullptr);
        return;
    }
    if (!(g->said >> a & 1) && !b2l_aud_read32(&s->bus, addr, B2L_CS_BEAT, &v)) {
        uint32_t state = 0;
        IOSleep(5);
        if (!b2l_aud_read32(&s->bus, addr, B2L_CS_BEAT, &w) && !b2l_aud_read32(&s->bus, addr, B2L_CS_STATE, &state)) {
            g->said |= 1u << a;
            b2l_diag_record("B2L AUDIO: guard: %s plays through its program: state %u, heartbeat %x, 5 ms later %x\n", b2l_aud_name[a],
                state, v, w);
        }
    }
}
/* When a sound is over: what the program saw of the speaker since the last time (Samsung's "big data" words). */
static void b2l_aud_guard_report(struct b2l_aud_svc *s, unsigned a)
{
    uint32_t v[5] = { 0, 0, 0, 0, 0 };
    if (!b2l_aud_guarded(s, a)) return;
    for (unsigned i = 0; i < 5; ++i)
        if (b2l_aud_read32(&s->bus, (uint8_t)(0x40 + a), B2L_CS_REPORT + 4 * i, &v[i]) ||
            b2l_aud_write32(&s->bus, (uint8_t)(0x40 + a), B2L_CS_REPORT + 4 * i, 0)) return;
    if (s->guard.reports >= 60 && !v[2] && !v[3] && !v[4]) return;
    s->guard.reports++;
    b2l_diag_record("B2L AUDIO: guard: %s: coil at most %u.%u C (over its limit %u times), membrane at most %u.%03u (over %u times), muted %u times\n",
        b2l_aud_name[a], v[0] >> 14, ((v[0] & 0x3fffu) * 10) >> 14, v[2], v[1] >> 19, ((v[1] & 0x7ffffu) * 1000) >> 19, v[3], v[4]);
}
/* One step of the service thread, 10 ms after the last or `stride' times that (the host test calls it directly). */
static void b2l_aud_svc_step(struct b2l_aud_svc *s)
{
    IOSimpleLockLock(s->lock);
    const uint32_t t = s->tick += s->stride ? s->stride : 1, N = B2L_AUD_RING_FRAMES, r = b2l_aud_rpos(s->x);
    if (s->loud) { s->loud = false; if (!s->dead) s->sound_tick = t; }
    /* (round 171: the reader was started again and stands still: once more, then it is left on for good) */
    if (r >= N && s->nap == B2L_AUD_UP && s->napped && ++s->tries >= 5) {
        s->tries = 0; s->naps = false;
        b2l_aud_nap_end(s);
    } else if (r < N && s->nap == B2L_AUD_UP) s->tries = 0;
    if (r < N) {   /* zero what has been played */
        const uint32_t z = (r + N - B2L_AUD_LAG) % N;
        uint32_t d = (z + N - s->zpos) % N;
        if (s->wvalid && (s->wpos + N - r) % N <= s->wahead) {
            /* B1L-0279: the writer is ahead of the RDMA: a late step never zeroes its frames (r..wpos), which lie
             * just behind z once the writer is more than N - LAG - d ahead */
            const uint32_t free_ = (z + N - s->wpos) % N;
            if (d > free_) { s->zpos = s->wpos; d = free_; s->clean = 0; }
        }
        for (uint32_t i = 0; i < d; ++i) {
            int32_t *f = s->ring + 4 * ((s->zpos + i) % N);
            f[0] = f[1] = f[2] = f[3] = 0;
        }
        b2l_aud_ring_clean(s->ring, s->zpos, d);
        s->zpos = z; s->played += d;
        s->clean = s->clean < N ? s->clean + d : N;
        const uint32_t ahead = (s->wpos + N - r) % N;   /* grew without a write: the RDMA passed the writer (a gap) */
        if (ahead > s->wahead) s->wvalid = false; else s->wahead = ahead;
    }
    const bool sound = s->sound_tick && t - s->sound_tick < 300;
    const uint64_t in = s->in, lost = s->lost, resyncs = s->resyncs;
    IOSimpleLockUnlock(s->lock);

    /* what a fault could not say to the amplifiers because the wires were held: asked again every second */
    if (s->bus.stuck && !s->amp_on && (int32_t)(t - s->look) >= 0) {
        s->look = t + 100;
        if (b2l_aud_bus_free(&s->bus)) b2l_aud_amp_down(s);
    }
    if (s->dead) return;
    if (!s->amp_on && s->top_at && t >= s->top_at) { s->top_at = 0; s->amps = s->amps | 2u; }
    if (!s->amp_on && s->boost_at && t >= s->boost_at) { s->boost_at = 0; s->boost = true; }
    if (sound && !s->amp_on && t >= s->cool) {
        s->vol_seen = s->vol_gen;
        const unsigned e = b2l_aud_amp_up(s, 0);
        if (e) { b2l_aud_fault(s, "amp-up", e, e == 4 || e == 5, e != 4 && e != 5); return; }
        s->amp_on = true;
        b2l_diag_record("B2L AUDIO: ios-play amp=on amps=%u boost=%u vol=%03x below=%u muted=%u in=%llu lost=%llu resyncs=%llu rpos=%u\n",
            s->amps, s->boost, b2l_aud_vol_code(s), s->below, s->muted, (unsigned long long)in, (unsigned long long)lost,
            (unsigned long long)resyncs, r);
    } else if (!sound && s->amp_on) {
        b2l_aud_guard_report(s, 0);
        if (s->top_on) b2l_aud_guard_report(s, 1);
        b2l_aud_amp_down(s);
        s->amp_on = false;
        b2l_diag_record("B2L AUDIO: ios-stop amp=off in=%llu lost=%llu resyncs=%llu played=%llu peak=%08x top=%08x\n",
            (unsigned long long)in, (unsigned long long)lost, (unsigned long long)resyncs, (unsigned long long)s->played, s->peak,
            s->peak_top);
        s->peak = s->peak_top = 0;
    } else if (s->amp_on) {
        if ((s->amps & 2u) && !s->top_on) {   /* S10 port, round 130: the top speaker's amplifier, a step after the bottom one's */
            const unsigned e = b2l_aud_amp_up(s, 1);
            if (e) b2l_aud_top_off(s, "amp-up", e, e == 4 || e == 5);
            else { s->top_on = true; b2l_diag_record("B2L AUDIO: ios-play top=on (rcv@41) boost=%u vol=%03x\n", s->boost, b2l_aud_vol_code(s)); }
        }
        if (s->vol_seen != s->vol_gen) {
            s->vol_seen = s->vol_gen;
            b2l_aud_upd(&s->bus, 0x40, B2L_CS_VOL, 0x7ffu << 3, b2l_aud_vol_code(s) << 3, nullptr);
            if (s->top_on) b2l_aud_upd(&s->bus, 0x41, B2L_CS_VOL, 0x7ffu << 3, b2l_aud_vol_code(s) << 3, nullptr);
            b2l_diag_record("B2L AUDIO: ios-volume below=%u muted=%u vol=%03x\n", s->below, s->muted, b2l_aud_vol_code(s));
        }
        /* each amplifier that plays, every half a second (round 171; it was a tenth): they look after themselves, this only
         * starts them again, and it kept a processor awake through a piece of music */
        const bool look = (int32_t)(t - s->look) >= 0;
        if (look) s->look = t + 50;
        for (unsigned a = 0; look && a < 2 && s->amp_on; ++a) {
            uint32_t v = 0;
            if (a == 1 && !s->top_on) continue;
            const bool io = b2l_aud_read32(&s->bus, (uint8_t)(0x40 + a), B2L_CS_IRQ1_STATUS1, &v) != 0;
            const uint32_t err = io ? 0 : v & B2L_CS_ERR_BITS;
            if (!io && (v & B2L_CS_WARM)) {
                b2l_aud_write32(&s->bus, (uint8_t)(0x40 + a), B2L_CS_IRQ1_STATUS1, B2L_CS_WARM);
                if (++s->warm <= 5) b2l_diag_record("B2L AUDIO: %s says it is getting warm (%u so far): it plays on\n", b2l_aud_name[a], s->warm);
            }
            if (!io && !err) continue;
            if (a == 0) b2l_aud_fault(s, io ? "i2c" : "amp-error", err, (err & B2L_CS_ERR_BOOST) != 0, io);
            else b2l_aud_top_off(s, io ? "i2c" : "amp-error", err, (err & B2L_CS_ERR_BOOST) != 0);
        }
        const bool guards = (int32_t)(t - s->guard_at) >= 0;
        if (guards) s->guard_at = t + 100;
        for (unsigned a = 0; guards && a < 2 && s->amp_on; ++a)   /* S10 port, round 151 */
            if (b2l_aud_guarded(s, a) && (a == 0 || s->top_on)) b2l_aud_guard_look(s, a);
    } else if (!sound) b2l_aud_guard_step(s);
}
/* S10 port: nothing to do until the next write: the ring is silent all round, the amplifiers are down and no fault
 * cools.  The thread woke a hundred times a second, and zeroed what was zero, for as long as the phone was on, the
 * screen dark included.  Called with the lock held. */
static bool b2l_aud_idle(const struct b2l_aud_svc *s)
{
    return s->rest && s->clean >= B2L_AUD_RING_FRAMES && !s->wvalid && !s->amp_on && !s->bus.stuck && (s->dead || s->tick >= s->cool) &&
        !s->loud && !(s->sound_tick && s->tick - s->sound_tick < 300) && (s->dead || !b2l_aud_guard_pending(s));
}
/* Round 171: how long until the next step, in ms. A ring holds 170 and what is written lies 43 ahead: while music plays, with nothing
 * to bring up, four steps in one are enough, a hundred wakes of a processor a second less 75. */
static uint32_t b2l_aud_pause(const struct b2l_aud_svc *s)
{
    return s->nap != B2L_AUD_STOPPING && s->amp_on && (s->top_on || !(s->amps & 2u)) && s->vol_seen == s->vol_gen ? 40 : 10;
}
#ifndef B2L_AUDIO_HOST_TEST
static void b2l_aud_svc_thread(void *, wait_result_t)
{
    struct b2l_aud_svc *s = &b2l_aud_svc;
    uint64_t before = mach_absolute_time();
    for (;;) {
        IOSimpleLockLock(s->lock);
        const bool idle = b2l_aud_idle(s);
        s->asleep = idle;
        if (idle) {   /* a write wakes it; a look a second whatever happens, two a minute once the clock is off */
            uint64_t until;
            clock_interval_to_deadline(s->nap == B2L_AUD_NAP ? 30 : 1, NSEC_PER_SEC, &until);
            assert_wait_deadline((event_t)&s->asleep, THREAD_UNINT, until);
        }
        IOSimpleLockUnlock(s->lock);
        wait_result_t why = THREAD_AWAKENED;
        if (idle) why = thread_block(THREAD_CONTINUE_NULL);
        else IOSleep(b2l_aud_pause(s));
        if (s->fresh) { s->fresh = false; IOSleep(3); }   /* the amplifiers lock on to the bit clock, as at the start */
        if (idle && why == THREAD_TIMED_OUT && s->naps && s->nap == B2L_AUD_UP) {
            if (++s->quiet >= B2L_AUD_QUIET) b2l_aud_nap_step(s);
        } else if (!idle && s->nap != B2L_AUD_STOPPING) s->quiet = 0;
        while (s->nap == B2L_AUD_STOPPING) { IOSleep(2); b2l_aud_nap_step(s); }
        uint64_t ns = 0;
        const uint64_t now = mach_absolute_time();
        absolutetime_to_nanoseconds(now - before, &ns);
        s->stride = ns < 15 * NSEC_PER_MSEC ? 1 : (uint32_t)((ns + 5 * NSEC_PER_MSEC) / (10 * NSEC_PER_MSEC));
        before = now;
        b2l_aud_svc_step(s);
    }
}
#endif
/* S10 port, round 131: rcv@41 has its own trims (amp-otp ... result=ok). bot@40 never played without its own (A5's
 * beep and A6 both ask for them); round 130 gave the top speaker's amplifier the boost and Android's gain without
 * asking the same of it. They were there at every boot read so far; an amplifier without them plays nothing here.
 * Set before the service starts. */
static bool b2l_aud_top_trimmed;
/* S10 port, round 151: the bus faster, if both amplifiers say who they are at that speed three times over.  A look at one
 * amplifier's errors kept a processor busy for a millisecond and a half, ten times a second for each. */
static void b2l_aud_quicken(struct b2l_aud_bus *b)
{
    uint32_t id = 0;
    bool same = true;
    b->quick = true;
    for (unsigned i = 0; same && i < 6; ++i) same = !b2l_aud_read32(b, (uint8_t)(0x40 + (i & 1)), 0, &id) && id == B2L_AUD_CS35L40_ID;
    if (same) return;
    b->quick = false;
    b2l_aud_bus_free(b);
}
/* Hand the running path (ring silent, bot@40 in standby out of reset) to the service; false if it cannot start. */
#ifndef B2L_AUDIO_HOST_TEST
extern "C" void thread_set_thread_name(thread_t, const char *);
#endif
static bool b2l_aud_svc_start(const struct b2l_aud_bus *b, volatile uint8_t *x, int32_t *ring)
{
    struct b2l_aud_svc *s = &b2l_aud_svc;
    s->lock = IOSimpleLockAlloc();
    if (!s->lock) return false;
    uint32_t dsp = 1, max = 0, top = 1, boost = 1, rest = 1, nap = 1;   /* S10 port, round 130: Android's; they were 48 (24 at least), no top, no boost */
    PE_parse_boot_argn("b2l_audio_max", &max, sizeof(max));
    PE_parse_boot_argn("b2l_audio_top", &top, sizeof(top));
    PE_parse_boot_argn("b2l_audio_boost", &boost, sizeof(boost));
    PE_parse_boot_argn("b2l_audio_rest", &rest, sizeof(rest));
    PE_parse_boot_argn("b2l_audio_dsp", &dsp, sizeof(dsp));
    PE_parse_boot_argn("b2l_audio_nap", &nap, sizeof(nap));
    s->rest = rest != 0; s->naps = rest && nap;
    s->max_below = max > 816 ? 816 : max;
    s->amps = top && b2l_aud_top_trimmed ? 3u : 1u; s->boost = boost != 0;
    s->bus = *b; s->x = x; s->ring = ring; s->tick = 1;
    b2l_aud_quicken(&s->bus);
    s->gain = s->gain_to = b2l_aud_gain_of(s->below);
    if (dsp) s->guard.plan = b2l_aud_plan(&s->guard.length);
    for (unsigned a = 0; a < 2; ++a) s->guard.state[a] = s->guard.plan && (s->amps >> a & 1) ? B2L_GUARD_WAITS : B2L_GUARD_NONE;
    const uint32_t r = b2l_aud_rpos(x);
    s->zpos = r < B2L_AUD_RING_FRAMES ? r : 0;
#ifndef B2L_AUDIO_HOST_TEST
    thread_t th;
    if (kernel_thread_start(b2l_aud_svc_thread, nullptr, &th) != KERN_SUCCESS) return false;
    thread_set_thread_name(th, "b2l speakers");
    thread_deallocate(th);
#endif
    __atomic_store_n(&s->running, true, __ATOMIC_RELEASE);
    return true;
}

/* ---- A4: UAIF1 bit clock, amplifiers' GLOBAL_EN as a clock check, then all undone; A5 inside;
 * with keep (A6), a working path stays up for iOS instead of being undone ---- */
static bool b2l_audio_uaif1(struct b2l_aud_bus *b, const struct b2l_aud_abox *ab, volatile uint8_t *pmu, bool beep, bool keep)
{
    if (!ab->cmu || !ab->abox || !ab->pins || !ab->pll_hz) {
        b2l_diag_record("B2L AUDIO: uaif1 skipped (A2 not ready: cmu=%d abox=%d pins=%d pll_hz=%llu)\n",
            ab->cmu != nullptr, ab->abox != nullptr, ab->pins != nullptr, (unsigned long long)ab->pll_hz);
        return false;
    }
    volatile uint8_t *cmu = ab->cmu, *x = ab->abox, *pin = ab->pins;
    const uint32_t audif = b2l_aud_rd(cmu, B2L_AUD_A_DIV_AUDIF);
    const uint64_t f = ab->pll_hz / ((audif & 0x1ffu) + 1), n = (f + B2L_AUD_BCLK_HZ / 2) / B2L_AUD_BCLK_HZ;
    const uint64_t miss = f > n * B2L_AUD_BCLK_HZ ? f - n * B2L_AUD_BCLK_HZ : n * B2L_AUD_BCLK_HZ - f;
    if (n < 1 || n > 512 || miss * 1000 > f) {
        b2l_diag_record("B2L AUDIO: uaif1 skipped (div_audif=%08x audif=%llu Hz is not a multiple of 6.144 MHz)\n",
            audif, (unsigned long long)f);
        return false;
    }

    /* Start values of everything A4 writes; each is put back at the end. */
    const uint32_t pad = b2l_aud_rd(pmu, B2L_AUD_PMU_ABOX_PAD), div = b2l_aud_rd(cmu, B2L_AUD_A_DIV_UAIF1),
                   mux = b2l_aud_rd(cmu, B2L_AUD_A_MUX_UAIF1), gate = b2l_aud_rd(cmu, B2L_AUD_A_BCLK_UAIF1),
                   pcon = b2l_aud_rd(pin, 0x20), c0 = b2l_aud_rd(x, B2L_AUD_X_UAIF1_CTRL0),
                   c1 = b2l_aud_rd(x, B2L_AUD_X_UAIF1_CTRL1), qd = b2l_aud_rd(x, B2L_AUD_X_QCH_DISABLE);

    if (!(pad & 0x800u)) b2l_aud_wr(pmu, B2L_AUD_PMU_ABOX_PAD, pad | 0x800u);
    b2l_aud_wr(cmu, B2L_AUD_A_DIV_UAIF1, (div & ~0x1ffu) | (uint32_t)(n - 1));
    for (unsigned i = 0; i < 100 && (b2l_aud_rd(cmu, B2L_AUD_A_DIV_UAIF1) & (1u << 16)); ++i) IODelay(1);  /* DIV busy */
    b2l_aud_wr(cmu, B2L_AUD_A_MUX_UAIF1, mux & ~1u);
    if (!b2l_aud_gate_open(gate)) b2l_aud_wr(cmu, B2L_AUD_A_BCLK_UAIF1, gate | (1u << 21));
    b2l_aud_wr(pin, 0x20, (pcon & ~0xffffu) | 0x2222u);
    b2l_aud_wr(x, B2L_AUD_X_UAIF1_CTRL1, (c1 & 0xe0000000u) | B2L_AUD_UAIF1_CTRL1);
    b2l_aud_wr(x, B2L_AUD_X_UAIF1_CTRL0, c0 | 0x4u);              /* master */
    b2l_aud_wr(x, B2L_AUD_X_QCH_DISABLE, qd | (1u << 3));         /* BCLK_UAIF1 always on */
    b2l_aud_wr(x, B2L_AUD_X_UAIF1_CTRL0, c0 | 0x5u);              /* + SPK_ENABLE (no data source: zeros) */
    IODelay(2000);
    b2l_diag_record("B2L AUDIO: uaif1-on pad=%08x>%08x div_audif=%08x div_uaif1=%08x>%08x mux=%08x>%08x gate=%08x>%08x gpb1_con=%08x>%08x ctrl1=%08x>%08x ctrl0=%08x>%08x qch_disable=%08x>%08x status=%08x bclk=%llu\n",
        pad, b2l_aud_rd(pmu, B2L_AUD_PMU_ABOX_PAD), audif, div, b2l_aud_rd(cmu, B2L_AUD_A_DIV_UAIF1),
        mux, b2l_aud_rd(cmu, B2L_AUD_A_MUX_UAIF1), gate, b2l_aud_rd(cmu, B2L_AUD_A_BCLK_UAIF1),
        pcon, b2l_aud_rd(pin, 0x20), c1, b2l_aud_rd(x, B2L_AUD_X_UAIF1_CTRL1), c0, b2l_aud_rd(x, B2L_AUD_X_UAIF1_CTRL0),
        qd, b2l_aud_rd(x, B2L_AUD_X_QCH_DISABLE), b2l_aud_rd(x, B2L_AUD_X_UAIF1_STATUS), (unsigned long long)(f / n));

    /* A5: the RDMA feeds UAIF1 before any amplifier output stage exists. */
    struct b2l_aud_path path = {};
    bool play = beep && b2l_aud_path_on(x, &path, !keep);   /* level 7: a silent ring, no boot beep (B1L-0245) */

    /* cs35l41_main_amp_event POST_PMU / POST_PMD; the output stage (PWR_CTRL2 AMP_EN) only on bot for A5. */
    uint32_t s0[2][4] = { { 0 } }, s1[2][4] = { { 0 } }, v = 0;
    unsigned pup[2] = { 999, 999 }, pdn[2] = { 999, 999 }, io[2] = { 0, 0 };
    if (play) {
        struct b2l_aud_txt t = { {0}, 0 };
        b2l_aud_ts(&t, "B2L AUDIO: beep-amp bot@40");
        /* DAPM order for "AMP SPK": PCM source ASP, CLASS H, unmuted output, Main AMP (AMP_EN, boost off). */
        const uint32_t dapm[4][3] = { { 0x04c00, 0x7f, 0x08 }, { 0x0201c, 0x10, 0x10 }, { 0x02024, 0x10, 0 }, { 0x02018, 0x31, 0x01 } };
        unsigned r = 0;
        for (unsigned i = 0; !r && i < 4; ++i) r =b2l_aud_upd(b, 0x40, dapm[i][0], dapm[i][1], dapm[i][2], &t);
        b2l_aud_ts(&t, r ? " | FAILED\n" : " | ready\n");
        b2l_diag_record("%s", t.s);
        if (r & 2) io[0] = 2;
        play = !r;
    }
    for (unsigned a = 0; a < 2; ++a) {
        const uint8_t addr = (uint8_t)(0x40 + a);
        for (unsigned i = 0; !io[a] && i < 4; ++i) if (b2l_aud_read32(b, addr, B2L_CS_IRQ1_STATUS1 + 4 * i, &s0[a][i])) io[a] = 1;
        if (!io[a] && (!b2l_aud_seq(b, addr, b2l_aud_pup, 5) || b2l_aud_upd(b, addr, B2L_CS_PWR_CTRL1, 1, 1, nullptr))) io[a] = 2;
    }
    for (unsigned a = 0; a < 2; ++a)
        if (!io[a]) pup[a] = b2l_aud_poll(b, (uint8_t)(0x40 + a), B2L_CS_IRQ1_STATUS1, 1u << 24, 100, &v);
    for (unsigned a = 0; a < 2; ++a)
        for (unsigned i = 0; !io[a] && i < 4; ++i)
            if (b2l_aud_read32(b, (uint8_t)(0x40 + a), B2L_CS_IRQ1_STATUS1 + 4 * i, &s1[a][i])) io[a] = 3;

    /* A5 tone: -10 dB with the soft ramp, error bits every 100 ms, then mute and wait for the ramp. */
    unsigned played_ms = 0, vol_up = 0, vol_down = 9;
    uint32_t perr = 0, st_end = 0;
    const bool bot_up = play && !io[0] && pup[0] <= 100 && !(s1[0][0] & B2L_CS_ERR_BITS);
    if (bot_up && !keep) {
        vol_up = b2l_aud_upd(b, 0x40, B2L_CS_VOL, (0x7ffu << 3) | 7u, (B2L_CS_VOL_BEEP << 3) | 3u, nullptr) == 0;
        while (vol_up && played_ms < 700) {
            IODelay(100000);
            if (b2l_aud_read32(b, 0x40, B2L_CS_IRQ1_STATUS1, &v)) { perr = 0xffffffffu; break; }
            if ((perr = v & B2L_CS_ERR_BITS)) break;
            played_ms += 100;
        }
        st_end = b2l_aud_rd(x, B2L_AUD_X_RDMA0 + 0x30);
        vol_down = b2l_aud_upd(b, 0x40, B2L_CS_VOL, 0x7ffu << 3, 0x4cfu << 3, nullptr);
        IODelay(60000);
    }
    for (unsigned a = 0; a < 2; ++a) {   /* power down whatever was attempted */
        const uint8_t addr = (uint8_t)(0x40 + a);
        if (io[a] == 1) continue;
        if (b2l_aud_upd(b, addr, B2L_CS_PWR_CTRL1, 1, 0, nullptr) == 2) { io[a] = 4; continue; }
        IODelay(1000);
        if (!b2l_aud_seq(b, addr, b2l_aud_pdn, 5)) { io[a] = 5; continue; }
        pdn[a] = b2l_aud_poll(b, addr, B2L_CS_IRQ1_STATUS1, 1u << 23, 100, &v);
    }
    /* A6: keep everything up for iOS only if the RDMA moved, bot@40 powered up with its output stage and without
     * error, and both amplifiers powered down again. */
    bool kept = false;
    if (path.mem) {
        /* Output stage off (the amplifiers go back into reset with the pins, or stay in standby for iOS). */
        const unsigned amp_off = beep ? b2l_aud_upd(b, 0x40, 0x02018, 0x01, 0, nullptr) : 0;
        if (keep && bot_up && !amp_off && !io[0] && !io[1] && pdn[0] <= 100 && pdn[1] <= 100) {
            for (unsigned i = 0; i < 4 * B2L_AUD_RING_FRAMES; ++i) path.va[i] = 0;   /* the ring falls silent */
            b2l_aud_dma_clean(path.va, B2L_AUD_RING_BYTES);
            kept = b2l_aud_svc_start(b, x, path.va);
        }
        bool abox_back = true, freed = false;
        if (!kept) freed = b2l_aud_path_off(x, &path, &abox_back);
        b2l_diag_record("B2L AUDIO: beep tone=%d played=%d ms=%u vol_up=%u vol_down=%u err=%08x rdma_status_end=%08x amp_en_off=%d | %s rdma-idle-ring-freed=%d abox-path-restored=%d\n",
            !keep, played_ms >= 700, played_ms, vol_up, vol_down, perr, st_end, amp_off == 0,
            kept ? "kept-for-ios" : "undone", freed, kept ? 0 : abox_back);
    }
    if (kept) {
        b2l_diag_record("B2L AUDIO: ios-ready /dev/hakios-audio -> rdma0 ring_pa=%08x (%u frames) uaif1 6.144 MHz, bot@40 standby, max=-%u/8 dB, rpos=%u\n",
            (uint32_t)path.pa, B2L_AUD_RING_FRAMES, b2l_aud_svc.max_below, b2l_aud_rpos(x));
        b2l_diag_record("B2L AUDIO: ios-speakers bottom (bot@40, slot 1)%s, boost %s, PCM gain %u.5 dB at most\n",
            (b2l_aud_svc.amps & 2u) ? " and top (rcv@41, slot 0)" : b2l_aud_top_trimmed ? " alone (b2l_audio_top=0)" :
            " alone (rcv@41 has not its trims)", b2l_aud_svc.boost ? "on" : "off",
            B2L_AUD_GAIN);
    }

    /* Undo A4 in reverse (not when kept for iOS); the PMU pad stays released (abox.c never puts it back either). */
    if (!kept) {
        b2l_aud_wr(x, B2L_AUD_X_UAIF1_CTRL0, c0);
        b2l_aud_wr(x, B2L_AUD_X_QCH_DISABLE, qd);
        b2l_aud_wr(x, B2L_AUD_X_UAIF1_CTRL1, c1);
        b2l_aud_wr(pin, 0x20, pcon);
        b2l_aud_wr(cmu, B2L_AUD_A_BCLK_UAIF1, gate);
        b2l_aud_wr(cmu, B2L_AUD_A_MUX_UAIF1, mux);
        b2l_aud_wr(cmu, B2L_AUD_A_DIV_UAIF1, div);
    }
    const bool undone = !kept && b2l_aud_rd(x, B2L_AUD_X_UAIF1_CTRL0) == c0 && b2l_aud_rd(x, B2L_AUD_X_QCH_DISABLE) == qd &&
        b2l_aud_rd(x, B2L_AUD_X_UAIF1_CTRL1) == c1 && b2l_aud_rd(pin, 0x20) == pcon &&
        ((b2l_aud_rd(cmu, B2L_AUD_A_DIV_UAIF1) ^ div) & 0x1ffu) == 0 && ((b2l_aud_rd(cmu, B2L_AUD_A_MUX_UAIF1) ^ mux) & 1u) == 0;

    bool ok = true;
    for (unsigned a = 0; a < 2; ++a) {
        const bool up = !io[a] && pup[a] <= 100, err = (s1[a][0] & B2L_CS_ERR_BITS) != 0;
        ok = ok && up && !err && pdn[a] <= 100;
        b2l_diag_record("B2L AUDIO: amp-power %s io=%u pup_done=%d(%ums) pdn_done=%d(%ums) irq1 before=%08x/%08x/%08x/%08x after=%08x/%08x/%08x/%08x err=%08x\n",
            b2l_aud_name[a], io[a], up, pup[a], pdn[a] <= 100, pdn[a], s0[a][0], s0[a][1], s0[a][2], s0[a][3],
            s1[a][0], s1[a][1], s1[a][2], s1[a][3], s1[a][0] & B2L_CS_ERR_BITS);
    }
    b2l_diag_record("B2L AUDIO: uaif1-verdict %s | abox-cmu-pins-undone=%d kept-for-ios=%d\n",
        ok ? "amps-clocked-by-uaif1" : "amps-not-clocked", undone, kept);
    return kept;
}

/* ---- A1 (+ A3, A4 while the amplifiers are out of reset) ---- */
#define B2L_AUD_M0 ((0xfu << (B2L_AUD_SCL * 4)) | (0xfu << (B2L_AUD_SDA * 4)))
#define B2L_AUD_D0 ((1u << B2L_AUD_SCL) | (1u << B2L_AUD_SDA))
#define B2L_AUD_M1 ((0xfu << (B2L_AUD_RST_BOT * 4)) | (0xfu << (B2L_AUD_RST_RCV * 4)))
#define B2L_AUD_D1 ((1u << B2L_AUD_RST_BOT) | (1u << B2L_AUD_RST_RCV))
static void b2l_audio_amps(volatile uint8_t *p1, uint32_t level, const struct b2l_aud_abox *ab, volatile uint8_t *pmu)
{
    const uint32_t con0 = b2l_aud_rd(p1, B2L_AUD_GPH0), dat0 = b2l_aud_rd(p1, B2L_AUD_GPH0 + 4);
    const uint32_t con1 = b2l_aud_rd(p1, B2L_AUD_GPH1), dat1 = b2l_aud_rd(p1, B2L_AUD_GPH1 + 4);
    struct b2l_aud_bus bus = { p1, false, false };
    uint32_t id[2] = { 0, 0 }, rev[2] = { 0, 0 };
    unsigned eid[2] = { 9, 9 }, erev[2] = { 9, 9 };   /* 9 = not tried */

    /* Both lines released, data latches 0: from here a line is only ever input or output-low. */
    b2l_aud_pin_mode(p1, B2L_AUD_GPH0, B2L_AUD_SCL, 0);
    b2l_aud_pin_mode(p1, B2L_AUD_GPH0, B2L_AUD_SDA, 0);
    /* One write for both latches: DAT reads back the level of input pins, so a second
     * read-modify-write would put the first line's pulled-up 1 back into its latch.
     * gph0's DAT is not written again until the restore below. */
    b2l_aud_bits(p1, B2L_AUD_GPH0 + 4, B2L_AUD_D0, 0);
    IODelay(20);
    const unsigned idle_scl = b2l_aud_pin_get(p1, B2L_AUD_SCL), idle_sda = b2l_aud_pin_get(p1, B2L_AUD_SDA);

    if (idle_scl && idle_sda) {
        /* cs35l41-core.c: reset low 1 ms, high, 2 ms. */
        b2l_aud_pin_dat(p1, B2L_AUD_GPH1, B2L_AUD_RST_BOT, 0);
        b2l_aud_pin_dat(p1, B2L_AUD_GPH1, B2L_AUD_RST_RCV, 0);
        b2l_aud_pin_mode(p1, B2L_AUD_GPH1, B2L_AUD_RST_BOT, 1);
        b2l_aud_pin_mode(p1, B2L_AUD_GPH1, B2L_AUD_RST_RCV, 1);
        IODelay(1100);
        b2l_aud_pin_dat(p1, B2L_AUD_GPH1, B2L_AUD_RST_BOT, 1);
        b2l_aud_pin_dat(p1, B2L_AUD_GPH1, B2L_AUD_RST_RCV, 1);
        IODelay(2100);
        for (unsigned a = 0; a < 2 && !bus.stuck; ++a) {
            eid[a] = b2l_aud_read32(&bus, (uint8_t)(0x40 + a), 0x0, &id[a]);
            if (!eid[a]) erev[a] = b2l_aud_read32(&bus, (uint8_t)(0x40 + a), 0x4, &rev[a]);
        }
    }
    const bool both = !eid[0] && !eid[1] && !erev[0] && !erev[1] && id[0] == B2L_AUD_CS35L40_ID && id[1] == B2L_AUD_CS35L40_ID;
    b2l_diag_record("B2L AUDIO: amp-id idle scl=%u sda=%u | bot@40 err=%u id=%08x rev=%08x err=%u | rcv@41 err=%u id=%08x rev=%08x err=%u | %s\n",
        idle_scl, idle_sda, eid[0], id[0], rev[0], erev[0], eid[1], id[1], rev[1], erev[1],
        both ? "both-cs35l40" : !(idle_scl && idle_sda) ? "bus-not-idle" : bus.stuck ? "scl-stuck" : "no-answer");

    bool kept = false;
    if (level >= 4 && both) {
        bool otp[2] = { false, false };
        const bool r0 = b2l_audio_amp_prep(&bus, 0, rev[0], &otp[0]);
        const bool r1 = b2l_audio_amp_prep(&bus, 1, rev[1], &otp[1]);
        b2l_aud_top_trimmed = otp[1];   /* S10 port, round 131: the top speaker's amplifier plays only with its trims */
        if (level >= 5) {
            if (level >= 6 && !otp[0]) b2l_diag_record("B2L AUDIO: beep skipped (amp-otp bot@40 not ok)\n");
            if (r0 && r1) kept = b2l_audio_uaif1(&bus, ab, pmu, level >= 6 && otp[0], level >= 7);
            else b2l_diag_record("B2L AUDIO: uaif1 skipped (amp-prep not ready: bot=%d rcv=%d)\n", r0, r1);
        }
    } else if (level >= 4) b2l_diag_record("B2L AUDIO: amp-prep skipped (amp-id did not find both CS35L40)\n");

    if (kept) {   /* A6: the amplifiers stay out of reset and the bus pins stay with b2l_aud_svc */
        b2l_diag_record("B2L AUDIO: amps-kept bot@40 standby, rcv@41 standby, bus pins with the iOS service\n");
        return;
    }
    /* Back to the start state: resets first (the amplifiers return to reset), then the bus pins. */
    b2l_aud_wr(p1, B2L_AUD_GPH1 + 4, (b2l_aud_rd(p1, B2L_AUD_GPH1 + 4) & ~B2L_AUD_D1) | (dat1 & B2L_AUD_D1));
    b2l_aud_wr(p1, B2L_AUD_GPH1, (b2l_aud_rd(p1, B2L_AUD_GPH1) & ~B2L_AUD_M1) | (con1 & B2L_AUD_M1));
    b2l_aud_bits(p1, B2L_AUD_GPH0, B2L_AUD_M0, con0 & B2L_AUD_M0);
    b2l_aud_bits(p1, B2L_AUD_GPH0 + 4, B2L_AUD_D0, dat0 & B2L_AUD_D0);
    const bool restored = ((b2l_aud_rd(p1, B2L_AUD_GPH0) ^ con0) & B2L_AUD_M0) == 0 && ((b2l_aud_rd(p1, B2L_AUD_GPH1) ^ con1) & B2L_AUD_M1) == 0;
    b2l_diag_record("B2L AUDIO: amps-off pins-restored=%d (resets and bus pins back to the start state)\n", restored);
}

/* ---- A2: ABOX side, read only ---- */
static void b2l_audio_abox(struct b2l_aud_abox *ab)
{
    volatile uint8_t *cmu = (volatile uint8_t *)ml_io_map(B2L_AUD_CMU_AUD_PA, 0x4000);
    if (!cmu) { b2l_diag_record("B2L AUDIO: CMU_AUD map failed\n"); return; }
    const uint32_t aclk = b2l_aud_rd(cmu, B2L_AUD_A_ABOX_ACLK), q_aclk = b2l_aud_rd(cmu, B2L_AUD_A_QCH_ACLK);
    const uint32_t gpio = b2l_aud_rd(cmu, B2L_AUD_A_GPIO_PCLK), q_gpio = b2l_aud_rd(cmu, B2L_AUD_A_QCH_GPIO);
    const uint32_t bclk1 = b2l_aud_rd(cmu, B2L_AUD_A_BCLK_UAIF1), q_bclk1 = b2l_aud_rd(cmu, B2L_AUD_A_QCH_BCLK1);
    const uint32_t pll0 = b2l_aud_rd(cmu, B2L_AUD_A_PLL_AUD0), pll3 = b2l_aud_rd(cmu, B2L_AUD_A_PLL_AUD0_K);
    /* 0831x: Fout = 26 MHz * (M + K / 65536) / (P << S) */
    const uint64_t m = (pll0 >> 16) & 0x3ffu, p = (pll0 >> 8) & 0x3fu, s = pll0 & 7u;
    const bool pll_ok = (pll0 >> 31) & (pll0 >> 29) & 1u;
    const uint64_t hz = (pll_ok && p) ? ((26000000ull * (uint64_t)((int64_t)(m << 16) + (int16_t)(pll3 & 0xffffu))) / (p << s)) >> 16 : 0;
    b2l_diag_record("B2L AUDIO: cmu_aud pll_aud0=%08x k=%08x (%llu Hz) mux_cpu_user=%08x div_audif=%08x div_bus=%08x div_uaif1=%08x mux_uaif1=%08x aclk=%08x qch_aclk=%08x bclk_uaif1=%08x qch_bclk1=%08x gpio_pclk=%08x qch_gpio=%08x sysreg_pclk=%08x\n",
        pll0, pll3, (unsigned long long)hz, b2l_aud_rd(cmu, B2L_AUD_A_MUX_CPU_USER), b2l_aud_rd(cmu, B2L_AUD_A_DIV_AUDIF),
        b2l_aud_rd(cmu, B2L_AUD_A_DIV_BUS), b2l_aud_rd(cmu, B2L_AUD_A_DIV_UAIF1), b2l_aud_rd(cmu, B2L_AUD_A_MUX_UAIF1),
        aclk, q_aclk, bclk1, q_bclk1, gpio, q_gpio, b2l_aud_rd(cmu, B2L_AUD_A_SYSREG_PCLK));
    ab->cmu = cmu; ab->pll_hz = hz;

    /* The ABOX bus clock divides PLL_AUD0: no SFR read unless the PLL is on and locked. */
    const bool abox_ok = pll_ok && b2l_aud_gate_open(aclk) && b2l_aud_qch_open(q_aclk);
    if (abox_ok) {
        volatile uint8_t *a = (volatile uint8_t *)ml_io_map(B2L_AUD_ABOX_SFR_PA, 0x2000);
        if (!a) { b2l_diag_record("B2L AUDIO: ABOX map failed\n"); return; }
        ab->abox = a;
        b2l_diag_record("B2L AUDIO: abox ip=%08x version=%08x syspower=%08x/%08x config0=%08x dyn_clk_off=%08x/%08x qch_disable=%08x route=%08x/%08x/%08x spus=%08x/%08x\n",
            b2l_aud_rd(a, 0x00), b2l_aud_rd(a, 0x04), b2l_aud_rd(a, 0x10), b2l_aud_rd(a, 0x14), b2l_aud_rd(a, 0x20),
            b2l_aud_rd(a, 0x30), b2l_aud_rd(a, 0x34), b2l_aud_rd(a, 0x38),
            b2l_aud_rd(a, 0x40), b2l_aud_rd(a, 0x44), b2l_aud_rd(a, 0x48), b2l_aud_rd(a, 0x200), b2l_aud_rd(a, 0x204));
        b2l_diag_record("B2L AUDIO: abox uaif0=%08x/%08x/%08x uaif1=%08x/%08x/%08x uaif2=%08x/%08x/%08x uaif3=%08x/%08x/%08x rdma0=%08x/%08x/%08x\n",
            b2l_aud_rd(a, 0x500), b2l_aud_rd(a, 0x504), b2l_aud_rd(a, 0x50c),
            b2l_aud_rd(a, 0x510), b2l_aud_rd(a, 0x514), b2l_aud_rd(a, 0x51c),
            b2l_aud_rd(a, 0x520), b2l_aud_rd(a, 0x524), b2l_aud_rd(a, 0x52c),
            b2l_aud_rd(a, 0x530), b2l_aud_rd(a, 0x534), b2l_aud_rd(a, 0x53c),
            b2l_aud_rd(a, 0x1000), b2l_aud_rd(a, 0x1004), b2l_aud_rd(a, 0x1030));
    }
    const bool pins_ok = b2l_aud_gate_open(gpio) && b2l_aud_qch_open(q_gpio);
    uint32_t con = 0, dat = 0;
    if (pins_ok) {
        volatile uint8_t *p = (volatile uint8_t *)ml_io_map(B2L_AUD_AUD_PIN_PA, 0x1000);
        if (!p) { b2l_diag_record("B2L AUDIO: AUD pinctrl map failed\n"); return; }
        ab->pins = p;
        uint32_t c, d;
        b2l_aud_bank(p, 0x00, "gpb0(mclk=0)", &c, &d);
        b2l_aud_bank(p, 0x20, "gpb1(uaif1 0..3)", &con, &dat);
        b2l_aud_bank(p, 0x40, "gpb2", &c, &d);
    }
    b2l_diag_record("B2L AUDIO: abox-verdict pll_aud0=%s abox_regs=%d aud_pins=%d uaif1_pins_fn=%u%u%u%u bclk_uaif1=%s\n",
        pll_ok ? "locked" : "off-or-unlocked", abox_ok, pins_ok,
        b2l_aud_pin_fn(con, 0), b2l_aud_pin_fn(con, 1), b2l_aud_pin_fn(con, 2), b2l_aud_pin_fn(con, 3),
        (b2l_aud_gate_open(bclk1) && b2l_aud_qch_open(q_bclk1)) ? "open" : "gated");
}

// shortcut: ml_io_map pages are never unmapped (a few pages of VA, as b2l_gpu_probe); free them if this ever runs more than once.
static void b2l_audio_probe(void)
{
    uint32_t level = 7;   /* A6 for iOS, silent; 6 = the audible boot beep (off since B1L-0245), 5 = no path */
    PE_parse_boot_argn("b2l_audio", &level, sizeof(level));
    if (!level) { b2l_diag_record("B2L AUDIO: off (b2l_audio=0)\n"); return; }

    volatile uint8_t *pmu = (volatile uint8_t *)ml_io_map(B2L_AUD_PMU_PA, 0x3000);
    volatile uint8_t *top = (volatile uint8_t *)ml_io_map(B2L_AUD_CMU_TOP_PA, 0x3000);
    volatile uint8_t *p0 = (volatile uint8_t *)ml_io_map(B2L_AUD_PERIC0_PIN_PA, 0x1000);
    volatile uint8_t *alive = (volatile uint8_t *)ml_io_map(B2L_AUD_ALIVE_PIN_PA, 0x1000);
    if (!pmu || !top || !p0 || !alive) { b2l_diag_record("B2L AUDIO: map failed\n"); return; }

    uint32_t pd_cfg = b2l_aud_rd(pmu, B2L_AUD_PMU_PD_AUD), pd_st = b2l_aud_rd(pmu, B2L_AUD_PMU_PD_AUD + 4);
    b2l_diag_record("B2L AUDIO: pd-aud conf=%08x status=%08x (%s) core0=%08x/%08x core1=%08x/%08x\n",
        pd_cfg, pd_st, (pd_st & 1) ? "on" : "off",
        b2l_aud_rd(pmu, B2L_AUD_PMU_CORE0), b2l_aud_rd(pmu, B2L_AUD_PMU_CORE0 + 4),
        b2l_aud_rd(pmu, B2L_AUD_PMU_CORE1), b2l_aud_rd(pmu, B2L_AUD_PMU_CORE1 + 4));

    uint32_t t_aud = b2l_aud_rd(top, B2L_AUD_TOP_AUD_CPU), t_bus = b2l_aud_rd(top, B2L_AUD_TOP_PERIC1_BUS),
             t_ip = b2l_aud_rd(top, B2L_AUD_TOP_PERIC1_IP);
    b2l_diag_record("B2L AUDIO: cmu_top aud_cpu=%08x peric1_bus=%08x peric1_ip=%08x\n", t_aud, t_bus, t_ip);

    uint32_t con, dat, codec_con, codec_dat;
    b2l_aud_bank(p0, B2L_AUD_GPG1, "gpg1(codec reset=0)", &codec_con, &codec_dat);
    b2l_aud_bank(alive, B2L_AUD_GPA2, "gpa2(codec irq)", &con, &dat);

    const char *amp = "peric1-bus-gated";
    uint32_t rst_con = 0, rst_dat = 0, scl_fn = 0, sda_fn = 0;
    bool i2c_read = false;
    volatile uint8_t *pins = nullptr;
    if (b2l_aud_gate_open(t_bus)) {
        volatile uint8_t *cmu = (volatile uint8_t *)ml_io_map(B2L_AUD_CMU_PERIC1_PA, 0x4000);
        if (!cmu) { b2l_diag_record("B2L AUDIO: CMU_PERIC1 map failed\n"); return; }
        uint32_t g_gpio = b2l_aud_rd(cmu, B2L_AUD_P1_GPIO_PCLK), q_gpio = b2l_aud_rd(cmu, B2L_AUD_P1_GPIO_QCH);
        uint32_t g_ip = b2l_aud_rd(cmu, B2L_AUD_P1_I2C_IPCLK), g_pc = b2l_aud_rd(cmu, B2L_AUD_P1_I2C_PCLK),
                 q_i2c = b2l_aud_rd(cmu, B2L_AUD_P1_I2C_QCH);
        b2l_diag_record("B2L AUDIO: cmu_peric1 gpio_pclk=%08x gpio_qch=%08x usi17_i2c ipclk=%08x pclk=%08x qch=%08x mux=%08x div=%08x\n",
            g_gpio, q_gpio, g_ip, g_pc, q_i2c, b2l_aud_rd(cmu, B2L_AUD_P1_MUX_I2C), b2l_aud_rd(cmu, B2L_AUD_P1_DIV_I2C));

        amp = "peric1-gpio-gated";
        if (b2l_aud_gate_open(g_gpio) && b2l_aud_qch_open(q_gpio)) {
            volatile uint8_t *p1 = (volatile uint8_t *)ml_io_map(B2L_AUD_PERIC1_PIN_PA, 0x1000);
            if (!p1) { b2l_diag_record("B2L AUDIO: PERIC1 pinctrl map failed\n"); return; }
            pins = p1;
            b2l_aud_bank(p1, B2L_AUD_GPH0, "gph0(amp scl=6 sda=7)", &con, &dat);
            scl_fn = b2l_aud_pin_fn(con, B2L_AUD_SCL); sda_fn = b2l_aud_pin_fn(con, B2L_AUD_SDA);
            b2l_aud_bank(p1, B2L_AUD_GPH1, "gph1(amp reset bot=1 rcv=2)", &rst_con, &rst_dat);
            amp = "i2c-gated";
            if (b2l_aud_gate_open(g_ip) && b2l_aud_gate_open(g_pc) && b2l_aud_qch_open(q_i2c)) {
                volatile uint8_t *i2c = (volatile uint8_t *)ml_io_map(B2L_AUD_AMP_I2C_PA, 0x1000);
                if (!i2c) { b2l_diag_record("B2L AUDIO: hsi2c map failed\n"); return; }
                uint32_t fs1 = b2l_aud_rd(i2c, 0x60), fs2 = b2l_aud_rd(i2c, 0x64);
                b2l_diag_record("B2L AUDIO: hsi2c@109a0000 ctl=%08x conf=%08x trans=%08x fs1=%08x fs2=%08x fs3=%08x usi_con=%08x usi_opt=%08x\n",
                    b2l_aud_rd(i2c, 0x00), b2l_aud_rd(i2c, 0x40), b2l_aud_rd(i2c, 0x50), fs1, fs2,
                    b2l_aud_rd(i2c, 0x68), b2l_aud_rd(i2c, 0xc4), b2l_aud_rd(i2c, 0xc8));
                i2c_read = true;
                amp = (fs1 && fs2) ? "i2c-timed" : "i2c-untimed";
            }
        }
    }
    /* Function 0 = input, 1 = output, 3 = I2C on gph0-6/7. */
    b2l_diag_record("B2L AUDIO: verdict pd-aud=%s amp-bus=%s scl_fn=%u sda_fn=%u amp_reset bot=fn%u/%u rcv=fn%u/%u codec_reset=fn%u/%u i2c_regs=%d\n",
        (pd_st & 1) ? "on" : "off", amp, scl_fn, sda_fn,
        b2l_aud_pin_fn(rst_con, 1), (rst_dat >> 1) & 1, b2l_aud_pin_fn(rst_con, 2), (rst_dat >> 2) & 1,
        b2l_aud_pin_fn(codec_con, 0), codec_dat & 1, i2c_read);

    /* A2 (read only) first, so A4 knows the ABOX state while the amplifiers are out of reset. */
    struct b2l_aud_abox ab = { nullptr, nullptr, nullptr, 0 };
    if (level >= 3) {
        /* CMU_AUD and everything behind it only with pd-aud on and the AUD clock from CMU_CMU not forced off. */
        if ((pd_st & 1) && b2l_aud_gate_open(t_aud)) b2l_audio_abox(&ab);
        else b2l_diag_record("B2L AUDIO: abox skipped (pd-aud off or aud_cpu gated)\n");
    }

    if (level < 2) return;
    /* A1 only from the state 0210 measured: both bus pins and both resets plain inputs. */
    if (!pins || scl_fn || sda_fn || b2l_aud_pin_fn(rst_con, B2L_AUD_RST_BOT) || b2l_aud_pin_fn(rst_con, B2L_AUD_RST_RCV))
        b2l_diag_record("B2L AUDIO: amp-id skipped (pins not in the 0210 start state)\n");
    else
        b2l_audio_amps(pins, level, &ab, pmu);
}

#endif /* B2L_AUDIO_H */
