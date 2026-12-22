#!/usr/bin/env python3
"""Round 130: both speakers, at the levels Android gives their amplifiers.

B2LAudio.h's service for iOS, compiled as it is, on two made-up CS35L40 behind
a made-up bus: the two wires of the bit-banged I2C are followed edge by edge,
so every register the service reads or writes goes through the driver's own
code. What is looked at:

- the plug-in's first channel reaches slot 1 (the bottom speaker's amplifier)
  and its second slot 0 (the earpiece's), no longer their half sum;
- both amplifiers go up with the boost converter on and the volume at 0 dB,
  follow iOS's volume, and go down to what the set-up left;
- an error of the top one puts the top one out, alone, and an error of a boost
  converter leaves the converters off afterwards;
- the three boot arguments give back one speaker, no boost, a lower ceiling;
- the board's settings (class H, noise gate, battery limiter) are the ones of
  the device tree and of Android's mixer, and the gain is Android's 17.
"""
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
ARM = ROOT / "xnu-overlay/iokit/Kernel/arm"
kernel = (ARM / "B2LAudio.h").read_text(encoding="utf-8")
assert "#define B2L_AUD_GAIN            17u" in kernel
assert 'PE_parse_boot_argn("b2l_audio_top"' in kernel and 'PE_parse_boot_argn("b2l_audio_boost"' in kernel
# round 131: the top speaker's amplifier plays only when its own trims were applied, as the bottom one's always had to be
assert "s->amps = top && b2l_aud_top_trimmed ? 3u : 1u;" in kernel and "b2l_aud_top_trimmed = otp[1];" in kernel
# the check at boot stays silent and from the battery: its own table, not the service's
assert kernel.count("{ 0x02018, 0x31, 0x01 } };") == 1

