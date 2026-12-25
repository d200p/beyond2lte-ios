#!/usr/bin/env python3
"""Round 144: the microphones, B2LMic.h as it is, on a made-up phone.

The codec sits behind its four pins: every clock edge the driver makes is
followed, so its registers are read and written through the driver's own SPI.
The sound block writes the ring of memory frame by frame as time goes by, and
the processor sees it through a cache that has to be cleaned. The PMIC, the
clocks, the power domain and the pins answer as the phone's do, and an access
to a block whose clock is shut, or to a register that is not the microphone's
(the loudspeaker's above all), ends the test. What is looked at:

- nothing is touched before iOS opens the device, nor at a gate that is shut;
- from open() to the first samples, then ten seconds without a gap, in order,
  nothing twice and nothing older than the opening; late and early readers;
- everything back as it was found half a second after close(); reopened before
  that, nothing is switched;
- each thing that can fail (the supply, the codec, its clock, a register, the
  input, a capture that never moves, stops moving, does not stop or runs past
  its ring): bounded in time, all back, and no more tries after the third;
- what is only missing (a gate, the loudspeaker's path, memory, the mark):
  nothing touched, no mark, never counted, asked again while iOS listens;
- the first time of a kernel: a whole round for nobody before iOS hears;
- the pins: a driver that left out the level of a pin still an input would
  find the codec deaf at the first word;
- the mark on the disk, the boot arguments, the phone going off, the word said
  about the level.
"""
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
ARM = ROOT / "xnu-overlay/iokit/Kernel/arm"
sound = (ARM / "B2LSound.cpp").read_text(encoding="utf-8")
assert sound.index('#include "B2LAudio.h"') < sound.index('#include "B2LMic.h"')
driver = (ARM / "B2LMic.h").read_text(encoding="utf-8")
# the loudspeaker's own numbers are not written here: only B2LAudio.h's names for what is shared are used
assert "B2L_AUD_X_RDMA0" not in driver and "b2l_aud_svc.ring" not in driver
mali = (ARM / "B2LMali.cpp").read_text(encoding="utf-8")


def cut(text, first, last):
    a = text.index(first)
    return text[a:text.index(last, a)]


# the phone off on a charger: the microphones with the motor and the sensor hub
power = (ARM / "B2LPower.cpp").read_text(encoding="utf-8")
assert power.index("\t\tb2l_shub_quiesce();\n") < power.index("\t\tb2l_mic_quiesce();\n") < power.index("\t\tb2l_battery_halt_begin();")

clock = (ARM / "b2l_rtc.h").read_text(encoding="utf-8")
# the PMIC: only the codec's supply may be written, never above 1.2 V, and two callers never share the queue
PMIC = r'''
#include <cassert>
#include <cstdint>
#include <cstddef>
#include <cstdio>
#include <cstdarg>
struct b2l_acpm_io { int x; }; struct b2l_acpm_channel { int x; };
static unsigned waited, calls; static bool answers = true; static uint32_t last[4]; static void (*meanwhile)();
static void IODelay(unsigned us) { waited += us; }
static int b2l_acpm_call(const struct b2l_acpm_io *, struct b2l_acpm_channel *, uint32_t *cmd) {
 calls++; for (int i = 0; i < 4; i++) last[i] = cmd[i];
 if (meanwhile) { void (*m)() = meanwhile; meanwhile = NULL; m(); }
 cmd[1] = 0xabu << 8; return answers;
}
#ifndef __unused
#define __unused __attribute__((unused))
#endif
#include "b2l_power_meter.h"
@@NAMES@@
@@SUPPLY@@
@@CLOCK@@
struct B2LMali {
 bool pmicReady = true; struct b2l_acpm_io acpm; struct b2l_acpm_channel acpmPmic;
 int pmicCall(uint8_t func, uint8_t type, uint8_t reg, uint8_t value, uint8_t mask, uint8_t *read, uint8_t speedy = 0);
 void pmicPowerOffPrepare();
 int hubSupply(int apply, uint8_t *was, uint8_t *is);
};
static struct B2LMali one, *gB2LMaliPresent;
static unsigned recorded; static void b2l_diag_record(const char *, ...) { recorded++; }
@@CALL@@
@@RW@@
/* somebody was stopped in the middle of a call. The microphones wait, not for ever, give up, and leave the turn his */
static void second() {
 uint8_t v = 0; const unsigned was = calls;
 for (int i = 0; i < 2; i++) { waited = 0; assert(b2l_pmic_rw(1, 0x57, 0, &v) == -1 && waited >= 100000 && waited < 101000 && calls == was); }
 /* the sensor hub's supply is on the same turn */
 { uint8_t a, b; waited = 0; assert(b2l_hub_supply(1, &a, &b) == B2L_HUB_SUPPLY_FAILED && waited >= 100000 && waited < 101000 && calls == was); }
 /* and so is the clock */
 waited = 0; assert(b2l_pmic_clock_set(1798064642) == -1 && waited >= 100000 && waited < 101000 && calls == was);
}
/* the power going off waits once for all its five calls, goes on without the turn, and does not give it away either */
static void going_off() {
 const unsigned was = calls; waited = 0;
 one.pmicPowerOffPrepare(); assert(waited >= 100000 && waited < 101000 && calls == was + 5 && recorded == 1 && last[0] == 0x203);
 second();
}
int main() {
 uint8_t v = 0xe8;
 assert(b2l_pmic_rw(1, 0x57, 1, &v) == -1 && !calls);                          /* before the driver is there */
 gB2LMaliPresent = &one;
 assert(b2l_pmic_rw(1, 0x57, 1, &v) == 0 && calls == 1 && last[0] == 0x157 && last[1] == 0xe801 && v == 0xe8 && !waited);
 assert(b2l_pmic_rw(1, 0x57, 0, &v) == 0 && calls == 2 && last[1] == 0 && v == 0xab);
 for (unsigned reg = 0; reg < 0x200; reg++) { v = 0x28; const unsigned was = calls; assert((b2l_pmic_rw(1, reg, 1, &v) == 0) == (reg == 0x57)); assert(calls == was + (reg == 0x57)); }
 for (unsigned x = 0; x < 256; x++) { v = (uint8_t)x; assert((b2l_pmic_rw(1, 0x57, 1, &v) == 0) == ((x & 63) <= 40)); }
 v = 0; const unsigned was = calls;
 for (unsigned type = 0; type < 16; type++) if (type != 1) assert(b2l_pmic_rw(type, 0x57, 0, &v) == -1 && b2l_pmic_rw(type, 0x57, 1, &v) == -1);
 assert(b2l_pmic_rw(1, 0x57, 2, &v) == -1 && b2l_pmic_rw(1, 0x57, 0, NULL) == -1 && calls == was);
 meanwhile = second; assert(b2l_pmic_rw(1, 0x57, 0, &v) == 0);
 waited = 0; assert(b2l_pmic_rw(1, 0x57, 0, &v) == 0 && !waited);              /* his turn ended: nobody waits */
 meanwhile = going_off; assert(b2l_pmic_rw(1, 0x57, 0, &v) == 0);
 { const unsigned n = calls; waited = 0; one.pmicPowerOffPrepare(); assert(calls == n + 5 && !waited && last[1] == 0); }
 waited = 0; assert(b2l_pmic_rw(1, 0x57, 0, &v) == 0 && !waited);
 answers = false; assert(b2l_pmic_rw(1, 0x57, 0, &v) == -1); answers = true; assert(b2l_pmic_rw(1, 0x57, 0, &v) == 0 && !waited);
 /* the hub's supply takes the turn once, keeps it from the microphones meanwhile, and gives it back */
 { uint8_t a, b; meanwhile = second; const unsigned n = calls; assert(b2l_hub_supply(1, &a, &b) == B2L_HUB_SUPPLY_ON && a == 0xab && calls == n + 1 && last[0] == 0x15a); }
 { uint8_t a, b; answers = false; assert(b2l_hub_supply(1, &a, &b) == B2L_HUB_SUPPLY_FAILED); answers = true; }
 waited = 0; assert(b2l_pmic_rw(1, 0x57, 0, &v) == 0 && !waited);
 /* the clock: its chip counts in some other way (0xab), so one question and no more; the turn is given back */
 { meanwhile = second; const unsigned n = calls; assert(b2l_pmic_clock_set(1798064642) == 3 && calls == n + 1 && last[0] == 0x200); }
 { answers = false; assert(b2l_pmic_clock_set(1798064642) == 2); answers = true; }
 waited = 0; assert(b2l_pmic_rw(1, 0x57, 0, &v) == 0 && !waited);
 /* round 151: the meters, on either chip, and nothing beside them; the turn is given back after each */
 { uint8_t m = 0; const unsigned n = calls;
  assert(b2l_pmic_meter(NULL, 1, 0x4b, 0x86, 0xbf, NULL) == 0 && last[0] == 0x114b && last[1] == (2u | 0x86u << 8 | 0xbfu << 16));
  assert(b2l_pmic_meter(NULL, 0, 0xc2, 0, 0, &m) == 0 && last[0] == 0x01c2 && last[1] == 0 && m == 0xab);
  assert(b2l_pmic_meter(NULL, 0, 0x57, 0, 0, &m) == -1 && b2l_pmic_meter(NULL, 0, 0x4b, 1, 0xff, NULL) == -1 && b2l_pmic_meter(NULL, 1, 0xc1, 1, 0xff, NULL) == -1 &&
   b2l_pmic_meter(NULL, 2, 0x4b, 1, 0xff, NULL) == -1 && b2l_pmic_meter(NULL, 1, 0x4c, 0, 0, NULL) == -1 && calls == n + 2 && !b2l_pmic_busy); }
 one.pmicReady = false; assert(b2l_pmic_rw(1, 0x57, 0, &v) == -1);
 puts("PASS"); return 0;
}
'''.replace("@@NAMES@@", cut(mali, "#define B2L_PMIC_TYPE_RTC ", 'extern "C" int proc_selfpid(')).replace(
    "@@SUPPLY@@", (ROOT / "xnu-overlay/bsd/dev/ssp/b2l_hub_supply.h").read_text(encoding="utf-8")).replace(
    "@@CLOCK@@", cut(clock, "#define B2L_RTC_CHANNEL", "/* One MFD request") + cut(clock, "/* The registers' bytes", "#endif /* _B2L_RTC_H")).replace(
    "@@CALL@@", cut(mali, "int\nB2LMali::pmicCall(", 'extern "C" void\nb2l_pmic_power_off_prepare(')).replace(
    "@@RW@@", cut(mali, 'extern "C" int\nb2l_pmic_rw(', "bool\nb2l_mali_queue_idle("))

