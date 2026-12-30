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
- a clock wire held low for a moment costs one fault, not the speakers until
  the next boot: the amplifiers are muted and powered down all the same;
- with the ring silent and the amplifiers down the service has nothing to do
  until a write, and what is written then is played whole;
- the board's settings (class H, noise gate, battery limiter) are the ones of
  the device tree and of Android's mixer, and the gain is Android's 17.

Round 151, the protection program (b2l_amp_guard.h), with a made-up program
and tunings (tests/made_up_amp.py) and a made-up processor in each amplifier,
which takes orders only once it has every byte, its memories are open, it is on
and the amplifier too:

- it is loaded a piece a step while nothing plays, and a sound in the middle is
  played at once, straight, and the rest loaded after it;
- from then on the sound goes through it: told to go on once the amplifier is
  up, to pause before it goes down; iOS's volume is in the samples;
- no answer, a wrong state, a program that stops, a bus that fails: that
  amplifier plays straight again until the next boot, the other as before;
- without a program, or with b2l_audio_dsp=0, all is as it was.
"""
from pathlib import Path
import importlib.util
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
ARM = ROOT / "xnu-overlay/iokit/Kernel/arm"
kernel = (ARM / "B2LAudio.h").read_text(encoding="utf-8")
assert "#define B2L_AUD_GAIN            17u" in kernel
assert 'PE_parse_boot_argn("b2l_audio_top"' in kernel and 'PE_parse_boot_argn("b2l_audio_boost"' in kernel
# round 131: the top speaker's amplifier plays only when its own trims were applied, as the bottom one's always had to be
assert "s->amps = top && b2l_aud_top_trimmed ? 3u : 1u;" in kernel and "b2l_aud_top_trimmed = otp[1];" in kernel
sys.dont_write_bytecode = True
sys.path.insert(0, str(ROOT / "tests"))
import made_up_amp as made
import test_amp_plan as slot        # its own checks run too: what is loaded here is what they pass
PLAN = slot.attach_amp.plan((made.wmfw(1),) * 2, (made.tuning(1), made.tuning(9)))
MEMORY = [slot.expected(made.wmfw(1), made.tuning(1)), slot.expected(made.wmfw(1), made.tuning(9))]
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
static void IODelay(unsigned us) { assert(us <= 1000); }      /* the service does not keep a processor busy for longer */
static unsigned slept;
static void IOSleep(unsigned ms) { assert(!locked); slept += ms; }
static char logged[1 << 16];
extern "C" void b2l_diag_record(const char *f, ...) {
 va_list a; va_start(a, f); size_t n = strlen(logged);
 if (n > sizeof(logged) - 700) n = 0;
 int k = vsnprintf(logged + n, sizeof(logged) - n, f, a); va_end(a); assert(k > 0 && k < 640);
}
static uint32_t arg_max = ~0u, arg_top = ~0u, arg_boost = ~0u, arg_gain = ~0u, arg_rest = ~0u, arg_dsp = ~0u, arg_nap = ~0u;
static bool PE_parse_boot_argn(const char *n, void *v, int size) {
 const uint32_t *from = !strcmp(n, "b2l_audio_max") ? &arg_max : !strcmp(n, "b2l_audio_top") ? &arg_top :
     !strcmp(n, "b2l_audio_boost") ? &arg_boost : !strcmp(n, "b2l_audio_gain") ? &arg_gain :
     !strcmp(n, "b2l_audio_rest") ? &arg_rest : !strcmp(n, "b2l_audio_nap") ? &arg_nap : !strcmp(n, "b2l_audio_dsp") ? &arg_dsp : NULL;
 if (from == NULL || *from == ~0u) return false;
 assert(size == 4); memcpy(v, from, 4); return true;
}
extern "C" vm_offset_t ml_io_map(vm_offset_t, vm_size_t) { return 0; }
static void *b2l_aud_dma_alloc(size_t, int32_t **, uint64_t *) { return NULL; }
static void b2l_aud_dma_free(void *) {}
static void b2l_aud_dma_clean(int32_t *, size_t) {}

/* ---- two amplifiers on two wires ---- */
#define REGS 160
struct amp { uint32_t reg[REGS], value[REGS]; unsigned used, writes; bool gone; uint32_t released; };
static struct amp amps[2];
static uint32_t *amp_reg(struct amp *a, uint32_t r) {
 for (unsigned i = 0; i < a->used; i++) if (a->reg[i] == r) return &a->value[i];
 assert(a->used < REGS); a->reg[a->used] = r; a->value[a->used] = 0; return &a->value[a->used++];
}
static uint32_t amp_get(unsigned n, uint32_t r) { return *amp_reg(&amps[n], r); }
/* the processor of each: its memories as they lie packed (X, Y, P one after the other), and what it has been through */
#include "plan.h"
static struct dsp {
 uint8_t memory[0x3000 + 0x1800 + 0x5000]; bool on, open, mute, lost; unsigned key, factory; uint32_t stop_at;
 unsigned went, paused, refused, transfers, longest;
} dsps[2];
static uint32_t *amp_reg(struct amp *a, uint32_t r);
static uint8_t *dsp_at(struct dsp *d, uint32_t r) {
 if (r >= 0x02000000 && r < 0x02003000) return d->memory + (r - 0x02000000);
 if (r >= 0x02c00000 && r < 0x02c01800) return d->memory + 0x3000 + (r - 0x02c00000);
 if (r >= 0x03800000 && r < 0x03805000) return d->memory + 0x4800 + (r - 0x03800000);
 return NULL;
}
/* a word of 24 bits through the other view: bit by bit, from the packed three registers */
static bool dsp_word(struct dsp *d, uint32_t r, uint32_t *v, bool write) {
 const bool x = r >= 0x02800000 && r < 0x02804000, y = r >= 0x03400000 && r < 0x03402000;
 if (!x && !y) return false;
 const uint32_t word = (r & 0x3fff) / 4;
 uint8_t *g = d->memory + (y ? 0x3000 : 0) + word / 4 * 12;
 if (!write) *v = 0;
 for (unsigned bit = 0; bit < 24; bit++) {
  const unsigned at = word % 4 * 24 + bit; uint8_t *b = &g[at / 32 * 4 + 3 - at % 32 / 8]; const uint8_t m = (uint8_t)(1u << at % 8);
  if (write) *b = (uint8_t)((*b & ~m) | ((*v >> bit & 1) ? m : 0)); else if (*b & m) *v |= 1u << bit;
 }
 return true;
}
static uint32_t amp_read(unsigned n, uint32_t r) {
 struct dsp *d = &dsps[n];
 uint32_t v = 0;
 if (dsp_word(d, r, &v, false)) return d->lost ? 0 : v;
 const uint8_t *at = dsp_at(d, r);
 if (at) return (uint32_t)at[0] << 24 | at[1] << 16 | at[2] << 8 | at[3];
 return *amp_reg(&amps[n], r);
}
/* true: the register was the processor's */
static bool dsp_write(unsigned n, uint32_t r, uint32_t v) {
 struct dsp *d = &dsps[n]; struct amp *a = &amps[n];
 if (dsp_word(d, r, &v, true)) { if (r >= 0x02800224 && r <= 0x02800230) { assert(d->on); d->factory++; } return true; }
 uint8_t *at = dsp_at(d, r);
 if (at) { assert(!d->on && !(*amp_reg(a, 0x02014) & 1)); at[0] = (uint8_t)(v >> 24); at[1] = (uint8_t)(v >> 16); at[2] = (uint8_t)(v >> 8); at[3] = (uint8_t)v; return true; }
 if (r == 0x02bc3140) { d->key = v == 0x5555 ? 1 : v == 0xaaaa && d->key == 1 ? 2 : 0; }
 if (r >= 0x02bc3000 && r < 0x02bc3060) assert(d->key == 2);                  /* the memory protection's own lock */
 if (r == 0x02bc1000 && (v & 1) && !d->on) {
  d->on = true;
  assert(!memcmp(d->memory, wanted[n], sizeof(d->memory)));                   /* every byte of the files */
  d->open = *amp_reg(a, 0x02bc3000) == 0xff && *amp_reg(a, 0x02bc3004) == 0xf && *amp_reg(a, 0x02bc3008) == ~0u && *amp_reg(a, 0x02bc305c) == ~0u &&
      *amp_reg(a, 0x02bc3048) == ~0u && d->key == 0;
  *amp_reg(a, 0x13004) = 1;                                                    /* it waits */
 }
 if (r == 0x13020) {                                                           /* an order */
  const bool hears = !(*amp_reg(a, 0x10914) & (1u << 20));
  if (!d->on || !d->open || !hears || d->mute || !(*amp_reg(a, 0x02014) & 1) || d->factory < 4 ||
      *amp_reg(a, 0x04c40) != 8 || *amp_reg(a, 0x04c44) != 8 || *amp_reg(a, 0x04c50) != 0x28) { d->refused++; return true; }
  if (v == 2) { *amp_reg(a, 0x13004) = d->stop_at == 1 ? 2 : 0; d->went++; } else if (v == 1) { *amp_reg(a, 0x13004) = 1; d->paused++; }
  *amp_reg(a, 0x10014) |= 1u << 21;                                            /* and it was taken */
 }
 return false;
}
static void amp_write(struct amp *a, uint32_t r, uint32_t v) {
 a->writes++;
 if (dsp_write((unsigned)(a - amps), r, v)) return;
 uint32_t *at = amp_reg(a, r);
 if (r == 0x10010 || r == 0x10014 || r == 0x10814) { *at &= ~v; return; }     /* IRQ1_STATUS1, 2, IRQ2_STATUS2: a one written clears */
 if (r == 0x02014) {                                       /* PWR_CTRL1: GLOBAL_EN */
  uint32_t *irq = amp_reg(a, 0x10010);
  if ((v & 1) && !(*at & 1)) *irq |= 1u << 24;             /* PUP_DONE */
  if (!(v & 1) && (*at & 1)) *irq |= 1u << 23;             /* PDN_DONE */
 }
 if (r == 0x02034) a->released |= v;
 *at = v;
}
static uint8_t pins[0x200];             /* PERIC1's pin bank: gph0's CON, and what its data register was last told (its latch) */
static bool scl = true, sda_master = true, slave_low;
static int state, bits, index_, chosen = -1; static bool reading, acked; static uint32_t shift, reg_at, data, tx;
static unsigned clock_held, data_held;  /* a clock that reads low so many times, data held low for so many clocks */
static unsigned refuse_at;              /* so many bytes from now one is not acknowledged */
enum { IDLE, ADDRESS, WRITING, READING };
static void bus_edges(uint32_t con) {
 uint32_t latch; memcpy(&latch, pins + 0x0e4, 4);
 const bool drives_scl = ((con >> 24) & 0xf) == 1, drives_sda = ((con >> 28) & 0xf) == 1;
 assert(!(drives_scl && (latch >> 6 & 1)) && !(drives_sda && (latch >> 7 & 1)));     /* nobody ever drives a wire of this bus high */
 const bool new_scl = !drives_scl && !clock_held, new_sda = !drives_sda;
 const bool was_scl = scl, was_sda = sda_master;
 if (new_scl && !was_scl && data_held) data_held--;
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
   if (++index_ == 8) {                                    /* and the next register follows */
    amp_write(&amps[chosen], reg_at, data); reg_at += 4; index_ = 4;
    struct dsp *d = &dsps[chosen]; d->transfers++;
   }
  }
  if (refuse_at && !--refuse_at) ack = false;
  slave_low = ack;
  if (!ack) state = IDLE;
 } else if (bits == 9) {                                    /* falling after the acknowledge */
  slave_low = false; bits = 0; shift = 0;
  if (state == ADDRESS) {
   state = reading ? READING : WRITING;
   if (reading) { data = amp_read((unsigned)chosen, reg_at); index_ = 0; tx = data >> 24; slave_low = !((tx >> 7) & 1); }
  }
 }
}
static uint8_t abox[0x2000];
/* RDMA0 as it is told: it says that it goes, and that it has stopped, a few looks later, and begins at the start of the ring.
 * It needs UAIF1's clock for both. The microphones' bit of QCH_DISABLE is somebody else's. */
static struct { unsigned after, looks, deaf; bool on, wants; unsigned starts, stops, bad; } reader;
#define X_RDMA0 0x1000
#define X_UAIF1 0x0510
#define X_QCH   0x0038
static uint32_t abox_get(uint32_t off) { uint32_t v; memcpy(&v, abox + off, 4); return v; }
static void abox_put(uint32_t off, uint32_t v) { memcpy(abox + off, &v, 4); }
static bool uaif1_clock(void) { return (abox_get(X_UAIF1) & 1) && (abox_get(X_QCH) & 8); }
static void reader_step(void) {
 if (reader.wants == reader.on || reader.deaf) return;
 if (reader.looks) { reader.looks--; return; }
 if (!uaif1_clock()) { reader.bad++; return; }
 reader.on = reader.wants;
 if (reader.on) reader.starts++; else reader.stops++;
 abox_put(X_RDMA0 + 0x30, reader.on ? 1u << 31 : 0);
}
static void abox_wrote(uint32_t off, uint32_t was, uint32_t v) {
 if (off == X_RDMA0) { assert(!((was ^ v) & ~1u)); if (reader.wants != (v & 1)) reader.looks = reader.after; reader.wants = v & 1; }
 if (off == X_UAIF1) assert(!((was ^ v) & ~1u));
 if (off == X_QCH) { assert(locked && !((was ^ v) & ~8u)); }
 if ((off == X_UAIF1 || off == X_QCH) && reader.on && !uaif1_clock()) reader.bad++;       /* the clock taken from under it */
}
static uint32_t b2l_aud_rd(volatile uint8_t *b, uint32_t off) {
 uint32_t v;
 if (b == pins && off == 0x0e4) {
  if (clock_held && --clock_held == 0) { memcpy(&v, pins + 0x0e0, 4); bus_edges(v); }
  return (scl ? 1u << 6 : 0) | (sda_master && !slave_low && !data_held ? 1u << 7 : 0);
 }
 if (b == abox && off == X_RDMA0 + 0x30) reader_step();
 memcpy(&v, (const uint8_t *)b + off, 4); return v;
}
static bool stranger;                   /* the iris's bus is two other pins of this bank (the camera's driver, round 152) */
static void b2l_aud_wr(volatile uint8_t *b, uint32_t off, uint32_t v) {
 if (b == abox) { const uint32_t was = abox_get(off); abox_put(off, v); abox_wrote(off, was, v); return; }
 memcpy((uint8_t *)b + off, &v, 4);
 if (b == pins && off == 0x0e0) {
  bus_edges(v);
  /* and it changes its own two in the data register: what it reads of these goes back as what they are to be */
  if (stranger) { const uint32_t now = b2l_aud_rd(b, 0x0e4); memcpy(pins + 0x0e4, &now, 4); }
 }
}
static bool have_plan; static unsigned plans;
static const uint8_t *b2l_aud_plan(uint32_t *length) {
 plans++; *length = have_plan ? sizeof(plan) : 0; return have_plan ? plan : NULL;
}
static void b2l_aud_plan_free(const uint8_t *p, uint32_t length) { assert(p == plan && length == sizeof(plan)); plans--; }
#include "B2LAudio.h"

static unsigned woken;
static void b2l_aud_wake(struct b2l_aud_svc *s) { assert(!locked && !s->asleep); woken++; }
static int32_t ring[4 * B2L_AUD_RING_FRAMES];
static void rdma_at(uint32_t frame) {                       /* where the ABOX says it is reading */
 const uint32_t p = frame * 16, off = p - p % B2L_AUD_PERIOD_BYTES;
 const uint32_t st = 1u << 31 | (off >> 4) << 12 | (p - off);
 memcpy(abox + B2L_AUD_X_RDMA0 + 0x30, &st, 4);
 assert(b2l_aud_rpos(abox) == frame);
}
static struct b2l_aud_bus bus;
static bool top_trimmed = true;         /* what amp-otp said of rcv@41 */
static bool named = true;               /* both say at the higher speed who they are */
static void boot(void) {
 memset(&b2l_aud_svc, 0, sizeof(b2l_aud_svc)); memset(amps, 0, sizeof(amps)); memset(ring, 0, sizeof(ring));
 memset(pins, 0, sizeof(pins)); scl = sda_master = true; slave_low = false; state = IDLE; logged[0] = 0;
 bus.p1 = pins; bus.stuck = false; clock_held = data_held = 0;
 for (unsigned a = 0; a < 2; a++) {      /* as A3 leaves them: muted, output stage and boost off, the chip's own gain */
  *amp_reg(&amps[a], 0x06000) = 0x4cfu << 3; *amp_reg(&amps[a], 0x02018) = 0; *amp_reg(&amps[a], 0x06c04) = 19u << 5 | 0x13;
  *amp_reg(&amps[a], 0x02024) = 0x10; *amp_reg(&amps[a], 0x03804) = 1;
  *amp_reg(&amps[a], 0) = named ? 0x35a40 : 0;
  *amp_reg(&amps[a], 0x025e0010) = 0x4000; *amp_reg(&amps[a], 0x025e0038) = 0x800;      /* 8 banks of X, 4 of Y */
  *amp_reg(&amps[a], 0x025e0018) = 0x2000; *amp_reg(&amps[a], 0x025e003c) = 0x800;
  *amp_reg(&amps[a], 0x10914) = ~0u;
 }
 memset(dsps, 0, sizeof(dsps));
 for (unsigned a = 0; a < 2; a++) {
  struct dsp *d = &dsps[a];
  d->on = d->open = d->mute = d->lost = false; d->key = d->factory = d->stop_at = d->went = d->paused = d->refused = d->transfers = d->longest = 0;
 }
 refuse_at = 0;
 memset(&reader, 0, sizeof(reader)); reader.on = reader.wants = true;
 abox_put(X_RDMA0, 0x80001); abox_put(X_UAIF1, 5); abox_put(X_QCH, 0xc);
 rdma_at(100);
 b2l_aud_top_trimmed = top_trimmed;
 assert(b2l_aud_svc_start(&bus, abox, ring));
 assert(b2l_aud_svc.bus.quick == named && !b2l_aud_svc.bus.stuck);
 for (unsigned a = 0; a < 2; a++) amps[a].writes = 0;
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
 play(1000, -2000, 64); steps(60);
 assert(s->amps == 1 && s->top_faults == 1 && !s->faults && !s->dead && s->amp_on && !s->boost && !s->top_on);
 assert(!is_up(1) && (amp_get(1, 0x02018) & 0x31) == 0 && volume(1) == 0x4cf);
 assert(is_up(0) && (amp_get(0, 0x02018) & 0x31) == 0x21 && volume(0) == 0);
 assert(strstr(logged, "ios-top-off amp-error value=00000040") && strstr(logged, "boost-off-30s") && strstr(logged, "rcv@41 off for 30 s"));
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
 steps(60);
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

 /* ---- a clock held low once, longer than the driver waits: a fault, both amplifiers muted and down, and sound again
  * after the thirty seconds; the second time it is let go only after the fault ---- */
 for (unsigned late = 0; late < 2; late++) {
  boot();
  play(1000, 1000, 64); steps(2);
  assert(is_up(0) && is_up(1));
  s->sound_tick = s->tick;
  clock_held = late ? ~0u : 1200;
  steps(60);
  assert(!s->amp_on && s->faults == 1 && !s->dead && strstr(logged, "ios-fault i2c"));
  assert(s->bus.stuck == (late != 0) && s->top_on == (late != 0));
  if (late) { assert(is_up(0) && is_up(1) && !b2l_aud_idle(s)); clock_held = 1; steps(100); }
  assert(!clock_held && !s->bus.stuck && !s->top_on);
  for (unsigned a = 0; a < 2; a++) assert(!is_up(a) && volume(a) == 0x4cf && (amp_get(a, 0x02018) & 0x31) == 0);
  steps(3000);
  play(1000, 1000, 64); steps(2);
  assert(s->amp_on && s->top_on && is_up(0) && is_up(1) && volume(0) == 0 && volume(1) == 0 && s->faults == 1);
 }
 /* an amplifier that was inside a byte holds the data until it has had the rest of its clocks: nine at most, no more */
 for (unsigned held = 0; held < 12; held++) {
  boot();
  bus.stuck = true; data_held = held;
  assert(b2l_aud_bus_free(&bus) == (held <= 10) && bus.stuck == (held > 10));     /* the first let go is one too */
  data_held = 0;
  assert(b2l_aud_bus_free(&bus) && !b2l_aud_write32(&bus, 0x40, 0x12345, held) && amp_get(0, 0x12345) == held);
 }
 /* held for ever: tried again every thirty seconds, and the day it is let go there is sound (round 156: it was three times, then
  * silence until the next boot, and nobody had heard an amplifier complain) */
 boot();
 play(1000, 1000, 64); steps(2);
 clock_held = ~0u;
 for (unsigned i = 0; i < 7000; i++) { s->sound_tick = s->tick; clock_held = ~0u; steps(1); }
 assert(!s->dead && s->faults == 3 && !s->hurt && !s->amp_on && s->bus.stuck && is_up(0) && is_up(1));
 assert(!b2l_aud_idle(s));
 s->clean = B2L_AUD_RING_FRAMES; s->wvalid = false; s->sound_tick = 0;
 assert(!b2l_aud_idle(s));                                  /* the thread does not rest while they are up */
 clock_held = 1; steps(100);                                /* and they are put down when they can be */
 assert(!s->dead && !is_up(0) && !is_up(1) && volume(0) == 0x4cf && volume(1) == 0x4cf);
 steps(3000); play(1000, 1000, 64); steps(2);
 assert(s->amp_on && s->top_on && is_up(0) && is_up(1) && s->faults == 3 && volume(0) == 0 && volume(1) == 0);
 /* what an amplifier says of itself is another thing: three times, and it is left alone until the next boot, as before */
 boot(); arg_top = 0; boot(); arg_top = ~0u;
 for (unsigned i = 0; i < 3; i++) {
  play(1000, 1000, 64); steps(2);
  assert(s->amp_on && is_up(0) && !s->dead);
  s->sound_tick = s->tick; *amp_reg(&amps[0], 0x10010) |= 0x80000000u; steps(60);
  assert(!s->amp_on && s->faults == i + 1 && s->hurt == i + 1 && s->dead == (i == 2));
  steps(3000);
 }
 play(1000, 1000, 64); steps(4);
 assert(!s->amp_on && !is_up(0) && strstr(logged, "speaker-off-until-reboot"));

 /* ---- nothing to do until the next write ---- */
 boot();
 uint32_t at = 100;
 #define TURN(n) for (unsigned i_ = 0; i_ < (n); i_++) { at += 480; rdma_at(at % B2L_AUD_RING_FRAMES); b2l_aud_svc_step(s); }
 play(1000, -2000, 512);
 assert(!b2l_aud_idle(s));
 TURN(100);
 assert(s->amp_on && !b2l_aud_idle(s));                    /* three seconds of silence first */
 for (unsigned i = 0; i < 4 * B2L_AUD_RING_FRAMES; i++) assert(ring[i] == 0);
 TURN(220);
 assert(!s->amp_on && b2l_aud_idle(s));
 /* a write of silence is a write: it is zeroed, and the wait begins again; the thread is told once */
 s->asleep = true; woken = 0;
 play(0, 0, 256); play(0, 0, 256);
 assert(woken == 1 && !b2l_aud_idle(s));
 TURN(40);
 assert(b2l_aud_idle(s) && !s->amp_on);
 /* the RDMA goes on for any time while the thread sleeps: what is written then is there when it is read, all of it */
 for (unsigned gap = 1; gap < B2L_AUD_RING_FRAMES; gap += 97) {
  assert(b2l_aud_idle(s));
  at += gap; rdma_at(at % B2L_AUD_RING_FRAMES);
  s->asleep = true;
  play(1000, 1000, 512);
  const uint32_t from = (s->wpos + B2L_AUD_RING_FRAMES - 512) % B2L_AUD_RING_FRAMES;
  for (unsigned n = 0; n < 4; n++) {
   TURN(1);
   for (unsigned i = 0; i < 512; i++) assert(ring[4 * ((from + i) % B2L_AUD_RING_FRAMES) + 1] == 1000 * 65536);
  }
  assert(s->amp_on);
  TURN(340);
  for (unsigned i = 0; i < 4 * B2L_AUD_RING_FRAMES; i++) assert(ring[i] == 0);
 }
 /* speakers left off until the next boot: iOS writes on, and the thread rests only when all of it has been zeroed */
 s->dead = true;
 for (unsigned gap = 1; gap < B2L_AUD_RING_FRAMES; gap += 97) {
  at += gap; rdma_at(at % B2L_AUD_RING_FRAMES);
  play(1000, 1000, 1 + gap % 512);
  s->sound_tick = s->tick - 300;
  unsigned n = 0;
  while (!b2l_aud_idle(s)) { TURN(1); assert(++n < 60); }
  for (unsigned i = 0; i < 4 * B2L_AUD_RING_FRAMES; i++) assert(ring[i] == 0);
 }
 s->dead = false;
 /* a fault cools: its time is counted in steps, so there is no wait before it is over */
 play(1000, 1000, 64); TURN(2);
 *amp_reg(&amps[0], 0x10010) |= 0x80000000u;
 TURN(400);
 assert(s->faults == 1 && !s->amp_on && !b2l_aud_idle(s));
 TURN(2700);
 assert(b2l_aud_idle(s));
 assert(slept > 0);
 arg_rest = 0;
 boot();
 TURN(400);
 assert(!s->amp_on && s->clean == B2L_AUD_RING_FRAMES && !b2l_aud_idle(s));
 arg_rest = ~0u;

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

 /* ---- round 151: no program in the image, or one not wanted: nothing of the above is different ---- */
 assert(plans > 0 && !b2l_audio_guarded() && !strstr(logged, "guard: "));
 named = false; boot(); play(1000, 1000, 64); steps(2);     /* and a bus that is not as good as Android's stays slow */
 assert(is_up(0) && is_up(1)); named = true;
 have_plan = true; arg_dsp = 0; plans = 0;
 boot(); steps(5);
 assert(!plans && !b2l_aud_guard_pending(s) && amps[0].writes == 0);
 arg_dsp = ~0u;

 /* the volume as a factor: 10 ^ (-below / 160), never up when it should be down */
 for (unsigned n = 0; n < 1000; n++) {
  const uint32_t g = b2l_aud_gain_of(n), w = n < 816 ? gains[n] : 0;
  assert(g + 2 >= w && g <= w + 2 && (n == 0 || g <= b2l_aud_gain_of(n - 1)));
 }
 assert(b2l_aud_gain_of(0) == 1u << 23);

 /* ---- the program is loaded while nothing plays, a piece a step ---- */
 boot();
 assert(plans == 1 && b2l_aud_guard_pending(s) && !b2l_aud_idle(s) && !b2l_audio_guarded() && !s->soft);
 unsigned n = 0, before = 0;
 while (b2l_aud_guard_pending(s)) {
  const unsigned t0 = dsps[0].transfers + dsps[1].transfers;
  steps(1); n++;
  before = dsps[0].transfers + dsps[1].transfers - t0;
  assert(before <= B2L_GUARD_PIECE / 4 + 100);              /* no step keeps the bus for long */
  assert(n < 400);
 }
 assert(n > 40 && !plans && s->soft && b2l_audio_guarded() == 3 && dsps[0].on && dsps[1].on && dsps[0].open && dsps[1].open);
 assert(amp_read(0, 0x02800224) == 8580 && amp_read(1, 0x02800228) == 23 && amp_read(0, 0x0280022c) == 1 && amp_read(1, 0x02800230) == 8581);
 assert((amp_get(0, 0x12004) & 0x10f07) == 0x10206 && (amp_get(1, 0x12008) & 0x10f07) == 0x10206);
 assert(strstr(logged, "guard: bot@40: program 51234, algorithm 77,") && strstr(logged, "guard: rcv@41: program 51234") &&
     strstr(logged, "protection is on: bottom yes, top yes"));
 assert(!is_up(0) && !is_up(1) && amp_get(0, 0x04c00) != 0x32);
 at = 100;
 TURN(40); assert(b2l_aud_idle(s));                        /* and then the thread rests as before */
 /* a sound: through the program, told to go on once the amplifier is up */
 play(1000, -2000, 256); steps(2);
 for (unsigned a = 0; a < 2; a++) {
  assert(is_up(a) && amp_get(a, 0x04c00) == 0x32 && (amp_get(a, 0x02018) & 0x3731) == 0x3721);
  assert(amp_get(a, 0x13004) == 0 && dsps[a].went == 1 && !dsps[a].refused && volume(a) == 0 && (amp_get(a, 0x10914) & 1u << 20));
 }
 /* iOS's volume: in the samples, step by step, and the amplifiers stay where they are */
 b2l_audio_volume_set(160, 0);                              /* a tenth */
 assert(volume(0) == 0);
 { uint32_t last = 1000 * 65536, w = s->wpos; bool there = false;
   for (unsigned k = 0; k < 8; k++) {
    play(1000, -1000, 512);
    for (unsigned i = 0; i < 512; i++, w = (w + 1) % B2L_AUD_RING_FRAMES) {
     const int32_t m = ring[4 * w + 1], h = ring[4 * w];
     assert(m > 0 && (uint32_t)m <= last && last - (uint32_t)m <= 65536 * 1000 / 256 + 1000 && (h == -m || h == -m - 1));
     last = (uint32_t)m; there = there || (m >= 6553590 && m <= 6553610);
    }
    rdma_at((w + B2L_AUD_RING_FRAMES - 2048) % B2L_AUD_RING_FRAMES); steps(1);
   }
   assert(there && last >= 6553590 && last <= 6553610); }
 assert(volume(0) == 0 && volume(1) == 0);
 b2l_audio_volume_set(160, 1); steps(1);                    /* muted is the amplifiers' own, at once */
 assert(volume(0) == 0x4cf && volume(1) == 0x4cf);
 b2l_audio_volume_set(0, 0); steps(1);
 assert(volume(0) == 0 && volume(1) == 0);
 /* silence: what the program saw is said and cleared, it pauses, and the amplifiers go down */
 { uint32_t v1 = 45u << 14 | 1u << 13, v2 = 3u << 17, v3 = 2; dsp_word(&dsps[0], 0x02800434, &v1, true); dsp_word(&dsps[0], 0x02800438, &v2, true);
   dsp_word(&dsps[0], 0x0280043c, &v3, true); }
 for (unsigned a = 0; a < 2; a++) for (uint32_t r = a ? 0x02800434 : 0x02800440; r <= 0x02800444; r += 4) { uint32_t z = 0; dsp_word(&dsps[a], r, &z, true); }
 s->guard.said = 0; s->sound_tick = s->tick; steps(120);
 assert(strstr(logged, "guard: bot@40 plays through its program") && strstr(logged, "guard: rcv@41 plays through its program"));
 steps(320);
 assert(!s->amp_on && !is_up(0) && !is_up(1) && dsps[0].paused == 1 && dsps[1].paused == 1 && amp_get(0, 0x13004) == 1);
 assert(strstr(logged, "guard: bot@40: coil at most 45.5 C (over its limit 2 times), membrane at most 0.750 (over 0 times), muted 0 times"));
 assert(strstr(logged, "guard: rcv@41: coil at most 0.0 C") && amp_read(0, 0x02800434) == 0 && amp_read(0, 0x0280043c) == 0 && !s->guard.late);
 /* and again: nothing is loaded twice */
 const unsigned after = dsps[0].transfers;
 play(500, 500, 64); steps(3);
 assert(is_up(0) && dsps[0].went == 2 && amp_get(0, 0x04c00) == 0x32 && dsps[0].transfers < after + 60 && volume(0) == 0);

 /* the program stops while it plays: that amplifier straight, muted for the change, the other goes on */
 *amp_reg(&amps[1], 0x13004) = 2;
 for (unsigned i = 0; i < 110; i++) { s->sound_tick = s->tick; steps(1); }
 assert(b2l_audio_guarded() == 1 && s->guard.state[1] == B2L_GUARD_OUT && amp_get(1, 0x04c00) == 0x08 && volume(1) == 0 && is_up(1));
 assert(amp_get(0, 0x04c00) == 0x32 && amp_get(0, 0x13004) == 0 && s->amp_on && s->top_on && !s->faults && !s->top_faults);
 assert(strstr(logged, "guard: rcv@41: running failed (step 0, value 00000002)"));
 steps(320);
 play(500, 500, 64); steps(3);
 assert(is_up(1) && amp_get(1, 0x04c00) == 0x08 && dsps[1].went == 2 && amp_get(0, 0x04c00) == 0x32);

 /* it does not answer when it is told to go on, or is in another state: straight, at the same volume, nothing at fault */
 for (unsigned how = 0; how < 2; how++) {
  boot();
  while (b2l_aud_guard_pending(s)) steps(1);
  dsps[0].mute = how == 0; dsps[0].stop_at = how;
  play(1000, 1000, 64); steps(2);
  assert(b2l_audio_guarded() == 2 && is_up(0) && is_up(1) && amp_get(0, 0x04c00) == 0x08 && amp_get(1, 0x04c00) == 0x32);
  assert(volume(0) == 0 && s->soft && !s->faults && strstr(logged, how ? "going on failed (step 3, value 00000002)" : "going on failed (step 2, value 00000001)"));
 }
 /* a sound in the middle of the loading: played at once, straight; the rest is loaded after it */
 boot();
 steps(20);
 b2l_audio_volume_set(80, 0);
 play(1000, 1000, 64); steps(2);
 const unsigned held = dsps[0].transfers;
 assert(is_up(0) && is_up(1) && amp_get(0, 0x04c00) == 0x08 && volume(0) == 0x7b0 && !s->soft && s->guard.amp == 0);
 steps(200);
 assert(dsps[0].transfers < held + 100 && b2l_aud_guard_pending(s));
 steps(500);
 assert(!s->amp_on && !b2l_aud_guard_pending(s) && s->soft && b2l_audio_guarded() == 3);
 play(1000, 1000, 64);                                      /* and the volume that was set is the samples' now */
 { const int32_t m = ring[4 * ((s->wpos + B2L_AUD_RING_FRAMES - 1) % B2L_AUD_RING_FRAMES) + 1]; assert(m > 20720000 && m < 20730000); }
 steps(2);
 assert(volume(0) == 0 && volume(1) == 0 && amp_get(0, 0x04c00) == 0x32);
 b2l_audio_volume_set(0, 0);

 /* a byte not acknowledged: that piece again; three times over: that amplifier plays without */
 boot();
 for (unsigned k = 0; k < 30; k++) { refuse_at = 100; steps(1); refuse_at = 0; steps(1); }
 while (b2l_aud_guard_pending(s)) steps(1);
 assert(b2l_audio_guarded() == 3 && !s->bus.stuck);
 boot();
 steps(10); amps[0].gone = true; steps(3); amps[0].gone = false;
 assert(s->guard.state[0] == B2L_GUARD_OUT && strstr(logged, "guard: bot@40: loading failed"));
 while (b2l_aud_guard_pending(s)) steps(1);
 assert(b2l_audio_guarded() == 2 && strstr(logged, "bottom no, top yes"));
 play(1000, 1000, 64); steps(2);
 assert(is_up(0) && is_up(1) && amp_get(0, 0x04c00) == 0x08 && amp_get(1, 0x04c00) == 0x32 && !s->faults);
 /* what was written is not there: it is not started, and with neither the volume stays the amplifiers' */
 boot();
 dsps[0].lost = dsps[1].lost = true;
 while (b2l_aud_guard_pending(s)) steps(1);
 assert(!b2l_audio_guarded() && !s->soft && !dsps[0].on && strstr(logged, "guard: bot@40: starting failed (step 3, value 00000000)"));
 /* one speaker only: its amplifier only */
 arg_top = 0; boot(); arg_top = ~0u;
 while (b2l_aud_guard_pending(s)) steps(1);
 assert(b2l_audio_guarded() == 1 && !amps[1].writes);
 /* a clock held low while it plays: a fault as before, and the program again thirty seconds later */
 boot();
 while (b2l_aud_guard_pending(s)) steps(1);
 play(1000, 1000, 64); steps(2);
 s->sound_tick = s->tick; clock_held = 1200; steps(60);
 assert(s->faults == 1 && !s->amp_on && !is_up(0) && !is_up(1));
 steps(3000);
 play(1000, 1000, 64); steps(2);
 assert(is_up(0) && is_up(1) && b2l_audio_guarded() == 3 && amp_get(0, 0x04c00) == 0x32 && amp_get(0, 0x13004) == 0);
 /* ---- round 156: the iris is told to move by a bus on two other pins of the bank, at any moment: while a program is loaded,
  * between two sounds, while one plays. A pin that is let go reads as its wire, high, and that is what it is to drive from
  * then on: without being told low each time it no longer pulls the wire down, and no amplifier hears anything (boots 163 to 166) ---- */
 boot(); stranger = true;
 while (b2l_aud_guard_pending(s)) steps(1);
 assert(b2l_audio_guarded() == 3 && dsps[0].on && dsps[1].on && !bus.stuck);
 for (unsigned i = 0; i < 3; i++) {
  play(1000, -1000, 64); steps(2);
  assert(is_up(0) && is_up(1) && !s->faults && !s->top_faults);
  steps(400);
  assert(!is_up(0) && !is_up(1));
 }
 stranger = false;

 /* ---- round 171 ---- */
 /* a speaker that is warm says so and plays on; the word is let go of */
 have_plan = false;
 boot(); play(1000, 1000, 64); steps(2);
 *amp_reg(&amps[0], 0x10010) |= 0x8000; s->sound_tick = s->tick; steps(60);
 assert(s->amp_on && !s->faults && s->warm == 1 && s->boost && is_up(0) && !(amp_get(0, 0x10010) & 0x8000));
 assert(strstr(logged, "bot@40 says it is getting warm (1 so far)"));
 /* what an error of the converter put out comes back after thirty seconds, twice; the top speaker with it; a short never */
 boot();
 for (unsigned i = 0; i < 3; i++) {
  play(1000, 1000, 64); steps(2);
  assert(s->amps == 3 && s->boost && s->top_on && is_up(1));
  *amp_reg(&amps[1], 0x10010) |= 0x80; s->sound_tick = s->tick; steps(60);
  assert(s->amp_on && s->amps == 1 && !s->boost && !is_up(1) && s->boost_falls == i + 1 && s->top_faults == i + 1);
  assert((s->boost_at == 0) == (i == 2) && (s->top_at == 0) == (i == 2));
  steps(320); assert(!s->amp_on && !s->boost && s->amps == 1);                /* not before its time */
  steps(2700);
 }
 assert(!s->boost && s->amps == 1 && strstr(logged, "boost-off-until-reboot") && strstr(logged, "rcv@41 off until reboot"));
 play(1000, 1000, 64); steps(4); assert(s->amp_on && !is_up(1) && (amp_get(0, 0x02018) & 0x31) == 0x01);
 boot(); play(1000, 1000, 64); steps(2);
 *amp_reg(&amps[1], 0x10010) |= 0x100; s->sound_tick = s->tick; steps(60);
 assert(!s->boost && !s->boost_at && strstr(logged, "boost-off-until-reboot"));
 /* music: the thread's step may be four of the old ones: nothing played twice, nothing zeroed before it is played */
 boot(); at = 100;
 assert(b2l_aud_pause(s) == 10); play(1000, 1000, 512); assert(b2l_aud_pause(s) == 10); TURN(2);
 assert(s->amp_on && s->top_on && b2l_aud_pause(s) == 40);
 b2l_audio_volume_set(8, 0); assert(b2l_aud_pause(s) == 10); TURN(1); assert(b2l_aud_pause(s) == 40);
 s->stride = 4;
 for (unsigned i = 0; i < 400; i++) {
  for (unsigned k = 0; k < 4; k++) play(1000, 1000, 480);
  const uint32_t t0 = s->tick; at += 1920; rdma_at(at % B2L_AUD_RING_FRAMES); b2l_aud_svc_step(s);
  assert(s->tick == t0 + 4 && s->amp_on && !s->faults && !s->lost && s->resyncs == 1);
  for (uint32_t f = i ? at % B2L_AUD_RING_FRAMES : (s->wpos + B2L_AUD_RING_FRAMES - 1920) % B2L_AUD_RING_FRAMES; f != s->wpos; f = (f + 1) % B2L_AUD_RING_FRAMES)
   if (i > 1) assert(ring[4 * f + 1] == 1000 * 65536);
  for (uint32_t f = s->wpos; f != s->zpos; f = (f + 1) % B2L_AUD_RING_FRAMES) if (i > 5) assert(ring[4 * f + 1] == 0);
 }
 s->stride = 0;
 /* nothing plays: the ring's reader stops, then its clock, never the other way round; the first sound starts both, whole,
  * though it comes in pieces and the reader says only later that it goes */
 for (unsigned after = 0; after < 12; after++) {
  boot(); reader.after = after;
  play(1000, 1000, 64); at = 100; TURN(400);
  assert(b2l_aud_idle(s) && s->naps);
  unsigned n = 0;
  do { b2l_aud_nap_step(s); assert(++n < 8); } while (s->nap == B2L_AUD_STOPPING);
  if (after > 4) {                                          /* it does not stop in time: on again, for good */
   assert(s->nap == B2L_AUD_UP && !s->naps && reader.wants && uaif1_clock() && !reader.bad); continue;
  }
  assert(s->nap == B2L_AUD_NAP && reader.stops == 1 && !reader.bad && !(abox_get(X_UAIF1) & 1) && abox_get(X_QCH) == 4 && (abox_get(X_UAIF1) & 4));
  steps(5); assert(b2l_aud_idle(s) && s->nap == B2L_AUD_NAP);
  s->asleep = true; woken = 0;
  assert(cycle(1024) == 0 && woken == 1 && s->nap == B2L_AUD_UP && s->fresh);
  assert(s->wpos == B2L_AUD_LEAD + 1024 && uaif1_clock() && abox_get(X_QCH) == 0xc);
  play(700, 700, 256); assert(s->wpos == B2L_AUD_LEAD + 1024 + 256 && s->resyncs == 2);
  for (unsigned i = 0; i < 12 && !reader.on; i++) (void)b2l_aud_rpos(abox);
  assert(reader.starts == 1 && !reader.bad);
  steps(2); assert(s->amp_on && !s->lost);
  at = 0;
  while (at < B2L_AUD_LEAD + 1024) { for (unsigned i = 0; i < 256; i++) assert(ring[4 * (B2L_AUD_LEAD + 1024 + i) + 1] == 700 * 65536); TURN(1); }
  TURN(400); for (unsigned i = 0; i < 4 * B2L_AUD_RING_FRAMES; i++) assert(ring[i] == 0);
  assert(b2l_aud_idle(s) && s->naps);
 }
 /* written while it is stopping: it starts again as soon as it has stopped, and nothing is lost */
 boot(); reader.after = 2; play(1000, 1000, 64); at = 100; TURN(400);
 b2l_aud_nap_step(s); assert(s->nap == B2L_AUD_STOPPING);
 play(900, 900, 512); assert(!s->lost && s->wpos == B2L_AUD_LEAD + 512);
 while (s->nap == B2L_AUD_STOPPING) b2l_aud_nap_step(s);
 assert(s->nap == B2L_AUD_UP && reader.stops == 1 && !reader.bad);
 play(900, 900, 64); assert(s->wpos == B2L_AUD_LEAD + 576);
 for (unsigned i = 0; i < 6; i++) (void)b2l_aud_rpos(abox);
 assert(reader.on && reader.starts == 1);
 for (unsigned i = 0; i < 576; i++) assert(ring[4 * (B2L_AUD_LEAD + i) + 1] == 900 * 65536);
 /* it does not start again: told once more, and no nap after that */
 boot(); play(1000, 1000, 64); at = 100; TURN(400);
 while (s->nap != B2L_AUD_NAP) b2l_aud_nap_step(s);
 reader.deaf = 1; play(1000, 1000, 64); steps(4); assert(s->naps);
 steps(2); assert(!s->naps && reader.wants);
 reader.deaf = 0; for (unsigned i = 0; i < 3; i++) (void)b2l_aud_rpos(abox);
 assert(reader.on && !reader.bad);
 arg_nap = 0; boot(); arg_nap = ~0u; assert(s->rest && !s->naps);
 puts("PASS");
 return 0;
}
'''
with tempfile.TemporaryDirectory() as tmp:
    src, exe = Path(tmp) / "speakers.cpp", Path(tmp) / "speakers"
    src.write_text(TEST)
    (Path(tmp) / "plan.h").write_text(
        "static const uint8_t plan[] = {" + ",".join(map(str, PLAN)) + "};\nstatic const uint8_t wanted[2][0x9800] = {" +
        ",".join("{" + ",".join(map(str, m)) + "}" for m in MEMORY) + "};\nstatic const uint32_t gains[816] = {" +
        ",".join(f"{round(2 ** 23 * 10 ** (-n / 160))}u" for n in range(816)) + "};\n")
    subprocess.run(["clang++", "-std=c++17", "-g", "-Wall", "-Wextra", "-Wno-unused-function", "-Wno-unused-parameter",
                    "-fsanitize=address,undefined", "-I", str(ARM), "-I", tmp, str(src), "-o", str(exe)], check=True)
    run = subprocess.run([str(exe)], capture_output=True, text=True, timeout=120)
    assert run.returncode == 0 and run.stdout.strip() == "PASS", run.stdout + run.stderr[-1500:]
print("test_audio_two_speakers: ok")