TEST = r'''
#include <cstdint>
#include <cstddef>
#include <cstdio>
#include <cstdarg>
#include <cstring>
#include <cassert>
#define B2L_AUDIO_HOST_TEST
typedef uintptr_t vm_offset_t; typedef size_t vm_size_t;
typedef int IOSimpleLock; static IOSimpleLock the_lock; static int locked;
static IOSimpleLock *IOSimpleLockAlloc(void) { return &the_lock; }
static void IOSimpleLockLock(IOSimpleLock *) { assert(!locked); locked = 1; }
static void IOSimpleLockUnlock(IOSimpleLock *) { assert(locked); locked = 0; }
static void IODelay(unsigned) {}
static char logged[1 << 16];
extern "C" void b2l_diag_record(const char *f, ...) {
 va_list a; va_start(a, f); size_t n = strlen(logged);
 if (n > sizeof(logged) - 700) n = 0;
 int k = vsnprintf(logged + n, sizeof(logged) - n, f, a); va_end(a); assert(k > 0 && k < 640);
}
static uint32_t arg_max = ~0u, arg_top = ~0u, arg_boost = ~0u, arg_gain = ~0u;
static bool PE_parse_boot_argn(const char *n, void *v, int size) {
 const uint32_t *from = !strcmp(n, "b2l_audio_max") ? &arg_max : !strcmp(n, "b2l_audio_top") ? &arg_top :
     !strcmp(n, "b2l_audio_boost") ? &arg_boost : !strcmp(n, "b2l_audio_gain") ? &arg_gain : NULL;
 if (from == NULL || *from == ~0u) return false;
 assert(size == 4); memcpy(v, from, 4); return true;
}
extern "C" vm_offset_t ml_io_map(vm_offset_t, vm_size_t) { return 0; }
static void *b2l_aud_dma_alloc(size_t, int32_t **, uint64_t *) { return NULL; }
static void b2l_aud_dma_free(void *) {}
static void b2l_aud_dma_clean(int32_t *, size_t) {}

/* ---- two amplifiers on two wires ---- */
#define REGS 64
struct amp { uint32_t reg[REGS], value[REGS]; unsigned used, writes; bool gone; uint32_t released; };
static struct amp amps[2];
static uint32_t *amp_reg(struct amp *a, uint32_t r) {
 for (unsigned i = 0; i < a->used; i++) if (a->reg[i] == r) return &a->value[i];
 assert(a->used < REGS); a->reg[a->used] = r; a->value[a->used] = 0; return &a->value[a->used++];
}
static uint32_t amp_get(unsigned n, uint32_t r) { return *amp_reg(&amps[n], r); }
static void amp_write(struct amp *a, uint32_t r, uint32_t v) {
 uint32_t *at = amp_reg(a, r);
 a->writes++;
 if (r == 0x10010) { *at &= ~v; return; }                 /* IRQ1_STATUS1: a one written clears */
 if (r == 0x02014) {                                       /* PWR_CTRL1: GLOBAL_EN */
  uint32_t *irq = amp_reg(a, 0x10010);
  if ((v & 1) && !(*at & 1)) *irq |= 1u << 24;             /* PUP_DONE */
  if (!(v & 1) && (*at & 1)) *irq |= 1u << 23;             /* PDN_DONE */
 }
 if (r == 0x02034) a->released |= v;
 *at = v;
}
static uint8_t pins[0x200];             /* PERIC1's pin bank: only gph0's CON is kept */
static bool scl = true, sda_master = true, slave_low;
static int state, bits, index_, chosen = -1; static bool reading, acked; static uint32_t shift, reg_at, data, tx;
enum { IDLE, ADDRESS, WRITING, READING };
static void bus_edges(uint32_t con) {
 const bool new_scl = ((con >> 24) & 0xf) != 1, new_sda = ((con >> 28) & 0xf) != 1;
 const bool was_scl = scl, was_sda = sda_master;
 scl = new_scl; sda_master = new_sda;
 if (was_scl && new_scl && was_sda != new_sda) {           /* the data wire moved with the clock high */
  if (!new_sda) { state = ADDRESS; bits = 0; shift = 0; slave_low = false; }         /* start */
  else { state = IDLE; slave_low = false; }                                         /* stop */
  return;
 }
 if (state == IDLE || was_scl == new_scl) return;
 if (new_scl) {                                             /* rising: a bit is taken */
  if (state == READING) { if (bits == 8) acked = !new_sda; bits++; return; }
  if (bits < 8) shift = (shift << 1) | (new_sda ? 1 : 0);
  bits++;
  return;
 }
 if (state == READING) {                                    /* falling, the amplifier talks */
  if (bits < 8) slave_low = !((tx >> (7 - bits)) & 1);
  else if (bits == 8) slave_low = false;                    /* the master's turn to acknowledge */
  else { bits = 0; index_++; tx = (data >> (24 - 8 * (index_ & 3))) & 0xff; slave_low = acked && index_ < 4 ? !((tx >> 7) & 1) : false;
         if (!acked || index_ >= 4) state = IDLE; }
  return;
 }
 if (bits == 8) {                                           /* falling after a whole byte: acknowledge or not */
  bool ack = false;
  const uint8_t byte = (uint8_t)shift;
  if (state == ADDRESS) {
   const int n = (byte >> 1) == 0x40 ? 0 : (byte >> 1) == 0x41 ? 1 : -1;
   ack = n >= 0 && !amps[n].gone;
   if (ack) { chosen = n; reading = byte & 1; if (!reading) index_ = 0; }
  } else if (state == WRITING) {
   ack = true;
   if (index_ < 4) reg_at = (index_ ? reg_at << 8 : 0) | byte; else data = (index_ > 4 ? data << 8 : 0) | byte;
   if (++index_ == 8) amp_write(&amps[chosen], reg_at, data);
  }
  slave_low = ack;
  if (!ack) state = IDLE;
 } else if (bits == 9) {                                    /* falling after the acknowledge */
  slave_low = false; bits = 0; shift = 0;
  if (state == ADDRESS) {
   state = reading ? READING : WRITING;
   if (reading) { data = *amp_reg(&amps[chosen], reg_at); index_ = 0; tx = data >> 24; slave_low = !((tx >> 7) & 1); }
  }
 }
}
static uint8_t abox[0x2000];
static uint32_t b2l_aud_rd(volatile uint8_t *b, uint32_t off) {
 uint32_t v;
 if (b == pins && off == 0x0e4) return (scl ? 1u << 6 : 0) | (sda_master && !slave_low ? 1u << 7 : 0);
 memcpy(&v, (const uint8_t *)b + off, 4); return v;
}
static void b2l_aud_wr(volatile uint8_t *b, uint32_t off, uint32_t v) {
 memcpy((uint8_t *)b + off, &v, 4);
 if (b == pins && off == 0x0e0) bus_edges(v);
}
#include "B2LAudio.h"

static int32_t ring[4 * B2L_AUD_RING_FRAMES];
static void rdma_at(uint32_t frame) {                       /* where the ABOX says it is reading */
 const uint32_t p = frame * 16, off = p - p % B2L_AUD_PERIOD_BYTES;
 const uint32_t st = 1u << 31 | (off >> 4) << 12 | (p - off);
 memcpy(abox + B2L_AUD_X_RDMA0 + 0x30, &st, 4);
 assert(b2l_aud_rpos(abox) == frame);
}
static struct b2l_aud_bus bus;
static bool top_trimmed = true;         /* what amp-otp said of rcv@41 */
static void boot(void) {
 memset(&b2l_aud_svc, 0, sizeof(b2l_aud_svc)); memset(amps, 0, sizeof(amps)); memset(ring, 0, sizeof(ring));
 memset(pins, 0, sizeof(pins)); scl = sda_master = true; slave_low = false; state = IDLE; logged[0] = 0;
 bus.p1 = pins; bus.stuck = false;
 for (unsigned a = 0; a < 2; a++) {      /* as A3 leaves them: muted, output stage and boost off, the chip's own gain */
  *amp_reg(&amps[a], 0x06000) = 0x4cfu << 3; *amp_reg(&amps[a], 0x02018) = 0; *amp_reg(&amps[a], 0x06c04) = 19u << 5 | 0x13;
  *amp_reg(&amps[a], 0x02024) = 0x10; *amp_reg(&amps[a], 0x03804) = 1;
 }
 rdma_at(100);
 b2l_aud_top_trimmed = top_trimmed;
 assert(b2l_aud_svc_start(&bus, abox, ring));
}
static void play(int16_t bottom, int16_t top, unsigned frames) {
 static int16_t lr[2 * 512];
 assert(frames <= 512);
 for (unsigned i = 0; i < frames; i++) { lr[2 * i] = bottom; lr[2 * i + 1] = top; }
 assert(b2l_audio_sink(lr, frames, frames) == frames);
}
/* one cycle of the HAL, as /dev/hakios-audio hands it over: pieces of 256 frames.  The frames lost. */
static uint32_t cycle(unsigned frames) {
 static const int16_t lr[2 * 256] = { 0 };
 const uint64_t lost = b2l_aud_svc.lost;
 for (unsigned left = frames; left != 0;) { const unsigned n = left < 256 ? left : 256; b2l_audio_sink(lr, n, left); left -= n; }
 return (uint32_t)(b2l_aud_svc.lost - lost);
}
/* iOS starts a sound: a cycle, the second 1422 frames (30 ms) after it, then one a cycle for two seconds */
static uint32_t start_of_sound(unsigned frames) {
 uint32_t at = 100, lost = 0;
 boot();
 lost += cycle(frames); at += 1422;
 for (unsigned i = 0; i < 96000 / frames; i++) { rdma_at(at % B2L_AUD_RING_FRAMES); lost += cycle(frames); at += frames; }
 assert(b2l_aud_svc.resyncs == 1);      /* and the RDMA never caught up */
 return lost;
}
static void steps(unsigned n) { for (unsigned i = 0; i < n; i++) b2l_aud_svc_step(&b2l_aud_svc); }
static bool is_up(unsigned a) { return (amp_get(a, 0x02014) & 1) != 0; }
static uint32_t volume(unsigned a) { return (amp_get(a, 0x06000) >> 3) & 0x7ff; }

int main(void) {
 struct b2l_aud_svc *s = &b2l_aud_svc;
 uint32_t v = 0;

 /* the bus itself: what is written is read back, by address, and an address nobody has is not acknowledged */
 boot();
 assert(!b2l_aud_write32(&bus, 0x40, 0x12345, 0xcafe0001u) && !b2l_aud_write32(&bus, 0x41, 0x12345, 0x80000002u));
 assert(!b2l_aud_read32(&bus, 0x40, 0x12345, &v) && v == 0xcafe0001u);
 assert(!b2l_aud_read32(&bus, 0x41, 0x12345, &v) && v == 0x80000002u);
 assert(b2l_aud_read32(&bus, 0x42, 0x12345, &v) == 1 && !bus.stuck);
 assert(!b2l_aud_upd(&bus, 0x41, 0x12345, 0xff, 0x7f, NULL) && amp_get(1, 0x12345) == 0x8000007fu);

 /* ---- both speakers, Android's levels ---- */
 boot();
 assert(s->amps == 3 && s->boost && s->max_below == 0);
 play(1000, -2000, 256);
 const uint32_t first = (100 + B2L_AUD_LEAD) % B2L_AUD_RING_FRAMES;
 assert(ring[4 * first] == -2000 * 65536 && ring[4 * first + 1] == 1000 * 65536 && !ring[4 * first + 2] && !ring[4 * first + 3]);
 assert(ring[4 * (first + 255) + 1] == 1000 * 65536 && ring[4 * (first + 256) + 1] == 0);
 assert(!is_up(0) && !is_up(1));
 steps(1);                                                  /* the bottom one first, as fast as before */
 assert(s->amp_on && is_up(0) && volume(0) == 0 && !is_up(1) && !s->top_on);
 steps(1);                                                  /* the top one a step later */
 assert(s->amp_on && s->top_on && !s->faults && !s->top_faults);
 for (unsigned a = 0; a < 2; a++) {
  assert(is_up(a));
  assert((amp_get(a, 0x02018) & 0x31) == 0x21);            /* AMP_EN, and the boost converter on */
  assert((amp_get(a, 0x04c00) & 0x7f) == 0x08);            /* the sound from the bus, not from a DSP nobody loaded */
  assert((amp_get(a, 0x0201c) & 0x10) && !(amp_get(a, 0x02024) & 0x10));
  assert(volume(a) == 0 && (amp_get(a, 0x06000) & 7) == 3);  /* 0 dB, with the ramp */
  assert(!amps[a].released);                               /* no fault yet: nothing to let go */
 }
 assert(strstr(logged, "ios-play amp=on amps=3 boost=1 vol=000") && strstr(logged, "ios-play top=on (rcv@41) boost=1 vol=000"));
 /* iOS's volume reaches both */
 b2l_audio_volume_set(80, 0); steps(1);
 assert(volume(0) == 0x7b0 && volume(1) == 0x7b0);
 b2l_audio_volume_set(0, 1); steps(1);
 assert(volume(0) == 0x4cf && volume(1) == 0x4cf);
 b2l_audio_volume_set(0, 0); steps(1);
 assert(volume(0) == 0 && volume(1) == 0);

 /* the top one's boost converter says an error: the top one goes, alone; no boost from the next time on */
 *amp_reg(&amps[1], 0x10010) |= 0x40;                      /* BST_OVP */
 play(1000, -2000, 64); steps(10);
 assert(s->amps == 1 && s->top_faults == 1 && !s->faults && !s->dead && s->amp_on && !s->boost && !s->top_on);
 assert(!is_up(1) && (amp_get(1, 0x02018) & 0x31) == 0 && volume(1) == 0x4cf);
 assert(is_up(0) && (amp_get(0, 0x02018) & 0x31) == 0x21 && volume(0) == 0);
 assert(strstr(logged, "ios-top-off amp-error value=00000040") && strstr(logged, "boost-off-until-reboot"));
 const unsigned top_writes = amps[1].writes;
 memset(ring, 0, sizeof(ring)); s->wvalid = false;
 play(1000, -2000, 64);
 for (unsigned i = 0; i < B2L_AUD_RING_FRAMES; i++) assert(ring[4 * i] == 0);     /* nothing for a speaker that is off */
 /* three seconds of silence: down, to what the set-up left */
 steps(320);
 assert(!s->amp_on && !is_up(0) && (amp_get(0, 0x02018) & 0x31) == 0 && volume(0) == 0x4cf);
 assert(amps[1].writes == top_writes);                     /* and the one that is out was left alone */
 /* sound again: the bottom one alone, from the battery, and what the fault latched let go first */
 play(500, 500, 64); steps(3);
 assert(s->amp_on && is_up(0) && (amp_get(0, 0x02018) & 0x31) == 0x01 && amps[0].released == 0x7e && !(amp_get(0, 0x02034) & 0x7e));
 assert(amps[1].writes == top_writes && !is_up(1));
 /* an error of the bottom one: everything down, as before this round */
 *amp_reg(&amps[0], 0x10010) |= 0x80000000u;               /* AMP_SHORT */
 steps(10);
 assert(!s->amp_on && s->faults == 1 && !s->dead && !is_up(0) && strstr(logged, "ios-fault amp-error value=80000000 faults=1"));

 /* the top amplifier not answering when the sound starts: the bottom one plays */
 boot();
 amps[1].gone = true;
 play(1000, 1000, 64); steps(2);
 assert(s->amp_on && s->amps == 1 && is_up(0) && s->top_faults == 1 && !s->faults && s->boost && !s->top_on);
 assert((amp_get(0, 0x02018) & 0x31) == 0x21 && volume(0) == 0 && strstr(logged, "ios-top-off amp-up value=00000001"));
 /* both playing, then silence: both down to what the set-up left */
 boot();
 play(1000, 1000, 64); steps(2);
 assert(is_up(0) && is_up(1) && s->top_on);
 steps(320);
 assert(!s->amp_on && !s->top_on && s->amps == 3);
 for (unsigned a = 0; a < 2; a++) assert(!is_up(a) && (amp_get(a, 0x02018) & 0x31) == 0 && volume(a) == 0x4cf);
 play(1000, 1000, 64); steps(2);                           /* and up again, with the boost: nothing was at fault */
 assert(is_up(0) && is_up(1) && (amp_get(1, 0x02018) & 0x31) == 0x21 && !amps[0].released && !amps[1].released);
 /* the bottom one not answering: a fault, nothing plays */
 boot();
 amps[0].gone = true;
 play(1000, 1000, 64); steps(3);
 assert(!s->amp_on && s->faults == 1 && !is_up(1) && amps[1].writes == 0);

 /* ---- round 137: the start of a sound is whole, long cycles or short (it lost 1170 frames of 4096) ---- */
 for (unsigned n = 1024; n <= 4096; n += 512) assert(start_of_sound(n) == 0);
 assert(b2l_aud_lead(256) == 2048 && b2l_aud_lead(1024) == 2048 && b2l_aud_lead(2048) == 2048 && b2l_aud_lead(4096) == 512);
 for (uint32_t n = 1; n < 20000; n++) assert(b2l_aud_lead(n) >= 512 && b2l_aud_lead(n) <= 2048 && b2l_aud_lead(n + 1) <= b2l_aud_lead(n));

 /* ---- the boot arguments: round 127 again ---- */
 arg_top = 0; arg_boost = 0; arg_max = 48;
 boot();
 assert(s->amps == 1 && !s->boost && s->max_below == 48);
 play(1000, -2000, 64); steps(3);
 assert(s->amp_on && is_up(0) && (amp_get(0, 0x02018) & 0x31) == 0x01 && volume(0) == 0x7d0);
 assert(!is_up(1) && amps[1].writes == 0);
 for (unsigned i = 0; i < B2L_AUD_RING_FRAMES; i++) assert(ring[4 * i] == 0);
 assert(strstr(logged, "ios-play amp=on amps=1 boost=0 vol=7d0"));
 arg_max = 900; boot(); assert(s->max_below == 816);
 arg_top = arg_boost = arg_max = ~0u;

 /* ---- round 131: an amplifier without its trims plays nothing; the bottom one is as it was ---- */
 top_trimmed = false;
 boot();
 assert(s->amps == 1 && s->boost && s->max_below == 0);
 play(1000, -2000, 64); steps(3);
 assert(s->amp_on && is_up(0) && (amp_get(0, 0x02018) & 0x31) == 0x21 && !s->top_on);
 assert(!is_up(1) && amps[1].writes == 0);
 for (unsigned i = 0; i < B2L_AUD_RING_FRAMES; i++) assert(ring[4 * i] == 0);
 top_trimmed = true;

 /* ---- the board's settings and the gain ---- */
 boot();
 for (unsigned a = 0; a < 2; a++) {
  *amp_reg(&amps[a], 0x06800) = 0xff000000u; *amp_reg(&amps[a], 0x0201c) = 0x10;
  assert(b2l_audio_amp_board(&bus, a) == 0);
  assert(amp_get(a, 0x06800) == 0xff0b0405u && amp_get(a, 0x06804) == 0x110 && amp_get(a, 0x06808) == 0x3f26);
  assert(amp_get(a, 0x06404) == 0x5206 && amp_get(a, 0x0201c) == 0x1010);
  assert(b2l_audio_amp_gain(&bus, a) == 0 && ((amp_get(a, 0x06c04) >> 5) & 0x1f) == 17 && (amp_get(a, 0x06c04) & 0x1f) == 0x13);
 }
 assert(strstr(logged, "amp-board rcv@41") && strstr(logged, "bst_vctrl=00000000/00000001 | as-android"));
 assert(strstr(logged, "starts at 19.5 dB, now 17.5 dB"));
 amps[1].gone = true;
 assert(b2l_audio_amp_board(&bus, 1) == 2);
 puts("PASS");
 return 0;
}
'''
with tempfile.TemporaryDirectory() as tmp:
    src, exe = Path(tmp) / "speakers.cpp", Path(tmp) / "speakers"
    src.write_text(TEST)
    subprocess.run(["clang++", "-std=c++17", "-g", "-Wall", "-Wextra", "-Wno-unused-function", "-Wno-unused-parameter",
                    "-fsanitize=address,undefined", "-I", str(ARM), str(src), "-o", str(exe)], check=True)
    run = subprocess.run([str(exe)], capture_output=True, text=True, timeout=120)
    assert run.returncode == 0 and run.stdout.strip() == "PASS", run.stdout + run.stderr[-1500:]
print("test_audio_two_speakers: ok")
