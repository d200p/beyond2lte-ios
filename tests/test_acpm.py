#!/usr/bin/env python3
"""Run the ACPM client against a simulated firmware in SRAM.

The firmware answers on the same queues and in the same layout as the real one,
including replies that arrive out of order, and too late. Layouts come from the public Exynos
9820 kernel; real behaviour is judged on the device by the clock it reaches.
"""
from pathlib import Path
import re, subprocess, tempfile
ROOT = Path(__file__).resolve().parents[1]
DRIVER = (ROOT / 'xnu-overlay/iokit/Kernel/arm/B2LMali.cpp').read_text(encoding='utf-8')
# the marks as the driver has them
MARKS = {n: re.search(r'(?m)^#define B2L_CPU_%s +(\d+)\b' % n, DRIVER)[1] for n in ('LOAD_UP', 'LOAD_DOWN', 'QUIET_POLLS', 'ONE_UP', 'ONE_DOWN', 'ONE_QUIET', 'CAR_QUIET', 'POLL_MS', 'DRAWN_QUIET')}
TEST = r'''
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "b2l_acpm.h"
static uint32_t sram[B2L_ACPM_SRAM_BYTES / 4];
static uint32_t pending_cleared, rung, silent, rate[B2L_DVFS_COUNT], early_reply, full_queue, bad_ret;
#define S(o) sram[(o) / 4]
enum { TABLE = 0x8000, TXQ = 0x9000, RXQ = 0xa000, ELEM = 16, LEN = 8 };
static uint32_t rd(void *c, uint32_t o) { (void)c; assert(o < B2L_ACPM_SRAM_BYTES && !(o & 3)); return S(o); }
static void wr(void *c, uint32_t o, uint32_t v) { (void)c; assert(o < B2L_ACPM_SRAM_BYTES && !(o & 3)); S(o) = v; }
static uint32_t chan(uint32_t id) { return TABLE + id * B2L_ACPM_CHANNEL_BYTES; }
static void reply(uint32_t id, const uint32_t *m) {
 uint32_t c = chan(id), f = S(S(c + B2L_ACPM_CH_RX_FRONT) + 0) ;
 uint32_t base = S(c + B2L_ACPM_CH_RX_BASE);
 memcpy(&S(base + f * ELEM), m, ELEM);
 S(S(c + B2L_ACPM_CH_RX_FRONT)) = (f + 1) % LEN;
}
/* The firmware, on a doorbell: take every queued request and answer it. */
static void apm(uint32_t id) {
 uint32_t c = chan(id);
 while (S(S(c + B2L_ACPM_CH_TX_REAR)) != S(S(c + B2L_ACPM_CH_TX_FRONT))) {
  uint32_t r = S(S(c + B2L_ACPM_CH_TX_REAR)), m[4];
  memcpy(m, &S(S(c + B2L_ACPM_CH_TX_BASE) + r * ELEM), ELEM);
  S(S(c + B2L_ACPM_CH_TX_REAR)) = (r + 1) % LEN;
  if (silent) continue;
  if (id == B2L_ACPM_CHANNEL_DVFS) {
   uint32_t d = m[0] & 0xffff;
   assert(d < B2L_DVFS_COUNT);
   if (m[2] == B2L_ACPM_FREQ_SET) rate[d] = m[1];
   else { assert(m[2] == B2L_ACPM_FREQ_GET); m[1] = rate[d]; }
  } else {
   assert((m[1] & 0xff) == B2L_ACPM_TMU_READ || (m[1] & 0xff) == B2L_ACPM_TMU_INIT);
   m[1] = (m[1] & 0xff) | ((m[1] >> 16 & 0xff) << 16) | ((40u + (m[1] >> 16 & 0xff)) << 24) | (bad_ret << 8);
  }
  if (early_reply) { uint32_t other[4] = { 0x3f0000, 1, 2, 3 }; reply(id, other); early_reply = 0; }
  reply(id, m);
 }
}
static void mb(void *c, uint32_t o, uint32_t v) {
 (void)c;
 if (o == B2L_ACPM_INTGR0) { rung++; apm(__builtin_ctz(v >> 16)); }
 else if (o == B2L_ACPM_INTCR1) pending_cleared++;
}
static void dl(void *c, uint32_t us) { (void)c; (void)us; }
static const struct b2l_acpm_io io = { NULL, rd, wr, mb, dl };
static uint32_t rate_of(struct b2l_acpm_channel *d, uint32_t domain) {
 uint32_t reply[4];
 return b2l_acpm_get_rate(&io, d, domain, reply) ? reply[1] : 0;
}
static void build(uint32_t id) {
 uint32_t c = chan(id), q = 0x100 * id;
 S(c + B2L_ACPM_CH_ID) = id;
 S(c + B2L_ACPM_CH_TX_REAR) = 0x1000 + q; S(c + B2L_ACPM_CH_TX_FRONT) = 0x1004 + q; S(c + B2L_ACPM_CH_TX_BASE) = TXQ + q * 2;
 S(c + B2L_ACPM_CH_RX_REAR) = 0x1008 + q; S(c + B2L_ACPM_CH_RX_FRONT) = 0x100c + q; S(c + B2L_ACPM_CH_RX_BASE) = RXQ + q * 2;
 S(c + B2L_ACPM_CH_LEN) = LEN; S(c + B2L_ACPM_CH_ELEM) = ELEM;
}
int main(void) {
 struct b2l_acpm_channel d, t, bad;
 S(B2L_ACPM_INITDATA + B2L_ACPM_FW_CHANNELS) = TABLE;
 S(B2L_ACPM_INITDATA + B2L_ACPM_FW_AP_MAX) = 12;
 build(B2L_ACPM_CHANNEL_DVFS); build(B2L_ACPM_CHANNEL_TMU);
 assert(b2l_acpm_open(&io, B2L_ACPM_CHANNEL_DVFS, &d) && b2l_acpm_open(&io, B2L_ACPM_CHANNEL_TMU, &t));
 assert(!b2l_acpm_open(&io, 12, &bad));
 /* Garbage instead of a table is refused rather than followed. */
 S(chan(1) + B2L_ACPM_CH_LEN) = 8; S(chan(1) + B2L_ACPM_CH_ID) = 7;
 assert(!b2l_acpm_open(&io, 1, &bad));
 S(chan(1) + B2L_ACPM_CH_ID) = 1; S(chan(1) + B2L_ACPM_CH_ELEM) = 15;
 assert(!b2l_acpm_open(&io, 1, &bad));
 uint32_t saved = S(B2L_ACPM_INITDATA + B2L_ACPM_FW_CHANNELS);
 S(B2L_ACPM_INITDATA + B2L_ACPM_FW_CHANNELS) = 0xfffffff0;
 assert(!b2l_acpm_open(&io, 5, &bad));
 S(B2L_ACPM_INITDATA + B2L_ACPM_FW_CHANNELS) = saved;

 rate[B2L_DVFS_G3D] = 156000;
 assert(b2l_acpm_tmu_init(&io, &t));
 assert(b2l_acpm_big_step(0, 75, 76, 4, 4) == 0 && b2l_acpm_big_step(0, 76, 76, 4, 4) == 1);
 assert(b2l_acpm_big_step(0, 80, 76, 4, 4) == 2 && b2l_acpm_big_step(0, 99, 76, 4, 4) == 3);
 assert(b2l_acpm_big_step(2, 78, 76, 4, 4) == 2 && b2l_acpm_big_step(2, 77, 76, 4, 4) == 1);
 assert(b2l_acpm_big_step(3, 60, 76, 4, 4) == 0 && b2l_acpm_big_step(1, 73, 76, 4, 4) == 0);
 struct b2l_acpm_load load = { 0, 0 };
 b2l_acpm_load_step(&load, 14, 15, 8, 3); assert(!load.boosted);
 b2l_acpm_load_step(&load, 15, 15, 8, 3); assert(load.boosted);
 for (int n = 0; n < 2; n++) { b2l_acpm_load_step(&load, 7, 15, 8, 3); assert(load.boosted); }
 b2l_acpm_load_step(&load, 8, 15, 8, 3); assert(load.boosted && load.quiet == 0);
 for (int n = 0; n < 2; n++) { b2l_acpm_load_step(&load, 0, 15, 8, 3); assert(load.boosted); }
 b2l_acpm_load_step(&load, 0, 15, 8, 3); assert(!load.boosted);
 /* Round 145, a look every 100 ms. Bursts of 200 ms, one every 2.4 s with next to nothing between them, as with CarPlay
  * trying again and again (boot 152): the clocks come down in between. What draws without a finger keeps them up, by the
  * whole phone's load or by one CPU's; and when it ends they are down a second later. */
 {
  struct b2l_acpm_load all = { 0, 0 }, cpu = { 0, 0 };
  int up = 0;
  assert(POLL_MS == 100);
  for (int n = 0; n < 2400; n++) {
   const int burst = n % 24 < 2;
   b2l_acpm_load_step(&all, burst ? 30 : 3, LOAD_UP, LOAD_DOWN, QUIET_POLLS);
   b2l_acpm_load_step(&cpu, burst ? 100 : 15, ONE_UP, ONE_DOWN, ONE_QUIET);
   up += all.boosted || cpu.boosted;
  }
  assert(up >= 200 && up <= 1200);
  for (int one = 0; one < 2; one++) {
   for (int n = 0; n < 600; n++) {
    b2l_acpm_load_step(&all, n == 0 ? 30 : one ? 5 : 9, LOAD_UP, LOAD_DOWN, QUIET_POLLS);
    b2l_acpm_load_step(&cpu, n == 0 ? 100 : one ? 45 : 30, ONE_UP, ONE_DOWN, ONE_QUIET);
    assert(all.boosted || cpu.boosted);
   }
   for (int n = 0; n < 10; n++) { b2l_acpm_load_step(&all, 1, LOAD_UP, LOAD_DOWN, QUIET_POLLS); b2l_acpm_load_step(&cpu, 5, ONE_UP, ONE_DOWN, ONE_QUIET); }
   assert(!all.boosted && !cpu.boosted);
  }
 }
 /* Round 174: that picture's own rule. A tenth of a second in eight busy, the rest next to nothing, as boot 187 had it for fifteen
  * minutes: raised all the time by the old rule, less than half of it by this one; and what really works keeps its clock. */
 {
  struct b2l_acpm_load cpu = { 0, 0 }, car = { 0, 0 };
  int before = 0, now = 0;
  for (int n = 0; n < 8000; n++) {
   const uint32_t busy = n % 8 == 0 ? 90 : 20;
   b2l_acpm_load_step(&cpu, busy, ONE_UP, ONE_DOWN, ONE_QUIET);
   b2l_acpm_load_step(&car, busy, ONE_UP, ONE_DOWN, CAR_QUIET);
   before += cpu.boosted; now += car.boosted;
  }
  assert(before == 8000 && now > 0 && now <= 4000);
  for (int n = 0; n < 600; n++) { b2l_acpm_load_step(&car, n % 3 == 0 ? 75 : 35, ONE_UP, ONE_DOWN, CAR_QUIET); assert(car.boosted); }
  assert(CAR_QUIET * POLL_MS == 300);
 }
 /* Round 147: a picture for the car while the phone's own display is off. One job by itself is not it, two looks in a row
  * are; a picture that stands still for a moment does not end it, three seconds do, and so does the phone's own display. */
 {
  struct b2l_acpm_drawing d = { 0, 0, 0 };
  assert(DRAWN_QUIET * POLL_MS == 3000);
  for (int n = 0; n < 50; n++) assert(!b2l_acpm_drawing_step(&d, 1, n % 2, DRAWN_QUIET));
  assert(b2l_acpm_drawing_step(&d, 1, 1, DRAWN_QUIET) && b2l_acpm_drawing_step(&d, 1, 1, DRAWN_QUIET));
  for (int n = 0; n < 3; n++) {
   for (int q = 0; q < DRAWN_QUIET - 1; q++) assert(b2l_acpm_drawing_step(&d, 1, 0, DRAWN_QUIET));
   assert(b2l_acpm_drawing_step(&d, 1, 1, DRAWN_QUIET));
  }
  for (int q = 0; q < DRAWN_QUIET; q++) assert(b2l_acpm_drawing_step(&d, 1, 0, DRAWN_QUIET) == (q < DRAWN_QUIET - 1));
  assert(!b2l_acpm_drawing_step(&d, 1, 1, DRAWN_QUIET) && b2l_acpm_drawing_step(&d, 1, 1, DRAWN_QUIET));
  assert(!b2l_acpm_drawing_step(&d, 0, 1, DRAWN_QUIET) && !b2l_acpm_drawing_step(&d, 0, 1, DRAWN_QUIET) && !b2l_acpm_drawing_step(&d, 1, 1, DRAWN_QUIET));
 }
 /* Round 124: the busiest CPU of a cluster; one with no ticks counts for nothing. */
 uint64_t b0[8] = { 0 }, i0[8] = { 0 }, b1[8] = { 1, 2, 3, 0, 5, 1, 9, 0 }, i1[8] = { 9, 8, 7, 0, 5, 9, 1, 10 };
 assert(b2l_acpm_busiest(b0, i0, b1, i1, 8, 0x0f) == 30 && b2l_acpm_busiest(b0, i0, b1, i1, 8, 0x30) == 50);
 assert(b2l_acpm_busiest(b0, i0, b1, i1, 8, 0xc0) == 90 && b2l_acpm_busiest(b0, i0, b1, i1, 6, 0xc0) == 0);
 assert(b2l_acpm_busiest(b1, i1, b1, i1, 8, 0xff) == 0);
 /* Round 175: which clock a raised cluster has, for all there is to look at. */
 {
  const struct b2l_acpm_clocks little = { 1053000, 1586000, 1950000 }, mid = { 1222000, 2002000, 2314000 }, big = { 1378000, 1820000, 0 };
  unsigned tops = 0;
  for (unsigned n = 0; n < 1u << 6; n++) for (int weak = 0; weak < 3; weak++) for (int k = 0; k < 3; k++) {
   const struct b2l_acpm_clocks *c = k == 0 ? &little : k == 1 ? &mid : &big;
   const int own = n & 1, cool = n >> 1 & 1, car = n >> 2 & 1, dark = n >> 3 & 1, saving = n >> 4 & 1;
   const uint32_t is = b2l_acpm_raised(c, k == 0, own, cool, car, dark, saving, weak);
   assert(is == c->boot || is == c->boost || (is == c->top && c->top));
   if (weak == 2) assert(is == c->boot);                                        /* whatever else: the cell comes first */
   else if (is == c->boot) assert(k > 0 && !car && !dark && (saving || weak));    /* the little ones and a car's picture go on */
   if (is == c->top) { tops++; assert(k < 2 && own && cool && !car && !dark && !saving && !weak); }
   if (!weak && !saving && !own) assert(is == c->boost);                         /* a finger alone: as before */
  }
  assert(tops == 4);
  assert(b2l_acpm_cool(0, 68, 3799) && !b2l_acpm_cool(0, 69, 3000) && !b2l_acpm_cool(0, 50, 3800));
  assert(b2l_acpm_cool(1, 75, 3899) && !b2l_acpm_cool(1, 76, 3000) && !b2l_acpm_cool(1, 50, 3900));
  assert(!b2l_acpm_cool(1, -1, 3000) && b2l_acpm_cool(0, 40, INT32_MIN));        /* a sensor lost: no; the cell not known: the chip alone */
 }
 assert(!b2l_acpm_thermal_hold(0, 79, 80, 70) && b2l_acpm_thermal_hold(0, 80, 80, 70));
 assert(b2l_acpm_thermal_hold(1, 71, 80, 70) && !b2l_acpm_thermal_hold(1, 70, 80, 70));
 assert(rate_of(&d, B2L_DVFS_G3D) == 156000);
 assert(b2l_acpm_set_rate(&io, &d, B2L_DVFS_G3D, 433000) && rate[B2L_DVFS_G3D] == 433000);
 assert(rate_of(&d, B2L_DVFS_G3D) == 433000 && pending_cleared == 4);
 /* Sequence numbers wrap through 63 without ever being 0, queues wrap too. */
 for (int i = 0; i < 300; i++) {
  assert(b2l_acpm_set_rate(&io, &d, B2L_DVFS_G3D, 100000u + (uint32_t)i) && rate[B2L_DVFS_G3D] == 100000u + (uint32_t)i);
  assert(d.seq >= 1 && d.seq <= 63);
 }
 /* A reply for someone else ahead of ours stays queued, ours is found. */
 early_reply = 1;
 assert(rate_of(&d, B2L_DVFS_G3D) == 100299);
 assert(S(S(chan(B2L_ACPM_CHANNEL_DVFS) + B2L_ACPM_CH_RX_REAR)) != S(S(chan(B2L_ACPM_CHANNEL_DVFS) + B2L_ACPM_CH_RX_FRONT)));
 S(S(chan(B2L_ACPM_CHANNEL_DVFS) + B2L_ACPM_CH_RX_REAR)) = S(S(chan(B2L_ACPM_CHANNEL_DVFS) + B2L_ACPM_CH_RX_FRONT));
 assert(b2l_acpm_read_temp(&io, &t, B2L_TMU_G3D) == 43);
 bad_ret = 1;
 assert(b2l_acpm_read_temp(&io, &t, B2L_TMU_G3D) == -1);
 bad_ret = 0;
 /* No reply: an error, not a hang, and nothing changes. */
 silent = 1;
 uint32_t before = rate[B2L_DVFS_G3D];
 assert(!b2l_acpm_set_rate(&io, &d, B2L_DVFS_G3D, 702000));
 assert(rate[B2L_DVFS_G3D] == before && rate_of(&d, B2L_DVFS_G3D) == 0);
 silent = 0;
 /* A reply that comes after its request was given up is nobody's, not that of the call that gets its number again. */
 uint32_t rear_at = S(chan(B2L_ACPM_CHANNEL_DVFS) + B2L_ACPM_CH_RX_REAR), front_at = S(chan(B2L_ACPM_CHANNEL_DVFS) + B2L_ACPM_CH_RX_FRONT);
 for (unsigned n = 0; n < 3; n++) {
  silent = 1;
  assert(!b2l_acpm_set_rate(&io, &d, B2L_DVFS_G3D, 260000));
  silent = 0;
  uint32_t late[4] = { d.seq << 16 | B2L_DVFS_G3D, 111, 222, 333 };
  reply(B2L_ACPM_CHANNEL_DVFS, late);
  for (uint32_t i = 0; i < 200; i++) {
   assert(b2l_acpm_set_rate(&io, &d, B2L_DVFS_G3D, 300000 + i) && rate_of(&d, B2L_DVFS_G3D) == 300000 + i);
   assert(S(S(chan(B2L_ACPM_CHANNEL_DVFS) + B2L_ACPM_CH_RX_REAR)) == S(front_at));
  }
 }
 /* The same with the channel opened again, which counts from the start: the clock at boot, then the power-off. */
 struct b2l_acpm_channel again;
 assert(b2l_acpm_open(&io, B2L_ACPM_CHANNEL_DVFS, &again));
 uint32_t first[4] = { 1u << 16 | B2L_DVFS_G3D, 111, 222, 333 };
 reply(B2L_ACPM_CHANNEL_DVFS, first);
 assert(rate_of(&again, B2L_DVFS_G3D) == 300199 && S(rear_at) == S(front_at));
 /* A full queue refuses without ringing. */
 uint32_t r = S(S(chan(B2L_ACPM_CHANNEL_DVFS) + B2L_ACPM_CH_TX_REAR));
 S(S(chan(B2L_ACPM_CHANNEL_DVFS) + B2L_ACPM_CH_TX_FRONT)) = (r + LEN - 1) % LEN;
 uint32_t rings = rung;
 assert(!b2l_acpm_set_rate(&io, &d, B2L_DVFS_G3D, 1) && rung == rings);
 puts("PASS");
 return 0;
}
'''
with tempfile.TemporaryDirectory() as tmp:
    src = Path(tmp) / 'acpm_test.c'
    src.write_text(TEST)
    exe = Path(tmp) / 'acpm_test'
    subprocess.run(['clang', '-std=gnu11', '-g', '-Wall', '-Wextra', '-Werror', '-Wno-unused-variable', '-fsanitize=address,undefined',
                    *(f'-D{n}={v}' for n, v in MARKS.items()), '-I', str(ROOT / 'xnu-overlay/iokit/Kernel/arm'), str(src), '-o', str(exe)], check=True)
    run = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
    assert run.returncode == 0 and run.stdout.strip() == 'PASS', run.stdout + run.stderr[-1500:]
# round 175: the fastest clocks are entries of the firmware's tables as it lists them (boots 180 to 189), and Samsung's own limits
CLUSTERS = re.findall(r'\{ "cl(\d)", B2L_DVFS_CPUCL\d, (\d+), (\d+), (\d+), (\d+),', DRIVER)
assert len(CLUSTERS) == 3
TABLE = {'0': (442, 1053, 1586, 1950), '1': (377, 1222, 2002, 2314), '2': (520, 1378, 2080)}
for n, boot, boost, standby, top in CLUSTERS:
    assert all(int(v) == 0 or (int(v) % 1000 == 0 and int(v) // 1000 in TABLE[n]) for v in (boot, boost, standby, top)), n
    assert int(standby) < int(boot) < int(boost) and (int(top) == 0 or int(top) > int(boost))
assert dict((n, int(top)) for n, _, _, _, top in CLUSTERS) == {'0': 1950000, '1': 2314000, '2': 0}
print('acpm tests passed')