TEST = r'''
#include <cstdint>
#include <cstddef>
#include <cstdio>
#include <cstdarg>
#include <cstdlib>
#include <cstring>
#include <cassert>
#include <errno.h>
#define B2L_AUDIO_HOST_TEST
typedef uintptr_t vm_offset_t; typedef size_t vm_size_t;

/* ---- time, locks, the log ---- */
static uint64_t now_us = 40000000;
static void moved();
static void clock_get_uptime(uint64_t *t) { *t = now_us; }
static void absolutetime_to_nanoseconds(uint64_t t, uint64_t *ns) { *ns = t * 1000; }
struct IOLock { bool held; };
static struct IOLock one;
static struct IOLock *IOLockAlloc() { return &one; }
static void IOLockLock(struct IOLock *l) { assert(!l->held); l->held = true; }
static void IOLockUnlock(struct IOLock *l) { assert(l->held); l->held = false; }
static unsigned woken;
static void IOLockWakeup(struct IOLock *l, void *, bool) { assert(l->held); woken++; }
static bool phone_off, thread_lives; static void look(void);
static void IODelay(unsigned us) { now_us += us; moved(); if (phone_off && thread_lives && us == 10000) { thread_lives = false; look(); thread_lives = true; } }
static void IOSleep(unsigned ms) { assert(!one.held && (!phone_off || thread_lives)); now_us += ms * 1000; moved(); }      /* never with the lock */
typedef int IOSimpleLock; static IOSimpleLock spin;
static IOSimpleLock *IOSimpleLockAlloc(void) { return &spin; }
static void IOSimpleLockLock(IOSimpleLock *) {}
static void IOSimpleLockUnlock(IOSimpleLock *) {}
static char logged[1 << 18];
extern "C" void b2l_diag_record(const char *f, ...) {
 va_list a; va_start(a, f); size_t n = strlen(logged);
 assert(n < sizeof(logged) - 700);
 int k = vsnprintf(logged + n, sizeof(logged) - n, f, a); va_end(a);
 assert(k > 0 && k < 255);                                                    /* the kernel's log cuts a line there */
}
static unsigned said(const char *what) { unsigned n = 0; for (const char *p = logged; (p = strstr(p, what)); p++) n++; return n; }
static int arg_mic = -1, arg_vol = -1;
static bool PE_parse_boot_argn(const char *n, void *v, int size) {
 const int from = !strcmp(n, "b2l_mic") ? arg_mic : !strcmp(n, "b2l_mic_vol") ? arg_vol : -1;
 if (from < 0) return false;
 assert(size == 4); memcpy(v, &from, 4); return true;
}

/* ---- the phone ---- */
enum { PMU = 1, TOP, CMU0, P0, CMU, X, PINS };
static const uint64_t places[8] = { 0, 0x15860000, 0x1a240000, 0x10400000, 0, 0x18c00000, 0x18c50000, 0x18c60000 };
struct blocks { uint32_t r[8][0x1000]; };
static struct blocks regs, found;
static uint32_t &at(int b, uint32_t o) { assert(o < 0x4000 && !(o & 3)); return regs.r[b][o / 4]; }
static unsigned touches, writes, pmic_calls, pmic_fail_from = ~0u, threads, ons; static uint8_t l18;
static char letter; static bool first_time;                                   /* the mark, and whether the disk said "done" at the start */
static struct {
 bool codec_gone, no_lock, stuck_reg, no_input, no_main, no_top, main_still, top_still, one_signal, wdma_never, wdma_freezes, wdma_goes_on, wdma_runs_over, address_no;
 uint64_t freeze_us;
} wrong;
extern "C" vm_offset_t ml_io_map(vm_offset_t pa, vm_size_t);

/* the codec */
static uint16_t codec[0x2000];
static uint64_t reset_off_us, fll_on_us; static bool awake;
static uint32_t shifted_hi, clocks; static uint64_t shifted; static uint32_t miso; static uint16_t answer; static bool selected;
static unsigned codec_writes, deaf;
/* What DAT reads: an output its level, an input its wire. Of the pins that are not the driver's, whatever they are set to */
static uint32_t wires, wire_reset;
static uint32_t pins_read(const struct blocks &a, uint32_t bank) {
 const uint32_t con = a.r[P0][bank / 4], latch = a.r[P0][bank / 4 + 1], wire = bank ? wire_reset : (wires & 0xb0) | miso << 6;
 uint32_t v = latch;
 for (int pin = bank ? 0 : 4; pin < (bank ? 1 : 8); pin++) if (((con >> 4 * pin) & 15) != 1) v = (v & ~(1u << pin)) | (wire & 1u << pin);
 return v;
}
static bool mclk() { return (at(PMU, 0xa00) & 1) == 0 && ((at(PMU, 0xa00) >> 8) & 0x3f) == 1; }
static bool fll_locked() {
 return (codec[0x171] & 0x0005) == 1 && codec[0x172] == 22 && codec[0x173] == 1114 && codec[0x174] == 1625 && mclk() &&
     now_us - fll_on_us > 3000 && !wrong.no_lock;
}
static bool input_on() {
 return !wrong.no_input && fll_locked() && (codec[0x101] & 0x40) && (codec[0x200] & 1) && (codec[0x218] & 1);
}
static uint16_t codec_get(uint32_t r) {
 if (wrong.codec_gone || !awake || now_us - reset_off_us < 2000) return 0xffff;
 assert(r < 0x2000);
 if (r == 0) return 0x6371;
 if (r == 0x1880) return now_us - reset_off_us > 8000 ? 0x80 : 0;
 if (r == 0x1881) return fll_locked() ? 0x100 : 0;
 if (r == 0x301) return input_on() ? codec[0x300] & ~(wrong.no_main ? 0x20 : 0) & ~(wrong.no_top ? 0x80 : 0) : 0;
 return codec[r];
}
static void codec_put(uint32_t r, uint16_t v) {
 codec_writes++;
 if (!awake) return;
 assert(r < 0x2000);
 if (r == 0x172) v &= 0x7fff;
 if (r == 0x321 || r == 0x329) v &= 0x1ff;
 if (r == 0x708 && wrong.stuck_reg) return;
 if (r == 0x171 && (v & 1) && !(codec[r] & 1)) fll_on_us = now_us;
 codec[r] = v;
}
static void codec_reset() {
 memset(codec, 0, sizeof codec); codec[0x171] = 0x0002; codec[0x321] = 0x0280 & 0x1ff; codec[0x1708] = 0x2001; codec[0x504] = 0; codec[0x21c] = 0x2222; codec[0x30c] = 2; codec[0x309] = 0x22;
}
static void codec_power() {
 const bool power = (l18 & 0xc0) == 0xc0, reset_off = pins_read(regs, 0xa0) & 1, now = power && reset_off;
 static bool had; assert(!power || had || !reset_off); had = power;           /* the supply rises with the reset held */
 if (now && !awake) { reset_off_us = now_us; codec_reset(); }
 if (!now) { codec_reset(); selected = false; }
 awake = now;
}
static void spi_edges(uint32_t was, uint32_t is) {                            /* the four wires, before and after a write */
 const bool cs = (is >> 7) & 1, cs_was = (was >> 7) & 1, clk = (is >> 4) & 1, old = (was >> 4) & 1;
 if (!awake) return;                                                          /* in reset it hears nothing */
 if (cs) {
  if (!cs_was && !selected) deaf++;                                           /* a word whose beginning it never saw */
  if (selected && clocks == 64 && !(shifted_hi >> 31)) codec_put(shifted_hi, (uint16_t)shifted);
  assert(!selected || clocks == 64);
  selected = false; return;
 }
 if (cs_was) { assert(!clk); selected = true; clocks = 0; shifted = 0; shifted_hi = 0; miso = 1; return; }
 if (!selected) return;
 if (clk && !old) {
  assert(((was >> 5) & 1) == ((is >> 5) & 1));                                /* the data stands when the clock rises */
  shifted = shifted << 1 | ((is >> 5) & 1); clocks++;
  if (clocks == 32) shifted_hi = (uint32_t)shifted;
  if (clocks == 48) answer = shifted_hi >> 31 ? codec_get(shifted_hi & 0x7fffffff) : 0;
 }
 if (!clk && old && clocks >= 48 && clocks < 64) miso = (answer >> (63 - clocks)) & 1;
}

/* the ring: what the sound block writes goes to memory; the processor sees it when the cache was cleaned */
#define FENCE 4096u
#define RING 61440u
static uint8_t cpu[RING + FENCE + 64], shadow[RING + FENCE], dram[RING + FENCE]; static bool given_out; static unsigned freed;
static unsigned allocs, no_memory;
static const uint64_t ring_pa = 0xe0000000u;
static uint8_t *ring_va() { return (uint8_t *)(((uintptr_t)cpu + 63) & ~(uintptr_t)63); }
static void *b2l_aud_dma_alloc(size_t len, int32_t **va, uint64_t *pa) {
 assert(len == RING + FENCE && !given_out); allocs++;
 if (no_memory) { no_memory--; return NULL; }
 given_out = true; *va = (int32_t *)(void *)ring_va(); *pa = ring_pa; return ring_va();
}
static void b2l_aud_dma_free(void *) { freed++; }
static void b2l_aud_dma_clean(int32_t *va, size_t len) {
 const size_t from = (size_t)((uint8_t *)va - ring_va());
 assert(from + len <= RING + FENCE);
 for (size_t i = from; i < from + len; i++) {
  if (ring_va()[i] != shadow[i]) dram[i] = ring_va()[i]; else ring_va()[i] = dram[i];
  shadow[i] = ring_va()[i];
 }
}
static uint64_t made, begun, wdma_us; static uint32_t wdma_at; static bool wdma_runs; static int quiet;
static int16_t sample(uint64_t k) { return quiet ? 0 : (int16_t)(uint16_t)(k * 3 + 1); }
static int16_t sample_top(uint64_t k) { return quiet ? 0 : (int16_t)(uint16_t)(k * 5 + 7); }
/* what the top one gave when the main one gave this */
static int16_t top_beside(int16_t main) { return sample_top((uint16_t)((uint16_t)(main - 1) * 0xaaabu)); }
static bool mic_plays(bool top) {                                              /* the whole chain, link by link */
 const unsigned at = top ? 8 : 0;
 return !(top ? wrong.no_top : wrong.no_main) && (codec[0x300] & (top ? 0x80 : 0x20)) && (codec[0x21c] & (top ? 0x30 : 3)) == (top ? 0x30 : 3) &&
     (codec[0x320 + at] & 0x9800) == 0x8800 && (codec[0x322 + at] & 0x700) == 0x500 && !(codec[0x321 + at] & 0x100);
}
static int16_t slot(uint16_t source, uint64_t k) {
 if (source == 0x14) return mic_plays(false) ? wrong.main_still ? -3 : sample(k) : 0;
 if (source == 0x16) return mic_plays(true) ? wrong.top_still ? 0 : wrong.one_signal ? sample(k) : sample_top(k) : 0;
 return 0;
}
static bool codec_plays() {
 return awake && input_on() && (mic_plays(false) || mic_plays(true)) && codec[0x30c] == 3 && codec[0x309] == 0x24 && (codec[0x519] & 3) == 3 && (codec[0x102] & 0x1f) == 3 &&
     (codec[0x101] & 0x870f) == 0x0404 && !(codec[0x500] & 0x20) && codec[0x504] == 2 && codec[0x506] == 32 && codec[0x507] == 0x1010 &&
     codec[0x508] == 0x1010 && (codec[0x1708] & 0x63ff) == 0x6000 && (codec[0x170a] & 0x63ff) == 0x6000 && (codec[0x170c] & 0x63ff) == 0x6000 &&
     (codec[0x170e] & 0x63ff) == 0x6000 && (codec[0x213] & 0x7e0) == 0x480 && (codec[0x218] & 0x81eb) == 0x8061;
}
static bool capture_plays() {
 return (at(X, 0x3100) & 1) && (at(X, 0x500) & 0x1f) == 0x16 && at(X, 0x504) == 0x0984f000 && (at(X, 0x44) & 0xf) == 8 &&
     !(at(X, 0x300) & 0x90) && ((at(X, 0x328) >> 20) & 0x3ff) == 32 && (at(X, 0x38) & 4) && (at(PINS, 0) & 0xffff0) == 0x22220 &&
     (at(PINS, 8) & 0xffff0) == 0x11110 && !(at(CMU, 0x100c) & 1) && (at(CMU, 0x182c) & 0x1ff) == 383 &&
     (at(X, 0x3100) & 0x007f3f20) == 0x400920 && (at(X, 0x3110) & 0xfff0) == 3840 && (at(X, 0x3118) & 0xffffff) == 0x800000;
}
static void moved() {
 const bool on = capture_plays() && codec_plays() && !wrong.wdma_never && !(wrong.wdma_freezes && now_us >= wrong.freeze_us);
 if (!on) { wdma_runs = false; return; }
 if (!wdma_runs) { wdma_runs = true; wdma_us = now_us; }
 const uint64_t n = (now_us - wdma_us) * 48 / 1000;                            /* 48000 frames a second */
 wdma_us += n * 1000 / 48;
 for (uint64_t i = 0; i < n; i++, made++) {
  const int16_t v = slot(codec[0x700], made), v2 = slot(codec[0x708], made);
  memcpy(dram + wdma_at, &v, 2); memcpy(dram + wdma_at + 2, &v2, 2); wdma_at = (wdma_at + 4) % RING;
 }
 if (wrong.wdma_runs_over) dram[RING] = 1;
}

static uint32_t b2l_aud_rd(volatile uint8_t *b, uint32_t off) {
 const int k = (int)((uintptr_t)b >> 24);
 touches++; now_us++;
 assert(k >= PMU && k <= PINS && ((uintptr_t)b & 0xffffff) == 0x1000);
 if (k == CMU0 || k == P0) assert((at(TOP, 0x20bc) & (3u << 20)) != 1u << 20);  /* a shut clock stops the bus */
 if (k == P0) assert((at(CMU0, 0x2018) & (3u << 20)) != 1u << 20 && (at(CMU0, 0x3008) & 3));
 if (k >= CMU) assert((at(PMU, 0x1904) & 1) && (at(TOP, 0x201c) & (3u << 20)) != 1u << 20);
 if (k == X) assert((at(CMU, 0x2010) & (3u << 20)) != 1u << 20 && (at(CMU, 0x3020) & 3));
 if (k == PINS) assert((at(CMU, 0x205c) & (3u << 20)) != 1u << 20 && (at(CMU, 0x304c) & 3));
 moved();
 if (k == P0 && (off == 4 || off == 0xa4)) return pins_read(regs, off - 4);
 if (k == X && off == 0x3130) {
  const bool busy = ((at(X, 0x3100) & 1) && !wrong.wdma_never) || (wrong.wdma_goes_on && made);
  const uint32_t period = wdma_at / 3840 * 3840;
  return (busy ? 1u << 31 : 0) | (period >> 4) << 12 | (wdma_at - period);
 }
 return at(k, off);
}
static void b2l_aud_wr(volatile uint8_t *b, uint32_t off, uint32_t v) {
 const uint32_t reads = b2l_aud_rd(b, off == 0x3130 ? 0 : off);               /* the same clocks, the same rules */
 const int k = (int)((uintptr_t)b >> 24);
 if (k == P0 && v == reads) return;                                           /* b2l_pins_rmw() leaves out a write that changes nothing */
 const uint32_t was = at(k, off), changed = was ^ v, wired = pins_read(regs, 0);
 writes++;
 switch (k) {
 case PMU: assert(off == 0xa00); break;
 case P0:
  assert(off == 0 || off == 4 || off == 0xa0 || off == 0xa4);                 /* the bank's other pins are the sensor hub's and others' */
  assert(!(changed & ~(off == 0 ? 0xffff0000u : off == 4 ? 0xf0u : off == 0xa0 ? 0xfu : 1u)));
  if (off == 0 && ((v >> 16) & 0xffff) == 0x1011) assert(!awake);             /* the pins turn round while the reset is held */
  break;
 case CMU: assert(off == 0x100c || off == 0x182c || off == 0x2020); break;
 case X:
  assert(off == 0x38 || off == 0x44 || off == 0x300 || off == 0x30c || off == 0x328 || off == 0x500 || off == 0x504 || (off & ~0x1fu) == 0x3100);
  if (off == 0x38) assert(!(changed & ~4u));                                  /* the other bits are the loudspeaker's */
  if (off == 0x3100 && (v & 1) && !(was & 1)) { wdma_at = 0; begun = made; }
  break;
 case PINS: assert((off == 0 || off == 8) && !(changed & ~0xffff0u)); break;
 default: assert(!"written");
 }
 at(k, off) = wrong.address_no && k == X && off == 0x3108 ? 0 : v;
 if (k == P0 && off <= 4) spi_edges(wired, pins_read(regs, 0));
 if (k == P0 && off >= 0xa0) codec_power();
 if (k == X && off == 0x30c) at(k, off) = 0;
 moved();
}
extern "C" int b2l_pmic_rw(uint32_t type, uint32_t reg, uint32_t func, uint8_t *v) {
 assert(!one.held && type == 1 && reg == 0x57 && func < 2);
 now_us += 300;
 if (pmic_calls++ >= pmic_fail_from) return -1;
 if (func) {
  if ((*v & 63) > 40) return -1;                                              /* B2LMali.cpp's b2l_pmic_rw() */
  assert(*v == 0xe8 || !(*v & 0xc0));                                          /* on at 1.2 V, or off */
  if (*v == 0xe8) { ons++; assert(letter == 'D' || letter == 'S' || letter == 'T'); }
  /* the first time ever that it all goes off, the disk still says "trying" */
  else if (ons == 1 && first_time) assert(letter == 'S' || letter == 'T');
  l18 = *v; codec_power();
 } else *v = l18;
 return 0;
}
static bool b2l_mic_thread_start(void) { threads++; return true; }
#include "B2LAudio.h"
static void b2l_aud_wake(struct b2l_aud_svc *) { }     /* (the loudspeaker plays nothing here) */
#include "B2LMic.h"
extern "C" vm_offset_t ml_io_map(vm_offset_t pa, vm_size_t) {
 for (int k = PMU; k <= PINS; k++) if (pa == (k == P0 ? B2L_AUD_PERIC0_PIN_PA : places[k])) return ((vm_offset_t)k << 24) + 0x1000;
 assert(!"mapped"); return 0;
}

/* ---- iOS and the thread, by turns ---- */
static char letters[64]; static unsigned written, marks_read; static bool disk_full;
static char mark_read(void) { assert(!one.held); marks_read++; return letter; }
static int mark_write(char s) { assert(!one.held); if (disk_full) return 0; letter = s; letters[written++] = s; letters[written] = 0; return 1; }
static uint64_t next_look; static bool asleep;
static void look(void) {                                                       /* the thread's loop, one turn */
 IOLockLock(&one);
 const uint32_t ms = b2l_mic_step(&b2l_mic);
 IOLockUnlock(&one);
 asleep = ms == 0; next_look = now_us + ms * 1000u; woken = 0;
}
static void pass(uint64_t us) {
 const uint64_t until = now_us + us;
 while (now_us < until) {
  if (woken || (!asleep && now_us >= next_look)) look();
  if (now_us < until) { now_us += 250; moved(); }
 }
}
static int16_t pair[2 * 4096], heard[4096], heard2[4096]; static uint64_t frames_heard, reads_empty; static bool has_last; static uint16_t last_value;
static uint32_t jumps;
static bool hear(uint32_t n) {
 const uint32_t ready = b2l_mic_ready(n);
 assert(ready == 0 || ready == n);
 uint32_t got = 0;
 while (got < ready) { const uint32_t k = b2l_mic_take(pair + 2 * got, ready - got < 256 ? ready - got : 256); assert(k); got += k; }
 for (uint32_t i = 0; i < got; i++) { heard[i] = pair[2 * i]; heard2[i] = pair[2 * i + 1]; }
 if (!ready) { reads_empty++; return false; }
 for (uint32_t i = 0; i < n && !quiet; i++) {
  if (has_last && (uint16_t)heard[i] != (uint16_t)(last_value + 3)) jumps++;
  last_value = (uint16_t)heard[i]; has_last = true;
 }
 frames_heard += n; return true;
}
static void forget(void) { frames_heard = reads_empty = 0; has_last = false; jumps = 0; }
static uint32_t whole(const struct blocks &a) {                               /* what must be as it was found */
 uint32_t bad = 0;
 for (int k = PMU; k <= PINS; k++) for (uint32_t o = 0; o < 0x4000; o += 4) {
  if (k == X && (o & ~0xffu) == 0x3100) { bad += o == 0x3100 && (at(k, o) & 1); continue; }     /* WDMA1's own, off */
  if (k == P0 && (o == 4 || o == 0xa4)) { bad += pins_read(regs, o - 4) != pins_read(a, o - 4); continue; }
  if (at(k, o) != a.r[k][o / 4]) { bad++; printf("%d %x: %08x was %08x\n", k, o, at(k, o), a.r[k][o / 4]); }
 }
 return bad;
}
static void boot_as(char left) {                                              /* the letter the last boot left on the disk */
 memset(&regs, 0, sizeof regs); memset(&wrong, 0, sizeof wrong); memset((void *)&b2l_mic, 0, sizeof b2l_mic); memset((void *)&b2l_aud_svc, 0, sizeof b2l_aud_svc);
 at(PMU, 0x1904) = 1; at(PMU, 0x1920) = 0x800; at(PMU, 0xa00) = 0x1; at(TOP, 0x201c) = 0; at(TOP, 0x20bc) = 0;
 at(CMU0, 0x2018) = 1u << 21; at(CMU0, 0x3008) = 1;
 at(P0, 0) = 0x00001234; at(P0, 4) = 0x0d; at(P0, 0xa0) = 0x10000001; at(P0, 0xa4) = 0xd6;       /* gpg1-0 low, as boot 150 found it */
 at(CMU, 0x120) = 0xa02d0110; at(CMU, 0x12c) = 0x5eff; at(CMU, 0x1800) = 1; at(CMU, 0x2010) = 1u << 21; at(CMU, 0x3020) = 1;
 at(CMU, 0x205c) = 1u << 21; at(CMU, 0x304c) = 1; at(CMU, 0x182c) = 0; at(CMU, 0x100c) = 1; at(CMU, 0x2020) = 1u << 20;
 at(X, 0x10) = 1; at(X, 0x14) = 1; at(X, 0x38) = 8; at(X, 0x44) = 0x0f00; at(X, 0x300) = 0x90; at(X, 0x500) = 0x01000010; at(X, 0x328) = 0;
 at(X, 0x504) = 0; at(X, 0x3100) = 0;
 at(PINS, 0) = 0; at(PINS, 8) = 0x00011111;
 wires = 0x80; wire_reset = 0; miso = 1;                                       /* the codec's select has a pull-up; its pins were never outputs */
 found = regs; l18 = 0x28; codec_power(); selected = false;
 touches = writes = pmic_calls = threads = written = ons = deaf = allocs = no_memory = marks_read = 0; pmic_fail_from = ~0u;
 letter = left; first_time = left != 'D'; letters[0] = 0; logged[0] = 0; woken = 0; asleep = true; phone_off = thread_lives = disk_full = false;
 given_out = false; made = 0; wdma_runs = false; wdma_at = 0; quiet = 0; arg_mic = arg_vol = -1; codec_writes = 0;
 memset(dram, 0xee, sizeof dram); memset(cpu, 0x11, sizeof cpu); memset(shadow, 0x22, sizeof shadow);
 b2l_aud_svc.running = true; forget();
}
static void boot(void) { boot_as(0); }
static void prepared(void) { assert(b2l_mic_prepare(mark_read, mark_write) == 1); }
static void listens(void) { prepared(); assert(b2l_mic_open() == 0); }
/* fails, is put back, fails again, and is left alone after the third time */
static void three_times(const char *why, bool first_try_hung = false) {
 listens();
 const uint64_t from = now_us;
 pass(6000000);
 assert(said(why) == 3 && said("failed 3 times: no microphone until the next boot") == 1);
 assert(whole(found) == 0 && l18 == 0x28 && !hear(512) && !deaf);
 /* it did no harm, and it is not "done" either: what it never came to is still to run under a mark */
 assert(b2l_mic.dead && !b2l_mic.up && !b2l_mic.stage && !strcmp(letters, first_try_hung ? "TSTSTS" : "SFSFSF"));
 const unsigned t = touches, p = pmic_calls;
 b2l_mic_close(); pass(2000000);
 assert(b2l_mic_open() == ENXIO); pass(2000000);
 assert(touches == t && pmic_calls == p && now_us - from < 11000000);
}
/* Something is missing: said once, nothing written, no mark, not counted, asked again and again and not too often, for as
 * long as iOS listens and no longer; at once when it opens the device anew. When it is there, it starts, and with the mark. */
static void waits_for(const char *why, void (*there)(void)) {
 listens(); pass(30000000);
 assert(said(why) == 1 && !writes && !pmic_calls && !written && !b2l_mic.dead && !b2l_mic.fails && !hear(512) && allocs <= 10);
 b2l_mic_close();
 { const unsigned t = touches, n = allocs; pass(7000000); assert(touches == t && allocs == n && asleep); }
 assert(b2l_mic_open() == 0); pass(10000); assert(said(why) == 2 && !writes);
 pass(12000000); b2l_mic_close(); pass(100000); assert(b2l_mic_open() == 0); pass(10000); assert(said(why) == 3 && !writes);
 there(); found = regs; pass(1000000 + 700000);
 assert(hear(512) && !strcmp(letters, "S") && !b2l_mic.fails && !deaf);
 b2l_mic_close(); pass(700000); assert(whole(found) == 0 && l18 == 0x28 && !strcmp(letters, "SD") && said(why) == 3);
}
static struct { int b; uint32_t o, was; } gate;
static void gate_opens(void) { at(gate.b, gate.o) = gate.was; }

int main(void) {
 int16_t some[8];

 /* ---- a boot: nothing is touched, whatever is asked, until iOS opens it ---- */
 boot();
 assert(b2l_mic_open() == ENXIO && b2l_mic_ready(512) == 0 && b2l_mic_take(some, 4) == 0); b2l_mic_close();
 assert(b2l_mic_prepare(mark_read, mark_write) == 1);
 pass(5000000);
 assert(touches == 0 && pmic_calls == 0 && threads == 0 && written == 0 && !given_out);

 /* ---- iOS listens ---- */
 assert(b2l_mic_open() == 0 && threads == 1 && touches == 0);                 /* open() itself does nothing but ask */
 assert(b2l_mic_open() == EBUSY);
 const uint64_t opened = now_us;
 /* a kernel's first time: on, a whole turn of the ring, off (b2l_pmic_rw looks at the mark there), and on again */
 while (!hear(512)) { pass(10667); assert(now_us - opened < 800000 && b2l_mic.wtotal < 48000); }
 assert(ons == 2 && made >= 48000 * 4 / 10 && said("off again without harm") == 1 && !deaf);
 const unsigned first_ms = (unsigned)((now_us - opened) / 1000);
 assert(!strcmp(letters, "S") && l18 == 0xe8 && codec[0x321] == 0x90 && codec[0x329] == 0x90 && codec[0x300] == 0xa0);
 assert(codec[0x700] == 0x14 && codec[0x708] == 0x16 && codec[0x21c] == 0x2233);
 assert(at(X, 0x38) == 12 && at(X, 0x44) == 0x0f08);                          /* the neighbours' bits stay */
 uint64_t turn = now_us * 3;                                                   /* iOS's thread, on time: every 512 / 48000 s */
 for (int i = 0; i < 940; i++) { turn += 32000; pass(turn / 3 - now_us); assert(hear(512)); for (int k = 0; k < 512; k++) assert(heard2[k] == top_beside(heard[k])); }
 assert(jumps == 0 && b2l_mic.gaps == 0 && b2l_mic.late == 0 && !strcmp(letters, "SD") && threads == 1);
 /* what is heard is 21 to 43 ms old: the reader's reserve, and one read of iOS's */
 { const uint64_t old = made - begun - b2l_mic.rtotal; assert(old >= 960 && old < 2048); }
 assert(said("listening after") == 1 && said("codec 6371") == 1 && said("moving") == 1 && said("bclk 1536000 Hz") == 1);

 /* a turn of iOS's thread 15 ms late: nothing lost. 250 ms late: some left out once, in order, and near again */
 pass(10667 + 15000); assert(hear(512)); pass(100); assert(hear(512)); pass(7000);
 assert(hear(512) && jumps == 0 && b2l_mic.late == 0);
 pass(250000); assert(hear(512) && jumps == 1 && b2l_mic.late > 4000);
 { const uint64_t old = made - begun - b2l_mic.rtotal; assert(old >= 960 && old < 2048); }
 jumps = 0;
 /* too early again and again: one gap, the reserve made anew, and never a frame twice */
 { unsigned empty = 0; for (int i = 0; i < 12; i++) { pass(2000); empty += !hear(512); } assert(empty >= 6 && jumps == 0 && b2l_mic.gaps >= 1); }
 for (int i = 0; i < 100; i++) { pass(10667); (void)hear(512); }
 assert(jumps == 0);
 /* other sizes, the largest, more than the largest */
 for (int i = 0; i < 20; i++) { pass(85334); (void)hear(4096); }
 assert(jumps <= 1 && b2l_mic_ready(9000) <= 4096 && b2l_mic_ready(0) == 0);

 /* ---- iOS stops: said at once, off half a second later, everything as found ---- */
 b2l_mic_close();
 assert(said("iOS stops listening") == 1 && said("MIC: bottom: RMS ") == 1 && said("MIC: top: RMS ") == 1 && said(": sound") == 2);
 assert(said("the two apart: RMS ") == 1 && !said("one signal twice") && !said("STANDS STILL"));
 pass(400000); assert(b2l_mic.up && l18 == 0xe8);
 pass(300000); assert(!b2l_mic.up && l18 == 0x28 && whole(found) == 0 && !awake && said("nobody listens") == 1);
 assert(!hear(512) && freed == 0);
 { const unsigned t = touches; pass(3000000); assert(touches == t); }

 /* ---- again: the same memory, no mark, no round for nobody, few words; close and open quickly: nothing is switched, and nothing old is heard ---- */
 forget(); const unsigned lines = said("B2L MIC:");
 { const uint64_t from = now_us; assert(b2l_mic_open() == 0); while (!hear(512)) { pass(10667); assert(now_us - from < 200000); }
   printf("first samples after %u ms, %u ms the first time of a kernel, %u codec writes\n", (unsigned)((now_us - from) / 1000), first_ms, codec_writes); }
 assert(ons == 3 && !strcmp(letters, "SD") && said("B2L MIC:") == lines + 1 && threads == 1 && marks_read == 1);
 b2l_mic_close(); pass(300000);
 { const unsigned p = pmic_calls; const uint64_t from = made;
   assert(b2l_mic_open() == 0); assert(!hear(512)); pass(40000); has_last = false; assert(hear(512));
   assert((uint16_t)heard[0] >= (uint16_t)sample(from) || made > 20000);
   assert(b2l_mic.rtotal - 512 >= b2l_mic.start && pmic_calls == p); }
 pass(3000000); assert(b2l_mic.up); b2l_mic_close(); pass(700000); assert(whole(found) == 0 && !b2l_mic.up);
 /* opened and closed before it is even up: up, and down again by itself */
 assert(b2l_mic_open() == 0); b2l_mic_close(); pass(1000000); assert(!b2l_mic.up && whole(found) == 0 && l18 == 0x28);
 assert(b2l_mic.fails == 0);

 /* ---- the top microphone, and the volume's limit ---- */
 boot(); arg_mic = 2; arg_vol = 0xa0; listens(); assert(said("refused") == 1);
 pass(800000); assert(hear(512) && codec[0x700] == 0x16 && codec[0x329] == 0x90 && codec[0x300] == 0x80);
 assert(codec[0x708] == 0x16 && codec[0x21c] == 0x2232 && !memcmp(heard, heard2, 1024) && said("left the top microphone, right the top one"));
 b2l_mic_close(); pass(700000); assert(whole(found) == 0 && !strcmp(letters, "SD"));       /* a short one: "done" when it is off */
 assert(said("MIC: top: RMS ") == 1 && !said("MIC: bottom: RMS ") && !said("the two apart"));
 boot_as('D'); arg_mic = 1; listens(); pass(300000); assert(hear(512) && codec[0x700] == 0x14 && codec[0x708] == 0x14 && codec[0x300] == 0x20);
 assert(codec[0x21c] == 0x2223 && !memcmp(heard, heard2, 1024) && !jumps); b2l_mic_close(); assert(!said("MIC: top: RMS "));

 /* ---- one of the two that does not go on, gives nothing, or is the other one's signal ---- */
 boot_as('D'); wrong.no_top = true; listens(); pass(300000); assert(hear(512) && codec[0x700] == 0x14 && codec[0x708] == 0x14);
 assert(!memcmp(heard, heard2, 1024) && !jumps && said("the top microphone does not go on") == 1 && said("the bottom one twice") == 1);
 b2l_mic_close(); pass(700000); assert(whole(found) == 0);
 boot_as('D'); wrong.no_main = true; listens(); pass(300000); assert(hear(512) && codec[0x700] == 0x16 && codec[0x708] == 0x16);
 assert(!memcmp(heard, heard2, 1024) && heard[1] == (int16_t)(heard[0] + 5) && said("the bottom microphone does not go on") == 1); b2l_mic_close();
 for (int still = 0; still < 2; still++) {                                    /* a constant, whatever it is: the other one instead, 50 ms later */
  boot_as('D'); (still ? wrong.main_still : wrong.top_still) = true; listens(); pass(300000);
  for (int i = 0; i < 6; i++) { assert(hear(512)); pass(10667); }
  assert(!memcmp(heard, heard2, 1024) && (uint16_t)(heard[1] - heard[0]) == (still ? 5 : 3));
  b2l_mic_close(); assert(said("it STANDS STILL") == 1 && said("ZEROES only") == !still && said("the two apart") == 1);
  pass(100000); assert(b2l_mic_open() == 0); pass(50000); assert(hear(512) && !memcmp(heard, heard2, 1024));   /* known by now: at once */
 }
 boot_as('D'); wrong.one_signal = true; listens(); pass(300000); assert(hear(512)); b2l_mic_close(); assert(said("one signal twice, NOT two microphones") == 1);
 boot_as('D'); arg_vol = 0x80; listens(); pass(300000); assert(hear(512) && codec[0x321] == 0x80 && said("+0.0 dB") == 1); b2l_mic_close();
 boot(); arg_mic = 0; assert(b2l_mic_prepare(mark_read, mark_write) == 0 && b2l_mic_open() == ENXIO);

 /* ---- the mark: one try that never ended leaves one more, two leave none; done stays done ---- */
 boot_as('S'); listens(); pass(3000000); assert(!strcmp(letters, "TD") && hear(512) && ons == 2);
 boot_as('D'); listens(); pass(3000000); assert(written == 0 && hear(512) && ons == 1);
 boot_as('F'); listens(); pass(3000000); assert(!strcmp(letters, "SD") && hear(512) && ons == 2);     /* the last start failed: afresh */
 /* a try that hung, then a codec that does not answer: that one stays counted. Done stays done, whatever fails later. */
 boot_as('S'); wrong.codec_gone = true; three_times("does not answer", true);
 boot_as('D'); wrong.codec_gone = true; listens(); pass(6000000); assert(b2l_mic.dead && written == 0 && letter == 'D');
 boot_as('T'); listens(); pass(3000000);
 assert(written == 0 && touches == 0 && pmic_calls == 0 && b2l_mic.dead && said("TWO TRIES NEVER ENDED") == 1 && !hear(512));
 b2l_mic_close(); assert(b2l_mic_open() == ENXIO);
 /* "done" cannot be written: said, and the microphone goes on */
 boot(); listens(); pass(900000); disk_full = true; pass(3000000); assert(hear(512) && !strcmp(letters, "S") && said("could not be made \"done\"") == 1);

 /* ---- what is only missing: not one register behind a gate that is shut, and nothing written anywhere ---- */
 static const struct { int b; uint32_t o, v; const char *why; } shut[] = {
  { PMU, 0x1904, 0, "power domain is off" }, { PMU, 0x1920, 0, "pins are held" }, { TOP, 0x201c, 1u << 20, "clock is gated" },
  { TOP, 0x20bc, 1u << 20, "PERIC0's clock is gated" }, { CMU0, 0x2018, 1u << 20, "PERIC0's pins are gated" },
  { CMU0, 0x3008, 0, "PERIC0's pins are gated" }, { CMU, 0x120, 0x802d0110, "PLL_AUD0 is not locked" }, { CMU, 0x2010, 1u << 20, "ABOX is gated" },
  { CMU, 0x304c, 0, "the sound's pins are gated" }, { X, 0x14, 0, "no way to memory" }, { X, 0x3100, 1, "running already" } };
 for (auto &g : shut) { boot(); gate = { g.b, g.o, at(g.b, g.o) }; at(g.b, g.o) = g.v; waits_for(g.why, gate_opens); }
 boot(); b2l_aud_svc.running = false; waits_for("path does not run", [] { assert(touches == 0); b2l_aud_svc.running = true; });
 boot(); no_memory = ~0u; waits_for("no memory for the ring", [] { no_memory = 0; });
 boot(); disk_full = true; waits_for("mark on the disk could not be written", [] { disk_full = false; });
 /* iOS opens the device two seconds before the loudspeaker's path is up, as at every boot: no more than that is lost */
 boot(); b2l_aud_svc.running = false; listens(); pass(2300000); b2l_aud_svc.running = true; pass(1000000 + 700000); assert(hear(512));

 /* ---- what can fail while it comes up ---- */
#define FAILS(set, why) boot(); set; three_times(why)
 FAILS(pmic_fail_from = 0, "supply does not go on");
 FAILS(wrong.codec_gone = true, "does not answer");
 FAILS(wrong.no_lock = true, "FLL1 has not locked");
 FAILS(wrong.stuck_reg = true, "codec register 0708 did not take");
 FAILS(wrong.no_input = true, "inputs do not go on");
 FAILS(wrong.wdma_never = true, "NOT MOVING");
 FAILS(wrong.address_no = true, "did not take the ring's address");
 FAILS((at(CMU, 0x1800) = 0x1ff, at(CMU, 0x120) = 0xa0010110, found = regs), "gives no 1.536 MHz");

 /* ---- as the pins and the supply may be found: the reset an input with the other level behind it, the select driven low; the
  * supply left on by a recording that a panic cut short, or off at a voltage that is not the codec's: off at the end ---- */
 boot(); at(P0, 0xa0) &= ~0xfu; at(P0, 0xa4) |= 1; at(P0, 0) = 0x10001234; found = regs; codec_power();
 listens(); pass(800000); assert(hear(512) && !deaf); b2l_mic_close(); pass(700000); assert(whole(found) == 0 && l18 == 0x28 && !strcmp(letters, "SD"));
 static const uint8_t supply[][2] = { { 0xe8, 0x28 }, { 0x68, 0x28 }, { 0xff, 0x28 }, { 0x3f, 0x28 }, { 0x20, 0x20 }, { 0x28, 0x28 } };
 for (auto &v : supply) {
  boot(); l18 = v[0]; codec_power(); listens(); pass(800000); assert(hear(512) && l18 == 0xe8); b2l_mic_close(); pass(700000);
  assert(whole(found) == 0 && l18 == v[1] && !said("did not go off"));
 }
 /* the supply does not obey at the end: said, the rest is put back all the same */
 boot_as('D'); listens(); pass(300000); pmic_fail_from = 0; b2l_mic_close(); pass(700000);
 assert(said("supply did not go off") == 1 && whole(found) == 0);

 /* ---- it stops moving while iOS listens: off, and on again a second later ---- */
 boot(); listens(); pass(3000000); assert(hear(512));
 wrong.wdma_freezes = true; wrong.freeze_us = now_us; pass(600000);
 assert(said("WDMA1 stands still") == 1 && !b2l_mic.up && whole(found) == 0 && !hear(512));
 wrong.wdma_freezes = false; pass(1500000); has_last = false; assert(b2l_mic.up && hear(512) && jumps == 0);
 b2l_mic_close(); pass(700000); assert(b2l_mic.fails == 0 && !b2l_mic.dead);

 /* and if it stops moving each time it comes up, the third time is the last */
 boot(); listens(); wrong.wdma_freezes = true; wrong.freeze_us = 0;
 for (int i = 0; i < 40 && !b2l_mic.dead; i++) { wrong.freeze_us = now_us + (b2l_mic.up ? 0 : 1u << 30); pass(200000); }
 assert(b2l_mic.dead && !b2l_mic.up && said("WDMA1 stands still") == 3 && said("failed 3 times") == 1 && whole(found) == 0 && l18 == 0x28);

 /* it does not stop when told, or wrote past its ring: never again in this boot, and its memory is not given back... */
 boot_as('D'); listens(); pass(300000); assert(hear(512)); wrong.wdma_goes_on = true;
 b2l_mic_close(); pass(700000); assert(said("DOES NOT STOP") == 1 && b2l_mic.dead && !b2l_mic.up && l18 == 0x28 && freed == 0 && b2l_mic_open() == ENXIO);
 boot_as('D'); listens(); pass(300000); wrong.wdma_runs_over = true; pass(100000);
 b2l_mic_close(); pass(700000); assert(said("WROTE PAST ITS RING") == 1 && b2l_mic.dead && whole(found) == 0 && b2l_mic_open() == ENXIO);
 /* ...and the first time, when iOS has heard nothing yet, the mark is not "done": twice, and this kernel lets it be */
 for (int again = 0; again < 2; again++) {
  const char left = again ? 'S' : 0;
  boot_as(left); wrong.wdma_runs_over = true; listens(); pass(5000000);
  assert(said("WROTE PAST ITS RING") == 1 && b2l_mic.dead && !b2l_mic.up && ons == 1 && !strcmp(letters, left ? "T" : "S") && whole(found) == 0);
 }

 /* ---- the phone goes off and stays on its charger ---- */
 boot(); prepared(); phone_off = true; b2l_mic_quiesce(); assert(!touches && !pmic_calls && !written && !threads);
 phone_off = false; assert(b2l_mic_open() == 0); pass(3000000); assert(!touches && !b2l_mic.up);            /* nothing starts any more */
 for (int lives = 0; lives < 2; lives++) {                                    /* its thread still runs, or has been stopped for good */
  boot_as('D'); listens(); pass(300000); assert(hear(512));
  const uint64_t from = now_us; phone_off = true; thread_lives = lives; b2l_mic_quiesce();
  assert(whole(found) == 0 && l18 == 0x28 && !b2l_mic.stage && now_us - from < (lives ? 200000u : 2000000u));
  assert(said("the phone goes off") == (unsigned)lives && said("by hand") == (unsigned)!lives);
 }
 /* and WDMA1 does not stop either: no wait of its may be a sleep */
 boot_as('D'); listens(); pass(300000); wrong.wdma_goes_on = phone_off = true; b2l_mic_quiesce(); assert(said("DOES NOT STOP") == 1 && l18 == 0x28 && !b2l_mic.stage);
 /* stopped half way up: what was touched is put back, and no more */
 boot_as('D'); prepared(); assert(!b2l_mic_look(&b2l_mic) && !b2l_mic_memory(&b2l_mic) && b2l_mic_codec_up(&b2l_mic) && b2l_mic.stage);
 phone_off = true; b2l_mic_quiesce(); assert(whole(found) == 0 && l18 == 0x28 && !b2l_mic.stage && !(at(X, 0x3100) & 1));

 /* ---- the word for what was heard ---- */
 boot_as('D'); quiet = 1; listens(); pass(300000); assert(hear(512)); b2l_mic_close();
 assert(said("ZEROES only") == 2 && said("STANDS STILL") == 0);
 { struct b2l_mic_level l; memset(&l, 0, sizeof l); assert(!strncmp(b2l_mic_verdict(&l), "NOTHING", 7));
   uint32_t s = 1;                                                            /* a silent room: twelve small throws make a bell */
   for (int i = 0; i < 48000; i++) { int v = 0; for (int k = 0; k < 12; k++) { s = s * 1103515245u + 12345u; v += (int)(s >> 16 & 1023); }
     v -= 6138; b2l_mic_level_add(&l, (v * 9 + (v < 0 ? -2048 : 2048)) / 4096); }
   assert(b2l_mic_rms10(&l) >= 18 && b2l_mic_rms10(&l) <= 27 && !strncmp(b2l_mic_verdict(&l), "floor", 5));
   memset(&l, 0, sizeof l); for (int i = 0; i < 48000; i++) b2l_mic_level_add(&l, i & 1);
   assert(!strncmp(b2l_mic_verdict(&l), "FAINT", 5));
   memset(&l, 0, sizeof l); for (int i = 0; i < 48000; i++) b2l_mic_level_add(&l, i & 32 ? 32767 : -32768);
   assert(!strncmp(b2l_mic_verdict(&l), "CLIPS", 5)); }
 puts("PASS");
 return 0;
}
'''
with tempfile.TemporaryDirectory() as tmp:
    for name, text in (("pmic", PMIC), ("mic", TEST)):
        src, exe = Path(tmp) / (name + ".cpp"), Path(tmp) / name
        src.write_text(text, encoding="utf-8")
        subprocess.run(["clang++", "-std=c++17", "-g", "-O1", "-Wall", "-Wextra", "-Wno-unused-function", "-Wno-unused-parameter",
                        "-Wno-missing-field-initializers", "-fsanitize=address,undefined", "-I", str(ARM), str(src), "-o", str(exe)], check=True)
        run = subprocess.run([str(exe)], capture_output=True, text=True, timeout=120)
        assert run.returncode == 0 and run.stdout.strip().endswith("PASS"), run.stdout + run.stderr[-3000:]
print("test_mic: ok,", run.stdout.split("\n")[0])
