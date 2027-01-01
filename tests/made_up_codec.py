"""The made-up phone of test_mic.py and test_jack.py: the codec behind its four pins, bit by bit, the sound block with its
clocks and its memory, the PMIC, the headphone jack and what is in it. B2LMic.h and B2LJack.h run on it as they are."""

HARNESS = r'''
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
static void moved(); static void line_seen();
static void clock_get_uptime(uint64_t *t) { *t = now_us; }
static void absolutetime_to_nanoseconds(uint64_t t, uint64_t *ns) { *ns = t * 1000; }
/* three locks, in the order they are made: the codec's, the microphones', the jack's. The first is held over waits; the
 * other two never, and never while the first is asked for */
struct IOLock { bool held; };
static struct IOLock locks[3]; static unsigned locks_made;
#define hw_lock (locks[0])
#define mic_lock (locks[1])
#define jack_lock (locks[2])
static struct IOLock *IOLockAlloc() { assert(locks_made < 3); return &locks[locks_made++]; }
static void IOLockLock(struct IOLock *l) { assert(!l->held && (l != &hw_lock || (!mic_lock.held && !jack_lock.held))); l->held = true; }
static bool IOLockTryLock(struct IOLock *l) { if (l->held) return false; l->held = true; return true; }
static void IOLockUnlock(struct IOLock *l) { assert(l->held); l->held = false; }
static unsigned woken, jack_woken;
static void IOLockWakeup(struct IOLock *l, void *, bool) { assert(l->held); ++*(l == &mic_lock ? &woken : &jack_woken); }
static bool phone_off, thread_lives; static void look(void);
static unsigned waits;
static void IODelay(unsigned us) { waits++; now_us += us; moved(); if (phone_off && thread_lives && us == 10000) { thread_lives = false; look(); thread_lives = true; } }
static void IOSleep(unsigned ms) { assert(!mic_lock.held && !jack_lock.held && (!phone_off || thread_lives)); now_us += ms * 1000; moved(); line_seen(); }      /* never with the lock */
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
static int arg_mic = -1, arg_vol = -1, arg_jack = -1;
static bool PE_parse_boot_argn(const char *n, void *v, int size) {
 const int from = !strcmp(n, "b2l_mic") ? arg_mic : !strcmp(n, "b2l_mic_vol") ? arg_vol : !strcmp(n, "b2l_jack") ? arg_jack : -1;
 if (from < 0) return false;
 assert(size == 4); memcpy(v, &from, 4); return true;
}

/* ---- the phone ---- */
enum { PMU = 1, TOP, CMU0, P0, CMU, X, PINS, ALIVE };
static const uint64_t places[9] = { 0, 0x15860000, 0x1a240000, 0x10400000, 0, 0x18c00000, 0x18c50000, 0x18c60000, 0x15850000 };
struct blocks { uint32_t r[9][0x1000]; };
static struct blocks regs, found;
static uint32_t &at(int b, uint32_t o) { assert(o < 0x4000 && !(o & 3)); return regs.r[b][o / 4]; }
static unsigned touches, writes, pmic_calls, pmic_fail_from = ~0u, threads, ons; static uint8_t l18;
static char letter; static bool first_time;                                   /* the mark, and whether the disk said "done" at the start */
static struct {
 bool codec_gone, no_lock, stuck_reg, no_input, no_main, no_top, main_still, top_still, one_signal, wdma_never, wdma_freezes, wdma_goes_on, wdma_runs_over, address_no, slow_only;
 uint64_t freeze_us;
} wrong;
extern "C" vm_offset_t ml_io_map(vm_offset_t pa, vm_size_t);

/* the codec */
static uint16_t codec[0x2000];
static uint64_t reset_off_us, fll_on_us; static bool awake;
/* the jack: 0 nothing, 1 headphones, 2 a headset. Its watch, and what the codec has to say, are in the part of the chip that
 * its other supply feeds: they live on when the core's goes, and end with the reset. */
static int plug, button = -1; static bool jack_allowed, said_started, clamp_was, no_line, no_bias, deaf_watch;
static uint64_t det_on_us; static unsigned long fixes32;
static bool kept(uint32_t r) { return r == 0x2d3 || r == 0x2c6 || r == 0x1a06 || (r >= 0x1800 && r < 0x1821) || (r >= 0x1840 && r < 0x1861); }
/* what the chip lets through until it is told (its own table), and what it says by itself: its clock is there, its outputs are on */
static bool talks;
static bool speaks() { for (uint32_t r = 0x1800; r < 0x1821; r++) if (codec[r] & (r == 0x1800 ? 0xffff : r == 0x1806 ? 0x3f : talks ? 0xffff : 0) & ~codec[r + 0x40]) return true; return false; }
static bool watching() { return (codec[0x2d3] & 3) == 3 && (codec[0x2c6] & 15) == 8; }
static bool clamp_open() { return !(plug && watching()); }                      /* bit 4 of 0x1886: nothing in the jack */
static void jack_moved() {
 const bool now = clamp_open(); if (now != clamp_was) codec[0x1806] |= now ? 0x10 : 0x20;
 clamp_was = now;
}
static bool line_stuck, line_wakes;                                             /* the line is down whenever the core is on, and says nothing (boots 162 to 166) */
static uint64_t raw_late;                                                      /* so long after the core comes on the clamp is said to be shut */
static bool line_low() { return line_stuck || (line_wakes && awake) || (!no_line && speaks()); }
static bool bias2() { return !no_bias && (codec[0x213] & 0x7e0) == 0x480 && (codec[0x200] & 1) && (codec[0x219] & 0x81eb) == 0x81a9 && (codec[0x21e] & 3) == 3 && !(codec[0x2c6] & 16) && (codec[0x100] & 0x43) == 0x42; }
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
/* the ohms of what is plugged in: the chip's own way there, asked for in one range after the other */
static bool out_while_asked; static unsigned asked; static double plug_ohms = 20; static bool no_ohms; static uint32_t otp[2]; static unsigned hpd_asked; static uint64_t hpd_us;
static uint16_t codec_get32(uint32_t r) { assert(r >= 0x20004 && r <= 0x20008); if (r == 0x20008) return 0; const uint32_t v = otp[(r - 0x20004) / 2]; return (uint16_t)(r & 1 ? v : v >> 16); }
static bool hpd_set() { return (codec[0x299] & 0xfff7) == 0xa551 && (codec[0x2a2] & 0x8007) == 0x8001 && (codec[0x2a3] & 0xff03) == 1 && (codec[0x2a3] & 0xf0) == 0x40 && !(codec[0x400] & 12) && bias2() && fll_locked(); }
static uint16_t hpd_dac(unsigned range) {
 static const double c[4][6] = { { 1007000, -7200, 4005, 69300000, 381150, 600000 }, { 1007000, -7200, 7975, 69600000, 382800, 600000 },
     { 9744000, -79500, 7300, 62900000, 345950, 600000 }, { 100684000, -949400, 7300, 63200000, 347600, 600000 } };
 const double *k = c[range], o = 128 - (double)(otp[0] >> 8 * range & 255), g = 128 - (double)(otp[1] >> (range < 2 ? 0 : 8) & 255);
 const double n = (k[0] + k[1] * o / 4) * 1e6 / ((plug_ohms + 33) * 1e6 + k[5]);
 return (uint16_t)((n + 1e12 / (k[3] + k[4] * g / 4)) * k[2] / 1e6 + 0.0);
}
static uint16_t codec_get(uint32_t r) {
 if (r >= 0x20000) return codec_get32(r);
 if (wrong.codec_gone || !awake || now_us - reset_off_us < 2000) return 0xffff;
 assert(r < 0x2000);
 if (r == 0) return 0x6371;
 if (now_us - reset_off_us > 8000 && !said_started) { said_started = true; codec[0x1800] |= talks ? 0x280 : 0x80; if (talks) { codec[0x180b] |= 3; codec[0x1814] |= 1; } }
 if (r == 0x1880) return said_started ? 0x80 : 0;
 if (r == 0x1886) { assert(jack_allowed); return clamp_open() && now_us - reset_off_us >= raw_late ? 0x10 : 0; }
 if (r == 0x1805) { if ((codec[0x2a3] & 1) && bias2() && fll_locked() && now_us - det_on_us > 25000) codec[r] |= 0x100; return codec[r]; }
 if (r == 0x29c || r == 0x29d) {
  const unsigned range = codec[0x29b] >> 9 & 3; const double all = plug_ohms + 33; static const double most[4] = { 30, 100, 1000, 10000 };
  if (no_ohms || !hpd_set() || !(codec[0x29b] & 1) || now_us - hpd_us < 45000) return 0;
  return r == 0x29d ? hpd_dac(range) : (uint16_t)(0x8000 | (unsigned)((all < most[range] ? all : most[range]) * 2));
 }
 if (r == 0x2ab && out_while_asked && ++asked == 3) { out_while_asked = false; plug = 0; jack_moved(); }
 if (r == 0x2ab) return (codec[0x2a3] & 1) || !(codec[0x1805] & 0x100) ? 0 : !(codec[0x2a2] & 0x8000) || (codec[0x2a2] & 0x77) != 1 ? 0 : plug == 2 ? 0x40 : 0x03;
 if (r == 0x2a5) return (codec[0x2a3] & 1) && bias2() && fll_locked() && !(codec[0x2a2] & 0x8000) ? 2 | (plug ? 1 : 0) | (button >= 0 ? 4u << button : 0x400) : 0;
 if (r == 0x1881) return fll_locked() ? 0x100 : 0;
 if (r == 0x301) return input_on() ? codec[0x300] & ~(wrong.no_main ? 0x20 : 0) & ~(wrong.no_top ? 0x80 : 0) : 0;
 return codec[r];
}
static void codec_put(uint32_t r, uint16_t v) {
 codec_writes++;
 if (!awake) return;
 assert(r < 0x2000);
 if ((r >= 0x1800 && r < 0x1821)) { codec[r] = codec[r] & ~v; return; }          /* what it has to say: a 1 takes it back */
 if (deaf_watch && r == 0x2c6) return;
 if (r == 0x2a3 && (v & 1) && !(codec[r] & 1)) det_on_us = now_us;
 if (r == 0x29b && (v & 1)) { assert(hpd_set() || no_bias); hpd_us = now_us; hpd_asked++; }
 if (r == 0x172) v &= 0x7fff;
 if (r == 0x321 || r == 0x329) v &= 0x1ff;
 if (r == 0x708 && wrong.stuck_reg) return;
 if (r == 0x1840) v &= 0x1280;                                                  /* of these two words of masks the chip has so many bits (read on the phone); */
 if (r == 0x1846) v &= 0x0f3f;                                                  /* the others read 0 whatever is written */
 if (r == 0x171 && (v & 1) && !(codec[r] & 1)) fll_on_us = now_us;
 codec[r] = v;
 if (kept(r)) jack_moved();
}
static void codec_reset() {
 memset(codec, 0, sizeof codec); codec[0x171] = 0x0002; codec[0x321] = 0x0280 & 0x1ff; codec[0x1708] = 0x2001; codec[0x504] = 0; codec[0x21c] = 0x2222; codec[0x30c] = 2; codec[0x309] = 0x22;
 codec[0x219] = 0xe6; codec[0x21e] = 0x22; codec[0x2c6] = 0x210; codec[0x1846] = 0x0f3f; codec[0x1840] = 0x1200; codec[0x1841] = 0x77e0; codec[0x1845] = 0x301; codec[0x184b] = 0x33f; codec[0x184e] = 0x1000; codec[0x419] = codec[0x41d] = 0x180; codec[0x408] = 0x40; codec[0x41a] = 5; codec[0x448] = 0x3f;
}
static void core_off() {                                                        /* its core without supply, its reset not held */
 static uint16_t keep[0x2000]; memcpy(keep, codec, sizeof codec); codec_reset();
 for (uint32_t r = 0; r < 0x2000; r++) if (kept(r)) codec[r] = keep[r];
}
static void codec_power() {
 const bool power = (l18 & 0xc0) == 0xc0, reset_off = pins_read(regs, 0xa0) & 1, now = power && reset_off;
 static bool had, was_off = true; static bool asleep_;
 assert(!power || had || !reset_off || (asleep_ && jack_allowed));             /* the supply rises with the reset held, but for a codec that sleeps */
 if (now && !awake) { reset_off_us = now_us; said_started = false; if (!asleep_) { codec_reset(); clamp_was = true; } asleep_ = false; }
 if (!now) { if (awake && reset_off && jack_allowed && watching()) { core_off(); asleep_ = true; } else if (!reset_off || !asleep_) { codec_reset(); asleep_ = false; } selected = false; }
 had = power; (void)was_off;
 awake = now;
}
static void spi_edges(uint32_t was, uint32_t is) {                            /* the four wires, before and after a write */
 const bool cs = (is >> 7) & 1, cs_was = (was >> 7) & 1, clk = (is >> 4) & 1, old = (was >> 4) & 1;
 if (!awake) return;                                                          /* in reset it hears nothing */
 static unsigned before; static bool garbled;                                /* wires that carry the slow clock only (round 161) */
 if (clk != old) { garbled = garbled || (wrong.slow_only && waits == before); before = waits; }
 if (garbled) { miso = 1; if (!cs) return; garbled = selected = false; return; }
 if (cs) {
  if (!cs_was && !selected) deaf++;                                           /* a word whose beginning it never saw */
  if (selected && clocks == 80 && !(shifted_hi >> 31)) { assert(shifted_hi >= 0x3000 && shifted_hi < 0x3200); fixes32 += (uint32_t)shifted; selected = false; return; }
  assert(!selected || (clocks >= 64 && clocks % 16 == 0));
  selected = false; return;
 }
 if (cs_was) { assert(!clk); selected = true; clocks = 0; shifted = 0; shifted_hi = 0; miso = 1; return; }
 if (!selected) return;
 if (clk && !old) {
  assert(((was >> 5) & 1) == ((is >> 5) & 1));                                /* the data stands when the clock rises */
  shifted = shifted << 1 | ((is >> 5) & 1); clocks++;
  if (clocks == 32) shifted_hi = (uint32_t)shifted;
  /* more words after the first are the next registers' */
  const uint32_t word = (clocks - 48) / 16;
  if (clocks >= 48 && clocks % 16 == 0) answer = shifted_hi >> 31 ? codec_get((shifted_hi & 0x7fffffff) + word) : 0;
  if (clocks >= 64 && clocks % 16 == 0 && shifted_hi < 0x3000) codec_put(shifted_hi + word - 1, (uint16_t)shifted);
 }
 if (!clk && old && clocks >= 48) miso = (answer >> (15 - clocks % 16)) & 1;
}

/* the ring: what the sound block writes goes to memory; the processor sees it when the cache was cleaned */
#define FENCE 4096u
#define RING 61440u
static uint8_t cpu[RING + FENCE + 64], shadow[RING + FENCE], dram[RING + FENCE]; static bool given_out; static unsigned freed;
static unsigned allocs, no_memory;
static const uint64_t ring_pa = 0xe0000000u;
static uint8_t *ring_va() { return (uint8_t *)(((uintptr_t)cpu + 63) & ~(uintptr_t)63); }
/* the headphones' ring: what the processor wrote reaches memory when the cache is cleaned; RDMA1 reads memory */
#define RING1 61440u
static uint8_t cpu1[RING1 + 64], dram1[RING1]; static const uint64_t ring1_pa = 0xe1000000u; static bool given_out1;
static uint8_t *ring1_va() { return (uint8_t *)(((uintptr_t)cpu1 + 63) & ~(uintptr_t)63); }
static void *b2l_aud_dma_alloc(size_t len, int32_t **va, uint64_t *pa) {
 if (len == RING1) { assert(!given_out1 && jack_allowed); given_out1 = true; *va = (int32_t *)(void *)ring1_va(); *pa = ring1_pa; return ring1_va(); }
 assert(len == RING + FENCE && !given_out); allocs++;
 if (no_memory) { no_memory--; return NULL; }
 given_out = true; *va = (int32_t *)(void *)ring_va(); *pa = ring_pa; return ring_va();
}
static void b2l_aud_dma_free(void *) { freed++; }
static void b2l_aud_dma_clean(int32_t *va, size_t len) {
 if ((uint8_t *)va >= ring1_va() && (uint8_t *)va < ring1_va() + RING1) {
  const size_t at = (size_t)((uint8_t *)va - ring1_va()); assert(at + len <= RING1); memcpy(dram1 + at, va, len); return;
 }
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
static bool headset_plays() {
 return awake && plug == 2 && fll_locked() && (codec[0x101] & 0x40) && bias2() && (codec[0x300] & 2) && (codec[0x310] & 0x88fe) == 0x80a0 && (codec[0x311] & 0x61ff) == 0x4079;
}
/* what the top one gave when the main one gave this */
static int16_t top_beside(int16_t main) { return sample_top((uint16_t)((uint16_t)(main - 1) * 0xaaabu)); }
static bool mic_plays(bool top) {                                              /* the whole chain, link by link */
 const unsigned at = top ? 8 : 0;
 return !(top ? wrong.no_top : wrong.no_main) && (codec[0x300] & (top ? 0x80 : 0x20)) && (codec[0x21c] & (top ? 0x30 : 3)) == (top ? 0x30 : 3) &&
     (codec[0x320 + at] & 0x9800) == 0x8800 && (codec[0x322 + at] & 0x700) == 0x500 && !(codec[0x321 + at] & 0x100);
}
static int16_t slot(uint16_t source, uint64_t k) {
 if (source == 0x14) return mic_plays(false) ? wrong.main_still ? -3 : sample(k) : 0;
 if (source == 0x10) return headset_plays() ? (int16_t)(uint16_t)(k * 7 + 5) : 0;
 if (source == 0x16) return mic_plays(true) ? wrong.top_still ? 0 : wrong.one_signal ? sample(k) : sample_top(k) : 0;
 return 0;
}
static bool codec_plays() {
 return awake && ((input_on() && (mic_plays(false) || mic_plays(true)) && (codec[0x218] & 0x81eb) == 0x8061) || headset_plays()) && codec[0x30c] == 3 && codec[0x309] == 0x24 && (codec[0x519] & 3) == 3 && (codec[0x102] & 0x1f) == 3 &&
     (codec[0x101] & 0x870f) == 0x0404 && !(codec[0x500] & 0x20) && codec[0x504] == 2 && codec[0x506] == 32 && codec[0x507] == 0x1010 &&
     codec[0x508] == 0x1010 && (codec[0x1708] & 0x63ff) == 0x6000 && (codec[0x170a] & 0x63ff) == 0x6000 && (codec[0x170c] & 0x63ff) == 0x6000 &&
     (codec[0x170e] & 0x63ff) == 0x6000 && (codec[0x213] & 0x7e0) == 0x480;
}
static bool capture_plays() {
 return (at(X, 0x3100) & 1) && (at(X, 0x500) & 0x1e) == 0x16 && at(X, 0x504) == 0x0984f000 && (at(X, 0x44) & 0xf) == 8 &&
     !(at(X, 0x300) & 0x90) && ((at(X, 0x328) >> 20) & 0x3ff) == 32 && (at(X, 0x38) & 4) && (at(PINS, 0) & 0xffff0) == 0x22220 &&
     (at(PINS, 8) & 0xffff0) == 0x11110 && !(at(CMU, 0x100c) & 1) && (at(CMU, 0x182c) & 0x1ff) == 383 &&
     (at(X, 0x3100) & 0x007f3f20) == 0x400920 && (at(X, 0x3110) & 0xfff0) == 3840 && (at(X, 0x3118) & 0xffffff) == 0x800000;
}
/* the headphones: from the ring in memory to the plug, link by link */
static bool rdma_never, rdma_goes_on; static bool rdma_runs; static uint64_t rdma_us, rdma_frames; static uint32_t rdma_at;
static int16_t out_l[1 << 20], out_r[1 << 20]; static uint32_t out_n; static bool to_the_ear;
static bool rdma_plays() {
 return (at(X, 0x1100) & 1) && (at(X, 0x500) & 0x1d) == 0x15 && at(X, 0x504) == 0x0984f000 && !(at(X, 0x200) & 0x3e0) && ((at(X, 0x204) >> 12) & 7) == 1 &&
     (at(X, 0x40) & 0xf) == 2 && ((at(X, 0x224) >> 20) & 0x3ff) == 32 && ((at(X, 0x224) >> 4) & 0x3ff) == 32 && (at(X, 0x38) & 4) && (at(PINS, 0) & 0xffff0) == 0x22220 &&
     !(at(CMU, 0x100c) & 1) && (at(CMU, 0x182c) & 0x1ff) == 383 && (at(X, 0x1100) & 0x007f3f20) == 0x400920 && (at(X, 0x1110) & 0xfff0) == 3840 && (at(X, 0x1118) & 0xffffff) == 0x800000 && !rdma_never;
}
static bool ear() {
 return awake && plug && fll_locked() && (codec[0x101] & 0x40) && (codec[0x400] & 12) == 12 && (codec[0x51a] & 3) == 3 && codec[0x690] == 0x20 && codec[0x698] == 0x21 &&
     (codec[0x691] & 0xfe) == 0x80 && (codec[0x699] & 0xfe) == 0x80 && !(codec[0x419] & 0x100) && !(codec[0x41d] & 0x100) && (codec[0x41a] & 7) == 1 &&
     codec[0x504] == 2 && codec[0x506] == 32 && codec[0x508] == 0x1010 && !(codec[0x500] & 0x20) && codec[0x412] == 5 && codec[0x460] == 0xc21 && (codec[0x2c8] & 15) == 3;
}
static void rdma_moved() {
 if (!rdma_plays()) { rdma_runs = false; return; }
 assert(at(X, 0x500) & 1);
 if (!rdma_runs) { rdma_runs = true; rdma_us = now_us; }
 const uint64_t n = (now_us - rdma_us) * 48 / 1000; rdma_us += n * 1000 / 48;
 to_the_ear = ear();
 for (uint64_t i = 0; i < n; i++, rdma_frames++) {
  int16_t f[2]; memcpy(f, dram1 + rdma_at, 4); rdma_at = (rdma_at + 4) % RING1;
  if (to_the_ear && out_n < (1u << 20)) { out_l[out_n] = f[0]; out_r[out_n++] = f[1]; }
 }
}
static void moved() {
 rdma_moved();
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
 assert(k >= PMU && k <= ALIVE && ((uintptr_t)b & 0xffffff) == 0x1000);
 if (k == ALIVE) { assert(jack_allowed && off == 0x44); return 0xfb | (line_low() ? 0 : 4); }
 if (k == CMU0 || k == P0) assert((at(TOP, 0x20bc) & (3u << 20)) != 1u << 20);  /* a shut clock stops the bus */
 if (k == P0) assert((at(CMU0, 0x2018) & (3u << 20)) != 1u << 20 && (at(CMU0, 0x3008) & 3));
 if (k >= CMU) assert((at(PMU, 0x1904) & 1) && (at(TOP, 0x201c) & (3u << 20)) != 1u << 20);
 if (k == X) assert((at(CMU, 0x2010) & (3u << 20)) != 1u << 20 && (at(CMU, 0x3020) & 3));
 if (k == PINS) assert((at(CMU, 0x205c) & (3u << 20)) != 1u << 20 && (at(CMU, 0x304c) & 3));
 moved();
 if (k == P0 && (off == 4 || off == 0xa4)) return pins_read(regs, off - 4);
 if (k == X && off == 0x1130) {
  const bool busy = ((at(X, 0x1100) & 1) && !rdma_never) || rdma_goes_on;
  const uint32_t period = rdma_at / 3840 * 3840;
  return (busy ? 1u << 31 : 0) | (period >> 4) << 12 | (rdma_at - period);
 }
 if (k == X && off == 0x3130) {
  const bool busy = ((at(X, 0x3100) & 1) && !wrong.wdma_never) || (wrong.wdma_goes_on && made);
  const uint32_t period = wdma_at / 3840 * 3840;
  return (busy ? 1u << 31 : 0) | (period >> 4) << 12 | (wdma_at - period);
 }
 return at(k, off);
}
static void b2l_aud_wr(volatile uint8_t *b, uint32_t off, uint32_t v) {
 const uint32_t reads = b2l_aud_rd(b, off == 0x3130 || off == 0x1130 ? 0 : off);               /* the same clocks, the same rules */
 const int k = (int)((uintptr_t)b >> 24);
 const uint32_t was = at(k, off), changed = was ^ v, wired = pins_read(regs, 0);
 writes++;
 switch (k) {
 case PMU: assert(off == 0xa00); break;
 case P0:
  assert(off == 0 || off == 4 || off == 0xa0 || off == 0xa4);                 /* the bank's other pins are the sensor hub's and others' */
  assert(!(changed & ~(off == 0 ? 0xffff0000u : off == 4 ? 0xf0u : off == 0xa0 ? 0xfu : 1u)));
  if (off == 0 && ((v >> 16) & 0xffff) == 0x1011) assert(!awake || (jack_allowed && (pins_read(regs, 0) & 0x80)));             /* the pins turn round while the reset is held */
  break;
 case CMU: assert(off == 0x100c || off == 0x182c || off == 0x2020); break;
 case X:
  if (jack_allowed && (off == 0x40 || off == 0x200 || off == 0x204 || off == 0x224 || off == 0x294 || (off & ~0x1fu) == 0x1100)) {
   if (off == 0x40) assert(!(changed & ~0xfu));                                 /* the other bits are the loudspeaker's */
   if (off == 0x200) assert(!(changed & ~0x3e0u));
   if (off == 0x204) assert(!(changed & ~0x7000u));
   if (off == 0x1100 && (v & 1) && !(was & 1)) rdma_at = 0;
   break;
  }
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
 assert(!mic_lock.held && !jack_lock.held && type == 1 && reg == 0x57 && func < 2);
 now_us += 300;
 if (pmic_calls++ >= pmic_fail_from) return -1;
 if (func) {
  if ((*v & 63) > 40) return -1;                                              /* B2LMali.cpp's b2l_pmic_rw() */
  assert(*v == 0xe8 || !(*v & 0xc0));                                          /* on at 1.2 V, or off */
  if (*v == 0xe8) { ons++; assert(jack_allowed || letter == 'D' || letter == 'S' || letter == 'T'); }
  /* the first time ever that it all goes off, the disk still says "trying" */
  else if (ons == 1 && first_time) assert(letter == 'S' || letter == 'T');
  l18 = *v; codec_power();
 } else *v = l18;
 return 0;
}
static bool b2l_mic_thread_start(void) { threads++; return true; }
static unsigned jack_threads; static bool b2l_jack_thread_start(void) { jack_threads++; return true; }
/* the jack's two marks, iOS's keys, the display */
static char tries[256]; static bool tries_refused[2];
static void add(char *to, const char *what) { while (*to) to++; while ((*to++ = *what++)) { } }
static bool none_held() { return !hw_lock.held && !mic_lock.held && !jack_lock.held; }
extern "C" bool b2l_try_begin(const char *path) { assert(none_held()); const bool p = strstr(path, "phones"); add(tries, p ? "P" : "J"); return !tries_refused[p]; }
extern "C" void b2l_try_end(const char *path) { assert(none_held()); add(tries, strstr(path, "phones") ? "p" : "j"); }
extern "C" void b2l_sleep_end(const char *) {}
static char keys[256]; extern "C" void b2l_hid_key(int key, int down) { char t[4] = { (char)(down ? '+' : '-'), (char)('0' + key), 0, 0 }; add(keys, t); }
static int display_off; extern "C" int b2l_fb_display_is_off(void) { return display_off; }
static const uint8_t *b2l_aud_plan(uint32_t *length) { *length = 0; return nullptr; }        /* (no protection program here) */
static void b2l_aud_plan_free(const uint8_t *, uint32_t) { }
#include "B2LAudio.h"
static void b2l_aud_wake(struct b2l_aud_svc *) { }     /* (the loudspeaker plays nothing here) */
#include "B2LMic.h"
#include "B2LJack.h"
extern "C" vm_offset_t ml_io_map(vm_offset_t pa, vm_size_t) {
 for (int k = PMU; k <= ALIVE; k++) if (pa == (k == P0 ? B2L_AUD_PERIC0_PIN_PA : places[k])) return ((vm_offset_t)k << 24) + 0x1000;
 assert(!"mapped"); return 0;
}

/* ---- iOS and the thread, by turns ---- */
static char letters[64]; static unsigned written, marks_read; static bool disk_full;
static char mark_read(void) { assert(!mic_lock.held); marks_read++; return letter; }
static int mark_write(char s) { assert(!mic_lock.held); if (disk_full) return 0; letter = s; letters[written++] = s; letters[written] = 0; return 1; }
static uint64_t next_look, jack_next; static bool asleep, jack_asleep = true;
static void jack_look(void) {                                                  /* the jack's thread, one turn */
 jack_woken = 0;
 IOLockLock(&jack_lock);
 const uint32_t ms = b2l_jack_step(&b2l_jack, &b2l_mic);
 IOLockUnlock(&jack_lock);
 assert(none_held());
 jack_asleep = ms == 0; jack_next = now_us + ms * 1000u;
}
static void look(void) {                                                       /* the thread's loop, one turn */
 IOLockLock(&mic_lock);
 const uint32_t ms = b2l_mic_step(&b2l_mic);
 IOLockUnlock(&mic_lock);
 asleep = ms == 0; next_look = now_us + ms * 1000u; woken = 0;
}
static void line_seen() { if (line_wakes && jack_threads && jack_allowed) b2l_jack_line(line_low()); }    /* B2LInput.cpp's look, during a wait of the driver's */
static void pass(uint64_t us) {
 const uint64_t until = now_us + us;
 while (now_us < until) {
  if (woken || (!asleep && now_us >= next_look)) look();
  if (jack_threads && jack_allowed) {
   static uint64_t pins_us; if (now_us - pins_us >= (display_off ? 250000u : 8000u)) { pins_us = now_us; b2l_jack_line(line_low()); }       /* B2LInput.cpp */
   if (jack_woken || (!jack_asleep && now_us >= jack_next)) jack_look();
  }
  if (now_us < until) { now_us += 250; moved(); }
 }
}
static int16_t pair[2 * 4096], heard[4096], heard2[4096]; static uint64_t frames_heard, reads_empty; static bool has_last; static uint16_t last_value;
static uint32_t jumps;
static uint32_t kind;                                                          /* 0 the phone's microphones, 1 the headset's */
static bool hear(uint32_t n) {
 const uint32_t ready = b2l_mic_ready(n, kind);
 assert(ready == 0 || ready == n);
 uint32_t got = 0;
 while (got < ready) { const uint32_t k = b2l_mic_take(pair + 2 * got, ready - got < 256 ? ready - got : 256, kind); assert(k); got += k; }
 for (uint32_t i = 0; i < got; i++) { heard[i] = pair[2 * i]; heard2[i] = pair[2 * i + 1]; }
 if (!ready) { reads_empty++; return false; }
 for (uint32_t i = 0; i < n && !quiet; i++) {
  if (has_last && (uint16_t)heard[i] != (uint16_t)(last_value + (kind ? 7 : 3))) jumps++;
  last_value = (uint16_t)heard[i]; has_last = true;
 }
 frames_heard += n; return true;
}
static void forget(void) { frames_heard = reads_empty = 0; has_last = false; jumps = 0; }
static uint32_t whole(const struct blocks &a) {                               /* what must be as it was found */
 uint32_t bad = 0;
 for (int k = PMU; k <= PINS; k++) for (uint32_t o = 0; o < 0x4000; o += 4) {
  if (k == X && (o & ~0xffu) == 0x3100) { bad += o == 0x3100 && (at(k, o) & 1); continue; }     /* WDMA1's own, off */
  if (k == X && jack_allowed && (o & ~0xffu) == 0x1100) { bad += o == 0x1100 && (at(k, o) & 1); continue; }
  if (k == P0 && (o == 4 || o == 0xa4)) { bad += pins_read(regs, o - 4) != pins_read(a, o - 4); continue; }
  if (at(k, o) != a.r[k][o / 4]) { bad++; printf("%d %x: %08x was %08x\n", k, o, at(k, o), a.r[k][o / 4]); }
 }
 return bad;
}
static void boot_as(char left) {                                              /* the letter the last boot left on the disk */
 b2l_mic_slow = false; memset(&regs, 0, sizeof regs); memset(&wrong, 0, sizeof wrong); memset((void *)&b2l_mic, 0, sizeof b2l_mic); memset(locks, 0, sizeof locks); locks_made = 0;
 { static const struct b2l_jack fresh = { .key = -1, .key_seen = -1 }; memcpy((void *)&b2l_jack, (const void *)&fresh, sizeof fresh); }
 plug = 0; button = -1; raw_late = 0; jack_allowed = line_stuck = line_wakes = no_line = no_bias = deaf_watch = rdma_never = rdma_goes_on = rdma_runs = given_out1 = false; jack_asleep = true; jack_woken = jack_threads = 0; out_n = 0; kind = 0;
 tries[0] = keys[0] = 0; tries_refused[0] = tries_refused[1] = false; display_off = 0; arg_jack = -1; fixes32 = 0; memset((void *)&b2l_aud_svc, 0, sizeof b2l_aud_svc);
 at(PMU, 0x1904) = 1; at(PMU, 0x1920) = 0x800; at(PMU, 0xa00) = 0x1; at(TOP, 0x201c) = 0; at(TOP, 0x20bc) = 0;
 at(CMU0, 0x2018) = 1u << 21; at(CMU0, 0x3008) = 1;
 at(P0, 0) = 0x00001234; at(P0, 4) = 0x0d; at(P0, 0xa0) = 0x10000001; at(P0, 0xa4) = 0xd6;       /* gpg1-0 low, as boot 150 found it */
 at(CMU, 0x120) = 0xa02d0110; at(CMU, 0x12c) = 0x5eff; at(CMU, 0x1800) = 1; at(CMU, 0x2010) = 1u << 21; at(CMU, 0x3020) = 1;
 at(CMU, 0x205c) = 1u << 21; at(CMU, 0x304c) = 1; at(CMU, 0x182c) = 0; at(CMU, 0x100c) = 1; at(CMU, 0x2020) = 1u << 20;
 at(X, 0x10) = 1; at(X, 0x14) = 1; at(X, 0x38) = 8; at(X, 0x44) = 0x0f00; at(X, 0x300) = 0x90; at(X, 0x500) = 0x01000010; at(X, 0x328) = 0;
 at(X, 0x504) = 0; at(X, 0x3100) = 0; at(X, 0x40) = 0x120; at(X, 0x204) = 0x2020; at(X, 0x224) = 0;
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
static void listens(void) { prepared(); assert(b2l_mic_open(0) == 0); }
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
 b2l_mic_close(0); pass(2000000);
 assert(b2l_mic_open(0) == ENXIO); pass(2000000);
 assert(touches == t && pmic_calls == p && now_us - from < 11000000);
}
/* Something is missing: said once, nothing written, no mark, not counted, asked again and again and not too often, for as
 * long as iOS listens and no longer; at once when it opens the device anew. When it is there, it starts, and with the mark. */
static void waits_for(const char *why, void (*there)(void)) {
 listens(); pass(30000000);
 assert(said(why) == 1 && !writes && !pmic_calls && !written && !b2l_mic.dead && !b2l_mic.fails && !hear(512) && allocs <= 10);
 b2l_mic_close(0);
 { const unsigned t = touches, n = allocs; pass(7000000); assert(touches == t && allocs == n && asleep); }
 assert(b2l_mic_open(0) == 0); pass(10000); assert(said(why) == 2 && !writes);
 pass(12000000); b2l_mic_close(0); pass(100000); assert(b2l_mic_open(0) == 0); pass(10000); assert(said(why) == 3 && !writes);
 there(); found = regs; pass(1000000 + 700000);
 assert(hear(512) && !strcmp(letters, "S") && !b2l_mic.fails && !deaf);
 b2l_mic_close(0); pass(700000); assert(whole(found) == 0 && l18 == 0x28 && !strcmp(letters, "SD") && said(why) == 3);
}
static struct { int b; uint32_t o, was; } gate;
static void gate_opens(void) { at(gate.b, gate.o) = gate.was; }

'''
